#include "VulkanHwDevice.h"

#include "GpuChoice.h"

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/version.h>
}

#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace core {

namespace {

std::mutex g_mx;
AVBufferRef *g_device = nullptr; // guarded by g_mx
// g_device's pipelines' (sharedPipelineCache), guarded by g_mx; goes when
// g_device does.
std::shared_ptr<VkPipelineCache_T> g_pipelineCache;
// g_device's number; written under g_mx.
std::atomic<uint64_t> g_generation{1};
// Guarded by g_mx: whether g_device was given out to decode video on, and how
// many devices were lost that had been.
bool g_decodedOn = false;
int g_decodeLosses = 0;
// SharedVulkanDeviceScope's state, guarded by g_mx: whether one is live, and
// whether one has ended (no device after that).
bool g_scoped = false;
bool g_ended = false;

// Whether `phys` has VK_EXT_memory_budget. The query below only needs the
// extension supported, not enabled on the device (a physical-device query).
bool HasMemoryBudget(VkPhysicalDevice phys)
{
    uint32_t n = 0;
    if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr) != VK_SUCCESS)
        return false;
    std::vector<VkExtensionProperties> ext(n);
    if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, ext.data()) != VK_SUCCESS)
        return false;
    for (const VkExtensionProperties &e : ext)
        if (std::strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0)
            return true;
    return false;
}

// Whether the driver has given up on `hw`'s device: an empty submission, which
// does nothing on a device that works.
bool SubmitSaysLost(AVBufferRef *hw)
{
    auto *dctx = reinterpret_cast<AVHWDeviceContext *>(hw->data);
    auto *vk = static_cast<AVVulkanDeviceContext *>(dctx->hwctx);
    if (vk->nb_qf < 1)
        return false;
    const auto family = static_cast<uint32_t>(vk->qf[0].idx);
    VkQueue queue = VK_NULL_HANDLE;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(60, 32, 100)
    const VkDeviceQueueCreateFlags flags = vk->queue_flags;
#else
    const VkDeviceQueueCreateFlags flags = 0; // older FFmpeg creates its queues without flags
#endif
    if (flags) {
        // vkGetDeviceQueue gives no queue that was created with flags.
        VkDeviceQueueInfo2 qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
        qi.flags = flags;
        qi.queueFamilyIndex = family;
        vkGetDeviceQueue2(vk->act_dev, &qi, &queue);
    } else {
        vkGetDeviceQueue(vk->act_dev, family, 0, &queue);
    }
    if (!queue)
        return false;
    // Deprecated for VK_KHR_internally_synchronized_queues; FFmpeg itself
    // still locks with it.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    const auto lock = vk->lock_queue;
    const auto unlock = vk->unlock_queue;
#pragma GCC diagnostic pop
    if (lock)
        lock(dctx, family, 0);
    const VkResult r = vkQueueSubmit(queue, 0, nullptr, VK_NULL_HANDLE);
    if (unlock)
        unlock(dctx, family, 0);
    return r == VK_ERROR_DEVICE_LOST;
}

// Whether `hw`'s device has a queue that decodes video.
bool DecodesVideo(AVBufferRef *hw)
{
    const auto *dctx = reinterpret_cast<const AVHWDeviceContext *>(hw->data);
    const auto *vk = static_cast<const AVVulkanDeviceContext *>(dctx->hwctx);
    for (int i = 0; i < vk->nb_qf; ++i)
        if (vk->qf[i].flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR)
            return true;
    return false;
}

// Lets go of the lost device `generation`, unless another thread has.
void Retire(uint64_t generation)
{
    AVBufferRef *old = nullptr;
    std::shared_ptr<VkPipelineCache_T> oldCache;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (!g_device || generation != g_generation)
            return;
        old = std::exchange(g_device, nullptr);
        oldCache = std::exchange(g_pipelineCache, nullptr);
        ++g_generation;
        if (std::exchange(g_decodedOn, false))
            ++g_decodeLosses;
        std::fprintf(stderr,
                     "[gpu] the graphics card was reset (the Vulkan device is lost); going on "
                     "with a new device%s\n",
                     g_decodeLosses == 0   ? ""
                     : g_decodeLosses == 1 ? ", decoding with VA-API before Vulkan video"
                                           : ", without Vulkan video decode until a restart");
    }
    oldCache.reset();
    av_buffer_unref(&old); // destroys the device when nobody else has it
}

VulkanDecodeOrder OrderLocked()
{
    return g_decodeLosses == 0   ? VulkanDecodeOrder::First
           : g_decodeLosses == 1 ? VulkanDecodeOrder::AfterVaapi
                                 : VulkanDecodeOrder::Off;
}

// The current device, made if there's none: a new reference and its number.
// `made`: it's new.
AVBufferRef *CurrentDevice(uint64_t &generation, bool &made)
{
    std::lock_guard<std::mutex> lk(g_mx);
    generation = 0;
    made = false;
    if (g_ended)
        return nullptr;
    if (!g_device) {
        made = true;
        // FFmpeg's device string is the place in the loader's order, which
        // its own instance shares with the choice's in this process; the
        // UUID check below catches a list that came out different.
        const GpuChoice &choice = gpuChoice();
        const std::string index =
            choice.bestIndex() >= 0 ? std::to_string(choice.bestIndex()) : std::string();
        if (av_hwdevice_ctx_create(&g_device, AV_HWDEVICE_TYPE_VULKAN,
                                   index.empty() ? nullptr : index.c_str(), nullptr, 0) < 0) {
            g_device = nullptr;
        } else {
            if (!g_scoped)
                std::fprintf(stderr, "[gpu] the Vulkan device was made with no "
                                     "SharedVulkanDeviceScope in main(); it's left to the "
                                     "process's end\n");
            if (const GpuInfo *best = choice.best()) {
                const auto *dctx = reinterpret_cast<const AVHWDeviceContext *>(g_device->data);
                const VkPhysicalDevice phys =
                    static_cast<const AVVulkanDeviceContext *>(dctx->hwctx)->phys_dev;
                if (deviceUuid(phys) != best->uuid) {
                    VkPhysicalDeviceProperties props{};
                    vkGetPhysicalDeviceProperties(phys, &props);
                    std::fprintf(stderr,
                                 "[gpu] FFmpeg's Vulkan device %s is %s, not the chosen %s; "
                                 "decoding there\n",
                                 index.c_str(), props.deviceName, best->name.c_str());
                }
            }
        }
    }
    AVBufferRef *ref = g_device ? av_buffer_ref(g_device) : nullptr;
    if (ref)
        generation = g_generation;
    return ref;
}

} // namespace

AVBufferRef *sharedVulkanDevice(uint64_t *generation)
{
    for (;;) {
        uint64_t number = 0;
        bool made = false;
        AVBufferRef *hw = CurrentDevice(number, made);
        if (!hw || made || !SubmitSaysLost(hw)) {
            if (generation)
                *generation = number;
            return hw;
        }
        av_buffer_unref(&hw);
        Retire(number);
    }
}

uint64_t sharedVulkanGeneration() { return g_generation; }

bool sharedDeviceLost(uint64_t generation, bool known)
{
    if (generation == 0)
        return false; // there was no device
    AVBufferRef *hw = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (generation != g_generation)
            return true;
        if (!g_device)
            return false; // the scope has ended
        hw = av_buffer_ref(g_device);
    }
    const bool lost = known || (hw && SubmitSaysLost(hw));
    av_buffer_unref(&hw);
    if (lost)
        Retire(generation);
    return lost;
}

VulkanDecodeOrder vulkanDecodeOrder()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return OrderLocked();
}

AVBufferRef *vulkanDecodeDevice(VulkanDecodeOrder turn, uint64_t *generation)
{
    if (generation)
        *generation = 0;
    for (;;) {
        uint64_t number = 0;
        AVBufferRef *hw = sharedVulkanDevice(&number);
        if (!hw)
            return nullptr;
        bool allowed = false;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            allowed = turn != VulkanDecodeOrder::Off && OrderLocked() == turn;
            if (allowed && number == g_generation) {
                g_decodedOn = g_decodedOn || DecodesVideo(hw);
                if (generation)
                    *generation = number;
                return hw;
            }
        }
        av_buffer_unref(&hw);
        if (!allowed)
            return nullptr;
        // Lost to another thread's failure meanwhile: the one after it.
    }
}

std::shared_ptr<VkPipelineCache_T> sharedPipelineCache(VkDevice device)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_device || !device)
        return nullptr;
    const auto *dctx = reinterpret_cast<const AVHWDeviceContext *>(g_device->data);
    if (static_cast<const AVVulkanDeviceContext *>(dctx->hwctx)->act_dev != device)
        return nullptr;
    if (!g_pipelineCache) {
        VkPipelineCacheCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        VkPipelineCache cache = VK_NULL_HANDLE;
        if (vkCreatePipelineCache(device, &ci, nullptr, &cache) != VK_SUCCESS)
            return nullptr;
        AVBufferRef *hw = av_buffer_ref(g_device);
        if (!hw) {
            vkDestroyPipelineCache(device, cache, nullptr);
            return nullptr;
        }
        g_pipelineCache = {cache, [hw, device](VkPipelineCache c) {
                               vkDestroyPipelineCache(device, c, nullptr);
                               AVBufferRef *ref = hw;
                               av_buffer_unref(&ref);
                           }};
    }
    return g_pipelineCache;
}

SharedVulkanDeviceScope::SharedVulkanDeviceScope()
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_scoped = true;
}

SharedVulkanDeviceScope::~SharedVulkanDeviceScope()
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_scoped = false;
    g_ended = true;
    if (!g_device)
        return;
    g_pipelineCache.reset(); // holds a reference
    // Whoever still holds a reference keeps the device until they let go;
    // at this point that's a leak, left to the process's end.
    if (av_buffer_get_ref_count(g_device) > 1)
        std::fprintf(stderr, "[gpu] the Vulkan device is still in use at the end of main(); "
                             "it's left to the process's end\n");
    av_buffer_unref(&g_device);
}

GpuMemory sharedDeviceMemory()
{
    // Held through the queries: a lost device can be let go meanwhile, and
    // its instance, which `phys` belongs to, goes with it.
    std::unique_ptr<AVBufferRef, void (*)(AVBufferRef *)> hw(
        nullptr, [](AVBufferRef *r) { av_buffer_unref(&r); });
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_device)
            hw.reset(av_buffer_ref(g_device));
    }
    if (!hw)
        return {};
    const auto *dctx = reinterpret_cast<const AVHWDeviceContext *>(hw->data);
    const VkPhysicalDevice phys = static_cast<const AVVulkanDeviceContext *>(dctx->hwctx)->phys_dev;
    // The same GPU every time, whichever device is on it.
    static const bool hasBudget = [phys] {
        const bool has = HasMemoryBudget(phys);
        if (!has)
            std::fprintf(stderr, "[gpu memory] the driver doesn't report the graphics memory "
                                 "budget (VK_EXT_memory_budget); keeping only the clips in "
                                 "use on the graphics card\n");
        return has;
    }();
    if (!hasBudget)
        return {};
    VkPhysicalDeviceMemoryBudgetPropertiesEXT mb{};
    mb.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 mp{};
    mp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    mp.pNext = &mb;
    vkGetPhysicalDeviceMemoryProperties2(phys, &mp);
    GpuMemory m;
    for (uint32_t i = 0; i < mp.memoryProperties.memoryHeapCount; ++i) {
        if (!(mp.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            continue;
        m.budget += mb.heapBudget[i];
        m.usage += mb.heapUsage[i];
    }
    m.known = m.budget > 0;
    return m;
}

uint64_t gpuMargin(const GpuMemory &m)
{
    return std::max<uint64_t>(uint64_t(512) << 20, m.budget / 10);
}

namespace {
std::atomic<uint64_t> g_clipBytes{0};
}

void setClipGpuBytes(uint64_t bytes) { g_clipBytes.store(bytes); }

uint64_t clipGpuBytes() { return g_clipBytes.load(); }

namespace {
std::atomic<int> g_jobs{0};
}

GpuJobScope::GpuJobScope() { g_jobs.fetch_add(1); }

GpuJobScope::~GpuJobScope() { g_jobs.fetch_sub(1); }

bool gpuJobRunning() { return g_jobs.load() > 0; }

bool waitForGpuRoom(int maxMs, const std::atomic<bool> *cancel)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
    for (;;) {
        const GpuMemory m = sharedDeviceMemory();
        if (!m.known || m.headroom() >= gpuMargin(m) + clipGpuBytes())
            return true;
        if ((cancel && cancel->load()) || std::chrono::steady_clock::now() >= until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

} // namespace core
