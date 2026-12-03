// ReframeExportController's window (Request::fromMs / toMs, the part picked
// on the timeline): a part of the timeline -- a clip's span, a stretch
// starting inside one clip and ending inside the next, one starting inside a
// crossfade (either side of its cut), one starting inside an overlay --
// comes out as the same frames and sound as that part of the whole
// timeline's export.
//
// Footage the test writes itself: two flat clips whose frames carry their
// frame number in their brightness, a tone on an audio track, and a
// picture-in-picture clip with a gradient of its own.
//
// Standalone; the exit code is the failure count, 77 (skipped) without a
// hardware encoder.

#include "PrivacyBlur.h"
#include "ReframeExportController.h"
#include "RenderJobs.h"
#include "../core/ClipItem.h"
#include "../core/Timeline.h"
#include "../core/Transition.h"
#include "../core/TrackClip.h"

#include <ReframeFlatten.h> // exportpipe::hwEncoderAvailable
#include <support/TestMedia.h>

#include <QApplication>
#include <QTemporaryDir>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
}

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <utility>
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
constexpr double kFps = 25.0;

// An export's video as luma planes, and its sound as mono at 48 kHz.
struct Decoded {
    std::vector<std::vector<uint8_t>> frames;
    std::vector<float> audio;
};

Decoded decode(const QString &path)
{
    Decoded out;
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.toLocal8Bit().constData(), nullptr, nullptr) < 0)
        return out;
    avformat_find_stream_info(fmt, nullptr);
    const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int as = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    auto openCodec = [&](int s) -> AVCodecContext * {
        if (s < 0)
            return nullptr;
        const AVCodec *codec = avcodec_find_decoder(fmt->streams[s]->codecpar->codec_id);
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(ctx, fmt->streams[s]->codecpar);
        avcodec_open2(ctx, codec, nullptr);
        return ctx;
    };
    AVCodecContext *vc = openCodec(vs);
    AVCodecContext *ac = openCodec(as);
    SwrContext *swr = nullptr;
    if (ac) {
        AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
        swr_alloc_set_opts2(&swr, &mono, AV_SAMPLE_FMT_FLT, 48000, &ac->ch_layout,
                            ac->sample_fmt, ac->sample_rate, 0, nullptr);
        swr_init(swr);
    }
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    auto drain = [&](AVCodecContext *ctx, bool video) {
        while (avcodec_receive_frame(ctx, f) >= 0) {
            if (video) {
                std::vector<uint8_t> y(size_t(f->width) * f->height);
                for (int r = 0; r < f->height; ++r)
                    std::copy_n(f->data[0] + r * f->linesize[0], f->width, y.data() + r * f->width);
                out.frames.push_back(std::move(y));
            } else {
                const int cap = swr_get_out_samples(swr, f->nb_samples);
                std::vector<float> buf(size_t(std::max(cap, 0)));
                uint8_t *dst = reinterpret_cast<uint8_t *>(buf.data());
                const int got = swr_convert(swr, &dst, cap,
                                            const_cast<const uint8_t **>(f->extended_data),
                                            f->nb_samples);
                out.audio.insert(out.audio.end(), buf.begin(), buf.begin() + std::max(got, 0));
            }
            av_frame_unref(f);
        }
    };
    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == vs && vc) {
            avcodec_send_packet(vc, pkt);
            drain(vc, true);
        } else if (pkt->stream_index == as && ac) {
            avcodec_send_packet(ac, pkt);
            drain(ac, false);
        }
        av_packet_unref(pkt);
    }
    if (vc) {
        avcodec_send_packet(vc, nullptr);
        drain(vc, true);
    }
    if (ac) {
        avcodec_send_packet(ac, nullptr);
        drain(ac, false);
    }
    av_frame_free(&f);
    av_packet_free(&pkt);
    swr_free(&swr);
    avcodec_free_context(&vc);
    avcodec_free_context(&ac);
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

bool runExport(const ReframeExportController::Request &req)
{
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

ReframeExportController::Request requestFor(const Timeline &tl, const PrivacyBlur &privacy)
{
    ReframeExportController::Request req;
    req.fps = kFps;
    req.outWidth = kW;
    req.outHeight = kH;
    req.h265 = false;
    req.bitrateKbps = 20000;
    for (int i = 0; i < tl.count(); ++i)
        req.clips.push_back(renderjobs::clipJob(tl.clipAt(i), tl, privacy));
    req.mix = renderjobs::mixClips(tl);
    req.insets = renderjobs::insetJobs(tl, kW, kH, privacy);
    return req;
}

// Exports `tl` whole, then each clip's span and `extra` on their own, and
// checks each part against its frames in the whole: as alike as an encoder
// started afresh allows (`minPsnr`), unlike the frames either side, and with
// the sound of its stretch of the whole.
void checkWindows(const Timeline &tl, const QString &dir, const char *what, double minPsnr,
                  const std::vector<std::pair<qint64, qint64>> &extra = {})
{
    const PrivacyBlur privacy;
    ReframeExportController::Request req = requestFor(tl, privacy);
    req.outPath = dir + QStringLiteral("/%1-whole.mp4").arg(QLatin1String(what));
    CHECK(runExport(req));
    const Decoded whole = decode(req.outPath);
    std::printf("  %s whole: %zu frames, %.3f s of sound\n", what, whole.frames.size(),
                whole.audio.size() / 48000.0);

    // Each clip's span, then from halfway into the first clip to halfway
    // into the second, across the cut.
    std::vector<std::pair<qint64, qint64>> windows;
    qint64 endMs = 0;
    for (int i = 0; i < tl.count(); ++i) {
        windows.emplace_back(endMs, endMs + tl.clipAt(i).timelineDurationMs());
        endMs = windows.back().second;
    }
    if (windows.size() >= 2)
        windows.emplace_back((windows[0].first + windows[0].second) / 2,
                             (windows[1].first + windows[1].second) / 2);
    windows.insert(windows.end(), extra.begin(), extra.end());
    for (int i = 0; i < int(windows.size()); ++i) {
        const qint64 atMs = windows[size_t(i)].first;
        const qint64 spanMs = windows[size_t(i)].second - atMs;
        req.fromMs = atMs;
        req.toMs = atMs + spanMs;
        req.outPath = dir + QStringLiteral("/%1-part%2.mp4").arg(QLatin1String(what)).arg(i + 1);
        CHECK(runExport(req));
        const Decoded part = decode(req.outPath);
        const size_t first = size_t(std::llround(atMs * kFps / 1000.0));
        const size_t want = size_t(std::llround(spanMs * kFps / 1000.0));
        CHECK(part.frames.size() == want);
        double worst = 99.0, shifted = 0.0;
        int compared = 0;
        for (size_t k = 0; k < part.frames.size() && first + k < whole.frames.size(); ++k) {
            worst = std::min(worst, psnr(part.frames[k], whole.frames[first + k]));
            const size_t other = k + 1 < part.frames.size() ? first + k + 1 : first + k - 1;
            if (other < whole.frames.size())
                shifted = std::max(shifted, psnr(part.frames[k], whole.frames[other]));
            ++compared;
        }
        std::printf("  %s part %d: %zu frames from frame %zu, PSNR >= %.1f dB (a frame off: "
                    "<= %.1f dB)\n",
                    what, i + 1, part.frames.size(), first, worst, shifted);
        CHECK(compared == int(want));
        CHECK(worst >= minPsnr);
        CHECK(shifted < worst - 5.0);

        // The sound: as long as the span, and the whole's from the span's
        // start (an AAC encoder's priming aside: the edges are left out).
        const size_t from = size_t(std::llround(first * 48000.0 / kFps));
        CHECK(std::abs(double(part.audio.size()) - spanMs * 48.0) < 1024 + 1);
        if (!whole.audio.empty()) {
            double num = 0, den1 = 0, den2 = 0;
            for (size_t s = 4800; s + 4800 < part.audio.size() && from + s < whole.audio.size();
                 ++s) {
                const double a = part.audio[s], b = whole.audio[from + s];
                num += a * b;
                den1 += a * a;
                den2 += b * b;
            }
            const double corr = den1 > 0 && den2 > 0 ? num / std::sqrt(den1 * den2) : 0.0;
            std::printf("  %s part %d sound: %.3f s, correlation with the whole's %.4f\n", what,
                        i + 1, part.audio.size() / 48000.0, corr);
            CHECK(corr > 0.99);
        }
    }
}

void testFlatClips(const QString &dir)
{
    // Frame f of clip c: a flat picture of luma 40 + 3 f (+ 60 for clip 2),
    // so a frame from the wrong place or clip shows.
    const QString a = dir + QStringLiteral("/a.mp4"), b = dir + QStringLiteral("/b.mp4");
    for (int c = 0; c < 2; ++c) {
        testmedia::VideoSpec spec;
        spec.width = kW;
        spec.height = kH;
        spec.fps = 25;
        spec.frames = 50;
        spec.luma = [c](int frame, int, int) { return uint8_t(40 + 3 * frame + 60 * c); };
        CHECK(testmedia::writeVideo((c ? b : a).toStdString(), spec));
    }
    const QString tone = dir + QStringLiteral("/tone.wav");
    testmedia::writeWav(tone.toStdString(), 48000 * 4, [](int i) {
        // A falling pitch: no stretch of it matches another.
        const double t = i / 48000.0;
        return 0.4 * std::sin(2 * std::numbers::pi * (880.0 - 100.0 * t) * t);
    });

    Timeline tl;
    const int ia = tl.insertClip(0, a, 2000, 25.0, kW, kH, 0, true);
    const int ib = tl.insertClip(1, b, 2000, 25.0, kW, kH, 0, true);
    tl.setClipTrimIn(ia, 400); // frames 10..49 of a, 0..39 of b: 1.6 s each
    tl.setClipTrimOut(ib, 1600);
    const int track = tl.addTrack(Track::Kind::Audio);
    CHECK(tl.addAudioClip(track, tone, 4000, 0) > 0);
    checkWindows(tl, dir, "flat", 40.0);
}

// Footage for testFlatClips' clips: `path`, 2 s at 25 fps, frame f a flat
// picture of luma 40 + 3 f + `offset`.
void writeNumbered(const QString &path, int offset)
{
    testmedia::VideoSpec spec;
    spec.width = kW;
    spec.height = kH;
    spec.fps = 25;
    spec.frames = 50;
    spec.luma = [offset](int frame, int, int) { return uint8_t(40 + 3 * frame + offset); };
    CHECK(testmedia::writeVideo(path.toStdString(), spec));
}

void testTransitionAndOverlay(const QString &dir)
{
    // Both clips trimmed 0.4 s at each end, so a crossfade has footage past
    // the cut to play: 1.2 s each, the cut at 1.2 s, a 0.6 s crossfade over
    // 0.9 .. 1.5 s.
    const QString a = dir + QStringLiteral("/xa.mp4"), b = dir + QStringLiteral("/xb.mp4");
    writeNumbered(a, 0);
    writeNumbered(b, 60);
    // The overlay: a horizontal gradient, its brightness rising with the
    // frame too, so it differs from frame to frame and from the clips.
    const QString pip = dir + QStringLiteral("/pip.mp4");
    {
        testmedia::VideoSpec spec;
        spec.width = kW;
        spec.height = kH;
        spec.fps = 25;
        spec.frames = 50;
        spec.luma = [](int frame, int x, int) { return uint8_t(20 + x / 2 + 2 * frame); };
        CHECK(testmedia::writeVideo(pip.toStdString(), spec));
    }

    Timeline tl;
    const int ia = tl.insertClip(0, a, 2000, 25.0, kW, kH, 0, true);
    const int ib = tl.insertClip(1, b, 2000, 25.0, kW, kH, 0, true);
    for (const int id : {ia, ib}) {
        tl.setClipTrimIn(id, 400);
        tl.setClipTrimOut(id, 1600);
    }
    CHECK(tl.setTransition(ia, Transition::Type::Crossfade, 600));
    const Transition *t = tl.transitionAfter(ia);
    CHECK(t && tl.transitionSpan(*t).startMs() == 900 && tl.transitionSpan(*t).endMs() == 1500);
    // The picture in picture over 0.2 .. 2.2 s.
    const int overlay = tl.addTrack(Track::Kind::Video);
    CHECK(tl.addVideoClip(overlay, pip, 2000, 200, kW, kH) > 0);
    // Sound under all of it (testFlatClips' tone).
    const int track = tl.addTrack(Track::Kind::Audio);
    CHECK(tl.addAudioClip(track, dir + QStringLiteral("/tone.wav"), 4000, 0) > 0);
    checkWindows(tl, dir, "crossfade+overlay", 35.0,
                 {
                     {1000, 1800}, // starts in the crossfade, before its cut
                     {1320, 2200}, // starts in it past the cut: clip 1's tail still shows
                     {600, 1120},  // starts inside the overlay, ends in the crossfade
                 });
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    if (!exportpipe::hwEncoderAvailable()) {
        std::printf("export_range_test: no hardware encoder, skipped\n");
        return 77;
    }
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    std::printf("export_range_test: flat clips\n");
    testFlatClips(tmp.path());
    std::printf("export_range_test: a crossfade and an overlay\n");
    testTransitionAndOverlay(tmp.path());
    std::printf(g_failures ? "export_range_test: %d FAILED\n" : "export_range_test: all passed\n",
                g_failures);
    return g_failures;
}
