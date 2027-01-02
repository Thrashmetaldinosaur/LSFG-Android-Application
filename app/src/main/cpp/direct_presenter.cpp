#include "direct_presenter.hpp"
#include "android_shader_loader.hpp"  // for kOk
#include "crash_reporter.hpp"

#include <android/data_space.h>
#include <android/log.h>
#include <android/sync.h>

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <deque>
#include <mutex>
#include <poll.h>
#include <unistd.h>

#define LOG_TAG "lsfg-vk-direct"
#define LOGW(...) ::lsfg_android::ring_logf(LOG_TAG, ANDROID_LOG_WARN, __VA_ARGS__)
#define LOGI(...) ::lsfg_android::ring_logf(LOG_TAG, ANDROID_LOG_INFO, __VA_ARGS__)

namespace lsfg_android {

namespace {

constexpr size_t kMaxSlots = 14;

bool signaled(int fd, int timeoutMs = 0) {
    if (fd < 0) return true;
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    return ::poll(&p, 1, timeoutMs) > 0;
}

// When `fd` signaled, 0 if it has not or cannot tell.
int64_t signalTime(int fd) {
    if (fd < 0) return 0;
    struct sync_file_info *info = sync_file_info(fd);
    if (info == nullptr) return 0;
    int64_t latest = 0;
    if (info->status == 1) {
        const sync_fence_info *fences = sync_get_fence_info(info);
        for (uint32_t i = 0; i < info->num_fences; ++i) {
            latest = std::max(latest, static_cast<int64_t>(fences[i].timestamp_ns));
        }
    }
    sync_file_info_free(info);
    return latest;
}

void closeFd(int &fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

} // namespace

struct DirectPresenter::Shared {
    struct Shown {
        int64_t contentNs;
        int64_t submitNs;
        int64_t latchNs;
        int readyFd;
        int presentFd;
    };
    std::mutex mu;
    std::deque<Shown> shown;
    Shown skipped{0, 0, 0, -1, -1};
    uint64_t released = 0;   // buffers of frames before this one are free ...
    int releaseFd = -1;      // ... once this has signaled

    ~Shared() {
        for (auto &s : shown) { closeFd(s.readyFd); closeFd(s.presentFd); }
        closeFd(skipped.readyFd);
        closeFd(releaseFd);
    }
};

struct DirectPresenter::Callback {
    std::shared_ptr<Shared> shared;
    ASurfaceControl *control;
    uint64_t frame;
    int64_t contentNs;
    int64_t submitNs;
    int readyFd;
};

void DirectPresenter::onComplete(void *context, ASurfaceTransactionStats *stats) {
    std::unique_ptr<Callback> c(static_cast<Callback *>(context));
    int release = ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, c->control);
    int present = ASurfaceTransactionStats_getPresentFenceFd(stats);
    const int64_t latch = ASurfaceTransactionStats_getLatchTime(stats);
    std::lock_guard<std::mutex> lock(c->shared->mu);
    if (c->frame > c->shared->released) {
        c->shared->released = c->frame;
        closeFd(c->shared->releaseFd);
        c->shared->releaseFd = release;
    } else {
        closeFd(release);
    }
    auto &skipped = c->shared->skipped;
    if (present < 0) {
        // Never on screen: it was so late that the next frame took its refresh. Report it
        // with that one, or nobody would notice that frames come too late.
        if (c->contentNs > 0) {
            closeFd(skipped.readyFd);
            skipped = {c->contentNs, c->submitNs, 0, c->readyFd, -1};
        } else {
            closeFd(c->readyFd);
        }
        return;
    }
    Shared::Shown shown{c->contentNs, c->submitNs, latch, c->readyFd, present};
    if (skipped.contentNs > 0) {
        if (shown.contentNs == 0) {
            std::swap(shown.contentNs, skipped.contentNs);
            std::swap(shown.submitNs, skipped.submitNs);
            std::swap(shown.readyFd, skipped.readyFd);
        }
        closeFd(skipped.readyFd);
        skipped = {0, 0, 0, -1, -1};
    }
    c->shared->shown.push_back(shown);
    if (c->shared->shown.size() > 32) {
        closeFd(c->shared->shown.front().readyFd);
        closeFd(c->shared->shown.front().presentFd);
        c->shared->shown.pop_front();
    }
}

bool DirectPresenter::attach(ANativeWindow *window, uint32_t width, uint32_t height) {
    detach();
    if (window == nullptr || width == 0 || height == 0) return false;
    control_ = ASurfaceControl_createFromWindow(window, "LSFG frames");
    if (control_ == nullptr) return false;
    width_ = width;
    height_ = height;
    shared_ = std::make_shared<Shared>();
    nextFrame_ = 1;
    for (auto &s : slots_) s.frame = 0;
    LOGW("direct presenting to %ux%u", width, height);
    return true;
}

void DirectPresenter::detach() {
    if (control_ == nullptr) return;
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    ASurfaceTransaction_reparent(t, control_, nullptr);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
    ASurfaceControl_release(control_);
    control_ = nullptr;
    // The screen may still show them, so the next window gets new ones.
    releaseSlots();
    shared_.reset();
}

bool DirectPresenter::prepare(Side &side) {
    if (side.vk.fn.vkGetSemaphoreFdKHR == nullptr) return false;
    const VkExportSemaphoreCreateInfo exportInfo{
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    const VkSemaphoreCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &exportInfo,
    };
    for (auto &s : side.semaphores) {
        if (side.vk.fn.vkCreateSemaphore(side.vk.device, &info, nullptr, &s) != VK_SUCCESS) {
            return false;
        }
    }
    return true;
}

bool DirectPresenter::setOwnDevice(const VulkanSession &session) {
    drop(own_);
    own_.vk.physicalDevice = session.physicalDevice;
    own_.vk.device = session.device;
    own_.vk.computeQueue = session.computeQueue;
    own_.vk.computeFamilyIdx = session.computeFamilyIdx;
    own_.vk.fn = session.fn;
    if (createCommandRing(own_.vk) && prepare(own_)) return true;
    drop(own_);
    return false;
}

bool DirectPresenter::setFramegenDevice(VkPhysicalDevice physical, VkDevice device,
                                        uint32_t family) {
    drop(framegen_);
    framegen_.vk.physicalDevice = physical;
    framegen_.vk.device = device;
    framegen_.vk.computeFamilyIdx = family;
    volkLoadDeviceTable(&framegen_.vk.fn, device);
    framegen_.vk.fn.vkGetDeviceQueue(device, family, 0, &framegen_.vk.computeQueue);
    if (createCommandRing(framegen_.vk) && prepare(framegen_)) return true;
    LOGW("no direct copies on the framegen device");
    drop(framegen_);
    return false;
}

// Waits for our own copies only: this can run while another thread uses the queue.
void DirectPresenter::finish(Side &side) {
    for (const VkFence fence : side.vk.ringFences) waitCommandRing(side.vk, fence);
}

void DirectPresenter::drop(Side &side) {
    if (side.vk.device != VK_NULL_HANDLE) {
        auto &fn = side.vk.fn;
        finish(side);
        if (&side == &framegen_) releaseCaptures();
        side.sharpen.destroy(side.vk);
        for (auto &[ahb, image] : side.images) destroyAhbImage(side.vk, image);
        for (auto &s : side.semaphores) {
            if (s != VK_NULL_HANDLE) fn.vkDestroySemaphore(side.vk.device, s, nullptr);
        }
        destroyCommandRing(side.vk);
    }
    side = Side{};
}

void DirectPresenter::dropDevices() {
    drop(framegen_);
    drop(own_);
}

void DirectPresenter::releaseSlots() {
    for (Side *side : {&own_, &framegen_}) {
        if (side->vk.device == VK_NULL_HANDLE) continue;
        finish(*side);
        for (auto &s : slots_) {
            if (const auto it = side->images.find(s.ahb); it != side->images.end()) {
                side->sharpen.forget(side->vk, it->second.image);
                destroyAhbImage(side->vk, it->second);
                side->images.erase(it);
            }
        }
    }
    for (auto &s : slots_) AHardwareBuffer_release(s.ahb);
    slots_.clear();
}

AhbImage *DirectPresenter::imageFor(Side &side, AHardwareBuffer *ahb) {
    if (const auto it = side.images.find(ahb); it != side.images.end()) return &it->second;
    AhbImage image{};
    if (importAhbImage(side.vk, ahb, image) != kOk) return nullptr;
    return &side.images.emplace(ahb, image).first->second;
}

DirectPresenter::Slot *DirectPresenter::freeSlot(uint32_t width, uint32_t height) {
    if (width != slotWidth_ || height != slotHeight_) releaseSlots();
    slotWidth_ = width;
    slotHeight_ = height;

    int waitFd = -1;
    Slot *oldest = nullptr;
    {
        std::lock_guard<std::mutex> lock(shared_->mu);
        for (auto &s : slots_) {
            if (s.frame < shared_->released && (oldest == nullptr || s.frame < oldest->frame)) {
                oldest = &s;
            }
        }
        if (oldest != nullptr) {
            // Only the buffer just before the last reported frame can still be on screen.
            if (oldest->frame + 1 < shared_->released || signaled(shared_->releaseFd)) return oldest;
            waitFd = ::dup(shared_->releaseFd);
        }
    }
    if (slots_.size() < kMaxSlots) {
        closeFd(waitFd);
        AHardwareBuffer_Desc desc{
            .width = width,
            .height = height,
            .layers = 1,
            .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
            .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE
                   | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT
                   | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
        };
        // Written by a shader instead of a copy.
        if (sharpness_ > 0) desc.usage |= AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
        Slot slot{};
        if (AHardwareBuffer_allocate(&desc, &slot.ahb) != 0) return nullptr;
        slots_.push_back(slot);
        LOGI("screen buffer %zu", slots_.size());
        return &slots_.back();
    }
    if (oldest == nullptr) return nullptr;  // the screen is far behind: skip this frame
    signaled(waitFd, 50);
    closeFd(waitFd);
    return oldest;
}

void DirectPresenter::setSharpness(float amount) {
    if (amount == sharpness_) return;
    // The screen buffers need another kind of memory.
    if ((amount > 0) != (sharpness_ > 0)) releaseSlots();
    sharpness_ = amount;
}

int DirectPresenter::copy(Side &side, VkImage src, VkImage dst, VkExtent2D extent, float sharpness) {
    auto &vk = side.vk;
    if (sharpness > 0 && !side.sharpen.ready() && !side.cannotSharpen && !side.sharpen.create(vk)) {
        LOGW("sharpening does not work on this device");
        side.cannotSharpen = true;
    }
    const bool sharpen = sharpness > 0 && side.sharpen.ready();
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    if (!acquireCommandRing(vk, cb, fence)) return -2;
    const VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vk.fn.vkBeginCommandBuffer(cb, &begin);

    auto barrier = [&vk](VkImage image, VkAccessFlags from, VkAccessFlags to, VkImageLayout before,
                         VkImageLayout after, bool acquire) {
        return VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = from,
            .dstAccessMask = to,
            .oldLayout = before,
            .newLayout = after,
            .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : vk.computeFamilyIdx,
            .dstQueueFamilyIndex = acquire ? vk.computeFamilyIdx : VK_QUEUE_FAMILY_EXTERNAL,
            .image = image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
    };
    // `src` may just have been written by an earlier submission on this queue.
    const VkMemoryBarrier written{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
    };
    const auto recordCopy = [&] {
        const VkImageMemoryBarrier pre[2] = {
            barrier(src, 0, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, true),
            barrier(dst, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true),
        };
        vk.fn.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, nullptr, 2, pre);
        const VkImageCopy region{
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .srcOffset = {0, 0, 0},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .dstOffset = {0, 0, 0},
            .extent = {extent.width, extent.height, 1},
        };
        vk.fn.vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        const VkImageMemoryBarrier post[2] = {
            barrier(src, VK_ACCESS_TRANSFER_READ_BIT, 0,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, false),
            barrier(dst, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, false),
        };
        vk.fn.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, post);
    };
    bool sharpened = false;
    if (sharpen) {
        const VkImageMemoryBarrier pre[2] = {
            barrier(src, 0, VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, true),
            barrier(dst, 0, VK_ACCESS_SHADER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, true),
        };
        vk.fn.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &written, 0, nullptr, 2, pre);
        sharpened = side.sharpen.record(vk, cb, src, dst, extent, sharpness);
        const VkImageMemoryBarrier post[2] = {
            barrier(src, VK_ACCESS_SHADER_READ_BIT, 0,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, false),
            barrier(dst, VK_ACCESS_SHADER_WRITE_BIT, 0,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, false),
        };
        vk.fn.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, post);
    }
    if (!sharpened) recordCopy();
    vk.fn.vkEndCommandBuffer(cb);

    const VkSemaphore done = side.semaphores[side.nextSemaphore];
    side.nextSemaphore = (side.nextSemaphore + 1) % side.semaphores.size();
    if (!submitCommandRing(vk, cb, fence, done)) return -2;
    const VkSemaphoreGetFdInfoKHR get{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
        .semaphore = done,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    int fd = -1;
    if (vk.fn.vkGetSemaphoreFdKHR(vk.device, &get, &fd) != VK_SUCCESS) {
        // Without a fence the screen could show the buffer too early.
        waitCommandRing(vk, fence);
        return -2;
    }
    return fd;
}

bool DirectPresenter::takeCapture(AHardwareBuffer *capture, const AhbImage &input) {
    if (framegen_.vk.device == VK_NULL_HANDLE) return false;
    if (captures_.size() >= 4) {
        finish(framegen_);
        releaseCaptures();
    }
    const AhbImage *to = imageFor(framegen_, input.ahb);
    AhbImage from{};
    if (to == nullptr || importAhbImage(framegen_.vk, capture, from) != kOk) return false;
    AHardwareBuffer_acquire(capture);
    captures_.push_back(from);
    int done = copy(framegen_, from.image, to->image, {
        std::min(from.extent.width, to->extent.width),
        std::min(from.extent.height, to->extent.height)});
    if (done < -1) return false;
    closeFd(captureFd_);
    captureFd_ = done;
    captureDoneNs_ = 0;
    return true;
}

void DirectPresenter::releaseCaptures() {
    if (captureFd_ >= 0) captureDoneNs_ = signalTime(captureFd_);
    closeFd(captureFd_);
    for (auto &image : captures_) {
        AHardwareBuffer *const ahb = image.ahb;
        destroyAhbImage(framegen_.vk, image);
        AHardwareBuffer_release(ahb);
    }
    captures_.clear();
}

bool DirectPresenter::present(const AhbImage &src, bool onFramegen, int64_t notBeforeNs,
                              int64_t contentNs) {
    Side &side = onFramegen ? framegen_ : own_;
    if (control_ == nullptr || side.vk.device == VK_NULL_HANDLE) return false;
    Slot *slot = freeSlot(src.extent.width, src.extent.height);
    if (slot == nullptr) return false;
    const AhbImage *from = imageFor(side, src.ahb);
    const AhbImage *to = imageFor(side, slot->ahb);
    if (from == nullptr || to == nullptr) return false;
    const int ready = copy(side, from->image, to->image, src.extent, sharpness_);
    if (ready < -1) return false;

    slot->frame = nextFrame_++;
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    const int64_t submitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    ASurfaceTransaction_setOnComplete(t, new Callback{
        shared_, control_, slot->frame, contentNs, submitNs, ready >= 0 ? ::dup(ready) : -1,
    }, onComplete);
    ASurfaceTransaction_setBuffer(t, control_, slot->ahb, ready);  // takes over `ready`
    if (slot->frame == 1) {
        ASurfaceTransaction_setBufferTransparency(t, control_, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
        ASurfaceTransaction_setBufferDataSpace(t, control_, ADATASPACE_SRGB);
        ASurfaceTransaction_setVisibility(t, control_, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
        ASurfaceTransaction_setGeometry(t, control_,
            ARect{0, 0, static_cast<int32_t>(src.extent.width), static_cast<int32_t>(src.extent.height)},
            ARect{0, 0, static_cast<int32_t>(width_), static_cast<int32_t>(height_)},
            ANATIVEWINDOW_TRANSFORM_IDENTITY);
    }
    if (notBeforeNs > 0) ASurfaceTransaction_setDesiredPresentTime(t, notBeforeNs);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
    return true;
}

void DirectPresenter::takeTimings(const std::function<void(const Timing &)> &use) {
    if (shared_ == nullptr) return;
    std::lock_guard<std::mutex> lock(shared_->mu);
    while (!shared_->shown.empty() && signaled(shared_->shown.front().presentFd)) {
        Shared::Shown s = shared_->shown.front();
        shared_->shown.pop_front();
        const Timing t{s.contentNs, s.submitNs, signalTime(s.readyFd), s.latchNs, signalTime(s.presentFd)};
        closeFd(s.readyFd);
        closeFd(s.presentFd);
            if (t.shownNs > 0) use(t);
    }
}

} // namespace lsfg_android
