// A clip fast-forwarded at the Speed menu's fastest, 16x: output frame k is
// source time 16 k / fps, so it is the 1x export's frame 16 k. The clip is
// written by the test, flat; the export needs a hardware encoder (77,
// skipped, without).

#include "PrivacyBlur.h"
#include "ReframeExportController.h"
#include "RenderJobs.h"
#include "../core/ClipItem.h"
#include "../core/Timeline.h"
#include <ReframeFlatten.h> // exportpipe::hwEncoderAvailable
#include <support/TestMedia.h>
#include <QApplication>
#include <QTemporaryDir>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                 \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                           \
        }                                                                                           \
    } while (0)

constexpr int kW = 320;
constexpr int kH = 160;
constexpr int kFrames = 320; // 12.8 s at 25 fps: 20 frames at 16x

// An export's video as luma planes.
std::vector<std::vector<uint8_t>> decodeLuma(const QString &path)
{
    std::vector<std::vector<uint8_t>> out;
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
    auto drain = [&] {
        while (avcodec_receive_frame(vc, f) >= 0) {
            std::vector<uint8_t> y(size_t(f->width) * f->height);
            for (int r = 0; r < f->height; ++r)
                std::copy_n(f->data[0] + r * f->linesize[0], f->width, y.data() + r * f->width);
            out.push_back(std::move(y));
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

double psnr(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    if (a.size() != b.size() || a.empty())
        return 0.0;
    double mse = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        mse += (double(a[i]) - b[i]) * (double(a[i]) - b[i]);
    mse /= double(a.size());
    return mse <= 0.0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

bool exportAt(const QString &clip, double speed, const QString &out)
{
    Timeline tl;
    const int id = tl.insertClip(0, clip, kFrames * 40, 25.0, kW, kH, 0, true);
    tl.setClipSpeed(id, speed);
    const PrivacyBlur privacy;
    ReframeExportController::Request req;
    req.fps = 25.0;
    req.outWidth = kW;
    req.outHeight = kH;
    req.h265 = false;
    req.bitrateKbps = 20000;
    req.clips.push_back(renderjobs::clipJob(tl.clipAt(0), tl, privacy));
    req.mix = renderjobs::mixClips(tl);
    req.insets = renderjobs::insetJobs(tl, kW, kH, privacy);
    req.outPath = out;
    ReframeExportController ctl;
    bool ok = false;
    QObject::connect(&ctl, &ReframeExportController::finished,
                     [&](bool k, const QString &msg, const QString &, const QString &) {
                         ok = k;
                         if (!k)
                             std::fprintf(stderr, "export failed: %s\n", qPrintable(msg));
                     });
    ctl.run(req);
    return ok;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    if (!exportpipe::hwEncoderAvailable()) {
        std::printf("speed_export_test: no hardware encoder, skipped\n");
        return 77;
    }
    QTemporaryDir tmp;
    CHECK(tmp.isValid());

    // Frame f: the left half's luma counts f in steps of 3 (60 a lap), the
    // right half's the laps, so every frame differs from its neighbours.
    const QString clip = tmp.path() + QStringLiteral("/clip.mp4");
    testmedia::VideoSpec spec;
    spec.width = kW;
    spec.height = kH;
    spec.frames = kFrames;
    spec.luma = [](int f, int x, int) {
        return uint8_t(x < kW / 2 ? 40 + 3 * (f % 60) : 40 + 20 * (f / 60));
    };
    CHECK(testmedia::writeVideo(clip.toStdString(), spec));
    CHECK(ClipItem::kMaxSpeed == 16.0);

    const QString one = tmp.path() + QStringLiteral("/1x.mp4");
    const QString fast = tmp.path() + QStringLiteral("/16x.mp4");
    CHECK(exportAt(clip, 1.0, one));
    CHECK(exportAt(clip, 16.0, fast));
    const auto d1 = decodeLuma(one), d16 = decodeLuma(fast);
    double worst = 99.0, next = 0.0;
    for (size_t k = 0; k < d16.size() && 16 * k + 1 < d1.size(); ++k) {
        worst = std::min(worst, psnr(d16[k], d1[16 * k]));
        next = std::max(next, psnr(d16[k], d1[16 * k + 1]));
    }
    std::printf("speed_export_test: 16x: %zu frames (1x: %zu), frame k = 1x frame 16 k at >= "
                "%.1f dB (16 k + 1: <= %.1f dB)\n",
                d16.size(), d1.size(), worst, next);
    CHECK(d1.size() == kFrames);
    CHECK(d16.size() == kFrames / 16);
    CHECK(worst >= 40.0);
    CHECK(next < worst - 3.0);

    std::printf(g_failures ? "speed_export_test: %d FAILED\n" : "speed_export_test: all passed\n",
                g_failures);
    return g_failures;
}
