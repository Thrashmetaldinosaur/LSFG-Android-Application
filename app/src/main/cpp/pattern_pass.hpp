#pragma once

// Takes the pattern of a CRT or LCD filter (screen_pattern.hpp) out of the real frames
// before framegen works on them, and puts it into the generated ones. On the way it also
// corrects these where the picture moves as one piece (scroll_common.glsl). Without such a
// filter, that is all it does. Runs on framegen's device, as part of its command buffers.

#include "screen_pattern.hpp"

#include <volk.h>

#include "core/device.hpp"
#include "core/fence.hpp"
#include "core/image.hpp"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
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
        bool changed = false;  // it looks different from before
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
    int found_ = 0;  // times in a row, looking the same

    std::mutex mutex_;
    std::condition_variable wake_;
    State state_ = State::Idle;
    bool stop_ = false;
    std::optional<Result> result_;
    std::thread thread_;
};

class PatternPass {
public:
    // Without a filter, framegen works on the frames and outputs themselves.
    PatternPass(const LSFG::Core::Device &device, const std::array<LSFG::Core::Image, 2> &frames,
                const std::vector<LSFG::Core::Image> &outputs, bool filter);
    ~PatternPass();
    PatternPass(const PatternPass &) = delete;
    PatternPass &operator=(const PatternPass &) = delete;

    bool filter() const { return filter_; }
    // With a filter. The GPU must be done with everything from before the last call.
    void setPattern(const ScreenPattern &pattern);

    const LSFG::Core::Image &clean(size_t frame) const { return clean_[frame]; }
    const std::vector<LSFG::Core::Image> &generated() const { return generated_; }

    // `frame` is the newest one.
    void take(VkCommandBuffer commands, size_t frame);
    // `time` is between the real frames: 0 the older one, 1 the newest.
    void put(VkCommandBuffer commands, size_t frame, size_t output, float time);

private:
    // A shader and what it reads and writes.
    struct Shader {
        std::vector<VkDescriptorType> types;
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    struct Tables {
        LSFG::Core::Image curves, inverse;
        VkBuffer upload = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *data = nullptr;
        std::array<VkDescriptorSet, 2> look{}, take{};
        std::vector<VkDescriptorSet> put;
    };

    Shader makeShader(const uint32_t *code, size_t size, std::vector<VkDescriptorType> types);
    // Without an image: the movement.
    VkDescriptorSet makeSet(const Shader &shader, std::initializer_list<const LSFG::Core::Image *> images);
    void makeFilter(const LSFG::Core::Device &device);
    void upload(VkCommandBuffer commands);
    void bind(VkCommandBuffer commands, const Shader &shader, VkDescriptorSet set);
    void dispatch(VkCommandBuffer commands, const Shader &shader, VkDescriptorSet set,
                  LSFG::Core::Image &target, VkExtent2D group);
    void findScroll(VkCommandBuffer commands, size_t frame);
    bool lookForScroll(VkCommandBuffer commands, size_t frame);

    VkDevice device_;
    bool filter_;
    VkExtent2D extent_;
    std::array<LSFG::Core::Image, 2> frames_;
    std::array<LSFG::Core::Image, 2> clean_;
    std::array<LSFG::Core::Image, 2> tiles_;  // see pattern_look.comp
    std::array<LSFG::Core::Image, 2> small_;  // see scroll_small.comp
    std::vector<LSFG::Core::Image> generated_;
    std::vector<LSFG::Core::Image> scrolls_;  // see scroll_match.comp
    std::vector<LSFG::Core::Image> outputs_;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    Shader look_, take_, put_, shrink_, vote_, match_, decide_, fix_;
    std::array<VkDescriptorSet, 2> shrinkSets_{};
    VkDescriptorSet voteSet_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> matchSets_;
    VkDescriptorSet decideSet_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> fixSets_;
    VkBuffer motion_ = VK_NULL_HANDLE;  // see scroll_common.glsl
    VkDeviceMemory motionMemory_ = VK_NULL_HANDLE;
    const volatile uint32_t *motionFound_ = nullptr;
    uint32_t found_ = 0;
    int framesSince_ = 0;  // since the picture last moved as one, or was still
    bool looked_ = false;  // in the newest frame
    std::array<Tables, 2> tables_;
    size_t current_ = 1;
    VkSampler sampler_ = VK_NULL_HANDLE;
    struct Push {
        float periodX, periodY;
        int32_t phasesX, newest;
        float time;
        int32_t stage;
    } push_{};
    bool uploaded_ = false;
};

} // namespace lsfg_android
