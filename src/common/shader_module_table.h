#pragma once

#include "common/rw_lock.h"

#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rdna4 {

struct ShaderModuleRecord {
    size_t code_size_bytes = 0;
    uint64_t code_hash_fnv1a64 = 0;  // Fast lightweight tag for telemetry/unit tests
    std::string debug_tag;
    std::string sha256_hex;            // 64-char lowercase hex SHA-256 of SPIR-V payload
    std::vector<uint32_t> spirv_words; // Owned copy for entry-scoped scanning at pipeline creation
};

struct PipelineRecord {
    uint64_t module_handle = 0;
    std::string entry_point;
    std::string sha256_hex;
    bool wave32_rewritten = false;
    bool caller_honored_wave32 = false;
};

struct DeviceObjectKey {
    uint64_t device = 0;
    uint64_t object = 0;

    bool operator==(const DeviceObjectKey& other) const noexcept {
        return device == other.device && object == other.object;
    }
};

struct DeviceObjectKeyHash {
    size_t operator()(const DeviceObjectKey& k) const noexcept {
        const uint64_t mixed = k.device * 0x9e3779b97f4a7c15ULL ^
                               (k.object + 0x9e3779b97f4a7c15ULL + (k.device << 6) + (k.device >> 2));
        return static_cast<size_t>(mixed);
    }
};

uint64_t ComputeFnv1a64(const void* data, size_t size_bytes) noexcept;

// Thread-safe (VkDevice, VkShaderModule) and (VkDevice, VkPipeline) lifecycle table.
// Prevents cross-device handle collisions and stale entries on destroy/reuse.
class ShaderModuleTable {
public:
    // Registers module ONLY when create_result == VK_SUCCESS and handles are non-null.
    // Returns true if registered.
    bool RegisterModuleOnResult(VkResult create_result,
                                VkDevice device,
                                VkShaderModule module,
                                ShaderModuleRecord record);

    std::optional<ShaderModuleRecord> FindModule(VkDevice device, VkShaderModule module) const;

    bool RemoveModule(VkDevice device, VkShaderModule module);

    // Records batch compute pipeline creation results with partial-success support:
    // skips any VK_NULL_HANDLE output entries even if batch returned non-VK_SUCCESS.
    // Returns number of non-null pipelines recorded.
    size_t RecordComputePipelinesBatch(VkDevice device,
                                       uint32_t create_info_count,
                                       const VkPipeline* pipelines,
                                       const std::vector<PipelineRecord>& records);

    std::optional<PipelineRecord> FindPipeline(VkDevice device, VkPipeline pipeline) const;

    bool RemovePipeline(VkDevice device, VkPipeline pipeline);

    // Removes all modules and pipelines associated with `device` (called on vkDestroyDevice).
    // Returns total number of removed records.
    size_t RemoveDevice(VkDevice device);

    size_t ModuleCount() const;
    size_t PipelineCount() const;
    void Clear();

private:
    static uint64_t EncodeDevice(VkDevice device) noexcept;
    static uint64_t EncodeModule(VkShaderModule module) noexcept;
    static uint64_t EncodePipeline(VkPipeline pipeline) noexcept;

    mutable RwLock lock_;
    std::unordered_map<DeviceObjectKey, ShaderModuleRecord, DeviceObjectKeyHash> modules_;
    std::unordered_map<DeviceObjectKey, PipelineRecord, DeviceObjectKeyHash> pipelines_;
};

}  // namespace rdna4
