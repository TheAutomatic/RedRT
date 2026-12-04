#pragma once

#include <cstddef>
#include <cstdint>

namespace rdna4 {

// Matches D3D_SHADER_REQUIRES_RAYTRACING_TIER_1_1 (0x00100000) in Windows SDK d3d12shader.h.
constexpr uint64_t kD3dShaderRequiresRaytracingTier11 = 0x00100000ULL;

struct DxbcFeatureScanResult {
    bool valid_dxbc = false;
    bool is_dxil = false;
    bool has_sfi0 = false;
    uint64_t feature_flags = 0;
    bool requires_raytracing_tier_1_1 = false;
};

// Inspects a DXBC/DXIL container safely (pure bounds-checked byte parser, zero OS/D3D12 deps).
// Locates DXIL/ILDB and SFI0 parts to detect DXR 1.1 Inline RayQuery without decoding LLVM bitcode.
DxbcFeatureScanResult ScanDxbcShaderFeatures(const void* bytecode, size_t byte_size) noexcept;

// Walks a serialized D3D12_PIPELINE_STATE_STREAM_DESC stream on x64 and checks every shader
// bytecode subobject (VS/PS/DS/HS/GS/CS/AS/MS) for D3D_SHADER_REQUIRES_RAYTRACING_TIER_1_1.
// Stops safely without guessing on unknown subobject types or truncated streams.
bool ScanD3d12PipelineStateStreamForRayQuery(const void* stream_bytes, size_t stream_size) noexcept;

}  // namespace rdna4
