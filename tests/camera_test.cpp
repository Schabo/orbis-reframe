// camera::ReadClipMetadata on a ONE X2-style take: a lens per file, written
// here as small videos named as the camera names them, the lens-0 file
// carrying a synthetic trailer. The second lens's file is found beside it and
// checked; the clip's metadata follows a change to either file; every file of
// the take names the clip. And an X3 take of each kind: a lens per file, and
// both side by side in one stream. And an Antigravity A1 clip: both lenses in one
// file, a slotted trailer, the proxy named without a lens token; renamed,
// found again by the names its files hold. And an X5 recording the camera
// split into two files: one clip, its parts found from either file, its IMU
// joined, its frames read on and seeked across the join. And a stitch source
// whose graphics card is reset under it (the test links with -Wl,--wrap for
// vkQueueSubmit). And, where the
// sample footage is there (the first argument), the DJI Avata 360 and Osmo
// 360 II clips.
// Exit code is the failure count.

#include "ClipMetadata.h"
#include "DjiReader.h"
#include "GoproReader.h"
#include "MediaInfo.h"
#include <orbis-core/Environment.h>
#include <orbis-core/stitch/BlurQuads.h>
#include <orbis-core/stitch/EacCubeStitcher.h>
#include "NativeStitchSource.h"
#include "ProbeClip.h"
#include "ReaderUtil.h"
#include <orbis-core/stab/GyroStabilizer.h>
#include <orbis-core/media/FisheyeDemux.h>
#include <orbis-core/insta360/InsvModels.h>
#include <orbis-core/insta360/InsvTrailer.h>
#include "support/FfmpegFaults.h"
#include "support/TestMedia.h"
#include "support/TestTrailer.h"
#include "VulkanHwDevice.h" // core::SharedVulkanDeviceScope

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
}

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <numbers>
#include <set>
#include <string>
#include <tuple>
#include <vector>

// A stand-in for the program's own vkQueueSubmit (linked with --wrap;
// FFmpeg's calls aren't its): it passes on, except to the queues of a device
// the test has declared lost.
namespace vkloss {
std::mutex mx; // the submits come from several threads
std::set<VkQueue> seen, lost;
} // namespace vkloss

extern "C" {
VkResult __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
VkResult __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    {
        std::lock_guard<std::mutex> lk(vkloss::mx);
        vkloss::seen.insert(q);
        if (vkloss::lost.count(q))
            return VK_ERROR_DEVICE_LOST;
    }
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

using testtrailer::Bytes;

constexpr int kFps = 25;

// The ONE X2's trailer, cut down: the model, the 40-token offset_v3, field 27
// and 24, and a little IMU stamped in ms, 2 ms apart (500 Hz). The real one
// has no field 7 (the recording time); `creationTime` adds it, as the X5
// writes it. `gps` adds a GPS record, and `firstFrameUnixMs` field 98 to line
// it up with the video (neither is on the ONE X2: the X5 writes them).
// The lens pictures' greys in the trailer's previews (records 0x200 / 0x500).
constexpr uint8_t kLens0Grey = 220;
constexpr uint8_t kLens1Grey = 40;

std::vector<uint8_t> oneX2Trailer(bool lensPictures = false, uint64_t creationTime = 0,
                                  const std::vector<uint8_t> &gps = {},
                                  uint64_t firstFrameUnixMs = 0,
                                  const std::vector<uint8_t> &anchors = {})
{
    Bytes meta;
    meta.pbString(1, "IXSE0000000001").pbString(2, "Insta360 ONE X2").pbString(3, "v1.0.92_build1");
    if (creationTime)
        meta.pbVarint(7, creationTime);
    meta.pbVarint(24, 4407);
    meta.pbDouble(25, 36.94);
    Bytes crop;
    crop.pbVarint(1, 3040).pbVarint(2, 3040).pbVarint(3, 2880).pbVarint(4, 2880);
    meta.pbBytes(27, crop.b);
    if (firstFrameUnixMs) {
        Bytes times;
        times.pbVarint(1, 4407).pbVarint(3, firstFrameUnixMs);
        meta.pbBytes(98, times.b);
    }
    meta.pbString(54, "2_1.728590_2322.610_2322.410_1528.430_1521.450_0.799_-0.157_178.977_"
                      "0_0_0_0.2279_-0.1489_-0.9684_-0.0019_0.0012_6080_3040_41_"
                      "1.728590_2318.480_2318.720_4554.650_1542.810_-0.848_-0.368_1.421_"
                      "0.0002_-0.0019_-0.0211_0.2436_-0.2279_-0.8443_0.0013_-0.0004_6080_3040_"
                      "41_199680");
    Bytes imu;
    for (int i = 0; i < 101; ++i) {
        imu.u64(2800 + uint64_t(i) * 2);
        for (double v : {0.0, 0.0, 1.0, 0.0, 0.0, 0.0})
            imu.f64(v);
    }
    std::vector<testtrailer::TrailerRecord> records = {{0x300, imu.b}};
    if (!gps.empty())
        records.push_back({0x700, gps});
    if (!anchors.empty())
        records.push_back({0xa00, anchors});
    if (lensPictures) {
        records.push_back({0x200, testmedia::encodeH264Picture(64, 64, kLens0Grey)});
        records.push_back({0x500, testmedia::encodeH264Picture(64, 64, kLens1Grey)});
    }
    records.push_back({0x101, meta.b});
    return testtrailer::insvTrailer(records, false);
}

// An MP4 under the camera's name (the writer goes by the extension).
bool writeLens(const std::string &path, int size, int frames, int fps = kFps)
{
    testmedia::VideoSpec spec;
    spec.width = spec.height = size;
    spec.fps = fps;
    spec.frames = frames;
    if (!testmedia::writeVideo(path + ".mp4", spec))
        return false;
    std::filesystem::rename(path + ".mp4", path);
    return true;
}

void appendTo(const std::string &path, const std::vector<uint8_t> &bytes)
{
    std::ofstream f(path, std::ios::binary | std::ios::app);
    f.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
}

struct Take {
    std::string lead, second, proxy;
};

// Writes the take: lens 0 with the trailer, lens 1 one frame shorter (as the
// camera writes it), the proxy. `stamp` is the name's date and time.
Take writeTake(const std::filesystem::path &dir, const std::string &stamp = "20250816_103807",
               uint64_t creationTime = 0, int fps = kFps)
{
    Take t{(dir / ("VID_" + stamp + "_00_001.insv")).string(),
           (dir / ("VID_" + stamp + "_10_001.insv")).string(),
           (dir / ("LRV_" + stamp + "_11_001.insv")).string()};
    CHECK(writeLens(t.lead, 64, 50, fps));
    appendTo(t.lead, oneX2Trailer(false, creationTime));
    CHECK(writeLens(t.second, 64, 49, fps));
    CHECK(writeLens(t.proxy, 32, 49, fps));
    return t;
}

// A ONE R take (docs/formats/insta360-one-r.md): a lens per file as the ONE
// X2's, field 5 its only calibration, and its telemetry clock the
// firmware's: milliseconds on 1.x, microseconds from 2.0, told from the
// exposure record (one a frame). `stepTicks` is that record's step and the
// IMU's 2 ms in the same ticks (0: no exposure record). The real 2.x IMU
// is raw 20-byte samples (field 62); the doubles here are what the tick is
// checked on.
std::vector<uint8_t> oneRTrailer(uint64_t frameTicks, uint64_t msTicks)
{
    Bytes meta;
    meta.pbString(1, "IXSE0000000002").pbString(2, "Insta360 OneR").pbString(3, "v2.0.8_build3");
    meta.pbString(5, "2_1480.5_1515.25_1518.75_-0.25_0.75_-178.75_"
                     "1478.25_4563.5_1516_0.625_0.5_0.125_6080_3040_3105");
    meta.pbVarint(24, 100 * msTicks);
    Bytes crop;
    crop.pbVarint(1, 3040).pbVarint(2, 3040).pbVarint(3, 2880).pbVarint(4, 2880);
    meta.pbBytes(27, crop.b);
    Bytes imu;
    for (int i = 0; i < 101; ++i) {
        imu.u64(90 * msTicks + uint64_t(i) * 2 * msTicks);
        for (double v : {0.0, 0.0, 1.0, 0.0, 0.0, 0.0})
            imu.f64(v);
    }
    std::vector<testtrailer::TrailerRecord> records = {{0x300, imu.b}};
    if (frameTicks) {
        Bytes exposure;
        for (int i = 0; i < 50; ++i)
            exposure.u64(100 * msTicks + uint64_t(i) * frameTicks).f64(0.004);
        records.push_back({0x400, exposure.b});
    }
    records.push_back({0x101, meta.b});
    return testtrailer::insvTrailer(records, false);
}

void testOneR(const std::filesystem::path &dir)
{
    std::printf("  ONE R: field 5's lenses, the clock told per file\n");
    const auto take = [&](const std::string &stamp, uint64_t frameTicks, uint64_t msTicks) {
        const std::string lead = (dir / ("VID_" + stamp + "_00_002.insv")).string();
        CHECK(writeLens(lead, 64, 50));
        appendTo(lead, oneRTrailer(frameTicks, msTicks));
        CHECK(writeLens((dir / ("VID_" + stamp + "_10_002.insv")).string(), 64, 49));
        return lead;
    };
    const double halfFov =
        0.5 * orbiscore::FindInsvModel("Insta360 OneR").parametersFovDeg * std::numbers::pi / 180.0;
    // 25 fps: 40 ms a frame on 1.x, 40000 us on 2.x.
    for (const auto &[stamp, frame, ms] : {std::tuple{"20200301_120000", 40ull, 1ull},
                                           std::tuple{"20240301_120000", 40000ull, 1000ull}}) {
        std::string err;
        const auto clip = camera::ReadClipMetadata(take(stamp, frame, ms), &err);
        CHECK(clip);
        if (!clip) {
            std::printf("  %s\n", err.c_str());
            continue;
        }
        CHECK(!clip->untestedModel); // a 64 px lens: no mode of its own, not an untested model
        CHECK(clip->calibrated && clip->lenses.size() == 2);
        if (clip->lenses.size() != 2)
            continue;
        for (const camera::Lens &l : clip->lenses)
            CHECK(l.model == orbiscore::LensModel::ThetaPoly && l.calibration.xi == 0.0 &&
                  l.calibration.focalRefW == 2880.0);
        CHECK(std::fabs(clip->lenses[0].calibration.fx - 1480.5 / halfFov) < 1e-9);
        CHECK(clip->lenses[1].calibration.cx == 4563.5 &&
              clip->lenses[0].calibration.roll == -178.75);
        CHECK(clip->hasMotion && clip->telemetryTickUs == (ms == 1 ? 1000.0 : 1.0));
        CHECK(clip->imuRateHz > 499.0 && clip->imuRateHz < 501.0); // each clock read as its own
    }
    // No exposure record: the clock isn't known, so the motion isn't used,
    // but the clip opens.
    const auto clip = camera::ReadClipMetadata(take("20240301_130000", 0, 1000));
    CHECK(clip && clip->calibrated && !clip->hasMotion && clip->telemetryTickUs == 0.0);

    // Lens 1's file missing: the ONE X2's message, naming it.
    const std::string lone = take("20240301_140000", 40, 1);
    std::filesystem::remove(dir / "VID_20240301_140000_10_002.insv");
    std::string err;
    CHECK(!camera::ReadClipMetadata(lone, &err));
    CHECK(err.find("the second lens's file is missing (VID_20240301_140000_10_002.insv)") !=
          std::string::npos);
}

// The X3's trailer, cut down (docs/formats/insta360-x3.md): the 40-token
// offset_v3, field 19 the recording's picture size (its proxy states the
// same), the guard setting on auto with nothing found, and an IMU stamped in
// microseconds. `lens0Right` puts the calibration's lens 0 in the right half;
// `lensPicture` adds the preview, one keyframe of both lenses.
std::vector<uint8_t> x3Trailer(int pictureW, int pictureH, bool lens0Right = false,
                               bool lensPicture = false)
{
    Bytes meta;
    meta.pbString(1, "IAQE0000000001").pbString(2, "Insta360 X3").pbString(3, "v1.1.6_build1");
    Bytes dimension;
    dimension.pbVarint(1, uint64_t(pictureW)).pbVarint(2, uint64_t(pictureH));
    meta.pbBytes(19, dimension.b);
    meta.pbVarint(24, 33392000);
    Bytes crop;
    crop.pbVarint(1, 5952).pbVarint(2, 5952).pbVarint(3, 5760).pbVarint(4, 5760);
    meta.pbBytes(27, crop.b);
    const std::string cx[2] = {"2973.5", "8933.5"};
    meta.pbString(54, "2_1.948_4610.75_4609.75_" + cx[lens0Right ? 1 : 0] +
                          "_2998.25_0.75_0.0_90.625_0_0_0_0.41_1.17_-3.73_-0.0016_-0.001_"
                          "11904_5952_71_1.948_4624.25_4624.25_" +
                          cx[lens0Right ? 0 : 1] +
                          "_2989.5_-0.625_-0.125_89.75_0_0_-0.0268_0.39_1.32_-4.07_0.0005_"
                          "0.0005_11904_5952_71_199424");
    meta.pbVarint(68, 6).pbVarint(104, 3);
    Bytes imu;
    for (int i = 0; i < 101; ++i) {
        imu.u64(33000000 + uint64_t(i) * 1000);
        for (double v : {0.0, 1.0, 0.0, 0.0, 0.0, 0.0})
            imu.f64(v);
    }
    std::vector<testtrailer::TrailerRecord> records = {{0x300, imu.b}};
    if (lensPicture)
        records.push_back({0x200, testmedia::encodeH264Picture(128, 64, kLens0Grey, kLens1Grey)});
    records.push_back({0x101, meta.b});
    return testtrailer::insvTrailer(records, false);
}

// A stream with both lenses side by side, the left half bright.
// `lensWidth` 0: a square a lens.
bool writeHalves(const std::string &path, int height, int frames, int lensWidth = 0)
{
    const int side = lensWidth ? lensWidth : height;
    testmedia::VideoSpec spec;
    spec.width = 2 * side;
    spec.height = height;
    spec.fps = kFps;
    spec.frames = frames;
    spec.luma = [side](int, int x, int) { return x < side ? kLens0Grey : kLens1Grey; };
    if (!testmedia::writeVideo(path + ".mp4", spec))
        return false;
    std::filesystem::rename(path + ".mp4", path);
    return true;
}

void testX3(const std::filesystem::path &parent)
{
    std::printf("  X3: a lens per file, or both side by side in one stream\n");
    const auto dir = parent / "x3";
    std::filesystem::create_directories(dir);
    const auto file = [&](const char *name) { return (dir / name).string(); };
    std::string err;

    // 5.7K: the ONE X2's pair, the proxy `_11_` and .lrv.
    const std::string lead = file("VID_20261226_144441_00_017.insv");
    const std::string second = file("VID_20261226_144441_10_017.insv");
    const std::string proxy = file("LRV_20261226_144441_11_017.lrv");
    CHECK(writeLens(lead, 64, 50));
    appendTo(lead, x3Trailer(64, 64));
    CHECK(writeLens(second, 64, 49));
    CHECK(writeHalves(proxy, 32, 49));
    appendTo(proxy, x3Trailer(64, 64));
    const auto pair = camera::ReadClipMetadata(lead, &err);
    CHECK(pair && !pair->untestedModel && pair->calibrated && pair->lensWidth == 64);
    if (pair && pair->lenses.size() == 2) {
        CHECK(pair->lenses[1].source.path == second && pair->lenses[1].source.rect.w == 1.0);
        CHECK(pair->proxyPath == proxy);
        CHECK(pair->telemetryTickUs == 1.0 && pair->imuRateHz > 999.0 && pair->imuRateHz < 1001.0);
        // Auto, nothing found: filmed bare.
        CHECK(pair->guardSetting == orbiscore::LensGuardSetting::Bare);
    }
    CHECK(camera::ClipFileOf(second) == lead && camera::ClipFileOf(proxy) == lead);

    // 4K: one file, the proxy `_01_`.
    const std::string one = file("VID_20261226_144819_00_022.insv");
    const std::string oneProxy = file("LRV_20261226_144819_01_022.lrv");
    const bool pictures = !testmedia::encodeH264Picture(64, 64, 128).empty();
    CHECK(writeHalves(one, 64, 50));
    appendTo(one, x3Trailer(128, 64, false, pictures));
    CHECK(writeHalves(oneProxy, 32, 50));
    appendTo(oneProxy, x3Trailer(128, 64));
    const auto clip = camera::ReadClipMetadata(one, &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->calibrated && clip->hasMotion && clip->proxyPath == oneProxy);
    CHECK(clip->lensWidth == 64 && clip->lensHeight == 64); // a lens's, not the stream's
    CHECK(clip->durationMs == 50 * 1000 / kFps);
    CHECK(clip->lenses.size() == 2 && clip->parts.size() == 1);
    for (int i = 0; i < 2; ++i) {
        const orbiscore::LensSource &s = clip->lenses[size_t(i)].source;
        CHECK(s.path == one && s.stream == 0 && s.rect.x == 0.5 * i && s.rect.w == 0.5 &&
              s.rect.h == 1.0);
    }
    CHECK(camera::ClipFileOf(oneProxy) == one);
    {
        // Each lens reads its own half.
        orbiscore::FisheyeDemux demux;
        CHECK(demux.open(clip->parts[0].lenses, err));
        orbiscore::Image a, b;
        CHECK(demux.readNextPair(a, b, nullptr, err));
        CHECK(a.w == 64 && a.h == 64 && b.w == 64 && b.h == 64);
        if (!a.empty() && !b.empty()) {
            const size_t mid = (size_t(32) * 64 + 32) * 3;
            CHECK(a.rgb[mid] > 180 && b.rgb[mid] < 80);
        }
    }
    if (pictures) {
        const auto thumb = camera::ReadClipThumbnail(one);
        CHECK(thumb && thumb->width == 1024 && thumb->height == 512);
        int bright = 0, dark = 0;
        for (int i = 0; thumb && i < 1024 * 512; ++i) {
            bright += thumb->nv12[size_t(i)] > 150;
            dark += thumb->nv12[size_t(i)] < 70;
        }
        CHECK(bright > 1024 * 512 / 5 && dark > 1024 * 512 / 5);
    }

    // The calibration says which half is lens 0's.
    const std::string swapped = file("VID_20261226_150000_00_030.insv");
    CHECK(writeHalves(swapped, 64, 10));
    appendTo(swapped, x3Trailer(128, 64, true));
    const auto other = camera::ReadClipMetadata(swapped, &err);
    CHECK(other && other->lenses[0].source.rect.x == 0.5 && other->lenses[1].source.rect.x == 0.0);

    // A proxy looks the same but for the size its metadata states, the
    // recording's: on its own it isn't a clip, of this model or another.
    const std::string lone = file("proxy_alone.insv");
    CHECK(writeHalves(lone, 32, 10));
    appendTo(lone, x3Trailer(128, 64));
    CHECK(!camera::ReadClipMetadata(lone, &err));

    // The 3K mode's lens correction by the lens picture's size; none at the
    // other sizes.
    CHECK(clip->lensCorrection == orbiscore::SeamCorrection{});
    const std::string threeK = file("VID_20261226_145128_00_025.insv");
    CHECK(writeHalves(threeK, 1472, 3));
    appendTo(threeK, x3Trailer(2944, 1472));
    const auto small = camera::ReadClipMetadata(threeK, &err);
    CHECK(small && small->captureMode == "3K" &&
          small->lensCorrection ==
              orbiscore::FindInsvModel("Insta360 X3").lensCorrectionFor(false, 1472) &&
          !(small->lensCorrection == orbiscore::SeamCorrection{}));

    // Bullet Time, each lens's top and bottom cut off: refused for what it
    // is, not for a second file it never had.
    const std::string bullet = file("VID_20261228_153646_00_055.insv");
    CHECK(writeHalves(bullet, 64, 10, 128));
    appendTo(bullet, x3Trailer(256, 64));
    err.clear();
    CHECK(!camera::ReadClipMetadata(bullet, &err));
    CHECK(err.find("Bullet Time") != std::string::npos &&
          err.find("file is missing") == std::string::npos);
    std::filesystem::remove_all(dir);
}

// A seek of the take that fails for the second lens's file (the first's has
// moved): the next read seeks again rather than reading on from before it,
// and fails while that does too -- no frame from the old place.
void testFailedSeek(const Take &t)
{
    using ffmpegfaults::Call;
    std::printf("  a failed seek: the next read goes to its target, not on from before\n");
    orbiscore::env::set("ORBIS_NO_GPU_STITCH", "1"); // the same everywhere, GPU or not
    stitch::NativeStitchSource s;
    ffmpegfaults::reset();
    CHECK(s.Open(t.lead, stitch::PreviewStitchConfig{}));
    CHECK(s.ReadFrame().timestamp_ms == 0);
    CHECK(s.ReadFrame().timestamp_ms == 40);
    ffmpegfaults::arm(Call::SeekFrame, 1, AVERROR(EIO));
    CHECK(!s.SeekTo(1000));
    ffmpegfaults::reset();
    stitch::Frame f = s.ReadFrame();
    CHECK(!f.rgba.empty() && f.timestamp_ms == 1000);
    CHECK(s.ReadFrame().timestamp_ms == 1040);

    // The seeks keep failing: so do the reads, until they work.
    ffmpegfaults::arm(Call::SeekFrame, 1, AVERROR(EIO), -1);
    CHECK(!s.SeekTo(400));
    f = s.ReadFrame();
    CHECK(f.rgba.empty() && !s.GetLastError().empty());
    ffmpegfaults::reset();
    f = s.ReadFrame();
    CHECK(!f.rgba.empty() && f.timestamp_ms == 400);

    // A read that fails in the frames the seek measures the seam from
    // first: the seek fails, not a frame stitched from fewer of them; the
    // next read seeks again and has the frame a clean seek has.
    std::printf("  a read error before a seek's target fails the seek\n");
    CHECK(s.SeekTo(1000));
    const stitch::Frame clean = s.ReadFrame();
    CHECK(!clean.rgba.empty() && clean.timestamp_ms == 1000);
    ffmpegfaults::arm(Call::ReadFrame, 2, AVERROR(EIO));
    CHECK(!s.SeekTo(1000));
    CHECK(ffmpegfaults::failed(Call::ReadFrame) == 1 && !s.GetLastError().empty());
    ffmpegfaults::reset();
    f = s.ReadFrame();
    CHECK(f.timestamp_ms == 1000 && f.rgba == clean.rgba);
    orbiscore::env::unset("ORBIS_NO_GPU_STITCH");
}

// Frame times that aren't whole ms (30 fps: 33.333, 66.667 ms, ...), read
// as ms rounded. A seek to the time a read reported finds that frame, from
// the full files and in proxy mode (where the clip's frames are a grid of
// their own); a seek a ms past it finds the next one. A source given back
// and taken up again after any frame -- frame 0 too -- carries on with the
// next frame, never that one again.
void testExactFrameTimes(const std::filesystem::path &dir)
{
    std::printf("  30 fps: seeks find the frame a read reported, a resume the next one\n");
    orbiscore::env::set("ORBIS_NO_GPU_STITCH", "1"); // the same everywhere, GPU or not
    std::filesystem::create_directories(dir / "thirty");
    const Take t = writeTake(dir / "thirty", "20250816_103807", 0, 30);
    {
        // A proxy proxy mode takes: the two lenses side by side.
        testmedia::VideoSpec spec;
        spec.width = 64;
        spec.height = 32;
        spec.fps = 30;
        spec.frames = 49;
        CHECK(testmedia::writeVideo(t.proxy + ".mp4", spec));
        std::filesystem::rename(t.proxy + ".mp4", t.proxy);
    }
    constexpr int kRead = 12;
    std::vector<int64_t> want; // frame n's time as reads report it
    for (int n = 0; n < kRead; ++n)
        want.push_back(orbiscore::MsOfUs(std::llround(n * 1e6 / 30.0)));
    for (const bool proxy : {false, true}) {
        stitch::PreviewStitchConfig sc;
        sc.proxy = proxy;
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        CHECK(s.UsingProxy() == proxy);
        for (int n = 0; n < kRead; ++n)
            CHECK(s.ReadFrame().timestamp_ms == want[n]);
        for (int n = 0; n < kRead; ++n) {
            CHECK(s.SeekTo(want[n]));
            const int64_t got = s.ReadFrame().timestamp_ms;
            if (got != want[n])
                std::printf("    %s: seek to %lld ms gave %lld\n", proxy ? "proxy" : "full",
                            static_cast<long long>(want[n]), static_cast<long long>(got));
            CHECK(got == want[n]);
        }
        for (int n = 0; n + 1 < kRead; ++n) {
            CHECK(s.SeekTo(want[n] + 1));
            CHECK(s.ReadFrame().timestamp_ms == want[n + 1]);
        }
    }
    orbiscore::env::unset("ORBIS_NO_GPU_STITCH");
    // Given back after every frame read: a source on the GPU, or fallen back
    // from it (not one told to stay on the CPU, which holds nothing to give).
    for (const bool proxy : {false, true}) {
        stitch::PreviewStitchConfig sc;
        sc.proxy = proxy;
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        int released = 0;
        for (int n = 0; n < kRead; ++n) {
            const int64_t got = s.ReadFrame().timestamp_ms;
            if (got != want[n])
                std::printf("    %s: after a resume frame %d read as %lld ms, not %lld\n",
                            proxy ? "proxy" : "full", n, static_cast<long long>(got),
                            static_cast<long long>(want[n]));
            CHECK(got == want[n]);
            released += s.ReleaseGpu();
        }
        CHECK(released == kRead);
    }
}

// The GPU's decoder failing part-way: the read or seek it fails in goes on
// from that very frame on the processor, the picture as before; given back
// and taken up again the clip is on the GPU's decoder again. A file that
// doesn't read, or a frame the processor can't decode either, is an error as
// before.
void testDecoderFailure(const std::filesystem::path &dir)
{
    using ffmpegfaults::Call;
    std::printf("  the GPU's decoder fails part-way: on from there on the processor\n");
    std::filesystem::create_directories(dir / "decoder");
    const Take t = writeTake(dir / "decoder", "20250816_103808", 0, 30);
    // As H.264, which GPUs decode, each frame's picture its own.
    for (const std::string &lens : {t.lead, t.second}) {
        testmedia::VideoSpec spec;
        spec.width = spec.height = 256;
        spec.fps = 30;
        spec.frames = 50;
        spec.h264 = true;
        spec.luma = [&](int frame, int x, int y) {
            return uint8_t(40 + (x + y + 5 * frame + (lens == t.second ? 60 : 0)) % 160);
        };
        const std::string mp4 = lens + ".mp4";
        if (!testmedia::writeVideo(mp4, spec)) {
            std::printf("  (no H.264 encoder in this FFmpeg: skipped)\n");
            return;
        }
        std::filesystem::rename(mp4, lens);
    }
    appendTo(t.lead, oneX2Trailer(false, 0));
    stitch::PreviewStitchConfig sc;
    sc.width = 512;
    sc.height = 256;
    constexpr int kFrames = 24;
    std::vector<stitch::Frame> want;
    bool onGpu = false, allGpu = false;
    {
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        onGpu = !s.DecodesOnCpu();
        allGpu = s.AllGpu();
        for (int n = 0; n < kFrames; ++n) {
            want.push_back(s.ReadFrame());
            CHECK(!want.back().rgba.empty());
        }
    }
    const auto same = [&](const stitch::Frame &f, int n) {
        return f.timestamp_ms == want[n].timestamp_ms && f.rgba == want[n].rgba;
    };
    const auto armed = [](int after, int times) {
        ffmpegfaults::reset();
        ffmpegfaults::arm(Call::SendPacket, after, AVERROR(ENOMEM), times);
    };

    // Reading the file fails: not the decoder's doing, on any machine.
    {
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        CHECK(same(s.ReadFrame(), 0));
        const bool cpu = s.DecodesOnCpu();
        ffmpegfaults::reset();
        ffmpegfaults::arm(Call::ReadFrame, 0, AVERROR(EIO));
        bool failed = false;
        for (int n = 1; n < kFrames && !failed; ++n)
            failed = s.ReadFrame().rgba.empty();
        CHECK(failed && !s.GetLastError().empty());
        CHECK(s.DecodesOnCpu() == cpu && s.GetGpuFallback().failures == 0);
        ffmpegfaults::reset();
    }
    // The processor's decoder fails: nowhere else to go, an error as before.
    {
        orbiscore::env::set("ORBIS_DECODER", "cpu");
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        CHECK(same(s.ReadFrame(), 0));
        armed(0, 1);
        bool failed = false;
        for (int n = 1; n < kFrames && !failed; ++n)
            failed = s.ReadFrame().rgba.empty();
        CHECK(failed && s.GetLastError().find("decoding lens") != std::string::npos);
        CHECK(s.GetGpuFallback().failures == 0);
        ffmpegfaults::reset();
        orbiscore::env::unset("ORBIS_DECODER");
    }
    if (!onGpu) {
        std::printf("  (no GPU decoder for the clip: the rest skipped)\n");
        return;
    }

    stitch::NativeStitchSource s;
    CHECK(s.Open(t.lead, sc));
    for (int n = 0; n < 4; ++n)
        CHECK(same(s.ReadFrame(), n));
    CHECK(!s.GetGpuFallback().any());
    armed(0, 1);
    for (int n = 4; n < 16; ++n)
        CHECK(same(s.ReadFrame(), n)); // none left out, none failed
    CHECK(ffmpegfaults::failed(Call::SendPacket) == 1);
    CHECK(s.DecodesOnCpu() && s.AllGpu() == allGpu);
    CHECK(s.GetGpuFallback().decode && s.GetGpuFallback().mayPass());
    CHECK(s.GetGpuFallback().failures == 1);
    // The GPU tried again.
    CHECK(s.ReleaseGpu());
    CHECK(same(s.ReadFrame(), 16));
    CHECK(!s.DecodesOnCpu() && !s.GetGpuFallback().any() && s.GetGpuFallback().failures == 1);

    // In the frames a seek measures the seam from, and in a seek's frame.
    for (const int after : {0, 3, 8}) {
        CHECK(s.SeekTo(want[2].timestamp_ms) && same(s.ReadFrame(), 2));
        const int before = s.GetGpuFallback().failures;
        armed(after, 1);
        CHECK(s.SeekTo(want[20].timestamp_ms));
        CHECK(same(s.ReadFrame(), 20) && same(s.ReadFrame(), 21));
        while (s.GetGpuFallback().failures == before && !s.ReadFrame().rgba.empty()) { }
        CHECK(s.GetGpuFallback().failures == before + 1);
        ffmpegfaults::reset();
        CHECK(s.ReleaseGpu());
    }

    // At the clip's end, where the decoders are emptied: every frame comes,
    // then a clean end.
    CHECK(s.SeekTo(0));
    int frames = 0;
    while (!s.ReadFrame().rgba.empty())
        ++frames;
    CHECK(s.GetLastError().empty());
    CHECK(s.SeekTo(0));
    ffmpegfaults::reset();
    ffmpegfaults::arm(Call::SendFlush, 0, AVERROR(ENOMEM));
    int again = 0;
    while (!s.ReadFrame().rgba.empty())
        ++again;
    CHECK(ffmpegfaults::failed(Call::SendFlush) == 1);
    CHECK(s.GetLastError().empty() && again == frames);
    ffmpegfaults::reset();

    // The processor can't either (a damaged file): the first error, and the
    // next read goes on past it, as it would have without the GPU.
    CHECK(s.ReleaseGpu());
    CHECK(s.SeekTo(0));
    for (int n = 0; n < 4; ++n)
        CHECK(same(s.ReadFrame(), n));
    armed(0, -1);
    CHECK(s.ReadFrame().rgba.empty());
    CHECK(s.GetLastError().find("decoding lens") != std::string::npos);
    ffmpegfaults::reset();
    CHECK(!s.ReadFrame().rgba.empty());
    // (Opened while every decode failed, it is on the way through memory now,
    // whose stitch rounds differently: the same picture again on the GPU.)
    CHECK(s.SeekTo(want[4].timestamp_ms));
    CHECK(s.ReadFrame().timestamp_ms == want[4].timestamp_ms);
    CHECK(s.ReleaseGpu());
    CHECK(s.SeekTo(want[4].timestamp_ms) && same(s.ReadFrame(), 4));

    // Frames kept are on the decoder: it stays, and the read fails.
    if (s.ReleaseGpu() && s.SeekTo(0) && s.GpuViewAvailable()) {
        orbiscore::FramePts pts;
        const int kept = s.KeepNextPair(pts);
        CHECK(kept != 0);
        armed(0, 1);
        int more = 1;
        std::vector<int> all;
        while ((more = s.KeepNextPair(pts)) != 0)
            all.push_back(more);
        CHECK(!s.GetLastError().empty() && !s.DecodesOnCpu());
        ffmpegfaults::reset();
        for (const int h : all)
            s.ReleaseKeptPair(h);
        s.ReleaseKeptPair(kept);
    }
}

// The graphics card reset under a stitch source (the shared Vulkan device
// lost): the read that finds out fails and says so, the next one gives that
// very frame from a new device, the picture as before; a source that was idle
// meanwhile just reads on. Vulkan video decode is tried once more on the
// device after, then not again. Last of the tests: that stays so.
void testLostDevice(const Take &t)
{
    using Order = core::VulkanDecodeOrder;
    std::printf("  a lost Vulkan device: the source carries on, on a new one\n");
    stitch::PreviewStitchConfig sc;
    sc.width = 512;
    sc.height = 256;
    stitch::NativeStitchSource s, idle;
    CHECK(s.Open(t.lead, sc) && idle.Open(t.lead, sc));
    if (!s.AllGpu()) {
        std::printf("  (no Vulkan device to stitch the decoder's frames on: skipped)\n");
        return;
    }
    std::vector<stitch::Frame> want;
    for (int n = 0; n < 12; ++n) {
        want.push_back(s.ReadFrame());
        CHECK(!want.back().rgba.empty());
    }
    const auto same = [&](const stitch::Frame &f, int n) {
        return f.timestamp_ms == want[n].timestamp_ms && f.rgba == want[n].rgba;
    };
    // Kept to the end, so that a new device's queues can't get their handles.
    std::vector<AVBufferRef *> lostDevices;
    // Every queue used so far, the one sharedVulkanDevice() asks among them.
    const auto lose = [&] {
        lostDevices.push_back(core::sharedVulkanDevice());
        std::lock_guard<std::mutex> lk(vkloss::mx);
        vkloss::lost = vkloss::seen;
    };

    CHECK(s.SeekTo(0));
    for (int n = 0; n < 3; ++n)
        CHECK(same(s.ReadFrame(), n));
    CHECK(same(idle.ReadFrame(), 0));
    const uint64_t first = core::sharedVulkanGeneration();
    // One pipeline cache per device, the stitchers' too: it's still there
    // with none open, and goes with the device.
    const auto handle = [] {
        AVBufferRef *hw = core::sharedVulkanDevice();
        const VkDevice dev = static_cast<const AVVulkanDeviceContext *>(
                                 reinterpret_cast<const AVHWDeviceContext *>(hw->data)->hwctx)
                                 ->act_dev;
        av_buffer_unref(&hw);
        return dev;
    };
    const VkDevice firstDevice = handle();
    const std::shared_ptr<VkPipelineCache_T> pipelines = core::sharedPipelineCache(firstDevice);
    CHECK(pipelines && pipelines == core::sharedPipelineCache(firstDevice));
    CHECK(pipelines.use_count() >= 4); // here, the device's own, both sources' stitchers
    CHECK(!core::sharedPipelineCache(VK_NULL_HANDLE));
    CHECK(core::vulkanDecodeOrder() == Order::First);
    CHECK(!core::sharedDeviceLost(first));
    lose();
    CHECK(s.ReadFrame().rgba.empty());
    CHECK(s.GetLastError().find("the graphics card was reset") != std::string::npos);
    CHECK(core::sharedVulkanGeneration() == first + 1);
    CHECK(core::sharedDeviceLost(first) && !core::sharedDeviceLost(first + 1));
    CHECK(same(s.ReadFrame(), 3));
    CHECK(s.AllGpu());
    CHECK(same(idle.ReadFrame(), 1)); // no read of its own had to fail
    CHECK(!core::sharedPipelineCache(firstDevice));
    CHECK(pipelines.use_count() == 1); // nobody else is on the lost device
    const auto next = core::sharedPipelineCache(handle());
    CHECK(next && next != pipelines);
    CHECK(same(s.ReadFrame(), 4));
    // The clip's codec isn't one Vulkan video decodes: what counts is that
    // the device was asked for to decode on, where it can decode video.
    const bool decodes = core::vulkanDecodeOrder() != Order::First;
    CHECK(!decodes || core::vulkanDecodeOrder() == Order::AfterVaapi);

    // Found by whoever asks for the device next, and with a frame kept.
    orbiscore::FramePts pts;
    const int kept = s.GpuViewAvailable() ? s.KeepNextPair(pts) : 0;
    lose();
    AVBufferRef *hw = core::sharedVulkanDevice();
    CHECK(hw && hw->data != lostDevices.back()->data);
    av_buffer_unref(&hw);
    CHECK(core::sharedVulkanGeneration() == first + 2);
    CHECK(s.SeekTo(want[8].timestamp_ms));
    CHECK(same(s.ReadFrame(), 8));
    s.ReleaseKeptPair(kept); // gone with the device: nothing to release
    if (decodes) {
        CHECK(core::vulkanDecodeOrder() == Order::Off);
        CHECK(!core::vulkanDecodeDevice(Order::First) && !core::vulkanDecodeDevice(Order::Off));
        CHECK(s.GetGpuFallback().decode && s.GetGpuFallback().reset);
        CHECK(!s.GetGpuFallback().stitch);
    }
    for (AVBufferRef *&d : lostDevices)
        av_buffer_unref(&d);
}

void testPair(const Take &t)
{
    std::printf("  a lens per file: the take is one clip\n");
    std::string err;
    const auto clip = camera::ReadClipMetadata(t.lead, &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->model == "Insta360 ONE X2");
    CHECK(clip->lenses.size() == 2);
    if (clip->lenses.size() == 2) {
        CHECK(clip->lenses[0].source.path == t.lead && clip->lenses[0].source.stream == 0);
        CHECK(clip->lenses[1].source.path == t.second && clip->lenses[1].source.stream == 0);
    }
    CHECK(clip->calibrated);
    CHECK(clip->lenses[0].calibration.focalRefW == 2880.0);
    CHECK(clip->lensWidth == 64 && clip->fps == kFps);
    CHECK(clip->durationMs == 49 * 1000 / kFps); // the shorter lens
    CHECK(clip->proxyPath == t.proxy);
    // The proxy's lenses: one stream, the _00_ lens the left half.
    const auto proxy = clip->proxySources();
    CHECK(proxy.size() == 1 && proxy[0].lenses.size() == 2);
    if (proxy.size() == 1 && proxy[0].lenses.size() == 2) {
        const auto &l = proxy[0].lenses;
        CHECK(l[0].path == t.proxy && l[0].stream == 0 && l[1].path == t.proxy && l[1].stream == 0);
        CHECK(l[0].rect.x == 0.0 && l[1].rect.x == 0.5 && l[0].rect.w == 0.5 &&
              l[1].rect.w == 0.5 && l[0].rect.h == 1.0);
    }
    CHECK(clip->hasMotion);
    CHECK(clip->imuRateHz > 499.0 && clip->imuRateHz < 501.0); // ms ticks read as such
}

// When recording started, by the camera's clock: field 7 where the file has
// it, else the file's name; nothing when neither makes a date and time.
void testRecordingTime(const Take &t, const std::filesystem::path &dir)
{
    std::printf("  the recording time: field 7, else the file name\n");
    const auto named = camera::ReadClipMetadata(t.lead);
    CHECK(named && named->recordedLocal == "2025-08-16T10:38:07");

    std::filesystem::create_directories(dir / "field7");
    const Take withField = writeTake(dir / "field7", "20250816_103807", 20250817123456ull);
    const auto field = camera::ReadClipMetadata(withField.lead);
    CHECK(field && field->recordedLocal == "2025-08-17T12:34:56");

    // Month 13 isn't a date: the name's time then, and a name without one
    // gives none.
    std::filesystem::create_directories(dir / "bad");
    const Take bad = writeTake(dir / "bad", "20250816_103807", 20251316123456ull);
    const auto badField = camera::ReadClipMetadata(bad.lead);
    CHECK(badField && badField->recordedLocal == "2025-08-16T10:38:07");
    std::filesystem::create_directories(dir / "renamed");
    const Take renamed = writeTake(dir / "renamed", "ride");
    const auto none = camera::ReadClipMetadata(renamed.lead);
    CHECK(none && none->recordedLocal.empty());
}

void testSecondLensChecked(const Take &t)
{
    std::printf("  the second lens's file is checked, and followed\n");
    std::string err;
    camera::ReadFailure why = camera::ReadFailure::NotCamera;
    const auto expectFailure = [&](const char *what) {
        err.clear();
        const bool none = !camera::ReadClipMetadata(t.lead, &err, &why);
        CHECK(none);
        CHECK(why == camera::ReadFailure::Unreadable);
        if (err.find(what) == std::string::npos) {
            std::printf("  expected \"%s\", got \"%s\"\n", what, err.c_str());
            CHECK(false);
        }
    };

    // Gone: the cached clip notices.
    CHECK(camera::ReadClipMetadata(t.lead));
    std::filesystem::rename(t.second, t.second + ".away");
    expectFailure("the second lens's file is missing (VID_20250816_103807_10_001.insv)");
    std::filesystem::rename(t.second + ".away", t.second);
    CHECK(camera::ReadClipMetadata(t.lead));

    // Another size.
    CHECK(writeLens(t.second, 32, 49));
    expectFailure("doesn't match the clip");
    // Much shorter.
    CHECK(writeLens(t.second, 64, 30));
    expectFailure("doesn't match the clip");
    // A clip of its own (it has a trailer).
    CHECK(writeLens(t.second, 64, 49));
    appendTo(t.second, oneX2Trailer());
    expectFailure("a clip of its own");

    CHECK(writeLens(t.second, 64, 49));
    CHECK(camera::ReadClipMetadata(t.lead));
}

// Two lens streams of different sizes in one file (a damaged one): refused,
// as a second lens's file of another size is.
void testLensStreamSizes(const std::filesystem::path &dir)
{
    std::printf("  one file's lens streams of different sizes: refused\n");
    const auto sub = dir / "sizes";
    std::filesystem::create_directories(sub);
    const std::string big = (sub / "big.mp4").string(), small = (sub / "small.mp4").string();
    for (const auto &[path, size] : {std::pair(big, 64), std::pair(small, 32)}) {
        testmedia::VideoSpec spec;
        spec.width = spec.height = size;
        spec.frames = 10;
        CHECK(testmedia::writeVideo(path, spec));
    }
    const std::string clip = (sub / "VID_20250816_103809_00_001.insv").string();
    const auto write = [&](const std::string &lens1) {
        CHECK(testmedia::joinVideos(clip + ".mp4", {{big}, {lens1}}));
        std::filesystem::rename(clip + ".mp4", clip);
        appendTo(clip, oneX2Trailer());
    };
    std::string err;
    write(big);
    CHECK(camera::ReadClipFresh(clip).clip);
    write(small);
    const camera::ClipRead read = camera::ReadClipFresh(clip);
    CHECK(!read.clip && !read.unknownVideo);
    CHECK(read.error.find("64x64 and 32x32") != std::string::npos);
}

// Lens streams tagged with different colour ranges: each lens is converted
// by its own, also where the GPU would decode the clip and stitch it with
// one conversion for both. And that's not a GPU failure to tell the user of.
void testLensColourTags(const std::filesystem::path &dir)
{
    std::printf("  lenses with different colour tags: each converted by its own\n");
    const auto sub = dir / "tags";
    std::filesystem::create_directories(sub);
    const Take t = writeTake(sub, "20250816_103810");
    const auto write = [&](const std::string &path, bool fullRange, int frames) {
        testmedia::VideoSpec spec;
        spec.width = spec.height = 256;
        spec.frames = frames;
        spec.h264 = true; // which GPUs decode
        spec.fullRange = fullRange;
        spec.luma = [](int, int, int) { return uint8_t(60); };
        if (!testmedia::writeVideo(path + ".mp4", spec))
            return false;
        std::filesystem::rename(path + ".mp4", path);
        return true;
    };
    stitch::PreviewStitchConfig sc;
    sc.width = 512;
    sc.height = 256;
    sc.method = stitch::PreviewStitchConfig::Method::FixedSeam; // the lenses as they are
    // The grey in the middle of each lens: ahead and behind.
    const auto greys = [&](bool &allGpu, bool &fellBack) {
        stitch::NativeStitchSource s;
        CHECK(s.Open(t.lead, sc));
        const stitch::Frame f = s.ReadFrame();
        CHECK(f.rgba.size() == size_t(512 * 256 * 4));
        allGpu = s.AllGpu();
        fellBack = s.GetGpuFallback().decode;
        if (f.rgba.empty())
            return std::pair(-1, -1);
        const auto at = [&](int x) { return int(f.rgba[size_t((128 * 512 + x) * 4)]); };
        return std::pair(at(256), at(0));
    };
    bool gpuAlike = false, gpuMixed = false;
    // Without a GPU every clip has fallen back.
    bool fellBackAlike = false, fellBackMixed = false;
    // Code 60 is grey 60 in full range, (60 - 16) * 255 / 219 = 51 in limited.
    const auto within = [](int got, int want) { return std::abs(got - want) <= 2; };
    const auto lens = [&](std::pair<int, int> g, int front, int back) {
        const bool ok = within(g.first, front) && within(g.second, back);
        if (!ok)
            std::printf("    greys %d ahead, %d behind; want %d and %d\n", g.first, g.second, front,
                        back);
        return ok;
    };
    for (const bool first : {true, false}) {
        if (!write(t.lead, first, 50) || !write(t.second, first, 49)) {
            std::printf("  (no H.264 encoder in this FFmpeg: skipped)\n");
            return;
        }
        appendTo(t.lead, oneX2Trailer());
        const int own = first ? 60 : 51, other = first ? 51 : 60;
        CHECK(lens(greys(gpuAlike, fellBackAlike), own, own));
        CHECK(write(t.second, !first, 49));
        CHECK(lens(greys(gpuMixed, fellBackMixed), own, other)); // lens 0 looks ahead
        CHECK(!gpuMixed && fellBackMixed == fellBackAlike);
    }
    if (!gpuAlike)
        std::printf("  (no GPU lens path here: only the processor's conversion checked)\n");
}

void testClipFileOf(const Take &t)
{
    std::printf("  any file of the take names its clip\n");
    std::string err;
    CHECK(camera::ClipFileOf(t.lead) == t.lead);
    CHECK(camera::ClipFileOf(t.second, &err) == t.lead);
    CHECK(camera::ClipFileOf(t.proxy, &err) == t.lead);
    // Without its clip file: a reason, not a clip.
    std::filesystem::rename(t.lead, t.lead + ".away");
    CHECK(camera::ClipFileOf(t.second, &err).empty());
    CHECK(err == "part of the clip VID_20250816_103807_00_001.insv, which isn't in the same "
                 "folder");
    std::filesystem::rename(t.lead + ".away", t.lead);
    // Any other name is its own clip, read or not.
    const std::string other = (std::filesystem::path(t.lead).parent_path() / "clip.insv").string();
    CHECK(camera::ClipFileOf(other) == other);
}

// No stitched preview in the trailer, but each lens's first frame: the
// preview is stitched from them, so both lenses' pictures are in it.
void testStitchedThumbnail(const Take &t)
{
    std::printf("  the preview stitched from the lens pictures\n");
    if (testmedia::encodeH264Picture(64, 64, 128).empty()) {
        std::printf("  (skipped: no H.264 encoder in this FFmpeg)\n");
        return;
    }
    CHECK(!camera::ReadClipThumbnail(t.lead)); // no lens pictures yet
    CHECK(writeLens(t.lead, 64, 50));
    appendTo(t.lead, oneX2Trailer(true));
    const auto thumb = camera::ReadClipThumbnail(t.lead);
    CHECK(thumb.has_value());
    if (!thumb)
        return;
    CHECK(thumb->width == 1024 && thumb->height == 512);
    CHECK(thumb->nv12.size() == size_t(1024 * 512 * 3 / 2));
    // A bright half and a dark one (not just the greys themselves: the
    // stitch fades one into the other across the seam).
    int bright = 0, dark = 0;
    for (int i = 0; i < 1024 * 512; ++i) {
        const int y = thumb->nv12[size_t(i)];
        bright += y > 150;
        dark += y < 70;
    }
    CHECK(bright > 1024 * 512 / 5 && dark > 1024 * 512 / 5);
}

// The GPS track in the clip's video time: field 98.3 is its first frame.
// Without field 98 it isn't used; without GPS there's none.
void testGps(const std::filesystem::path &dir)
{
    std::printf("  the GPS track, lined up with the video\n");
    constexpr uint64_t t0 = 1700000000000ull;
    Bytes gps;
    for (int i = 0; i < 30; ++i) // a fix a second, each over 10 records
        gps.raw(testtrailer::gpsRecord(t0 + uint64_t(i / 10) * 1000 + 996, 'A', 45.5, 'N', 7.25,
                                       'E', i < 20 ? 0.1 : 5.0, i < 20 ? -1.0 : 90.0, 8.0));
    const auto take = [&](const char *sub, uint64_t firstFrame) {
        std::filesystem::create_directories(dir / sub);
        const Take t = writeTake(dir / sub);
        CHECK(writeLens(t.lead, 64, 50));
        appendTo(t.lead, oneX2Trailer(false, 0, gps.b, firstFrame));
        return t;
    };
    const Take lined = take("gps", t0 + 404);
    const auto clip = camera::ReadClipMetadata(lined.lead);
    CHECK(clip && clip->gpsFixes == 30);
    const camera::ClipTelemetry tele = camera::ReadClipTelemetry(lined.lead);
    const auto &track = tele.gps;
    CHECK(track && track->fixes.size() == 3 &&
          track->clockStamped); // nothing for the IMU to match: as stamped
    if (track && track->fixes.size() == 3) {
        CHECK(track->fixes[0].timeMs == 592 && track->fixes[2].timeMs == 2592);
        CHECK(track->fixes[0].latitude == 45.5 && track->fixes[0].longitude == 7.25);
        CHECK(std::isnan(track->fixes[0].headingDeg)); // -1: standing still
        CHECK(track->fixes[2].headingDeg == 90.0 && track->fixes[2].speedMps == 5.0);
    }
    const Take unaligned = take("gps_no98", 0);
    CHECK(camera::ReadClipMetadata(unaligned.lead));
    // The trailer's IMU spans 200 us, less than a step of motion (orbiscore_test
    // has BuildMotion on a ride).
    CHECK(tele.motion.empty());
    CHECK(!camera::ReadClipTelemetry(unaligned.lead).gps);
    const camera::ClipTelemetry missing =
        camera::ReadClipTelemetry((dir / "missing.insv").string());
    CHECK(!missing.gps && missing.motion.empty());
}

void testHighlights(const std::filesystem::path &dir)
{
    std::printf("  the highlight marks, as video time\n");
    // Field 24 is 4407 in the ONE X2's ms ticks; the take is 2 s (50 frames
    // at 25 fps). A mark before the first frame and one past the end are
    // left out.
    Bytes anchors;
    anchors.u8(1).u32(4).u64(4407 + 1500).u64(4000).u64(4407 + 500).u64(4407 + 60000);
    for (uint8_t t : {2, 3, 4, 16, 17, 18})
        anchors.u8(t).u32(0);
    std::filesystem::create_directories(dir / "marks");
    const Take t = writeTake(dir / "marks");
    CHECK(writeLens(t.lead, 64, 50));
    appendTo(t.lead, oneX2Trailer(false, 0, {}, 0, anchors.b));
    const auto clip = camera::ReadClipMetadata(t.lead);
    CHECK(clip && clip->highlightMs == std::vector<int64_t>({500, 1500}));
    // A take without the record has none.
    std::filesystem::create_directories(dir / "marks_none");
    const auto plain = camera::ReadClipMetadata(writeTake(dir / "marks_none").lead);
    CHECK(plain && plain->highlightMs.empty());
}

// The A1's trailer, cut down: the model, field 24 (`firstFrame`), the
// calibration, field 69, a little IMU and the flight controller's attitude:
// level, then the nose 26 deg down (fast forward flight).
constexpr double kA1NoseDeg = -26.0;

std::vector<uint8_t> a1Trailer(uint64_t firstFrame = 1000300)
{
    Bytes meta;
    meta.pbString(1, "A1000000000000000001").pbString(2, "Antigravity A1");
    meta.pbString(3, "10.0.397.3_5.5").pbVarint(24, firstFrame).pbDouble(25, 21.247);
    Bytes crop; // window_crop_info: src 5248², dst 5248²
    crop.pbVarint(1, 5248).pbVarint(2, 5248).pbVarint(3, 5248).pbVarint(4, 5248);
    meta.pbBytes(27, crop.b);
    meta.pbString(54, "2_1.5_3742.5_3741.8_2620.9_2617.6_-177.5_-89.95_90.4_0_0_0_"
                      "-0.056_0.204_-0.534_0.0008_0.00004_10496_5248_155_"
                      "1.5_3754.8_3755.1_7875.9_2606.2_-179.4_-89.9_89.4_-0.0001_0.00002_"
                      "-0.071_-0.050_0.170_-0.499_0.0001_0.00003_10496_5248_155_197632");
    for (float v : {0.5f, 0.5f, -0.5f, 0.5f}) // field 69
        meta.pbFloat(69, v);
    Bytes imu; // 56-byte doubles, 1 ms apart
    for (int i = 0; i < 100; ++i) {
        imu.u64(1000000 + uint64_t(i) * 1000);
        for (double v : {0.0, 1.0, 0.0, 0.0, 0.0, 0.0})
            imu.f64(v);
    }
    // The attitude, x, y, z, w (the nose turns about body y).
    const double nose = kA1NoseDeg * std::numbers::pi / 180.0;
    Bytes attitude;
    attitude.u64(1000000).f32(0).f32(0).f32(0).f32(1).f32(0).f32(0).f32(0);
    attitude.u64(1020000)
        .f32(0)
        .f32(float(std::sin(nose / 2)))
        .f32(0)
        .f32(float(std::cos(nose / 2)))
        .f32(15)
        .f32(0)
        .f32(0);
    return testtrailer::insvTrailer({{0x101, meta.b}, {0x300, imu.b}, {0x2500, attitude.b}}, true,
                                    256);
}

// An Antigravity A1 clip (docs/formats/antigravity-a1.md): both lenses as
// streams of one VID_<date>_<time>_<n>.insv, the trailer in 256 KiB slots
// with no record headers (cut down here), the proxy PRX_….prx with the
// clip's own name.
void testAntigravityA1(const std::filesystem::path &dir)
{
    std::printf("  Antigravity A1: one file, a proxy named without a lens token\n");
    const std::string vid = (dir / "VID_20261028_165044_011.insv").string();
    const std::string prx = (dir / "PRX_20261028_165044_011.prx").string();
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    spec.fps = kFps;
    spec.frames = 50;
    spec.streams = 2;
    CHECK(testmedia::writeVideo(vid + ".mp4", spec));
    std::filesystem::rename(vid + ".mp4", vid);
    appendTo(vid, a1Trailer());
    const double nose = kA1NoseDeg * std::numbers::pi / 180.0;
    CHECK(writeLens(prx, 32, 50));

    std::string err;
    const auto clip = camera::ReadClipMetadata(vid, &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->maker == "Antigravity" && clip->model == "Antigravity A1");
    CHECK(clip->lenses.size() == 2);
    if (clip->lenses.size() == 2) {
        CHECK(clip->lenses[0].source.path == vid && clip->lenses[0].source.stream == 0);
        CHECK(clip->lenses[1].source.path == vid && clip->lenses[1].source.stream == 1);
    }
    CHECK(clip->calibrated && clip->lenses[0].calibration.focalRefW == 5248.0);
    // Its lenses look down and up: turned so the picture is level and faces
    // the drone's nose.
    CHECK(clip->mountYawDeg == -90.0 && clip->mountPitchDeg == 90.0 && clip->mountRollDeg == 0.0);
    CHECK(clip->proxyPath == prx);
    // Lens 0 is the proxy's left half, as on the ONE X2 (not the X5).
    CHECK(clip->parts[0].proxyLenses.size() == 2 && clip->parts[0].proxyLenses[0].path == prx &&
          clip->parts[0].proxyLenses[0].rect.x == 0.0 &&
          clip->parts[0].proxyLenses[1].rect.x == 0.5);
    CHECK(camera::ClipFileOf(vid) == vid);
    CHECK(camera::ClipFileOf(prx, &err) == vid);

    // Up and north from the attitude in the IMU's axes: body <- IMU is field
    // 69's permutation and the camera's 9.7 deg pitch up in the airframe, so
    // a body facing north pitched by p puts up at (0, cos(p + 9.7),
    // sin(p + 9.7)) and north at (0, -sin(p + 9.7), cos(p + 9.7)).
    const auto track = camera::ReadClipImu(vid);
    CHECK(track && track->orientation.size() == 2);
    if (track && track->orientation.size() == 2) {
        for (int k = 0; k < 2; ++k) {
            const double p = (k == 0 ? 0.0 : nose) + 9.7 * std::numbers::pi / 180.0;
            const orbiscore::OrientationSample &u = track->orientation[k];
            CHECK(u.timestamp == (k == 0 ? 1000000u : 1020000u));
            CHECK(std::fabs(u.up[0]) < 1e-6 && std::fabs(u.up[1] - std::cos(p)) < 1e-6 &&
                  std::fabs(u.up[2] - std::sin(p)) < 1e-6);
            CHECK(std::fabs(u.north[0]) < 1e-6 && std::fabs(u.north[1] + std::sin(p)) < 1e-6 &&
                  std::fabs(u.north[2] - std::cos(p)) < 1e-6);
        }
    }
}

// A renamed A1 take (docs/formats/antigravity-a1.md): the name each file
// holds gives the clip its recording time to the second (field 7 has
// minutes only) and leads it to its proxy; a proxy renamed alike is found by
// the stem, and both ways only when its trailer is the same take's.
void testA1Renamed(const std::filesystem::path &dir)
{
    std::printf("  Antigravity A1, renamed: the names the files hold, the proxy by its take\n");
    const auto sub = dir / "a1_renamed";
    std::filesystem::create_directories(sub);
    // A clip and a proxy named `vid` / `prx` on disk, `stamp` in the names
    // they hold; `proxyFirstFrame` is the proxy's field 24.
    const auto write = [&](const std::string &vid, const std::string &prx, const std::string &stamp,
                           uint64_t firstFrame, uint64_t proxyFirstFrame) {
        testmedia::VideoSpec spec;
        spec.width = spec.height = 64;
        spec.fps = kFps;
        spec.frames = 50;
        spec.streams = 2;
        CHECK(testmedia::writeVideo(vid + ".mp4", spec));
        std::filesystem::rename(vid + ".mp4", vid);
        CHECK(testtrailer::holdName(vid, "VID_" + stamp + ".insv"));
        appendTo(vid, a1Trailer(firstFrame));
        CHECK(writeLens(prx, 32, 50));
        CHECK(testtrailer::holdName(prx, "PRX_" + stamp + ".prx"));
        appendTo(prx, a1Trailer(proxyFirstFrame));
    };
    std::string err;

    // Both renamed alike, as the contributor's second set came.
    const std::string vid = (sub / "Video8K30.insv").string();
    const std::string prx = (sub / "Video8K30.prx").string();
    write(vid, prx, "20261029_170732_021", 659569622, 659569622);
    CHECK(orbiscore::ReadInsvHeldName(vid) == "VID_20261029_170732_021.insv");
    CHECK(orbiscore::ReadInsvHeldName(prx) == "PRX_20261029_170732_021.prx");
    const auto clip = camera::ReadClipMetadata(vid, &err);
    CHECK(clip && clip->recordedLocal == "2026-10-29T17:07:32");
    CHECK(clip && clip->proxyPath == prx);
    CHECK(camera::ClipFileOf(prx, &err) == vid);

    // Only the clip renamed: its proxy by the name the clip holds.
    const std::string flight = (sub / "flight.insv").string();
    const std::string kept = (sub / "PRX_20261029_170608_020.prx").string();
    write(flight, kept, "20261029_170608_020", 575986304, 575986304);
    const auto renamed = camera::ReadClipMetadata(flight, &err);
    CHECK(renamed && renamed->recordedLocal == "2026-10-29T17:06:08");
    CHECK(renamed && renamed->proxyPath == kept);

    // Another take's proxy under the clip's stem: not its proxy, and it
    // doesn't lead to the clip.
    const std::string other = (sub / "other.insv").string();
    const std::string stray = (sub / "other.prx").string();
    write(other, stray, "20261029_170123_013", 291816338, 320568766);
    const auto lone = camera::ReadClipMetadata(other, &err);
    CHECK(lone && lone->proxyPath.empty());
    CHECK(camera::ClipFileOf(stray, &err).empty());

    // A file that holds no name (FFmpeg's own MP4).
    CHECK(!orbiscore::ReadInsvHeldName((dir / "VID_20261028_165044_011.insv").string()));
}

} // namespace

// An X5 trailer, cut down, for one file of a split recording (§1, field 26):
// the model, field 24 (`firstFrame`, us), the group's `index` and first file
// `identify`, and IMU samples 1 ms apart over [imuFrom, imuTo) us whose gyro
// x is `gyroX` (so a test can tell the parts' samples apart).
// `timeMapOffsetMs` > 0: a copy Insta360 software re-wrote after a trim,
// its video starting that far into the original (record 128, TimeMap);
// `cutOutMs` > 0: made of two stretches, that much cut out after frame 5.
// `model`: the model field, another camera's in the X5's layout.
std::vector<uint8_t> x5PartTrailer(const std::string &serial, uint64_t firstFrame, uint64_t index,
                                   const std::string &identify, uint64_t imuFrom, uint64_t imuTo,
                                   double gyroX, double timeMapOffsetMs = 0.0,
                                   double cutOutMs = 0.0, const std::string &model = "Insta360 X5")
{
    Bytes meta;
    meta.pbString(1, serial).pbString(2, model).pbString(3, "v1.5.6_build1");
    meta.pbVarint(7, 20250927144221).pbVarint(24, firstFrame);
    Bytes group; // {1: type, 2: index, 3: identify, 4: total}
    group.pbVarint(1, 20).pbVarint(2, index).pbString(3, identify).pbVarint(4, 0);
    meta.pbBytes(26, group.b);
    Bytes imu;
    for (uint64_t t = imuFrom; t < imuTo; t += 1000) {
        imu.u64(t);
        for (double v : {0.0, 1.0, 0.0, gyroX, 0.0, 0.0})
            imu.f64(v);
    }
    if (timeMapOffsetMs <= 0.0)
        return testtrailer::insvTrailer({{0x101, meta.b}, {0x300, imu.b}}, true);
    // {u32 header size, trims, pair bytes, frames, 16 B zero}, a trim
    // {duration, source start, source end}, then (video ms, original ms).
    constexpr int kPairs = 10;
    Bytes map;
    const double frameMs = 1000.0 / kFps;
    map.u32(32).u32(cutOutMs > 0.0 ? 2 : 1).u32(16 * kPairs).u32(kPairs).u64(0).u64(0);
    if (cutOutMs > 0.0) {
        map.f64(6 * frameMs).f64(timeMapOffsetMs).f64(timeMapOffsetMs + 6 * frameMs);
        const double second = timeMapOffsetMs + 6 * frameMs + cutOutMs;
        map.f64((kPairs - 6) * frameMs).f64(second).f64(second + (kPairs - 6) * frameMs);
    } else {
        map.f64(kPairs * frameMs).f64(timeMapOffsetMs).f64(timeMapOffsetMs + kPairs * frameMs);
    }
    for (int i = 0; i < kPairs; ++i)
        map.f64(i * frameMs).f64(i * frameMs + timeMapOffsetMs + (i >= 6 ? cutOutMs : 0.0));
    return testtrailer::insvTrailer({{0x101, meta.b}, {0x300, imu.b}, {0x8000, map.b}}, true);
}

// Both lenses as streams of one file, `frames` frames whose grey tells the
// part (`grey0`) and the frame.
bool writeX5Part(const std::string &path, int frames, int grey0, int fps = kFps)
{
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    spec.fps = fps;
    spec.frames = frames;
    spec.streams = 2;
    spec.luma = [grey0](int frame, int, int) { return uint8_t(grey0 + 2 * frame); };
    if (!testmedia::writeVideo(path + ".mp4", spec))
        return false;
    std::filesystem::rename(path + ".mp4", path);
    return true;
}

// An X5 Interval photo's trailer, cut down (docs/formats/insta360-x5.md §3.6):
// records in the order the X5 writes them, chained (no offsets table), the
// preview before the metadata; in the metadata the model, field 24 (`taken`,
// us), field 26 (`type`, the series' first photo `identify`), field 27's
// whole 5376 window and the X5's calibration string (lens 1's centre in the
// right half); the IMU record one gravity vector, repeated, no gyro (in the
// 56-byte samples of the video tests; the X5 writes 20-byte ones).
// `guard`: field 68, the camera's lens-guard setting (0 bare, 5 fitted); -1
// leaves it out. `model`: the model field, another camera's in the X5's
// layout; `window` false leaves field 27 out.
std::vector<uint8_t> x5PhotoTrailer(const std::string &serial, uint64_t taken, uint64_t type,
                                    const std::string &identify, int guard = 5,
                                    const std::string &model = "Insta360 X5", bool window = true)
{
    Bytes meta;
    meta.pbString(1, serial).pbString(2, model).pbString(3, "v1.11.10_build1");
    meta.pbVarint(7, 20260815081108).pbVarint(24, taken);
    if (guard >= 0)
        meta.pbVarint(68, static_cast<uint64_t>(guard));
    Bytes group; // {1: type, 2: index, 3: identify, 4: total}
    group.pbVarint(1, type).pbVarint(2, 1).pbString(3, identify).pbVarint(4, 0);
    meta.pbBytes(26, group.b);
    if (window) {
        Bytes crop;
        crop.pbVarint(1, 5376).pbVarint(2, 5376).pbVarint(3, 5376).pbVarint(4, 5376);
        meta.pbBytes(27, crop.b);
    }
    meta.pbString(111,
                  "2_2.000000_4294.030_4293.860_2703.310_2684.030_0.241_0.068_89.993_0.000000_"
                  "0.000000_0.000000_0.22969893_1.60199785_-1.24233508_-3.16975212_0.00000000_"
                  "-0.00144594_0.00040147_-0.00395632_-0.00326463_0.00195414_0.00044626_"
                  "0.01116405_0.00953672_10752_5376_113_2.000000_4277.660_4277.270_8073.210_"
                  "2692.040_-0.088_-0.141_88.580_0.000774_0.000174_-0.031796_0.24695949_"
                  "1.25187707_0.26544470_-5.21495152_0.00000000_-0.00144929_-0.00059055_"
                  "0.00577204_0.01037207_-0.00314844_-0.00378038_-0.00842754_-0.02442369_10752_"
                  "5376_113_394240");
    // 99 samples, not the X5's 100: 56-byte samples in a record whose size
    // 20 doesn't divide too (ParseImu tells the layouts apart by it).
    Bytes imu;
    for (int i = 0; i < 99; ++i) {
        imu.u64(taken - 49000 + 1000 * i);
        for (double v : {-0.99, 0.12, -0.06, 0.0, 0.0, 0.0})
            imu.f64(v);
    }
    Bytes preview;
    for (int i = 0; i < 4096; ++i)
        preview.u8(0x80);
    return testtrailer::insvTrailer({{0x300, imu.b}, {0x101, meta.b}, {0x200, preview.b}}, false);
}

// A photo, both lenses side by side; its grey tells it apart. With a
// megabyte of Exif-like data ahead of the picture, as the X5's: FFmpeg's
// probe then sees only the photo's start, as on a real one.
bool writeX5Photo(const std::string &path, int grey, const std::vector<uint8_t> &trailer)
{
    return testmedia::writeJpeg(
        path, 256, 128,
        [grey](int x, int y) { return uint8_t(grey + ((x * 7 + y * 13) % 16) - 8); }, trailer,
        1100000);
}

// Interval series of X5 photos (§3.6): a photo opens its series from there
// on, a photo a frame at 30 a second, in the order they were taken; each
// lens its half; any photo of it names the first; another series beside it
// and a single photo are no part of it; the first gone, the earliest left.
void testIntervalPhotos(const std::filesystem::path &dir)
{
    std::printf("  X5 Interval photos: a series as one clip, a photo a frame\n");
    const auto sub = dir / "interval";
    std::filesystem::create_directories(sub);
    const std::string serial = "IAHEA25088AYDQ";
    const auto name = [](int n) {
        char b[64];
        std::snprintf(b, sizeof b, "IMG_20260815_0811%02d_00_%03d.insp", n, n);
        return std::string(b);
    };
    const std::string identify = "./DCIM/Camera01/" + name(3);
    // Six photos from _003, 10.3 s apart but one 11.5 s gap; their names
    // out of the order they were taken in for _005 and _006 (field 24 rules).
    const uint64_t takenUs[] = {115121549, 125405226, 146122259, 135779862, 156582634, 168082634};
    std::vector<std::string> photos;
    for (int k = 0; k < 6; ++k) {
        const std::string path = (sub / name(3 + k)).string();
        if (!writeX5Photo(path, 40 + 30 * k, x5PhotoTrailer(serial, takenUs[k], 5, identify))) {
            std::printf("  (no MJPEG encoder: skipped)\n");
            return;
        }
        photos.push_back(path);
    }
    // Another series (_001, _002) and a single photo (_020) beside them.
    const std::string other1 = (sub / name(1)).string(), other2 = (sub / name(2)).string();
    const std::string otherId = "./DCIM/Camera01/" + name(1);
    CHECK(writeX5Photo(other1, 200, x5PhotoTrailer(serial, 81712530, 5, otherId, 0)));
    CHECK(writeX5Photo(other2, 210, x5PhotoTrailer(serial, 92012198, 5, otherId, 0)));
    const std::string single = (sub / name(20)).string();
    CHECK(writeX5Photo(single, 220, x5PhotoTrailer(serial, 300000000, 0, "")));

    const auto notes = orbiscore::ReadInsvMakerNotes(photos[0]);
    CHECK(notes && notes->file_group_type == orbiscore::kInsvGroupIntervalPhotos &&
          notes->file_group_identify == identify && notes->first_frame_timestamp == takenUs[0]);
    std::string err;
    const auto clip = camera::ReadClipMetadata(photos[0], &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    // In the order taken: _003 _004 _006 _005 _007 _008.
    const int order[] = {0, 1, 3, 2, 4, 5};
    CHECK(clip->photoCount == 6 && clip->parts.size() == 6);
    for (size_t i = 0; i < clip->parts.size() && i < 6; ++i) {
        const camera::Part &p = clip->parts[i];
        CHECK(p.path == photos[order[i]] && p.still);
        CHECK(p.startUs == std::llround(i * 1e6 / 30.0) &&
              p.startUs + p.durationUs == std::llround((i + 1) * 1e6 / 30.0));
        CHECK(p.lenses.size() == 2 && p.lenses[0].path == p.path && p.lenses[0].rect.x == 0.0 &&
              p.lenses[1].rect.x == 0.5 && p.lenses[0].rect.w == 0.5);
    }
    CHECK(clip->fps == 30.0 && clip->durationMs == 200 && clip->lensWidth == 128 &&
          clip->lensHeight == 128 && !clip->untestedModel);
    // The extended string's blocks in order: a photo states no track order
    // (field 80).
    CHECK(clip->calibrated && clip->lenses[0].calibration.focalRefW == 5376 &&
          std::abs(clip->lenses[0].calibration.fx - 4294.03) < 1e-6 &&
          std::abs(clip->lenses[1].calibration.fx - 4277.66) < 1e-6);
    // The model's lens correction for photos (InsvModel::photoLensCorrection),
    // where its videos have none.
    CHECK(clip->lensCorrection == *orbiscore::FindInsvModel("Insta360 X5").photoLensCorrection &&
          !(clip->lensCorrection == orbiscore::SeamCorrection{}));
    CHECK(std::abs(clip->timelapseIntervalSec - 10.374636) < 1e-6 && // the median gap
          std::abs(clip->captureScale - 30 * clip->timelapseIntervalSec) < 1e-9);
    CHECK(clip->recordedLocal == "2026-08-15T08:11:08" && clip->missingFirst.empty());
    // No lens-guard table in a photo: the X5's own (InsvModel::lensProfiles).
    CHECK(clip->bareLens && clip->premiumGuard && clip->standardGuard &&
          clip->premiumGuard->name == "ProtectorS" && clip->premiumGuard->fov_deg == 195 &&
          clip->premiumGuard->poly[1] == 0.032190650500000001 && clip->bareLens->fov_deg == 200);
    // The camera's lens-guard setting (field 68, read the X5's way): a guard
    // fitted on the series, bare on the single photo, unknown without the
    // field.
    CHECK(clip->guardSetting == orbiscore::LensGuardSetting::Fitted);
    {
        const auto bare = camera::ReadClipMetadata(other1, &err);
        CHECK(bare && bare->guardSetting == orbiscore::LensGuardSetting::Bare);
        const std::string u1 = (sub / name(21)).string(), u2 = (sub / name(22)).string();
        const std::string uId = "./DCIM/Camera01/" + name(21);
        CHECK(writeX5Photo(u1, 230, x5PhotoTrailer(serial, 310000000, 5, uId, -1)));
        CHECK(writeX5Photo(u2, 240, x5PhotoTrailer(serial, 320000000, 5, uId, -1)));
        const auto none = camera::ReadClipMetadata(u1, &err);
        CHECK(none && !none->guardSetting.has_value());
        std::filesystem::remove(u1);
        std::filesystem::remove(u2);
    }
    // The pictures in that order, a photo a frame.
    {
        orbiscore::FisheyeDemux d;
        CHECK(d.open(clip->partSources(), err));
        CHECK(std::abs(d.lens(0).fps - 30.0) < 1e-9 && d.lens(0).durationUs == 200000);
        bool inOrder = true;
        int n = 0;
        const auto mean = [](const orbiscore::Image &img) {
            double sum = 0;
            for (size_t i = 1; i < img.rgb.size(); i += 3)
                sum += img.rgb[i];
            return sum / (img.rgb.size() / 3.0);
        };
        for (orbiscore::Image a, b; d.readNextPair(a, b, nullptr, err); ++n)
            inOrder = inOrder && n < 6 && std::abs(mean(a) - (40 + 30 * order[n])) < 3 &&
                      std::abs(mean(b) - (40 + 30 * order[n])) < 3;
        CHECK(err.empty() && inOrder && n == 6);
    }
    // Levelled by each photo's gravity, timed by when it was taken; no heading.
    CHECK(clip->hasMotion && clip->orientationPerFrame && !clip->heading);
    {
        const auto track = camera::ReadClipImu(photos[0]);
        CHECK(track && track->samples.empty() && track->orientation.size() == 6 &&
              track->axisMap == std::string("-z,-x,y"));
        if (track && track->frameTimes.size() == 6) {
            for (size_t i = 0; i < 6; ++i)
                CHECK(std::abs(track->frameTimes[i].videoSec -
                               std::llround(i * 1e6 / 30.0) * 1e-6) < 1e-9 &&
                      std::abs(track->frameTimes[i].trackSec -
                               (takenUs[order[i]] - takenUs[0]) * 1e-6) < 1e-9);
            const orbiscore::OrientationSample &o = track->orientation[0];
            CHECK(o.up[0] == -0.99 && o.up[1] == 0.12 && o.up[2] == -0.06 && o.north[0] == 0.0 &&
                  o.north[1] == 0.0 && o.north[2] == 0.0);
        }
    }
    // Probed for the media pool, the photos follow on to the ms: no gap.
    {
        stitch::ClipProbe probe;
        CHECK(stitch::ProbeClip(photos[2], probe, err) && probe.clip_path == photos[0] &&
              probe.parts.size() == 6);
        bool joined = true;
        for (size_t i = 1; i < probe.parts.size(); ++i)
            joined = joined && probe.parts[i].start_ms ==
                                   probe.parts[i - 1].start_ms + probe.parts[i - 1].duration_ms;
        CHECK(joined && probe.parts.back().start_ms + probe.parts.back().duration_ms == 200);
    }
    // Any photo of it names the first; from a later one, the series from there.
    CHECK(camera::ClipFileOf(photos[4], &err) == photos[0]);
    CHECK(camera::ClipFileOf(photos[0], &err) == photos[0]);
    const auto fromThird = camera::ReadClipMetadata(photos[3], &err);
    CHECK(fromThird && fromThird->photoCount == 4 && fromThird->parts[0].path == photos[3]);
    // The other series is its own; a single photo doesn't open, and says why.
    const auto other = camera::ReadClipMetadata(other2, &err);
    CHECK(other && other->photoCount == 1);
    CHECK(camera::ClipFileOf(other2, &err) == other1);
    CHECK(!camera::ReadClipMetadata(single, &err) &&
          err.find("single 360 photo") != std::string::npos);
    // The first photo gone: the series from the earliest left, which knows.
    std::filesystem::remove(photos[0]);
    const auto rest = camera::ReadClipMetadata(photos[1], &err);
    CHECK(rest && rest->photoCount == 5 && rest->missingFirst == name(3));
    CHECK(camera::ClipFileOf(photos[2], &err) == photos[1]);
}

// A camera without a row of its own (orbiscore::FindInsvModel's general
// one), in the X5's layout: its clips open, untested, with none of the X5's
// own corrections -- an Interval series without field 27 and a video.
void testUntestedModel(const std::filesystem::path &dir)
{
    std::printf("  an untested Insta360 model: general values, none of the X5's\n");
    const auto sub = dir / "untested";
    std::filesystem::create_directories(sub);
    const std::string serial = "IAXXX00000000", model = "Insta360 X9";
    const std::string first = (sub / "IMG_20261120_100000_00_001.insp").string();
    const std::string second = (sub / "IMG_20261120_100010_00_002.insp").string();
    const std::string identify = "./DCIM/Camera01/IMG_20261120_100000_00_001.insp";
    if (!writeX5Photo(first, 60, x5PhotoTrailer(serial, 10000000, 5, identify, 5, model, false))) {
        std::printf("  (no MJPEG encoder: skipped)\n");
        return;
    }
    CHECK(writeX5Photo(second, 90, x5PhotoTrailer(serial, 20000000, 5, identify, 5, model, false)));
    std::string err;
    const auto clip = camera::ReadClipMetadata(first, &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->untestedModel && clip->model == model && clip->photoCount == 2);
    // The strings as they stand (no exchanged radial models), fx in half
    // the calibration's frame: no field 27, and no focal reference known.
    CHECK(clip->calibrated && clip->lenses[0].calibration.focalRefW == 5376 &&
          std::abs(clip->lenses[0].calibration.fx - 4294.03) < 1e-6 &&
          std::abs(clip->lenses[1].calibration.fx - 4277.66) < 1e-6);
    CHECK(clip->lensCorrection == orbiscore::SeamCorrection{});
    // No guard table in the file, none taken from the X5: a bare lens.
    CHECK(!clip->bareLens && !clip->premiumGuard && !clip->standardGuard);
    // Not levelled: the photos' gravity axes aren't known.
    CHECK(!clip->hasMotion && !camera::ReadClipImu(first));
    CHECK(std::abs(clip->timelapseIntervalSec - 10.0) < 1e-9);
    {
        camera::MediaInfo info;
        CHECK(camera::ProbeMediaInfo(first, info, err) && info.untestedModel &&
              info.cameraModel == model);
    }

    // A video, untested too.
    const std::string video = (sub / "VID_20261120_100100_00_003.insv").string();
    CHECK(writeX5Part(video, 10, 50));
    appendTo(video, x5PartTrailer(serial, 1000000, 0, "", 1000000, 1400000, 0.1, 0.0, 0.0, model));
    const auto v = camera::ReadClipMetadata(video, &err);
    // The model is what's untested, not the mode: one notice, by the model.
    CHECK(v && v->untestedModel && v->mayContinueIn.empty());
    {
        stitch::ClipProbe probe;
        CHECK(stitch::ProbeClip(video, probe, err) && probe.untested_model == model &&
              probe.untested_mode.empty());
    }
    std::filesystem::remove_all(sub);
}

// A recording the X5 split into `_019` (2 s) and `_020` (1.2 s), as the
// camera writes them: the same date and time in the names, the next
// counter, field 26 naming the first file, field 24 on one clock (part 2's
// first frame 2 s + 3 ms of drift after part 1's), the IMU overlapping a
// second at the join. Beside them a `_021` from another camera, which
// isn't part of it.
void testSplitRecording(const std::filesystem::path &dir)
{
    std::printf("  X5 split recording: one clip of two files, IMU and frames across the join\n");
    const auto sub = dir / "split";
    std::filesystem::create_directories(sub);
    const std::string p1 = (sub / "VID_20250927_144221_00_019.insv").string();
    const std::string p2 = (sub / "VID_20250927_144221_00_020.insv").string();
    const std::string other = (sub / "VID_20250927_144221_00_021.insv").string();
    const std::string identify = "/DCIM/Camera01/VID_20250927_144221_00_019.insv";
    constexpr uint64_t kFirst1 = 10000000, kFirst2 = kFirst1 + 2003000;
    CHECK(writeX5Part(p1, 50, 20));
    appendTo(p1, x5PartTrailer("IAHEA2500000001", kFirst1, 0, identify, kFirst1 - 500000,
                               kFirst1 + 2500000, 0.1));
    CHECK(writeX5Part(p2, 30, 140));
    appendTo(p2, x5PartTrailer("IAHEA2500000001", kFirst2, 2, identify, kFirst2 - 1000000,
                               kFirst2 + 1500000, 0.2));
    CHECK(writeX5Part(other, 30, 140));
    appendTo(other, x5PartTrailer("IAHEA2599999999", kFirst2 + 1300000, 2, identify,
                                  kFirst2 + 300000, kFirst2 + 2800000, 0.3));
    // A proxy beside the second part only.
    const std::string lrv2 = (sub / "LRV_20250927_144221_01_020.lrv").string();
    CHECK(writeLens(lrv2, 32, 30));

    std::string err;
    const auto clip = camera::ReadClipMetadata(p1, &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    // The X5, measured, but filmed at a lens size none of its modes has:
    // untested in that mode, and the probe says so for the notice.
    CHECK(!clip->untestedModel && clip->captureMode.empty() &&
          clip->untestedMode == "64 px a lens");
    {
        stitch::ClipProbe probe;
        CHECK(stitch::ProbeClip(p1, probe, err) && probe.untested_model == "Insta360 X5" &&
              probe.untested_mode == "64 px a lens");
        camera::MediaInfo info;
        CHECK(camera::ProbeMediaInfo(p1, info, err) && !info.untestedModel &&
              info.untestedMode == "64 px a lens");
    }
    CHECK(clip->parts.size() == 2);
    if (clip->parts.size() != 2)
        return;
    CHECK(clip->parts[0].path == p1 && clip->parts[1].path == p2);
    CHECK(clip->parts[0].startUs == 0 && clip->parts[1].startUs == 2000000);
    CHECK(clip->parts[1].lenses.size() == 2 && clip->parts[1].lenses[1].path == p2 &&
          clip->parts[1].lenses[1].stream == 1);
    // The second part's proxy, lens 0 its right half; with none for the
    // first, the clip can't play from proxies.
    CHECK(clip->parts[0].proxyLenses.empty() && clip->proxySources().empty());
    CHECK(clip->parts[1].proxyLenses.size() == 2 && clip->parts[1].proxyLenses[0].path == lrv2 &&
          clip->parts[1].proxyLenses[0].rect.x == 0.5 &&
          clip->parts[1].proxyLenses[1].rect.x == 0.0);
    CHECK(clip->durationMs == 3200);
    // Where each part starts in the recording: a range handed over with a
    // later part or its proxy (--in / --out) counts from there.
    for (const auto &[file, startMs] : {std::pair{p1, int64_t(0)}, std::pair{p2, int64_t(2000)},
                                        std::pair{lrv2, int64_t(2000)}}) {
        stitch::ClipProbe probe;
        CHECK(stitch::ProbeClip(file, probe, err) && probe.clip_path == p1 &&
              probe.file_start_ms == startMs);
    }
    // Either part names the clip, and so does the later part's proxy (its
    // part's file, then the recording's first); the first part alone is
    // still a clip.
    CHECK(camera::ClipFileOf(p2) == p1);
    {
        std::string part;
        CHECK(camera::ClipFileOf(lrv2, &err, &part) == p1 && part == p2);
    }
    CHECK(camera::ClipFileOf(p1) == p1);
    CHECK(camera::ClipFileOf(other) == other);
    const auto second = camera::ReadClipMetadata(p2);
    CHECK(second && second->parts.size() == 1 && second->durationMs == 1200);

    // The IMU: part 1's samples up to part 2's first, then part 2's; each
    // part's frames by its own first frame (no exposure record here: each
    // part's line from its start to its end).
    const auto imu = camera::ReadClipImu(p1);
    CHECK(imu);
    if (imu) {
        // Part 2's samples start 1 s before its first frame, 1.003 s after
        // part 1's.
        CHECK(imu->samples.size() == 1503 + 2500);
        bool rising = true;
        for (size_t i = 1; i < imu->samples.size(); ++i)
            rising = rising && imu->samples[i].timestamp > imu->samples[i - 1].timestamp;
        CHECK(rising);
        CHECK(imu->samples[1502].gyro[0] == 0.1 && imu->samples[1503].gyro[0] == 0.2);
        CHECK(imu->frameTimes.size() == 4);
        if (imu->frameTimes.size() == 4) {
            // Track time counts from the earliest sample, 0.5 s before part
            // 1's first frame; the X5 model's capture lag is -0.5 ms.
            const double lag = -0.5e-3;
            CHECK(std::fabs(imu->frameTimes[0].videoSec) < 1e-9 &&
                  std::fabs(imu->frameTimes[0].trackSec - (0.5 + lag)) < 1e-9);
            CHECK(std::fabs(imu->frameTimes[2].videoSec - 2.0) < 1e-9 &&
                  std::fabs(imu->frameTimes[2].trackSec - (2.503 + lag)) < 1e-9);
            CHECK(std::fabs(imu->frameTimes[3].videoSec - 3.2) < 1e-9 &&
                  std::fabs(imu->frameTimes[3].trackSec - (3.703 + lag)) < 1e-9);
        }
    }

    // The frames: read on through the join, and seeked to either side.
    orbiscore::FisheyeDemux demux;
    CHECK(demux.open(clip->partSources(), err));
    CHECK(demux.lens(0).durationMs == 3200);
    orbiscore::Image a, b;
    orbiscore::FramePts pts;
    int frames = 0;
    int64_t last = -1;
    bool ordered = true;
    int greyAtJoin = -1;
    while (demux.readNextPair(a, b, &pts, err)) {
        ordered = ordered && pts.ms > last;
        last = pts.ms;
        if (frames == 50)
            greyAtJoin = a.rgb[(32 * a.w + 32) * 3];
        ++frames;
    }
    CHECK(err.empty());
    CHECK(frames == 80 && ordered && last == 3160);
    // The test video's limited-range grey as the decode's RGB.
    const auto rgb = [](int luma) { return int(std::lround((luma - 16) * 255.0 / 219.0)); };
    CHECK(std::abs(greyAtJoin - rgb(140)) <= 3); // part 2's first frame
    const auto greyAt = [&](int64_t ms, int64_t &gotMs) {
        if (!demux.seekTo(ms, err) || !demux.readNextPair(a, b, &pts, err))
            return -1;
        gotMs = pts.ms;
        return int(a.rgb[(32 * a.w + 32) * 3]);
    };
    int64_t got = 0;
    CHECK(std::abs(greyAt(2000, got) - rgb(140)) <= 3 && got == 2000);
    CHECK(std::abs(greyAt(1960, got) - rgb(20 + 2 * 49)) <= 3 && got == 1960);
    CHECK(std::abs(greyAt(2440, got) - rgb(140 + 2 * 11)) <= 3 && got == 2440);
    CHECK(std::abs(greyAt(400, got) - rgb(20 + 2 * 10)) <= 3 && got == 400);
    // Keyframes on both sides of the join: part 2 starts with one.
    int64_t before = 0, after = 0;
    demux.keyframesAroundMs(1990, before, after);
    CHECK(before >= 0 && before < 2000 && after == 2000);
    demux.keyframesAroundMs(2000, before, after);
    CHECK(before == 2000);
}

// Parts that aren't here. A recording in three files whose middle one is
// gone: the third goes where the camera's clock puts it, leaving a gap. The
// third alone: the clip starts there, and says which file the recording
// starts in. A last part as long as the camera writes a file: it says
// which file the recording may go on in.
void testMissingParts(const std::filesystem::path &dir)
{
    std::printf("  X5 split recording with parts missing: a gap, the first, maybe a next\n");
    const auto sub = dir / "gap";
    std::filesystem::create_directories(sub);
    const std::string p1 = (sub / "VID_20250927_144221_00_019.insv").string();
    const std::string p3 = (sub / "VID_20250927_144221_00_021.insv").string();
    const std::string identify = "/DCIM/Camera01/VID_20250927_144221_00_019.insv";
    // Part 1 2 s, the missing part 2 1.2 s, each with 3 ms of drift.
    constexpr uint64_t kFirst1 = 10000000, kFirst3 = kFirst1 + 3206000;
    CHECK(writeX5Part(p1, 50, 20));
    appendTo(p1, x5PartTrailer("IAHEA2500000001", kFirst1, 0, identify, kFirst1 - 500000,
                               kFirst1 + 2500000, 0.1));
    CHECK(writeX5Part(p3, 25, 140));
    appendTo(p3, x5PartTrailer("IAHEA2500000001", kFirst3, 4, identify, kFirst3 - 1000000,
                               kFirst3 + 1500000, 0.3));

    const auto clip = camera::ReadClipMetadata(p1);
    CHECK(clip && clip->parts.size() == 2);
    if (clip && clip->parts.size() == 2) {
        CHECK(clip->parts[1].path == p3 && clip->parts[1].startUs == 3200000);
        CHECK(clip->durationMs == 4200 && clip->missingFirst.empty() &&
              clip->mayContinueIn.empty());
        // The frames jump over the gap.
        orbiscore::FisheyeDemux demux;
        std::string err;
        CHECK(demux.open(clip->partSources(), err));
        orbiscore::Image a, b;
        orbiscore::FramePts pts;
        int frames = 0;
        int64_t afterJoin = -1;
        while (demux.readNextPair(a, b, &pts, err))
            if (++frames == 51)
                afterJoin = pts.ms;
        CHECK(frames == 75 && afterJoin == 3200);
        // So do the IMU's frame times: part 3's by its own first frame.
        const auto imu = camera::ReadClipImu(p1);
        CHECK(imu && imu->frameTimes.size() == 4);
        if (imu && imu->frameTimes.size() == 4)
            CHECK(std::fabs(imu->frameTimes[2].videoSec - 3.2) < 1e-9 &&
                  std::fabs(imu->frameTimes[2].trackSec - imu->frameTimes[0].trackSec - 3.206) <
                      1e-9);
    }
    CHECK(camera::ClipFileOf(p3) == p1);

    // Without the first file, the last one is a clip of its own, from its start.
    std::filesystem::remove(p1);
    const auto alone = camera::ReadClipMetadata(p3);
    CHECK(alone && alone->parts.size() == 1 && alone->durationMs == 1000 &&
          alone->missingFirst == "VID_20250927_144221_00_019.insv");
    CHECK(camera::ClipFileOf(p3) == p3);

    // A file as long as the X5 writes (29 min 59 s; 1 fps keeps it small)
    // may go on in the next counter's.
    const std::string full = (sub / "VID_20250927_150000_00_099.insv").string();
    CHECK(writeX5Part(full, 1800, 20, 1));
    appendTo(full, x5PartTrailer("IAHEA2500000001", kFirst1, 0,
                                 "/DCIM/Camera01/VID_20250927_150000_00_099.insv", kFirst1,
                                 kFirst1 + 1000, 0.1));
    const auto longOne = camera::ReadClipMetadata(full);
    CHECK(longOne && longOne->mayContinueIn == "VID_20250927_150000_00_100.insv");
}

// A split recording beside the copies Insta360 software re-wrote after a
// trim (`-trim`; §1, record 128): each copy keeps field 24 and 26 of the
// file it was made from. `_019-trim` is `_019` from 1.2 s on (0.8 s long),
// `_020-trim` is `_020` cut 0.2 s short. The originals take each other,
// the copies each other, placed by where their video starts; a copy alone
// names the copy it starts in.
void testTrimmedCopies(const std::filesystem::path &dir)
{
    std::printf("  X5 split recording and its -trim copies in one folder\n");
    const auto sub = dir / "trim";
    std::filesystem::create_directories(sub);
    const auto at = [&](const char *name) { return (sub / name).string(); };
    const std::string p1 = at("VID_20250927_144221_00_019.insv");
    const std::string p2 = at("VID_20250927_144221_00_020.insv");
    const std::string t1 = at("VID_20250927_144221_00_019-trim.insv");
    const std::string t2 = at("VID_20250927_144221_00_020-trim.insv");
    const std::string identify = "/DCIM/Camera01/VID_20250927_144221_00_019.insv";
    constexpr uint64_t kFirst1 = 10000000, kFirst2 = kFirst1 + 2003000;
    CHECK(writeX5Part(p1, 50, 20));
    appendTo(p1, x5PartTrailer("IAHEA2500000001", kFirst1, 0, identify, kFirst1 - 500000,
                               kFirst1 + 2500000, 0.1));
    CHECK(writeX5Part(p2, 30, 140));
    appendTo(p2, x5PartTrailer("IAHEA2500000001", kFirst2, 2, identify, kFirst2 - 1000000,
                               kFirst2 + 1500000, 0.2));
    CHECK(writeX5Part(t1, 20, 68));
    appendTo(t1, x5PartTrailer("IAHEA2500000001", kFirst1, 0, identify, kFirst1 - 500000,
                               kFirst1 + 2500000, 0.1, 1200.0));
    CHECK(writeX5Part(t2, 25, 140));
    appendTo(t2, x5PartTrailer("IAHEA2500000001", kFirst2, 2, identify, kFirst2 - 1000000,
                               kFirst2 + 1500000, 0.2));

    const auto original = camera::ReadClipMetadata(p1);
    CHECK(original && original->parts.size() == 2);
    if (original && original->parts.size() == 2)
        CHECK(original->parts[1].path == p2 && original->durationMs == 3200);
    // Without the time map's 1.2 s, `_020-trim` would start 1.2 s after
    // `_019-trim` ends: a gap.
    const auto copy = camera::ReadClipMetadata(t1);
    CHECK(copy && copy->parts.size() == 2);
    if (copy && copy->parts.size() == 2) {
        CHECK(copy->parts[1].path == t2 && copy->parts[1].startUs == 800000);
        CHECK(copy->durationMs == 1800 && copy->mayContinueIn.empty());
        // Part 2's first frame 0.803 s after part 1's on the camera's clock.
        const auto imu = camera::ReadClipImu(t1);
        CHECK(imu && imu->frameTimes.size() == 4);
        if (imu && imu->frameTimes.size() == 4)
            CHECK(std::fabs(imu->frameTimes[2].videoSec - 0.8) < 1e-9 &&
                  std::fabs(imu->frameTimes[2].trackSec - imu->frameTimes[0].trackSec - 0.803) <
                      1e-6);
    }
    CHECK(camera::ClipFileOf(p2) == p1);
    CHECK(camera::ClipFileOf(t2) == t1);
    // A plain trim: lined up right, nothing to warn about.
    const auto map = orbiscore::ReadInsvTimeMap(t1);
    CHECK(map && map->cuts == 1 && map->offsetSpreadMs == 0.0 && map->offsetMs == 1200.0 &&
          map->plainTrim());
    CHECK(!orbiscore::ReadInsvTimeMap(p1));
    CHECK(original && !original->unevenTimeMap && copy && !copy->unevenTimeMap);

    // A copy with 3 s cut out of its middle: one offset can't line it all
    // up, which the clip says.
    const std::string cuts = (dir / "VID_20250927_150000_00_030-trim.insv").string();
    CHECK(writeX5Part(cuts, 10, 20));
    appendTo(cuts, x5PartTrailer("IAHEA2500000001", kFirst1, 0,
                                 "/DCIM/Camera01/VID_20250927_150000_00_030.insv", kFirst1 - 500000,
                                 kFirst1 + 5000000, 0.1, 400.0, 3000.0));
    const auto cutMap = orbiscore::ReadInsvTimeMap(cuts);
    CHECK(cutMap && cutMap->cuts == 2 && cutMap->offsetSpreadMs == 3000.0 && !cutMap->plainTrim());
    const auto cutClip = camera::ReadClipMetadata(cuts);
    CHECK(cutClip && cutClip->unevenTimeMap);

    // A copy without its first copy: that's the one it names, not the
    // camera's file beside it.
    std::filesystem::remove(t1);
    const auto alone = camera::ReadClipMetadata(t2);
    CHECK(alone && alone->parts.size() == 1 &&
          alone->missingFirst == "VID_20250927_144221_00_019-trim.insv");
    CHECK(camera::ClipFileOf(t2) == t2);
}

// A sample clip put into a test folder under another name: a symlink, or
// where only administrators may make one (Windows) a hard link, which works
// only on the same drive. False when neither can be made: the caller skips
// what needs it -- the clips are too large to copy.
bool linkSample(const std::filesystem::path &target, const std::filesystem::path &link)
{
    std::error_code ec;
    std::filesystem::create_symlink(std::filesystem::absolute(target), link, ec);
    if (ec)
        std::filesystem::create_hard_link(target, link, ec);
    return !ec;
}

// The DJI reader on the Avata 360 sample clip (docs/formats/dji-360.md,
// *Modes and sample clips*), with its .LRF and .SRT beside it.
void testDjiAvata360(const std::filesystem::path &osv, const std::filesystem::path &dir)
{
    std::string err;
    const auto clip = camera::ReadClipMetadata(osv.string(), &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->maker == "DJI" && clip->model == "DJI Avata 360");
    CHECK(clip->firmware == "01.00.06.00" && !clip->serial.empty());
    CHECK(clip->calibrated && clip->lenses.size() == 2);
    CHECK(clip->lensWidth == 1920 && clip->lensHeight == 1920 && std::abs(clip->fps - 100) < 1e-6);
    CHECK(clip->captureMode == "4K" && !clip->untestedModel && clip->untestedMode.empty());
    // The cover picture isn't a lens; the master lens is the first track.
    CHECK(clip->lenses[0].source.stream == 0 && clip->lenses[1].source.stream == 1);
    for (const camera::Lens &l : clip->lenses) {
        CHECK(l.model == orbiscore::LensModel::ThetaPoly && l.k5 != 0.0);
        CHECK(l.calibration.w == 7680 && l.calibration.focalRefW == 3840);
        CHECK(l.calibration.p[0] != 0.0 && l.calibration.p[1] != 0.0);
    }
    // The master looks along the rig's axis, the slave the other way.
    CHECK(clip->lenses[0].pose.mount[8] > 0.999 && clip->lenses[1].pose.mount[8] < -0.999);
    // The body behind the drone in both lenses' pictures, up at the top
    // (image angle 270 deg), and nowhere near the bottom.
    for (const camera::Lens &l : clip->lenses) {
        CHECK(l.mask.clearDeg.size() == 180);
        constexpr double deg = std::numbers::pi / 180.0;
        CHECK(l.mask.clearRadAt(270 * deg) < 95 * deg && l.mask.clearRadAt(90 * deg) > 1e6);
    }
    CHECK(clip->colorProfile == "D-Log M" && clip->logProfile == "D-Log M");
    CHECK(clip->recordedLocal == "2026-10-18T15:37:02");
    CHECK(std::filesystem::path(clip->proxyPath).extension() == ".LRF");
    // The proxy's lenses: the first lens track on the left, whichever lens
    // that is.
    CHECK(clip->parts.size() == 1 && clip->parts[0].proxyLenses.size() == 2);
    for (size_t i = 0; i < clip->parts[0].proxyLenses.size(); ++i) {
        const camera::LensSource &l = clip->parts[0].proxyLenses[i];
        CHECK(l.path == clip->proxyPath && l.stream == 0 &&
              l.rect.x == (clip->lenses[i].source.stream == 0 ? 0.0 : 0.5) && l.rect.w == 0.5);
    }
    // It starts with the clip.
    CHECK(clip->parts[0].proxyLeadUs == 0);
    // Media information knows it for a camera clip, though it isn't an .insv.
    camera::MediaInfo info;
    CHECK(camera::ProbeMediaInfo(osv.string(), info, err) && info.cameraClip &&
          info.proxyPath == clip->proxyPath);
    // The .SRT belongs to the clip, though nothing reads it.
    std::filesystem::path srt = osv;
    srt.replace_extension(".SRT");
    CHECK(clip->sideFiles == std::vector<std::string>{srt.string()});
    // The motion: the fused attitude alone, 4 kHz, every frame timed, the
    // readout from DJI's line time; level while the drone hovers at the start
    // (pitch -0.5, roll 1.9 deg by its own attitude).
    CHECK(clip->hasMotion && std::abs(clip->imuRateHz - 4000) < 20);
    CHECK(std::abs(clip->rollingShutterMs - 9.38) < 0.01);
    const auto imu = camera::ReadClipImu(osv.string());
    CHECK(imu && imu->samples.empty() && imu->axisMap == "y,x,-z" && imu->hasOffset);
    if (imu) {
        CHECK(imu->orientation.size() > 340000 && imu->frameTimes.size() == 8552);
        CHECK(std::abs(imu->readoutSec - 0.00938) < 1e-4);
        bool ordered = true;
        for (size_t i = 1; i < imu->orientation.size(); ++i)
            ordered = ordered && imu->orientation[i].timestamp > imu->orientation[i - 1].timestamp;
        CHECK(ordered);
        const double spanUs = static_cast<double>(imu->orientation.back().timestamp -
                                                  imu->orientation.front().timestamp);
        CHECK(std::abs(spanUs / static_cast<double>(imu->orientation.size() - 1) - 250.0) < 0.5);
        if (!imu->orientation.empty()) {
            const orbiscore::AxisMap am = orbiscore::ParseAxisMap(imu->axisMap);
            double up[3];
            am.apply(imu->orientation.front().up, up);
            CHECK(up[1] > std::cos(5.0 * std::numbers::pi / 180.0));
        }
        // Frame 0 sits half the readout after its stamp, on the track's clock.
        CHECK(std::abs(imu->offsetSec - imu->frameTimes.front().trackSec) < 1e-12);
        CHECK(imu->offsetSec > 0.0 && imu->offsetSec < 0.02);
    }
    CHECK(clip->gpsFixes > 500 && std::abs(clip->gpsRateHz - 10) < 1);

    const auto thumb = camera::ReadClipThumbnail(osv.string());
    CHECK(thumb && thumb->flat && thumb->width == 960 && thumb->height == 540);
    const camera::ClipTelemetry tele = camera::ReadClipTelemetry(osv.string());
    CHECK(tele.gps && tele.gps->fixes.size() == static_cast<size_t>(clip->gpsFixes));
    if (tele.gps && !tele.gps->fixes.empty())
        CHECK(tele.gps->fixes.front().timeMs >= 0 && tele.gps->fixes.front().timeMs < 200 &&
              tele.gps->fixes.back().timeMs > 80000);
    // Its motion and GPS come from one pass over the file
    // (DjiReader::readTelemetry): the same as each read on its own.
    {
        const auto gpsAlone = camera::DjiReader().readGps(*clip);
        CHECK(tele.imu && imu && tele.imu->orientation.size() == imu->orientation.size() &&
              tele.imu->frameTimes.size() == imu->frameTimes.size() &&
              tele.imu->offsetSec == imu->offsetSec && tele.imu->readoutSec == imu->readoutSec);
        if (tele.imu && imu && tele.imu->orientation.size() == imu->orientation.size()) {
            bool same = true;
            for (size_t i = 0; i < imu->orientation.size(); ++i)
                same = same &&
                       tele.imu->orientation[i].timestamp == imu->orientation[i].timestamp &&
                       std::equal(std::begin(tele.imu->orientation[i].up),
                                  std::end(tele.imu->orientation[i].up),
                                  std::begin(imu->orientation[i].up));
            CHECK(same);
        }
        CHECK(gpsAlone && tele.gps && gpsAlone->fixes.size() == tele.gps->fixes.size());
        if (gpsAlone && tele.gps && gpsAlone->fixes.size() == tele.gps->fixes.size()) {
            bool same = true;
            for (size_t i = 0; i < gpsAlone->fixes.size(); ++i) {
                const orbiscore::GpsFix &a = gpsAlone->fixes[i], &b = tele.gps->fixes[i];
                same = same && a.timeMs == b.timeMs && a.latitude == b.latitude &&
                       a.longitude == b.longitude && a.speedMps == b.speedMps &&
                       a.altitudeM == b.altitudeM;
            }
            CHECK(same);
        }
        // The read is followed through the file (by the samples' time), and
        // stopped part-way it ends with nothing -- not the part read.
        int calls = 0;
        double last = 0.0;
        bool rising = true;
        camera::ReadClipTelemetry(osv.string(), [&](double f) {
            ++calls;
            rising = rising && f >= last;
            last = f;
            return true;
        });
        CHECK(calls > 1000 && rising && last == 1.0);
        bool handedOver = false;
        double stoppedAt = 0.0;
        const camera::ClipTelemetry stopped = camera::ReadClipTelemetry(
            osv.string(),
            [&](double f) {
                stoppedAt = f;
                return f < 0.3;
            },
            [&](const std::shared_ptr<const orbiscore::ImuTrack> &t) {
                handedOver = t != nullptr;
            });
        CHECK(!stopped.imu && !stopped.gps && stopped.motion.empty() && !handedOver);
        CHECK(stoppedAt >= 0.3 && stoppedAt < 0.35);
    }

    // The proxy names the clip.
    std::filesystem::path lrf = osv;
    CHECK(camera::ClipFileOf(lrf.replace_extension(".LRF").string()) == osv.string());

    // The clip on its own reads the same: its metadata comes from the clip,
    // never the proxy.
    const std::filesystem::path aloneDir = dir / "dji_alone";
    std::filesystem::create_directories(aloneDir);
    const std::filesystem::path alone = aloneDir / osv.filename();
    if (!linkSample(osv, alone)) {
        std::printf("  (can't link the sample clip into the test folder here: the rest "
                    "skipped)\n");
        return;
    }
    const auto clipAlone = camera::ReadClipMetadata(alone.string(), &err);
    CHECK(clipAlone && clipAlone->proxyPath.empty() && clipAlone->gpsFixes == clip->gpsFixes);
    CHECK(clipAlone && clipAlone->sideFiles.empty());
    // Renamed, it still finds its .SRT by the name the file holds.
    const std::filesystem::path renamedDir = dir / "dji_renamed";
    std::filesystem::create_directories(renamedDir);
    const std::filesystem::path renamed = renamedDir / "flight.OSV";
    CHECK(linkSample(osv, renamed));
    CHECK(linkSample(srt, renamedDir / srt.filename()));
    const auto clipRenamed = camera::ReadClipMetadata(renamed.string(), &err);
    CHECK(clipRenamed && clipRenamed->sideFiles ==
                             std::vector<std::string>{(renamedDir / srt.filename()).string()});
    const auto imuAlone = camera::ReadClipImu(alone.string());
    CHECK(imu && imuAlone && imuAlone->orientation.size() == imu->orientation.size() &&
          imuAlone->offsetSec == imu->offsetSec);
    const camera::ClipTelemetry teleAlone = camera::ReadClipTelemetry(alone.string());
    CHECK(teleAlone.gps && tele.gps && teleAlone.gps->fixes.size() == tele.gps->fixes.size());
    if (teleAlone.gps && tele.gps && teleAlone.gps->fixes.size() == tele.gps->fixes.size()) {
        bool same = true;
        for (size_t i = 0; i < tele.gps->fixes.size(); ++i)
            same = same && teleAlone.gps->fixes[i].timeMs == tele.gps->fixes[i].timeMs &&
                   teleAlone.gps->fixes[i].latitude == tele.gps->fixes[i].latitude;
        CHECK(same);
    }

    // A metadata track that can't be read to its end fails the clip and its
    // motion, rather than opening it as if it had less of both. Each under a
    // name of its own: a clip read is kept by its path.
    using ffmpegfaults::Call;
    const auto fresh = [&](const char *sub) {
        const std::filesystem::path d = dir / sub;
        std::filesystem::create_directories(d);
        CHECK(linkSample(osv, d / osv.filename()));
        return (d / osv.filename()).string();
    };
    // The stream probe before the camera's reader allocates packets of its
    // own: the first allocation that fails past those is the reader's.
    bool noMemory = false;
    for (int after = 0; after < 20 && !noMemory; ++after) {
        const std::string path = fresh(("dji_no_memory_" + std::to_string(after)).c_str());
        ffmpegfaults::reset();
        ffmpegfaults::arm(Call::PacketAlloc, after, 0, -1);
        err.clear();
        const bool read = camera::ReadClipMetadata(path, &err) != nullptr;
        noMemory = !read && err.find("out of memory reading the DJI metadata") != std::string::npos;
        if (read || err.find("demux open failed") == std::string::npos)
            break;
    }
    CHECK(noMemory);
    ffmpegfaults::reset();
    ffmpegfaults::arm(Call::PacketAlloc, 0, 0, -1);
    CHECK(!camera::ReadClipImu(osv.string()));
    const std::string readError = fresh("dji_read_error");
    ffmpegfaults::reset();
    ffmpegfaults::arm(Call::ReadFrame, 1000, AVERROR(EIO), -1);
    err.clear();
    CHECK(!camera::ReadClipMetadata(readError, &err) &&
          err.find("the DJI metadata can't be read") != std::string::npos);
    ffmpegfaults::reset();
    ffmpegfaults::arm(Call::ReadFrame, 1000, AVERROR(EIO), -1);
    CHECK(!camera::ReadClipImu(osv.string()));
    ffmpegfaults::reset();
    CHECK(camera::ReadClipImu(osv.string()));
}

// The DJI reader on the Osmo 360 II sample clip whose recording drops four
// frames in its first ten (docs/formats/dji-360.md, *Modes and sample
// clips*), with its .LRF beside it. What the two products share is
// testDjiAvata360's.
void testDjiOsmo360II(const std::filesystem::path &osv, const std::filesystem::path &dir)
{
    std::string err;
    const auto clip = camera::ReadClipMetadata(osv.string(), &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->maker == "DJI" && clip->model == "DJI Osmo 360 II");
    CHECK(clip->calibrated && clip->lenses.size() == 2 && clip->lensWidth == 3840);
    CHECK(clip->captureMode == "8K" && !clip->untestedModel && clip->untestedMode.empty());
    CHECK(clip->lenses[0].source.stream == 0 && clip->lenses[1].source.stream == 1);
    CHECK(clip->lenses[0].pose.mount[8] > 0.999 && clip->lenses[1].pose.mount[8] < -0.999);
    CHECK(clip->mountYawDeg == 180 && clip->mountPitchDeg == 0 && clip->mountRollDeg == 0);
    CHECK(clip->colorProfile == "Normal" && clip->logProfile.empty() && clip->gpsFixes == 0);
    CHECK(clip->recordedLocal == "2026-12-25T17:11:34");
    // The rate of the frames that are there, not the average over the holes.
    CHECK(std::abs(clip->fps - 60000.0 / 1001.0) < 1e-6);
    // The proxy, and the clip found from it. It starts a frame before the
    // clip, by both files' stamps.
    std::filesystem::path lrf = osv;
    lrf.replace_extension(".LRF");
    CHECK(clip->proxyPath == lrf.string() && camera::ClipFileOf(lrf.string()) == osv.string());
    CHECK(clip->parts.size() == 1 && std::abs(clip->parts[0].proxyLeadUs - 16683) < 200);
    const auto proxies = clip->proxySources();
    CHECK(proxies.size() == 1 && proxies[0].startUs == -clip->parts[0].proxyLeadUs);

    // The motion: 1 kHz, each frame at its own video time (the third is at
    // 50 ms, two frames on from the second), and in step with its attitude
    // across the holes -- the camera upright.
    CHECK(clip->hasMotion && std::abs(clip->imuRateHz - 1000) < 10);
    CHECK(std::abs(clip->rollingShutterMs - 16.06) < 0.01);
    const auto imu = camera::ReadClipImu(osv.string());
    CHECK(imu && imu->axisMap == "y,-z,-x" && imu->frameTimes.size() == 621);
    if (imu && imu->frameTimes.size() == 621 && !imu->orientation.empty()) {
        CHECK(std::abs(imu->frameTimes[2].videoSec - 0.05005) < 1e-9);
        double worst = 0;
        for (const orbiscore::FrameTime &f : imu->frameTimes)
            worst = std::max(worst, std::abs(f.trackSec - f.videoSec - imu->offsetSec));
        CHECK(worst < 0.001 && imu->offsetSec > 0.0 && imu->offsetSec < 0.02);
        const orbiscore::AxisMap am = orbiscore::ParseAxisMap(imu->axisMap);
        double up[3];
        am.apply(imu->orientation.front().up, up);
        CHECK(up[1] > std::cos(15.0 * std::numbers::pi / 180.0));
    }

    // The cover: the sphere, stitched in the camera.
    const auto thumb = camera::ReadClipThumbnail(osv.string());
    CHECK(thumb && !thumb->flat && thumb->width == 2 * thumb->height);

    // Renamed, it keeps its recording time by the name the file holds.
    const std::filesystem::path renamedDir = dir / "osmo_renamed";
    std::filesystem::create_directories(renamedDir);
    if (linkSample(osv, renamedDir / "room.OSV")) {
        const auto renamed = camera::ReadClipMetadata((renamedDir / "room.OSV").string(), &err);
        CHECK(renamed && renamed->recordedLocal == clip->recordedLocal);
    }
}

// A GoPro strip size no row of the table has names the untested mode
// (orbis-core's tests cover the table itself).
void testGoproStripSizeMode() { CHECK(camera::StripSizeMode(2944, 960) == "2944×960 px a strip"); }

// The GoPro MAX clip, where the sample folder has it: the camera's identity
// and streams (docs/formats/gopro-max.md), the IMU lined up with the video
// to the residuals that document measured, the .THM preview, and the .LRV
// and .THM naming the clip.
// The picture: the stitch source opens the camera's cubemap through the
// same NativeStitchSource as every clip, and serves equirect frames at the
// asked-for size and time, forward and after seeks, with the faces joining
// up -- on the GPU where there is one, else on the CPU, the two agreeing.
void testGoproMaxSource(const std::filesystem::path &clip360)
{
    const std::string path = clip360.string();
    auto made = stitch::MakeStitchSource();
    auto *cube = dynamic_cast<stitch::NativeStitchSource *>(made.get());
    CHECK(cube);
    if (!cube)
        return;

    stitch::PreviewStitchConfig cfg;
    cfg.width = 1024;
    cfg.height = 512;
    CHECK(cube->Open(path, cfg));
    if (!cube->GetLastError().empty())
        std::printf("  %s\n", cube->GetLastError().c_str());
    CHECK(cube->GetInfo().width == 4096 && cube->GetInfo().height == 1344);
    std::printf("  GoPro MAX source: %s\n", cube->AllGpu()
                                                ? "GPU decode + GPU stitch"
                                                : (cube->DecodesOnCpu() ? "CPU decode" : "?"));

    // Opened at the start, as every source is.
    stitch::Frame f0 = cube->ReadFrame();
    CHECK(f0.width == 1024 && f0.height == 512 && f0.rgba.size() == 1024u * 512u * 4u);
    CHECK(f0.timestamp_ms == 0);

    // A seek lands on the first frame at or after the target (25 fps: 40 ms),
    // and reading on goes forward one frame.
    stitch::Frame f = cube->GetFrame(5000);
    CHECK(f.timestamp_ms == 5000 && f.width == 1024);
    stitch::Frame next = cube->ReadFrame();
    CHECK(next.timestamp_ms == 5040);
    // A real picture, not a blank: the frame's luma spread is the scene's.
    double sum = 0, sq = 0;
    const size_t n = f.rgba.size() / 4;
    for (size_t i = 0; i < n; ++i) {
        const double v = f.rgba[i * 4 + 1];
        sum += v;
        sq += v * v;
    }
    const double mean = sum / double(n), sd = std::sqrt(sq / double(n) - mean * mean);
    std::printf("  GoPro MAX equirect @5000 ms: mean %.1f, sd %.1f\n", mean, sd);
    CHECK(sd > 10.0);
    // The same frame twice is the same picture.
    stitch::Frame again = cube->GetFrame(5000);
    CHECK(again.rgba == f.rgba);
    // The CPU stitch (no GPU stitch at all) draws the same picture: one
    // map, two implementations (EacCubeStitcher, the shader's cubeSample).
    {
        // Decoded on the CPU too: without the GPU stitch the source takes
        // VA-API where there is one, and this compares the stitches.
        orbiscore::env::set("ORBIS_NO_GPU_STITCH", "1");
        orbiscore::env::set("ORBIS_DECODER", "cpu");
        stitch::NativeStitchSource cpu;
        const bool opened = cpu.Open(path, cfg);
        orbiscore::env::unset("ORBIS_NO_GPU_STITCH");
        orbiscore::env::unset("ORBIS_DECODER");
        CHECK(opened && !cpu.AllGpu());
        stitch::Frame c = cpu.GetFrame(5000);
        CHECK(c.timestamp_ms == f.timestamp_ms && c.rgba.size() == f.rgba.size());
        if (c.rgba.size() == f.rgba.size() && !f.rgba.empty()) {
            double se = 0;
            for (size_t i = 0; i < f.rgba.size(); i += 4)
                for (int k = 0; k < 3; ++k) {
                    const double d = double(f.rgba[i + k]) - double(c.rgba[i + k]);
                    se += d * d;
                }
            const double mse = se / double(f.rgba.size() / 4 * 3);
            const double psnr = mse > 0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
            std::printf("  GoPro MAX GPU vs CPU stitch @5000 ms: PSNR %.2f dB\n", psnr);
            CHECK(psnr > 35.0);
        }
    }
    // The faces join up on the real picture: the jump across every face
    // boundary of the hard cut is the size of the image's own gradients
    // (1.0 would be no seam at all; the layout this replaced measured 12-14).
    {
        orbiscore::FisheyeDemux demux;
        std::string derr;
        const auto meta = camera::ReadClipMetadata(path, &derr);
        orbiscore::Image s0, s1;
        orbiscore::FramePts pts;
        CHECK(meta && demux.open(meta->partSources(), derr) && demux.seekTo(5000, derr) &&
              demux.readNextPair(s0, s1, &pts, derr));
        const double ratio =
            meta ? orbiscore::EacCubeStitcher::SeamRatio(s0, s1, meta->cubeLayout) : std::nan("");
        std::printf("  GoPro MAX face seams @%lld ms: ratio %.2f\n", (long long)pts.ms, ratio);
        CHECK(std::isfinite(ratio) && ratio < 2.0);
    }
    // Past the end: no frame, no error.
    CHECK(cube->SeekTo(cube->GetInfo().duration_ms + 1000) || !cube->GetLastError().empty());
    stitch::Frame end = cube->ReadFrame();
    CHECK(end.rgba.empty());
}

// A take the camera split into three chapters (GS012266, GS022266,
// GS032266): one clip of three parts, each placed by the camera's clock, the
// later chapters naming the first, one motion track across them, and the
// picture read on across a chapter's end.
void testGoproChapters(const std::filesystem::path &first)
{
    std::string err;
    const auto clip = camera::ReadClipMetadata(first.string(), &err);
    CHECK(clip);
    if (!clip)
        return;
    CHECK(clip->parts.size() == 3);
    if (clip->parts.size() != 3)
        return;
    // 12064 frames at 25 fps a chapter, then the last 8815: each starts
    // where the one before ends.
    CHECK(clip->parts[0].startUs == 0);
    CHECK(clip->parts[1].startUs == clip->parts[0].durationUs);
    CHECK(clip->parts[2].startUs == clip->parts[1].startUs + clip->parts[1].durationUs);
    CHECK(std::llabs(clip->parts[1].startUs - 482560000) < 1000);
    CHECK(std::llabs(clip->durationMs - 1317720) <= 1);
    CHECK(clip->parts[2].lenses.size() == 2 && clip->parts[2].lenses[1].stream == 1);
    // The whole take is here, and its last chapter is short: nothing before
    // it, nothing after.
    CHECK(clip->missingFirst.empty() && clip->mayContinueIn.empty());

    // Any chapter, and any chapter's proxy, names the take's first file: the
    // same moment opens as the same recording from either file.
    const auto at = [&](const char *name) { return (first.parent_path() / name).string(); };
    CHECK(camera::ClipFileOf(at("GS022266.360")) == first.string());
    CHECK(camera::ClipFileOf(at("GS032266.360")) == first.string());
    CHECK(camera::ClipFileOf(at("GS022266.LRV")) == first.string());
    CHECK(camera::ClipFileOf(at("GS032266.LRV")) == first.string());
    // Where each chapter starts in the take: a range handed over with a
    // later chapter or its proxy (--in / --out) counts from there. The
    // first chapter's proxy is the take's, from its start.
    for (const auto &[name, part] : {std::pair{"GS012266.360", 0}, std::pair{"GS022266.360", 1},
                                     std::pair{"GS032266.360", 2}, std::pair{"GS012266.LRV", 0},
                                     std::pair{"GS022266.LRV", 1}, std::pair{"GS032266.LRV", 2}}) {
        stitch::ClipProbe probe;
        CHECK(stitch::ProbeClip(at(name), probe, err) && probe.clip_path == first.string() &&
              probe.file_start_ms == clip->parts[part].startUs / 1000);
    }
    // Every chapter's .THM and the later chapters' .LRV belong to the clip
    // (the first chapter's .LRV is its proxy).
    CHECK(clip->proxyPath == at("GS012266.LRV"));
    CHECK(clip->sideFiles ==
          (std::vector<std::string>{at("GS012266.THM"), at("GS022266.THM"), at("GS022266.LRV"),
                                    at("GS032266.THM"), at("GS032266.LRV")}));

    // One motion track over the whole take, strictly in order, its frames
    // at their clip time through every chapter.
    const auto imu = camera::ReadClipImu(first.string());
    CHECK(imu && imu->samples.size() > 1000000);
    if (imu && !imu->samples.empty()) {
        bool ordered = true;
        for (size_t i = 1; i < imu->samples.size(); ++i)
            ordered = ordered && imu->samples[i].timestamp > imu->samples[i - 1].timestamp;
        CHECK(ordered);
        const double spanSec =
            (imu->samples.back().timestamp - imu->samples.front().timestamp) * 1e-6;
        std::printf("  GoPro MAX take in 3 chapters: %.3f s, IMU over %.3f s\n",
                    clip->durationMs / 1000.0, spanSec);
        CHECK(std::abs(spanSec - clip->durationMs / 1000.0) < 2.0);
    }

    // The picture across the first chapter's end: the frames either side,
    // one frame apart, from the two files.
    stitch::NativeStitchSource src;
    stitch::PreviewStitchConfig cfg;
    cfg.width = 512;
    cfg.height = 256;
    CHECK(src.Open(first.string(), cfg));
    CHECK(src.GetInfo().duration_ms == clip->durationMs);
    CHECK(src.SeekTo(482520));
    const stitch::Frame a = src.ReadFrame();
    const stitch::Frame b = src.ReadFrame();
    CHECK(a.timestamp_ms == 482520 && b.timestamp_ms == 482560);
    CHECK(!a.rgba.empty() && !b.rgba.empty());
}

// The three-chapter take with one chapter missing, each case in a folder
// of its own holding the other two (linked). A missing chapter between
// two leaves a gap where the camera's clock puts the next; without the
// first, the take starts at the earliest that's there and names the first;
// a last chapter as long as the camera writes one names the next.
void testGoproMissingChapters(const std::filesystem::path &first,
                              const std::filesystem::path &other, const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const auto chapter = [&](int c) {
        return fs::absolute(first.parent_path() / ("GS0" + std::to_string(c) + "2266.360"));
    };
    {
        const fs::path probe = dir / "gopro_link_probe";
        fs::create_directories(probe);
        if (!linkSample(chapter(1), probe / chapter(1).filename())) {
            std::printf("  (can't link the sample chapters into the test folder here: "
                        "skipped)\n");
            return;
        }
    }
    const auto without = [&](int missing) {
        const fs::path sub = dir / ("gopro_without_" + std::to_string(missing));
        fs::create_directories(sub);
        for (int c = 1; c <= 3; ++c)
            if (c != missing)
                CHECK(linkSample(chapter(c), sub / chapter(c).filename()));
        return sub;
    };
    constexpr int64_t kChapterUs = 482560000; // 12064 frames at 25 fps

    // Chapter 2 missing: chapter 3 placed two chapters on, a gap between.
    {
        const fs::path sub = without(2);
        const std::string gs01 = (sub / "GS012266.360").string();
        const std::string gs03 = (sub / "GS032266.360").string();
        const auto clip = camera::ReadClipMetadata(gs01);
        CHECK(clip && clip->parts.size() == 2);
        CHECK(clip && clip->sideFiles.empty()); // only the .360 files are here
        if (clip && clip->parts.size() == 2) {
            CHECK(clip->parts[1].path == gs03);
            CHECK(std::llabs(clip->parts[1].startUs - 2 * kChapterUs) < 1000);
            CHECK(std::llabs(clip->durationMs - 1317720) <= 1);
            CHECK(clip->missingFirst.empty() && clip->mayContinueIn.empty());
            std::printf("  GoPro MAX take without chapter 2: chapter 3 at %.3f s, %.3f s in all\n",
                        clip->parts[1].startUs * 1e-6, clip->durationMs / 1000.0);
        }
        CHECK(camera::ClipFileOf(gs03) == gs01);
        // The motion leaves the gap empty, in order.
        const auto imu = camera::ReadClipImu(gs01);
        CHECK(imu && !imu->samples.empty());
        if (imu && !imu->samples.empty()) {
            bool ordered = true, gapEmpty = true;
            for (size_t i = 1; i < imu->samples.size(); ++i)
                ordered = ordered && imu->samples[i].timestamp > imu->samples[i - 1].timestamp;
            const double t0 = imu->samples.front().timestamp * 1e-6;
            for (const auto &smp : imu->samples) {
                const double t = smp.timestamp * 1e-6 - t0;
                gapEmpty =
                    gapEmpty && !(t > kChapterUs * 1e-6 + 1.0 && t < 2 * kChapterUs * 1e-6 - 1.0);
            }
            CHECK(ordered && gapEmpty);
        }
    }

    // Chapter 1 missing: the take starts at chapter 2, which names chapter
    // 1; chapter 3 belongs to chapter 2's clip, not a clip of its own.
    {
        const fs::path sub = without(1);
        const std::string gs02 = (sub / "GS022266.360").string();
        const std::string gs03 = (sub / "GS032266.360").string();
        const auto clip = camera::ReadClipMetadata(gs02);
        CHECK(clip && clip->parts.size() == 2 && clip->missingFirst == "GS012266.360" &&
              clip->mayContinueIn.empty());
        if (clip && clip->parts.size() == 2) {
            CHECK(clip->parts[0].startUs == 0);
            CHECK(std::llabs(clip->parts[1].startUs - kChapterUs) < 1000);
            CHECK(std::llabs(clip->durationMs - (1317720 - 482560)) <= 1);
        }
        CHECK(camera::ClipFileOf(gs02) == gs02);
        CHECK(camera::ClipFileOf(gs03) == gs02);
    }

    // Chapter 3 missing: two full chapters, and the take may go on in the
    // third.
    {
        const fs::path sub = without(3);
        const std::string gs01 = (sub / "GS012266.360").string();
        const auto clip = camera::ReadClipMetadata(gs01);
        CHECK(clip && clip->parts.size() == 2 && std::llabs(clip->durationMs - 965120) <= 1);
        CHECK(clip && clip->missingFirst.empty() && clip->mayContinueIn == "GS032266.360");
        CHECK(camera::ClipFileOf((sub / "GS022266.360").string()) == gs01);
    }

    // The take broken after chapter 1 (in chapter 2's place a file that
    // starts before chapter 1 ends: another take's first, its clock at 0):
    // chapter 3 belongs to the chapter that takes it in, chapter 2, not to
    // the earliest chapter there, and isn't a clip of its own as well.
    if (!other.empty()) {
        const fs::path sub = dir / "gopro_broken_after_1";
        fs::create_directories(sub);
        CHECK(linkSample(chapter(1), sub / "GS012266.360"));
        CHECK(linkSample(other, sub / "GS022266.360"));
        CHECK(linkSample(chapter(3), sub / "GS032266.360"));
        const std::string gs01 = (sub / "GS012266.360").string();
        const std::string gs02 = (sub / "GS022266.360").string();
        const std::string gs03 = (sub / "GS032266.360").string();
        const auto clip1 = camera::ReadClipMetadata(gs01);
        const auto clip2 = camera::ReadClipMetadata(gs02);
        CHECK(clip1 && clip1->parts.size() == 1);
        CHECK(clip2 && clip2->parts.size() == 2 && clip2->parts[1].path == gs03);
        CHECK(camera::ClipFileOf(gs02) == gs02);
        CHECK(camera::ClipFileOf(gs03) == gs02);
    }
}

// A four-chapter take (GS012270-GS042270) whose second chapter the camera
// ended a telemetry packet early: 12038 frames, not 12064. The take still
// reads on through it; with only the first two chapters beside each other,
// the short second one still counts as full, so the clip may go on in the
// third.
void testGoproShortChapter(const std::filesystem::path &first, const std::filesystem::path &dir)
{
    namespace fs = std::filesystem;
    const auto clip = camera::ReadClipMetadata(first.string());
    CHECK(clip && clip->parts.size() == 4);
    if (clip && clip->parts.size() == 4) {
        CHECK(std::llabs(clip->parts[1].durationUs - 481520000) < 1000);
        CHECK(clip->parts[2].startUs == clip->parts[1].startUs + clip->parts[1].durationUs);
        CHECK(std::llabs(clip->durationMs - 1524440) <= 1);
        CHECK(clip->missingFirst.empty() && clip->mayContinueIn.empty());
    }

    const fs::path sub = dir / "gopro_short_chapter";
    fs::create_directories(sub);
    if (!linkSample(first, sub / "GS012270.360")) {
        std::printf("  (can't link the sample chapters into the test folder here: skipped)\n");
        return;
    }
    CHECK(linkSample(first.parent_path() / "GS022270.360", sub / "GS022270.360"));
    const auto two = camera::ReadClipMetadata((sub / "GS012270.360").string());
    CHECK(two && two->parts.size() == 2 && std::llabs(two->durationMs - 964080) <= 1);
    CHECK(two && two->mayContinueIn == "GS032270.360");
    std::printf("  GoPro MAX take with a short chapter: %.3f s in 4 chapters\n",
                clip ? clip->durationMs / 1000.0 : 0.0);
}

void testGoproMax(const std::filesystem::path &clip360, const std::filesystem::path &dir)
{
    std::string err;
    const auto clip = camera::ReadClipMetadata(clip360.string(), &err);
    CHECK(clip);
    if (!clip) {
        std::printf("  %s\n", err.c_str());
        return;
    }
    CHECK(clip->maker == "GoPro" && clip->model == "GoPro Max");
    CHECK(clip->firmware == "H19.03.02.02.00" && !clip->serial.empty());
    CHECK(clip->projection == camera::Projection::EquiAngularCube);
    CHECK(clip->lensWidth == 4096 && clip->lensHeight == 1344 && std::abs(clip->fps - 25) < 1e-6);
    CHECK(clip->captureMode == "5.6K" && !clip->untestedModel);
    // The cube layout as the file's PMOD states it, the table's 5.6K row.
    CHECK((clip->cubeLayout == orbiscore::EacLayout{1344, 1376, 64}));
    CHECK(clip->recordedLocal == "2025-04-14T15:46:51");
    // The two cube streams, in file order; no lens calibration (the EAC
    // path's geometry is fixed by the projection).
    CHECK(clip->lenses.size() == 2 && !clip->calibrated);
    CHECK(clip->lenses[0].source.stream == 0 && clip->lenses[1].source.stream == 1);
    CHECK(clip->parts.size() == 1 && clip->parts[0].lenses.size() == 2);
    CHECK(std::filesystem::path(clip->proxyPath).extension() == ".LRV");
    // The motion: the gyro at its measured rate (801.6 Hz over the whole
    // track, not the nominal 800).
    CHECK(clip->hasMotion && std::abs(clip->imuRateHz - 801.6) < 1.0);

    camera::MediaInfo info;
    CHECK(camera::ProbeMediaInfo(clip360.string(), info, err) && info.cameraClip &&
          info.proxyPath == clip->proxyPath);
    // Media information shows the cube strips, not two fisheyes.
    CHECK(info.captureMode == "5.6K" && info.cubeFace == 1344);
    // Stitched by the camera: the Stitching panel greys out for it.
    stitch::ClipProbe probe;
    CHECK(stitch::ProbeClip(clip360.string(), probe, err) && probe.camera_stitched &&
          probe.untested_model.empty());

    const auto imu = camera::ReadClipImu(clip360.string());
    CHECK(imu);
    if (imu) {
        // Body axes (MTRX applied), mapped to the stitch's world by the
        // table's 5.6K row (measured from the picture's own turn,
        // docs/formats/gopro-max.md *Gyro axes*).
        CHECK(imu->axisMap == "-y,x,z");
        CHECK(imu->hasOffset && imu->captureScale == 1.0);
        // ~800 Hz over 64.56 s of video.
        CHECK(imu->samples.size() > 50000 && imu->samples.size() < 53000);
        bool ordered = true;
        size_t badAt = 0;
        uint64_t badFrom = 0, badTo = 0;
        for (size_t i = 1; i < imu->samples.size(); ++i)
            if (imu->samples[i].timestamp <= imu->samples[i - 1].timestamp) {
                if (ordered) {
                    badAt = i;
                    badFrom = imu->samples[i - 1].timestamp;
                    badTo = imu->samples[i].timestamp;
                }
                ordered = false;
            }
        if (!ordered)
            std::printf("  out of order at sample %zu: %llu -> %llu\n", badAt,
                        (unsigned long long)badFrom, (unsigned long long)badTo);
        CHECK(ordered);
        // The gyro actually moves (a handheld clip) and the accelerometer
        // rides along at ~1 g (raw / SCAL). The clip is tossed about, so the
        // extremes are meaningless (measured 0.05-9.7 g: free fall and
        // impacts); the percentiles are the honest check.
        double gyroMax = 0.0;
        std::vector<double> accelMag;
        accelMag.reserve(imu->samples.size());
        for (const orbiscore::ImuSample &s : imu->samples) {
            gyroMax =
                std::max(gyroMax, std::abs(s.gyro[0]) + std::abs(s.gyro[1]) + std::abs(s.gyro[2]));
            accelMag.push_back(std::sqrt(s.accel[0] * s.accel[0] + s.accel[1] * s.accel[1] +
                                         s.accel[2] * s.accel[2]));
        }
        const size_t nAcc = accelMag.size();
        std::nth_element(accelMag.begin(), accelMag.begin() + nAcc / 10, accelMag.end());
        const double accelP10 = accelMag[nAcc / 10];
        std::nth_element(accelMag.begin(), accelMag.begin() + nAcc * 9 / 10, accelMag.end());
        const double accelP90 = accelMag[nAcc * 9 / 10];
        CHECK(gyroMax > 0.5);
        CHECK(accelP10 > 0.85 && accelP90 < 1.15);
        // The clock: one frameTimes pair per sensor sample (63 for this
        // clip), and the fit the format note measured -- slope within
        // 10 ppm of 1.0, residuals under 1 ms against the packet PTS.
        CHECK(imu->frameTimes.size() == 63);
        if (imu->frameTimes.size() >= 2) {
            const size_t n = imu->frameTimes.size();
            double mx = 0.0, my = 0.0;
            for (const orbiscore::FrameTime &f : imu->frameTimes) {
                mx += f.videoSec / static_cast<double>(n);
                my += f.trackSec / static_cast<double>(n);
            }
            double sxx = 0.0, sxy = 0.0;
            for (const orbiscore::FrameTime &f : imu->frameTimes) {
                sxx += (f.videoSec - mx) * (f.videoSec - mx);
                sxy += (f.videoSec - mx) * (f.trackSec - my);
            }
            const double slope = sxy / sxx, intercept = my - slope * mx;
            CHECK(std::abs(slope - 1.0) < 1e-5);
            double maxRes = 0.0;
            for (const orbiscore::FrameTime &f : imu->frameTimes)
                maxRes = std::max(maxRes, std::abs(f.trackSec - (slope * f.videoSec + intercept)));
            CHECK(maxRes < 1e-3);
            CHECK(std::abs(imu->offsetSec - imu->frameTimes.front().trackSec) < 1e-12);
        }
    }

    const auto thumb = camera::ReadClipThumbnail(clip360.string());
    CHECK(thumb && !thumb->flat && thumb->width == 704 && thumb->height == 352);

    // The MAX records no GPS.
    const camera::ClipTelemetry tele = camera::ReadClipTelemetry(clip360.string());
    CHECK(!tele.gps);

    // The proxy names the clip; the preview names nothing (a clip claims
    // only its proxy and its lens files), and the clip names itself.
    std::filesystem::path sib = clip360;
    CHECK(camera::ClipFileOf(sib.replace_extension(".LRV").string()) == clip360.string());
    sib = clip360;
    CHECK(camera::ClipFileOf(sib.replace_extension(".THM").string()) ==
          sib.replace_extension(".THM").string());
    CHECK(camera::ClipFileOf(clip360.string()) == clip360.string());
    // A take in one short chapter: nothing before it, nothing after.
    const auto one = camera::ReadClipMetadata(clip360.string());
    CHECK(one && one->missingFirst.empty() && one->mayContinueIn.empty());

    // A plain video the reader doesn't know stays not-a-clip: the maker
    // note alone must not claim a Hero's single-stream file.
    const std::filesystem::path heroDir = dir / "gopro_not_mine";
    std::filesystem::create_directories(heroDir);
    CHECK(!camera::ReadClipMetadata((heroDir / "nope.360").string(), &err));

    testGoproMaxSource(clip360);
}

int main(int argc, char **argv)
{
    // First, so that the GPU device goes as main ends (VulkanHwDevice.h).
    core::SharedVulkanDeviceScope gpuDevice;
    const auto dir = std::filesystem::temp_directory_path() / "orbis_camera_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const Take t = writeTake(dir);
    testPair(t);
    testRecordingTime(t, dir);
    testSecondLensChecked(t);
    testLensStreamSizes(dir);
    testLensColourTags(dir);
    testClipFileOf(t);
    testStitchedThumbnail(t);
    testFailedSeek(t);
    testExactFrameTimes(dir);
    testDecoderFailure(dir);
    testGps(dir);
    testHighlights(dir);
    testAntigravityA1(dir);
    testA1Renamed(dir);
    testSplitRecording(dir);
    testTrimmedCopies(dir);
    testMissingParts(dir);
    testIntervalPhotos(dir);
    testUntestedModel(dir);
    testOneR(dir);
    testX3(dir);
    testGoproStripSizeMode();
    if (argc > 1) {
        // Found by name: the sample folder is sorted into sub-folders by
        // whoever keeps it, and the test shouldn't stop running when it is.
        std::filesystem::path dji;
        const std::filesystem::path root = std::filesystem::path(argv[1]) / "dji-avata-360";
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end;
             it.increment(ec))
            if (it->path().filename() == "DJI_20261018153702_0001_D_2026.OSV") {
                dji = it->path();
                break;
            }
        if (!dji.empty())
            testDjiAvata360(dji, dir);
        else
            std::printf("  (DJI Avata 360 sample clip not here: skipped)\n");
        std::filesystem::path osmo;
        std::error_code ecOsmo;
        const std::filesystem::path oroot = std::filesystem::path(argv[1]) / "dji-osmo-360-ii";
        for (std::filesystem::recursive_directory_iterator it(oroot, ecOsmo), end;
             !ecOsmo && it != end; it.increment(ecOsmo))
            if (it->path().filename() == "CAM_20261225171134_0001_D.OSV") {
                osmo = it->path();
                break;
            }
        if (!osmo.empty())
            testDjiOsmo360II(osmo, dir);
        else
            std::printf("  (DJI Osmo 360 II sample clip not here: skipped)\n");
        // The GoPro MAX clips (docs/formats/gopro-max.md): the clip
        // found by name wherever the folder keeps it.
        std::filesystem::path gopro;
        std::error_code ec2;
        const std::filesystem::path groot = std::filesystem::path(argv[1]) / "gopro-max";
        for (std::filesystem::recursive_directory_iterator it(groot, ec2), end; !ec2 && it != end;
             it.increment(ec2))
            if (it->path().filename() == "GS012267.360") {
                gopro = it->path();
                break;
            }
        if (!gopro.empty())
            testGoproMax(gopro, dir);
        else
            std::printf("  (GoPro MAX sample clip not here: skipped)\n");
        std::filesystem::path take;
        std::error_code ec3;
        for (std::filesystem::recursive_directory_iterator it(groot, ec3), end; !ec3 && it != end;
             it.increment(ec3))
            if (it->path().filename() == "GS012266.360") {
                take = it->path();
                break;
            }
        if (!take.empty()) {
            testGoproChapters(take);
            testGoproMissingChapters(take, gopro, dir);
        } else
            std::printf("  (GoPro MAX three-chapter take not here: skipped)\n");
        std::filesystem::path shortTake;
        std::error_code ec4;
        for (std::filesystem::recursive_directory_iterator it(groot, ec4), end; !ec4 && it != end;
             it.increment(ec4))
            if (it->path().filename() == "GS012270.360") {
                shortTake = it->path();
                break;
            }
        if (!shortTake.empty())
            testGoproShortChapter(shortTake, dir);
        else
            std::printf("  (GoPro MAX take with a short chapter not here: skipped)\n");
    }
    testLostDevice(t);
    if (!g_failures)
        std::filesystem::remove_all(dir);
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures;
}
