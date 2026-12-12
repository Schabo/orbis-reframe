#include "ClipReport.h"

#include "CameraReader.h"
#include "ReportUtil.h"

#include <orbis-core/Log.h>
#include <orbis-core/media/Mp4BoxTree.h>
#include <orbis-core/media/StreamCompare.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>

namespace camera {

const char *const kClipReportPrivacy[] = {
    "Kept: the file names and sizes, the camera model and firmware, the recording's date and "
    "time (the checks across a split recording need them), the camera's settings and "
    "calibration, and statistics of its motion and GPS data.",
    "Left out: folder names, GPS positions and altitudes (also any value in an unknown field "
    "that looks like a position), and the pictures unless they are added.",
    "The serial number is replaced by its length and a hash, which tells reports of one camera "
    "apart from another's without the number. A short serial could be found again from the "
    "hash by trying every possible one.",
    nullptr,
};

namespace {

using json = nlohmann::ordered_json;
using report::FileName;

// ---- the container, by FFmpeg and by the box tree

std::string rational(AVRational r) { return std::to_string(r.num) + "/" + std::to_string(r.den); }

std::string fourcc(uint32_t tag)
{
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((tag >> (8 * i)) & 0xff);
        s += (c >= 0x20 && c < 0x7f) ? c : '.';
    }
    return s;
}

// A box type for people: Apple's '\xa9' as '©', other bytes as '.'.
std::string boxType(const std::string &t)
{
    std::string s;
    for (const char c : t) {
        const auto u = static_cast<unsigned char>(c);
        if (u == 0xa9)
            s += "©";
        else
            s += (u >= 0x20 && u < 0x7f) ? c : '.';
    }
    return s;
}

// Boxes whose content is a position (Apple's and 3GPP's location), never
// shown; and the sample tables, which are the index (summarised from it).
bool privateBox(const std::string &t)
{
    return t == "\xa9xyz" || t == "loci" ||
           t == "\xa9"
                "loc";
}
bool tableBox(const std::string &t)
{
    static const char *const k[] = {"stts", "stss", "stsz", "stz2", "stco", "co64", "stsc",
                                    "ctts", "sdtp", "sgpd", "sbgp", "saiz", "saio", "trun"};
    return std::any_of(std::begin(k), std::end(k), [&](const char *x) { return t == x; });
}

json boxesJson(const orbiscore::Mp4BoxTree &tree)
{
    // Nest by depth: each box under the last box one level up.
    json top = json::array();
    std::vector<json *> parents;
    for (const orbiscore::Mp4BoxEntry &b : tree.boxes) {
        json j = {{"type", boxType(b.type)}, {"offset", b.offset}, {"size", b.size}};
        if (b.moreOfType > 0) {
            j["more_of_this_type"] = b.moreOfType;
            j["size"] = b.size; // all of them together
            j.erase("offset");
        }
        if (!b.content.empty() && !tableBox(b.type))
            j["content"] = privateBox(b.type) ? json("left out: a position")
                                              : report::BytesJson(b.content, 128);
        parents.resize(static_cast<size_t>(b.depth));
        json &into = parents.empty() ? top : (*parents.back())["boxes"];
        if (!into.is_array())
            into = json::array();
        into.push_back(std::move(j));
        parents.push_back(&into.back());
    }
    return top;
}

const char *mediaType(AVMediaType t)
{
    const char *s = av_get_media_type_string(t);
    return s ? s : "unknown";
}

// Tags as FFmpeg reads them, a position left out.
json tagsJson(const AVDictionary *d)
{
    json j = json::object();
    const AVDictionaryEntry *e = nullptr;
    while ((e = av_dict_get(d, "", e, AV_DICT_IGNORE_SUFFIX))) {
        std::string key = e->key;
        std::string lower = key;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower.find("location") != std::string::npos || lower.find("xyz") != std::string::npos ||
            lower.find("gps") != std::string::npos)
            j[key] = "left out: a position";
        else
            j[key] = e->value;
    }
    return j;
}

// Min / median / max of `v` (sorted here).
json spread(std::vector<double> v)
{
    if (v.empty())
        return nullptr;
    std::sort(v.begin(), v.end());
    return {{"min", v.front()}, {"median", v[v.size() / 2]}, {"max", v.back()}};
}

// The stream's index, as the container gives it without reading the media:
// its packets' sizes, its keyframes and the distance between them.
json indexJson(const AVStream *st)
{
    const int n = avformat_index_get_entries_count(st);
    if (n <= 0)
        return nullptr;
    std::vector<double> sizes, gops;
    int keys = 0, lastKey = -1;
    int64_t first = INT64_MAX, last = INT64_MIN;
    for (int i = 0; i < n; ++i) {
        const AVIndexEntry *e = avformat_index_get_entry(const_cast<AVStream *>(st), i);
        if (!e)
            continue;
        sizes.push_back(e->size);
        first = std::min(first, e->timestamp);
        last = std::max(last, e->timestamp);
        if (e->flags & AVINDEX_KEYFRAME) {
            if (lastKey >= 0)
                gops.push_back(i - lastKey);
            lastKey = i;
            ++keys;
        }
    }
    double sum = 0;
    for (const double s : sizes)
        sum += s;
    json j = {{"packets", n},
              {"keyframes", keys},
              {"first_s", first * av_q2d(st->time_base)},
              {"last_s", last * av_q2d(st->time_base)}};
    if (!sizes.empty()) {
        json bytes = spread(sizes);
        bytes["mean"] = sum / static_cast<double>(sizes.size());
        j["packet_bytes"] = bytes;
    }
    if (!gops.empty())
        j["keyframe_every"] = spread(gops);
    return j;
}

// The first packet of data stream `index`: decoded as a protobuf message if
// it reads as one (positions masked), else its first bytes. Only for files
// no reader claims, whose families aren't known to say where a position is.
json firstPacketJson(AVFormatContext *fmt, int index)
{
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        fmt->streams[i]->discard = static_cast<int>(i) == index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    av_seek_frame(fmt, index, 0, AVSEEK_FLAG_BACKWARD);
    AVPacket *pkt = av_packet_alloc();
    json j = nullptr;
    for (int tries = 0; pkt && tries < 64 && av_read_frame(fmt, pkt) >= 0; ++tries) {
        if (pkt->stream_index == index && pkt->size > 0) {
            const std::vector<uint8_t> b(pkt->data, pkt->data + pkt->size);
            if (const auto fields = orbiscore::DecodeProtobuf(b))
                j = {{"size", b.size()}, {"protobuf", report::ProtobufJson(*fields, {}, nullptr)}};
            else
                j = {{"size", b.size()}, {"hex", report::Hex(b, 16)}};
            av_packet_unref(pkt);
            break;
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        fmt->streams[i]->discard = AVDISCARD_DEFAULT;
    return j;
}

json streamJson(AVFormatContext *fmt, int index, bool unknownFile)
{
    const AVStream *st = fmt->streams[index];
    const AVCodecParameters *p = st->codecpar;
    json j = {{"index", index},
              {"type", mediaType(p->codec_type)},
              {"codec", avcodec_get_name(p->codec_id)},
              {"codec_tag", fourcc(p->codec_tag)}};
    if (const char *profile = avcodec_profile_name(p->codec_id, p->profile))
        j["profile"] = profile;
    if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
        j["attached_picture"] = true;
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
        j["size"] = std::to_string(p->width) + "x" + std::to_string(p->height);
        if (const char *pf = av_get_pix_fmt_name(static_cast<AVPixelFormat>(p->format)))
            j["pixel_format"] = pf;
        if (p->bits_per_raw_sample > 0)
            j["bits_per_sample"] = p->bits_per_raw_sample;
        j["colour"] = {{"range", av_color_range_name(p->color_range)},
                       {"primaries", av_color_primaries_name(p->color_primaries)},
                       {"transfer", av_color_transfer_name(p->color_trc)},
                       {"matrix", av_color_space_name(p->color_space)},
                       {"chroma_location", av_chroma_location_name(p->chroma_location)}};
        j["avg_frame_rate"] = rational(st->avg_frame_rate);
        j["r_frame_rate"] = rational(st->r_frame_rate);
    } else if (p->codec_type == AVMEDIA_TYPE_AUDIO) {
        j["sample_rate"] = p->sample_rate;
        j["channels"] = p->ch_layout.nb_channels;
        char layout[64] = {};
        if (av_channel_layout_describe(&p->ch_layout, layout, sizeof(layout)) > 0)
            j["channel_layout"] = layout;
    }
    j["time_base"] = rational(st->time_base);
    if (st->nb_frames > 0)
        j["frames"] = st->nb_frames;
    if (st->duration != AV_NOPTS_VALUE)
        j["duration_s"] = st->duration * av_q2d(st->time_base);
    if (st->start_time != AV_NOPTS_VALUE)
        j["start_s"] = st->start_time * av_q2d(st->time_base);
    if (p->bit_rate > 0)
        j["bit_rate"] = p->bit_rate;
    if (p->extradata_size > 0)
        j["codec_header"] = {
            {"size", p->extradata_size},
            {"hex", report::Hex(p->extradata, static_cast<size_t>(p->extradata_size), 4096)}};
    if (json tags = tagsJson(st->metadata); !tags.empty())
        j["tags"] = std::move(tags);
    if (json idx = indexJson(st); !idx.is_null())
        j["index"] = std::move(idx);
    if (unknownFile && p->codec_type == AVMEDIA_TYPE_DATA)
        if (json first = firstPacketJson(fmt, index); !first.is_null())
            j["first_packet"] = std::move(first);
    return j;
}

json containerJson(const std::string &path, bool unknownFile)
{
    json j = {{"file", FileName(path)}};
    if (const auto tree = orbiscore::ReadMp4BoxTree(path)) {
        j["boxes"] = boxesJson(*tree);
        if (tree->truncated)
            j["boxes_truncated"] = true;
        else if (tree->boxesEnd < tree->fileSize) {
            // Bytes after the last box: a camera's trailer, or what a
            // file the app doesn't know keeps there.
            json after = {{"offset", tree->boxesEnd}, {"size", tree->fileSize - tree->boxesEnd}};
            if (unknownFile) {
                std::ifstream f(path, std::ios::binary);
                const int64_t n = std::min<int64_t>(64, tree->fileSize - tree->boxesEnd);
                std::vector<uint8_t> head(static_cast<size_t>(n)), tail(static_cast<size_t>(n));
                f.seekg(tree->boxesEnd);
                f.read(reinterpret_cast<char *>(head.data()), n);
                f.seekg(tree->fileSize - n);
                f.read(reinterpret_cast<char *>(tail.data()), n);
                if (f) {
                    after["first_bytes"] = report::Hex(head, 64);
                    after["last_bytes"] = report::Hex(tail, 64);
                }
            }
            j["after_the_boxes"] = std::move(after);
        }
    } else {
        j["boxes"] = "not an MP4 (ISO-BMFF) file";
    }

    AVFormatContext *fmt = nullptr;
    if (int rc = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr); rc < 0) {
        char why[AV_ERROR_MAX_STRING_SIZE] = {};
        av_strerror(rc, why, sizeof(why));
        j["ffmpeg"] = std::string("can't open: ") + why;
        return j;
    }
    avformat_find_stream_info(fmt, nullptr);
    j["format"] = fmt->iformat ? fmt->iformat->name : "unknown";
    if (fmt->duration != AV_NOPTS_VALUE)
        j["duration_s"] = static_cast<double>(fmt->duration) / AV_TIME_BASE;
    if (fmt->bit_rate > 0)
        j["bit_rate"] = fmt->bit_rate;
    if (json tags = tagsJson(fmt->metadata); !tags.empty())
        j["tags"] = std::move(tags);
    json streams = json::array();
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        streams.push_back(streamJson(fmt, static_cast<int>(i), unknownFile));
    j["streams"] = std::move(streams);
    avformat_close_input(&fmt);
    return j;
}

// ---- what the reader made of the clip

json lensJson(const Lens &l, bool calibrated)
{
    json j = {{"file", FileName(l.source.path)}, {"stream", l.source.stream}};
    if (l.source.rect.w < 1.0 || l.source.rect.h < 1.0)
        j["rect"] = {l.source.rect.x, l.source.rect.y, l.source.rect.w, l.source.rect.h};
    j["model"] = l.model == orbiscore::LensModel::Mei ? "MEI" : "theta polynomial";
    if (calibrated) {
        const orbiscore::LensCalibExt &c = l.calibration;
        // clang-format off: the calibration's fields as a grid
        j["calibration"] = {{"xi", c.xi},           {"fx", c.fx},       {"fy", c.fy},
                            {"cx", c.cx},           {"cy", c.cy},       {"yaw", c.yaw},
                            {"pitch", c.pitch},     {"roll", c.roll},   {"t", {c.tx, c.ty, c.tz}},
                            {"k", c.k},             {"p", c.p},         {"s", c.s},
                            {"pr", c.pr},           {"unread", c.unread},
                            {"frame", {c.w, c.h}},  {"type", c.type},   {"focal_ref_w", c.focalRefW}};
        // clang-format on
        if (l.k5 != 0.0)
            j["calibration"]["k5"] = l.k5;
    }
    j["pose"] = {{"mount", l.pose.mount}, {"roll_zero_deg", l.pose.rollZeroDeg}};
    if (!l.mask.empty())
        j["mask_clear_deg"] = l.mask.clearDeg;
    return j;
}

json profileJson(const std::optional<orbiscore::LensProfile> &p)
{
    if (!p)
        return nullptr;
    return {{"name", p->name}, {"poly", p->poly}, {"fov_deg", p->fov_deg}};
}

json clipJson(const ClipMetadata &c)
{
    json j = {{"maker", c.maker}, {"model", c.model}, {"firmware", c.firmware}};
    if (!c.serial.empty())
        j["serial"] = report::SerialJson(c.serial);
    if (c.untestedModel)
        j["untested_model"] = true;
    if (!c.untestedMode.empty())
        j["untested_mode"] = c.untestedMode;
    j["projection"] =
        c.projection == Projection::DualFisheye ? "dual fisheye" : "equi-angular cube";
    if (c.projection == Projection::EquiAngularCube)
        j["cube_layout"] = {{"centre", c.cubeLayout.centre},
                            {"side", c.cubeLayout.side},
                            {"overlap", c.cubeLayout.overlap}};
    j["lens_size"] = std::to_string(c.lensWidth) + "x" + std::to_string(c.lensHeight);
    j["fps"] = c.fps;
    j["duration_ms"] = c.durationMs;
    if (!c.captureMode.empty())
        j["capture_mode"] = c.captureMode;
    j["calibrated"] = c.calibrated;
    json lenses = json::array();
    for (const Lens &l : c.lenses)
        lenses.push_back(lensJson(l, c.calibrated));
    j["lenses"] = std::move(lenses);
    j["mount_deg"] = {{"yaw", c.mountYawDeg}, {"pitch", c.mountPitchDeg}, {"roll", c.mountRollDeg}};
    const orbiscore::SeamCorrection &lc = c.lensCorrection;
    j["model_lens_correction"] = {{"lens1_rot_deg", lc.lens1RotDeg},
                                  {"lens1_centre", lc.lens1Centre},
                                  {"radial_scale", lc.radialScale}};
    json parts = json::array();
    for (const Part &p : c.parts) {
        json pj = {
            {"file", FileName(p.path)}, {"start_us", p.startUs}, {"duration_us", p.durationUs}};
        if (p.still)
            pj["still"] = true;
        if (!p.proxyLenses.empty())
            pj["proxy"] = FileName(p.proxyLenses.front().path);
        parts.push_back(std::move(pj));
    }
    if (c.photoCount > 0)
        j["photos"] = c.photoCount;
    else
        j["parts"] = std::move(parts);
    if (!c.missingFirst.empty())
        j["missing_first_file"] = c.missingFirst;
    if (!c.mayContinueIn.empty())
        j["may_continue_in"] = c.mayContinueIn;
    if (c.unevenTimeMap)
        j["uneven_time_map"] = true;
    j["colour_profile"] = c.colorProfile;
    if (!c.logProfile.empty())
        j["log_profile"] = c.logProfile;
    j["lens_profiles"] = {{"bare", profileJson(c.bareLens)},
                          {"standard_guard", profileJson(c.standardGuard)},
                          {"premium_guard", profileJson(c.premiumGuard)}};
    if (c.guardSetting) {
        using S = orbiscore::LensGuardSetting;
        const S s = *c.guardSetting;
        j["guard_setting"] = s == S::Bare       ? "bare"
                             : s == S::Fitted   ? "fitted"
                             : s == S::Standard ? "standard"
                                                : "premium";
    }
    if (!c.recordedLocal.empty())
        j["recorded_local"] = c.recordedLocal;
    j["highlight_marks"] = c.highlightMs.size();
    if (!c.proxyPath.empty())
        j["proxy"] = FileName(c.proxyPath);
    j["motion"] = {{"has_motion", c.hasMotion},
                   {"imu_rate_hz", c.imuRateHz},
                   {"orientation_per_frame", c.orientationPerFrame},
                   {"heading", c.heading},
                   {"exposure_records", c.exposureRecords},
                   {"rolling_shutter_ms", c.rollingShutterMs},
                   {"capture_scale", c.captureScale},
                   {"capture_fps", c.captureFps},
                   {"timelapse_interval_s", c.timelapseIntervalSec}};
    j["gps"] = {{"records", c.gpsRecords},
                {"fixes", c.gpsFixes},
                {"rate_hz", c.gpsRateHz},
                {"track_s", c.gpsTrackSec}};
    return j;
}

// ---- telemetry statistics

json axisStats(const std::vector<orbiscore::ImuSample> &s, bool gyro)
{
    json axes = json::array();
    for (int a = 0; a < 3; ++a) {
        double mn = INFINITY, mx = -INFINITY, sum = 0, sq = 0;
        for (const auto &x : s) {
            const double v = gyro ? x.gyro[a] : x.accel[a];
            mn = std::min(mn, v);
            mx = std::max(mx, v);
            sum += v;
            sq += v * v;
        }
        const double n = static_cast<double>(s.size());
        const double mean = sum / n;
        axes.push_back({{"min", mn},
                        {"max", mx},
                        {"mean", mean},
                        {"sd", std::sqrt(std::max(0.0, sq / n - mean * mean))}});
    }
    return axes;
}

json imuJson(const orbiscore::ImuTrack &t)
{
    json j = {{"samples", t.samples.size()}, {"orientation_samples", t.orientation.size()},
              {"axis_map", t.axisMap},       {"has_offset", t.hasOffset},
              {"offset_s", t.offsetSec},     {"capture_scale", t.captureScale},
              {"clock_rate", t.clockRate},   {"frame_times", t.frameTimes.size()},
              {"readout_s", t.readoutSec}};
    if (t.samples.size() >= 2) {
        std::vector<double> dt;
        dt.reserve(t.samples.size() - 1);
        for (size_t i = 1; i < t.samples.size(); ++i)
            dt.push_back(static_cast<double>(
                static_cast<int64_t>(t.samples[i].timestamp - t.samples[i - 1].timestamp)));
        std::vector<double> sorted = dt;
        std::nth_element(sorted.begin(),
                         sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2),
                         sorted.end());
        const double median = sorted[sorted.size() / 2];
        double sum = 0, sq = 0, longest = 0;
        int64_t gaps = 0, backwards = 0;
        for (const double d : dt) {
            sum += d;
            sq += d * d;
            if (median > 0 && d > 3 * median) {
                ++gaps;
                longest = std::max(longest, d);
            }
            if (d <= 0)
                ++backwards;
        }
        const double n = static_cast<double>(dt.size());
        const double mean = sum / n;
        j["rate_hz"] = median > 0 ? 1e6 / median : 0.0;
        j["interval_us"] = {{"median", median},
                            {"mean", mean},
                            {"sd", std::sqrt(std::max(0.0, sq / n - mean * mean))}};
        j["gaps"] = {{"count", gaps}, {"longest_us", longest}};
        if (backwards)
            j["out_of_order_or_repeated"] = backwards;
        j["span_s"] =
            static_cast<double>(t.samples.back().timestamp - t.samples.front().timestamp) * 1e-6;
        j["gyro_rad_s"] = axisStats(t.samples, true);
        j["accel_g"] = axisStats(t.samples, false);
    }
    return j;
}

json gpsJson(const orbiscore::GpsTrack &g)
{
    json j = {{"fixes", g.fixes.size()}, {"timed_by_clock_stamp", g.clockStamped}};
    if (g.fixes.size() >= 2) {
        const double span =
            static_cast<double>(g.fixes.back().timeMs - g.fixes.front().timeMs) * 1e-3;
        j["first_ms"] = g.fixes.front().timeMs;
        j["last_ms"] = g.fixes.back().timeMs;
        j["rate_hz"] = span > 0 ? static_cast<double>(g.fixes.size() - 1) / span : 0.0;
        std::vector<double> speed;
        int64_t headings = 0;
        for (const auto &f : g.fixes) {
            speed.push_back(f.speedMps);
            headings += std::isfinite(f.headingDeg) ? 1 : 0;
        }
        j["speed_mps"] = spread(speed);
        j["with_heading"] = headings;
    }
    return j;
}

// ---- the split take

json splitJson(const ClipMetadata &c)
{
    // Every file opened stays open until the end: the first part's
    // streams are what the others are compared against.
    std::vector<AVFormatContext *> opened;
    const auto open = [&](const std::string &path) -> AVFormatContext * {
        AVFormatContext *fmt = nullptr;
        if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
            return nullptr;
        avformat_find_stream_info(fmt, nullptr);
        opened.push_back(fmt);
        return fmt;
    };
    // The n-th video stream, covers left out, as LensSource::stream counts.
    const auto lensStream = [](const AVFormatContext *fmt, int n) -> const AVStream * {
        for (unsigned i = 0, k = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
                !(fmt->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
                static_cast<int>(k++) == n)
                return fmt->streams[i];
        return nullptr;
    };
    json parts = json::array();
    std::vector<const AVStream *> firstLenses;
    for (size_t k = 0; k < c.parts.size(); ++k) {
        const Part &p = c.parts[k];
        json pj = {
            {"file", FileName(p.path)}, {"start_us", p.startUs}, {"duration_us", p.durationUs}};
        if (k > 0) {
            const Part &prev = c.parts[k - 1];
            const int64_t gapUs = p.startUs - (prev.startUs + prev.durationUs);
            pj["gap_after_previous_us"] = gapUs;
            if (c.fps > 0)
                pj["gap_after_previous_frames"] = static_cast<double>(gapUs) * 1e-6 * c.fps;
        }
        json lenses = json::array();
        std::map<std::string, AVFormatContext *> files;
        for (size_t l = 0; l < p.lenses.size(); ++l) {
            json lj = {{"lens", l}};
            AVFormatContext *&fmt = files[p.lenses[l].path];
            if (!fmt)
                fmt = open(p.lenses[l].path);
            const AVStream *st = fmt ? lensStream(fmt, p.lenses[l].stream) : nullptr;
            if (!st) {
                lj["error"] = "no such stream";
            } else {
                if (st->nb_frames > 0)
                    lj["frames"] = st->nb_frames;
                if (k == 0) {
                    firstLenses.push_back(st);
                } else if (l < firstLenses.size()) {
                    json diffs = json::array();
                    for (const auto &d : orbiscore::CompareLensStreams(firstLenses[l], st))
                        diffs.push_back(
                            {{"field", d.field}, {"first_part", d.first}, {"this_part", d.other}});
                    lj["coded_unlike_the_first_part"] = std::move(diffs);
                }
            }
            lenses.push_back(std::move(lj));
        }
        pj["lenses"] = std::move(lenses);
        parts.push_back(std::move(pj));
    }
    for (AVFormatContext *fmt : opened)
        avformat_close_input(&fmt);
    return {{"parts", std::move(parts)}};
}

// ---- the files of the take

void addFile(json &files, std::set<std::string> &seen, const std::string &path,
             const std::string &role)
{
    if (path.empty() || !seen.insert(path).second)
        return;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    json j = {{"name", FileName(path)}, {"role", role}};
    if (ec)
        j["missing"] = true;
    else
        j["size"] = size;
    files.push_back(std::move(j));
}

void scrubJson(json &j, const std::function<std::string(const std::string &)> &f)
{
    if (j.is_string()) {
        j = f(j.get<std::string>());
    } else if (j.is_array() || j.is_object()) {
        for (auto &x : j)
            scrubJson(x, f);
    }
}

} // namespace

nlohmann::ordered_json CameraReader::report(const ClipMetadata *,
                                            const std::vector<std::string> &) const
{
    return nullptr;
}

void ClipReport::scrub()
{
    std::vector<std::string> needles;
    for (const std::string &s : serials) {
        if (s.size() < 4)
            continue;
        needles.push_back(s);
        // The same as hex, as a dump of bytes would show it.
        needles.push_back(
            report::Hex(reinterpret_cast<const uint8_t *>(s.data()), s.size(), s.size()));
    }
    scrubJson(json, [&](const std::string &in) {
        std::string s = report::WithoutFolders(in, folders);
        for (const std::string &n : needles)
            for (size_t at; (at = s.find(n)) != std::string::npos;)
                s.replace(at, n.size(), "[serial]");
        return s;
    });
}

std::string ClipReport::text() const
{
    return json.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

ClipReport MakeClipReport(const std::vector<std::string> &paths,
                          const std::vector<std::string> &diagnostics, const ReadProgress &progress)
{
    ClipReport r;
    json &j = r.json;
    j["report"] = "orbis-reframe clip report";
    j["format"] = kClipReportFormat;
    json privacy = json::array();
    for (const char *const *p = kClipReportPrivacy; *p; ++p)
        privacy.push_back(*p);
    j["privacy"] = std::move(privacy);
    j["app"] = {{"diagnostics", diagnostics}};
    if (paths.empty())
        return r;

    // The take: the clip file the first path belongs to.
    std::string clipErr;
    std::string clipPath = ClipFileOf(paths.front(), &clipErr);
    if (clipPath.empty())
        clipPath = paths.front();

    // What the reader says while it reads the file: defaults it took, parts
    // it left out, why it refused.
    std::vector<std::string> readLog;
    ClipRead read;
    {
        orbiscore::LogCapture log;
        read = ReadClipFresh(clipPath);
        readLog = log.lines();
    }
    const ClipMetadata *clip = read.clip.get();
    if (clip && !clip->serial.empty())
        r.serials.push_back(clip->serial);
    if (clip)
        r.clipPath = clipPath;

    json files = json::array();
    std::set<std::string> seen;
    std::vector<std::string> videoFiles; // whose containers are listed
    addFile(files, seen, clipPath, "clip file");
    videoFiles.push_back(clipPath);
    if (clip) {
        for (size_t k = 0; k < clip->parts.size(); ++k) {
            const Part &p = clip->parts[k];
            const std::string what = clip->photoCount > 0 ? "photo " + std::to_string(k + 1)
                                                          : "part " + std::to_string(k + 1);
            if (seen.count(p.path) == 0)
                videoFiles.push_back(p.path);
            addFile(files, seen, p.path, what);
            for (size_t l = 0; l < p.lenses.size(); ++l) {
                if (seen.count(p.lenses[l].path) == 0)
                    videoFiles.push_back(p.lenses[l].path);
                addFile(files, seen, p.lenses[l].path, what + ", lens " + std::to_string(l));
            }
            if (!p.proxyLenses.empty()) {
                if (seen.count(p.proxyLenses.front().path) == 0)
                    videoFiles.push_back(p.proxyLenses.front().path);
                addFile(files, seen, p.proxyLenses.front().path, what + ", proxy");
            }
            // A series' photos are many: the first few stand for the rest.
            if (clip->photoCount > 0 && k >= 3)
                break;
        }
        if (!clip->proxyPath.empty() && seen.count(clip->proxyPath) == 0)
            videoFiles.push_back(clip->proxyPath);
        addFile(files, seen, clip->proxyPath, "proxy");
        for (const std::string &s : clip->sideFiles)
            addFile(files, seen, s, "side file");
        if (clip->photoCount > 3)
            files.push_back({{"more_photos", clip->photoCount - 4}});
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        if (seen.count(paths[i]))
            continue;
        videoFiles.push_back(paths[i]);
        addFile(files, seen, paths[i], i == 0 ? "asked for" : "asked for, not of this take");
    }
    if (!clipErr.empty())
        files.push_back({{"note", clipErr}});
    j["files"] = std::move(files);
    for (const auto &f : seen)
        r.folders.push_back(std::filesystem::path(f).parent_path().string());

    // Each video file's container; a file no reader claims gets a closer look.
    const bool unknown = !read.reader;
    json containers = json::array();
    for (const std::string &f : videoFiles)
        containers.push_back(containerJson(f, unknown));
    j["container"] = std::move(containers);

    // The family's own metadata.
    std::vector<std::string> familyFiles;
    if (clip) {
        for (const Part &p : clip->parts) {
            if (std::find(familyFiles.begin(), familyFiles.end(), p.path) == familyFiles.end())
                familyFiles.push_back(p.path);
            if (clip->photoCount > 0 && familyFiles.size() >= 3)
                break;
        }
    } else {
        familyFiles.push_back(clipPath);
    }
    if (read.reader) {
        json maker = read.reader->report(clip, familyFiles);
        if (maker.contains("serials")) {
            for (const auto &s : maker["serials"])
                r.serials.push_back(s.get<std::string>());
            maker.erase("serials");
        }
        j["maker_metadata"] = {{"family", read.reader->name()}, {"metadata", std::move(maker)}};
    } else {
        j["maker_metadata"] = {{"family", nullptr},
                               {"note", "no camera reader knows this file; see after_the_boxes "
                                        "and the data streams' first packets in its container"}};
    }

    json reading = {{"reader", read.reader ? json(read.reader->name()) : json(nullptr)}};
    if (clip)
        reading["result"] = "read";
    else if (read.reader)
        reading["result"] = "refused";
    else if (read.unknownVideo)
        reading["result"] = "no reader knows the file";
    else
        reading["result"] = "unreadable";
    if (!read.error.empty())
        reading["error"] = read.error;
    if (clip)
        reading["clip"] = clipJson(*clip);
    reading["log"] = readLog;
    j["reading"] = std::move(reading);

    // The motion and GPS, as the app reads them for stabilization and gauges.
    if (clip) {
        bool stopped = false;
        const ReadProgress follow = [&](double f) {
            const bool go = !progress || progress(f);
            stopped = stopped || !go;
            return go;
        };
        orbiscore::LogCapture log;
        const ClipTelemetry t = ReadClipTelemetry(clipPath, follow);
        json tele = json::object();
        // How the GPS was lined up, and the like; a line the first read
        // said already is the cache's own read of the clip saying it again.
        json said = json::array();
        for (const std::string &line : log.lines())
            if (std::find(readLog.begin(), readLog.end(), line) == readLog.end())
                said.push_back(line);
        if (stopped)
            tele["stopped"] = true;
        else {
            tele["imu"] = t.imu ? imuJson(*t.imu) : json(nullptr);
            tele["gps"] = t.gps ? gpsJson(*t.gps) : json(nullptr);
            tele["motion_steps"] = t.motion.leanDeg.size();
        }
        tele["log"] = std::move(said);
        j["telemetry"] = std::move(tele);
        if (clip->parts.size() > 1 && clip->photoCount == 0)
            j["split_take"] = splitJson(*clip);
    }
    r.scrub();
    return r;
}

} // namespace camera
