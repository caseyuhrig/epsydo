#pragma once

// Filament's own header with this name is missing from its SDK, but backend/platforms/VulkanPlatform.h needs it.
// The functions are pointers inside Filament that it fills in when it starts Vulkan.

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

namespace bluevk {
extern PFN_vkAllocateMemory vkAllocateMemory;
extern PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements;
extern PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
}  // namespace bluevk
