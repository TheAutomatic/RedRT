#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vulkan/vulkan_core.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

std::atomic<uint32_t> g_validation_errors{0};
std::atomic<uint32_t> g_general_errors{0};
std::atomic<uint32_t> g_validation_warnings{0};

VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* /*pUserData*/) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) {
            g_validation_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[SMOKE][VUID_ERROR] %s\n",
                         (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "(null)");
        } else {
            g_general_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[SMOKE][GENERAL_ERROR] %s\n",
                         (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "(null)");
        }
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        g_validation_warnings.fetch_add(1, std::memory_order_relaxed);
    }
    return VK_FALSE;
}

// Valid minimal SPIR-V 1.0 compute shader:
//   OpCapability Shader
//   OpMemoryModel Logical GLSL450
//   OpEntryPoint GLCompute %main "main"
//   OpExecutionMode %main LocalSize 1 1 1
//   %void = OpTypeVoid
//   %fn   = OpTypeFunction %void
//   %main = OpFunction %void None %fn
//   %lbl  = OpLabel
//           OpReturn
//           OpFunctionEnd
constexpr uint32_t kMinimalComputeSpv[] = {
    0x07230203u, 0x00010000u, 0x00000000u, 0x00000006u, 0x00000000u,
    (2u << 16) | 17u, 1u,                                    // OpCapability Shader
    (3u << 16) | 14u, 0u, 1u,                                // OpMemoryModel Logical GLSL450
    (5u << 16) | 15u, 5u, 4u, 0x6E69616Du, 0x00000000u,      // OpEntryPoint GLCompute %4 "main"
    (6u << 16) | 16u, 4u, 17u, 1u, 1u, 1u,                   // OpExecutionMode %4 LocalSize 1 1 1
    (2u << 16) | 19u, 2u,                                    // %2 = OpTypeVoid
    (3u << 16) | 33u, 3u, 2u,                                // %3 = OpTypeFunction %2
    (5u << 16) | 54u, 2u, 4u, 0u, 3u,                        // %4 = OpFunction %2 None %3
    (2u << 16) | 248u, 5u,                                   // %5 = OpLabel
    (1u << 16) | 253u,                                       // OpReturn
    (1u << 16) | 56u,                                        // OpFunctionEnd
};

}  // namespace

int main() {
    HMODULE vk_dll = LoadLibraryA("vulkan-1.dll");
    if (!vk_dll) {
        std::fprintf(stderr, "[SMOKE] Failed to load vulkan-1.dll\n");
        return 2;
    }

    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(vk_dll, "vkGetInstanceProcAddr")));
    if (!gipa) {
        std::fprintf(stderr, "[SMOKE] Missing vkGetInstanceProcAddr\n");
        return 2;
    }

    auto enum_inst_exts = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    auto create_inst =
        reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!enum_inst_exts || !create_inst) {
        std::fprintf(stderr, "[SMOKE] Missing core instance creation functions\n");
        return 2;
    }

    bool has_debug_utils = false;
    bool has_get_phys_props2_ext = false;
    uint32_t ext_count = 0;
    if (enum_inst_exts(nullptr, &ext_count, nullptr) == VK_SUCCESS && ext_count > 0) {
        std::vector<VkExtensionProperties> exts(ext_count);
        if (enum_inst_exts(nullptr, &ext_count, exts.data()) == VK_SUCCESS) {
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) {
                    has_debug_utils = true;
                }
                if (std::strcmp(e.extensionName,
                                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0) {
                    has_get_phys_props2_ext = true;
                }
            }
        }
    }

    std::vector<const char*> enabled_exts;
    if (has_debug_utils) {
        enabled_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    if (has_get_phys_props2_ext) {
        enabled_exts.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "rdna4_layer_smoke";
    app_info.applicationVersion = VK_MAKE_API_VERSION(0, 0, 0, 1);
    app_info.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT dbg_ci{};
    dbg_ci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    dbg_ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    dbg_ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dbg_ci.pfnUserCallback = &DebugCallback;

    VkInstanceCreateInfo inst_ci{};
    inst_ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_ci.pApplicationInfo = &app_info;
    inst_ci.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    inst_ci.ppEnabledExtensionNames = enabled_exts.empty() ? nullptr : enabled_exts.data();
    if (has_debug_utils) {
        inst_ci.pNext = &dbg_ci;
    }

    VkInstance instance = VK_NULL_HANDLE;
    VkResult res = create_inst(&inst_ci, nullptr, &instance);
    if (res != VK_SUCCESS) {
        std::fprintf(stderr, "[SMOKE] vkCreateInstance failed: %d\n", static_cast<int>(res));
        return 3;
    }

    auto destroy_inst =
        reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    auto enum_phys = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(instance, "vkEnumeratePhysicalDevices"));
    auto get_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        gipa(instance, "vkGetPhysicalDeviceProperties2"));
    auto get_props2_khr = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    auto get_feats = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
        gipa(instance, "vkGetPhysicalDeviceFeatures"));
    auto get_feats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        gipa(instance, "vkGetPhysicalDeviceFeatures2"));
    auto get_feats2_khr = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        gipa(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    auto get_qfams = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto create_dev = reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"));
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));

    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_dbg = nullptr;
    if (has_debug_utils) {
        auto create_dbg = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            gipa(instance, "vkCreateDebugUtilsMessengerEXT"));
        destroy_dbg = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            gipa(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (!create_dbg || !destroy_dbg) {
            std::fprintf(stderr, "[SMOKE] Missing VK_EXT_debug_utils messenger entry points\n");
            destroy_inst(instance, nullptr);
            FreeLibrary(vk_dll);
            return 8;
        }
        VkResult dres = create_dbg(instance, &dbg_ci, nullptr, &messenger);
        if (dres != VK_SUCCESS || messenger == VK_NULL_HANDLE) {
            std::fprintf(stderr, "[SMOKE] vkCreateDebugUtilsMessengerEXT failed: %d\n",
                         static_cast<int>(dres));
            destroy_inst(instance, nullptr);
            FreeLibrary(vk_dll);
            return 8;
        }
    }

    uint32_t phys_count = 0;
    res = enum_phys(instance, &phys_count, nullptr);
    if (res != VK_SUCCESS || phys_count == 0) {
        std::fprintf(stderr, "[SMOKE] No Vulkan physical devices found (res=%d)\n",
                     static_cast<int>(res));
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        return 4;
    }

    std::vector<VkPhysicalDevice> phys_devs(phys_count);
    enum_phys(instance, &phys_count, phys_devs.data());

    VkPhysicalDevice chosen_phys = phys_devs[0];
    uint32_t chosen_qfam = UINT32_MAX;

    for (VkPhysicalDevice pd : phys_devs) {
        VkPhysicalDeviceProperties p{};
        get_props(pd, &p);

        VkPhysicalDeviceSubgroupProperties sg{};
        sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        if (get_props2) get_props2(pd, &p2);
        if (has_get_phys_props2_ext && get_props2_khr) get_props2_khr(pd, &p2);

        VkPhysicalDeviceFeatures f{};
        get_feats(pd, &f);

        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        if (get_feats2) get_feats2(pd, &f2);
        if (has_get_phys_props2_ext && get_feats2_khr) get_feats2_khr(pd, &f2);

        uint32_t qcount = 0;
        get_qfams(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        get_qfams(pd, &qcount, qprops.data());

        for (uint32_t q = 0; q < qcount; ++q) {
            if (qprops[q].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                if (chosen_qfam == UINT32_MAX ||
                    p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                    chosen_phys = pd;
                    chosen_qfam = q;
                    break;
                }
            }
        }
    }

    if (chosen_qfam == UINT32_MAX) {
        std::fprintf(stderr, "[SMOKE] No compute queue family found\n");
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        return 5;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = chosen_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice device = VK_NULL_HANDLE;
    res = create_dev(chosen_phys, &dci, nullptr, &device);
    if (res != VK_SUCCESS) {
        std::fprintf(stderr, "[SMOKE] vkCreateDevice failed: %d\n", static_cast<int>(res));
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        return 6;
    }

    auto destroy_dev = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(device, "vkDestroyDevice"));
    auto create_sm =
        reinterpret_cast<PFN_vkCreateShaderModule>(gdpa(device, "vkCreateShaderModule"));
    auto destroy_sm =
        reinterpret_cast<PFN_vkDestroyShaderModule>(gdpa(device, "vkDestroyShaderModule"));
    auto create_pl =
        reinterpret_cast<PFN_vkCreatePipelineLayout>(gdpa(device, "vkCreatePipelineLayout"));
    auto destroy_pl =
        reinterpret_cast<PFN_vkDestroyPipelineLayout>(gdpa(device, "vkDestroyPipelineLayout"));
    auto create_cp =
        reinterpret_cast<PFN_vkCreateComputePipelines>(gdpa(device, "vkCreateComputePipelines"));
    auto destroy_p = reinterpret_cast<PFN_vkDestroyPipeline>(gdpa(device, "vkDestroyPipeline"));

    VkShaderModuleCreateInfo sm_ci{};
    sm_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm_ci.codeSize = sizeof(kMinimalComputeSpv);
    sm_ci.pCode = kMinimalComputeSpv;
    VkShaderModule sm = VK_NULL_HANDLE;
    res = create_sm(device, &sm_ci, nullptr, &sm);
    if (res != VK_SUCCESS) {
        std::fprintf(stderr, "[SMOKE] vkCreateShaderModule failed: %d\n", static_cast<int>(res));
        destroy_dev(device, nullptr);
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        return 7;
    }

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    res = create_pl(device, &pl_ci, nullptr, &pl);
    if (res != VK_SUCCESS || pl == VK_NULL_HANDLE) {
        std::fprintf(stderr, "[SMOKE] vkCreatePipelineLayout failed: %d\n", static_cast<int>(res));
        destroy_sm(device, sm, nullptr);
        destroy_dev(device, nullptr);
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 9;
    }

    VkComputePipelineCreateInfo cp_ci{};
    cp_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module = sm;
    cp_ci.stage.pName = "main";
    cp_ci.layout = pl;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult pres = create_cp(device, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &pipe);
    if (pres != VK_SUCCESS || pipe == VK_NULL_HANDLE) {
        std::fprintf(stderr, "[SMOKE] vkCreateComputePipelines failed: %d\n",
                     static_cast<int>(pres));
        destroy_pl(device, pl, nullptr);
        destroy_sm(device, sm, nullptr);
        destroy_dev(device, nullptr);
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 9;
    }
    destroy_p(device, pipe, nullptr);
    destroy_pl(device, pl, nullptr);

    destroy_sm(device, sm, nullptr);
    destroy_dev(device, nullptr);
    if (messenger && destroy_dbg) {
        destroy_dbg(instance, messenger, nullptr);
    }
    destroy_inst(instance, nullptr);
    FreeLibrary(vk_dll);

    const uint32_t errs = g_validation_errors.load();
    const uint32_t gen_errs = g_general_errors.load();
    const uint32_t warns = g_validation_warnings.load();
    std::printf("SMOKE_RESULT devices=%u validation_errors=%u general_errors=%u validation_warnings=%u\n",
                phys_count, errs, gen_errs, warns);
    return errs == 0 ? 0 : 10;
}
