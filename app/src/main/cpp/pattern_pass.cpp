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
constexpr int kLater = 120;
constexpr int kWellKnown = 30;  // longer than RetroArch's banner at the start of a game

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

// See scroll_common.glsl.
constexpr VkDeviceSize kMotionSize = 80, kVotesSize = 16, kTileGroupsAt = 32, kFixGroupsAt = 48, kFoundAt = 64;
// Without a filter: after so many frames that move in another way, look in every fourth one only.
constexpr int kLively = 60;
constexpr int kRarely = 4;
constexpr std::array<uint32_t, 3> kVotes{49 * 33, 9 * 9, 7 * 7};

constexpr auto kSmooth = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
constexpr auto kSampled = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
constexpr auto kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
constexpr auto kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
constexpr auto kUniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;

constexpr VkImageUsageFlags kImage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

constexpr VkPipelineStageFlags2 kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkAccessFlags2 kRead = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT;
constexpr VkAccessFlags2 kWrite = VK_ACCESS_2_SHADER_WRITE_BIT;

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
            result = Result{std::move(pattern), learner.changed()};
        } else if (learner.misses() == PatternLearner::kGone) {
            result = Result{std::nullopt};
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
            found_ = result && result->pattern && !result->changed ? found_ + 1 : 0;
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
                         const std::vector<Core::Image> &outputs, bool filter)
    : device_(device.handle()), filter_(filter), extent_(frames[0].getExtent()), frames_(frames), clean_(frames),
      generated_(outputs), outputs_(outputs) {
    const VkExtent2D tiles{(extent_.width + 7) / 8, (extent_.height + 7) / 8};
    for (auto &image : small_) {
        image = Core::Image(device, {(extent_.width + 3) / 4, (extent_.height + 3) / 4}, VK_FORMAT_R8_UNORM, kImage);
    }
    for (size_t i = 0; i < outputs_.size(); ++i) scrolls_.emplace_back(device, tiles, VK_FORMAT_R8_UNORM, kImage);
    void *motion = nullptr;
    makeBuffer(device.getPhysicalDevice(), device_, kMotionSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
        0, motion_, motionMemory_, &motion);
    std::memset(motion, 0, kMotionSize);
    motionFound_ = reinterpret_cast<const volatile uint32_t *>(static_cast<const uint8_t *>(motion) + kFoundAt);

    const auto sets = static_cast<uint32_t>(2 * (4 + outputs_.size()) + 4 + 2 * outputs_.size());
    const std::array<VkDescriptorPoolSize, 5> sizes{
        {{kSmooth, 4 * sets}, {kSampled, 5 * sets}, {kStorage, sets}, {kBuffer, sets}, {kUniform, sets}}};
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
    if (filter_) makeFilter(device);

    shrink_ = makeShader(kScrollSmallSpv, sizeof(kScrollSmallSpv), {kSmooth, kStorage});
    vote_ = makeShader(kScrollVoteSpv, sizeof(kScrollVoteSpv), {kBuffer, kSmooth, kSmooth, kSmooth, kSmooth});
    match_ = makeShader(kScrollMatchSpv, sizeof(kScrollMatchSpv), {kBuffer, kSmooth, kSmooth, kStorage});
    for (size_t i = 0; i < 2; ++i) shrinkSets_[i] = makeSet(shrink_, {&clean_[i], &small_[i]});
    voteSet_ = makeSet(vote_, {nullptr, &small_[0], &small_[1], &clean_[0], &clean_[1]});
    for (const auto &image : scrolls_) matchSets_.push_back(makeSet(match_, {nullptr, &clean_[0], &clean_[1], &image}));
    if (filter_) return;
    decide_ = makeShader(kScrollDecideSpv, sizeof(kScrollDecideSpv), {kBuffer, kSmooth});
    fix_ = makeShader(kScrollFixSpv, sizeof(kScrollFixSpv), {kStorage, kSmooth, kSmooth, kSampled, kUniform});
    decideSet_ = makeSet(decide_, {nullptr, &clean_[0]});
    for (size_t i = 0; i < outputs_.size(); ++i) {
        fixSets_.push_back(makeSet(fix_, {&outputs_[i], &clean_[0], &clean_[1], &scrolls_[i], nullptr}));
    }
}

void PatternPass::makeFilter(const Core::Device &device) {
    for (auto &image : clean_) image = Core::Image(device, extent_, VK_FORMAT_R8G8B8A8_UNORM, kImage);
    for (auto &image : generated_) image = Core::Image(device, extent_, VK_FORMAT_R8G8B8A8_UNORM, kImage);
    for (auto &image : tiles_) image = Core::Image(device, scrolls_[0].getExtent(), VK_FORMAT_R8G8_UNORM, kImage);
    look_ = makeShader(kPatternLookSpv, sizeof(kPatternLookSpv), {kSmooth, kSmooth, kStorage, kSmooth, kSampled});
    take_ = makeShader(kPatternTakeSpv, sizeof(kPatternTakeSpv), {kSmooth, kSampled, kStorage, kSampled, kSampled});
    put_ = makeShader(kPatternPutSpv, sizeof(kPatternPutSpv),
        {kSmooth, kSampled, kStorage, kSampled, kSampled, kSampled, kSmooth, kSmooth, kSampled, kUniform});
    for (auto &tables : tables_) {
        makeBuffer(device.getPhysicalDevice(), device_, kUploadSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0,
            tables.upload, tables.memory, &tables.data);
        constexpr VkImageUsageFlags kTable = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        tables.curves = Core::Image(device, {ScreenPattern::kLevels, kBlocks * kCurveRows},
            VK_FORMAT_R16_SFLOAT, kTable);
        tables.inverse = Core::Image(device, {ScreenPattern::kValues, kBlocks * ScreenPattern::kPhasesY},
            VK_FORMAT_R16G16_SFLOAT, kTable);
        for (size_t i = 0; i < 2; ++i) {
            tables.look[i] = makeSet(look_, {&tables.curves, &frames_[i], &tiles_[i], &frames_[i ^ 1], &tables.inverse});
            tables.take[i] = makeSet(take_, {&tables.curves, &frames_[i], &clean_[i], &tiles_[i], &tables.inverse});
        }
        for (size_t i = 0; i < outputs_.size(); ++i) {
            tables.put.push_back(makeSet(put_, {&tables.curves, &generated_[i], &outputs_[i], &tiles_[0], &tiles_[1],
                &frames_[0], &clean_[0], &clean_[1], &scrolls_[i], nullptr}));
        }
    }
}

PatternPass::~PatternPass() {
    for (auto &tables : tables_) {
        vkDestroyBuffer(device_, tables.upload, nullptr);
        vkFreeMemory(device_, tables.memory, nullptr);
    }
    vkDestroyBuffer(device_, motion_, nullptr);
    vkFreeMemory(device_, motionMemory_, nullptr);
    vkDestroySampler(device_, sampler_, nullptr);
    for (const auto *shader : {&look_, &take_, &put_, &shrink_, &vote_, &match_, &decide_, &fix_}) {
        vkDestroyPipeline(device_, shader->pipeline, nullptr);
        vkDestroyPipelineLayout(device_, shader->layout, nullptr);
        vkDestroyDescriptorSetLayout(device_, shader->set, nullptr);
    }
    vkDestroyDescriptorPool(device_, pool_, nullptr);
}

PatternPass::Shader PatternPass::makeShader(const uint32_t *code, size_t size, std::vector<VkDescriptorType> types) {
    Shader shader{.types = std::move(types)};
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (const auto type : shader.types) {
        bindings.push_back({static_cast<uint32_t>(bindings.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    }
    const VkDescriptorSetLayoutCreateInfo setInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = static_cast<uint32_t>(bindings.size()),
        .pBindings = bindings.data(),
    };
    check(vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, &shader.set), "Failed to create pattern set layout");
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo layoutInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &shader.set,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    check(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &shader.layout), "Failed to create pattern layout");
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
        .layout = shader.layout,
    };
    const VkResult result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &shader.pipeline);
    vkDestroyShaderModule(device_, module, nullptr);
    check(result, "Failed to create pattern pipeline");
    return shader;
}

VkDescriptorSet PatternPass::makeSet(const Shader &shader, std::initializer_list<const Core::Image *> images) {
    const VkDescriptorSetAllocateInfo info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool_, .descriptorSetCount = 1, .pSetLayouts = &shader.set};
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device_, &info, &set), "Failed to allocate pattern descriptors");
    const VkDescriptorBufferInfo motion{motion_, 0, VK_WHOLE_SIZE};
    std::vector<VkDescriptorImageInfo> infos;
    for (const auto *image : images) {
        infos.push_back({sampler_, image != nullptr ? image->getView() : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL});
    }
    std::vector<VkWriteDescriptorSet> writes;
    for (uint32_t i = 0; i < infos.size(); ++i) {
        writes.push_back({
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = shader.types[i],
            .pImageInfo = &infos[i],
            .pBufferInfo = &motion,
        });
    }
    vkUpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return set;
}

void PatternPass::setPattern(const ScreenPattern &pattern) {
    current_ ^= 1;
    uploaded_ = false;
    push_ = {.periodX = pattern.periodX, .periodY = pattern.periodY, .phasesX = pattern.phasesX};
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

void PatternPass::bind(VkCommandBuffer commands, const Shader &shader, VkDescriptorSet set) {
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, shader.pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, shader.layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(commands, shader.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_), &push_);
}

void PatternPass::dispatch(VkCommandBuffer commands, const Shader &shader, VkDescriptorSet set,
                           Core::Image &target, VkExtent2D group) {
    barrier(commands, kCompute, kRead | kWrite, kCompute, kRead | kWrite, &target);
    bind(commands, shader, set);
    const auto size = target.getExtent();
    vkCmdDispatch(commands, (size.width + group.width - 1) / group.width,
        (size.height + group.height - 1) / group.height, 1);
}

void PatternPass::findScroll(VkCommandBuffer commands, size_t frame) {
    dispatch(commands, shrink_, shrinkSets_[frame], small_[frame], {16, 4});
    barrier(commands, kCompute, kRead, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdFillBuffer(commands, motion_, 0, kVotesSize, 0);
    barrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCompute, kRead | kWrite);
    for (size_t stage = 0; stage < kVotes.size(); ++stage) {
        barrier(commands, kCompute, kWrite, kCompute, kRead | kWrite);
        push_.stage = static_cast<int32_t>(stage);
        bind(commands, vote_, voteSet_);
        vkCmdDispatch(commands, kVotes[stage], 1, 1);
    }
}

// Without a filter.
bool PatternPass::lookForScroll(VkCommandBuffer commands, size_t frame) {
    if (const uint32_t found = *motionFound_; found != found_) {
        found_ = found;
        framesSince_ = 0;
    } else {
        ++framesSince_;
    }
    if (framesSince_ > kLively && framesSince_ % kRarely != 0) return false;
    if (!looked_) dispatch(commands, shrink_, shrinkSets_[frame ^ 1], small_[frame ^ 1], {16, 4});
    findScroll(commands, frame);
    barrier(commands, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | kCompute, kWrite, kCompute, kRead | kWrite);
    bind(commands, decide_, decideSet_);
    vkCmdDispatch(commands, 1, 1, 1);
    barrier(commands, kCompute, kWrite, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | kCompute,
        VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | kRead);
    return true;
}

void PatternPass::take(VkCommandBuffer commands, size_t frame) {
    push_.newest = static_cast<int32_t>(frame);
    if (!filter_) {
        for (auto &image : small_) {
            if (image.getLayout() == VK_IMAGE_LAYOUT_UNDEFINED) barrier(commands, kCompute, 0, kCompute, kWrite, &image);
        }
        looked_ = lookForScroll(commands, frame);
        return;
    }
    if (frames_[frame].isExternalShared()) frames_[frame].setLayout(VK_IMAGE_LAYOUT_GENERAL);  // by the handover
    if (!uploaded_) upload(commands);
    for (auto *images : {&tiles_, &clean_, &small_}) {
        for (auto &image : *images) {
            if (image.getLayout() == VK_IMAGE_LAYOUT_UNDEFINED) barrier(commands, kCompute, 0, kCompute, kWrite, &image);
        }
    }
    dispatch(commands, look_, tables_[current_].look[frame], tiles_[frame], {16, 4});
    dispatch(commands, take_, tables_[current_].take[frame], clean_[frame], {16, 4});
    findScroll(commands, frame);
}

void PatternPass::put(VkCommandBuffer commands, size_t frame, size_t output, float time) {
    if (outputs_[output].isExternalShared()) outputs_[output].setLayout(VK_IMAGE_LAYOUT_GENERAL);  // by the handover
    push_.newest = static_cast<int32_t>(frame);
    push_.time = time;
    if (!filter_) {
        if (!looked_) return;
        barrier(commands, kCompute, kRead | kWrite, kCompute, kRead | kWrite, &scrolls_[output]);
        bind(commands, match_, matchSets_[output]);
        vkCmdDispatchIndirect(commands, motion_, kTileGroupsAt);
        barrier(commands, kCompute, kWrite, kCompute, kRead | kWrite, &outputs_[output]);
        bind(commands, fix_, fixSets_[output]);
        vkCmdDispatchIndirect(commands, motion_, kFixGroupsAt);
        return;
    }
    dispatch(commands, match_, matchSets_[output], scrolls_[output], {16, 4});
    dispatch(commands, put_, tables_[current_].put[output], outputs_[output], {8, 8});
}

} // namespace lsfg_android
