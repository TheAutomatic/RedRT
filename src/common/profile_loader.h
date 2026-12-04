#pragma once

#include "common/process_guard.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rdna4 {

struct ShaderOverrideRule {
    std::string name;
    std::string sha256_hex;               // Required 64-char lowercase hex
    std::string entry_point;              // Optional exact entry point filter
    std::string spec_hash;                // Optional 64-char lowercase hex specialization digest
    bool has_local_size = false;          // Optional exact specialized LocalSize filter
    uint32_t local_size_x = 0;
    uint32_t local_size_y = 0;
    uint32_t local_size_z = 0;
    uint32_t wave_size = 32;              // Strictly 32 or 64
    bool require_full_subgroups = true;
    bool allow_clear_varying_bit = false; // VUID-02754 opt-in per-override whitelist
};

struct LoadedProfile {
    std::string source_path;
    std::string profile_id;
    std::string name;
    int64_t schema_version = 2;
    std::string backend;                  // native_vulkan | dxvk_remix_translation | native_d3d12
    ProfileMatchRule match_rule;

    // Driver range binding (required when report_subgroup_size_32 == true).
    std::string driver_family = "amd_proprietary";
    std::string driver_min_version;
    std::string driver_max_version;
    std::string min_driver_note;

    bool enabled = true;
    bool report_subgroup_size_32 = false;
    std::vector<std::string> contract_prerequisites;
    std::vector<std::string> structural_rules;
    std::string target_entry_point;
    uint32_t required_subgroup_size = 32;
    bool require_full_subgroups = true;

    std::vector<ShaderOverrideRule> shader_overrides;

    // Extension & recommendation metadata (Phase 3/4 forward-compatible).
    bool bridge_nv_ser_to_ext = false;
    bool audit_omm = false;
    std::string backend_config_hint;
    std::string os_setting_hint;
};

using DriverVersion = std::array<uint32_t, 4>;
bool ParseDriverVersion(std::string_view text, DriverVersion& version) noexcept;

struct ProfileLoadResult {
    bool ok = false;
    LoadedProfile profile;
    std::string error;
};

bool IsValidHexSha256(const std::string& s) noexcept;
std::string NormalizeHexLower(const std::string& s);

// Returns true iff basename ends with ".example.toml" (case-insensitive).
// Example profiles MUST NEVER be auto-loaded during directory discovery.
bool IsExampleProfileFilename(const std::string& path_or_name) noexcept;

// Parses and strictly validates a Phase 2 TOML profile from memory.
ProfileLoadResult ParseProfileTomlString(const std::string& content,
                                         const std::string& source_label = "<memory>");

// Loads, parses, and strictly validates a Phase 2 TOML profile from disk.
ProfileLoadResult LoadProfileFromFile(const std::string& file_path);

// Scans a directory for *.toml profiles (sorted deterministically), strictly skipping
// *.example.toml files. Malformed co-located profiles are skipped with warnings.
std::vector<LoadedProfile> DiscoverProfilesInDirectory(
    const std::string& dir_path,
    std::vector<std::string>* out_warnings = nullptr);

}  // namespace rdna4
