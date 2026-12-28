#include "DjiReader.h"

#include "ReaderUtil.h"
#include "ReportUtil.h"

#include <orbis-core/Log.h>
#include <orbis-core/dji/DjiGps.h>
#include <orbis-core/dji/DjiImu.h>
#include <orbis-core/dji/DjiLens.h>
#include <orbis-core/dji/DjiMeta.h>
#include <orbis-core/dji/DjiModels.h>
#include <orbis-core/media/StillPicture.h>

extern "C" {
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>

namespace camera {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string avError(int rc)
{
    char why[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(rc, why, sizeof(why));
    return why;
}

// An open MP4 and its first djmd track; closed with it.
struct Mp4 {
    AVFormatContext *fmt = nullptr;
    int djmd = -1;
    ~Mp4()
    {
        if (fmt)
            avformat_close_input(&fmt);
    }
    bool open(const std::string &path)
    {
        if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
            fmt = nullptr;
            return false;
        }
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            const AVCodecParameters *p = fmt->streams[i]->codecpar;
            if (p->codec_type == AVMEDIA_TYPE_DATA && p->codec_tag == MKTAG('d', 'j', 'm', 'd')) {
                djmd = static_cast<int>(i);
                break;
            }
        }
        return true;
    }
    std::string tag(const char *key) const
    {
        const AVDictionaryEntry *e = av_dict_get(fmt->metadata, key, nullptr, 0);
        return e && e->value ? e->value : "";
    }
    // Up to `max` samples of the djmd track, in order (0 = all), into `out`,
    // and their times, seconds, into `times`.
    // The other streams are discarded unread. False, with `err`, when the
    // track can't be read to its end: a clip whose metadata stops partway
    // would otherwise look as if it had no motion or GPS after that point.
    // `progress` (0..1, by the samples' time through the file) follows it:
    // one sample a frame, spread over the whole file. When it asks to stop,
    // false with `stopped` set and `err` empty.
    bool samples(size_t max, std::vector<Bytes> &out, std::string &err,
                 const ReadProgress &progress = {}, bool *stopped = nullptr,
                 std::vector<double> *times = nullptr)
    {
        out.clear();
        if (djmd < 0)
            return true;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            fmt->streams[i]->discard =
                static_cast<int>(i) == djmd ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        AVPacket *pkt = av_packet_alloc();
        if (!pkt) {
            err = "out of memory reading the DJI metadata";
            return false;
        }
        // The track's own length: the file's isn't known without probing
        // its streams, which this open doesn't.
        const AVRational us{1, AV_TIME_BASE};
        const AVStream *track = fmt->streams[djmd];
        const int64_t fileUs = track->duration > 0
                                   ? av_rescale_q(track->duration, track->time_base, us)
                               : fmt->duration > 0 ? fmt->duration
                                                   : 0;
        int rc = 0;
        while ((max == 0 || out.size() < max) && (rc = av_read_frame(fmt, pkt)) >= 0) {
            if (pkt->stream_index == djmd && pkt->size > 0) {
                out.emplace_back(pkt->data, pkt->data + pkt->size);
                if (times)
                    times->push_back(pkt->pts == AV_NOPTS_VALUE
                                         ? 0.0
                                         : static_cast<double>(pkt->pts * track->time_base.num) /
                                               track->time_base.den);
                if (progress && fileUs > 0 && pkt->pts != AV_NOPTS_VALUE &&
                    !progress(std::clamp(
                        static_cast<double>(av_rescale_q(pkt->pts, track->time_base, us)) /
                            static_cast<double>(fileUs),
                        0.0, 1.0))) {
                    av_packet_unref(pkt);
                    av_packet_free(&pkt);
                    if (stopped)
                        *stopped = true;
                    return false;
                }
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        if (rc < 0 && rc != AVERROR_EOF) {
            err = "the DJI metadata can't be read: " + avError(rc);
            return false;
        }
        return true;
    }
};

// The file beside `path` with the same stem and extension `ext` (either
// case), "" when there is none.
std::string sibling(const fs::path &path, const std::string &stem, const std::string &ext)
{
    std::error_code ec;
    std::string upper = ext;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    for (const std::string &e : {upper, lower(ext)}) {
        const fs::path p = path.parent_path() / (stem + e);
        if (fs::exists(p, ec))
            return p.string();
    }
    return {};
}

// "YYYY-MM-DDThh:mm:ss" from a camera name (orbiscore::IsDjiTakeName);
// "" when it isn't named so.
std::string nameTime(const std::string &name)
{
    if (!orbiscore::IsDjiTakeName(name))
        return {};
    return LocalTimeFromDigits(name.substr(4, 14));
}

// A lens as the clip description takes it: DJI's theta-polynomial and pose
// in the stitch's terms (orbiscore::MakeDjiLens), from its own stream.
Lens lens(const orbiscore::DjiDewarp &d, int index, const LensSource &source)
{
    const orbiscore::DjiLens dji = orbiscore::MakeDjiLens(d, index);
    Lens l;
    l.source = source;
    l.model = orbiscore::LensModel::ThetaPoly;
    l.calibration = dji.calibration;
    l.k5 = dji.k5;
    l.pose = dji.pose;
    return l;
}

// The clip metadata of the first sample, parsed by the product's schema,
// or -- for a product not in the table -- by the first schema that yields a
// calibration.
std::optional<orbiscore::DjiClipMeta> clipMeta(const Bytes &first,
                                               const orbiscore::DjiModel *&model, bool &known,
                                               const std::string &path)
{
    const std::string product = orbiscore::DjiProductName(first);
    model = &orbiscore::FindDjiModel(product, &known);
    if (known)
        return orbiscore::ParseDjiClipMeta(first, model->schema());
    for (const orbiscore::DjiSchemaFn schema : orbiscore::DjiSchemas()) {
        auto meta = orbiscore::ParseDjiClipMeta(first, schema());
        if (meta && meta->calibrated) {
            orbiscore::Warn("[camera] %s: \"%s\" isn't a DJI product we have measured; its "
                            "metadata read by %s, the lenses placed as the Osmo 360 II's\n",
                            path.c_str(), product.c_str(), schema().name);
            return meta;
        }
    }
    return orbiscore::ParseDjiClipMeta(first, model->schema());
}

// The clip's frame metadata, every sample, from the clip itself. Not from
// the proxy: it keeps one frame's sample in four (docs/formats/dji-360.md
// §1), and reading only the djmd track of the clip costs about the same.
// nullopt, with `err`, when the track can't be read; nullopt with `err`
// empty and `stopped` set when `progress` asked the read to stop.
std::optional<std::vector<orbiscore::DjiFrameMeta>> frames(const ClipMetadata &clip,
                                                           std::string &err,
                                                           const ReadProgress &progress = {},
                                                           bool *stopped = nullptr)
{
    Mp4 mp4;
    if (!mp4.open(clip.path)) {
        err = "the file can't be opened again to read its DJI metadata";
        return std::nullopt;
    }
    std::vector<Bytes> samples;
    std::vector<double> times;
    if (!mp4.samples(0, samples, err, progress, stopped, &times))
        return std::nullopt;
    std::vector<orbiscore::DjiFrameMeta> out;
    for (size_t k = 0; k < samples.size(); ++k)
        if (auto f = orbiscore::ParseDjiFrameMeta(samples[k])) {
            f->videoSec = times[k];
            out.push_back(std::move(*f));
        }
    return out;
}

// The clip's own frame rate where the camera dropped frames, from the usual
// step between them, and how many it dropped; 0 where every frame is there.
// The container's rate is then an average over the holes (59.83 for a 59.94
// fps clip).
double rateWithDrops(const std::vector<orbiscore::DjiFrameMeta> &frames, size_t &dropped)
{
    dropped = 0;
    std::vector<double> steps;
    for (size_t k = 1; k < frames.size(); ++k)
        steps.push_back(frames[k].videoSec - frames[k - 1].videoSec);
    if (steps.empty())
        return 0.0;
    std::vector<double> sorted = steps;
    const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
    std::nth_element(sorted.begin(), middle, sorted.end());
    const double step = *middle;
    if (!(step > 0.0))
        return 0.0;
    for (const double s : steps)
        if (s > 1.5 * step)
            dropped += static_cast<size_t>(std::llround(s / step)) - 1;
    return dropped ? 1.0 / step : 0.0;
}

// The djmd track's first sample; nullopt when there is none, with `err` set
// when it couldn't be read. `tagged` says whether the MP4 names DJI as its
// maker ("DJI Avata360"); a file that doesn't ("Osmo 360 II") is DJI's by
// the metadata itself.
std::optional<Bytes> firstSample(const std::string &path, std::string &err, bool *tagged = nullptr)
{
    Mp4 mp4;
    if (!mp4.open(path) || mp4.djmd < 0)
        return std::nullopt;
    const bool named = mp4.tag("encoder").rfind("DJI", 0) == 0;
    if (tagged)
        *tagged = named;
    std::vector<Bytes> s;
    if (!mp4.samples(1, s, err) || s.empty())
        return std::nullopt;
    if (!named && !orbiscore::IsDjiMetadata(s.front()))
        return std::nullopt;
    return std::move(s.front());
}

// How long before the clip's first frame, stamped `clipUs` by the device,
// its proxy at `path` starts, microseconds (Part::proxyLeadUs): the Osmo 360
// II's starts up to 50 ms before the clip in the 48-60 fps modes, and both
// files stamp their frames by the same clock. 0 when the proxy doesn't say,
// or says something no proxy of this clip would.
int64_t proxyLead(const std::string &path, uint64_t clipUs)
{
    std::string err;
    const auto first = firstSample(path, err);
    const auto frame = first ? orbiscore::ParseDjiFrameMeta(*first) : std::nullopt;
    if (!frame || !frame->timestampUs || !clipUs)
        return 0;
    const int64_t lead = static_cast<int64_t>(clipUs) - static_cast<int64_t>(frame->timestampUs);
    if (std::abs(lead) > 1000000) {
        orbiscore::Warn("[camera] %s: starts %.3f s from its clip by its own stamps; taken as "
                        "starting with it\n",
                        path.c_str(), static_cast<double>(lead) * 1e-6);
        return 0;
    }
    return lead;
}

// readImu / readGps answer only "none": say why when it was a failed read,
// not a clip without the track.
void logUnread(const std::string &path, const char *what, const std::string &err)
{
    if (!err.empty())
        orbiscore::Warn("[camera] %s: no %s: %s\n", path.c_str(), what, err.c_str());
}

} // namespace

CameraReader::Result DjiReader::read(const std::vector<orbiscore::InsvStreamInfo> &streams,
                                     ClipMetadata &out, std::string &err) const
{
    bool tagged = false;
    std::string readErr;
    const auto first = firstSample(out.path, readErr, &tagged);
    if (!first && !tagged)
        return Result::NotMine;
    // A flat clip of another DJI camera has such a track too: without the
    // maker's tag, only a 360 product's file or one with two lenses is ours.
    bool known360 = false;
    if (first)
        orbiscore::FindDjiModel(orbiscore::DjiProductName(*first), &known360);
    if (!tagged && !known360 && streams.size() != 2)
        return Result::NotMine;
    if (!first) {
        err = readErr.empty() ? "a DJI file without metadata in its djmd track" : readErr;
        return Result::Failed;
    }
    const orbiscore::DjiModel *model = nullptr;
    bool known = false;
    const auto meta = clipMeta(*first, model, known, out.path);
    if (!meta) {
        err = "the first sample of the DJI metadata has no clip metadata";
        return Result::Failed;
    }
    if (streams.size() != 2) {
        err = "a DJI file with " + std::to_string(streams.size()) +
              " lens streams; a 360 clip has two";
        return Result::Failed;
    }
    if (!LensStreamsAlike(streams, err))
        return Result::Failed;
    out.maker = "DJI";
    out.model = model->name[0] ? model->name : meta->productName;
    out.firmware = meta->firmware;
    out.serial = meta->productSerial;
    out.projection = Projection::DualFisheye;
    if (out.lensWidth == out.lensHeight)
        out.captureMode = model->captureMode(out.lensWidth);
    // A product we haven't measured opens on the Osmo 360 II's values (clipMeta
    // logs which schema read it); a measured one at a lens size none of its
    // modes is, on the values of its other modes. Both said by the app.
    out.untestedModel = !known;
    if (!out.untestedModel && out.captureMode.empty()) {
        out.untestedMode = LensSizeMode(out.lensWidth, out.lensHeight);
        orbiscore::Warn("[camera] %s: no %s mode at %s in the table; its values taken from "
                        "the measured modes, untested\n",
                        out.path.c_str(), out.model.c_str(), out.untestedMode.c_str());
    }

    // The master lens is lens 0, wherever its stream is.
    const int master = model->masterTrack, slave = 1 - model->masterTrack;
    if (meta->calibrated) {
        out.lenses = {lens(meta->master, 0, {out.path, master}),
                      lens(meta->slave, 1, {out.path, slave})};
        for (int i = 0; i < 2; ++i)
            out.lenses[i].mask.clearDeg.assign(model->mask[i].begin(), model->mask[i].end());
        out.calibrated = true;
        if (meta->slot != orbiscore::DjiSlot::NativeRefineFar)
            orbiscore::Warn("[camera] %s: no %s calibration; stitching with the %s one\n",
                            out.path.c_str(),
                            orbiscore::DjiSlotName(orbiscore::DjiSlot::NativeRefineFar),
                            orbiscore::DjiSlotName(meta->slot));
        const bool wholeScale = std::abs(meta->master.width / out.lensWidth -
                                         std::round(meta->master.width / out.lensWidth)) <= 1e-6;
        const bool knownScale =
            out.lensWidth == out.lensHeight && model->scaledFromFrame(out.lensWidth);
        if (meta->master.width != meta->master.height || (!wholeScale && !knownScale))
            orbiscore::Warn("[camera] %s: the calibration's %gx%g frame isn't the %dx%d "
                            "stream's at a whole scale; taken as the whole frame scaled\n",
                            out.path.c_str(), meta->master.width, meta->master.height,
                            out.lensWidth, out.lensHeight);
    } else {
        out.lenses.resize(2);
        out.lenses[0].source = {out.path, master};
        out.lenses[1].source = {out.path, slave};
        orbiscore::Warn("[camera] %s: no lens calibration in its metadata\n", out.path.c_str());
    }
    out.mountYawDeg = model->mountDeg[0];
    out.mountPitchDeg = model->mountDeg[1];
    out.mountRollDeg = model->mountDeg[2];
    // No lens profile in the file: the bare lens's field of view is ours.
    out.bareLens = orbiscore::LensProfile{"bare", {0, 0, 0, 0, 0, 0}, model->fovDeg};

    if (meta->hasColorMode) {
        out.colorProfile = orbiscore::DjiColorModeName(meta->colorMode);
        if (out.colorProfile.empty())
            out.colorProfile = "colour mode " + std::to_string(meta->colorMode);
        out.logProfile = orbiscore::DjiLogProfile(meta->colorMode);
    }
    out.rollingShutterMs = orbiscore::DjiReadoutSec(*meta) * 1e3;

    const fs::path self(out.path);
    const std::optional<std::string> held = orbiscore::ReadDjiHeldName(out.path);
    out.proxyPath = sibling(self, self.stem().string(), ".LRF");
    if (out.proxyPath.empty() && held)
        out.proxyPath = sibling(self, fs::path(*held).stem().string(), ".LRF");
    // The subtitle file the camera writes beside the take; nothing reads it
    // (the .OSV holds the same facts).
    std::string srt = sibling(self, self.stem().string(), ".SRT");
    if (srt.empty() && held)
        srt = sibling(self, fs::path(*held).stem().string(), ".SRT");
    if (!srt.empty())
        out.sideFiles.push_back(srt);
    // One clip, one file; the proxy holds both lenses side by side, the
    // first lens track on the left (docs/formats/dji-360.md).
    Part part{out.path, {}, 0, streams[0].durationUs, {}};
    for (const Lens &l : out.lenses) {
        part.lenses.push_back(l.source);
        if (!out.proxyPath.empty())
            part.proxyLenses.push_back(
                {out.proxyPath, 0, {l.source.stream == 0 ? 0.0 : 0.5, 0.0, 0.5, 1.0}});
    }
    out.parts = {std::move(part)};
    out.recordedLocal = held ? nameTime(*held) : std::string();
    if (out.recordedLocal.empty())
        out.recordedLocal = nameTime(self.filename().string());

    const auto metaFrames = frames(out, err);
    if (!metaFrames)
        return Result::Failed;
    const std::vector<orbiscore::DjiFrameMeta> &all = *metaFrames;
    if (!out.proxyPath.empty() && !all.empty())
        out.parts.front().proxyLeadUs = proxyLead(out.proxyPath, all.front().timestampUs);
    size_t dropped = 0;
    if (const double rate = rateWithDrops(all, dropped); rate > 0.0) {
        orbiscore::Warn("[camera] %s: the camera dropped %zu frame%s; the clip's rate taken from "
                        "the others (%.3f fps, %.3f on average)\n",
                        out.path.c_str(), dropped, dropped == 1 ? "" : "s", rate, out.fps);
        out.fps = rate;
    }
    // The motion: the camera's fused attitude (DjiReader::readImu), at its
    // rate over the clip.
    size_t samples = 0;
    for (const orbiscore::DjiFrameMeta &m : all)
        samples += m.attitude.size();
    if (samples >= 2 && all.size() >= 2 && all.back().timestampUs > all.front().timestampUs) {
        out.hasMotion = true;
        out.imuRateHz = static_cast<double>(samples) * 1e6 /
                        (static_cast<double>(all.back().timestampUs - all.front().timestampUs) +
                         1e6 / std::max(out.fps, 1.0));
    }
    // The GPS facts the Media information panel lists.
    const orbiscore::GpsTrack gps = orbiscore::MakeDjiGpsTrack(all, meta->clipTimestampUs);
    out.gpsRecords = out.gpsFixes = static_cast<int64_t>(gps.fixes.size());
    if (gps.fixes.size() >= 2) {
        const double sec =
            static_cast<double>(gps.fixes.back().timeMs - gps.fixes.front().timeMs) / 1000.0;
        out.gpsTrackSec = sec;
        if (sec > 0)
            out.gpsRateHz = static_cast<double>(gps.fixes.size() - 1) / sec;
    }
    return Result::Read;
}

namespace {

// What the motion and the GPS are both made from: the clip metadata and
// every frame's. nullopt when they can't be read (logged as `what`'s, unless
// `stopped`).
struct Telemetry {
    orbiscore::DjiClipMeta meta;
    const orbiscore::DjiModel *model = nullptr;
    std::vector<orbiscore::DjiFrameMeta> frames;
};
std::optional<Telemetry> readTelemetryOf(const ClipMetadata &clip, const char *what,
                                         const ReadProgress &progress, bool *stopped)
{
    std::string err;
    const auto first = firstSample(clip.path, err);
    if (!first) {
        logUnread(clip.path, what, err);
        return std::nullopt;
    }
    Telemetry t;
    bool known = false;
    auto meta = clipMeta(*first, t.model, known, clip.path);
    if (!meta)
        return std::nullopt;
    t.meta = std::move(*meta);
    auto all = frames(clip, err, progress, stopped);
    if (!all) {
        logUnread(clip.path, what, err);
        return std::nullopt;
    }
    t.frames = std::move(*all);
    return t;
}

std::optional<orbiscore::GpsTrack> gpsOf(const Telemetry &t)
{
    orbiscore::GpsTrack gps = orbiscore::MakeDjiGpsTrack(t.frames, t.meta.clipTimestampUs);
    if (gps.fixes.empty())
        return std::nullopt;
    return gps;
}

} // namespace

std::optional<orbiscore::ImuTrack> DjiReader::readImu(const ClipMetadata &clip,
                                                      const ReadProgress &progress) const
{
    const auto t = readTelemetryOf(clip, "motion", progress, nullptr);
    if (!t)
        return std::nullopt;
    return orbiscore::MakeDjiAttitudeTrack(t->frames, t->meta, *t->model);
}

std::optional<orbiscore::GpsTrack> DjiReader::readGps(const ClipMetadata &clip) const
{
    const auto t = readTelemetryOf(clip, "GPS", {}, nullptr);
    return t ? gpsOf(*t) : std::nullopt;
}

std::optional<orbiscore::GpsTrack> DjiReader::readTelemetry(const ClipMetadata &clip,
                                                            const ReadProgress &progress,
                                                            const ImuReady &imuReady) const
{
    // The motion and the GPS are in the same samples, one a frame: the file
    // is gone through once for both. Without motion, only the GPS's read,
    // if it's wanted.
    if (!clip.hasMotion)
        return CameraReader::readTelemetry(clip, progress, imuReady);
    bool stopped = false;
    const auto t = readTelemetryOf(clip, "motion or GPS", progress, &stopped);
    std::optional<orbiscore::ImuTrack> imu;
    if (t)
        imu = orbiscore::MakeDjiAttitudeTrack(t->frames, t->meta, *t->model);
    if (!imuReady(std::move(imu)) || !t || stopped)
        return std::nullopt;
    return gpsOf(*t);
}

std::optional<Thumbnail> DjiReader::readThumbnail(const std::string &path) const
{
    Mp4 mp4;
    if (!mp4.open(path) || mp4.djmd < 0)
        return std::nullopt;
    for (unsigned i = 0; i < mp4.fmt->nb_streams; ++i) {
        const AVStream *st = mp4.fmt->streams[i];
        if (!(st->disposition & AV_DISPOSITION_ATTACHED_PIC) || st->attached_pic.size <= 0)
            continue;
        const char *codec = avcodec_get_name(st->codecpar->codec_id);
        const Bytes pic(st->attached_pic.data, st->attached_pic.data + st->attached_pic.size);
        orbiscore::Image rgb;
        std::string err;
        if (!orbiscore::DecodeStillPicture(pic, codec, 1024, rgb, err)) {
            orbiscore::Warn("[camera] the cover picture of %s doesn't decode: %s\n", path.c_str(),
                            err.c_str());
            return std::nullopt;
        }
        // The Avata 360's is an already reframed view (16:9), the Osmo 360
        // II's the sphere, stitched in the camera (2:1).
        Thumbnail t = ThumbnailFromRgb(rgb);
        t.flat = t.width != 2 * t.height;
        return t;
    }
    return std::nullopt;
}

std::optional<std::string> DjiReader::clipFileFor(const std::string &path) const
{
    const fs::path p(path);
    // The proxy; the .SRT isn't a file the app opens.
    if (lower(p.extension().string()) != ".lrf")
        return std::nullopt;
    std::string stem = p.stem().string();
    if (const auto held = orbiscore::ReadDjiHeldName(path))
        stem = fs::path(*held).stem().string();
    if (!orbiscore::IsDjiTakeName(stem))
        return std::nullopt;
    const std::string osv = sibling(p, stem, ".OSV");
    return osv.empty() ? (p.parent_path() / (stem + ".OSV")).string() : osv;
}

} // namespace camera

namespace camera {

const std::vector<report::ProtobufMask> &DjiReportMasks()
{
    // The product's serial (1.1.5) and the camera's (2.2.3), the GPS (3.4.4)
    // and the altitudes (3.2.11, 3.4.5; docs/formats/dji-360.md).
    // clang-format off: one field a row
    static const std::vector<report::ProtobufMask> masks = {
        {{1, 1, 5}, report::ProtobufMask::Serial},
        {{2, 2, 3}, report::ProtobufMask::Serial},
        {{3, 4, 4}, report::ProtobufMask::Position},
        {{3, 2, 11}, report::ProtobufMask::Altitude},
        {{3, 4, 5}, report::ProtobufMask::Altitude},
    };
    // clang-format on
    return masks;
}

nlohmann::ordered_json DjiReader::report(const ClipMetadata *,
                                         const std::vector<std::string> &files) const
{
    using ojson = nlohmann::ordered_json;
    const std::vector<report::ProtobufMask> &masks = DjiReportMasks();
    std::vector<std::string> serials;
    ojson perFile = ojson::array();
    for (const std::string &f : files) {
        ojson fj = {{"file", report::FileName(f)}};
        Mp4 mp4;
        if (!mp4.open(f)) {
            fj["error"] = "can't open";
        } else {
            fj["encoder"] = mp4.tag("encoder");
            std::vector<Bytes> s;
            std::string err;
            if (mp4.djmd < 0)
                fj["djmd"] = "no djmd track";
            else if (!mp4.samples(2, s, err) || s.empty())
                fj["djmd"] = err.empty() ? "no samples" : err;
            else {
                fj["product"] = orbiscore::DjiProductName(s.front());
                // The first sample holds the clip's and the stream's
                // messages and the first frame's; the second, a frame's alone.
                fj["first_sample"] = report::ProtobufJson(s.front(), masks, &serials);
                if (s.size() > 1)
                    fj["second_sample"] = report::ProtobufJson(s[1], masks, &serials);
            }
        }
        perFile.push_back(std::move(fj));
    }
    return {{"files", std::move(perFile)}, {"serials", serials}};
}

} // namespace camera
