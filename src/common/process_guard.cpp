#include "common/process_guard.h"

#include "common/diag_config.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <string_view>
#include <unordered_set>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

namespace rdna4 {

namespace {

std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ContainsAnyCaseInsensitive(const std::string& haystack,
                                  const std::vector<std::string>& needles) {
    if (haystack.empty() || needles.empty()) {
        return false;
    }
    const std::string lower = ToLowerAscii(haystack);
    for (const auto& needle : needles) {
        if (!needle.empty() && lower.find(ToLowerAscii(needle)) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool MatchesFingerprintedModule(const ProcessSnapshot& snapshot, const ProfileMatchRule& rule) {
    if (rule.match_module.empty()) {
        return false;
    }
    const std::string target_mod = NormalizeBasename(rule.match_module);
    for (const auto& mod : snapshot.loaded_modules) {
        const std::string mod_base = NormalizeBasename(mod.name.empty() ? mod.path : mod.name);
        if (mod_base != target_mod) {
            continue;
        }
        if (rule.match_module_fingerprints.empty()) {
            return true;
        }
        const std::string info_lower = ToLowerAscii(mod.version_info);
        if (rule.require_all_fingerprints) {
            bool all_ok = true;
            for (const auto& fp : rule.match_module_fingerprints) {
                if (info_lower.find(ToLowerAscii(fp)) == std::string::npos) {
                    all_ok = false;
                    break;
                }
            }
            if (all_ok) {
                return true;
            }
        } else {
            for (const auto& fp : rule.match_module_fingerprints) {
                if (!fp.empty() && info_lower.find(ToLowerAscii(fp)) != std::string::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool MatchesAnyListedModuleOrProcess(const ProcessSnapshot& snapshot,
                                     const std::string& proc_base,
                                     const std::vector<std::string>& targets) {
    if (targets.empty()) {
        return false;
    }
    for (const auto& raw_target : targets) {
        const std::string target_base = NormalizeBasename(raw_target);
        if (target_base.empty()) {
            continue;
        }
        if (!proc_base.empty() && proc_base == target_base) {
            return true;
        }
        for (const auto& mod : snapshot.loaded_modules) {
            const std::string mod_base = NormalizeBasename(mod.name.empty() ? mod.path : mod.name);
            if (!mod_base.empty() && mod_base == target_base) {
                return true;
            }
        }
    }
    return false;
}

bool MatchesRule(const ProcessSnapshot& snapshot, const ProfileMatchRule& rule) {
    if (rule.match_processes.empty()) {
        return false;
    }
    const std::string proc_base = NormalizeBasename(
        snapshot.process_name.empty() ? snapshot.process_path : snapshot.process_name);
    const bool has_module_fp =
        !rule.match_module.empty() && !rule.match_module_fingerprints.empty();
    const bool has_vk_engines = !rule.match_vk_engines.empty();
    const bool has_any_modules = !rule.match_any_modules.empty();
    const bool has_identity_binding = has_module_fp || has_vk_engines || has_any_modules;
    bool proc_hit = false;
    for (const auto& candidate : rule.match_processes) {
        if (candidate == "*") {
            // Wildcard process match is permitted when bound to at least one identity signal.
            if (has_identity_binding) {
                proc_hit = true;
                break;
            }
            continue;
        }
        if (proc_base == NormalizeBasename(candidate)) {
            proc_hit = true;
            break;
        }
    }
    if (!proc_hit) {
        return false;
    }

    const bool any_identity_configured =
        !rule.match_module.empty() || has_vk_engines || has_any_modules;
    if (!any_identity_configured) {
        return true;
    }

    if (has_vk_engines && ContainsAnyCaseInsensitive(snapshot.vk_engine_name, rule.match_vk_engines)) {
        return true;
    }
    if (MatchesFingerprintedModule(snapshot, rule)) {
        return true;
    }
    if (MatchesAnyListedModuleOrProcess(snapshot, proc_base, rule.match_any_modules)) {
        return true;
    }
    return false;
}

bool IsWineRunnerExe(const std::string& exe_base) {
    return exe_base == "wine" || exe_base == "wine64" ||
           exe_base == "wine-preloader" || exe_base == "wine64-preloader";
}

std::string ExtractExeBasenameFromArg(const std::string& arg) {
    size_t start = 0;
    while (start < arg.size() &&
           (arg[start] == ' ' || arg[start] == '\t' ||
            arg[start] == '"' || arg[start] == '\'')) {
        ++start;
    }
    if (start >= arg.size() || arg[start] == '-') {
        return {};
    }
    const std::string trimmed = arg.substr(start);
    const std::string lower = ToLowerAscii(trimmed);

    size_t pos = 0;
    while ((pos = lower.find(".exe", pos)) != std::string::npos) {
        const size_t end = pos + 4;
        if (end == lower.size() || lower[end] == ' ' || lower[end] == '\t' ||
            lower[end] == '"' || lower[end] == '\'') {
            std::string candidate = trimmed.substr(0, end);
            while (!candidate.empty() &&
                   (candidate.back() == '"' || candidate.back() == '\'')) {
                candidate.pop_back();
            }
            std::string base = NormalizeBasename(candidate);
            while (!base.empty() && (base.front() == '"' || base.front() == '\'')) {
                base.erase(base.begin());
            }
            if (base.size() > 4 && base.find('=') == std::string::npos) {
                return base;
            }
        }
        pos = end;
    }
    return {};
}

#if !defined(_WIN32)
std::string ReadProcSelfCmdlineBounded() {
    FILE* f = std::fopen("/proc/self/cmdline", "rb");
    if (!f) {
        return {};
    }
    std::string out;
    constexpr size_t kMaxBytes = 16384;
    char buf[1024];
    while (out.size() < kMaxBytes) {
        const size_t want = std::min(sizeof(buf), kMaxBytes - out.size());
        const size_t n = std::fread(buf, 1, want, f);
        if (n == 0) {
            break;
        }
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

uint16_t ReadLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void AppendBoundedToken(std::string& out, const char* data, size_t len, size_t max_bytes) {
    if (len == 0 || out.size() >= max_bytes) {
        return;
    }
    const size_t avail = max_bytes - out.size();
    const size_t take = std::min(len, avail > 1 ? avail - 1 : 0);
    if (take == 0) {
        return;
    }
    out.append(data, take);
    out.push_back(' ');
}

void ExtractPrintableStringsBounded(const std::vector<uint8_t>& bytes, std::string& out,
                                    size_t max_bytes) {
    const size_t len = bytes.size();
    const uint8_t* data = bytes.data();
    // UTF-16LE runs (RT_VERSION StringFileInfo values such as "DXVK_Remix").
    std::string token;
    token.reserve(256);
    for (size_t i = 0; i + 1 < len && out.size() < max_bytes;) {
        if (data[i] >= 0x20 && data[i] <= 0x7E && data[i + 1] == 0x00) {
            size_t j = i;
            token.clear();
            while (j + 1 < len && data[j] >= 0x20 && data[j] <= 0x7E && data[j + 1] == 0x00) {
                token.push_back(static_cast<char>(data[j]));
                j += 2;
            }
            if (token.size() >= 4) {
                AppendBoundedToken(out, token.data(), token.size(), max_bytes);
            }
            i = (j > i) ? j : i + 2;
        } else {
            ++i;
        }
    }
    // ASCII runs (some non-resource markers / PE comments).
    for (size_t i = 0; i < len && out.size() < max_bytes;) {
        if (data[i] >= 0x20 && data[i] <= 0x7E) {
            size_t j = i;
            while (j < len && data[j] >= 0x20 && data[j] <= 0x7E) {
                ++j;
            }
            if (j - i >= 4) {
                AppendBoundedToken(out, reinterpret_cast<const char*>(data + i), j - i, max_bytes);
            }
            i = j;
        } else {
            ++i;
        }
    }
}

bool ReadFileRangeBounded(FILE* f, uint64_t offset, size_t size, size_t max_size,
                          std::vector<uint8_t>& out) {
    if (!f || size == 0 || max_size == 0 ||
        offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    size = std::min(size, max_size);
    if (fseeko(f, static_cast<off_t>(offset), SEEK_SET) != 0) {
        return false;
    }
    out.resize(size);
    const size_t got = std::fread(out.data(), 1, size, f);
    out.resize(got);
    return got > 0;
}

std::string ReadProcSelfMapsBounded() {
    FILE* f = std::fopen("/proc/self/maps", "rb");
    if (!f) {
        return {};
    }
    std::string out;
    constexpr size_t kMaxBytes = 4u * 1024u * 1024u;
    char buf[4096];
    while (out.size() < kMaxBytes) {
        const size_t want = std::min(sizeof(buf), kMaxBytes - out.size());
        const size_t n = std::fread(buf, 1, want, f);
        if (n == 0) {
            break;
        }
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}
#endif
}  // namespace

std::string NormalizeBasename(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    return ToLowerAscii(base);
}

std::string ResolveLinuxProcessName(const std::string& exe_path,
                                    const std::string& raw_cmdline) {
    const std::string exe_base = NormalizeBasename(exe_path);
    if (!IsWineRunnerExe(exe_base) || raw_cmdline.empty()) {
        return exe_base;
    }
    size_t start = 0;
    while (start < raw_cmdline.size()) {
        const size_t nul = raw_cmdline.find('\0', start);
        const size_t end = (nul == std::string::npos) ? raw_cmdline.size() : nul;
        if (end > start) {
            const std::string extracted =
                ExtractExeBasenameFromArg(raw_cmdline.substr(start, end - start));
            if (!extracted.empty()) {
                return extracted;
            }
        }
        if (nul == std::string::npos) {
            break;
        }
        start = nul + 1;
    }
    return exe_base;
}

#if !defined(_WIN32)
void PopulateModulesFromLinuxProcMaps(const std::string& maps_text,
                                      std::vector<ModuleInfo>& out) {
    std::unordered_set<std::string> seen_paths;
    constexpr size_t kMaxModules = 1024;
    constexpr size_t kMaxPathBytes = 4096;
    size_t start = 0;
    while (start < maps_text.size() && out.size() < kMaxModules) {
        size_t end = maps_text.find('\n', start);
        if (end == std::string::npos) {
            end = maps_text.size();
        }
        size_t line_end = end;
        if (line_end > start && maps_text[line_end - 1] == '\r') {
            --line_end;
        }
        const std::string_view line(maps_text.data() + start, line_end - start);
        start = end + 1;
        // Format: address perms offset dev inode [pathname]
        size_t pos = 0;
        int fields = 0;
        while (fields < 5) {
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
                ++pos;
            }
            if (pos >= line.size()) {
                break;
            }
            while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t') {
                ++pos;
            }
            ++fields;
        }
        if (fields < 5) {
            continue;
        }
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos >= line.size()) {
            continue;
        }
        size_t path_end = line.size();
        while (path_end > pos && (line[path_end - 1] == ' ' || line[path_end - 1] == '\t')) {
            --path_end;
        }
        std::string path(line.substr(pos, path_end - pos));
        static constexpr char kDeletedSuffix[] = " (deleted)";
        constexpr size_t kDeletedLen = sizeof(kDeletedSuffix) - 1;
        if (path.size() > kDeletedLen &&
            path.compare(path.size() - kDeletedLen, kDeletedLen, kDeletedSuffix) == 0) {
            path.resize(path.size() - kDeletedLen);
        }
        if (path.empty() || path[0] != '/' || path.size() > kMaxPathBytes) {
            continue;
        }
        if (!seen_paths.insert(path).second) {
            continue;
        }
        ModuleInfo info;
        info.path = path;
        info.name = NormalizeBasename(path);
        if (info.name.empty()) {
            continue;
        }
        if (info.name == "d3d9.dll") {
            info.version_info = QueryPeFingerprintStringsPortable(path);
        }
        out.push_back(std::move(info));
    }
}

std::string QueryPeFingerprintStringsPortable(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return {};
    }
    struct FileCloser {
        FILE* fp;
        ~FileCloser() {
            if (fp) {
                std::fclose(fp);
            }
        }
    } closer{f};

    uint8_t dos[64] = {};
    if (std::fread(dos, 1, sizeof(dos), f) != sizeof(dos) || dos[0] != 'M' || dos[1] != 'Z') {
        return {};
    }
    const uint32_t pe_off = ReadLe32(dos + 0x3C);
    if (pe_off == 0 || pe_off > 64u * 1024u * 1024u) {
        return {};
    }
    const auto max_off = static_cast<uint64_t>(std::numeric_limits<off_t>::max());
    uint8_t pe_hdr[24] = {};
    if (static_cast<uint64_t>(pe_off) > max_off ||
        fseeko(f, static_cast<off_t>(pe_off), SEEK_SET) != 0 ||
        std::fread(pe_hdr, 1, sizeof(pe_hdr), f) != sizeof(pe_hdr) ||
        std::memcmp(pe_hdr, "PE\0\0", 4) != 0) {
        return {};
    }
    const uint16_t num_sections = ReadLe16(pe_hdr + 6);
    const uint16_t opt_size = ReadLe16(pe_hdr + 20);
    const uint64_t section_table =
        static_cast<uint64_t>(pe_off) + 24u + static_cast<uint64_t>(opt_size);

    std::vector<uint8_t> payload;
    constexpr size_t kMaxResourceBytes = 8u * 1024u * 1024u;
    for (uint16_t i = 0; i < num_sections && i < 256; ++i) {
        const uint64_t entry_off = section_table + static_cast<uint64_t>(i) * 40u;
        uint8_t sh[40] = {};
        if (entry_off > max_off ||
            fseeko(f, static_cast<off_t>(entry_off), SEEK_SET) != 0 ||
            std::fread(sh, 1, sizeof(sh), f) != sizeof(sh)) {
            break;
        }
        if (std::memcmp(sh, ".rsrc", 5) != 0) {
            continue;
        }
        const uint32_t raw_size = ReadLe32(sh + 16);
        const uint32_t raw_ptr = ReadLe32(sh + 20);
        if (raw_size > 0 &&
            ReadFileRangeBounded(f, static_cast<uint64_t>(raw_ptr), raw_size,
                                 kMaxResourceBytes, payload)) {
            break;
        }
    }
    // Fallback: when a PE image has no readable .rsrc section, scan a bounded 4 MiB head
    // prefix for printable fingerprint strings (mirrors dxvk-remix lookups loosely).
    if (payload.empty()) {
        if (fseeko(f, 0, SEEK_END) != 0) {
            return {};
        }
        const off_t file_size = ftello(f);
        if (file_size <= 0) {
            return {};
        }
        const size_t take = static_cast<size_t>(
            std::min<uint64_t>(static_cast<uint64_t>(file_size), 4u * 1024u * 1024u));
        ReadFileRangeBounded(f, 0u, take, take, payload);
    }
    if (payload.empty()) {
        return {};
    }
    std::string strings;
    strings.reserve(512);
    ExtractPrintableStringsBounded(payload, strings, 256u * 1024u);
    return strings;
}
#endif

GuardDecision EvaluateProcessGuard(const ProcessSnapshot& snapshot,
                                   const std::vector<ProfileMatchRule>& rules) {
    GuardDecision decision;
    for (const auto& rule : rules) {
        if (MatchesRule(snapshot, rule)) {
            decision.status = GuardStatus::kProfileMatched;
            decision.matched_profile_id = rule.profile_id;
            return decision;
        }
    }

    decision.status = GuardStatus::kAllowedPassthrough;
    return decision;
}

#if defined(_WIN32)
// Dynamically queries PE StringFileInfo via version.dll (zero static import DLL dependency)
// using Unicode Win32 APIs so non-ASCII & long paths work reliably.
std::string QueryPeVersionInfoStrings(const std::wstring& module_path_w) {
    if (module_path_w.empty()) {
        return {};
    }
    // Load System32\version.dll explicitly so game-local version.dll proxies (e.g. OptiScaler)
    // cannot hijack or break PE StringFileInfo queries.
    HMODULE ver_dll = nullptr;
    wchar_t sys_dir[MAX_PATH] = {};
    const UINT sys_len = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (sys_len > 0 && sys_len < MAX_PATH - 16) {
        std::wstring sys_ver_path(sys_dir, sys_len);
        if (!sys_ver_path.empty() && sys_ver_path.back() != L'\\') {
            sys_ver_path.push_back(L'\\');
        }
        sys_ver_path += L"version.dll";
        ver_dll = LoadLibraryW(sys_ver_path.c_str());
    }
    if (!ver_dll) {
        ver_dll = LoadLibraryW(L"version.dll");
    }
    if (!ver_dll) {
        return {};
    }
    using PFN_GetFileVersionInfoSizeW = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    using PFN_GetFileVersionInfoW = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using PFN_VerQueryValueW = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

    auto p_get_size = reinterpret_cast<PFN_GetFileVersionInfoSizeW>(
        reinterpret_cast<void*>(GetProcAddress(ver_dll, "GetFileVersionInfoSizeW")));
    auto p_get_info = reinterpret_cast<PFN_GetFileVersionInfoW>(
        reinterpret_cast<void*>(GetProcAddress(ver_dll, "GetFileVersionInfoW")));
    auto p_query = reinterpret_cast<PFN_VerQueryValueW>(
        reinterpret_cast<void*>(GetProcAddress(ver_dll, "VerQueryValueW")));

    std::string combined;
    if (p_get_size && p_get_info && p_query) {
        DWORD dummy = 0;
        const DWORD size = p_get_size(module_path_w.c_str(), &dummy);
        if (size > 0 && size <= 4u * 1024u * 1024u) {
            std::vector<uint8_t> buf(size);
            if (p_get_info(module_path_w.c_str(), 0, size, buf.data())) {
                struct LangCodePage {
                    WORD language;
                    WORD code_page;
                };
                LPVOID trans_ptr = nullptr;
                UINT trans_len = 0;
                std::vector<LangCodePage> langs;
                if (p_query(buf.data(), L"\\VarFileInfo\\Translation", &trans_ptr, &trans_len) &&
                    trans_ptr && trans_len >= sizeof(LangCodePage)) {
                    const size_t n = trans_len / sizeof(LangCodePage);
                    const auto* entries = static_cast<const LangCodePage*>(trans_ptr);
                    for (size_t i = 0; i < n && i < 4; ++i) {
                        langs.push_back(entries[i]);
                    }
                }
                if (langs.empty()) {
                    langs.push_back(LangCodePage{0x0409u, 0x04B0u});
                    langs.push_back(LangCodePage{0x0409u, 0x04E4u});
                }
                static constexpr const wchar_t* kKeys[] = {
                    L"CompanyName", L"ProductName", L"FileDescription", L"InternalName",
                    L"OriginalFilename", L"FileVersion", L"ProductVersion", L"Comments",
                };
                for (const auto& lc : langs) {
                    for (const wchar_t* key : kKeys) {
                        wchar_t subblock[128];
                        std::swprintf(subblock, sizeof(subblock) / sizeof(wchar_t),
                                      L"\\StringFileInfo\\%04x%04x\\%ls",
                                      static_cast<unsigned>(lc.language),
                                      static_cast<unsigned>(lc.code_page), key);
                        LPVOID val_ptr = nullptr;
                        UINT val_len = 0;
                        if (p_query(buf.data(), subblock, &val_ptr, &val_len) &&
                            val_ptr && val_len > 0) {
                            const wchar_t* wstr = static_cast<const wchar_t*>(val_ptr);
                            size_t wlen = 0;
                            while (wlen < val_len && wstr[wlen] != L'\0') {
                                ++wlen;
                            }
                            if (wlen > 0) {
                                const std::string utf8 =
                                    WideToUtf8Portable(wstr, static_cast<int>(wlen));
                                if (!utf8.empty()) {
                                    if (!combined.empty()) {
                                        combined.push_back(' ');
                                    }
                                    combined.append(utf8);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    FreeLibrary(ver_dll);
    return combined;
}
#endif

ProcessSnapshot CaptureCurrentProcessSnapshot() {
    ProcessSnapshot snap;
#if defined(_WIN32)
    {
        std::wstring wide_exe;
        wchar_t stack_buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, stack_buf, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            wide_exe.assign(stack_buf, len);
        } else if (len >= MAX_PATH) {
            std::wstring dyn_buf(1024, L'\0');
            while (dyn_buf.size() <= 32768) {
                len = GetModuleFileNameW(nullptr, dyn_buf.data(), static_cast<DWORD>(dyn_buf.size()));
                if (len > 0 && len < dyn_buf.size()) {
                    wide_exe.assign(dyn_buf.data(), len);
                    break;
                }
                if (len == 0 || dyn_buf.size() >= 32768) {
                    break;
                }
                dyn_buf.resize(dyn_buf.size() * 2);
            }
        }
        if (!wide_exe.empty()) {
            snap.process_path = WideToUtf8Portable(wide_exe.c_str(),
                                                   static_cast<int>(wide_exe.size()));
            snap.process_name = NormalizeBasename(snap.process_path);
        }
    }

    // Enumerate loaded modules in current process.
    HANDLE mod_snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                               GetCurrentProcessId());
    if (mod_snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(mod_snap, &me)) {
            do {
                ModuleInfo mi;
                mi.name = WideToUtf8Portable(me.szModule);
                mi.path = WideToUtf8Portable(me.szExePath);
                // Inspect PE version strings for candidate hook target modules (e.g. d3d9.dll).
                if (NormalizeBasename(mi.name) == "d3d9.dll") {
                    mi.version_info = QueryPeVersionInfoStrings(std::wstring(me.szExePath));
                }
                snap.loaded_modules.push_back(std::move(mi));
            } while (Module32NextW(mod_snap, &me));
        }
        CloseHandle(mod_snap);
    }
#else
    char exe_buf[1024] = {};
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len > 0) {
        exe_buf[len] = '\0';
        snap.process_path = exe_buf;
        snap.process_name = NormalizeBasename(snap.process_path);
        if (IsWineRunnerExe(snap.process_name)) {
            snap.process_name =
                ResolveLinuxProcessName(snap.process_path, ReadProcSelfCmdlineBounded());
        }
    }
    PopulateModulesFromLinuxProcMaps(ReadProcSelfMapsBounded(), snap.loaded_modules);
#endif
    return snap;
}

}  // namespace rdna4
