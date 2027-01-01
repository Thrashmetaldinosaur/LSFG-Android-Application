#pragma once

#include <volk.h>

namespace lsfg_android {

struct CreatedDevice {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
};

// The last Vulkan device this library created on the calling thread. This is how we
// find the one framegen made for itself.
CreatedDevice lastCreatedDevice();

} // namespace lsfg_android
