#pragma once

// Takes the pattern of a CRT or LCD filter (screen_pattern.hpp) out of the real frames
// before framegen works on them, and puts it into the generated ones. Runs on framegen's
// device, as part of its command buffers.

#include "screen_pattern.hpp"

#include <volk.h>

#include "core/device.hpp"
#include "core/fence.hpp"
#include "core/image.hpp"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace lsfg_android {

// Looks for the pattern on a thread of its own, in a copy of a frame now and then.
class PatternFinder {
public:
    struct Result {
        std::optional<ScreenPattern> pattern;  // nothing: there is none any more
    };

    PatternFinder(const LSFG::Core::Device &device, VkExtent2D extent);
    ~PatternFinder();
    PatternFinder(const PatternFinder &) = delete;
    PatternFinder &operator=(const PatternFinder &) = delete;

    // Once per frame, while recording: copies `frame` if it is time to look again. Says
    // whether it did; then call copied() with the fence of that work.
    bool record(VkCommandBuffer commands, const LSFG::Core::Image &frame);
    void copied(LSFG::Core::Fence done) { fence_ = std::move(done); }
    // Once per frame.
    std::optional<Result> poll();

private:
    enum class State { Idle, Copying, Looking, Done };
    void run();

    VkDevice device_;
    VkExtent2D extent_;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    const uint8_t *pixels_ = nullptr;
    std::optional<LSFG::Core::Fence> fence_;
    int framesToNext_ = 0;
    int found_ = 0;  // times in a row

    std::mutex mutex_;
    std::condition_variable wake_;
    State state_ = State::Idle;
    bool stop_ = false;
    std::optional<Result> result_;
    std::thread thread_;
};

class PatternPass {
public:
    PatternPass(const LSFG::Core::Device &device, const std::array<LSFG::Core::Image, 2> &frames,
                const std::vector<LSFG::Core::Image> &outputs);
    ~PatternPass();
    PatternPass(const PatternPass &) = delete;
    PatternPass &operator=(const PatternPass &) = delete;

    // The GPU must be done with everything from before the last call.
    void setPattern(const ScreenPattern &pattern);

    const LSFG::Core::Image &clean(size_t frame) const { return clean_[frame]; }
    const std::vector<LSFG::Core::Image> &generated() const { return generated_; }

    // `frame` is the newest one.
    void take(VkCommandBuffer commands, size_t frame);
    void put(VkCommandBuffer commands, size_t frame, size_t output);

private:
    struct Tables {
        LSFG::Core::Image curves, inverse;
        VkBuffer upload = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *data = nullptr;
        std::array<VkDescriptorSet, 2> look{}, take{};
        std::vector<VkDescriptorSet> put;
    };

    void upload(VkCommandBuffer commands);
    VkPipeline makePipeline(const uint32_t *code, size_t size, VkPipelineLayout layout);
    void dispatch(VkCommandBuffer commands, VkPipeline pipeline, VkPipelineLayout layout,
                  VkDescriptorSet set, LSFG::Core::Image &target, VkExtent2D group, size_t frame);

    VkDevice device_;
    VkExtent2D extent_;
    std::array<LSFG::Core::Image, 2> frames_;
    std::array<LSFG::Core::Image, 2> clean_;
    std::array<LSFG::Core::Image, 2> tiles_;  // see pattern_look.comp
    std::vector<LSFG::Core::Image> generated_;
    std::vector<LSFG::Core::Image> outputs_;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout lookSet_ = VK_NULL_HANDLE, takeSet_ = VK_NULL_HANDLE, putSet_ = VK_NULL_HANDLE;
    VkPipelineLayout lookLayout_ = VK_NULL_HANDLE, takeLayout_ = VK_NULL_HANDLE, putLayout_ = VK_NULL_HANDLE;
    VkPipeline look_ = VK_NULL_HANDLE, take_ = VK_NULL_HANDLE, put_ = VK_NULL_HANDLE;
    std::array<Tables, 2> tables_;
    size_t current_ = 1;
    VkSampler sampler_ = VK_NULL_HANDLE;
    struct Push {
        float periodX, periodY;
        int32_t phasesX, newest;
    } push_{};
    bool uploaded_ = false;
};

} // namespace lsfg_android
