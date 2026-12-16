// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/FisheyeDemux.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace orbiscore {

FisheyeDemux::~FisheyeDemux() { close(); }

void FisheyeDemux::close()
{
    m_demux.close();
    av_frame_free(&m_download);
    av_frame_free(&m_planar);
    av_frame_free(&m_hold[0]);
    av_frame_free(&m_hold[1]);
    m_uvScratch[0].clear();
    m_uvScratch[1].clear();
    av_frame_free(&m_swsSrc);
    av_frame_free(&m_swsDst);
    // What the next file's lenses are cut to is its own: whole frames unless
    // its open says otherwise.
    m_rect[0] = m_rect[1] = LensRect{};
    if (m_sws) {
        sws_freeContext(m_sws);
        m_sws = nullptr;
    }
    m_swsSrcFullRange = -1;
}

namespace {
bool CpuDecoderSetup(const AVStream *, const AVCodec *, AVCodecContext *ctx, std::string &)
{
    ctx->thread_count = 0; // let FFmpeg pick; frame+slice threading
    return true;
}

// get_format for the VA-API decoders: VA-API or nothing. FFmpeg offers the
// software format too, and asks again without VA-API when its hardware
// decoder can't start; taking neither makes that a decode error, which
// open() reports, instead of a "VA-API" decode running on the processor.
enum AVPixelFormat pickVaapi(AVCodecContext *, const enum AVPixelFormat *fmts)
{
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_VAAPI)
            return AV_PIX_FMT_VAAPI;
    return AV_PIX_FMT_NONE;
}

// Both lenses' frames are one picture: a stream holding both lenses hands
// its frame out twice. A VA-API frame has no planes in memory, only its
// surface (data[3]).
bool samePicture(const AVFrame *a, const AVFrame *b)
{
    return a->data[0] == b->data[0] && a->data[3] == b->data[3];
}
} // namespace

bool FisheyeDemux::makeConvertFrames(std::string &err)
{
    // Made on open rather than with the first pair, so that reading
    // allocates nothing of its own.
    m_swsSrc = av_frame_alloc();
    m_swsDst = av_frame_alloc();
    if (m_swsSrc && m_swsDst)
        return true;
    close();
    err = "out of memory";
    return false;
}

bool FisheyeDemux::open(const std::string &path, std::string &err)
{
    close();
    return makeConvertFrames(err) && m_demux.open(path, CpuDecoderSetup, err);
}

bool FisheyeDemux::open(const std::vector<LensSource> &lenses, std::string &err)
{
    return open(std::vector<ClipPart>{{0, lenses}}, err);
}

bool FisheyeDemux::open(const std::vector<ClipPart> &parts, std::string &err)
{
    return openWith(parts, nullptr, err);
}

bool FisheyeDemux::open(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice,
                        std::string &err)
{
    if (!vaapiDevice || reinterpret_cast<const AVHWDeviceContext *>(vaapiDevice->data)->type !=
                            AV_HWDEVICE_TYPE_VAAPI) {
        err = "no VA-API device";
        return false;
    }
    return openWith(parts, vaapiDevice, err);
}

bool FisheyeDemux::openWith(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice,
                            std::string &err)
{
    close();
    if (!makeConvertFrames(err))
        return false;
    for (size_t i = 0; i < 2; ++i)
        m_rect[i] =
            !parts.empty() && i < parts[0].lenses.size() ? parts[0].lenses[i].rect : LensRect{};
    if (!vaapiDevice)
        return m_demux.open(parts, CpuDecoderSetup, err);

    // The set-up outlives open(): a series of stills sets decoders up as it
    // reads ahead. So it holds a reference of its own.
    std::shared_ptr<AVBufferRef> device(av_buffer_ref(vaapiDevice),
                                        [](AVBufferRef *b) { av_buffer_unref(&b); });
    if (!device) {
        err = "out of memory";
        return false;
    }
    const auto setup = [device](const AVStream *st, const AVCodec *dec, AVCodecContext *ctx,
                                std::string &e) {
        const AVCodecID codec = st->codecpar->codec_id;
        if (codec != AV_CODEC_ID_HEVC && codec != AV_CODEC_ID_H264) {
            e = std::string("no VA-API decode for ") + dec->name;
            return false;
        }
        ctx->hw_device_ctx = av_buffer_ref(device.get());
        if (!ctx->hw_device_ctx) {
            e = "out of memory";
            return false;
        }
        ctx->get_format = pickVaapi;
        // One thread: a decoder opened and seeked while the GPU is busy now
        // and then hands back a wrong picture with the right time, far more
        // often with frame threads (nvidia-vaapi-driver 0.0.18: 20 in 512
        // seeks with two threads, 2 in 768 with one). Two were 25 % faster.
        ctx->thread_count = 1;
        return true;
    };
    if (!m_demux.open(parts, setup, err)) {
        close();
        return false;
    }
    for (int l = 0; l < m_demux.lensCount(); ++l) {
        std::string e;
        const AVFrame *f = m_demux.peekFrame(l, &e);
        if (f && f->format == AV_PIX_FMT_VAAPI)
            continue;
        err = "the VA-API decoder didn't start on lens " + std::to_string(l) +
              (e.empty() ? std::string(f ? " (frames not on the GPU)" : " (no frame decoded)")
                         : " (" + e + ")");
        close();
        return false;
    }
    return true;
}

namespace {
// `f` set up as a `format` picture of `w` x `h`, its buffers kept while
// those stay. False when they can't be allocated.
bool reuseFrame(AVFrame *f, int format, int w, int h)
{
    if (f->format == format && f->width == w && f->height == h && f->buf[0])
        return true;
    av_frame_unref(f);
    f->format = format;
    f->width = w;
    f->height = h;
    if (av_frame_get_buffer(f, 0) >= 0)
        return true;
    av_frame_unref(f);
    return false;
}

// NV12 / P010 (`src`, a VA-API frame copied to memory) as the planar
// yuv420p / yuv420p10 the software decoder gives (`dst`, set up for it):
// the chroma pairs split, P010's samples moved from the top of their 16
// bits to the bottom. Lossless, so the swscale conversion after it is the
// software decode's and gives the same RGB; its semi-planar input paths
// round differently (up to 2 levels off). The luma plane only when `luma`.
template <typename T> void splitPlanes(const AVFrame *src, AVFrame *dst, int shift, bool luma)
{
    const int w = src->width;
    const int h = src->height;
    for (int y = 0; luma && y < h; ++y) {
        const T *s = reinterpret_cast<const T *>(src->data[0] +
                                                 static_cast<ptrdiff_t>(y) * src->linesize[0]);
        T *d = reinterpret_cast<T *>(dst->data[0] + static_cast<ptrdiff_t>(y) * dst->linesize[0]);
        for (int x = 0; x < w; ++x)
            d[x] = static_cast<T>(s[x] >> shift);
    }
    const int cw = (w + 1) / 2;
    const int ch = (h + 1) / 2;
    for (int y = 0; y < ch; ++y) {
        const T *s = reinterpret_cast<const T *>(src->data[1] +
                                                 static_cast<ptrdiff_t>(y) * src->linesize[1]);
        T *u = reinterpret_cast<T *>(dst->data[1] + static_cast<ptrdiff_t>(y) * dst->linesize[1]);
        T *v = reinterpret_cast<T *>(dst->data[2] + static_cast<ptrdiff_t>(y) * dst->linesize[2]);
        for (int x = 0; x < cw; ++x) {
            u[x] = static_cast<T>(s[2 * x] >> shift);
            v[x] = static_cast<T>(s[2 * x + 1] >> shift);
        }
    }
}
} // namespace

bool FisheyeDemux::download(const AVFrame *frm, std::string &err)
{
    const auto *fc = reinterpret_cast<const AVHWFramesContext *>(frm->hw_frames_ctx->data);
    const bool tenBit = fc->sw_format == AV_PIX_FMT_P010;
    if (fc->sw_format != AV_PIX_FMT_NV12 && !tenBit) {
        err = std::string("the GPU decodes to ") +
              (av_get_pix_fmt_name(fc->sw_format) ? av_get_pix_fmt_name(fc->sw_format) : "?") +
              ", not NV12 or P010";
        return false;
    }
    if ((!m_download && !(m_download = av_frame_alloc())) ||
        (!m_planar && !(m_planar = av_frame_alloc())) ||
        !reuseFrame(m_download, fc->sw_format, frm->width, frm->height) ||
        !reuseFrame(m_planar, tenBit ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P, frm->width,
                    frm->height)) {
        err = "out of memory for the frame copied from the GPU";
        return false;
    }
    if (const int r = av_hwframe_transfer_data(m_download, frm, 0); r < 0) {
        char why[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(r, why, sizeof(why));
        err = std::string("copying the frame from the GPU failed: ") + why;
        return false;
    }
    if (tenBit) {
        splitPlanes<uint16_t>(m_download, m_planar, 6, true);
    } else {
        // NV12's luma plane is already yuv420p's: read where it was copied
        // to (m_download, kept until the next frame), not copied again.
        splitPlanes<uint8_t>(m_download, m_planar, 0, false);
        m_planar->data[0] = m_download->data[0];
        m_planar->linesize[0] = m_download->linesize[0];
    }
    return true;
}

namespace {
// `r`'s pixels in a W x H frame: its corner and size, clipped to the frame.
struct CropBox {
    int x, y, w, h;
};
CropBox cropBox(const LensRect &r, int W, int H)
{
    CropBox b;
    b.x = static_cast<int>(std::lround(r.x * W));
    b.y = static_cast<int>(std::lround(r.y * H));
    b.w = std::max(std::min(static_cast<int>(std::lround(r.w * W)), W - b.x), 0);
    b.h = std::max(std::min(static_cast<int>(std::lround(r.h * H)), H - b.y), 0);
    return b;
}
} // namespace

int FisheyeDemux::lensWidth(int i) const
{
    const InsvStreamInfo &s = lens(i);
    return cropBox(m_rect[i], s.width, s.height).w;
}

int FisheyeDemux::lensHeight(int i) const
{
    const InsvStreamInfo &s = lens(i);
    return cropBox(m_rect[i], s.width, s.height).h;
}

void FisheyeDemux::cropInto(int lens, const Image &img, Image &out) const
{
    const LensRect &r = m_rect[lens];
    if (r.x == 0.0 && r.y == 0.0 && r.w == 1.0 && r.h == 1.0) {
        out = img;
        return;
    }
    const auto [x, y, w, h] = cropBox(r, img.w, img.h);
    out.allocForWrite(w, h); // every row copied below
    for (int row = 0; row < out.h; ++row)
        std::memcpy(out.rgb.data() + static_cast<size_t>(row) * out.w * 3,
                    img.rgb.data() + (static_cast<size_t>(y + row) * img.w + x) * 3,
                    static_cast<size_t>(out.w) * 3);
}

void FisheyeDemux::crop(int lens, Image &img) const
{
    const LensRect &r = m_rect[lens];
    if (r.x == 0.0 && r.y == 0.0 && r.w == 1.0 && r.h == 1.0)
        return;
    Image out;
    cropInto(lens, img, out);
    img = std::move(out);
}

bool FisheyeDemux::convert(const AVFrame *frm, const InsvStreamInfo &stream, Image &out,
                           std::string &err)
{
    if (frm->hw_frames_ctx) {
        if (!download(frm, err)) {
            out = {};
            return false;
        }
        frm = m_planar;
    }
    out.allocForWrite(frm->width, frm->height); // sws_scale writes every byte

    // The camera's HEVC decodes as a deprecated full-range JPEG pixel format
    // (yuvj420p); swscale wants the plain format, with the range set apart.
    // The matrix and range are the stream's (LensDemuxer), the same the GPU
    // stitch's ycbcr conversion takes, so both paths give the same RGB.
    AVPixelFormat srcFmt = static_cast<AVPixelFormat>(frm->format);
    switch (srcFmt) {
    case AV_PIX_FMT_YUVJ420P:
        srcFmt = AV_PIX_FMT_YUV420P;
        break;
    case AV_PIX_FMT_YUVJ422P:
        srcFmt = AV_PIX_FMT_YUV422P;
        break;
    case AV_PIX_FMT_YUVJ444P:
        srcFmt = AV_PIX_FMT_YUV444P;
        break;
    case AV_PIX_FMT_YUVJ440P:
        srcFmt = AV_PIX_FMT_YUV440P;
        break;
    case AV_PIX_FMT_YUVJ411P:
        srcFmt = AV_PIX_FMT_YUV411P;
        break;
    default:
        break;
    }
    const int srcFullRange = stream.ycbcr.fullRange ? 1 : 0;
    const int coefId = stream.ycbcr.matrix == YcbcrMatrix::Bt709    ? SWS_CS_ITU709
                       : stream.ycbcr.matrix == YcbcrMatrix::Bt2020 ? SWS_CS_BT2020
                                                                    : SWS_CS_ITU601;

    const bool fresh =
        !m_sws || frm->width != m_swsW || frm->height != m_swsH || srcFmt != m_swsFmt;
    if (fresh && !makeSws(frm->width, frm->height, srcFmt)) {
        err = "can't set up the RGB conversion of the " + std::to_string(frm->width) + "x" +
              std::to_string(frm->height) + " frame";
        out = {};
        return false;
    }
    if (fresh || srcFullRange != m_swsSrcFullRange || coefId != m_swsCoefId) {
        const int *coef = sws_getCoefficients(coefId);
        // src range = srcFullRange, dst (RGB) range = full; neutral bright/contrast/sat.
        sws_setColorspaceDetails(m_sws, coef, srcFullRange, coef, 1, 0, 1 << 16, 1 << 16);
        m_swsSrcFullRange = srcFullRange;
        m_swsCoefId = coefId;
    }

    // Through the frame API, the one swscale threads: the source a reference
    // in the format the context was made for (the plain one of a JPEG
    // format), the destination `out`'s pixels, which it writes in place.
    // The two frames are open()'s; only their references change per call.
    AVFrame *src = m_swsSrc;
    AVFrame *dst = m_swsDst;
    int r = src && dst ? av_frame_ref(src, frm) : AVERROR(ENOMEM);
    if (r >= 0) {
        src->format = srcFmt;
        dst->format = AV_PIX_FMT_RGB24;
        dst->width = out.w;
        dst->height = out.h;
        dst->data[0] = out.rgb.data();
        dst->linesize[0] = out.w * 3;
        dst->buf[0] =
            av_buffer_create(out.rgb.data(), out.rgb.size(), [](void *, uint8_t *) { }, nullptr, 0);
        r = dst->buf[0] ? sws_scale_frame(m_sws, dst, src) : AVERROR(ENOMEM);
    }
    if (src)
        av_frame_unref(src);
    if (dst)
        av_frame_unref(dst);
    if (r < 0) {
        char why[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(r, why, sizeof(why));
        err = std::string("converting the frame to RGB failed: ") + why;
        out = {};
        return false;
    }
    return true;
}

bool FisheyeDemux::makeSws(int w, int h, int srcFmt)
{
    sws_freeContext(m_sws);
    m_sws = sws_alloc_context();
    m_swsFmt = -1;
    if (!m_sws)
        return false;
    // Four threads: the conversion runs on the thread that waits for the
    // pair, so it adds to every frame (an 8K pair through VA-API: 18.6 ms
    // on one, 15.5 on four). Slices are converted alike, so the picture is
    // the one a single thread makes, byte for byte.
    av_opt_set_int(m_sws, "srcw", w, 0);
    av_opt_set_int(m_sws, "srch", h, 0);
    av_opt_set_int(m_sws, "src_format", srcFmt, 0);
    av_opt_set_int(m_sws, "dstw", w, 0);
    av_opt_set_int(m_sws, "dsth", h, 0);
    av_opt_set_int(m_sws, "dst_format", AV_PIX_FMT_RGB24, 0);
    av_opt_set_int(m_sws, "sws_flags", SWS_BILINEAR, 0);
    av_opt_set_int(m_sws, "threads", 4, 0);
    if (sws_init_context(m_sws, nullptr, nullptr) < 0) {
        sws_freeContext(m_sws);
        m_sws = nullptr;
        return false;
    }
    m_swsW = w;
    m_swsH = h;
    m_swsFmt = srcFmt;
    return true;
}

void FisheyeDemux::keyframesAroundMs(int64_t timestampMs, int64_t &before, int64_t &after) const
{
    m_demux.keyframesAroundMs(timestampMs, before, after);
}

int64_t FisheyeDemux::nearestKeyframeMs(int64_t timestampMs) const
{
    return m_demux.nearestKeyframeMs(timestampMs);
}

bool FisheyeDemux::seekTo(int64_t timestampMs, std::string &err)
{
    return m_demux.seekTo(timestampMs, err);
}

bool FisheyeDemux::seekToUs(int64_t fromUs, std::string &err)
{
    return m_demux.seekToUs(fromUs, err);
}

bool FisheyeDemux::readNextPair(Image &out0, Image &out1, FramePts *pts, std::string &err)
{
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    if (!m_demux.readNextPair(f0, f1, pts, err))
        return false;
    // Both lenses in one frame: converted once, into a frame kept for the
    // next, and each lens cut from it.
    const bool shared = samePicture(f0, f1);
    bool ok = convert(f0, lens(0), shared ? m_frame : out0, err);
    if (ok && !shared)
        ok = convert(f1, lens(1), out1, err);
    av_frame_free(&f0);
    av_frame_free(&f1);
    if (!ok) { // neither lens's picture: no half pair
        out0 = {};
        out1 = {};
        return false;
    }
    if (shared) {
        cropInto(0, m_frame, out0);
        cropInto(1, m_frame, out1);
        return true;
    }
    crop(0, out0);
    crop(1, out1);
    return true;
}

bool FisheyeDemux::readNextPairPlanes(Planes &out, FramePts *pts, std::string &err)
{
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    if (!m_demux.readNextPair(f0, f1, pts, err))
        return false;
    const bool shared = samePicture(f0, f1);
    out = Planes{};
    bool ok = true;
    for (int i = 0; i < 2 && ok; ++i) {
        const AVFrame *frm = (shared || i == 0) ? f0 : f1;
        const InsvStreamInfo &stream = lens(i);
        out.bitDepth = stream.bitDepth;
        out.ycbcr = stream.ycbcr;
        // The lens's picture, on even pixels: the chroma plane is half size.
        const CropBox b = cropBox(m_rect[i], frm->width, frm->height);
        const int x0 = b.x & ~1, y0 = b.y & ~1;
        const int w = (b.w + (b.x - x0)) & ~1, h = (b.h + (b.y - y0)) & ~1;
        if (w <= 0 || h <= 0) {
            err = "a lens's part of the picture is empty";
            ok = false;
            break;
        }
        Planes::Lens &l = out.lens[i];
        l.width = w;
        l.height = h;
        if (frm->hw_frames_ctx) {
            const auto *fc = reinterpret_cast<const AVHWFramesContext *>(frm->hw_frames_ctx->data);
            const bool tenBit = fc->sw_format == AV_PIX_FMT_P010;
            if ((fc->sw_format != AV_PIX_FMT_NV12 && !tenBit) || tenBit != (out.bitDepth > 8)) {
                err = std::string("the GPU decodes to ") +
                      (av_get_pix_fmt_name(fc->sw_format) ? av_get_pix_fmt_name(fc->sw_format)
                                                          : "?") +
                      ", not the stream's NV12 or P010";
                ok = false;
                break;
            }
            if ((!m_hold[i] && !(m_hold[i] = av_frame_alloc())) ||
                !reuseFrame(m_hold[i], fc->sw_format, frm->width, frm->height)) {
                err = "out of memory for the frame copied from the GPU";
                ok = false;
                break;
            }
            if (const int r = av_hwframe_transfer_data(m_hold[i], frm, 0); r < 0) {
                char why[AV_ERROR_MAX_STRING_SIZE] = {0};
                av_strerror(r, why, sizeof(why));
                err = std::string("copying the frame from the GPU failed: ") + why;
                ok = false;
                break;
            }
            l.y = m_hold[i]->data[0] + static_cast<ptrdiff_t>(y0) * m_hold[i]->linesize[0] + x0;
            l.yStride = m_hold[i]->linesize[0];
            l.uv =
                m_hold[i]->data[1] + static_cast<ptrdiff_t>(y0 / 2) * m_hold[i]->linesize[1] + x0;
            l.uvStride = m_hold[i]->linesize[1];
        } else {
            // A software decoder's planar picture: its CbCr planes interleaved
            // into one (channels swapped, as NV12 has them), and 10-bit
            // samples moved into P010's top bits. 8-bit luma needs no copy.
            const bool tenBit = out.bitDepth > 8;
            const int cw = w / 2, ch = h / 2;
            std::vector<uint8_t> &uv = m_uvScratch[i];
            const size_t uvBytes = static_cast<size_t>(cw) * ch * 2 * (tenBit ? 2 : 1);
            uv.resize(uvBytes + (tenBit ? static_cast<size_t>(w) * h * 2 : 0));
            for (int y = 0; y < ch; ++y) {
                if (tenBit) {
                    const auto *u = reinterpret_cast<const uint16_t *>(
                        frm->data[1] + static_cast<ptrdiff_t>(y0 / 2 + y) * frm->linesize[1] + x0);
                    const auto *v = reinterpret_cast<const uint16_t *>(
                        frm->data[2] + static_cast<ptrdiff_t>(y0 / 2 + y) * frm->linesize[2] + x0);
                    auto *o =
                        reinterpret_cast<uint16_t *>(uv.data()) + static_cast<size_t>(y) * cw * 2;
                    for (int x = 0; x < cw; ++x) {
                        o[2 * x] = static_cast<uint16_t>(u[x] << 6);
                        o[2 * x + 1] = static_cast<uint16_t>(v[x] << 6);
                    }
                } else {
                    const uint8_t *u =
                        frm->data[1] + static_cast<ptrdiff_t>(y0 / 2 + y) * frm->linesize[1] + x0;
                    const uint8_t *v =
                        frm->data[2] + static_cast<ptrdiff_t>(y0 / 2 + y) * frm->linesize[2] + x0;
                    uint8_t *o = uv.data() + static_cast<size_t>(y) * cw * 2;
                    for (int x = 0; x < cw; ++x) {
                        o[2 * x] = u[x];
                        o[2 * x + 1] = v[x];
                    }
                }
            }
            if (tenBit) {
                // Luma into P010's order too, after the chroma in the same
                // buffer: sized above, so the chroma pointer set below stays
                // valid.
                auto *y16 = reinterpret_cast<uint16_t *>(uv.data() + uvBytes);
                for (int y = 0; y < h; ++y) {
                    const auto *s = reinterpret_cast<const uint16_t *>(
                        frm->data[0] + static_cast<ptrdiff_t>(y0 + y) * frm->linesize[0] + x0);
                    for (int x = 0; x < w; ++x)
                        y16[static_cast<size_t>(y) * w + x] = static_cast<uint16_t>(s[x] << 6);
                }
                l.y = uv.data() + uvBytes;
                l.yStride = w * 2;
                l.uv = uv.data();
                l.uvStride = cw * 4;
            } else {
                l.y = frm->data[0] + static_cast<ptrdiff_t>(y0) * frm->linesize[0] + x0;
                l.yStride = frm->linesize[0];
                l.uv = uv.data();
                l.uvStride = cw * 2;
            }
        }
    }
    av_frame_free(&f0);
    av_frame_free(&f1);
    return ok;
}

bool FisheyeDemux::readFrameAt(int lens, int64_t timestampMs, Image &out, std::string &err)
{
    if (lens < 0 || lens >= lensCount()) {
        err = "lens index " + std::to_string(lens) + " out of range";
        return false;
    }
    if (!seekTo(timestampMs, err))
        return false;
    if (lensCount() < 2) {
        // Single-stream fallback: decode just this lens forward from the seek.
        AVFrame *f = nullptr;
        if (!m_demux.readNextFrame(lens, f, err)) {
            if (err.empty())
                err = "no frame decoded for lens " + std::to_string(lens);
            return false;
        }
        const bool ok = convert(f, this->lens(lens), out, err);
        av_frame_free(&f);
        return ok;
    }
    Image a, b;
    if (!readNextPair(a, b, nullptr, err)) {
        if (err.empty())
            err = "no frame decoded for lens " + std::to_string(lens) + " at " +
                  std::to_string(timestampMs) + " ms";
        return false;
    }
    out = std::move(lens == 0 ? a : b);
    return true;
}

} // namespace orbiscore
