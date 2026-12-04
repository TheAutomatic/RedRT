#include "common/logger.h"

#include "common/diag_config.h"
#include "common/rw_lock.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <unordered_map>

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

RwLock g_log_lock;
std::string g_log_file_path;
std::string g_marker_path_override;
std::string g_audit_path_override;
bool g_log_initialized = false;

RwLock g_env_override_lock;
std::unordered_map<std::string, std::string> g_env_overrides;

uint32_t GetCurrentProcessIdPortable() noexcept {
#if defined(_WIN32)
    return static_cast<uint32_t>(GetCurrentProcessId());
#else
    return static_cast<uint32_t>(getpid());
#endif
}

void EnsureLoggerInitializedLocked() noexcept {
    if (g_log_initialized) {
        return;
    }
    g_log_initialized = true;
    g_log_file_path = GetEnvWithLegacyFallback("REDRT_LOG_FILE", "RDNA4_RT_LOG_FILE");
}

void EnsureParentDirectoryExists(const std::string& file_path) noexcept {
#if defined(_WIN32)
    const size_t slash = file_path.find_last_of("\\/");
#else
    const size_t slash = file_path.find_last_of('/');
#endif
    if (slash == std::string::npos || slash == 0) {
        return;
    }
    std::string parent = file_path.substr(0, slash);
#if defined(_WIN32)
    if (parent.size() == 2 && parent[1] == ':') {
        parent.push_back('\\');
    }
#endif
    EnsureDirectoryRecursive(parent);
}

bool AppendLogLine(const std::string& path, std::string_view line) noexcept {
    EnsureParentDirectoryExists(path);
#if defined(_WIN32)
    std::FILE* fp = OpenFileUtf8Portable(path, "ab");
#else
    const int fd = open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC |
                                         O_NONBLOCK, 0600);
    if (fd < 0) {
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1) {
        close(fd);
        return false;
    }
    std::FILE* fp = fdopen(fd, "ab");
    if (!fp) {
        close(fd);
    }
#endif
    if (!fp) {
        return false;
    }
    constexpr long kMaxLogBytes = 16 * 1024 * 1024;
    const long size = std::fseek(fp, 0, SEEK_END) == 0 ? std::ftell(fp) : -1;
    const bool written = size >= 0 && size <= kMaxLogBytes &&
                         line.size() <= static_cast<size_t>(kMaxLogBytes - size) &&
                         std::fwrite(line.data(), 1, line.size(), fp) == line.size();
    const bool closed = std::fclose(fp) == 0;
    return written && closed;
}

#if defined(_WIN32)
std::string GetTempPathUtf8Portable() {
    wchar_t stack_buf[MAX_PATH] = {};
    DWORD len = GetTempPathW(MAX_PATH, stack_buf);
    if (len > 0 && len < MAX_PATH) {
        const std::string utf8 = WideToUtf8Portable(stack_buf, static_cast<int>(len));
        if (!utf8.empty()) {
            return utf8;
        }
    } else if (len >= MAX_PATH) {
        std::wstring dyn_buf(static_cast<size_t>(len) + 1, L'\0');
        DWORD len2 = GetTempPathW(static_cast<DWORD>(dyn_buf.size()), dyn_buf.data());
        if (len2 > 0 && len2 < dyn_buf.size()) {
            const std::string utf8 = WideToUtf8Portable(dyn_buf.data(), static_cast<int>(len2));
            if (!utf8.empty()) {
                return utf8;
            }
        }
    }
    return ".\\";
}
#endif

std::string ResolveAuditPathLocked() {
    if (!g_audit_path_override.empty()) {
        return g_audit_path_override;
    }
    const std::string env_audit = GetEnvWithLegacyFallback("REDRT_AUDIT_FILE", "RDNA4_RT_AUDIT_FILE");
    if (!env_audit.empty()) {
        return env_audit;
    }
    if (!g_log_file_path.empty()) {
        return g_log_file_path + ".audit.jsonl";
    }
    char name_buf[128];
    std::snprintf(name_buf, sizeof(name_buf), "redrt_audit_pid%u.jsonl",
                  GetCurrentProcessIdPortable());
#if defined(_WIN32)
    return JoinPathPortable(GetTempPathUtf8Portable(), name_buf);
#else
    const std::string dir = ResolveDefaultDiagOutputDir();
    return dir.empty() ? std::string{} : JoinPathPortable(dir, name_buf);
#endif
}

std::string ResolveMarkerPathLocked() {
    if (!g_marker_path_override.empty()) {
        return g_marker_path_override;
    }
    const std::string env_marker =
        GetEnvWithLegacyFallback("REDRT_MARKER_FILE", "RDNA4_RT_MARKER_FILE");
    if (!env_marker.empty()) {
        return env_marker;
    }
    if (!g_log_file_path.empty()) {
        return g_log_file_path + ".broken_promise.marker";
    }
    char name_buf[128];
    std::snprintf(name_buf, sizeof(name_buf), "redrt_broken_promise_pid%u.marker",
                  GetCurrentProcessIdPortable());
#if defined(_WIN32)
    return JoinPathPortable(GetTempPathUtf8Portable(), name_buf);
#else
    const std::string dir = ResolveDefaultDiagOutputDir();
    return dir.empty() ? std::string{} : JoinPathPortable(dir, name_buf);
#endif
}

}  // namespace

uint64_t LayerHitCounters::TotalHits() const noexcept {
    return negotiate_calls.load(std::memory_order_relaxed) +
           create_instance_calls.load(std::memory_order_relaxed) +
           destroy_instance_calls.load(std::memory_order_relaxed) +
           create_device_calls.load(std::memory_order_relaxed) +
           destroy_device_calls.load(std::memory_order_relaxed) +
           get_phys_dev_props_calls.load(std::memory_order_relaxed) +
           get_phys_dev_props2_calls.load(std::memory_order_relaxed) +
           get_phys_dev_props2_khr_calls.load(std::memory_order_relaxed) +
           get_phys_dev_features_calls.load(std::memory_order_relaxed) +
           get_phys_dev_features2_calls.load(std::memory_order_relaxed) +
           get_phys_dev_features2_khr_calls.load(std::memory_order_relaxed) +
           create_shader_module_calls.load(std::memory_order_relaxed) +
           destroy_shader_module_calls.load(std::memory_order_relaxed) +
           create_compute_pipelines_calls.load(std::memory_order_relaxed) +
           destroy_pipeline_calls.load(std::memory_order_relaxed) +
           create_image_calls.load(std::memory_order_relaxed);
}

void LayerHitCounters::Reset() noexcept {
    negotiate_calls.store(0, std::memory_order_relaxed);
    create_instance_calls.store(0, std::memory_order_relaxed);
    destroy_instance_calls.store(0, std::memory_order_relaxed);
    create_device_calls.store(0, std::memory_order_relaxed);
    destroy_device_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_props_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_props2_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_props2_khr_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_features_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_features2_calls.store(0, std::memory_order_relaxed);
    get_phys_dev_features2_khr_calls.store(0, std::memory_order_relaxed);
    create_shader_module_calls.store(0, std::memory_order_relaxed);
    destroy_shader_module_calls.store(0, std::memory_order_relaxed);
    create_compute_pipelines_calls.store(0, std::memory_order_relaxed);
    destroy_pipeline_calls.store(0, std::memory_order_relaxed);
    create_image_calls.store(0, std::memory_order_relaxed);

    subgroup_size_spoof_hits.store(0, std::memory_order_relaxed);
    device_wave32_enabled_hits.store(0, std::memory_order_relaxed);
    device_wave32_idempotent_hits.store(0, std::memory_order_relaxed);
    device_wave32_passthrough_hits.store(0, std::memory_order_relaxed);
    pipeline_wave32_rewritten_hits.store(0, std::memory_order_relaxed);
    pipeline_wave64_rewritten_hits.store(0, std::memory_order_relaxed);
    pipeline_wave32_caller_honored_hits.store(0, std::memory_order_relaxed);
    pipeline_non_target_passthrough_hits.store(0, std::memory_order_relaxed);
    pipeline_policy_mismatch_passthrough_hits.store(0, std::memory_order_relaxed);
    pipeline_discovery_fingerprint_hits.store(0, std::memory_order_relaxed);
    pipeline_bypass_pipeline_binary_hits.store(0, std::memory_order_relaxed);
    pipeline_bypass_null_module_hits.store(0, std::memory_order_relaxed);
    image_mipgen_color_attach_hits.store(0, std::memory_order_relaxed);
    image_mipgen_color_attach_fallback_hits.store(0, std::memory_order_relaxed);
    broken_promise_hits.store(0, std::memory_order_relaxed);
    audit_records_emitted.store(0, std::memory_order_relaxed);
    profile_explicit_load_errors.store(0, std::memory_order_relaxed);
    vk_create_rt_pipelines_calls.store(0, std::memory_order_relaxed);
    vk_cmd_build_as_tlas_calls.store(0, std::memory_order_relaxed);
    vk_cmd_build_as_blas_calls.store(0, std::memory_order_relaxed);
    vk_cmd_build_as_indirect_calls.store(0, std::memory_order_relaxed);
    vk_cmd_trace_rays_calls.store(0, std::memory_order_relaxed);
    vk_cmd_trace_rays_indirect_calls.store(0, std::memory_order_relaxed);
    vk_rayquery_compute_pipelines.store(0, std::memory_order_relaxed);
    vk_unlocked_ballot_compute_pipelines.store(0, std::memory_order_relaxed);
}

LayerHitCounters& GetHitCounters() noexcept {
    static LayerHitCounters counters;
    return counters;
}

void SetEnvOverrideForTests(const std::string& name, const std::string& value) {
    WriteGuard guard(g_env_override_lock);
    g_env_overrides[name] = value;
}

void ClearEnvOverridesForTests() noexcept {
    WriteGuard guard(g_env_override_lock);
    g_env_overrides.clear();
}

std::string GetEnvString(const char* name) {
    if (!name || !*name) {
        return {};
    }
    {
        ReadGuard guard(g_env_override_lock);
        auto it = g_env_overrides.find(name);
        if (it != g_env_overrides.end()) {
            return it->second;
        }
    }
#if defined(_WIN32)
    std::wstring wname;
    for (const char* p = name; *p != '\0'; ++p) {
        wname.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
    }
    DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring wval(static_cast<size_t>(needed - 1), L'\0');
    DWORD copied = GetEnvironmentVariableW(wname.c_str(), wval.data(), needed);
    if (copied == 0) {
        return {};
    }
    wval.resize(static_cast<size_t>(copied));
    int utf8_len = WideCharToMultiByte(CP_UTF8, 0, wval.data(), static_cast<int>(wval.size()),
                                       nullptr, 0, nullptr, nullptr);
    if (utf8_len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(utf8_len), '\0');
    int converted = WideCharToMultiByte(CP_UTF8, 0, wval.data(), static_cast<int>(wval.size()),
                                        out.data(), utf8_len, nullptr, nullptr);
    if (converted <= 0) {
        return {};
    }
    return out;
#else
    const char* val = std::getenv(name);
    return val ? std::string(val) : std::string{};
#endif
}

std::string GetEnvWithLegacyFallback(const char* primary, const char* legacy) {
    std::string val = GetEnvString(primary);
    if (!val.empty()) {
        return val;
    }
    return GetEnvString(legacy);
}

void InitLogger() noexcept {
    WriteGuard guard(g_log_lock);
    EnsureLoggerInitializedLocked();
}

void SetBrokenPromiseMarkerPathForTests(const std::string& path) noexcept {
    WriteGuard guard(g_log_lock);
    g_marker_path_override = path;
}

void SetAuditFilePathForTests(const std::string& path) noexcept {
    WriteGuard guard(g_log_lock);
    g_audit_path_override = path;
}

std::string GetResolvedAuditFilePath() noexcept {
    try {
        WriteGuard guard(g_log_lock);
        EnsureLoggerInitializedLocked();
        return ResolveAuditPathLocked();
    } catch (...) {
        return {};
    }
}

std::string WriteAuditJsonlRecord(const AuditPipelineRecord& rec) noexcept {
    std::string written_path;
    try {
        char handle_buf[32];
        std::snprintf(handle_buf, sizeof(handle_buf), "0x%016llx",
                      static_cast<unsigned long long>(rec.pipeline_handle));

        std::string line;
        line.reserve(512);
        line.append("{\"process_name\":\"");
        line.append(EscapeJsonString(rec.process_name));
        line.append("\",\"sha256\":\"");
        line.append(EscapeJsonString(rec.sha256));
        line.append("\",\"spirv_bytes\":");
        line.append(std::to_string(rec.spirv_bytes));
        line.append(",\"entry_point\":\"");
        line.append(EscapeJsonString(rec.entry_point));
        line.append("\",\"spec_hash\":\"");
        line.append(EscapeJsonString(rec.spec_hash));
        line.append("\",\"local_size\":[");
        line.append(std::to_string(rec.local_size_x));
        line.push_back(',');
        line.append(std::to_string(rec.local_size_y));
        line.push_back(',');
        line.append(std::to_string(rec.local_size_z));
        line.append("],\"local_size_resolved\":");
        line.append(rec.local_size_resolved ? "true" : "false");
        line.append(",\"used_builtin_workgroup_size\":");
        line.append(rec.used_builtin_workgroup_size ? "true" : "false");
        line.append(",\"pipeline\":\"");
        line.append(handle_buf);
        line.append("\",\"pipeline_seq\":");
        line.append(std::to_string(rec.pipeline_seq));
        line.append(",\"has_ballot\":");
        line.append(rec.has_ballot ? "true" : "false");
        line.append(",\"has_ray_query\":");
        line.append(rec.has_ray_query ? "true" : "false");
        line.append(",\"has_subgroup_size_control\":");
        line.append(rec.has_subgroup_size_control ? "true" : "false");
        line.append(",\"has_pipeline_binary\":");
        line.append(rec.has_pipeline_binary ? "true" : "false");
        line.append(",\"caller_req_subgroup_size\":");
        line.append(std::to_string(rec.caller_required_subgroup_size));
        line.append(",\"applied_req_subgroup_size\":");
        line.append(std::to_string(rec.applied_required_subgroup_size));
        line.append(",\"mode\":\"");
        line.append(EscapeJsonString(rec.mode));
        line.append("\",\"action\":\"");
        line.append(EscapeJsonString(rec.action));
        line.append("\",\"vk_result\":");
        line.append(std::to_string(rec.vk_result));
        line.append(",\"slot_index\":");
        line.append(std::to_string(rec.slot_index));
        line.append(",\"batch_size\":");
        line.append(std::to_string(rec.batch_size));
        line.append("}\n");

        WriteGuard guard(g_log_lock);
        EnsureLoggerInitializedLocked();
        const std::string audit_path = ResolveAuditPathLocked();
        if (!audit_path.empty() && AppendLogLine(audit_path, line)) {
            written_path = audit_path;
            GetHitCounters().audit_records_emitted.fetch_add(1, std::memory_order_relaxed);
        }
    } catch (...) {
        // Never throw or terminate host process.
    }
    return written_path;
}

void LogMessage(const char* level, const char* fmt, ...) noexcept {
    char body[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);

    char line[2304];
    std::snprintf(line, sizeof(line), "[RedRT][pid=%u][%s] %s\n",
                  GetCurrentProcessIdPortable(), level ? level : "INFO", body);

    WriteGuard guard(g_log_lock);
    EnsureLoggerInitializedLocked();

    std::fputs(line, stderr);
    std::fflush(stderr);

    if (!g_log_file_path.empty()) {
        AppendLogLine(g_log_file_path, line);
    }
}

std::string RecordBrokenPromiseDiagnostic(const char* stage,
                                          int vk_result,
                                          const char* profile_id,
                                          const char* reason) noexcept {
    GetHitCounters().broken_promise_hits.fetch_add(1, std::memory_order_relaxed);
    std::string written_path;
    try {
        std::string marker_path;
        {
            WriteGuard guard(g_log_lock);
            EnsureLoggerInitializedLocked();
            marker_path = ResolveMarkerPathLocked();
            if (!marker_path.empty()) {
                char line[2304];
                const int len = std::snprintf(
                    line, sizeof(line),
                    "FATAL_PROMISE_BROKEN pid=%u stage=%s vk_result=%d profile=%s reason=%s\n",
                    GetCurrentProcessIdPortable(),
                    stage ? stage : "unknown",
                    vk_result,
                    profile_id ? profile_id : "",
                    reason ? reason : "unspecified");
                if (len >= 0 && static_cast<size_t>(len) < sizeof(line) &&
                    AppendLogLine(marker_path, std::string_view(line, static_cast<size_t>(len)))) {
                    written_path = marker_path;
                }
            }
        }
        LogMessage("ERROR",
                   "FATAL_PROMISE_BROKEN stage=%s vk_result=%d profile=%s marker=%s reason=%s",
                   stage ? stage : "unknown",
                   vk_result,
                   profile_id ? profile_id : "",
                   written_path.empty() ? "(unavailable)" : written_path.c_str(),
                   reason ? reason : "unspecified");
    } catch (...) {
        // Never throw or terminate host process.
    }
    return written_path;
}

void LogHitSummary(const char* trigger_reason) noexcept {
    const auto& c = GetHitCounters();
    LogMessage(
        "STATS",
        "reason=%s total_hits=%llu negotiate=%llu create_instance=%llu destroy_instance=%llu "
        "create_device=%llu destroy_device=%llu props=%llu props2=%llu props2_khr=%llu "
        "features=%llu features2=%llu features2_khr=%llu create_shader=%llu destroy_shader=%llu "
        "create_compute_pipelines=%llu destroy_pipeline=%llu create_image=%llu "
        "sg32_spoof=%llu dev_w32=%llu dev_idempotent=%llu dev_passthru=%llu "
        "pipe_rewritten=%llu pipe_w64_rewritten=%llu pipe_caller_w32=%llu pipe_nontarget=%llu "
        "pipe_policy_mismatch=%llu pipe_discovery=%llu "
        "pipe_bypass_pbin=%llu pipe_bypass_nullmod=%llu "
        "img_mipgen_ca=%llu img_mipgen_ca_fb=%llu broken_promise=%llu "
        "audit_records=%llu explicit_profile_err=%llu "
        "vk_rt_pipes=%llu vk_as_tlas=%llu vk_as_blas=%llu vk_as_ind=%llu "
        "vk_trace=%llu vk_trace_ind=%llu vk_rq_cs=%llu vk_unlocked_ballot_cs=%llu",
        trigger_reason ? trigger_reason : "unknown",
        static_cast<unsigned long long>(c.TotalHits()),
        static_cast<unsigned long long>(c.negotiate_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.create_instance_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.destroy_instance_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.create_device_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.destroy_device_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_props_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_props2_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_props2_khr_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_features_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_features2_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.get_phys_dev_features2_khr_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.create_shader_module_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.destroy_shader_module_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.create_compute_pipelines_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.destroy_pipeline_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.create_image_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.subgroup_size_spoof_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.device_wave32_enabled_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.device_wave32_idempotent_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.device_wave32_passthrough_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_wave32_rewritten_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_wave64_rewritten_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_wave32_caller_honored_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_non_target_passthrough_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_policy_mismatch_passthrough_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_discovery_fingerprint_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_bypass_pipeline_binary_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.pipeline_bypass_null_module_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.image_mipgen_color_attach_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.image_mipgen_color_attach_fallback_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.broken_promise_hits.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.audit_records_emitted.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.profile_explicit_load_errors.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_create_rt_pipelines_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_cmd_build_as_tlas_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_cmd_build_as_blas_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_cmd_build_as_indirect_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_cmd_trace_rays_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_cmd_trace_rays_indirect_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_rayquery_compute_pipelines.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(c.vk_unlocked_ballot_compute_pipelines.load(std::memory_order_relaxed)));
}

}  // namespace rdna4
