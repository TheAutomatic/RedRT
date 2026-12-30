#include "test_framework.h"

#include "common/logger.h"
#include "common/profile_loader.h"
#include "common/sha256.h"
#include "common/spirv_scanner.h"
#include "common/toml_parser.h"
#include "phase2_fixture_shaders.h"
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

void WriteTextFile(const std::string& path, const std::string& content) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    EXPECT_TRUE(static_cast<bool>(ofs));
    ofs << content;
}

std::string ReadTextFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

void AppendEntryPointInst(std::vector<uint32_t>& w, uint32_t fn_id, const char* entry_name) {
    std::vector<uint32_t> ops = {kSpvExecutionModelGLCompute, fn_id};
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
    const uint16_t wc = static_cast<uint16_t>(1 + ops.size());
    w.push_back((static_cast<uint32_t>(wc) << 16) | 15u /* OpEntryPoint */);
    for (uint32_t v : ops) {
        w.push_back(v);
    }
}

std::vector<uint32_t> BuildDualEntrySpv(const char* entry_a, const char* entry_b) {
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
    constexpr uint32_t kUvec4 = 4;
    constexpr uint32_t kEntryA = 10;
    constexpr uint32_t kEntryB = 11;

    AppendEntryPointInst(w, kEntryA, entry_a);
    AppendEntryPointInst(w, kEntryB, entry_b);
    emit(16 /* OpExecutionMode */, {kEntryA, 17 /* LocalSize */, 64, 1, 1});
    emit(16 /* OpExecutionMode */, {kEntryB, 17 /* LocalSize */, 64, 1, 1});

    emit(54 /* OpFunction */, {kVoid, kEntryA, 0u, kFnType});
    emit(339 /* OpGroupNonUniformBallot */, {kUvec4, 20, 21, 22});
    emit(56 /* OpFunctionEnd */, {});

    emit(54 /* OpFunction */, {kVoid, kEntryB, 0u, kFnType});
    emit(339 /* OpGroupNonUniformBallot */, {kUvec4, 30, 31, 32});
    emit(56 /* OpFunctionEnd */, {});
    return w;
}

std::vector<uint32_t> BuildSpecLocalSizeSpv(const char* entry_name,
                                            uint32_t default_lx,
                                            uint32_t ly,
                                            uint32_t lz,
                                            bool emit_ballot,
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

    AppendEntryPointInst(w, kEntry, entry_name);
    emit(331 /* OpExecutionModeId */, {kEntry, 38 /* LocalSizeId */, kSpecX, kConstY, kConstZ});
    emit(71 /* OpDecorate */, {kSpecX, 1 /* SpecId */, spec_id_x});
    emit(21 /* OpTypeInt */, {kU32, 32, 0});
    emit(50 /* OpSpecConstant */, {kU32, kSpecX, default_lx});
    emit(43 /* OpConstant */, {kU32, kConstY, ly});
    emit(43 /* OpConstant */, {kU32, kConstZ, lz});
    emit(54 /* OpFunction */, {kVoid, kEntry, 0u, kFnType});
    if (emit_ballot) {
        emit(339 /* OpGroupNonUniformBallot */, {kUvec4, 20, 21, 22});
    }
    emit(56 /* OpFunctionEnd */, {});
    return w;
}

// -----------------------------------------------------------------------------
// Mock ICD for Phase 2 tests (supports downstream partial success &
// VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT simulation).
// -----------------------------------------------------------------------------

struct P2CapturedStage {
    std::string entry_point;
    VkPipelineCreateFlags pipeline_flags = 0;
    VkPipelineShaderStageCreateFlags stage_flags = 0;
    bool has_req_subgroup_size = false;
    uint32_t req_subgroup_size = 0;
    bool has_pipeline_binary = false;
};

struct P2MockHandle {
    void* dispatch_key;
    uint32_t id;
};

struct P2MockIcd {
    P2MockHandle inst_obj{nullptr, 1};
    P2MockHandle phys_obj{nullptr, 10};
    P2MockHandle phys_obj2{nullptr, 11};
    P2MockHandle dev_obj{nullptr, 100};
    P2MockHandle dev_obj2{nullptr, 101};

    VkDriverId driver_id = VK_DRIVER_ID_AMD_PROPRIETARY;
    std::string driver_info = "26.10.0";
    bool use_phys2_driver = false;
    VkDriverId phys2_driver_id = VK_DRIVER_ID_AMD_PROPRIETARY;
    std::string phys2_driver_info = "26.10.0";
    bool last_dev_enabled_ssc = false;
    bool last_dev_enabled_full = false;
    bool last_dev_modified_pnext = false;

    uint32_t create_shader_calls = 0;
    uint32_t pipelines_created = 0;
    uint32_t create_image_calls = 0;
    bool fail_image_when_color_attachment = false;
    std::vector<VkImageUsageFlags> captured_image_usages;
    // Optional slot index to fail with VK_PIPELINE_COMPILE_REQUIRED (UINT32_MAX = none).
    uint32_t fail_slot_index = UINT32_MAX;
    VkResult fail_slot_result = VK_PIPELINE_COMPILE_REQUIRED;
    std::vector<P2CapturedStage> last_batch;

    void Init() {
        *this = P2MockIcd{};
        inst_obj = P2MockHandle{this, 1};
        phys_obj = P2MockHandle{this, 10};
        phys_obj2 = P2MockHandle{this, 11};
        dev_obj = P2MockHandle{&dev_obj.id, 100};
        dev_obj2 = P2MockHandle{&dev_obj2.id, 101};
    }

    VkPhysicalDevice Phys() { return reinterpret_cast<VkPhysicalDevice>(&phys_obj); }
    VkPhysicalDevice Phys2() { return reinterpret_cast<VkPhysicalDevice>(&phys_obj2); }
};

P2MockIcd g_p2;

VKAPI_ATTR VkResult VKAPI_CALL P2CreateInstance(const VkInstanceCreateInfo*,
                                                const VkAllocationCallbacks*,
                                                VkInstance* pInstance) {
    *pInstance = reinterpret_cast<VkInstance>(&g_p2.inst_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P2DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR void VKAPI_CALL P2GetPhysProps(VkPhysicalDevice, VkPhysicalDeviceProperties* pProps) {
    *pProps = VkPhysicalDeviceProperties{};
    pProps->apiVersion = VK_API_VERSION_1_3;
    pProps->vendorID = 0x1002u;
}

VKAPI_ATTR void VKAPI_CALL P2GetPhysProps2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2* pProps) {
    pProps->properties = VkPhysicalDeviceProperties{};
    pProps->properties.apiVersion = VK_API_VERSION_1_3;
    pProps->properties.vendorID = 0x1002u;
    const bool is_phys2 = g_p2.use_phys2_driver && (phys == g_p2.Phys2());
    const VkDriverId drv_id = is_phys2 ? g_p2.phys2_driver_id : g_p2.driver_id;
    const std::string& drv_info = is_phys2 ? g_p2.phys2_driver_info : g_p2.driver_info;

    auto* cur = static_cast<VkBaseOutStructure*>(pProps->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
            auto* sg = reinterpret_cast<VkPhysicalDeviceSubgroupProperties*>(cur);
            sg->subgroupSize = 64u;
            sg->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
            sg->supportedOperations = VK_SUBGROUP_FEATURE_BALLOT_BIT;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES) {
            auto* v11 = reinterpret_cast<VkPhysicalDeviceVulkan11Properties*>(cur);
            v11->subgroupSize = 64u;
            v11->subgroupSupportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
            v11->subgroupSupportedOperations = VK_SUBGROUP_FEATURE_BALLOT_BIT;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES) {
            auto* ssc = reinterpret_cast<VkPhysicalDeviceSubgroupSizeControlProperties*>(cur);
            ssc->minSubgroupSize = 32u;
            ssc->maxSubgroupSize = 64u;
            ssc->maxComputeWorkgroupSubgroups = 64u;
            ssc->requiredSubgroupSizeStages = VK_SHADER_STAGE_COMPUTE_BIT;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
            auto* dp = reinterpret_cast<VkPhysicalDeviceDriverProperties*>(cur);
            dp->driverID = drv_id;
            const size_t copy_len =
                drv_info.size() < sizeof(dp->driverInfo) - 1
                    ? drv_info.size()
                    : sizeof(dp->driverInfo) - 1;
            std::memset(dp->driverInfo, 0, sizeof(dp->driverInfo));
            std::memcpy(dp->driverInfo, drv_info.data(), copy_len);
        }
        cur = cur->pNext;
    }
}

VKAPI_ATTR void VKAPI_CALL P2GetPhysFeats2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* pFeats) {
    auto* cur = static_cast<VkBaseOutStructure*>(pFeats->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            auto* ssc = reinterpret_cast<VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
            ssc->subgroupSizeControl = VK_TRUE;
            ssc->computeFullSubgroups = VK_TRUE;
        }
        cur = cur->pNext;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL P2EnumDevExts(VkPhysicalDevice,
                                             const char* pLayerName,
                                             uint32_t* pCount,
                                             VkExtensionProperties* pProps) {
    if (pLayerName) {
        *pCount = 0;
        return VK_SUCCESS;
    }
    if (!pProps) {
        *pCount = 1;
        return VK_SUCCESS;
    }
    VkExtensionProperties ep{};
    std::strncpy(ep.extensionName, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
                 VK_MAX_EXTENSION_NAME_SIZE - 1);
    ep.specVersion = 2;
    pProps[0] = ep;
    *pCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL P2CreateDevice(VkPhysicalDevice phys,
                                              const VkDeviceCreateInfo* pCreateInfo,
                                              const VkAllocationCallbacks*,
                                              VkDevice* pDevice) {
    g_p2.last_dev_enabled_ssc = false;
    g_p2.last_dev_enabled_full = false;
    g_p2.last_dev_modified_pnext = false;

    const auto* cur = static_cast<const VkBaseInStructure*>(pCreateInfo->pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            const auto* v13 = reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(cur);
            g_p2.last_dev_enabled_ssc |= (v13->subgroupSizeControl == VK_TRUE);
            g_p2.last_dev_enabled_full |= (v13->computeFullSubgroups == VK_TRUE);
            g_p2.last_dev_modified_pnext = true;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES) {
            const auto* ssc =
                reinterpret_cast<const VkPhysicalDeviceSubgroupSizeControlFeatures*>(cur);
            g_p2.last_dev_enabled_ssc |= (ssc->subgroupSizeControl == VK_TRUE);
            g_p2.last_dev_enabled_full |= (ssc->computeFullSubgroups == VK_TRUE);
            g_p2.last_dev_modified_pnext = true;
        }
        cur = cur->pNext;
    }

    *pDevice = reinterpret_cast<VkDevice>(phys == g_p2.Phys2() ? &g_p2.dev_obj2 : &g_p2.dev_obj);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P2DestroyDevice(VkDevice, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL P2CreateShaderModule(VkDevice,
                                                    const VkShaderModuleCreateInfo*,
                                                    const VkAllocationCallbacks*,
                                                    VkShaderModule* pMod) {
    const uint32_t id = ++g_p2.create_shader_calls;
    *pMod = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(0x60000u + id));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P2DestroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL P2CreateComputePipelines(VkDevice,
                                                        VkPipelineCache,
                                                        uint32_t count,
                                                        const VkComputePipelineCreateInfo* pInfos,
                                                        const VkAllocationCallbacks*,
                                                        VkPipeline* pPipelines) {
    g_p2.last_batch.clear();
    VkResult overall = VK_SUCCESS;
    bool stopped_early = false;

    for (uint32_t i = 0; i < count; ++i) {
        if (stopped_early) {
            pPipelines[i] = VK_NULL_HANDLE;
            continue;
        }
        P2CapturedStage cap;
        cap.entry_point = pInfos[i].stage.pName ? pInfos[i].stage.pName : "";
        cap.pipeline_flags = pInfos[i].flags;
        cap.stage_flags = pInfos[i].stage.flags;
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
        g_p2.last_batch.push_back(std::move(cap));

        if (i == g_p2.fail_slot_index) {
            pPipelines[i] = VK_NULL_HANDLE;
            overall = g_p2.fail_slot_result;
            if ((pInfos[i].flags & VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT) != 0) {
                stopped_early = true;
            }
            continue;
        }

        g_p2.pipelines_created++;
        pPipelines[i] =
            reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0xA0000u + g_p2.pipelines_created));
    }
    return overall;
}

VKAPI_ATTR void VKAPI_CALL P2DestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL P2GetPhysImageFormatProps2(
    VkPhysicalDevice, const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2* props) {
    EXPECT_TRUE((info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0);
    props->imageFormatProperties = {{1024, 1024, 1}, 10, 8, VK_SAMPLE_COUNT_1_BIT, 0};
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL P2GetPhysFormatProps(VkPhysicalDevice,
                                                VkFormat format,
                                                VkFormatProperties* pProps) {
    *pProps = VkFormatProperties{};
    switch (format) {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            pProps->optimalTilingFeatures =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            break;
        case VK_FORMAT_BC7_UNORM_BLOCK:
        case VK_FORMAT_BC7_SRGB_BLOCK:
        case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
            pProps->optimalTilingFeatures =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            break;
        case VK_FORMAT_D32_SFLOAT:
            pProps->optimalTilingFeatures =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
            break;
        default:
            pProps->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            break;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL P2CreateImage(VkDevice,
                                           const VkImageCreateInfo* pCreateInfo,
                                           const VkAllocationCallbacks*,
                                           VkImage* pImage) {
    g_p2.create_image_calls++;
    g_p2.captured_image_usages.push_back(pCreateInfo ? pCreateInfo->usage : 0u);
    if (g_p2.fail_image_when_color_attachment &&
        pCreateInfo &&
        (pCreateInfo->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0) {
        *pImage = VK_NULL_HANDLE;
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    *pImage = reinterpret_cast<VkImage>(static_cast<uintptr_t>(0xB0000u + g_p2.create_image_calls));
    return VK_SUCCESS;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL P2DeviceProcAddr(VkDevice, const char* pName) {
    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2DestroyDevice);
    if (std::strcmp(pName, "vkCreateImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateImage);
    if (std::strcmp(pName, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateShaderModule);
    if (std::strcmp(pName, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2DestroyShaderModule);
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateComputePipelines);
    if (std::strcmp(pName, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2DestroyPipeline);
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL P2InstanceProcAddr(VkInstance, const char* pName) {
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateInstance);
    if (std::strcmp(pName, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2DestroyInstance);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysProps);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysProps2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysProps2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysFeats2);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysFeats2);
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2EnumDevExts);
    if (std::strcmp(pName, "vkGetPhysicalDeviceFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysFormatProps);
    if (std::strcmp(pName, "vkGetPhysicalDeviceImageFormatProperties2") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2GetPhysImageFormatProps2);
    if (std::strcmp(pName, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateDevice);
    if (std::strcmp(pName, "vkCreateImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&P2CreateImage);
    return nullptr;
}

VkInstance CreateP2Instance(uint32_t app_api_version = VK_API_VERSION_1_3,
                            const char* engine = nullptr) {
    auto create_inst = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    EXPECT_TRUE(create_inst != nullptr);

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = app_api_version;
    app.pEngineName = engine;

    VkLayerInstanceLink tail{};
    VkLayerInstanceLink head{&tail, &P2InstanceProcAddr, nullptr};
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

VkDevice CreateP2DeviceForPhys(VkInstance inst, VkPhysicalDevice phys) {
    auto create_dev =
        reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(inst, "vkCreateDevice"));
    EXPECT_TRUE(create_dev != nullptr);

    VkLayerDeviceLink dtail{};
    VkLayerDeviceLink dhead{&dtail, &P2InstanceProcAddr, &P2DeviceProcAddr};
    VkLayerDeviceCreateInfo dlci{};
    dlci.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    dlci.function = VK_LAYER_LINK_INFO;
    dlci.u.pLayerInfo = &dhead;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &dlci;

    VkDevice dev = VK_NULL_HANDLE;
    EXPECT_EQ(create_dev(phys, &dci, nullptr, &dev), VK_SUCCESS);
    return dev;
}

VkDevice CreateP2Device(VkInstance inst) {
    return CreateP2DeviceForPhys(inst, g_p2.Phys());
}

VkShaderModule UploadP2Spv(VkDevice dev, const std::vector<uint32_t>& words) {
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

ProcessSnapshot MakeBuiltinRemixMatchingSnapshot() {
    ProcessSnapshot snap;
    snap.process_name = "javaw.exe";
    snap.process_path = "C:\\Program Files\\Java\\bin\\javaw.exe";
    ModuleInfo d3d9;
    d3d9.name = "d3d9.dll";
    d3d9.path = "C:\\mc\\d3d9.dll";
    d3d9.version_info = "DXVK_Remix remix-main+a00da12a";
    snap.loaded_modules.push_back(std::move(d3d9));
    return snap;
}

}  // namespace

// -----------------------------------------------------------------------------
// 1. Strict TOML Parser & Schema Validation + Example Profile Validation
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_StrictTomlSyntaxAndSchemaRejectsMalformedInputs) {
    // Unterminated string
    EXPECT_FALSE(ParseTomlStrict("[meta]\nid = \"unterminated\n").ok);
    // Duplicate key
    EXPECT_FALSE(ParseTomlStrict("[meta]\nid = \"a\"\nid = \"b\"\n").ok);
    // Duplicate table
    EXPECT_FALSE(ParseTomlStrict("[meta]\nid = \"a\"\n[meta]\nname = \"b\"\n").ok);
    // Unclosed array
    EXPECT_FALSE(ParseTomlStrict("[meta]\nmatch_process = [\"a.exe\"\n").ok);
    // Trailing garbage
    EXPECT_FALSE(ParseTomlStrict("[meta]\nid = \"a\" garbage\n").ok);
    // Bad table header
    EXPECT_FALSE(ParseTomlStrict("[meta\nid = \"a\"\n").ok);
    // Invalid boolean casing
    EXPECT_FALSE(ParseTomlStrict("[vulkan.wave32]\nenabled = True\n").ok);

    // Invalid SHA-256 (too short / non-hex)
    const std::string bad_sha_short = R"(
[meta]
id = "bad-sha"
backend = "native_vulkan"
match_process = ["app.exe"]
[[vulkan.wave32.shader_overrides]]
sha256 = "abcd1234"
wave_size = 32
)";
    EXPECT_FALSE(ParseProfileTomlString(bad_sha_short).ok);

    const std::string bad_sha_nonhex = R"(
[meta]
id = "bad-sha-z"
backend = "native_vulkan"
match_process = ["app.exe"]
[[vulkan.wave32.shader_overrides]]
sha256 = "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"
wave_size = 32
)";
    EXPECT_FALSE(ParseProfileTomlString(bad_sha_nonhex).ok);

    // Invalid wave_size (must be 32 or 64)
    const std::string bad_wavesize = R"(
[meta]
id = "bad-ws"
backend = "native_vulkan"
match_process = ["app.exe"]
[[vulkan.wave32.shader_overrides]]
sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
wave_size = 16
)";
    EXPECT_FALSE(ParseProfileTomlString(bad_wavesize).ok);

    // Unknown field rejected strictly
    const std::string unknown_key = R"(
[meta]
id = "unk"
backend = "native_vulkan"
match_process = ["app.exe"]
unexpected_field = 123
)";
    EXPECT_FALSE(ParseProfileTomlString(unknown_key).ok);

    // Invalid local_size (0 dimension)
    const std::string bad_localsize = R"(
[meta]
id = "bad-ls"
backend = "native_vulkan"
match_process = ["app.exe"]
[[vulkan.wave32.shader_overrides]]
sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
local_size = [0, 32, 1]
wave_size = 32
)";
    EXPECT_FALSE(ParseProfileTomlString(bad_localsize).ok);

    // Real repository example profile parses cleanly and is flagged as example filename
    const std::string profiles_dir = std::string(RDNA4_SOURCE_DIR) + "/profiles";
    const std::string example_path = profiles_dir + "/rtx-remix-minecraft.example.toml";
    EXPECT_TRUE(IsExampleProfileFilename(example_path));
    const ProfileLoadResult ex = LoadProfileFromFile(example_path);
    EXPECT_TRUE(ex.ok);
    EXPECT_FALSE(ex.profile.enabled);
    EXPECT_FALSE(ex.profile.report_subgroup_size_32);

    // Auto-discovery MUST skip *.example.toml while cleanly loading verified non-example *.toml profiles
    const auto discovered_repo =
        DiscoverProfilesInDirectory(profiles_dir);
    bool saw_universal = false;
    for (const auto& lp : discovered_repo) {
        EXPECT_FALSE(IsExampleProfileFilename(lp.source_path));
        EXPECT_NE(lp.profile_id, std::string("mc-rtx-remix-a00da12a-example"));
        if (lp.profile_id == "rtx-remix-universal-wave32-sparse") {
            saw_universal = true;
        }
    }
    EXPECT_TRUE(saw_universal);
}

RDNA4_TEST(Phase2_GlobalReportSubgroupSize32PrerequisitesEnforced) {
    // Missing match_module / driver_min_version / contract_prerequisites -> REJECTED!
    const std::string missing_prereqs = R"(
[meta]
id = "unsafe-spoof"
backend = "dxvk_remix_translation"
match_process = ["javaw.exe"]
[vulkan.wave32]
enabled = true
report_subgroup_size_32 = true
)";
    EXPECT_FALSE(ParseProfileTomlString(missing_prereqs).ok);

    // Has module+fingerprint+driver but missing contract_prerequisites -> REJECTED!
    const std::string missing_ack = R"(
[meta]
id = "unsafe-spoof-2"
backend = "dxvk_remix_translation"
match_process = ["javaw.exe"]
match_module = "d3d9.dll"
match_module_fingerprint = ["DXVK_Remix"]
driver_min_version = "26.10.0"
require_no_anticheat = true
[vulkan.wave32]
enabled = true
report_subgroup_size_32 = true
)";
    EXPECT_FALSE(ParseProfileTomlString(missing_ack).ok);

    // All prerequisites explicitly bound -> ACCEPTED!
    const std::string valid_spoof = R"(
[meta]
id = "verified-spoof"
backend = "dxvk_remix_translation"
match_process = ["javaw.exe"]
match_module = "d3d9.dll"
match_module_fingerprint = ["DXVK_Remix"]
driver_min_version = "26.10.0"
driver_max_version = "27.99.99"
require_no_anticheat = true
[vulkan.wave32]
enabled = true
report_subgroup_size_32 = true
contract_prerequisites = ["verified_single_build", "verified_driver_range"]
)";
    const ProfileLoadResult ok = ParseProfileTomlString(valid_spoof);
    EXPECT_TRUE(ok.ok);
    EXPECT_TRUE(ok.profile.report_subgroup_size_32);
    EXPECT_FALSE(ParseProfileTomlString(valid_spoof + "required_subgroup_size = 64\n").ok);
}

// -----------------------------------------------------------------------------
// 2. Hard Negative 1: Malformed/Bad Explicit TOML + Builtin-Matching Process
//    -> MUST Full Passthrough (ZERO fallback to builtin Remix rule!)
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_HardNegative1_BadExplicitTomlNeverFallsBackToBuiltinRemix) {
    const std::string bad_toml_path = "/tmp/rdna4_p2_hard_neg1_bad.toml";
    WriteTextFile(bad_toml_path, "[meta]\nid = \"broken\n# unterminated string!\n");

    const std::vector<std::string> bad_paths = {
        bad_toml_path,
        "/tmp/rdna4_p2_nonexistent_profile_xyz.toml",
    };

    for (const auto& path : bad_paths) {
        ResetLayerStateForTests();
        g_p2.Init();
        // Process + d3d9.dll fingerprint EXACTLY matches builtin mc-rtx-remix-a00da12a!
        SetProcessSnapshotOverrideForTests(MakeBuiltinRemixMatchingSnapshot());
        SetEnvOverrideForTests("RDNA4_RT_PROFILE", path);

        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kExplicitProfileError);
        EXPECT_EQ(GetHitCounters().profile_explicit_load_errors.load(), 1u);

        // Subgroup size MUST stay true hardware 64 (ZERO fallback to builtin Remix spoof!).
        auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
        VkPhysicalDeviceVulkan11Properties v11{};
        v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        sg.pNext = &v11;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        get_props2(g_p2.Phys(), &p2);
        EXPECT_EQ(sg.subgroupSize, 64u);
        EXPECT_EQ(v11.subgroupSize, 64u);
        EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p2.Phys()));

        // Device creation MUST be unmodified passthrough.
        VkDevice dev = CreateP2Device(inst);
        EXPECT_FALSE(g_p2.last_dev_modified_pnext);
        EXPECT_FALSE(QueryDevicePromisedWave32ForTests(dev));

        // Even a shader named "compact_active_pixels" MUST passthrough with 0 overrides!
        const auto spv = BuildSpecLocalSizeSpv("compact_active_pixels", 32, 32, 1, true);
        VkShaderModule mod = UploadP2Spv(dev, spv);
        auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
            vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod;
        cp.stage.pName = "compact_active_pixels";
        VkPipeline pipe = VK_NULL_HANDLE;
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);
        EXPECT_FALSE(g_p2.last_batch[0].has_req_subgroup_size);
        EXPECT_EQ(GetHitCounters().pipeline_wave32_rewritten_hits.load(), 0u);
        EXPECT_EQ(GetHitCounters().subgroup_size_spoof_hits.load(), 0u);
    }

    std::remove(bad_toml_path.c_str());
}

// -----------------------------------------------------------------------------
// 3. Hard Negative 2: Valid Profile + RDNA4_RT_AUDIT=1 Simultaneously
//    -> MUST Read-Only Passthrough (0 overrides, JSONL emitted!)
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_HardNegative2_ValidProfilePlusAuditForcesReadOnlyPassthroughAndJsonl) {
    ResetLayerStateForTests();
    g_p2.Init();

    const auto spv = BuildSpecLocalSizeSpv("compact_active_pixels", 64, 1, 1, true);
    const std::string spv_sha = ComputeSha256Hex(spv.data(), spv.size() * sizeof(uint32_t));

    const std::string valid_toml_path = "/tmp/rdna4_p2_hard_neg2_valid.toml";
    const std::string audit_jsonl_path = "/tmp/rdna4_p2_hard_neg2_audit.jsonl";
    std::remove(audit_jsonl_path.c_str());

    WriteTextFile(valid_toml_path,
                  "[meta]\n"
                  "id = \"valid-audit-test\"\n"
                  "backend = \"dxvk_remix_translation\"\n"
                  "match_process = [\"javaw.exe\"]\n"
                  "match_module = \"d3d9.dll\"\n"
                  "match_module_fingerprint = [\"DXVK_Remix\"]\n"
                  "driver_min_version = \"26.10.0\"\n"
                  "require_no_anticheat = true\n"
                  "[vulkan.wave32]\n"
                  "enabled = true\n"
                  "report_subgroup_size_32 = true\n"
                  "contract_prerequisites = [\"test_prereq\"]\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "name = \"target_shader\"\n"
                  "sha256 = \"" + spv_sha + "\"\n"
                  "entry_point = \"compact_active_pixels\"\n"
                  "wave_size = 32\n");

    SetProcessSnapshotOverrideForTests(MakeBuiltinRemixMatchingSnapshot());
    SetEnvOverrideForTests("RDNA4_RT_PROFILE", valid_toml_path);
    SetEnvOverrideForTests("RDNA4_RT_AUDIT", "1");
    SetAuditFilePathForTests(audit_jsonl_path);

    VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kAuditReadOnlyPassthrough);

    // Subgroup size MUST remain 64 (AUDIT > PROFILE!).
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p2.Phys(), &p2);
    EXPECT_EQ(sg.subgroupSize, 64u);
    EXPECT_EQ(GetHitCounters().subgroup_size_spoof_hits.load(), 0u);

    VkDevice dev = CreateP2Device(inst);
    EXPECT_FALSE(g_p2.last_dev_modified_pnext);

    VkShaderModule mod = UploadP2Spv(dev, spv);
    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));

    // Batch with normal shader + VkPipelineBinaryInfoKHR shader to verify all audit fields.
    VkPipelineBinaryInfoKHR pbin{};
    pbin.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR;
    VkComputePipelineCreateInfo batch[2] = {};
    batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[0].stage.module = mod;
    batch[0].stage.pName = "compact_active_pixels";

    batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[1].pNext = &pbin;
    batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[1].stage.module = VK_NULL_HANDLE;
    batch[1].stage.pName = "binary_kernel";

    VkPipeline pipes[2] = {};
    EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 2, batch, nullptr, pipes), VK_SUCCESS);

    // Strictly 0 overrides!
    EXPECT_FALSE(g_p2.last_batch[0].has_req_subgroup_size);
    EXPECT_FALSE(g_p2.last_batch[1].has_req_subgroup_size);
    EXPECT_EQ(GetHitCounters().pipeline_wave32_rewritten_hits.load(), 0u);
    EXPECT_EQ(GetHitCounters().audit_records_emitted.load(), 2u);

    // Verify complete JSONL correlation fields on BOTH lines (fixes layer_entry.cpp:836!).
    const auto lines = SplitLines(ReadTextFile(audit_jsonl_path));
    EXPECT_EQ(lines.size(), size_t{2});
    EXPECT_TRUE(lines[0].find("\"process_name\":\"javaw.exe\"") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"sha256\":\"" + spv_sha + "\"") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"spirv_bytes\":" + std::to_string(spv.size() * sizeof(uint32_t))) !=
                std::string::npos);
    EXPECT_TRUE(lines[0].find("\"entry_point\":\"compact_active_pixels\"") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"spec_hash\":\"") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"local_size\":[64,1,1]") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"pipeline\":\"0x") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"pipeline_seq\":1") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"has_ballot\":true") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"has_subgroup_size_control\":false") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"has_pipeline_binary\":false") != std::string::npos);
    EXPECT_TRUE(lines[0].find("\"mode\":\"audit\"") != std::string::npos);

    EXPECT_TRUE(lines[1].find("\"pipeline_seq\":2") != std::string::npos);
    EXPECT_TRUE(lines[1].find("\"has_pipeline_binary\":true") != std::string::npos);

    std::remove(valid_toml_path.c_str());
    std::remove(audit_jsonl_path.c_str());
}

// -----------------------------------------------------------------------------
// 4. Audit Mode With NO Active Profile (layer_entry.cpp:836 Regression Test)
//    + RDNA4_RT_DISABLE=1 > RDNA4_RT_AUDIT=1 Precedence Test
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_AuditWithoutProfileRetainsSpirvAndDisableBeatsAudit) {
    // Part A: RDNA4_RT_AUDIT=1 with NO profile at all -> SPIR-V MUST still be copied & scanned!
    {
        ResetLayerStateForTests();
        g_p2.Init();
        const std::string audit_path = "/tmp/rdna4_p2_audit_noprofile.jsonl";
        std::remove(audit_path.c_str());

        ProcessSnapshot snap;
        snap.process_name = "random_vulkan_game.exe";
        SetProcessSnapshotOverrideForTests(snap);
        SetEnvOverrideForTests("RDNA4_RT_AUDIT", "1");
        SetAuditFilePathForTests(audit_path);

        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
        VkDevice dev = CreateP2Device(inst);

        const auto spv = BuildSpecLocalSizeSpv("trace_rays_cs", 32, 2, 1, true);
        const std::string sha = ComputeSha256Hex(spv.data(), spv.size() * sizeof(uint32_t));
        VkShaderModule mod = UploadP2Spv(dev, spv);

        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo caller_req{};
        caller_req.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
        caller_req.requiredSubgroupSize = 32;

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.pNext = &caller_req;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod;
        cp.stage.pName = "trace_rays_cs";

        auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
            vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
        VkPipeline pipe = VK_NULL_HANDLE;
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);

        const auto lines = SplitLines(ReadTextFile(audit_path));
        EXPECT_EQ(lines.size(), size_t{1});
        EXPECT_TRUE(lines[0].find("\"sha256\":\"" + sha + "\"") != std::string::npos);
        EXPECT_TRUE(lines[0].find("\"local_size\":[32,2,1]") != std::string::npos);
        EXPECT_TRUE(lines[0].find("\"has_ballot\":true") != std::string::npos);
        EXPECT_TRUE(lines[0].find("\"has_subgroup_size_control\":true") != std::string::npos);
        std::remove(audit_path.c_str());
    }

    // Part B: RDNA4_RT_DISABLE=1 > RDNA4_RT_AUDIT=1 > RDNA4_RT_PROFILE
    {
        ResetLayerStateForTests();
        g_p2.Init();
        const std::string audit_path = "/tmp/rdna4_p2_disable_beats_audit.jsonl";
        std::remove(audit_path.c_str());

        SetProcessSnapshotOverrideForTests(MakeBuiltinRemixMatchingSnapshot());
        SetEnvOverrideForTests("RDNA4_RT_DISABLE", "1");
        SetEnvOverrideForTests("RDNA4_RT_AUDIT", "1");
        SetAuditFilePathForTests(audit_path);

        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kDisabledPassthrough);
        VkDevice dev = CreateP2Device(inst);

        const auto spv = BuildSpecLocalSizeSpv("compact_active_pixels", 64, 1, 1, true);
        VkShaderModule mod = UploadP2Spv(dev, spv);
        auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
            vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = mod;
        cp.stage.pName = "compact_active_pixels";
        VkPipeline pipe = VK_NULL_HANDLE;
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe), VK_SUCCESS);

        EXPECT_FALSE(g_p2.last_batch[0].has_req_subgroup_size);
        EXPECT_EQ(GetHitCounters().audit_records_emitted.load(), 0u);
        EXPECT_TRUE(ReadTextFile(audit_path).empty());
        std::remove(audit_path.c_str());
    }
}

// -----------------------------------------------------------------------------
// 5. Hard Negative 3: Same Module Dual Entry Points AND Same Module Dual
//    Specialization Constant Sizes -> Exact Discrimination, Zero Cross-Slot Leak
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_HardNegative3_DualEntryAndDualSpecExactDiscriminationZeroLeak) {
    ResetLayerStateForTests();
    g_p2.Init();

    const auto dual_ep_spv = BuildDualEntrySpv("entry_target_w32", "entry_sibling_untouched");
    const std::string dual_ep_sha =
        ComputeSha256Hex(dual_ep_spv.data(), dual_ep_spv.size() * sizeof(uint32_t));

    const auto spec_spv = BuildSpecLocalSizeSpv("spec_kernel", 64, 1, 1, true, /*spec_id_x=*/0);
    const std::string spec_sha =
        ComputeSha256Hex(spec_spv.data(), spec_spv.size() * sizeof(uint32_t));

    uint32_t val_64 = 64;
    VkSpecializationMapEntry me_64{0, 0, sizeof(uint32_t)};
    VkSpecializationInfo si_64{1, &me_64, sizeof(uint32_t), &val_64};

    uint32_t val_128 = 128;
    VkSpecializationMapEntry me_128{0, 0, sizeof(uint32_t)};
    VkSpecializationInfo si_128{1, &me_128, sizeof(uint32_t), &val_128};

    const std::string spec_hash_64 = ComputeSpecializationHashHex(&si_64);
    const std::string spec_hash_128 = ComputeSpecializationHashHex(&si_128);
    EXPECT_NE(spec_hash_64, spec_hash_128);

    const std::string toml_path = "/tmp/rdna4_p2_hard_neg3.toml";
    WriteTextFile(toml_path,
                  "[meta]\n"
                  "id = \"dual-entry-dual-spec-test\"\n"
                  "backend = \"native_vulkan\"\n"
                  "match_process = [\"p2_test_app.exe\"]\n"
                  "[vulkan.wave32]\n"
                  "enabled = true\n"
                  "report_subgroup_size_32 = false\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "name = \"dual_ep_only_first\"\n"
                  "sha256 = \"" + dual_ep_sha + "\"\n"
                  "entry_point = \"entry_target_w32\"\n"
                  "wave_size = 32\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "name = \"spec_only_64\"\n"
                  "sha256 = \"" + spec_sha + "\"\n"
                  "entry_point = \"spec_kernel\"\n"
                  "spec_hash = \"" + spec_hash_64 + "\"\n"
                  "local_size = [64, 1, 1]\n"
                  "wave_size = 32\n");

    ProcessSnapshot snap;
    snap.process_name = "p2_test_app.exe";
    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("RDNA4_RT_PROFILE", toml_path);

    VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);

    // External TOML default report_subgroup_size_32=false -> subgroupSize stays 64!
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceSubgroupProperties sg{};
    sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg;
    get_props2(g_p2.Phys(), &p2);
    EXPECT_EQ(sg.subgroupSize, 64u);

    VkDevice dev = CreateP2Device(inst);
    EXPECT_TRUE(g_p2.last_dev_enabled_ssc && g_p2.last_dev_enabled_full);

    VkShaderModule mod_dual = UploadP2Spv(dev, dual_ep_spv);
    VkShaderModule mod_spec = UploadP2Spv(dev, spec_spv);

    // Submit all 4 slots in ONE mixed batch!
    VkComputePipelineCreateInfo batch[4] = {};
    // Slot 0: dual_ep entry_target_w32 -> MUST override to Wave32
    batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[0].stage.module = mod_dual;
    batch[0].stage.pName = "entry_target_w32";

    // Slot 1: SAME module, entry_sibling_untouched -> MUST NOT override!
    batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[1].stage.module = mod_dual;
    batch[1].stage.pName = "entry_sibling_untouched";

    // Slot 2: spec_spv with spec_x=64 -> MUST override to Wave32
    batch[2].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[2].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[2].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[2].stage.module = mod_spec;
    batch[2].stage.pName = "spec_kernel";
    batch[2].stage.pSpecializationInfo = &si_64;

    // Slot 3: SAME spec_spv + SAME entry_point with spec_x=128 -> MUST NOT override!
    batch[3].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    batch[3].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    batch[3].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    batch[3].stage.module = mod_spec;
    batch[3].stage.pName = "spec_kernel";
    batch[3].stage.pSpecializationInfo = &si_128;

    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    VkPipeline pipes[4] = {};
    EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 4, batch, nullptr, pipes), VK_SUCCESS);

    EXPECT_TRUE(g_p2.last_batch[0].has_req_subgroup_size);
    EXPECT_EQ(g_p2.last_batch[0].req_subgroup_size, 32u);

    EXPECT_FALSE(g_p2.last_batch[1].has_req_subgroup_size);

    EXPECT_TRUE(g_p2.last_batch[2].has_req_subgroup_size);
    EXPECT_EQ(g_p2.last_batch[2].req_subgroup_size, 32u);

    EXPECT_FALSE(g_p2.last_batch[3].has_req_subgroup_size);

    EXPECT_EQ(GetHitCounters().pipeline_wave32_rewritten_hits.load(), 2u);
    EXPECT_EQ(GetHitCounters().pipeline_non_target_passthrough_hits.load(), 2u);

    std::remove(toml_path.c_str());
}

// -----------------------------------------------------------------------------
// 6. Mixed-Batch Partial Success + VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT
// -----------------------------------------------------------------------------

RDNA4_TEST(Phase2_MixedBatchPartialSuccessAndEarlyReturnOnFailureBit) {
    ResetLayerStateForTests();
    g_p2.Init();

    const auto target_spv = BuildSpecLocalSizeSpv("main", 64, 1, 1, true);
    const std::string target_sha =
        ComputeSha256Hex(target_spv.data(), target_spv.size() * sizeof(uint32_t));
    const auto other_spv = BuildSpecLocalSizeSpv("main", 64, 1, 1, false);

    const std::string toml_path = "/tmp/rdna4_p2_mixed_batch.toml";
    WriteTextFile(toml_path,
                  "[meta]\n"
                  "id = \"mixed-batch-test\"\n"
                  "backend = \"native_vulkan\"\n"
                  "match_process = [\"batch_app.exe\"]\n"
                  "[vulkan.wave32]\n"
                  "enabled = true\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "name = \"target\"\n"
                  "sha256 = \"" + target_sha + "\"\n"
                  "wave_size = 32\n");

    ProcessSnapshot snap;
    snap.process_name = "batch_app.exe";
    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("RDNA4_RT_PROFILE", toml_path);

    VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
    VkDevice dev = CreateP2Device(inst);
    VkShaderModule mod_target = UploadP2Spv(dev, target_spv);
    VkShaderModule mod_other = UploadP2Spv(dev, other_spv);

    auto create_cp = reinterpret_cast<PFN_vkCreateComputePipelines>(
        vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));

    // Case A: Downstream partial success (slot 1 fails WITHOUT EARLY_RETURN -> slots 0 and 2 succeed!).
    {
        g_p2.fail_slot_index = 1;
        g_p2.fail_slot_result = VK_PIPELINE_COMPILE_REQUIRED;

        VkComputePipelineCreateInfo batch[3] = {};
        for (int i = 0; i < 3; ++i) {
            batch[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            batch[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            batch[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            batch[i].stage.pName = "main";
        }
        batch[0].stage.module = mod_target;  // Matched Wave32
        batch[1].stage.module = mod_other;   // Unrelated, fails downstream
        batch[1].flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        batch[2].stage.module = mod_other;   // Unrelated, succeeds downstream

        VkPipeline pipes[3] = {};
        const VkResult r = create_cp(dev, VK_NULL_HANDLE, 3, batch, nullptr, pipes);
        EXPECT_EQ(r, VK_PIPELINE_COMPILE_REQUIRED);
        EXPECT_NE(pipes[0], VK_NULL_HANDLE);
        EXPECT_EQ(pipes[1], VK_NULL_HANDLE);
        EXPECT_NE(pipes[2], VK_NULL_HANDLE);
        EXPECT_TRUE(g_p2.last_batch[0].has_req_subgroup_size);
        EXPECT_EQ(g_p2.last_batch[0].req_subgroup_size, 32u);
        EXPECT_FALSE(g_p2.last_batch[1].has_req_subgroup_size);
        EXPECT_FALSE(g_p2.last_batch[2].has_req_subgroup_size);
        EXPECT_EQ(QueryTrackedPipelineCountForTests(), size_t{2});
    }

    // Case B: VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT on slot 1 -> slot 0 succeeds,
    // slots 1 and 2 MUST both be VK_NULL_HANDLE and downstream stops at slot 1!
    {
        g_p2.fail_slot_index = 1;
        g_p2.fail_slot_result = VK_PIPELINE_COMPILE_REQUIRED;

        VkComputePipelineCreateInfo batch[3] = {};
        for (int i = 0; i < 3; ++i) {
            batch[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            batch[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            batch[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            batch[i].stage.pName = "main";
        }
        batch[0].stage.module = mod_target;
        batch[1].stage.module = mod_other;
        batch[1].flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
                         VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
        batch[2].stage.module = mod_target;

        VkPipeline pipes[3] = {
            reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x1)),
            reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x2)),
            reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x3)),
        };
        const VkResult r = create_cp(dev, VK_NULL_HANDLE, 3, batch, nullptr, pipes);
        EXPECT_EQ(r, VK_PIPELINE_COMPILE_REQUIRED);
        EXPECT_NE(pipes[0], VK_NULL_HANDLE);
        EXPECT_EQ(pipes[1], VK_NULL_HANDLE);
        EXPECT_EQ(pipes[2], VK_NULL_HANDLE);
        EXPECT_EQ(g_p2.last_batch.size(), size_t{2});  // Downstream stopped early at slot 1!
        EXPECT_EQ(QueryTrackedPipelineCountForTests(), size_t{3});  // +1 new valid pipeline
    }

    // An ordinary Vulkan error can also leave a partially created batch.
    {
        g_p2.fail_slot_index = 1;
        g_p2.fail_slot_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkComputePipelineCreateInfo batch[2] = {};
        for (auto& ci : batch) {
            ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = mod_target;
            ci.stage.pName = "main";
        }
        VkPipeline pipes[2]{};
        EXPECT_EQ(create_cp(dev, VK_NULL_HANDLE, 2, batch, nullptr, pipes),
                  VK_ERROR_OUT_OF_DEVICE_MEMORY);
        EXPECT_NE(pipes[0], VK_NULL_HANDLE);
        EXPECT_EQ(pipes[1], VK_NULL_HANDLE);
        EXPECT_EQ(QueryTrackedPipelineCountForTests(), size_t{4});
    }

    std::remove(toml_path.c_str());
}

RDNA4_TEST(Phase2_AutoDiscoverySkipsExampleTomlAndLoadsRealFixtureShaders) {
    // 1. Verify auto-discovery directory skips *.example.toml and loads valid *.toml.
    const std::string tmp_dir = "/tmp/rdna4_p2_autodiscover_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    WriteTextFile(tmp_dir + "/01_example.example.toml",
                  "[meta]\n"
                  "id = \"must-never-autoload\"\n"
                  "backend = \"native_vulkan\"\n"
                  "match_process = [\"autodiscover_app.exe\"]\n"
                  "[vulkan.wave32]\n"
                  "enabled = true\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "sha256 = \"" + std::string(rdna4_p2_shaders::kCollisionNeg32x32BallotSpvSha256) + "\"\n"
                  "wave_size = 32\n");

    WriteTextFile(tmp_dir + "/02_real.toml",
                  "[meta]\n"
                  "id = \"real-colocated-profile\"\n"
                  "backend = \"native_vulkan\"\n"
                  "match_process = [\"autodiscover_app.exe\"]\n"
                  "[vulkan.wave32]\n"
                  "enabled = true\n"
                  "[[vulkan.wave32.shader_overrides]]\n"
                  "sha256 = \"" + std::string(rdna4_p2_shaders::kPosTarget32x32BallotSpvSha256) + "\"\n"
                  "wave_size = 32\n");

    std::vector<std::string> warnings;
    const auto discovered = DiscoverProfilesInDirectory(tmp_dir, &warnings);
    EXPECT_EQ(discovered.size(), size_t{1});
    EXPECT_EQ(discovered[0].profile_id, std::string("real-colocated-profile"));

    // Verify layer auto-discovery picks up 02_real.toml via RDNA4_RT_PROFILE_DIR and ignores example.
    ResetLayerStateForTests();
    g_p2.Init();
    ProcessSnapshot snap;
    snap.process_name = "autodiscover_app.exe";
    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("RDNA4_RT_PROFILE_DIR", tmp_dir);

    VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
    VkDevice dev = CreateP2Device(inst);
    EXPECT_NE(dev, VK_NULL_HANDLE);
    EXPECT_TRUE(g_p2.last_dev_enabled_ssc);
    std::filesystem::remove_all(tmp_dir);

    // 2. Verify spirv_scanner accurately resolves ALL 4 real glslang/spirv-as Vulkan 1.3 fixture shaders!
    {
        const auto s_pos = ScanSpirvEntryPoint(
            rdna4_p2_shaders::kPosTarget32x32BallotSpv,
            sizeof(rdna4_p2_shaders::kPosTarget32x32BallotSpv) / sizeof(uint32_t),
            kSpvExecutionModelGLCompute, "main", nullptr);
        EXPECT_TRUE(s_pos.valid_spirv && s_pos.entry_found && s_pos.has_resolved_local_size);
        EXPECT_TRUE(s_pos.has_group_non_uniform_ballot);
        EXPECT_EQ(s_pos.resolved_local_size_x, 32u);
        EXPECT_EQ(s_pos.resolved_local_size_y, 32u);
        EXPECT_EQ(s_pos.resolved_local_size_z, 1u);
        EXPECT_EQ(ComputeSha256Hex(rdna4_p2_shaders::kPosTarget32x32BallotSpv,
                                   sizeof(rdna4_p2_shaders::kPosTarget32x32BallotSpv)),
                  std::string(rdna4_p2_shaders::kPosTarget32x32BallotSpvSha256));
    }
    {
        uint32_t spec_x = 128;
        VkSpecializationMapEntry me{0, 0, sizeof(uint32_t)};
        VkSpecializationInfo si{1, &me, sizeof(uint32_t), &spec_x};
        const auto s_spec = ScanSpirvEntryPoint(
            rdna4_p2_shaders::kSpecLocalSizeBallotSpv,
            sizeof(rdna4_p2_shaders::kSpecLocalSizeBallotSpv) / sizeof(uint32_t),
            kSpvExecutionModelGLCompute, "main", &si);
        EXPECT_TRUE(s_spec.valid_spirv && s_spec.entry_found && s_spec.has_resolved_local_size);
        EXPECT_TRUE(s_spec.has_group_non_uniform_ballot);
        EXPECT_EQ(s_spec.resolved_local_size_x, 128u);
        EXPECT_EQ(s_spec.resolved_local_size_y, 1u);
        EXPECT_EQ(s_spec.resolved_local_size_z, 1u);
    }
    {
        const auto s_d1 = ScanSpirvEntryPoint(
            rdna4_p2_shaders::kDualEntrySpv,
            sizeof(rdna4_p2_shaders::kDualEntrySpv) / sizeof(uint32_t),
            kSpvExecutionModelGLCompute, "entry_wave32", nullptr);
        const auto s_d2 = ScanSpirvEntryPoint(
            rdna4_p2_shaders::kDualEntrySpv,
            sizeof(rdna4_p2_shaders::kDualEntrySpv) / sizeof(uint32_t),
            kSpvExecutionModelGLCompute, "entry_wave64", nullptr);
        EXPECT_TRUE(s_d1.valid_spirv && s_d1.entry_found && s_d1.has_resolved_local_size);
        EXPECT_TRUE(s_d2.valid_spirv && s_d2.entry_found && s_d2.has_resolved_local_size);
        EXPECT_EQ(s_d1.resolved_local_size_x, 64u);
        EXPECT_EQ(s_d2.resolved_local_size_x, 64u);
        EXPECT_TRUE(s_d1.has_group_non_uniform_ballot);
        EXPECT_TRUE(s_d2.has_group_non_uniform_ballot);
    }
}

RDNA4_TEST(Phase2_UniversalRtxRemixWildcardAndStructuralRule) {
    // 1. Wildcard match_process="*" MUST be rejected if match_module or fingerprint is missing.
    {
        const auto bad1 = ParseProfileTomlString(
            "[meta]\n"
            "id = \"bad-wildcard-no-mod\"\n"
            "backend = \"dxvk_remix_translation\"\n"
            "match_process = [\"*\"]\n"
            "[vulkan.wave32]\n"
            "enabled = true\n",
            "bad1.toml");
        EXPECT_FALSE(bad1.ok);

        const auto bad2 = ParseProfileTomlString(
            "[meta]\n"
            "id = \"bad-wildcard-no-fp\"\n"
            "backend = \"dxvk_remix_translation\"\n"
            "match_process = [\"*\"]\n"
            "match_module = \"d3d9.dll\"\n"
            "[vulkan.wave32]\n"
            "enabled = true\n",
            "bad2.toml");
        EXPECT_FALSE(bad2.ok);
    }

    // 2. Wildcard strictly bound to d3d9.dll + dxvk-remix/DXVK_Remix matches any Remix host, rejects non-Remix & AC.
    const auto ok_res =
        LoadProfileFromFile(std::string(RDNA4_SOURCE_DIR) + "/profiles/rtx-remix-universal.toml");
    EXPECT_TRUE(ok_res.ok);
    const std::vector<ProfileMatchRule> rules = {ok_res.profile.match_rule};

    {
        // Real upstream Steam Portal with RTX PE StringFileInfo uses hyphenated "dxvk-remix".
        ProcessSnapshot remix_snap;
        remix_snap.process_name = "NvRemixBridge.exe";
        ModuleInfo mod;
        mod.name = "d3d9.dll";
        mod.version_info = "DXVK dxvk-remix (remix-main+5a7eec84) Direct3D 9 Runtime";
        remix_snap.loaded_modules.push_back(mod);
        const auto gd = EvaluateProcessGuard(remix_snap, rules);
        EXPECT_EQ(gd.status, GuardStatus::kProfileMatched);
        EXPECT_EQ(gd.matched_profile_id, std::string("rtx-remix-universal-wave32-sparse"));
    }
    {
        // Alternate underscore "DXVK_Remix" build tag also matches.
        ProcessSnapshot remix_snap2;
        remix_snap2.process_name = "hl2.exe";
        ModuleInfo mod;
        mod.name = "d3d9.dll";
        mod.version_info = "DXVK_Remix remix-main+a00da12a";
        remix_snap2.loaded_modules.push_back(mod);
        const auto gd = EvaluateProcessGuard(remix_snap2, rules);
        EXPECT_EQ(gd.status, GuardStatus::kProfileMatched);
        EXPECT_EQ(gd.matched_profile_id, std::string("rtx-remix-universal-wave32-sparse"));
    }
    {
        ProcessSnapshot non_remix_snap;
        non_remix_snap.process_name = "SomeD3D9Game.exe";
        ModuleInfo mod;
        mod.name = "d3d9.dll";
        mod.version_info = "Microsoft Direct3D 9";
        non_remix_snap.loaded_modules.push_back(mod);
        const auto gd = EvaluateProcessGuard(non_remix_snap, rules);
        EXPECT_EQ(gd.status, GuardStatus::kAllowedPassthrough);
    }
    {
        // Multi-signal fallback: stripped PE version_info matches via VkApplicationInfo.pEngineName.
        ProcessSnapshot vk_eng_snap;
        vk_eng_snap.process_name = "hl2_mod.exe";
        vk_eng_snap.vk_engine_name = "DXVK_Remix";
        const auto gd = EvaluateProcessGuard(vk_eng_snap, rules);
        EXPECT_EQ(gd.status, GuardStatus::kProfileMatched);
        EXPECT_EQ(gd.matched_profile_id, std::string("rtx-remix-universal-wave32-sparse"));
    }
    {
        // Bridge DLL matches even without PE VersionInfo.
        ProcessSnapshot bridge_snap;
        bridge_snap.process_name = "javaw.exe";
        bridge_snap.loaded_modules = {{"remixbridge.dll", "C:\\mc\\remix-sdk\\remixbridge.dll", ""}};
        const auto gd = EvaluateProcessGuard(bridge_snap, rules);
        EXPECT_EQ(gd.status, GuardStatus::kProfileMatched);
    }

    // 3. Structural rule "rtx_remix_sparse_32x32_ballot" rewrites entry="main" 32x32x1+Ballot with ZERO sha256!
    {
        Wave32Profile prof = ConvertLoadedProfileToWave32Profile(ok_res.profile);
        EXPECT_TRUE(prof.shader_overrides.empty());

        DeviceWave32State dev_state{};
        dev_state.device_promised_wave32 = true;
        dev_state.enabled_subgroup_size_control = true;
        dev_state.enabled_compute_full_subgroups = true;
        dev_state.phys_caps.real_subgroup_size = 64u;
        dev_state.phys_caps.min_subgroup_size = 32u;
        dev_state.phys_caps.max_subgroup_size = 64u;
        dev_state.phys_caps.max_compute_workgroup_subgroups = 64u;
        dev_state.phys_caps.required_subgroup_size_stages = VK_SHADER_STAGE_COMPUTE_BIT;
        dev_state.phys_caps.subgroup_size_control = true;
        dev_state.phys_caps.compute_full_subgroups = true;
        dev_state.phys_caps.wave32_eligible = true;

        ShaderModuleTable tbl;
        const VkDevice fake_dev = reinterpret_cast<VkDevice>(static_cast<uintptr_t>(0xD001));
        const VkShaderModule mod_32x32_ballot = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(0x5001));
        const VkShaderModule mod_128x1_ballot = reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(0x5002));
        auto reg = [&](VkShaderModule m, const uint32_t* words, size_t bytes) {
            ShaderModuleRecord rec;
            rec.code_size_bytes = bytes;
            rec.sha256_hex = ComputeSha256Hex(words, bytes);
            rec.spirv_words.assign(words, words + (bytes / sizeof(uint32_t)));
            tbl.RegisterModuleOnResult(VK_SUCCESS, fake_dev, m, std::move(rec));
        };
        reg(mod_32x32_ballot,
            rdna4_p2_shaders::kPosTarget32x32BallotSpv,
            sizeof(rdna4_p2_shaders::kPosTarget32x32BallotSpv));
        reg(mod_128x1_ballot,
            rdna4_p2_shaders::kSpecLocalSizeBallotSpv,
            sizeof(rdna4_p2_shaders::kSpecLocalSizeBallotSpv));

        uint32_t spec_x = 128;
        VkSpecializationMapEntry me{0, 0, sizeof(uint32_t)};
        VkSpecializationInfo si{1, &me, sizeof(uint32_t), &spec_x};

        VkComputePipelineCreateInfo infos[2] = {};
        for (int i = 0; i < 2; ++i) {
            infos[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            infos[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            infos[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            infos[i].stage.pName = "main";
        }
        infos[0].stage.module = mod_32x32_ballot;
        infos[1].stage.module = mod_128x1_ballot;
        infos[1].stage.pSpecializationInfo = &si;

        const auto plan = PlanComputePipelinesForWave32(fake_dev, dev_state, prof, tbl, 2, infos);
        EXPECT_TRUE(plan.any_modified);
        EXPECT_EQ(plan.decisions[0].action, PipelineSlotAction::kRewrittenWave32);
        EXPECT_EQ(plan.decisions[0].matched_rule_name, std::string("rtx_remix_sparse_32x32_ballot"));
        EXPECT_EQ(plan.decisions[0].applied_required_subgroup_size, 32u);
        // 128x1x1 + Ballot MUST NOT be touched by the 32x32x1 structural rule!
        EXPECT_EQ(plan.decisions[1].action, PipelineSlotAction::kNonTargetPassthrough);

        // And on native_vulkan backend, the Remix structural rule MUST NOT fire!
        Wave32Profile non_remix_prof = prof;
        non_remix_prof.backend = "native_vulkan";
        const auto plan2 = PlanComputePipelinesForWave32(fake_dev, dev_state, non_remix_prof, tbl, 1, infos);
        EXPECT_FALSE(plan2.any_modified);
        EXPECT_EQ(plan2.decisions[0].action, PipelineSlotAction::kNonTargetPassthrough);
        EXPECT_TRUE(plan2.decisions[0].discovery_fingerprint_hit);
    }
}

RDNA4_TEST(Phase2_RedRtRebrandEnvPrecedenceAndLayerProperties) {
    // 1. Layer properties MUST advertise VK_LAYER_REDRT_unlock.
    uint32_t prop_count = 0;
    EXPECT_EQ(vkEnumerateInstanceLayerProperties(&prop_count, nullptr), VK_SUCCESS);
    EXPECT_EQ(prop_count, 1u);
    VkLayerProperties props{};
    EXPECT_EQ(vkEnumerateInstanceLayerProperties(&prop_count, &props), VK_SUCCESS);
    EXPECT_EQ(std::string(props.layerName), std::string("VK_LAYER_REDRT_unlock"));

    // 2. New REDRT_* variables take precedence over legacy RDNA4_RT_* variables.
    const std::string tmp_new = "/tmp/redrt_p2_rebrand_new_dir";
    const std::string tmp_legacy = "/tmp/redrt_p2_rebrand_legacy_dir";
    std::filesystem::remove_all(tmp_new);
    std::filesystem::remove_all(tmp_legacy);
    std::filesystem::create_directories(tmp_new);
    std::filesystem::create_directories(tmp_legacy);

    {
        std::ofstream f(tmp_new + "/01_redrt.toml");
        f << "[meta]\n"
             "id = \"redrt-new-profile\"\n"
             "name = \"RedRT New Profile\"\n"
             "schema_version = 2\n"
             "backend = \"native_vulkan\"\n"
             "match_process = [\"redrt_env_app.exe\"]\n"
             "[vulkan.wave32]\n"
             "enabled = true\n"
             "report_subgroup_size_32 = false\n";
    }
    {
        std::ofstream f(tmp_legacy + "/01_legacy.toml");
        f << "[meta]\n"
             "id = \"redrt-legacy-profile\"\n"
             "name = \"RedRT Legacy Profile\"\n"
             "schema_version = 2\n"
             "backend = \"native_vulkan\"\n"
             "match_process = [\"other_legacy_app.exe\"]\n"
             "[vulkan.wave32]\n"
             "enabled = true\n"
             "report_subgroup_size_32 = false\n";
    }

    ResetLayerStateForTests();
    g_p2.Init();
    ProcessSnapshot snap;
    snap.process_name = "redrt_env_app.exe";
    SetProcessSnapshotOverrideForTests(snap);

    // 2a. REDRT_PROFILE_DIR overrides RDNA4_RT_PROFILE_DIR (tmp_new matches redrt_env_app.exe).
    SetEnvOverrideForTests("REDRT_PROFILE_DIR", tmp_new);
    SetEnvOverrideForTests("RDNA4_RT_PROFILE_DIR", tmp_legacy);
    EXPECT_EQ(GetEnvWithLegacyFallback("REDRT_PROFILE_DIR", "RDNA4_RT_PROFILE_DIR"), tmp_new);
    VkInstance inst1 = CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
    VkDevice dev1 = CreateP2Device(inst1);
    EXPECT_NE(dev1, VK_NULL_HANDLE);
    EXPECT_TRUE(g_p2.last_dev_enabled_ssc);

    // 2b. REDRT_DISABLE=1 disables layer even if RDNA4_RT_DISABLE is unset; REDRT_DISABLE=0
    //     takes precedence over legacy RDNA4_RT_DISABLE=1.
    ResetLayerStateForTests();
    g_p2.Init();
    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("REDRT_DISABLE", "1");
    SetEnvOverrideForTests("RDNA4_RT_PROFILE_DIR", tmp_new);
    CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kDisabledPassthrough);

    ResetLayerStateForTests();
    g_p2.Init();
    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("REDRT_DISABLE", "0");
    SetEnvOverrideForTests("RDNA4_RT_DISABLE", "1");
    SetEnvOverrideForTests("REDRT_PROFILE_DIR", tmp_new);
    CreateP2Instance(VK_API_VERSION_1_3);
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);

    ResetLayerStateForTests();
    std::filesystem::remove_all(tmp_new);
    std::filesystem::remove_all(tmp_legacy);
}

RDNA4_TEST(Phase2_DriverAwareProfileSelectionPicksRadvOrAdrenalin) {
    auto query_subgroup_size = [](VkInstance inst) -> uint32_t {
        auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
        EXPECT_TRUE(get_props2 != nullptr);
        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        get_props2(g_p2.Phys(), &p2);
        return sg.subgroupSize;
    };
    auto make_remix_snapshot = []() {
        ProcessSnapshot snap;
        snap.process_name = "custom_remix_game.exe";
        snap.vk_engine_name = "DXVK_Remix";
        ModuleInfo d3d9;
        d3d9.name = "d3d9.dll";
        d3d9.path = "C:\\game\\d3d9.dll";
        snap.loaded_modules.push_back(std::move(d3d9));
        return snap;
    };

    // 1. Mesa RADV 26.3.3 + RDNA3: both profiles match by identity, but only the RADV
    //    profile accepts VK_DRIVER_ID_MESA_RADV and must be selected for Wave32 unlock.
    {
        ResetLayerStateForTests();
        g_p2.Init();
        g_p2.driver_id = VK_DRIVER_ID_MESA_RADV;
        g_p2.driver_info = "Mesa 26.3.3-arch3.1";
        SetProcessSnapshotOverrideForTests(make_remix_snapshot());
        SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3, "DXVK_Remix");
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
        EXPECT_EQ(query_subgroup_size(inst), 32u);
        VkDevice dev = CreateP2Device(inst);
        EXPECT_NE(dev, VK_NULL_HANDLE);
        EXPECT_TRUE(g_p2.last_dev_enabled_ssc);
        EXPECT_TRUE(g_p2.last_dev_enabled_full);
        EXPECT_EQ(QueryActiveProfileIdForTests(),
                  std::string("rtx-remix-universal-wave32-sparse-radv"));
        EXPECT_TRUE(QueryPhysPromisedWave32ForTests(inst, g_p2.Phys()));
    }

    // 2. AMD proprietary Adrenalin: the Adrenalin profile must win (RADV profile rejected).
    {
        ResetLayerStateForTests();
        g_p2.Init();
        g_p2.driver_id = VK_DRIVER_ID_AMD_PROPRIETARY;
        g_p2.driver_info = "26.11.2 (LLPC)";
        SetProcessSnapshotOverrideForTests(make_remix_snapshot());
        SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3, "DXVK_Remix");
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
        EXPECT_EQ(query_subgroup_size(inst), 32u);
        VkDevice dev = CreateP2Device(inst);
        EXPECT_NE(dev, VK_NULL_HANDLE);
        EXPECT_TRUE(g_p2.last_dev_enabled_ssc);
        EXPECT_TRUE(g_p2.last_dev_enabled_full);
        EXPECT_EQ(QueryActiveProfileIdForTests(),
                  std::string("rtx-remix-universal-wave32-sparse"));
    }

    // 3. Mesa RADV below the verified RADV range (26.3.2): no driver-compatible profile
    //    remains, so the layer must stay safe passthrough (no broken promise / no spoof).
    {
        ResetLayerStateForTests();
        g_p2.Init();
        g_p2.driver_id = VK_DRIVER_ID_MESA_RADV;
        g_p2.driver_info = "Mesa 26.3.2-arch1.1";
        SetProcessSnapshotOverrideForTests(make_remix_snapshot());
        SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3, "DXVK_Remix");
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
        EXPECT_EQ(query_subgroup_size(inst), 64u);
        VkDevice dev = CreateP2Device(inst);
        EXPECT_NE(dev, VK_NULL_HANDLE);
        EXPECT_FALSE(g_p2.last_dev_enabled_ssc);
        EXPECT_FALSE(g_p2.last_dev_enabled_full);
        EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p2.Phys()));
        EXPECT_EQ(QueryActiveProfileIdForTests(), std::string());
        EXPECT_EQ(QueryPhysResolvedProfileIdForTests(inst, g_p2.Phys()), std::string());
    }

    ResetLayerStateForTests();
}

RDNA4_TEST(Phase2_DriverAwareProfileSelectionIsolatedPerPhysicalDevice) {
    auto query_subgroup_size = [](VkInstance inst, VkPhysicalDevice phys) -> uint32_t {
        auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties2"));
        EXPECT_TRUE(get_props2 != nullptr);
        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        get_props2(phys, &p2);
        return sg.subgroupSize;
    };

    ResetLayerStateForTests();
    g_p2.Init();
    g_p2.driver_id = VK_DRIVER_ID_MESA_RADV;
    g_p2.driver_info = "Mesa 26.3.2-arch1.1";
    g_p2.use_phys2_driver = true;
    g_p2.phys2_driver_id = VK_DRIVER_ID_MESA_RADV;
    g_p2.phys2_driver_info = "Mesa 26.3.3-arch3.1";

    ProcessSnapshot snap;
    snap.process_name = "custom_remix_game.exe";
    snap.vk_engine_name = "DXVK_Remix";
    ModuleInfo d3d9;
    d3d9.name = "d3d9.dll";
    d3d9.path = "C:\\game\\d3d9.dll";
    snap.loaded_modules.push_back(std::move(d3d9));

    SetProcessSnapshotOverrideForTests(snap);
    SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
    VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3, "DXVK_Remix");
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);

    // Physical device 1 (Mesa 26.3.2) stays passthrough and must not disable device 2.
    EXPECT_EQ(query_subgroup_size(inst, g_p2.Phys()), 64u);
    EXPECT_FALSE(QueryPhysPromisedWave32ForTests(inst, g_p2.Phys()));
    EXPECT_EQ(QueryPhysResolvedProfileIdForTests(inst, g_p2.Phys()), std::string());
    EXPECT_EQ(QueryActiveProfileIdForTests(), std::string());

    // Physical device 2 (Mesa 26.3.3) resolves the RADV profile independently and unlocks Wave32.
    EXPECT_EQ(query_subgroup_size(inst, g_p2.Phys2()), 32u);
    EXPECT_TRUE(QueryPhysPromisedWave32ForTests(inst, g_p2.Phys2()));
    EXPECT_EQ(QueryPhysResolvedProfileIdForTests(inst, g_p2.Phys2()),
              std::string("rtx-remix-universal-wave32-sparse-radv"));
    EXPECT_EQ(QueryActiveProfileIdForTests(),
              std::string("rtx-remix-universal-wave32-sparse-radv"));

    // Create device 1 (passthrough) and device 2 (Wave32) cleanly.
    VkDevice dev1 = CreateP2DeviceForPhys(inst, g_p2.Phys());
    EXPECT_NE(dev1, VK_NULL_HANDLE);
    EXPECT_FALSE(g_p2.last_dev_enabled_ssc);
    EXPECT_FALSE(g_p2.last_dev_enabled_full);
    EXPECT_FALSE(QueryDevicePromisedWave32ForTests(dev1));

    VkDevice dev2 = CreateP2DeviceForPhys(inst, g_p2.Phys2());
    EXPECT_NE(dev2, VK_NULL_HANDLE);
    EXPECT_TRUE(g_p2.last_dev_enabled_ssc);
    EXPECT_TRUE(g_p2.last_dev_enabled_full);
    EXPECT_TRUE(QueryDevicePromisedWave32ForTests(dev2));

    // Per-physical-device records remain isolated after both creations.
    EXPECT_EQ(QueryPhysResolvedProfileIdForTests(inst, g_p2.Phys()), std::string());
    EXPECT_EQ(QueryPhysResolvedProfileIdForTests(inst, g_p2.Phys2()),
              std::string("rtx-remix-universal-wave32-sparse-radv"));

    ResetLayerStateForTests();
}

RDNA4_TEST(Phase2_LateRemixMatchDoesNotChangeExistingDevice) {
    ResetLayerStateForTests();
    g_p2.Init();
    ProcessSnapshot snapshot;
    snapshot.process_name = "unmatched.exe";
    SetProcessSnapshotOverrideForTests(snapshot);
    SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
    VkInstance inst = CreateP2Instance();
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kDefaultPassthrough);
    VkDevice dev = CreateP2Device(inst);
    CreateP2Instance(VK_API_VERSION_1_3, "DXVK_Remix");
    EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);

    auto create_image = reinterpret_cast<PFN_vkCreateImage>(
        vkGetDeviceProcAddr(dev, "vkCreateImage"));
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_SRGB;
    ci.extent = {256, 256, 1};
    ci.mipLevels = 9;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage img = VK_NULL_HANDLE;
    EXPECT_EQ(create_image(dev, &ci, nullptr, &img), VK_SUCCESS);
    EXPECT_EQ(g_p2.captured_image_usages[0], ci.usage);

    auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        vkGetInstanceProcAddr(inst, "vkDestroyInstance"));
    destroy_instance(inst, nullptr);
    EXPECT_EQ(create_image(dev, &ci, nullptr, &img), VK_ERROR_OUT_OF_HOST_MEMORY);
}

RDNA4_TEST(Phase2_RtxRemixMipgenColorAttachmentGateAndFallback) {
    // Load the real universal RTX Remix profile (which includes "rtx_remix_mipgen_color_attachment").
    const auto prof_res =
        LoadProfileFromFile(std::string(RDNA4_SOURCE_DIR) + "/profiles/rtx-remix-universal.toml");
    EXPECT_TRUE(prof_res.ok);
    const Wave32Profile remix_prof = ConvertLoadedProfileToWave32Profile(prof_res.profile);

    // 1. Direct unit checks on ShouldAddMipgenColorAttachmentUsage safety gates.
    {
        g_p2.Init();
        VkImageCreateInfo base{};
        base.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        base.imageType = VK_IMAGE_TYPE_2D;
        base.format = VK_FORMAT_R8G8B8A8_SRGB;
        base.extent = {256, 256, 1};
        base.mipLevels = 9;
        base.arrayLayers = 1;
        base.samples = VK_SAMPLE_COUNT_1_BIT;
        base.tiling = VK_IMAGE_TILING_OPTIMAL;
        base.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT;

        // Eligible RGBA8_SRGB mipmapped 2D texture -> TRUE.
        EXPECT_TRUE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &base, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // Already has COLOR_ATTACHMENT_BIT -> FALSE (idempotent no-op).
        VkImageCreateInfo already = base;
        already.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &already, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // mipLevels == 1 -> FALSE.
        VkImageCreateInfo single_mip = base;
        single_mip.mipLevels = 1;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &single_mip, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // Compressed BC7 format (no COLOR_ATTACHMENT optimal feature) -> FALSE.
        VkImageCreateInfo bc7 = base;
        bc7.format = VK_FORMAT_BC7_UNORM_BLOCK;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &bc7, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // Depth/stencil usage -> FALSE.
        VkImageCreateInfo depth = base;
        depth.format = VK_FORMAT_D32_SFLOAT;
        depth.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &depth, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // External memory pNext -> FALSE.
        VkExternalMemoryImageCreateInfo ext_mem{};
        ext_mem.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        VkImageCreateInfo ext_img = base;
        ext_img.pNext = &ext_mem;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &ext_img, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // VkImageFormatListCreateInfo with non-renderable view format without EXTENDED_USAGE -> FALSE.
        const VkFormat bad_fmts[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
        VkImageFormatListCreateInfo bad_list{};
        bad_list.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        bad_list.viewFormatCount = 2;
        bad_list.pViewFormats = bad_fmts;
        VkImageCreateInfo listed_bad = base;
        listed_bad.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        listed_bad.pNext = &bad_list;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &listed_bad, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        listed_bad.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &listed_bad, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));
        listed_bad.pNext = nullptr;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &listed_bad, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        for (VkImageCreateFlags flag : {VK_IMAGE_CREATE_ALIAS_BIT, VK_IMAGE_CREATE_DISJOINT_BIT}) {
            VkImageCreateInfo aliased_or_disjoint = base;
            aliased_or_disjoint.flags = flag;
            EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
                remix_prof, &aliased_or_disjoint, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));
        }

        // VkImageFormatListCreateInfo with all renderable view formats -> TRUE.
        const VkFormat good_fmts[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
        VkImageFormatListCreateInfo good_list{};
        good_list.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        good_list.viewFormatCount = 2;
        good_list.pViewFormats = good_fmts;
        VkImageCreateInfo listed_good = base;
        listed_good.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        listed_good.pNext = &good_list;
        EXPECT_TRUE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &listed_good, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        VkImageCreateInfo too_large = base;
        too_large.extent.width = 2048;
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            remix_prof, &too_large, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));

        // Non-Remix backend ("native_vulkan") -> FALSE even if rule string is present.
        Wave32Profile non_remix = remix_prof;
        non_remix.backend = "native_vulkan";
        EXPECT_FALSE(ShouldAddMipgenColorAttachmentUsage(
            non_remix, &base, &P2GetPhysFormatProps, &P2GetPhysImageFormatProps2, g_p2.Phys()));
    }

    // 2. End-to-end LayerCreateImage via vkGetDeviceProcAddr & vkGetInstanceProcAddr:
    //    adds COLOR_ATTACHMENT_BIT on eligible image, skips BC7, and transparently falls back on failure.
    {
        ResetLayerStateForTests();
        g_p2.Init();
        ProcessSnapshot snap;
        snap.process_name = "javaw.exe";
        ModuleInfo mod;
        mod.name = "d3d9.dll";
        mod.version_info = "dxvk-remix (remix-main+a00da12a)";
        snap.loaded_modules.push_back(mod);
        SetProcessSnapshotOverrideForTests(snap);
        SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");

        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kActiveProfile);
        VkDevice dev = CreateP2Device(inst);
        EXPECT_NE(dev, VK_NULL_HANDLE);

        auto create_img_dev = reinterpret_cast<PFN_vkCreateImage>(
            vkGetDeviceProcAddr(dev, "vkCreateImage"));
        auto create_img_inst = reinterpret_cast<PFN_vkCreateImage>(
            vkGetInstanceProcAddr(inst, "vkCreateImage"));
        EXPECT_TRUE(create_img_dev != nullptr);
        EXPECT_EQ(create_img_dev, create_img_inst);

        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_SRGB;
        ci.extent = {512, 512, 1};
        ci.mipLevels = 10;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_SAMPLED_BIT;

        // 2a. Eligible texture -> COLOR_ATTACHMENT_BIT added!
        VkImage img1 = VK_NULL_HANDLE;
        EXPECT_EQ(create_img_dev(dev, &ci, nullptr, &img1), VK_SUCCESS);
        EXPECT_NE(img1, VK_NULL_HANDLE);
        EXPECT_EQ(g_p2.captured_image_usages.size(), size_t{1});
        EXPECT_TRUE((g_p2.captured_image_usages[0] & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0);
        EXPECT_EQ(GetHitCounters().image_mipgen_color_attach_hits.load(), uint64_t{1});

        // 2b. Compressed BC7 texture -> untouched!
        VkImageCreateInfo bc7_ci = ci;
        bc7_ci.format = VK_FORMAT_BC7_UNORM_BLOCK;
        VkImage img2 = VK_NULL_HANDLE;
        EXPECT_EQ(create_img_dev(dev, &bc7_ci, nullptr, &img2), VK_SUCCESS);
        EXPECT_EQ(g_p2.captured_image_usages.size(), size_t{2});
        EXPECT_TRUE((g_p2.captured_image_usages[1] & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0);
        EXPECT_EQ(GetHitCounters().image_mipgen_color_attach_hits.load(), uint64_t{1});

        // 2c. Driver rejects modified usage -> transparent fallback to unmodified pCreateInfo!
        g_p2.fail_image_when_color_attachment = true;
        VkImage img3 = VK_NULL_HANDLE;
        EXPECT_EQ(create_img_dev(dev, &ci, nullptr, &img3), VK_SUCCESS);
        EXPECT_NE(img3, VK_NULL_HANDLE);
        EXPECT_EQ(g_p2.captured_image_usages.size(), size_t{4});
        EXPECT_TRUE((g_p2.captured_image_usages[2] & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0);
        EXPECT_TRUE((g_p2.captured_image_usages[3] & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0);
        EXPECT_EQ(GetHitCounters().image_mipgen_color_attach_fallback_hits.load(), uint64_t{1});
    }

    // 3. REDRT_AUDIT=1 (read-only audit mode) MUST NOT mutate vkCreateImage usage!
    {
        ResetLayerStateForTests();
        g_p2.Init();
        ProcessSnapshot snap;
        snap.process_name = "javaw.exe";
        ModuleInfo mod;
        mod.name = "d3d9.dll";
        mod.version_info = "dxvk-remix (remix-main+a00da12a)";
        snap.loaded_modules.push_back(mod);
        SetProcessSnapshotOverrideForTests(snap);
        SetEnvOverrideForTests("REDRT_PROFILE_DIR", std::string(RDNA4_SOURCE_DIR) + "/profiles");
        SetEnvOverrideForTests("REDRT_AUDIT", "1");

        VkInstance inst = CreateP2Instance(VK_API_VERSION_1_3);
        EXPECT_EQ(QueryRuntimeModeForTests(), LayerRuntimeMode::kAuditReadOnlyPassthrough);
        VkDevice dev = CreateP2Device(inst);
        auto create_img = reinterpret_cast<PFN_vkCreateImage>(
            vkGetDeviceProcAddr(dev, "vkCreateImage"));
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_SRGB;
        ci.extent = {256, 256, 1};
        ci.mipLevels = 9;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImage img = VK_NULL_HANDLE;
        EXPECT_EQ(create_img(dev, &ci, nullptr, &img), VK_SUCCESS);
        EXPECT_EQ(g_p2.captured_image_usages.size(), size_t{1});
        EXPECT_TRUE((g_p2.captured_image_usages[0] & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0);
        EXPECT_EQ(GetHitCounters().image_mipgen_color_attach_hits.load(), uint64_t{0});
    }

    ResetLayerStateForTests();
}
