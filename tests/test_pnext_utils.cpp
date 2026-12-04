#include "test_framework.h"

#include "common/pnext_utils.h"

#include <vulkan/vk_layer.h>

using namespace rdna4;

namespace {

// Synthetic unknown vendor/extension structs (never registered in LookupKnownStructSize).
constexpr VkStructureType kUnknownTailType1 = static_cast<VkStructureType>(1000999001);
constexpr VkStructureType kUnknownTailType2 = static_cast<VkStructureType>(1000999002);
constexpr VkStructureType kUnknownHeadType = static_cast<VkStructureType>(1000999003);

struct UnknownVendorStruct {
    VkStructureType sType;
    const void* pNext;
    uint64_t opaque_payload;
    void* caller_owned_ptr;
};

}  // namespace

RDNA4_TEST(PNextPrefixCopy_CopiesKnownPrefixAndAttachesUnknownTailReadOnly) {
    int dummy_caller_owned = 42;
    UnknownVendorStruct tail2{kUnknownTailType2, nullptr, 0xCAFEBABEULL, &dummy_caller_owned};
    UnknownVendorStruct tail1{kUnknownTailType1, &tail2, 0xDEADBEEFULL, &dummy_caller_owned};

    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    ssc.pNext = &tail1;
    ssc.subgroupSizeControl = VK_FALSE;
    ssc.computeFullSubgroups = VK_FALSE;

    VkPhysicalDeviceFeatures2 feat2{};
    feat2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    feat2.pNext = &ssc;

    VkLayerDeviceCreateInfo loader_node{};
    loader_node.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    loader_node.pNext = &feat2;
    loader_node.function = VK_LAYER_LINK_INFO;

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &loader_node,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES}},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kCopiedPrefix);
    // Prefix [loader_node, feat2, ssc] copied = 3 nodes; tail1 & tail2 NOT copied!
    EXPECT_EQ(copy.CopiedNodeCount(), size_t{3});
    EXPECT_EQ(copy.ReadOnlyTailHead(), static_cast<const void*>(&tail1));
    EXPECT_NE(copy.Head(), static_cast<const void*>(&loader_node));

    auto* copied_ssc = static_cast<VkPhysicalDeviceSubgroupSizeControlFeatures*>(
        copy.FindMutable(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES));
    EXPECT_TRUE(copied_ssc != nullptr);
    EXPECT_NE(copied_ssc, &ssc);

    // Mutate copied node and verify caller memory is untouched.
    copied_ssc->subgroupSizeControl = VK_TRUE;
    copied_ssc->computeFullSubgroups = VK_TRUE;
    EXPECT_EQ(ssc.subgroupSizeControl, VK_FALSE);
    EXPECT_EQ(ssc.computeFullSubgroups, VK_FALSE);

    // Unknown tail MUST be attached directly by original pointer.
    EXPECT_EQ(copied_ssc->pNext, static_cast<void*>(&tail1));
    const auto* found_tail1 = static_cast<const UnknownVendorStruct*>(copy.FindConst(kUnknownTailType1));
    const auto* found_tail2 = static_cast<const UnknownVendorStruct*>(copy.FindConst(kUnknownTailType2));
    EXPECT_EQ(found_tail1, &tail1);
    EXPECT_EQ(found_tail2, &tail2);
    EXPECT_EQ(found_tail1->opaque_payload, 0xDEADBEEFULL);
    EXPECT_EQ(found_tail2->caller_owned_ptr, static_cast<void*>(&dummy_caller_owned));
}

RDNA4_TEST(PNextPrefixCopy_UnknownNodeBeforeTargetReturnsSafePassthrough) {
    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    ssc.pNext = nullptr;

    UnknownVendorStruct unknown_head{kUnknownHeadType, &ssc, 0x1234ULL, nullptr};

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &unknown_head,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kConflictSafePassthrough);
    EXPECT_EQ(copy.CopiedNodeCount(), size_t{0});
}

RDNA4_TEST(PNextPrefixCopy_PromotedFeatureConflictReturnsSafePassthrough) {
    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    ssc.pNext = nullptr;

    VkPhysicalDeviceVulkan13Features vk13{};
    vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vk13.pNext = &ssc;

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &vk13,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES}},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kConflictSafePassthrough);
}

RDNA4_TEST(PNextPrefixCopy_NoTargetPresentKeepsOriginalReadOnly) {
    UnknownVendorStruct unknown_only{kUnknownTailType1, nullptr, 0x777ULL, nullptr};

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &unknown_only,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kNoTargetPresent);
    EXPECT_EQ(copy.CopiedNodeCount(), size_t{0});
    EXPECT_EQ(copy.Head(), static_cast<const void*>(&unknown_only));
}

RDNA4_TEST(PNextPrefixCopy_EmptyChainAndCycleProtection) {
    PNextPrefixCopy copy;
    EXPECT_EQ(PNextPrefixCopy::Build(nullptr, {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}, {}, copy),
              PNextPrefixCopyStatus::kEmptyChain);

    VkPhysicalDeviceFeatures2 a{};
    VkPhysicalDeviceVulkan11Features b{};
    a.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    b.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    a.pNext = &b;
    b.pNext = &a;  // Intentional cycle

    EXPECT_EQ(PNextPrefixCopy::Build(&a, {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}, {}, copy),
              PNextPrefixCopyStatus::kConflictSafePassthrough);
}

RDNA4_TEST(PNextPrefixCopy_RepeatablePrivateDataAndMemoryReportAllowedWithUnknownTail) {
    int dummy = 99;
    UnknownVendorStruct unknown_tail{kUnknownTailType1, nullptr, 0x11223344ULL, &dummy};

    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    ssc.pNext = &unknown_tail;
    ssc.subgroupSizeControl = VK_FALSE;
    ssc.computeFullSubgroups = VK_FALSE;

    VkDeviceDeviceMemoryReportCreateInfoEXT mem_rep2{};
    mem_rep2.sType = VK_STRUCTURE_TYPE_DEVICE_DEVICE_MEMORY_REPORT_CREATE_INFO_EXT;
    mem_rep2.pNext = &ssc;

    VkDeviceDeviceMemoryReportCreateInfoEXT mem_rep1{};
    mem_rep1.sType = VK_STRUCTURE_TYPE_DEVICE_DEVICE_MEMORY_REPORT_CREATE_INFO_EXT;
    mem_rep1.pNext = &mem_rep2;

    VkDevicePrivateDataCreateInfo priv2{};
    priv2.sType = VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO;
    priv2.pNext = &mem_rep1;
    priv2.privateDataSlotRequestCount = 4;

    VkDevicePrivateDataCreateInfo priv1{};
    priv1.sType = VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO;
    priv1.pNext = &priv2;
    priv1.privateDataSlotRequestCount = 2;

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &priv1,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES}},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kCopiedPrefix);
    EXPECT_EQ(copy.CopiedNodeCount(), size_t{5});
    EXPECT_EQ(copy.ReadOnlyTailHead(), static_cast<const void*>(&unknown_tail));

    auto* copied_ssc = static_cast<VkPhysicalDeviceSubgroupSizeControlFeatures*>(
        copy.FindMutable(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES));
    EXPECT_TRUE(copied_ssc != nullptr);
    EXPECT_EQ(copied_ssc->pNext, static_cast<void*>(&unknown_tail));
}

RDNA4_TEST(PNextPrefixCopy_RejectsIllegalDuplicateNonRepeatableStruct) {
    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;

    VkPhysicalDeviceVulkan11Features v11_b{};
    v11_b.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    v11_b.pNext = &ssc;

    VkPhysicalDeviceVulkan11Features v11_a{};
    v11_a.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    v11_a.pNext = &v11_b;

    PNextPrefixCopy copy;
    const auto status = PNextPrefixCopy::Build(
        &v11_a,
        {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {},
        copy);

    EXPECT_EQ(status, PNextPrefixCopyStatus::kConflictSafePassthrough);
}
