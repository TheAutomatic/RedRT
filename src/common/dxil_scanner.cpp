#include "common/dxil_scanner.h"

#include <cstring>

namespace rdna4 {

namespace {

constexpr uint32_t MakeFourCC(char a, char b, char c, char d) noexcept {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

constexpr uint32_t kFourCCDxbc = MakeFourCC('D', 'X', 'B', 'C');
constexpr uint32_t kFourCCDxil = MakeFourCC('D', 'X', 'I', 'L');
constexpr uint32_t kFourCCIldb = MakeFourCC('I', 'L', 'D', 'B');
constexpr uint32_t kFourCCSfi0 = MakeFourCC('S', 'F', 'I', '0');

uint32_t ReadLeU32(const uint8_t* p) noexcept {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t ReadLeU64(const uint8_t* p) noexcept {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

struct SubobjectLayout {
    size_t total_size;
    bool is_shader;
};

// Exact Win64 `struct alignas(void*) { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type; T Inner; }` sizes.
// Returns {0, false} for unknown/unsupported subobject types so scanning terminates cleanly.
SubobjectLayout LookupSubobjectLayout64(uint32_t subobj_type) noexcept {
    switch (subobj_type) {
        case 0:   // ROOT_SIGNATURE (ID3D12RootSignature*, 8 bytes -> total 16)
            return {16, false};
        case 1:   // VS
        case 2:   // PS
        case 3:   // DS
        case 4:   // HS
        case 5:   // GS
        case 6:   // CS
        case 24:  // AS
        case 25:  // MS
            return {24, true};
        case 7:   // STREAM_OUTPUT (total 40)
            return {40, false};
        case 8:   // BLEND (inner 328 -> total 336)
            return {336, false};
        case 9:   // SAMPLE_MASK (UINT -> total 8)
            return {8, false};
        case 10:  // RASTERIZER (inner 44 -> total 48)
            return {48, false};
        case 11:  // DEPTH_STENCIL (inner 52 -> total 56)
            return {56, false};
        case 12:  // INPUT_LAYOUT (inner 16 -> total 24)
            return {24, false};
        case 13:  // IB_STRIP_CUT_VALUE (total 8)
        case 14:  // PRIMITIVE_TOPOLOGY (total 8)
            return {8, false};
        case 15:  // RENDER_TARGET_FORMATS (inner 36 -> total 40)
            return {40, false};
        case 16:  // DEPTH_STENCIL_FORMAT (total 8)
            return {8, false};
        case 17:  // SAMPLE_DESC (inner 8 -> total 16)
            return {16, false};
        case 18:  // NODE_MASK (total 8)
            return {8, false};
        case 19:  // CACHED_PSO (inner 16 -> total 24)
            return {24, false};
        case 20:  // FLAGS (total 8)
            return {8, false};
        case 21:  // DEPTH_STENCIL1 (inner 56 -> total 64)
            return {64, false};
        case 22:  // VIEW_INSTANCING (inner 24 -> total 32)
            return {32, false};
        case 26:  // DEPTH_STENCIL2 (inner 60 -> total 64)
            return {64, false};
        case 27:  // RASTERIZER1 (inner 44 -> total 48)
        case 28:  // RASTERIZER2 (inner 40 -> total 48)
            return {48, false};
        case 29:  // SERIALIZED_ROOT_SIGNATURE
            return {24, false};
        default:
            return {0, false};
    }
}

}  // namespace

DxbcFeatureScanResult ScanDxbcShaderFeatures(const void* bytecode, size_t byte_size) noexcept {
    DxbcFeatureScanResult res;
    if (!bytecode || byte_size < 32) {
        return res;
    }

    const auto* bytes = static_cast<const uint8_t*>(bytecode);
    if (ReadLeU32(bytes) != kFourCCDxbc) {
        return res;
    }

    // DXBC header:
    //   0x00: "DXBC"
    //   0x04..0x13: 16-byte hash
    //   0x14: uint32 version (1)
    //   0x18: uint32 total_size
    //   0x1C: uint32 part_count
    //   0x20: uint32 part_offsets[part_count]
    const uint32_t part_count = ReadLeU32(bytes + 28);
    if (part_count == 0 || part_count > 256) {
        return res;
    }
    const size_t table_bytes = static_cast<size_t>(part_count) * sizeof(uint32_t);
    if (table_bytes > byte_size - 32) {
        return res;
    }

    res.valid_dxbc = true;
    for (uint32_t i = 0; i < part_count; ++i) {
        const size_t part_offset = static_cast<size_t>(ReadLeU32(bytes + 32 + i * 4));
        if (part_offset < 32 + table_bytes || part_offset > byte_size - 8) {
            continue;
        }
        const uint32_t fourcc = ReadLeU32(bytes + part_offset);
        const uint32_t part_size = ReadLeU32(bytes + part_offset + 4);
        if (static_cast<size_t>(part_size) > byte_size - part_offset - 8) {
            continue;
        }
        if (fourcc == kFourCCDxil || fourcc == kFourCCIldb) {
            res.is_dxil = true;
        } else if (fourcc == kFourCCSfi0 && part_size >= 8) {
            res.has_sfi0 = true;
            res.feature_flags = ReadLeU64(bytes + part_offset + 8);
            res.requires_raytracing_tier_1_1 =
                (res.feature_flags & kD3dShaderRequiresRaytracingTier11) != 0;
        }
    }
    return res;
}

bool ScanD3d12PipelineStateStreamForRayQuery(const void* stream_bytes, size_t stream_size) noexcept {
    static_assert(sizeof(void*) == 8,
                  "ScanD3d12PipelineStateStreamForRayQuery expects 64-bit Win64 struct layout");
    if (!stream_bytes || stream_size < 8) {
        return false;
    }
    const auto* base = static_cast<const uint8_t*>(stream_bytes);
    size_t offset = 0;
    // Cap iterations to guard against absurd/corrupted stream sizes.
    constexpr size_t kMaxSubobjects = 64;
    for (size_t count = 0; count < kMaxSubobjects && offset + 4 <= stream_size; ++count) {
        const uint32_t subobj_type = ReadLeU32(base + offset);
        const SubobjectLayout layout = LookupSubobjectLayout64(subobj_type);
        if (layout.total_size == 0 || layout.total_size > stream_size - offset) {
            break;
        }
        if (layout.is_shader) {
            // D3D12_SHADER_BYTECODE begins at +8 (8-byte pointer aligned on Win64):
            //   +8:  const void* pShaderBytecode (8 bytes)
            //   +16: SIZE_T      BytecodeLength  (8 bytes)
            uint64_t ptr_val = 0;
            uint64_t len_val = 0;
            std::memcpy(&ptr_val, base + offset + 8, sizeof(ptr_val));
            std::memcpy(&len_val, base + offset + 16, sizeof(len_val));
            if (ptr_val != 0 && len_val >= 32 &&
                len_val <= 64ULL * 1024ULL * 1024ULL) {
                const void* shader_ptr =
                    reinterpret_cast<const void*>(static_cast<uintptr_t>(ptr_val));
                const DxbcFeatureScanResult scan =
                    ScanDxbcShaderFeatures(shader_ptr, static_cast<size_t>(len_val));
                if (scan.requires_raytracing_tier_1_1) {
                    return true;
                }
            }
        }
        offset += layout.total_size;
    }
    return false;
}

}  // namespace rdna4
