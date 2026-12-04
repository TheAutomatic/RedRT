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

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace {

constexpr GUID kIidID3D12Device = {
    0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
constexpr GUID kIidID3D12DescriptorHeap = {
    0x8efb471d, 0x616c, 0x4f49, {0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51}};

using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_RedRtDx12ProbeVersion = uint32_t(__cdecl*)();
using PFN_RedRtDx12ProbeShutdown = void(__cdecl*)();

std::string ReadAsciiFile(const std::wstring& path) {
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        return {};
    }
    char buf[8192];
    DWORD read_bytes = 0;
    std::string out;
    while (ReadFile(hf, buf, sizeof(buf), &read_bytes, nullptr) && read_bytes > 0) {
        out.append(buf, read_bytes);
    }
    CloseHandle(hf);
    return out;
}

}  // namespace

int main() {
    HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
    if (!d3d12) {
        std::fprintf(stderr, "Failed to load d3d12.dll\n");
        return 1;
    }
    auto create_dev = reinterpret_cast<PFN_D3D12CreateDevice>(
        reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice")));
    if (!create_dev) {
        std::fprintf(stderr, "Missing D3D12CreateDevice export\n");
        return 2;
    }

    ID3D12Device* dev = nullptr;
    HRESULT hr = create_dev(nullptr, D3D_FEATURE_LEVEL_11_0, kIidID3D12Device,
                            reinterpret_cast<void**>(&dev));
    if (FAILED(hr) || !dev) {
        std::fprintf(stderr, "D3D12CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
        return 3;
    }

    HMODULE probe = LoadLibraryW(L"redrt_dx12_probe.asi");
    if (!probe) {
        std::fprintf(stderr, "Failed to load redrt_dx12_probe.asi (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        dev->Release();
        return 4;
    }

    auto ver_fn = reinterpret_cast<PFN_RedRtDx12ProbeVersion>(
        reinterpret_cast<void*>(GetProcAddress(probe, "RedRtDx12ProbeVersion")));
    auto shutdown_fn = reinterpret_cast<PFN_RedRtDx12ProbeShutdown>(
        reinterpret_cast<void*>(GetProcAddress(probe, "RedRtDx12ProbeShutdown")));
    if (!ver_fn || ver_fn() != 1u || !shutdown_fn) {
        std::fprintf(stderr, "Unexpected RedRtDx12ProbeVersion or missing RedRtDx12ProbeShutdown\n");
        FreeLibrary(probe);
        dev->Release();
        return 5;
    }

    // Allow probe worker thread to initialize and patch vtables.
    Sleep(180);

    // Exercise hooked CreateShaderResourceView with a valid null TLAS descriptor.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* heap = nullptr;
    if (SUCCEEDED(dev->CreateDescriptorHeap(&heap_desc, kIidID3D12DescriptorHeap,
                                            reinterpret_cast<void**>(&heap))) &&
        heap) {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle = heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = DXGI_FORMAT_UNKNOWN;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.RaytracingAccelerationStructure.Location = 0;
        dev->CreateShaderResourceView(nullptr, &srv_desc, cpu_handle);

        // Clean external shutdown outside loader lock before FreeLibrary.
        shutdown_fn();
        if (!FreeLibrary(probe)) {
            std::fprintf(stderr, "FreeLibrary(redrt_dx12_probe.asi) failed\n");
            heap->Release();
            dev->Release();
            return 6;
        }
        // Verify the pinned hook forwards after shutdown and FreeLibrary.
        dev->CreateShaderResourceView(nullptr, &srv_desc, cpu_handle);
        heap->Release();
    } else {
        shutdown_fn();
        FreeLibrary(probe);
    }

    // If REDRT_DIAG_MODE=lite and REDRT_DIAG_DIR are set, self-verify summary JSON output.
    wchar_t mode_w[64]{};
    wchar_t dir_w[MAX_PATH]{};
    const DWORD mode_len = GetEnvironmentVariableW(L"REDRT_DIAG_MODE", mode_w, 64);
    const DWORD dir_len = GetEnvironmentVariableW(L"REDRT_DIAG_DIR", dir_w, MAX_PATH);
    if (mode_len > 0 && _wcsicmp(mode_w, L"lite") == 0 && dir_len > 0 && dir_len < MAX_PATH) {
        if (GetModuleHandleW(L"redrt_dx12_probe.asi") != probe) {
            std::fprintf(stderr, "Probe unloaded after installing hooks\n");
            dev->Release();
            return 7;
        }
        wchar_t path_w[MAX_PATH]{};
        std::swprintf(path_w, MAX_PATH, L"%ls\\dx12_rt_summary_dx12_probe_smoke_%lu.json", dir_w,
                      static_cast<unsigned long>(GetCurrentProcessId()));
        const std::string json = ReadAsciiFile(path_w);
        if (json.find("\"hooks_installed\": true") == std::string::npos ||
            json.find("\"tlas_srvs\": 1") == std::string::npos) {
            std::fprintf(stderr, "Missing expected JSON telemetry fields in %ls:\n%s\n", path_w,
                         json.c_str());
            dev->Release();
            return 7;
        }
    }

    dev->Release();
    std::printf("DX12_PROBE_SMOKE_OK\n");
    return 0;
}
