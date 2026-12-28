// orbiscore::FisheyeDemux / LensDemuxer with a file per lens (the ONE X2's layout):
// two single-stream videos written here, each frame a flat grey that encodes
// its index, decoded as one lens pair -- in step, after seeks, to the end,
// in the order the lenses are given, and paired by time when one lens lacks a
// frame; and with read and decode errors made on purpose
// (support/FfmpegFaults.h). Also what the Vulkan decoder hands a frame's
// consumer and writes back into the frame after it, that FisheyeDemux on a
// VA-API or Vulkan device gives the software decoder's pictures, that a
// reader can skip pairs it doesn't want, which decoder the clip opens on
// (core::openFisheyeDemux), the NAL units' trailing zeros dropped before
// decoding, and that VulkanVideoDecoder's Vulkan frames hold the same picture
// whichever decoder made them (Vulkan video, VA-API or the processor, the
// latter two uploaded). Exit code is the failure count.

#include "FisheyeDemuxOpen.h" // core::openFisheyeDemux
#include "GpuChoice.h"        // core::gpuChoice
#include "VaapiDecode.h"      // core::sharedVaapiDevice
#include "VulkanHwDevice.h"   // core::SharedVulkanDeviceScope, core::sharedVulkanDevice
#include <orbis-core/Environment.h>
#include <orbis-core/media/FisheyeDemux.h>
#include <orbis-core/media/LensDemuxer.h>
#include <orbis-core/media/StillPicture.h>
#include <orbis-core/media/StreamCompare.h>
#include <orbis-core/media/VulkanVideoDecoder.h>
#include "support/FfmpegFaults.h"
#include "support/TestMedia.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <type_traits>
#include <vector>

namespace {

// FFmpeg's text for AVERROR(EIO): the C library's, which differs between
// systems ("Input/output error" on Linux, "I/O error" on Windows).
std::string eioText()
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(AVERROR(EIO), buf, sizeof buf);
    return buf;
}

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

constexpr int kFps = 25;
constexpr int kFrames = 50;

// Frame n's grey: lens A rises, lens B falls, so neither file's frames can be
// mistaken for the other's.
int greyA(int n) { return 30 + 4 * n; }
int greyB(int n) { return 226 - 4 * n; }

// The frame index whose grey is nearest the decoded picture's mean (green;
// the grey is limited-range luma, which the decode expands).
int frameOf(const orbiscore::Image &img, int (*grey)(int))
{
    double sum = 0;
    for (size_t i = 1; i < img.rgb.size(); i += 3)
        sum += img.rgb[i];
    const double mean = sum / (img.rgb.size() / 3.0);
    int best = -1;
    double bestErr = 1e9;
    for (int n = 0; n < kFrames; ++n) {
        const double rgb = (grey(n) - 16) * 255.0 / 219.0;
        if (std::abs(rgb - mean) < bestErr) {
            bestErr = std::abs(rgb - mean);
            best = n;
        }
    }
    return best;
}

bool writeLens(const std::string &path, int (*grey)(int))
{
    testmedia::VideoSpec spec;
    spec.width = 64;
    spec.height = 64;
    spec.fps = kFps;
    spec.frames = kFrames;
    spec.luma = [grey](int frame, int, int) { return static_cast<uint8_t>(grey(frame)); };
    return testmedia::writeVideo(path, spec);
}

// The next pair's frame indices, {-1, -1} at the end.
std::pair<int, int> nextPair(orbiscore::FisheyeDemux &d, int (*grey0)(int), int (*grey1)(int))
{
    orbiscore::Image a, b;
    std::string err;
    if (!d.readNextPair(a, b, nullptr, err)) {
        if (!err.empty())
            std::printf("  readNextPair: %s\n", err.c_str());
        return {-1, -1};
    }
    return {frameOf(a, grey0), frameOf(b, grey1)};
}

void testPairsInStep(const std::string &a, const std::string &b)
{
    std::printf("  two files: every pair in step\n");
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{a, 0}, {b, 0}}, err));
    CHECK(d.lensCount() == 2);
    CHECK(d.lensWidth(1) == d.lens(1).width && d.lensHeight(0) == d.lens(0).height);
    int n = 0;
    for (;; ++n) {
        const auto [f0, f1] = nextPair(d, greyA, greyB);
        if (f0 < 0)
            break;
        if (f0 != n || f1 != n) {
            std::printf("  pair %d decoded as %d / %d\n", n, f0, f1);
            CHECK(false);
            return;
        }
    }
    if (n != kFrames)
        std::printf("  %d pairs, not %d\n", n, kFrames);
    CHECK(n == kFrames);
}

void testSeek(const std::string &a, const std::string &b)
{
    std::printf("  two files: seeks land both lenses on the same frame\n");
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{a, 0}, {b, 0}}, err));
    const auto at = [&](int64_t ms) {
        CHECK(d.seekTo(ms, err));
        return nextPair(d, greyA, greyB);
    };
    CHECK(at(1000) == std::make_pair(25, 25)); // a seek back to a keyframe
    CHECK(at(520) == std::make_pair(13, 13));  // backwards, between keyframes
    CHECK(at(600) == std::make_pair(15, 15));  // a little ahead: decodes on
    CHECK(at(0) == std::make_pair(0, 0));
    CHECK(at(1960) == std::make_pair(49, 49)); // the last frame
    CHECK(nextPair(d, greyA, greyB) == std::make_pair(-1, -1));
}

void testLensOrder(const std::string &a, const std::string &b)
{
    std::printf("  two files: the lenses in the order given\n");
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{b, 0}, {a, 0}}, err));
    CHECK(d.seekTo(400, err));
    CHECK(nextPair(d, greyB, greyA) == std::make_pair(10, 10));
}

// A lens whose pictures change size part-way (a damaged file): an error at
// that frame, not a picture smaller than the one the stitch was set up for.
void testPictureSizeChange(const std::string &dir)
{
    std::printf("  a lens's pictures change size part-way: an error there\n");
    const auto write = [&](const char *name, int size) {
        testmedia::VideoSpec spec;
        spec.width = spec.height = size;
        spec.fps = kFps;
        spec.frames = 10;
        const std::string path = dir + "/" + name;
        CHECK(testmedia::writeVideo(path, spec));
        return path;
    };
    const std::string big = write("size-big.avi", 128), small = write("size-small.avi", 64);
    const std::string mixed = dir + "/size-mixed.mp4";
    for (int lens = 0; lens < 2; ++lens) {
        std::vector<std::vector<std::string>> streams{{big, big}, {big, big}};
        streams[size_t(lens)][1] = small;
        CHECK(testmedia::joinVideos(mixed, streams));
        orbiscore::FisheyeDemux d;
        std::string err;
        CHECK(d.open({{mixed, 0}, {mixed, 1}}, err));
        orbiscore::Image a, b;
        int pairs = 0;
        while (pairs < 20 && d.readNextPair(a, b, nullptr, err)) {
            CHECK(a.w == 128 && a.h == 128 && b.w == 128 && b.h == 128);
            ++pairs;
        }
        CHECK(pairs == 10);
        CHECK(err.find("64x64") != std::string::npos && a.rgb.empty() && b.rgb.empty());
    }
}

// A camera's proxy: both lenses side by side in one stream (left half lens
// A's grey, right half lens B's), opened as two lenses on its halves -- one
// decoder, each lens its half, in either order.
// A lens without a frame the other has -- lens 1 lacks frame 9, lens 0 frame
// 19, each the frame before a keyframe so the rest decodes as written: that
// frame is left out and every other pair is one moment, in content and in
// time, read in order and after seeks at and around the gaps. With a file
// per lens and with both lenses in one file.
void testMissingFrames(const std::string &dir)
{
    std::printf("  a frame missing from one lens: left out, every other pair in step\n");
    const auto keep = [](int lens, int frame) {
        return !(lens == 1 && frame == 9) && !(lens == 0 && frame == 19);
    };
    const std::string a = dir + "/gap0.mp4", b = dir + "/gap1.mp4", both = dir + "/gap2.mp4";
    const auto write = [&](const std::string &path, int streams, int lens, int (*grey)(int)) {
        testmedia::VideoSpec spec;
        spec.width = 64;
        spec.height = 64;
        spec.fps = kFps;
        spec.frames = kFrames;
        spec.streams = streams;
        spec.keep = [=](int stream, int frame) {
            return keep(streams == 1 ? lens : stream, frame);
        };
        spec.luma = [grey](int frame, int, int) { return static_cast<uint8_t>(grey(frame)); };
        return testmedia::writeVideo(path, spec);
    };
    CHECK(write(a, 1, 0, greyA));
    CHECK(write(b, 1, 1, greyB));
    CHECK(write(both, 2, 0, greyA)); // the same picture in both streams

    struct Layout {
        const char *name;
        std::vector<orbiscore::LensSource> lenses;
        int (*grey1)(int);
    };
    const Layout layouts[] = {{"a file per lens", {{a, 0}, {b, 0}}, greyB},
                              {"one file", {{both, 0}, {both, 1}}, greyA}};
    for (const Layout &l : layouts) {
        orbiscore::FisheyeDemux d;
        std::string err;
        CHECK(d.open(l.lenses, err));
        CHECK(d.lensCount() == 2);
        // The next pair's frames, and whether its time is lens 0's frame's.
        const auto next = [&] {
            orbiscore::Image x, y;
            orbiscore::FramePts pts;
            if (!d.readNextPair(x, y, &pts, err))
                return std::make_pair(-1, -1);
            const int f0 = frameOf(x, greyA);
            if (pts.us != f0 * 1000000LL / kFps)
                return std::make_pair(f0, -2);
            return std::make_pair(f0, frameOf(y, l.grey1));
        };
        int wrong = 0;
        for (int want = 0; want < kFrames; ++want) {
            if (want == 9 || want == 19)
                continue;
            const auto got = next();
            if (got != std::make_pair(want, want)) {
                std::printf("    %s: pair %d read as %d / %d\n", l.name, want, got.first,
                            got.second);
                ++wrong;
            }
        }
        CHECK(wrong == 0);
        CHECK(next() == std::make_pair(-1, -1));
        CHECK(err.empty());
        const auto at = [&](int64_t ms) {
            CHECK(d.seekTo(ms, err));
            return next();
        };
        CHECK(at(320) == std::make_pair(8, 8)); // before the gap, then across it
        CHECK(next() == std::make_pair(10, 10));
        CHECK(at(360) == std::make_pair(10, 10)); // at lens 1's missing frame
        CHECK(at(720) == std::make_pair(18, 18));
        CHECK(next() == std::make_pair(20, 20));
        CHECK(at(760) == std::make_pair(20, 20)); // at lens 0's
        CHECK(at(0) == std::make_pair(0, 0));
    }
}

void testSideBySide(const std::string &dir)
{
    std::printf("  one stream, two lenses side by side: one decode, each lens its half\n");
    const std::string path = dir + "/proxy.mp4";
    testmedia::VideoSpec spec;
    spec.width = 128;
    spec.height = 64;
    spec.fps = kFps;
    spec.frames = kFrames;
    spec.luma = [](int frame, int x, int) {
        return static_cast<uint8_t>(x < 64 ? greyA(frame) : greyB(frame));
    };
    CHECK(testmedia::writeVideo(path, spec));
    const orbiscore::LensRect left{0.0, 0.0, 0.5, 1.0}, right{0.5, 0.0, 0.5, 1.0};
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{path, 0, right}, {path, 0, left}}, err));
    CHECK(d.lensCount() == 2 && d.lens(1).width == 128);
    // Each lens's picture is its half, as a read gives it -- the size the
    // per-clip measurements set their stitch up for.
    CHECK(d.lensWidth(0) == 64 && d.lensHeight(0) == 64 && d.lensWidth(1) == 64);
    orbiscore::Image a, b;
    CHECK(d.seekTo(400, err) && d.readNextPair(a, b, nullptr, err));
    CHECK(a.w == 64 && a.h == 64 && b.w == 64 && b.h == 64);
    CHECK(a.w == d.lensWidth(0) && b.h == d.lensHeight(1));
    // Away from the seam between the halves, which the codec blurs.
    const auto inner = [](const orbiscore::Image &img) {
        orbiscore::Image c;
        c.alloc(img.w - 8, img.h);
        for (int y = 0; y < img.h; ++y)
            for (int x = 4; x < img.w - 4; ++x)
                for (int k = 0; k < 3; ++k)
                    c.rgb[(y * c.w + x - 4) * 3 + k] = img.rgb[(y * img.w + x) * 3 + k];
        return c;
    };
    CHECK(frameOf(inner(a), greyB) == 10 && frameOf(inner(b), greyA) == 10);
    // The shared decoder hands out one frame per pair: on to the end.
    int pairs = 1;
    while (d.readNextPair(a, b, nullptr, err))
        ++pairs;
    CHECK(err.empty() && pairs == kFrames - 10);

    // The decoder's own pair: the same frame for both lenses.
    orbiscore::LensDemuxer demux;
    CHECK(demux.open(
        {{path, 0, left}, {path, 0, right}},
        [](const auto *, const auto *, auto *, std::string &) { return true; }, err));
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    CHECK(demux.readNextPair(f0, f1, nullptr, err) && f0 && f1 && f0->data[0] == f1->data[0]);
    av_frame_free(&f0);
    av_frame_free(&f1);

    // The same reader opening a file by its path next: whole frames, not
    // the halves the last file's lenses were cut to.
    CHECK(d.open(path, err));
    CHECK(d.lensWidth(0) == 128 && d.lensHeight(0) == 64);
    {
        orbiscore::Image whole; // converted, as after the other open()s
        CHECK(d.readFrameAt(0, 0, whole, err) && whole.w == 128 && whole.h == 64);
    }
    // ... and cut again when opened with halves.
    CHECK(d.open({{path, 0, right}, {path, 0, left}}, err));
    CHECK(d.lensWidth(0) == 64);
}

// What a decoded pair holds: a picture per stream (both lenses in one stream
// share theirs), each in the stream's own format -- 10-bit samples in two
// bytes, as the GPU's P010.
void testPairPictureBytes(const std::string &a, const std::string &b, const std::string &dir)
{
    std::printf("  a pair's picture bytes: per stream, at the stream's bit depth\n");
    const auto setup = [](const auto *, const auto *, auto *, std::string &) { return true; };
    std::string err;
    orbiscore::LensDemuxer twoFiles;
    CHECK(twoFiles.open({{a, 0, {}}, {b, 0, {}}}, setup, err));
    CHECK(twoFiles.lens(0).pictureBytes == 64 * 64 * 3 / 2);
    CHECK(twoFiles.pairPictureBytes() == 2 * 64 * 64 * 3 / 2);

    const std::string packed = dir + "/packed.mp4";
    testmedia::VideoSpec spec;
    spec.width = 128;
    spec.height = 64;
    spec.frames = 10;
    CHECK(testmedia::writeVideo(packed, spec));
    const orbiscore::LensRect left{0.0, 0.0, 0.5, 1.0}, right{0.5, 0.0, 0.5, 1.0};
    orbiscore::LensDemuxer oneStream;
    CHECK(oneStream.open({{packed, 0, left}, {packed, 0, right}}, setup, err));
    CHECK(oneStream.pairPictureBytes() == 128 * 64 * 3 / 2);

    const std::string deep = dir + "/main10.mkv";
    spec.width = 64;
    spec.streams = 2;
    spec.tenBit = true;
    CHECK(testmedia::writeVideo(deep, spec));
    orbiscore::LensDemuxer tenBit;
    CHECK(tenBit.open(deep, setup, err));
    CHECK(tenBit.lensCount() == 2 && tenBit.lens(1).bitDepth == 10);
    CHECK(tenBit.pairPictureBytes() == 2 * 64 * 64 * 3);
}

// At 29.97 fps a frame's time isn't a whole millisecond: `ms` is rounded as
// ever, `us` is the stream's time (what the stabilizer's correction takes).
void testExactTimes(const std::string &dir)
{
    std::printf("  29.97 fps: each pair's time exact to the microsecond\n");
    const std::string a = dir + "/ntsc0.mp4", b = dir + "/ntsc1.mp4";
    for (const std::string &path : {a, b}) {
        testmedia::VideoSpec spec;
        spec.width = 64;
        spec.height = 64;
        spec.fps = 30000;
        spec.fpsDen = 1001;
        spec.frames = 12;
        CHECK(testmedia::writeVideo(path, spec));
    }
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{a, 0}, {b, 0}}, err));
    orbiscore::Image l0, l1;
    orbiscore::FramePts pts;
    int n = 0;
    for (; d.readNextPair(l0, l1, &pts, err); ++n) {
        const double ms = n * 1001.0 / 30.0;
        CHECK(pts.ms == std::llround(ms));
        CHECK(pts.us == std::llround(ms * 1000.0));
    }
    CHECK(err.empty());
    CHECK(n == 12);
    // And after a seek, between keyframes.
    CHECK(d.seekTo(234, err)); // frame 7, at 233.567 ms
    CHECK(d.readNextPair(l0, l1, &pts, err));
    CHECK(pts.ms == 234);
    CHECK(pts.us == 233567);
}

// 30 fps: frame times aren't whole ms (33.333, 66.667, ...), and reads
// report them rounded. A seek to the ms a read reported finds that frame;
// a ms past it, the next one (a frame a hair under the ms isn't taken for
// it); to the microsecond past a frame's exact time, the next one; to a
// keyframe's time as the index gives it, that keyframe.
void testSeekAtReportedTimes(const std::string &dir)
{
    std::printf("  30 fps: a seek to a reported time finds that frame, a ms past it the next\n");
    const std::string a = dir + "/thirty0.mp4", b = dir + "/thirty1.mp4";
    using Lens = std::pair<std::string, int (*)(int)>;
    for (const auto &[path, grey] : {Lens{a, greyA}, Lens{b, greyB}}) {
        testmedia::VideoSpec spec;
        spec.width = 64;
        spec.height = 64;
        spec.fps = 30;
        spec.frames = kFrames;
        spec.luma = [grey](int frame, int, int) { return static_cast<uint8_t>(grey(frame)); };
        CHECK(testmedia::writeVideo(path, spec));
    }
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{a, 0}, {b, 0}}, err));
    std::vector<orbiscore::FramePts> times;
    orbiscore::Image l0, l1;
    orbiscore::FramePts pts;
    while (d.readNextPair(l0, l1, &pts, err))
        times.push_back(pts);
    CHECK(err.empty() && times.size() == size_t(kFrames));
    const auto frameAt = [&](bool ok) {
        orbiscore::Image x, y;
        if (!ok || !d.readNextPair(x, y, nullptr, err))
            return -1;
        return frameOf(x, greyA);
    };
    int wrong = 0;
    for (int n = 0; n < int(times.size()); ++n) {
        CHECK(times[n].ms == orbiscore::MsOfUs(times[n].us));
        wrong += frameAt(d.seekTo(times[n].ms, err)) != n;
        if (n + 1 < int(times.size())) {
            wrong += frameAt(d.seekTo(times[n].ms + 1, err)) != n + 1;
            wrong += frameAt(d.seekToUs(times[n].us + 1, err)) != n + 1;
        }
    }
    if (wrong)
        std::printf("    %d seeks landed on another frame\n", wrong);
    CHECK(wrong == 0);
    // Keyframes every 10 frames: frame 10 at 333.333 ms.
    const int64_t kf = d.nearestKeyframeMs(400);
    CHECK(kf == times[10].ms);
    CHECK(frameAt(d.seekTo(kf, err)) == 10);
}

void testErrors(const std::string &a, const std::string &dir)
{
    std::printf("  two files: errors name the other file\n");
    orbiscore::FisheyeDemux d;
    std::string err;
    const std::string gone = dir + "/gone.mp4";
    CHECK(!d.open({{a, 0}, {gone, 0}}, err));
    CHECK(err.find(gone) != std::string::npos);
    err.clear();
    CHECK(!d.open({{a, 0}, {a, 1}}, err)); // one video stream only
    CHECK(err == "no video stream 1");
}

// Pairs read to the end through any errors (at most a few in a row: a read
// that fails for ever ends it).
struct Run {
    int pairs = 0;
    int errors = 0;
    std::string lastErr;
    bool inStep = true;  // every pair the same frame of both lenses
    bool inOrder = true; // pair n frame n (counting from `first`)
};

Run readThrough(orbiscore::FisheyeDemux &d, int first = 0)
{
    Run run;
    for (int errorsInARow = 0;;) {
        orbiscore::Image a, b;
        std::string err;
        if (d.readNextPair(a, b, nullptr, err)) {
            const int f0 = frameOf(a, greyA), f1 = frameOf(b, greyB);
            run.inStep = run.inStep && f0 == f1;
            run.inOrder = run.inOrder && f0 == first + run.pairs;
            ++run.pairs;
            errorsInARow = 0;
            continue;
        }
        if (err.empty())
            break;
        run.lastErr = err;
        ++run.errors;
        if (++errorsInARow > 3)
            break;
    }
    return run;
}

void testReadErrors(const std::string &a, const std::string &b)
{
    using ffmpegfaults::Call;
    const auto open = [&](orbiscore::FisheyeDemux &d) {
        ffmpegfaults::reset();
        std::string err;
        CHECK(d.open({{a, 0}, {b, 0}}, err));
    };

    std::printf("  a read error: reported, not the end; the next read carries on\n");
    {
        orbiscore::FisheyeDemux d;
        open(d);
        ffmpegfaults::arm(Call::ReadFrame, 30, AVERROR(EIO));
        const Run run = readThrough(d);
        CHECK(run.errors == 1);
        CHECK(run.lastErr.find(eioText()) != std::string::npos);
        CHECK(run.lastErr.find(a) != std::string::npos || run.lastErr.find(b) != std::string::npos);
        CHECK(run.pairs == kFrames && run.inOrder && run.inStep);
    }

    std::printf("  a decode error: reported, and no frame lost\n");
    {
        orbiscore::FisheyeDemux d;
        open(d);
        ffmpegfaults::arm(Call::ReceiveFrame, 40, AVERROR_INVALIDDATA);
        const Run run = readThrough(d);
        CHECK(run.errors == 1);
        CHECK(run.lastErr.find("decoding lens") != std::string::npos);
        CHECK(run.pairs == kFrames && run.inOrder && run.inStep);
    }

    std::printf("  a packet the decoder refuses: reported, then on to the end\n");
    {
        orbiscore::FisheyeDemux d;
        open(d);
        ffmpegfaults::arm(Call::SendPacket, 30, AVERROR_INVALIDDATA);
        const Run run = readThrough(d);
        CHECK(run.errors == 1);
        CHECK(run.lastErr.find("decoding lens") != std::string::npos);
        // The refused packet's frame is gone, and with it that pair; the
        // lenses stay in step past it.
        CHECK(run.pairs == kFrames - 1);
        CHECK(run.inStep);
    }

    std::printf("  a refused flush: reported, and the frames held still come out\n");
    {
        orbiscore::FisheyeDemux d;
        open(d);
        ffmpegfaults::arm(Call::SendFlush, 0, AVERROR(ENOMEM));
        const Run run = readThrough(d);
        CHECK(run.errors == 1);
        CHECK(run.pairs == kFrames && run.inOrder && run.inStep);
    }

    std::printf("  a decoder that stalls after the flush: an error, not a hang\n");
    {
        orbiscore::FisheyeDemux d;
        open(d);
        ffmpegfaults::arm(Call::ReceiveDraining, 0, AVERROR(EAGAIN), -1);
        const Run stalled = readThrough(d);
        CHECK(stalled.errors > 0);
        CHECK(stalled.lastErr.find("stalled") != std::string::npos);
        CHECK(stalled.inOrder && stalled.inStep);
        ffmpegfaults::reset();
        const Run rest = readThrough(d, stalled.pairs);
        CHECK(rest.errors == 0 && rest.inOrder && rest.inStep);
        CHECK(stalled.pairs + rest.pairs == kFrames);
    }
    ffmpegfaults::reset();
}

// The frames of the next pair, {-1, -1} when it fails.
std::pair<int, int> pairAt(orbiscore::FisheyeDemux &d, int64_t *ms = nullptr)
{
    orbiscore::Image l0, l1;
    orbiscore::FramePts pts;
    std::string err;
    if (!d.readNextPair(l0, l1, &pts, err))
        return {-1, -1};
    if (ms)
        *ms = pts.ms;
    return {frameOf(l0, greyA), frameOf(l1, greyB)};
}

// A seek that moves one lens's file and not the other's: no read until a
// seek works, and none from where the reads were, nor half from each file.
void testFailedSeek(const std::string &a, const std::string &b, const std::string &dir)
{
    using ffmpegfaults::Call;
    std::printf("  a seek failing for the second file: no pair, then the seek's frame\n");
    {
        orbiscore::FisheyeDemux d;
        ffmpegfaults::reset();
        std::string err;
        CHECK(d.open({{a, 0}, {b, 0}}, err));
        for (int i = 0; i < 5; ++i)
            CHECK(pairAt(d).first == i);
        ffmpegfaults::arm(Call::SeekFrame, 1, AVERROR(EIO)); // the first file's works
        CHECK(!d.seekTo(1000, err));
        CHECK(err.find(eioText()) != std::string::npos && err.find(b) != std::string::npos);
        orbiscore::Image l0, l1;
        std::string readErr;
        CHECK(!d.readNextPair(l0, l1, nullptr, readErr) && readErr == err);
        ffmpegfaults::reset();
        readErr.clear();
        CHECK(!d.readNextPair(l0, l1, nullptr, readErr) && readErr == err); // until a seek works
        err.clear();
        CHECK(d.seekTo(1000, err));
        int64_t ms = -1;
        CHECK(pairAt(d, &ms) == std::make_pair(25, 25) && ms == 1000);
        // As a fresh seek has it.
        orbiscore::FisheyeDemux fresh;
        const std::vector<orbiscore::LensSource> lenses{{a, 0}, {b, 0}};
        CHECK(fresh.open(lenses, err) && fresh.seekTo(1000, err));
        CHECK(pairAt(fresh) == std::make_pair(25, 25));
        CHECK(pairAt(d) == std::make_pair(26, 26));
    }

    std::printf("  the next part's file failing to rewind: an error, then on into the part\n");
    {
        const std::string a2 = dir + "/part2_lens0.mp4", b2 = dir + "/part2_lens1.mp4";
        std::filesystem::copy_file(a, a2, std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(b, b2, std::filesystem::copy_options::overwrite_existing);
        const int64_t partUs = int64_t(kFrames) * 1000000 / kFps;
        // Closed before its files are removed: Windows doesn't delete an open file.
        {
            orbiscore::FisheyeDemux d;
            ffmpegfaults::reset();
            std::string err;
            CHECK(d.open(std::vector<orbiscore::ClipPart>{{0, {{a, 0}, {b, 0}}},
                                                          {partUs, {{a2, 0}, {b2, 0}}}},
                         err));
            for (int i = 0; i < kFrames; ++i)
                CHECK(pairAt(d).first == i);
            ffmpegfaults::arm(Call::SeekFrame, 1, AVERROR(EIO)); // the second part's second file
            orbiscore::Image l0, l1;
            CHECK(!d.readNextPair(l0, l1, nullptr, err));
            CHECK(err.find(eioText()) != std::string::npos && err.find(b2) != std::string::npos);
            int pairs = 0;
            bool inOrder = true;
            for (int64_t ms = -1;; ++pairs) {
                const auto [f0, f1] = pairAt(d, &ms);
                if (f0 < 0)
                    break;
                inOrder = inOrder && f0 == pairs && f1 == pairs &&
                          ms == partUs / 1000 + pairs * 1000 / kFps;
            }
            CHECK(inOrder && pairs == kFrames);
        }
        std::filesystem::remove(a2);
        std::filesystem::remove(b2);
    }
    ffmpegfaults::reset();
}

void testAllocErrors(const std::string &a, const std::string &b, const std::string &dir)
{
    using ffmpegfaults::Call;
    // The demux fails to open with `want` in the error, and the same demux
    // then opens and reads the clip to its end.
    const auto failsOpen = [&](Call call, int after, int rc, const std::string &want) {
        orbiscore::FisheyeDemux d;
        ffmpegfaults::reset();
        ffmpegfaults::arm(call, after, rc);
        std::string err;
        CHECK(!d.open({{a, 0}, {b, 0}}, err));
        CHECK(ffmpegfaults::failed(call) == 1);
        CHECK(err.find(want) != std::string::npos);
        ffmpegfaults::reset();
        err.clear();
        CHECK(d.open({{a, 0}, {b, 0}}, err));
        const Run run = readThrough(d);
        CHECK(run.errors == 0 && run.pairs == kFrames && run.inOrder && run.inStep);
    };
    std::printf("  no memory for a decoder, its parameters or the packet: open fails\n");
    failsOpen(Call::AllocContext, 0, 0, "out of memory for the decoder of video stream 0");
    failsOpen(Call::AllocContext, 1, 0, "out of memory for the decoder of video stream 0: " + b);
    failsOpen(Call::ParamsToContext, 1, AVERROR(ENOMEM), "setting up the decoder of video stream");
    failsOpen(Call::PacketAlloc, 0, 0, "out of memory");

    std::printf("  no memory for a decoded frame: reported, and no frame lost\n");
    {
        orbiscore::FisheyeDemux d;
        ffmpegfaults::reset();
        std::string err;
        CHECK(d.open({{a, 0}, {b, 0}}, err));
        ffmpegfaults::arm(Call::FrameAlloc, 20, 0);
        const Run run = readThrough(d);
        CHECK(ffmpegfaults::failed(Call::FrameAlloc) == 1);
        CHECK(run.errors == 1);
        CHECK(run.lastErr.find("out of memory decoding lens") != std::string::npos);
        CHECK(run.pairs == kFrames && run.inOrder && run.inStep);
    }
    ffmpegfaults::reset();

    std::printf("  a pair that doesn't convert: an error, no picture, then the next pair\n");
    for (Call call : {Call::Scale, Call::ScalerSetup}) {
        orbiscore::FisheyeDemux d;
        ffmpegfaults::reset();
        std::string err;
        CHECK(d.open({{a, 0}, {b, 0}}, err));
        orbiscore::Image l0, l1;
        // The scaler is set up for the first pair and kept, so its set-up
        // fails there; a conversion fails on the second.
        const int lost = call == Call::ScalerSetup ? 0 : 1;
        if (lost == 1)
            CHECK(d.readNextPair(l0, l1, nullptr, err));
        ffmpegfaults::arm(call, 0, AVERROR(ENOMEM));
        CHECK(!d.readNextPair(l0, l1, nullptr, err));
        CHECK(ffmpegfaults::failed(call) == 1);
        CHECK(err.find("RGB conversion") != std::string::npos ||
              err.find("to RGB failed") != std::string::npos);
        CHECK(l0.empty() && l1.empty());
        const Run rest = readThrough(d, lost + 1); // the failed pair is gone
        CHECK(rest.errors == 0 && rest.inOrder && rest.inStep && rest.pairs == kFrames - lost - 1);
    }

    std::printf("  a preview picture that doesn't convert: no picture\n");
    if (const std::vector<uint8_t> pic = testmedia::encodeH264Picture(64, 64, 128); !pic.empty()) {
        for (Call call : {Call::Scale, Call::ScalerSetup}) {
            ffmpegfaults::reset();
            ffmpegfaults::arm(call, 0, AVERROR(ENOMEM));
            orbiscore::Image img;
            std::string err;
            CHECK(!orbiscore::DecodeStillPicture(pic, "h264", 64, img, err));
            CHECK(!err.empty() && img.empty());
            ffmpegfaults::reset();
            CHECK(orbiscore::DecodeStillPicture(pic, "h264", 64, img, err) && img.w == 64);
        }
    }
    ffmpegfaults::reset();

    // The Vulkan decoder's per-lens device reference; needs a GPU that
    // decodes H.264.
    // On the app's GPU (core::gpuChoice), the one that decodes.
    AVBufferRef *dev = nullptr;
    const int gpu = core::gpuChoice().bestIndex();
    const std::string gpuIndex = gpu >= 0 ? std::to_string(gpu) : std::string();
    if (av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VULKAN,
                               gpuIndex.empty() ? nullptr : gpuIndex.c_str(), nullptr, 0) < 0) {
        std::printf("  (no Vulkan device: the decoder's device reference not checked)\n");
        return;
    }
    const std::string clip = dir + "/h264_two_lenses.mp4";
    testmedia::VideoSpec spec;
    spec.width = 256;
    spec.height = 256;
    spec.frames = 10;
    spec.streams = 2;
    spec.h264 = true;
    std::string err;
    if (!testmedia::writeVideo(clip, spec) ||
        !orbiscore::VulkanVideoDecoder().open(dev, clip, err)) {
        std::printf(
            "  (no H.264 encoder or Vulkan H.264 decode: the device reference not checked)\n");
        av_buffer_unref(&dev);
        return;
    }
    std::printf("  no device reference for a lens's decoder: open fails, references balanced\n");
    for (int after : {0, 1, 2}) { // the decoder's own, lens 0's, lens 1's
        orbiscore::VulkanVideoDecoder v;
        ffmpegfaults::arm(Call::BufferRef, after, 0);
        err.clear();
        CHECK(!v.open(dev, clip, err));
        CHECK(ffmpegfaults::failed(Call::BufferRef) == 1);
        CHECK(err.find("out of memory") != std::string::npos);
        CHECK(!v.unsupported());
        ffmpegfaults::reset();
        CHECK(av_buffer_get_ref_count(dev) == 1);
        err.clear();
        CHECK(v.open(dev, clip, err));
    }
    av_buffer_unref(&dev);
}

// The synchronisation state a decoded frame's consumer gets from lockPair
// and gives back through unlockPair, as FFmpeg's next barrier on the image
// reads it: the layout, last access and timeline value the consumer's work
// left -- a compute read, a transfer copy -- and the frame's own three when
// it did no GPU work. Both lenses in one packed frame: written once, by
// lens 0's result. Frames made up here, no device.
void testFrameState()
{
    std::printf("  a frame's layout, access and timeline value through lock and unlock\n");
    AVVulkanFramesContext vfc{};
    vfc.format[0] = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    AVHWFramesContext fc{};
    fc.hwctx = &vfc;
    AVBufferRef fcRef{};
    fcRef.data = reinterpret_cast<uint8_t *>(&fc);
    AVVkFrame *vk[2] = {av_vk_frame_alloc(), av_vk_frame_alloc()};
    AVFrame frame[2]{};
    for (int i = 0; i < 2; ++i) {
        vk[i]->layout[0] = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR;
        // The field's type is FFmpeg's (32-bit VkAccessFlagBits in 7.1).
        vk[i]->access[0] = static_cast<std::remove_reference_t<decltype(vk[i]->access[0])>>(
            VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vk[i]->sem_value[0] = 5;
        frame[i].hw_frames_ctx = &fcRef;
        frame[i].data[0] = reinterpret_cast<uint8_t *>(vk[i]);
    }
    orbiscore::VulkanVideoDecoder dec;
    orbiscore::VulkanLensFrame l0, l1;
    const auto stateIs = [&](int i, uint64_t value, VkImageLayout layout, VkAccessFlags2 access) {
        return vk[i]->sem_value[0] == value && vk[i]->layout[0] == layout &&
               static_cast<VkAccessFlags2>(vk[i]->access[0]) == access;
    };

    dec.lockPair(&frame[0], &frame[1], l0, l1);
    CHECK(l0.semWaitValue == 5 && l0.layout == VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR &&
          l0.access == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    CHECK(l1.image == vk[1]->img[0] && l1.access == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    // A compute read (the stitch).
    dec.unlockPair(&frame[0], &frame[1],
                   {6, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT},
                   {6, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT});
    for (int i = 0; i < 2; ++i)
        CHECK(stateIs(i, 6, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT));
    // A transfer copy (the viewport's lens fill).
    dec.lockPair(&frame[0], &frame[1], l0, l1);
    CHECK(l0.semWaitValue == 6 && l0.access == VK_ACCESS_2_SHADER_READ_BIT);
    dec.unlockPair(&frame[0], &frame[1],
                   {7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_READ_BIT},
                   {7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_READ_BIT});
    for (int i = 0; i < 2; ++i)
        CHECK(stateIs(i, 7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_READ_BIT));
    // No GPU work: the frames as they were.
    dec.lockPair(&frame[0], &frame[1], l0, l1);
    dec.unlockPair(&frame[0], &frame[1], {l0.semWaitValue, l0.layout, l0.access},
                   {l1.semWaitValue, l1.layout, l1.access});
    for (int i = 0; i < 2; ++i)
        CHECK(stateIs(i, 7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_READ_BIT));

    // Both lenses in one frame (a camera's proxy): one image, one state.
    frame[1].data[0] = frame[0].data[0];
    dec.lockPair(&frame[0], &frame[1], l0, l1);
    CHECK(l1.image == l0.image && l1.semWaitValue == 7 &&
          l1.access == VK_ACCESS_2_TRANSFER_READ_BIT);
    dec.unlockPair(&frame[0], &frame[1],
                   {8, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT},
                   {8, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT});
    CHECK(stateIs(0, 8, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_2_SHADER_READ_BIT));
    CHECK(stateIs(1, 7, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_READ_BIT));
    for (AVVkFrame *f : vk)
        av_free(f);
}

// A series of photos (an Insta360 Interval series: JPEGs, both lenses side
// by side), one a part: each photo at its part's start to the microsecond,
// whatever the image demuxer's own rate (25 a second for jpeg_pipe); on through all of them, seeks
// into any, read ahead with no file left open; a photo gone or unlike the first fails when it is
// read, named as open() would name it, and the rest still reads.
void testPhotoSeries(const std::string &dir)
{
    std::printf("  a series of photos, one a part: their times, seeks, few files open\n");
    constexpr int kPhotos = 20;
    // 30 a second: each shows to the next one's start, 33333 or 33334 µs.
    const auto startUs = [](int i) { return int64_t(std::llround(i * 1e6 / 30.0)); };
    const orbiscore::LensRect left{0.0, 0.0, 0.5, 1.0}, right{0.5, 0.0, 0.5, 1.0};
    std::vector<std::string> paths;
    std::vector<orbiscore::ClipPart> parts;
    for (int i = 0; i < kPhotos; ++i) {
        const std::string path = dir + "/photo_" + std::to_string(i) + ".insp";
        if (!testmedia::writeJpeg(path, 128, 64, [i](int x, int) {
                return static_cast<uint8_t>(x < 64 ? greyA(i) : greyB(i));
            })) {
            std::printf("  (no MJPEG encoder: skipped)\n");
            return;
        }
        paths.push_back(path);
        parts.push_back(
            {startUs(i), {{path, 0, left}, {path, 0, right}}, startUs(i + 1) - startUs(i)});
    }
    // Full-range JPEG greys come back as they were; away from the halves' seam.
    const auto photoOf = [](const orbiscore::Image &img, int (*grey)(int)) {
        double sum = 0;
        int n = 0;
        for (int y = 0; y < img.h; ++y)
            for (int x = 4; x < img.w - 4; ++x, ++n)
                sum += img.rgb[(y * img.w + x) * 3 + 1];
        int best = -1;
        for (int i = 0; i < kPhotos; ++i)
            if (best < 0 || std::abs(grey(i) - sum / n) < std::abs(grey(best) - sum / n))
                best = i;
        return best;
    };
    const auto next = [&](orbiscore::FisheyeDemux &d, int64_t *us = nullptr) {
        orbiscore::Image a, b;
        orbiscore::FramePts pts;
        std::string err;
        if (!d.readNextPair(a, b, &pts, err))
            return err.empty() ? -1 : -2;
        if (us)
            *us = pts.us;
        const int i = photoOf(a, greyA);
        return photoOf(b, greyB) == i ? i : -3;
    };

    std::string err;
    // Its own scope: the demuxer keeps the first and last photos open, and
    // Windows doesn't delete an open file.
    {
        orbiscore::FisheyeDemux d;
        CHECK(d.open(parts, err));
        CHECK(std::abs(d.lens(0).fps - 30.0) < 1e-3 && d.lens(0).width == 128); // to the µs
        CHECK(d.lens(0).durationUs == startUs(kPhotos));
        bool inOrder = true;
        int photos = 0;
        for (int64_t us = -1;; ++photos) {
            const int i = next(d, &us);
            if (i < 0) {
                CHECK(i == -1);
                break;
            }
            inOrder = inOrder && i == photos && us == startUs(i);
        }
        CHECK(inOrder && photos == kPhotos);
        int64_t us = -1;
        CHECK(d.seekTo(orbiscore::MsOfUs(startUs(13)), err) && next(d, &us) == 13 &&
              us == startUs(13));
        CHECK(next(d) == 14);
        CHECK(d.seekTo(orbiscore::MsOfUs(startUs(2)), err) && next(d) == 2);
        CHECK(d.seekTo(orbiscore::MsOfUs(startUs(7)) + 5, err) && next(d) == 8); // after 7's time
        CHECK(d.nearestKeyframeMs(orbiscore::MsOfUs(startUs(7)) + 5) ==
              orbiscore::MsOfUs(startUs(7)));
        CHECK(d.nearestKeyframeMs(orbiscore::MsOfUs(startUs(7)) + 25) ==
              orbiscore::MsOfUs(startUs(8)));
    }

    std::printf("  ... read ahead: no file left open, through all and back\n");
    {
        orbiscore::LensDemuxer demux;
        CHECK(demux.open(
            parts, [](const auto *, const auto *, auto *, std::string &) { return true; }, err));
        CHECK(demux.openFileCount() == 2); // the first and the last
        int most = 0, read = 0;
        AVFrame *f0 = nullptr;
        AVFrame *f1 = nullptr;
        while (demux.readNextPair(f0, f1, nullptr, err)) {
            ++read;
            most = std::max(most, demux.openFileCount());
            av_frame_free(&f0);
            av_frame_free(&f1);
        }
        // The read-ahead opens each photo as it decodes it and closes it.
        CHECK(err.empty() && read == kPhotos && most == 2);
        CHECK(demux.seekTo(0, err) && demux.readNextPair(f0, f1, nullptr, err));
        av_frame_free(&f0);
        av_frame_free(&f1);
        CHECK(demux.openFileCount() == 2);
    }

    std::printf("  ... a photo gone since open: an error when reached, the rest reads\n");
    {
        orbiscore::FisheyeDemux g;
        CHECK(g.open(parts, err));
        std::filesystem::rename(paths[10], paths[10] + ".gone");
        int i = 0;
        while ((i = next(g)) >= 0 && i < 9) { }
        CHECK(i == 9);
        orbiscore::Image a, b;
        CHECK(!g.readNextPair(a, b, nullptr, err));
        CHECK(err.find("(part 11)") != std::string::npos &&
              err.find(paths[10]) != std::string::npos);
        err.clear();
        CHECK(!g.readNextPair(a, b, nullptr, err) && err.find("(part 11)") != std::string::npos);
        err.clear(); // a seek to it opens nothing; its read says why
        CHECK(g.seekTo(orbiscore::MsOfUs(startUs(10)), err) &&
              !g.readNextPair(a, b, nullptr, err) && err.find("(part 11)") != std::string::npos);
        err.clear();
        CHECK(g.seekTo(orbiscore::MsOfUs(startUs(12)), err) && next(g) == 12);
        std::filesystem::rename(paths[10] + ".gone", paths[10]);
        CHECK(g.seekTo(orbiscore::MsOfUs(startUs(10)), err) && next(g) == 10); // back
    }

    std::printf("  ... a photo unlike the first: refused when reached\n");
    {
        const std::string odd = dir + "/photo_odd.insp";
        CHECK(testmedia::writeJpeg(odd, 256, 64, [](int, int) { return uint8_t(128); }));
        std::vector<orbiscore::ClipPart> withOdd = parts;
        withOdd[5].lenses = {{odd, 0, left}, {odd, 0, right}};
        orbiscore::FisheyeDemux g;
        CHECK(g.open(withOdd, err));
        orbiscore::Image a, b;
        CHECK(g.seekTo(orbiscore::MsOfUs(startUs(5)), err) && !g.readNextPair(a, b, nullptr, err));
        CHECK(err.find("isn't coded like") != std::string::npos &&
              err.find("(part 6)") != std::string::npos && err.find(odd) != std::string::npos);
        err.clear();
        CHECK(g.seekTo(orbiscore::MsOfUs(startUs(6)), err) && next(g) == 6);
        std::filesystem::remove(odd);
    }
    for (const std::string &p : paths)
        std::filesystem::remove(p);
}

// A split recording's later part coded unlike the first (in more than an
// H.264 / HEVC codec header, testPartHeaders) is refused, and the error names
// what differs with both values; CompareLensStreams on its own
// names a codec header that differs in one byte, or in size.
void testPartCodedUnlike(const std::string &a, const std::string &b, const std::string &dir)
{
    std::printf("a later part coded unlike the first: the refusal names the field\n");
    const std::string a2 = dir + "/unlike_lens0.mp4";
    testmedia::VideoSpec spec;
    spec.width = 48;
    spec.height = 64;
    spec.fps = kFps;
    spec.frames = kFrames;
    spec.luma = [](int frame, int, int) { return static_cast<uint8_t>(greyA(frame)); };
    CHECK(testmedia::writeVideo(a2, spec));
    const int64_t partUs = int64_t(kFrames) * 1000000 / kFps;
    std::string err;
    orbiscore::FisheyeDemux d;
    if (d.open(std::vector<orbiscore::ClipPart>{{0, {{a, 0}, {b, 0}}}, {partUs, {{a2, 0}, {b, 0}}}},
               err)) {
        orbiscore::Image l0, l1;
        while (d.readNextPair(l0, l1, nullptr, err)) { }
    }
    CHECK(err.find("lens 0 isn't coded like the first part's: size 64x64 against 48x64") !=
          std::string::npos);
    CHECK(err.find("codec header") != std::string::npos); // the SPS holds the size

    AVFormatContext *fa = nullptr;
    AVFormatContext *fb = nullptr;
    CHECK(avformat_open_input(&fa, a.c_str(), nullptr, nullptr) == 0);
    CHECK(avformat_open_input(&fb, b.c_str(), nullptr, nullptr) == 0);
    if (fa && fb) {
        AVStream *sa = fa->streams[0];
        AVStream *sb = fb->streams[0];
        CHECK(orbiscore::CompareLensStreams(sa, sb).empty()); // the same encoder settings
        AVCodecParameters *pb = sb->codecpar;
        CHECK(pb->extradata_size > 10);
        if (pb->extradata_size > 10) {
            pb->extradata[7] ^= 0x01;
            const auto one = orbiscore::CompareLensStreams(sa, sb);
            CHECK(one.size() == 1 && one[0].field == "codec header");
            char want[64];
            std::snprintf(want, sizeof(want), "byte 7 of %d: 0x%02x", pb->extradata_size,
                          sa->codecpar->extradata[7]);
            CHECK(!one.empty() && one[0].first == want);
            pb->extradata[7] ^= 0x01;
            const int size = pb->extradata_size;
            pb->extradata_size = size - 1;
            const auto shorter = orbiscore::CompareLensStreams(sa, sb);
            CHECK(orbiscore::DescribeDifferences(shorter) ==
                  "codec header " + std::to_string(size) + " bytes against " +
                      std::to_string(size - 1) + " bytes");
            pb->extradata_size = size;
        }
        sb->time_base = AVRational{1, 1000};
        const auto tb = orbiscore::CompareLensStreams(sa, sb);
        CHECK(tb.size() == 1 && tb[0].field == "time base" && tb[0].other == "1/1000");
    }
    avformat_close_input(&fa);
    avformat_close_input(&fb);
    std::filesystem::remove(a2);
}

} // namespace

// FisheyeDemux on a VA-API device: the same RGB as the software decoder,
// pair by pair, after a seek, and for a stream with both lenses side by side;
// a codec it doesn't decode on VA-API fails the open. Needs a VA-API driver
// that decodes H.264 on the app's GPU (nvidia-vaapi-driver does on NVIDIA).
// A video of two H.264 streams with detail in luma that moves, so a wrong
// frame or a shifted plane shows; empty without an H.264 encoder.
const testmedia::VideoSpec &gpuSpec()
{
    static const testmedia::VideoSpec spec = [] {
        testmedia::VideoSpec s;
        s.width = 256;
        s.height = 128;
        s.frames = 30;
        s.streams = 2;
        s.h264 = true;
        s.luma = [](int frame, int x, int y) {
            return static_cast<uint8_t>(40 + ((x * 7 + y * 3 + frame * 5) % 160));
        };
        return s;
    }();
    return spec;
}

// FisheyeDemux on a `type` device (VA-API or Vulkan): the software decoder's
// pictures, byte for byte.
void testHwDecode(const std::string &dir, AVHWDeviceType type)
{
    const bool vulkan = type == AV_HWDEVICE_TYPE_VULKAN;
    const char *api = vulkan ? "Vulkan video" : "VA-API";
    std::printf("  %s decode: the software decoder's pictures\n", api);
    const core::GpuInfo *gpu = core::gpuChoice().best();
    std::string node;
    if (vulkan && core::gpuChoice().bestIndex() >= 0)
        node = std::to_string(core::gpuChoice().bestIndex());
    else if (!vulkan && gpu && gpu->hasRenderNode)
        node = "/dev/dri/renderD" + std::to_string(gpu->renderMinor);
    AVBufferRef *dev = nullptr;
    if (av_hwdevice_ctx_create(&dev, type, node.empty() ? nullptr : node.c_str(), nullptr, 0) < 0) {
        std::printf("  (no %s device: not checked)\n", api);
        return;
    }
    const testmedia::VideoSpec &spec = gpuSpec();
    const std::string two = dir + "/hw_two_lenses.mp4";
    const std::vector<orbiscore::ClipPart> twoLenses{{0, {{two, 0}, {two, 1}}}};
    std::string err;
    orbiscore::FisheyeDemux hw;
    if (!testmedia::writeVideo(two, spec) || !hw.open(twoLenses, dev, err)) {
        std::printf("  (no H.264 encoder or %s H.264 decode: not checked; %s)\n", api, err.c_str());
        av_buffer_unref(&dev);
        return;
    }
    const auto samePairs = [](orbiscore::FisheyeDemux &x, orbiscore::FisheyeDemux &y, int max) {
        orbiscore::Image a0, a1, b0, b1;
        std::string e;
        int pairs = 0;
        bool same = true;
        while (pairs < max && x.readNextPair(a0, a1, nullptr, e)) {
            same = same && y.readNextPair(b0, b1, nullptr, e) && a0.w == b0.w && a0.h == b0.h &&
                   a0.rgb == b0.rgb && a1.w == b1.w && a1.rgb == b1.rgb;
            ++pairs;
        }
        return same ? pairs : -1;
    };
    orbiscore::FisheyeDemux sw;
    CHECK(sw.open(twoLenses, err));
    CHECK(samePairs(hw, sw, spec.frames) == spec.frames);
    CHECK(hw.seekTo(400, err) && sw.seekTo(400, err));
    CHECK(samePairs(hw, sw, 5) == 5);

    // The pictures skipped, on the way to a seek's target or turned down by
    // `want`, don't show up in place of the next one. Many times over: where
    // they do, it's in some of the seeks only.
    std::vector<std::pair<orbiscore::Image, orbiscore::Image>> all(spec.frames);
    CHECK(sw.seekTo(0, err));
    for (auto &[a, b] : all)
        CHECK(sw.readNextPair(a, b, nullptr, err));
    int wrongSeeks = 0;
    int wrongWanted = 0;
    orbiscore::Image a, b;
    for (int i = 0; i < 100; ++i) {
        const int frame = (i * 7 + 3) % spec.frames;
        CHECK(hw.seekTo(int64_t(frame) * 1000 / spec.fps, err));
        CHECK(hw.readNextPair(a, b, nullptr, err));
        wrongSeeks += a.rgb != all[frame].first.rgb || b.rgb != all[frame].second.rgb;
    }
    for (int i = 0; i < 10; ++i) {
        CHECK(hw.seekTo(0, err));
        for (int frame = 0; frame < spec.frames; ++frame) {
            orbiscore::FramePts pts;
            bool taken = false;
            const bool wanted = frame % 3 == 2;
            CHECK(hw.readNextPair(a, b, pts, taken, err,
                                  [&](const orbiscore::FramePts &) { return wanted; }));
            CHECK(taken == wanted);
            wrongWanted +=
                taken && (a.rgb != all[frame].first.rgb || b.rgb != all[frame].second.rgb);
        }
    }
    if (wrongSeeks || wrongWanted)
        std::printf("  wrong pictures: %d of 100 after a seek, %d of 100 after ones not wanted\n",
                    wrongSeeks, wrongWanted);
    CHECK(wrongSeeks == 0 && wrongWanted == 0);

    // One stream, both lenses: one picture copied from the GPU, each lens
    // its half.
    testmedia::VideoSpec side = spec;
    side.streams = 1;
    const std::string proxy = dir + "/hw_side_by_side.mp4";
    CHECK(testmedia::writeVideo(proxy, side));
    const orbiscore::LensRect left{0.0, 0.0, 0.5, 1.0}, right{0.5, 0.0, 0.5, 1.0};
    const std::vector<orbiscore::ClipPart> halves{{0, {{proxy, 0, right}, {proxy, 0, left}}}};
    CHECK(hw.open(halves, dev, err) && sw.open(halves, err));
    CHECK(hw.lensWidth(0) == 128 && samePairs(hw, sw, spec.frames) == spec.frames);

    // MPEG-4 Part 2 has a VA-API decoder on some cards, but no exact one.
    testmedia::VideoSpec mpeg4 = spec;
    mpeg4.h264 = false;
    const std::string other = dir + "/hw_mpeg4.mp4";
    CHECK(testmedia::writeVideo(other, mpeg4));
    err.clear();
    const std::vector<orbiscore::ClipPart> otherLenses{{0, {{other, 0}, {other, 1}}}};
    CHECK(!hw.open(otherLenses, dev, err));
    CHECK(err.find(std::string("no ") + api + " decode for") != std::string::npos);
    // Not a hardware device.
    err.clear();
    CHECK(!hw.open(twoLenses, nullptr, err) && !err.empty());
    av_buffer_unref(&dev);
}

// A recording's parts with a codec header each (Insta360's X4 writes every
// file's own bitrate limits there): read through, and seeked back and forth
// between them, each part's pictures are the ones its file gives alone. Here
// the headers differ in the entropy coding, so a part read with the other's
// comes out broken. With every decoder there is.
void testPartHeaders(const std::string &dir)
{
    std::printf("parts with a codec header each\n");
    testmedia::VideoSpec spec = gpuSpec();
    const std::string one = dir + "/header_high.mp4", two = dir + "/header_baseline.mp4";
    spec.h264Profile = "high";
    bool written = testmedia::writeVideo(one, spec);
    spec.h264Profile = "baseline";
    spec.luma = [](int frame, int x, int y) {
        return static_cast<uint8_t>(200 - ((x * 3 + y * 7 + frame * 5) % 160));
    };
    written = written && testmedia::writeVideo(two, spec);
    if (!written) {
        std::printf("  (no H.264 encoder with profiles: not checked)\n");
        return;
    }
    AVFormatContext *f1 = nullptr, *f2 = nullptr;
    CHECK(avformat_open_input(&f1, one.c_str(), nullptr, nullptr) == 0);
    CHECK(avformat_open_input(&f2, two.c_str(), nullptr, nullptr) == 0);
    if (f1 && f2) {
        const auto diffs = orbiscore::CompareLensStreams(f1->streams[0], f2->streams[0]);
        CHECK(diffs.size() == 1 && diffs[0].field == orbiscore::kCodecHeaderField);
    }
    avformat_close_input(&f1);
    avformat_close_input(&f2);

    using Picture = std::vector<uint8_t>;
    const auto read = [](orbiscore::FisheyeDemux &d, int max) {
        std::vector<Picture> out;
        orbiscore::Image a, b;
        std::string e;
        while (static_cast<int>(out.size()) < 2 * max && d.readNextPair(a, b, nullptr, e)) {
            out.emplace_back(a.rgb.begin(), a.rgb.end());
            out.emplace_back(b.rgb.begin(), b.rgb.end());
        }
        if (!e.empty())
            std::printf("  %s\n", e.c_str());
        CHECK(e.empty());
        return out;
    };
    std::string err;
    std::vector<Picture> want;
    for (const std::string &p : {one, two}) {
        orbiscore::FisheyeDemux alone;
        CHECK(alone.open({{p, 0}, {p, 1}}, err));
        const std::vector<Picture> part = read(alone, spec.frames);
        CHECK(static_cast<int>(part.size()) == 2 * spec.frames);
        want.insert(want.end(), part.begin(), part.end());
    }
    const int64_t partUs = int64_t(spec.frames) * 1000000 / spec.fps;
    const std::vector<orbiscore::ClipPart> parts{{0, {{one, 0}, {one, 1}}},
                                                 {partUs, {{two, 0}, {two, 1}}}};
    AVBufferRef *va = core::sharedVaapiDevice();
    AVBufferRef *vk = core::sharedVulkanDevice();
    const std::pair<const char *, AVBufferRef *> decoders[] = {
        {"software", nullptr}, {"VA-API", va}, {"Vulkan video", vk}};
    for (const auto &[name, device] : decoders) {
        orbiscore::FisheyeDemux d;
        if (!device && std::string(name) != "software") {
            std::printf("  (no %s device: not checked)\n", name);
            continue;
        }
        err.clear();
        if (!(device ? d.open(parts, device, err) : d.open(parts, err))) {
            std::printf("  (%s: not checked; %s)\n", name, err.c_str());
            CHECK(device);
            continue;
        }
        std::printf("  %s\n", name);
        CHECK(read(d, 3 * spec.frames) == want);
        const int n = spec.frames;
        for (const int frame : {n + 12, 3, 2 * n - 3, n - 2, n, 0, n + 1}) {
            CHECK(d.seekTo(int64_t(frame) * 1000 / spec.fps, err));
            const std::vector<Picture> got = read(d, 4);
            const int count = std::min(4, 2 * n - frame);
            CHECK(static_cast<int>(got.size()) == 2 * count &&
                  std::equal(got.begin(), got.end(), want.begin() + 2 * frame));
        }
    }
    av_buffer_unref(&va);
    av_buffer_unref(&vk);
}

// PlanarToSemiPlanar on made-up pictures: every sample where NV12 / P010
// keeps it, odd sizes included; formats or sizes that don't match refused.
void testPlanarToSemiPlanar()
{
    std::printf("  4:2:0 planar pictures interleaved into NV12 / P010\n");
    const auto make = [](AVPixelFormat fmt, int w, int h) {
        AVFrame *f = av_frame_alloc();
        f->format = fmt;
        f->width = w;
        f->height = h;
        if (av_frame_get_buffer(f, 0) < 0)
            av_frame_free(&f);
        return f;
    };
    for (const bool ten : {false, true}) {
        for (const auto &[w, h] : {std::pair{8, 4}, std::pair{7, 5}}) {
            AVFrame *src = make(ten ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P, w, h);
            AVFrame *dst = make(ten ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12, w, h);
            CHECK(src && dst);
            if (!src || !dst)
                return;
            const int cw = (w + 1) / 2, ch = (h + 1) / 2;
            // Sample (plane, x, y)'s value: distinct per plane and place.
            const auto value = [ten](int plane, int x, int y) {
                const int v = 1 + plane * 200 + y * 17 + x * 3;
                return ten ? v % 1024 : v % 256;
            };
            const auto at = [](AVFrame *f, int plane, int x, int y, bool wide) -> uint8_t * {
                return f->data[plane] + static_cast<ptrdiff_t>(y) * f->linesize[plane] +
                       x * (wide ? 2 : 1);
            };
            for (int plane = 0; plane < 3; ++plane)
                for (int y = 0; y < (plane ? ch : h); ++y)
                    for (int x = 0; x < (plane ? cw : w); ++x) {
                        const int v = value(plane, x, y);
                        if (ten) {
                            const uint16_t s = static_cast<uint16_t>(v);
                            std::memcpy(at(src, plane, x, y, true), &s, 2);
                        } else {
                            *at(src, plane, x, y, false) = static_cast<uint8_t>(v);
                        }
                    }
            CHECK(orbiscore::PlanarToSemiPlanar(src, dst));
            const auto got = [&](int plane, int x, int y) {
                if (!ten)
                    return static_cast<int>(*at(dst, plane, x, y, false));
                uint16_t s;
                std::memcpy(&s, at(dst, plane, x, y, true), 2);
                return s & 0x3f ? -1 : s >> 6; // P010: the low six bits zero
            };
            bool same = true;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    same = same && got(0, x, y) == value(0, x, y);
            for (int y = 0; y < ch; ++y)
                for (int x = 0; x < cw; ++x)
                    same = same && got(1, 2 * x, y) == value(1, x, y) &&
                           got(1, 2 * x + 1, y) == value(2, x, y);
            CHECK(same);
            av_frame_free(&src);
            av_frame_free(&dst);
        }
    }
    // Refused: 10-bit into NV12, sizes that differ, a 4:2:2 picture.
    AVFrame *p10 = make(AV_PIX_FMT_YUV420P10, 8, 4);
    AVFrame *nv12 = make(AV_PIX_FMT_NV12, 8, 4);
    AVFrame *nv12Small = make(AV_PIX_FMT_NV12, 6, 4);
    AVFrame *p8 = make(AV_PIX_FMT_YUV420P, 8, 4);
    AVFrame *p422 = make(AV_PIX_FMT_YUV422P, 8, 4);
    CHECK(!orbiscore::PlanarToSemiPlanar(p10, nv12));
    CHECK(!orbiscore::PlanarToSemiPlanar(p8, nv12Small));
    CHECK(!orbiscore::PlanarToSemiPlanar(p422, nv12));
    for (AVFrame *f : {p10, nv12, nv12Small, p8, p422})
        av_frame_free(&f);
}

// VulkanVideoDecoder with each decoder: the Vulkan frames read back hold the
// software decoder's picture, NV12 byte for byte -- for two streams and for
// one with both lenses side by side (one frame handed out twice), after a
// seek too. The processor's needs a Vulkan device only; Vulkan video and
// VA-API need theirs to decode H.264.
void testUploadDecode(const std::string &dir)
{
    using Decode = orbiscore::VulkanVideoDecoder::Decode;
    std::printf("  Vulkan frames from each decoder hold the same picture\n");
    AVBufferRef *vk = core::sharedVulkanDevice();
    if (!vk) {
        std::printf("  (no Vulkan device: not checked)\n");
        return;
    }
    const testmedia::VideoSpec &spec = gpuSpec();
    const std::string two = dir + "/up_two_lenses.mp4";
    testmedia::VideoSpec side = spec;
    side.streams = 1;
    const std::string proxy = dir + "/up_side_by_side.mp4";
    if (!testmedia::writeVideo(two, spec) || !testmedia::writeVideo(proxy, side)) {
        std::printf("  (no H.264 encoder: not checked)\n");
        av_buffer_unref(&vk);
        return;
    }
    // A Vulkan frame copied back to memory, its planes as bytes.
    AVFrame *down = av_frame_alloc();
    const auto planes = [down](const AVFrame *f) {
        std::vector<uint8_t> out;
        av_frame_unref(down);
        if (av_hwframe_transfer_data(down, f, 0) < 0 || down->format != AV_PIX_FMT_NV12)
            return out;
        for (int p = 0; p < 2; ++p)
            for (int y = 0; y < (p ? (down->height + 1) / 2 : down->height); ++y) {
                const uint8_t *r = down->data[p] + static_cast<ptrdiff_t>(y) * down->linesize[p];
                out.insert(out.end(), r, r + down->width);
            }
        return out;
    };
    // Each pair's planes (lens 0, lens 1) to the end, or `max` pairs; empty
    // when the decoder doesn't open.
    AVBufferRef *va = core::sharedVaapiDevice();
    const auto read = [&](const std::vector<orbiscore::ClipPart> &parts, Decode kind,
                          int64_t seekMs, int max, bool &sharedFrame) {
        std::vector<std::vector<uint8_t>> out;
        orbiscore::VulkanVideoDecoder dec;
        std::string err;
        const bool opened =
            kind == Decode::Vulkan ? dec.open(vk, parts, err) : dec.open(vk, parts, err, kind, va);
        if (!opened) {
            std::printf("  (%s decode didn't open: %s)\n",
                        kind == Decode::Vulkan  ? "Vulkan video"
                        : kind == Decode::Vaapi ? "VA-API"
                                                : "the processor's",
                        err.c_str());
            return out;
        }
        CHECK(dec.decode() == kind);
        CHECK(dec.frameFormat() == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
        if (seekMs >= 0)
            CHECK(dec.seekTo(seekMs, err));
        AVFrame *f0 = nullptr, *f1 = nullptr;
        sharedFrame = true;
        while (static_cast<int>(out.size()) < 2 * max && dec.readNextPair(f0, f1, nullptr, err)) {
            sharedFrame = sharedFrame && f0->data[0] == f1->data[0];
            out.push_back(planes(f0));
            out.push_back(planes(f1));
            dec.freeFrame(f0);
            dec.freeFrame(f1);
        }
        CHECK(err.empty());
        return out;
    };
    const std::vector<orbiscore::ClipPart> twoLenses{{0, {{two, 0}, {two, 1}}}};
    const orbiscore::LensRect left{0.0, 0.0, 0.5, 1.0}, right{0.5, 0.0, 0.5, 1.0};
    const std::vector<orbiscore::ClipPart> halves{{0, {{proxy, 0, right}, {proxy, 0, left}}}};
    for (const auto *parts : {&twoLenses, &halves}) {
        const bool oneStream = parts == &halves;
        for (const int64_t seekMs : {int64_t{-1}, int64_t{400}}) {
            const int max = seekMs < 0 ? spec.frames : 5;
            bool shared = false;
            const auto cpu = read(*parts, Decode::Cpu, seekMs, max, shared);
            CHECK(static_cast<int>(cpu.size()) == 2 * max);
            CHECK(shared == oneStream);
            bool filled = !cpu.empty();
            for (const auto &p : cpu)
                filled = filled && !p.empty();
            CHECK(filled);
            for (const Decode kind : {Decode::Vulkan, Decode::Vaapi}) {
                if (kind == Decode::Vaapi && !va)
                    continue;
                const auto other = read(*parts, kind, seekMs, max, shared);
                if (other.empty())
                    continue; // that decoder isn't here
                CHECK(other == cpu);
            }
        }
    }
    // The processor's decode of a codec no GPU decodes exactly is uploaded
    // all the same; VA-API's refuses it, and says it was the decoder.
    testmedia::VideoSpec mpeg4 = spec;
    mpeg4.h264 = false;
    const std::string other = dir + "/up_mpeg4.mp4";
    CHECK(testmedia::writeVideo(other, mpeg4));
    const std::vector<orbiscore::ClipPart> otherLenses{{0, {{other, 0}, {other, 1}}}};
    orbiscore::VulkanVideoDecoder dec;
    std::string err;
    CHECK(dec.open(vk, otherLenses, err, Decode::Cpu));
    if (va) {
        CHECK(!dec.open(vk, otherLenses, err, Decode::Vaapi, va) && !dec.uploadRefused());
        CHECK(err.find("no VA-API decode for") != std::string::npos);
    }
    // No Vulkan device to upload to: refused as such.
    err.clear();
    CHECK(!dec.open(nullptr, twoLenses, err, Decode::Cpu) && dec.uploadRefused() && !err.empty());
    av_buffer_unref(&va);
    av_frame_free(&down);
    av_buffer_unref(&vk);
}

// readNextPair with `want`: the pairs it turns down are read past, their
// times told, the pictures left as they were.
void testWantedPairs(const std::string &a, const std::string &b)
{
    std::printf("  only the pairs wanted are converted\n");
    orbiscore::FisheyeDemux d;
    std::string err;
    CHECK(d.open({{a, 0}, {b, 0}}, err));
    const auto frameAt = [](const orbiscore::FramePts &p) {
        return static_cast<int>(std::lround(p.ms * kFps / 1000.0));
    };
    int asked = 0, taken = 0, last = -1;
    const auto everyThird = [&](const orbiscore::FramePts &p) {
        ++asked;
        return frameAt(p) % 3 == 0;
    };
    orbiscore::Image l0, l1;
    orbiscore::FramePts pts;
    for (int n = 0;; ++n) {
        bool took = true;
        if (!d.readNextPair(l0, l1, pts, took, err, everyThird))
            break;
        CHECK(frameAt(pts) == n);
        CHECK(took == (n % 3 == 0));
        if (took) {
            ++taken;
            last = n;
        }
        // A pair passed over leaves the last one taken.
        CHECK(frameOf(l0, greyA) == last && frameOf(l1, greyB) == last);
    }
    CHECK(err.empty());
    CHECK(asked == kFrames && taken == (kFrames + 2) / 3);
}

// core::openFisheyeDemux: the decoder ORBIS_DECODER names, the next one
// when it can't, and the processor last.
void testOpenOnBestDecoder(const std::string &a, const std::string &b, const std::string &dir)
{
    std::printf("  a clip opens on the first decoder that takes it\n");
    const std::vector<orbiscore::ClipPart> mpeg4{{0, {{a, 0}, {b, 0}}}};
    orbiscore::FisheyeDemux d;
    std::string err;
    core::DecoderChoice used = core::DecoderChoice::Any;

    // Unset (null) or naming one.
    const auto pick = [](const char *choice) {
        if (choice)
            orbiscore::env::set("ORBIS_DECODER", choice);
        else
            orbiscore::env::unset("ORBIS_DECODER");
    };
    // No GPU decodes MPEG-4 Part 2 exactly: the processor's, whatever is asked.
    for (const char *choice : {"cpu", "vulkan", "vaapi", static_cast<const char *>(nullptr)}) {
        pick(choice);
        used = core::DecoderChoice::Any;
        CHECK(core::openFisheyeDemux(d, mpeg4, used, err) && used == core::DecoderChoice::Cpu);
        CHECK(nextPair(d, greyA, greyB) == std::make_pair(0, 0));
    }
    // H.264 opens on the GPU's decoder where there is one.
    const std::string two = dir + "/best_two_lenses.mp4";
    if (testmedia::writeVideo(two, gpuSpec())) {
        const std::vector<orbiscore::ClipPart> h264{{0, {{two, 0}, {two, 1}}}};
        pick(nullptr);
        CHECK(core::openFisheyeDemux(d, h264, used, err));
        std::printf("  (H.264 opened on the %s decoder)\n", core::decoderName(used));
        pick("cpu");
        CHECK(core::openFisheyeDemux(d, h264, used, err) && used == core::DecoderChoice::Cpu);
    }
    // A file that isn't there: no decoder takes it, and it says why.
    err.clear();
    pick(nullptr);
    CHECK(!core::openFisheyeDemux(d, {{0, {{dir + "/missing.mp4", 0}, {b, 0}}}}, used, err));
    CHECK(!err.empty());
    orbiscore::env::unset("ORBIS_DECODER");
}

// StripNalTrailingZeros on hand-made packets, NalLengthSize on hand-made
// parameter sets.
void testNalTrailingZeros()
{
    using Bytes = std::vector<uint8_t>;
    const auto packet = [](const Bytes &b) {
        AVPacket *p = av_packet_alloc();
        if (p && av_new_packet(p, static_cast<int>(b.size())) == 0)
            std::copy(b.begin(), b.end(), p->data);
        return p;
    };
    const auto bytes = [](const AVPacket *p) { return Bytes(p->data, p->data + p->size); };
    const auto paddingZero = [](const AVPacket *p) {
        for (int i = 0; i < AV_INPUT_BUFFER_PADDING_SIZE; ++i)
            if (p->data[p->size + i])
                return false;
        return true;
    };

    // Two units, the first with trailing zeros: shortened and the second moved up.
    AVPacket *p = packet({0, 0, 0, 6, 0x65, 0xaa, 0x01, 0x80, 0, 0, 0, 0, 0, 3, 0x06, 0x05, 0x80});
    CHECK(p && orbiscore::StripNalTrailingZeros(p, 4));
    CHECK(bytes(p) == Bytes({0, 0, 0, 4, 0x65, 0xaa, 0x01, 0x80, 0, 0, 0, 3, 0x06, 0x05, 0x80}));
    CHECK(paddingZero(p));
    av_packet_free(&p);

    // One unit, as cameras write them, with a 2-byte length field: only shortened.
    p = packet({0, 5, 0x41, 0x9a, 0x80, 0, 0});
    CHECK(p && orbiscore::StripNalTrailingZeros(p, 2));
    CHECK(bytes(p) == Bytes({0, 3, 0x41, 0x9a, 0x80}));
    CHECK(paddingZero(p));
    av_packet_free(&p);

    // Nothing to drop, a zero inside a unit, and an emulation prevention byte
    // at the end: unchanged.
    const Bytes clean = {0, 0, 0, 5, 0x65, 0x00, 0x00, 0x03, 0x80, 0, 0, 0, 4, 0x41, 0, 0, 3};
    p = packet(clean);
    CHECK(p && orbiscore::StripNalTrailingZeros(p, 4) && bytes(p) == clean);
    av_packet_free(&p);

    // Length fields that don't add up to the packet: left as it is.
    const Bytes tooLong = {0, 0, 0, 9, 0x65, 0x80, 0, 0};
    p = packet(tooLong);
    CHECK(p && !orbiscore::StripNalTrailingZeros(p, 4) && bytes(p) == tooLong);
    av_packet_free(&p);
    const Bytes cutField = {0, 0, 0, 2, 0x65, 0, 0, 0};
    p = packet(cutField);
    CHECK(p && !orbiscore::StripNalTrailingZeros(p, 4) && bytes(p) == cutField);
    av_packet_free(&p);

    // NalLengthSize: avcC and hvcC give their length size, start codes 0.
    AVCodecParameters *par = avcodec_parameters_alloc();
    const auto withExtradata = [par](AVCodecID codec, const Bytes &b) {
        av_freep(&par->extradata);
        par->codec_id = codec;
        par->extradata =
            static_cast<uint8_t *>(av_mallocz(b.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        std::copy(b.begin(), b.end(), par->extradata);
        par->extradata_size = static_cast<int>(b.size());
        return orbiscore::NalLengthSize(par);
    };
    CHECK(par);
    CHECK(withExtradata(AV_CODEC_ID_H264, {1, 0x64, 0, 0x1f, 0xff, 0xe1, 0}) == 4);
    CHECK(withExtradata(AV_CODEC_ID_H264, {1, 0x64, 0, 0x1f, 0xfd, 0xe1, 0}) == 2);
    CHECK(withExtradata(AV_CODEC_ID_H264, {0, 0, 0, 1, 0x67, 0x64, 0}) == 0);
    Bytes hvcc(23, 0);
    hvcc[0] = 1;
    hvcc[21] = 0x0f;
    CHECK(withExtradata(AV_CODEC_ID_HEVC, hvcc) == 4);
    Bytes startCode(23, 0); // parameter sets behind start codes: 00 00 00 01 40 01 ...
    startCode[3] = 1;
    startCode[4] = 0x40;
    startCode[5] = 0x01;
    CHECK(withExtradata(AV_CODEC_ID_HEVC, startCode) == 0);
    CHECK(withExtradata(AV_CODEC_ID_AV1, {0x81, 0, 0x0c, 0}) == 0);
    avcodec_parameters_free(&par);
    CHECK(orbiscore::NalLengthSize(nullptr) == 0);
}

int main()
{
    const core::SharedVulkanDeviceScope gpuDevice;
    const auto dir = std::filesystem::temp_directory_path() / "orbis_lens_demuxer_test";
    std::filesystem::create_directories(dir);
    const std::string a = (dir / "lens0.mp4").string();
    const std::string b = (dir / "lens1.mp4").string();
    if (!writeLens(a, greyA) || !writeLens(b, greyB)) {
        std::printf("FAIL  couldn't write the test videos\n");
        return 1;
    }
    testPairsInStep(a, b);
    testSeek(a, b);
    testLensOrder(a, b);
    testErrors(a, dir.string());
    testReadErrors(a, b);
    testAllocErrors(a, b, dir.string());
    testFailedSeek(a, b, dir.string());
    testExactTimes(dir.string());
    testSeekAtReportedTimes(dir.string());
    testSideBySide(dir.string());
    testPairPictureBytes(a, b, dir.string());
    testMissingFrames(dir.string());
    testPictureSizeChange(dir.string());
    testPhotoSeries(dir.string());
    testPartCodedUnlike(a, b, dir.string());
    testFrameState();
    testNalTrailingZeros();
    testWantedPairs(a, b);
    testOpenOnBestDecoder(a, b, dir.string());
    testHwDecode(dir.string(), AV_HWDEVICE_TYPE_VAAPI);
    testHwDecode(dir.string(), AV_HWDEVICE_TYPE_VULKAN);
    testPartHeaders(dir.string());
    testPlanarToSemiPlanar();
    testUploadDecode(dir.string());
    if (!g_failures)
        std::filesystem::remove_all(dir);
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures;
}
