// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/media/StreamCompare.h>

#include <cstdio>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

namespace orbiscore {

namespace {

std::string sizeText(int w, int h) { return std::to_string(w) + "x" + std::to_string(h); }

std::string pixelFormatText(int format)
{
    const char *name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(format));
    return name ? name : "unknown (" + std::to_string(format) + ")";
}

std::string byteText(uint8_t b)
{
    char s[8];
    std::snprintf(s, sizeof(s), "0x%02x", b);
    return s;
}

} // namespace

std::vector<StreamDifference> CompareLensStreams(const AVStream *first, const AVStream *other)
{
    std::vector<StreamDifference> d;
    const AVCodecParameters *a = first->codecpar;
    const AVCodecParameters *b = other->codecpar;
    if (a->codec_id != b->codec_id)
        d.push_back({"codec", avcodec_get_name(a->codec_id), avcodec_get_name(b->codec_id)});
    if (a->width != b->width || a->height != b->height)
        d.push_back({"size", sizeText(a->width, a->height), sizeText(b->width, b->height)});
    if (a->format != b->format)
        d.push_back({"pixel format", pixelFormatText(a->format), pixelFormatText(b->format)});
    if (av_cmp_q(first->time_base, other->time_base) != 0)
        d.push_back(
            {"time base",
             std::to_string(first->time_base.num) + "/" + std::to_string(first->time_base.den),
             std::to_string(other->time_base.num) + "/" + std::to_string(other->time_base.den)});
    if (a->extradata_size != b->extradata_size) {
        d.push_back({"codec header", std::to_string(a->extradata_size) + " bytes",
                     std::to_string(b->extradata_size) + " bytes"});
    } else {
        for (int i = 0; i < a->extradata_size; ++i)
            if (a->extradata[i] != b->extradata[i]) {
                const std::string at =
                    "byte " + std::to_string(i) + " of " + std::to_string(a->extradata_size) + ": ";
                d.push_back({"codec header", at + byteText(a->extradata[i]),
                             at + byteText(b->extradata[i])});
                break;
            }
    }
    return d;
}

std::vector<StreamDifference> ComparePicture(int firstWidth, int firstHeight, int firstFormat,
                                             const AVFrame *other)
{
    std::vector<StreamDifference> d;
    if (firstWidth != other->width || firstHeight != other->height)
        d.push_back(
            {"size", sizeText(firstWidth, firstHeight), sizeText(other->width, other->height)});
    if (firstFormat != other->format)
        d.push_back({"pixel format", pixelFormatText(firstFormat), pixelFormatText(other->format)});
    return d;
}

std::string DescribeDifferences(const std::vector<StreamDifference> &diffs)
{
    std::string s;
    for (const StreamDifference &x : diffs) {
        if (!s.empty())
            s += "; ";
        s += x.field + " " + x.first + " against " + x.other;
    }
    return s;
}

} // namespace orbiscore
