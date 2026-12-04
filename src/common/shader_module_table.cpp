#include "common/shader_module_table.h"

namespace rdna4 {

uint64_t ComputeFnv1a64(const void* data, size_t size_bytes) noexcept {
    constexpr uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr uint64_t kPrime = 1099511628211ULL;
    uint64_t h = kOffsetBasis;
    if (!data || size_bytes == 0) {
        return h;
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size_bytes; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= kPrime;
    }
    return h;
}

uint64_t ShaderModuleTable::EncodeDevice(VkDevice device) noexcept {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device));
}

uint64_t ShaderModuleTable::EncodeModule(VkShaderModule module) noexcept {
    // Handles both pointer-typed (64-bit) and uint64_t-typed (32-bit) non-dispatchable handles.
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(module));
}

uint64_t ShaderModuleTable::EncodePipeline(VkPipeline pipeline) noexcept {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pipeline));
}

bool ShaderModuleTable::RegisterModuleOnResult(VkResult create_result,
                                               VkDevice device,
                                               VkShaderModule module,
                                               ShaderModuleRecord record) {
    if (create_result != VK_SUCCESS || device == VK_NULL_HANDLE || module == VK_NULL_HANDLE) {
        return false;
    }
    const DeviceObjectKey key{EncodeDevice(device), EncodeModule(module)};
    WriteGuard guard(lock_);
    modules_[key] = std::move(record);
    return true;
}

std::optional<ShaderModuleRecord> ShaderModuleTable::FindModule(VkDevice device,
                                                                VkShaderModule module) const {
    if (device == VK_NULL_HANDLE || module == VK_NULL_HANDLE) {
        return std::nullopt;
    }
    const DeviceObjectKey key{EncodeDevice(device), EncodeModule(module)};
    ReadGuard guard(lock_);
    auto it = modules_.find(key);
    if (it == modules_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool ShaderModuleTable::RemoveModule(VkDevice device, VkShaderModule module) {
    if (device == VK_NULL_HANDLE || module == VK_NULL_HANDLE) {
        return false;
    }
    const DeviceObjectKey key{EncodeDevice(device), EncodeModule(module)};
    WriteGuard guard(lock_);
    return modules_.erase(key) > 0;
}

size_t ShaderModuleTable::RecordComputePipelinesBatch(VkDevice device,
                                                      uint32_t create_info_count,
                                                      const VkPipeline* pipelines,
                                                      const std::vector<PipelineRecord>& records) {
    if (device == VK_NULL_HANDLE || !pipelines || create_info_count == 0) {
        return 0;
    }
    const uint64_t dev_key = EncodeDevice(device);
    size_t recorded = 0;

    WriteGuard guard(lock_);
    for (uint32_t i = 0; i < create_info_count; ++i) {
        if (pipelines[i] == VK_NULL_HANDLE) {
            continue;
        }
        const DeviceObjectKey key{dev_key, EncodePipeline(pipelines[i])};
        if (i < records.size()) {
            pipelines_[key] = records[i];
        } else {
            pipelines_[key] = PipelineRecord{};
        }
        ++recorded;
    }
    return recorded;
}

std::optional<PipelineRecord> ShaderModuleTable::FindPipeline(VkDevice device,
                                                              VkPipeline pipeline) const {
    if (device == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE) {
        return std::nullopt;
    }
    const DeviceObjectKey key{EncodeDevice(device), EncodePipeline(pipeline)};
    ReadGuard guard(lock_);
    auto it = pipelines_.find(key);
    if (it == pipelines_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool ShaderModuleTable::RemovePipeline(VkDevice device, VkPipeline pipeline) {
    if (device == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE) {
        return false;
    }
    const DeviceObjectKey key{EncodeDevice(device), EncodePipeline(pipeline)};
    WriteGuard guard(lock_);
    return pipelines_.erase(key) > 0;
}

size_t ShaderModuleTable::RemoveDevice(VkDevice device) {
    if (device == VK_NULL_HANDLE) {
        return 0;
    }
    const uint64_t dev_key = EncodeDevice(device);
    size_t removed = 0;

    WriteGuard guard(lock_);
    for (auto it = modules_.begin(); it != modules_.end();) {
        if (it->first.device == dev_key) {
            it = modules_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    for (auto it = pipelines_.begin(); it != pipelines_.end();) {
        if (it->first.device == dev_key) {
            it = pipelines_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

size_t ShaderModuleTable::ModuleCount() const {
    ReadGuard guard(lock_);
    return modules_.size();
}

size_t ShaderModuleTable::PipelineCount() const {
    ReadGuard guard(lock_);
    return pipelines_.size();
}

void ShaderModuleTable::Clear() {
    WriteGuard guard(lock_);
    modules_.clear();
    pipelines_.clear();
}

}  // namespace rdna4
