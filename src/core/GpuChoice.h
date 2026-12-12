#pragma once

// Which GPU the app runs on, chosen once for the whole process. The viewport,
// the shared decode / stitch device, the standalone stitcher, the VA-API
// encoder and the plate scan each open their own Vulkan instance (or none),
// and the loader's first device isn't the right one on a laptop with two
// GPUs: Mesa's device-select layer puts the GPU driving the display first,
// usually an integrated one that can't decode video (Mesa's Intel driver
// exposes no Vulkan video by default). Everything takes this choice instead,
// so the decoded lens frames reach the viewport on the GPU that made them.
//
// Needs only Vulkan (no Qt, no FFmpeg): the headless stitcher links it too. The
// header itself doesn't include Vulkan's, so code that sees Vulkan through
// another library's own declarations (ncnn's) can include it; the two
// handles below are declared as every Vulkan header declares them.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;

namespace core {

// VkPhysicalDeviceType, best first.
enum class GpuKind {
    Discrete,
    Integrated,
    Virtual,
    Other,
    Processor
};

using GpuUuid = std::array<uint8_t, 16>; // VkPhysicalDeviceIDProperties::deviceUUID

// One GPU as the choice sees it: what the queries found, no handles kept.
struct GpuInfo {
    std::string name;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    GpuKind kind = GpuKind::Other;
    GpuUuid uuid{};
    // Vulkan video decode: the codec's extension and a decode queue family
    // that does that codec.
    bool decodeH265 = false;
    bool decodeH264 = false;
    // VK_KHR_external_memory_fd: the viewport imports the decoded lens
    // frames through it instead of copying them through the processor.
    bool externalMemoryFd = false;
    // The DRM render node (/dev/dri/renderD<renderMinor>), from
    // VK_EXT_physical_device_drm; false when the driver doesn't say.
    bool hasRenderNode = false;
    int64_t renderMajor = 0;
    int64_t renderMinor = 0;
};

// The GPUs best first, as indices into `gpus` (listed in the loader's
// order): one that decodes H.265 video, then H.264, then none; at the same
// decode, one with external memory first; then by GpuKind (llvmpipe is a
// Processor); then the loader's order. Pure.
std::vector<int> rankGpus(const std::vector<GpuInfo> &gpus);

// The environment variable that picks the GPU by hand (DRI_PRIME,
// MESA_VK_DEVICE_SELECT, __NV_PRIME_RENDER_OFFLOAD, __VK_LAYER_NV_optimus)
// when one is set, else nullptr. With one set the loader's order is kept, so
// the hand pick wins.
const char *gpuOverrideVariable();

// The GPU the user picked (View ▸ Graphics card), as the app saves it: the
// UUID, and what finds the GPU again if a driver update changes its UUID.
struct GpuPreference {
    GpuUuid uuid{};
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    std::string name;
};
GpuPreference preferenceFor(const GpuInfo &gpu);

// Where `p` is in `gpus`: the GPU with its UUID, else the one GPU with its
// vendor, device ID and name; -1 when neither (or two alike) is there.
int findGpu(const std::vector<GpuInfo> &gpus, const GpuPreference &p);

struct GpuChoice {
    std::vector<GpuInfo> gpus; // the loader's order
    std::vector<int> order;    // best first; empty: no GPU
    // The loader's order kept because gpuOverrideVariable() was set.
    const char *overrideVariable = nullptr;
    // The user's GPU is first (it's there, and no variable overrode it).
    bool preferred = false;
    // The user picked a GPU that isn't here: the ranking's choice instead.
    bool preferenceMissing = false;
    std::string preferenceName; // the user's GPU, when one is set

    // The chosen GPU, nullptr without one.
    const GpuInfo *best() const { return order.empty() ? nullptr : &gpus[order.front()]; }
    // Its place in the loader's order (what FFmpeg's device string takes),
    // -1 without one.
    int bestIndex() const { return order.empty() ? -1 : order.front(); }
};

// The choice over `gpus` (the loader's order): with `overrideVariable` set,
// the loader's order; else rankGpus(), with `preferred` (nullptr: none)
// moved first when findGpu() finds it. Pure.
GpuChoice chooseGpu(std::vector<GpuInfo> gpus, const GpuPreference *preferred,
                    const char *overrideVariable);

// The GPU the user picked, for gpuChoice() to take; the app calls it at
// startup before anything asks for the choice. Too late after that (the
// choice is made once): logged and ignored.
void setPreferredGpu(const GpuPreference &preferred);

// The choice (chooseGpu() over the GPUs Vulkan lists, the user's GPU and the
// environment), made on first use from a short-lived Vulkan instance of its
// own and kept for the process. Says which GPU it took and why on stderr
// when there's more than one to take (with ORBIS_VERBOSE=1 always).
// Thread-safe.
const GpuChoice &gpuChoice();

// What `instance` lists, in its order. `instance` must be Vulkan 1.1 or have
// VK_KHR_get_physical_device_properties2.
std::vector<GpuInfo> listGpus(VkInstance instance);

// `instance`'s physical devices in gpuChoice()'s order, matched by device
// UUID (each instance has its own handles); any the choice didn't see come
// last, in the loader's order.
std::vector<VkPhysicalDevice> rankedDevices(VkInstance instance);

// The device UUID of `phys` (Vulkan 1.1).
GpuUuid deviceUuid(VkPhysicalDevice phys);

// "NVIDIA GeForce RTX 3050 Laptop GPU (discrete, decodes H.265)": for logs
// and Help > About.
std::string describeGpu(const GpuInfo &gpu);

} // namespace core
