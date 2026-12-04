#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIDL_EXPLICIT_AGGREGATE_RETURNS
#define WIDL_EXPLICIT_AGGREGATE_RETURNS
#endif

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "common/diag_config.h"
#include "common/dxil_scanner.h"
#include "common/process_guard.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

// Locally defined Microsoft COM IIDs so MinGW builds do not depend on external UUID/dxguid libs.
constexpr GUID kIidIDXGIFactory1 = {
    0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
constexpr GUID kIidID3D12CommandAllocator = {
    0x6102dee4, 0xaf59, 0x4b09, {0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24}};
constexpr GUID kIidID3D12GraphicsCommandList = {
    0x5b160d0f, 0xac1b, 0x4185, {0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55}};
constexpr GUID kIidID3D12GraphicsCommandList4 = {
    0x8754318e, 0xd3a9, 0x4541, {0x98, 0xcf, 0x64, 0x5b, 0x50, 0xdc, 0x48, 0x74}};
constexpr GUID kIidID3D12Device = {
    0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
constexpr GUID kIidID3D12Device2 = {
    0x30baa41e, 0xb15b, 0x475c, {0xa0, 0xbb, 0x1a, 0xf5, 0xc5, 0xb6, 0x43, 0x28}};
constexpr GUID kIidID3D12Device5 = {
    0x8b4f173b, 0x2fea, 0x4b80, {0x8f, 0x58, 0x43, 0x07, 0x19, 0x1a, 0xb9, 0x5d}};

// Verified Win64 COM vtable slot indices (matches MinGW & Windows SDK d3d12.h).
constexpr size_t kSlotCreateGraphicsPipelineState = 10;
constexpr size_t kSlotCreateComputePipelineState = 11;
constexpr size_t kSlotCreateShaderResourceView = 18;
constexpr size_t kSlotCreatePipelineState = 47;
constexpr size_t kSlotCreateStateObject = 62;
constexpr size_t kSlotBuildRaytracingAS = 72;
constexpr size_t kSlotDispatchRays = 76;

using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);

using PFN_CreateGraphicsPipelineState =
    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
using PFN_CreateComputePipelineState =
    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
using PFN_CreateShaderResourceView =
    void(STDMETHODCALLTYPE*)(ID3D12Device*,
                             ID3D12Resource*,
                             const D3D12_SHADER_RESOURCE_VIEW_DESC*,
                             D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_CreatePipelineState =
    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
using PFN_CreateStateObject =
    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device5*, const D3D12_STATE_OBJECT_DESC*, REFIID, void**);
using PFN_BuildRaytracingAS = void(STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList4*,
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC*,
    UINT,
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC*);
using PFN_DispatchRays =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*, const D3D12_DISPATCH_RAYS_DESC*);

struct PatchedVtableRecord {
    void** vtbl = nullptr;
    size_t index = 0;
    void* hook_fn = nullptr;
    void* orig_fn = nullptr;
};

constexpr size_t kMaxPatchedSlots = 32;
constexpr size_t kMaxJsonPrefixBytes = 2048;

CRITICAL_SECTION g_state_cs;
bool g_state_cs_initialized = false;
HANDLE g_stop_event = nullptr;
HANDLE g_dirty_event = nullptr;
HANDLE g_worker_thread = nullptr;

std::atomic<bool> g_shutdown_started{false};
std::atomic<bool> g_explicit_shutdown_done{false};
std::atomic<bool> g_first_rt_signaled{false};
std::atomic<bool> g_hooks_stopping{false};
std::atomic<uint64_t> g_active_hook_calls{0};

struct ScopedHookCall {
    ScopedHookCall() noexcept { g_active_hook_calls.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedHookCall() noexcept { g_active_hook_calls.fetch_sub(1, std::memory_order_acq_rel); }
};

rdna4::DiagConfig g_diag_config;
std::string g_process_name;
std::string g_summary_path;

// Adapter & device capability metadata populated once during probe initialization.
uint32_t g_adapter_vendor_id = 0;
uint32_t g_adapter_device_id = 0;
uint64_t g_dedicated_vram_mb = 0;
std::string g_adapter_name;
int g_raytracing_tier = 0;  // 0, 10 (1.0), 11 (1.1)
bool g_hooks_installed = false;

// Immutable-per-slot lock-free snapshot used during ExitProcess (DLL_PROCESS_DETACH lpvReserved != nullptr).
wchar_t g_summary_path_w[32768]{};
char g_json_prefix_buf[2][kMaxJsonPrefixBytes]{};
size_t g_json_prefix_len[2]{};
std::atomic<int> g_json_prefix_active{-1};
std::atomic<bool> g_term_snapshot_ready{false};
std::atomic<int> g_rt_tier_atomic{0};
std::atomic<bool> g_hooks_installed_atomic{false};

// Read-only RT telemetry atomic counters.
std::atomic<uint64_t> g_tlas_builds{0};
std::atomic<uint64_t> g_blas_builds{0};
std::atomic<uint64_t> g_dispatch_rays{0};
std::atomic<uint64_t> g_rt_state_objects{0};
std::atomic<uint64_t> g_rayquery_psos{0};
std::atomic<uint64_t> g_tlas_srvs{0};

// Original COM function pointers (written before vtable swap; distinct slots for multi-vtbl wrappers).
std::atomic<void*> g_orig_create_gfx_pso[3]{};
std::atomic<void*> g_orig_create_cs_pso[3]{};
std::atomic<void*> g_orig_create_srv[3]{};
std::atomic<void*> g_orig_create_pso_stream[2]{};
std::atomic<void*> g_orig_create_state_obj[2]{};
std::atomic<void*> g_orig_build_as[2]{};
std::atomic<void*> g_orig_dispatch_rays[2]{};

PatchedVtableRecord g_patched_slots[kMaxPatchedSlots]{};
size_t g_patched_count = 0;

struct StackWriter {
    char* dst;
    size_t cap;
    size_t len = 0;

    void AppendBytes(const char* src, size_t n) noexcept {
        if (!src || len >= cap) {
            return;
        }
        const size_t avail = cap - len;
        const size_t take = (n < avail) ? n : avail;
        for (size_t i = 0; i < take; ++i) {
            dst[len + i] = src[i];
        }
        len += take;
    }

    void AppendCStr(const char* s) noexcept {
        if (!s) {
            return;
        }
        size_t n = 0;
        while (s[n] != '\0') {
            ++n;
        }
        AppendBytes(s, n);
    }

    void AppendU64(uint64_t v) noexcept {
        char tmp[24];
        size_t pos = 0;
        do {
            tmp[pos++] = static_cast<char>('0' + (v % 10u));
            v /= 10u;
        } while (v > 0 && pos < sizeof(tmp));
        for (size_t i = pos; i > 0; --i) {
            const char ch = tmp[i - 1];
            AppendBytes(&ch, 1);
        }
    }
};

void SignalFirstRtActivity() noexcept {
    if (g_hooks_stopping.load(std::memory_order_acquire)) {
        return;
    }
    if (!g_first_rt_signaled.exchange(true, std::memory_order_acq_rel) && g_dirty_event) {
        SetEvent(g_dirty_event);
    }
}

std::string GetCurrentExecutableUtf8() {
    wchar_t stack_buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, stack_buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::string full = rdna4::WideToUtf8Portable(stack_buf, static_cast<int>(len));
        return full.empty() ? std::string("unknown.exe") : rdna4::NormalizeBasename(full);
    }
    std::wstring dyn_buf(1024, L'\0');
    while (dyn_buf.size() <= 32768) {
        len = GetModuleFileNameW(nullptr, dyn_buf.data(), static_cast<DWORD>(dyn_buf.size()));
        if (len > 0 && len < dyn_buf.size()) {
            std::string full = rdna4::WideToUtf8Portable(dyn_buf.data(), static_cast<int>(len));
            return full.empty() ? std::string("unknown.exe") : rdna4::NormalizeBasename(full);
        }
        if (len == 0 || dyn_buf.size() >= 32768) {
            break;
        }
        dyn_buf.resize(dyn_buf.size() * 2);
    }
    return "unknown.exe";
}

const char* FormatRaytracingTier(int tier) noexcept {
    if (tier >= 11) {
        return "1.1";
    }
    if (tier == 10) {
        return "1.0";
    }
    return "0";
}

const char* ComputeDx12Verdict(bool hooks_installed,
                               int rt_tier,
                               uint64_t tlas_builds,
                               uint64_t blas_builds,
                               uint64_t dispatch_rays,
                               uint64_t rt_state_objs,
                               uint64_t rayquery_psos,
                               uint64_t /*tlas_srvs*/) noexcept {
    if (!hooks_installed) {
        return "hooks_not_installed";
    }
    const uint64_t as_total = tlas_builds + blas_builds;
    const bool has_dxr10 = (dispatch_rays > 0 || rt_state_objs > 0);
    const bool has_dxr11 = (rayquery_psos > 0);
    if (tlas_builds > 0 && has_dxr10 && has_dxr11) {
        return "hw_dxr10_and_dxr11";
    }
    if (tlas_builds > 0 && has_dxr10) {
        return "hw_dxr10";
    }
    if (tlas_builds > 0 && has_dxr11) {
        return "hw_dxr11_inline";
    }
    if (as_total > 0) {
        return "hw_as_built_no_trace_seen";
    }
    if (rt_tier == 0) {
        return "dxr_unsupported_or_hidden";
    }
    return "no_hw_rt_detected";
}

std::string BuildSummaryPrefixJson(const std::string& proc_name,
                                   const char* mode_str,
                                   uint32_t vendor_id,
                                   uint32_t device_id,
                                   const std::string& adapter_name,
                                   uint64_t vram_mb,
                                   int rt_tier,
                                   bool hooks_installed) {
    char vendor_buf[16];
    char device_buf[16];
    std::snprintf(vendor_buf, sizeof(vendor_buf), "0x%04X", vendor_id);
    std::snprintf(device_buf, sizeof(device_buf), "0x%04X", device_id);

    std::string json;
    json.reserve(512);
    json.append("{\n");
    json.append("  \"schema\": 1,\n");
    json.append("  \"api\": \"dx12\",\n");
    json.append("  \"process\": \"");
    json.append(rdna4::EscapeJsonString(proc_name));
    json.append("\",\n");
    json.append("  \"pid\": ");
    json.append(std::to_string(rdna4::GetCurrentPidPortable()));
    json.append(",\n");
    json.append("  \"diag_mode\": \"");
    json.append(mode_str ? mode_str : "off");
    json.append("\",\n");
    json.append("  \"adapter_vendor_id\": \"");
    json.append(vendor_buf);
    json.append("\",\n");
    json.append("  \"adapter_device_id\": \"");
    json.append(device_buf);
    json.append("\",\n");
    json.append("  \"adapter_name\": \"");
    json.append(rdna4::EscapeJsonString(adapter_name));
    json.append("\",\n");
    json.append("  \"dedicated_vram_mb\": ");
    json.append(std::to_string(vram_mb));
    json.append(",\n");
    json.append("  \"raytracing_tier\": \"");
    json.append(FormatRaytracingTier(rt_tier));
    json.append("\",\n");
    json.append("  \"hooks_installed\": ");
    json.append(hooks_installed ? "true" : "false");
    json.append(",\n");
    return json;
}

void AppendSummaryCounterTail(StackWriter& w,
                              bool hooks_installed,
                              int rt_tier,
                              uint64_t tlas,
                              uint64_t blas,
                              uint64_t dispatch,
                              uint64_t state_objs,
                              uint64_t rq_psos,
                              uint64_t tlas_srvs) noexcept {
    const uint64_t as_total = tlas + blas;
    w.AppendCStr("  \"tlas_builds\": ");
    w.AppendU64(tlas);
    w.AppendCStr(",\n  \"blas_builds\": ");
    w.AppendU64(blas);
    w.AppendCStr(",\n  \"as_builds_tlas\": ");
    w.AppendU64(tlas);
    w.AppendCStr(",\n  \"as_builds_blas\": ");
    w.AppendU64(blas);
    w.AppendCStr(",\n  \"as_builds_total\": ");
    w.AppendU64(as_total);
    w.AppendCStr(",\n  \"dispatch_rays\": ");
    w.AppendU64(dispatch);
    w.AppendCStr(",\n  \"rt_state_objects\": ");
    w.AppendU64(state_objs);
    w.AppendCStr(",\n  \"rayquery_psos\": ");
    w.AppendU64(rq_psos);
    w.AppendCStr(",\n  \"tlas_srvs\": ");
    w.AppendU64(tlas_srvs);
    w.AppendCStr(",\n  \"verdict\": \"");
    w.AppendCStr(ComputeDx12Verdict(hooks_installed, rt_tier, tlas, blas, dispatch, state_objs,
                                    rq_psos, tlas_srvs));
    w.AppendCStr("\"\n}\n");
}

void PublishTerminationPrefixSlot(int slot) noexcept {
    if (slot < 0 || slot > 1 || !g_state_cs_initialized) {
        return;
    }
    try {
        std::string proc_name;
        const char* mode_str = "off";
        std::string adapter_name;
        uint32_t vendor_id = 0;
        uint32_t device_id = 0;
        uint64_t vram_mb = 0;
        int rt_tier = 0;
        bool hooks_installed = false;

        EnterCriticalSection(&g_state_cs);
        proc_name = g_process_name;
        mode_str = rdna4::DiagModeToString(g_diag_config.mode);
        adapter_name = g_adapter_name;
        vendor_id = g_adapter_vendor_id;
        device_id = g_adapter_device_id;
        vram_mb = g_dedicated_vram_mb;
        rt_tier = g_raytracing_tier;
        hooks_installed = g_hooks_installed;
        LeaveCriticalSection(&g_state_cs);

        const std::string prefix = BuildSummaryPrefixJson(
            proc_name, mode_str, vendor_id, device_id, adapter_name, vram_mb, rt_tier, hooks_installed);
        if (prefix.empty() || prefix.size() > kMaxJsonPrefixBytes) {
            return;
        }
        std::memcpy(g_json_prefix_buf[slot], prefix.data(), prefix.size());
        g_json_prefix_len[slot] = prefix.size();
        g_rt_tier_atomic.store(rt_tier, std::memory_order_release);
        g_hooks_installed_atomic.store(hooks_installed, std::memory_order_release);
        g_json_prefix_active.store(slot, std::memory_order_release);
        g_term_snapshot_ready.store(true, std::memory_order_release);
    } catch (...) {
    }
}

void FlushDx12SummaryJson() noexcept {
    try {
        std::string out_path;
        std::string proc_name;
        const char* mode_str = "off";
        std::string adapter_name;
        uint32_t vendor_id = 0;
        uint32_t device_id = 0;
        uint64_t vram_mb = 0;
        int rt_tier = 0;
        bool hooks_installed = false;

        if (!g_state_cs_initialized) {
            return;
        }
        EnterCriticalSection(&g_state_cs);
        out_path = g_summary_path;
        proc_name = g_process_name;
        mode_str = rdna4::DiagModeToString(g_diag_config.mode);
        adapter_name = g_adapter_name;
        vendor_id = g_adapter_vendor_id;
        device_id = g_adapter_device_id;
        vram_mb = g_dedicated_vram_mb;
        rt_tier = g_raytracing_tier;
        hooks_installed = g_hooks_installed;
        LeaveCriticalSection(&g_state_cs);

        if (out_path.empty()) {
            return;
        }

        const uint64_t tlas = g_tlas_builds.load(std::memory_order_relaxed);
        const uint64_t blas = g_blas_builds.load(std::memory_order_relaxed);
        const uint64_t dispatch = g_dispatch_rays.load(std::memory_order_relaxed);
        const uint64_t state_objs = g_rt_state_objects.load(std::memory_order_relaxed);
        const uint64_t rq_psos = g_rayquery_psos.load(std::memory_order_relaxed);
        const uint64_t tlas_srvs = g_tlas_srvs.load(std::memory_order_relaxed);

        std::string json = BuildSummaryPrefixJson(
            proc_name, mode_str, vendor_id, device_id, adapter_name, vram_mb, rt_tier, hooks_installed);
        char tail_buf[768];
        StackWriter w{tail_buf, sizeof(tail_buf)};
        AppendSummaryCounterTail(w, hooks_installed, rt_tier, tlas, blas, dispatch, state_objs,
                                 rq_psos, tlas_srvs);
        json.append(tail_buf, w.len);

        rdna4::WriteFileAtomic(out_path, json);
    } catch (...) {
    }
}

// Lock-free, heap-free, CRT-free final flush strictly for DLL_PROCESS_DETACH with lpvReserved != nullptr.
void FlushDx12SummaryLockFreeOnProcessDetach() noexcept {
    if (g_explicit_shutdown_done.load(std::memory_order_acquire) ||
        !g_term_snapshot_ready.load(std::memory_order_acquire)) {
        return;
    }
    const int slot = g_json_prefix_active.load(std::memory_order_acquire);
    if (slot < 0 || slot > 1 || g_summary_path_w[0] == L'\0') {
        return;
    }
    const size_t prefix_len = g_json_prefix_len[slot];
    if (prefix_len == 0 || prefix_len > kMaxJsonPrefixBytes) {
        return;
    }

    const uint64_t tlas = g_tlas_builds.load(std::memory_order_relaxed);
    const uint64_t blas = g_blas_builds.load(std::memory_order_relaxed);
    const uint64_t dispatch = g_dispatch_rays.load(std::memory_order_relaxed);
    const uint64_t state_objs = g_rt_state_objects.load(std::memory_order_relaxed);
    const uint64_t rq_psos = g_rayquery_psos.load(std::memory_order_relaxed);
    const uint64_t tlas_srvs = g_tlas_srvs.load(std::memory_order_relaxed);
    const int rt_tier = g_rt_tier_atomic.load(std::memory_order_acquire);
    const bool hooks_installed = g_hooks_installed_atomic.load(std::memory_order_acquire);

    char out[kMaxJsonPrefixBytes + 1024];
    StackWriter w{out, sizeof(out)};
    w.AppendBytes(g_json_prefix_buf[slot], prefix_len);
    AppendSummaryCounterTail(w, hooks_installed, rt_tier, tlas, blas, dispatch, state_objs, rq_psos,
                             tlas_srvs);

    HANDLE hf = CreateFileW(g_summary_path_w, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(hf, out, static_cast<DWORD>(w.len), &written, nullptr);
    CloseHandle(hf);
}

bool HasRayQueryInBytecode(const D3D12_SHADER_BYTECODE& bc) noexcept {
    if (!bc.pShaderBytecode || bc.BytecodeLength < 32) {
        return false;
    }
    return rdna4::ScanDxbcShaderFeatures(bc.pShaderBytecode, bc.BytecodeLength)
        .requires_raytracing_tier_1_1;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE HookCreateGraphicsPipelineState(
    ID3D12Device* This,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState) {
    ScopedHookCall hook_guard;
    auto orig = reinterpret_cast<PFN_CreateGraphicsPipelineState>(
        g_orig_create_gfx_pso[Slot].load(std::memory_order_acquire));
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(This, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && pDesc) {
        if (HasRayQueryInBytecode(pDesc->VS) || HasRayQueryInBytecode(pDesc->PS) ||
            HasRayQueryInBytecode(pDesc->DS) || HasRayQueryInBytecode(pDesc->HS) ||
            HasRayQueryInBytecode(pDesc->GS)) {
            g_rayquery_psos.fetch_add(1, std::memory_order_relaxed);
            SignalFirstRtActivity();
        }
    }
    return hr;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE HookCreateComputePipelineState(
    ID3D12Device* This,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState) {
    ScopedHookCall hook_guard;
    auto orig = reinterpret_cast<PFN_CreateComputePipelineState>(
        g_orig_create_cs_pso[Slot].load(std::memory_order_acquire));
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(This, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && pDesc && HasRayQueryInBytecode(pDesc->CS)) {
        g_rayquery_psos.fetch_add(1, std::memory_order_relaxed);
        SignalFirstRtActivity();
    }
    return hr;
}

template <size_t Slot>
void STDMETHODCALLTYPE HookCreateShaderResourceView(ID3D12Device* This,
                                                    ID3D12Resource* pResource,
                                                    const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    ScopedHookCall hook_guard;
    if (pDesc && pDesc->ViewDimension == D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE) {
        g_tlas_srvs.fetch_add(1, std::memory_order_relaxed);
        SignalFirstRtActivity();
    }
    auto orig = reinterpret_cast<PFN_CreateShaderResourceView>(
        g_orig_create_srv[Slot].load(std::memory_order_acquire));
    if (orig) {
        orig(This, pResource, pDesc, DestDescriptor);
    }
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE HookCreatePipelineState(ID3D12Device2* This,
                                                  const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
                                                  REFIID riid,
                                                  void** ppPipelineState) {
    ScopedHookCall hook_guard;
    auto orig = reinterpret_cast<PFN_CreatePipelineState>(
        g_orig_create_pso_stream[Slot].load(std::memory_order_acquire));
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(This, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && pDesc && pDesc->pPipelineStateSubobjectStream && pDesc->SizeInBytes >= 8) {
        if (rdna4::ScanD3d12PipelineStateStreamForRayQuery(pDesc->pPipelineStateSubobjectStream,
                                                         pDesc->SizeInBytes)) {
            g_rayquery_psos.fetch_add(1, std::memory_order_relaxed);
            SignalFirstRtActivity();
        }
    }
    return hr;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE HookCreateStateObject(ID3D12Device5* This,
                                                const D3D12_STATE_OBJECT_DESC* pDesc,
                                                REFIID riid,
                                                void** ppStateObject) {
    ScopedHookCall hook_guard;
    auto orig = reinterpret_cast<PFN_CreateStateObject>(
        g_orig_create_state_obj[Slot].load(std::memory_order_acquire));
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(This, pDesc, riid, ppStateObject);
    if (SUCCEEDED(hr) && pDesc && pDesc->Type == D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
        g_rt_state_objects.fetch_add(1, std::memory_order_relaxed);
        SignalFirstRtActivity();
    }
    return hr;
}

template <size_t Slot>
void STDMETHODCALLTYPE HookBuildRaytracingAS(
    ID3D12GraphicsCommandList4* This,
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC* pDesc,
    UINT NumPostbuildInfoDescs,
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* pPostbuildInfoDescs) {
    ScopedHookCall hook_guard;
    if (pDesc) {
        if (pDesc->Inputs.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
            g_tlas_builds.fetch_add(1, std::memory_order_relaxed);
            SignalFirstRtActivity();
        } else if (pDesc->Inputs.Type ==
                   D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
            g_blas_builds.fetch_add(1, std::memory_order_relaxed);
            SignalFirstRtActivity();
        }
    }
    auto orig =
        reinterpret_cast<PFN_BuildRaytracingAS>(g_orig_build_as[Slot].load(std::memory_order_acquire));
    if (orig) {
        orig(This, pDesc, NumPostbuildInfoDescs, pPostbuildInfoDescs);
    }
}

template <size_t Slot>
void STDMETHODCALLTYPE HookDispatchRays(ID3D12GraphicsCommandList4* This,
                                        const D3D12_DISPATCH_RAYS_DESC* pDesc) {
    ScopedHookCall hook_guard;
    g_dispatch_rays.fetch_add(1, std::memory_order_relaxed);
    SignalFirstRtActivity();
    auto orig = reinterpret_cast<PFN_DispatchRays>(
        g_orig_dispatch_rays[Slot].load(std::memory_order_acquire));
    if (orig) {
        orig(This, pDesc);
    }
}

bool IsVtableWritableCheck(void** vtbl, size_t index) noexcept {
    if (!vtbl) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(&vtbl[index], &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    return mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
}

// Race-free atomic vtable slot patcher: checks capacity BEFORE patching and stores `orig_slot`
// BEFORE publishing `hook_fn` into `vtbl[index]` via CAS loop.
bool PatchVtableSlotAtomic(void** vtbl,
                           size_t index,
                           void* hook_fn,
                           std::atomic<void*>& orig_slot) noexcept {
    if (!vtbl || !hook_fn || !IsVtableWritableCheck(vtbl, index)) {
        return false;
    }
    if (vtbl[index] == hook_fn) {
        return true;
    }
    EnterCriticalSection(&g_state_cs);
    const bool has_capacity = (g_patched_count < kMaxPatchedSlots);
    LeaveCriticalSection(&g_state_cs);
    if (!has_capacity) {
        return false;
    }

    DWORD old_protect = 0;
    if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_READWRITE, &old_protect)) {
        return false;
    }

    bool patched = false;
    void* expected = vtbl[index];
    while (expected != hook_fn && expected != nullptr) {
        orig_slot.store(expected, std::memory_order_release);
        void* prev = InterlockedCompareExchangePointer(&vtbl[index], hook_fn, expected);
        if (prev == expected) {
            EnterCriticalSection(&g_state_cs);
            if (g_patched_count < kMaxPatchedSlots) {
                g_patched_slots[g_patched_count++] =
                    PatchedVtableRecord{vtbl, index, hook_fn, expected};
                patched = true;
            }
            LeaveCriticalSection(&g_state_cs);
            if (!patched) {
                InterlockedCompareExchangePointer(&vtbl[index], expected, hook_fn);
            }
            break;
        }
        expected = prev;
    }

    DWORD dummy = 0;
    VirtualProtect(&vtbl[index], sizeof(void*), old_protect, &dummy);
    return patched || (vtbl[index] == hook_fn);
}

void RestoreAllPatchedVtables() noexcept {
    if (!g_state_cs_initialized) {
        return;
    }
    EnterCriticalSection(&g_state_cs);
    for (size_t i = g_patched_count; i > 0; --i) {
        const PatchedVtableRecord rec = g_patched_slots[i - 1];
        if (!rec.vtbl || !rec.hook_fn || !rec.orig_fn) {
            continue;
        }
        if (!IsVtableWritableCheck(rec.vtbl, rec.index)) {
            continue;
        }
        DWORD old_protect = 0;
        if (VirtualProtect(&rec.vtbl[rec.index], sizeof(void*), PAGE_READWRITE, &old_protect)) {
            InterlockedCompareExchangePointer(&rec.vtbl[rec.index], rec.orig_fn, rec.hook_fn);
            DWORD dummy = 0;
            VirtualProtect(&rec.vtbl[rec.index], sizeof(void*), old_protect, &dummy);
        }
    }
    g_patched_count = 0;
    LeaveCriticalSection(&g_state_cs);
}

bool ContainsVoidPtr(void* const* arr, size_t count, void* val) noexcept {
    for (size_t i = 0; i < count; ++i) {
        if (arr[i] == val) {
            return true;
        }
    }
    return false;
}

bool TryInstallDx12Hooks() noexcept {
    if (g_shutdown_started.load(std::memory_order_acquire)) {
        return false;
    }
    HMODULE d3d12_mod = GetModuleHandleW(L"d3d12.dll");
    HMODULE core_mod = GetModuleHandleW(L"D3D12Core.dll");
    if (!d3d12_mod || !core_mod) {
        return false;
    }

    auto pfn_create_device = reinterpret_cast<PFN_D3D12CreateDevice>(
        reinterpret_cast<void*>(GetProcAddress(d3d12_mod, "D3D12CreateDevice")));
    if (!pfn_create_device) {
        return false;
    }

    bool loaded_dxgi = false;
    HMODULE dxgi_mod = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi_mod) {
        dxgi_mod = LoadLibraryW(L"dxgi.dll");
        loaded_dxgi = (dxgi_mod != nullptr);
    }

    IDXGIFactory1* factory = nullptr;
    if (dxgi_mod) {
        auto pfn_create_factory = reinterpret_cast<PFN_CreateDXGIFactory1>(
            reinterpret_cast<void*>(GetProcAddress(dxgi_mod, "CreateDXGIFactory1")));
        if (pfn_create_factory) {
            pfn_create_factory(kIidIDXGIFactory1, reinterpret_cast<void**>(&factory));
        }
    }

    // First ask D3D12 to pick its default adapter (honors game/driver GPU preference & OptiScaler).
    ID3D12Device* dev = nullptr;
    HRESULT hr = pfn_create_device(nullptr, D3D_FEATURE_LEVEL_11_0, kIidID3D12Device,
                                   reinterpret_cast<void**>(&dev));
    if ((FAILED(hr) || !dev) && factory) {
        IDXGIAdapter1* fallback_adapter = nullptr;
        if (SUCCEEDED(factory->EnumAdapters1(0, &fallback_adapter)) && fallback_adapter) {
            hr = pfn_create_device(fallback_adapter, D3D_FEATURE_LEVEL_11_0, kIidID3D12Device,
                                   reinterpret_cast<void**>(&dev));
            fallback_adapter->Release();
        }
    }

    if (SUCCEEDED(hr) && dev && factory) {
        const LUID dev_luid = dev->GetAdapterLuid();
        DXGI_ADAPTER_DESC1 first_desc{};
        bool have_first = false;
        bool matched_luid = false;
        for (UINT idx = 0; idx < 16; ++idx) {
            IDXGIAdapter1* cand = nullptr;
            if (FAILED(factory->EnumAdapters1(idx, &cand)) || !cand) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(cand->GetDesc1(&desc))) {
                if (!have_first) {
                    first_desc = desc;
                    have_first = true;
                }
                if (desc.AdapterLuid.LowPart == dev_luid.LowPart &&
                    desc.AdapterLuid.HighPart == dev_luid.HighPart) {
                    EnterCriticalSection(&g_state_cs);
                    g_adapter_vendor_id = desc.VendorId;
                    g_adapter_device_id = desc.DeviceId;
                    g_dedicated_vram_mb =
                        static_cast<uint64_t>(desc.DedicatedVideoMemory / (1024ULL * 1024ULL));
                    g_adapter_name = rdna4::WideToUtf8Portable(desc.Description);
                    LeaveCriticalSection(&g_state_cs);
                    matched_luid = true;
                    cand->Release();
                    break;
                }
            }
            cand->Release();
        }
        if (!matched_luid && have_first) {
            EnterCriticalSection(&g_state_cs);
            g_adapter_vendor_id = first_desc.VendorId;
            g_adapter_device_id = first_desc.DeviceId;
            g_dedicated_vram_mb =
                static_cast<uint64_t>(first_desc.DedicatedVideoMemory / (1024ULL * 1024ULL));
            g_adapter_name = rdna4::WideToUtf8Portable(first_desc.Description);
            LeaveCriticalSection(&g_state_cs);
        }
    }

    if (factory) {
        factory->Release();
        factory = nullptr;
    }
    if (loaded_dxgi && dxgi_mod) {
        FreeLibrary(dxgi_mod);
        dxgi_mod = nullptr;
    }

    if (FAILED(hr) || !dev) {
        return false;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5)))) {
        int tier = 0;
        if (opts5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1) {
            tier = 11;
        } else if (opts5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_0) {
            tier = 10;
        }
        EnterCriticalSection(&g_state_cs);
        g_raytracing_tier = tier;
        LeaveCriticalSection(&g_state_cs);
    }

    void** dev_vtbls[3]{};
    size_t dev_vtbl_count = 0;
    void** base_vtbl = *reinterpret_cast<void***>(dev);
    if (base_vtbl) {
        dev_vtbls[dev_vtbl_count++] = base_vtbl;
    }

    ID3D12Device2* dev2 = nullptr;
    void** dev2_vtbl = nullptr;
    if (SUCCEEDED(dev->QueryInterface(kIidID3D12Device2, reinterpret_cast<void**>(&dev2))) &&
        dev2) {
        dev2_vtbl = *reinterpret_cast<void***>(dev2);
        if (dev2_vtbl &&
            !ContainsVoidPtr(reinterpret_cast<void* const*>(dev_vtbls), dev_vtbl_count,
                             dev2_vtbl) &&
            dev_vtbl_count < 3) {
            dev_vtbls[dev_vtbl_count++] = dev2_vtbl;
        }
    }

    ID3D12Device5* dev5 = nullptr;
    void** dev5_vtbl = nullptr;
    if (SUCCEEDED(dev->QueryInterface(kIidID3D12Device5, reinterpret_cast<void**>(&dev5))) &&
        dev5) {
        dev5_vtbl = *reinterpret_cast<void***>(dev5);
        if (dev5_vtbl &&
            !ContainsVoidPtr(reinterpret_cast<void* const*>(dev_vtbls), dev_vtbl_count,
                             dev5_vtbl) &&
            dev_vtbl_count < 3) {
            dev_vtbls[dev_vtbl_count++] = dev5_vtbl;
        }
    }

    // Probe command list vtables for both DIRECT and COMPUTE queues (some drivers/layers differ).
    void** cl_vtbls[2]{};
    size_t cl_vtbl_count = 0;
    const D3D12_COMMAND_LIST_TYPE cl_types[2] = {D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 D3D12_COMMAND_LIST_TYPE_COMPUTE};
    for (D3D12_COMMAND_LIST_TYPE cl_type : cl_types) {
        ID3D12CommandAllocator* alloc = nullptr;
        ID3D12GraphicsCommandList* cl = nullptr;
        ID3D12GraphicsCommandList4* cl4 = nullptr;
        if (SUCCEEDED(dev->CreateCommandAllocator(cl_type, kIidID3D12CommandAllocator,
                                                  reinterpret_cast<void**>(&alloc))) &&
            alloc) {
            if (SUCCEEDED(dev->CreateCommandList(0, cl_type, alloc, nullptr,
                                                 kIidID3D12GraphicsCommandList,
                                                 reinterpret_cast<void**>(&cl))) &&
                cl) {
                cl->Close();
                if (SUCCEEDED(cl->QueryInterface(kIidID3D12GraphicsCommandList4,
                                                 reinterpret_cast<void**>(&cl4))) &&
                    cl4) {
                    void** clv = *reinterpret_cast<void***>(cl4);
                    if (clv &&
                        !ContainsVoidPtr(reinterpret_cast<void* const*>(cl_vtbls), cl_vtbl_count,
                                         clv) &&
                        cl_vtbl_count < 2) {
                        cl_vtbls[cl_vtbl_count++] = clv;
                    }
                    cl4->Release();
                }
                cl->Release();
            }
            alloc->Release();
        }
    }

    if (dev5) dev5->Release();
    if (dev2) dev2->Release();
    dev->Release();

    if (g_shutdown_started.load(std::memory_order_acquire)) {
        return false;
    }

    bool any_hook = false;

    if (dev_vtbl_count >= 1) {
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[0], kSlotCreateGraphicsPipelineState,
            reinterpret_cast<void*>(&HookCreateGraphicsPipelineState<0>), g_orig_create_gfx_pso[0]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[0], kSlotCreateComputePipelineState,
            reinterpret_cast<void*>(&HookCreateComputePipelineState<0>), g_orig_create_cs_pso[0]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[0], kSlotCreateShaderResourceView,
            reinterpret_cast<void*>(&HookCreateShaderResourceView<0>), g_orig_create_srv[0]);
    }
    if (dev_vtbl_count >= 2) {
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[1], kSlotCreateGraphicsPipelineState,
            reinterpret_cast<void*>(&HookCreateGraphicsPipelineState<1>), g_orig_create_gfx_pso[1]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[1], kSlotCreateComputePipelineState,
            reinterpret_cast<void*>(&HookCreateComputePipelineState<1>), g_orig_create_cs_pso[1]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[1], kSlotCreateShaderResourceView,
            reinterpret_cast<void*>(&HookCreateShaderResourceView<1>), g_orig_create_srv[1]);
    }
    if (dev_vtbl_count >= 3) {
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[2], kSlotCreateGraphicsPipelineState,
            reinterpret_cast<void*>(&HookCreateGraphicsPipelineState<2>), g_orig_create_gfx_pso[2]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[2], kSlotCreateComputePipelineState,
            reinterpret_cast<void*>(&HookCreateComputePipelineState<2>), g_orig_create_cs_pso[2]);
        any_hook |= PatchVtableSlotAtomic(
            dev_vtbls[2], kSlotCreateShaderResourceView,
            reinterpret_cast<void*>(&HookCreateShaderResourceView<2>), g_orig_create_srv[2]);
    }

    if (dev2_vtbl) {
        any_hook |= PatchVtableSlotAtomic(
            dev2_vtbl, kSlotCreatePipelineState,
            reinterpret_cast<void*>(&HookCreatePipelineState<0>), g_orig_create_pso_stream[0]);
    }
    if (dev5_vtbl && dev5_vtbl != dev2_vtbl) {
        any_hook |= PatchVtableSlotAtomic(
            dev5_vtbl, kSlotCreatePipelineState,
            reinterpret_cast<void*>(&HookCreatePipelineState<1>), g_orig_create_pso_stream[1]);
    }
    if (dev5_vtbl) {
        any_hook |= PatchVtableSlotAtomic(
            dev5_vtbl, kSlotCreateStateObject,
            reinterpret_cast<void*>(&HookCreateStateObject<0>), g_orig_create_state_obj[0]);
    }

    if (cl_vtbl_count >= 1) {
        any_hook |= PatchVtableSlotAtomic(
            cl_vtbls[0], kSlotBuildRaytracingAS,
            reinterpret_cast<void*>(&HookBuildRaytracingAS<0>), g_orig_build_as[0]);
        any_hook |= PatchVtableSlotAtomic(
            cl_vtbls[0], kSlotDispatchRays, reinterpret_cast<void*>(&HookDispatchRays<0>),
            g_orig_dispatch_rays[0]);
    }
    if (cl_vtbl_count >= 2) {
        any_hook |= PatchVtableSlotAtomic(
            cl_vtbls[1], kSlotBuildRaytracingAS,
            reinterpret_cast<void*>(&HookBuildRaytracingAS<1>), g_orig_build_as[1]);
        any_hook |= PatchVtableSlotAtomic(
            cl_vtbls[1], kSlotDispatchRays, reinterpret_cast<void*>(&HookDispatchRays<1>),
            g_orig_dispatch_rays[1]);
    }

    if (g_shutdown_started.load(std::memory_order_acquire)) {
        if (any_hook) {
            RestoreAllPatchedVtables();
        }
        return false;
    }

    EnterCriticalSection(&g_state_cs);
    g_hooks_installed = any_hook;
    LeaveCriticalSection(&g_state_cs);
    return any_hook;
}

DWORD WINAPI ProbeThreadMain(LPVOID param) {
    HMODULE self_mod = reinterpret_cast<HMODULE>(param);

    // Prepare destination directory & lock-free termination path outside DllMain.
    rdna4::EnsureDirectoryRecursive(g_diag_config.output_dir);
    const std::wstring wsummary = rdna4::Utf8ToWidePortable(g_summary_path);
    if (!wsummary.empty() && wsummary.size() < (sizeof(g_summary_path_w) / sizeof(wchar_t))) {
        std::memcpy(g_summary_path_w, wsummary.c_str(), (wsummary.size() + 1) * sizeof(wchar_t));
        PublishTerminationPrefixSlot(0);
    }

    // Wait with exponential backoff for d3d12.dll + D3D12Core.dll, then bound hook installation attempts.
    constexpr int kMaxHookAttempts = 10;
    constexpr int kMaxModuleWaitMs = 60000;
    int module_wait_elapsed_ms = 0;
    DWORD module_poll_ms = 20;
    int hook_attempts = 0;
    DWORD hook_backoff_ms = 20;

    while (WaitForSingleObject(g_stop_event, 0) == WAIT_TIMEOUT) {
        if (GetModuleHandleW(L"d3d12.dll") != nullptr &&
            GetModuleHandleW(L"D3D12Core.dll") != nullptr) {
            ++hook_attempts;
            if (TryInstallDx12Hooks()) {
                PublishTerminationPrefixSlot(1);
                break;
            }
            if (hook_attempts >= kMaxHookAttempts) {
                break;
            }
            if (WaitForSingleObject(g_stop_event, hook_backoff_ms) != WAIT_TIMEOUT) {
                break;
            }
            hook_backoff_ms = (hook_backoff_ms < 500u) ? (hook_backoff_ms * 2u) : 1000u;
            continue;
        }
        if (module_wait_elapsed_ms >= kMaxModuleWaitMs) {
            break;
        }
        if (WaitForSingleObject(g_stop_event, module_poll_ms) != WAIT_TIMEOUT) {
            break;
        }
        module_wait_elapsed_ms += static_cast<int>(module_poll_ms);
        module_poll_ms = (module_poll_ms < 500u) ? (module_poll_ms * 2u) : 1000u;
    }

    if (WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0) {
        FlushDx12SummaryJson();
        const DWORD interval_ms = static_cast<DWORD>(g_diag_config.flush_interval_sec) * 1000u;
        HANDLE wait_handles[2] = {g_stop_event, g_dirty_event};
        const DWORD handle_count = (g_dirty_event != nullptr) ? 2u : 1u;
        while (true) {
            const DWORD wr =
                WaitForMultipleObjects(handle_count, wait_handles, FALSE, interval_ms);
            if (wr == WAIT_OBJECT_0) {
                break;
            }
            if (wr == WAIT_OBJECT_0 + 1 && g_dirty_event) {
                ResetEvent(g_dirty_event);
                FlushDx12SummaryJson();
                continue;
            }
            if (wr == WAIT_TIMEOUT) {
                FlushDx12SummaryJson();
                continue;
            }
            break;
        }
    }

    if (self_mod) {
        FreeLibraryAndExitThread(self_mod, 0);
    }
    return 0;
}

}  // namespace

extern "C" __declspec(dllexport) uint32_t __cdecl RedRtDx12ProbeVersion() noexcept {
    return 1u;
}

extern "C" __declspec(dllexport) void __cdecl RedRtDx12ProbeShutdown() noexcept {
    if (!g_state_cs_initialized) {
        return;
    }
    if (g_shutdown_started.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    g_hooks_stopping.store(true, std::memory_order_release);
    if (g_stop_event) {
        SetEvent(g_stop_event);
    }
    HANDLE thread_to_join = nullptr;
    EnterCriticalSection(&g_state_cs);
    thread_to_join = g_worker_thread;
    g_worker_thread = nullptr;
    LeaveCriticalSection(&g_state_cs);
    bool joined = true;
    if (thread_to_join) {
        joined = (WaitForSingleObject(thread_to_join, 3000) == WAIT_OBJECT_0);
        CloseHandle(thread_to_join);
    }
    RestoreAllPatchedVtables();
    for (int i = 0; i < 500 && g_active_hook_calls.load(std::memory_order_acquire) > 0; ++i) {
        Sleep(1);
    }
    FlushDx12SummaryJson();
    if (joined) {
        g_explicit_shutdown_done.store(true, std::memory_order_release);
    }
}

BOOL APIENTRY DllMain(HMODULE hinst, DWORD reason, LPVOID lpvReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);

        const std::string proc_name = GetCurrentExecutableUtf8();
        const rdna4::DiagConfig cfg = rdna4::LoadDiagConfig();
        if (cfg.mode == rdna4::DiagMode::kOff || !rdna4::DoesDiagTargetMatch(cfg, proc_name) ||
            cfg.output_dir.empty()) {
            return TRUE;
        }

        InitializeCriticalSection(&g_state_cs);
        g_state_cs_initialized = true;
        g_diag_config = cfg;
        g_process_name = proc_name;

        const std::string token = rdna4::SanitizeDiagFileToken(proc_name);
        const std::string file_name =
            "dx12_rt_summary_" + token + "_" + std::to_string(rdna4::GetCurrentPidPortable()) +
            ".json";
        g_summary_path = rdna4::JoinPathPortable(cfg.output_dir, file_name);

        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_dirty_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stop_event) {
            // Acquire an extra module reference BEFORE CreateThread so a racing FreeLibrary right after
            // thread launch cannot unmap the code page before ProbeThreadMain executes.
            HMODULE self_mod = nullptr;
            const BOOL got_self_ref = GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&ProbeThreadMain),
                &self_mod);
            if (got_self_ref && self_mod) {
                g_worker_thread =
                    CreateThread(nullptr, 0, ProbeThreadMain, self_mod, 0, nullptr);
            }
            if (!g_worker_thread) {
                CloseHandle(g_stop_event);
                g_stop_event = nullptr;
                if (g_dirty_event) {
                    CloseHandle(g_dirty_event);
                    g_dirty_event = nullptr;
                }
                // Intentionally avoid FreeLibrary under Loader Lock on extreme OOM CreateThread failure.
            }
        } else {
            if (g_dirty_event) {
                CloseHandle(g_dirty_event);
                g_dirty_event = nullptr;
            }
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_stop_event) {
            SetEvent(g_stop_event);
        }
        if (lpvReserved == nullptr) {
            // Dynamic FreeLibrary: NEVER WaitForSingleObject on worker threads inside Loader Lock.
            // Clean shutdown uses RedRtDx12ProbeShutdown() prior to FreeLibrary; here we only
            // close remaining handles and restore vtables if not already done.
            if (!g_explicit_shutdown_done.load(std::memory_order_acquire)) {
                if (g_state_cs_initialized) {
                    EnterCriticalSection(&g_state_cs);
                    HANDLE leftover_thread = g_worker_thread;
                    g_worker_thread = nullptr;
                    LeaveCriticalSection(&g_state_cs);
                    if (leftover_thread) {
                        CloseHandle(leftover_thread);
                    }
                }
                RestoreAllPatchedVtables();
                FlushDx12SummaryJson();
            }
            if (g_dirty_event) {
                CloseHandle(g_dirty_event);
                g_dirty_event = nullptr;
            }
            if (g_stop_event) {
                CloseHandle(g_stop_event);
                g_stop_event = nullptr;
            }
            if (g_state_cs_initialized) {
                DeleteCriticalSection(&g_state_cs);
                g_state_cs_initialized = false;
            }
        } else {
            // Process terminating: lock-free, heap-free, CRT-free atomic summary write.
            FlushDx12SummaryLockFreeOnProcessDetach();
        }
    }
    return TRUE;
}
