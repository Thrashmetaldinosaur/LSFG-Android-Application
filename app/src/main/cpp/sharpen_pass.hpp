#pragma once

// Writes a picture into another one of the same size and sharpens it on the way
// (sharpen.comp). It takes the place of the copy to the screen buffer.

#include "android_vk_session.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>

namespace lsfg_android {

class SharpenPass {
public:
    bool ready() const { return pipeline_ != VK_NULL_HANDLE; }
    bool create(const VulkanSession &vk);
    // The GPU must be done with it.
    void destroy(const VulkanSession &vk);
    // Before one of the images used here goes away. The GPU must be done with it.
    void forget(const VulkanSession &vk, VkImage image);

    // `amount` from 0 to 1. Both images must be in the general layout.
    bool record(const VulkanSession &vk, VkCommandBuffer commands, VkImage from, VkImage to,
                VkExtent2D extent, float amount);

private:
    VkImageView view(const VulkanSession &vk, VkImage image);

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    // One more than there can be command buffers in flight.
    std::array<VkDescriptorSet, kCommandRingSize + 1> sets_{};
    size_t next_ = 0;
    std::unordered_map<VkImage, VkImageView> views_;
};

} // namespace lsfg_android
