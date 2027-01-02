// The order of the work follows lsfg-vk's framegen/v3.1_src/context.cpp (MIT license,
// Copyright (c) 2025 lsfg-vk), see there.

#include "framegen_pipeline.hpp"

#include "common/exception.hpp"
#include "common/utils.hpp"
#include "core/commandbuffer.hpp"
#include "core/fence.hpp"
#include "core/image.hpp"
#include "core/instance.hpp"
#include "core/semaphore.hpp"
#include "v3_1/shaders/alpha.hpp"
#include "v3_1/shaders/beta.hpp"
#include "v3_1/shaders/delta.hpp"
#include "v3_1/shaders/gamma.hpp"
#include "v3_1/shaders/generate.hpp"
#include "v3_1/shaders/mipmaps.hpp"
#include "v3_1p/shaders/alpha.hpp"
#include "v3_1p/shaders/beta.hpp"
#include "v3_1p/shaders/delta.hpp"
#include "v3_1p/shaders/gamma.hpp"
#include "v3_1p/shaders/generate.hpp"
#include "v3_1p/shaders/mipmaps.hpp"

#include <android/hardware_buffer.h>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace lsfg_android {

namespace {

namespace Core = LSFG::Core;

struct Quality {
    using Mipmaps = LSFG_3_1::Shaders::Mipmaps;
    using Alpha = LSFG_3_1::Shaders::Alpha;
    using Beta = LSFG_3_1::Shaders::Beta;
    using Gamma = LSFG_3_1::Shaders::Gamma;
    using Delta = LSFG_3_1::Shaders::Delta;
    using Generate = LSFG_3_1::Shaders::Generate;
};

struct Performance {
    using Mipmaps = LSFG_3_1P::Shaders::Mipmaps;
    using Alpha = LSFG_3_1P::Shaders::Alpha;
    using Beta = LSFG_3_1P::Shaders::Beta;
    using Gamma = LSFG_3_1P::Shaders::Gamma;
    using Delta = LSFG_3_1P::Shaders::Delta;
    using Generate = LSFG_3_1P::Shaders::Generate;
};

// Takes shared images over from our own device (acquire) or gives them back.
class Handover {
public:
    Handover(const LSFG::Vulkan &vk, bool acquire) : family_(vk.device.getComputeFamilyIdx()), acquire_(acquire) {}

    Handover &add(const Core::Image &image, VkAccessFlags2 access) {
        if (!image.isExternalShared()) return *this;
        barriers_.push_back({
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = acquire_ ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .srcAccessMask = acquire_ ? 0 : access,
            .dstStageMask = acquire_ ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
            .dstAccessMask = acquire_ ? access : 0,
            .oldLayout = image.getLayout(),
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = acquire_ ? VK_QUEUE_FAMILY_EXTERNAL : family_,
            .dstQueueFamilyIndex = acquire_ ? family_ : VK_QUEUE_FAMILY_EXTERNAL,
            .image = image.handle(),
            .subresourceRange = {.aspectMask = image.getAspectFlags(), .levelCount = 1, .layerCount = 1},
        });
        return *this;
    }

    void record(const Core::CommandBuffer &buf) const {
        if (barriers_.empty()) return;
        const VkDependencyInfo info{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = static_cast<uint32_t>(barriers_.size()),
            .pImageMemoryBarriers = barriers_.data(),
        };
        LSFG::Utils::cmdPipelineBarrier2(buf.handle(), &info);
    }

private:
    uint32_t family_;
    bool acquire_;
    std::vector<VkImageMemoryBarrier2> barriers_;
};

template <class S>
class Pipeline final : public FramegenPipeline {
public:
    Pipeline(const Config &config, const ShaderLoader &loader)
        : vk_{.device{instance_, config.deviceUuid},
              .generationCount = 0,
              .flowScale = config.flowScale,
              .isHdr = config.hdr} {
        vk_.commandPool = Core::CommandPool(vk_.device);
        vk_.descriptorPool = Core::DescriptorPool(vk_.device);
        vk_.resources = LSFG::Pool::ResourcePool(config.hdr, config.flowScale);
        vk_.shaders = LSFG::Pool::ShaderPool(loader);

        const auto import = [&](AHardwareBuffer *ahb) {
            return Core::Image(vk_.device, config.extent, config.format,
                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, ahb);
        };
        inputs_ = {import(config.inputs[0]), import(config.inputs[1])};
        for (auto *ahb : config.outputs) outputs_.push_back(import(ahb));
        levels_.resize(outputs_.size() + 1);

        mipmaps_ = typename S::Mipmaps(vk_, inputs_[0], inputs_[1]);
        for (size_t i = 0; i < alpha_.size(); ++i) {
            alpha_[i] = typename S::Alpha(vk_, mipmaps_.getOutImages().at(i));
        }
        beta_ = typename S::Beta(vk_, alpha_[0].getOutImages());
    }

    ~Pipeline() override { waitIdle(); }

    void prepare(int generated) override {
        if (levels_.at(static_cast<size_t>(generated)) != nullptr) return;
        auto level = std::make_unique<Level>(vk_);
        LSFG::Vulkan &vk = level->vk;
        vk.generationCount = static_cast<uint64_t>(generated);
        vk.descriptorPool = Core::DescriptorPool(vk.device);

        auto &gamma = level->gamma;
        auto &delta = level->delta;
        for (size_t i = 0; i < gamma.size(); ++i) {
            const auto &features = alpha_[6 - i].getOutImages();
            const auto &betaImage = beta_.getOutImages().at(std::min<size_t>(6 - i, 5));
            std::optional<Core::Image> before, before1, before2;
            if (i > 0) before = gamma[i - 1].getOutImage();
            gamma[i] = typename S::Gamma(vk, features, betaImage, before);
            if (i < kFirstDelta) continue;
            if (i == kFirstDelta) {
                before.reset();
            } else {
                before1 = delta[i - kFirstDelta - 1].getOutImage1();
                before2 = delta[i - kFirstDelta - 1].getOutImage2();
            }
            delta[i - kFirstDelta] = typename S::Delta(vk, features, betaImage, before, before1, before2);
        }
        level->generate = typename S::Generate(vk, inputs_[0], inputs_[1],
            gamma[6].getOutImage(), delta[2].getOutImage1(), delta[2].getOutImage2(),
            std::vector<Core::Image>(outputs_.begin(), outputs_.begin() + generated));
        // Keep the compiled shaders, the next number needs the same ones.
        vk_.shaders = vk.shaders;
        levels_[static_cast<size_t>(generated)] = std::move(level);
    }

    void present(int generated) override {
        Level &level = *levels_.at(static_cast<size_t>(generated));
        const auto count = static_cast<size_t>(generated);
        const VkQueue queue = vk_.device.getComputeQueue();

        Submission &s = submissions_[presents_ % submissions_.size()];
        for (const auto &fence : s.fences) {
            if (!fence.wait(vk_.device)) throw LSFG::vulkan_error(VK_TIMEOUT, "Fence wait timed out");
        }
        s = {};

        for (size_t i = 0; i < count; ++i) s.firstHalfDone.emplace_back(vk_.device);
        auto &first = s.commands.emplace_back(vk_.device, vk_.commandPool);
        first.begin();
        Handover(vk_, true)
            .add(inputs_[0], VK_ACCESS_2_SHADER_READ_BIT)
            .add(inputs_[1], VK_ACCESS_2_SHADER_READ_BIT)
            .record(first);
        mipmaps_.Dispatch(first, presents_);
        for (size_t i = alpha_.size(); i-- > 0;) alpha_[i].Dispatch(first, presents_);
        beta_.Dispatch(first, presents_);
        first.end();
        first.submit(queue, std::nullopt, {}, std::nullopt, s.firstHalfDone);

        for (size_t pass = 0; pass < count; ++pass) {
            auto &buf = s.commands.emplace_back(vk_.device, vk_.commandPool);
            buf.begin();
            Handover(vk_, true).add(outputs_[pass], VK_ACCESS_2_SHADER_WRITE_BIT).record(buf);
            for (size_t i = 0; i < level.gamma.size(); ++i) {
                level.gamma[i].Dispatch(buf, presents_, pass);
                if (i >= kFirstDelta) level.delta[i - kFirstDelta].Dispatch(buf, presents_, pass);
            }
            level.generate.Dispatch(buf, presents_, pass);
            Handover release(vk_, false);
            release.add(outputs_[pass], VK_ACCESS_2_SHADER_WRITE_BIT);
            if (pass + 1 == count) {
                release.add(inputs_[0], VK_ACCESS_2_SHADER_READ_BIT)
                       .add(inputs_[1], VK_ACCESS_2_SHADER_READ_BIT);
            }
            release.record(buf);
            buf.end();
            const auto &fence = s.fences.emplace_back(vk_.device);
            buf.submit(queue, fence, {s.firstHalfDone[pass]});
        }
        ++presents_;
    }

    void waitIdle() override { vkDeviceWaitIdle(vk_.device.handle()); }

private:
    static constexpr size_t kFirstDelta = 4;

    // What depends on the number of generated frames.
    struct Level {
        explicit Level(const LSFG::Vulkan &shared) : vk(shared) {}
        LSFG::Vulkan vk;  // the same device and shaders, its own descriptors
        std::array<typename S::Gamma, 7> gamma;
        std::array<typename S::Delta, 3> delta;
        typename S::Generate generate;
    };

    // Kept until the GPU is done with it.
    struct Submission {
        std::vector<Core::Semaphore> firstHalfDone;
        std::vector<Core::CommandBuffer> commands;
        std::vector<Core::Fence> fences;
    };

    Core::Instance instance_;
    LSFG::Vulkan vk_;
    std::array<Core::Image, 2> inputs_;
    std::vector<Core::Image> outputs_;
    typename S::Mipmaps mipmaps_;
    std::array<typename S::Alpha, 7> alpha_;
    typename S::Beta beta_;
    std::vector<std::unique_ptr<Level>> levels_;  // by number of generated frames
    std::array<Submission, 8> submissions_;
    uint64_t presents_ = 0;
};

} // namespace

std::unique_ptr<FramegenPipeline> FramegenPipeline::create(
        const Config &config, const ShaderLoader &loader) {
    if (config.performance) return std::make_unique<Pipeline<Performance>>(config, loader);
    return std::make_unique<Pipeline<Quality>>(config, loader);
}

} // namespace lsfg_android
