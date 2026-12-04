#pragma once

#include <vulkan/vulkan_core.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace rdna4 {

enum class PNextPrefixCopyStatus {
    kEmptyChain,
    kNoTargetPresent,
    kCopiedPrefix,
    kConflictSafePassthrough,
};

struct PNextSizeEntry {
    VkStructureType sType;
    size_t size;
};

struct PNextConflictPair {
    VkStructureType a;
    VkStructureType b;
};

// Returns true for Vulkan structures permitted to appear multiple times in a
// VkDeviceCreateInfo::pNext chain (per VUID-VkDeviceCreateInfo-sType-unique +
// Khronos Loader private structures).
bool IsRepeatablePNextStruct(VkStructureType sType) noexcept;

// Returns byte size for known Vulkan structs safe to shallow-copy in a pNext prefix,
// or 0 if the sType is unknown (must NEVER be copied).
size_t LookupKnownStructSize(VkStructureType sType,
                             const std::vector<PNextSizeEntry>& extra_sizes = {}) noexcept;

// Owns aligned shallow copies of the prefix nodes from a caller's pNext chain.
// Tail nodes after the last copied target remain attached read-only via their
// original pointers without ever being copied or mutated.
class PNextPrefixCopy {
public:
    PNextPrefixCopy() = default;
    PNextPrefixCopy(const PNextPrefixCopy&) = delete;
    PNextPrefixCopy& operator=(const PNextPrefixCopy&) = delete;
    PNextPrefixCopy(PNextPrefixCopy&&) noexcept = default;
    PNextPrefixCopy& operator=(PNextPrefixCopy&&) noexcept = default;

    // Copies nodes [0..last_target_index] if all nodes in that prefix have known
    // sizes and no cycles, conflict pairs, or illegal duplicate sTypes exist.
    // Unknown sType nodes strictly AFTER last_target_index are attached read-only
    // via original pointer. If an unknown sType appears BEFORE a target node, or if
    // a conflict pair / illegal duplicate is detected anywhere in the chain, returns
    // kConflictSafePassthrough so the caller can act per policy (passthrough or broken-promise).
    static PNextPrefixCopyStatus Build(
        const void* original_head,
        const std::vector<VkStructureType>& target_stypes,
        const std::vector<PNextConflictPair>& conflict_pairs,
        PNextPrefixCopy& out_copy,
        const std::vector<PNextSizeEntry>& extra_sizes = {});

    const void* Head() const noexcept { return head_; }
    void* FindMutable(VkStructureType sType) noexcept;
    const void* FindConst(VkStructureType sType) const noexcept;
    size_t CopiedNodeCount() const noexcept { return buffers_.size(); }
    const void* ReadOnlyTailHead() const noexcept { return readonly_tail_; }

private:
    struct AlignedDeleter {
        void operator()(uint8_t* ptr) const noexcept;
    };

    std::vector<std::unique_ptr<uint8_t[], AlignedDeleter>> buffers_;
    const void* head_ = nullptr;
    const void* readonly_tail_ = nullptr;
};

}  // namespace rdna4
