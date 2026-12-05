#include "test_framework.h"

#include "common/logger.h"
#include "common/sha256.h"
#include "common/spirv_scanner.h"
#include "vk_layer/layer_entry.h"
#include "vk_layer/wave32_unlock.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace rdna4;

namespace {

// Minimal synthetic SPIR-V binary builder for Phase 1 tests.
std::vector<uint32_t> BuildComputeSpv(const char* entry_name,
                                      uint32_t lx,
                                      uint32_t ly,
                                      uint32_t lz,
                                      bool emit_ballot,
                                      bool use_spec_x = false,
                                      uint32_t spec_id_x = 0) {
    std::vector<uint32_t> w = {kSpirvMagic, 0x00010300u, 0u, 100u, 0u};
    auto emit = [&](uint16_t op, const std::vector<uint32_t>& ops) {
        const uint16_t wc = static_cast<uint16_t>(1 + ops.size());
        w.push_back((static_cast<uint32_t>(wc) << 16) | op);
        for (uint32_t v : ops) {
            w.push_back(v);
        }
    };

    constexpr uint32_t kVoid = 1;
    constexpr uint32_t kFnType = 2;
    constexpr uint32_t kU32 = 3;
    constexpr uint32_t kUvec4 = 4;
    constexpr uint32_t kSpecX = 5;
    constexpr uint32_t kConstY = 6;
    constexpr uint32_t kConstZ = 7;
    constexpr uint32_t kEntry = 10;

    // OpEntryPoint GLCompute %10 entry_name
    {
        std::vector<uint32_t> ops = {kSpvExecutionModelGLCompute, kEntry};
        const size_t len = std::strlen(entry_name) + 1;
        const size_t nw = (len + 3) / 4;
        for (size_t i = 0; i < nw; ++i) {
            uint32_t word = 0;
            for (size_t b = 0; b < 4; ++b) {
                const size_t idx = i * 4 + b;
                if (idx < len) {
                    word |= static_cast<uint32_t>(static_cast<uint8_t>(entry_name[idx])) << (8 * b);
                }
            }
            ops.push_back(word);
        }
        emit(15 /* OpEntryPoint */, ops);
    }

    if (use_spec_x) {
        emit(331 /* OpExecutionModeId */, {kEntry, 38 /* LocalSizeId */, kSpecX, kConstY, kConstZ});
        emit(71 /* OpDecorate */, {kSpecX, 1 /* SpecId */, spec_id_x});
        emit(21 /* OpTypeInt */, {kU32, 32, 0});
        emit(50 /* OpSpecConstant */, {kU32, kSpecX, lx});
        emit(43 /* OpConstant */, {kU32, kConstY, ly});
        emit(43 /* OpConstant */, {kU32, kConstZ, lz});
    } else {
        emit(16 /* OpExecutionMode */, {kEntry, 17 /* LocalSize */, lx, ly, lz});
    }

    emit(54 /* OpFunction */, {kVoid, kEntry, 0u, kFnType});
    if (emit_ballot) {
        emit(339 /* OpGroupNonUniformBallot */, {kUvec4, 20, 21, 22});
    }
    emit(56 /* OpFunctionEnd */, {});
    return w;
}

std::string ReadWholeFile(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

// -----------------------------------------------------------------------------
// Rich Mock Vulkan ICD supporting dual physical devices under ONE VkInstance,
// configurable hardware capabilities, OpenRR retry simulation, and inspection of
// exact VkDeviceCreateInfo / VkComputePipelineCreateInfo passed downstream.
// -----------------------------------------------------------------------------

struct MockPhysConfig {
    uint32_t api_version = VK_API_VERSION_1_3;
    uint32_t vendor_id = 0x10DEu;  // Deliberately spoofed NVIDIA vendorID (OptiScaler immunity!)
    VkDriverId driver_id = VK_DRIVER_ID_AMD_PROPRIETARY;
    const char* driver_info = "26.10.0";
    uint32_t real_subgroup_size = 64;
    uint32_t min_subgroup_size = 32;
    uint32_t max_subgroup_size = 64;
    uint32_t max_compute_workgroup_subgroups = 64;
    VkShaderStageFlags required_subgroup_size_stages = VK_SHADER_STAGE_COMPUTE_BIT;
    VkBool32 feat_subgroup_size_control = VK_TRUE;
    VkBool32 feat_compute_full_subgroups = VK_TRUE;
    bool expose_ssc_ext = true;
};

struct CapturedPipelineStage {
    std::string entry_point;
    VkPipelineShaderStageCreateFlags flags = 0;
    bool has_req_subgroup_size = false;
    uint32_t req_subgroup_size = 0;
    bool has_pipeline_binary = false;
    VkShaderModule module = VK_NULL_HANDLE;
};

struct MockPhase1Icd;

struct MockHandle {
    void* dispatch_key;  // Always points to MockPhase1Icd* (or per-device sub-key)
    MockPhase1Icd* icd;
    uint32_t id;
};

struct MockPhase1Icd {
    MockPhysConfig phys_cfg[2];
    MockHandle inst_obj{nullptr, nullptr, 1};
    MockHandle phys_obj[2] = {{nullptr, nullptr, 10}, {nullptr, nullptr, 11}};
    MockHandle dev_obj[4] = {
        {nullptr, nullptr, 100},
        {nullptr, nullptr, 101},
        {nullptr, nullptr, 102},
        {nullptr, nullptr, 103},
    };
    int next_dev_slot = 0;

    // Configurable next vkCreateDevice failure (for OpenRR rr_pe_vkdevice.cpp retry test).
    VkResult fail_next_create_device_result = VK_SUCCESS;
    uint32_t create_device_calls = 0;
    uint32_t create_device_successes = 0;
    bool last_dev_enabled_ssc = false;
    bool last_dev_enabled_full = false;
    bool last_dev_has_ssc_ext = false;
    bool last_dev_has_vk13_node = false;
    bool last_dev_has_ssc_node = false;
    const void* last_dev_pnext = nullptr;

    uint32_t create_shader_calls = 0;
    uint32_t create_pipe_calls = 0;
    uint32_t pipelines_created = 0;
    uint32_t pipelines_destroyed = 0;
    std::vector<CapturedPipelineStage> last_batch_stages;

    void Init() {
        *this = MockPhase1Icd{};
        inst_obj = MockHandle{this, this, 1};
        phys_obj[0] = MockHandle{this, this, 10};  // Shares dispatch_key with inst_obj!
        phys_obj[1] = MockHandle{this, this, 11};  // Second phys under SAME VkInstance!
        // Distinct dispatch keys per logical VkDevice so multiple logical devices can coexist.
        for (int i = 0; i < 4; ++i) {
            dev_obj[i] = MockHandle{&dev_obj[i].id, this, static_cast<uint32_t>(100 + i)};
        }
    }

    VkPhysicalDevice Phys(int idx) { return reinterpret_cast<VkPhysicalDevice>(&phys_obj[idx]); }
};

MockPhase1Icd g_p1;

const MockPhysConfig& PhysCfgFromHandle(VkPhysicalDevice phys) {
    auto* mh = reinterpret_cast<MockHandle*>(phys);
    return (mh->id == 10u) ? g_p1.phys_cfg[0] : g_p1.phys_cfg[1];
}

VKAPI_ATTR VkResult VKAPI_CALL P1CreateInstance(const VkInstanceCreateInfo*,
                                                const VkAllocationCallbacks*,
                                                VkInstance* pInstance) {
    *pInstance = reinterpret_cast<VkInstance>(&g_p1.inst_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P1DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR void VKAPI_CALL P1GetPhysProps(VkPhysicalDevice phys, VkPhysicalDeviceProperties* pProps) {
    const auto& cfg = PhysCfgFromHandle(phys);
    *pProps = VkPhysicalDeviceProperties{};
    pProps->apiVersion = cfg.api_version;
    pProps->vendorID = cfg.vendor_id;
}

VKAPI_ATTR void VKAPI_CALL P1GetPhysProps2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2* pProps) {
    const auto& cfg = PhysCfgFromHandle(phys);
    pProps->properties = VkPhysicalDeviceProperties{};
    pProps->properties.apiVersion = cfg.api_version;
    pProps->properties.vendorID = cfg.vendor_id;

    auto* cur = static_cast<VkBaseOutStructure*>(pProps->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
            auto* driver = reinterpret_cast<VkPhysicalDeviceDriverProperties*>(cur);
            driver->driverID = cfg.driver_id;
            std::strncpy(driver->driverInfo, cfg.driver_info, sizeof(driver->driverInfo) - 1);
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
            auto* sg = reinterpret_cast<VkPhysicalDeviceSubgroupProperties*>(cur);
            sg->subgroupSize = cfg.real_subgroup_size;
            sg->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
            sg->supportedOperations = VK_SUBGROUP_FEATURE_BALLOT_BIT;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES) {
            auto* v11 = reinterpret_cast<VkPhysicalDeviceVulkan11Properties*>(cur);
            v11->subgroupSize = cfg.real_subgroup_size;
            v11->subgroupSupportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
            v11->subgroupSupportedOperations = VK_SUBGROUP_FEATURE_BALLOT_BIT;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES) {
            auto* ssc = reinterpret_cast<VkPhysicalDeviceSubgroupSizeControlProperties*>(cur);
            ssc->minSubgroupSize = cfg.min_subgroup_size;
            ssc->maxSubgroupSize = cfg.max_subgroup_size;
            ssc->maxComputeWorkgroupSubgroups = cfg.max_compute_workgroup_subgroups;
            ssc->requiredSubgroupSizeStages = cfg.required_subgroup_size_stages;
        }
        cur = cur->pNext;
    }
}

VKAPI_ATTR void VKAPI_CALL P1GetPhysFeats2(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2* pFeats) {
    const auto& cfg = PhysCfgFromHandle(phys);
    auto* cur = static_cast<VkBaseOutStructure*>(pFeats->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            auto* ssc = reinterpret_cast<VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
            ssc->subgroupSizeControl = cfg.feat_subgroup_size_control;
            ssc->computeFullSubgroups = cfg.feat_compute_full_subgroups;
        }
        cur = cur->pNext;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL P1EnumDevExts(VkPhysicalDevice phys,
                                             const char* pLayerName,
                                             uint32_t* pCount,
                                             VkExtensionProperties* pProps) {
    if (pLayerName) {
        *pCount = 0;
        return VK_SUCCESS;
    }
    const auto& cfg = PhysCfgFromHandle(phys);
    if (!cfg.expose_ssc_ext) {
        *pCount = 0;
        return VK_SUCCESS;
    }
    if (!pProps) {
        *pCount = 1;
        return VK_SUCCESS;
    }
    if (*pCount == 0) {
        return VK_INCOMPLETE;
    }
    VkExtensionProperties ep{};
    std::strncpy(ep.extensionName, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
                 VK_MAX_EXTENSION_NAME_SIZE - 1);
    ep.specVersion = 2;
    pProps[0] = ep;
    *pCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL P1CreateDevice(VkPhysicalDevice,
                                              const VkDeviceCreateInfo* pCreateInfo,
                                              const VkAllocationCallbacks*,
                                              VkDevice* pDevice) {
    g_p1.create_device_calls++;
    g_p1.last_dev_pnext = pCreateInfo->pNext;
    g_p1.last_dev_enabled_ssc = false;
    g_p1.last_dev_enabled_full = false;
    g_p1.last_dev_has_vk13_node = false;
    g_p1.last_dev_has_ssc_node = false;
    g_p1.last_dev_has_ssc_ext = false;

    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
        if (std::strcmp(pCreateInfo->ppEnabledExtensionNames[i],
                        VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME) == 0) {
            g_p1.last_dev_has_ssc_ext = true;
        }
    }
    const auto* cur = static_cast<const VkBaseInStructure*>(pCreateInfo->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            g_p1.last_dev_has_vk13_node = true;
            const auto* v13 = reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(cur);
            g_p1.last_dev_enabled_ssc |= (v13->subgroupSizeControl == VK_TRUE);
            g_p1.last_dev_enabled_full |= (v13->computeFullSubgroups == VK_TRUE);
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            g_p1.last_dev_has_ssc_node = true;
            const auto* ssc =
                reinterpret_cast<const VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
            g_p1.last_dev_enabled_ssc |= (ssc->subgroupSizeControl == VK_TRUE);
            g_p1.last_dev_enabled_full |= (ssc->computeFullSubgroups == VK_TRUE);
        }
        cur = cur->pNext;
    }

    if (g_p1.fail_next_create_device_result != VK_SUCCESS) {
        VkResult r = g_p1.fail_next_create_device_result;
        g_p1.fail_next_create_device_result = VK_SUCCESS;
        *pDevice = VK_NULL_HANDLE;
        return r;
    }

    g_p1.create_device_successes++;
    int slot = g_p1.next_dev_slot++;
    if (slot >= 4) slot = 3;
    *pDevice = reinterpret_cast<VkDevice>(&g_p1.dev_obj[slot]);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P1DestroyDevice(VkDevice, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL P1CreateShaderModule(VkDevice,
                                                    const VkShaderModuleCreateInfo*,
                                                    const VkAllocationCallbacks*,
                                                    VkShaderModule* pMod) {
    const uint32_t id = ++g_p1.create_shader_calls;
    *pMod = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(0x50000u + id));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P1DestroyShaderModule(VkDevice,
                                                 VkShaderModule,
                                                 const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL P1CreateComputePipelines(VkDevice,
                                                        VkPipelineCache,
                                                        uint32_t count,
                                                        const VkComputePipelineCreateInfo* pInfos,
                                                        const VkAllocationCallbacks*,
                                                        VkPipeline* pPipelines) {
    g_p1.create_pipe_calls++;
    g_p1.last_batch_stages.clear();
    for (uint32_t i = 0; i < count; ++i) {
        CapturedPipelineStage cap;
        cap.entry_point = pInfos[i].stage.pName ? pInfos[i].stage.pName : "";
        cap.flags = pInfos[i].stage.flags;
        cap.module = pInfos[i].stage.module;
        for (const auto* n = static_cast<const VkBaseInStructure*>(pInfos[i].pNext); n; n = n->pNext) {
            if (n->sType == VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR) {
                cap.has_pipeline_binary = true;
            }
        }
        for (const auto* n = static_cast<const VkBaseInStructure*>(pInfos[i].stage.pNext); n;
             n = n->pNext) {
            if (n->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO) {
                cap.has_req_subgroup_size = true;
                cap.req_subgroup_size =
                    reinterpret_cast<const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*>(n)
                        ->requiredSubgroupSize;
            }
        }
        g_p1.last_batch_stages.push_back(std::move(cap));
        g_p1.pipelines_created++;
        pPipelines[i] =
            reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x90000u + g_p1.pipelines_created));
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P1DestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*) {
    g_p1.pipelines_destroyed++;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL P1DeviceProcAddr(VkDevice, const char* pName) {
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1DestroyDevice);
    if (std::strcmp(pName, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1CreateShaderModule);
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1DestroyShaderModule);
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1CreateComputePipelines);
    if (std::strcmp(pName, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1DestroyPipeline);
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL P1InstanceProcAddr(VkInstance, const char* pName) {
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1CreateInstance);
    if (std::strcmp(pName, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1DestroyInstance);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1GetPhysProps);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1GetPhysProps2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1GetPhysProps2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1GetPhysFeats2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1GetPhysFeats2);
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1EnumDevExts);
    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P1CreateDevice);
    return nullptr;
}

Wave32Profile MakeTestWave32Profile() {
    Wave32Profile p;
    p.profile_id = "test-remix-wave32";
    p.enabled = true;
    p.report_subgroup_size_32 = true;
    p.target_entry_point = "compact_active_pixels";
    p.required_subgroup_size = 32;
    p.require_full_subgroups = true;
    return p;
}

VkInstance CreateMockInstance(uint32_t app_api_version) {
    auto create_inst = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    EXPECT_TRUE(create_inst != nullptr);

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = app_api_version;

    VkLayerInstanceLink tail{};
    VkLayerInstanceLink head{&tail, &P1InstanceProcAddr, nullptr};
    VkLayerInstanceCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    lci.function = VK_LAYER_LINK_INFO;
    lci.u.pLayerInfo = &head;

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pNext = &lci;
    ci.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    EXPECT_EQ(create_inst(&ci, nullptr, &inst), VK_SUCCESS);
    return inst;
}

VkResult CreateMockDevice(VkInstance inst,
                          VkPhysicalDevice phys,
                          const void* extra_pnext,
                          uint32_t ext_count,
                          const char* const* exts,
                          VkDevice* out_dev) {
    auto create_dev =
        reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(inst, "vkCreateDevice"));
    EXPECT_TRUE(create_dev != nullptr);

    VkLayerDeviceLink dtail{};
    VkLayerDeviceLink dhead{&dtail, &P1InstanceProcAddr, &P1DeviceProcAddr};
    VkLayerDeviceCreateInfo dlci{};
    dlci.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    dlci.pNext = extra_pnext;
    dlci.function = VK_LAYER_LINK_INFO;
    dlci.u.pLayerInfo = &dhead;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &dlci;
    dci.enabledExtensionCount = ext_count;
    dci.ppEnabledExtensionNames = exts;

    return create_dev(phys, &dci, nullptr, out_dev);
}

VkShaderModule UploadSpv(VkDevice dev, const std::vector<uint32_t>& words) {
    auto create_sm = reinterpret_cast<PFN_vkCreateShaderModule>(
        vkGetDeviceProcAddr(dev, "vkCreateShaderModule"));
    EXPECT_TRUE(create_sm != nullptr);
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = words.size() * sizeof(uint32_t);
    ci.pCode = words.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    EXPECT_EQ(create_sm(dev, &ci, nullptr, &mod), VK_SUCCESS);
    return mod;
}

}  // namespace

// -----------------------------------------------------------------------------
// 1. Pure C++ SHA-256 NIST Vector Check
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_Sha256MatchesNistTestVectors) {
    EXPECT_EQ(ComputeSha256Hex("", 0),
              std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    EXPECT_EQ(ComputeSha256Hex("abc", 3),
              std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const char* multi = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    EXPECT_EQ(ComputeSha256Hex(multi, std::strlen(multi)),
              std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

// -----------------------------------------------------------------------------
// 2. Effective API Version = min(app, phys), 0 -> 1.0
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_EffectiveApiVersionMinAndZeroHandling) {
    EXPECT_EQ(ComputeEffectiveApiVersion(0, VK_API_VERSION_1_3), VK_API_VERSION_1_0);
    EXPECT_EQ(ComputeEffectiveApiVersion(VK_API_VERSION_1_3, 0), VK_API_VERSION_1_0);
    EXPECT_EQ(ComputeEffectiveApiVersion(VK_API_VERSION_1_2, VK_API_VERSION_1_4), VK_API_VERSION_1_2);
    EXPECT_EQ(ComputeEffectiveApiVersion(VK_API_VERSION_1_4, VK_API_VERSION_1_2), VK_API_VERSION_1_2);
    EXPECT_FALSE(IsApiVersionAtLeast13(0));
    EXPECT_FALSE(IsApiVersionAtLeast13(VK_API_VERSION_1_2));
    EXPECT_TRUE(IsApiVersionAtLeast13(VK_API_VERSION_1_3));
    EXPECT_TRUE(IsApiVersionAtLeast13(VK_API_VERSION_1_4));
}

// -----------------------------------------------------------------------------
// 3. Same-VkInstance Dual Physical Device Isolation + Consistent Subgroup/Vk11 Spoof
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_SameInstanceDualPhysicalDeviceIsolationAndDualStructSpoof) {
    ResetLayerStateForTests();
    g_p1.Init();
    // phys0: Wave64 RDNA4 with spoofed NVIDIA vendorID (OptiScaler immunity!).
    g_p1.phys_cfg[0].vendor_id = 0x10DEu;
    g_p1.phys_cfg[0].real_subgroup_size = 64;
    // phys1: Same VkInstance, native Wave32 or never promised (stays false!).
    g_p1.phys_cfg[1].real_subgroup_size = 32;

    SetTestProfileOverrideForTests(MakeTestWave32Profile());
    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);

    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    EXPECT_TRUE(get_props2 != nullptr);

    // Query phys0 with BOTH VkPhysicalDeviceSubgroupProperties AND VkPhysicalDeviceVulkan11Properties.
    VkPhysicalDeviceVulkan11Properties v11{};
    v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    sg.pNext = &v11;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;

    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);
    EXPECT_EQ(v11.subgroupSize, 32u);
    EXPECT_TRUE(QueryPhysPromisedWave32ForTests(inst, g_p1.Phys(0)));
    EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p1.Phys(1)));

    // Query phys1 under SAME VkInstance -> MUST stay unpromised!
    sg.subgroupSize = 0;
    v11.subgroupSize = 0;
    get_props2(g_p1.Phys(1), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);  // Its own native 32
    EXPECT_EQ(v11.subgroupSize, 32u);
    EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p1.Phys(1)));

    // Create logical devices on BOTH physical devices under the SAME VkInstance.
    VkDevice dev0 = VK_NULL_HANDLE;
    VkDevice dev1 = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev0), VK_SUCCESS);
    EXPECT_TRUE(g_p1.last_dev_enabled_ssc && g_p1.last_dev_enabled_full);
    EXPECT_TRUE(g_p1.last_dev_has_ssc_node);
    EXPECT_FALSE(g_p1.last_dev_has_vk13_node);

    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(1), nullptr, 0, nullptr, &dev1), VK_SUCCESS);
    EXPECT_FALSE(g_p1.last_dev_has_ssc_node);  // phys1 untouched!

    EXPECT_TRUE(QueryDevicePromisedWave32ForTests(dev0));
    EXPECT_FALSE(QueryDevicePromisedWave32ForTests(dev1));  // Zero spillover!

    // Also verify a promised target name on dev1 (unpromised device) does NOT rewrite or fail.
    const auto bad_target_spv = BuildComputeSpv("compact_active_pixels", 16, 1, 1, true);
    VkShaderModule m1 = UploadSpv(dev1, bad_target_spv);
    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev1, "vkCreateComputePipelines"));
    VkComputePipelineCreateInfo cp{};
    cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = m1;
    cp.stage.pName = "compact_active_pixels";
    VkPipeline pipe1 = VK_NULL_HANDLE;
    EXPECT_EQ(create_cp(dev1, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe1), VK_SUCCESS);
    EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
}

// -----------------------------------------------------------------------------
// 4. Anti-Fingerprint-Collision Negative Test (32x32 + Ballot, non-target entry)
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_AntiFingerprintCollisionNonTargetPassesThroughZeroBrokenPromise) {
    ResetLayerStateForTests();
    g_p1.Init();
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);

    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);
    EXPECT_TRUE(QueryDevicePromisedWave32ForTests(dev));

    // Unrelated compute pipeline colliding on structural fingerprint (32x32x1 + reachable Ballot)
    // AND even carrying ALLOW_VARYING_SUBGROUP_SIZE_BIT: MUST passthrough unmodified!
    const auto colliding_spv = BuildComputeSpv("unrelated_game_pass", 32, 32, 1, true);
    VkShaderModule mod_collide = UploadSpv(dev, colliding_spv);

    // Real promised target compact_active_pixels in the SAME mixed batch.
    const auto target_spv = BuildComputeSpv("compact_active_pixels", 32, 32, 1, true);
    VkShaderModule mod_target = UploadSpv(dev, target_spv);

    VkComputePipelineCreateInfo batch[2] = {};
    batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[0].stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT;
    batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[0].stage.module = mod_collide;
    batch[0].stage.pName = "unrelated_game_pass";

    batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[1].stage.module = mod_target;
    batch[1].stage.pName = "compact_active_pixels";

    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    VkPipeline pipes[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 2, batch, nullptr, pipes), VK_SUCCESS);
    EXPECT_NE(pipes[0], VK_NULL_HANDLE);
    EXPECT_NE(pipes[1], VK_NULL_HANDLE);

    // Slot 0: colliding non-target MUST be 100% untouched; discovery counter logged.
    EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    EXPECT_EQ(g_p1.last_batch_stages[0].flags,
              VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT);
    EXPECT_EQ(GetHitCounters().pipeline_discovery_fingerprint_hits.load(), 1u);

    // Slot 1: real target rewritten to Wave32 + REQUIRE_FULL_SUBGROUPS_BIT.
    EXPECT_TRUE(g_p1.last_batch_stages[1].has_req_subgroup_size);
    EXPECT_EQ(g_p1.last_batch_stages[1].req_subgroup_size, 32u);
    EXPECT_TRUE((g_p1.last_batch_stages[1].flags &
                 VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT) != 0);

    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().pipeline_wave32_rewritten_hits.load(), 1u);
    EXPECT_EQ(GetHitCounters().pipeline_non_target_passthrough_hits.load(), 1u);
}

// -----------------------------------------------------------------------------
// 5. Real OpenRR .spv Corpus Test -> 100% Non-Target, 0 Hits, 0 Broken-Promise
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_RealOpenRRSpvCorpusZeroHitsZeroBrokenPromise) {
    ResetLayerStateForTests();
    g_p1.Init();
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    std::string shader_dir = GetEnvString("REDRT_OPENRR_SHADER_DIR");
    if (shader_dir.empty()) {
        shader_dir = std::string(RDNA4_SOURCE_DIR) + "/../OpenRR/build/asi/stage/openrr-amd/shaders";
    }
    if (!std::filesystem::exists(shader_dir)) {
        std::fprintf(stderr,
                     "[SKIP] optional OpenRR .spv corpus not found at '%s' "
                     "(set REDRT_OPENRR_SHADER_DIR to run corpus check)\n",
                     shader_dir.c_str());
        return;
    }

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);

    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);

    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    auto destroy_sm = reinterpret_cast<PFN_vkDestroyShaderModule>(
        vkGetDeviceProcAddr(dev, "vkDestroyShaderModule"));

    size_t spv_files_checked = 0;
    size_t entry_points_checked = 0;

    for (const auto& entry : std::filesystem::directory_iterator(shader_dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".spv") {
            continue;
        }
        std::ifstream ifs(entry.path(), std::ios::binary);
        EXPECT_TRUE(static_cast<bool>(ifs));
        std::vector<char> raw((std::istreambuf_iterator<char>(ifs)),
                              std::istreambuf_iterator<char>());
        EXPECT_TRUE(raw.size() >= 20 && (raw.size() % 4) == 0);

        std::vector<uint32_t> words(raw.size() / 4);
        std::memcpy(words.data(), raw.data(), raw.size());
        const auto ep_names =
            ListSpirvEntryPoints(words.data(), words.size(), kSpvExecutionModelGLCompute);
        EXPECT_FALSE(ep_names.empty());

        VkShaderModule mod = UploadSpv(dev, words);
        for (const auto& ep : ep_names) {
            VkComputePipelineCreateInfo cp{};
            cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp.stage.module = mod;
            cp.stage.pName = ep.c_str();
            VkPipeline pipe = VK_NULL_HANDLE;
            EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);
            EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
            ++entry_points_checked;
        }
        destroy_sm(dev, mod, nullptr);
        ++spv_files_checked;
    }

    EXPECT_TRUE(spv_files_checked >= 50u);
    EXPECT_TRUE(entry_points_checked >= 50u);
    EXPECT_EQ(GetHitCounters().pipeline_wave32_rewritten_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().pipeline_non_target_passthrough_hits.load(), entry_points_checked);
}

// -----------------------------------------------------------------------------
// 6. All 4 Broken-Promise Scenarios + Marker File + Spec-Legal VkResult + Host Survival
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_Wave32ReportingRequiresCompatibleDriver) {
    struct Case {
        VkDriverId id;
        const char* version;
        uint32_t subgroup_size;
        const char* family = "amd_proprietary";
    };
    for (const auto& test : {Case{VK_DRIVER_ID_AMD_PROPRIETARY, "27.99.100", 64},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.9.99", 64},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.9.99 (LLPC)", 64},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "unknown", 64},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.10.0abc", 64},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.10.0.1.2 (LLPC)", 64},
                             Case{VK_DRIVER_ID_MESA_RADV, "Mesa 26.10.0", 64},
                             Case{VK_DRIVER_ID_MESA_RADV, "26.10.0", 64, "mesa_radv"},
                             Case{VK_DRIVER_ID_MESA_RADV, "Mesa 26.10.0", 32, "mesa_radv"},
                             Case{VK_DRIVER_ID_MESA_RADV, "Mesa 26.10.0-devel (git-1234567)", 32, "mesa_radv"},
                             Case{VK_DRIVER_ID_MESA_RADV, "Mesa 26.10.1-arch1.1", 32, "mesa_radv"},
                             Case{VK_DRIVER_ID_MESA_RADV, "Mesa 26.10.0-1ubuntu1~24.04.1", 32, "mesa_radv"},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.10.0", 32},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.11.2 (LLPC)", 32},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "26.20.25.01 (LLPC)", 32},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Adrenalin 26.11.2 (LLPC)", 32},
                             Case{VK_DRIVER_ID_AMD_PROPRIETARY, "27.99.99", 32}}) {
        ResetLayerStateForTests();
        g_p1.Init();
        g_p1.phys_cfg[0].driver_id = test.id;
        g_p1.phys_cfg[0].driver_info = test.version;
        Wave32Profile profile = MakeTestWave32Profile();
        profile.driver_family = test.family;
        profile.driver_min_version = "26.10.0";
        profile.driver_max_version = "27.99.99";
        SetTestProfileOverrideForTests(profile);
        VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
        auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        get_props2(g_p1.Phys(0), &p2);
        EXPECT_EQ(sg.subgroupSize, test.subgroup_size);
    }
}

RDNA4_TEST(Phase1_FirstPropertiesQueryAfterDeviceCreationDoesNotSpoof) {
    ResetLayerStateForTests();
    g_p1.Init();
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);
    EXPECT_FALSE(QueryDevicePromisedWave32ForTests(dev));

    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 64u);
    EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p1.Phys(0)));
}

RDNA4_TEST(Phase1_BrokenPromiseScenario1_CreateDeviceConflictReturnsInitFailed) {
    ResetLayerStateForTests();
    g_p1.Init();
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    const std::string marker = "/tmp/rdna4_test_bp_scenario1.marker";
    std::remove(marker.c_str());
    SetBrokenPromiseMarkerPathForTests(marker);

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);

    // (1a) Promoted feature conflict: BOTH Vulkan13Features AND SubgroupSizeControlFeatures.
    VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
    ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    VkPhysicalDeviceVulkan13Features vk13{};
    vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vk13.pNext = &ssc;

    VkDevice dev = VK_NULL_HANDLE;
    const VkResult res1 = CreateMockDevice(inst, g_p1.Phys(0), &vk13, 0, nullptr, &dev);
    EXPECT_EQ(res1, VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(dev, VK_NULL_HANDLE);
    EXPECT_EQ(g_p1.create_device_calls, 0u);  // Downstream NOT called with broken chain!
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 1u);

    const std::string content = ReadWholeFile(marker);
    EXPECT_TRUE(content.find("FATAL_PROMISE_BROKEN") != std::string::npos);
    EXPECT_TRUE(content.find("stage=vkCreateDevice") != std::string::npos);

    // (1b) Unknown prefix struct before target SubgroupSizeControlFeatures{FALSE, FALSE}.
    struct UnknownPrefix {
        VkStructureType sType;
        const void* pNext;
        uint64_t payload;
    };
    UnknownPrefix unk{static_cast<VkStructureType>(1000999777), &ssc, 0x42};
    g_p1.fail_next_create_device_result = VK_ERROR_FEATURE_NOT_PRESENT;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), &unk, 0, nullptr, &dev),
              VK_ERROR_FEATURE_NOT_PRESENT);
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);

    const VkResult res2 = CreateMockDevice(inst, g_p1.Phys(0), &unk, 0, nullptr, &dev);
    EXPECT_EQ(res2, VK_SUCCESS);
    EXPECT_NE(dev, VK_NULL_HANDLE);
    EXPECT_EQ(g_p1.create_device_calls, 2u);
    EXPECT_FALSE(QueryDevicePromisedWave32ForTests(dev));
    EXPECT_FALSE(ssc.subgroupSizeControl);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 1u);
    EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p1.Phys(0)));
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 64u);

    std::remove(marker.c_str());
}

RDNA4_TEST(Phase1_BrokenPromiseScenario2And3_TargetReq64MismatchAndCallerReq32Passthrough) {
    ResetLayerStateForTests();
    g_p1.Init();

    const auto good_spv = BuildComputeSpv("compact_active_pixels", 32, 32, 1, true);
    const std::string good_sha = ComputeSha256Hex(good_spv.data(), good_spv.size() * sizeof(uint32_t));

    Wave32Profile prof = MakeTestWave32Profile();
    prof.allowed_shader_sha256s = {good_sha};
    SetTestProfileOverrideForTests(prof);

    const std::string marker = "/tmp/rdna4_test_bp_scenario2.marker";
    std::remove(marker.c_str());
    SetBrokenPromiseMarkerPathForTests(marker);

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);

    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);
    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));

    VkShaderModule mod_good = UploadSpv(dev, good_spv);

    // Scenario 3: Promised target with caller legal requiredSubgroupSize == 32 -> legal passthrough!
    {
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req32{};
        req32.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
        req32.requiredSubgroupSize = 32;

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.pNext = &req32;
        cp.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod_good;
        cp.stage.pName = "compact_active_pixels";

        VkPipeline pipe = VK_NULL_HANDLE;
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);
        EXPECT_NE(pipe, VK_NULL_HANDLE);
        EXPECT_EQ(GetHitCounters().pipeline_wave32_caller_honored_hits.load(), 1u);
        EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    }

    // Scenario 2a (Phase 2 refactored contract): Promised target with caller requiredSubgroupSize == 64
    // is a WaveSize policy mismatch -> MUST passthrough unmodified (NEVER masquerade as OOM!).
    {
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req64{};
        req64.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
        req64.requiredSubgroupSize = 64;

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.pNext = &req64;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod_good;
        cp.stage.pName = "compact_active_pixels";

        VkPipeline pipe = VK_NULL_HANDLE;
        const VkResult r = create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe);
        EXPECT_EQ(r, VK_SUCCESS);
        EXPECT_NE(r, VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT_NE(pipe, VK_NULL_HANDLE);
        EXPECT_TRUE(g_p1.last_batch_stages[0].has_req_subgroup_size);
        EXPECT_EQ(g_p1.last_batch_stages[0].req_subgroup_size, 64u);
    }

    // Scenario 2b (Phase 2 refactored contract): SHA-256 mismatch is an ordinary policy mismatch
    // -> MUST passthrough unmodified (NEVER return VK_ERROR_OUT_OF_HOST_MEMORY!).
    {
        const auto wrong_sha_spv = BuildComputeSpv("compact_active_pixels", 32, 16, 1, true);
        VkShaderModule mod_wrong = UploadSpv(dev, wrong_sha_spv);
        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod_wrong;
        cp.stage.pName = "compact_active_pixels";

        VkPipeline pipe = VK_NULL_HANDLE;
        const VkResult r = create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe);
        EXPECT_EQ(r, VK_SUCCESS);
        EXPECT_NE(r, VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT_NE(pipe, VK_NULL_HANDLE);
        EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    }

    // Scenario 2c (Phase 2 refactored contract): VUID-02757/02785 failure (specialized X=16, X%32!=0)
    // -> MUST passthrough unmodified without returning OOM.
    {
        const auto spec_spv = BuildComputeSpv("compact_active_pixels", 32, 32, 1, true, true, 0);
        const std::string spec_sha = ComputeSha256Hex(spec_spv.data(), spec_spv.size() * sizeof(uint32_t));
        prof.allowed_shader_sha256s.push_back(spec_sha);
        SetTestProfileOverrideForTests(prof);
        VkShaderModule mod_spec = UploadSpv(dev, spec_spv);
        VkNegotiateLayerInterface neg{LAYER_NEGOTIATE_INTERFACE_STRUCT, nullptr, 2, nullptr, nullptr, nullptr};
        EXPECT_EQ(vkNegotiateLoaderLayerInterfaceVersion(&neg), VK_SUCCESS);

        uint32_t bad_x = 16;
        VkSpecializationMapEntry me{0, 0, sizeof(uint32_t)};
        VkSpecializationInfo si{1, &me, sizeof(uint32_t), &bad_x};

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod_spec;
        cp.stage.pName = "compact_active_pixels";
        cp.stage.pSpecializationInfo = &si;

        VkPipeline pipe = VK_NULL_HANDLE;
        const VkResult r = create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe);
        EXPECT_EQ(r, VK_SUCCESS);
        EXPECT_NE(r, VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT_NE(pipe, VK_NULL_HANDLE);
        EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    }

    EXPECT_EQ(GetHitCounters().pipeline_policy_mismatch_passthrough_hits.load(), 3u);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    std::remove(marker.c_str());
}

RDNA4_TEST(Phase1_BrokenPromiseScenario4_MixedBatchAtomicRollbackAndZeroLeaks) {
    ResetLayerStateForTests();
    g_p1.Init();
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);

    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);

    const auto ok_nontarget_spv = BuildComputeSpv("normal_compute", 64, 1, 1, false);
    const auto vuid_fail_spv = BuildComputeSpv("compact_active_pixels", 64, 64, 1, true);  // 4096/32=128 > max=64 (VUID-02756!)
    VkShaderModule m_ok = UploadSpv(dev, ok_nontarget_spv);
    VkShaderModule m_bad = UploadSpv(dev, vuid_fail_spv);

    VkComputePipelineCreateInfo batch[2] = {};
    batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[0].stage.module = m_ok;
    batch[0].stage.pName = "normal_compute";

    batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[1].stage.module = m_bad;
    batch[1].stage.pName = "compact_active_pixels";

    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    VkPipeline pipes[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    // Phase 2 refactored contract: slot 1 VUID-02756 policy mismatch MUST NOT blow up
    // unrelated slot 0 or return VK_ERROR_OUT_OF_HOST_MEMORY; both slots passthrough cleanly!
    const VkResult r = create_cp(dev, VK_NULL_HANDLE, 2, batch, nullptr, pipes);
    EXPECT_EQ(r, VK_SUCCESS);
    EXPECT_NE(r, VK_ERROR_OUT_OF_HOST_MEMORY);
    EXPECT_NE(pipes[0], VK_NULL_HANDLE);
    EXPECT_NE(pipes[1], VK_NULL_HANDLE);
    EXPECT_FALSE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    EXPECT_FALSE(g_p1.last_batch_stages[1].has_req_subgroup_size);
    EXPECT_EQ(QueryTrackedPipelineCountForTests(), size_t{2});
    EXPECT_EQ(GetHitCounters().pipeline_policy_mismatch_passthrough_hits.load(), 1u);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
}

// -----------------------------------------------------------------------------
// 7. OpenRR rr_pe_vkdevice.cpp Retry Simulation + Idempotent Zero-Copy + <1.3 EXT
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_OpenRRRetrySimulationAndSharedDeviceRejectionSemantics) {
    ResetLayerStateForTests();
    g_p1.Init();
    // Test Vulkan 1.2 app on 1.4 GPU -> effective_api_version = 1.2 (< 1.3), needs VK_EXT_subgroup_size_control!
    g_p1.phys_cfg[0].api_version = VK_API_VERSION_1_4;
    g_p1.phys_cfg[0].expose_ssc_ext = true;
    SetTestProfileOverrideForTests(MakeTestWave32Profile());

    VkInstance inst = CreateMockInstance(VK_API_VERSION_1_2);
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p1.Phys(0), &p2);
    EXPECT_EQ(sg.subgroupSize, 32u);

    // Attempt 1 (OpenRR rr_pe_vkdevice.cpp:41-62): OpenRR already enabled subgroupSizeControl &
    // computeFullSubgroups on SubgroupSizeControlFeatures, did NOT add VK_EXT_subgroup_size_control,
    // and downstream fails with VK_ERROR_FEATURE_NOT_PRESENT (e.g. another runtime feature).
    VkPhysicalDeviceSubgroupSizeControlFeatures openrr_ssc{};
    openrr_ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
    openrr_ssc.subgroupSizeControl = VK_TRUE;
    openrr_ssc.computeFullSubgroups = VK_TRUE;

    g_p1.fail_next_create_device_result = VK_ERROR_FEATURE_NOT_PRESENT;
    VkDevice dev_attempt1 = VK_NULL_HANDLE;
    bool openrr_prepared = true;
    const VkResult r1 =
        CreateMockDevice(inst, g_p1.Phys(0), &openrr_ssc, 0, nullptr, &dev_attempt1);
    EXPECT_EQ(r1, VK_ERROR_FEATURE_NOT_PRESENT);
    EXPECT_EQ(dev_attempt1, VK_NULL_HANDLE);
    // Layer added VK_EXT_subgroup_size_control for effective_api 1.2, did NOT record state, did NOT break promise!
    EXPECT_TRUE(g_p1.last_dev_has_ssc_ext);
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().device_wave32_enabled_hits.load(), 0u);

    // Attempt 2 (OpenRR rr_pe_vkdevice.cpp:66-72): OpenRR sets prepared = false and retries with raw game info.
    openrr_prepared = false;
    VkDevice dev_final = VK_NULL_HANDLE;
    const VkResult r2 = CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev_final);
    EXPECT_EQ(r2, VK_SUCCESS);
    EXPECT_NE(dev_final, VK_NULL_HANDLE);
    EXPECT_TRUE(g_p1.last_dev_enabled_ssc && g_p1.last_dev_enabled_full);
    EXPECT_TRUE(g_p1.last_dev_has_ssc_ext);
    EXPECT_TRUE(QueryDevicePromisedWave32ForTests(dev_final));
    EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().device_wave32_enabled_hits.load(), 1u);

    // Expected OpenRR rr_asi_main.cpp:3168 behavior: prepared==false -> shared-device RR creation rejected!
    const bool openrr_shared_rr_allowed = openrr_prepared;
    EXPECT_FALSE(openrr_shared_rr_allowed);

    // Meanwhile the game's promised compact_active_pixels pipeline succeeds with Wave32!
    const auto target_spv = BuildComputeSpv("compact_active_pixels", 32, 32, 1, true);
    VkShaderModule mod = UploadSpv(dev_final, target_spv);
    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev_final, "vkCreateComputePipelines"));
    VkComputePipelineCreateInfo cp{};
    cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = mod;
    cp.stage.pName = "compact_active_pixels";
    VkPipeline pipe = VK_NULL_HANDLE;
    EXPECT_EQ(create_cp(dev_final, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);
    EXPECT_TRUE(g_p1.last_batch_stages[0].has_req_subgroup_size);
    EXPECT_EQ(g_p1.last_batch_stages[0].req_subgroup_size, 32u);
}

// -----------------------------------------------------------------------------
// 8. VUID-02754 Conservative Default vs Whitelist + Overflow-Safe VUID-02756 + Bypasses
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase1_Vuid02754WhitelistAndVuid02756OverflowAndNonStandardBypasses) {
    ResetLayerStateForTests();
    g_p1.Init();

    const auto spv = BuildComputeSpv("compact_active_pixels", 32, 32, 1, true);
    const std::string sha = ComputeSha256Hex(spv.data(), spv.size() * sizeof(uint32_t));

    // (a) Conservative VUID-02754: ALLOW_VARYING without whitelist -> rejected!
    {
        DeviceWave32State ds;
        ds.device_promised_wave32 = true;
        ds.enabled_subgroup_size_control = true;
        ds.enabled_compute_full_subgroups = true;
        ds.phys_caps.min_subgroup_size = 32;
        ds.phys_caps.max_subgroup_size = 64;
        ds.phys_caps.max_compute_workgroup_subgroups = 64;
        ds.phys_caps.required_subgroup_size_stages = VK_SHADER_STAGE_COMPUTE_BIT;

        Wave32Profile prof = MakeTestWave32Profile();
        bool clear_av = false, want_full = false;
        std::string err;
        EXPECT_FALSE(ValidateWave32VuidRules(
            ds, prof, VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT,
            sha, "compact_active_pixels", 32, 32, 1, false, clear_av, want_full, err));

        // Now explicitly whitelist (sha, entry, 32, 32, 1) -> allowed & clears ALLOW_VARYING!
        prof.allow_varying_clear_whitelist.push_back({sha, "compact_active_pixels", 32, 32, 1});
        EXPECT_TRUE(ValidateWave32VuidRules(
            ds, prof, VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT,
            sha, "compact_active_pixels", 32, 32, 1, false, clear_av, want_full, err));
        EXPECT_TRUE(clear_av);
        EXPECT_TRUE(want_full);

        // Overflow-safe VUID-02756: UINT32_MAX * UINT32_MAX * 2 must not overflow silently!
        EXPECT_FALSE(ValidateWave32VuidRules(
            ds, prof, 0, sha, "compact_active_pixels",
            0x80000000u, 0x80000000u, 2u, false, clear_av, want_full, err));
    }

    // (b) OpenRR Idempotent zero-copy on Vulkan 1.3 with Vulkan13Features already VK_TRUE.
    {
        PhysDevCaps caps{};
        caps.subgroup_size_control = true;
        caps.compute_full_subgroups = true;
        caps.has_subgroup_size_control_ext = true;

        VkPhysicalDeviceVulkan13Features vk13{};
        vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        vk13.subgroupSizeControl = VK_TRUE;
        vk13.computeFullSubgroups = VK_TRUE;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = &vk13;

        const auto plan = PrepareDeviceCreateInfoForWave32(&dci, caps, VK_API_VERSION_1_3);
        EXPECT_EQ(plan.status, DeviceCreateRewriteStatus::kIdempotentNoCopy);
        EXPECT_EQ(plan.modified_ci.pNext, static_cast<const void*>(&vk13));
        EXPECT_EQ(plan.prefix_copy.CopiedNodeCount(), size_t{0});
    }

    // (c) Explicit bypasses for VkPipelineBinaryInfoKHR & VK_NULL_HANDLE module on non-target.
    {
        SetTestProfileOverrideForTests(MakeTestWave32Profile());
        VkInstance inst = CreateMockInstance(VK_API_VERSION_1_3);
        auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        get_props2(g_p1.Phys(0), &p2);

        VkDevice dev = VK_NULL_HANDLE;
        EXPECT_EQ(CreateMockDevice(inst, g_p1.Phys(0), nullptr, 0, nullptr, &dev), VK_SUCCESS);
        auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
            vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));

        VkPipelineBinaryInfoKHR pbin{};
        pbin.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR;

        VkComputePipelineCreateInfo batch[2] = {};
        batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        batch[0].pNext = &pbin;
        batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        batch[0].stage.module = VK_NULL_HANDLE;
        batch[0].stage.pName = "openrr_aco_kernel";

        batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        batch[1].stage.module = VK_NULL_HANDLE;
        batch[1].stage.pName = "inline_or_identifier_kernel";

        VkPipeline pipes[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 2, batch, nullptr, pipes), VK_SUCCESS);
        EXPECT_EQ(GetHitCounters().pipeline_bypass_pipeline_binary_hits.load(), 1u);
        EXPECT_EQ(GetHitCounters().pipeline_bypass_null_module_hits.load(), 1u);
        EXPECT_EQ(GetHitCounters().broken_promise_hits.load(), 0u);
    }
}
