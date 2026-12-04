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
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::atomic<uint32_t> g_validation_errors{0};
std::atomic<uint32_t> g_general_errors{0};
std::atomic<uint32_t> g_validation_warnings{0};

std::string GetEnvA(const char* name) {
    char buf[1024] = {};
    DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    if (n == 0 || n >= sizeof(buf)) {
        return {};
    }
    return std::string(buf, n);
}

std::string ReadFileText(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

// Counts ONLY VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT errors (isolates external broken
// EOSOverlayVkLayer-Win64.json GENERAL loader messages per Gate #2a baseline note).
VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* /*pUserData*/) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) {
            g_validation_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[FIXTURE][VUID_ERROR] %s\n",
                         (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "(null)");
        } else {
            g_general_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[FIXTURE][GENERAL_ERROR] %s\n",
                         (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "(null)");
        }
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        g_validation_warnings.fetch_add(1, std::memory_order_relaxed);
    }
    return VK_FALSE;
}

// Verified by spirv-val --target-env vulkan1.3 (252 bytes)
// GLCompute entry "compact_active_pixels", LocalSize(32, 32, 1) + OpGroupNonUniformBallot
constexpr uint32_t kCompactActivePixels32x32Spv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x0000000Bu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x00020011u, 0x00000040u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0009000Fu, 0x00000005u, 0x00000001u, 0x706D6F63u, 0x5F746361u, 0x69746361u,
    0x705F6576u, 0x6C657869u, 0x00000073u, 0x00060010u, 0x00000001u, 0x00000011u,
    0x00000020u, 0x00000020u, 0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u,
    0x00000003u, 0x00000002u, 0x00020014u, 0x00000004u, 0x00030029u, 0x00000004u,
    0x00000005u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x0004002Bu, 0x00000006u, 0x00000008u,
    0x00000003u, 0x00050036u, 0x00000002u, 0x00000001u, 0x00000000u, 0x00000003u,
    0x000200F8u, 0x00000009u, 0x00050153u, 0x00000007u, 0x0000000Au, 0x00000008u,
    0x00000005u, 0x000100FDu, 0x00010038u,
};

// Verified by spirv-val --target-env vulkan1.3 (252 bytes)
// GLCompute entry "unrelated_ballot_kernel", LocalSize(32, 32, 1) + OpGroupNonUniformBallot
// (Anti-fingerprint-collision negative test: MUST passthrough unmodified, 0 FATAL_PROMISE_BROKEN!)
constexpr uint32_t kCollidingNonTarget32x32BallotSpv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x0000000Bu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x00020011u, 0x00000040u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0009000Fu, 0x00000005u, 0x00000001u, 0x65726E75u, 0x6574616Cu, 0x61625F64u,
    0x746F6C6Cu, 0x72656B5Fu, 0x006C656Eu, 0x00060010u, 0x00000001u, 0x00000011u,
    0x00000020u, 0x00000020u, 0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u,
    0x00000003u, 0x00000002u, 0x00020014u, 0x00000004u, 0x00030029u, 0x00000004u,
    0x00000005u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x0004002Bu, 0x00000006u, 0x00000008u,
    0x00000003u, 0x00050036u, 0x00000002u, 0x00000001u, 0x00000000u, 0x00000003u,
    0x000200F8u, 0x00000009u, 0x00050153u, 0x00000007u, 0x0000000Au, 0x00000008u,
    0x00000005u, 0x000100FDu, 0x00010038u,
};

// Verified by spirv-val --target-env vulkan1.3 (156 bytes)
// GLCompute entry "compact_active_pixels", LocalSize(16, 1, 1) -> X % 32 != 0 (VUID-02757/02785)
constexpr uint32_t kCompactActivePixels16x1BrokenSpv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x00000005u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0009000Fu, 0x00000005u,
    0x00000001u, 0x706D6F63u, 0x5F746361u, 0x69746361u, 0x705F6576u, 0x6C657869u,
    0x00000073u, 0x00060010u, 0x00000001u, 0x00000011u, 0x00000010u, 0x00000001u,
    0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00050036u, 0x00000002u, 0x00000001u, 0x00000000u, 0x00000003u, 0x000200F8u,
    0x00000004u, 0x000100FDu, 0x00010038u,
};

// Verified by spirv-val --target-env vulkan1.3 (152 bytes)
// GLCompute entry "plain_compute_pass", LocalSize(64, 1, 1)
constexpr uint32_t kPlainNonTarget64x1Spv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x00000005u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0008000Fu, 0x00000005u,
    0x00000001u, 0x69616C70u, 0x6F635F6Eu, 0x7475706Du, 0x61705F65u, 0x00007373u,
    0x00060010u, 0x00000001u, 0x00000011u, 0x00000040u, 0x00000001u, 0x00000001u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00050036u,
    0x00000002u, 0x00000001u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000004u,
    0x000100FDu, 0x00010038u,
};

struct DeviceFns {
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkCreateShaderModule CreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
    PFN_vkCreatePipelineLayout CreatePipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout = nullptr;
    PFN_vkCreateComputePipelines CreateComputePipelines = nullptr;
    PFN_vkDestroyPipeline DestroyPipeline = nullptr;
};

bool LoadDeviceFns(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev, DeviceFns& out) {
    out.DestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(dev, "vkDestroyDevice"));
    out.CreateShaderModule =
        reinterpret_cast<PFN_vkCreateShaderModule>(gdpa(dev, "vkCreateShaderModule"));
    out.DestroyShaderModule =
        reinterpret_cast<PFN_vkDestroyShaderModule>(gdpa(dev, "vkDestroyShaderModule"));
    out.CreatePipelineLayout =
        reinterpret_cast<PFN_vkCreatePipelineLayout>(gdpa(dev, "vkCreatePipelineLayout"));
    out.DestroyPipelineLayout =
        reinterpret_cast<PFN_vkDestroyPipelineLayout>(gdpa(dev, "vkDestroyPipelineLayout"));
    out.CreateComputePipelines =
        reinterpret_cast<PFN_vkCreateComputePipelines>(gdpa(dev, "vkCreateComputePipelines"));
    out.DestroyPipeline = reinterpret_cast<PFN_vkDestroyPipeline>(gdpa(dev, "vkDestroyPipeline"));
    return out.DestroyDevice && out.CreateShaderModule && out.DestroyShaderModule &&
           out.CreatePipelineLayout && out.DestroyPipelineLayout &&
           out.CreateComputePipelines && out.DestroyPipeline;
}

bool CreateModule(const DeviceFns& fns,
                  VkDevice dev,
                  const uint32_t* code,
                  size_t byte_size,
                  VkShaderModule* out_mod) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = byte_size;
    ci.pCode = code;
    return fns.CreateShaderModule(dev, &ci, nullptr, out_mod) == VK_SUCCESS &&
           *out_mod != VK_NULL_HANDLE;
}

bool RunValidComputePipelinesOnDevice(const DeviceFns& fns,
                                      VkDevice dev,
                                      const char* shape_label,
                                      bool run_caller_req32_and_req64,
                                      bool run_broken_16x1_and_mixed,
                                      bool expect_wave32,
                                      uint32_t& broken_checks_passed) {
    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (fns.CreatePipelineLayout(dev, &pl_ci, nullptr, &pl) != VK_SUCCESS) {
        std::fprintf(stderr, "[FIXTURE][%s] CreatePipelineLayout failed\n", shape_label);
        return false;
    }

    VkShaderModule sm_target = VK_NULL_HANDLE;
    VkShaderModule sm_collide = VK_NULL_HANDLE;
    VkShaderModule sm_plain = VK_NULL_HANDLE;
    VkShaderModule sm_broken16 = VK_NULL_HANDLE;
    bool ok = CreateModule(fns, dev, kCompactActivePixels32x32Spv, sizeof(kCompactActivePixels32x32Spv), &sm_target) &&
              CreateModule(fns, dev, kCollidingNonTarget32x32BallotSpv, sizeof(kCollidingNonTarget32x32BallotSpv), &sm_collide) &&
              CreateModule(fns, dev, kPlainNonTarget64x1Spv, sizeof(kPlainNonTarget64x1Spv), &sm_plain) &&
              CreateModule(fns, dev, kCompactActivePixels16x1BrokenSpv, sizeof(kCompactActivePixels16x1BrokenSpv), &sm_broken16);
    if (!ok) {
        std::fprintf(stderr, "[FIXTURE][%s] CreateShaderModule failed\n", shape_label);
        if (sm_broken16) fns.DestroyShaderModule(dev, sm_broken16, nullptr);
        if (sm_plain) fns.DestroyShaderModule(dev, sm_plain, nullptr);
        if (sm_collide) fns.DestroyShaderModule(dev, sm_collide, nullptr);
        if (sm_target) fns.DestroyShaderModule(dev, sm_target, nullptr);
        fns.DestroyPipelineLayout(dev, pl, nullptr);
        return false;
    }

    // 1. Mixed valid batch: [colliding 32x32+Ballot non-target, promised compact_active_pixels, plain non-target]
    {
        VkComputePipelineCreateInfo batch[3] = {};
        batch[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        batch[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        batch[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        batch[0].stage.module = sm_collide;
        batch[0].stage.pName = "unrelated_ballot_kernel";
        batch[0].layout = pl;

        batch[1].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        batch[1].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        batch[1].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        batch[1].stage.module = sm_target;
        batch[1].stage.pName = "compact_active_pixels";
        batch[1].layout = pl;

        batch[2].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        batch[2].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        batch[2].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        batch[2].stage.module = sm_plain;
        batch[2].stage.pName = "plain_compute_pass";
        batch[2].layout = pl;

        VkPipeline pipes[3] = {};
        const VkResult r = fns.CreateComputePipelines(dev, VK_NULL_HANDLE, 3, batch, nullptr, pipes);
        if (r != VK_SUCCESS || !pipes[0] || !pipes[1] || !pipes[2]) {
            std::fprintf(stderr, "[FIXTURE][%s] valid batch CreateComputePipelines failed (%d)\n",
                         shape_label, static_cast<int>(r));
            ok = false;
        }
        for (int i = 0; i < 3; ++i) {
            if (pipes[i]) fns.DestroyPipeline(dev, pipes[i], nullptr);
        }
    }

    // 2. Caller already provides legal requiredSubgroupSize=32 (passthrough) & req=64 (broken promise).
    //    Executed on a device where the caller explicitly enabled subgroupSizeControl=TRUE so that
    //    both upstream and downstream VK_LAYER_KHRONOS_validation accept the call with 0 VUID errors!
    if (ok && run_caller_req32_and_req64) {
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req32{};
        req32.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
        req32.requiredSubgroupSize = 32;

        VkComputePipelineCreateInfo cp32{};
        cp32.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp32.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp32.stage.pNext = &req32;
        cp32.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
        cp32.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp32.stage.module = sm_target;
        cp32.stage.pName = "compact_active_pixels";
        cp32.layout = pl;

        VkPipeline p32 = VK_NULL_HANDLE;
        const VkResult r32 = fns.CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp32, nullptr, &p32);
        if (r32 != VK_SUCCESS || p32 == VK_NULL_HANDLE) {
            std::fprintf(stderr, "[FIXTURE][%s] caller req=32 passthrough failed (%d)\n",
                         shape_label, static_cast<int>(r32));
            ok = false;
        }
        if (p32) fns.DestroyPipeline(dev, p32, nullptr);

        if (ok && expect_wave32) {
            VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req64{};
            req64.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
            req64.requiredSubgroupSize = 64;

            VkComputePipelineCreateInfo cp64{};
            cp64.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cp64.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cp64.stage.pNext = &req64;
            cp64.stage.flags = 0;  // Legal for 32x32x1 with req=64 under Validation!
            cp64.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp64.stage.module = sm_target;
            cp64.stage.pName = "compact_active_pixels";
            cp64.layout = pl;

            VkPipeline p64 = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0xBEEF));
            const VkResult r64 = fns.CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp64, nullptr, &p64);
            if (r64 != VK_ERROR_OUT_OF_HOST_MEMORY || r64 == VK_ERROR_INITIALIZATION_FAILED ||
                p64 != VK_NULL_HANDLE) {
                std::fprintf(stderr, "[FIXTURE][%s] broken-promise req=64 unexpected res=%d pipe=%p\n",
                             shape_label, static_cast<int>(r64), reinterpret_cast<void*>(p64));
                ok = false;
            } else {
                broken_checks_passed++;
            }
        }
    }

    // 3. Broken-promise single (16x1x1 X%32!=0) & mixed batch [plain, broken 16x1x1].
    if (ok && run_broken_16x1_and_mixed && expect_wave32) {
        VkComputePipelineCreateInfo cp_bad{};
        cp_bad.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_bad.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_bad.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_bad.stage.module = sm_broken16;
        cp_bad.stage.pName = "compact_active_pixels";
        cp_bad.layout = pl;

        VkPipeline p_bad = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0xCAFE));
        const VkResult r_bad = fns.CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp_bad, nullptr, &p_bad);
        if (r_bad != VK_ERROR_OUT_OF_HOST_MEMORY || r_bad == VK_ERROR_INITIALIZATION_FAILED ||
            p_bad != VK_NULL_HANDLE) {
            std::fprintf(stderr, "[FIXTURE][%s] broken-promise 16x1 unexpected res=%d pipe=%p\n",
                         shape_label, static_cast<int>(r_bad), reinterpret_cast<void*>(p_bad));
            ok = false;
        } else {
            broken_checks_passed++;
        }

        if (ok) {
            VkComputePipelineCreateInfo mixed[2] = {};
            mixed[0].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            mixed[0].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            mixed[0].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            mixed[0].stage.module = sm_plain;
            mixed[0].stage.pName = "plain_compute_pass";
            mixed[0].layout = pl;
            mixed[1] = cp_bad;

            VkPipeline m_pipes[2] = {
                reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x1111)),
                reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x2222)),
            };
            const VkResult r_mix = fns.CreateComputePipelines(dev, VK_NULL_HANDLE, 2, mixed, nullptr, m_pipes);
            if (r_mix != VK_ERROR_OUT_OF_HOST_MEMORY || r_mix == VK_ERROR_INITIALIZATION_FAILED ||
                m_pipes[0] != VK_NULL_HANDLE || m_pipes[1] != VK_NULL_HANDLE) {
                std::fprintf(stderr, "[FIXTURE][%s] broken-promise mixed unexpected res=%d pipes=%p,%p\n",
                             shape_label, static_cast<int>(r_mix),
                             reinterpret_cast<void*>(m_pipes[0]),
                             reinterpret_cast<void*>(m_pipes[1]));
                ok = false;
            } else {
                broken_checks_passed++;
            }
        }
    }

    fns.DestroyShaderModule(dev, sm_broken16, nullptr);
    fns.DestroyShaderModule(dev, sm_plain, nullptr);
    fns.DestroyShaderModule(dev, sm_collide, nullptr);
    fns.DestroyShaderModule(dev, sm_target, nullptr);
    fns.DestroyPipelineLayout(dev, pl, nullptr);
    return ok;
}

}  // namespace

int main() {
    const std::string test_profile = GetEnvA("RDNA4_RT_TEST_PROFILE");
    const bool expect_wave32 = (test_profile == "phase1-fixture-wave32");
    const std::string marker_file = GetEnvA("RDNA4_RT_MARKER_FILE");
    if (!marker_file.empty()) {
        DeleteFileA(marker_file.c_str());
    }

    HMODULE vk_dll = LoadLibraryA("vulkan-1.dll");
    if (!vk_dll) {
        std::fprintf(stderr, "[FIXTURE] Failed to load vulkan-1.dll\n");
        return 2;
    }

    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(vk_dll, "vkGetInstanceProcAddr")));
    if (!gipa) {
        std::fprintf(stderr, "[FIXTURE] Missing vkGetInstanceProcAddr\n");
        FreeLibrary(vk_dll);
        return 2;
    }

    auto enum_inst_exts = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    auto create_inst =
        reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!enum_inst_exts || !create_inst) {
        std::fprintf(stderr, "[FIXTURE] Missing core instance creation functions\n");
        FreeLibrary(vk_dll);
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
    if (has_debug_utils) enabled_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (has_get_phys_props2_ext) {
        enabled_exts.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "rdna4_phase1_fixture";
    app_info.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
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
        std::fprintf(stderr, "[FIXTURE] vkCreateInstance failed: %d\n", static_cast<int>(res));
        FreeLibrary(vk_dll);
        return 3;
    }

    auto destroy_inst = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    auto enum_phys =
        reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    auto get_props =
        reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    auto get_props2 =
        reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
    auto get_props2_khr = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    auto get_feats2 =
        reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(instance, "vkGetPhysicalDeviceFeatures2"));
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
        if (!create_dbg || !destroy_dbg ||
            create_dbg(instance, &dbg_ci, nullptr, &messenger) != VK_SUCCESS) {
            std::fprintf(stderr, "[FIXTURE] vkCreateDebugUtilsMessengerEXT failed\n");
            destroy_inst(instance, nullptr);
            FreeLibrary(vk_dll);
            return 8;
        }
    }

    uint32_t phys_count = 0;
    if (enum_phys(instance, &phys_count, nullptr) != VK_SUCCESS || phys_count == 0) {
        std::fprintf(stderr, "[FIXTURE] No physical devices found\n");
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 4;
    }

    std::vector<VkPhysicalDevice> phys_devs(phys_count);
    enum_phys(instance, &phys_count, phys_devs.data());

    VkPhysicalDevice chosen_phys = phys_devs[0];
    uint32_t chosen_qfam = UINT32_MAX;
    for (VkPhysicalDevice pd : phys_devs) {
        VkPhysicalDeviceProperties p{};
        get_props(pd, &p);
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
        std::fprintf(stderr, "[FIXTURE] No compute queue family found\n");
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 5;
    }

    // 1. Query BOTH VkPhysicalDeviceSubgroupProperties AND VkPhysicalDeviceVulkan11Properties
    //    exclusively on chosen_phys (RX 9070 XT) and verify consistent subgroupSize reporting.
    VkPhysicalDeviceVulkan11Properties vk11_props{};
    vk11_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
    VkPhysicalDeviceSubgroupProperties sg_props{};
    sg_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    sg_props.pNext = &vk11_props;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &sg_props;
    get_props2(chosen_phys, &props2);

    bool all_ok = true;
    if (sg_props.subgroupSize != vk11_props.subgroupSize) {
        std::fprintf(stderr, "[FIXTURE] Split subgroupSize: sg=%u vk11=%u\n",
                     sg_props.subgroupSize, vk11_props.subgroupSize);
        all_ok = false;
    }
    if (expect_wave32 && (sg_props.subgroupSize != 32u || vk11_props.subgroupSize != 32u)) {
        std::fprintf(stderr, "[FIXTURE] Expected spoofed subgroupSize=32, got sg=%u vk11=%u\n",
                     sg_props.subgroupSize, vk11_props.subgroupSize);
        all_ok = false;
    }
    if (!expect_wave32 && sg_props.subgroupSize != 64u) {
        std::fprintf(stderr, "[FIXTURE] Expected real passthrough subgroupSize=64, got %u\n",
                     sg_props.subgroupSize);
        all_ok = false;
    }

    if (all_ok && has_get_phys_props2_ext && get_props2_khr) {
        VkPhysicalDeviceVulkan11Properties vk11_khr{};
        vk11_khr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
        VkPhysicalDeviceSubgroupProperties sg_khr{};
        sg_khr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        sg_khr.pNext = &vk11_khr;
        VkPhysicalDeviceProperties2 p2_khr{};
        p2_khr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2_khr.pNext = &sg_khr;
        get_props2_khr(chosen_phys, &p2_khr);
        if (sg_khr.subgroupSize != sg_props.subgroupSize ||
            vk11_khr.subgroupSize != vk11_props.subgroupSize) {
            std::fprintf(stderr, "[FIXTURE] KHR mismatch: sg=%u vk11=%u\n",
                         sg_khr.subgroupSize, vk11_khr.subgroupSize);
            all_ok = false;
        }
    }

    // Check privateData feature availability for Shape 4.
    VkPhysicalDevicePrivateDataFeatures pd_feats_query{};
    pd_feats_query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES;
    VkPhysicalDeviceFeatures2 f2_query{};
    f2_query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2_query.pNext = &pd_feats_query;
    if (get_feats2) {
        get_feats2(chosen_phys, &f2_query);
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = chosen_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    uint32_t shapes_passed = 0;
    uint32_t broken_checks_passed = 0;

    auto run_device_shape = [&](const char* label,
                                const void* pnext_head,
                                bool run_req32_req64,
                                bool run_broken_pipes) -> bool {
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = pnext_head;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;

        VkDevice dev = VK_NULL_HANDLE;
        const VkResult dr = create_dev(chosen_phys, &dci, nullptr, &dev);
        if (dr != VK_SUCCESS || dev == VK_NULL_HANDLE) {
            std::fprintf(stderr, "[FIXTURE][%s] vkCreateDevice failed (%d)\n",
                         label, static_cast<int>(dr));
            return false;
        }
        DeviceFns fns{};
        bool ok = LoadDeviceFns(gdpa, dev, fns) &&
                  RunValidComputePipelinesOnDevice(fns, dev, label, run_req32_req64,
                                                   run_broken_pipes, expect_wave32,
                                                   broken_checks_passed);
        if (fns.DestroyDevice) {
            fns.DestroyDevice(dev, nullptr);
        }
        return ok;
    };

    // Shape 1: Empty pNext (+ single & mixed-batch broken-promise compute pipeline scenarios).
    if (all_ok) {
        if (run_device_shape("shape1_empty", nullptr, false, true)) {
            shapes_passed++;
        } else {
            all_ok = false;
        }
    }

    // Shape 2: Existing VkPhysicalDeviceVulkan13Features (both {FALSE,FALSE} rewrite & {TRUE,TRUE} idempotent + req32/req64).
    if (all_ok) {
        VkPhysicalDeviceVulkan13Features v13_off{};
        v13_off.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        v13_off.subgroupSizeControl = VK_FALSE;
        v13_off.computeFullSubgroups = VK_FALSE;

        VkPhysicalDeviceVulkan13Features v13_on{};
        v13_on.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        v13_on.subgroupSizeControl = VK_TRUE;
        v13_on.computeFullSubgroups = VK_TRUE;

        if (run_device_shape("shape2a_vk13_false", &v13_off, false, false) &&
            run_device_shape("shape2b_vk13_true_idempotent", &v13_on, true, false)) {
            shapes_passed++;
        } else {
            all_ok = false;
        }
    }

    // Shape 3: Existing VkPhysicalDeviceSubgroupSizeControlFeatures (both {FALSE,FALSE} & {TRUE,TRUE}).
    if (all_ok) {
        VkPhysicalDeviceSubgroupSizeControlFeatures ssc_off{};
        ssc_off.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
        ssc_off.subgroupSizeControl = VK_FALSE;
        ssc_off.computeFullSubgroups = VK_FALSE;

        VkPhysicalDeviceSubgroupSizeControlFeatures ssc_on{};
        ssc_on.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
        ssc_on.subgroupSizeControl = VK_TRUE;
        ssc_on.computeFullSubgroups = VK_TRUE;

        if (run_device_shape("shape3a_ssc_false", &ssc_off, false, false) &&
            run_device_shape("shape3b_ssc_true_idempotent", &ssc_on, false, false)) {
            shapes_passed++;
        } else {
            all_ok = false;
        }
    }

    // Shape 4: Repeatable VkDevicePrivateDataCreateInfo (x2) + SubgroupSizeControlFeatures{FALSE,FALSE}
    //          + unknown-to-layer valid tail (VkPhysicalDeviceMultiviewFeatures).
    if (all_ok) {
        VkPhysicalDeviceMultiviewFeatures unknown_tail{};
        unknown_tail.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
        unknown_tail.pNext = nullptr;

        VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
        ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
        ssc.pNext = &unknown_tail;
        ssc.subgroupSizeControl = VK_FALSE;
        ssc.computeFullSubgroups = VK_FALSE;

        VkDevicePrivateDataCreateInfo priv2{};
        priv2.sType = VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO;
        priv2.pNext = &ssc;
        priv2.privateDataSlotRequestCount = 2;

        VkDevicePrivateDataCreateInfo priv1{};
        priv1.sType = VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO;
        priv1.pNext = &priv2;
        priv1.privateDataSlotRequestCount = 1;

        VkPhysicalDevicePrivateDataFeatures pd_feat{};
        pd_feat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES;
        pd_feat.pNext = &priv1;
        pd_feat.privateData = pd_feats_query.privateData;

        const void* shape4_head =
            (pd_feats_query.privateData == VK_TRUE) ? static_cast<const void*>(&pd_feat)
                                                    : static_cast<const void*>(&priv1);
        if (run_device_shape("shape4_repeatable_privdata_unknown_tail", shape4_head, false, false)) {
            shapes_passed++;
        } else {
            all_ok = false;
        }
    }

    // Broken-Promise Scenario 1 (vkCreateDevice):
    // Valid Vulkan 1.1 core struct UNKNOWN to our layer (VkPhysicalDeviceMultiviewFeatures)
    // placed BEFORE target VkPhysicalDeviceSubgroupSizeControlFeatures{FALSE, FALSE}.
    // 100% VUID-legal to upstream & downstream Validation, triggers FATAL_PROMISE_BROKEN
    // returning VK_ERROR_INITIALIZATION_FAILED (never crashes host)!
    if (all_ok && expect_wave32) {
        VkPhysicalDeviceSubgroupSizeControlFeatures ssc{};
        ssc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES;
        ssc.pNext = nullptr;
        ssc.subgroupSizeControl = VK_FALSE;
        ssc.computeFullSubgroups = VK_FALSE;

        VkPhysicalDeviceMultiviewFeatures unknown_prefix{};
        unknown_prefix.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
        unknown_prefix.pNext = &ssc;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = &unknown_prefix;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;

        VkDevice bad_dev = VK_NULL_HANDLE;
        const VkResult dr = create_dev(chosen_phys, &dci, nullptr, &bad_dev);
        if (dr != VK_ERROR_INITIALIZATION_FAILED || bad_dev != VK_NULL_HANDLE) {
            std::fprintf(stderr,
                         "[FIXTURE][broken_create_device] expected VK_ERROR_INITIALIZATION_FAILED, got %d dev=%p\n",
                         static_cast<int>(dr), static_cast<void*>(bad_dev));
            all_ok = false;
            if (bad_dev) {
                auto ddev = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(bad_dev, "vkDestroyDevice"));
                if (ddev) ddev(bad_dev, nullptr);
            }
        } else {
            broken_checks_passed++;
        }
    }

    // Verify diagnostic marker file contents if configured in Wave32 mode.
    bool marker_verified = !expect_wave32 || marker_file.empty();
    if (all_ok && expect_wave32 && !marker_file.empty()) {
        const std::string content = ReadFileText(marker_file);
        const bool has_fatal = content.find("FATAL_PROMISE_BROKEN") != std::string::npos;
        const bool has_dev = content.find("stage=vkCreateDevice") != std::string::npos;
        const bool has_pipe = content.find("stage=vkCreateComputePipelines") != std::string::npos;
        if (has_fatal && has_dev && has_pipe) {
            marker_verified = true;
        } else {
            std::fprintf(stderr, "[FIXTURE] marker file verification failed (%s)\n",
                         marker_file.c_str());
            all_ok = false;
        }
    }

    if (messenger && destroy_dbg) {
        destroy_dbg(instance, messenger, nullptr);
    }
    destroy_inst(instance, nullptr);

    // Bonus check (Wave32 mode): Vulkan 1.2 app instance on 1.4 GPU -> effective_api 1.2 < 1.3
    // verifies automatic VK_EXT_subgroup_size_control extension injection with 0 VUID errors!
    bool vk12_ok = true;
    if (all_ok && expect_wave32) {
        VkApplicationInfo app12{};
        app12.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app12.pApplicationName = "rdna4_phase1_fixture_vk12";
        app12.apiVersion = VK_API_VERSION_1_2;

        VkInstanceCreateInfo ci12{};
        ci12.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci12.pApplicationInfo = &app12;
        ci12.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
        ci12.ppEnabledExtensionNames = enabled_exts.empty() ? nullptr : enabled_exts.data();
        if (has_debug_utils) ci12.pNext = &dbg_ci;

        VkInstance inst12 = VK_NULL_HANDLE;
        if (create_inst(&ci12, nullptr, &inst12) == VK_SUCCESS && inst12) {
            auto d_inst12 = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst12, "vkDestroyInstance"));
            VkDebugUtilsMessengerEXT dbg12 = VK_NULL_HANDLE;
            PFN_vkDestroyDebugUtilsMessengerEXT d_dbg12 = nullptr;
            if (has_debug_utils) {
                auto c_dbg12 = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                    gipa(inst12, "vkCreateDebugUtilsMessengerEXT"));
                d_dbg12 = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                    gipa(inst12, "vkDestroyDebugUtilsMessengerEXT"));
                if (c_dbg12 && d_dbg12) {
                    (void)c_dbg12(inst12, &dbg_ci, nullptr, &dbg12);
                }
            }
            auto e_phys12 = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
                gipa(inst12, "vkEnumeratePhysicalDevices"));
            auto g_props12 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                gipa(inst12, "vkGetPhysicalDeviceProperties"));
            auto g_props2_12 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                gipa(inst12, "vkGetPhysicalDeviceProperties2"));
            auto g_qf12 = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
                gipa(inst12, "vkGetPhysicalDeviceQueueFamilyProperties"));
            auto c_dev12 = reinterpret_cast<PFN_vkCreateDevice>(gipa(inst12, "vkCreateDevice"));
            auto gdpa12 = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(inst12, "vkGetDeviceProcAddr"));

            uint32_t pc12 = 0;
            if (e_phys12(inst12, &pc12, nullptr) == VK_SUCCESS && pc12 > 0) {
                std::vector<VkPhysicalDevice> pds(pc12);
                e_phys12(inst12, &pc12, pds.data());
                VkPhysicalDevice pd12 = pds[0];
                uint32_t qf12 = UINT32_MAX;
                for (VkPhysicalDevice pd : pds) {
                    VkPhysicalDeviceProperties p{};
                    g_props12(pd, &p);
                    uint32_t qc = 0;
                    g_qf12(pd, &qc, nullptr);
                    std::vector<VkQueueFamilyProperties> qp(qc);
                    g_qf12(pd, &qc, qp.data());
                    for (uint32_t q = 0; q < qc; ++q) {
                        if (qp[q].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                            if (qf12 == UINT32_MAX ||
                                p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                                pd12 = pd;
                                qf12 = q;
                                break;
                            }
                        }
                    }
                }
                if (qf12 != UINT32_MAX) {
                    VkPhysicalDeviceVulkan11Properties v11_12{};
                    v11_12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
                    VkPhysicalDeviceSubgroupProperties sg_12{};
                    sg_12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
                    sg_12.pNext = &v11_12;
                    VkPhysicalDeviceProperties2 p2_12{};
                    p2_12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                    p2_12.pNext = &sg_12;
                    g_props2_12(pd12, &p2_12);
                    if (sg_12.subgroupSize != 32u || v11_12.subgroupSize != 32u) {
                        std::fprintf(stderr, "[FIXTURE][vk12] expected sg=32, got %u/%u\n",
                                     sg_12.subgroupSize, v11_12.subgroupSize);
                        vk12_ok = false;
                    }
                    if (vk12_ok) {
                        VkDeviceQueueCreateInfo qci12{};
                        qci12.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
                        qci12.queueFamilyIndex = qf12;
                        qci12.queueCount = 1;
                        qci12.pQueuePriorities = &prio;

                        VkDeviceCreateInfo dci12{};
                        dci12.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
                        dci12.queueCreateInfoCount = 1;
                        dci12.pQueueCreateInfos = &qci12;

                        VkDevice dev12 = VK_NULL_HANDLE;
                        VkResult r12 = c_dev12(pd12, &dci12, nullptr, &dev12);
                        if (r12 != VK_SUCCESS || !dev12) {
                            std::fprintf(stderr, "[FIXTURE][vk12] vkCreateDevice failed (%d)\n",
                                         static_cast<int>(r12));
                            vk12_ok = false;
                        } else {
                            DeviceFns f12{};
                            uint32_t dummy_bp = 0;
                            vk12_ok = LoadDeviceFns(gdpa12, dev12, f12) &&
                                      RunValidComputePipelinesOnDevice(f12, dev12, "vk12_ext_inject",
                                                                       false, false, true, dummy_bp);
                            if (f12.DestroyDevice) f12.DestroyDevice(dev12, nullptr);
                        }
                    }
                }
            }
            if (dbg12 && d_dbg12) {
                d_dbg12(inst12, dbg12, nullptr);
            }
            d_inst12(inst12, nullptr);
        } else {
            vk12_ok = false;
        }
        if (!vk12_ok) all_ok = false;
    }

    FreeLibrary(vk_dll);

    const uint32_t errs = g_validation_errors.load();
    const uint32_t gen_errs = g_general_errors.load();
    const uint32_t warns = g_validation_warnings.load();
    std::printf(
        "PHASE1_FIXTURE_RESULT mode=%s devices=%u sg_props=%u vk11_props=%u shapes_passed=%u/4 "
        "broken_promise_checks=%u marker_verified=%d vk12_ext_ok=%d "
        "validation_errors=%u general_errors=%u validation_warnings=%u\n",
        expect_wave32 ? "wave32" : "passthrough",
        phys_count,
        sg_props.subgroupSize,
        vk11_props.subgroupSize,
        shapes_passed,
        broken_checks_passed,
        marker_verified ? 1 : 0,
        vk12_ok ? 1 : 0,
        errs,
        gen_errs,
        warns);

    const bool expected_bp_ok = !expect_wave32 || (broken_checks_passed == 4u && marker_verified);
    return (all_ok && shapes_passed == 4u && expected_bp_ok && errs == 0) ? 0 : 10;
}
