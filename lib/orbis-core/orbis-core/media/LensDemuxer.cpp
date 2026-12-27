// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/LensDemuxer.h>
#include <orbis-core/media/StreamCompare.h>
#include <orbis-core/media/VulkanVideoDecoder.h> // VulkanCanDecode

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#ifndef _WIN32
#include <libavutil/hwcontext_vaapi.h>
#endif
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/mathematics.h>
#include <libavutil/rational.h>
}

#ifndef _WIN32
#include <va/va.h>
#endif

namespace orbiscore {

void DropUnread(AVFrame *&f)
{
#ifndef _WIN32
    if (f && f->format == AV_PIX_FMT_VAAPI && f->hw_frames_ctx) {
        // nvidia-vaapi-driver (0.0.19 and older at least) copies a decoded
        // picture into its surface on a thread of its own. Decoding into a
        // surface whose copy is still to come, it lets that copy mark the
        // new picture finished, and the reader gets the old one. Reading a
        // picture waits for its copy; this one nobody reads, and FFmpeg
        // decodes into its surface again as soon as it's freed. Not on other
        // drivers: a seek waiting for each picture it skips is slower (8 %
        // on 4K H.265 with a keyframe every two seconds).
        const auto *fc = reinterpret_cast<const AVHWFramesContext *>(f->hw_frames_ctx->data);
        VADisplay dpy = static_cast<const AVVAAPIDeviceContext *>(fc->device_ctx->hwctx)->display;
        const char *driver = vaQueryVendorString(dpy);
        if (driver && std::strstr(driver, "NVDEC"))
            vaSyncSurface(dpy, static_cast<VASurfaceID>(reinterpret_cast<uintptr_t>(f->data[3])));
    }
#endif
    av_frame_free(&f);
}

int NalLengthSize(const AVCodecParameters *par)
{
    const uint8_t *d = par ? par->extradata : nullptr;
    const int n = par ? par->extradata_size : 0;
    if (!d)
        return 0;
    // As FFmpeg's decoders tell the MP4 forms from a start-code stream's
    // parameter sets.
    if (par->codec_id == AV_CODEC_ID_H264 && n >= 7 && d[0] == 1)
        return (d[4] & 3) + 1;
    if (par->codec_id == AV_CODEC_ID_HEVC && n >= 23 && (d[0] || d[1] || d[2] > 1))
        return (d[21] & 3) + 1;
    return 0;
}

bool StripNalTrailingZeros(AVPacket *pkt, int nalLengthSize)
{
    if (!pkt || !pkt->data || nalLengthSize < 1 || nalLengthSize > 4)
        return false;
    const auto unitLength = [nalLengthSize](const uint8_t *p) {
        size_t n = 0;
        for (int i = 0; i < nalLengthSize; ++i)
            n = n << 8 | p[i];
        return n;
    };
    // Checked whole first: nothing is changed in a packet that doesn't parse.
    bool zeros = false;
    size_t at = 0;
    const size_t size = static_cast<size_t>(pkt->size);
    while (at < size) {
        if (size - at < static_cast<size_t>(nalLengthSize))
            return false;
        const size_t n = unitLength(pkt->data + at);
        at += nalLengthSize;
        if (n == 0 || n > size - at)
            return false;
        zeros = zeros || (n > 1 && pkt->data[at + n - 1] == 0);
        at += n;
    }
    if (!zeros)
        return true;
    if (av_packet_make_writable(pkt) < 0)
        return false;
    uint8_t *const d = pkt->data;
    size_t read = 0, write = 0;
    while (read < size) {
        const size_t n = unitLength(d + read);
        const uint8_t *unit = d + read + nalLengthSize;
        size_t kept = n;
        while (kept > 1 && unit[kept - 1] == 0)
            --kept;
        for (int i = 0; i < nalLengthSize; ++i)
            d[write + i] = static_cast<uint8_t>(kept >> (8 * (nalLengthSize - 1 - i)));
        // Moved only behind a unit that got shorter: a packet of one unit,
        // as cameras write them, is never copied.
        if (write != read)
            memmove(d + write + nalLengthSize, unit, kept);
        write += nalLengthSize + kept;
        read += nalLengthSize + n;
    }
    av_shrink_packet(pkt, static_cast<int>(write)); // and zeroes the padding after it
    return true;
}

namespace {
// `what`, then FFmpeg's message for `rc`.
std::string AvError(const std::string &what, int rc)
{
    char why[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(rc, why, sizeof(why));
    return what + ": " + why;
}

constexpr AVRational kMicros{1, 1000000};

// A frame's time in microseconds, rounded from its time base exactly: the
// one drainDecoder gives it (a still's are µs), else the stream's `tb`.
int64_t ptsUs(const AVFrame *f, AVRational tb)
{
    const int64_t p =
        (f->best_effort_timestamp == AV_NOPTS_VALUE) ? f->pts : f->best_effort_timestamp;
    const AVRational t = f->time_base.num > 0 && f->time_base.den > 0 ? f->time_base : tb;
    return (p == AV_NOPTS_VALUE) ? 0 : av_rescale_q(p, t, kMicros);
}

// Whether the decoder of a stream like this goes on with another codec header
// given with a packet (AV_PKT_DATA_NEW_EXTRADATA): FFmpeg's H.264 and HEVC do.
bool TakesNewHeader(const AVCodecParameters *par)
{
    return (par->codec_id == AV_CODEC_ID_H264 || par->codec_id == AV_CODEC_ID_HEVC) &&
           par->extradata_size > 0;
}

// The stream's matrix and range, as its VUI says. Where it doesn't: limited
// range, the HEVC / H.264 default when video_full_range_flag is absent, and
// BT.709, the HD matrix (every lens stream is HD). Logged, as is a matrix the
// stitch can't do.
YcbcrCoding StreamYcbcr(const AVCodecParameters *p, int index)
{
    YcbcrCoding c;
    const auto pf = static_cast<AVPixelFormat>(p->format);
    // yuvj* formats are full range by definition, whatever color_range says.
    if (p->color_range == AVCOL_RANGE_JPEG || pf == AV_PIX_FMT_YUVJ420P ||
        pf == AV_PIX_FMT_YUVJ422P || pf == AV_PIX_FMT_YUVJ444P)
        c.fullRange = true;
    else if (p->color_range == AVCOL_RANGE_MPEG)
        c.fullRange = false;
    else {
        c.fullRange = false;
        std::fprintf(stderr, "[insv] video stream %d doesn't say its range; taking limited\n",
                     index);
    }

    switch (p->color_space) {
    case AVCOL_SPC_BT709:
        c.matrix = YcbcrMatrix::Bt709;
        break;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
        c.matrix = YcbcrMatrix::Bt601;
        break;
    case AVCOL_SPC_BT2020_NCL:
        c.matrix = YcbcrMatrix::Bt2020;
        break;
    case AVCOL_SPC_BT2020_CL:
        c.matrix = YcbcrMatrix::Bt2020;
        std::fprintf(stderr,
                     "[insv] video stream %d is BT.2020 constant luminance; decoding it "
                     "as non-constant\n",
                     index);
        break;
    default: {
        c.matrix = YcbcrMatrix::Bt709;
        const char *name = av_color_space_name(p->color_space);
        std::fprintf(stderr, "[insv] video stream %d: %s matrix; taking BT.709\n", index,
                     p->color_space == AVCOL_SPC_UNSPECIFIED ? "no"
                     : name                                  ? name
                                                             : "unknown");
        break;
    }
    }
    return c;
}
} // namespace

void KeyframesAroundMs(AVFormatContext *fmt, int stream, int64_t timestampMs, int64_t &before,
                       int64_t &after)
{
    before = after = -1;
    if (!fmt || stream < 0 || stream >= static_cast<int>(fmt->nb_streams))
        return;
    AVStream *st = fmt->streams[stream];
    const int64_t ts = av_rescale_q(timestampMs, AVRational{1, 1000}, st->time_base);
    auto ms = [&](const AVIndexEntry *e) {
        return e ? MsOfUs(av_rescale_q(e->timestamp, st->time_base, AVRational{1, 1000000}))
                 : int64_t(-1);
    };
    before = ms(avformat_index_get_entry_from_timestamp(st, ts, AVSEEK_FLAG_BACKWARD));
    after = ms(avformat_index_get_entry_from_timestamp(st, ts, 0));
}

int64_t NearestKeyframeMs(AVFormatContext *fmt, int stream, int64_t timestampMs)
{
    if (!fmt || stream < 0 || stream >= static_cast<int>(fmt->nb_streams))
        return timestampMs;
    AVStream *st = fmt->streams[stream];
    const int64_t ts = av_rescale_q(timestampMs, AVRational{1, 1000}, st->time_base);
    // The keyframe at-or-before and the one after; keyframes only (no
    // AVSEEK_FLAG_ANY).
    const AVIndexEntry *before =
        avformat_index_get_entry_from_timestamp(st, ts, AVSEEK_FLAG_BACKWARD);
    const AVIndexEntry *after = avformat_index_get_entry_from_timestamp(st, ts, 0);
    const AVIndexEntry *best = before;
    if (!best || (after && after->timestamp - ts < ts - before->timestamp))
        best = after;
    if (!best)
        return timestampMs;
    return MsOfUs(av_rescale_q(best->timestamp, st->time_base, AVRational{1, 1000000}));
}

double KeyframeAtOrBeforeSec(AVFormatContext *fmt, int stream, int64_t timestampMs)
{
    if (!fmt || stream < 0 || stream >= static_cast<int>(fmt->nb_streams))
        return -1.0;
    AVStream *st = fmt->streams[stream];
    const int64_t ts = av_rescale_q(timestampMs, AVRational{1, 1000}, st->time_base);
    const AVIndexEntry *e = avformat_index_get_entry_from_timestamp(st, ts, AVSEEK_FLAG_BACKWARD);
    return e ? e->timestamp * av_q2d(st->time_base) : -1.0;
}

// A series of stills decoded ahead: `workers` threads, each with a decoder
// set up as the first part's (the open()'s set-up hook) and opening each
// photo itself, as the first part's container format, decode the parts
// from the one asked for on, `ahead` at most, while the reader takes them
// in order. A photo is checked against the first part's picture (size and
// pixel format), as a part's coding is.
class LensDemuxer::StillsAhead {
public:
    struct Source {
        std::string path;
        int stream = 0; // the n-th lens stream
        int64_t startUs = 0;
    };
    // `first`: the first part's stream, for the set-up hook; open as long as
    // this is (the demuxer never closes the first part's file of stills).
    StillsAhead(std::vector<Source> sources, const AVInputFormat *format, const AVStream *first,
                DecoderSetup setup)
        : m_sources(std::move(sources))
        , m_format(format)
        , m_stream(first)
        , m_setup(std::move(setup))
    {
        m_first = avcodec_parameters_alloc();
        if (m_first)
            avcodec_parameters_copy(m_first, first->codecpar);
        const unsigned cores = std::max(2u, std::thread::hardware_concurrency());
        // Each photo held decoded is a whole picture (106 MB on the X5).
        const size_t workers = std::clamp<size_t>(cores / 2, 2, 6);
        m_ahead = workers;
        for (size_t i = 0; i < workers; ++i)
            m_threads.emplace_back([this] { work(); });
    }
    ~StillsAhead()
    {
        {
            std::lock_guard<std::mutex> lk(m_mx);
            m_stop = true;
        }
        m_cv.notify_all();
        for (std::thread &t : m_threads)
            t.join();
        for (auto &[part, r] : m_done)
            av_frame_free(&r.frame);
        avcodec_parameters_free(&m_first);
    }

    // Part `part`'s picture, decoded ahead from it on; nullptr with `err`
    // set when it can't be (and dropped: asked again, it's decoded again).
    AVFrame *take(size_t part, std::string &err)
    {
        std::unique_lock<std::mutex> lk(m_mx);
        if (part != m_from) {
            m_from = part;
            // Decoded before for parts behind or too far ahead of it: gone.
            for (auto it = m_done.begin(); it != m_done.end();)
                if (it->first < m_from || it->first >= m_from + m_ahead) {
                    av_frame_free(&it->second.frame);
                    it = m_done.erase(it);
                } else {
                    ++it;
                }
        }
        m_cv.notify_all();
        m_doneCv.wait(lk, [&] { return m_done.count(part) > 0; });
        Result r = std::move(m_done[part]);
        m_done.erase(part);
        // On from the next one: the reader goes on in order.
        m_from = part + 1;
        m_cv.notify_all();
        err = r.err;
        return r.frame;
    }

private:
    struct Result {
        AVFrame *frame = nullptr;
        std::string err;
    };

    // The next part to decode: in the window from m_from, neither decoded
    // nor being decoded; m_sources.size() when there is none.
    size_t nextJob() const
    {
        for (size_t p = m_from; p < std::min(m_sources.size(), m_from + m_ahead); ++p)
            if (!m_done.count(p) && !m_busy.count(p))
                return p;
        return m_sources.size();
    }

    void work()
    {
        AVCodecContext *dec = nullptr;
        std::string setupErr;
        if (const AVCodec *codec = m_first ? avcodec_find_decoder(m_first->codec_id) : nullptr) {
            dec = avcodec_alloc_context3(codec);
            if (!dec || avcodec_parameters_to_context(dec, m_first) < 0 ||
                (m_setup && !m_setup(m_stream, codec, dec, setupErr)) ||
                avcodec_open2(dec, codec, nullptr) < 0) {
                avcodec_free_context(&dec);
                if (setupErr.empty())
                    setupErr = "no decoder for the photos";
            }
        } else {
            setupErr = "no decoder for the photos";
        }
        AVPacket *pkt = av_packet_alloc();
        for (;;) {
            size_t part = 0;
            {
                std::unique_lock<std::mutex> lk(m_mx);
                m_cv.wait(lk, [&] { return m_stop || nextJob() < m_sources.size(); });
                if (m_stop)
                    break;
                part = nextJob();
                m_busy.insert({part, true});
            }
            Result r;
            if (!dec || !pkt)
                r.err = setupErr.empty() ? std::string("out of memory") : setupErr;
            else
                r.frame = decode(dec, pkt, m_sources[part], r.err);
            std::lock_guard<std::mutex> lk(m_mx);
            m_busy.erase(part);
            // Still wanted (a seek may have moved on), else dropped.
            if (part >= m_from && part < m_from + m_ahead)
                m_done[part] = std::move(r);
            else
                av_frame_free(&r.frame);
            m_doneCv.notify_all();
            m_cv.notify_all();
        }
        av_packet_free(&pkt);
        avcodec_free_context(&dec);
    }

    // The photo at `src`, its one picture, at its part's start in µs.
    AVFrame *decode(AVCodecContext *dec, AVPacket *pkt, const Source &src, std::string &err) const
    {
        AVFormatContext *fmt = nullptr;
        if (const int rc = avformat_open_input(&fmt, src.path.c_str(), m_format, nullptr); rc < 0) {
            err = AvError("avformat_open_input failed", rc);
            return nullptr;
        }
        int streamIndex = -1;
        for (unsigned i = 0, n = 0; i < fmt->nb_streams && streamIndex < 0; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
                static_cast<int>(n++) == src.stream)
                streamIndex = static_cast<int>(i);
        AVFrame *frame = av_frame_alloc();
        avcodec_flush_buffers(dec);
        bool got = false;
        int rc = 0;
        if (streamIndex < 0)
            err = "no video stream " + std::to_string(src.stream);
        else if (!frame)
            err = "out of memory";
        while (err.empty() && !got) {
            rc = av_read_frame(fmt, pkt);
            if (rc == AVERROR_EOF) {
                avcodec_send_packet(dec, nullptr);
            } else if (rc < 0) {
                err = AvError("reading", rc);
                break;
            } else if (pkt->stream_index == streamIndex) {
                StripNalTrailingZeros(pkt, NalLengthSize(fmt->streams[streamIndex]->codecpar));
                rc = avcodec_send_packet(dec, pkt);
                av_packet_unref(pkt);
                if (rc < 0 && rc != AVERROR(EAGAIN)) {
                    err = AvError("decoding", rc);
                    break;
                }
            } else {
                av_packet_unref(pkt);
                continue;
            }
            rc = avcodec_receive_frame(dec, frame);
            if (rc == 0)
                got = true;
            else if (rc == AVERROR_EOF)
                err = "no picture in the file";
            else if (rc != AVERROR(EAGAIN))
                err = AvError("decoding", rc);
        }
        avformat_close_input(&fmt);
        if (got) {
            const std::vector<StreamDifference> diffs =
                ComparePicture(m_first->width, m_first->height, m_first->format, frame);
            if (!diffs.empty()) {
                got = false;
                err = "lens 0 isn't coded like the first part's: " + DescribeDifferences(diffs);
            }
        }
        if (!got) {
            av_frame_free(&frame);
            return nullptr;
        }
        frame->pts = frame->best_effort_timestamp = src.startUs;
        frame->time_base = kMicros;
        return frame;
    }

    const std::vector<Source> m_sources;
    const AVInputFormat *const m_format;
    const AVStream *const m_stream;
    AVCodecParameters *m_first = nullptr;
    const DecoderSetup m_setup;
    size_t m_ahead = 2;
    std::vector<std::thread> m_threads;
    std::mutex m_mx;
    std::condition_variable m_cv;     // a job to do, or stop
    std::condition_variable m_doneCv; // a part decoded
    bool m_stop = false;
    size_t m_from = 0;               // the window's first part
    std::map<size_t, Result> m_done; // decoded, not yet taken
    std::map<size_t, bool> m_busy;   // being decoded
};

LensDemuxer::LensDemuxer() = default;
LensDemuxer::~LensDemuxer() { close(); }

void LensDemuxer::clearFifos()
{
    for (auto &q : m_fifo) {
        while (!q.empty()) {
            DropUnread(q.front());
            q.pop_front();
        }
    }
}

void LensDemuxer::close()
{
    m_stillsAhead.reset();
    av_frame_free(&m_stillPeeked);
    m_stillNext = 0;
    m_setup = {};
    clearFifos();
    for (auto *&d : m_dec)
        avcodec_free_context(&d);
    m_dec.clear();
    m_header.clear();
    m_fifo.clear();
    m_streamEof.clear();
    if (m_pkt)
        av_packet_free(&m_pkt);
    for (Input &in : m_inputs)
        avformat_close_input(&in.fmt);
    m_inputs.clear();
    m_parts.clear();
    m_part = 0;
    m_lensInput.clear();
    m_videoStreamIndex.clear();
    m_lenses.clear();
    m_seekFromUs = kNoTime;
    m_lastReadUs = kNoTime;
    m_seekFailed.clear();
    m_shared = false;
    m_unpairedLogged = false;
    m_decoderFailed = false;
    m_partFormat = nullptr;
}

int LensDemuxer::openInput(const std::string &path, std::string &err, const Part *keep,
                           const AVInputFormat *format) const
{
    int index = -1;
    for (size_t i = 0; i < m_inputs.size() && index < 0; ++i)
        if (m_inputs[i].path == path)
            index = static_cast<int>(i);
    if (index >= 0 && m_inputs[index].fmt) {
        m_inputs[index].lastUse = ++m_useTick;
        return index;
    }
    AVFormatContext *fmt = nullptr;
    // The caller names the file: it knows which clip that is.
    if (const int rc = avformat_open_input(&fmt, path.c_str(), format, nullptr); rc < 0) {
        char why[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(rc, why, sizeof(why));
        err = std::string("avformat_open_input failed: ") + why;
        return -1;
    }
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        avformat_close_input(&fmt);
        err = "avformat_find_stream_info failed";
        return -1;
    }
    if (index < 0) {
        m_inputs.push_back(Input{path});
        index = static_cast<int>(m_inputs.size()) - 1;
    }
    Input &in = m_inputs[index];
    in.fmt = fmt;
    in.drainStarted = false;
    in.lastUse = ++m_useTick;
    closeSpareInputs(keep, index);
    return index;
}

void LensDemuxer::closeSpareInputs(const Part *keep, int also) const
{
    const auto kept = [&](int i) {
        const auto in = [i](const std::vector<int> &v) {
            return std::find(v.begin(), v.end(), i) != v.end();
        };
        return i == also || in(m_lensInput) || (keep && in(keep->lensInput));
    };
    for (;;) {
        int open = 0, oldest = -1;
        for (size_t i = 0; i < m_inputs.size(); ++i) {
            if (!m_inputs[i].fmt)
                continue;
            ++open;
            if (!kept(static_cast<int>(i)) &&
                (oldest < 0 || m_inputs[i].lastUse < m_inputs[oldest].lastUse))
                oldest = static_cast<int>(i);
        }
        if (open <= kMaxOpenFiles || oldest < 0)
            return;
        // Its part's streams are found again when it is opened again (ensurePart).
        avformat_close_input(&m_inputs[oldest].fmt);
    }
}

int LensDemuxer::openFileCount() const
{
    return static_cast<int>(std::count_if(m_inputs.begin(), m_inputs.end(),
                                          [](const Input &in) { return in.fmt != nullptr; }));
}

namespace {
// What InsvStreamInfo::pictureBytes says. A stream that doesn't name its
// pixel format is sized as 4:2:0 at its bit depth, logged.
int64_t PictureBytes(const AVCodecParameters *par, int bitDepth, int index)
{
    const int n = av_image_get_buffer_size(static_cast<AVPixelFormat>(par->format), par->width,
                                           par->height, 1);
    if (n > 0)
        return n;
    std::fprintf(
        stderr, "[insv] video stream %d doesn't say its pixel format; sizing it as 4:2:0\n", index);
    return int64_t(par->width) * par->height * 3 / 2 * (bitDepth > 8 ? 2 : 1);
}
} // namespace

bool LensDemuxer::addLens(int input, int streamIndex, const DecoderSetup &setup, std::string &err)
{
    AVStream *st = m_inputs[input].fmt->streams[streamIndex];
    InsvStreamInfo info;
    info.width = st->codecpar->width;
    if (const AVPixFmtDescriptor *d =
            av_pix_fmt_desc_get(static_cast<AVPixelFormat>(st->codecpar->format)))
        info.bitDepth = d->comp[0].depth;
    info.ycbcr = StreamYcbcr(st->codecpar, streamIndex);
    info.height = st->codecpar->height;
    info.pictureBytes = PictureBytes(st->codecpar, info.bitDepth, streamIndex);
    const AVRational fr = st->avg_frame_rate;
    if (fr.num <= 0 || fr.den <= 0) {
        err = "no frame rate in video stream " + std::to_string(streamIndex);
        return false;
    }
    info.fps = av_q2d(fr);
    const AVFormatContext *fmt = m_inputs[input].fmt;
    if (st->duration != AV_NOPTS_VALUE) {
        info.durationMs = static_cast<int64_t>(st->duration * av_q2d(st->time_base) * 1000.0);
        info.durationUs = av_rescale_q(st->duration, st->time_base, AVRational{1, 1000000});
    } else if (fmt->duration != AV_NOPTS_VALUE) {
        info.durationMs = fmt->duration / (AV_TIME_BASE / 1000);
        info.durationUs = fmt->duration;
    }

    const AVCodec *dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) {
        err = "no decoder for video stream " + std::to_string(streamIndex);
        return false;
    }
    AVCodecContext *ctx = avcodec_alloc_context3(dec);
    if (!ctx) {
        err = "out of memory for the decoder of video stream " + std::to_string(streamIndex);
        return false;
    }
    if (const int rc = avcodec_parameters_to_context(ctx, st->codecpar); rc < 0) {
        avcodec_free_context(&ctx);
        err = AvError("setting up the decoder of video stream " + std::to_string(streamIndex), rc);
        return false;
    }
    if (setup && !setup(st, dec, ctx, err)) {
        avcodec_free_context(&ctx);
        return false;
    }
    if (avcodec_open2(ctx, dec, nullptr) < 0) {
        avcodec_free_context(&ctx);
        err = "avcodec_open2 failed for video stream " + std::to_string(streamIndex);
        return false;
    }
    m_lensInput.push_back(input);
    m_videoStreamIndex.push_back(streamIndex);
    m_lenses.push_back(info);
    m_dec.push_back(ctx);
    const AVCodecParameters *par = st->codecpar;
    m_header.emplace_back(par->extradata, par->extradata + par->extradata_size);
    return true;
}

int64_t LensDemuxer::pairPictureBytes() const
{
    if (m_lenses.empty())
        return 0;
    return m_lenses[0].pictureBytes +
           (lensCount() > 1 && decoderOf(1) != 0 ? m_lenses[1].pictureBytes : 0);
}

bool LensDemuxer::finishOpen(std::string &err)
{
    if (m_dec.empty()) {
        err = "no video streams";
        close();
        return false;
    }
    m_fifo.resize(m_dec.size());
    m_streamEof.assign(m_dec.size(), 0);
    m_pkt = av_packet_alloc();
    if (!m_pkt) {
        err = "out of memory";
        close();
        return false;
    }
    return true;
}

namespace {
// A video stream that is a lens's picture: not a cover picture or a run of
// thumbnails, which some cameras store as video streams of their own (the
// DJI Avata 360's MJPEG cover, flagged attached_pic).
bool isLensStream(const AVStream *st)
{
    return st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
           !(st->disposition & (AV_DISPOSITION_ATTACHED_PIC | AV_DISPOSITION_TIMED_THUMBNAILS));
}
} // namespace

bool LensDemuxer::open(const std::string &path, const DecoderSetup &setup, std::string &err)
{
    close();
    if (openInput(path, err) < 0)
        return false;
    const AVFormatContext *fmt = m_inputs[0].fmt;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        if (!isLensStream(fmt->streams[i]))
            continue;
        if (!addLens(0, static_cast<int>(i), setup, err)) {
            close();
            return false;
        }
    }
    Part part;
    for (size_t l = 0; l < m_lensInput.size(); ++l) {
        // Each video stream a lens, in order (the n-th lens stream).
        part.sources.push_back({path, static_cast<int>(l)});
    }
    part.opened = true;
    part.lensInput = m_lensInput;
    part.lensStream = m_videoStreamIndex;
    part.offset.assign(m_lensInput.size(), 0);
    m_parts.push_back(std::move(part));
    return finishOpen(err);
}

bool LensDemuxer::open(const std::vector<LensSource> &lenses, const DecoderSetup &setup,
                       std::string &err)
{
    return open(std::vector<ClipPart>{{0, lenses}}, setup, err);
}

bool LensDemuxer::openPart(Part &part, const DecoderSetup *setup, std::string &failedPath,
                           std::string &err) const
{
    const std::vector<LensSource> &lenses = part.sources;
    if (!setup && lenses.size() != m_dec.size()) {
        err = "a part has " + std::to_string(lenses.size()) + " lenses, the first " +
              std::to_string(m_dec.size());
        return false;
    }
    part.lensInput.clear();
    part.lensStream.clear();
    part.offset.clear();
    for (size_t l = 0; l < lenses.size(); ++l) {
        const LensSource &src = lenses[l];
        failedPath = src.path;
        const int input = openInput(src.path, err, &part, setup ? nullptr : m_partFormat);
        if (input < 0)
            return false;
        // The n-th lens stream of the file.
        const AVFormatContext *fmt = m_inputs[input].fmt;
        int streamIndex = -1;
        for (unsigned i = 0, n = 0; i < fmt->nb_streams && streamIndex < 0; ++i)
            if (isLensStream(fmt->streams[i]) && static_cast<int>(n++) == src.stream)
                streamIndex = static_cast<int>(i);
        if (streamIndex < 0) {
            err = "no video stream " + std::to_string(src.stream);
            return false;
        }
        if (setup) {
            // Only the first part's: open() isn't const.
            if (!const_cast<LensDemuxer *>(this)->addLens(input, streamIndex, *setup, err))
                return false;
        } else {
            // The first part's decoders go on into this one: it must be
            // coded alike. Its codec header may differ (an Insta360 X4
            // writes each file's own bitrate limits there): the decoders
            // get it with the part's first packet (giveHeader).
            std::vector<StreamDifference> diffs =
                CompareLensStreams(lensStream(static_cast<int>(l)), fmt->streams[streamIndex]);
            const bool onlyHeader =
                std::all_of(diffs.begin(), diffs.end(),
                            [](const StreamDifference &d) { return d.field == kCodecHeaderField; });
            if (onlyHeader && TakesNewHeader(fmt->streams[streamIndex]->codecpar))
                diffs.clear();
            if (!diffs.empty()) {
                err = "lens " + std::to_string(l) +
                      " isn't coded like the first part's: " + DescribeDifferences(diffs);
                return false;
            }
        }
        part.lensInput.push_back(input);
        part.lensStream.push_back(streamIndex);
    }
    for (size_t l = 0; l < part.lensInput.size(); ++l)
        part.offset.push_back(av_rescale_q(part.startUs, AVRational{1, 1000000},
                                           lensStream(static_cast<int>(l))->time_base));
    part.opened = true;
    return true;
}

bool LensDemuxer::ensurePart(size_t p, std::string &err) const
{
    Part &part = m_parts[p];
    if (part.opened) {
        bool open = true;
        for (const int i : part.lensInput)
            open = open && m_inputs[i].fmt;
        if (open) {
            for (const int i : part.lensInput)
                m_inputs[i].lastUse = ++m_useTick;
            return true;
        }
    }
    std::string failedPath;
    if (openPart(part, nullptr, failedPath, err))
        return true;
    part.opened = false;
    err += " (part " + std::to_string(p + 1) + ")";
    if (failedPath != m_parts[0].sources[0].path)
        err += ": " + failedPath;
    return false;
}

bool LensDemuxer::open(const std::vector<ClipPart> &parts, const DecoderSetup &setup,
                       std::string &err)
{
    close();
    if (parts.empty() || parts.front().lenses.empty()) {
        err = "no lenses to open";
        return false;
    }
    // Two lenses in one stream: one decoder for both, in every part.
    const auto sharesStream = [](const std::vector<LensSource> &l) {
        return l.size() == 2 && l[0].path == l[1].path && l[0].stream == l[1].stream;
    };
    const bool shared = sharesStream(parts.front().lenses);
    for (const ClipPart &p : parts) {
        if (sharesStream(p.lenses) != shared) {
            err = "the parts don't hold their lenses alike";
            return false;
        }
        if ((p.stillUs > 0) != (parts.front().stillUs > 0)) {
            err = "some parts are still pictures and some aren't";
            return false;
        }
    }
    // A still is one picture, read ahead whole (StillsAhead): both lenses in it.
    if (parts.front().stillUs > 0 && !shared && parts.front().lenses.size() > 1) {
        err = "still pictures with a file per lens aren't supported";
        return false;
    }
    m_setup = setup;
    for (const ClipPart &cp : parts) {
        Part part;
        part.startUs = cp.startUs;
        part.durationUs = cp.stillUs;
        part.still = cp.stillUs > 0;
        part.sources = shared ? std::vector<LensSource>{cp.lenses[0]} : cp.lenses;
        m_parts.push_back(std::move(part));
    }
    // The first part's decoders, and the last part for the clip's length;
    // the rest when they're reached (ensurePart). The first part's first
    // file is the clip's, which the caller names; another one is named here.
    std::string failedPath;
    if (!openPart(m_parts[0], &setup, failedPath, err)) {
        if (failedPath != m_parts[0].sources[0].path)
            err += ": " + failedPath;
        close();
        return false;
    }
    m_lensInput = m_parts[0].lensInput;
    m_videoStreamIndex = m_parts[0].lensStream;
    m_partFormat = m_inputs[m_lensInput[0]].fmt->iformat;
    if (m_parts.size() > 1 && !ensurePart(m_parts.size() - 1, err)) {
        close();
        return false;
    }
    // Stills: as many frames a second as they show for, over the series
    // (30 exactly where each shows 33333 or 33334 µs), and the series as
    // long as its last one's end.
    if (m_parts[0].still) {
        const int64_t endUs = m_parts.back().startUs + m_parts.back().durationUs;
        for (InsvStreamInfo &info : m_lenses) {
            info.fps = static_cast<double>(m_parts.size()) * 1e6 /
                       static_cast<double>(endUs - m_parts[0].startUs);
            info.durationUs = endUs;
            info.durationMs = info.durationUs / 1000;
        }
    } else if (m_parts.size() > 1)
        // A clip in parts is as long as its last part's end.
        for (size_t l = 0; l < m_lenses.size(); ++l) {
            const Part &last = m_parts.back();
            const AVFormatContext *fmt = m_inputs[last.lensInput[l]].fmt;
            const AVStream *st = fmt->streams[last.lensStream[l]];
            int64_t us = 0;
            if (st->duration != AV_NOPTS_VALUE)
                us = av_rescale_q(st->duration, st->time_base, AVRational{1, 1000000});
            else if (fmt->duration != AV_NOPTS_VALUE)
                us = fmt->duration;
            m_lenses[l].durationUs = last.startUs + us;
            m_lenses[l].durationMs = m_lenses[l].durationUs / 1000;
        }
    m_shared = shared;
    return finishOpen(err);
}

AVStream *LensDemuxer::lensStream(int lens) const
{
    return m_inputs[m_lensInput[lens]].fmt->streams[m_videoStreamIndex[lens]];
}

int LensDemuxer::streamToLens(int input, int streamIndex) const
{
    for (size_t l = 0; l < m_videoStreamIndex.size(); ++l)
        if (m_lensInput[l] == input && m_videoStreamIndex[l] == streamIndex)
            return static_cast<int>(l);
    return -1;
}

bool LensDemuxer::drainDecoder(int lens, std::string &err)
{
    for (;;) {
        AVFrame *frm = av_frame_alloc();
        if (!frm) {
            err = "out of memory decoding lens " + std::to_string(lens) + where(m_lensInput[lens]);
            return false;
        }
        const int r = avcodec_receive_frame(m_dec[lens], frm);
        if (r < 0) {
            av_frame_free(&frm);
            if (r == AVERROR_EOF)
                m_streamEof[lens] = 1;
            else if (r != AVERROR(EAGAIN)) {
                m_decoderFailed = true;
                err =
                    AvError("decoding lens " + std::to_string(lens) + where(m_lensInput[lens]), r);
                return false;
            }
            return true;
        }
        // Into clip time: a later part's frames count from its own start.
        // (A still's come from StillsAhead, timed there.)
        if (const int64_t off = m_parts[m_part].offset[lens]; off != 0) {
            if (frm->pts != AV_NOPTS_VALUE)
                frm->pts += off;
            if (frm->best_effort_timestamp != AV_NOPTS_VALUE)
                frm->best_effort_timestamp += off;
        }
        frm->time_base = lensStream(lens)->time_base;
        m_fifo[lens].push_back(frm);
    }
}

bool LensDemuxer::sendPacket(int lens, const AVPacket *pkt, std::string &err)
{
    int s = avcodec_send_packet(m_dec[lens], pkt);
    if (s == AVERROR(EAGAIN)) { // decoder full -- make room, then once more
        if (!drainDecoder(lens, err))
            return false;
        // Emptied, a decoder takes input: FFmpeg never refuses both ways.
        s = avcodec_send_packet(m_dec[lens], pkt);
    }
    if (!pkt && s == AVERROR_EOF) // flushing already (a read retried after an error)
        return true;
    if (s < 0) {
        m_decoderFailed = true;
        err = AvError("decoding lens " + std::to_string(lens) + where(m_lensInput[lens]), s);
        return false;
    }
    return true;
}

bool LensDemuxer::giveHeader(int lens, AVPacket *pkt, std::string &err)
{
    const AVCodecParameters *par = lensStream(lens)->codecpar;
    std::vector<uint8_t> &has = m_header[lens];
    const size_t n = static_cast<size_t>(std::max(par->extradata_size, 0));
    if (n == 0 || (n == has.size() && std::memcmp(par->extradata, has.data(), n) == 0))
        return true;
    uint8_t *side = av_packet_new_side_data(pkt, AV_PKT_DATA_NEW_EXTRADATA, n);
    if (!side) {
        err = "out of memory decoding lens " + std::to_string(lens) + where(m_lensInput[lens]);
        return false;
    }
    std::memcpy(side, par->extradata, n);
    has.assign(par->extradata, par->extradata + n);
    return true;
}

std::string LensDemuxer::where(int input) const
{
    std::string w = " of " + m_inputs[input].path;
    if (m_lastReadUs != kNoTime)
        w += " after " + std::to_string(MsOfUs(m_lastReadUs)) + " ms";
    return w;
}

bool LensDemuxer::pumpOnce(int input, std::string &err)
{
    Input &in = m_inputs[input];
    const auto drainAll = [&] {
        for (size_t l = 0; l < m_dec.size(); ++l)
            if (m_lensInput[l] == input && !drainDecoder(static_cast<int>(l), err))
                return false;
        // Flushed and emptied, every decoder of the file is at its end; one
        // that still wants input would leave the read waiting for ever.
        for (size_t l = 0; l < m_dec.size(); ++l)
            if (m_lensInput[l] == input && !m_streamEof[l]) {
                m_decoderFailed = true;
                err = "lens " + std::to_string(l) + "'s decoder stalled at the end" + where(input);
                return false;
            }
        return true;
    };
    if (in.drainStarted)
        return drainAll();
    const int r = av_read_frame(in.fmt, m_pkt);
    if (r == AVERROR_EOF) {
        // At the file's end: the frames the decoders still hold come out.
        for (size_t l = 0; l < m_dec.size(); ++l)
            if (m_lensInput[l] == input && !sendPacket(static_cast<int>(l), nullptr, err))
                return false;
        in.drainStarted = true;
        return drainAll();
    }
    if (r < 0) {
        // Not the end: a damaged file or a failing disk. Reported, and the
        // file isn't taken as read to its end -- a read after this one
        // tries again where it failed.
        err = AvError("reading" + where(input), r);
        return false;
    }
    const int lens = streamToLens(input, m_pkt->stream_index);
    if (lens >= 0)
        StripNalTrailingZeros(m_pkt, NalLengthSize(in.fmt->streams[m_pkt->stream_index]->codecpar));
    const bool sent = lens < 0 || (giveHeader(lens, m_pkt, err) && sendPacket(lens, m_pkt, err) &&
                                   drainDecoder(lens, err));
    if (!sent)
        m_header[lens].clear(); // it may not have taken it: given again
    av_packet_unref(m_pkt);
    return sent;
}

void LensDemuxer::resetDecoders()
{
    for (auto *d : m_dec)
        avcodec_flush_buffers(d);
    clearFifos();
    for (Input &in : m_inputs)
        in.drainStarted = false;
    std::fill(m_streamEof.begin(), m_streamEof.end(), 0);
}

size_t LensDemuxer::partAt(int64_t timestampMs) const { return partAtUs(timestampMs * 1000); }

size_t LensDemuxer::partAtUs(int64_t us) const
{
    size_t p = 0;
    while (p + 1 < m_parts.size() && m_parts[p + 1].startUs <= us)
        ++p;
    return p;
}

void LensDemuxer::usePart(size_t part)
{
    // Opened by the caller (ensurePart).
    m_part = part;
    m_lensInput = m_parts[part].lensInput;
    m_videoStreamIndex = m_parts[part].lensStream;
}

void LensDemuxer::partKeyframes(size_t part, int64_t timestampMs, int64_t &before,
                                int64_t &after) const
{
    if (const Part &pt = m_parts[part]; pt.still) { // its one frame; no file opened
        const int64_t us = timestampMs * 1000;
        before = us >= pt.startUs ? pt.startUs : kNoKeyframe;
        after = us <= pt.startUs ? pt.startUs : kNoKeyframe;
        return;
    }
    std::string err;
    if (!ensurePart(part, err)) {
        // Unknown here; the seek or read that goes there says why.
        before = after = kNoKeyframe;
        return;
    }
    const Part &pt = m_parts[part];
    AVStream *st = m_inputs[pt.lensInput[0]].fmt->streams[pt.lensStream[0]];
    const int64_t ts = av_rescale_q(timestampMs, AVRational{1, 1000}, st->time_base) - pt.offset[0];
    // Keyframes only (no AVSEEK_FLAG_ANY).
    const AVIndexEntry *b = avformat_index_get_entry_from_timestamp(st, ts, AVSEEK_FLAG_BACKWARD);
    const AVIndexEntry *a = avformat_index_get_entry_from_timestamp(st, ts, 0);
    before = b ? av_rescale_q(b->timestamp + pt.offset[0], st->time_base, kMicros) : kNoKeyframe;
    after = a ? av_rescale_q(a->timestamp + pt.offset[0], st->time_base, kMicros) : kNoKeyframe;
}

void LensDemuxer::keyframesAround(int64_t timestampMs, int64_t &before, int64_t &after) const
{
    const size_t p = partAt(timestampMs);
    partKeyframes(p, timestampMs, before, after);
    int64_t unused = 0;
    if (after == kNoKeyframe && p + 1 < m_parts.size())
        partKeyframes(p + 1, m_parts[p + 1].startUs / 1000, unused, after);
    if (before == kNoKeyframe && p > 0)
        partKeyframes(p - 1, m_parts[p].startUs / 1000 - 1, before, unused);
}

void LensDemuxer::keyframesAroundMs(int64_t timestampMs, int64_t &before, int64_t &after) const
{
    if (m_dec.empty()) {
        before = after = -1;
        return;
    }
    if (m_parts.size() == 1) {
        KeyframesAroundMs(m_inputs[m_lensInput[0]].fmt, m_videoStreamIndex[0], timestampMs, before,
                          after);
        return;
    }
    int64_t b = 0, a = 0;
    keyframesAround(timestampMs, b, a);
    const auto ms = [](int64_t us) { return us == kNoKeyframe ? int64_t(-1) : MsOfUs(us); };
    before = ms(b);
    after = ms(a);
}

int64_t LensDemuxer::nearestKeyframeMs(int64_t timestampMs) const
{
    if (m_dec.empty())
        return timestampMs;
    if (m_parts.size() == 1)
        return NearestKeyframeMs(m_inputs[m_lensInput[0]].fmt, m_videoStreamIndex[0], timestampMs);
    int64_t before = 0, after = 0;
    keyframesAround(timestampMs, before, after);
    const int64_t ts = timestampMs * 1000;
    int64_t best = before;
    if (best == kNoKeyframe || (after != kNoKeyframe && after - ts < ts - before))
        best = after;
    if (best == kNoKeyframe)
        return timestampMs;
    return MsOfUs(best);
}

bool LensDemuxer::seekTo(int64_t timestampMs, std::string &err)
{
    return seekToUs(FirstUsOfMs(timestampMs), err);
}

bool LensDemuxer::seekToUs(int64_t fromUs, std::string &err)
{
    if (m_dec.empty()) {
        err = "seekTo before open";
        return false;
    }
    const int64_t at = std::max<int64_t>(0, fromUs);
    if (m_parts[0].still) {
        // The first still at or after the target (the end past the last);
        // the read-ahead starts there when it's read. No file is touched.
        size_t p = partAtUs(at);
        if (m_parts[p].startUs < at)
            ++p;
        m_stillNext = p;
        av_frame_free(&m_stillPeeked);
        m_lastReadUs = kNoTime;
        m_seekFromUs = kNoTime;
        m_seekFailed.clear();
        return true;
    }
    // Ahead of the last frame read with no keyframe in between: the seek would
    // land on the keyframe this GOP started from and decode more frames than
    // carrying on from here (frame steps, short forward scrubs). Lens 0's
    // keyframes decide; with a file per lens, carrying on is right for the
    // other one too, just not always the cheaper way.
    // Only within the part being read: another part's files start over.
    const size_t part = partAtUs(at);
    if (m_lastReadUs != kNoTime && fromUs > m_lastReadUs && part == m_part) {
        const int64_t atMs = at / 1000; // at or before the frame wanted
        double kf = -1.0;
        if (m_parts.size() == 1) {
            kf = KeyframeAtOrBeforeSec(m_inputs[m_lensInput[0]].fmt, m_videoStreamIndex[0], atMs);
        } else {
            int64_t before = 0, unused = 0;
            partKeyframes(part, atMs, before, unused);
            if (before != kNoKeyframe)
                kf = before / 1e6;
        }
        if (kf >= 0 && std::llround(kf * 1e6) <= m_lastReadUs) {
            m_seekFromUs = fromUs;
            return true;
        }
    }
    m_lastReadUs = kNoTime;
    if (!ensurePart(part, err)) {
        // No file of the part to read: no read may go on (see seekTo in the
        // header).
        resetDecoders();
        m_seekFailed = err;
        return false;
    }
    usePart(part);
    // In the part's own time. To the end of the window the frame wanted
    // lies in (it is the only frame there): a keyframe there is landed on,
    // not the one before it, as a seek to the start of the window would.
    const double fps = m_lenses.empty() ? 0.0 : m_lenses[0].fps;
    const int64_t windowUs = fps > 0.0 ? std::max<int64_t>(0, std::llround(1e6 / fps) - 1) : 0;
    const int64_t targetUs = std::max<int64_t>(0, at + windowUs - m_parts[part].startUs);
    for (size_t i = 0; i < m_inputs.size(); ++i) {
        const std::vector<int> &ins = m_parts[part].lensInput;
        if (std::find(ins.begin(), ins.end(), static_cast<int>(i)) == ins.end())
            continue;
        Input &in = m_inputs[i];
        if (const int rc = av_seek_frame(in.fmt, -1, targetUs, AVSEEK_FLAG_BACKWARD); rc < 0) {
            err = AvError("seeking to " + std::to_string(MsOfUs(fromUs)) + " ms", rc);
            if (in.path != m_inputs[m_parts[0].lensInput[0]].path)
                err += " (" + in.path + ")";
            // The files before this one have moved, this one hasn't: no
            // read may go on from here (see seekTo in the header).
            resetDecoders();
            m_seekFailed = err;
            return false;
        }
    }
    resetDecoders();
    m_seekFailed.clear();
    m_seekFromUs = fromUs;
    return true;
}

bool LensDemuxer::nextPart(std::string &err)
{
    err.clear();
    if (m_part + 1 >= m_parts.size())
        return false;
    // Every lens of this part to its end, so the decoders can start over;
    // a lens's frames left without a partner (a file a frame longer than
    // the other) go with it.
    for (size_t l = 0; l < m_dec.size(); ++l)
        while (!m_streamEof[l])
            if (!pumpOnce(m_lensInput[l], err))
                return false;
    // The next part's files to their start before going on into them: if
    // one can't (or can't be opened), this part stays the one read (at its
    // end), and the next read tries again.
    if (!ensurePart(m_part + 1, err))
        return false;
    for (const int i : m_parts[m_part + 1].lensInput) {
        Input &in = m_inputs[i];
        if (const int rc = av_seek_frame(in.fmt, -1, 0, AVSEEK_FLAG_BACKWARD); rc < 0) {
            err = AvError("seeking to the start of " + in.path, rc);
            return false;
        }
    }
    usePart(m_part + 1);
    resetDecoders();
    return true;
}

void LensDemuxer::dropStale(int lens)
{
    const AVRational tb = lensStream(lens)->time_base;
    while (!m_fifo[lens].empty() && m_seekFromUs != kNoTime &&
           ptsUs(m_fifo[lens].front(), tb) < m_seekFromUs) {
        AVFrame *f = popFront(lens);
        DropUnread(f);
    }
}

void LensDemuxer::dropUnpaired(int lens, int64_t otherUs)
{
    AVFrame *f = popFront(lens);
    if (!m_unpairedLogged) {
        m_unpairedLogged = true;
        std::fprintf(stderr,
                     "[insv] lens %d's frame at %lld ms has no lens %d frame (its next is at "
                     "%lld ms): left out%s; further ones not logged\n",
                     lens, static_cast<long long>(MsOfUs(ptsUs(f, lensStream(lens)->time_base))),
                     1 - lens, static_cast<long long>(MsOfUs(otherUs)),
                     where(m_lensInput[lens]).c_str());
    }
    DropUnread(f);
}

AVFrame *LensDemuxer::popFront(int lens)
{
    AVFrame *f = m_fifo[lens].front();
    m_fifo[lens].pop_front();
    return f;
}

bool LensDemuxer::nextStill(AVFrame *&out, std::string &err)
{
    err.clear();
    out = nullptr;
    if (m_stillPeeked) {
        std::swap(out, m_stillPeeked);
        return true;
    }
    if (m_stillNext >= m_parts.size())
        return false;
    if (!m_stillsAhead) {
        std::vector<StillsAhead::Source> sources;
        for (const Part &p : m_parts)
            sources.push_back({p.sources[0].path, p.sources[0].stream, p.startUs});
        m_stillsAhead = std::make_unique<StillsAhead>(
            std::move(sources), m_partFormat,
            m_inputs[m_parts[0].lensInput[0]].fmt->streams[m_parts[0].lensStream[0]], m_setup);
    }
    out = m_stillsAhead->take(m_stillNext, err);
    if (!out) {
        // As ensurePart names a part that won't open.
        err += " (part " + std::to_string(m_stillNext + 1) + ")";
        if (m_stillNext > 0)
            err += ": " + m_parts[m_stillNext].sources[0].path;
        return false;
    }
    ++m_stillNext;
    return true;
}

bool LensDemuxer::readNextPair(AVFrame *&out0, AVFrame *&out1, FramePts *pts, std::string &err)
{
    m_decoderFailed = false;
    if (lensCount() < 2) {
        err = "readNextPair requires 2 lens streams, have " + std::to_string(m_dec.size());
        return false;
    }
    if (m_parts[0].still) {
        if (!nextStill(out0, err))
            return false;
        out1 = av_frame_clone(out0);
        if (!out1) {
            av_frame_free(&out0);
            err = "out of memory";
            return false;
        }
        m_lastReadUs = ptsUs(out0, lensStream(0)->time_base);
        if (pts) {
            pts->ms = MsOfUs(m_lastReadUs);
            pts->us = m_lastReadUs;
        }
        return true;
    }
    if (!m_seekFailed.empty()) {
        err = m_seekFailed;
        return false;
    }
    const int d1 = decoderOf(1);
    // Two lenses' frames less than half a frame apart show the same moment.
    // Every camera read so far gives both lenses the same times, frame for
    // frame; the tolerance only absorbs two time bases' rounding.
    const int64_t halfFrameUs = std::llround(5e5 / m_lenses[0].fps);
    for (;;) {
        dropStale(0);
        dropStale(d1);
        if (!m_fifo[0].empty() && !m_fifo[d1].empty()) {
            if (d1 == 0)
                break; // one stream: the pair is one frame
            const int64_t t0 = ptsUs(m_fifo[0].front(), lensStream(0)->time_base);
            const int64_t t1 = ptsUs(m_fifo[1].front(), lensStream(1)->time_base);
            if (std::abs(t0 - t1) < halfFrameUs)
                break;
            // The earlier of the two has no partner: each lens's frames come
            // in time order, and the other lens's next one is later. Pairing
            // by position instead would stitch two moments for the rest of
            // the clip (a damaged file, a frame a decoder lost).
            dropUnpaired(t0 < t1 ? 0 : 1, std::max(t0, t1));
            continue;
        }
        const bool ex0 = m_streamEof[0] && m_fifo[0].empty();
        const bool ex1 = m_streamEof[d1] && m_fifo[d1].empty();
        if (ex0 || ex1) {
            if (nextPart(err))
                continue;
            return false; // `err` empty: a clean end of stream
        }
        // The file of a lens still waiting for its frame (the same one for
        // both lenses of one file).
        if (!pumpOnce(m_lensInput[m_fifo[0].empty() ? 0 : d1], err))
            return false;
    }
    out0 = popFront(0);
    out1 = d1 == 0 ? av_frame_clone(out0) : popFront(1);
    if (!out1) {
        av_frame_free(&out0);
        err = "out of memory";
        return false;
    }
    m_seekFromUs = kNoTime; // satisfied by this pair
    m_lastReadUs = ptsUs(out0, lensStream(0)->time_base);
    if (pts) {
        pts->ms = MsOfUs(m_lastReadUs);
        pts->us = m_lastReadUs;
    }
    return true;
}

bool LensDemuxer::readNextFrame(int lens, AVFrame *&out, std::string &err)
{
    if (lens < 0 || lens >= lensCount()) {
        err = "lens index " + std::to_string(lens) + " out of range";
        return false;
    }
    if (m_parts[0].still) {
        if (!nextStill(out, err))
            return false;
        m_lastReadUs = ptsUs(out, lensStream(0)->time_base);
        return true;
    }
    if (!m_seekFailed.empty()) {
        err = m_seekFailed;
        return false;
    }
    lens = decoderOf(lens);
    for (;;) {
        dropStale(lens);
        if (!m_fifo[lens].empty())
            break;
        if (m_streamEof[lens]) {
            if (nextPart(err))
                continue;
            return false; // `err` empty: a clean end of stream
        }
        if (!pumpOnce(m_lensInput[lens], err))
            return false;
    }
    out = popFront(lens);
    m_seekFromUs = kNoTime;
    // The shortcut in seekTo reads lens 0's keyframes.
    m_lastReadUs = lens == 0 ? ptsUs(out, lensStream(0)->time_base) : kNoTime;
    return true;
}

AVFrame *LensDemuxer::peekFrame(int lens, std::string *err)
{
    if (lens < 0 || lens >= lensCount())
        return nullptr;
    if (m_parts[0].still) {
        std::string e;
        if (!m_stillPeeked && !nextStill(m_stillPeeked, e)) {
            if (err)
                *err = e;
            return nullptr;
        }
        return m_stillPeeked;
    }
    if (!m_seekFailed.empty()) {
        if (err)
            *err = m_seekFailed;
        return nullptr;
    }
    lens = decoderOf(lens);
    std::string e;
    for (;;) {
        dropStale(lens);
        if (!m_fifo[lens].empty())
            return m_fifo[lens].front();
        if (m_streamEof[lens] && nextPart(e))
            continue;
        if (m_streamEof[lens] || !e.empty() || !pumpOnce(m_lensInput[lens], e)) {
            if (err)
                *err = e;
            return nullptr;
        }
    }
}

LensDemuxer::DecoderSetup CpuDecoderSetup()
{
    return [](const AVStream *, const AVCodec *, AVCodecContext *ctx, std::string &) {
        ctx->thread_count = 0; // let FFmpeg pick; frame+slice threading
        return true;
    };
}

namespace {
// get_format for the hardware decoders: the device's own format or nothing.
// FFmpeg offers the software format too, and asks again without the
// hardware when its decoder can't start; taking neither makes that a decode
// error, which open() reports, instead of a "GPU" decode running on the
// processor.
template <AVPixelFormat HwFormat>
enum AVPixelFormat pickHw(AVCodecContext *, const enum AVPixelFormat *fmts)
{
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == HwFormat)
            return HwFormat;
    return AV_PIX_FMT_NONE;
}
} // namespace

LensDemuxer::DecoderSetup HwDecoderSetup(AVBufferRef *hwDevice, std::string &err)
{
    const AVHWDeviceType type =
        hwDevice ? reinterpret_cast<const AVHWDeviceContext *>(hwDevice->data)->type
                 : AV_HWDEVICE_TYPE_NONE;
    if (type != AV_HWDEVICE_TYPE_VAAPI && type != AV_HWDEVICE_TYPE_VULKAN) {
        err = "no VA-API or Vulkan device";
        return nullptr;
    }
    std::shared_ptr<AVBufferRef> device(av_buffer_ref(hwDevice),
                                        [](AVBufferRef *b) { av_buffer_unref(&b); });
    if (!device) {
        err = "out of memory";
        return nullptr;
    }
    const bool vulkan = type == AV_HWDEVICE_TYPE_VULKAN;
    const char *api = vulkan ? "Vulkan video" : "VA-API";
    return [device, vulkan, api](const AVStream *st, const AVCodec *dec, AVCodecContext *ctx,
                                 std::string &e) {
        const AVCodecID codec = st->codecpar->codec_id;
        if ((codec != AV_CODEC_ID_HEVC && codec != AV_CODEC_ID_H264) ||
            (vulkan && !VulkanCanDecode(device.get(), codec))) {
            e = std::string("no ") + api + " decode for " + dec->name;
            return false;
        }
        ctx->hw_device_ctx = av_buffer_ref(device.get());
        if (!ctx->hw_device_ctx) {
            e = "out of memory";
            return false;
        }
        ctx->get_format = vulkan ? pickHw<AV_PIX_FMT_VULKAN> : pickHw<AV_PIX_FMT_VAAPI>;
        // One thread: a VA-API decoder opened and seeked while the GPU is
        // busy now and then hands back a wrong picture with the right time,
        // far more often with frame threads (nvidia-vaapi-driver 0.0.18: 20
        // in 512 seeks with two threads, 2 in 768 with one). Two were 25 %
        // faster. Vulkan video decodes as playback's decoder does, on one.
        ctx->thread_count = 1;
        return true;
    };
}

} // namespace orbiscore
