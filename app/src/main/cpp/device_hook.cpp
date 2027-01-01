// Changes how this library's Vulkan devices are created: our own and framegen's.
//
// - They ask for a high GPU priority. The game usually keeps the GPU busy, and with
//   the same priority our short jobs wait behind its long ones. The amount of work
//   stays the same, only the order changes.
// - They can export fences, so that the screen can wait for framegen's work directly
//   (see direct_presenter.hpp).
//
// framegen creates its device through the shared volk function pointers, which
// volkLoadInstance() fills in. The linker sends that call here (--wrap, see
// CMakeLists.txt), so framegen itself needs no change.

#include "device_hook.hpp"

#include <android/log.h>

#include <algorithm>
#include <cstring>
#include <vector>

#define LOG_TAG "lsfg-vk-device"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

extern "C" void __real_volkLoadInstance(VkInstance instance);

namespace {

PFN_vkCreateDevice realCreateDevice = nullptr;
thread_local lsfg_android::CreatedDevice lastDevice{};

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical,
        const VkDeviceCreateInfo *info, const VkAllocationCallbacks *allocator, VkDevice *device) {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data());

    std::vector<const char *> extensions(info->ppEnabledExtensionNames,
        info->ppEnabledExtensionNames + info->enabledExtensionCount);
    auto enable = [&](const char *name) {
        auto same = [name](const char *e) { return std::strcmp(e, name) == 0; };
        if (std::any_of(extensions.begin(), extensions.end(), same)) return true;
        for (const auto &e : available) {
            if (same(e.extensionName)) {
                extensions.push_back(name);
                return true;
            }
        }
        return false;
    };
    if (enable(VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME)) {
        enable(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
    }
    const bool priority = enable(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME) ||
                          enable(VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME);

    std::vector<VkDeviceQueueCreateInfo> queues(
        info->pQueueCreateInfos, info->pQueueCreateInfos + info->queueCreateInfoCount);
    std::vector<VkDeviceQueueGlobalPriorityCreateInfoKHR> priorities(queues.size());
    for (size_t i = 0; priority && i < queues.size(); ++i) {
        priorities[i] = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
            .pNext = queues[i].pNext,
            .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
        };
        queues[i].pNext = &priorities[i];
    }

    VkDeviceCreateInfo changed = *info;
    changed.pQueueCreateInfos = queues.data();
    changed.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    changed.ppEnabledExtensionNames = extensions.data();
    VkResult r = realCreateDevice(physical, &changed, allocator, device);
    LOGI("device created: %d, high GPU priority asked: %d", (int)r, (int)priority);
    if (r != VK_SUCCESS && priority) {
        // The system may refuse the priority.
        changed.pQueueCreateInfos = info->pQueueCreateInfos;
        r = realCreateDevice(physical, &changed, allocator, device);
    }
    if (r != VK_SUCCESS) r = realCreateDevice(physical, info, allocator, device);
    if (r == VK_SUCCESS) {
        lastDevice = {physical, *device, info->pQueueCreateInfos[0].queueFamilyIndex};
    }
    return r;
}

} // namespace

namespace lsfg_android {
CreatedDevice lastCreatedDevice() { return lastDevice; }
} // namespace lsfg_android

extern "C" void __wrap_volkLoadInstance(VkInstance instance) {
    __real_volkLoadInstance(instance);
    if (vkCreateDevice != nullptr && vkCreateDevice != createDevice) {
        realCreateDevice = vkCreateDevice;
        vkCreateDevice = createDevice;
    }
}
