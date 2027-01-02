#include "pattern_pass.hpp"

#include "pattern_pass_spv.hpp"

#include "common/exception.hpp"
#include "common/utils.hpp"

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace lsfg_android {

namespace {

namespace Core = LSFG::Core;

// Frames between two looks: until the pattern is well known, and after that.
constexpr int kSoon = 20;
constexpr int kLater = 240;
constexpr int kWellKnown = 10;

void check(VkResult result, const char *what) {
    if (result != VK_SUCCESS) throw LSFG::vulkan_error(result, what);
}

void makeBuffer(VkPhysicalDevice physical, VkDevice device, VkDeviceSize size, VkBufferUsageFlags usage,
                VkMemoryPropertyFlags wanted, VkBuffer &buffer, VkDeviceMemory &memory, void **data) {
    const VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    check(vkCreateBuffer(device, &info, nullptr, &buffer), "Failed to create pattern buffer");
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(device, buffer, &needs);
    VkPhysicalDeviceMemoryProperties types;
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    constexpr VkMemoryPropertyFlags kNeeded =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    std::optional<uint32_t> type;
    for (const auto flags : {kNeeded | wanted, kNeeded}) {
        for (uint32_t i = 0; i < types.memoryTypeCount && !type; ++i) {
            if ((needs.memoryTypeBits & (1u << i)) && (types.memoryTypes[i].propertyFlags & flags) == flags) type = i;
        }
    }
    if (!type) throw LSFG::vulkan_error(VK_ERROR_FEATURE_NOT_PRESENT, "No memory for pattern buffer");
    const VkMemoryAllocateInfo allocation{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = needs.size,
        .memoryTypeIndex = *type,
    };
    check(vkAllocateMemory(device, &allocation, nullptr, &memory), "Failed to allocate pattern buffer");
    check(vkBindBufferMemory(device, buffer, memory, 0), "Failed to bind pattern buffer");
    check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, data), "Failed to map pattern buffer");
}

void barrier(VkCommandBuffer commands, VkPipelineStageFlags2 from, VkAccessFlags2 written,
             VkPipelineStageFlags2 to, VkAccessFlags2 used, Core::Image *target = nullptr) {
    const VkMemoryBarrier2 memory{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = from, .srcAccessMask = written,
        .dstStageMask = to, .dstAccessMask = used,
    };
    VkImageMemoryBarrier2 image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    if (target != nullptr) {
        image.srcStageMask = from;
        image.srcAccessMask = written;
        image.dstStageMask = to;
        image.dstAccessMask = used;
        image.oldLayout = target->getLayout();
        image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        image.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        image.image = target->handle();
        image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        target->setLayout(VK_IMAGE_LAYOUT_GENERAL);
    }
    const VkDependencyInfo info{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &memory,
        .imageMemoryBarrierCount = target != nullptr ? 1u : 0u,
        .pImageMemoryBarriers = &image,
    };
    LSFG::Utils::cmdPipelineBarrier2(commands, &info);
}

// For 0 to 1.
uint16_t toHalf(float f) {
    if (f < 0x1p-14f) return static_cast<uint16_t>(std::lround(std::max(f, 0.0f) * 0x1p24f));
    return static_cast<uint16_t>((std::bit_cast<uint32_t>(f) - (112u << 23) + (1u << 12)) >> 13);
}

// Rows of the curves' texture per phaseX and channel: see pattern_common.glsl.
constexpr int kCurveRows = ScreenPattern::kPhasesY + 2;
constexpr int kBlocks = ScreenPattern::kMaxPhasesX * 3;
constexpr VkDeviceSize kCurvesSize = VkDeviceSize{kBlocks} * kCurveRows * ScreenPattern::kLevels * 2;
constexpr VkDeviceSize kInverseAt = (kCurvesSize + 15) / 16 * 16;
constexpr VkDeviceSize kUploadSize =
    kInverseAt + VkDeviceSize{kBlocks} * ScreenPattern::kPhasesY * ScreenPattern::kValues * 4;

constexpr VkPipelineStageFlags2 kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkAccessFlags2 kRead = VK_ACCESS_2_SHADER_READ_BIT, kWrite = VK_ACCESS_2_SHADER_WRITE_BIT;

} // namespace

PatternFinder::PatternFinder(const Core::Device &device, VkExtent2D extent)
    : device_(device.handle()), extent_(extent) {
    void *data = nullptr;
    makeBuffer(device.getPhysicalDevice(), device_, VkDeviceSize{extent.width} * extent.height * 4,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, buffer_, memory_, &data);
    pixels_ = static_cast<const uint8_t *>(data);
    thread_ = std::thread([this] { run(); });
}

PatternFinder::~PatternFinder() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    thread_.join();
    vkDestroyBuffer(device_, buffer_, nullptr);
    vkFreeMemory(device_, memory_, nullptr);
}

void PatternFinder::run() {
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10);
    PatternLearner learner;
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || state_ == State::Looking; });
        if (stop_) return;
        lock.unlock();
        std::optional<Result> result;
        if (auto pattern = learner.learn(pixels_, static_cast<int>(extent_.width), static_cast<int>(extent_.height))) {
            result = Result{std::move(pattern)};
        } else if (learner.misses() == PatternLearner::kGone) {
            result = Result{};
        }
        lock.lock();
        result_ = std::move(result);
        state_ = State::Done;
    }
}

bool PatternFinder::record(VkCommandBuffer commands, const Core::Image &frame) {
    {
        const std::lock_guard lock(mutex_);
        if (state_ != State::Idle) return false;
    }
    if (--framesToNext_ > 0) return false;
    barrier(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkBufferImageCopy region{
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {extent_.width, extent_.height, 1},
    };
    vkCmdCopyImageToBuffer(commands, frame.handle(), VK_IMAGE_LAYOUT_GENERAL, buffer_, 1, &region);
    barrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    const std::lock_guard lock(mutex_);
    state_ = State::Copying;
    return true;
}

std::optional<PatternFinder::Result> PatternFinder::poll() {
    std::optional<Result> result;
    {
        const std::lock_guard lock(mutex_);
        if (state_ == State::Copying && vkGetFenceStatus(device_, fence_->handle()) == VK_SUCCESS) {
            fence_.reset();
            state_ = State::Looking;
        } else if (state_ == State::Done) {
            result = std::move(result_);
            result_.reset();
            state_ = State::Idle;
            found_ = result && result->pattern ? found_ + 1 : 0;
            framesToNext_ = found_ >= kWellKnown ? kLater : kSoon;
            return result;
        } else {
            return std::nullopt;
        }
    }
    wake_.notify_one();
    return std::nullopt;
}

PatternPass::PatternPass(const Core::Device &device, const std::array<Core::Image, 2> &frames,
                         const std::vector<Core::Image> &outputs)
    : device_(device.handle()), extent_(frames[0].getExtent()), frames_(frames), outputs_(outputs) {
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (auto &image : clean_) image = Core::Image(device, extent_, VK_FORMAT_R8G8B8A8_UNORM, kUsage);
    for (auto &image : tiles_) {
        image = Core::Image(device, {(extent_.width + 7) / 8, (extent_.height + 7) / 8}, VK_FORMAT_R8G8_UNORM, kUsage);
    }
    for (size_t i = 0; i < outputs_.size(); ++i) {
        generated_.emplace_back(device, extent_, VK_FORMAT_R8G8B8A8_UNORM, kUsage);
    }

    const auto setLayout = [&](std::initializer_list<VkDescriptorType> types) {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (const auto type : types) {
            bindings.push_back({static_cast<uint32_t>(bindings.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        const VkDescriptorSetLayoutCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = static_cast<uint32_t>(bindings.size()),
            .pBindings = bindings.data(),
        };
        VkDescriptorSetLayout layout;
        check(vkCreateDescriptorSetLayout(device_, &info, nullptr, &layout), "Failed to create pattern set layout");
        return layout;
    };
    const auto pipelineLayout = [&](const VkDescriptorSetLayout &set) {
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        const VkPipelineLayoutCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1, .pSetLayouts = &set,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
        VkPipelineLayout layout;
        check(vkCreatePipelineLayout(device_, &info, nullptr, &layout), "Failed to create pattern layout");
        return layout;
    };
    constexpr auto kSmooth = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr auto kSampled = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    constexpr auto kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    lookSet_ = setLayout({kSmooth, kSmooth, kStorage, kSmooth, kSampled});
    takeSet_ = setLayout({kSmooth, kSampled, kStorage, kSampled, kSampled});
    putSet_ = setLayout({kSmooth, kSampled, kStorage, kSampled, kSampled, kSampled});
    lookLayout_ = pipelineLayout(lookSet_);
    takeLayout_ = pipelineLayout(takeSet_);
    putLayout_ = pipelineLayout(putSet_);
    look_ = makePipeline(kPatternLookSpv, sizeof(kPatternLookSpv), lookLayout_);
    take_ = makePipeline(kPatternTakeSpv, sizeof(kPatternTakeSpv), takeLayout_);
    put_ = makePipeline(kPatternPutSpv, sizeof(kPatternPutSpv), putLayout_);

    const auto sets = static_cast<uint32_t>(2 * (4 + outputs_.size()));
    const std::array<VkDescriptorPoolSize, 3> sizes{{{kSmooth, 3 * sets}, {kSampled, 4 * sets}, {kStorage, sets}}};
    const VkDescriptorPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = sets,
        .poolSizeCount = static_cast<uint32_t>(sizes.size()),
        .pPoolSizes = sizes.data(),
    };
    check(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool_), "Failed to create pattern descriptors");

    const VkSamplerCreateInfo samplerInfo{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    check(vkCreateSampler(device_, &samplerInfo, nullptr, &sampler_), "Failed to create pattern sampler");
    for (auto &tables : tables_) {
        makeBuffer(device.getPhysicalDevice(), device_, kUploadSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0,
            tables.upload, tables.memory, &tables.data);
        constexpr VkImageUsageFlags kTable = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        tables.curves = Core::Image(device, {ScreenPattern::kLevels, kBlocks * kCurveRows},
            VK_FORMAT_R16_SFLOAT, kTable);
        tables.inverse = Core::Image(device, {ScreenPattern::kValues, kBlocks * ScreenPattern::kPhasesY},
            VK_FORMAT_R16G16_SFLOAT, kTable);
        const auto set = [&](const VkDescriptorSetLayout &layout, std::initializer_list<const Core::Image *> images) {
            const VkDescriptorSetAllocateInfo info{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = pool_, .descriptorSetCount = 1, .pSetLayouts = &layout};
            VkDescriptorSet result;
            check(vkAllocateDescriptorSets(device_, &info, &result), "Failed to allocate pattern descriptors");
            std::vector<VkDescriptorImageInfo> infos;
            for (const auto *image : images) infos.push_back({sampler_, image->getView(), VK_IMAGE_LAYOUT_GENERAL});
            std::vector<VkWriteDescriptorSet> writes;
            for (uint32_t i = 0; i < infos.size(); ++i) {
                const bool smooth = i == 0 || (layout == lookSet_ && (i == 1 || i == 3));
                writes.push_back({
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = result,
                    .dstBinding = i,
                    .descriptorCount = 1,
                    .descriptorType = smooth ? kSmooth : i == 2 ? kStorage : kSampled,
                    .pImageInfo = &infos[i],
                });
            }
            vkUpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
            return result;
        };
        for (size_t i = 0; i < 2; ++i) {
            tables.look[i] = set(lookSet_, {&tables.curves, &frames_[i], &tiles_[i], &frames_[i ^ 1], &tables.inverse});
            tables.take[i] = set(takeSet_, {&tables.curves, &frames_[i], &clean_[i], &tiles_[i], &tables.inverse});
        }
        for (size_t i = 0; i < outputs_.size(); ++i) {
            tables.put.push_back(set(putSet_, {&tables.curves, &generated_[i], &outputs_[i], &tiles_[0], &tiles_[1], &frames_[0]}));
        }
    }
}

PatternPass::~PatternPass() {
    for (auto &tables : tables_) {
        vkDestroyBuffer(device_, tables.upload, nullptr);
        vkFreeMemory(device_, tables.memory, nullptr);
    }
    vkDestroySampler(device_, sampler_, nullptr);
    vkDestroyPipeline(device_, look_, nullptr);
    vkDestroyPipeline(device_, take_, nullptr);
    vkDestroyPipeline(device_, put_, nullptr);
    vkDestroyPipelineLayout(device_, lookLayout_, nullptr);
    vkDestroyPipelineLayout(device_, takeLayout_, nullptr);
    vkDestroyPipelineLayout(device_, putLayout_, nullptr);
    vkDestroyDescriptorSetLayout(device_, lookSet_, nullptr);
    vkDestroyDescriptorSetLayout(device_, takeSet_, nullptr);
    vkDestroyDescriptorSetLayout(device_, putSet_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
}

VkPipeline PatternPass::makePipeline(const uint32_t *code, size_t size, VkPipelineLayout layout) {
    const VkShaderModuleCreateInfo moduleInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
    VkShaderModule module;
    check(vkCreateShaderModule(device_, &moduleInfo, nullptr, &module), "Failed to create pattern shader");
    const VkComputePipelineCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
        },
        .layout = layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
    vkDestroyShaderModule(device_, module, nullptr);
    check(result, "Failed to create pattern pipeline");
    return pipeline;
}

void PatternPass::setPattern(const ScreenPattern &pattern) {
    current_ ^= 1;
    uploaded_ = false;
    push_ = {pattern.periodX, pattern.periodY, pattern.phasesX, 0};
    auto *to = static_cast<uint8_t *>(tables_[current_].data);
    auto *curves = reinterpret_cast<uint16_t *>(to);
    auto *inverse = reinterpret_cast<uint16_t *>(to + kInverseAt);
    for (int block = 0; block < pattern.phasesX * 3; ++block) {
        for (int row = 0; row < kCurveRows; ++row) {
            const int phase = (row - 1 + ScreenPattern::kPhasesY) % ScreenPattern::kPhasesY;
            const float *from = pattern.curve.data() + (phase * pattern.phasesX * 3 + block) * ScreenPattern::kLevels;
            for (int l = 0; l < ScreenPattern::kLevels; ++l) *curves++ = toHalf(from[l]);
        }
        for (int phase = 0; phase < ScreenPattern::kPhasesY; ++phase) {
            const uint32_t *from =
                pattern.inverse.data() + (phase * pattern.phasesX * 3 + block) * ScreenPattern::kValues;
            for (int v = 0; v < ScreenPattern::kValues; ++v) {
                *inverse++ = toHalf(static_cast<float>(from[v] & 0xffff) / 65535);
                *inverse++ = toHalf(static_cast<float>(from[v] >> 16) / 65535);
            }
        }
    }
}

void PatternPass::upload(VkCommandBuffer commands) {
    Tables &tables = tables_[current_];
    const auto copy = [&](Core::Image &image, VkDeviceSize from, uint32_t rows) {
        barrier(commands, kCompute, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, &image);
        const VkBufferImageCopy region{
            .bufferOffset = from,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {image.getExtent().width, rows, 1},
        };
        vkCmdCopyBufferToImage(commands, tables.upload, image.handle(), VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    };
    const auto blocks = static_cast<uint32_t>(push_.phasesX) * 3;
    copy(tables.curves, 0, blocks * kCurveRows);
    copy(tables.inverse, kInverseAt, blocks * ScreenPattern::kPhasesY);
    barrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCompute, kRead);
    uploaded_ = true;
}

void PatternPass::dispatch(VkCommandBuffer commands, VkPipeline pipeline, VkPipelineLayout layout,
                           VkDescriptorSet set, Core::Image &target, VkExtent2D group, size_t frame) {
    barrier(commands, kCompute, kRead | kWrite, kCompute, kRead | kWrite, &target);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    push_.newest = static_cast<int32_t>(frame);
    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_), &push_);
    const auto size = target.getExtent();
    vkCmdDispatch(commands, (size.width + group.width - 1) / group.width,
        (size.height + group.height - 1) / group.height, 1);
}

void PatternPass::take(VkCommandBuffer commands, size_t frame) {
    if (frames_[frame].isExternalShared()) frames_[frame].setLayout(VK_IMAGE_LAYOUT_GENERAL);  // by the handover
    if (!uploaded_) upload(commands);
    for (auto &image : tiles_) {
        if (image.getLayout() == VK_IMAGE_LAYOUT_UNDEFINED) barrier(commands, kCompute, 0, kCompute, kWrite, &image);
    }
    dispatch(commands, look_, lookLayout_, tables_[current_].look[frame], tiles_[frame], {16, 4}, frame);
    dispatch(commands, take_, takeLayout_, tables_[current_].take[frame], clean_[frame], {16, 4}, frame);
}

void PatternPass::put(VkCommandBuffer commands, size_t frame, size_t output) {
    if (outputs_[output].isExternalShared()) outputs_[output].setLayout(VK_IMAGE_LAYOUT_GENERAL);  // by the handover
    dispatch(commands, put_, putLayout_, tables_[current_].put[output], outputs_[output], {8, 8}, frame);
}

} // namespace lsfg_android
