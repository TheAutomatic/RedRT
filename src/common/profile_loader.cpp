#include "common/profile_loader.h"

#include "common/diag_config.h"
#include "common/toml_parser.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace rdna4 {

namespace {

std::string ToLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool EndsWithCaseInsensitive(const std::string& str, const std::string& suffix) noexcept {
    if (str.size() < suffix.size()) {
        return false;
    }
    const size_t offset = str.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        const auto a = static_cast<unsigned char>(str[offset + i]);
        const auto b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool CheckAllowedKeys(const TomlTable& tbl,
                      const std::set<std::string>& allowed,
                      const std::string& section_name,
                      std::string& err) {
    for (const auto& kv : tbl) {
        if (allowed.find(kv.first) == allowed.end()) {
            err = "unknown key '" + kv.first + "' in [" + section_name + "]";
            return false;
        }
    }
    return true;
}

bool ReadOptionalString(const TomlTable& tbl,
                        const std::string& key,
                        std::string& out,
                        std::string& err) {
    auto it = tbl.find(key);
    if (it == tbl.end()) {
        return true;
    }
    if (it->second.type != TomlValueType::kString) {
        err = "key '" + key + "' must be a string";
        return false;
    }
    out = it->second.str_val;
    return true;
}

bool ReadOptionalBool(const TomlTable& tbl,
                      const std::string& key,
                      bool& out,
                      std::string& err) {
    auto it = tbl.find(key);
    if (it == tbl.end()) {
        return true;
    }
    if (it->second.type != TomlValueType::kBool) {
        err = "key '" + key + "' must be a boolean";
        return false;
    }
    out = it->second.bool_val;
    return true;
}

bool ReadOptionalInt(const TomlTable& tbl,
                     const std::string& key,
                     int64_t& out,
                     bool& present,
                     std::string& err) {
    present = false;
    auto it = tbl.find(key);
    if (it == tbl.end()) {
        return true;
    }
    if (it->second.type != TomlValueType::kInt) {
        err = "key '" + key + "' must be an integer";
        return false;
    }
    out = it->second.int_val;
    present = true;
    return true;
}

bool ReadOptionalStringArray(const TomlTable& tbl,
                             const std::string& key,
                             std::vector<std::string>& out,
                             bool allow_empty_elements,
                             std::string& err) {
    auto it = tbl.find(key);
    if (it == tbl.end()) {
        return true;
    }
    if (it->second.type != TomlValueType::kArray) {
        err = "key '" + key + "' must be an array of strings";
        return false;
    }
    out.clear();
    out.reserve(it->second.array_val.size());
    for (const auto& elem : it->second.array_val) {
        if (elem.type != TomlValueType::kString) {
            err = "key '" + key + "' array elements must all be strings";
            return false;
        }
        if (!allow_empty_elements && elem.str_val.empty()) {
            err = "key '" + key + "' array must not contain empty strings";
            return false;
        }
        out.push_back(elem.str_val);
    }
    return true;
}

bool IsValidBackend(const std::string& backend) noexcept {
    return backend == "native_vulkan" ||
           backend == "dxvk_remix_translation" ||
           backend == "native_d3d12";
}

}  // namespace

bool ParseDriverVersion(std::string_view text, DriverVersion& version) noexcept {
    version = {};
    for (size_t i = 0; i < version.size() && !text.empty(); ++i) {
        const char* end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, version[i]);
        if (result.ec != std::errc{}) {
            return false;
        }
        if (result.ptr == end) {
            return i >= 2;
        }
        if (*result.ptr != '.') {
            return false;
        }
        text.remove_prefix(static_cast<size_t>(result.ptr - text.data()) + 1);
    }
    return false;
}

bool IsValidHexSha256(const std::string& s) noexcept {
    if (s.size() != 64) {
        return false;
    }
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) {
            return false;
        }
    }
    return true;
}

std::string NormalizeHexLower(const std::string& s) {
    return ToLowerAscii(s);
}

bool IsExampleProfileFilename(const std::string& path_or_name) noexcept {
    const std::string base = NormalizeBasename(path_or_name);
    return EndsWithCaseInsensitive(base, ".example.toml");
}

ProfileLoadResult ParseProfileTomlString(const std::string& content,
                                         const std::string& source_label) {
    ProfileLoadResult res;
    res.profile.source_path = source_label;

    const TomlParseResult parsed = ParseTomlStrict(content);
    if (!parsed.ok) {
        res.error = source_label + ":" + std::to_string(parsed.error_line) +
                    ": TOML syntax error: " + parsed.error_message;
        return res;
    }

    const TomlDocument& doc = parsed.doc;

    // 1. Validate allowed table names strictly (reject unknown sections or root keys).
    static const std::set<std::string> kAllowedTables = {
        "meta",
        "vulkan.wave32",
        "vulkan.extensions",
        "recommendations",
    };
    static const std::set<std::string> kAllowedArrayTables = {
        "vulkan.wave32.shader_overrides",
    };

    for (const auto& kv : doc.tables) {
        if (kv.first.empty()) {
            res.error = source_label + ": unexpected root-level key outside any [table]";
            return res;
        }
        if (kAllowedTables.find(kv.first) == kAllowedTables.end()) {
            res.error = source_label + ": unknown table '[" + kv.first + "]'";
            return res;
        }
    }
    for (const auto& kv : doc.array_tables) {
        if (kAllowedArrayTables.find(kv.first) == kAllowedArrayTables.end()) {
            res.error = source_label + ": unknown array-of-tables '[[" + kv.first + "]]'";
            return res;
        }
    }

    // 2. Parse required [meta] table.
    auto meta_it = doc.tables.find("meta");
    if (meta_it == doc.tables.end()) {
        res.error = source_label + ": missing required [meta] table";
        return res;
    }
    const TomlTable& meta = meta_it->second;
    static const std::set<std::string> kMetaKeys = {
        "id",
        "name",
        "schema_version",
        "backend",
        "match_process",
        "match_vk_engine",
        "match_any_module",
        "match_module",
        "match_module_fingerprint",
        "require_all_fingerprints",
        "driver_family",
        "driver_min_version",
        "driver_max_version",
        "min_driver_note",
        "require_no_anticheat",
    };
    std::string err;
    if (!CheckAllowedKeys(meta, kMetaKeys, "meta", err)) {
        res.error = source_label + ": " + err;
        return res;
    }

    bool has_schema = false;
    if (!ReadOptionalString(meta, "id", res.profile.profile_id, err) ||
        !ReadOptionalString(meta, "name", res.profile.name, err) ||
        !ReadOptionalInt(meta, "schema_version", res.profile.schema_version, has_schema, err) ||
        !ReadOptionalString(meta, "backend", res.profile.backend, err) ||
        !ReadOptionalStringArray(meta, "match_process", res.profile.match_rule.match_processes, false, err) ||
        !ReadOptionalStringArray(meta, "match_vk_engine", res.profile.match_rule.match_vk_engines, false, err) ||
        !ReadOptionalStringArray(meta, "match_any_module", res.profile.match_rule.match_any_modules, false, err) ||
        !ReadOptionalString(meta, "match_module", res.profile.match_rule.match_module, err) ||
        !ReadOptionalStringArray(meta, "match_module_fingerprint",
                                 res.profile.match_rule.match_module_fingerprints, false, err) ||
        !ReadOptionalBool(meta, "require_all_fingerprints",
                          res.profile.match_rule.require_all_fingerprints, err) ||
        !ReadOptionalString(meta, "driver_family", res.profile.driver_family, err) ||
        !ReadOptionalString(meta, "driver_min_version", res.profile.driver_min_version, err) ||
        !ReadOptionalString(meta, "driver_max_version", res.profile.driver_max_version, err) ||
        !ReadOptionalString(meta, "min_driver_note", res.profile.min_driver_note, err) ||
        !ReadOptionalBool(meta, "require_no_anticheat",
                          res.profile.match_rule.require_no_anticheat, err)) {
        res.error = source_label + ": [meta] " + err;
        return res;
    }

    if (res.profile.profile_id.empty()) {
        res.error = source_label + ": [meta].id is required and must be non-empty";
        return res;
    }
    res.profile.match_rule.profile_id = res.profile.profile_id;

    if (has_schema && (res.profile.schema_version < 1 || res.profile.schema_version > 2)) {
        res.error = source_label + ": [meta].schema_version must be 1 or 2";
        return res;
    }
    if (!IsValidBackend(res.profile.backend)) {
        res.error = source_label +
                    ": [meta].backend must be one of 'native_vulkan', 'dxvk_remix_translation', 'native_d3d12'";
        return res;
    }
    if (res.profile.match_rule.match_processes.empty()) {
        res.error = source_label + ": [meta].match_process must contain at least one executable name";
        return res;
    }
    const bool has_identity_binding =
        (!res.profile.match_rule.match_module.empty() &&
         !res.profile.match_rule.match_module_fingerprints.empty()) ||
        !res.profile.match_rule.match_vk_engines.empty() ||
        !res.profile.match_rule.match_any_modules.empty();
    for (const auto& proc_entry : res.profile.match_rule.match_processes) {
        if (proc_entry == "*" && !has_identity_binding) {
            res.error = source_label +
                        ": [meta].match_process=\"*\" requires [meta].match_vk_engine, "
                        "[meta].match_any_module, or [meta].match_module + match_module_fingerprint";
            return res;
        }
    }
    if (res.profile.driver_family != "amd_proprietary" && res.profile.driver_family != "mesa_radv") {
        res.error = source_label + ": [meta].driver_family must be amd_proprietary or mesa_radv";
        return res;
    }
    DriverVersion driver_min{};
    DriverVersion driver_max{};
    if (!res.profile.driver_min_version.empty() &&
        !ParseDriverVersion(res.profile.driver_min_version, driver_min)) {
        res.error = source_label + ": [meta].driver_min_version has invalid format";
        return res;
    }
    if (!res.profile.driver_max_version.empty() &&
        (!ParseDriverVersion(res.profile.driver_max_version, driver_max) || driver_max < driver_min)) {
        res.error = source_label + ": [meta].driver_max_version has invalid format";
        return res;
    }

    // 3. Parse optional [vulkan.wave32] table.
    if (auto w32_it = doc.tables.find("vulkan.wave32"); w32_it != doc.tables.end()) {
        const TomlTable& w32 = w32_it->second;
        static const std::set<std::string> kWave32Keys = {
            "enabled",
            "report_subgroup_size_32",
            "contract_prerequisites",
            "structural_rules",
            "target_entry_point",
            "required_subgroup_size",
            "require_full_subgroups",
        };
        if (!CheckAllowedKeys(w32, kWave32Keys, "vulkan.wave32", err)) {
            res.error = source_label + ": " + err;
            return res;
        }
        int64_t req_sg_int = 32;
        bool has_req_sg = false;
        if (!ReadOptionalBool(w32, "enabled", res.profile.enabled, err) ||
            !ReadOptionalBool(w32, "report_subgroup_size_32",
                              res.profile.report_subgroup_size_32, err) ||
            !ReadOptionalStringArray(w32, "contract_prerequisites",
                                     res.profile.contract_prerequisites, false, err) ||
            !ReadOptionalStringArray(w32, "structural_rules",
                                     res.profile.structural_rules, false, err) ||
            !ReadOptionalString(w32, "target_entry_point", res.profile.target_entry_point, err) ||
            !ReadOptionalInt(w32, "required_subgroup_size", req_sg_int, has_req_sg, err) ||
            !ReadOptionalBool(w32, "require_full_subgroups",
                              res.profile.require_full_subgroups, err)) {
            res.error = source_label + ": [vulkan.wave32] " + err;
            return res;
        }
        if (has_req_sg) {
            if (req_sg_int != 32 && req_sg_int != 64) {
                res.error = source_label +
                            ": [vulkan.wave32].required_subgroup_size must be 32 or 64";
                return res;
            }
            res.profile.required_subgroup_size = static_cast<uint32_t>(req_sg_int);
        }
    }

    // 4. Parse [[vulkan.wave32.shader_overrides]] entries.
    if (auto ov_it = doc.array_tables.find("vulkan.wave32.shader_overrides");
        ov_it != doc.array_tables.end()) {
        static const std::set<std::string> kOverrideKeys = {
            "name",
            "sha256",
            "entry_point",
            "spec_hash",
            "local_size",
            "wave_size",
            "require_full_subgroups",
            "allow_clear_varying_bit",
        };
        std::set<std::string> seen_selectors;

        for (size_t idx = 0; idx < ov_it->second.size(); ++idx) {
            const TomlTable& item = ov_it->second[idx];
            const std::string item_tag =
                "vulkan.wave32.shader_overrides[" + std::to_string(idx) + "]";
            if (!CheckAllowedKeys(item, kOverrideKeys, item_tag, err)) {
                res.error = source_label + ": " + err;
                return res;
            }

            ShaderOverrideRule rule;
            int64_t wave_size_int = 32;
            bool has_wave_size = false;
            if (!ReadOptionalString(item, "name", rule.name, err) ||
                !ReadOptionalString(item, "sha256", rule.sha256_hex, err) ||
                !ReadOptionalString(item, "entry_point", rule.entry_point, err) ||
                !ReadOptionalString(item, "spec_hash", rule.spec_hash, err) ||
                !ReadOptionalInt(item, "wave_size", wave_size_int, has_wave_size, err) ||
                !ReadOptionalBool(item, "require_full_subgroups", rule.require_full_subgroups, err) ||
                !ReadOptionalBool(item, "allow_clear_varying_bit",
                                  rule.allow_clear_varying_bit, err)) {
                res.error = source_label + ": [" + item_tag + "] " + err;
                return res;
            }

            if (!IsValidHexSha256(rule.sha256_hex)) {
                res.error = source_label + ": [" + item_tag +
                            "].sha256 is required and must be a 64-character hex string";
                return res;
            }
            rule.sha256_hex = NormalizeHexLower(rule.sha256_hex);

            if (!rule.spec_hash.empty()) {
                if (!IsValidHexSha256(rule.spec_hash)) {
                    res.error = source_label + ": [" + item_tag +
                                "].spec_hash must be a 64-character hex string";
                    return res;
                }
                rule.spec_hash = NormalizeHexLower(rule.spec_hash);
            }

            if (has_wave_size) {
                if (wave_size_int != 32 && wave_size_int != 64) {
                    res.error = source_label + ": [" + item_tag + "].wave_size must be 32 or 64";
                    return res;
                }
                rule.wave_size = static_cast<uint32_t>(wave_size_int);
            }

            if (auto ls_it = item.find("local_size"); ls_it != item.end()) {
                if (ls_it->second.type != TomlValueType::kArray ||
                    ls_it->second.array_val.size() != 3) {
                    res.error = source_label + ": [" + item_tag +
                                "].local_size must be an array of 3 positive integers [x, y, z]";
                    return res;
                }
                uint32_t dims[3] = {0, 0, 0};
                for (size_t d = 0; d < 3; ++d) {
                    const auto& elem = ls_it->second.array_val[d];
                    if (elem.type != TomlValueType::kInt || elem.int_val <= 0 ||
                        elem.int_val > static_cast<int64_t>((std::numeric_limits<uint32_t>::max)())) {
                        res.error = source_label + ": [" + item_tag +
                                    "].local_size values must be positive 32-bit integers";
                        return res;
                    }
                    dims[d] = static_cast<uint32_t>(elem.int_val);
                }
                rule.has_local_size = true;
                rule.local_size_x = dims[0];
                rule.local_size_y = dims[1];
                rule.local_size_z = dims[2];
            }

            // Detect duplicate identical selectors.
            std::ostringstream sel;
            sel << rule.sha256_hex << "|" << rule.entry_point << "|" << rule.spec_hash << "|"
                << (rule.has_local_size ? 1 : 0) << ":" << rule.local_size_x << "x"
                << rule.local_size_y << "x" << rule.local_size_z;
            if (!seen_selectors.insert(sel.str()).second) {
                res.error = source_label + ": duplicate shader_overrides selector in [" +
                            item_tag + "]";
                return res;
            }

            res.profile.shader_overrides.push_back(std::move(rule));
        }
    }

    // 5. Parse optional [vulkan.extensions] and [recommendations].
    if (auto ext_it = doc.tables.find("vulkan.extensions"); ext_it != doc.tables.end()) {
        static const std::set<std::string> kExtKeys = {
            "bridge_nv_ser_to_ext",
            "audit_omm",
        };
        if (!CheckAllowedKeys(ext_it->second, kExtKeys, "vulkan.extensions", err) ||
            !ReadOptionalBool(ext_it->second, "bridge_nv_ser_to_ext",
                              res.profile.bridge_nv_ser_to_ext, err) ||
            !ReadOptionalBool(ext_it->second, "audit_omm", res.profile.audit_omm, err)) {
            res.error = source_label + ": [vulkan.extensions] " + err;
            return res;
        }
    }
    if (auto rec_it = doc.tables.find("recommendations"); rec_it != doc.tables.end()) {
        static const std::set<std::string> kRecKeys = {
            "backend_config_hint",
            "os_setting_hint",
        };
        if (!CheckAllowedKeys(rec_it->second, kRecKeys, "recommendations", err) ||
            !ReadOptionalString(rec_it->second, "backend_config_hint",
                                res.profile.backend_config_hint, err) ||
            !ReadOptionalString(rec_it->second, "os_setting_hint",
                                res.profile.os_setting_hint, err)) {
            res.error = source_label + ": [recommendations] " + err;
            return res;
        }
    }

    // 6. Phase 2 Hard Safety Contract for global report_subgroup_size_32 = true:
    // ONLY allowed when the profile pre-binds actual build (module + fingerprint),
    // Vulkan-compatible backend, driver range, anti-cheat guard, AND explicitly
    // declares its contract prerequisites.
    if (res.profile.report_subgroup_size_32) {
        if (res.profile.required_subgroup_size != 32) {
            res.error = source_label +
                        ": report_subgroup_size_32=true requires required_subgroup_size=32";
            return res;
        }
        if (res.profile.backend == "native_d3d12") {
            res.error = source_label +
                        ": report_subgroup_size_32=true is forbidden for native_d3d12 backend";
            return res;
        }
        if (!has_identity_binding) {
            res.error = source_label +
                        ": report_subgroup_size_32=true requires [meta].match_vk_engine, "
                        "[meta].match_any_module, or [meta].match_module + match_module_fingerprint";
            return res;
        }
        if (res.profile.driver_min_version.empty()) {
            res.error = source_label +
                        ": report_subgroup_size_32=true requires [meta].driver_min_version "
                        "to bind the supported driver range";
            return res;
        }
        if (res.profile.contract_prerequisites.empty()) {
            res.error = source_label +
                        ": report_subgroup_size_32=true requires non-empty "
                        "[vulkan.wave32].contract_prerequisites";
            return res;
        }
    }

    res.ok = true;
    return res;
}

ProfileLoadResult LoadProfileFromFile(const std::string& file_path) {
    ProfileLoadResult res;
    res.profile.source_path = file_path;
    if (file_path.empty()) {
        res.error = "empty profile path";
        return res;
    }

    std::FILE* fp = OpenFileUtf8Portable(file_path, "rb");
    if (!fp) {
        res.error = "failed to open profile file '" + file_path + "'";
        return res;
    }
    std::string contents;
    char buf[4096];
    constexpr size_t kMaxProfileBytes = 1024 * 1024;
    while (true) {
        const size_t n = std::fread(buf, 1, sizeof(buf), fp);
        if (n > kMaxProfileBytes - contents.size()) {
            std::fclose(fp);
            res.error = "profile file exceeds 1 MiB: '" + file_path + "'";
            return res;
        }
        if (n > 0) {
            contents.append(buf, n);
        }
        if (n < sizeof(buf)) {
            break;
        }
    }
    const bool had_err = std::ferror(fp) != 0;
    std::fclose(fp);
    if (had_err) {
        res.error = "failed while reading profile file '" + file_path + "'";
        return res;
    }
    return ParseProfileTomlString(contents, file_path);
}

std::vector<LoadedProfile> DiscoverProfilesInDirectory(
    const std::string& dir_path,
    std::vector<std::string>* out_warnings) {
    std::vector<LoadedProfile> loaded;
    if (dir_path.empty()) {
        return loaded;
    }

    std::vector<std::string> candidate_paths;
#if defined(_WIN32)
    std::string pattern = dir_path;
    if (pattern.back() != '\\' && pattern.back() != '/') {
        pattern.push_back('\\');
    }
    const std::string dir_prefix = pattern;
    pattern.append("*.toml");

    const std::wstring wpattern = Utf8ToWidePortable(pattern);
    WIN32_FIND_DATAW fdata{};
    HANDLE hfind =
        wpattern.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW(wpattern.c_str(), &fdata);
    if (hfind != INVALID_HANDLE_VALUE) {
        do {
            if (fdata.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            const std::string fname = WideToUtf8Portable(fdata.cFileName);
            if (IsExampleProfileFilename(fname)) {
                continue;
            }
            if (EndsWithCaseInsensitive(fname, ".toml")) {
                candidate_paths.push_back(dir_prefix + fname);
            }
        } while (FindNextFileW(hfind, &fdata));
        FindClose(hfind);
    }
#else
    DIR* dir = opendir(dir_path.c_str());
    if (dir) {
        std::string dir_prefix = dir_path;
        if (dir_prefix.back() != '/') {
            dir_prefix.push_back('/');
        }
        while (struct dirent* ent = readdir(dir)) {
            const std::string fname = ent->d_name;
            if (fname == "." || fname == "..") {
                continue;
            }
            if (IsExampleProfileFilename(fname)) {
                continue;
            }
            if (!EndsWithCaseInsensitive(fname, ".toml")) {
                continue;
            }
            const std::string full = dir_prefix + fname;
            struct stat st{};
            if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                candidate_paths.push_back(full);
            }
        }
        closedir(dir);
    }
#endif

    std::sort(candidate_paths.begin(), candidate_paths.end());
    for (const auto& path : candidate_paths) {
        ProfileLoadResult r = LoadProfileFromFile(path);
        if (r.ok) {
            loaded.push_back(std::move(r.profile));
        } else if (out_warnings) {
            out_warnings->push_back(r.error);
        }
    }
    return loaded;
}

}  // namespace rdna4
