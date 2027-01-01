// The GPU stitch (fisheye_stitch.comp) against the CPU's
// (orbiscore::FisheyeStitcher::renderEquirect) on the same synthetic lens
// pictures, for each lens model: an X5's MEI lenses, and the DJI Avata 360's
// theta-polynomial ones with their tangential pair. A different projection
// moves the pattern and shows as a large difference; the two paths differ
// only by float rounding and the GPU's 8-bit sampling.
// Also: a seam flow that moves samples past a lens's edge leaves no hole,
// the privacy blur with more regions than the stitch once held, and
// a stitcher adopting a device another thread submits to takes the
// queue's lock for its own setup's submits and its teardown, and a stitch
// whose GPU work doesn't finish in time fails without reusing what that work
// still holds (the test links with -Wl,--wrap for the Vulkan calls below).
// Standalone; the exit code is the failure count, 77 (skipped) without a
// Vulkan device.

#include "GpuChoice.h" // core::rankedDevices
#include "PaneLayout.h"
#include "VulkanFisheyeStitcher.h"

#include <orbis-core/insta360/Calibration.h>
#include <orbis-core/stitch/FisheyeProjection.h>
#include <orbis-core/stitch/SeamFlow.h>
#include <orbis-core/Image.h>

#include <orbis-core/Ycbcr.h>

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

// Stand-ins for the stitcher's fence waits, resets and submits (linked
// with --wrap): they pass straight on, but count, and a test can shorten
// the waits, have the next one report a lost device, or lose the device
// during a wait.
namespace vkfaults {
uint64_t waitCapNs = 0; // nonzero: no wait is longer
int loseNext = 0;       // the next this many waits report VK_ERROR_DEVICE_LOST
// From then on the device is lost, which a wait reports as Mesa's drivers do:
// only when it ends, by its fence or its timeout.
std::optional<std::chrono::steady_clock::time_point> lostFrom;
int submits = 0, fenceResets = 0, cmdResets = 0;
} // namespace vkfaults

extern "C" {
VkResult __real_vkWaitForFences(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
VkResult __real_vkResetFences(VkDevice, uint32_t, const VkFence *);
VkResult __real_vkResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags);
VkResult __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);

VkResult __wrap_vkWaitForFences(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all,
                                uint64_t timeout)
{
    if (vkfaults::loseNext > 0) {
        --vkfaults::loseNext;
        __real_vkWaitForFences(dev, n, f, all, timeout); // the work itself ends
        return VK_ERROR_DEVICE_LOST;
    }
    if (vkfaults::waitCapNs)
        timeout = std::min(timeout, vkfaults::waitCapNs);
    const VkResult r = __real_vkWaitForFences(dev, n, f, all, timeout);
    if (vkfaults::lostFrom && std::chrono::steady_clock::now() >= *vkfaults::lostFrom)
        return VK_ERROR_DEVICE_LOST;
    return r;
}
VkResult __wrap_vkResetFences(VkDevice dev, uint32_t n, const VkFence *f)
{
    ++vkfaults::fenceResets;
    return __real_vkResetFences(dev, n, f);
}
VkResult __wrap_vkResetCommandBuffer(VkCommandBuffer c, VkCommandBufferResetFlags flags)
{
    ++vkfaults::cmdResets;
    return __real_vkResetCommandBuffer(c, flags);
}
VkResult __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    ++vkfaults::submits;
    return __real_vkQueueSubmit(q, n, si, f);
}
}

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

constexpr int kLens = 512; // the synthetic lens pictures' side
constexpr int kEqW = 1024;

// A smooth pattern that differs per lens and per channel, so a lens sampled
// in the wrong place shows.
orbiscore::Image Pattern(int lens)
{
    orbiscore::Image im;
    im.alloc(kLens, kLens);
    for (int y = 0; y < kLens; ++y)
        for (int x = 0; x < kLens; ++x) {
            uint8_t *p = &im.rgb[(static_cast<size_t>(y) * kLens + x) * 3];
            p[0] = static_cast<uint8_t>(128 + 100 * std::sin(x / 9.0 + lens));
            p[1] = static_cast<uint8_t>(128 + 100 * std::sin(y / 11.0 - lens));
            p[2] = static_cast<uint8_t>(128 + 100 * std::sin((x + y) / 15.0));
        }
    return im;
}

// Mean absolute difference per channel between the CPU's equirect and the
// GPU's (RGBA), over the pixels either path covers.
double Compare(const orbiscore::FisheyeStitcher &st, render::VulkanFisheyeStitcher &gpu)
{
    const orbiscore::Image l0 = Pattern(0), l1 = Pattern(1);
    const orbiscore::Image cpu = st.renderEquirect(l0, l1, kEqW);
    std::vector<uint8_t> out;
    std::string err;
    if (!gpu.stitch(l0.rgb.data(), l1.rgb.data(), st.gpuParams(), cpu.w, cpu.h, out, err)) {
        std::printf("FAIL  GPU stitch: %s\n", err.c_str());
        ++g_failures;
        return 1e9;
    }
    double sum = 0;
    size_t n = 0;
    for (size_t i = 0; i < static_cast<size_t>(cpu.w) * cpu.h; ++i)
        for (int c = 0; c < 3; ++c) {
            sum +=
                std::abs(static_cast<int>(cpu.rgb[i * 3 + c]) - static_cast<int>(out[i * 4 + c]));
            ++n;
        }
    return n ? sum / n : 1e9;
}

// An X5's two lenses in the 10752 x 5376 side-by-side frame.
orbiscore::CameraCalibration x5Lenses()
{
    orbiscore::CameraCalibration c;
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt e;
        e.xi = 2, e.w = 10752, e.h = 5376, e.focalRefW = 5312;
        e.fx = 4294.03 - 16 * i, e.fy = 4293.86 - 16 * i;
        e.cx = 2703.31 + 5370 * i, e.cy = 2684.03 + 8 * i;
        e.yaw = 0.24 - 0.33 * i, e.pitch = 0.07 - 0.2 * i, e.roll = 89.99 - 1.4 * i;
        e.k[0] = 0.23, e.k[1] = 1.6, e.k[2] = -1.24, e.k[3] = -3.17;
        e.p[0] = -0.0014, e.p[1] = 0.0004;
        e.s[0] = -0.004, e.s[1] = -0.003, e.s[2] = 0.002, e.s[3] = 0.0004;
        c.lensesExt.push_back(e);
    }
    return c;
}

orbiscore::StitchParams insta360Params()
{
    orbiscore::StitchParams insta360;
    for (int i = 0; i < 2; ++i)
        insta360.lensPose[i] = orbiscore::Insta360LensPose(i);
    return insta360;
}

void testMei(render::VulkanFisheyeStitcher &gpu)
{
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    const double d = Compare(st, gpu);
    std::printf("MEI: mean difference %.3f levels\n", d);
    CHECK(d < 1.0);
}

// The tangential terms growing with r^2 (LensCalibExt::pr, the X4 Air's
// reading): both paths bend the lenses alike, and the terms move the
// picture, so the comparison would see them missing on either.
void testGrowingTangential(render::VulkanFisheyeStitcher &gpu)
{
    orbiscore::CameraCalibration c = x5Lenses();
    const double pr[2][2] = {{0.03, -0.05}, {-0.04, 0.02}};
    for (int i = 0; i < 2; ++i)
        c.lensesExt[i].pr[0] = pr[i][0], c.lensesExt[i].pr[1] = pr[i][1];
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, kLens, kLens, insta360Params()));
    const double d = Compare(st, gpu);
    std::printf("MEI, tangential growing with r^2: mean difference %.3f levels\n", d);
    CHECK(d < 1.0);

    orbiscore::FisheyeStitcher plain;
    CHECK(plain.configure(x5Lenses(), kLens, kLens, insta360Params()));
    const orbiscore::Image a = st.renderEquirect(Pattern(0), Pattern(1), kEqW);
    const orbiscore::Image b = plain.renderEquirect(Pattern(0), Pattern(1), kEqW);
    double diff = 0;
    for (size_t i = 0; i < a.rgb.size(); ++i)
        diff += std::abs(static_cast<int>(a.rgb[i]) - static_cast<int>(b.rgb[i]));
    std::printf("  against none: %.3f levels\n", diff / a.rgb.size());
    CHECK(diff / a.rgb.size() > 1.0);
}

void testThetaPoly(render::VulkanFisheyeStitcher &gpu)
{
    // The Avata 360's pair (docs/formats/dji-360.md §2.1), each in one half
    // of a side-by-side frame of its 3840 calibration frames, and its pose:
    // the master as it is, the slave a half turn about y with the file's
    // small deviation (as a reader puts the whole pose in the mount).
    orbiscore::CameraCalibration c;
    const double fx[2] = {1039.390, 1035.882}, fy[2] = {1039.506, 1036.047};
    const double cx[2] = {1933.663, 1907.738}, cy[2] = {1912.346, 1924.519};
    const double k[2][4] = {{0.07275, -0.02460, 0.01725, -0.00826},
                            {0.09104, -0.04372, 0.02720, -0.01079}};
    const double p[2][2] = {{0.00022, -0.00184}, {0.00005, 0.00054}};
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt e;
        e.fx = fx[i], e.fy = fy[i], e.cx = cx[i] + 3840 * i, e.cy = cy[i];
        std::copy(k[i], k[i] + 4, e.k);
        e.p[0] = p[i][0], e.p[1] = p[i][1];
        e.w = 7680, e.h = 3840, e.focalRefW = 3840;
        c.lensesExt.push_back(e);
    }
    orbiscore::StitchParams params;
    params.lensModel = orbiscore::LensModel::ThetaPoly;
    params.thetaK5[0] = 0.00108, params.thetaK5[1] = 0.00132;
    params.lensPose[0] = orbiscore::LensPose{};
    const orbiscore::Mat3 m = orbiscore::mul(orbiscore::rotY(3.13), orbiscore::rotX(0.004));
    for (int r = 0; r < 3; ++r)
        for (int col = 0; col < 3; ++col)
            params.lensPose[1].mount[r * 3 + col] = m.m[r][col];
    params.lensPose[1].rollZeroDeg = 0;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, kLens, kLens, params));
    const double d = Compare(st, gpu);
    std::printf("theta-polynomial: mean difference %.3f levels\n", d);
    CHECK(d < 1.0);

    // With lens masks (orbiscore::LensMask) as the Avata's body makes them: each
    // lens sees its camera from 92-94 deg off its axis over a third of its
    // picture. Both paths leave it out alike, and it changes the picture.
    orbiscore::StitchParams masked = params;
    for (int i = 0; i < 2; ++i) {
        masked.lensMask[i].clearDeg.assign(180, 0.0);
        for (int s = 0; s < 60; ++s)
            masked.lensMask[i].clearDeg[(110 + s + 15 * i) % 180] = 92.0 + 2.0 * std::sin(s / 9.0);
    }
    orbiscore::FisheyeStitcher maskSt;
    CHECK(maskSt.configure(c, kLens, kLens, masked));
    CHECK(maskSt.gpuParams().maskActive == 1);
    const double dm = Compare(maskSt, gpu);
    std::printf("theta-polynomial, lens masks: mean difference %.3f levels\n", dm);
    CHECK(dm < 1.0);
    {
        const orbiscore::Image a = st.renderEquirect(Pattern(0), Pattern(1), kEqW);
        const orbiscore::Image b = maskSt.renderEquirect(Pattern(0), Pattern(1), kEqW);
        size_t changed = 0;
        for (size_t i = 0; i < a.rgb.size(); ++i)
            changed += a.rgb[i] != b.rgb[i];
        CHECK(changed > a.rgb.size() / 200); // the masked stretch of the seam
    }

    // The same lenses read as MEI land elsewhere: the comparison would see it.
    orbiscore::StitchParams wrong = params;
    wrong.lensModel = orbiscore::LensModel::Mei;
    for (orbiscore::LensCalibExt &e : c.lensesExt)
        e.xi = 1.0;
    orbiscore::FisheyeStitcher meiSt;
    CHECK(meiSt.configure(c, kLens, kLens, wrong));
    const orbiscore::Image cpuA = st.renderEquirect(Pattern(0), Pattern(1), kEqW);
    const orbiscore::Image cpuB = meiSt.renderEquirect(Pattern(0), Pattern(1), kEqW);
    double diff = 0;
    for (size_t i = 0; i < cpuA.rgb.size(); ++i)
        diff += std::abs(static_cast<int>(cpuA.rgb[i]) - static_cast<int>(cpuB.rgb[i]));
    CHECK(diff / cpuA.rgb.size() > 10.0);
}

// The seam flow moving a lens's sample past what that lens sees, where the
// narrow fade asks only that lens: the other lens fills in at its own share
// of the flow, and where the flow moves both out, the template does -- no
// black pixel, and both paths alike.
void testFlowPastLensEdge(render::VulkanFisheyeStitcher &gpu)
{
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    auto field = std::make_shared<orbiscore::SeamFlowField>();
    field->grid = orbiscore::SeamFlowGridFor(st);
    const int C = field->grid.cols, R = field->grid.rows;
    CHECK(C > 0 && R > 1);
    field->v.assign(static_cast<size_t>(R) * C * 4, 0.0f);
    field->fade.assign(C, 0.0f); // the narrow fade all round
    // Half the flow on the seam is 15 deg, past the 10 deg either lens sees.
    const float out = static_cast<float>(30.0 * std::numbers::pi / 180.0);
    for (int y = 0; y < R; ++y)
        for (int x = C / 8; x < 7 * C / 8; ++x) {
            float *f = &field->v[(static_cast<size_t>(y) * C + x) * 4];
            if (x < 5 * C / 8)
                f[1] = -out; // lens 0 out
            if (x >= 3 * C / 8)
                f[3] = out; // lens 1 out; between them, both
        }
    const std::vector<float> none(orbiscore::kSeamDepthBins * 3, 0.0f);
    const orbiscore::Image l0 = Pattern(0), l1 = Pattern(1);
    orbiscore::Image cpu;
    cpu.alloc(kEqW, kEqW / 2);
    st.renderEquirect(l0, l1, cpu, nullptr, nullptr, nullptr, 0, none.data(), field.get(),
                      none.data());
    orbiscore::StitchGpuParams p = st.gpuParams();
    p.seamFlow = field;
    p.seamColourActive = 1;
    std::vector<uint8_t> got;
    std::string err;
    if (!gpu.stitch(l0.rgb.data(), l1.rgb.data(), p, cpu.w, cpu.h, got, err)) {
        std::printf("FAIL  GPU stitch: %s\n", err.c_str());
        ++g_failures;
        return;
    }
    // The pattern is never darker than 28.
    int black[2] = {0, 0};
    double sum = 0;
    const size_t n = static_cast<size_t>(cpu.w) * cpu.h;
    for (size_t i = 0; i < n; ++i) {
        int top[2] = {0, 0};
        for (int c = 0; c < 3; ++c) {
            const int a = cpu.rgb[i * 3 + c], b = got[i * 4 + c];
            top[0] = std::max(top[0], a);
            top[1] = std::max(top[1], b);
            sum += std::abs(a - b);
        }
        black[0] += top[0] < 10;
        black[1] += top[1] < 10;
    }
    std::printf("flow past the lens's edge: black pixels CPU %d, GPU %d; mean difference %.3f\n",
                black[0], black[1], sum / (3.0 * n));
    CHECK(black[0] == 0);
    CHECK(black[1] == 0);
    CHECK(sum / (3.0 * n) < 1.0);
}

// More privacy regions than the 64 the stitch's uniform buffer once held:
// the GPU blurs the 200th as the CPU does, and refuses a frame with one past
// orbiscore::kMaxBlurQuads rather than leaving any out.
void testManyBlurRegions(render::VulkanFisheyeStitcher &gpu)
{
    // Region k of a grid round the sphere: 8 x 4 deg, 20 to a row 18 deg
    // apart, rows 10 deg apart from -60 deg up, none touching another.
    auto quadAt = [](int k) {
        auto dirOf = [](double lonDeg, double latDeg, float out[3]) {
            const double lon = lonDeg * std::numbers::pi / 180.0;
            const double lat = latDeg * std::numbers::pi / 180.0;
            out[0] = static_cast<float>(std::cos(lat) * std::sin(lon));
            out[1] = static_cast<float>(std::sin(lat));
            out[2] = static_cast<float>(-std::cos(lat) * std::cos(lon));
        };
        const double lon = -171.0 + 18.0 * (k % 20), lat = -60.0 + 10.0 * (k / 20);
        orbiscore::BlurQuad q;
        dirOf(lon, lat, q.corner[0]);
        dirOf(lon + 8.0, lat, q.corner[1]);
        dirOf(lon + 8.0, lat - 4.0, q.corner[2]);
        dirOf(lon, lat - 4.0, q.corner[3]);
        return q;
    };
    auto prepared = [&](int from, int to) {
        std::vector<orbiscore::BlurQuad> qs;
        for (int k = from; k < to; ++k)
            qs.push_back(quadAt(k));
        std::vector<orbiscore::BlurQuadFrame> f;
        orbiscore::prepareBlurQuads(qs, f);
        return f;
    };
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    // A fine checker, which the blur flattens.
    orbiscore::Image l0, l1;
    for (orbiscore::Image *im : {&l0, &l1}) {
        im->alloc(kLens, kLens);
        for (int y = 0; y < kLens; ++y)
            for (int x = 0; x < kLens; ++x)
                for (int c = 0; c < 3; ++c)
                    im->rgb[(static_cast<size_t>(y) * kLens + x) * 3 + c] =
                        ((x / 3 + y / 3 + c) & 1) ? 220 : 40;
    }
    auto cpu = [&](const std::vector<orbiscore::BlurQuadFrame> &b) {
        orbiscore::Image eq;
        eq.alloc(kEqW, kEqW / 2);
        st.renderEquirect(l0, l1, eq, nullptr, nullptr, b.data(), static_cast<int>(b.size()));
        return eq;
    };
    auto gpuStitch = [&](const std::vector<orbiscore::BlurQuadFrame> &b, std::string &err) {
        orbiscore::StitchGpuParams p = st.gpuParams();
        p.blur = b;
        std::vector<uint8_t> out;
        if (!gpu.stitch(l0.rgb.data(), l1.rgb.data(), p, kEqW, kEqW / 2, out, err))
            out.clear();
        return out;
    };
    constexpr int kMany = 200;
    const orbiscore::Image cpuPlain = cpu({}), cpuLast = cpu(prepared(kMany - 1, kMany));
    const orbiscore::Image cpuAll = cpu(prepared(0, kMany));
    std::string err;
    const std::vector<uint8_t> gpuPlain = gpuStitch({}, err),
                               gpuAll = gpuStitch(prepared(0, kMany), err);
    CHECK(!gpuPlain.empty() && !gpuAll.empty());
    if (gpuPlain.empty() || gpuAll.empty()) {
        std::printf("FAIL  GPU stitch: %s\n", err.c_str());
        return;
    }
    // Where the last region changes the CPU's picture, the GPU's changes too,
    // to the CPU's colours.
    double offCpu = 0, moved = 0, all = 0;
    size_t n = 0;
    for (size_t i = 0; i < static_cast<size_t>(kEqW) * (kEqW / 2); ++i) {
        int lastMoves = 0;
        for (int c = 0; c < 3; ++c)
            lastMoves =
                std::max(lastMoves, std::abs(cpuLast.rgb[i * 3 + c] - cpuPlain.rgb[i * 3 + c]));
        for (int c = 0; c < 3; ++c)
            all += std::abs(int(cpuAll.rgb[i * 3 + c]) - int(gpuAll[i * 4 + c]));
        if (lastMoves < 8)
            continue;
        ++n;
        for (int c = 0; c < 3; ++c) {
            offCpu += std::abs(int(cpuAll.rgb[i * 3 + c]) - int(gpuAll[i * 4 + c]));
            moved += std::abs(int(gpuPlain[i * 4 + c]) - int(gpuAll[i * 4 + c]));
        }
    }
    all /= 3.0 * kEqW * (kEqW / 2);
    std::printf("blur: %zu px of the 200th region, GPU off the CPU by %.2f there (%.3f overall), "
                "moved by %.1f\n",
                n, n ? offCpu / (3 * n) : 0.0, all, n ? moved / (3 * n) : 0.0);
    CHECK(n > 50);
    CHECK(n && offCpu / (3 * n) < 2.0);
    CHECK(n && moved / (3 * n) > 8.0);
    CHECK(all < 1.0);
    // One past the limit: no picture.
    err.clear();
    CHECK(gpuStitch(prepared(0, orbiscore::kMaxBlurQuads + 1), err).empty());
    CHECK(err.find("privacy") != std::string::npos);
}

// Overlapping regions (orbiscore_test's testOverlappingBlurQuads on the GPU):
// where region A's fading edge crosses region B's interior the picture is
// fully blurred in either order, and the GPU matches the CPU.
void testOverlappingBlurRegions(render::VulkanFisheyeStitcher &gpu)
{
    auto dirOf = [](double lonDeg, double latDeg, float out[3]) {
        const double lon = lonDeg * std::numbers::pi / 180.0;
        const double lat = latDeg * std::numbers::pi / 180.0;
        out[0] = static_cast<float>(std::cos(lat) * std::sin(lon));
        out[1] = static_cast<float>(std::sin(lat));
        out[2] = static_cast<float>(-std::cos(lat) * std::cos(lon));
    };
    auto quad = [&](double lon0, double lon1, double lat0, double lat1) {
        orbiscore::BlurQuad q;
        dirOf(lon0, lat0, q.corner[0]);
        dirOf(lon1, lat0, q.corner[1]);
        dirOf(lon1, lat1, q.corner[2]);
        dirOf(lon0, lat1, q.corner[3]);
        return q;
    };
    const orbiscore::BlurQuad a = quad(-20.0, 20.0, 10.0, -10.0), b = quad(14.0, 40.0, 5.0, -5.0);
    auto prepared = [](const std::vector<orbiscore::BlurQuad> &qs) {
        std::vector<orbiscore::BlurQuadFrame> f;
        orbiscore::prepareBlurQuads(qs, f);
        return f;
    };
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    // A 2 px checker: every cell's mean is the same grey.
    orbiscore::Image l0, l1;
    for (orbiscore::Image *im : {&l0, &l1}) {
        im->alloc(kLens, kLens);
        for (int y = 0; y < kLens; ++y)
            for (int x = 0; x < kLens; ++x)
                for (int c = 0; c < 3; ++c)
                    im->rgb[(static_cast<size_t>(y) * kLens + x) * 3 + c] =
                        ((x / 2 + y / 2) & 1) ? 220 : 40;
    }
    auto gpuStitch = [&](const std::vector<orbiscore::BlurQuadFrame> &f) {
        orbiscore::StitchGpuParams p = st.gpuParams();
        p.blur = f;
        std::vector<uint8_t> out;
        std::string err;
        if (!gpu.stitch(l0.rgb.data(), l1.rgb.data(), p, kEqW, kEqW / 2, out, err)) {
            std::printf("FAIL  GPU stitch: %s\n", err.c_str());
            out.clear();
        }
        return out;
    };
    const std::vector<orbiscore::BlurQuadFrame> fa = prepared({a}), fb = prepared({b});
    const std::vector<uint8_t> plain = gpuStitch({}), onlyB = gpuStitch(fb);
    const std::vector<uint8_t> ab = gpuStitch(prepared({a, b})), ba = gpuStitch(prepared({b, a}));
    CHECK(!plain.empty() && !onlyB.empty() && !ab.empty() && !ba.empty());
    if (plain.empty() || onlyB.empty() || ab.empty() || ba.empty())
        return;
    orbiscore::Image cpuAb;
    cpuAb.alloc(kEqW, kEqW / 2);
    const std::vector<orbiscore::BlurQuadFrame> fab = prepared({a, b});
    st.renderEquirect(l0, l1, cpuAb, nullptr, nullptr, fab.data(), static_cast<int>(fab.size()));
    const int W = kEqW, H = kEqW / 2;
    auto weight = [&](const orbiscore::BlurQuadFrame &f, int x, int y) {
        const double lat = (0.5 - (y + 0.5) / H) * std::numbers::pi;
        const double lon = ((x + 0.5) / W - 0.5) * 2.0 * std::numbers::pi;
        const double d[3] = {std::cos(lat) * std::sin(lon), std::sin(lat),
                             -std::cos(lat) * std::cos(lon)};
        double s, t;
        return orbiscore::blurQuadST(f, d, s, t) ? orbiscore::blurQuadWeight(s, t) : 0.0;
    };
    size_t n = 0;
    double offAb = 0, offBa = 0, detailPlain = 0, offCpu = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const double wa = weight(fa[0], x, y), wb = weight(fb[0], x, y);
            if (wb < 1.0 || wa <= 0.0 || wa > 0.5)
                continue;
            ++n;
            const size_t i = static_cast<size_t>(y) * W + x;
            for (int c = 0; c < 3; ++c) {
                offAb += std::abs(int(ab[i * 4 + c]) - int(onlyB[i * 4 + c]));
                offBa += std::abs(int(ba[i * 4 + c]) - int(onlyB[i * 4 + c]));
                detailPlain += std::abs(int(plain[i * 4 + c]) - int(onlyB[i * 4 + c]));
                offCpu += std::abs(int(ab[i * 4 + c]) - int(cpuAb.rgb[i * 3 + c]));
            }
        }
    const double k = n ? 1.0 / (3.0 * n) : 0.0;
    std::printf("overlapping blur: %zu px, off B's blur by %.2f (A first) / %.2f (B first), "
                "plain picture %.1f, GPU off the CPU by %.2f\n",
                n, offAb * k, offBa * k, detailPlain * k, offCpu * k);
    CHECK(n > 50);
    CHECK(detailPlain * k > 30.0);
    CHECK(offAb * k < 3.0);
    CHECK(offBa * k < 3.0);
    CHECK(offCpu * k < 2.0);
}

// A device of our own standing in for FFmpeg's: one compute queue, ycbcr
// conversion on. False where there is none (the test is skipped).
struct OwnDevice {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t family = 0;

    bool create()
    {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS)
            return false;
        // The app's GPU (core::gpuChoice) first, as the stitcher takes it.
        for (VkPhysicalDevice pd : core::rankedDevices(instance)) {
            uint32_t nq = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
            std::vector<VkQueueFamilyProperties> qf(nq);
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf.data());
            for (uint32_t i = 0; i < nq; ++i)
                if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    phys = pd;
                    family = i;
                    break;
                }
            if (phys)
                break;
        }
        if (!phys)
            return false;
        const float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        f12.timelineSemaphore = VK_TRUE;
        VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
        f11.samplerYcbcrConversion = VK_TRUE;
        f11.pNext = &f12;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.pNext = &f11;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        return vkCreateDevice(phys, &dci, nullptr, &device) == VK_SUCCESS;
    }
    ~OwnDevice()
    {
        if (device)
            vkDestroyDevice(device, nullptr);
        if (instance)
            vkDestroyInstance(instance, nullptr);
    }
};

// The queue is shared with other threads, so every submit and wait of the
// adopting stitcher goes under the lock -- setup's own (the LUT store's
// identity upload) and a teardown's included, not only the stitch's.
void testAdoptLocksQueue()
{
    OwnDevice own;
    if (!own.create()) {
        std::printf("SKIP  testAdoptLocksQueue: no device with ycbcr conversion\n");
        return;
    }
    int locks = 0, unlocks = 0;
    bool held = false, nested = false, strayUnlock = false;
    render::AdoptedQueue q;
    q.lock = [&] {
        nested |= held;
        held = true;
        ++locks;
    };
    q.unlock = [&] {
        strayUnlock |= !held;
        held = false;
        ++unlocks;
    };
    orbiscore::YcbcrCoding coding;
    auto gpu = std::make_unique<render::VulkanFisheyeStitcher>();
    std::string err;
    if (!gpu->initAdopt(own.instance, own.phys, own.device, own.family, 0, q, err,
                        VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, coding)) {
        std::printf("SKIP  testAdoptLocksQueue: %s\n", err.c_str());
        return;
    }
    CHECK(locks > 0); // the identity LUT's upload
    CHECK(!held);
    const int afterSetup = locks;
    gpu.reset(); // teardown idles the queue, under the lock too
    CHECK(locks > afterSetup);
    CHECK(locks == unlocks);
    CHECK(!held);
    CHECK(!nested);
    CHECK(!strayUnlock);
}

// Two NV12 lens pictures standing in for a decoder's, each with its
// timeline semaphore at 0.
struct DecodedPair {
    static constexpr VkImageUsageFlags kUsage =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkDevice device = VK_NULL_HANDLE;
    VkImage image[2] = {};
    VkDeviceMemory mem[2] = {};
    VkSemaphore sem[2] = {};

    bool create(const OwnDevice &own)
    {
        device = own.device;
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(own.phys, &mp);
        for (int i = 0; i < 2; ++i) {
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ci.imageType = VK_IMAGE_TYPE_2D;
            ci.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
            ci.extent = {kLens, kLens, 1};
            ci.mipLevels = 1;
            ci.arrayLayers = 1;
            ci.samples = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling = VK_IMAGE_TILING_OPTIMAL;
            ci.usage = kUsage;
            ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (vkCreateImage(device, &ci, nullptr, &image[i]) != VK_SUCCESS)
                return false;
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device, image[i], &req);
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = UINT32_MAX;
            for (uint32_t t = 0; t < mp.memoryTypeCount && ai.memoryTypeIndex == UINT32_MAX; ++t)
                if (req.memoryTypeBits & (1u << t))
                    ai.memoryTypeIndex = t;
            if (ai.memoryTypeIndex == UINT32_MAX ||
                vkAllocateMemory(device, &ai, nullptr, &mem[i]) != VK_SUCCESS ||
                vkBindImageMemory(device, image[i], mem[i], 0) != VK_SUCCESS)
                return false;
            VkSemaphoreTypeCreateInfo tci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            sci.pNext = &tci;
            if (vkCreateSemaphore(device, &sci, nullptr, &sem[i]) != VK_SUCCESS)
                return false;
        }
        return true;
    }
    // A pattern into both pictures, left in SHADER_READ_ONLY_OPTIMAL.
    bool paint(const OwnDevice &own)
    {
        constexpr VkDeviceSize kLuma = VkDeviceSize(kLens) * kLens, kSize = kLuma * 3 / 2;
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(own.phys, &mp);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = kSize * 2;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory bufMem = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        const auto done = [&](bool ok) {
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyBuffer(device, buf, nullptr);
            vkFreeMemory(device, bufMem, nullptr);
            return ok;
        };
        if (vkCreateBuffer(device, &bi, nullptr, &buf) != VK_SUCCESS)
            return done(false);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buf, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = UINT32_MAX;
        constexpr VkMemoryPropertyFlags kHost =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t t = 0; t < mp.memoryTypeCount && ai.memoryTypeIndex == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) &&
                (mp.memoryTypes[t].propertyFlags & kHost) == kHost)
                ai.memoryTypeIndex = t;
        void *map = nullptr;
        if (ai.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device, &ai, nullptr, &bufMem) != VK_SUCCESS ||
            vkBindBufferMemory(device, buf, bufMem, 0) != VK_SUCCESS ||
            vkMapMemory(device, bufMem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
            return done(false);
        for (int i = 0; i < 2; ++i) {
            const orbiscore::Image im = Pattern(i);
            uint8_t *p = static_cast<uint8_t *>(map) + kSize * i;
            for (VkDeviceSize k = 0; k < kLuma; ++k)
                p[k] = im.rgb[size_t(k) * 3];
            for (VkDeviceSize k = 0; k < kLuma / 2; ++k)
                p[kLuma + k] = im.rgb[size_t(k) * 3 + 1];
        }
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = own.family;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkCreateCommandPool(device, &pi, nullptr, &pool) != VK_SUCCESS)
            return done(false);
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device, &ca, &cmd) != VK_SUCCESS)
            return done(false);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &begin);
        for (int i = 0; i < 2; ++i) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image[i];
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy planes[2]{};
            planes[0].bufferOffset = kSize * i;
            planes[0].imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1};
            planes[0].imageExtent = {kLens, kLens, 1};
            planes[1].bufferOffset = kSize * i + kLuma;
            planes[1].imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1};
            planes[1].imageExtent = {kLens / 2, kLens / 2, 1};
            vkCmdCopyBufferToImage(cmd, buf, image[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2,
                                   planes);
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &b);
        }
        vkEndCommandBuffer(cmd);
        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(device, own.family, 0, &queue);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        return done(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
                    vkQueueWaitIdle(queue) == VK_SUCCESS);
    }
    // The decoder finishing the pictures: their semaphores reach `value`.
    void decoded(uint64_t value)
    {
        for (VkSemaphore s : sem) {
            VkSemaphoreSignalInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
            si.semaphore = s;
            si.value = value;
            vkSignalSemaphore(device, &si);
        }
    }
    uint64_t counter(int i) const
    {
        uint64_t v = 0;
        vkGetSemaphoreCounterValue(device, sem[i], &v);
        return v;
    }
    render::VulkanLensInput input(int i, uint64_t waitValue, VkImageLayout layout) const
    {
        render::VulkanLensInput in;
        in.image = image[i];
        in.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        in.layout = layout;
        in.semaphore = sem[i];
        in.semWaitValue = waitValue;
        in.width = kLens;
        in.height = kLens;
        in.usage = kUsage;
        return in;
    }
    ~DecodedPair()
    {
        for (int i = 0; i < 2; ++i) {
            if (sem[i])
                vkDestroySemaphore(device, sem[i], nullptr);
            if (image[i])
                vkDestroyImage(device, image[i], nullptr);
            if (mem[i])
                vkFreeMemory(device, mem[i], nullptr);
        }
    }
};

// A stitch whose GPU work doesn't finish in time -- here it waits for
// lens pictures whose decode hasn't finished -- fails, and still tells the
// decoder what its work will signal. Until that work is seen to finish, the
// next stitch fails without resetting or resubmitting what the work holds;
// once it finishes, stitching goes on. After a lost device every stitch
// fails without submitting.
void testSubmitWaitGivesUp()
{
    OwnDevice own;
    if (!own.create()) {
        std::printf("SKIP  testSubmitWaitGivesUp: no device with ycbcr conversion\n");
        return;
    }
    DecodedPair pair;
    if (!pair.create(own)) {
        std::printf("SKIP  testSubmitWaitGivesUp: no NV12 images\n");
        return;
    }
    auto gpu = std::make_unique<render::VulkanFisheyeStitcher>();
    std::string err;
    if (!gpu->initAdopt(own.instance, own.phys, own.device, own.family, 0, render::AdoptedQueue{},
                        err, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, orbiscore::YcbcrCoding{})) {
        std::printf("SKIP  testSubmitWaitGivesUp: %s\n", err.c_str());
        return;
    }
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    const orbiscore::StitchGpuParams params = st.gpuParams();
    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    std::vector<uint8_t> out;
    render::VulkanLensOutcome r0, r1;

    // The pictures' decode ends at 1; it hasn't yet, so the stitch can't run.
    vkfaults::waitCapNs = 1'000'000; // each step of the wait
    err.clear();
    bool ok = gpu->stitchVk(pair.input(0, 1, VK_IMAGE_LAYOUT_UNDEFINED),
                            pair.input(1, 1, VK_IMAGE_LAYOUT_UNDEFINED), params, kEqW, kEqW / 2,
                            out, &r0, &r1, err);
    std::printf("stitch not finished: %s\n", err.c_str());
    CHECK(!ok);
    CHECK(err.find("didn't finish") != std::string::npos);
    CHECK(r0.semSignalValue == 2 && r1.semSignalValue == 2);
    CHECK(r0.newLayout == read && r1.newLayout == read);
    CHECK(r0.newAccess == VK_ACCESS_2_SHADER_READ_BIT &&
          r1.newAccess == VK_ACCESS_2_SHADER_READ_BIT);

    const int submits = vkfaults::submits, fenceResets = vkfaults::fenceResets,
              cmdResets = vkfaults::cmdResets;
    err.clear();
    ok = gpu->stitchVk(pair.input(0, 2, read), pair.input(1, 2, read), params, kEqW, kEqW / 2, out,
                       &r0, &r1, err);
    std::printf("next stitch while busy: %s\n", err.c_str());
    CHECK(!ok);
    CHECK(err.find("still busy") != std::string::npos);
    CHECK(vkfaults::submits == submits);
    CHECK(vkfaults::fenceResets == fenceResets);
    CHECK(vkfaults::cmdResets == cmdResets);

    pair.decoded(1); // the first stitch runs now, and signals 2
    vkfaults::waitCapNs = 0;
    err.clear();
    ok = gpu->stitchVk(pair.input(0, 2, read), pair.input(1, 2, read), params, kEqW, kEqW / 2, out,
                       &r0, &r1, err);
    if (!ok)
        std::printf("FAIL  stitch after the work finished: %s\n", err.c_str());
    CHECK(ok);
    CHECK(out.size() == static_cast<size_t>(kEqW) * (kEqW / 2) * 4);
    CHECK(r0.semSignalValue == 3 && r1.semSignalValue == 3);
    CHECK(pair.counter(0) == 3 && pair.counter(1) == 3);

    vkfaults::loseNext = 1;
    err.clear();
    ok = gpu->stitchVk(pair.input(0, 3, read), pair.input(1, 3, read), params, kEqW, kEqW / 2, out,
                       &r0, &r1, err);
    CHECK(!ok);
    CHECK(err.find("lost") != std::string::npos);
    CHECK(r0.semSignalValue == 4); // submitted before the loss showed
    const int submitsLost = vkfaults::submits;
    err.clear();
    ok = gpu->stitchVk(pair.input(0, 4, read), pair.input(1, 4, read), params, kEqW, kEqW / 2, out,
                       &r0, &r1, err);
    CHECK(!ok);
    CHECK(err.find("lost") != std::string::npos);
    CHECK(vkfaults::submits == submitsLost);
    vkfaults::loseNext = 0;
    gpu.reset();
}

// The device lost while a stitch waits for work that then never finishes: the
// stitch fails soon after, not when its wait would have given up.
void testLossDuringWait()
{
    OwnDevice own;
    DecodedPair pair;
    if (!own.create() || !pair.create(own)) {
        std::printf("SKIP  testLossDuringWait: no device with ycbcr conversion\n");
        return;
    }
    render::VulkanFisheyeStitcher gpu;
    std::string err;
    if (!gpu.initAdopt(own.instance, own.phys, own.device, own.family, 0, render::AdoptedQueue{},
                       err, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, orbiscore::YcbcrCoding{})) {
        std::printf("SKIP  testLossDuringWait: %s\n", err.c_str());
        return;
    }
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    std::vector<uint8_t> out;
    render::VulkanLensOutcome r0, r1;
    const auto start = std::chrono::steady_clock::now();
    vkfaults::lostFrom = start + std::chrono::milliseconds(300);
    err.clear();
    // The pictures' decode, which ends at 1, is what the reset took.
    const bool ok = gpu.stitchVk(pair.input(0, 1, VK_IMAGE_LAYOUT_UNDEFINED),
                                 pair.input(1, 1, VK_IMAGE_LAYOUT_UNDEFINED), st.gpuParams(), kEqW,
                                 kEqW / 2, out, &r0, &r1, err);
    const double took =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    vkfaults::lostFrom.reset();
    std::printf("device lost 0.3 s into a wait: %s, after %.2f s\n", err.c_str(), took);
    CHECK(!ok);
    CHECK(err.find("lost") != std::string::npos);
    CHECK(gpu.deviceLost());
    CHECK(took < 2.0);
    // Nothing was really lost: the work ends before what it uses is freed.
    pair.decoded(1);
    vkDeviceWaitIdle(own.device);
}

// The split screen's small pane over its large one, on both GPU export
// paths: the frame is the large view with the small one laid over it, to the
// bit, every time -- not whichever dispatch wrote a pixel last.
void testOverlappingViews()
{
    using Stitcher = render::VulkanFisheyeStitcher;
    OwnDevice own;
    DecodedPair pair;
    if (!own.create() || !pair.create(own)) {
        std::printf("SKIP  testOverlappingViews: no device with ycbcr conversion\n");
        return;
    }
    if (!pair.paint(own)) {
        std::printf("SKIP  testOverlappingViews: the pictures can't be written\n");
        return;
    }
    Stitcher gpu;
    std::string err;
    if (!gpu.initAdopt(own.instance, own.phys, own.device, own.family, 0, render::AdoptedQueue{},
                       err, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, orbiscore::YcbcrCoding{})) {
        std::printf("SKIP  testOverlappingViews: %s\n", err.c_str());
        return;
    }
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Lenses(), kLens, kLens, insta360Params()));
    const orbiscore::StitchGpuParams params = st.gpuParams();

    constexpr int kW = 1280, kH = 720;
    pane::Split split;
    split.layout = pane::Layout::Inset;
    const std::vector<pane::Rect> rects = pane::rects(split, kW, kH);
    std::vector<Stitcher::ViewRect> views(2);
    for (size_t i = 0; i < 2; ++i) {
        views[i].x = rects[i].x, views[i].y = rects[i].y;
        views[i].w = rects[i].w, views[i].h = rects[i].h;
        views[i].pose.yaw = i == 0 ? 0.3f : 3.0f;
        views[i].pose.fov = 1.6f;
    }
    const float stab[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    uint64_t at = 0;
    enum class Path {
        Rgba,
        Nv12,
        ViaEquirect
    };
    for (Path path : {Path::Rgba, Path::Nv12, Path::ViaEquirect}) {
        const auto draw = [&](const std::vector<Stitcher::ViewRect> &v) {
            const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            const render::VulkanLensInput a = pair.input(0, at, read), b = pair.input(1, at, read);
            render::VulkanLensOutcome r0, r1;
            std::vector<uint8_t> out;
            err.clear();
            const bool ok =
                path == Path::ViaEquirect
                    ? gpu.stitchAndReframeViewsVk(a, b, params, kEqW, kEqW / 2, kW, kH, v, stab,
                                                  nullptr, 0xFF000000u, out, &r0, &r1, err)
                    : gpu.renderViewsVk(a, b, params, kW, kH, v, stab, nullptr,
                                        path == Path::Rgba ? Stitcher::ViewFormat::Rgba
                                                           : Stitcher::ViewFormat::Nv12,
                                        0xFF000000u, out, &r0, &r1, err);
            if (!ok)
                std::printf("FAIL  views: %s\n", err.c_str());
            CHECK(ok);
            at = std::max(at, r0.semSignalValue);
            return out;
        };
        const std::vector<uint8_t> large = draw({views[0]}), small = draw({views[1]});
        CHECK(!large.empty() && large.size() == small.size());
        if (large.empty() || large.size() != small.size())
            return;
        std::vector<uint8_t> want = large;
        const pane::Rect &r = rects[1];
        const auto lay = [&](size_t from, int rowBytes, int xBytes, int y, int wBytes, int h) {
            for (int row = y; row < y + h; ++row) {
                const size_t o = from + size_t(row) * rowBytes + xBytes;
                std::copy_n(small.begin() + std::ptrdiff_t(o), wBytes,
                            want.begin() + std::ptrdiff_t(o));
            }
        };
        if (path == Path::Rgba) {
            lay(0, kW * 4, r.x * 4, r.y, r.w * 4, r.h);
        } else {
            lay(0, kW, r.x, r.y, r.w, r.h);
            lay(size_t(kW) * kH, kW, r.x, r.y / 2, r.w, r.h / 2);
        }
        CHECK(want != large); // the two views differ, so the order shows
        int wrong = 0;
        for (int i = 0; i < 20; ++i)
            wrong += draw(views) != want;
        std::printf("small pane over the large one, path %d: %d of 20 frames differ\n", int(path),
                    wrong);
        CHECK(wrong == 0);
    }
}

} // namespace

int main()
{
    render::VulkanFisheyeStitcher gpu;
    std::string err;
    if (!gpu.init(err)) {
        std::printf("SKIP  no Vulkan compute device (%s)\n", err.c_str());
        return 77;
    }
    testMei(gpu);
    testGrowingTangential(gpu);
    testThetaPoly(gpu);
    testFlowPastLensEdge(gpu);
    testManyBlurRegions(gpu);
    testOverlappingBlurRegions(gpu);
    testAdoptLocksQueue();
    testOverlappingViews();
    testSubmitWaitGivesUp();
    testLossDuringWait();
    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "OK", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures;
}
