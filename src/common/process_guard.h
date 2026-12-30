#pragma once

#include <string>
#include <vector>

namespace rdna4 {

struct ModuleInfo {
    std::string name;         // e.g., "d3d9.dll"
    std::string path;         // Full path if known
    std::string version_info; // Product/file description or embedded marker string
};

struct ProcessSnapshot {
    std::string process_name;             // Basename, e.g., "javaw.exe"
    std::string process_path;             // Full path
    std::string vk_engine_name;           // Optional Vulkan VkApplicationInfo.pEngineName
    std::string vk_app_name;              // Optional Vulkan VkApplicationInfo.pApplicationName
    std::vector<ModuleInfo> loaded_modules;
};

struct ProfileMatchRule {
    std::string profile_id;
    std::vector<std::string> match_processes;           // Case-insensitive basenames (or "*")
    std::vector<std::string> match_vk_engines;          // Case-insensitive substrings of VkApplicationInfo.pEngineName
    std::vector<std::string> match_any_modules;         // Case-insensitive basenames of loaded modules or process
    std::string match_module;                           // Optional module basename paired with fingerprints
    std::vector<std::string> match_module_fingerprints; // All/any fingerprint substring in module version_info
    bool require_all_fingerprints = false;
    bool require_no_anticheat = false;                  // Retained only for legacy TOML backward compatibility
};

enum class GuardStatus {
    kAllowedPassthrough,   // Clean environment, no profile matched (default safe passthrough)
    kProfileMatched,       // Profile matched -> active profile behavior
};

struct GuardDecision {
    GuardStatus status = GuardStatus::kAllowedPassthrough;
    std::string matched_profile_id;
};

// Returns normalized lowercase basename of a Windows or POSIX path.
std::string NormalizeBasename(const std::string& path);

// Resolves the effective lowercase process name on Linux.
// For native Linux binaries, returns NormalizeBasename(exe_path).
// For Wine/Proton runners (wine, wine64, wine-preloader, wine64-preloader),
// inspects NUL-delimited raw /proc/self/cmdline bytes to extract the launched
// Windows .exe basename (e.g. "hl2.exe"), falling back to NormalizeBasename(exe_path).
std::string ResolveLinuxProcessName(const std::string& exe_path,
                                    const std::string& raw_cmdline);

#if !defined(_WIN32)
// Parses Linux /proc/self/maps text into deduplicated ModuleInfo entries (bounded).
// d3d9.dll entries additionally get bounded benchmark-free fingerprint strings from
// the PE .rsrc section, matching the Windows CreateToolhelp32Snapshot path.
void PopulateModulesFromLinuxProcMaps(const std::string& maps_text,
                                      std::vector<ModuleInfo>& out);

// Best-effort bounded string extraction from a PE image's .rsrc section (for
// dxvk-remix d3d9.dll fingerprint matching under Wine/Proton).
std::string QueryPeFingerprintStringsPortable(const std::string& path);
#endif

// Evaluates profile match rules against the current process / Vulkan instance snapshot.
GuardDecision EvaluateProcessGuard(const ProcessSnapshot& snapshot,
                                   const std::vector<ProfileMatchRule>& rules);

// Captures a live snapshot of the current process (Windows implementation inspects
// current exe and loaded modules + d3d9 PE StringFileInfo; POSIX inspects /proc/self/exe,
// resolves Wine/Proton .exe via /proc/self/cmdline and scans /proc/self/maps for loaded
// modules such as d3d9.dll / remixbridge.dll).
ProcessSnapshot CaptureCurrentProcessSnapshot();

}  // namespace rdna4
