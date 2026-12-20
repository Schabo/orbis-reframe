// A 360 clip's span on the timeline is filled in the export, never cut
// short: every later picture, overlay and sound is placed by the frames
// written. A file that ends within its last frame's own time -- a 25 fps
// take into 60 fps, where the conform's nearest-frame rule comes a frame
// short at the end -- holds its last picture; one that ends well before the
// clip does (replaced by a shorter file) fails the export, naming it. Both
// reader paths: the all-GPU one (where the GPU is) and the equirect one (an
// output width that isn't a multiple of 4). Needs a hardware encoder (77,
// skipped, without).

#include "PrivacyBlur.h"
#include "ReframeExportController.h"
#include "RenderJobs.h"
#include "../core/Timeline.h"
#include "VulkanHwDevice.h" // core::SharedVulkanDeviceScope
#include <NativeStitchSource.h>
#include <ProbeClip.h>
#include <ReframeFlatten.h> // exportpipe::hwEncoderAvailable
#include <support/TestMedia.h>
#include <support/TestTrailer.h>
#include <QApplication>
#include <QTemporaryDir>
extern "C" {
#include <libavformat/avformat.h>
}
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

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

// A lens's file: an MP4 under the camera's name.
bool writeLens(const std::string &path, int frames)
{
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    spec.fps = kFps;
    spec.frames = frames;
    spec.luma = [](int f, int x, int) { return uint8_t(40 + (3 * f + x) % 180); };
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
std::string writeTake(const std::filesystem::path &dir)
{
    const std::string lead = (dir / "VID_20250816_103807_00_001.insv").string();
    const std::string second = (dir / "VID_20250816_103807_10_001.insv").string();
    CHECK(writeLens(lead, 50));
    CHECK(writeLens(second, 49));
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

struct Result {
    bool ok = false;
    QString message;
    int64_t frames = -1;
};

// The take alone on the timeline, `timelineMs` long (its file's length or
// more), exported at `fps`, `width` x 160: all of it, or [fromMs, toMs).
Result exportTake(const std::string &take, qint64 timelineMs, double fps, int width,
                  const QString &out, qint64 fromMs = 0, qint64 toMs = 0)
{
    Timeline tl;
    tl.insertClip(0, QString::fromStdString(take), timelineMs, kFps, 128, 64);
    const PrivacyBlur privacy;
    ReframeExportController::Request req;
    req.fps = fps;
    req.outWidth = width;
    req.outHeight = 160;
    req.stitchWidth = 256;
    req.h265 = false;
    req.bitrateKbps = 4000;
    req.clips.push_back(renderjobs::clipJob(tl.clipAt(0), tl, privacy));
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

// The frames a clip `ms` long has at `fps` (the export's plan: those whose
// time, rounded to the ms, is before its end).
int64_t planned(int64_t ms, double fps)
{
    int64_t k = 0;
    while (std::llround(k * 1000.0 / fps) < ms)
        ++k;
    return k;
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
    stitch::ClipProbe probe;
    std::string err;
    CHECK(stitch::ProbeClip(take, probe, err));
    // 49 pairs at 25 fps: the last at 1920 ms, shown until 1960.
    CHECK(probe.duration_ms == 1960);

    {
        stitch::NativeStitchSource s;
        stitch::PreviewStitchConfig sc;
        sc.width = 256;
        sc.height = 128;
        CHECK(s.Open(take, sc));
        std::printf("export_end_test: the all-GPU path %s here\n",
                    s.GpuReframeAvailable() ? "runs" : "doesn't run");
    }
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
    }

    std::printf(g_failures ? "export_end_test: %d FAILED\n" : "export_end_test: all passed\n",
                g_failures);
    return g_failures;
}
