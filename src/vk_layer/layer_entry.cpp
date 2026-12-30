#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "vk_layer/layer_entry.h"

#include "common/diag_config.h"
#include "common/logger.h"
#include "common/process_guard.h"
#include "common/profile_loader.h"
#include "common/rw_lock.h"
#include "common/sha256.h"
#include "common/shader_module_table.h"
#include "common/spirv_scanner.h"
#include "vk_layer/wave32_unlock.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstdlib>
#include <dlfcn.h>
#include <limits.h>
#endif

namespace rdna4 {

namespace {

constexpr const char* kLayerName = "VK_LAYER_REDRT_unlock";
constexpr const char* kLayerDescription =
    "RedRT - Ray Tracing & Wave32 Unlock Layer for AMD Radeon (v0.2.1)";
constexpr uint32_t kLayerSpecVersion = VK_MAKE_API_VERSION(0, 1, 4, 341);
constexpr uint32_t kLayerImplVersion = 2;
constexpr size_t kMaxPropsPNextWalk = 256;

struct InstanceDispatch {
    VkInstance instance = VK_NULL_HANDLE;
    uint32_t app_api_version = VK_API_VERSION_1_0;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
    PFN_GetPhysicalDeviceProcAddr GetPhysicalDeviceProcAddr = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2 = nullptr;
    PFN_vkGetPhysicalDeviceProperties2KHR GetPhysicalDeviceProperties2KHR = nullptr;
    PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures = nullptr;
    PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2 = nullptr;
    PFN_vkGetPhysicalDeviceFeatures2KHR GetPhysicalDeviceFeatures2KHR = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties = nullptr;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 GetPhysicalDeviceImageFormatProperties2 = nullptr;
};

struct RuntimePolicy {
    std::shared_ptr<const Wave32Profile> profile;
    LayerRuntimeMode mode = LayerRuntimeMode::kDefaultPassthrough;
    bool audit_or_dump = false;
};

struct DeviceDispatch {
    VkDevice device = VK_NULL_HANDLE;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties = nullptr;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 GetPhysicalDeviceImageFormatProperties2 = nullptr;
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkCreateImage CreateImage = nullptr;
    PFN_vkCreateShaderModule CreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
    PFN_vkCreateComputePipelines CreateComputePipelines = nullptr;
    PFN_vkDestroyPipeline DestroyPipeline = nullptr;
    PFN_vkCreateRayTracingPipelinesKHR CreateRayTracingPipelinesKHR = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR CmdBuildAccelerationStructuresKHR = nullptr;
    PFN_vkCmdBuildAccelerationStructuresIndirectKHR CmdBuildAccelerationStructuresIndirectKHR = nullptr;
    PFN_vkCmdTraceRaysKHR CmdTraceRaysKHR = nullptr;
    PFN_vkCmdTraceRaysIndirectKHR CmdTraceRaysIndirectKHR = nullptr;
    DeviceWave32State wave32;
    RuntimePolicy policy;
};

struct VkDiagDeviceMeta {
    bool populated = false;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint32_t subgroup_size = 0;
    std::string device_name;
    std::vector<std::string> rt_extensions;
};

struct PhysDevKey {
    uintptr_t instance = 0;
    uintptr_t phys = 0;

    bool operator==(const PhysDevKey& other) const noexcept {
        return instance == other.instance && phys == other.phys;
    }
};

struct PhysDevKeyHash {
    size_t operator()(const PhysDevKey& k) const noexcept {
        const uint64_t a = static_cast<uint64_t>(k.instance);
        const uint64_t b = static_cast<uint64_t>(k.phys);
        return static_cast<size_t>(a * 0x9e3779b97f4a7c15ULL ^ (b + (a << 6) + (a >> 2)));
    }
};

struct PhysDevRecord {
    bool caps_probed = false;
    PhysDevCaps caps;
    bool profile_resolved = false;
    std::shared_ptr<const Wave32Profile> resolved_profile;
    bool promised_wave32 = false;
    size_t unpromised_creates_in_flight = 0;
    bool unpromised_device_created = false;
};

RwLock g_dispatch_lock;
auto& g_instance_dispatch = *new std::unordered_map<void*, InstanceDispatch>;
auto& g_device_dispatch = *new std::unordered_map<void*, DeviceDispatch>;

RwLock g_phys_state_lock;
auto& g_phys_records = *new std::unordered_map<PhysDevKey, PhysDevRecord, PhysDevKeyHash>;

auto& g_shader_table = *new ShaderModuleTable;

RwLock g_guard_lock;
bool g_guard_evaluated = false;
bool g_explicit_profile_env_was_set = false;
LayerRuntimeMode g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
bool g_audit_enabled = false;
bool g_dump_enabled = false;
std::string g_process_name_cached;
std::string g_vk_engine_name;
std::string g_vk_app_name;
GuardDecision g_guard_decision;
std::shared_ptr<const Wave32Profile> g_active_profile;
std::vector<std::shared_ptr<const Wave32Profile>> g_matched_profiles;
bool g_has_resolved_profile = false;
std::shared_ptr<const Wave32Profile> g_last_resolved_profile;
std::optional<Wave32Profile> g_test_profile_override;
std::optional<ProcessSnapshot> g_test_snapshot_override;

DiagConfig g_diag_config;
bool g_diag_active = false;
std::atomic<bool> g_diag_active_fast{false};
std::atomic<bool> g_any_vk_device_created{false};
std::atomic<uint32_t> g_diag_flush_interval_sec{10};
std::atomic<int64_t> g_last_diag_flush_sec{0};
RwLock g_diag_meta_lock;
VkDiagDeviceMeta g_last_diag_device_meta;
RwLock g_diag_flush_lock;

std::atomic<uint64_t> g_pipeline_seq_counter{0};

// Khronos Loader dispatch key: first pointer-sized word of any dispatchable handle.
// VkInstance and all its VkPhysicalDevices share the same dispatch key.
inline void* GetDispatchKey(const void* dispatchable_handle) noexcept {
    if (!dispatchable_handle) {
        return nullptr;
    }
    return *reinterpret_cast<void* const*>(dispatchable_handle);
}

inline PhysDevKey MakePhysKey(VkInstance inst, VkPhysicalDevice phys) noexcept {
    return PhysDevKey{reinterpret_cast<uintptr_t>(inst), reinterpret_cast<uintptr_t>(phys)};
}

bool IsEnvFlagEnabled(const std::string& val) noexcept {
    return val == "1" || val == "true" || val == "TRUE";
}

bool IsDisableEnvActive(const std::string& val) noexcept {
    return !val.empty() && val != "0" && val != "false" && val != "FALSE";
}

std::string FindColocatedProfileDirectory() {
    const std::string env_dir = GetEnvWithLegacyFallback("REDRT_PROFILE_DIR", "RDNA4_RT_PROFILE_DIR");
    if (!env_dir.empty()) {
        return env_dir;
    }
#if defined(_WIN32)
    HMODULE hmod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&FindColocatedProfileDirectory), &hmod) &&
        hmod != nullptr) {
        std::wstring wide_path;
        wchar_t stack_buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(hmod, stack_buf, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            wide_path.assign(stack_buf, len);
        } else if (len >= MAX_PATH) {
            std::wstring dyn_buf(1024, L'\0');
            while (dyn_buf.size() <= 32768) {
                len = GetModuleFileNameW(hmod, dyn_buf.data(), static_cast<DWORD>(dyn_buf.size()));
                if (len > 0 && len < dyn_buf.size()) {
                    wide_path.assign(dyn_buf.data(), len);
                    break;
                }
                if (len == 0 || dyn_buf.size() >= 32768) {
                    break;
                }
                dyn_buf.resize(dyn_buf.size() * 2);
            }
        }
        if (!wide_path.empty()) {
            const std::string full = WideToUtf8Portable(wide_path.c_str(),
                                                        static_cast<int>(wide_path.size()));
            const size_t slash = full.find_last_of("\\/");
            if (slash != std::string::npos) {
                return full.substr(0, slash + 1) + "profiles";
            }
        }
    }
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&FindColocatedProfileDirectory), &info) != 0 &&
        info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        std::string full_path;
        char resolved[PATH_MAX] = {};
        if (realpath(info.dli_fname, resolved) != nullptr) {
            full_path = resolved;
        } else {
            full_path = info.dli_fname;
        }
        const size_t slash = full_path.find_last_of('/');
        if (slash != std::string::npos) {
            return full_path.substr(0, slash + 1) + "profiles";
        }
    }
#endif
    return {};
}

RuntimePolicy GetRuntimePolicy() {
    ReadGuard guard(g_guard_lock);
    const bool active = g_runtime_mode == LayerRuntimeMode::kActiveProfile && !g_audit_enabled;
    const bool audit_or_dump = g_runtime_mode != LayerRuntimeMode::kDisabledPassthrough &&
                               (g_audit_enabled || g_dump_enabled);
    return {active ? g_active_profile : nullptr, g_runtime_mode, audit_or_dump};
}

// Selects the first matched profile whose driver_family/version range accepts the probed
// device. This lets Adrenalin and Mesa RADV profiles coexist for the same Remix identity,
// while recording the resolved profile per physical device without disabling other GPUs.
std::shared_ptr<const Wave32Profile> ResolveDriverCompatibleProfile(VkInstance instance,
                                                                    VkPhysicalDevice phys,
                                                                    const PhysDevCaps& caps) {
    std::shared_ptr<const Wave32Profile> chosen;
    {
        WriteGuard guard(g_guard_lock);
        if (!g_matched_profiles.empty()) {
            for (const auto& candidate : g_matched_profiles) {
                if (candidate && IsDriverInProfileRange(*candidate, caps)) {
                    chosen = candidate;
                    break;
                }
            }
        } else if (g_active_profile && IsDriverInProfileRange(*g_active_profile, caps)) {
            chosen = g_active_profile;
        }
        g_has_resolved_profile = true;
        g_last_resolved_profile = chosen;
    }
    bool changed = false;
    {
        WriteGuard guard(g_phys_state_lock);
        PhysDevRecord& rec = g_phys_records[PhysDevKey{
            reinterpret_cast<uintptr_t>(instance),
            reinterpret_cast<uintptr_t>(phys),
        }];
        changed = !rec.profile_resolved || rec.resolved_profile != chosen;
        rec.profile_resolved = true;
        rec.resolved_profile = chosen;
    }
    if (changed && chosen) {
        LogMessage("INFO",
                   "selected driver-compatible profile=%s (phys=%p, driver_id=%d, family=%s)",
                   chosen->profile_id.c_str(), static_cast<void*>(phys),
                   static_cast<int>(caps.driver_id), chosen->driver_family.c_str());
    }
    return chosen;
}

std::string GetCachedProcessName() {
    ReadGuard guard(g_guard_lock);
    return g_process_name_cached;
}

inline bool IsDiagTelemetryActive() noexcept {
    return g_diag_active_fast.load(std::memory_order_acquire);
}

void UpdateDiagConfigLocked() noexcept {
    if (g_runtime_mode == LayerRuntimeMode::kDisabledPassthrough) {
        g_diag_config = DiagConfig{};
        g_diag_active = false;
        g_diag_active_fast.store(false, std::memory_order_release);
        return;
    }
    const DiagConfig cfg = LoadDiagConfig();
    const bool wants_active =
        (cfg.mode != DiagMode::kOff) && DoesDiagTargetMatch(cfg, g_process_name_cached);
    if (!g_diag_active && wants_active &&
        g_any_vk_device_created.load(std::memory_order_acquire)) {
        // Never latch false->true after a VkDevice has already been created without RT telemetry.
        g_diag_config = cfg;
        g_diag_active = false;
        g_diag_active_fast.store(false, std::memory_order_release);
        return;
    }
    g_diag_config = cfg;
    g_diag_active = wants_active;
    if (wants_active) {
        g_diag_flush_interval_sec.store(cfg.flush_interval_sec, std::memory_order_release);
    }
    g_diag_active_fast.store(wants_active, std::memory_order_release);
}

const char* ComputeVkRtVerdict(uint64_t as_total,
                               uint64_t rt_pipelines,
                               uint64_t trace_total,
                               uint64_t rayquery_psos) noexcept {
    const bool has_rt_pipe = (trace_total > 0 || rt_pipelines > 0);
    if (as_total > 0 && has_rt_pipe && rayquery_psos > 0) {
        return "hw_rt_pipeline_and_rayquery";
    }
    if (as_total > 0 && has_rt_pipe) {
        return "hw_rt_pipeline";
    }
    if (as_total > 0 && rayquery_psos > 0) {
        return "hw_rayquery";
    }
    if (as_total > 0) {
        return "hw_as_built_no_trace_seen";
    }
    return "no_hw_rt_detected";
}

void FlushVkDiagSummaryJson() noexcept {
    if (!IsDiagTelemetryActive()) {
        return;
    }
    try {
        DiagConfig cfg_copy;
        std::string proc_name;
        {
            ReadGuard guard(g_guard_lock);
            if (!g_diag_active) {
                return;
            }
            cfg_copy = g_diag_config;
            proc_name = g_process_name_cached;
        }
        if (cfg_copy.output_dir.empty()) {
            return;
        }

        VkDiagDeviceMeta meta;
        {
            ReadGuard guard(g_diag_meta_lock);
            meta = g_last_diag_device_meta;
        }

        const auto& c = GetHitCounters();
        const uint64_t rt_pipes = c.vk_create_rt_pipelines_calls.load(std::memory_order_relaxed);
        const uint64_t tlas = c.vk_cmd_build_as_tlas_calls.load(std::memory_order_relaxed);
        const uint64_t blas = c.vk_cmd_build_as_blas_calls.load(std::memory_order_relaxed);
        const uint64_t indirect_as = c.vk_cmd_build_as_indirect_calls.load(std::memory_order_relaxed);
        const uint64_t as_total = tlas + blas + indirect_as;
        const uint64_t trace = c.vk_cmd_trace_rays_calls.load(std::memory_order_relaxed);
        const uint64_t trace_ind = c.vk_cmd_trace_rays_indirect_calls.load(std::memory_order_relaxed);
        const uint64_t trace_total = trace + trace_ind;
        const uint64_t rq_psos = c.vk_rayquery_compute_pipelines.load(std::memory_order_relaxed);
        const uint64_t unlocked_ballot =
            c.vk_unlocked_ballot_compute_pipelines.load(std::memory_order_relaxed);

        char vendor_buf[16];
        char device_buf[16];
        std::snprintf(vendor_buf, sizeof(vendor_buf), "0x%04X", meta.vendor_id);
        std::snprintf(device_buf, sizeof(device_buf), "0x%04X", meta.device_id);

        std::string json;
        json.reserve(1024);
        json.append("{\n");
        json.append("  \"schema\": 1,\n");
        json.append("  \"api\": \"vulkan\",\n");
        json.append("  \"process\": \"");
        json.append(EscapeJsonString(proc_name));
        json.append("\",\n");
        json.append("  \"pid\": ");
        json.append(std::to_string(GetCurrentPidPortable()));
        json.append(",\n");
        json.append("  \"diag_mode\": \"");
        json.append(DiagModeToString(cfg_copy.mode));
        json.append("\",\n");
        json.append("  \"adapter_vendor_id\": \"");
        json.append(vendor_buf);
        json.append("\",\n");
        json.append("  \"adapter_device_id\": \"");
        json.append(device_buf);
        json.append("\",\n");
        json.append("  \"adapter_name\": \"");
        json.append(EscapeJsonString(meta.device_name));
        json.append("\",\n");
        json.append("  \"subgroup_size\": ");
        json.append(std::to_string(meta.subgroup_size));
        json.append(",\n");
        json.append("  \"enabled_rt_extensions\": [");
        for (size_t i = 0; i < meta.rt_extensions.size(); ++i) {
            if (i > 0) {
                json.append(", ");
            }
            json.push_back('"');
            json.append(EscapeJsonString(meta.rt_extensions[i]));
            json.push_back('"');
        }
        json.append("],\n");
        json.append("  \"rt_pipelines_created\": ");
        json.append(std::to_string(rt_pipes));
        json.append(",\n");
        json.append("  \"as_builds_tlas\": ");
        json.append(std::to_string(tlas));
        json.append(",\n");
        json.append("  \"as_builds_blas\": ");
        json.append(std::to_string(blas));
        json.append(",\n");
        json.append("  \"as_builds_indirect\": ");
        json.append(std::to_string(indirect_as));
        json.append(",\n");
        json.append("  \"as_builds_total\": ");
        json.append(std::to_string(as_total));
        json.append(",\n");
        json.append("  \"trace_rays_calls\": ");
        json.append(std::to_string(trace));
        json.append(",\n");
        json.append("  \"trace_rays_indirect_calls\": ");
        json.append(std::to_string(trace_ind));
        json.append(",\n");
        json.append("  \"rayquery_compute_pipelines\": ");
        json.append(std::to_string(rq_psos));
        json.append(",\n");
        json.append("  \"unlocked_ballot_compute_pipelines\": ");
        json.append(std::to_string(unlocked_ballot));
        json.append(",\n");
        json.append("  \"verdict\": \"");
        json.append(ComputeVkRtVerdict(as_total, rt_pipes, trace_total, rq_psos));
        json.append("\"\n}\n");

        const std::string token = SanitizeDiagFileToken(proc_name);
        const std::string file_name =
            "vk_rt_summary_" + token + "_" + std::to_string(GetCurrentPidPortable()) + ".json";
        const std::string out_path = JoinPathPortable(cfg_copy.output_dir, file_name);

        WriteGuard flush_guard(g_diag_flush_lock);
        WriteFileAtomic(out_path, json);
        g_last_diag_flush_sec.store(GetMonotonicSecondsPortable(), std::memory_order_release);
    } catch (...) {
        // Diagnostic flush must never affect Vulkan host execution.
    }
}

void MaybePeriodicFlushVkDiagSummary() noexcept {
    if (!IsDiagTelemetryActive()) {
        return;
    }
    const int64_t now = GetMonotonicSecondsPortable();
    const uint32_t interval = g_diag_flush_interval_sec.load(std::memory_order_acquire);
    int64_t prev = g_last_diag_flush_sec.load(std::memory_order_relaxed);
    if (now - prev < static_cast<int64_t>(interval)) {
        return;
    }
    if (!g_last_diag_flush_sec.compare_exchange_strong(prev, now, std::memory_order_acq_rel)) {
        return;
    }
    FlushVkDiagSummaryJson();
}

const VkBaseInStructure* FindStructInPNextLocal(const void* head, VkStructureType target) noexcept {
    std::unordered_set<const void*> seen;
    const auto* cur = static_cast<const VkBaseInStructure*>(head);
    size_t count = 0;
    while (cur != nullptr && count < kMaxPropsPNextWalk) {
        if (!seen.insert(cur).second) {
            return nullptr;
        }
        if (cur->sType == target) {
            return cur;
        }
        cur = cur->pNext;
        ++count;
    }
    return nullptr;
}

void SetObservedVulkanAppInfo(const VkInstanceCreateInfo* pCreateInfo) noexcept {
    if (!pCreateInfo || !pCreateInfo->pApplicationInfo) {
        return;
    }
    const char* eng = pCreateInfo->pApplicationInfo->pEngineName;
    const char* app = pCreateInfo->pApplicationInfo->pApplicationName;
    if ((!eng || *eng == '\0') && (!app || *app == '\0')) {
        return;
    }
    WriteGuard guard(g_guard_lock);
    if (eng && *eng != '\0') {
        g_vk_engine_name = eng;
    }
    if (app && *app != '\0') {
        g_vk_app_name = app;
    }
}

void EnsureProcessGuardEvaluated(bool allow_reeval_if_unmatched = false) noexcept {
    {
        ReadGuard rguard(g_guard_lock);
        if (g_guard_evaluated) {
            const bool can_reeval = allow_reeval_if_unmatched &&
                                    g_runtime_mode == LayerRuntimeMode::kDefaultPassthrough &&
                                    !g_explicit_profile_env_was_set;
            if (!can_reeval) {
                return;
            }
        }
    }
    WriteGuard wguard(g_guard_lock);
    if (g_guard_evaluated) {
        const bool can_reeval = allow_reeval_if_unmatched &&
                                g_runtime_mode == LayerRuntimeMode::kDefaultPassthrough &&
                                !g_explicit_profile_env_was_set;
        if (!can_reeval) {
            return;
        }
    }

    InitLogger();
    const bool first_eval = !g_guard_evaluated;
    g_guard_evaluated = true;
    g_active_profile.reset();
    g_matched_profiles.clear();
    g_has_resolved_profile = false;
    g_last_resolved_profile.reset();
    g_audit_enabled = false;
    g_dump_enabled = false;
    g_explicit_profile_env_was_set = false;

    ProcessSnapshot snap = g_test_snapshot_override.has_value()
                               ? *g_test_snapshot_override
                               : CaptureCurrentProcessSnapshot();
    if (!g_vk_engine_name.empty() && snap.vk_engine_name.empty()) {
        snap.vk_engine_name = g_vk_engine_name;
    }
    if (!g_vk_app_name.empty() && snap.vk_app_name.empty()) {
        snap.vk_app_name = g_vk_app_name;
    }
    g_process_name_cached = snap.process_name.empty()
                                ? NormalizeBasename(snap.process_path)
                                : NormalizeBasename(snap.process_name);

    struct DiagConfigSyncGuard {
        ~DiagConfigSyncGuard() { UpdateDiagConfigLocked(); }
    } diag_sync_guard;

    // -------------------------------------------------------------------------
    // GLOBAL PRECEDENCE:
    //   1. REDRT_DISABLE=1 (hard disable -> pure passthrough)
    //   2. REDRT_AUDIT=1 (strict read-only passthrough + JSONL audit, NEVER overrides!)
    //   3. Explicit REDRT_PROFILE=<path> (ZERO fallback to builtin rules on error/mismatch!)
    //   4. Auto-discovered co-located profiles (skipping *.example.toml) + builtin profiles
    // -------------------------------------------------------------------------

    // Priority 1: REDRT_DISABLE=1 (or legacy RDNA4_RT_DISABLE=1)
    if (IsDisableEnvActive(GetEnvWithLegacyFallback("REDRT_DISABLE", "RDNA4_RT_DISABLE"))) {
        g_runtime_mode = LayerRuntimeMode::kDisabledPassthrough;
        g_guard_decision = GuardDecision{};
        g_guard_decision.status = GuardStatus::kAllowedPassthrough;
        if (first_eval) {
            LogMessage("INFO", "process=%s REDRT_DISABLE active -> pure passthrough",
                       g_process_name_cached.c_str());
        }
        return;
    }

    // Priority 2: REDRT_AUDIT=1 (strict read-only passthrough; overrides ANY profile!)
    if (IsEnvFlagEnabled(GetEnvWithLegacyFallback("REDRT_AUDIT", "RDNA4_RT_AUDIT"))) {
        g_runtime_mode = LayerRuntimeMode::kAuditReadOnlyPassthrough;
        g_audit_enabled = true;
        g_guard_decision = GuardDecision{};
        g_guard_decision.status = GuardStatus::kAllowedPassthrough;
        if (first_eval) {
            LogMessage("INFO",
                       "process=%s REDRT_AUDIT=1 active -> strict read-only passthrough "
                       "(0 overrides, audit_file=%s)",
                       g_process_name_cached.c_str(),
                       GetResolvedAuditFilePath().c_str());
        }
        return;
    }

    // Optional REDRT_DUMP_SHADERS=1 emits identical JSONL records alongside normal operation.
    if (IsEnvFlagEnabled(GetEnvWithLegacyFallback("REDRT_DUMP_SHADERS", "RDNA4_RT_DUMP_SHADERS"))) {
        g_dump_enabled = true;
    }

    // Priority 4: Explicit REDRT_PROFILE=<path> (ZERO fallback on error or mismatch!)
    const std::string explicit_profile_path =
        GetEnvWithLegacyFallback("REDRT_PROFILE", "RDNA4_RT_PROFILE");
    if (!explicit_profile_path.empty()) {
        g_explicit_profile_env_was_set = true;
        const ProfileLoadResult loaded = LoadProfileFromFile(explicit_profile_path);
        if (!loaded.ok) {
            g_runtime_mode = LayerRuntimeMode::kExplicitProfileError;
            g_guard_decision = GuardDecision{};
            g_guard_decision.status = GuardStatus::kAllowedPassthrough;
            GetHitCounters().profile_explicit_load_errors.fetch_add(1, std::memory_order_relaxed);
            LogMessage("WARN",
                       "process=%s explicit REDRT_PROFILE failed (%s) -> safe full passthrough "
                       "(ZERO fallback to builtin rules)",
                       g_process_name_cached.c_str(), loaded.error.c_str());
            return;
        }

        const std::vector<ProfileMatchRule> single_rule = {loaded.profile.match_rule};
        g_guard_decision = EvaluateProcessGuard(snap, single_rule);
        if (g_guard_decision.status == GuardStatus::kProfileMatched && loaded.profile.enabled) {
            g_active_profile =
                std::make_shared<Wave32Profile>(ConvertLoadedProfileToWave32Profile(loaded.profile));
            g_matched_profiles = {g_active_profile};
            g_runtime_mode = LayerRuntimeMode::kActiveProfile;
            LogMessage("INFO",
                       "process=%s matched explicit TOML profile=%s (path=%s, backend=%s, "
                       "report_subgroup_size_32=%d, shader_overrides=%zu)",
                       g_process_name_cached.c_str(),
                       g_active_profile->profile_id.c_str(),
                       explicit_profile_path.c_str(),
                       g_active_profile->backend.c_str(),
                       g_active_profile->report_subgroup_size_32 ? 1 : 0,
                       g_active_profile->shader_overrides.size());
        } else {
            g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
            LogMessage("INFO",
                       "process=%s explicit REDRT_PROFILE=%s did not match or disabled -> "
                       "safe passthrough (ZERO fallback to builtin rules)",
                       g_process_name_cached.c_str(),
                       loaded.profile.profile_id.c_str());
        }
        return;
    }

    // Unit-test hook (only consulted when DISABLE / AUDIT / explicit RDNA4_RT_PROFILE are not set).
    if (g_test_profile_override.has_value()) {
        g_guard_decision = GuardDecision{};
        g_guard_decision.status = GuardStatus::kProfileMatched;
        g_guard_decision.matched_profile_id = g_test_profile_override->profile_id;
        g_active_profile = std::make_shared<Wave32Profile>(*g_test_profile_override);
        g_matched_profiles = {g_active_profile};
        g_runtime_mode = LayerRuntimeMode::kActiveProfile;
        return;
    }

    // Priority 5: Auto-discovered co-located *.toml (NEVER *.example.toml!) + builtin profiles.
    std::vector<Wave32Profile> profiles;
    const std::string colocated_dir = FindColocatedProfileDirectory();
    if (!colocated_dir.empty()) {
        std::vector<std::string> warnings;
        const auto discovered = DiscoverProfilesInDirectory(colocated_dir, &warnings);
        for (const auto& w : warnings) {
            LogMessage("WARN", "auto-discovery skipped invalid profile: %s", w.c_str());
        }
        for (const auto& lp : discovered) {
            if (lp.enabled) {
                profiles.push_back(ConvertLoadedProfileToWave32Profile(lp));
            }
        }
    }
    const auto builtins = BuildActivePhase1Profiles();
    for (const auto& bp : builtins) {
        profiles.push_back(bp);
    }

    // Keep every matching profile (e.g., Adrenalin + Mesa RADV variants with different
    // driver_family ranges) so the driver-compatible one is picked after caps are probed.
    std::vector<std::shared_ptr<const Wave32Profile>> matched_profiles;
    for (const auto& p : profiles) {
        if (!p.enabled) {
            continue;
        }
        const GuardDecision gd = EvaluateProcessGuard(snap, {p.match_rule});
        if (gd.status == GuardStatus::kProfileMatched &&
            gd.matched_profile_id == p.profile_id) {
            matched_profiles.push_back(std::make_shared<Wave32Profile>(p));
        }
    }
    if (!matched_profiles.empty()) {
        g_matched_profiles = std::move(matched_profiles);
        g_active_profile = g_matched_profiles.front();
        g_runtime_mode = LayerRuntimeMode::kActiveProfile;
        g_guard_decision = GuardDecision{};
        g_guard_decision.status = GuardStatus::kProfileMatched;
        g_guard_decision.matched_profile_id = g_active_profile->profile_id;
    }

    if (g_active_profile) {
        LogMessage("INFO",
                   "process=%s matched profile=%s (candidates=%zu, external=%d, report_subgroup_size_32=%d, "
                   "shader_overrides=%zu, target_entry=%s, loaded_modules=%zu)",
                   g_process_name_cached.c_str(),
                   g_active_profile->profile_id.c_str(),
                   g_matched_profiles.size(),
                   g_active_profile->is_external_toml ? 1 : 0,
                   g_active_profile->report_subgroup_size_32 ? 1 : 0,
                   g_active_profile->shader_overrides.size(),
                   g_active_profile->target_entry_point.c_str(),
                   snap.loaded_modules.size());
    } else {
        g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
        if (first_eval) {
            LogMessage("INFO",
                       "process=%s initialized (Phase 2 v0.2.1 default safe passthrough, loaded_modules=%zu)",
                       g_process_name_cached.c_str(),
                       snap.loaded_modules.size());
        }
    }
}

bool LookupInstanceDispatch(const void* handle, InstanceDispatch& out) noexcept {
    void* key = GetDispatchKey(handle);
    if (!key) {
        return false;
    }
    ReadGuard guard(g_dispatch_lock);
    auto it = g_instance_dispatch.find(key);
    if (it == g_instance_dispatch.end()) {
        return false;
    }
    out = it->second;
    return true;
}

bool LookupDeviceDispatch(const void* handle, DeviceDispatch& out) noexcept {
    void* key = GetDispatchKey(handle);
    if (!key) {
        return false;
    }
    ReadGuard guard(g_dispatch_lock);
    auto it = g_device_dispatch.find(key);
    if (it == g_device_dispatch.end()) {
        return false;
    }
    out = it->second;
    return true;
}

PhysDevCaps ProbeAndCachePhysicalDeviceCaps(const InstanceDispatch& inst_table,
                                            VkPhysicalDevice phys) {
    const PhysDevKey key = MakePhysKey(inst_table.instance, phys);
    {
        ReadGuard guard(g_phys_state_lock);
        auto it = g_phys_records.find(key);
        if (it != g_phys_records.end() && it->second.caps_probed) {
            return it->second.caps;
        }
    }

    PhysDevCaps caps{};
    const uint32_t app_ver =
        (inst_table.app_api_version == 0) ? VK_API_VERSION_1_0 : inst_table.app_api_version;

    // Only call core 1.1 Properties2/Features2 on Vulkan >= 1.1 instances; on 1.0 instances,
    // use KHR entrypoints only so we never violate Vulkan 1.0 dispatch or extension contracts.
    const bool app_ge_11 = (VK_API_VERSION_MAJOR(app_ver) > 1u) ||
                           (VK_API_VERSION_MAJOR(app_ver) == 1u &&
                            VK_API_VERSION_MINOR(app_ver) >= 1u);
    PFN_vkGetPhysicalDeviceProperties2 props2_fn =
        app_ge_11
            ? (inst_table.GetPhysicalDeviceProperties2
                   ? inst_table.GetPhysicalDeviceProperties2
                   : inst_table.GetPhysicalDeviceProperties2KHR)
            : inst_table.GetPhysicalDeviceProperties2KHR;
    PFN_vkGetPhysicalDeviceFeatures2 feats2_fn =
        app_ge_11
            ? (inst_table.GetPhysicalDeviceFeatures2
                   ? inst_table.GetPhysicalDeviceFeatures2
                   : inst_table.GetPhysicalDeviceFeatures2KHR)
            : inst_table.GetPhysicalDeviceFeatures2KHR;

    // 1. Obtain physical device real apiVersion (never checks vendorID!).
    if (inst_table.GetPhysicalDeviceProperties) {
        VkPhysicalDeviceProperties base_props{};
        inst_table.GetPhysicalDeviceProperties(phys, &base_props);
        caps.phys_api_version =
            (base_props.apiVersion == 0) ? VK_API_VERSION_1_0 : base_props.apiVersion;
    } else if (props2_fn) {
        VkPhysicalDeviceProperties2 base_p2{};
        base_p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2_fn(phys, &base_p2);
        caps.phys_api_version = (base_p2.properties.apiVersion == 0)
                                    ? VK_API_VERSION_1_0
                                    : base_p2.properties.apiVersion;
    }

    caps.effective_api_version = ComputeEffectiveApiVersion(app_ver, caps.phys_api_version);

    // 2. Check physical device extensions needed for capability queries.
    bool has_driver_properties_ext = false;
    if (inst_table.EnumerateDeviceExtensionProperties) {
        uint32_t ext_count = 0;
        if (inst_table.EnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, nullptr) ==
                VK_SUCCESS &&
            ext_count > 0) {
            std::vector<VkExtensionProperties> exts(ext_count);
            if (inst_table.EnumerateDeviceExtensionProperties(phys, nullptr, &ext_count,
                                                              exts.data()) == VK_SUCCESS) {
                for (uint32_t i = 0; i < ext_count; ++i) {
                    if (std::strcmp(exts[i].extensionName,
                                    VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME) == 0) {
                        caps.has_subgroup_size_control_ext = true;
                    } else if (std::strcmp(exts[i].extensionName,
                                           VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME) == 0) {
                        has_driver_properties_ext = true;
                    }
                }
            }
        }
    }

    const bool phys_supports_ssc_struct =
        IsApiVersionAtLeast13(caps.effective_api_version) || caps.has_subgroup_size_control_ext;
    const bool eff_ge_11 = (VK_API_VERSION_MAJOR(caps.effective_api_version) > 1u) ||
                           (VK_API_VERSION_MAJOR(caps.effective_api_version) == 1u &&
                            VK_API_VERSION_MINOR(caps.effective_api_version) >= 1u);

    // 3. Query real subgroup & subgroup size control properties directly from downstream.
    if (props2_fn && (eff_ge_11 || inst_table.GetPhysicalDeviceProperties2KHR != nullptr)) {
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;

        VkPhysicalDeviceSubgroupProperties sg_props{};
        sg_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;

        VkPhysicalDeviceSubgroupSizeControlProperties ssc_props{};
        ssc_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES;
        VkPhysicalDeviceDriverProperties driver_props{};
        driver_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;

        if (eff_ge_11) {
            p2.pNext = &sg_props;
            if (phys_supports_ssc_struct) {
                sg_props.pNext = &ssc_props;
            }
        } else if (phys_supports_ssc_struct) {
            p2.pNext = &ssc_props;
        }

        if (caps.effective_api_version >= VK_API_VERSION_1_2 || has_driver_properties_ext) {
            driver_props.pNext = p2.pNext;
            p2.pNext = &driver_props;
        }
        props2_fn(phys, &p2);
        ReadVulkanDriverVersion(driver_props, caps);
        if (p2.properties.apiVersion != 0) {
            caps.phys_api_version = p2.properties.apiVersion;
            caps.effective_api_version = ComputeEffectiveApiVersion(app_ver, caps.phys_api_version);
        }
        caps.real_subgroup_size = sg_props.subgroupSize;
        if (phys_supports_ssc_struct) {
            caps.min_subgroup_size = ssc_props.minSubgroupSize;
            caps.max_subgroup_size = ssc_props.maxSubgroupSize;
            caps.max_compute_workgroup_subgroups = ssc_props.maxComputeWorkgroupSubgroups;
            caps.required_subgroup_size_stages = ssc_props.requiredSubgroupSizeStages;
        }
    }

    // 4. Query real subgroup size control features directly from downstream.
    if (feats2_fn && phys_supports_ssc_struct &&
        (eff_ge_11 || inst_table.GetPhysicalDeviceFeatures2KHR != nullptr)) {
        VkPhysicalDeviceSubgroupSizeControlFeatures ssc_feats{};
        ssc_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2.pNext = &ssc_feats;
        feats2_fn(phys, &f2);
        caps.subgroup_size_control = (ssc_feats.subgroupSizeControl == VK_TRUE);
        caps.compute_full_subgroups = (ssc_feats.computeFullSubgroups == VK_TRUE);
    }

    caps.wave32_eligible = IsPhysDevWave32Eligible(caps);

    {
        WriteGuard guard(g_phys_state_lock);
        auto& rec = g_phys_records[key];
        rec.caps = caps;
        rec.caps_probed = true;
    }
    return caps;
}

bool TryPromiseWave32(VkInstance inst, VkPhysicalDevice phys, bool& first_time) noexcept {
    const PhysDevKey key = MakePhysKey(inst, phys);
    WriteGuard guard(g_phys_state_lock);
    auto& rec = g_phys_records[key];
    if (rec.unpromised_device_created || rec.unpromised_creates_in_flight != 0) {
        return false;
    }
    first_time = !rec.promised_wave32;
    rec.promised_wave32 = true;
    return true;
}

bool BeginPhysicalDeviceCreate(VkInstance inst, VkPhysicalDevice phys) noexcept {
    WriteGuard guard(g_phys_state_lock);
    auto& rec = g_phys_records[MakePhysKey(inst, phys)];
    if (rec.promised_wave32) {
        return true;
    }
    ++rec.unpromised_creates_in_flight;
    return false;
}

void FinishUnpromisedDeviceCreate(VkInstance inst, VkPhysicalDevice phys, bool had_promise,
                                  bool created) noexcept {
    WriteGuard guard(g_phys_state_lock);
    auto& rec = g_phys_records.at(MakePhysKey(inst, phys));
    if (!had_promise) {
        --rec.unpromised_creates_in_flight;
    }
    if (created) {
        rec.promised_wave32 = false;
        rec.unpromised_device_created = true;
    }
}

bool IsPhysPromisedWave32(VkInstance inst, VkPhysicalDevice phys) noexcept {
    const PhysDevKey key = MakePhysKey(inst, phys);
    ReadGuard guard(g_phys_state_lock);
    auto it = g_phys_records.find(key);
    return it != g_phys_records.end() && it->second.promised_wave32;
}

void ErasePhysRecordsForInstance(VkInstance inst) noexcept {
    const uintptr_t inst_val = reinterpret_cast<uintptr_t>(inst);
    WriteGuard guard(g_phys_state_lock);
    for (auto it = g_phys_records.begin(); it != g_phys_records.end();) {
        if (it->first.instance == inst_val) {
            it = g_phys_records.erase(it);
        } else {
            ++it;
        }
    }
}

VkLayerInstanceCreateInfo* FindInstanceLayerLinkInfo(const VkInstanceCreateInfo* pCreateInfo) noexcept {
    if (!pCreateInfo) {
        return nullptr;
    }
    auto* cur = const_cast<VkLayerInstanceCreateInfo*>(
        static_cast<const VkLayerInstanceCreateInfo*>(pCreateInfo->pNext));
    while (cur != nullptr) {
        if (cur->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
            cur->function == VK_LAYER_LINK_INFO) {
            return cur;
        }
        cur = const_cast<VkLayerInstanceCreateInfo*>(
            static_cast<const VkLayerInstanceCreateInfo*>(cur->pNext));
    }
    return nullptr;
}

VkLayerDeviceCreateInfo* FindDeviceLayerLinkInfo(const VkDeviceCreateInfo* pCreateInfo) noexcept {
    if (!pCreateInfo) {
        return nullptr;
    }
    auto* cur = const_cast<VkLayerDeviceCreateInfo*>(
        static_cast<const VkLayerDeviceCreateInfo*>(pCreateInfo->pNext));
    while (cur != nullptr) {
        if (cur->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
            cur->function == VK_LAYER_LINK_INFO) {
            return cur;
        }
        cur = const_cast<VkLayerDeviceCreateInfo*>(
            static_cast<const VkLayerDeviceCreateInfo*>(cur->pNext));
    }
    return nullptr;
}

VkLayerProperties BuildSelfLayerProperties() noexcept {
    VkLayerProperties props{};
    std::strncpy(props.layerName, kLayerName, VK_MAX_EXTENSION_NAME_SIZE - 1);
    props.specVersion = kLayerSpecVersion;
    props.implementationVersion = kLayerImplVersion;
    std::strncpy(props.description, kLayerDescription, VK_MAX_DESCRIPTION_SIZE - 1);
    return props;
}

void HandleGetPhysicalDeviceProperties2PostDownstream(const InstanceDispatch& table,
                                                      VkPhysicalDevice physicalDevice,
                                                      VkPhysicalDeviceProperties2* pProperties) {
    if (!pProperties || !pProperties->pNext) {
        return;
    }
    const auto initial_profile = GetRuntimePolicy().profile;
    if (!initial_profile || !initial_profile->enabled) {
        return;
    }

    // Locate BOTH VkPhysicalDeviceSubgroupProperties AND VkPhysicalDeviceVulkan11Properties
    // so they are always rewritten consistently (never split!).
    VkPhysicalDeviceSubgroupProperties* sg_props = nullptr;
    VkPhysicalDeviceVulkan11Properties* vk11_props = nullptr;
    {
        std::unordered_set<const void*> seen;
        auto* cur = static_cast<VkBaseOutStructure*>(pProperties->pNext);
        size_t steps = 0;
        while (cur != nullptr && steps < kMaxPropsPNextWalk) {
            if (!seen.insert(cur).second) {
                break;
            }
            if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
                sg_props = reinterpret_cast<VkPhysicalDeviceSubgroupProperties*>(cur);
            } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES) {
                vk11_props = reinterpret_cast<VkPhysicalDeviceVulkan11Properties*>(cur);
            }
            cur = cur->pNext;
            ++steps;
        }
    }

    if (!sg_props && !vk11_props) {
        return;
    }

    const PhysDevCaps caps = ProbeAndCachePhysicalDeviceCaps(table, physicalDevice);
    if (!caps.wave32_eligible) {
        return;
    }
    const auto profile = ResolveDriverCompatibleProfile(table.instance, physicalDevice, caps);
    if (!profile || !profile->enabled || !profile->report_subgroup_size_32) {
        return;
    }
    bool first_time = false;
    if (!TryPromiseWave32(table.instance, physicalDevice, first_time)) {
        return;
    }

    if (sg_props) {
        sg_props->subgroupSize = profile->required_subgroup_size;
    }
    if (vk11_props) {
        vk11_props->subgroupSize = profile->required_subgroup_size;
    }

    GetHitCounters().subgroup_size_spoof_hits.fetch_add(1, std::memory_order_relaxed);
    if (first_time) {
        LogMessage("INFO",
                   "phys_promised_wave32=true (instance=%p, phys=%p, profile=%s, real_sg=%u -> %u, "
                   "eff_api=%u.%u.%u, min=%u, max=%u, max_wg_sg=%u, has_ext=%d)",
                   static_cast<void*>(table.instance),
                   static_cast<void*>(physicalDevice),
                   profile->profile_id.c_str(),
                   caps.real_subgroup_size,
                   profile->required_subgroup_size,
                   VK_API_VERSION_MAJOR(caps.effective_api_version),
                   VK_API_VERSION_MINOR(caps.effective_api_version),
                   VK_API_VERSION_PATCH(caps.effective_api_version),
                   caps.min_subgroup_size,
                   caps.max_subgroup_size,
                   caps.max_compute_workgroup_subgroups,
                   caps.has_subgroup_size_control_ext ? 1 : 0);
    }
}

// -----------------------------------------------------------------------------
// Intercepted Instance / PhysicalDevice functions
// -----------------------------------------------------------------------------

VKAPI_ATTR VkResult VKAPI_CALL LayerCreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                                                   const VkAllocationCallbacks* pAllocator,
                                                   VkInstance* pInstance) {
    SetObservedVulkanAppInfo(pCreateInfo);
    EnsureProcessGuardEvaluated(/*allow_reeval_if_unmatched=*/true);
    GetHitCounters().create_instance_calls.fetch_add(1, std::memory_order_relaxed);

    VkLayerInstanceCreateInfo* link_info = FindInstanceLayerLinkInfo(pCreateInfo);
    if (!link_info || !link_info->u.pLayerInfo) {
        LogMessage("ERROR", "vkCreateInstance missing VK_LAYER_LINK_INFO");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = link_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_GetPhysicalDeviceProcAddr next_gpdpa =
        link_info->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;

    // Advance layer link pointer before calling down the chain.
    link_info->u.pLayerInfo = link_info->u.pLayerInfo->pNext;

    if (!next_gipa) {
        LogMessage("ERROR", "vkCreateInstance next pfnNextGetInstanceProcAddr is null");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    auto next_create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!next_create_instance) {
        LogMessage("ERROR", "vkCreateInstance could not resolve downstream vkCreateInstance");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    const VkResult res = next_create_instance(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS || !pInstance || *pInstance == VK_NULL_HANDLE) {
        LogMessage("WARN", "vkCreateInstance downstream returned VkResult=%d", static_cast<int>(res));
        return res;
    }

    uint32_t app_api_version = VK_API_VERSION_1_0;
    if (pCreateInfo && pCreateInfo->pApplicationInfo &&
        pCreateInfo->pApplicationInfo->apiVersion != 0) {
        app_api_version = pCreateInfo->pApplicationInfo->apiVersion;
    }

    VkInstance inst = *pInstance;
    InstanceDispatch table{};
    table.instance = inst;
    table.app_api_version = app_api_version;
    table.GetInstanceProcAddr = next_gipa;
    table.GetPhysicalDeviceProcAddr = next_gpdpa;
    table.DestroyInstance =
        reinterpret_cast<PFN_vkDestroyInstance>(next_gipa(inst, "vkDestroyInstance"));
    table.EnumerateDeviceExtensionProperties =
        reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            next_gipa(inst, "vkEnumerateDeviceExtensionProperties"));
    table.GetPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        next_gipa(inst, "vkGetPhysicalDeviceProperties"));
    table.GetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        next_gipa(inst, "vkGetPhysicalDeviceProperties2"));
    table.GetPhysicalDeviceProperties2KHR = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        next_gipa(inst, "vkGetPhysicalDeviceProperties2KHR"));
    table.GetPhysicalDeviceFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
        next_gipa(inst, "vkGetPhysicalDeviceFeatures"));
    table.GetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        next_gipa(inst, "vkGetPhysicalDeviceFeatures2"));
    table.GetPhysicalDeviceFeatures2KHR = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        next_gipa(inst, "vkGetPhysicalDeviceFeatures2KHR"));
    table.GetPhysicalDeviceFormatProperties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            next_gipa(inst, "vkGetPhysicalDeviceFormatProperties"));
    const char* image_format_query = app_api_version >= VK_API_VERSION_1_1
        ? "vkGetPhysicalDeviceImageFormatProperties2"
        : "vkGetPhysicalDeviceImageFormatProperties2KHR";
    table.GetPhysicalDeviceImageFormatProperties2 =
        reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
            next_gipa(inst, image_format_query));

    {
        WriteGuard guard(g_dispatch_lock);
        g_instance_dispatch[GetDispatchKey(inst)] = table;
    }

    const char* log_engine = (pCreateInfo && pCreateInfo->pApplicationInfo &&
                              pCreateInfo->pApplicationInfo->pEngineName)
                                 ? pCreateInfo->pApplicationInfo->pEngineName
                                 : "";
    LogMessage("INFO",
               "vkCreateInstance succeeded (instance=%p, dispatch_key=%p, app_api=%u.%u.%u, vk_engine=%s)",
               static_cast<void*>(inst), GetDispatchKey(inst),
               VK_API_VERSION_MAJOR(app_api_version),
               VK_API_VERSION_MINOR(app_api_version),
               VK_API_VERSION_PATCH(app_api_version),
               log_engine);
    return res;
}

VKAPI_ATTR void VKAPI_CALL LayerDestroyInstance(VkInstance instance,
                                                const VkAllocationCallbacks* pAllocator) {
    if (instance == VK_NULL_HANDLE) {
        return;
    }
    GetHitCounters().destroy_instance_calls.fetch_add(1, std::memory_order_relaxed);
    ErasePhysRecordsForInstance(instance);

    PFN_vkDestroyInstance next_destroy = nullptr;
    {
        WriteGuard guard(g_dispatch_lock);
        auto it = g_instance_dispatch.find(GetDispatchKey(instance));
        if (it != g_instance_dispatch.end()) {
            next_destroy = it->second.DestroyInstance;
            g_instance_dispatch.erase(it);
        }
        for (auto dev = g_device_dispatch.begin(); dev != g_device_dispatch.end();) {
            if (dev->second.instance == instance) {
                g_shader_table.RemoveDevice(dev->second.device);
                dev = g_device_dispatch.erase(dev);
            } else {
                ++dev;
            }
        }
    }

    if (next_destroy) {
        next_destroy(instance, pAllocator);
    }
    if (IsDiagTelemetryActive()) {
        bool has_device_meta = false;
        {
            ReadGuard guard(g_diag_meta_lock);
            has_device_meta = g_last_diag_device_meta.populated;
        }
        if (has_device_meta) {
            FlushVkDiagSummaryJson();
        }
    }
    LogHitSummary("vkDestroyInstance");
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceProperties(VkPhysicalDevice physicalDevice,
                                                            VkPhysicalDeviceProperties* pProperties) {
    GetHitCounters().get_phys_dev_props_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceProperties) {
        table.GetPhysicalDeviceProperties(physicalDevice, pProperties);
    }
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceProperties2(
    VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties2* pProperties) {
    GetHitCounters().get_phys_dev_props2_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceProperties2) {
        table.GetPhysicalDeviceProperties2(physicalDevice, pProperties);
        HandleGetPhysicalDeviceProperties2PostDownstream(table, physicalDevice, pProperties);
    }
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceProperties2KHR(
    VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties2* pProperties) {
    GetHitCounters().get_phys_dev_props2_khr_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceProperties2KHR) {
        table.GetPhysicalDeviceProperties2KHR(physicalDevice, pProperties);
        HandleGetPhysicalDeviceProperties2PostDownstream(table, physicalDevice, pProperties);
    }
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceFeatures(VkPhysicalDevice physicalDevice,
                                                          VkPhysicalDeviceFeatures* pFeatures) {
    GetHitCounters().get_phys_dev_features_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceFeatures) {
        table.GetPhysicalDeviceFeatures(physicalDevice, pFeatures);
    }
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceFeatures2(VkPhysicalDevice physicalDevice,
                                                           VkPhysicalDeviceFeatures2* pFeatures) {
    GetHitCounters().get_phys_dev_features2_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceFeatures2) {
        table.GetPhysicalDeviceFeatures2(physicalDevice, pFeatures);
    }
}

VKAPI_ATTR void VKAPI_CALL LayerGetPhysicalDeviceFeatures2KHR(
    VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures2* pFeatures) {
    GetHitCounters().get_phys_dev_features2_khr_calls.fetch_add(1, std::memory_order_relaxed);
    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) && table.GetPhysicalDeviceFeatures2KHR) {
        table.GetPhysicalDeviceFeatures2KHR(physicalDevice, pFeatures);
    }
}

// -----------------------------------------------------------------------------
// Intercepted Device functions (Phase 1 Wave32 unlock & Gate #2a contract)
// -----------------------------------------------------------------------------

VKAPI_ATTR VkResult VKAPI_CALL LayerCreateDevice(VkPhysicalDevice physicalDevice,
                                                 const VkDeviceCreateInfo* pCreateInfo,
                                                 const VkAllocationCallbacks* pAllocator,
                                                 VkDevice* pDevice) {
    GetHitCounters().create_device_calls.fetch_add(1, std::memory_order_relaxed);

    VkLayerDeviceCreateInfo* link_info = FindDeviceLayerLinkInfo(pCreateInfo);
    if (!link_info || !link_info->u.pLayerInfo) {
        LogMessage("ERROR", "vkCreateDevice missing VK_LAYER_LINK_INFO");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = link_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = link_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;

    // Advance layer link pointer BEFORE calling down the chain OR building any prefix copy.
    link_info->u.pLayerInfo = link_info->u.pLayerInfo->pNext;

    if (!next_gipa || !next_gdpa) {
        LogMessage("ERROR", "vkCreateDevice next proc addr is null");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    InstanceDispatch inst_table{};
    const bool have_inst = LookupInstanceDispatch(physicalDevice, inst_table);
    const VkInstance owning_instance = have_inst ? inst_table.instance : VK_NULL_HANDLE;

    auto next_create_device = reinterpret_cast<PFN_vkCreateDevice>(
        next_gipa(owning_instance, "vkCreateDevice"));
    if (!next_create_device) {
        LogMessage("ERROR", "vkCreateDevice could not resolve downstream vkCreateDevice");
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    const bool had_phys_promise =
        have_inst && BeginPhysicalDeviceCreate(owning_instance, physicalDevice);
    RuntimePolicy policy = GetRuntimePolicy();
    const VkDeviceCreateInfo* submitted_ci = pCreateInfo;
    DeviceCreateRewritePlan plan;
    const PhysDevCaps caps = have_inst && policy.profile && policy.profile->enabled
        ? ProbeAndCachePhysicalDeviceCaps(inst_table, physicalDevice) : PhysDevCaps{};
    if (have_inst && policy.profile && policy.profile->enabled) {
        policy.profile = ResolveDriverCompatibleProfile(owning_instance, physicalDevice, caps);
    }
    const auto& profile = policy.profile;
    bool phys_promised =
        had_phys_promise && profile && profile->enabled;
    bool used_wave32_plan = false;

    if (phys_promised) {
        plan = PrepareDeviceCreateInfoForWave32(pCreateInfo, caps, caps.effective_api_version);

        if (plan.status == DeviceCreateRewriteStatus::kUnknownPrefix) {
            phys_promised = false;
            GetHitCounters().device_wave32_passthrough_hits.fetch_add(1, std::memory_order_relaxed);
            LogMessage("WARN", "vkCreateDevice preserving unknown feature chain (phys=%p, reason=%s)",
                       static_cast<void*>(physicalDevice), plan.detail_reason.c_str());
        } else if (plan.status != DeviceCreateRewriteStatus::kIdempotentNoCopy &&
                   plan.status != DeviceCreateRewriteStatus::kModified) {
            // Gate #2a §1.4.1 broken-promise contract:
            // NEVER silently passthrough a non-Wave32 device when phys_promised_wave32 == true!
            RecordBrokenPromiseDiagnostic("vkCreateDevice",
                                          static_cast<int>(VK_ERROR_INITIALIZATION_FAILED),
                                          profile->profile_id.c_str(),
                                          plan.detail_reason.c_str());
            return VK_ERROR_INITIALIZATION_FAILED;
        } else {
            submitted_ci = &plan.modified_ci;
            used_wave32_plan = true;
        }
    } else if (have_inst && profile && profile->enabled &&
               !profile->report_subgroup_size_32) {
        // Non-promised opt-in profile (e.g., future SHA-256 override without spoof):
        // best-effort safe passthrough on conflict (NEVER triggers FATAL_PROMISE_BROKEN).
        if (IsDriverInProfileRange(*profile, caps) &&
            caps.subgroup_size_control && caps.compute_full_subgroups) {
            plan = PrepareDeviceCreateInfoForWave32(pCreateInfo, caps, caps.effective_api_version);
            if (plan.status == DeviceCreateRewriteStatus::kIdempotentNoCopy ||
                plan.status == DeviceCreateRewriteStatus::kModified) {
                submitted_ci = &plan.modified_ci;
                used_wave32_plan = true;
            } else {
                GetHitCounters().device_wave32_passthrough_hits.fetch_add(1, std::memory_order_relaxed);
                LogMessage("WARN",
                           "vkCreateDevice non-promised safe passthrough (phys=%p, reason=%s)",
                           static_cast<void*>(physicalDevice), plan.detail_reason.c_str());
            }
        }
    }

    const VkResult res = next_create_device(physicalDevice, submitted_ci, pAllocator, pDevice);
    const bool created = res == VK_SUCCESS && pDevice && *pDevice != VK_NULL_HANDLE;
    if (have_inst && !phys_promised) {
        FinishUnpromisedDeviceCreate(owning_instance, physicalDevice, had_phys_promise, created);
    }
    if (!created) {
        // Gate #2a §1.2 & §5.2: NEVER record device state on downstream failure (allows OpenRR
        // rr_pe_vkdevice.cpp first enhanced attempt failure + raw-info retry cleanly).
        LogMessage("WARN", "vkCreateDevice downstream returned VkResult=%d (phys=%p, promised=%d)",
                   static_cast<int>(res), static_cast<void*>(physicalDevice),
                   phys_promised ? 1 : 0);
        return res;
    }

    bool enabled_ssc = false;
    bool enabled_full = false;
    InspectSubmittedDeviceFeatures(submitted_ci, enabled_ssc, enabled_full);

    VkDevice dev = *pDevice;
    DeviceDispatch dev_table{};
    dev_table.device = dev;
    dev_table.instance = owning_instance;
    dev_table.policy = policy;
    dev_table.physical_device = physicalDevice;
    dev_table.GetDeviceProcAddr = next_gdpa;
    dev_table.GetPhysicalDeviceFormatProperties =
        have_inst ? inst_table.GetPhysicalDeviceFormatProperties : nullptr;
    dev_table.GetPhysicalDeviceImageFormatProperties2 =
        have_inst ? inst_table.GetPhysicalDeviceImageFormatProperties2 : nullptr;
    dev_table.DestroyDevice =
        reinterpret_cast<PFN_vkDestroyDevice>(next_gdpa(dev, "vkDestroyDevice"));
    dev_table.CreateImage =
        reinterpret_cast<PFN_vkCreateImage>(next_gdpa(dev, "vkCreateImage"));
    dev_table.CreateShaderModule =
        reinterpret_cast<PFN_vkCreateShaderModule>(next_gdpa(dev, "vkCreateShaderModule"));
    dev_table.DestroyShaderModule =
        reinterpret_cast<PFN_vkDestroyShaderModule>(next_gdpa(dev, "vkDestroyShaderModule"));
    dev_table.CreateComputePipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(
        next_gdpa(dev, "vkCreateComputePipelines"));
    dev_table.DestroyPipeline =
        reinterpret_cast<PFN_vkDestroyPipeline>(next_gdpa(dev, "vkDestroyPipeline"));
    if (IsDiagTelemetryActive()) {
        dev_table.CreateRayTracingPipelinesKHR =
            reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(
                next_gdpa(dev, "vkCreateRayTracingPipelinesKHR"));
        dev_table.CmdBuildAccelerationStructuresKHR =
            reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
                next_gdpa(dev, "vkCmdBuildAccelerationStructuresKHR"));
        dev_table.CmdBuildAccelerationStructuresIndirectKHR =
            reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresIndirectKHR>(
                next_gdpa(dev, "vkCmdBuildAccelerationStructuresIndirectKHR"));
        dev_table.CmdTraceRaysKHR =
            reinterpret_cast<PFN_vkCmdTraceRaysKHR>(next_gdpa(dev, "vkCmdTraceRaysKHR"));
        dev_table.CmdTraceRaysIndirectKHR =
            reinterpret_cast<PFN_vkCmdTraceRaysIndirectKHR>(
                next_gdpa(dev, "vkCmdTraceRaysIndirectKHR"));

        VkDiagDeviceMeta meta{};
        meta.populated = true;
        if (have_inst && inst_table.GetPhysicalDeviceProperties) {
            VkPhysicalDeviceProperties props{};
            inst_table.GetPhysicalDeviceProperties(physicalDevice, &props);
            meta.vendor_id = props.vendorID;
            meta.device_id = props.deviceID;
            meta.device_name = props.deviceName;
        }
        if (caps.real_subgroup_size != 0) {
            meta.subgroup_size = caps.real_subgroup_size;
        } else if (have_inst) {
            meta.subgroup_size =
                ProbeAndCachePhysicalDeviceCaps(inst_table, physicalDevice).real_subgroup_size;
        }
        if (submitted_ci && submitted_ci->enabledExtensionCount > 0 &&
            submitted_ci->ppEnabledExtensionNames) {
            static constexpr const char* kTrackedRtExts[] = {
                "VK_KHR_acceleration_structure",
                "VK_KHR_ray_tracing_pipeline",
                "VK_KHR_ray_query",
                "VK_EXT_opacity_micromap",
                "VK_NV_ray_tracing_invocation_reorder",
            };
            for (uint32_t i = 0; i < submitted_ci->enabledExtensionCount; ++i) {
                const char* ext_name = submitted_ci->ppEnabledExtensionNames[i];
                if (!ext_name) {
                    continue;
                }
                for (const char* tracked : kTrackedRtExts) {
                    if (std::strcmp(ext_name, tracked) == 0) {
                        meta.rt_extensions.emplace_back(ext_name);
                        break;
                    }
                }
            }
        }
        {
            WriteGuard guard(g_diag_meta_lock);
            g_last_diag_device_meta = std::move(meta);
        }
    }
    dev_table.wave32.device_promised_wave32 = phys_promised;
    dev_table.wave32.enabled_subgroup_size_control = enabled_ssc;
    dev_table.wave32.enabled_compute_full_subgroups = enabled_full;
    dev_table.wave32.phys_caps = caps;

    g_any_vk_device_created.store(true, std::memory_order_release);
    {
        WriteGuard guard(g_dispatch_lock);
        g_device_dispatch[GetDispatchKey(dev)] = dev_table;
    }

    if (IsDiagTelemetryActive()) {
        FlushVkDiagSummaryJson();
    }

    if (used_wave32_plan) {
        GetHitCounters().device_wave32_enabled_hits.fetch_add(1, std::memory_order_relaxed);
        if (plan.status == DeviceCreateRewriteStatus::kIdempotentNoCopy) {
            GetHitCounters().device_wave32_idempotent_hits.fetch_add(1, std::memory_order_relaxed);
        }
    }

    LogMessage("INFO",
               "vkCreateDevice succeeded (device=%p, phys=%p, dispatch_key=%p, promised=%d, "
               "ssc=%d, full_sg=%d, detail=%s)",
               static_cast<void*>(dev),
               static_cast<void*>(physicalDevice),
               GetDispatchKey(dev),
               phys_promised ? 1 : 0,
               enabled_ssc ? 1 : 0,
               enabled_full ? 1 : 0,
               used_wave32_plan ? plan.detail_reason.c_str() : "passthrough");
    return res;
}

VKAPI_ATTR void VKAPI_CALL LayerDestroyDevice(VkDevice device,
                                              const VkAllocationCallbacks* pAllocator) {
    if (device == VK_NULL_HANDLE) {
        return;
    }
    GetHitCounters().destroy_device_calls.fetch_add(1, std::memory_order_relaxed);

    if (IsDiagTelemetryActive()) {
        FlushVkDiagSummaryJson();
    }
    g_shader_table.RemoveDevice(device);

    PFN_vkDestroyDevice next_destroy = nullptr;
    {
        WriteGuard guard(g_dispatch_lock);
        auto it = g_device_dispatch.find(GetDispatchKey(device));
        if (it != g_device_dispatch.end()) {
            next_destroy = it->second.DestroyDevice;
            g_device_dispatch.erase(it);
        }
    }

    if (next_destroy) {
        next_destroy(device, pAllocator);
    }
    LogHitSummary("vkDestroyDevice");
}

VKAPI_ATTR VkResult VKAPI_CALL LayerCreateImage(VkDevice device,
                                                const VkImageCreateInfo* pCreateInfo,
                                                const VkAllocationCallbacks* pAllocator,
                                                VkImage* pImage) {
    GetHitCounters().create_image_calls.fetch_add(1, std::memory_order_relaxed);
    DeviceDispatch table{};
    if (!LookupDeviceDispatch(device, table) || !table.CreateImage) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    const auto& profile = table.policy.profile;
    if (profile &&
        ShouldAddMipgenColorAttachmentUsage(*profile, pCreateInfo,
                                            table.GetPhysicalDeviceFormatProperties,
                                            table.GetPhysicalDeviceImageFormatProperties2,
                                            table.physical_device)) {
        VkImageCreateInfo modified = *pCreateInfo;
        modified.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const VkResult mod_res = table.CreateImage(device, &modified, pAllocator, pImage);
        if (mod_res == VK_SUCCESS) {
            const uint64_t hit =
                GetHitCounters().image_mipgen_color_attach_hits.fetch_add(
                    1, std::memory_order_relaxed) +
                1u;
            if (hit <= 8u || (hit % 100u) == 0u) {
                LogMessage("INFO",
                           "vkCreateImage added COLOR_ATTACHMENT_BIT for dxvk-remix mipgen "
                           "(hit=%llu, format=%d, extent=%ux%u, mips=%u, usage=0x%x->0x%x, profile=%s)",
                           static_cast<unsigned long long>(hit),
                           static_cast<int>(pCreateInfo->format),
                           pCreateInfo->extent.width,
                           pCreateInfo->extent.height,
                           pCreateInfo->mipLevels,
                           static_cast<unsigned int>(pCreateInfo->usage),
                           static_cast<unsigned int>(modified.usage),
                           profile->profile_id.c_str());
            }
            return mod_res;
        }

        const uint64_t fb_hit =
            GetHitCounters().image_mipgen_color_attach_fallback_hits.fetch_add(
                1, std::memory_order_relaxed) +
            1u;
        if (fb_hit <= 8u || (fb_hit % 100u) == 0u) {
            LogMessage("WARN",
                       "vkCreateImage modified COLOR_ATTACHMENT_BIT failed (VkResult=%d, format=%d, "
                       "extent=%ux%u, mips=%u) -> falling back to original createInfo (fallback=%llu)",
                       static_cast<int>(mod_res),
                       static_cast<int>(pCreateInfo->format),
                       pCreateInfo->extent.width,
                       pCreateInfo->extent.height,
                       pCreateInfo->mipLevels,
                       static_cast<unsigned long long>(fb_hit));
        }
        return table.CreateImage(device, pCreateInfo, pAllocator, pImage);
    }

    return table.CreateImage(device, pCreateInfo, pAllocator, pImage);
}

VKAPI_ATTR VkResult VKAPI_CALL LayerCreateShaderModule(VkDevice device,
                                                       const VkShaderModuleCreateInfo* pCreateInfo,
                                                       const VkAllocationCallbacks* pAllocator,
                                                       VkShaderModule* pShaderModule) {
    GetHitCounters().create_shader_module_calls.fetch_add(1, std::memory_order_relaxed);
    DeviceDispatch table{};
    if (!LookupDeviceDispatch(device, table) || !table.CreateShaderModule) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    const VkResult res = table.CreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);
    const bool track_shaders = table.wave32.device_promised_wave32 ||
                               table.policy.profile ||
                               table.policy.audit_or_dump ||
                               IsDiagTelemetryActive();
    if (track_shaders && res == VK_SUCCESS && pCreateInfo && pShaderModule &&
        *pShaderModule != VK_NULL_HANDLE) {
        ShaderModuleRecord rec;
        rec.code_size_bytes = pCreateInfo->codeSize;
        rec.code_hash_fnv1a64 = ComputeFnv1a64(pCreateInfo->pCode, pCreateInfo->codeSize);
        if (pCreateInfo->pCode && pCreateInfo->codeSize >= 20 &&
            (pCreateInfo->codeSize % sizeof(uint32_t)) == 0) {
            rec.sha256_hex = ComputeSha256Hex(pCreateInfo->pCode, pCreateInfo->codeSize);
            const size_t word_count = pCreateInfo->codeSize / sizeof(uint32_t);
            rec.spirv_words.assign(pCreateInfo->pCode, pCreateInfo->pCode + word_count);
        }
        g_shader_table.RegisterModuleOnResult(res, device, *pShaderModule, std::move(rec));
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL LayerDestroyShaderModule(VkDevice device,
                                                    VkShaderModule shaderModule,
                                                    const VkAllocationCallbacks* pAllocator) {
    GetHitCounters().destroy_shader_module_calls.fetch_add(1, std::memory_order_relaxed);
    if (shaderModule != VK_NULL_HANDLE) {
        g_shader_table.RemoveModule(device, shaderModule);
    }
    DeviceDispatch table{};
    if (LookupDeviceDispatch(device, table) && table.DestroyShaderModule) {
        table.DestroyShaderModule(device, shaderModule, pAllocator);
    }
}

void InspectAndAuditPassthroughComputeSlot(VkDevice device,
                                            const VkComputePipelineCreateInfo& ci,
                                            VkPipeline pipeline_handle,
                                            VkResult batch_res,
                                            uint32_t slot_index,
                                            uint32_t batch_size,
                                            bool emit_audit_jsonl,
                                            bool collect_diag,
                                            const char* mode_label,
                                            const char* action_label) {
    AuditPipelineRecord rec;
    rec.entry_point = ci.stage.pName ? ci.stage.pName : "";
    const auto* existing_req =
        reinterpret_cast<const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*>(
            FindStructInPNextLocal(
                ci.stage.pNext,
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO));
    rec.caller_required_subgroup_size = existing_req ? existing_req->requiredSubgroupSize : 0u;
    rec.applied_required_subgroup_size = rec.caller_required_subgroup_size;

    if (emit_audit_jsonl) {
        rec.process_name = GetCachedProcessName();
        rec.spec_hash = ComputeSpecializationHashHex(ci.stage.pSpecializationInfo);
        rec.pipeline_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pipeline_handle));
        rec.pipeline_seq = g_pipeline_seq_counter.fetch_add(1, std::memory_order_relaxed) + 1;
        rec.has_pipeline_binary =
            FindStructInPNextLocal(ci.pNext, VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR) != nullptr;
        const bool stage_has_ssc_flags =
            (ci.stage.flags & (VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT |
                               VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT)) != 0;
        rec.has_subgroup_size_control = (existing_req != nullptr) || stage_has_ssc_flags;
        rec.mode = mode_label ? mode_label : "audit";
        rec.action = action_label ? action_label : "audit_passthrough";
        rec.vk_result = static_cast<int>(batch_res);
        rec.slot_index = slot_index;
        rec.batch_size = batch_size;
    }

    if (ci.stage.module != VK_NULL_HANDLE) {
        auto mod_opt = g_shader_table.FindModule(device, ci.stage.module);
        if (mod_opt.has_value()) {
            rec.sha256 = mod_opt->sha256_hex;
            rec.spirv_bytes = mod_opt->code_size_bytes;
            if (!mod_opt->spirv_words.empty()) {
                const auto scan = ScanSpirvEntryPoint(
                    mod_opt->spirv_words.data(), mod_opt->spirv_words.size(),
                    kSpvExecutionModelGLCompute, rec.entry_point.c_str(),
                    ci.stage.pSpecializationInfo);
                if (scan.valid_spirv && scan.entry_found) {
                    rec.has_ballot = scan.has_group_non_uniform_ballot;
                    rec.has_ray_query = scan.has_ray_query;
                    rec.used_builtin_workgroup_size = scan.used_builtin_workgroup_size;
                    if (scan.has_resolved_local_size) {
                        rec.local_size_resolved = true;
                        rec.local_size_x = scan.resolved_local_size_x;
                        rec.local_size_y = scan.resolved_local_size_y;
                        rec.local_size_z = scan.resolved_local_size_z;
                    }
                }
            }
        }
    }

    if (collect_diag &&
        (batch_res == VK_SUCCESS || batch_res == VK_PIPELINE_COMPILE_REQUIRED) &&
        pipeline_handle != VK_NULL_HANDLE) {
        if (rec.has_ray_query) {
            GetHitCounters().vk_rayquery_compute_pipelines.fetch_add(1, std::memory_order_relaxed);
        }
        if (rec.has_ballot && rec.applied_required_subgroup_size == 0) {
            GetHitCounters().vk_unlocked_ballot_compute_pipelines.fetch_add(
                1, std::memory_order_relaxed);
        }
    }

    if (emit_audit_jsonl) {
        WriteAuditJsonlRecord(rec);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL
LayerCreateComputePipelines(VkDevice device,
                            VkPipelineCache pipelineCache,
                            uint32_t createInfoCount,
                            const VkComputePipelineCreateInfo* pCreateInfos,
                            const VkAllocationCallbacks* pAllocator,
                            VkPipeline* pPipelines) {
    GetHitCounters().create_compute_pipelines_calls.fetch_add(1, std::memory_order_relaxed);
    DeviceDispatch table{};
    if (!LookupDeviceDispatch(device, table) || !table.CreateComputePipelines) {
        if (pPipelines) {
            for (uint32_t i = 0; i < createInfoCount; ++i) {
                pPipelines[i] = VK_NULL_HANDLE;
            }
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    if (createInfoCount == 0 || !pCreateInfos || !pPipelines) {
        return table.CreateComputePipelines(device, pipelineCache, createInfoCount,
                                            pCreateInfos, pAllocator, pPipelines);
    }

    const auto& profile = table.policy.profile;
    const bool audit_or_dump = table.policy.audit_or_dump;
    const bool audit_only = table.policy.mode == LayerRuntimeMode::kAuditReadOnlyPassthrough;
    const bool diag_active = IsDiagTelemetryActive();
    const bool run_wave32_planner =
        !audit_only && profile && profile->enabled &&
        IsDriverInProfileRange(*profile, table.wave32.phys_caps) &&
        (table.wave32.device_promised_wave32 || !profile->shader_overrides.empty());

    if (!run_wave32_planner) {
        // Strict unmodified passthrough (covers RDNA4_RT_DISABLE=1, RDNA4_RT_AUDIT=1,
        // explicit-profile error, anti-cheat reject, and unmatched processes).
        const VkResult res = table.CreateComputePipelines(device, pipelineCache, createInfoCount,
                                                          pCreateInfos, pAllocator, pPipelines);
        const bool track_pipelines =
            table.wave32.device_promised_wave32 || profile || audit_or_dump ||
            diag_active;
        if (track_pipelines) {
            std::vector<PipelineRecord> recs(createInfoCount);
            for (uint32_t i = 0; i < createInfoCount; ++i) {
                const VkPipeline out_pipe = pPipelines[i];
                if (audit_or_dump || diag_active) {
                    InspectAndAuditPassthroughComputeSlot(
                        device, pCreateInfos[i], out_pipe, res, i, createInfoCount,
                        audit_or_dump, diag_active,
                        audit_only ? "audit" : "passthrough",
                        audit_only ? "audit_passthrough" : "passthrough");
                }
                if (out_pipe != VK_NULL_HANDLE) {
                    auto& pr = recs[i];
                    pr.module_handle = static_cast<uint64_t>(
                        reinterpret_cast<uintptr_t>(pCreateInfos[i].stage.module));
                    if (pCreateInfos[i].stage.pName) {
                        pr.entry_point = pCreateInfos[i].stage.pName;
                    }
                }
            }
            g_shader_table.RecordComputePipelinesBatch(device, createInfoCount, pPipelines, recs);
        }
        if (diag_active) {
            MaybePeriodicFlushVkDiagSummary();
        }
        return res;
    }

    // Plan the entire batch pre-flight (pre-reserved vectors for pNext pointer stability).
    // Under the Phase 2 contract, ordinary SHA/entry/WaveSize/VUID policy mismatches
    // NEVER return VK_ERROR_OUT_OF_HOST_MEMORY or blow up unrelated slots in the batch.
    ComputePipelineBatchPlan plan = PlanComputePipelinesForWave32(
        device, table.wave32, *profile, g_shader_table, createInfoCount, pCreateInfos);

    for (uint32_t i = 0; i < createInfoCount; ++i) {
        const auto& dec = plan.decisions[i];
        if (dec.bypass_pipeline_binary) {
            GetHitCounters().pipeline_bypass_pipeline_binary_hits.fetch_add(1, std::memory_order_relaxed);
        }
        if (dec.bypass_null_module) {
            GetHitCounters().pipeline_bypass_null_module_hits.fetch_add(1, std::memory_order_relaxed);
        }
        if (dec.discovery_fingerprint_hit) {
            GetHitCounters().pipeline_discovery_fingerprint_hits.fetch_add(1, std::memory_order_relaxed);
            LogMessage("INFO",
                       "discovery_fingerprint_only entry=%s sha256=%s local=%ux%ux%u "
                       "(non-target -> unmodified passthrough)",
                       dec.entry_point.c_str(),
                       dec.sha256_hex.c_str(),
                       dec.local_x, dec.local_y, dec.local_z);
        }
        if (dec.action == PipelineSlotAction::kPolicyMismatchPassthrough) {
            GetHitCounters().pipeline_policy_mismatch_passthrough_hits.fetch_add(
                1, std::memory_order_relaxed);
            LogMessage("WARN",
                       "policy_mismatch_passthrough slot=%u entry=%s sha256=%s reason=%s",
                       i, dec.entry_point.c_str(), dec.sha256_hex.c_str(), dec.reason.c_str());
        }
    }

    const VkComputePipelineCreateInfo* submit_infos =
        plan.any_modified ? plan.modified_infos.data() : pCreateInfos;
    const VkResult res = table.CreateComputePipelines(device, pipelineCache, createInfoCount,
                                                      submit_infos, pAllocator, pPipelines);
    std::vector<PipelineRecord> recs(createInfoCount);
    for (uint32_t i = 0; i < createInfoCount; ++i) {
        const VkPipeline out_pipe = pPipelines[i];
        const auto& dec = plan.decisions[i];

        const char* action_str = "nontarget_passthrough";
        if (dec.action == PipelineSlotAction::kRewrittenWave32) {
            action_str = "rewritten_wave32";
            if (out_pipe != VK_NULL_HANDLE) {
                GetHitCounters().pipeline_wave32_rewritten_hits.fetch_add(
                    1, std::memory_order_relaxed);
            }
            LogMessage("INFO",
                       "wave32_rewrite entry=%s sha256=%s spec_hash=%s local=%ux%ux%u req_sg=%u "
                       "clear_allow_varying=%d pipeline=%p vk_result=%d",
                       dec.entry_point.c_str(),
                       dec.sha256_hex.c_str(),
                       dec.spec_hash.c_str(),
                       dec.local_x, dec.local_y, dec.local_z,
                       dec.applied_required_subgroup_size,
                       dec.cleared_allow_varying_bit ? 1 : 0,
                       reinterpret_cast<void*>(static_cast<uintptr_t>(
                           reinterpret_cast<uintptr_t>(out_pipe))),
                       static_cast<int>(res));
        } else if (dec.action == PipelineSlotAction::kRewrittenWave64) {
            action_str = "rewritten_wave64";
            if (out_pipe != VK_NULL_HANDLE) {
                GetHitCounters().pipeline_wave64_rewritten_hits.fetch_add(
                    1, std::memory_order_relaxed);
            }
            LogMessage("INFO",
                       "wave64_rewrite entry=%s sha256=%s spec_hash=%s local=%ux%ux%u req_sg=%u "
                       "clear_allow_varying=%d pipeline=%p vk_result=%d",
                       dec.entry_point.c_str(),
                       dec.sha256_hex.c_str(),
                       dec.spec_hash.c_str(),
                       dec.local_x, dec.local_y, dec.local_z,
                       dec.applied_required_subgroup_size,
                       dec.cleared_allow_varying_bit ? 1 : 0,
                       reinterpret_cast<void*>(static_cast<uintptr_t>(
                           reinterpret_cast<uintptr_t>(out_pipe))),
                       static_cast<int>(res));
        } else if (dec.action == PipelineSlotAction::kCallerHonoredWave32) {
            action_str = "caller_honored";
            if (out_pipe != VK_NULL_HANDLE) {
                GetHitCounters().pipeline_wave32_caller_honored_hits.fetch_add(
                    1, std::memory_order_relaxed);
            }
            LogMessage("INFO",
                       "wave32_caller_honored entry=%s sha256=%s local=%ux%ux%u pipeline=%p vk_result=%d",
                       dec.entry_point.c_str(),
                       dec.sha256_hex.c_str(),
                       dec.local_x, dec.local_y, dec.local_z,
                       reinterpret_cast<void*>(static_cast<uintptr_t>(
                           reinterpret_cast<uintptr_t>(out_pipe))),
                       static_cast<int>(res));
        } else if (dec.action == PipelineSlotAction::kPolicyMismatchPassthrough) {
            action_str = "policy_mismatch_passthrough";
        } else {
            GetHitCounters().pipeline_non_target_passthrough_hits.fetch_add(1, std::memory_order_relaxed);
        }

        if (diag_active && out_pipe != VK_NULL_HANDLE) {
            if (dec.has_ray_query) {
                GetHitCounters().vk_rayquery_compute_pipelines.fetch_add(
                    1, std::memory_order_relaxed);
            }
            if (dec.has_ballot && dec.applied_required_subgroup_size == 0) {
                GetHitCounters().vk_unlocked_ballot_compute_pipelines.fetch_add(
                    1, std::memory_order_relaxed);
            }
        }

        if (audit_or_dump) {
            AuditPipelineRecord arec;
            arec.process_name = GetCachedProcessName();
            arec.sha256 = dec.sha256_hex;
            arec.spirv_bytes = dec.spirv_bytes;
            arec.entry_point = dec.entry_point;
            arec.spec_hash = dec.spec_hash;
            arec.local_size_resolved = dec.local_size_resolved;
            arec.local_size_x = dec.local_x;
            arec.local_size_y = dec.local_y;
            arec.local_size_z = dec.local_z;
            arec.used_builtin_workgroup_size = dec.used_builtin_workgroup_size;
            arec.pipeline_handle =
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(out_pipe));
            arec.pipeline_seq = g_pipeline_seq_counter.fetch_add(1, std::memory_order_relaxed) + 1;
            arec.has_ballot = dec.has_ballot;
            arec.has_ray_query = dec.has_ray_query;
            arec.has_subgroup_size_control = dec.has_subgroup_size_control;
            arec.has_pipeline_binary = dec.bypass_pipeline_binary;
            arec.caller_required_subgroup_size = dec.caller_required_subgroup_size;
            arec.applied_required_subgroup_size = dec.applied_required_subgroup_size;
            arec.mode = "active";
            arec.action = action_str;
            arec.vk_result = static_cast<int>(res);
            arec.slot_index = i;
            arec.batch_size = createInfoCount;
            WriteAuditJsonlRecord(arec);
        }

        if (out_pipe != VK_NULL_HANDLE) {
            auto& pr = recs[i];
            pr.module_handle = static_cast<uint64_t>(
                reinterpret_cast<uintptr_t>(pCreateInfos[i].stage.module));
            pr.entry_point = dec.entry_point;
            pr.sha256_hex = dec.sha256_hex;
            pr.wave32_rewritten = (dec.action == PipelineSlotAction::kRewrittenWave32);
            pr.caller_honored_wave32 = (dec.action == PipelineSlotAction::kCallerHonoredWave32);
        }
    }
    g_shader_table.RecordComputePipelinesBatch(device, createInfoCount, pPipelines, recs);
    if (diag_active) {
        MaybePeriodicFlushVkDiagSummary();
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL LayerCreateRayTracingPipelinesKHR(
    VkDevice device,
    VkDeferredOperationKHR deferredOperation,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    const VkRayTracingPipelineCreateInfoKHR* pCreateInfos,
    const VkAllocationCallbacks* pAllocator,
    VkPipeline* pPipelines) {
    DeviceDispatch table{};
    PFN_vkCreateRayTracingPipelinesKHR next_fn = nullptr;
    if (LookupDeviceDispatch(device, table)) {
        next_fn = table.CreateRayTracingPipelinesKHR;
        if (!next_fn && table.GetDeviceProcAddr) {
            next_fn = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(
                table.GetDeviceProcAddr(table.device, "vkCreateRayTracingPipelinesKHR"));
        }
    }
    if (!next_fn) {
        if (pPipelines) {
            for (uint32_t i = 0; i < createInfoCount; ++i) {
                pPipelines[i] = VK_NULL_HANDLE;
            }
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const VkResult res = next_fn(device, deferredOperation, pipelineCache, createInfoCount,
                                 pCreateInfos, pAllocator, pPipelines);
    if (IsDiagTelemetryActive() &&
        (res == VK_SUCCESS || res == VK_OPERATION_DEFERRED_KHR ||
         res == VK_OPERATION_NOT_DEFERRED_KHR || res == VK_PIPELINE_COMPILE_REQUIRED) &&
        createInfoCount > 0) {
        GetHitCounters().vk_create_rt_pipelines_calls.fetch_add(createInfoCount,
                                                                 std::memory_order_relaxed);
        MaybePeriodicFlushVkDiagSummary();
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL LayerCmdBuildAccelerationStructuresKHR(
    VkCommandBuffer commandBuffer,
    uint32_t infoCount,
    const VkAccelerationStructureBuildGeometryInfoKHR* pInfos,
    const VkAccelerationStructureBuildRangeInfoKHR* const* ppBuildRangeInfos) {
    if (IsDiagTelemetryActive() && pInfos && infoCount > 0) {
        uint64_t tlas = 0;
        uint64_t blas = 0;
        for (uint32_t i = 0; i < infoCount; ++i) {
            if (pInfos[i].type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
                ++tlas;
            } else if (pInfos[i].type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
                ++blas;
            }
        }
        if (tlas > 0) {
            GetHitCounters().vk_cmd_build_as_tlas_calls.fetch_add(tlas, std::memory_order_relaxed);
        }
        if (blas > 0) {
            GetHitCounters().vk_cmd_build_as_blas_calls.fetch_add(blas, std::memory_order_relaxed);
        }
    }
    DeviceDispatch table{};
    PFN_vkCmdBuildAccelerationStructuresKHR next_fn = nullptr;
    if (LookupDeviceDispatch(commandBuffer, table)) {
        next_fn = table.CmdBuildAccelerationStructuresKHR;
        if (!next_fn && table.GetDeviceProcAddr) {
            next_fn = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
                table.GetDeviceProcAddr(table.device, "vkCmdBuildAccelerationStructuresKHR"));
        }
    }
    if (next_fn) {
        next_fn(commandBuffer, infoCount, pInfos, ppBuildRangeInfos);
    }
    if (IsDiagTelemetryActive()) {
        MaybePeriodicFlushVkDiagSummary();
    }
}

VKAPI_ATTR void VKAPI_CALL LayerCmdBuildAccelerationStructuresIndirectKHR(
    VkCommandBuffer commandBuffer,
    uint32_t infoCount,
    const VkAccelerationStructureBuildGeometryInfoKHR* pInfos,
    const VkDeviceAddress* pIndirectDeviceAddresses,
    const uint32_t* pIndirectStrides,
    const uint32_t* const* ppMaxPrimitiveCounts) {
    if (IsDiagTelemetryActive() && infoCount > 0) {
        GetHitCounters().vk_cmd_build_as_indirect_calls.fetch_add(infoCount,
                                                                   std::memory_order_relaxed);
    }
    DeviceDispatch table{};
    PFN_vkCmdBuildAccelerationStructuresIndirectKHR next_fn = nullptr;
    if (LookupDeviceDispatch(commandBuffer, table)) {
        next_fn = table.CmdBuildAccelerationStructuresIndirectKHR;
        if (!next_fn && table.GetDeviceProcAddr) {
            next_fn = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresIndirectKHR>(
                table.GetDeviceProcAddr(table.device,
                                        "vkCmdBuildAccelerationStructuresIndirectKHR"));
        }
    }
    if (next_fn) {
        next_fn(commandBuffer, infoCount, pInfos, pIndirectDeviceAddresses, pIndirectStrides,
                ppMaxPrimitiveCounts);
    }
    if (IsDiagTelemetryActive()) {
        MaybePeriodicFlushVkDiagSummary();
    }
}

VKAPI_ATTR void VKAPI_CALL LayerCmdTraceRaysKHR(
    VkCommandBuffer commandBuffer,
    const VkStridedDeviceAddressRegionKHR* pRaygenShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pMissShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pHitShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pCallableShaderBindingTable,
    uint32_t width,
    uint32_t height,
    uint32_t depth) {
    if (IsDiagTelemetryActive()) {
        GetHitCounters().vk_cmd_trace_rays_calls.fetch_add(1, std::memory_order_relaxed);
    }
    DeviceDispatch table{};
    PFN_vkCmdTraceRaysKHR next_fn = nullptr;
    if (LookupDeviceDispatch(commandBuffer, table)) {
        next_fn = table.CmdTraceRaysKHR;
        if (!next_fn && table.GetDeviceProcAddr) {
            next_fn = reinterpret_cast<PFN_vkCmdTraceRaysKHR>(
                table.GetDeviceProcAddr(table.device, "vkCmdTraceRaysKHR"));
        }
    }
    if (next_fn) {
        next_fn(commandBuffer, pRaygenShaderBindingTable, pMissShaderBindingTable,
                pHitShaderBindingTable, pCallableShaderBindingTable, width, height, depth);
    }
    if (IsDiagTelemetryActive()) {
        MaybePeriodicFlushVkDiagSummary();
    }
}

VKAPI_ATTR void VKAPI_CALL LayerCmdTraceRaysIndirectKHR(
    VkCommandBuffer commandBuffer,
    const VkStridedDeviceAddressRegionKHR* pRaygenShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pMissShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pHitShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR* pCallableShaderBindingTable,
    VkDeviceAddress indirectDeviceAddress) {
    if (IsDiagTelemetryActive()) {
        GetHitCounters().vk_cmd_trace_rays_indirect_calls.fetch_add(1, std::memory_order_relaxed);
    }
    DeviceDispatch table{};
    PFN_vkCmdTraceRaysIndirectKHR next_fn = nullptr;
    if (LookupDeviceDispatch(commandBuffer, table)) {
        next_fn = table.CmdTraceRaysIndirectKHR;
        if (!next_fn && table.GetDeviceProcAddr) {
            next_fn = reinterpret_cast<PFN_vkCmdTraceRaysIndirectKHR>(
                table.GetDeviceProcAddr(table.device, "vkCmdTraceRaysIndirectKHR"));
        }
    }
    if (next_fn) {
        next_fn(commandBuffer, pRaygenShaderBindingTable, pMissShaderBindingTable,
                pHitShaderBindingTable, pCallableShaderBindingTable, indirectDeviceAddress);
    }
    if (IsDiagTelemetryActive()) {
        MaybePeriodicFlushVkDiagSummary();
    }
}

VKAPI_ATTR void VKAPI_CALL LayerDestroyPipeline(VkDevice device,
                                                VkPipeline pipeline,
                                                const VkAllocationCallbacks* pAllocator) {
    GetHitCounters().destroy_pipeline_calls.fetch_add(1, std::memory_order_relaxed);
    if (pipeline != VK_NULL_HANDLE) {
        g_shader_table.RemovePipeline(device, pipeline);
    }
    DeviceDispatch table{};
    if (LookupDeviceDispatch(device, table) && table.DestroyPipeline) {
        table.DestroyPipeline(device, pipeline, pAllocator);
    }
}

}  // namespace

void ResetLayerStateForTests() noexcept {
    {
        WriteGuard guard(g_dispatch_lock);
        g_instance_dispatch.clear();
        g_device_dispatch.clear();
    }
    {
        WriteGuard guard(g_phys_state_lock);
        g_phys_records.clear();
    }
    g_shader_table.Clear();
    {
        WriteGuard guard(g_guard_lock);
        g_guard_evaluated = false;
        g_explicit_profile_env_was_set = false;
        g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
        g_audit_enabled = false;
        g_dump_enabled = false;
        g_process_name_cached.clear();
        g_vk_engine_name.clear();
        g_vk_app_name.clear();
        g_guard_decision = GuardDecision{};
        g_active_profile.reset();
        g_matched_profiles.clear();
        g_has_resolved_profile = false;
        g_last_resolved_profile.reset();
        g_test_profile_override.reset();
        g_test_snapshot_override.reset();
        g_diag_config = DiagConfig{};
        g_diag_active = false;
    }
    g_diag_active_fast.store(false, std::memory_order_release);
    g_any_vk_device_created.store(false, std::memory_order_release);
    g_diag_flush_interval_sec.store(10, std::memory_order_release);
    g_last_diag_flush_sec.store(0, std::memory_order_release);
    {
        WriteGuard guard(g_diag_meta_lock);
        g_last_diag_device_meta = VkDiagDeviceMeta{};
    }
    g_pipeline_seq_counter.store(0, std::memory_order_relaxed);
    ClearEnvOverridesForTests();
    SetDiagConfigPathForTests("");
    SetBrokenPromiseMarkerPathForTests("");
    SetAuditFilePathForTests("");
    GetHitCounters().Reset();
}

void SetTestProfileOverrideForTests(std::optional<Wave32Profile> profile) {
    WriteGuard guard(g_guard_lock);
    g_test_profile_override = std::move(profile);
    g_guard_evaluated = false;
    g_explicit_profile_env_was_set = false;
    g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
    g_guard_decision = GuardDecision{};
    g_active_profile.reset();
    g_matched_profiles.clear();
    g_has_resolved_profile = false;
    g_last_resolved_profile.reset();
}

void SetProcessSnapshotOverrideForTests(std::optional<ProcessSnapshot> snapshot) {
    WriteGuard guard(g_guard_lock);
    g_test_snapshot_override = std::move(snapshot);
    g_guard_evaluated = false;
    g_explicit_profile_env_was_set = false;
    g_runtime_mode = LayerRuntimeMode::kDefaultPassthrough;
    g_guard_decision = GuardDecision{};
    g_active_profile.reset();
    g_matched_profiles.clear();
    g_has_resolved_profile = false;
    g_last_resolved_profile.reset();
}

LayerRuntimeMode QueryRuntimeModeForTests() noexcept {
    ReadGuard guard(g_guard_lock);
    return g_runtime_mode;
}

bool QueryPhysPromisedWave32ForTests(VkInstance instance, VkPhysicalDevice phys) noexcept {
    return IsPhysPromisedWave32(instance, phys);
}

bool QueryDevicePromisedWave32ForTests(VkDevice device) noexcept {
    DeviceDispatch table{};
    return LookupDeviceDispatch(device, table) && table.wave32.device_promised_wave32;
}

std::string QueryColocatedProfileDirectoryForTests() {
    return FindColocatedProfileDirectory();
}

std::string QueryActiveProfileIdForTests() noexcept {
    ReadGuard guard(g_guard_lock);
    if (g_has_resolved_profile) {
        return g_last_resolved_profile ? g_last_resolved_profile->profile_id : std::string();
    }
    return g_active_profile ? g_active_profile->profile_id : std::string();
}

std::string QueryPhysResolvedProfileIdForTests(VkInstance instance, VkPhysicalDevice phys) noexcept {
    ReadGuard guard(g_phys_state_lock);
    const auto it = g_phys_records.find(PhysDevKey{
        reinterpret_cast<uintptr_t>(instance),
        reinterpret_cast<uintptr_t>(phys),
    });
    if (it == g_phys_records.end() || !it->second.profile_resolved || !it->second.resolved_profile) {
        return {};
    }
    return it->second.resolved_profile->profile_id;
}

size_t QueryTrackedModuleCountForTests() noexcept {
    return g_shader_table.ModuleCount();
}

size_t QueryTrackedPipelineCountForTests() noexcept {
    return g_shader_table.PipelineCount();
}

// Forward declarations for internal layer entrypoints (never referenced via GOT/PLT).
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetInstanceProcAddr(VkInstance instance, const char* pName);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetDeviceProcAddr(VkDevice device, const char* pName);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetPhysicalDeviceProcAddr(VkInstance instance, const char* pName);

VKAPI_ATTR VkResult VKAPI_CALL
LayerEnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties) {
    if (!pPropertyCount) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (!pProperties) {
        *pPropertyCount = 1;
        return VK_SUCCESS;
    }
    if (*pPropertyCount == 0) {
        return VK_INCOMPLETE;
    }
    pProperties[0] = BuildSelfLayerProperties();
    *pPropertyCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
LayerEnumerateInstanceExtensionProperties(const char* pLayerName,
                                          uint32_t* pPropertyCount,
                                          VkExtensionProperties* /*pProperties*/) {
    if (pLayerName && std::strcmp(pLayerName, kLayerName) == 0) {
        if (pPropertyCount) {
            *pPropertyCount = 0;
        }
        return VK_SUCCESS;
    }
    return VK_ERROR_LAYER_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL
LayerEnumerateDeviceLayerProperties(VkPhysicalDevice /*physicalDevice*/,
                                    uint32_t* pPropertyCount,
                                    VkLayerProperties* pProperties) {
    return LayerEnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

VKAPI_ATTR VkResult VKAPI_CALL
LayerEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
                                        const char* pLayerName,
                                        uint32_t* pPropertyCount,
                                        VkExtensionProperties* pProperties) {
    if (pLayerName && std::strcmp(pLayerName, kLayerName) == 0) {
        if (pPropertyCount) {
            *pPropertyCount = 0;
        }
        return VK_SUCCESS;
    }

    InstanceDispatch table{};
    if (LookupInstanceDispatch(physicalDevice, table) &&
        table.EnumerateDeviceExtensionProperties) {
        return table.EnumerateDeviceExtensionProperties(physicalDevice, pLayerName, pPropertyCount,
                                                        pProperties);
    }
    return VK_ERROR_LAYER_NOT_PRESENT;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetPhysicalDeviceProcAddr(VkInstance instance, const char* pName) {
    if (!pName || instance == VK_NULL_HANDLE) {
        return nullptr;
    }

    InstanceDispatch table{};
    if (!LookupInstanceDispatch(instance, table)) {
        return nullptr;
    }

    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateDevice);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceLayerProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateDeviceLayerProperties);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateDeviceExtensionProperties);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties") == 0 &&
        table.GetPhysicalDeviceProperties) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 &&
        table.GetPhysicalDeviceProperties2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties2);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0 &&
        table.GetPhysicalDeviceProperties2KHR) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties2KHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures") == 0 && table.GetPhysicalDeviceFeatures) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 &&
        table.GetPhysicalDeviceFeatures2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures2);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0 &&
        table.GetPhysicalDeviceFeatures2KHR) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures2KHR);
    }

    if (table.GetPhysicalDeviceProcAddr) {
        return table.GetPhysicalDeviceProcAddr(instance, pName);
    }
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) {
        return nullptr;
    }

    // Global commands allowed with VK_NULL_HANDLE instance.
    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetInstanceProcAddr);
    }
    if (std::strcmp(pName, "vkCreateInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateInstance);
    }
    if (std::strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateInstanceLayerProperties);
    }
    if (std::strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateInstanceExtensionProperties);
    }

    if (instance == VK_NULL_HANDLE) {
        return nullptr;
    }

    InstanceDispatch table{};
    if (!LookupInstanceDispatch(instance, table) || !table.GetInstanceProcAddr) {
        return nullptr;
    }

    // Intercepted instance & physical device functions.
    if (std::strcmp(pName, "vkDestroyInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyInstance);
    }
    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateDevice);
    }
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceProcAddr);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceLayerProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateDeviceLayerProperties);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerEnumerateDeviceExtensionProperties);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties") == 0 &&
        table.GetPhysicalDeviceProperties) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 &&
        table.GetPhysicalDeviceProperties2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties2);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0 &&
        table.GetPhysicalDeviceProperties2KHR) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceProperties2KHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures") == 0 && table.GetPhysicalDeviceFeatures) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 &&
        table.GetPhysicalDeviceFeatures2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures2);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0 &&
        table.GetPhysicalDeviceFeatures2KHR) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetPhysicalDeviceFeatures2KHR);
    }

    // Intercepted device commands queried via vkGetInstanceProcAddr:
    // only return our wrapper if downstream resolves them non-null.
    // Note: VK_EXT_shader_object commands are explicitly NOT intercepted in Phase 1.
    if (std::strcmp(pName, "vkDestroyDevice") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyDevice);
    }
    if (std::strcmp(pName, "vkCreateImage") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateImage);
    }
    if (std::strcmp(pName, "vkCreateShaderModule") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateShaderModule);
    }
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyShaderModule);
    }
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateComputePipelines);
    }
    if (std::strcmp(pName, "vkDestroyPipeline") == 0 &&
        table.GetInstanceProcAddr(instance, pName) != nullptr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyPipeline);
    }
    if (IsDiagTelemetryActive()) {
        if (std::strcmp(pName, "vkCreateRayTracingPipelinesKHR") == 0 &&
            table.GetInstanceProcAddr(instance, pName) != nullptr) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateRayTracingPipelinesKHR);
        }
        if (std::strcmp(pName, "vkCmdBuildAccelerationStructuresKHR") == 0 &&
            table.GetInstanceProcAddr(instance, pName) != nullptr) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdBuildAccelerationStructuresKHR);
        }
        if (std::strcmp(pName, "vkCmdBuildAccelerationStructuresIndirectKHR") == 0 &&
            table.GetInstanceProcAddr(instance, pName) != nullptr) {
            return reinterpret_cast<PFN_vkVoidFunction>(
                &LayerCmdBuildAccelerationStructuresIndirectKHR);
        }
        if (std::strcmp(pName, "vkCmdTraceRaysKHR") == 0 &&
            table.GetInstanceProcAddr(instance, pName) != nullptr) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdTraceRaysKHR);
        }
        if (std::strcmp(pName, "vkCmdTraceRaysIndirectKHR") == 0 &&
            table.GetInstanceProcAddr(instance, pName) != nullptr) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdTraceRaysIndirectKHR);
        }
    }

    return table.GetInstanceProcAddr(instance, pName);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
LayerGetDeviceProcAddr(VkDevice device, const char* pName) {
    if (device == VK_NULL_HANDLE || !pName) {
        return nullptr;
    }

    DeviceDispatch table{};
    if (!LookupDeviceDispatch(device, table) || !table.GetDeviceProcAddr) {
        return nullptr;
    }

    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceProcAddr);
    }
    if (std::strcmp(pName, "vkDestroyDevice") == 0 && table.DestroyDevice) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyDevice);
    }
    if (std::strcmp(pName, "vkCreateImage") == 0 && table.CreateImage) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateImage);
    }
    if (std::strcmp(pName, "vkCreateShaderModule") == 0 && table.CreateShaderModule) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateShaderModule);
    }
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0 && table.DestroyShaderModule) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyShaderModule);
    }
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0 && table.CreateComputePipelines) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateComputePipelines);
    }
    if (std::strcmp(pName, "vkDestroyPipeline") == 0 && table.DestroyPipeline) {
        return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyPipeline);
    }
    if (IsDiagTelemetryActive()) {
        if (std::strcmp(pName, "vkCreateRayTracingPipelinesKHR") == 0 &&
            table.CreateRayTracingPipelinesKHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateRayTracingPipelinesKHR);
        }
        if (std::strcmp(pName, "vkCmdBuildAccelerationStructuresKHR") == 0 &&
            table.CmdBuildAccelerationStructuresKHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdBuildAccelerationStructuresKHR);
        }
        if (std::strcmp(pName, "vkCmdBuildAccelerationStructuresIndirectKHR") == 0 &&
            table.CmdBuildAccelerationStructuresIndirectKHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(
                &LayerCmdBuildAccelerationStructuresIndirectKHR);
        }
        if (std::strcmp(pName, "vkCmdTraceRaysKHR") == 0 && table.CmdTraceRaysKHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdTraceRaysKHR);
        }
        if (std::strcmp(pName, "vkCmdTraceRaysIndirectKHR") == 0 &&
            table.CmdTraceRaysIndirectKHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCmdTraceRaysIndirectKHR);
        }
    }

    // VK_EXT_shader_object & all other device commands pass straight through downstream.
    return table.GetDeviceProcAddr(device, pName);
}

}  // namespace rdna4

// -----------------------------------------------------------------------------
// Exported Khronos Vulkan Layer Entry Points
// -----------------------------------------------------------------------------

extern "C" {

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion < MIN_SUPPORTED_LOADER_LAYER_INTERFACE_VERSION) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    if (pVersionStruct->loaderLayerInterfaceVersion > CURRENT_LOADER_LAYER_INTERFACE_VERSION) {
        pVersionStruct->loaderLayerInterfaceVersion = CURRENT_LOADER_LAYER_INTERFACE_VERSION;
    }

    pVersionStruct->pfnGetInstanceProcAddr = rdna4::LayerGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = rdna4::LayerGetDeviceProcAddr;
    if (pVersionStruct->loaderLayerInterfaceVersion >= 2) {
        pVersionStruct->pfnGetPhysicalDeviceProcAddr = rdna4::LayerGetPhysicalDeviceProcAddr;
    }

    rdna4::EnsureProcessGuardEvaluated();
    rdna4::GetHitCounters().negotiate_calls.fetch_add(1, std::memory_order_relaxed);
    rdna4::LogMessage("INFO", "vkNegotiateLoaderLayerInterfaceVersion negotiated v%u",
                      pVersionStruct->loaderLayerInterfaceVersion);
    return VK_SUCCESS;
}

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties) {
    return rdna4::LayerEnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(const char* pLayerName,
                                       uint32_t* pPropertyCount,
                                       VkExtensionProperties* pProperties) {
    return rdna4::LayerEnumerateInstanceExtensionProperties(pLayerName, pPropertyCount,
                                                            pProperties);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceLayerProperties(VkPhysicalDevice physicalDevice,
                                 uint32_t* pPropertyCount,
                                 VkLayerProperties* pProperties) {
    return rdna4::LayerEnumerateDeviceLayerProperties(physicalDevice, pPropertyCount, pProperties);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
                                     const char* pLayerName,
                                     uint32_t* pPropertyCount,
                                     VkExtensionProperties* pProperties) {
    return rdna4::LayerEnumerateDeviceExtensionProperties(physicalDevice, pLayerName,
                                                          pPropertyCount, pProperties);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_layerGetPhysicalDeviceProcAddr(VkInstance instance, const char* pName) {
    return rdna4::LayerGetPhysicalDeviceProcAddr(instance, pName);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return rdna4::LayerGetInstanceProcAddr(instance, pName);
}

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    return rdna4::LayerGetDeviceProcAddr(device, pName);
}

}  // extern "C"
