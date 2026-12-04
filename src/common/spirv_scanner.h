#pragma once

#include <vulkan/vulkan_core.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rdna4 {

// Minimal SPIR-V constants used for entry-point-scoped static analysis.
constexpr uint32_t kSpirvMagic = 0x07230203u;
constexpr uint32_t kSpvExecutionModelGLCompute = 5u;

struct SpirvEntryPointInfo {
    uint32_t execution_model = 0;
    uint32_t function_id = 0;
    std::string name;

    // LocalSize from OpExecutionMode LocalSize (literal) and/or LocalSizeId (id-based).
    bool has_local_size_literal = false;
    uint32_t local_size_x = 1;
    uint32_t local_size_y = 1;
    uint32_t local_size_z = 1;

    bool has_local_size_id = false;
    uint32_t local_size_id_x = 0;
    uint32_t local_size_id_y = 0;
    uint32_t local_size_id_z = 0;
};

struct SpirvEntryScanResult {
    bool valid_spirv = false;
    bool entry_found = false;
    uint32_t entry_function_id = 0;

    // True iff OpGroupNonUniformBallot is reachable from THIS entry point
    // (either directly or via OpFunctionCall call graph).
    bool has_group_non_uniform_ballot = false;

    // True iff OpRayQueryInitializeKHR or OpRayQueryProceedKHR is reachable from THIS entry point.
    bool has_ray_query = false;

    // Number of functions visited in the reachable call graph of this entry point.
    size_t reachable_function_count = 0;

    // True iff OpDecorate <id> BuiltIn WorkgroupSize was present and took priority.
    bool used_builtin_workgroup_size = false;

    // Resolved positive local workgroup size after applying optional VkSpecializationInfo.
    // Resolution priority per Vulkan spec:
    //   1. OpDecorate <id> BuiltIn WorkgroupSize (if present & unresolvable -> false!)
    //   2. OpExecutionModeId LocalSizeId
    //   3. OpExecutionMode LocalSize
    bool has_resolved_local_size = false;
    uint32_t resolved_local_size_x = 0;
    uint32_t resolved_local_size_y = 0;
    uint32_t resolved_local_size_z = 0;
};

// Scans a SPIR-V module strictly within the call-graph scope of the requested
// (execution_model, entry_name). Unrelated entry points or unreachable functions
// in the same module never pollute the result.
SpirvEntryScanResult ScanSpirvEntryPoint(const uint32_t* words,
                                         size_t word_count,
                                         uint32_t execution_model,
                                         const char* entry_name,
                                         const VkSpecializationInfo* spec_info = nullptr);

// Enumerates all entry point names matching `execution_model` in a SPIR-V binary.
std::vector<std::string> ListSpirvEntryPoints(const uint32_t* words,
                                              size_t word_count,
                                              uint32_t execution_model);

// Computes a deterministic 64-char lowercase hex SHA-256 digest over canonical
// sorted VkSpecializationInfo map entries and their payload bytes.
// Safe on null/empty or malformed/out-of-bounds specialization info.
std::string ComputeSpecializationHashHex(const VkSpecializationInfo* spec_info);

}  // namespace rdna4
