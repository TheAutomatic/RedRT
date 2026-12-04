#include "test_framework.h"

#include "common/logger.h"
#include "vk_layer/layer_entry.h"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

using namespace rdna4;

namespace {

// Mock dispatchable Vulkan handles (first pointer word is loader dispatch key).
struct MockDispatchable {
    void* dispatch_key;
    uint32_t tag;
};

struct MockIcdState {
    uint32_t props2_hits = 0;
    uint32_t props2_khr_hits = 0;
    uint32_t feat2_hits = 0;
    uint32_t feat2_khr_hits = 0;
    uint32_t create_device_hits = 0;
    uint32_t destroy_device_hits = 0;
    uint32_t destroy_instance_hits = 0;
    uint32_t create_shader_hits = 0;
    uint32_t destroy_shader_hits = 0;
    bool expose_khr_aliases = true;
    VkInstance last_create_device_instance = VK_NULL_HANDLE;
    VkLayerInstanceLink* seen_inst_link_after_advance = nullptr;
    VkLayerDeviceLink* seen_dev_link_after_advance = nullptr;
};

MockIcdState g_icd1;
MockIcdState g_icd2;

MockDispatchable g_inst1_obj{&g_icd1, 1};
MockDispatchable g_phys1_obj{&g_icd1, 101};  // Shares dispatch_key with inst1!
MockDispatchable g_dev1_obj{&g_icd1, 1001};

MockDispatchable g_inst2_obj{&g_icd2, 2};
MockDispatchable g_phys2_obj{&g_icd2, 202};  // Shares dispatch_key with inst2!
MockDispatchable g_dev2_obj{&g_icd2, 2002};

MockIcdState* StateFromHandle(void* h) {
    return static_cast<MockIcdState*>(reinterpret_cast<MockDispatchable*>(h)->dispatch_key);
}

VKAPI_ATTR VkResult VKAPI_CALL MockCreateInstance1(const VkInstanceCreateInfo* pCreateInfo,
                                                   const VkAllocationCallbacks*,
                                                   VkInstance* pInstance) {
    const auto* link = static_cast<const VkLayerInstanceCreateInfo*>(pCreateInfo->pNext);
    g_icd1.seen_inst_link_after_advance = link->u.pLayerInfo;
    *pInstance = reinterpret_cast<VkInstance>(&g_inst1_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL MockCreateInstance2(const VkInstanceCreateInfo* pCreateInfo,
                                                   const VkAllocationCallbacks*,
                                                   VkInstance* pInstance) {
    const auto* link = static_cast<const VkLayerInstanceCreateInfo*>(pCreateInfo->pNext);
    g_icd2.seen_inst_link_after_advance = link->u.pLayerInfo;
    *pInstance = reinterpret_cast<VkInstance>(&g_inst2_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL MockDestroyInstance(VkInstance instance, const VkAllocationCallbacks*) {
    StateFromHandle(instance)->destroy_instance_hits++;
}

VKAPI_ATTR void VKAPI_CALL MockGetProps2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2* pProps) {
    auto* st = StateFromHandle(phys);
    st->props2_hits++;
    if (pProps) {
        pProps->properties.deviceID = (st == &g_icd1) ? 0x1111u : 0x2222u;
    }
}

VKAPI_ATTR void VKAPI_CALL MockGetProps2KHR(VkPhysicalDevice phys,
                                            VkPhysicalDeviceProperties2* pProps) {
    auto* st = StateFromHandle(phys);
    st->props2_khr_hits++;
    if (pProps) {
        pProps->properties.deviceID = (st == &g_icd1) ? 0x1112u : 0x2223u;
    }
}

VKAPI_ATTR void VKAPI_CALL MockGetFeat2(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2*) {
    StateFromHandle(phys)->feat2_hits++;
}

VKAPI_ATTR void VKAPI_CALL MockGetFeat2KHR(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2*) {
    StateFromHandle(phys)->feat2_khr_hits++;
}

VKAPI_ATTR VkResult VKAPI_CALL MockCreateDevice(VkPhysicalDevice phys,
                                                const VkDeviceCreateInfo* pCreateInfo,
                                                const VkAllocationCallbacks*,
                                                VkDevice* pDevice) {
    auto* st = StateFromHandle(phys);
    st->create_device_hits++;
    const auto* link = static_cast<const VkLayerDeviceCreateInfo*>(pCreateInfo->pNext);
    st->seen_dev_link_after_advance = link->u.pLayerInfo;
    *pDevice = (st == &g_icd1) ? reinterpret_cast<VkDevice>(&g_dev1_obj)
                               : reinterpret_cast<VkDevice>(&g_dev2_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL MockDestroyDevice(VkDevice dev, const VkAllocationCallbacks*) {
    StateFromHandle(dev)->destroy_device_hits++;
}

VKAPI_ATTR VkResult VKAPI_CALL MockCreateShaderModule(VkDevice dev,
                                                      const VkShaderModuleCreateInfo*,
                                                      const VkAllocationCallbacks*,
                                                      VkShaderModule* pMod) {
    StateFromHandle(dev)->create_shader_hits++;
    *pMod = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(0x7777));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL MockDestroyShaderModule(VkDevice dev,
                                                   VkShaderModule,
                                                   const VkAllocationCallbacks*) {
    StateFromHandle(dev)->destroy_shader_hits++;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL MockDeviceProcAddr(VkDevice, const char* pName) {
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockDestroyDevice);
    if (std::strcmp(pName, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockCreateShaderModule);
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockDestroyShaderModule);
    return nullptr;
}

template <MockIcdState* State, PFN_vkCreateInstance CreateFn>
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL MockInstanceProcAddr(VkInstance inst, const char* pName) {
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(CreateFn);
    if (std::strcmp(pName, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockDestroyInstance);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockGetProps2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return State->expose_khr_aliases ? reinterpret_cast<PFN_vkVoidFunction>(&MockGetProps2KHR)
                                         : nullptr;
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&MockGetFeat2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return State->expose_khr_aliases ? reinterpret_cast<PFN_vkVoidFunction>(&MockGetFeat2KHR)
                                         : nullptr;
    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        State->last_create_device_instance = inst;
        return reinterpret_cast<PFN_vkVoidFunction>(&MockCreateDevice);
    }
    return nullptr;
}

}  // namespace

RDNA4_TEST(LayerDispatch_NegotiateAndMultiInstanceDeviceChainPassthrough) {
    ResetLayerStateForTests();
    g_icd1 = MockIcdState{};
    g_icd2 = MockIcdState{};
    g_icd2.expose_khr_aliases = false;  // Instance 2 does not expose KHR aliases!

    // 1. Negotiate v2 (and clamp from higher loader version).
    VkNegotiateLayerInterface neg{};
    neg.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT;
    neg.loaderLayerInterfaceVersion = 99;
    EXPECT_EQ(vkNegotiateLoaderLayerInterfaceVersion(&neg), VK_SUCCESS);
    EXPECT_EQ(neg.loaderLayerInterfaceVersion, 2u);
    EXPECT_TRUE(neg.pfnGetInstanceProcAddr != nullptr);
    EXPECT_TRUE(neg.pfnGetDeviceProcAddr != nullptr);
    EXPECT_TRUE(neg.pfnGetPhysicalDeviceProcAddr != nullptr);

    // 2. Create two independent instances with VK_LAYER_LINK_INFO chains.
    auto create_inst_fn = reinterpret_cast<PFN_vkCreateInstance>(
        neg.pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    EXPECT_TRUE(create_inst_fn != nullptr);

    VkLayerInstanceLink tail_link1{};
    VkLayerInstanceLink head_link1{&tail_link1, &MockInstanceProcAddr<&g_icd1, &MockCreateInstance1>, nullptr};
    VkLayerInstanceCreateInfo layer_ci1{};
    layer_ci1.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    layer_ci1.function = VK_LAYER_LINK_INFO;
    layer_ci1.u.pLayerInfo = &head_link1;
    VkInstanceCreateInfo ci1{};
    ci1.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci1.pNext = &layer_ci1;

    VkInstance inst1 = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst_fn(&ci1, nullptr, &inst1), VK_SUCCESS);
    EXPECT_EQ(g_icd1.seen_inst_link_after_advance, &tail_link1);

    VkLayerInstanceLink tail_link2{};
    VkLayerInstanceLink head_link2{&tail_link2, &MockInstanceProcAddr<&g_icd2, &MockCreateInstance2>, nullptr};
    VkLayerInstanceCreateInfo layer_ci2{};
    layer_ci2.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    layer_ci2.function = VK_LAYER_LINK_INFO;
    layer_ci2.u.pLayerInfo = &head_link2;
    VkInstanceCreateInfo ci2{};
    ci2.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci2.pNext = &layer_ci2;

    VkInstance inst2 = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst_fn(&ci2, nullptr, &inst2), VK_SUCCESS);
    EXPECT_EQ(g_icd2.seen_inst_link_after_advance, &tail_link2);

    // 3. Verify independent dispatch + core/KHR alias routing & null gating.
    auto p2_inst1 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst1, "vkGetPhysicalDeviceProperties2"));
    auto p2khr_inst1 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        vkGetInstanceProcAddr(inst1, "vkGetPhysicalDeviceProperties2KHR"));
    auto f2_inst1 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        vkGetInstanceProcAddr(inst1, "vkGetPhysicalDeviceFeatures2"));
    auto f2khr_inst1 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        vkGetInstanceProcAddr(inst1, "vkGetPhysicalDeviceFeatures2KHR"));
    EXPECT_TRUE(p2_inst1 != nullptr);
    EXPECT_TRUE(p2khr_inst1 != nullptr);
    EXPECT_TRUE(f2_inst1 != nullptr);
    EXPECT_TRUE(f2khr_inst1 != nullptr);

    // Instance 2 does not expose KHR aliases -> layer MUST return nullptr for KHR!
    EXPECT_TRUE(vkGetInstanceProcAddr(inst2, "vkGetPhysicalDeviceProperties2") != nullptr);
    EXPECT_TRUE(vkGetInstanceProcAddr(inst2, "vkGetPhysicalDeviceProperties2KHR") == nullptr);
    EXPECT_TRUE(vkGetInstanceProcAddr(inst2, "vkGetPhysicalDeviceFeatures2KHR") == nullptr);

    VkPhysicalDeviceProperties2 props{};
    VkPhysicalDeviceFeatures2 feats{};
    p2_inst1(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &props);
    EXPECT_EQ(props.properties.deviceID, 0x1111u);
    p2khr_inst1(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &props);
    EXPECT_EQ(props.properties.deviceID, 0x1112u);
    f2_inst1(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &feats);
    f2khr_inst1(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &feats);

    p2_inst1(reinterpret_cast<VkPhysicalDevice>(&g_phys2_obj), &props);
    EXPECT_EQ(props.properties.deviceID, 0x2222u);

    EXPECT_EQ(g_icd1.props2_hits, 1u);
    EXPECT_EQ(g_icd1.props2_khr_hits, 1u);
    EXPECT_EQ(g_icd1.feat2_hits, 1u);
    EXPECT_EQ(g_icd1.feat2_khr_hits, 1u);
    EXPECT_EQ(g_icd2.props2_hits, 1u);

    // 4. Create device on inst1, verify VK_LAYER_LINK_INFO advance + owning VkInstance passed.
    auto create_dev_fn = reinterpret_cast<PFN_vkCreateDevice>(
        vkGetInstanceProcAddr(inst1, "vkCreateDevice"));
    EXPECT_TRUE(create_dev_fn != nullptr);

    VkLayerDeviceLink dev_tail{};
    VkLayerDeviceLink dev_head{
        &dev_tail, &MockInstanceProcAddr<&g_icd1, &MockCreateInstance1>, &MockDeviceProcAddr};
    VkLayerDeviceCreateInfo dev_layer_ci{};
    dev_layer_ci.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    dev_layer_ci.function = VK_LAYER_LINK_INFO;
    dev_layer_ci.u.pLayerInfo = &dev_head;
    VkDeviceCreateInfo dev_ci{};
    dev_ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_ci.pNext = &dev_layer_ci;

    VkDevice dev1 = VK_NULL_HANDLE;
    EXPECT_EQ(create_dev_fn(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &dev_ci, nullptr, &dev1),
              VK_SUCCESS);
    EXPECT_EQ(g_icd1.seen_dev_link_after_advance, &dev_tail);
    EXPECT_EQ(g_icd1.last_create_device_instance, inst1);

    // 5. Device shader module create/destroy & device/instance destroy passthrough.
    auto create_sm = reinterpret_cast<PFN_vkCreateShaderModule>(
        vkGetDeviceProcAddr(dev1, "vkCreateShaderModule"));
    auto destroy_sm = reinterpret_cast<PFN_vkDestroyShaderModule>(
        vkGetDeviceProcAddr(dev1, "vkDestroyShaderModule"));
    auto destroy_dev = reinterpret_cast<PFN_vkDestroyDevice>(
        vkGetDeviceProcAddr(dev1, "vkDestroyDevice"));
    EXPECT_TRUE(create_sm && destroy_sm && destroy_dev);

    const uint32_t dummy_spv[5] = {0x07230203u, 0x00010000u, 0, 1, 0};
    VkShaderModuleCreateInfo sm_ci{};
    sm_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm_ci.codeSize = sizeof(dummy_spv);
    sm_ci.pCode = dummy_spv;
    VkShaderModule mod = VK_NULL_HANDLE;
    EXPECT_EQ(create_sm(dev1, &sm_ci, nullptr, &mod), VK_SUCCESS);
    destroy_sm(dev1, mod, nullptr);
    destroy_dev(dev1, nullptr);

    auto destroy_inst = reinterpret_cast<PFN_vkDestroyInstance>(
        vkGetInstanceProcAddr(inst1, "vkDestroyInstance"));
    destroy_inst(inst1, nullptr);
    destroy_inst(inst2, nullptr);

    EXPECT_EQ(g_icd1.create_shader_hits, 1u);
    EXPECT_EQ(g_icd1.destroy_shader_hits, 1u);
    EXPECT_EQ(g_icd1.destroy_device_hits, 1u);
    EXPECT_EQ(g_icd1.destroy_instance_hits, 1u);
    EXPECT_EQ(g_icd2.destroy_instance_hits, 1u);

    const auto& c = GetHitCounters();
    EXPECT_EQ(c.negotiate_calls.load(), 1u);
    EXPECT_EQ(c.create_instance_calls.load(), 2u);
    EXPECT_EQ(c.create_device_calls.load(), 1u);
    EXPECT_EQ(c.get_phys_dev_props2_calls.load(), 2u);
    EXPECT_EQ(c.get_phys_dev_props2_khr_calls.load(), 1u);
    EXPECT_TRUE(c.TotalHits() >= 10u);
}

namespace {

struct DualDevBackend {
    std::atomic<uint32_t> create_shader_hits{0};
    std::atomic<uint32_t> destroy_shader_hits{0};
    std::atomic<uint32_t> create_pipe_hits{0};
    std::atomic<uint32_t> destroy_pipe_hits{0};
    std::atomic<uint32_t> destroy_dev_hits{0};
    std::atomic<uint32_t> wrong_device_hits{0};
    VkDevice expected_device = VK_NULL_HANDLE;
    uintptr_t handle_base = 0;
};

DualDevBackend g_dual_be1;
DualDevBackend g_dual_be2;

// Two independent logical VkDevice handles with distinct dispatch keys!
MockDispatchable g_dual_dev1_obj{&g_dual_be1, 3001};
MockDispatchable g_dual_dev2_obj{&g_dual_be2, 3002};

template <DualDevBackend* Be>
VKAPI_ATTR VkResult VKAPI_CALL DualCreateShaderModule(VkDevice dev,
                                                      const VkShaderModuleCreateInfo*,
                                                      const VkAllocationCallbacks*,
                                                      VkShaderModule* pMod) {
    if (dev != Be->expected_device) {
        Be->wrong_device_hits.fetch_add(1, std::memory_order_relaxed);
        return VK_ERROR_DEVICE_LOST;
    }
    const uint32_t idx = Be->create_shader_hits.fetch_add(1, std::memory_order_relaxed) + 1;
    *pMod = reinterpret_cast<VkShaderModule>(Be->handle_base + idx);
    return VK_SUCCESS;
}

template <DualDevBackend* Be>
VKAPI_ATTR void VKAPI_CALL DualDestroyShaderModule(VkDevice dev,
                                                   VkShaderModule,
                                                   const VkAllocationCallbacks*) {
    if (dev != Be->expected_device) {
        Be->wrong_device_hits.fetch_add(1, std::memory_order_relaxed);
    }
    Be->destroy_shader_hits.fetch_add(1, std::memory_order_relaxed);
}

template <DualDevBackend* Be>
VKAPI_ATTR VkResult VKAPI_CALL DualCreateComputePipelines(VkDevice dev,
                                                          VkPipelineCache,
                                                          uint32_t createInfoCount,
                                                          const VkComputePipelineCreateInfo*,
                                                          const VkAllocationCallbacks*,
                                                          VkPipeline* pPipelines) {
    if (dev != Be->expected_device) {
        Be->wrong_device_hits.fetch_add(1, std::memory_order_relaxed);
        return VK_ERROR_DEVICE_LOST;
    }
    const uint32_t idx = Be->create_pipe_hits.fetch_add(1, std::memory_order_relaxed) + 1;
    for (uint32_t i = 0; i < createInfoCount; ++i) {
        pPipelines[i] = reinterpret_cast<VkPipeline>(Be->handle_base + 0x10000u + idx + i);
    }
    return VK_SUCCESS;
}

template <DualDevBackend* Be>
VKAPI_ATTR void VKAPI_CALL DualDestroyPipeline(VkDevice dev,
                                               VkPipeline,
                                               const VkAllocationCallbacks*) {
    if (dev != Be->expected_device) {
        Be->wrong_device_hits.fetch_add(1, std::memory_order_relaxed);
    }
    Be->destroy_pipe_hits.fetch_add(1, std::memory_order_relaxed);
}

template <DualDevBackend* Be>
VKAPI_ATTR void VKAPI_CALL DualDestroyDevice(VkDevice dev, const VkAllocationCallbacks*) {
    if (dev != Be->expected_device) {
        Be->wrong_device_hits.fetch_add(1, std::memory_order_relaxed);
    }
    Be->destroy_dev_hits.fetch_add(1, std::memory_order_relaxed);
}

template <DualDevBackend* Be>
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DualDeviceProcAddr(VkDevice, const char* pName) {
    if (std::strcmp(pName, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DualCreateShaderModule<Be>);
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DualDestroyShaderModule<Be>);
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DualCreateComputePipelines<Be>);
    if (std::strcmp(pName, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DualDestroyPipeline<Be>);
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DualDestroyDevice<Be>);
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL DualCreateDevice(VkPhysicalDevice phys,
                                                const VkDeviceCreateInfo* pCreateInfo,
                                                const VkAllocationCallbacks*,
                                                VkDevice* pDevice) {
    auto* st = StateFromHandle(phys);
    st->create_device_hits++;
    const auto* link = static_cast<const VkLayerDeviceCreateInfo*>(pCreateInfo->pNext);
    st->seen_dev_link_after_advance = link->u.pLayerInfo;
    *pDevice = (st == &g_icd1) ? reinterpret_cast<VkDevice>(&g_dual_dev1_obj)
                               : reinterpret_cast<VkDevice>(&g_dual_dev2_obj);
    return VK_SUCCESS;
}

template <MockIcdState* State, PFN_vkCreateInstance CreateFn>
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DualInstanceProcAddr(VkInstance inst, const char* pName) {
    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        State->last_create_device_instance = inst;
        return reinterpret_cast<PFN_vkVoidFunction>(&DualCreateDevice);
    }
    return MockInstanceProcAddr<State, CreateFn>(inst, pName);
}

}  // namespace

RDNA4_TEST(LayerDispatch_DualDeviceIsolationAndConcurrency) {
    ResetLayerStateForTests();
    g_icd1 = MockIcdState{};
    g_icd2 = MockIcdState{};
    g_dual_be1.create_shader_hits.store(0);
    g_dual_be1.destroy_shader_hits.store(0);
    g_dual_be1.create_pipe_hits.store(0);
    g_dual_be1.destroy_pipe_hits.store(0);
    g_dual_be1.destroy_dev_hits.store(0);
    g_dual_be1.wrong_device_hits.store(0);
    g_dual_be1.expected_device = reinterpret_cast<VkDevice>(&g_dual_dev1_obj);
    g_dual_be1.handle_base = 0x100000u;

    g_dual_be2.create_shader_hits.store(0);
    g_dual_be2.destroy_shader_hits.store(0);
    g_dual_be2.create_pipe_hits.store(0);
    g_dual_be2.destroy_pipe_hits.store(0);
    g_dual_be2.destroy_dev_hits.store(0);
    g_dual_be2.wrong_device_hits.store(0);
    g_dual_be2.expected_device = reinterpret_cast<VkDevice>(&g_dual_dev2_obj);
    g_dual_be2.handle_base = 0x200000u;

    auto create_inst_fn = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    EXPECT_TRUE(create_inst_fn != nullptr);

    // Create two independent instances.
    VkLayerInstanceLink tail1{};
    VkLayerInstanceLink head1{&tail1, &DualInstanceProcAddr<&g_icd1, &MockCreateInstance1>, nullptr};
    VkLayerInstanceCreateInfo lci1{VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, nullptr, VK_LAYER_LINK_INFO, {&head1}};
    VkInstanceCreateInfo ci1{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &lci1, 0, nullptr, 0, nullptr, 0, nullptr};
    VkInstance inst1 = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst_fn(&ci1, nullptr, &inst1), VK_SUCCESS);

    VkLayerInstanceLink tail2{};
    VkLayerInstanceLink head2{&tail2, &DualInstanceProcAddr<&g_icd2, &MockCreateInstance2>, nullptr};
    VkLayerInstanceCreateInfo lci2{VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, nullptr, VK_LAYER_LINK_INFO, {&head2}};
    VkInstanceCreateInfo ci2{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &lci2, 0, nullptr, 0, nullptr, 0, nullptr};
    VkInstance inst2 = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst_fn(&ci2, nullptr, &inst2), VK_SUCCESS);

    // Create two independent logical VkDevices simultaneously with distinct dispatch keys & proc tables.
    auto create_dev1_fn = reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(inst1, "vkCreateDevice"));
    auto create_dev2_fn = reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(inst2, "vkCreateDevice"));
    EXPECT_TRUE(create_dev1_fn && create_dev2_fn);

    VkLayerDeviceLink dtail1{};
    VkLayerDeviceLink dhead1{&dtail1, &DualInstanceProcAddr<&g_icd1, &MockCreateInstance1>, &DualDeviceProcAddr<&g_dual_be1>};
    VkLayerDeviceCreateInfo dlci1{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, nullptr, VK_LAYER_LINK_INFO, {&dhead1}};
    VkDeviceCreateInfo dci1{};
    dci1.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci1.pNext = &dlci1;
    VkDevice dev1 = VK_NULL_HANDLE;
    EXPECT_EQ(create_dev1_fn(reinterpret_cast<VkPhysicalDevice>(&g_phys1_obj), &dci1, nullptr, &dev1), VK_SUCCESS);

    VkLayerDeviceLink dtail2{};
    VkLayerDeviceLink dhead2{&dtail2, &DualInstanceProcAddr<&g_icd2, &MockCreateInstance2>, &DualDeviceProcAddr<&g_dual_be2>};
    VkLayerDeviceCreateInfo dlci2{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, nullptr, VK_LAYER_LINK_INFO, {&dhead2}};
    VkDeviceCreateInfo dci2{};
    dci2.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci2.pNext = &dlci2;
    VkDevice dev2 = VK_NULL_HANDLE;
    EXPECT_EQ(create_dev2_fn(reinterpret_cast<VkPhysicalDevice>(&g_phys2_obj), &dci2, nullptr, &dev2), VK_SUCCESS);

    EXPECT_TRUE(dev1 != dev2);
    EXPECT_TRUE(*reinterpret_cast<void**>(dev1) != *reinterpret_cast<void**>(dev2));

    auto create_sm1 = reinterpret_cast<PFN_vkCreateShaderModule>(vkGetDeviceProcAddr(dev1, "vkCreateShaderModule"));
    auto destroy_sm1 = reinterpret_cast<PFN_vkDestroyShaderModule>(vkGetDeviceProcAddr(dev1, "vkDestroyShaderModule"));
    auto create_cp1 = reinterpret_cast<PFN_vkCreateComputePipelines>(vkGetDeviceProcAddr(dev1, "vkCreateComputePipelines"));
    auto destroy_p1 = reinterpret_cast<PFN_vkDestroyPipeline>(vkGetDeviceProcAddr(dev1, "vkDestroyPipeline"));
    auto destroy_dev1 = reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev1, "vkDestroyDevice"));

    auto create_sm2 = reinterpret_cast<PFN_vkCreateShaderModule>(vkGetDeviceProcAddr(dev2, "vkCreateShaderModule"));
    auto destroy_sm2 = reinterpret_cast<PFN_vkDestroyShaderModule>(vkGetDeviceProcAddr(dev2, "vkDestroyShaderModule"));
    auto create_cp2 = reinterpret_cast<PFN_vkCreateComputePipelines>(vkGetDeviceProcAddr(dev2, "vkCreateComputePipelines"));
    auto destroy_p2 = reinterpret_cast<PFN_vkDestroyPipeline>(vkGetDeviceProcAddr(dev2, "vkDestroyPipeline"));
    auto destroy_dev2 = reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev2, "vkDestroyDevice"));
    EXPECT_TRUE(create_sm1 && destroy_sm1 && create_cp1 && destroy_p1 && destroy_dev1);
    EXPECT_TRUE(create_sm2 && destroy_sm2 && create_cp2 && destroy_p2 && destroy_dev2);

    // Concurrent dispatch across both devices simultaneously.
    constexpr uint32_t kThreadsPerDev = 4;
    constexpr uint32_t kItersPerThread = 64;
    const uint32_t dummy_spv[5] = {0x07230203u, 0x00010000u, 0, 1, 0};
    std::atomic<uint32_t> failures{0};

    auto worker = [&](VkDevice dev, uintptr_t expected_base,
                      PFN_vkCreateShaderModule csm, PFN_vkDestroyShaderModule dsm,
                      PFN_vkCreateComputePipelines ccp, PFN_vkDestroyPipeline dp) {
        VkShaderModuleCreateInfo sm_ci{};
        sm_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        sm_ci.codeSize = sizeof(dummy_spv);
        sm_ci.pCode = dummy_spv;
        for (uint32_t i = 0; i < kItersPerThread; ++i) {
            VkShaderModule mod = VK_NULL_HANDLE;
            if (csm(dev, &sm_ci, nullptr, &mod) != VK_SUCCESS ||
                (reinterpret_cast<uintptr_t>(mod) & ~uintptr_t(0xFFFFu)) != expected_base) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            VkComputePipelineCreateInfo cp_ci{};
            cp_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cp_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cp_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp_ci.stage.module = mod;
            cp_ci.stage.pName = "main";
            VkPipeline pipe = VK_NULL_HANDLE;
            if (ccp(dev, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &pipe) != VK_SUCCESS ||
                (reinterpret_cast<uintptr_t>(pipe) & ~uintptr_t(0xFFFFu)) != (expected_base + 0x10000u)) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            dp(dev, pipe, nullptr);
            dsm(dev, mod, nullptr);
        }
    };

    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < kThreadsPerDev; ++t) {
        threads.emplace_back(worker, dev1, g_dual_be1.handle_base, create_sm1, destroy_sm1, create_cp1, destroy_p1);
        threads.emplace_back(worker, dev2, g_dual_be2.handle_base, create_sm2, destroy_sm2, create_cp2, destroy_p2);
    }
    for (auto& th : threads) th.join();

    EXPECT_EQ(failures.load(), 0u);
    const uint32_t expected_ops = kThreadsPerDev * kItersPerThread;
    EXPECT_EQ(g_dual_be1.wrong_device_hits.load(), 0u);
    EXPECT_EQ(g_dual_be2.wrong_device_hits.load(), 0u);
    EXPECT_EQ(g_dual_be1.create_shader_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be1.destroy_shader_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be1.create_pipe_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be1.destroy_pipe_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be2.create_shader_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be2.destroy_shader_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be2.create_pipe_hits.load(), expected_ops);
    EXPECT_EQ(g_dual_be2.destroy_pipe_hits.load(), expected_ops);

    // Destroy dev1 while dev2 stays alive, then verify dev2 remains fully functional and isolated.
    destroy_dev1(dev1, nullptr);
    EXPECT_EQ(g_dual_be1.destroy_dev_hits.load(), 1u);
    EXPECT_EQ(g_dual_be2.destroy_dev_hits.load(), 0u);

    VkShaderModuleCreateInfo sm_ci{};
    sm_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm_ci.codeSize = sizeof(dummy_spv);
    sm_ci.pCode = dummy_spv;
    VkShaderModule post_mod = VK_NULL_HANDLE;
    EXPECT_EQ(create_sm2(dev2, &sm_ci, nullptr, &post_mod), VK_SUCCESS);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(post_mod) & ~uintptr_t(0xFFFFu), g_dual_be2.handle_base);
    destroy_sm2(dev2, post_mod, nullptr);
    EXPECT_EQ(g_dual_be2.create_shader_hits.load(), expected_ops + 1u);
    EXPECT_EQ(g_dual_be2.destroy_shader_hits.load(), expected_ops + 1u);
    EXPECT_EQ(g_dual_be1.create_shader_hits.load(), expected_ops);

    destroy_dev2(dev2, nullptr);
    EXPECT_EQ(g_dual_be2.destroy_dev_hits.load(), 1u);

    auto destroy_inst1 = reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(inst1, "vkDestroyInstance"));
    auto destroy_inst2 = reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(inst2, "vkDestroyInstance"));
    destroy_inst1(inst1, nullptr);
    destroy_inst2(inst2, nullptr);
    EXPECT_EQ(g_icd1.destroy_instance_hits, 1u);
    EXPECT_EQ(g_icd2.destroy_instance_hits, 1u);
    EXPECT_EQ(GetHitCounters().create_device_calls.load(), 2u);
}

RDNA4_TEST(LayerDispatch_PromotesUnmatchedPassthroughViaVkEngineNameOnCreateInstance) {
    ResetLayerStateForTests();
    g_icd1 = MockIcdState{};
    SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");

    // Simulate a custom-built RTX Remix title whose d3d9.dll has empty PE version strings.
    ProcessSnapshot snap;
    snap.process_name = "custom_remix_game.exe";
    snap.loaded_modules = {{"d3d9.dll", "C:\\game\\d3d9.dll", ""}};
    SetProcessSnapshotOverrideForTests(snap);

    // Pre-CreateInstance query (like vkGetInstanceProcAddr) initially sees no match -> kDefaultPassthrough.
    auto create_inst_fn = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    EXPECT_TRUE(create_inst_fn != nullptr);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kDefaultPassthrough);

    // vkCreateInstance with VkApplicationInfo.pEngineName = "DXVK_Remix" promotes to kActiveProfile.
    VkLayerInstanceLink tail_link{};
    VkLayerInstanceLink head_link{&tail_link, &MockInstanceProcAddr<&g_icd1, &MockCreateInstance1>, nullptr};
    VkLayerInstanceCreateInfo layer_ci{};
    layer_ci.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    layer_ci.function = VK_LAYER_LINK_INFO;
    layer_ci.u.pLayerInfo = &head_link;

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.apiVersion = VK_API_VERSION_1_3;
    app_info.pEngineName = "DXVK_Remix";
    app_info.pApplicationName = "CustomRemixGame";

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pNext = &layer_ci;
    ci.pApplicationInfo = &app_info;

    VkInstance inst = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst_fn(&ci, nullptr, &inst), VK_SUCCESS);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);

    auto destroy_inst = reinterpret_cast<PFN_vkDestroyInstance>(
        vkGetInstanceProcAddr(inst, "vkDestroyInstance"));
    EXPECT_TRUE(destroy_inst != nullptr);
    destroy_inst(inst, nullptr);
    ResetLayerStateForTests();
}

RDNA4_TEST(LayerDispatch_ResolvesColocatedProfileDirViaModulePath) {
    ResetLayerStateForTests();
    const std::string auto_dir = QueryColocatedProfileDirectoryForTests();
    EXPECT_FALSE(auto_dir.empty());
    const std::string suffix = "profiles";
    EXPECT_TRUE(auto_dir.size() > suffix.size());
    EXPECT_EQ(auto_dir.substr(auto_dir.size() - suffix.size()), suffix);

    SetEnvOverrideForTests("REDRT_PROFILE_DIR", "/tmp/custom_redrt_profiles");
    EXPECT_EQ(QueryColocatedProfileDirectoryForTests(), std::string("/tmp/custom_redrt_profiles"));
    ResetLayerStateForTests();
}
