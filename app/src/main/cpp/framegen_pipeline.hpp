#pragma once

#include <volk.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct AHardwareBuffer;

namespace lsfg_android {

// Runs framegen's shaders, like LSFG_3_1::createContext and presentContext do. Those
// have one fixed number of generated frames per device, so changing it means starting
// over: 0.7 s without generated frames, and the motion history is gone. But only the
// second half of the work depends on that number. Here each number has its own second
// half, all behind the same first half, and changing it costs nothing.
class FramegenPipeline {
public:
    using ShaderLoader = std::function<std::vector<uint8_t>(const std::string &)>;

    struct Config {
        bool performance = false;
        bool hdr = false;
        float flowScale = 1.0f;
        uint64_t deviceUuid = 0;
        VkExtent2D extent{};
        VkFormat format = VK_FORMAT_UNDEFINED;
        // The new frame goes to these in turn, starting with the first.
        AHardwareBuffer *inputs[2]{};
        std::vector<AHardwareBuffer *> outputs;  // as many as the most frames to generate
    };

    // Throws when Vulkan or a shader fails.
    static std::unique_ptr<FramegenPipeline> create(const Config &config, const ShaderLoader &loader);

    virtual ~FramegenPipeline() = default;

    // Needed once before present() with this number. Throws.
    virtual void prepare(int generated) = 0;

    // Submits the work, without waiting for it. Throws. True when something had to be set
    // up for it first, so that this frame is late.
    virtual bool present(int generated) = 0;
    virtual void waitIdle() = 0;
};

} // namespace lsfg_android
