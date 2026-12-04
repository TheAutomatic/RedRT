#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace rdna4 {

struct LayerHitCounters {
    std::atomic<uint64_t> negotiate_calls{0};
    std::atomic<uint64_t> create_instance_calls{0};
    std::atomic<uint64_t> destroy_instance_calls{0};
    std::atomic<uint64_t> create_device_calls{0};
    std::atomic<uint64_t> destroy_device_calls{0};
    std::atomic<uint64_t> get_phys_dev_props_calls{0};
    std::atomic<uint64_t> get_phys_dev_props2_calls{0};
    std::atomic<uint64_t> get_phys_dev_props2_khr_calls{0};
    std::atomic<uint64_t> get_phys_dev_features_calls{0};
    std::atomic<uint64_t> get_phys_dev_features2_calls{0};
    std::atomic<uint64_t> get_phys_dev_features2_khr_calls{0};
    std::atomic<uint64_t> create_shader_module_calls{0};
    std::atomic<uint64_t> destroy_shader_module_calls{0};
    std::atomic<uint64_t> create_compute_pipelines_calls{0};
    std::atomic<uint64_t> destroy_pipeline_calls{0};
    std::atomic<uint64_t> create_image_calls{0};

    // Phase 1 Wave32 unlock & Gate #2a observability counters
    std::atomic<uint64_t> subgroup_size_spoof_hits{0};
    std::atomic<uint64_t> device_wave32_enabled_hits{0};
    std::atomic<uint64_t> device_wave32_idempotent_hits{0};
    std::atomic<uint64_t> device_wave32_passthrough_hits{0};
    std::atomic<uint64_t> pipeline_wave32_rewritten_hits{0};
    std::atomic<uint64_t> pipeline_wave64_rewritten_hits{0};
    std::atomic<uint64_t> pipeline_wave32_caller_honored_hits{0};
    std::atomic<uint64_t> pipeline_non_target_passthrough_hits{0};
    std::atomic<uint64_t> pipeline_policy_mismatch_passthrough_hits{0};
    std::atomic<uint64_t> pipeline_discovery_fingerprint_hits{0};
    std::atomic<uint64_t> pipeline_bypass_pipeline_binary_hits{0};
    std::atomic<uint64_t> pipeline_bypass_null_module_hits{0};
    std::atomic<uint64_t> image_mipgen_color_attach_hits{0};
    std::atomic<uint64_t> image_mipgen_color_attach_fallback_hits{0};
    std::atomic<uint64_t> broken_promise_hits{0};
    std::atomic<uint64_t> audit_records_emitted{0};
    std::atomic<uint64_t> profile_explicit_load_errors{0};

    // Vulkan RT telemetry counters (incremented in diag mode)
    std::atomic<uint64_t> vk_create_rt_pipelines_calls{0};
    std::atomic<uint64_t> vk_cmd_build_as_tlas_calls{0};
    std::atomic<uint64_t> vk_cmd_build_as_blas_calls{0};
    std::atomic<uint64_t> vk_cmd_build_as_indirect_calls{0};
    std::atomic<uint64_t> vk_cmd_trace_rays_calls{0};
    std::atomic<uint64_t> vk_cmd_trace_rays_indirect_calls{0};
    std::atomic<uint64_t> vk_rayquery_compute_pipelines{0};
    std::atomic<uint64_t> vk_unlocked_ballot_compute_pipelines{0};

    uint64_t TotalHits() const noexcept;
    void Reset() noexcept;
};

struct AuditPipelineRecord {
    std::string process_name;
    std::string sha256;
    size_t spirv_bytes = 0;
    std::string entry_point;
    std::string spec_hash;
    bool local_size_resolved = false;
    uint32_t local_size_x = 0;
    uint32_t local_size_y = 0;
    uint32_t local_size_z = 0;
    bool used_builtin_workgroup_size = false;
    uint64_t pipeline_handle = 0;
    uint64_t pipeline_seq = 0;
    bool has_ballot = false;
    bool has_ray_query = false;
    bool has_subgroup_size_control = false;
    bool has_pipeline_binary = false;
    uint32_t caller_required_subgroup_size = 0;
    uint32_t applied_required_subgroup_size = 0;
    std::string mode;    // "audit" | "active" | "passthrough"
    std::string action;  // "audit_passthrough" | "rewritten_wave32" | ...
    int vk_result = 0;
    uint32_t slot_index = 0;
    uint32_t batch_size = 0;
};

LayerHitCounters& GetHitCounters() noexcept;

// Initializes logger (reads REDRT_LOG_FILE / RDNA4_RT_LOG_FILE once if configured).
void InitLogger() noexcept;

// Logs a line to stderr and (if configured) REDRT_LOG_FILE / RDNA4_RT_LOG_FILE.
void LogMessage(const char* level, const char* fmt, ...) noexcept;

// Emits a structured hit-counter summary line for observability.
void LogHitSummary(const char* trigger_reason) noexcept;

// Formats and appends a single JSONL record for REDRT_AUDIT=1 / REDRT_DUMP_SHADERS=1.
// Returns the file path written (empty if output could not be written).
std::string WriteAuditJsonlRecord(const AuditPipelineRecord& rec) noexcept;

// Returns the resolved audit JSONL output path (respects test override & REDRT_AUDIT_FILE).
std::string GetResolvedAuditFilePath() noexcept;

// Test hook: overrides the audit JSONL output path (empty clears override).
void SetAuditFilePathForTests(const std::string& path) noexcept;

// Logs FATAL_PROMISE_BROKEN and writes a diagnostic marker file (NEVER kills/aborts host process).
// Returns the marker file path written (empty if writing failed).
std::string RecordBrokenPromiseDiagnostic(const char* stage,
                                          int vk_result,
                                          const char* profile_id,
                                          const char* reason) noexcept;

// Test hook: overrides the broken-promise diagnostic marker file path (empty clears override).
void SetBrokenPromiseMarkerPathForTests(const std::string& path) noexcept;

// Portable env var lookup (returns empty string if unset; checks test overrides first).
std::string GetEnvString(const char* name);

// Looks up primary env var first, falling back to legacy env var only when primary is unset/empty.
std::string GetEnvWithLegacyFallback(const char* primary, const char* legacy);

// Test hooks for deterministic environment variable testing without mutating host process env.
void SetEnvOverrideForTests(const std::string& name, const std::string& value);
void ClearEnvOverridesForTests() noexcept;

}  // namespace rdna4
