#pragma once

#include "common/pnext_utils.h"
#include "common/process_guard.h"
#include "common/profile_loader.h"
#include "common/shader_module_table.h"
#include "common/spirv_scanner.h"

#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rdna4 {

struct AllowVaryingWhitelistEntry {
    std::string sha256_hex;
    std::string entry_point;
    uint32_t local_x = 0;
    uint32_t local_y = 0;
    uint32_t local_z = 0;
};

struct Wave32Profile {
    std::string profile_id;
    std::string source_path;
    std::string backend;
    std::string driver_family = "amd_proprietary";
    std::string driver_min_version;
    std::string driver_max_version;
    std::vector<std::string> contract_prerequisites;
    ProfileMatchRule match_rule;
    bool enabled = true;
    bool is_external_toml = false;
    bool report_subgroup_size_32 = false;
    std::vector<std::string> structural_rules;
    std::string target_entry_point = "compact_active_pixels";
    uint32_t required_subgroup_size = 32;
    bool require_full_subgroups = true;

    // Phase 2 exact per-slot SHA-256 (+ optional entry_point / spec_hash / local_size) overrides.
    std::vector<ShaderOverrideRule> shader_overrides;

    // Optional SHA-256 whitelist (64-char lowercase hex) for legacy structural target_entry_point.
    std::vector<std::string> allowed_shader_sha256s;

    // Optional exact specialized workgroup size verification for legacy structural target_entry_point.
    bool require_expected_local_size = false;
    uint32_t expected_local_size_x = 0;
    uint32_t expected_local_size_y = 0;
    uint32_t expected_local_size_z = 0;

    // VUID-02754 explicit whitelist: clearing ALLOW_VARYING_SUBGROUP_SIZE_BIT is ONLY allowed
    // when module SHA-256 + entry_point + specialized (X, Y, Z) matches an entry here
    // (or per-override allow_clear_varying_bit == true).
    std::vector<AllowVaryingWhitelistEntry> allow_varying_clear_whitelist;
};

// Cached true hardware capabilities for a (VkInstance, VkPhysicalDevice) pair.
// Never relies on vendorID == 0x1002 (OptiScaler 0x10DE spoof immunity).
struct PhysDevCaps {
    uint32_t phys_api_version = VK_API_VERSION_1_0;
    uint32_t effective_api_version = VK_API_VERSION_1_0;
    uint32_t real_subgroup_size = 0;
    uint32_t min_subgroup_size = 0;
    uint32_t max_subgroup_size = 0;
    uint32_t max_compute_workgroup_subgroups = 0;
    VkShaderStageFlags required_subgroup_size_stages = 0;
    bool subgroup_size_control = false;
    bool compute_full_subgroups = false;
    bool has_subgroup_size_control_ext = false;
    bool wave32_eligible = false;
    VkDriverId driver_id{};
    DriverVersion driver_version{};
    bool driver_version_known = false;
};

void ReadVulkanDriverVersion(const VkPhysicalDeviceDriverProperties& props, PhysDevCaps& caps) noexcept;
bool IsDriverInProfileRange(const Wave32Profile& profile, const PhysDevCaps& caps) noexcept;

// Per-logical-device Wave32 state bound strictly from its parent (VkInstance, VkPhysicalDevice).
struct DeviceWave32State {
    bool device_promised_wave32 = false;
    bool enabled_subgroup_size_control = false;
    bool enabled_compute_full_subgroups = false;
    PhysDevCaps phys_caps;
};

enum class DeviceCreateRewriteStatus {
    kIdempotentNoCopy,     // Features already VK_TRUE (and ext satisfied) -> zero-copy pNext
    kModified,             // Safely enabled via prefix-copy / prepend / extension append
    kUnknownPrefix,        // Valid chain with a prefix struct the layer cannot safely copy
    kConflict,             // Cycle / promoted feature conflict / illegal duplicate
    kMissingExtension,     // effective_api_version < 1.3 and physical device lacks EXT
    kUnsupportedHardware,  // Physical device lacks subgroupSizeControl or computeFullSubgroups
};

struct DeviceCreateRewritePlan {
    DeviceCreateRewriteStatus status = DeviceCreateRewriteStatus::kUnsupportedHardware;
    VkDeviceCreateInfo modified_ci{};
    PNextPrefixCopy prefix_copy;
    // Heap-allocated so modified_ci.pNext remains pointer-stable across moves.
    std::unique_ptr<VkPhysicalDeviceSubgroupSizeControlFeatures> prepended_ssc;
    std::vector<const char*> modified_extensions;
    bool extension_added = false;
    std::string detail_reason;
};

enum class PipelineSlotAction {
    kNonTargetPassthrough,
    kCallerHonoredWave32,
    kRewrittenWave32,
    kRewrittenWave64,
    kPolicyMismatchPassthrough,  // Phase 2 contract: never masquerade policy mismatch as OOM
    kBrokenPromise,              // Retained for enum compatibility; never triggered for policy mismatch
};

struct PipelineSlotDecision {
    PipelineSlotAction action = PipelineSlotAction::kNonTargetPassthrough;
    std::string entry_point;
    std::string sha256_hex;
    size_t spirv_bytes = 0;
    std::string spec_hash;
    bool local_size_resolved = false;
    uint32_t local_x = 0;
    uint32_t local_y = 0;
    uint32_t local_z = 0;
    bool used_builtin_workgroup_size = false;
    bool has_ballot = false;
    bool has_ray_query = false;
    bool has_subgroup_size_control = false;
    uint32_t caller_required_subgroup_size = 0;
    uint32_t applied_required_subgroup_size = 0;
    bool discovery_fingerprint_hit = false;
    bool bypass_pipeline_binary = false;
    bool bypass_null_module = false;
    bool cleared_allow_varying_bit = false;
    std::string matched_rule_name;
    std::string reason;
};

struct ComputePipelineBatchPlan {
    std::vector<VkComputePipelineCreateInfo> modified_infos;
    std::vector<VkPipelineShaderStageRequiredSubgroupSizeCreateInfo> req_size_nodes;
    std::vector<PipelineSlotDecision> decisions;
    bool any_modified = false;
    bool any_broken_promise = false;
    std::string broken_promise_reason;
};

// Converts a strictly validated Phase 2 TOML LoadedProfile into a Wave32Profile.
Wave32Profile ConvertLoadedProfileToWave32Profile(const LoadedProfile& loaded);

// Returns built-in Phase 1 profiles (verified Remix build + opt-in Window-A test fixture profile).
std::vector<Wave32Profile> BuildActivePhase1Profiles();

// effective_api_version = min(app_api_version, phys_api_version), treating 0 as VK_API_VERSION_1_0.
uint32_t ComputeEffectiveApiVersion(uint32_t app_api_version, uint32_t phys_api_version) noexcept;

// True iff apiVersion >= Vulkan 1.3.0.
bool IsApiVersionAtLeast13(uint32_t api_version) noexcept;

// Hardware capability gate (zero reliance on vendorID).
bool IsPhysDevWave32Eligible(const PhysDevCaps& caps) noexcept;

// Inspects the actually-submitted VkDeviceCreateInfo::pNext to record true enabled feature bits.
void InspectSubmittedDeviceFeatures(const VkDeviceCreateInfo* create_info,
                                    bool& out_subgroup_size_control,
                                    bool& out_compute_full_subgroups) noexcept;

// Implements Gate #2a §2 + §3 vkCreateDevice prefix-copy & promoted-feature decision matrix.
DeviceCreateRewritePlan PrepareDeviceCreateInfoForWave32(const VkDeviceCreateInfo* orig_ci,
                                                         const PhysDevCaps& caps,
                                                         uint32_t effective_api_version);

// Validates VUIDs 02754, 02755, 02756 (overflow-safe), 02757, 02785 for an arbitrary
// target subgroup size (32 or 64) and full-subgroups / allow-varying policy.
bool ValidateSubgroupOverrideVuidRules(const DeviceWave32State& dev_state,
                                       const Wave32Profile& profile,
                                       uint32_t target_subgroup_size,
                                       bool policy_require_full_subgroups,
                                       bool policy_allow_clear_varying,
                                       VkPipelineShaderStageCreateFlags stage_flags,
                                       const std::string& sha256_hex,
                                       const std::string& entry_point,
                                       uint32_t local_x,
                                       uint32_t local_y,
                                       uint32_t local_z,
                                       bool caller_already_supplied_req_size,
                                       bool& out_clear_allow_varying,
                                       bool& out_want_full_subgroups,
                                       std::string& out_error_reason);

// Compatibility wrapper for Phase 1 unit tests.
bool ValidateWave32VuidRules(const DeviceWave32State& dev_state,
                             const Wave32Profile& profile,
                             VkPipelineShaderStageCreateFlags stage_flags,
                             const std::string& sha256_hex,
                             const std::string& entry_point,
                             uint32_t local_x,
                             uint32_t local_y,
                             uint32_t local_z,
                             bool caller_already_supplied_req_size,
                             bool& out_clear_allow_varying,
                             bool& out_want_full_subgroups,
                             std::string& out_error_reason);

// Plans a batch of VkComputePipelineCreateInfo under the Phase 2 per-slot contract.
// Reserves modified_infos and req_size_nodes upfront for guaranteed pNext pointer stability.
// Unmatched slots and ordinary SHA/entry/WaveSize/VUID policy mismatches passthrough unmodified
// (NEVER returns VK_ERROR_OUT_OF_HOST_MEMORY to blow up the batch).
ComputePipelineBatchPlan PlanComputePipelinesForWave32(VkDevice device,
                                                       const DeviceWave32State& dev_state,
                                                       const Wave32Profile& profile,
                                                       const ShaderModuleTable& shader_table,
                                                       uint32_t create_info_count,
                                                       const VkComputePipelineCreateInfo* p_create_infos);

// Strictly profile-gated, format-validated gate for fixing dxvk-remix's missing
// VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT on mipmapped sampled textures used by
// DxvkContext::generateMipmaps (VUID-VkFramebufferCreateInfo-pAttachments-00877 /
// VUID-vkCmdBeginRenderPass-initialLayout-00895).
// Returns true iff adding VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT is authorized by
// profile ("rtx_remix_mipgen_color_attachment" + dxvk_remix_translation) and valid
// against the physical device's format features and combined-usage image limits.
bool ShouldAddMipgenColorAttachmentUsage(const Wave32Profile& profile,
                                         const VkImageCreateInfo* create_info,
                                         PFN_vkGetPhysicalDeviceFormatProperties get_fmt_props,
                                         PFN_vkGetPhysicalDeviceImageFormatProperties2 get_image_fmt_props,
                                         VkPhysicalDevice phys) noexcept;

}  // namespace rdna4
