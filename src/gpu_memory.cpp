#include "gpu_memory.h"

#include "logging.h"

#include <backend/platforms/VulkanPlatform.h>
#include <filament/Engine.h>

#include <cstdint>
#include <string>

namespace {

// Set once by useNormalMemoryWhenGpuIsFull(), before Filament's render thread uses them.
PFN_vkAllocateMemory g_allocateMemory = nullptr;
PFN_vkGetImageMemoryRequirements g_getImageMemoryRequirements = nullptr;
VkPhysicalDeviceMemoryProperties g_memory{};

// What the last image on this thread asked for. Filament allocates its memory right after asking.
thread_local VkMemoryRequirements t_image{};

VKAPI_ATTR void VKAPI_CALL getImageMemoryRequirements(
        const VkDevice device, const VkImage image, VkMemoryRequirements* requirements) {
    g_getImageMemoryRequirements(device, image, requirements);
    t_image = *requirements;
}

VKAPI_ATTR VkResult VKAPI_CALL allocateMemory(
        const VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* callbacks,
        VkDeviceMemory* memory) {
    const VkResult result = g_allocateMemory(device, info, callbacks, memory);
    const VkMemoryRequirements image = t_image;
    t_image = {};
    if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY || image.size != info->allocationSize) return result;

    constexpr VkMemoryPropertyFlags kNormalMemory =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t type = 0; type < g_memory.memoryTypeCount; type++) {
        if ((image.memoryTypeBits & (1u << type)) == 0) continue;
        if (g_memory.memoryTypes[type].propertyFlags != kNormalMemory) continue;
        VkMemoryAllocateInfo normal = *info;
        normal.memoryTypeIndex = type;
        if (g_allocateMemory(device, &normal, callbacks, memory) != VK_SUCCESS) continue;

        static bool logged = false;  // Only Filament's render thread gets here.
        if (!logged) {
            logged = true;
            app_log::logInfo("The graphics card has no room for a texture of " + std::to_string(info->allocationSize / 1024) +
                    " KB. Using normal memory for it, and for others like it.");
        }
        return VK_SUCCESS;
    }
    return result;
}

}  // namespace

void useNormalMemoryWhenGpuIsFull(filament::Engine& engine) {
    if (g_allocateMemory != nullptr || engine.getBackend() != filament::Engine::Backend::VULKAN) return;
    engine.flushAndWait();  // So the render thread is idle while its functions are swapped.
    const auto* platform = static_cast<const filament::backend::VulkanPlatform*>(engine.getPlatform());
    if (platform == nullptr) return;
    bluevk::vkGetPhysicalDeviceMemoryProperties(platform->getPhysicalDevice(), &g_memory);
    g_getImageMemoryRequirements = bluevk::vkGetImageMemoryRequirements;
    g_allocateMemory = bluevk::vkAllocateMemory;
    bluevk::vkGetImageMemoryRequirements = getImageMemoryRequirements;
    bluevk::vkAllocateMemory = allocateMemory;
}
