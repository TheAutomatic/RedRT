#include "common/diag_config.h"

#include "common/logger.h"
#include "common/process_guard.h"
#include "common/rw_lock.h"
#include "common/toml_parser.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace rdna4 {

namespace {

RwLock g_diag_cfg_lock;
std::string g_diag_config_path_override;
std::atomic<uint64_t> g_atomic_write_seq{0};

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string ToLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

uint32_t ClampFlushSeconds(int64_t val) noexcept {
    if (val < 2) {
        return 2u;
    }
    if (val > 300) {
        return 300u;
    }
    return static_cast<uint32_t>(val);
}

bool TryParseUintStrict(const std::string& text, int64_t& out) noexcept {
    const std::string trimmed = TrimAscii(text);
    if (trimmed.empty()) {
        return false;
    }
    int64_t acc = 0;
    for (unsigned char ch : trimmed) {
        if (!std::isdigit(ch)) {
            return false;
        }
        const int64_t digit = static_cast<int64_t>(ch - '0');
        if (acc > 1000000LL) {
            out = 1000000LL;
            return true;
        }
        acc = acc * 10 + digit;
    }
    out = acc;
    return true;
}

void ApplyTomlTableToDiagConfig(const TomlTable& tbl,
                                DiagConfig& cfg,
                                bool& saw_any_toml_key) {
    if (auto it = tbl.find("mode"); it != tbl.end() && it->second.type == TomlValueType::kString) {
        cfg.mode = ParseDiagMode(it->second.str_val);
        saw_any_toml_key = true;
    }
    if (auto it = tbl.find("output_dir");
        it != tbl.end() && it->second.type == TomlValueType::kString) {
        cfg.output_dir = TrimAscii(it->second.str_val);
        saw_any_toml_key = true;
    }
    if (auto it = tbl.find("target_exe");
        it != tbl.end() && it->second.type == TomlValueType::kString) {
        cfg.target_exe = TrimAscii(it->second.str_val);
        saw_any_toml_key = true;
    }
    if (auto it = tbl.find("flush_interval_sec");
        it != tbl.end() && it->second.type == TomlValueType::kInt) {
        cfg.flush_interval_sec = ClampFlushSeconds(it->second.int_val);
        saw_any_toml_key = true;
    }
}

#if defined(_WIN32)
bool EnsureDirectoryRecursiveWide(const std::wstring& raw_dir) noexcept {
    if (raw_dir.empty()) {
        return false;
    }
    std::wstring dir = raw_dir;
    for (wchar_t& ch : dir) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    while (dir.size() > 1 && dir.back() == L'\\') {
        if (dir.size() == 3 && dir[1] == L':') {
            break;
        }
        dir.pop_back();
    }
    // Handle bare drive letter "C:" passed from parent extraction of "C:\foo".
    if (dir.size() == 2 && dir[1] == L':') {
        dir.push_back(L'\\');
    }
    DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    // Drive root like "C:\"
    if (dir.size() == 3 && dir[1] == L':' && dir[2] == L'\\') {
        return false;
    }
    size_t start = 0;
    if (dir.size() >= 2 && dir[0] == L'\\' && dir[1] == L'\\') {
        // Skip UNC \\server\share prefix
        size_t pos = dir.find(L'\\', 2);
        if (pos != std::wstring::npos) {
            pos = dir.find(L'\\', pos + 1);
        }
        start = (pos == std::wstring::npos) ? dir.size() : pos + 1;
    } else if (dir.size() >= 3 && dir[1] == L':' && dir[2] == L'\\') {
        start = 3;
    }
    for (size_t i = start; i <= dir.size(); ++i) {
        if (i == dir.size() || dir[i] == L'\\') {
            std::wstring sub = dir.substr(0, i);
            if (!sub.empty()) {
                if (!CreateDirectoryW(sub.c_str(), nullptr)) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_ALREADY_EXISTS) {
                        return false;
                    }
                    const DWORD sub_attrs = GetFileAttributesW(sub.c_str());
                    if (sub_attrs == INVALID_FILE_ATTRIBUTES ||
                        (sub_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        return false;
                    }
                }
            }
        }
    }
    attrs = GetFileAttributesW(dir.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
#endif

bool ReadFileUtf8(const std::string& path, std::string& out_text) noexcept {
    out_text.clear();
    if (path.empty()) {
        return false;
    }
    try {
        FILE* fp = OpenFileUtf8Portable(path, "rb");
        if (!fp) {
            return false;
        }
        char buf[4096];
        size_t total = 0;
        constexpr size_t kMaxDiagConfigBytes = 1024 * 1024;
        while (true) {
            const size_t n = std::fread(buf, 1, sizeof(buf), fp);
            if (n > 0) {
                if (total + n > kMaxDiagConfigBytes) {
                    std::fclose(fp);
                    out_text.clear();
                    return false;
                }
                out_text.append(buf, n);
                total += n;
            }
            if (n < sizeof(buf)) {
                break;
            }
        }
        const bool had_err = std::ferror(fp) != 0;
        std::fclose(fp);
        return !had_err;
    } catch (...) {
        return false;
    }
}

std::string ResolveConfigFilePathInternal() {
    {
        ReadGuard guard(g_diag_cfg_lock);
        if (!g_diag_config_path_override.empty()) {
            return g_diag_config_path_override;
        }
    }
    const std::string env_path = GetEnvString("REDRT_DIAG_CONFIG");
    if (!env_path.empty()) {
        return env_path;
    }
    return ResolveDefaultDiagConfigPath();
}

}  // namespace

const char* DiagModeToString(DiagMode mode) noexcept {
    switch (mode) {
        case DiagMode::kLite: return "lite";
        case DiagMode::kFull: return "full";
        case DiagMode::kOff:
        default:
            return "off";
    }
}

DiagMode ParseDiagMode(const std::string& value) noexcept {
    const std::string lower = ToLowerAscii(TrimAscii(value));
    if (lower == "lite" || lower == "light" || lower == "1") {
        return DiagMode::kLite;
    }
    if (lower == "full" || lower == "2") {
        return DiagMode::kFull;
    }
    return DiagMode::kOff;
}

std::string JoinPathPortable(const std::string& dir, const std::string& leaf) {
    if (dir.empty()) {
        return leaf;
    }
    if (leaf.empty()) {
        return dir;
    }
#if defined(_WIN32)
    constexpr char kSep = '\\';
#else
    constexpr char kSep = '/';
#endif
    const char last = dir.back();
    if (last == '\\' || last == '/') {
        return dir + leaf;
    }
    return dir + kSep + leaf;
}

std::string ResolveDefaultDiagConfigPath() {
#if defined(_WIN32)
    const std::string local_app_data = GetEnvString("LOCALAPPDATA");
    if (local_app_data.empty()) {
        return {};
    }
    return JoinPathPortable(JoinPathPortable(local_app_data, "RedRT"), "diag.toml");
#else
    const std::string xdg = GetEnvString("XDG_CONFIG_HOME");
    if (!xdg.empty()) {
        return JoinPathPortable(JoinPathPortable(xdg, "redrt"), "diag.toml");
    }
    const std::string home = GetEnvString("HOME");
    if (!home.empty()) {
        return JoinPathPortable(JoinPathPortable(JoinPathPortable(home, ".config"), "redrt"),
                                "diag.toml");
    }
    return {};
#endif
}

std::string ResolveDefaultDiagOutputDir() {
#if defined(_WIN32)
    const std::string local_app_data = GetEnvString("LOCALAPPDATA");
    if (!local_app_data.empty()) {
        return JoinPathPortable(JoinPathPortable(local_app_data, "RedRT"), "diag");
    }
    wchar_t tmp_dir[MAX_PATH] = {};
    DWORD len = GetTempPathW(MAX_PATH, tmp_dir);
    if (len > 0 && len < MAX_PATH) {
        const std::string tmp_utf8 = WideToUtf8Portable(tmp_dir, static_cast<int>(len));
        if (!tmp_utf8.empty()) {
            return JoinPathPortable(tmp_utf8, "RedRT_diag");
        }
    }
    return ".\\RedRT_diag";
#else
    std::string root = GetEnvString("XDG_RUNTIME_DIR");
    if (root.empty() || root.front() != '/') {
        root = GetEnvString("XDG_STATE_HOME");
        if (root.empty() || root.front() != '/') {
            const std::string home = GetEnvString("HOME");
            if (home.empty() || home.front() != '/') {
                return {};
            }
            root = JoinPathPortable(home, ".local/state");
        }
    }
    const std::string path = JoinPathPortable(root, "redrt");
    struct stat st {};
    if (!EnsureDirectoryRecursive(path) || lstat(path.c_str(), &st) != 0 ||
        !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077) != 0) {
        return {};
    }
    return path;
#endif
}

DiagConfig LoadDiagConfig() noexcept {
    DiagConfig cfg;
    try {
        bool saw_toml = false;
        const std::string config_path = ResolveConfigFilePathInternal();
        std::string toml_text;
        if (!config_path.empty() && ReadFileUtf8(config_path, toml_text)) {
            const TomlParseResult parsed = ParseTomlStrict(toml_text);
            if (parsed.ok) {
                if (auto it = parsed.doc.tables.find(""); it != parsed.doc.tables.end()) {
                    ApplyTomlTableToDiagConfig(it->second, cfg, saw_toml);
                }
                if (auto it = parsed.doc.tables.find("diag"); it != parsed.doc.tables.end()) {
                    ApplyTomlTableToDiagConfig(it->second, cfg, saw_toml);
                }
            } else {
                LogMessage("WARN", "Invalid diagnostic config '%s' at line %zu: %s",
                           config_path.c_str(), parsed.error_line, parsed.error_message.c_str());
            }
        }

        bool saw_env = false;
        const std::string env_mode = GetEnvString("REDRT_DIAG_MODE");
        if (!env_mode.empty()) {
            cfg.mode = ParseDiagMode(env_mode);
            saw_env = true;
        }
        const std::string env_dir = GetEnvString("REDRT_DIAG_DIR");
        if (!env_dir.empty()) {
            cfg.output_dir = TrimAscii(env_dir);
            saw_env = true;
        }
        const std::string env_target = GetEnvString("REDRT_DIAG_TARGET");
        if (!env_target.empty()) {
            cfg.target_exe = TrimAscii(env_target);
            saw_env = true;
        }
        const std::string env_flush = GetEnvString("REDRT_DIAG_FLUSH_SEC");
        if (!env_flush.empty()) {
            int64_t parsed_sec = 0;
            if (TryParseUintStrict(env_flush, parsed_sec)) {
                cfg.flush_interval_sec = ClampFlushSeconds(parsed_sec);
                saw_env = true;
            }
        }

        cfg.flush_interval_sec = ClampFlushSeconds(static_cast<int64_t>(cfg.flush_interval_sec));
        if (cfg.mode != DiagMode::kOff && cfg.output_dir.empty()) {
            cfg.output_dir = ResolveDefaultDiagOutputDir();
        }
        if (saw_toml && saw_env) {
            cfg.source = "toml+env";
        } else if (saw_env) {
            cfg.source = "env";
        } else if (saw_toml) {
            cfg.source = "toml";
        } else {
            cfg.source = "default";
        }
    } catch (...) {
        cfg = DiagConfig{};
    }
    return cfg;
}

bool DoesDiagTargetMatch(const DiagConfig& cfg, const std::string& process_exe_name) noexcept {
    if (cfg.target_exe.empty()) {
        return true;
    }
    const std::string want = NormalizeBasename(cfg.target_exe);
    if (want.empty()) {
        return true;
    }
    const std::string actual = NormalizeBasename(process_exe_name);
    if (actual.empty()) {
        return false;
    }
    return want == actual;
}

std::string SanitizeDiagFileToken(const std::string& exe_name) {
    std::string base = NormalizeBasename(exe_name);
    if (base.size() > 4 && base.compare(base.size() - 4, 4, ".exe") == 0) {
        base.resize(base.size() - 4);
    }
    std::string out;
    out.reserve(base.size());
    for (unsigned char c : base) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out.empty() ? std::string("unknown") : out;
}

std::string EscapeJsonString(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

bool EnsureDirectoryRecursive(const std::string& dir_path) noexcept {
    if (dir_path.empty()) {
        return false;
    }
    try {
#if defined(_WIN32)
        const std::wstring wdir = Utf8ToWidePortable(dir_path);
        return EnsureDirectoryRecursiveWide(wdir);
#else
        std::string dir = dir_path;
        while (dir.size() > 1 && dir.back() == '/') {
            dir.pop_back();
        }
        struct stat st {};
        if (stat(dir.c_str(), &st) == 0) {
            return S_ISDIR(st.st_mode);
        }
        size_t start = (!dir.empty() && dir[0] == '/') ? 1 : 0;
        for (size_t i = start; i <= dir.size(); ++i) {
            if (i == dir.size() || dir[i] == '/') {
                std::string sub = dir.substr(0, i);
                if (!sub.empty()) {
                    if (mkdir(sub.c_str(), 0700) != 0 && errno != EEXIST) {
                        return false;
                    }
                    if (stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                        return false;
                    }
                }
            }
        }
        return stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
    } catch (...) {
        return false;
    }
}

bool WriteFileAtomic(const std::string& path, const std::string& content) noexcept {
    if (path.empty()) {
        return false;
    }
    try {
#if defined(_WIN32)
        const size_t slash = path.find_last_of("\\/");
#else
        const size_t slash = path.find_last_of('/');
#endif
        if (slash != std::string::npos && slash > 0) {
            std::string parent = path.substr(0, slash);
#if defined(_WIN32)
            if (parent.size() == 2 && parent[1] == ':') {
                parent.push_back('\\');
            }
#endif
            if (!EnsureDirectoryRecursive(parent)) {
                return false;
            }
        }

        const uint64_t seq = g_atomic_write_seq.fetch_add(1, std::memory_order_relaxed) + 1;
        const int64_t tick = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
        char suffix[96];
        std::snprintf(suffix, sizeof(suffix), ".tmp.%llu.%lld.%llu",
                      static_cast<unsigned long long>(GetCurrentPidPortable()),
                      static_cast<long long>(tick),
                      static_cast<unsigned long long>(seq));
        const std::string tmp_path = path + suffix;

#if defined(_WIN32)
        const std::wstring wtmp = Utf8ToWidePortable(tmp_path);
        const std::wstring wdst = Utf8ToWidePortable(path);
        if (wtmp.empty() || wdst.empty()) {
            return false;
        }
        HANDLE hFile = CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            return false;
        }
        size_t offset = 0;
        bool write_ok = true;
        while (offset < content.size()) {
            const size_t remaining = content.size() - offset;
            const DWORD chunk = static_cast<DWORD>(remaining > 0x10000000u ? 0x10000000u : remaining);
            DWORD written = 0;
            if (!WriteFile(hFile, content.data() + offset, chunk, &written, nullptr) ||
                written == 0) {
                write_ok = false;
                break;
            }
            offset += static_cast<size_t>(written);
        }
        if (write_ok) {
            FlushFileBuffers(hFile);
        }
        CloseHandle(hFile);
        if (!write_ok) {
            DeleteFileW(wtmp.c_str());
            return false;
        }
        if (!MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(wtmp.c_str());
            return false;
        }
        return true;
#else
        const int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                            0600);
        if (fd < 0) {
            return false;
        }
        FILE* fp = fdopen(fd, "wb");
        if (!fp) {
            close(fd);
            std::remove(tmp_path.c_str());
            return false;
        }
        const size_t written =
            content.empty() ? 0 : std::fwrite(content.data(), 1, content.size(), fp);
        const int flush_rc = std::fflush(fp);
        const int close_rc = std::fclose(fp);
        if (written != content.size() || flush_rc != 0 || close_rc != 0) {
            std::remove(tmp_path.c_str());
            return false;
        }
        if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
            std::remove(tmp_path.c_str());
            return false;
        }
        return true;
#endif
    } catch (...) {
        return false;
    }
}

uint64_t GetCurrentPidPortable() noexcept {
#if defined(_WIN32)
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

int64_t GetMonotonicSecondsPortable() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
}

void SetDiagConfigPathForTests(const std::string& path) noexcept {
    WriteGuard guard(g_diag_cfg_lock);
    g_diag_config_path_override = path;
}

std::string GetResolvedDiagConfigPathForTests() {
    return ResolveConfigFilePathInternal();
}

#if defined(_WIN32)
std::wstring Utf8ToWidePortable(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                     nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    int written = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                      out.data(), needed);
    if (written <= 0) {
        return {};
    }
    return out;
}

std::string WideToUtf8Portable(const wchar_t* wstr, int len) {
    if (!wstr || len == 0) {
        return {};
    }
    int actual_len = (len < 0) ? static_cast<int>(std::wcslen(wstr)) : len;
    if (actual_len <= 0) {
        return {};
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, actual_len, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    int written = WideCharToMultiByte(CP_UTF8, 0, wstr, actual_len, out.data(), needed,
                                      nullptr, nullptr);
    if (written <= 0) {
        return {};
    }
    return out;
}
#endif

FILE* OpenFileUtf8Portable(const std::string& path, const char* mode) noexcept {
    if (path.empty() || !mode) {
        return nullptr;
    }
    try {
#if defined(_WIN32)
        const std::wstring wpath = Utf8ToWidePortable(path);
        if (wpath.empty()) {
            return nullptr;
        }
        std::wstring wmode;
        for (const char* p = mode; *p != '\0'; ++p) {
            wmode.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
        }
        return _wfopen(wpath.c_str(), wmode.c_str());
#else
        return std::fopen(path.c_str(), mode);
#endif
    } catch (...) {
        return nullptr;
    }
}

}  // namespace rdna4
