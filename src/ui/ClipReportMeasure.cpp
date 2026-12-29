#include "ClipReportMeasure.h"

#include <ClipLensColour.h>
#include <ClipMetadata.h>
#include <ClipSeam.h>
#include <NativeStitchSource.h>
#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
#include <ClipAxisMap.h>
#include <ClipSync.h>
#endif

#include <orbis-core/media/FisheyeDemux.h>
#include <orbis-core/Ycbcr.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>

namespace reportx {

namespace {

using ojson = nlohmann::ordered_json;

const char *failureText(stitch::MeasureFailure f)
{
    switch (f) {
    case stitch::MeasureFailure::None:
        return "";
    case stitch::MeasureFailure::Cancelled:
        return "cancelled";
    case stitch::MeasureFailure::Unreadable:
        return "the frames can't be read";
    case stitch::MeasureFailure::NotCamera:
        return "not a 360 camera file";
    case stitch::MeasureFailure::Unsupported:
        return "this camera's stitch can't be set up";
    case stitch::MeasureFailure::NoGyro:
        return "no gyro data";
    case stitch::MeasureFailure::TooLittleDetail:
        return "too little detail or motion to measure";
    case stitch::MeasureFailure::GpuReset:
        return "the graphics card was reset";
    }
    return "";
}

// The stitch's lens-guard profile for the clip: the camera's own setting
// where the file has one, else the app's default for a new clip.
stitch::PreviewStitchConfig::LensGuard guardOf(const std::string &path, std::string &said)
{
    using S = orbiscore::LensGuardSetting;
    const auto clip = camera::ReadClipMetadata(path);
    const std::optional<S> s = clip ? clip->guardSetting : std::nullopt;
    if (s == S::Bare) {
        said = "none (the camera's setting)";
        return stitch::PreviewStitchConfig::LensGuard::None;
    }
    if (s == S::Standard) {
        said = "standard (the camera's setting)";
        return stitch::PreviewStitchConfig::LensGuard::Standard;
    }
    said = s == S::Premium  ? "premium (the camera's setting)"
           : s == S::Fitted ? "premium (the camera says a guard is fitted, not which)"
                            : "premium (the app's default)";
    return stitch::PreviewStitchConfig::LensGuard::Premium;
}

// `rgb` (w x h, RGB24) as a JPEG at `quality` (2 best .. 31); empty if
// FFmpeg has no MJPEG encoder.
std::vector<uint8_t> jpegOf(const std::vector<uint8_t> &rgb, int w, int h, int quality = 4)
{
    std::vector<uint8_t> out;
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec || w <= 0 || h <= 0)
        return out;
    const int ew = w & ~1, eh = h & ~1;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    SwsContext *sws = sws_getContext(w, h, AV_PIX_FMT_RGB24, ew, eh, AV_PIX_FMT_YUVJ420P,
                                     SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (ctx && frame && pkt && sws) {
        ctx->width = ew;
        ctx->height = eh;
        ctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
        ctx->time_base = {1, 25};
        ctx->flags |= AV_CODEC_FLAG_QSCALE;
        ctx->global_quality = FF_QP2LAMBDA * quality;
        frame->format = AV_PIX_FMT_YUVJ420P;
        frame->width = ew;
        frame->height = eh;
        frame->quality = ctx->global_quality;
        if (avcodec_open2(ctx, codec, nullptr) == 0 && av_frame_get_buffer(frame, 0) == 0) {
            const uint8_t *src[1] = {rgb.data()};
            const int stride[1] = {3 * w};
            sws_scale(sws, src, stride, 0, h, frame->data, frame->linesize);
            if (avcodec_send_frame(ctx, frame) == 0 && avcodec_send_frame(ctx, nullptr) == 0 &&
                avcodec_receive_packet(ctx, pkt) == 0)
                out.assign(pkt->data, pkt->data + pkt->size);
        }
    }
    sws_freeContext(sws);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    return out;
}

// `src` (RGB24) scaled to `w` x `h` (area average).
std::vector<uint8_t> scaled(const uint8_t *src, int sw, int sh, int w, int h, int stride = 0)
{
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 3);
    SwsContext *sws = sws_getContext(sw, sh, AV_PIX_FMT_RGB24, w, h, AV_PIX_FMT_RGB24, SWS_AREA,
                                     nullptr, nullptr, nullptr);
    if (!sws)
        return {};
    const uint8_t *s[1] = {src};
    const int ss[1] = {stride ? stride : 3 * sw};
    uint8_t *d[1] = {out.data()};
    const int ds[1] = {3 * w};
    sws_scale(sws, s, ss, 0, sh, d, ds);
    sws_freeContext(sws);
    return out;
}

void addPicture(camera::ClipReport &r, const std::string &name, const std::string &what,
                const std::vector<uint8_t> &rgb, int w, int h)
{
    std::vector<uint8_t> jpeg = jpegOf(rgb, w, h);
    if (jpeg.empty())
        return;
    r.pictures.push_back({name, what, w, h, std::move(jpeg)});
}

} // namespace

void AddMeasurements(camera::ClipReport &r, const std::atomic<bool> *cancel, const Stage &stage)
{
    if (r.clipPath.empty())
        return;
    const std::string &path = r.clipPath;
    const auto clip = camera::ReadClipMetadata(path);
    if (!clip)
        return;
    const int64_t end = clip->durationMs;
    std::string guardSaid;
    const auto guard = guardOf(path, guardSaid);
    ojson m = {{"lens_guard_profile", guardSaid}};

    if (stage)
        stage("Measuring the seam…");
    const stitch::ClipSeamResult seam =
        stitch::MeasureClipSeam(path, 0, end, guard, nullptr, cancel);
    ojson sj = {{"ok", seam.ok}, {"message", seam.message}};
    if (seam.ok) {
        sj["offset_before_deg"] = seam.offsetBeforeDeg;
        sj["offset_after_deg"] = seam.offsetAfterDeg;
        sj["frames"] = seam.frames;
        sj["blocks"] = seam.blocks;
        sj["beyond_search_before"] = seam.beyondSearchBefore;
        sj["beyond_search"] = seam.beyondSearch;
        sj["not_improved"] = seam.notImproved;
        sj["correction"] = {{"lens1_rot_deg", seam.correction.lens1RotDeg},
                            {"lens1_centre", seam.correction.lens1Centre},
                            {"radial_scale", seam.correction.radialScale}};
    } else {
        sj["why"] = failureText(seam.failure);
    }
    m["seam"] = std::move(sj);
    if (cancel && cancel->load())
        return;

    if (stage)
        stage("Measuring the lens colour…");
    const stitch::ClipLensColourResult colour = stitch::MeasureClipLensColour(
        path, 0, end, guard, nullptr, seam.ok ? seam.correction : orbiscore::SeamCorrection{},
        cancel);
    ojson cj = {{"ok", colour.ok}, {"message", colour.message}};
    if (colour.ok) {
        cj["frames"] = colour.frames;
        cj["flare_frames"] = colour.flareFrames;
        cj["cells"] = colour.cells;
    }
    if (!colour.ok)
        cj["why"] = failureText(colour.failure);
    m["lens_colour"] = std::move(cj);
    if (cancel && cancel->load())
        return;

#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
    if (stage)
        stage("Measuring the sync with the gyro…");
    const stitch::ClipSyncResult sync = stitch::MeasureClipSync(path, 0, end, cancel, guard);
    ojson yj = {{"ok", sync.ok}, {"message", sync.message}};
    if (sync.ok) {
        yj["adjust_ms"] = sync.adjustMs;
        yj["cells_used"] = sync.cellsUsed;
        yj["improvement"] = sync.improvement;
    } else {
        yj["why"] = failureText(sync.failure);
    }
    m["sync"] = std::move(yj);
    if (cancel && cancel->load())
        return;

    if (stage)
        stage("Measuring the motion sensor's axes…");
    const stitch::ClipAxisMapResult axes = stitch::MeasureClipAxisMap(path, 0, end, cancel, guard);
    ojson aj = {
        {"ok", axes.ok}, {"message", axes.message}, {"reader_axis_map", axes.readerAxisMap}};
    if (!axes.axisMap.empty()) {
        aj["axis_map"] = axes.axisMap;
        aj["matches_reader"] = axes.axisMap == axes.readerAxisMap;
        aj["lag_ms"] = axes.lagMs;
        aj["magnitude_correlation"] = axes.magnitudeCorrelation;
        aj["explained"] = axes.explained;
        aj["off_permutation_deg"] = axes.offPermutationDeg;
        aj["gyro_scale"] = axes.gyroScale;
        aj["intervals"] = axes.intervals;
    }
    if (!axes.ok)
        aj["why"] = failureText(axes.failure);
    aj["note"] = "needs a clip with the camera turned about each axis; on a ride the fit may "
                 "not be clear";
    m["imu_axes"] = std::move(aj);
#else
    m["sync"] = "not measured: this build has no OpenCV";
    m["imu_axes"] = "not measured: this build has no OpenCV";
#endif
    r.json["measurements"] = std::move(m);
    r.scrub();
}

void AddPictures(camera::ClipReport &r, const std::atomic<bool> *cancel, const Stage &stage)
{
    if (r.clipPath.empty())
        return;
    const std::string &path = r.clipPath;
    const auto clip = camera::ReadClipMetadata(path);
    if (!clip)
        return;
    r.pictures.clear();
    if (stage)
        stage("The camera's preview…");
    if (const auto thumb = camera::ReadClipThumbnail(path)) {
        float m[3][4];
        orbiscore::YcbcrToRgbRows(thumb->coding, 8, m);
        const int w = thumb->width, h = thumb->height;
        std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
        const uint8_t *yp = thumb->nv12.data();
        const uint8_t *uvp = yp + static_cast<size_t>(w) * h;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float yy = yp[static_cast<size_t>(y) * w + x] / 255.0f;
                const uint8_t *uv = uvp + static_cast<size_t>(y / 2) * w + (x & ~1);
                const float cb = uv[0] / 255.0f, cr = uv[1] / 255.0f;
                for (int i = 0; i < 3; ++i)
                    rgb[(static_cast<size_t>(y) * w + x) * 3 + i] = static_cast<uint8_t>(std::clamp(
                        std::lround((m[i][0] * yy + m[i][1] * cb + m[i][2] * cr + m[i][3]) *
                                    255.0f),
                        0L, 255L));
            }
        const int ow = std::min(w, 1024), oh = std::max(2, h * ow / std::max(1, w));
        addPicture(r, "thumbnail.jpg", "the camera's own preview", scaled(rgb.data(), w, h, ow, oh),
                   ow, oh);
    }

    // A quarter, half and three quarters in: the lenses as recorded, and the
    // sphere as the app stitches it.
    orbiscore::FisheyeDemux demux;
    std::string err;
    const bool lenses = clip->lenses.size() == 2 && demux.open(clip->partSources(), err);
    stitch::NativeStitchSource src;
    stitch::PreviewStitchConfig cfg;
    cfg.width = 1024;
    cfg.height = 512;
    std::string guardSaid;
    cfg.lensGuard = guardOf(path, guardSaid);
    const bool sphere = src.Open(path, cfg);
    for (int k = 1; k <= 3; ++k) {
        if (cancel && cancel->load())
            return;
        const int64_t ms = clip->durationMs * k / 4;
        const std::string at = std::to_string(k);
        if (stage)
            stage("Pictures at " + std::to_string(k * 25) + "% of the clip…");
        orbiscore::Image a, b;
        if (lenses && demux.seekTo(ms, err) && demux.readNextPair(a, b, nullptr, err) && a.w > 0 &&
            b.w > 0) {
            const int side = 512;
            const int ah = std::max(2, a.h * side / a.w), bh = std::max(2, b.h * side / b.w);
            const int hh = std::max(ah, bh);
            const auto sa = scaled(a.rgb.data(), a.w, a.h, side, ah);
            const auto sb = scaled(b.rgb.data(), b.w, b.h, side, bh);
            std::vector<uint8_t> both(static_cast<size_t>(2 * side) * hh * 3, 0);
            for (int y = 0; y < ah; ++y)
                std::copy_n(sa.data() + static_cast<size_t>(y) * side * 3, side * 3,
                            both.data() + static_cast<size_t>(y) * 2 * side * 3);
            for (int y = 0; y < bh; ++y)
                std::copy_n(sb.data() + static_cast<size_t>(y) * side * 3, side * 3,
                            both.data() + (static_cast<size_t>(y) * 2 * side + side) * 3);
            addPicture(r, "lenses-" + at + ".jpg",
                       "both lenses as recorded at " + std::to_string(ms) + " ms", both, 2 * side,
                       hh);
        }
        if (sphere && src.SeekTo(ms)) {
            const stitch::Frame f = src.ReadFrame();
            if (!f.rgba.empty()) {
                std::vector<uint8_t> rgb(static_cast<size_t>(f.width) * f.height * 3);
                for (size_t i = 0, j = 0; i < rgb.size(); i += 3, j += 4) {
                    rgb[i] = f.rgba[j];
                    rgb[i + 1] = f.rgba[j + 1];
                    rgb[i + 2] = f.rgba[j + 2];
                }
                addPicture(r, "sphere-" + at + ".jpg",
                           "the stitched sphere at " + std::to_string(f.timestamp_ms) + " ms", rgb,
                           f.width, f.height);
            }
        }
    }
    ojson list = ojson::array();
    for (const auto &p : r.pictures)
        list.push_back({{"name", p.name},
                        {"what", p.what},
                        {"size", std::to_string(p.width) + "x" + std::to_string(p.height)},
                        {"bytes", p.jpeg.size()}});
    r.json["pictures"] = std::move(list);
}

} // namespace reportx
