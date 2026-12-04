#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vulkan/vulkan_core.h>

#include "phase2_fixture_shaders.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::atomic<uint32_t> g_validation_errors{0};
std::atomic<uint32_t> g_general_errors{0};
std::atomic<uint32_t> g_validation_warnings{0};
std::atomic<uint32_t> g_syncval_info_seen{0};

std::string GetEnvA(const char* name) {
    char buf[1024] = {};
    DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    if (n == 0 || n >= sizeof(buf)) {
        return {};
    }
    return std::string(buf, n);
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* /*pUserData*/) {
    const char* msg = (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "(null)";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) {
            g_validation_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[P2_FIXTURE][VUID_ERROR] %s\n", msg);
        } else {
            g_general_errors.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[P2_FIXTURE][GENERAL_ERROR] %s\n", msg);
        }
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        g_validation_warnings.fetch_add(1, std::memory_order_relaxed);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
        if (std::strstr(msg, "SYNC") != nullptr || std::strstr(msg, "sync") != nullptr ||
            std::strstr(msg, "Synchronization") != nullptr) {
            g_syncval_info_seen.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[P2_FIXTURE][SYNCVAL_INFO] %s\n", msg);
        }
    }
    return VK_FALSE;
}

struct OutPayload {
    uint32_t sg_size;
    uint32_t num_sg;
    uint32_t ballot_x;
    uint32_t marker;
};

struct DevFns {
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkCreateShaderModule CreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout = nullptr;
    PFN_vkCreatePipelineLayout CreatePipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout = nullptr;
    PFN_vkCreatePipelineCache CreatePipelineCache = nullptr;
    PFN_vkDestroyPipelineCache DestroyPipelineCache = nullptr;
    PFN_vkCreateComputePipelines CreateComputePipelines = nullptr;
    PFN_vkDestroyPipeline DestroyPipeline = nullptr;
    PFN_vkCreateDescriptorPool CreateDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets = nullptr;
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkMapMemory MapMemory = nullptr;
    PFN_vkUnmapMemory UnmapMemory = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkCmdBindPipeline CmdBindPipeline = nullptr;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets = nullptr;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdDispatch CmdDispatch = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
};

#define LOAD_DEV_FN(dst, name)                                                           \
    do {                                                                                 \
        dst = reinterpret_cast<decltype(dst)>(gdpa(dev, name));                          \
        if (!dst) {                                                                      \
            std::fprintf(stderr, "[P2_FIXTURE] Missing device proc: %s\n", name);        \
            return false;                                                                \
        }                                                                                \
    } while (0)

bool LoadDevFns(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev, DevFns& f) {
    LOAD_DEV_FN(f.DestroyDevice, "vkDestroyDevice");
    LOAD_DEV_FN(f.GetDeviceQueue, "vkGetDeviceQueue");
    LOAD_DEV_FN(f.CreateShaderModule, "vkCreateShaderModule");
    LOAD_DEV_FN(f.DestroyShaderModule, "vkDestroyShaderModule");
    LOAD_DEV_FN(f.CreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    LOAD_DEV_FN(f.DestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    LOAD_DEV_FN(f.CreatePipelineLayout, "vkCreatePipelineLayout");
    LOAD_DEV_FN(f.DestroyPipelineLayout, "vkDestroyPipelineLayout");
    LOAD_DEV_FN(f.CreatePipelineCache, "vkCreatePipelineCache");
    LOAD_DEV_FN(f.DestroyPipelineCache, "vkDestroyPipelineCache");
    LOAD_DEV_FN(f.CreateComputePipelines, "vkCreateComputePipelines");
    LOAD_DEV_FN(f.DestroyPipeline, "vkDestroyPipeline");
    LOAD_DEV_FN(f.CreateDescriptorPool, "vkCreateDescriptorPool");
    LOAD_DEV_FN(f.DestroyDescriptorPool, "vkDestroyDescriptorPool");
    LOAD_DEV_FN(f.AllocateDescriptorSets, "vkAllocateDescriptorSets");
    LOAD_DEV_FN(f.UpdateDescriptorSets, "vkUpdateDescriptorSets");
    LOAD_DEV_FN(f.CreateBuffer, "vkCreateBuffer");
    LOAD_DEV_FN(f.DestroyBuffer, "vkDestroyBuffer");
    LOAD_DEV_FN(f.GetBufferMemoryRequirements, "vkGetBufferMemoryRequirements");
    LOAD_DEV_FN(f.AllocateMemory, "vkAllocateMemory");
    LOAD_DEV_FN(f.FreeMemory, "vkFreeMemory");
    LOAD_DEV_FN(f.BindBufferMemory, "vkBindBufferMemory");
    LOAD_DEV_FN(f.MapMemory, "vkMapMemory");
    LOAD_DEV_FN(f.UnmapMemory, "vkUnmapMemory");
    LOAD_DEV_FN(f.CreateCommandPool, "vkCreateCommandPool");
    LOAD_DEV_FN(f.DestroyCommandPool, "vkDestroyCommandPool");
    LOAD_DEV_FN(f.AllocateCommandBuffers, "vkAllocateCommandBuffers");
    LOAD_DEV_FN(f.ResetCommandBuffer, "vkResetCommandBuffer");
    LOAD_DEV_FN(f.BeginCommandBuffer, "vkBeginCommandBuffer");
    LOAD_DEV_FN(f.EndCommandBuffer, "vkEndCommandBuffer");
    LOAD_DEV_FN(f.CmdBindPipeline, "vkCmdBindPipeline");
    LOAD_DEV_FN(f.CmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    LOAD_DEV_FN(f.CmdPipelineBarrier, "vkCmdPipelineBarrier");
    LOAD_DEV_FN(f.CmdDispatch, "vkCmdDispatch");
    LOAD_DEV_FN(f.CreateFence, "vkCreateFence");
    LOAD_DEV_FN(f.DestroyFence, "vkDestroyFence");
    LOAD_DEV_FN(f.ResetFences, "vkResetFences");
    LOAD_DEV_FN(f.WaitForFences, "vkWaitForFences");
    LOAD_DEV_FN(f.QueueSubmit, "vkQueueSubmit");
    LOAD_DEV_FN(f.DeviceWaitIdle, "vkDeviceWaitIdle");
    return true;
}

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& mem_props,
                        uint32_t type_bits,
                        VkMemoryPropertyFlags required_flags) {
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0 &&
            (mem_props.memoryTypes[i].propertyFlags & required_flags) == required_flags) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool CreateModule(const DevFns& f,
                  VkDevice dev,
                  const uint32_t* words,
                  size_t bytes,
                  VkShaderModule* out_mod) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode = words;
    return f.CreateShaderModule(dev, &ci, nullptr, out_mod) == VK_SUCCESS &&
           *out_mod != VK_NULL_HANDLE;
}

// Clones kCollisionNeg32x32BallotSpv and replaces its unique marker literal 0x22220002u with a
// per-run PID-derived constant so AMDVLK persistent disk shader cache NEVER false-hits the
// VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT slot.
std::vector<uint32_t> BuildUniqueUncachedSpv() {
    const size_t n = sizeof(rdna4_p2_shaders::kCollisionNeg32x32BallotSpv) / sizeof(uint32_t);
    std::vector<uint32_t> copy(rdna4_p2_shaders::kCollisionNeg32x32BallotSpv,
                               rdna4_p2_shaders::kCollisionNeg32x32BallotSpv + n);
    const uint32_t unique_marker =
        0x55000000u |
        ((static_cast<uint32_t>(GetCurrentProcessId()) ^ static_cast<uint32_t>(GetTickCount())) &
         0x00FFFFFFu);
    for (uint32_t& w : copy) {
        if (w == 0x22220002u) {
            w = unique_marker;
            break;
        }
    }
    return copy;
}

struct ComputeRunner {
    DevFns f;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkDescriptorSet dset = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkCommandPool cpool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;

    bool Init(const DevFns& fns,
              VkDevice device,
              uint32_t qfam,
              const VkPhysicalDeviceMemoryProperties& mem_props) {
        f = fns;
        dev = device;
        f.GetDeviceQueue(dev, qfam, 0, &queue);

        VkDescriptorSetLayoutBinding bind{};
        bind.binding = 0;
        bind.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bind.descriptorCount = 1;
        bind.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo dsl_ci{};
        dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dsl_ci.bindingCount = 1;
        dsl_ci.pBindings = &bind;
        if (f.CreateDescriptorSetLayout(dev, &dsl_ci, nullptr, &dsl) != VK_SUCCESS) return false;

        VkPipelineLayoutCreateInfo pl_ci{};
        pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pl_ci.setLayoutCount = 1;
        pl_ci.pSetLayouts = &dsl;
        if (f.CreatePipelineLayout(dev, &pl_ci, nullptr, &pl) != VK_SUCCESS) return false;

        VkBufferCreateInfo buf_ci{};
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size = sizeof(OutPayload);
        buf_ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        buf_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (f.CreateBuffer(dev, &buf_ci, nullptr, &buf) != VK_SUCCESS) return false;

        VkMemoryRequirements req{};
        f.GetBufferMemoryRequirements(dev, buf, &req);
        const uint32_t mem_idx = FindMemoryType(
            mem_props, req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mem_idx == UINT32_MAX) return false;

        VkMemoryAllocateInfo alloc_ci{};
        alloc_ci.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc_ci.allocationSize = req.size;
        alloc_ci.memoryTypeIndex = mem_idx;
        if (f.AllocateMemory(dev, &alloc_ci, nullptr, &mem) != VK_SUCCESS) return false;
        if (f.BindBufferMemory(dev, buf, mem, 0) != VK_SUCCESS) return false;
        if (f.MapMemory(dev, mem, 0, sizeof(OutPayload), 0, &mapped) != VK_SUCCESS) return false;

        VkDescriptorPoolSize pool_sz{};
        pool_sz.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        pool_sz.descriptorCount = 1;
        VkDescriptorPoolCreateInfo dp_ci{};
        dp_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dp_ci.maxSets = 1;
        dp_ci.poolSizeCount = 1;
        dp_ci.pPoolSizes = &pool_sz;
        if (f.CreateDescriptorPool(dev, &dp_ci, nullptr, &dpool) != VK_SUCCESS) return false;

        VkDescriptorSetAllocateInfo ds_ai{};
        ds_ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ds_ai.descriptorPool = dpool;
        ds_ai.descriptorSetCount = 1;
        ds_ai.pSetLayouts = &dsl;
        if (f.AllocateDescriptorSets(dev, &ds_ai, &dset) != VK_SUCCESS) return false;

        VkDescriptorBufferInfo dbi{};
        dbi.buffer = buf;
        dbi.offset = 0;
        dbi.range = sizeof(OutPayload);
        VkWriteDescriptorSet wds{};
        wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds.dstSet = dset;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wds.pBufferInfo = &dbi;
        f.UpdateDescriptorSets(dev, 1, &wds, 0, nullptr);

        VkCommandPoolCreateInfo cp_ci{};
        cp_ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cp_ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cp_ci.queueFamilyIndex = qfam;
        if (f.CreateCommandPool(dev, &cp_ci, nullptr, &cpool) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cb_ai{};
        cb_ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cb_ai.commandPool = cpool;
        cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cb_ai.commandBufferCount = 1;
        if (f.AllocateCommandBuffers(dev, &cb_ai, &cmd) != VK_SUCCESS) return false;

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (f.CreateFence(dev, &fci, nullptr, &fence) != VK_SUCCESS) return false;
        return true;
    }

    bool DispatchAndReadback(VkPipeline pipe, OutPayload& out) {
        OutPayload sentinel{0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu};
        std::memcpy(mapped, &sentinel, sizeof(OutPayload));

        if (f.ResetFences(dev, 1, &fence) != VK_SUCCESS) return false;
        if (f.ResetCommandBuffer(cmd, 0) != VK_SUCCESS) return false;

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (f.BeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;

        // SyncVal-clean HOST_WRITE -> SHADER_WRITE barrier before dispatch.
        VkBufferMemoryBarrier pre{};
        pre.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        pre.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        pre.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre.buffer = buf;
        pre.offset = 0;
        pre.size = sizeof(OutPayload);
        f.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 1, &pre, 0, nullptr);

        f.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        f.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &dset, 0, nullptr);
        f.CmdDispatch(cmd, 1, 1, 1);

        // SyncVal-clean SHADER_WRITE -> HOST_READ barrier after dispatch.
        VkBufferMemoryBarrier post{};
        post.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        post.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        post.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.buffer = buf;
        post.offset = 0;
        post.size = sizeof(OutPayload);
        f.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &post, 0, nullptr);

        if (f.EndCommandBuffer(cmd) != VK_SUCCESS) return false;

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (f.QueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) return false;
        if (f.WaitForFences(dev, 1, &fence, VK_TRUE, 10000000000ULL) != VK_SUCCESS) return false;

        std::memcpy(&out, mapped, sizeof(OutPayload));
        return true;
    }

    void Cleanup() {
        if (!dev) return;
        f.DeviceWaitIdle(dev);
        if (fence) f.DestroyFence(dev, fence, nullptr);
        if (cpool) f.DestroyCommandPool(dev, cpool, nullptr);
        if (dpool) f.DestroyDescriptorPool(dev, dpool, nullptr);
        if (mapped) f.UnmapMemory(dev, mem);
        if (buf) f.DestroyBuffer(dev, buf, nullptr);
        if (mem) f.FreeMemory(dev, mem, nullptr);
        if (pl) f.DestroyPipelineLayout(dev, pl, nullptr);
        if (dsl) f.DestroyDescriptorSetLayout(dev, dsl, nullptr);
    }
};

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--print-hashes") == 0) {
            std::printf("POS_TARGET_SHA256=%s\n", rdna4_p2_shaders::kPosTarget32x32BallotSpvSha256);
            std::printf("COLLISION_NEG_SHA256=%s\n", rdna4_p2_shaders::kCollisionNeg32x32BallotSpvSha256);
            std::printf("SPEC_LOCALSIZE_SHA256=%s\n", rdna4_p2_shaders::kSpecLocalSizeBallotSpvSha256);
            std::printf("DUAL_ENTRY_SHA256=%s\n", rdna4_p2_shaders::kDualEntrySpvSha256);
            return 0;
        }
    }

    const std::string expect_mode = []() {
        std::string m = GetEnvA("RDNA4_P2_EXPECT_MODE");
        return m.empty() ? std::string("baseline") : m;
    }();
    const bool expect_wave32_overrides = (expect_mode == "wave32");
    const bool request_syncval = (GetEnvA("RDNA4_P2_ENABLE_SYNCVAL") == "1");

    HMODULE vk_dll = LoadLibraryA("vulkan-1.dll");
    if (!vk_dll) {
        std::fprintf(stderr, "[P2_FIXTURE] Failed to load vulkan-1.dll\n");
        return 2;
    }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(vk_dll, "vkGetInstanceProcAddr")));
    if (!gipa) {
        FreeLibrary(vk_dll);
        return 2;
    }

    auto enum_inst_exts = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    auto create_inst =
        reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!enum_inst_exts || !create_inst) {
        FreeLibrary(vk_dll);
        return 2;
    }

    bool has_debug_utils = false;
    bool has_val_features = false;
    uint32_t ext_count = 0;
    if (enum_inst_exts(nullptr, &ext_count, nullptr) == VK_SUCCESS && ext_count > 0) {
        std::vector<VkExtensionProperties> exts(ext_count);
        if (enum_inst_exts(nullptr, &ext_count, exts.data()) == VK_SUCCESS) {
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) {
                    has_debug_utils = true;
                }
                if (std::strcmp(e.extensionName, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME) == 0) {
                    has_val_features = true;
                }
            }
        }
    }
    // Also query VK_LAYER_KHRONOS_validation extensions in case VK_EXT_validation_features is layer-provided.
    if (request_syncval && !has_val_features) {
        uint32_t vext_count = 0;
        if (enum_inst_exts("VK_LAYER_KHRONOS_validation", &vext_count, nullptr) == VK_SUCCESS &&
            vext_count > 0) {
            std::vector<VkExtensionProperties> vexts(vext_count);
            if (enum_inst_exts("VK_LAYER_KHRONOS_validation", &vext_count, vexts.data()) ==
                VK_SUCCESS) {
                for (const auto& e : vexts) {
                    if (std::strcmp(e.extensionName, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME) == 0) {
                        has_val_features = true;
                    }
                }
            }
        }
    }

    std::vector<const char*> enabled_exts;
    if (has_debug_utils) enabled_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    const bool syncval_ext_active = request_syncval && has_val_features;
    if (syncval_ext_active) enabled_exts.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "rdna4_phase2_fixture";
    app_info.applicationVersion = VK_MAKE_API_VERSION(0, 0, 2, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT dbg_ci{};
    dbg_ci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    dbg_ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
    dbg_ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dbg_ci.pfnUserCallback = &DebugCallback;

    VkValidationFeatureEnableEXT enabled_val_feats[] = {
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT,
    };
    VkValidationFeaturesEXT val_feats{};
    val_feats.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    val_feats.enabledValidationFeatureCount = 1;
    val_feats.pEnabledValidationFeatures = enabled_val_feats;

    const void* inst_pnext = nullptr;
    if (has_debug_utils) {
        inst_pnext = &dbg_ci;
    }
    if (syncval_ext_active) {
        val_feats.pNext = inst_pnext;
        inst_pnext = &val_feats;
    }

    VkInstanceCreateInfo inst_ci{};
    inst_ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_ci.pNext = inst_pnext;
    inst_ci.pApplicationInfo = &app_info;
    inst_ci.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    inst_ci.ppEnabledExtensionNames = enabled_exts.empty() ? nullptr : enabled_exts.data();

    VkInstance instance = VK_NULL_HANDLE;
    if (create_inst(&inst_ci, nullptr, &instance) != VK_SUCCESS || !instance) {
        std::fprintf(stderr, "[P2_FIXTURE] vkCreateInstance failed\n");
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
    auto get_mem_props = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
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
        if (create_dbg && destroy_dbg) {
            (void)create_dbg(instance, &dbg_ci, nullptr, &messenger);
        }
    }

    uint32_t phys_count = 0;
    enum_phys(instance, &phys_count, nullptr);
    if (phys_count == 0) {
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
        uint32_t qc = 0;
        get_qfams(pd, &qc, nullptr);
        std::vector<VkQueueFamilyProperties> qp(qc);
        get_qfams(pd, &qc, qp.data());
        for (uint32_t q = 0; q < qc; ++q) {
            if (qp[q].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                if (chosen_qfam == UINT32_MAX ||
                    p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                    chosen_phys = pd;
                    chosen_qfam = q;
                    break;
                }
            }
        }
    }

    // 1. Verify subgroupSize remains TRUE hardware 64 (external TOML default report_subgroup_size_32=false).
    VkPhysicalDeviceVulkan11Properties vk11_props{};
    vk11_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
    VkPhysicalDeviceSubgroupProperties sg_props{};
    sg_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    sg_props.pNext = &vk11_props;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &sg_props;
    get_props2(chosen_phys, &p2);

    bool all_ok = true;
    if (sg_props.subgroupSize != 64u || vk11_props.subgroupSize != 64u) {
        std::fprintf(stderr, "[P2_FIXTURE] Expected true sg_props=64 vk11=64, got %u/%u\n",
                     sg_props.subgroupSize, vk11_props.subgroupSize);
        all_ok = false;
    }

    VkPhysicalDeviceMemoryProperties mem_props{};
    get_mem_props(chosen_phys, &mem_props);

    // 2. Create primary logical device WITHOUT app-enabled subgroupSizeControl (verifies layer injects it
    //    cleanly under Phase 2 external TOML profile, and leaves untouched under baseline/audit/bad_toml).
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = chosen_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceVulkan13Features v13_primary{};
    v13_primary.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    v13_primary.pipelineCreationCacheControl = VK_TRUE;
    v13_primary.maintenance4 = VK_TRUE;
    v13_primary.subgroupSizeControl = VK_FALSE;
    v13_primary.computeFullSubgroups = VK_FALSE;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &v13_primary;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    if (create_dev(chosen_phys, &dci, nullptr, &dev) != VK_SUCCESS || !dev) {
        std::fprintf(stderr, "[P2_FIXTURE] Primary vkCreateDevice failed\n");
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 5;
    }

    DevFns f{};
    ComputeRunner runner;
    if (!LoadDevFns(gdpa, dev, f) || !runner.Init(f, dev, chosen_qfam, mem_props)) {
        std::fprintf(stderr, "[P2_FIXTURE] ComputeRunner init failed\n");
        runner.Cleanup();
        if (f.DestroyDevice) f.DestroyDevice(dev, nullptr);
        if (messenger && destroy_dbg) destroy_dbg(instance, messenger, nullptr);
        destroy_inst(instance, nullptr);
        FreeLibrary(vk_dll);
        return 6;
    }

    VkShaderModule sm_pos = VK_NULL_HANDLE;
    VkShaderModule sm_coll = VK_NULL_HANDLE;
    VkShaderModule sm_spec = VK_NULL_HANDLE;
    VkShaderModule sm_dual = VK_NULL_HANDLE;
    all_ok &= CreateModule(f, dev, rdna4_p2_shaders::kPosTarget32x32BallotSpv,
                           sizeof(rdna4_p2_shaders::kPosTarget32x32BallotSpv), &sm_pos);
    all_ok &= CreateModule(f, dev, rdna4_p2_shaders::kCollisionNeg32x32BallotSpv,
                           sizeof(rdna4_p2_shaders::kCollisionNeg32x32BallotSpv), &sm_coll);
    all_ok &= CreateModule(f, dev, rdna4_p2_shaders::kSpecLocalSizeBallotSpv,
                           sizeof(rdna4_p2_shaders::kSpecLocalSizeBallotSpv), &sm_spec);
    all_ok &= CreateModule(f, dev, rdna4_p2_shaders::kDualEntrySpv,
                           sizeof(rdna4_p2_shaders::kDualEntrySpv), &sm_dual);

    OutPayload out_pos{}, out_coll{}, out_dual_w32{}, out_dual_w64{}, out_spec64{}, out_spec128{};
    bool partial_ok = false;
    bool early_ret_ok = false;

    if (all_ok) {
        // Build 6 pipelines in ONE mixed batch:
        // [0] pos_target 32x32+Ballot (Wave32 target)
        // [1] collision_neg 32x32+Ballot (different SHA-256 -> MUST stay Wave64!)
        // [2] dual_entry "entry_wave32" (Wave32 target)
        // [3] dual_entry "entry_wave64" (same module, different entry -> MUST stay Wave64!)
        // [4] spec_localsize SpecId0=64 (Wave32 target)
        // [5] spec_localsize SpecId0=128 (same module + entry, different spec -> MUST stay Wave64!)
        uint32_t spec_val_64 = 64u;
        VkSpecializationMapEntry me64{0, 0, sizeof(uint32_t)};
        VkSpecializationInfo si64{1, &me64, sizeof(uint32_t), &spec_val_64};

        uint32_t spec_val_128 = 128u;
        VkSpecializationMapEntry me128{0, 0, sizeof(uint32_t)};
        VkSpecializationInfo si128{1, &me128, sizeof(uint32_t), &spec_val_128};

        VkComputePipelineCreateInfo batch[6] = {};
        for (int i = 0; i < 6; ++i) {
            batch[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            batch[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            batch[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            batch[i].layout = runner.pl;
        }
        batch[0].stage.module = sm_pos;
        batch[0].stage.pName = "main";

        batch[1].stage.module = sm_coll;
        batch[1].stage.pName = "main";

        batch[2].stage.module = sm_dual;
        batch[2].stage.pName = "entry_wave32";

        batch[3].stage.module = sm_dual;
        batch[3].stage.pName = "entry_wave64";

        batch[4].stage.module = sm_spec;
        batch[4].stage.pName = "main";
        batch[4].stage.pSpecializationInfo = &si64;

        batch[5].stage.module = sm_spec;
        batch[5].stage.pName = "main";
        batch[5].stage.pSpecializationInfo = &si128;

        VkPipeline pipes[6] = {};
        const VkResult r = f.CreateComputePipelines(dev, VK_NULL_HANDLE, 6, batch, nullptr, pipes);
        if (r != VK_SUCCESS) {
            std::fprintf(stderr, "[P2_FIXTURE] 6-slot batch CreateComputePipelines failed (%d)\n",
                         static_cast<int>(r));
            all_ok = false;
        } else {
            all_ok &= runner.DispatchAndReadback(pipes[0], out_pos);
            all_ok &= runner.DispatchAndReadback(pipes[1], out_coll);
            all_ok &= runner.DispatchAndReadback(pipes[2], out_dual_w32);
            all_ok &= runner.DispatchAndReadback(pipes[3], out_dual_w64);
            all_ok &= runner.DispatchAndReadback(pipes[4], out_spec64);
            all_ok &= runner.DispatchAndReadback(pipes[5], out_spec128);
        }
        for (int i = 0; i < 6; ++i) {
            if (pipes[i]) f.DestroyPipeline(dev, pipes[i], nullptr);
        }

        const uint32_t exp_pos_sg = expect_wave32_overrides ? 32u : 64u;
        const uint32_t exp_pos_num_sg = expect_wave32_overrides ? 32u : 16u;
        const uint32_t exp_dual32_sg = expect_wave32_overrides ? 32u : 64u;
        const uint32_t exp_spec64_sg = expect_wave32_overrides ? 32u : 64u;

        if (out_pos.sg_size != exp_pos_sg || out_pos.num_sg != exp_pos_num_sg ||
            out_pos.marker != 0x11110001u || out_pos.ballot_x != 0xFFFFFFFFu) {
            std::fprintf(stderr,
                         "[P2_FIXTURE] pos_target mismatch: got sg=%u num_sg=%u ballot=0x%x marker=0x%x "
                         "(expected sg=%u num_sg=%u)\n",
                         out_pos.sg_size, out_pos.num_sg, out_pos.ballot_x, out_pos.marker,
                         exp_pos_sg, exp_pos_num_sg);
            all_ok = false;
        }
        if (out_coll.sg_size != 64u || out_coll.num_sg != 16u || out_coll.marker != 0x22220002u) {
            std::fprintf(stderr,
                         "[P2_FIXTURE] collision_neg mismatch: got sg=%u num_sg=%u marker=0x%x (expected 64/16)\n",
                         out_coll.sg_size, out_coll.num_sg, out_coll.marker);
            all_ok = false;
        }
        if (out_dual_w32.sg_size != exp_dual32_sg || out_dual_w32.marker != 0x33330001u) {
            std::fprintf(stderr, "[P2_FIXTURE] dual_entry w32 mismatch: sg=%u marker=0x%x (expected %u)\n",
                         out_dual_w32.sg_size, out_dual_w32.marker, exp_dual32_sg);
            all_ok = false;
        }
        if (out_dual_w64.sg_size != 64u || out_dual_w64.marker != 0x33330002u) {
            std::fprintf(stderr, "[P2_FIXTURE] dual_entry w64 mismatch: sg=%u marker=0x%x (expected 64)\n",
                         out_dual_w64.sg_size, out_dual_w64.marker);
            all_ok = false;
        }
        if (out_spec64.sg_size != exp_spec64_sg || out_spec64.marker != 64u) {
            std::fprintf(stderr, "[P2_FIXTURE] spec64 mismatch: sg=%u marker=%u (expected %u/64)\n",
                         out_spec64.sg_size, out_spec64.marker, exp_spec64_sg);
            all_ok = false;
        }
        if (out_spec128.sg_size != 64u || out_spec128.marker != 128u) {
            std::fprintf(stderr, "[P2_FIXTURE] spec128 mismatch: sg=%u marker=%u (expected 64/128)\n",
                         out_spec128.sg_size, out_spec128.marker);
            all_ok = false;
        }

        // 3. Mixed-batch downstream partial success (without EARLY_RETURN) AND
        //    VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT verification on real hardware!
        const auto uncached_words = BuildUniqueUncachedSpv();
        VkShaderModule sm_uncached = VK_NULL_HANDLE;
        if (CreateModule(f, dev, uncached_words.data(), uncached_words.size() * sizeof(uint32_t),
                         &sm_uncached)) {
            VkPipelineCacheCreateInfo pcc_ci{};
            pcc_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
            VkPipelineCache empty_cache = VK_NULL_HANDLE;
            if (f.CreatePipelineCache(dev, &pcc_ci, nullptr, &empty_cache) == VK_SUCCESS) {
                // Batch A: Partial success (slot 1 fails compile-required, slot 2 MUST still succeed!).
                {
                    VkComputePipelineCreateInfo pb[3] = {};
                    for (int i = 0; i < 3; ++i) {
                        pb[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
                        pb[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                        pb[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                        pb[i].stage.pName = "main";
                        pb[i].layout = runner.pl;
                    }
                    pb[0].stage.module = sm_pos;
                    pb[1].stage.module = sm_uncached;
                    pb[1].flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                    pb[2].stage.module = sm_coll;

                    VkPipeline out_p[3] = {};
                    const VkResult pr =
                        f.CreateComputePipelines(dev, empty_cache, 3, pb, nullptr, out_p);
                    if (pr == VK_PIPELINE_COMPILE_REQUIRED &&
                        out_p[0] != VK_NULL_HANDLE &&
                        out_p[1] == VK_NULL_HANDLE &&
                        out_p[2] != VK_NULL_HANDLE) {
                        partial_ok = true;
                    } else {
                        std::fprintf(stderr,
                                     "[P2_FIXTURE] partial-success unexpected res=%d pipes=%p,%p,%p\n",
                                     static_cast<int>(pr),
                                     reinterpret_cast<void*>(out_p[0]),
                                     reinterpret_cast<void*>(out_p[1]),
                                     reinterpret_cast<void*>(out_p[2]));
                    }
                    for (int i = 0; i < 3; ++i) {
                        if (out_p[i]) f.DestroyPipeline(dev, out_p[i], nullptr);
                    }
                }

                // Batch B: EARLY_RETURN_ON_FAILURE_BIT on slot 1 -> slot 0 succeeds, slots 1 & 2 MUST be NULL!
                {
                    VkComputePipelineCreateInfo eb[3] = {};
                    for (int i = 0; i < 3; ++i) {
                        eb[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
                        eb[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                        eb[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                        eb[i].stage.pName = "main";
                        eb[i].layout = runner.pl;
                    }
                    eb[0].stage.module = sm_pos;
                    eb[1].stage.module = sm_uncached;
                    eb[1].flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
                                  VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
                    eb[2].stage.module = sm_coll;

                    VkPipeline out_e[3] = {};
                    const VkResult er =
                        f.CreateComputePipelines(dev, empty_cache, 3, eb, nullptr, out_e);
                    if (er == VK_PIPELINE_COMPILE_REQUIRED &&
                        out_e[0] != VK_NULL_HANDLE &&
                        out_e[1] == VK_NULL_HANDLE &&
                        out_e[2] == VK_NULL_HANDLE) {
                        early_ret_ok = true;
                    } else {
                        std::fprintf(stderr,
                                     "[P2_FIXTURE] early-return unexpected res=%d pipes=%p,%p,%p\n",
                                     static_cast<int>(er),
                                     reinterpret_cast<void*>(out_e[0]),
                                     reinterpret_cast<void*>(out_e[1]),
                                     reinterpret_cast<void*>(out_e[2]));
                    }
                    for (int i = 0; i < 3; ++i) {
                        if (out_e[i]) f.DestroyPipeline(dev, out_e[i], nullptr);
                    }
                }

                f.DestroyPipelineCache(dev, empty_cache, nullptr);
            }
            f.DestroyShaderModule(dev, sm_uncached, nullptr);
        }
        if (!partial_ok || !early_ret_ok) {
            all_ok = false;
        }
    }

    if (sm_dual) f.DestroyShaderModule(dev, sm_dual, nullptr);
    if (sm_spec) f.DestroyShaderModule(dev, sm_spec, nullptr);
    if (sm_coll) f.DestroyShaderModule(dev, sm_coll, nullptr);
    if (sm_pos) f.DestroyShaderModule(dev, sm_pos, nullptr);
    runner.Cleanup();
    f.DestroyDevice(dev, nullptr);

    // 4. Second device (caller enables subgroupSizeControl=TRUE, computeFullSubgroups=TRUE -> tests
    //    idempotent zero-copy AND mixed-batch policy mismatch where caller requests req=64 on target
    //    shader: MUST return VK_SUCCESS, NEVER OOM, and execute req=64 cleanly!).
    bool mixed_policy_ok = false;
    {
        VkPhysicalDeviceVulkan13Features v13_on{};
        v13_on.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        v13_on.subgroupSizeControl = VK_TRUE;
        v13_on.computeFullSubgroups = VK_TRUE;

        VkDeviceCreateInfo dci2{};
        dci2.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci2.pNext = &v13_on;
        dci2.queueCreateInfoCount = 1;
        dci2.pQueueCreateInfos = &qci;

        VkDevice dev2 = VK_NULL_HANDLE;
        if (create_dev(chosen_phys, &dci2, nullptr, &dev2) == VK_SUCCESS && dev2) {
            DevFns f2{};
            ComputeRunner runner2;
            if (LoadDevFns(gdpa, dev2, f2) && runner2.Init(f2, dev2, chosen_qfam, mem_props)) {
                VkShaderModule m_pos2 = VK_NULL_HANDLE;
                VkShaderModule m_col2 = VK_NULL_HANDLE;
                if (CreateModule(f2, dev2, rdna4_p2_shaders::kPosTarget32x32BallotSpv,
                                 sizeof(rdna4_p2_shaders::kPosTarget32x32BallotSpv), &m_pos2) &&
                    CreateModule(f2, dev2, rdna4_p2_shaders::kCollisionNeg32x32BallotSpv,
                                 sizeof(rdna4_p2_shaders::kCollisionNeg32x32BallotSpv), &m_col2)) {
                    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo caller_req64{};
                    caller_req64.sType =
                        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
                    caller_req64.requiredSubgroupSize = 64;

                    VkComputePipelineCreateInfo mb[3] = {};
                    for (int i = 0; i < 3; ++i) {
                        mb[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
                        mb[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                        mb[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                        mb[i].stage.pName = "main";
                        mb[i].layout = runner2.pl;
                    }
                    mb[0].stage.module = m_col2;
                    mb[1].stage.module = m_pos2;
                    mb[2].stage.module = m_pos2;
                    mb[2].stage.pNext = &caller_req64;  // Policy mismatch: caller explicitly asks 64!

                    VkPipeline mp[3] = {};
                    const VkResult mr = f2.CreateComputePipelines(dev2, VK_NULL_HANDLE, 3, mb, nullptr, mp);
                    if (mr == VK_SUCCESS && mp[0] && mp[1] && mp[2]) {
                        OutPayload r0{}, r1{}, r2{};
                        const bool d_ok = runner2.DispatchAndReadback(mp[0], r0) &&
                                          runner2.DispatchAndReadback(mp[1], r1) &&
                                          runner2.DispatchAndReadback(mp[2], r2);
                        const uint32_t exp_r1 = expect_wave32_overrides ? 32u : 64u;
                        if (d_ok && r0.sg_size == 64u && r1.sg_size == exp_r1 && r2.sg_size == 64u) {
                            mixed_policy_ok = true;
                        } else {
                            std::fprintf(stderr,
                                         "[P2_FIXTURE] mixed-policy exec mismatch: r0=%u r1=%u r2=%u\n",
                                         r0.sg_size, r1.sg_size, r2.sg_size);
                        }
                    } else {
                        std::fprintf(stderr, "[P2_FIXTURE] mixed-policy CreateComputePipelines res=%d\n",
                                     static_cast<int>(mr));
                    }
                    for (int i = 0; i < 3; ++i) {
                        if (mp[i]) f2.DestroyPipeline(dev2, mp[i], nullptr);
                    }
                }
                if (m_col2) f2.DestroyShaderModule(dev2, m_col2, nullptr);
                if (m_pos2) f2.DestroyShaderModule(dev2, m_pos2, nullptr);
            }
            runner2.Cleanup();
            f2.DestroyDevice(dev2, nullptr);
        }
    }
    if (!mixed_policy_ok) {
        all_ok = false;
    }

    if (messenger && destroy_dbg) {
        destroy_dbg(instance, messenger, nullptr);
    }
    destroy_inst(instance, nullptr);
    FreeLibrary(vk_dll);

    const uint32_t errs = g_validation_errors.load();
    const uint32_t gen_errs = g_general_errors.load();
    const uint32_t warns = g_validation_warnings.load();

    std::printf(
        "PHASE2_FIXTURE_RESULT mode=%s sg_props=%u vk11_props=%u "
        "pos_sg=%u pos_num_sg=%u coll_sg=%u dual_w32_sg=%u dual_w64_sg=%u "
        "spec64_sg=%u spec128_sg=%u mixed_policy_ok=%d partial_ok=%d early_ret_ok=%d "
        "syncval_ext=%d syncval_info=%u validation_errors=%u general_errors=%u validation_warnings=%u\n",
        expect_mode.c_str(),
        sg_props.subgroupSize,
        vk11_props.subgroupSize,
        out_pos.sg_size,
        out_pos.num_sg,
        out_coll.sg_size,
        out_dual_w32.sg_size,
        out_dual_w64.sg_size,
        out_spec64.sg_size,
        out_spec128.sg_size,
        mixed_policy_ok ? 1 : 0,
        partial_ok ? 1 : 0,
        early_ret_ok ? 1 : 0,
        syncval_ext_active ? 1 : 0,
        g_syncval_info_seen.load(),
        errs,
        gen_errs,
        warns);

    return (all_ok && errs == 0) ? 0 : 10;
}
