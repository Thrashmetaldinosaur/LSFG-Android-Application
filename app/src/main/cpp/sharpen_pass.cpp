#include "sharpen_pass.hpp"
#include "sharpen_pass_spv.hpp"

namespace lsfg_android {

bool SharpenPass::create(const VulkanSession &vk) {
    const auto &fn = vk.fn;
    const auto binding = [](uint32_t at, VkDescriptorType type) {
        return VkDescriptorSetLayoutBinding{at, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    };
    const std::array bindings{binding(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE),
                              binding(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)};
    const VkDescriptorSetLayoutCreateInfo setInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = bindings.size(),
        .pBindings = bindings.data(),
    };
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(float)};
    const uint32_t count = sets_.size();
    const std::array sizes{VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count},
                           VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count}};
    const VkDescriptorPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = count,
        .poolSizeCount = sizes.size(),
        .pPoolSizes = sizes.data(),
    };
    const VkShaderModuleCreateInfo codeInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kSharpenSpv),
        .pCode = kSharpenSpv,
    };
    VkShaderModule code = VK_NULL_HANDLE;
    bool ok = fn.vkCreateDescriptorSetLayout(vk.device, &setInfo, nullptr, &setLayout_) == VK_SUCCESS &&
              fn.vkCreateDescriptorPool(vk.device, &poolInfo, nullptr, &pool_) == VK_SUCCESS &&
              fn.vkCreateShaderModule(vk.device, &codeInfo, nullptr, &code) == VK_SUCCESS;
    if (ok) {
        const VkPipelineLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &setLayout_,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        };
        ok = fn.vkCreatePipelineLayout(vk.device, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    }
    if (ok) {
        std::array<VkDescriptorSetLayout, kCommandRingSize + 1> layouts;
        layouts.fill(setLayout_);
        const VkDescriptorSetAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = pool_,
            .descriptorSetCount = count,
            .pSetLayouts = layouts.data(),
        };
        const VkComputePipelineCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = code,
                .pName = "main",
            },
            .layout = layout_,
        };
        ok = fn.vkAllocateDescriptorSets(vk.device, &allocate, sets_.data()) == VK_SUCCESS &&
             fn.vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_) == VK_SUCCESS;
    }
    if (code != VK_NULL_HANDLE) fn.vkDestroyShaderModule(vk.device, code, nullptr);
    if (!ok) destroy(vk);
    return ok;
}

void SharpenPass::destroy(const VulkanSession &vk) {
    const auto &fn = vk.fn;
    for (const auto &[image, view] : views_) fn.vkDestroyImageView(vk.device, view, nullptr);
    if (pipeline_ != VK_NULL_HANDLE) fn.vkDestroyPipeline(vk.device, pipeline_, nullptr);
    if (layout_ != VK_NULL_HANDLE) fn.vkDestroyPipelineLayout(vk.device, layout_, nullptr);
    if (pool_ != VK_NULL_HANDLE) fn.vkDestroyDescriptorPool(vk.device, pool_, nullptr);
    if (setLayout_ != VK_NULL_HANDLE) fn.vkDestroyDescriptorSetLayout(vk.device, setLayout_, nullptr);
    *this = SharpenPass{};
}

void SharpenPass::forget(const VulkanSession &vk, VkImage image) {
    const auto it = views_.find(image);
    if (it == views_.end()) return;
    vk.fn.vkDestroyImageView(vk.device, it->second, nullptr);
    views_.erase(it);
}

VkImageView SharpenPass::view(const VulkanSession &vk, VkImage image) {
    if (const auto it = views_.find(image); it != views_.end()) return it->second;
    const VkImageViewCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vk.fn.vkCreateImageView(vk.device, &info, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    views_.emplace(image, view);
    return view;
}

bool SharpenPass::record(const VulkanSession &vk, VkCommandBuffer commands, VkImage from,
                         VkImage to, VkExtent2D extent, float amount) {
    const VkDescriptorImageInfo source{VK_NULL_HANDLE, view(vk, from), VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo target{VK_NULL_HANDLE, view(vk, to), VK_IMAGE_LAYOUT_GENERAL};
    if (!ready() || source.imageView == VK_NULL_HANDLE || target.imageView == VK_NULL_HANDLE) return false;
    const VkDescriptorSet set = sets_[next_];
    next_ = (next_ + 1) % sets_.size();
    const auto write = [set](uint32_t at, VkDescriptorType type, const VkDescriptorImageInfo *image) {
        return VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = at,
            .descriptorCount = 1,
            .descriptorType = type,
            .pImageInfo = image,
        };
    };
    const std::array writes{write(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &source),
                            write(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &target)};
    vk.fn.vkUpdateDescriptorSets(vk.device, writes.size(), writes.data(), 0, nullptr);
    vk.fn.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vk.fn.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vk.fn.vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof amount, &amount);
    vk.fn.vkCmdDispatch(commands, (extent.width + 15) / 16, (extent.height + 7) / 8, 1);
    return true;
}

} // namespace lsfg_android
