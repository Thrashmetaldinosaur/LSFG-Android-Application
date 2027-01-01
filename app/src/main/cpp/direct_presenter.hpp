#pragma once

// Shows frames through a SurfaceControl layer of our own instead of a swapchain.
//
// The copy to the screen buffer can then run on framegen's own queue, right behind the
// work that makes the frame. With a swapchain it has to wait on the CPU until framegen
// is done, and by then the game may have given the GPU its next frame: the copy waits
// behind that, and the frame misses a refresh.

#include "ahb_image_bridge.hpp"
#include "android_vk_session.hpp"

#include <android/native_window.h>
#include <android/surface_control.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace lsfg_android {

class DirectPresenter {
public:
    // A device that can do the copies, with the buffers it has imported.
    struct Side {
        VulkanSession vk{};
        std::unordered_map<AHardwareBuffer *, AhbImage> images;
        std::array<VkSemaphore, 16> semaphores{};
        uint32_t nextSemaphore = 0;
    };

    // When a frame with this content time (0: none was given) was ready, could have been taken for a
    // refresh, and was on the screen.
    struct Timing {
        int64_t contentNs;
        int64_t readyNs;
        int64_t latchNs;
        int64_t shownNs;
    };

    ~DirectPresenter() { detach(); }

    bool attached() const { return control_ != nullptr; }
    // False when this window cannot have layers (a TextureView).
    bool attach(ANativeWindow *window, uint32_t width, uint32_t height);
    void detach();

    // `session` is our own device; it stays the owner of its command buffers.
    bool setOwnDevice(const VulkanSession &session);
    bool setFramegenDevice(VkPhysicalDevice physical, VkDevice device, uint32_t family);
    // Both must be called before the device or the buffers it imported go away.
    void dropFramegenDevice();
    void dropDevices();
    bool hasFramegenDevice() const { return framegen_.vk.device != VK_NULL_HANDLE; }

    // Copies `src` and shows it at the first refresh after `notBeforeNs` (0 = as soon as
    // possible). `onFramegen` picks the device. Does not wait for the GPU.
    bool present(const AhbImage &src, bool onFramegen, int64_t notBeforeNs, int64_t contentNs);

    void takeTimings(const std::function<void(const Timing &)> &use);

private:
    struct Shared;    // also used by the callbacks, which can outlive this object
    struct Callback;
    struct Slot {
        AHardwareBuffer *ahb = nullptr;
        uint64_t frame = 0;      // last frame shown in it
    };

    static void onComplete(void *context, ASurfaceTransactionStats *stats);
    bool prepare(Side &side);
    void finish(Side &side);
    void drop(Side &side);
    AhbImage *imageFor(Side &side, AHardwareBuffer *ahb);
    Slot *freeSlot(uint32_t width, uint32_t height);
    // Returns the fence of the copy, -1 when it is already done, -2 on failure.
    int copy(Side &side, VkImage src, VkImage dst, VkExtent2D extent);
    void releaseSlots();

    ASurfaceControl *control_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t slotWidth_ = 0;
    uint32_t slotHeight_ = 0;
    Side own_{};
    Side framegen_{};
    std::vector<Slot> slots_;
    uint64_t nextFrame_ = 1;
    std::shared_ptr<Shared> shared_;
};

} // namespace lsfg_android
