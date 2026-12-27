#pragma once

// The one FFmpeg Vulkan hw device of the process. The lens decoders, the GPU
// stitch that adopts their device, and a *_vulkan export encoder all run on
// it: one VkDevice instead of one per user, and one set of FFmpeg's queue
// locks, which every submission on the device has to go through. One at a
// time, that is: a device the driver gave up on (VK_ERROR_DEVICE_LOST, after
// a GPU hang or reset) never works again and is replaced by a new one.

#include <atomic>
#include <cstdint>
#include <memory>

struct AVBufferRef;
// Vulkan's handles (vulkan.h), for callers that don't build with it.
struct VkDevice_T;
struct VkPipelineCache_T;

namespace core {

// A new reference to the device (caller unrefs), created on first use and
// kept while the program's SharedVulkanDeviceScope lives; nullptr when it
// can't be created (FFmpeg built without Vulkan, or no driver) or after the
// scope ended. A device found lost here is replaced first. `generation`
// (may be null) gets the device's number for the calls below, 0 with
// nullptr. Thread-safe.
AVBufferRef *sharedVulkanDevice(uint64_t *generation = nullptr);

// The number of the current device: one up each time a lost one is let go.
// Whoever holds an older one has to open on the device afresh. Thread-safe.
uint64_t sharedVulkanGeneration();

// After a failure on device `generation`: whether that device is lost. The
// first to find out lets go of it, so that the next sharedVulkanDevice()
// makes a new one; the lost one is destroyed when its last user has let go
// too. Asks the driver with an empty submission, unless `known` (the caller
// got VK_ERROR_DEVICE_LOST itself). Thread-safe.
bool sharedDeviceLost(uint64_t generation, bool known = false);

// When a clip may be decoded with Vulkan video. A stream the driver's
// decoder hangs on hangs it again, and each hang takes seconds and every
// other user's device with it. So once a device is lost that Vulkan video
// was decoding on, VA-API comes first and Vulkan video gets one more try
// where VA-API can't (the loss may have had another cause); after a second
// loss it isn't used again until the program restarts.
enum class VulkanDecodeOrder {
    First,
    AfterVaapi,
    Off
};
VulkanDecodeOrder vulkanDecodeOrder(); // thread-safe

// sharedVulkanDevice() to decode with Vulkan video on, for a caller whose
// turn for it is `turn`: nullptr also when vulkanDecodeOrder() isn't (or no
// longer) that. Thread-safe.
AVBufferRef *vulkanDecodeDevice(VulkanDecodeOrder turn, uint64_t *generation = nullptr);

// The shared device's pipeline cache if `device` is that device, made on
// first use and kept as long as the device is the current one; nullptr for
// another device or when it can't be made (pipelines are then made without).
// Whoever makes pipelines on the device passes it, so that one made again --
// a clip's stitcher is, at every open and clip change -- isn't compiled
// again: without it the driver forgets a shader when the last pipeline of it
// goes. The pointer is the handle and holds a reference to the device, so
// let go of it before that. Thread-safe, making pipelines with it too.
std::shared_ptr<VkPipelineCache_T> sharedPipelineCache(VkDevice_T *device);

// The shared device's lifetime: declare one first thing in main() of every
// program that may use the device (directly, or through a stitch source or
// an export), so that it's destroyed before main returns, when the last
// other reference has gone too. Not from an exit handler: inside exit(),
// NVIDIA's driver tears down the shader compiler it loaded while running
// before a handler of ours could run, and a background compile of its own
// still going then hangs or crashes the device's destruction. Made without
// one, the device is left to the process's end, and that is said in the log.
class SharedVulkanDeviceScope {
public:
    SharedVulkanDeviceScope();
    ~SharedVulkanDeviceScope();
    SharedVulkanDeviceScope(const SharedVulkanDeviceScope &) = delete;
    SharedVulkanDeviceScope &operator=(const SharedVulkanDeviceScope &) = delete;
};

// The graphics memory of the shared device's GPU, from VK_EXT_memory_budget,
// over its device-local heaps: `budget` is what this process can use now --
// the driver takes off what the desktop and other programs hold, so it
// moves -- and `usage` what this process uses (every device it has on that
// GPU, the viewport's too). Without the extension (or the device) `known`
// is false and the rest 0, said once in the log.
struct GpuMemory {
    bool known = false;
    uint64_t budget = 0;
    uint64_t usage = 0;
    uint64_t headroom() const { return budget > usage ? budget - usage : 0; }
};
// Cheap (a driver query, nothing allocated); thread-safe. Doesn't create the
// device: unknown until something has.
GpuMemory sharedDeviceMemory();

// The headroom to keep free on the graphics card beside the clips: for the
// viewport's swapchain when the window is resized (a rebuild that runs out
// leaves the viewport off until a restart), the desktop, and an encoder. A
// tenth of the budget, at least 512 MiB.
uint64_t gpuMargin(const GpuMemory &m);

// What one clip's decode and stitch take on the graphics card, as playback
// measured its sources when they opened and let go (the largest clip's),
// 0 before any. What a measurement or a job about to open a clip plans
// for. Thread-safe.
void setClipGpuBytes(uint64_t bytes);
uint64_t clipGpuBytes();

// For a job about to open a clip on the GPU, on its own thread, after
// asking playback and the background measurements to make room: waits
// (polling) until the card has room for one more clip beside the margin,
// for at most `maxMs` or until `*cancel`. Returns at once when it has, or
// when there's no budget to tell. Letting go takes them a moment, and a
// job that opens meanwhile finds the memory still taken. True when there's
// room (or no telling).
bool waitForGpuRoom(int maxMs, const std::atomic<bool> *cancel = nullptr);

// A job on the GPU (an export, a still, a subject track, a plate scan) runs
// while one of these lives, on its thread: work that could wait and would
// take graphics memory -- the background measurements, playback trying a
// clip that fell back to the CPU on the GPU again -- waits for it to end.
class GpuJobScope {
public:
    GpuJobScope();
    ~GpuJobScope();
    GpuJobScope(const GpuJobScope &) = delete;
    GpuJobScope &operator=(const GpuJobScope &) = delete;
};
bool gpuJobRunning(); // thread-safe

} // namespace core
