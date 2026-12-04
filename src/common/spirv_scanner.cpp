#include "common/spirv_scanner.h"

#include "common/sha256.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <queue>
#include <unordered_set>

namespace rdna4 {

namespace {

// SPIR-V opcodes
constexpr uint16_t kOpEntryPoint = 15;
constexpr uint16_t kOpExecutionMode = 16;
constexpr uint16_t kOpTypeInt = 21;
constexpr uint16_t kOpTypeFloat = 22;
constexpr uint16_t kOpConstant = 43;
constexpr uint16_t kOpConstantComposite = 44;
constexpr uint16_t kOpSpecConstant = 50;
constexpr uint16_t kOpSpecConstantComposite = 51;
constexpr uint16_t kOpFunction = 54;
constexpr uint16_t kOpFunctionEnd = 56;
constexpr uint16_t kOpFunctionCall = 57;
constexpr uint16_t kOpDecorate = 71;
constexpr uint16_t kOpExecutionModeId = 331;
constexpr uint16_t kOpGroupNonUniformBallot = 339;
constexpr uint16_t kOpRayQueryInitializeKHR = 4473;
constexpr uint16_t kOpRayQueryProceedKHR = 4477;

// SPIR-V execution modes, decorations & built-ins
constexpr uint32_t kExecModeLocalSize = 17;
constexpr uint32_t kExecModeLocalSizeId = 38;
constexpr uint32_t kDecorationSpecId = 1;
constexpr uint32_t kDecorationBuiltIn = 11;
constexpr uint32_t kBuiltInWorkgroupSize = 25;

struct FunctionFacts {
    bool has_ballot = false;
    bool has_ray_query = false;
    std::vector<uint32_t> callees;
};

struct ScalarConstInfo {
    uint32_t type_id = 0;
    uint32_t value = 0;
};

enum class SpecOverrideStatus {
    kNotSpecified,
    kOverridden,
    kInvalidEntry,
};

bool DecodeLiteralString(const uint32_t* words,
                         size_t max_words,
                         std::string& out_str) {
    out_str.clear();
    const auto* bytes = reinterpret_cast<const char*>(words);
    const size_t max_bytes = max_words * sizeof(uint32_t);
    for (size_t i = 0; i < max_bytes; ++i) {
        if (bytes[i] == '\0') {
            return true;
        }
        out_str.push_back(bytes[i]);
    }
    return false;
}

SpecOverrideStatus LookupSpecOverrideU32(const VkSpecializationInfo* spec_info,
                                         uint32_t spec_id,
                                         uint32_t& out_val) {
    if (!spec_info || spec_info->mapEntryCount == 0) {
        return SpecOverrideStatus::kNotSpecified;
    }
    if (!spec_info->pMapEntries || !spec_info->pData) {
        return SpecOverrideStatus::kInvalidEntry;
    }
    for (uint32_t i = 0; i < spec_info->mapEntryCount; ++i) {
        const auto& e = spec_info->pMapEntries[i];
        if (e.constantID == spec_id) {
            if (e.size != sizeof(uint32_t) ||
                e.offset > spec_info->dataSize ||
                spec_info->dataSize - e.offset < sizeof(uint32_t)) {
                return SpecOverrideStatus::kInvalidEntry;
            }
            const auto* base = static_cast<const uint8_t*>(spec_info->pData);
            std::memcpy(&out_val, base + e.offset, sizeof(uint32_t));
            return SpecOverrideStatus::kOverridden;
        }
    }
    return SpecOverrideStatus::kNotSpecified;
}

}  // namespace

SpirvEntryScanResult ScanSpirvEntryPoint(const uint32_t* words,
                                         size_t word_count,
                                         uint32_t execution_model,
                                         const char* entry_name,
                                         const VkSpecializationInfo* spec_info) {
    SpirvEntryScanResult result;
    if (!words || word_count < 5 || !entry_name) {
        return result;
    }
    if (words[0] != kSpirvMagic) {
        return result;
    }

    std::vector<SpirvEntryPointInfo> entry_points;
    std::unordered_map<uint32_t, std::array<uint32_t, 3>> local_size_literals_by_ep;
    std::unordered_map<uint32_t, std::array<uint32_t, 3>> local_size_ids_by_ep;

    // Type validation: reject known non-32-bit-int types (e.g. floats or 64-bit ints)
    // while tolerating minimal synthetic SPIR-V tests without explicit OpTypeInt.
    std::unordered_set<uint32_t> non_int32_types;

    // Scalar 32-bit constants, composite 3-vectors, and SpecId/BuiltIn decorations.
    std::unordered_map<uint32_t, ScalarConstInfo> const_u32;
    std::unordered_map<uint32_t, ScalarConstInfo> spec_const_u32;
    std::unordered_map<uint32_t, std::array<uint32_t, 3>> composite_vec3;
    std::unordered_map<uint32_t, uint32_t> id_to_spec_id;
    std::vector<uint32_t> builtin_workgroup_size_ids;

    // Function-level facts for call-graph traversal.
    std::unordered_map<uint32_t, FunctionFacts> functions;
    uint32_t current_func_id = 0;
    bool in_function = false;

    size_t offset = 5;
    while (offset < word_count) {
        const uint32_t inst = words[offset];
        const uint16_t wc = static_cast<uint16_t>(inst >> 16);
        const uint16_t op = static_cast<uint16_t>(inst & 0xFFFFu);
        if (wc == 0 || offset + wc > word_count) {
            // Truncated or malformed SPIR-V instruction.
            return SpirvEntryScanResult{};
        }

        const uint32_t* operands = words + offset;
        switch (op) {
            case kOpEntryPoint: {
                if (wc >= 4) {
                    SpirvEntryPointInfo ep;
                    ep.execution_model = operands[1];
                    ep.function_id = operands[2];
                    if (DecodeLiteralString(operands + 3, wc - 3, ep.name)) {
                        entry_points.push_back(std::move(ep));
                    }
                }
                break;
            }
            case kOpTypeInt: {
                // OpTypeInt Result Width Signedness
                if (wc >= 4 && operands[2] != 32u) {
                    non_int32_types.insert(operands[1]);
                }
                break;
            }
            case kOpTypeFloat: {
                if (wc >= 3) {
                    non_int32_types.insert(operands[1]);
                }
                break;
            }
            case kOpDecorate: {
                // OpDecorate Target Decoration [Literals...]
                if (wc >= 4 && operands[2] == kDecorationSpecId) {
                    id_to_spec_id[operands[1]] = operands[3];
                } else if (wc >= 4 && operands[2] == kDecorationBuiltIn &&
                           operands[3] == kBuiltInWorkgroupSize) {
                    builtin_workgroup_size_ids.push_back(operands[1]);
                }
                break;
            }
            case kOpConstant: {
                // OpConstant ResultType Result Value (32-bit scalar -> wc == 4)
                if (wc == 4) {
                    const_u32[operands[2]] = ScalarConstInfo{operands[1], operands[3]};
                }
                break;
            }
            case kOpSpecConstant: {
                // OpSpecConstant ResultType Result Value (32-bit scalar -> wc == 4)
                if (wc == 4) {
                    spec_const_u32[operands[2]] = ScalarConstInfo{operands[1], operands[3]};
                }
                break;
            }
            case kOpConstantComposite:
            case kOpSpecConstantComposite: {
                // Op[Spec]ConstantComposite ResultType Result Constituent0 Constituent1 Constituent2
                if (wc == 6) {
                    composite_vec3[operands[2]] = {operands[3], operands[4], operands[5]};
                }
                break;
            }
            case kOpExecutionMode: {
                // OpExecutionMode EntryPoint Mode [Literals...]
                if (wc >= 6 && operands[2] == kExecModeLocalSize) {
                    local_size_literals_by_ep[operands[1]] = {operands[3], operands[4], operands[5]};
                }
                break;
            }
            case kOpExecutionModeId: {
                // OpExecutionModeId EntryPoint Mode [IdOperands...]
                if (wc >= 6 && operands[2] == kExecModeLocalSizeId) {
                    local_size_ids_by_ep[operands[1]] = {operands[3], operands[4], operands[5]};
                }
                break;
            }
            case kOpFunction: {
                // OpFunction ResultType Result FunctionControl FunctionType
                if (wc >= 5) {
                    in_function = true;
                    current_func_id = operands[2];
                    functions[current_func_id];  // Ensure node exists
                }
                break;
            }
            case kOpFunctionEnd: {
                in_function = false;
                current_func_id = 0;
                break;
            }
            case kOpFunctionCall: {
                // OpFunctionCall ResultType Result Function [Arg...]
                if (in_function && wc >= 4) {
                    functions[current_func_id].callees.push_back(operands[3]);
                }
                break;
            }
            case kOpGroupNonUniformBallot: {
                if (in_function) {
                    functions[current_func_id].has_ballot = true;
                }
                break;
            }
            case kOpRayQueryInitializeKHR:
            case kOpRayQueryProceedKHR: {
                if (in_function) {
                    functions[current_func_id].has_ray_query = true;
                }
                break;
            }
            default:
                break;
        }

        offset += wc;
    }

    result.valid_spirv = true;

    // Bind execution modes to entry points (order-independent).
    for (auto& ep : entry_points) {
        if (auto it = local_size_literals_by_ep.find(ep.function_id);
            it != local_size_literals_by_ep.end()) {
            ep.has_local_size_literal = true;
            ep.local_size_x = it->second[0];
            ep.local_size_y = it->second[1];
            ep.local_size_z = it->second[2];
        }
        if (auto it = local_size_ids_by_ep.find(ep.function_id);
            it != local_size_ids_by_ep.end()) {
            ep.has_local_size_id = true;
            ep.local_size_id_x = it->second[0];
            ep.local_size_id_y = it->second[1];
            ep.local_size_id_z = it->second[2];
        }
    }

    const SpirvEntryPointInfo* target_ep = nullptr;
    for (const auto& ep : entry_points) {
        if (ep.execution_model == execution_model && ep.name == entry_name) {
            target_ep = &ep;
            break;
        }
    }
    if (!target_ep) {
        return result;
    }

    result.entry_found = true;
    result.entry_function_id = target_ep->function_id;

    auto resolve_scalar_u32 = [&](uint32_t id, uint32_t& out) -> bool {
        if (auto spec_it = spec_const_u32.find(id); spec_it != spec_const_u32.end()) {
            if (non_int32_types.count(spec_it->second.type_id)) {
                return false;
            }
            out = spec_it->second.value;
            if (auto dec_it = id_to_spec_id.find(id); dec_it != id_to_spec_id.end()) {
                uint32_t override_val = 0;
                const auto st = LookupSpecOverrideU32(spec_info, dec_it->second, override_val);
                if (st == SpecOverrideStatus::kInvalidEntry) {
                    return false;
                }
                if (st == SpecOverrideStatus::kOverridden) {
                    out = override_val;
                }
            }
            return true;
        }
        if (auto c_it = const_u32.find(id); c_it != const_u32.end()) {
            if (non_int32_types.count(c_it->second.type_id)) {
                return false;
            }
            out = c_it->second.value;
            return true;
        }
        return false;
    };

    // Resolve WorkgroupSize with strict Vulkan spec priority:
    //   1) OpDecorate <id> BuiltIn WorkgroupSize (takes precedence over LocalSizeId & LocalSize;
    //      if present but cannot be statically evaluated to positive integers, MUST fail conservatively!)
    //   2) OpExecutionModeId LocalSizeId
    //   3) OpExecutionMode LocalSize
    uint32_t lx = 0, ly = 0, lz = 0;
    bool resolved = false;
    if (!builtin_workgroup_size_ids.empty()) {
        result.used_builtin_workgroup_size = true;
        if (builtin_workgroup_size_ids.size() == 1) {
            const uint32_t wg_id = builtin_workgroup_size_ids[0];
            auto comp_it = composite_vec3.find(wg_id);
            if (comp_it != composite_vec3.end()) {
                if (resolve_scalar_u32(comp_it->second[0], lx) &&
                    resolve_scalar_u32(comp_it->second[1], ly) &&
                    resolve_scalar_u32(comp_it->second[2], lz)) {
                    resolved = true;
                }
            }
        }
        // Do NOT fall back to LocalSizeId/LocalSize when BuiltIn WorkgroupSize is present!
    } else if (target_ep->has_local_size_id) {
        if (resolve_scalar_u32(target_ep->local_size_id_x, lx) &&
            resolve_scalar_u32(target_ep->local_size_id_y, ly) &&
            resolve_scalar_u32(target_ep->local_size_id_z, lz)) {
            resolved = true;
        }
    } else if (target_ep->has_local_size_literal) {
        lx = target_ep->local_size_x;
        ly = target_ep->local_size_y;
        lz = target_ep->local_size_z;
        resolved = true;
    }

    if (resolved && lx > 0 && ly > 0 && lz > 0) {
        result.has_resolved_local_size = true;
        result.resolved_local_size_x = lx;
        result.resolved_local_size_y = ly;
        result.resolved_local_size_z = lz;
    }

    // BFS strictly within functions reachable from target_ep->function_id.
    std::queue<uint32_t> worklist;
    std::unordered_set<uint32_t> visited;
    worklist.push(target_ep->function_id);
    visited.insert(target_ep->function_id);

    while (!worklist.empty()) {
        const uint32_t fn_id = worklist.front();
        worklist.pop();

        auto it = functions.find(fn_id);
        if (it == functions.end()) {
            continue;
        }
        ++result.reachable_function_count;
        if (it->second.has_ballot) {
            result.has_group_non_uniform_ballot = true;
        }
        if (it->second.has_ray_query) {
            result.has_ray_query = true;
        }
        for (uint32_t callee : it->second.callees) {
            if (visited.insert(callee).second) {
                worklist.push(callee);
            }
        }
    }

    return result;
}

std::vector<std::string> ListSpirvEntryPoints(const uint32_t* words,
                                              size_t word_count,
                                              uint32_t execution_model) {
    std::vector<std::string> names;
    if (!words || word_count < 5 || words[0] != kSpirvMagic) {
        return names;
    }
    size_t offset = 5;
    while (offset < word_count) {
        const uint32_t inst = words[offset];
        const uint16_t wc = static_cast<uint16_t>(inst >> 16);
        const uint16_t op = static_cast<uint16_t>(inst & 0xFFFFu);
        if (wc == 0 || offset + wc > word_count) {
            return {};
        }
        if (op == kOpEntryPoint && wc >= 4 && words[offset + 1] == execution_model) {
            std::string ep_name;
            if (DecodeLiteralString(words + offset + 3, wc - 3, ep_name)) {
                names.push_back(std::move(ep_name));
            }
        }
        offset += wc;
    }
    return names;
}

std::string ComputeSpecializationHashHex(const VkSpecializationInfo* spec_info) {
    auto append_u32_le = [](std::vector<uint8_t>& buf, uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    };
    auto append_u64_le = [](std::vector<uint8_t>& buf, uint64_t v) {
        for (int s = 0; s < 64; s += 8) {
            buf.push_back(static_cast<uint8_t>((v >> s) & 0xFFu));
        }
    };

    std::vector<uint8_t> canonical;
    if (!spec_info || spec_info->mapEntryCount == 0) {
        append_u32_le(canonical, 0u);
        return ComputeSha256Hex(canonical.data(), canonical.size());
    }
    if (!spec_info->pMapEntries || (!spec_info->pData && spec_info->dataSize > 0)) {
        static constexpr char kMalformedTag[] = "spec:malformed";
        return ComputeSha256Hex(kMalformedTag, sizeof(kMalformedTag) - 1);
    }

    struct SpecItem {
        uint32_t constant_id = 0;
        uint32_t offset = 0;
        size_t size = 0;
    };
    std::vector<SpecItem> items;
    items.reserve(spec_info->mapEntryCount);
    for (uint32_t i = 0; i < spec_info->mapEntryCount; ++i) {
        const auto& e = spec_info->pMapEntries[i];
        if (e.offset > spec_info->dataSize || e.size > spec_info->dataSize - e.offset) {
            static constexpr char kOobTag[] = "spec:oob";
            return ComputeSha256Hex(kOobTag, sizeof(kOobTag) - 1);
        }
        items.push_back(SpecItem{e.constantID, e.offset, e.size});
    }
    std::sort(items.begin(), items.end(), [](const SpecItem& a, const SpecItem& b) {
        if (a.constant_id != b.constant_id) {
            return a.constant_id < b.constant_id;
        }
        if (a.size != b.size) {
            return a.size < b.size;
        }
        return a.offset < b.offset;
    });

    append_u32_le(canonical, static_cast<uint32_t>(items.size()));
    const auto* raw_data = static_cast<const uint8_t*>(spec_info->pData);
    for (const auto& item : items) {
        append_u32_le(canonical, item.constant_id);
        append_u64_le(canonical, static_cast<uint64_t>(item.size));
        if (item.size > 0 && raw_data) {
            canonical.insert(canonical.end(), raw_data + item.offset,
                             raw_data + item.offset + item.size);
        }
    }
    return ComputeSha256Hex(canonical.data(), canonical.size());
}

}  // namespace rdna4
