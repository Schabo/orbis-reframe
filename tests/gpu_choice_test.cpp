// The GPU choice (src/core/GpuChoice): the ranking on made-up device lists
// -- the laptops it's for and the machines it mustn't change -- the user's
// GPU over it, the environment variables that keep the loader's order, and
// the real choice on whatever this machine has.

#include "GpuChoice.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

using core::GpuInfo;

GpuInfo gpu(const char *name, core::GpuKind kind, bool h265, bool h264, bool fd = true)
{
    GpuInfo g;
    g.name = name;
    g.kind = kind;
    g.decodeH265 = h265;
    g.decodeH264 = h264;
    g.externalMemoryFd = fd;
    return g;
}

constexpr auto kDiscrete = core::GpuKind::Discrete;
constexpr auto kIntegrated = core::GpuKind::Integrated;
constexpr auto kCpu = core::GpuKind::Processor;

void testRanking()
{
    using V = std::vector<int>;
    // An Intel laptop GPU (Mesa's driver: no Vulkan video by default) listed
    // first by the device-select layer, an NVIDIA card second.
    CHECK(core::rankGpus({gpu("Intel ADL GT2", kIntegrated, false, false),
                          gpu("RTX 3050 Laptop", kDiscrete, true, true)}) == (V{1, 0}));
    // AMD integrated and discrete, both decode: the discrete one.
    CHECK(core::rankGpus({gpu("Radeon 780M", kIntegrated, true, true),
                          gpu("RX 7600M", kDiscrete, true, true)}) == (V{1, 0}));
    // One GPU, and one GPU beside llvmpipe either way round: the GPU.
    CHECK(core::rankGpus({gpu("RTX 5070", kDiscrete, true, true)}) == (V{0}));
    CHECK(core::rankGpus({gpu("RTX 5070", kDiscrete, true, true),
                          gpu("llvmpipe", kCpu, false, false)}) == (V{0, 1}));
    CHECK(core::rankGpus({gpu("llvmpipe", kCpu, false, false),
                          gpu("RTX 5070", kDiscrete, true, true)}) == (V{1, 0}));
    // Decoding H.265 (every X5 mode) beats H.264 only, whatever the kind.
    CHECK(core::rankGpus({gpu("old discrete", kDiscrete, false, true),
                          gpu("new integrated", kIntegrated, true, true)}) == (V{1, 0}));
    // At the same decode, the one the viewport can import frames from.
    CHECK(core::rankGpus({gpu("no fd", kDiscrete, true, true, false),
                          gpu("fd", kDiscrete, true, true, true)}) == (V{1, 0}));
    // Nothing decodes: discrete, then integrated, then the processor; two
    // alike keep the loader's order.
    CHECK(
        core::rankGpus({gpu("llvmpipe", kCpu, false, false), gpu("igpu", kIntegrated, false, false),
                        gpu("dgpu A", kDiscrete, false, false),
                        gpu("dgpu B", kDiscrete, false, false)}) == (V{2, 3, 1, 0}));
    CHECK(core::rankGpus({}).empty());
}

core::GpuInfo withId(core::GpuInfo g, uint8_t uuidByte, uint32_t vendor, uint32_t device)
{
    g.uuid.fill(uuidByte);
    g.vendorId = vendor;
    g.deviceId = device;
    return g;
}

// The user's GPU (View > Graphics card) over the ranking, the environment
// over the user's GPU, and a saved GPU that's gone.
void testPreference()
{
    using V = std::vector<int>;
    const std::vector<GpuInfo> laptop = {
        withId(gpu("Intel ADL GT2", kIntegrated, false, false), 1, 0x8086, 0x46a6),
        withId(gpu("RTX 3050 Laptop", kDiscrete, true, true), 2, 0x10de, 0x25a2),
        withId(gpu("llvmpipe", kCpu, false, false), 3, 0x10005, 0)};
    const core::GpuPreference intel = core::preferenceFor(laptop[0]);

    core::GpuChoice c = core::chooseGpu(laptop, nullptr, nullptr);
    CHECK(c.order == (V{1, 0, 2}) && !c.preferred && !c.preferenceMissing);

    c = core::chooseGpu(laptop, &intel, nullptr);
    CHECK(c.order == (V{0, 1, 2}) && c.preferred && !c.preferenceMissing);
    CHECK(c.preferenceName == "Intel ADL GT2");

    // A variable picks by hand for this run: the loader's order, the saved
    // GPU waits (and isn't missing).
    c = core::chooseGpu(laptop, &intel, "DRI_PRIME");
    CHECK(c.order == (V{0, 1, 2}) && !c.preferred && !c.preferenceMissing);
    const core::GpuPreference nvidia = core::preferenceFor(laptop[1]);
    c = core::chooseGpu(laptop, &nvidia, "DRI_PRIME");
    CHECK(c.bestIndex() == 0 && !c.preferred);

    // Gone (an external GPU unplugged): the ranking's choice, said.
    core::GpuPreference gone = nvidia;
    gone.uuid.fill(9);
    gone.deviceId = 0x2684;
    gone.name = "RTX 4090";
    c = core::chooseGpu(laptop, &gone, nullptr);
    CHECK(c.order == (V{1, 0, 2}) && !c.preferred && c.preferenceMissing);

    // A driver update changed the UUID: found by vendor, device and name.
    core::GpuPreference moved = nvidia;
    moved.uuid.fill(7);
    CHECK(core::findGpu(laptop, moved) == 1);
    c = core::chooseGpu(laptop, &moved, nullptr);
    CHECK(c.bestIndex() == 1 && c.preferred);
    // ... unless two cards are alike: then which one was picked is unknown.
    const std::vector<GpuInfo> twins = {
        withId(gpu("RX 7600", kDiscrete, true, true), 4, 0x1002, 0x7480),
        withId(gpu("RX 7600", kDiscrete, true, true), 5, 0x1002, 0x7480)};
    core::GpuPreference twin = core::preferenceFor(twins[1]);
    CHECK(core::findGpu(twins, twin) == 1);
    twin.uuid.fill(6);
    CHECK(core::findGpu(twins, twin) == -1);
    c = core::chooseGpu(twins, &twin, nullptr);
    CHECK(c.bestIndex() == 0 && c.preferenceMissing);

    // No GPU at all.
    c = core::chooseGpu({}, &intel, nullptr);
    CHECK(c.best() == nullptr && c.preferenceMissing);
}

void testOverride()
{
    const char *vars[] = {"DRI_PRIME", "MESA_VK_DEVICE_SELECT", "__NV_PRIME_RENDER_OFFLOAD",
                          "__VK_LAYER_NV_optimus"};
    for (const char *v : vars)
        unsetenv(v);
    CHECK(core::gpuOverrideVariable() == nullptr);
    for (const char *v : vars) {
        setenv(v, "1", 1);
        const char *got = core::gpuOverrideVariable();
        CHECK(got && std::string(got) == v);
        unsetenv(v);
    }
    setenv("DRI_PRIME", "", 1); // set but empty: not a pick
    CHECK(core::gpuOverrideVariable() == nullptr);
    unsetenv("DRI_PRIME");
}

// Whatever this machine has: the order is every GPU once, and best() is its
// first. Nothing to check without Vulkan.
void testRealChoice()
{
    const core::GpuChoice &c = core::gpuChoice();
    std::printf("  %zu GPU(s) listed\n", c.gpus.size());
    std::vector<int> sorted = c.order;
    std::sort(sorted.begin(), sorted.end());
    std::vector<int> all(c.gpus.size());
    for (int i = 0; i < static_cast<int>(all.size()); ++i)
        all[i] = i;
    CHECK(sorted == all);
    if (!c.gpus.empty()) {
        CHECK(c.best() == &c.gpus[c.bestIndex()]);
        std::printf("  chosen: %s\n", core::describeGpu(*c.best()).c_str());
    } else {
        CHECK(c.best() == nullptr && c.bestIndex() == -1);
    }
}

} // namespace

int main()
{
    testRanking();
    testPreference();
    testOverride();
    testRealChoice();
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("gpu_choice_test: all checks passed\n");
    return 0;
}
