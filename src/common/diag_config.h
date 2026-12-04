#pragma once

#include <cstdint>
#include <string>

namespace rdna4 {

enum class DiagMode {
    kOff = 0,
    kLite = 1,
    kFull = 2,
};

struct DiagConfig {
    DiagMode mode = DiagMode::kOff;
    std::string output_dir;
    std::string target_exe;
    uint32_t flush_interval_sec = 10;
    std::string source = "default";  // "default" | "toml" | "env" | "toml+env"
};

const char* DiagModeToString(DiagMode mode) noexcept;
DiagMode ParseDiagMode(const std::string& value) noexcept;

// Resolves %LOCALAPPDATA%\RedRT\diag.toml on Windows or ~/.config/redrt/diag.toml on POSIX.
std::string ResolveDefaultDiagConfigPath();

// Resolves %LOCALAPPDATA%\RedRT\diag on Windows or a private XDG directory on POSIX.
std::string ResolveDefaultDiagOutputDir();

// Loads diagnostic config with precedence:
//   1. Process environment variables (REDRT_DIAG_MODE / DIR / TARGET / FLUSH_SEC)
//   2. TOML config file (REDRT_DIAG_CONFIG or ResolveDefaultDiagConfigPath())
//   3. Safe default (kOff)
DiagConfig LoadDiagConfig() noexcept;

// Returns true when target_exe is empty or matches process_exe_name basename (case-insensitive).
bool DoesDiagTargetMatch(const DiagConfig& cfg, const std::string& process_exe_name) noexcept;

// Strips trailing ".exe" (case-insensitive), replaces unsafe chars with '_', falls back to "unknown".
std::string SanitizeDiagFileToken(const std::string& exe_name);

// RFC 8259 JSON string content escaping (without enclosing quotes).
std::string EscapeJsonString(const std::string& input);

// Recursively creates directories (UTF-8 aware on Windows). Returns true if directory exists/created.
bool EnsureDirectoryRecursive(const std::string& dir_path) noexcept;

// Atomically writes content to path via sibling temp file + replace.
bool WriteFileAtomic(const std::string& path, const std::string& content) noexcept;

uint64_t GetCurrentPidPortable() noexcept;
int64_t GetMonotonicSecondsPortable() noexcept;

// Joins a directory and filename using the platform separator without doubling separators.
std::string JoinPathPortable(const std::string& dir, const std::string& leaf);

#if defined(_WIN32)
// UTF-8 <-> UTF-16 helpers for consistent Windows Win32/CRT file I/O.
std::wstring Utf8ToWidePortable(const std::string& utf8);
std::string WideToUtf8Portable(const wchar_t* wstr, int len = -1);
#endif

// Cross-platform UTF-8 aware fopen wrapper (_wfopen on Windows).
FILE* OpenFileUtf8Portable(const std::string& path, const char* mode) noexcept;

// Test hooks for deterministic TOML path override (empty clears override).
void SetDiagConfigPathForTests(const std::string& path) noexcept;
std::string GetResolvedDiagConfigPathForTests();

}  // namespace rdna4
