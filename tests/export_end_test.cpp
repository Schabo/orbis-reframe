// A 360 clip's span on the timeline is filled in the export, never cut
// short: every later picture, overlay and sound is placed by the frames
// written. A file that ends within its last frame's own time -- a 25 fps
// take into 60 fps, where the conform's nearest-frame rule comes a frame
// short at the end -- holds its last picture; one that ends well before the
// clip does (replaced by a shorter file) fails the export, naming it. Both
// reader paths: the all-GPU one (where the GPU is) and the equirect one (an
// output width that isn't a multiple of 4).
//
// And its start: an in-point between two frames, or a split there, shows each
// source frame once, from the one nearest the in-point; with the privacy blur,
// none from before its plates were looked for. And the cuts: each clip shows
// its own frames only, all of them.
//
// And a GPU decoder that fails part-way: the export goes on on the processor,
// every frame shown once, also where that means going over to the equirect
// path in the middle of the clip. Needs a hardware encoder (77, skipped,
// without).

#include "PrivacyBlur.h"
#include "ReframeExportController.h"
#include "RenderJobs.h"
#include "../core/Timeline.h"
#include "VulkanHwDevice.h" // core::SharedVulkanDeviceScope
#include <NativeStitchSource.h>
#include <ProbeClip.h>
#include <ReframeFlatten.h> // exportpipe::hwEncoderAvailable
#include <support/FfmpegFaults.h>
#include <support/TestMedia.h>
#include <support/TestTrailer.h>
#include <QApplication>
#include <QTemporaryDir>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

constexpr int kFps = 25;

// A lens's file: an MP4 under the camera's name. Frame f is a flat picture of
// luma 40 + 3 f, so the brightness of an exported frame tells which it shows.
bool writeLens(const std::string &path, int frames, int fps, int fpsDen)
{
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    spec.fps = fps;
    spec.fpsDen = fpsDen;
    spec.frames = frames;
    spec.luma = [](int f, int, int) { return uint8_t(40 + 3 * f); };
    spec.h264 = true; // for the GPU's decoder, which the all-GPU path needs
    if (!testmedia::writeVideo(path + ".mp4", spec)) {
        spec.h264 = false;
        if (!testmedia::writeVideo(path + ".mp4", spec))
            return false;
    }
    std::filesystem::rename(path + ".mp4", path);
    return true;
}

// A ONE X2 take (the smallest a reader takes as a 360 clip): lens 0 with a
// cut-down trailer, lens 1 a frame shorter, as the camera writes them.
std::string writeTake(const std::filesystem::path &dir, int fps = kFps, int fpsDen = 1)
{
    std::filesystem::create_directories(dir);
    const std::string lead = (dir / "VID_20250816_103807_00_001.insv").string();
    const std::string second = (dir / "VID_20250816_103807_10_001.insv").string();
    CHECK(writeLens(lead, 50, fps, fpsDen));
    CHECK(writeLens(second, 49, fps, fpsDen));
    testtrailer::Bytes meta;
    meta.pbString(1, "IXSE0000000001").pbString(2, "Insta360 ONE X2").pbString(3, "v1.0.92_build1");
    meta.pbVarint(24, 4407);
    meta.pbDouble(25, 36.94);
    testtrailer::Bytes crop;
    crop.pbVarint(1, 3040).pbVarint(2, 3040).pbVarint(3, 2880).pbVarint(4, 2880);
    meta.pbBytes(27, crop.b);
    meta.pbString(54, "2_1.728590_2322.610_2322.410_1528.430_1521.450_0.799_-0.157_178.977_"
                      "0_0_0_0.2279_-0.1489_-0.9684_-0.0019_0.0012_6080_3040_41_"
                      "1.728590_2318.480_2318.720_4554.650_1542.810_-0.848_-0.368_1.421_"
                      "0.0002_-0.0019_-0.0211_0.2436_-0.2279_-0.8443_0.0013_-0.0004_6080_3040_"
                      "41_199680");
    const std::vector<uint8_t> trailer = testtrailer::insvTrailer({{0x101, meta.b}}, false);
    std::ofstream(lead, std::ios::binary | std::ios::app)
        .write(reinterpret_cast<const char *>(trailer.data()), std::streamsize(trailer.size()));
    return lead;
}

int64_t videoFrames(const QString &path)
{
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.toLocal8Bit().constData(), nullptr, nullptr) < 0)
        return -1;
    avformat_find_stream_info(fmt, nullptr);
    const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    AVPacket *pkt = av_packet_alloc();
    int64_t n = 0;
    while (av_read_frame(fmt, pkt) >= 0) {
        n += pkt->stream_index == vs;
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return n;
}

// The mean luma of each frame's middle.
std::vector<double> frameLumas(const QString &path)
{
    std::vector<double> out;
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.toLocal8Bit().constData(), nullptr, nullptr) < 0)
        return out;
    avformat_find_stream_info(fmt, nullptr);
    const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVCodec *codec = avcodec_find_decoder(fmt->streams[vs]->codecpar->codec_id);
    AVCodecContext *vc = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(vc, fmt->streams[vs]->codecpar);
    avcodec_open2(vc, codec, nullptr);
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    const auto drain = [&] {
        while (avcodec_receive_frame(vc, f) >= 0) {
            const int x0 = f->width / 4, x1 = f->width * 3 / 4;
            const int y0 = f->height / 4, y1 = f->height * 3 / 4;
            double sum = 0.0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                    sum += f->data[0][y * f->linesize[0] + x];
            out.push_back(sum / (double(x1 - x0) * (y1 - y0)));
            av_frame_unref(f);
        }
    };
    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == vs) {
            avcodec_send_packet(vc, pkt);
            drain();
        }
        av_packet_unref(pkt);
    }
    avcodec_send_packet(vc, nullptr);
    drain();
    av_frame_free(&f);
    av_packet_free(&pkt);
    avcodec_free_context(&vc);
    avformat_close_input(&fmt);
    return out;
}

struct Result {
    bool ok = false;
    QString message;
    int64_t frames = -1;
};

// `tl` exported at `fps`, `width` x 160: all of it, or [fromMs, toMs).
// `blur`: with the privacy blur on, without a plate anywhere.
Result exportTimeline(const Timeline &tl, double fps, int width, const QString &out,
                      qint64 fromMs = 0, qint64 toMs = 0, bool blur = false,
                      std::optional<qint64> blurFromMs = std::nullopt)
{
    const PrivacyBlur privacy;
    ReframeExportController::Request req;
    req.fps = fps;
    req.outWidth = width;
    req.outHeight = 160;
    req.stitchWidth = 256;
    req.h265 = false;
    req.bitrateKbps = 4000;
    for (int i = 0; i < tl.count(); ++i) {
        req.clips.push_back(renderjobs::clipJob(tl.clipAt(i), tl, privacy));
        if (blur) {
            req.clips.back().blur = [](int64_t, std::vector<orbiscore::BlurQuad> &) { };
            req.clips.back().blurFromMs = blurFromMs;
        }
    }
    req.outPath = out;
    req.fromMs = fromMs;
    req.toMs = toMs;
    ReframeExportController ctl;
    Result r;
    QObject::connect(&ctl, &ReframeExportController::finished,
                     [&](bool ok, const QString &msg, const QString &, const QString &) {
                         r.ok = ok;
                         r.message = msg;
                     });
    ctl.run(req);
    if (r.ok)
        r.frames = videoFrames(out);
    return r;
}

// The take alone on the timeline, `timelineMs` long (its file's length or
// more).
Result exportTake(const std::string &take, qint64 timelineMs, double fps, int width,
                  const QString &out, qint64 fromMs = 0, qint64 toMs = 0)
{
    Timeline tl;
    tl.insertClip(0, QString::fromStdString(take), timelineMs, kFps, 128, 64);
    return exportTimeline(tl, fps, width, out, fromMs, toMs);
}

// The source frame each output frame shows, for the take cut into `parts`
// (in and out, ms, as a saved project has them) one after the other, at the
// take's own rate. `lumas`: the whole take's export, frame by frame.
std::vector<int> shownFrames(const std::string &take, const std::vector<double> &lumas,
                             const std::vector<std::pair<qint64, qint64>> &parts, int width,
                             const QString &out, bool blur = false,
                             std::optional<qint64> blurFromMs = std::nullopt, double fps = kFps)
{
    Timeline tl;
    for (const auto &[in, end] : parts) {
        const int id = tl.insertClip(tl.count(), QString::fromStdString(take),
                                     std::llround(49000.0 / fps), fps, 128, 64);
        tl.setClipTrims(id, in, end);
    }
    CHECK(exportTimeline(tl, fps, width, out, 0, 0, blur, blurFromMs).ok);
    std::vector<int> shown;
    for (const double l : frameLumas(out)) {
        const auto closest = std::min_element(lumas.begin(), lumas.end(), [l](double a, double b) {
            return std::abs(a - l) < std::abs(b - l);
        });
        shown.push_back(int(closest - lumas.begin()));
    }
    return shown;
}

// `count` frames from `first` on, each once.
std::vector<int> run(int first, int count)
{
    std::vector<int> r;
    for (int i = 0; i < count; ++i)
        r.push_back(first + i);
    return r;
}

// The frames a clip `ms` long has at `fps` (the export's plan: those whose
// time, rounded to the ms, is before its end).
int64_t planned(int64_t ms, double fps)
{
    int64_t k = 0;
    while (std::llround(k * 1000.0 / fps) < ms)
        ++k;
    return k;
}

// The take exported with the GPU's decoder failing in its middle. `upload`:
// whether the processor's pictures can go into the graphics memory (the
// all-GPU path stays), or not (on from there with equirects).
void testDecoderFailure(const std::string &take, qint64 durationMs, const QString &out)
{
    using ffmpegfaults::Call;
    ffmpegfaults::reset();
    CHECK(exportTake(take, durationMs, kFps, 320, out).ok);
    const std::vector<double> lumas = frameLumas(out);
    // The buffers an export asks for by itself: the ones after them are the
    // upload's.
    int own = 0;
    for (;; ++own) {
        ffmpegfaults::arm(Call::FrameBuffer, own, AVERROR(ENOMEM), -1);
        if (exportTake(take, durationMs, kFps, 320, out).ok || own == 20)
            break;
    }
    for (const bool upload : {true, false}) {
        ffmpegfaults::reset();
        if (!upload)
            ffmpegfaults::arm(Call::FrameBuffer, own, AVERROR(ENOMEM), -1);
        ffmpegfaults::arm(Call::SendPacket, 60, AVERROR(ENOMEM)); // both lenses': frame 28 or so
        const std::vector<int> shown = shownFrames(take, lumas, {{0, durationMs}}, 320, out);
        CHECK(ffmpegfaults::failed(Call::SendPacket) == 1);
        CHECK((ffmpegfaults::failed(Call::FrameBuffer) > 0) == !upload);
        ffmpegfaults::reset();
        std::printf("export_end_test: the GPU's decoder failed part-way (%s): %d frames\n",
                    upload ? "on with uploads" : "on with equirects", int(shown.size()));
        CHECK(shown == run(0, 49));
    }
}

} // namespace

int main(int argc, char **argv)
{
    // First, so that the GPU device goes as main ends (VulkanHwDevice.h).
    core::SharedVulkanDeviceScope gpuDevice;
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    if (!exportpipe::hwEncoderAvailable()) {
        std::printf("export_end_test: no hardware encoder, skipped\n");
        return 77;
    }
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const std::string take = writeTake(tmp.path().toStdString());
    const std::string ntscTake = writeTake(tmp.path().toStdString() + "/ntsc", 30000, 1001);
    stitch::ClipProbe probe;
    std::string err;
    CHECK(stitch::ProbeClip(take, probe, err));
    // 49 pairs at 25 fps: the last at 1920 ms, shown until 1960.
    CHECK(probe.duration_ms == 1960);

    bool gpuDecodes = false;
    {
        stitch::NativeStitchSource s;
        stitch::PreviewStitchConfig sc;
        sc.width = 256;
        sc.height = 128;
        CHECK(s.Open(take, sc));
        std::printf("export_end_test: the all-GPU path %s here\n",
                    s.GpuReframeAvailable() ? "runs" : "doesn't run");
        gpuDecodes = s.GpuReframeAvailable() && !s.DecodesOnCpu();
    }
    if (gpuDecodes)
        testDecoderFailure(take, probe.duration_ms, tmp.path() + QStringLiteral("/failed.mp4"));
    for (const int width : {320, 322}) {
        const QString out = tmp.path() + QStringLiteral("/out%1.mp4").arg(width);
        // Into 60 fps the conform comes a frame short (1950 ms is past the
        // last frame's half): that frame holds the last picture.
        const Result held = exportTake(take, probe.duration_ms, 60.0, width, out);
        std::printf("export_end_test: %d px wide: %lld frames of %lld\n", width,
                    static_cast<long long>(held.frames),
                    static_cast<long long>(planned(probe.duration_ms, 60.0)));
        CHECK(held.ok);
        CHECK(held.frames == planned(probe.duration_ms, 60.0));
        // A timeline clip a second longer than its file: the export fails,
        // and says how short the file came.
        const Result shorter = exportTake(take, probe.duration_ms + 1000, 60.0, width, out);
        std::printf("export_end_test: a clip past its file's end: %s\n",
                    qPrintable(shorter.message));
        CHECK(!shorter.ok);
        CHECK(shorter.message.contains(QStringLiteral("ended")) &&
              shorter.message.contains(
                  QStringLiteral("of %1 frames").arg(planned(probe.duration_ms + 1000, 60.0))));

        // A part of the timeline: held and failed the same way where it
        // reaches the clip's end. One ending before the file does isn't the
        // file ending early, on a clip past its file's end too.
        const Result tail =
            exportTake(take, probe.duration_ms, 60.0, width, out, 500, probe.duration_ms);
        CHECK(tail.ok);
        CHECK(tail.frames == planned(probe.duration_ms, 60.0) - planned(500, 60.0));
        const Result tailShort = exportTake(take, probe.duration_ms + 1000, 60.0, width, out, 500,
                                            probe.duration_ms + 1000);
        CHECK(!tailShort.ok);
        CHECK(tailShort.message.contains(
            QStringLiteral("of %1 frames").arg(planned(probe.duration_ms + 1000, 60.0))));
        const Result head = exportTake(take, probe.duration_ms + 1000, 60.0, width, out, 0, 1000);
        std::printf("export_end_test: the first second of a clip past its file's end: %s\n",
                    head.ok ? "exported" : qPrintable(head.message));
        CHECK(head.ok);
        CHECK(head.frames == planned(1000, 60.0));

        // The start. Frame f is at 40 f ms.
        CHECK(exportTake(take, probe.duration_ms, kFps, width, out).ok);
        const std::vector<double> lumas = frameLumas(out);
        CHECK(lumas.size() == 49);
        for (size_t i = 1; i < lumas.size(); ++i)
            CHECK(lumas[i] > lumas[i - 1] + 1.0); // told apart
        const auto shown = [&](const std::vector<std::pair<qint64, qint64>> &parts,
                               bool blur = false) {
            return shownFrames(take, lumas, parts, width, out, blur);
        };
        CHECK(shown({{400, 800}}) == run(10, 10)); // on a frame
        CHECK(shown({{404, 804}}) == run(10, 10)); // just after one: that one, once
        CHECK(shown({{424, 824}}) == run(11, 10)); // nearer to the next
        CHECK(shown({{400, 800}, {800, 1200}}) == run(10, 20));
        CHECK(shown({{404, 804}, {804, 1204}}) == run(10, 20)); // none skipped at the split
        // The privacy blur's plates are looked for from the in-point on: the
        // frame before it isn't shown.
        const std::vector<int> blurred = shown({{404, 804}}, true);
        CHECK(blurred.size() == 10 && blurred[0] == 11);
        CHECK(shown({{400, 800}}, true) == run(10, 10));
        // Unless they were looked for a frame earlier.
        CHECK(shownFrames(take, lumas, {{404, 804}}, width, out, true, 364) == run(10, 10));

        // Cuts at 29.97 fps, where a frame's time isn't a whole ms and the
        // clips' starts drift off the output's frames: each clip still shows
        // its own frames, none from its out-point on and none missing.
        constexpr double kNtsc = 30000.0 / 1001.0;
        Timeline whole;
        whole.insertClip(0, QString::fromStdString(ntscTake), 1635, kNtsc, 128, 64);
        CHECK(exportTimeline(whole, kNtsc, width, out).ok);
        const std::vector<double> ntscLumas = frameLumas(out);
        CHECK(ntscLumas.size() == 49);
        const auto frameMs = [](int f) { return qint64(std::llround(f * 1000.0 / kNtsc)); };
        std::vector<std::pair<qint64, qint64>> cuts;
        std::vector<int> want;
        for (const auto &[from, to] : std::vector<std::pair<int, int>>{
                 {1, 9}, {4, 13}, {13, 20}, {20, 27}, {7, 16}, {31, 39}, {2, 12}, {28, 41}}) {
            cuts.emplace_back(frameMs(from), frameMs(to));
            const std::vector<int> frames = run(from, to - from);
            want.insert(want.end(), frames.begin(), frames.end());
        }
        CHECK(shownFrames(ntscTake, ntscLumas, cuts, width, out, false, std::nullopt, kNtsc) ==
              want);
    }

    std::printf(g_failures ? "export_end_test: %d FAILED\n" : "export_end_test: all passed\n",
                g_failures);
    return g_failures;
}
