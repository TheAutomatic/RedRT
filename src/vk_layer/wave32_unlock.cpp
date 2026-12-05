#include "vk_layer/wave32_unlock.h"

#include "common/logger.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace rdna4 {

namespace {

constexpr size_t kMaxPNextScanNodes = 256;

std::string ToLowerHex(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool SafeMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    if (a > (std::numeric_limits<uint64_t>::max)() / b) {
        return false;
    }
    out = a * b;
    return true;
}

bool HasExtensionName(const VkDeviceCreateInfo* ci, const char* ext_name) noexcept {
    if (!ci || !ci->ppEnabledExtensionNames || !ext_name) {
        return false;
    }
    for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
        if (ci->ppEnabledExtensionNames[i] &&
            std::strcmp(ci->ppEnabledExtensionNames[i], ext_name) == 0) {
            return true;
        }
    }
    return false;
}

const VkBaseInStructure* FindStructInPNextSafe(const void* head, VkStructureType target) noexcept {
    std::unordered_set<const void*> seen;
    const auto* cur = static_cast<const VkBaseInStructure*>(head);
    size_t count = 0;
    while (cur != nullptr && count < kMaxPNextScanNodes) {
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

bool IsAllowVaryingWhitelisted(const Wave32Profile& profile,
                               const std::string& sha256_hex,
                               const std::string& entry_point,
                               uint32_t lx,
                               uint32_t ly,
                               uint32_t lz) {
    if (sha256_hex.empty()) {
        return false;
    }
    const std::string norm_hash = ToLowerHex(sha256_hex);
    for (const auto& e : profile.allow_varying_clear_whitelist) {
        if (ToLowerHex(e.sha256_hex) == norm_hash &&
            e.entry_point == entry_point &&
            e.local_x == lx &&
            e.local_y == ly &&
            e.local_z == lz) {
            return true;
        }
    }
    return false;
}

bool IsSha256Allowed(const Wave32Profile& profile, const std::string& sha256_hex) {
    if (profile.allowed_shader_sha256s.empty()) {
        return true;
    }
    if (sha256_hex.empty()) {
        return false;
    }
    const std::string norm = ToLowerHex(sha256_hex);
    for (const auto& allowed : profile.allowed_shader_sha256s) {
        if (ToLowerHex(allowed) == norm) {
            return true;
        }
    }
    return false;
}

const ShaderOverrideRule* MatchBestShaderOverride(const Wave32Profile& profile,
                                                  const std::string& sha256_hex,
                                                  const std::string& entry_point,
                                                  const std::string& spec_hash,
                                                  bool local_size_resolved,
                                                  uint32_t lx,
                                                  uint32_t ly,
                                                  uint32_t lz) {
    if (sha256_hex.empty() || profile.shader_overrides.empty()) {
        return nullptr;
    }
    const std::string norm_sha = ToLowerHex(sha256_hex);
    const std::string norm_spec = ToLowerHex(spec_hash);

    const ShaderOverrideRule* best = nullptr;
    int best_score = -1;
    for (const auto& rule : profile.shader_overrides) {
        if (ToLowerHex(rule.sha256_hex) != norm_sha) {
            continue;
        }
        int score = 1;  // Base SHA-256 match
        if (!rule.entry_point.empty()) {
            if (rule.entry_point != entry_point) {
                continue;
            }
            score += 2;
        }
        if (!rule.spec_hash.empty()) {
            if (ToLowerHex(rule.spec_hash) != norm_spec) {
                continue;
            }
            score += 8;
        }
        if (rule.has_local_size) {
            if (!local_size_resolved ||
                lx != rule.local_size_x ||
                ly != rule.local_size_y ||
                lz != rule.local_size_z) {
                continue;
            }
            score += 4;
        }
        if (score > best_score) {
            best_score = score;
            best = &rule;
        }
    }
    return best;
}

}  // namespace

Wave32Profile ConvertLoadedProfileToWave32Profile(const LoadedProfile& loaded) {
    Wave32Profile p;
    p.profile_id = loaded.profile_id;
    p.source_path = loaded.source_path;
    p.backend = loaded.backend;
    p.driver_family = loaded.driver_family;
    p.driver_min_version = loaded.driver_min_version;
    p.driver_max_version = loaded.driver_max_version;
    p.contract_prerequisites = loaded.contract_prerequisites;
    p.match_rule = loaded.match_rule;
    p.enabled = loaded.enabled;
    p.is_external_toml = true;
    p.report_subgroup_size_32 = loaded.report_subgroup_size_32;
    p.structural_rules = loaded.structural_rules;
    p.target_entry_point = loaded.target_entry_point;
    p.required_subgroup_size = loaded.required_subgroup_size;
    p.require_full_subgroups = loaded.require_full_subgroups;
    p.shader_overrides = loaded.shader_overrides;
    return p;
}

std::vector<Wave32Profile> BuildActivePhase1Profiles() {
    std::vector<Wave32Profile> profiles;

    // 1. Single verified RTX Remix build (Minecraft Java RTX Remix).
    {
        Wave32Profile remix;
        remix.profile_id = "mc-rtx-remix-a00da12a";
        remix.backend = "dxvk_remix_translation";
        remix.driver_min_version = "26.10.0";
        remix.contract_prerequisites = {
            "verified_single_dxvk_remix_build",
            "verified_openrr_zero_override_coexistence",
            "verified_adrenalin_rdna4_driver_range",
        };
        remix.match_rule.profile_id = remix.profile_id;
        remix.match_rule.match_processes = {"javaw.exe"};
        remix.match_rule.match_module = "d3d9.dll";
        remix.match_rule.match_module_fingerprints = {"dxvk-remix", "DXVK_Remix", "remix-main+a00da12a"};
        remix.match_rule.require_all_fingerprints = false;
        remix.enabled = true;
        remix.report_subgroup_size_32 = true;
        remix.structural_rules = {
            "rtx_remix_compact_active_pixels_entry_scoped",
            "rtx_remix_mipgen_color_attachment",
        };
        remix.target_entry_point = "compact_active_pixels";
        remix.required_subgroup_size = 32;
        remix.require_full_subgroups = true;
        profiles.push_back(std::move(remix));
    }

    // 2. Explicit opt-in Window-A hardware validation fixture profile.
    // Never active unless BOTH env var REDRT_TEST_PROFILE (or RDNA4_RT_TEST_PROFILE)=phase1-fixture-wave32 is set
    // AND the running executable is the dedicated fixture binary.
    if (GetEnvWithLegacyFallback("REDRT_TEST_PROFILE", "RDNA4_RT_TEST_PROFILE") ==
        "phase1-fixture-wave32") {
        Wave32Profile fixture;
        fixture.profile_id = "phase1-fixture-wave32";
        fixture.backend = "native_vulkan";
        fixture.driver_min_version = "26.10.0";
        fixture.contract_prerequisites = {"window_a_phase1_fixture"};
        fixture.match_rule.profile_id = fixture.profile_id;
        fixture.match_rule.match_processes = {"rdna4_phase1_fixture.exe", "rdna4_layer_smoke.exe"};
        fixture.match_rule.match_module.clear();
        fixture.enabled = true;
        fixture.report_subgroup_size_32 = true;
        fixture.target_entry_point = "compact_active_pixels";
        fixture.required_subgroup_size = 32;
        fixture.require_full_subgroups = true;
        const std::string target_sha =
            GetEnvWithLegacyFallback("REDRT_TARGET_SHA256", "RDNA4_RT_TARGET_SHA256");
        if (!target_sha.empty()) {
            fixture.allowed_shader_sha256s.push_back(ToLowerHex(target_sha));
        }
        profiles.push_back(std::move(fixture));
    }

    return profiles;
}

uint32_t ComputeEffectiveApiVersion(uint32_t app_api_version, uint32_t phys_api_version) noexcept {
    const uint32_t app = (app_api_version == 0) ? VK_API_VERSION_1_0 : app_api_version;
    const uint32_t phys = (phys_api_version == 0) ? VK_API_VERSION_1_0 : phys_api_version;
    const uint32_t app_maj = VK_API_VERSION_MAJOR(app);
    const uint32_t app_min = VK_API_VERSION_MINOR(app);
    const uint32_t app_pat = VK_API_VERSION_PATCH(app);
    const uint32_t phy_maj = VK_API_VERSION_MAJOR(phys);
    const uint32_t phy_min = VK_API_VERSION_MINOR(phys);
    const uint32_t phy_pat = VK_API_VERSION_PATCH(phys);

    if (app_maj != phy_maj) {
        return (app_maj < phy_maj) ? app : phys;
    }
    if (app_min != phy_min) {
        return (app_min < phy_min) ? app : phys;
    }
    return (app_pat <= phy_pat) ? app : phys;
}

bool IsApiVersionAtLeast13(uint32_t api_version) noexcept {
    const uint32_t effective = (api_version == 0) ? VK_API_VERSION_1_0 : api_version;
    const uint32_t maj = VK_API_VERSION_MAJOR(effective);
    const uint32_t min = VK_API_VERSION_MINOR(effective);
    return (maj > 1u) || (maj == 1u && min >= 3u);
}

void ReadVulkanDriverVersion(const VkPhysicalDeviceDriverProperties& props, PhysDevCaps& caps) noexcept {
    caps.driver_id = props.driverID;
    caps.driver_version = {};
    caps.driver_version_known = false;
    const void* nul = std::memchr(props.driverInfo, '\0', sizeof(props.driverInfo));
    const size_t raw_len =
        nul ? static_cast<size_t>(static_cast<const char*>(nul) - props.driverInfo)
            : sizeof(props.driverInfo);
    std::string_view info(props.driverInfo, raw_len);
    if (props.driverID == VK_DRIVER_ID_MESA_RADV) {
        constexpr std::string_view prefix = "Mesa ";
        if (info.substr(0, prefix.size()) != prefix) {
            return;
        }
        info.remove_prefix(prefix.size());
    } else if (props.driverID == VK_DRIVER_ID_AMD_PROPRIETARY) {
        constexpr std::string_view prefix = "AMD Adrenalin ";
        if (info.substr(0, prefix.size()) == prefix) {
            info.remove_prefix(prefix.size());
        }
    } else {
        return;
    }
    // Strip trailing annotations such as " (LLPC)", "-devel (git-...)", "-arch1.1", "+...", "~...".
    const size_t suffix_pos = info.find_first_of(" (-+~");
    if (suffix_pos != std::string_view::npos) {
        info = info.substr(0, suffix_pos);
    }
    caps.driver_version_known = ParseDriverVersion(info, caps.driver_version);
}

bool IsDriverInProfileRange(const Wave32Profile& profile, const PhysDevCaps& caps) noexcept {
    if (profile.driver_min_version.empty() && profile.driver_max_version.empty()) {
        return true;
    }
    const VkDriverId expected = profile.driver_family == "mesa_radv"
        ? VK_DRIVER_ID_MESA_RADV : VK_DRIVER_ID_AMD_PROPRIETARY;
    if (caps.driver_id != expected || !caps.driver_version_known) {
        return false;
    }
    const auto& actual = caps.driver_version;
    DriverVersion bound{};
    if (!profile.driver_min_version.empty() &&
        (!ParseDriverVersion(profile.driver_min_version, bound) || actual < bound)) {
        return false;
    }
    return profile.driver_max_version.empty() ||
           (ParseDriverVersion(profile.driver_max_version, bound) && actual <= bound);
}

bool IsPhysDevWave32Eligible(const PhysDevCaps& caps) noexcept {
    if (caps.real_subgroup_size != 64u) {
        return false;
    }
    if (!IsApiVersionAtLeast13(caps.effective_api_version) && !caps.has_subgroup_size_control_ext) {
        return false;
    }
    if (caps.min_subgroup_size == 0 || caps.min_subgroup_size > 32u || caps.max_subgroup_size < 32u) {
        return false;
    }
    if ((caps.required_subgroup_size_stages & VK_SHADER_STAGE_COMPUTE_BIT) == 0) {
        return false;
    }
    if (!caps.subgroup_size_control || !caps.compute_full_subgroups) {
        return false;
    }
    if (caps.max_compute_workgroup_subgroups < 32u) {
        return false;
    }
    return true;
}

void InspectSubmittedDeviceFeatures(const VkDeviceCreateInfo* create_info,
                                    bool& out_subgroup_size_control,
                                    bool& out_compute_full_subgroups) noexcept {
    out_subgroup_size_control = false;
    out_compute_full_subgroups = false;
    if (!create_info || !create_info->pNext) {
        return;
    }
    std::unordered_set<const void*> seen;
    const auto* cur = static_cast<const VkBaseInStructure*>(create_info->pNext);
    size_t count = 0;
    while (cur != nullptr && count < kMaxPNextScanNodes) {
        if (!seen.insert(cur).second) {
            break;
        }
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            const auto* vk13 = reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(cur);
            if (vk13->subgroupSizeControl == VK_TRUE) {
                out_subgroup_size_control = true;
            }
            if (vk13->computeFullSubgroups == VK_TRUE) {
                out_compute_full_subgroups = true;
            }
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            const auto* ssc =
                reinterpret_cast<const VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
            if (ssc->subgroupSizeControl == VK_TRUE) {
                out_subgroup_size_control = true;
            }
            if (ssc->computeFullSubgroups == VK_TRUE) {
                out_compute_full_subgroups = true;
            }
        }
        cur = cur->pNext;
        ++count;
    }
}

DeviceCreateRewritePlan PrepareDeviceCreateInfoForWave32(const VkDeviceCreateInfo* orig_ci,
                                                         const PhysDevCaps& caps,
                                                         uint32_t effective_api_version) {
    DeviceCreateRewritePlan plan;
    if (!orig_ci) {
        plan.status = DeviceCreateRewriteStatus::kConflict;
        plan.detail_reason = "null VkDeviceCreateInfo";
        return plan;
    }
    plan.modified_ci = *orig_ci;

    if (!caps.subgroup_size_control || !caps.compute_full_subgroups) {
        plan.status = DeviceCreateRewriteStatus::kUnsupportedHardware;
        plan.detail_reason = "physical device lacks subgroupSizeControl or computeFullSubgroups";
        return plan;
    }

    // Pass 1: Read-only full-chain pre-check (cycles, max length, non-repeatable duplicates,
    // and Vulkan13Features vs SubgroupSizeControlFeatures mutual exclusion).
    std::unordered_set<const void*> seen_ptrs;
    std::unordered_set<int32_t> seen_stypes;
    const VkPhysicalDeviceVulkan13Features* vk13_node = nullptr;
    const VkPhysicalDeviceSubgroupSizeControlFeatures* ssc_node = nullptr;

    const auto* cur = static_cast<const VkBaseInStructure*>(orig_ci->pNext);
    size_t count = 0;
    while (cur != nullptr) {
        if (count >= kMaxPNextScanNodes) {
            plan.status = DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason = "VkDeviceCreateInfo::pNext exceeds max length 256";
            return plan;
        }
        if (!seen_ptrs.insert(cur).second) {
            plan.status = DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason = "cycle detected in VkDeviceCreateInfo::pNext";
            return plan;
        }
        const int32_t st = static_cast<int32_t>(cur->sType);
        if (!IsRepeatablePNextStruct(cur->sType)) {
            if (!seen_stypes.insert(st).second) {
                plan.status = DeviceCreateRewriteStatus::kConflict;
                plan.detail_reason = "duplicate non-repeatable sType in VkDeviceCreateInfo::pNext";
                return plan;
            }
        } else {
            seen_stypes.insert(st);
        }

        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            vk13_node = reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(cur);
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            ssc_node = reinterpret_cast<const VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
        }

        cur = cur->pNext;
        ++count;
    }

    // Gate #2a §3 Row 1: Both Vulkan13Features AND SubgroupSizeControlFeatures present -> conflict!
    if (vk13_node && ssc_node) {
        plan.status = DeviceCreateRewriteStatus::kConflict;
        plan.detail_reason =
            "promoted feature conflict: both VkPhysicalDeviceVulkan13Features and "
            "VkPhysicalDeviceSubgroupSizeControlFeatures present in pNext";
        return plan;
    }

    const std::vector<PNextConflictPair> kPromotedConflicts = {
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
    };

    const bool is_vk13_or_newer = IsApiVersionAtLeast13(effective_api_version);

    auto ensure_ext_if_needed = [&]() -> bool {
        if (is_vk13_or_newer) {
            return true;
        }
        if (HasExtensionName(orig_ci, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME)) {
            return true;
        }
        if (!caps.has_subgroup_size_control_ext) {
            plan.status = DeviceCreateRewriteStatus::kMissingExtension;
            plan.detail_reason =
                "effective_api_version < 1.3 and physical device does not expose "
                "VK_EXT_subgroup_size_control";
            return false;
        }
        plan.modified_extensions.reserve(static_cast<size_t>(orig_ci->enabledExtensionCount) + 1);
        if (orig_ci->ppEnabledExtensionNames && orig_ci->enabledExtensionCount > 0) {
            plan.modified_extensions.assign(
                orig_ci->ppEnabledExtensionNames,
                orig_ci->ppEnabledExtensionNames + orig_ci->enabledExtensionCount);
        }
        plan.modified_extensions.push_back(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
        plan.modified_ci.enabledExtensionCount =
            static_cast<uint32_t>(plan.modified_extensions.size());
        plan.modified_ci.ppEnabledExtensionNames = plan.modified_extensions.data();
        plan.extension_added = true;
        return true;
    };

    // Gate #2a §3 Row 2: Existing VkPhysicalDeviceVulkan13Features.
    if (vk13_node) {
        if (vk13_node->subgroupSizeControl == VK_TRUE &&
            vk13_node->computeFullSubgroups == VK_TRUE) {
            plan.status = DeviceCreateRewriteStatus::kIdempotentNoCopy;
            plan.detail_reason = "idempotent zero-copy: Vulkan13Features already enabled both bits";
            return plan;
        }
        const auto copy_status = PNextPrefixCopy::Build(
            orig_ci->pNext,
            {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES},
            kPromotedConflicts,
            plan.prefix_copy);
        if (copy_status != PNextPrefixCopyStatus::kCopiedPrefix) {
            plan.status = copy_status == PNextPrefixCopyStatus::kUnknownPrefix
                              ? DeviceCreateRewriteStatus::kUnknownPrefix
                              : DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason =
                "unable to safely prefix-copy pNext up to VkPhysicalDeviceVulkan13Features "
                "(unknown prefix node or conflict)";
            return plan;
        }
        auto* mut_vk13 = static_cast<VkPhysicalDeviceVulkan13Features*>(
            plan.prefix_copy.FindMutable(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES));
        if (!mut_vk13) {
            plan.status = DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason = "internal error locating copied Vulkan13Features";
            return plan;
        }
        mut_vk13->subgroupSizeControl = VK_TRUE;
        mut_vk13->computeFullSubgroups = VK_TRUE;
        plan.modified_ci.pNext = plan.prefix_copy.Head();
        plan.status = DeviceCreateRewriteStatus::kModified;
        plan.detail_reason = "enabled subgroupSizeControl+computeFullSubgroups on prefix-copied Vulkan13Features";
        return plan;
    }

    // Gate #2a §3 Row 3: Existing VkPhysicalDeviceSubgroupSizeControlFeatures.
    if (ssc_node) {
        if (!ensure_ext_if_needed()) {
            return plan;
        }
        if (ssc_node->subgroupSizeControl == VK_TRUE &&
            ssc_node->computeFullSubgroups == VK_TRUE) {
            plan.status = plan.extension_added ? DeviceCreateRewriteStatus::kModified
                                               : DeviceCreateRewriteStatus::kIdempotentNoCopy;
            plan.detail_reason = plan.extension_added
                                     ? "idempotent pNext + appended VK_EXT_subgroup_size_control"
                                     : "idempotent zero-copy: SubgroupSizeControlFeatures already enabled both bits";
            return plan;
        }
        const auto copy_status = PNextPrefixCopy::Build(
            orig_ci->pNext,
            {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
            kPromotedConflicts,
            plan.prefix_copy);
        if (copy_status != PNextPrefixCopyStatus::kCopiedPrefix) {
            plan.status = copy_status == PNextPrefixCopyStatus::kUnknownPrefix
                              ? DeviceCreateRewriteStatus::kUnknownPrefix
                              : DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason =
                "unable to safely prefix-copy pNext up to "
                "VkPhysicalDeviceSubgroupSizeControlFeatures (unknown prefix node or conflict)";
            return plan;
        }
        auto* mut_ssc = static_cast<VkPhysicalDeviceSubgroupSizeControlFeatures*>(
            plan.prefix_copy.FindMutable(
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES));
        if (!mut_ssc) {
            plan.status = DeviceCreateRewriteStatus::kConflict;
            plan.detail_reason = "internal error locating copied SubgroupSizeControlFeatures";
            return plan;
        }
        mut_ssc->subgroupSizeControl = VK_TRUE;
        mut_ssc->computeFullSubgroups = VK_TRUE;
        plan.modified_ci.pNext = plan.prefix_copy.Head();
        plan.status = DeviceCreateRewriteStatus::kModified;
        plan.detail_reason =
            "enabled subgroupSizeControl+computeFullSubgroups on prefix-copied SubgroupSizeControlFeatures";
        return plan;
    }

    // Gate #2a §3 Row 4: Neither present -> prepend standalone VkPhysicalDeviceSubgroupSizeControlFeatures.
    if (!ensure_ext_if_needed()) {
        return plan;
    }
    plan.prepended_ssc = std::make_unique<VkPhysicalDeviceSubgroupSizeControlFeatures>();
    plan.prepended_ssc->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    plan.prepended_ssc->pNext = const_cast<void*>(orig_ci->pNext);
    plan.prepended_ssc->subgroupSizeControl = VK_TRUE;
    plan.prepended_ssc->computeFullSubgroups = VK_TRUE;
    plan.modified_ci.pNext = plan.prepended_ssc.get();
    plan.status = DeviceCreateRewriteStatus::kModified;
    plan.detail_reason = "prepended standalone VkPhysicalDeviceSubgroupSizeControlFeatures (zero caller node copy)";
    return plan;
}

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
                                       std::string& out_error_reason) {
    out_clear_allow_varying = false;
    out_want_full_subgroups = false;
    out_error_reason.clear();

    const uint32_t req_size = target_subgroup_size;
    if (req_size == 0 || (req_size & (req_size - 1u)) != 0) {
        out_error_reason = "invalid non-power-of-two requiredSubgroupSize";
        return false;
    }

    // VUID-VkPipelineShaderStageCreateInfo-pNext-02754:
    const bool has_allow_varying =
        (stage_flags & VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT) != 0;
    if (has_allow_varying) {
        if (caller_already_supplied_req_size) {
            out_error_reason =
                "VUID-02754 violation: caller supplied requiredSubgroupSize with ALLOW_VARYING_SUBGROUP_SIZE_BIT";
            return false;
        }
        if (policy_allow_clear_varying ||
            IsAllowVaryingWhitelisted(profile, sha256_hex, entry_point, local_x, local_y, local_z)) {
            out_clear_allow_varying = true;
        } else {
            out_error_reason =
                "VUID-02754 conservative reject: ALLOW_VARYING_SUBGROUP_SIZE_BIT set without verified whitelist";
            return false;
        }
    }

    // VUID-VkPipelineShaderStageCreateInfo-pNext-02755:
    if (!dev_state.enabled_subgroup_size_control) {
        out_error_reason = "VUID-02755 violation: subgroupSizeControl not enabled on logical VkDevice";
        return false;
    }
    if ((dev_state.phys_caps.required_subgroup_size_stages & VK_SHADER_STAGE_COMPUTE_BIT) == 0) {
        out_error_reason =
            "VUID-02755 violation: VK_SHADER_STAGE_COMPUTE_BIT missing from requiredSubgroupSizeStages";
        return false;
    }

    // VUID-VkPipelineShaderStageCreateInfo-pNext-02756:
    if (dev_state.phys_caps.min_subgroup_size == 0 ||
        req_size < dev_state.phys_caps.min_subgroup_size ||
        req_size > dev_state.phys_caps.max_subgroup_size) {
        out_error_reason = "VUID-02756 violation: requiredSubgroupSize outside [minSubgroupSize, maxSubgroupSize]";
        return false;
    }
    if (local_x == 0 || local_y == 0 || local_z == 0) {
        out_error_reason = "VUID-02756 violation: non-positive local workgroup dimension";
        return false;
    }
    uint64_t xy = 0;
    uint64_t xyz = 0;
    if (!SafeMulU64(static_cast<uint64_t>(local_x), static_cast<uint64_t>(local_y), xy) ||
        !SafeMulU64(xy, static_cast<uint64_t>(local_z), xyz) || xyz == 0) {
        out_error_reason = "VUID-02756 violation: workgroup invocation count overflow";
        return false;
    }
    const uint64_t required_subgroups = (xyz - 1ULL) / static_cast<uint64_t>(req_size) + 1ULL;
    if (required_subgroups > static_cast<uint64_t>(dev_state.phys_caps.max_compute_workgroup_subgroups)) {
        out_error_reason =
            "VUID-02756 violation: ceil(X*Y*Z / requiredSubgroupSize) exceeds maxComputeWorkgroupSubgroups";
        return false;
    }

    // VUID-VkPipelineShaderStageCreateInfo-flags-02757 & 02785:
    const bool caller_has_full =
        (stage_flags & VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT) != 0;
    out_want_full_subgroups = caller_already_supplied_req_size
                                  ? caller_has_full
                                  : (policy_require_full_subgroups || caller_has_full);
    if (out_want_full_subgroups) {
        if (!dev_state.enabled_compute_full_subgroups) {
            out_error_reason =
                "VUID-02757/02785 violation: computeFullSubgroups not enabled on logical VkDevice";
            return false;
        }
        if ((local_x % req_size) != 0) {
            out_error_reason =
                "VUID-02757/02785 violation: specialized LocalSize.x is not a multiple of requiredSubgroupSize";
            return false;
        }
    }

    return true;
}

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
                             std::string& out_error_reason) {
    return ValidateSubgroupOverrideVuidRules(
        dev_state, profile, profile.required_subgroup_size, profile.require_full_subgroups,
        /*policy_allow_clear_varying=*/false, stage_flags, sha256_hex, entry_point,
        local_x, local_y, local_z, caller_already_supplied_req_size,
        out_clear_allow_varying, out_want_full_subgroups, out_error_reason);
}

ComputePipelineBatchPlan PlanComputePipelinesForWave32(VkDevice device,
                                                       const DeviceWave32State& dev_state,
                                                       const Wave32Profile& profile,
                                                       const ShaderModuleTable& shader_table,
                                                       uint32_t create_info_count,
                                                       const VkComputePipelineCreateInfo* p_create_infos) {
    ComputePipelineBatchPlan plan;
    if (!p_create_infos || create_info_count == 0) {
        return plan;
    }

    // Reserve upfront for strict pNext pointer stability (zero reallocation ever).
    plan.modified_infos.reserve(create_info_count);
    plan.req_size_nodes.reserve(create_info_count);
    plan.decisions.reserve(create_info_count);

    for (uint32_t i = 0; i < create_info_count; ++i) {
        const VkComputePipelineCreateInfo& ci = p_create_infos[i];
        plan.modified_infos.push_back(ci);
        plan.req_size_nodes.push_back(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo{});
        plan.decisions.push_back(PipelineSlotDecision{});

        VkComputePipelineCreateInfo& mod_ci = plan.modified_infos[i];
        auto& req_node = plan.req_size_nodes[i];
        auto& dec = plan.decisions[i];

        const char* raw_entry = ci.stage.pName ? ci.stage.pName : "";
        dec.entry_point = raw_entry;
        dec.spec_hash = ComputeSpecializationHashHex(ci.stage.pSpecializationInfo);

        const bool has_pipeline_binary =
            FindStructInPNextSafe(ci.pNext, VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR) != nullptr;
        const auto* existing_req =
            reinterpret_cast<const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*>(
                FindStructInPNextSafe(
                    ci.stage.pNext,
                    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO));
        const bool stage_has_ssc_flags =
            (ci.stage.flags & (VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT |
                               VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT)) != 0;

        dec.has_subgroup_size_control = (existing_req != nullptr) || stage_has_ssc_flags;
        dec.caller_required_subgroup_size = existing_req ? existing_req->requiredSubgroupSize : 0u;
        dec.applied_required_subgroup_size = dec.caller_required_subgroup_size;

        // 1. Explicit non-standard path bypasses (always safe unmodified passthrough!).
        if (has_pipeline_binary) {
            dec.bypass_pipeline_binary = true;
            dec.action = PipelineSlotAction::kNonTargetPassthrough;
            dec.reason = "VkPipelineBinaryInfoKHR safe bypass -> passthrough";
            continue;
        }
        if (ci.stage.module == VK_NULL_HANDLE) {
            dec.bypass_null_module = true;
            dec.action = PipelineSlotAction::kNonTargetPassthrough;
            dec.reason = "VK_NULL_HANDLE module safe bypass -> passthrough";
            continue;
        }

        // 2. Look up tracked SPIR-V module & perform entry-scoped static scan.
        auto mod_opt = shader_table.FindModule(device, ci.stage.module);
        SpirvEntryScanResult scan{};
        if (mod_opt.has_value()) {
            dec.sha256_hex = mod_opt->sha256_hex;
            dec.spirv_bytes = mod_opt->code_size_bytes;
            if (!mod_opt->spirv_words.empty()) {
                scan = ScanSpirvEntryPoint(
                    mod_opt->spirv_words.data(), mod_opt->spirv_words.size(),
                    kSpvExecutionModelGLCompute, raw_entry, ci.stage.pSpecializationInfo);
                if (scan.valid_spirv && scan.entry_found) {
                    dec.has_ballot = scan.has_group_non_uniform_ballot;
                    dec.has_ray_query = scan.has_ray_query;
                    dec.used_builtin_workgroup_size = scan.used_builtin_workgroup_size;
                    if (scan.has_resolved_local_size) {
                        dec.local_size_resolved = true;
                        dec.local_x = scan.resolved_local_size_x;
                        dec.local_y = scan.resolved_local_size_y;
                        dec.local_z = scan.resolved_local_size_z;
                    }
                }
            }
        }

        auto apply_slot_override = [&](uint32_t target_wave_size,
                                       bool want_full_policy,
                                       bool allow_clear_varying_policy,
                                       const std::string& rule_label) {
            dec.matched_rule_name = rule_label;

            // Case A: Caller already supplied requiredSubgroupSize.
            if (existing_req != nullptr) {
                if (existing_req->requiredSubgroupSize != target_wave_size) {
                    // Phase 2 contract: NEVER masquerade WaveSize policy mismatch as OOM!
                    dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                    dec.reason = "policy mismatch: caller requested requiredSubgroupSize=" +
                                 std::to_string(existing_req->requiredSubgroupSize) +
                                 " (profile wants " + std::to_string(target_wave_size) +
                                 ") -> unmodified passthrough";
                    return;
                }
                const uint32_t lx = dec.local_size_resolved ? dec.local_x : target_wave_size;
                const uint32_t ly = dec.local_size_resolved ? dec.local_y : 1u;
                const uint32_t lz = dec.local_size_resolved ? dec.local_z : 1u;
                bool clear_av = false;
                bool want_full = false;
                std::string vuid_err;
                if (!ValidateSubgroupOverrideVuidRules(
                        dev_state, profile, target_wave_size, want_full_policy,
                        allow_clear_varying_policy, ci.stage.flags, dec.sha256_hex,
                        dec.entry_point, lx, ly, lz,
                        /*caller_already_supplied_req_size=*/true,
                        clear_av, want_full, vuid_err)) {
                    dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                    dec.reason = "caller req=" + std::to_string(target_wave_size) +
                                 " VUID conflict (" + vuid_err + ") -> unmodified passthrough";
                    return;
                }
                dec.action = PipelineSlotAction::kCallerHonoredWave32;
                dec.applied_required_subgroup_size = existing_req->requiredSubgroupSize;
                dec.reason = "caller already supplied legal requiredSubgroupSize=" +
                             std::to_string(target_wave_size) + " -> passthrough";
                return;
            }

            // Case B: Layer injects requiredSubgroupSize for this single slot only.
            if (!dec.local_size_resolved) {
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "SPIR-V entry or specialized LocalSize unresolved -> unmodified passthrough";
                return;
            }

            bool clear_allow_varying = false;
            bool want_full_subgroups = false;
            std::string vuid_err;
            if (!ValidateSubgroupOverrideVuidRules(
                    dev_state, profile, target_wave_size, want_full_policy,
                    allow_clear_varying_policy, ci.stage.flags, dec.sha256_hex,
                    dec.entry_point, dec.local_x, dec.local_y, dec.local_z,
                    /*caller_already_supplied_req_size=*/false,
                    clear_allow_varying, want_full_subgroups, vuid_err)) {
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "VUID gate rejected override (" + vuid_err +
                             ") -> unmodified passthrough";
                return;
            }

            // Safe per-slot rewrite! req_size_nodes was pre-reserved so &req_node is pointer-stable.
            req_node.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
            req_node.pNext = const_cast<void*>(ci.stage.pNext);
            req_node.requiredSubgroupSize = target_wave_size;
            mod_ci.stage.pNext = &req_node;

            if (clear_allow_varying) {
                mod_ci.stage.flags &= ~VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT;
                dec.cleared_allow_varying_bit = true;
            }
            if (want_full_subgroups) {
                mod_ci.stage.flags |= VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
            }

            dec.applied_required_subgroup_size = target_wave_size;
            dec.has_subgroup_size_control = true;
            dec.action = (target_wave_size == 64u) ? PipelineSlotAction::kRewrittenWave64
                                                   : PipelineSlotAction::kRewrittenWave32;
            dec.reason = "injected requiredSubgroupSize=" + std::to_string(target_wave_size);
            plan.any_modified = true;
        };

        // 3. Phase 2 Per-Slot SHA-256 (+ optional entry / spec_hash / LocalSize) Override Matching.
        if (ci.stage.stage == VK_SHADER_STAGE_COMPUTE_BIT && !profile.shader_overrides.empty()) {
            const ShaderOverrideRule* matched_rule = MatchBestShaderOverride(
                profile, dec.sha256_hex, dec.entry_point, dec.spec_hash,
                dec.local_size_resolved, dec.local_x, dec.local_y, dec.local_z);
            if (matched_rule != nullptr) {
                const std::string label =
                    matched_rule->name.empty() ? matched_rule->sha256_hex : matched_rule->name;
                apply_slot_override(matched_rule->wave_size,
                                    matched_rule->require_full_subgroups,
                                    matched_rule->allow_clear_varying_bit,
                                    label);
                continue;
            }
        }

        // 4. Legacy/Remix Verified-Build Entry-Point Rule (ONLY when device_promised_wave32 == true).
        const bool is_promised_entry_target =
            dev_state.device_promised_wave32 &&
            (ci.stage.stage == VK_SHADER_STAGE_COMPUTE_BIT) &&
            !profile.target_entry_point.empty() &&
            (dec.entry_point == profile.target_entry_point);

        if (is_promised_entry_target) {
            if (!mod_opt.has_value() || mod_opt->spirv_words.empty()) {
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "target VkShaderModule not tracked in ShaderModuleTable -> passthrough";
                continue;
            }
            if (!IsSha256Allowed(profile, dec.sha256_hex)) {
                // Phase 2 contract: NEVER masquerade SHA-256 mismatch as VK_ERROR_OUT_OF_HOST_MEMORY!
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "policy mismatch: target SHA-256 not in allowlist (" +
                             dec.sha256_hex + ") -> unmodified passthrough";
                continue;
            }
            if (profile.require_expected_local_size &&
                (!dec.local_size_resolved ||
                 dec.local_x != profile.expected_local_size_x ||
                 dec.local_y != profile.expected_local_size_y ||
                 dec.local_z != profile.expected_local_size_z)) {
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "policy mismatch: specialized LocalSize mismatch -> unmodified passthrough";
                continue;
            }
            apply_slot_override(profile.required_subgroup_size,
                                profile.require_full_subgroups,
                                /*allow_clear_varying_policy=*/false,
                                profile.target_entry_point);
            continue;
        }

        // 4b. Opt-in RTX Remix universal structural rule ("rtx_remix_sparse_32x32_ballot"):
        // Matches RTX Remix's sparse compaction compute shader regardless of compiled SPIR-V
        // entry-point name (e.g. "main" in Steam Portal with RTX vs "compact_active_pixels" in MC RTX)
        // strictly gated on dxvk_remix_translation + promised Wave32 + static 32x32x1 + Ballot + VUIDs.
        const bool has_remix_sparse_32x32_ballot_rule =
            std::find(profile.structural_rules.begin(), profile.structural_rules.end(),
                      "rtx_remix_sparse_32x32_ballot") != profile.structural_rules.end();
        const bool is_remix_structural_target =
            dev_state.device_promised_wave32 &&
            has_remix_sparse_32x32_ballot_rule &&
            (profile.backend == "dxvk_remix_translation") &&
            (ci.stage.stage == VK_SHADER_STAGE_COMPUTE_BIT) &&
            dec.local_size_resolved &&
            !dec.used_builtin_workgroup_size &&
            (dec.local_x == 32u) &&
            (dec.local_y == 32u) &&
            (dec.local_z == 1u) &&
            dec.has_ballot;

        if (is_remix_structural_target) {
            if (!IsSha256Allowed(profile, dec.sha256_hex)) {
                dec.action = PipelineSlotAction::kPolicyMismatchPassthrough;
                dec.reason = "policy mismatch: structural target SHA-256 not in allowlist (" +
                             dec.sha256_hex + ") -> unmodified passthrough";
                continue;
            }
            apply_slot_override(profile.required_subgroup_size,
                                profile.require_full_subgroups,
                                /*allow_clear_varying_policy=*/false,
                                "rtx_remix_sparse_32x32_ballot");
            continue;
        }

        // 5. Unmatched slot -> strict unmodified passthrough (+ read-only 32x32+Ballot discovery log).
        dec.action = PipelineSlotAction::kNonTargetPassthrough;
        if (dev_state.device_promised_wave32 &&
            dec.local_size_resolved &&
            dec.local_x == 32u &&
            dec.local_y == 32u &&
            dec.has_ballot) {
            dec.discovery_fingerprint_hit = true;
            dec.reason =
                "non-target structural fingerprint (32x32+Ballot) read-only discovery -> passthrough";
        }
    }

    return plan;
}

bool ShouldAddMipgenColorAttachmentUsage(const Wave32Profile& profile,
                                         const VkImageCreateInfo* create_info,
                                         PFN_vkGetPhysicalDeviceFormatProperties get_fmt_props,
                                         PFN_vkGetPhysicalDeviceImageFormatProperties2 get_image_fmt_props,
                                         VkPhysicalDevice phys) noexcept {
    if (!profile.enabled ||
        profile.backend != "dxvk_remix_translation" ||
        !create_info ||
        !get_fmt_props || !get_image_fmt_props ||
        phys == VK_NULL_HANDLE) {
        return false;
    }

    const bool has_rule =
        std::find(profile.structural_rules.begin(), profile.structural_rules.end(),
                  "rtx_remix_mipgen_color_attachment") != profile.structural_rules.end();
    if (!has_rule) {
        return false;
    }

    // Only 2D OPTIMAL mipmapped 1x textures with SAMPLED + TRANSFER_DST and without
    // COLOR_ATTACHMENT / DEPTH_STENCIL / TRANSIENT / sparse / block-texel-view flags.
    if (create_info->imageType != VK_IMAGE_TYPE_2D ||
        create_info->tiling != VK_IMAGE_TILING_OPTIMAL ||
        create_info->mipLevels <= 1u ||
        create_info->samples != VK_SAMPLE_COUNT_1_BIT) {
        return false;
    }

    const VkImageUsageFlags usage = create_info->usage;
    if ((usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0 ||
        (usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0 ||
        (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0 ||
        (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0 ||
        (usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) != 0) {
        return false;
    }

    constexpr VkImageCreateFlags kDisallowedFlags =
        VK_IMAGE_CREATE_ALIAS_BIT |
        VK_IMAGE_CREATE_DISJOINT_BIT |
        VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT |
        VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
        VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
        VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
    if ((create_info->flags & kDisallowedFlags) != 0) {
        return false;
    }

    // Only the format list can be carried over to the image format query.
    const VkImageFormatListCreateInfo* fmt_list = nullptr;
    if (create_info->pNext) {
        const auto* node = static_cast<const VkBaseInStructure*>(create_info->pNext);
        if (node->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO || node->pNext) {
            return false;
        }
        fmt_list = reinterpret_cast<const VkImageFormatListCreateInfo*>(node);
    }
    if ((create_info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 &&
        (!fmt_list || fmt_list->viewFormatCount == 0)) {
        return false;
    }

    // Verify physical device supports COLOR_ATTACHMENT on the base format (rejects BCn, depth, etc.).
    VkFormatProperties fp{};
    get_fmt_props(phys, create_info->format, &fp);
    if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0) {
        return false;
    }

    // A view can inherit the injected usage even when EXTENDED_USAGE is set.
    if (fmt_list && fmt_list->viewFormatCount > 0) {
        if (!fmt_list->pViewFormats) {
            return false;
        }
        for (uint32_t i = 0; i < fmt_list->viewFormatCount; ++i) {
            VkFormatProperties vfp{};
            get_fmt_props(phys, fmt_list->pViewFormats[i], &vfp);
            if ((vfp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0) {
                return false;
            }
        }
    }

    VkPhysicalDeviceImageFormatInfo2 query{};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    query.pNext = fmt_list;
    query.format = create_info->format;
    query.type = create_info->imageType;
    query.tiling = create_info->tiling;
    query.usage = usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    query.flags = create_info->flags;
    VkImageFormatProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    if (get_image_fmt_props(phys, &query, &properties) != VK_SUCCESS) {
        return false;
    }
    const auto& limits = properties.imageFormatProperties;
    return create_info->extent.width <= limits.maxExtent.width &&
           create_info->extent.height <= limits.maxExtent.height &&
           create_info->extent.depth <= limits.maxExtent.depth &&
           create_info->mipLevels <= limits.maxMipLevels &&
           create_info->arrayLayers <= limits.maxArrayLayers &&
           (limits.sampleCounts & create_info->samples) != 0;
}

}  // namespace rdna4
