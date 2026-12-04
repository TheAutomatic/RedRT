#include "common/pnext_utils.h"

#include <vulkan/vk_layer.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unordered_set>

namespace rdna4 {

namespace {

constexpr size_t kMaxChainLength = 256;

bool ContainsSType(const std::vector<VkStructureType>& list, VkStructureType sType) noexcept {
    return std::find(list.begin(), list.end(), sType) != list.end();
}

}  // namespace

void PNextPrefixCopy::AlignedDeleter::operator()(uint8_t* ptr) const noexcept {
    ::operator delete[](ptr, std::align_val_t{alignof(std::max_align_t)});
}

bool IsRepeatablePNextStruct(VkStructureType sType) noexcept {
    switch (sType) {
        case VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO:
        case VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO:
        case VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO:
        case VK_STRUCTURE_TYPE_DEVICE_DEVICE_MEMORY_REPORT_CREATE_INFO_EXT:
            return true;
        default:
            return false;
    }
}

size_t LookupKnownStructSize(VkStructureType sType,
                             const std::vector<PNextSizeEntry>& extra_sizes) noexcept {
    for (const auto& entry : extra_sizes) {
        if (entry.sType == sType) {
            return entry.size;
        }
    }

    switch (sType) {
        // Loader structures (read-only link preservation)
        case VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO:
            return sizeof(VkLayerInstanceCreateInfo);
        case VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO:
            return sizeof(VkLayerDeviceCreateInfo);

        // Repeatable VkDeviceCreateInfo structs (VUID-VkDeviceCreateInfo-sType-unique)
        case VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO:
            return sizeof(VkDevicePrivateDataCreateInfo);
        case VK_STRUCTURE_TYPE_DEVICE_DEVICE_MEMORY_REPORT_CREATE_INFO_EXT:
            return sizeof(VkDeviceDeviceMemoryReportCreateInfoEXT);

        // Core & promoted device/feature creation structs
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2:
            return sizeof(VkPhysicalDeviceFeatures2);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
            return sizeof(VkPhysicalDeviceVulkan11Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
            return sizeof(VkPhysicalDeviceVulkan12Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
            return sizeof(VkPhysicalDeviceVulkan13Features);
#ifdef VK_VERSION_1_4
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES:
            return sizeof(VkPhysicalDeviceVulkan14Features);
#endif
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES:
            return sizeof(VkPhysicalDeviceSubgroupSizeControlFeatures);
        case VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO:
            return sizeof(VkDeviceGroupDeviceCreateInfo);

        // Common split feature structs frequently prepended by Remix / OpenRR
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
            return sizeof(VkPhysicalDevice16BitStorageFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES:
            return sizeof(VkPhysicalDevice8BitStorageFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES:
            return sizeof(VkPhysicalDeviceShaderFloat16Int8Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES:
            return sizeof(VkPhysicalDeviceBufferDeviceAddressFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES:
            return sizeof(VkPhysicalDeviceVulkanMemoryModelFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES:
            return sizeof(VkPhysicalDeviceShaderAtomicInt64Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
            return sizeof(VkPhysicalDeviceDescriptorIndexingFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES:
            return sizeof(VkPhysicalDeviceHostQueryResetFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES:
            return sizeof(VkPhysicalDeviceScalarBlockLayoutFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
            return sizeof(VkPhysicalDeviceSynchronization2Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES:
            return sizeof(VkPhysicalDeviceDynamicRenderingFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES:
            return sizeof(VkPhysicalDeviceMaintenance4Features);
#ifdef VK_KHR_maintenance5
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceMaintenance5FeaturesKHR);
#endif
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES:
            return sizeof(VkPhysicalDevicePrivateDataFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES:
            return sizeof(VkPhysicalDevicePipelineCreationCacheControlFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
            return sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES:
            return sizeof(VkPhysicalDeviceUniformBufferStandardLayoutFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES:
            return sizeof(VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES:
            return sizeof(VkPhysicalDeviceZeroInitializeWorkgroupMemoryFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES:
            return sizeof(VkPhysicalDeviceInlineUniformBlockFeatures);
#ifdef VK_KHR_cooperative_matrix
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceCooperativeMatrixFeaturesKHR);
#endif
#ifdef VK_KHR_workgroup_memory_explicit_layout
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR);
#endif
#ifdef VK_KHR_pipeline_binary
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR:
            return sizeof(VkPhysicalDevicePipelineBinaryFeaturesKHR);
#endif
#ifdef VK_EXT_shader_float8
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceShaderFloat8FeaturesEXT);
#endif
#ifdef VK_KHR_acceleration_structure
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceAccelerationStructureFeaturesKHR);
#endif
#ifdef VK_KHR_ray_tracing_pipeline
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceRayTracingPipelineFeaturesKHR);
#endif
#ifdef VK_KHR_ray_query
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceRayQueryFeaturesKHR);
#endif
#ifdef VK_EXT_robustness2
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceRobustness2FeaturesEXT);
#endif
#ifdef VK_VERSION_1_2
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES:
            return sizeof(VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures);
#endif
#ifdef VK_EXT_extended_dynamic_state
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT);
#endif
#ifdef VK_EXT_extended_dynamic_state2
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT);
#endif
#ifdef VK_EXT_extended_dynamic_state3
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT);
#endif
#ifdef VK_EXT_custom_border_color
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceCustomBorderColorFeaturesEXT);
#endif
#ifdef VK_EXT_transform_feedback
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceTransformFeedbackFeaturesEXT);
#endif
#ifdef VK_EXT_memory_priority
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceMemoryPriorityFeaturesEXT);
#endif
#ifdef VK_EXT_pageable_device_local_memory
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT:
            return sizeof(VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT);
#endif
#ifdef VK_KHR_ray_tracing_maintenance1
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_MAINTENANCE_1_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR);
#endif
#ifdef VK_KHR_ray_tracing_position_fetch
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR);
#endif
#ifdef VK_EXT_opacity_micromap
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceOpacityMicromapFeaturesEXT);
#endif
#ifdef VK_KHR_shader_clock
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceShaderClockFeaturesKHR);
#endif
#ifdef VK_EXT_shader_atomic_float
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceShaderAtomicFloatFeaturesEXT);
#endif
#ifdef VK_KHR_shader_subgroup_uniform_control_flow
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR);
#endif
#ifdef VK_EXT_graphics_pipeline_library
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT);
#endif
#ifdef VK_EXT_swapchain_maintenance1
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT);
#endif
#ifdef VK_EXT_mutable_descriptor_type
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT:
            return sizeof(VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT);
#endif
#ifdef VK_AMD_memory_overallocation_behavior
        case VK_STRUCTURE_TYPE_DEVICE_MEMORY_OVERALLOCATION_CREATE_INFO_AMD:
            return sizeof(VkDeviceMemoryOverallocationCreateInfoAMD);
#endif
#ifdef VK_KHR_pipeline_binary
        case VK_STRUCTURE_TYPE_DEVICE_PIPELINE_BINARY_INTERNAL_CACHE_CONTROL_KHR:
            return sizeof(VkDevicePipelineBinaryInternalCacheControlKHR);
#endif
#ifdef VK_KHR_maintenance6
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR:
            return sizeof(VkPhysicalDeviceMaintenance6FeaturesKHR);
#endif

        // Physical device property structs
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2:
            return sizeof(VkPhysicalDeviceProperties2);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES:
            return sizeof(VkPhysicalDeviceSubgroupProperties);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES:
            return sizeof(VkPhysicalDeviceVulkan11Properties);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES:
            return sizeof(VkPhysicalDeviceVulkan12Properties);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES:
            return sizeof(VkPhysicalDeviceVulkan13Properties);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES:
            return sizeof(VkPhysicalDeviceSubgroupSizeControlProperties);

        // Pipeline shader stage structs
        case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO:
            return sizeof(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo);
        case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO:
            return sizeof(VkShaderModuleCreateInfo);

        default:
            return 0;
    }
}

PNextPrefixCopyStatus PNextPrefixCopy::Build(
    const void* original_head,
    const std::vector<VkStructureType>& target_stypes,
    const std::vector<PNextConflictPair>& conflict_pairs,
    PNextPrefixCopy& out_copy,
    const std::vector<PNextSizeEntry>& extra_sizes) {
    out_copy = PNextPrefixCopy{};

    if (!original_head) {
        return PNextPrefixCopyStatus::kEmptyChain;
    }

    // Pass 1: traverse entire chain read-only, check cycles/duplicates/conflicts, locate last target.
    std::vector<const VkBaseInStructure*> nodes;
    std::unordered_set<const void*> seen_ptrs;
    std::unordered_set<int32_t> seen_stypes;

    int last_target_index = -1;
    std::unordered_set<int32_t> seen_targets;

    const auto* cur = static_cast<const VkBaseInStructure*>(original_head);
    while (cur != nullptr) {
        if (nodes.size() >= kMaxChainLength) {
            return PNextPrefixCopyStatus::kConflictSafePassthrough;
        }
        if (!seen_ptrs.insert(cur).second) {
            // Cycle detected in pNext chain -> refuse to rewrite.
            return PNextPrefixCopyStatus::kConflictSafePassthrough;
        }

        const int32_t st = static_cast<int32_t>(cur->sType);
        if (!IsRepeatablePNextStruct(cur->sType)) {
            if (!seen_stypes.insert(st).second) {
                // Non-repeatable duplicate sType violates VUID-VkDeviceCreateInfo-sType-unique.
                return PNextPrefixCopyStatus::kConflictSafePassthrough;
            }
        } else {
            seen_stypes.insert(st);
        }

        if (ContainsSType(target_stypes, cur->sType)) {
            if (!seen_targets.insert(st).second) {
                // Duplicate target sType in chain -> ambiguous/conflicting, safe passthrough.
                return PNextPrefixCopyStatus::kConflictSafePassthrough;
            }
            last_target_index = static_cast<int>(nodes.size());
        }

        nodes.push_back(cur);
        cur = cur->pNext;
    }

    // Check declared conflict pairs across the whole chain.
    for (const auto& pair : conflict_pairs) {
        if (seen_stypes.count(static_cast<int32_t>(pair.a)) &&
            seen_stypes.count(static_cast<int32_t>(pair.b))) {
            return PNextPrefixCopyStatus::kConflictSafePassthrough;
        }
    }

    if (last_target_index < 0) {
        out_copy.head_ = original_head;
        out_copy.readonly_tail_ = original_head;
        return PNextPrefixCopyStatus::kNoTargetPresent;
    }

    // Pass 2: verify every node in prefix [0..last_target_index] has a known struct size.
    // Unknown sType before/at a target means we cannot safely copy or rewrite its pNext.
    std::vector<size_t> prefix_sizes;
    prefix_sizes.reserve(static_cast<size_t>(last_target_index + 1));
    for (int i = 0; i <= last_target_index; ++i) {
        const size_t sz = LookupKnownStructSize(nodes[static_cast<size_t>(i)]->sType, extra_sizes);
        if (sz < sizeof(VkBaseOutStructure)) {
            return PNextPrefixCopyStatus::kConflictSafePassthrough;
        }
        prefix_sizes.push_back(sz);
    }

    // Pass 3: shallow-copy prefix [0..last_target_index] and attach tail read-only.
    out_copy.buffers_.reserve(prefix_sizes.size());
    for (size_t i = 0; i < prefix_sizes.size(); ++i) {
        const size_t sz = prefix_sizes[i];
        auto* mem = static_cast<uint8_t*>(
            ::operator new[](sz, std::align_val_t{alignof(std::max_align_t)}));
        std::memcpy(mem, nodes[i], sz);
        out_copy.buffers_.emplace_back(mem);
    }

    // Relink pNext pointers within copied prefix.
    for (size_t i = 0; i + 1 < out_copy.buffers_.size(); ++i) {
        auto* node = reinterpret_cast<VkBaseOutStructure*>(out_copy.buffers_[i].get());
        auto* next = reinterpret_cast<VkBaseOutStructure*>(out_copy.buffers_[i + 1].get());
        node->pNext = next;
    }

    // Attach tail strictly read-only via original pointer (never copied or mutated).
    const void* original_tail = nodes[static_cast<size_t>(last_target_index)]->pNext;
    auto* last_copied =
        reinterpret_cast<VkBaseOutStructure*>(out_copy.buffers_.back().get());
    last_copied->pNext =
        const_cast<VkBaseOutStructure*>(static_cast<const VkBaseOutStructure*>(original_tail));

    out_copy.head_ = out_copy.buffers_.front().get();
    out_copy.readonly_tail_ = original_tail;
    return PNextPrefixCopyStatus::kCopiedPrefix;
}

void* PNextPrefixCopy::FindMutable(VkStructureType sType) noexcept {
    for (auto& buf : buffers_) {
        auto* node = reinterpret_cast<VkBaseOutStructure*>(buf.get());
        if (node->sType == sType) {
            return node;
        }
    }
    return nullptr;
}

const void* PNextPrefixCopy::FindConst(VkStructureType sType) const noexcept {
    const auto* cur = static_cast<const VkBaseInStructure*>(head_);
    size_t steps = 0;
    while (cur != nullptr && steps < kMaxChainLength) {
        if (cur->sType == sType) {
            return cur;
        }
        cur = cur->pNext;
        ++steps;
    }
    return nullptr;
}

}  // namespace rdna4
