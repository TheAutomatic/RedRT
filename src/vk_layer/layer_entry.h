#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#include "common/process_guard.h"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan_core.h>

#include <optional>
#include <string>

#if defined(_WIN32)
#define RDNA4_LAYER_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define RDNA4_LAYER_EXPORT __attribute__((visibility("default")))
#else
#define RDNA4_LAYER_EXPORT
#endif

extern "C" {

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct);

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName);

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName);

RDNA4_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_layerGetPhysicalDeviceProcAddr(VkInstance instance, const char* pName);

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties);

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(const char* pLayerName,
                                       uint32_t* pPropertyCount,
                                       VkExtensionProperties* pProperties);

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceLayerProperties(VkPhysicalDevice physicalDevice,
                                 uint32_t* pPropertyCount,
                                 VkLayerProperties* pProperties);

RDNA4_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
                                     const char* pLayerName,
                                     uint32_t* pPropertyCount,
                                     VkExtensionProperties* pProperties);

}  // extern "C"

namespace rdna4 {

struct Wave32Profile;

enum class LayerRuntimeMode {
    kDefaultPassthrough,
    kDisabledPassthrough,
    kAuditReadOnlyPassthrough,
    kExplicitProfileError,
    kActiveProfile,
};

// Test helpers for offline unit tests (all cleared by ResetLayerStateForTests).
void ResetLayerStateForTests() noexcept;
void SetTestProfileOverrideForTests(std::optional<Wave32Profile> profile);
void SetProcessSnapshotOverrideForTests(std::optional<ProcessSnapshot> snapshot);
LayerRuntimeMode QueryRuntimeModeForTests() noexcept;
bool QueryPhysPromisedWave32ForTests(VkInstance instance, VkPhysicalDevice phys) noexcept;
bool QueryDevicePromisedWave32ForTests(VkDevice device) noexcept;
std::string QueryColocatedProfileDirectoryForTests();
std::string QueryActiveProfileIdForTests() noexcept;
std::string QueryPhysResolvedProfileIdForTests(VkInstance instance, VkPhysicalDevice phys) noexcept;
size_t QueryTrackedModuleCountForTests() noexcept;
size_t QueryTrackedPipelineCountForTests() noexcept;

}  // namespace rdna4
