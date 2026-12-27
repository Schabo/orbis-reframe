// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/VulkanVideoDecoder.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/pixdesc.h>
#include <libavutil/version.h>
}

#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <thread>
#include <type_traits>

namespace orbiscore {

namespace {

// get_format: take AV_PIX_FMT_VULKAN and build a hw_frames_ctx that keeps the
// NV12 image as a single 2-plane image (default) with SAMPLED usage, so the
// compute stitch can sample it through a ycbcr-conversion sampler.
enum AVPixelFormat pickVulkan(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
{
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p != AV_PIX_FMT_VULKAN)
            continue;
        if (avcodec_get_hw_frames_parameters(ctx, ctx->hw_device_ctx, AV_PIX_FMT_VULKAN,
                                             &ctx->hw_frames_ctx) < 0)
            return AV_PIX_FMT_NONE;
        auto *fc = reinterpret_cast<AVHWFramesContext *>(ctx->hw_frames_ctx->data);
        auto *vfc = reinterpret_cast<AVVulkanFramesContext *>(fc->hwctx);
        vfc->usage = static_cast<VkImageUsageFlagBits>(vfc->usage | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (av_hwframe_ctx_init(ctx->hw_frames_ctx) < 0)
            return AV_PIX_FMT_NONE;
        return AV_PIX_FMT_VULKAN;
    }
    return AV_PIX_FMT_NONE;
}

} // namespace

// One job at a time on a thread of its own, started by one thread and
// waited for by the same.
class VulkanVideoDecoder::SideThread {
public:
    SideThread()
        : m_thread([this] { run(); })
    {
    }
    ~SideThread()
    {
        {
            std::lock_guard<std::mutex> lk(m_mx);
            m_stop = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }
    void start(std::function<void()> job)
    {
        {
            std::lock_guard<std::mutex> lk(m_mx);
            m_job = std::move(job);
        }
        m_cv.notify_all();
    }
    void wait()
    {
        std::unique_lock<std::mutex> lk(m_mx);
        m_cv.wait(lk, [this] { return !m_job; });
    }

private:
    void run()
    {
        std::unique_lock<std::mutex> lk(m_mx);
        for (;;) {
            m_cv.wait(lk, [this] { return m_stop || m_job; });
            if (m_stop)
                return;
            const std::function<void()> job = m_job;
            lk.unlock();
            job();
            lk.lock();
            m_job = nullptr;
            m_cv.notify_all();
        }
    }

    std::mutex m_mx;
    std::condition_variable m_cv;
    std::function<void()> m_job;
    bool m_stop = false;
    std::thread m_thread; // last: it runs on the members above
};

VulkanVideoDecoder::VulkanVideoDecoder() = default;
VulkanVideoDecoder::~VulkanVideoDecoder() { close(); }

void VulkanVideoDecoder::close()
{
    m_side.reset();
    m_demux.close(); // the decoders hold their own device references
    for (int i = 0; i < 2; ++i) {
        av_frame_free(&m_upStage[i]);
        av_buffer_unref(&m_upFrames[i]);
    }
    if (m_hwDevice)
        av_buffer_unref(&m_hwDevice);
}

bool VulkanCanDecode(const AVBufferRef *hwDevice, int codecId)
{
    VkVideoCodecOperationFlagsKHR op = 0;
    switch (static_cast<AVCodecID>(codecId)) {
    case AV_CODEC_ID_NONE:
        op = ~VkVideoCodecOperationFlagsKHR(0);
        break;
    case AV_CODEC_ID_HEVC:
        op = VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
        break;
    case AV_CODEC_ID_H264:
        op = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
        break;
    case AV_CODEC_ID_AV1:
        op = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
        break;
    default:
        return false;
    }
    const auto *dctx = reinterpret_cast<const AVHWDeviceContext *>(hwDevice->data);
    const auto *vk = static_cast<const AVVulkanDeviceContext *>(dctx->hwctx);
    for (int i = 0; i < vk->nb_qf; ++i)
        if ((vk->qf[i].flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) && (vk->qf[i].video_caps & op))
            return true;
    return false;
}

namespace {

// The name people know a codec by, for messages.
std::string CodecName(AVCodecID codec, const AVCodec *dec)
{
    switch (codec) {
    case AV_CODEC_ID_HEVC:
        return "H.265";
    case AV_CODEC_ID_H264:
        return "H.264";
    case AV_CODEC_ID_AV1:
        return "AV1";
    default:
        return dec ? dec->name : "this";
    }
}

} // namespace

bool VulkanVideoDecoder::open(AVBufferRef *hwDevice, const std::string &path, std::string &err)
{
    return open(
        hwDevice,
        [this, &path](const LensDemuxer::DecoderSetup &setup, std::string &e) {
            return m_demux.open(path, setup, e);
        },
        err);
}

bool VulkanVideoDecoder::open(AVBufferRef *hwDevice, const std::vector<LensSource> &lenses,
                              std::string &err)
{
    return open(
        hwDevice,
        [this, &lenses](const LensDemuxer::DecoderSetup &setup, std::string &e) {
            return m_demux.open(lenses, setup, e);
        },
        err);
}

bool VulkanVideoDecoder::open(AVBufferRef *hwDevice, const std::vector<ClipPart> &parts,
                              std::string &err)
{
    return open(
        hwDevice,
        [this, &parts](const LensDemuxer::DecoderSetup &setup, std::string &e) {
            return m_demux.open(parts, setup, e);
        },
        err);
}

bool VulkanVideoDecoder::open(AVBufferRef *hwDevice, const std::vector<ClipPart> &parts,
                              std::string &err, Decode decode, AVBufferRef *vaapiDevice)
{
    if (decode == Decode::Vulkan)
        return open(hwDevice, parts, err);
    close();
    m_unsupported = false;
    m_unsupportedCodec.clear();
    m_uploadRefused = false;
    m_decode = decode;
    if (!hwDevice || reinterpret_cast<const AVHWDeviceContext *>(hwDevice->data)->type !=
                         AV_HWDEVICE_TYPE_VULKAN) {
        err = "no Vulkan hw device to upload the pictures to";
        m_uploadRefused = true;
        return false;
    }
    m_hwDevice = av_buffer_ref(hwDevice);
    if (!m_hwDevice) {
        err = "out of memory";
        return false;
    }
    if (!openUpload(parts, vaapiDevice, err)) {
        close();
        return false;
    }
    return true;
}

bool VulkanVideoDecoder::open(
    AVBufferRef *hwDevice,
    const std::function<bool(const LensDemuxer::DecoderSetup &, std::string &)> &openDemux,
    std::string &err)
{
    close();
    m_unsupported = false;
    m_unsupportedCodec.clear();
    m_uploadRefused = false;
    m_decode = Decode::Vulkan;
    if (!hwDevice) {
        // Not "unsupported": the device also fails to create when the
        // graphics memory is full.
        err = "no Vulkan hw device (no driver support, or the graphics memory is full)";
        return false;
    }
    if (reinterpret_cast<const AVHWDeviceContext *>(hwDevice->data)->type !=
        AV_HWDEVICE_TYPE_VULKAN) {
        err = "the hw device given isn't a Vulkan one";
        return false;
    }
    m_hwDevice = av_buffer_ref(hwDevice);
    if (!m_hwDevice) {
        err = "out of memory";
        return false;
    }
    AVBufferRef *hw = m_hwDevice;
    bool unsupported = false;
    std::string unsupportedCodec;
    const bool ok = openDemux(
        [hw, &unsupported, &unsupportedCodec](const AVStream *st, const AVCodec *dec,
                                              AVCodecContext *ctx, std::string &e) {
            if (!VulkanCanDecode(hw, st->codecpar->codec_id)) {
                unsupported = true;
                if (VulkanCanDecode(hw, AV_CODEC_ID_NONE))
                    unsupportedCodec = CodecName(st->codecpar->codec_id, dec);
                e = std::string("the GPU has no Vulkan video decode for ") + dec->name;
                return false;
            }
            ctx->hw_device_ctx = av_buffer_ref(hw);
            if (!ctx->hw_device_ctx) {
                e = "out of memory";
                return false;
            }
            ctx->get_format = pickVulkan;
            return true;
        },
        err);
    if (ok && m_demux.lensCount() < 2)
        err = "expected 2 video streams, found " + std::to_string(m_demux.lensCount());
    if (!ok || m_demux.lensCount() < 2) {
        m_unsupported = unsupported;
        m_unsupportedCodec = unsupportedCodec;
        close();
        return false;
    }
    // FFmpeg sets the hwaccel up at the first frame, not in avcodec_open2,
    // so a decoder that can't start (its frame pool or video session doesn't
    // fit in the graphics memory) only shows here: as no frame, or a frame
    // that isn't on the GPU.
    for (int l = 0; l < 2; ++l) {
        std::string e;
        const AVFrame *f = m_demux.peekFrame(l, &e);
        if (f && f->hw_frames_ctx)
            continue;
        err = "the Vulkan video decoder didn't start on lens " + std::to_string(l) +
              (e.empty() ? std::string(f ? " (frames not on the GPU)" : " (no frame decoded)")
                         : " (" + e + ")");
        close();
        return false;
    }
    return true;
}

bool PlanarToSemiPlanar(const AVFrame *src, AVFrame *dst)
{
    const bool eight = (src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P) &&
                       dst->format == AV_PIX_FMT_NV12;
    const bool ten = src->format == AV_PIX_FMT_YUV420P10 && dst->format == AV_PIX_FMT_P010;
    if ((!eight && !ten) || src->width != dst->width || src->height != dst->height)
        return false;
    const int w = src->width;
    const int h = src->height;
    const int cw = (w + 1) / 2;
    const int ch = (h + 1) / 2;
    const auto row = [](const AVFrame *f, int plane, int y) {
        return f->data[plane] + static_cast<ptrdiff_t>(y) * f->linesize[plane];
    };
    if (eight) {
        for (int y = 0; y < h; ++y)
            std::memcpy(row(dst, 0, y), row(src, 0, y), static_cast<size_t>(w));
        for (int y = 0; y < ch; ++y) {
            const uint8_t *u = row(src, 1, y);
            const uint8_t *v = row(src, 2, y);
            uint8_t *d = row(dst, 1, y);
            for (int x = 0; x < cw; ++x) {
                d[2 * x] = u[x];
                d[2 * x + 1] = v[x];
            }
        }
        return true;
    }
    // yuv420p10 keeps a sample in the low 10 bits of its 16, P010 in the top.
    for (int y = 0; y < h; ++y) {
        const auto *s = reinterpret_cast<const uint16_t *>(row(src, 0, y));
        auto *d = reinterpret_cast<uint16_t *>(row(dst, 0, y));
        for (int x = 0; x < w; ++x)
            d[x] = static_cast<uint16_t>(s[x] << 6);
    }
    for (int y = 0; y < ch; ++y) {
        const auto *u = reinterpret_cast<const uint16_t *>(row(src, 1, y));
        const auto *v = reinterpret_cast<const uint16_t *>(row(src, 2, y));
        auto *d = reinterpret_cast<uint16_t *>(row(dst, 1, y));
        for (int x = 0; x < cw; ++x) {
            d[2 * x] = static_cast<uint16_t>(u[x] << 6);
            d[2 * x + 1] = static_cast<uint16_t>(v[x] << 6);
        }
    }
    return true;
}

namespace {

// The semi-planar format a picture of `f` is uploaded as: a VA-API frame's
// own (NV12 / P010), or a software picture's 4:2:0 interleaved;
// AV_PIX_FMT_NONE for anything else.
AVPixelFormat UploadFormat(const AVFrame *f)
{
    if (f->hw_frames_ctx) {
        const auto *fc = reinterpret_cast<const AVHWFramesContext *>(f->hw_frames_ctx->data);
        return fc->sw_format == AV_PIX_FMT_NV12 || fc->sw_format == AV_PIX_FMT_P010
                   ? fc->sw_format
                   : AV_PIX_FMT_NONE;
    }
    switch (f->format) {
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P:
        return AV_PIX_FMT_NV12;
    case AV_PIX_FMT_YUV420P10:
        return AV_PIX_FMT_P010;
    default:
        return AV_PIX_FMT_NONE;
    }
}

const char *FormatName(const AVFrame *f)
{
    int fmt = f->format;
    if (f->hw_frames_ctx)
        fmt = reinterpret_cast<const AVHWFramesContext *>(f->hw_frames_ctx->data)->sw_format;
    const char *name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(fmt));
    return name ? name : "?";
}

std::string AvError(int r)
{
    char why[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(r, why, sizeof(why));
    return why;
}

// `f` ready to be written as a `format` picture of `w` x `h`: its buffers
// kept while those stay and nothing else holds them -- a Vulkan upload may
// still read the last picture from them (an import of host memory keeps a
// reference until its copy is done), and then the picture gets new ones.
bool WritableFrame(AVFrame *f, int format, int w, int h)
{
    bool keep = f->format == format && f->width == w && f->height == h && f->buf[0];
    for (int i = 0; keep && i < AV_NUM_DATA_POINTERS && f->buf[i]; ++i)
        keep = av_buffer_is_writable(f->buf[i]) != 0;
    if (keep)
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

} // namespace

bool VulkanVideoDecoder::openUpload(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice,
                                    std::string &err)
{
    const bool vaapi = m_decode == Decode::Vaapi;
    LensDemuxer::DecoderSetup setup;
    if (vaapi) {
        if (!vaapiDevice || reinterpret_cast<const AVHWDeviceContext *>(vaapiDevice->data)->type !=
                                AV_HWDEVICE_TYPE_VAAPI) {
            err = "no VA-API device";
            return false;
        }
        setup = HwDecoderSetup(vaapiDevice, err);
        if (!setup)
            return false;
    } else {
        setup = CpuDecoderSetup();
    }
    if (!m_demux.open(parts, setup, err))
        return false;
    if (m_demux.lensCount() < 2) {
        err = "expected 2 video streams, found " + std::to_string(m_demux.lensCount());
        return false;
    }
    const AVFrame *first[2] = {nullptr, nullptr};
    for (int l = 0; l < 2; ++l) {
        std::string e;
        first[l] = m_demux.peekFrame(l, &e);
        if (first[l] && (!vaapi || first[l]->hw_frames_ctx))
            continue;
        err =
            std::string("the ") + (vaapi ? "VA-API" : "software") +
            " decoder didn't start on lens " + std::to_string(l) +
            (e.empty() ? std::string(first[l] ? " (frames not on the GPU)" : " (no frame decoded)")
                       : " (" + e + ")");
        return false;
    }
    // From here on the pictures decode: what fails is putting them on the GPU.
    const int streams = first[0] == first[1] ? 1 : 2;
    for (int i = 0; i < streams; ++i) {
        const AVFrame *f = first[i];
        const AVPixelFormat sw = UploadFormat(f);
        if (sw == AV_PIX_FMT_NONE) {
            // Not the device's doing: the picture's format isn't one the
            // stitch samples, whatever decodes it.
            err =
                std::string("the pictures are ") + FormatName(f) + ", not 4:2:0 with 8 or 10 bits";
            return false;
        }
        m_uploadRefused = true;
        m_upFrames[i] = av_hwframe_ctx_alloc(m_hwDevice);
        m_upStage[i] = av_frame_alloc();
        if (!m_upFrames[i] || !m_upStage[i]) {
            err = "out of memory";
            return false;
        }
        auto *fc = reinterpret_cast<AVHWFramesContext *>(m_upFrames[i]->data);
        fc->format = AV_PIX_FMT_VULKAN;
        fc->sw_format = sw;
        fc->width = f->width;
        fc->height = f->height;
        // What the stitch does with a picture: samples it through a ycbcr
        // conversion, copies its planes into the viewport's lens frames, and
        // the upload writes it. No storage use: FFmpeg would then make the
        // image mutable, which a ycbcr conversion doesn't need.
        auto *vfc = reinterpret_cast<AVVulkanFramesContext *>(fc->hwctx);
        vfc->tiling = VK_IMAGE_TILING_OPTIMAL;
        vfc->usage = static_cast<VkImageUsageFlagBits>(VK_IMAGE_USAGE_SAMPLED_BIT |
                                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (const int r = av_hwframe_ctx_init(m_upFrames[i]); r < 0) {
            err = std::string("no Vulkan frames of ") + av_get_pix_fmt_name(sw) +
                  " on this device: " + AvError(r);
            return false;
        }
        // One picture through, so a device that can't take the upload says so
        // now rather than at the first read.
        AVFrame *probe = nullptr;
        const bool ok = upload(i, f, probe, err);
        av_frame_free(&probe);
        if (!ok)
            return false;
        m_uploadRefused = false;
    }
    return true;
}

bool VulkanVideoDecoder::upload(int stream, const AVFrame *in, AVFrame *&out, std::string &err)
{
    out = nullptr;
    AVBufferRef *frames = m_upFrames[stream];
    AVFrame *stage = m_upStage[stream];
    const auto *fc = reinterpret_cast<const AVHWFramesContext *>(frames->data);
    if (in->width != fc->width || in->height != fc->height || UploadFormat(in) != fc->sw_format) {
        err = std::string("a picture changed its size or format (") + FormatName(in) + ", " +
              std::to_string(in->width) + "x" + std::to_string(in->height) + ")";
        return false;
    }
    if (!WritableFrame(stage, fc->sw_format, fc->width, fc->height)) {
        err = "out of memory for the picture on its way to the GPU";
        return false;
    }
    if (in->hw_frames_ctx) {
        if (const int r = av_hwframe_transfer_data(stage, in, 0); r < 0) {
            err = "copying the picture from VA-API failed: " + AvError(r);
            return false;
        }
    } else if (!PlanarToSemiPlanar(in, stage)) {
        err = std::string("can't interleave a ") + FormatName(in) + " picture";
        return false;
    }
    out = av_frame_alloc();
    if (!out) {
        err = "out of memory";
        return false;
    }
    if (const int r = av_hwframe_get_buffer(frames, out, 0); r < 0) {
        av_frame_free(&out);
        err = "no Vulkan frame for the picture: " + AvError(r);
        return false;
    }
    if (const int r = av_hwframe_transfer_data(out, stage, 0); r < 0) {
        av_frame_free(&out);
        err = "uploading the picture to the GPU failed: " + AvError(r);
        return false;
    }
    av_frame_copy_props(out, in);
    return true;
}

void VulkanVideoDecoder::deviceHandles(VkInstance &inst, VkPhysicalDevice &phys, VkDevice &dev,
                                       uint32_t &computeQueueFamily,
                                       VkDeviceQueueCreateFlags &queueFlags) const
{
    auto *dctx = reinterpret_cast<AVHWDeviceContext *>(m_hwDevice->data);
    auto *vk = reinterpret_cast<AVVulkanDeviceContext *>(dctx->hwctx);
    inst = vk->inst;
    phys = vk->phys_dev;
    dev = vk->act_dev;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(60, 32, 100)
    queueFlags = vk->queue_flags;
#else
    queueFlags = 0; // older FFmpeg creates its queues without flags
#endif
    computeQueueFamily = UINT32_MAX;
    for (int i = 0; i < vk->nb_qf; ++i) {
        if (vk->qf[i].flags & VK_QUEUE_COMPUTE_BIT) {
            computeQueueFamily = vk->qf[i].idx;
            break;
        }
    }
    if (computeQueueFamily == UINT32_MAX)
        for (int i = 0; i < vk->nb_qf; ++i)
            if (vk->qf[i].flags & VK_QUEUE_TRANSFER_BIT) {
                computeQueueFamily = vk->qf[i].idx;
                break;
            }
}

VkFormat VulkanVideoDecoder::frameFormat()
{
    VkFormat fmt[2] = {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    for (int l = 0; l < 2; ++l) {
        const AVBufferRef *frames = nullptr;
        if (m_decode == Decode::Vulkan) {
            const AVFrame *f = m_demux.peekFrame(l);
            frames = f ? f->hw_frames_ctx : nullptr;
        } else {
            frames = m_upFrames[m_upFrames[1] ? l : 0];
        }
        if (!frames)
            return VK_FORMAT_UNDEFINED;
        auto *fc = reinterpret_cast<AVHWFramesContext *>(frames->data);
        fmt[l] = reinterpret_cast<AVVulkanFramesContext *>(fc->hwctx)->format[0];
    }
    return fmt[0] == fmt[1] ? fmt[0] : VK_FORMAT_UNDEFINED;
}

void VulkanVideoDecoder::keyframesAroundMs(int64_t timestampMs, int64_t &before,
                                           int64_t &after) const
{
    m_demux.keyframesAroundMs(timestampMs, before, after);
}

int64_t VulkanVideoDecoder::nearestKeyframeMs(int64_t timestampMs) const
{
    return m_demux.nearestKeyframeMs(timestampMs);
}

bool VulkanVideoDecoder::seekTo(int64_t timestampMs, std::string &err)
{
    return m_demux.seekTo(timestampMs, err);
}

bool VulkanVideoDecoder::seekToUs(int64_t fromUs, std::string &err)
{
    return m_demux.seekToUs(fromUs, err);
}

bool VulkanVideoDecoder::readNextPair(AVFrame *&out0, AVFrame *&out1, FramePts *pts,
                                      std::string &err)
{
    m_uploadFailed = false;
    if (m_decode == Decode::Vulkan)
        return m_demux.readNextPair(out0, out1, pts, err);
    AVFrame *in0 = nullptr;
    AVFrame *in1 = nullptr;
    if (!m_demux.readNextPair(in0, in1, pts, err))
        return false;
    // Both lenses in one picture (a proxy): uploaded once, handed out twice
    // as the Vulkan decode does, so lockPair sees one image.
    const bool shared = in0->data[0] == in1->data[0] && in0->data[3] == in1->data[3];
    out0 = out1 = nullptr;
    bool ok = true;
    if (!shared && m_upFrames[1]) {
        // The two lenses side by side: most of a picture's time is its copy
        // to memory (for VA-API, after waiting for its decode) and its
        // upload, and the lenses' don't wait on each other.
        if (!m_side)
            m_side = std::make_unique<SideThread>();
        bool ok0 = false;
        std::string err0;
        m_side->start([&] { ok0 = upload(0, in0, out0, err0); });
        ok = upload(1, in1, out1, err);
        m_side->wait();
        if (!ok0) {
            err = err0;
            ok = false;
        }
    } else {
        ok = upload(0, in0, out0, err);
        if (ok && shared) {
            out1 = av_frame_clone(out0);
            if (!out1) {
                err = "out of memory";
                ok = false;
            }
        } else if (ok) {
            ok = upload(0, in1, out1, err);
        }
    }
    av_frame_free(&in0);
    av_frame_free(&in1);
    if (!ok) {
        m_uploadFailed = true;
        av_frame_free(&out0);
        av_frame_free(&out1);
    }
    return ok;
}

void VulkanVideoDecoder::lockFrame(AVFrame *f, VulkanLensFrame &lf)
{
    auto *fc = reinterpret_cast<AVHWFramesContext *>(f->hw_frames_ctx->data);
    auto *vfc = reinterpret_cast<AVVulkanFramesContext *>(fc->hwctx);
    auto *vkf = reinterpret_cast<AVVkFrame *>(f->data[0]);
    if (vfc->lock_frame)
        vfc->lock_frame(fc, vkf);
    lf.image = vkf->img[0];
    lf.format = vfc->format[0];
    lf.layout = vkf->layout[0];
    lf.access = vkf->access[0];
    lf.semaphore = vkf->sem[0];
    lf.semWaitValue = vkf->sem_value[0];
    lf.width = f->width;
    lf.height = f->height;
    lf.usage = vfc->usage;
}

void VulkanVideoDecoder::unlockFrame(AVFrame *f, const VulkanLensFrameResult &r)
{
    auto *fc = reinterpret_cast<AVHWFramesContext *>(f->hw_frames_ctx->data);
    auto *vfc = reinterpret_cast<AVVulkanFramesContext *>(fc->hwctx);
    auto *vkf = reinterpret_cast<AVVkFrame *>(f->data[0]);
    vkf->sem_value[0] = r.semSignalValue;
    vkf->layout[0] = r.newLayout;
    // VkAccessFlagBits2 in newer FFmpeg (9), VkAccessFlagBits in older
    // (7.1); the flags written here have the same value in both.
    vkf->access[0] = static_cast<std::remove_reference_t<decltype(vkf->access[0])>>(r.access);
    if (vfc->unlock_frame)
        vfc->unlock_frame(fc, vkf);
}

void VulkanVideoDecoder::lockPair(AVFrame *f0, AVFrame *f1, VulkanLensFrame &lf0,
                                  VulkanLensFrame &lf1)
{
    lockFrame(f0, lf0);
    if (f1->data[0] == f0->data[0])
        lf1 = lf0;
    else
        lockFrame(f1, lf1);
}

void VulkanVideoDecoder::unlockPair(AVFrame *f0, AVFrame *f1, const VulkanLensFrameResult &r0,
                                    const VulkanLensFrameResult &r1)
{
    unlockFrame(f0, r0);
    if (f1->data[0] != f0->data[0])
        unlockFrame(f1, r1);
}

void VulkanVideoDecoder::freeFrame(AVFrame *&f) { av_frame_free(&f); }

VulkanVideoDecoder::QueueLock VulkanVideoDecoder::queueLock(uint32_t family, uint32_t index) const
{
    std::shared_ptr<void> keep = deviceKeepAlive();
    auto *dctx = reinterpret_cast<AVHWDeviceContext *>(m_hwDevice->data);
    auto *vk = reinterpret_cast<AVVulkanDeviceContext *>(dctx->hwctx);
    // Deprecated for VK_KHR_internally_synchronized_queues, which this
    // FFmpeg / driver pair doesn't offer; FFmpeg itself still locks with it.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    auto lockFn = vk->lock_queue;
    auto unlockFn = vk->unlock_queue;
#pragma GCC diagnostic pop
    return {[keep, dctx, lockFn, family, index] { lockFn(dctx, family, index); },
            [keep, dctx, unlockFn, family, index] { unlockFn(dctx, family, index); }};
}

std::shared_ptr<void> VulkanVideoDecoder::deviceKeepAlive() const
{
    if (!m_hwDevice)
        return nullptr;
    AVBufferRef *ref = av_buffer_ref(m_hwDevice);
    return std::shared_ptr<void>(ref, [](void *p) {
        auto *r = static_cast<AVBufferRef *>(p);
        av_buffer_unref(&r);
    });
}

} // namespace orbiscore
