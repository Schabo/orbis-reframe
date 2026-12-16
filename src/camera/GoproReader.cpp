// The GoPro MAX and MAX2 as docs/formats/gopro-max.md measured them: the
// sphere already dewarped by the camera and stored as an equi-angular cubemap
// -- two HEVC streams of three cube faces each (the second not adjacent to
// the first), the IMU as GPMF in a `gpmd` data track, and a .THM JPEG preview
// and .LRV proxy beside the clip. The reader fills ClipMetadata and the IMU
// track; the cube->sphere assembly is the stitch's job
// (Projection::EquiAngularCube).

#include "GoproReader.h"

#include "ReaderUtil.h"
#include "ReportUtil.h"

#include <orbis-core/Log.h>
#include <orbis-core/gopro/GoproGps.h>
#include <orbis-core/gopro/GoproImu.h>
#include <orbis-core/gopro/GoproModels.h>
#include <orbis-core/gopro/Gpmf.h>
#include <orbis-core/media/LensDemuxer.h>
#include <orbis-core/media/Mp4Box.h>
#include <orbis-core/media/StillPicture.h>

extern "C" {
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string_view>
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

void logUnread(const std::string &path, const char *what, const std::string &err)
{
    orbiscore::Warn("[camera] %s: can't read the %s: %s\n", path.c_str(), what, err.c_str());
}

// The file's first `n` bytes, ""-short on a shorter file, empty on a read
// error. The maker note sits near the front of every `.360` measured (the
// serial and `GoPro Max` at offset 130), so this is enough to claim a file.
Bytes readHead(const std::string &path, size_t n)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    Bytes b(n);
    f.read(reinterpret_cast<char *>(b.data()), static_cast<std::streamsize>(n));
    b.resize(static_cast<size_t>(std::max(f.gcount(), static_cast<std::streamsize>(0))));
    return b;
}

// Where the maker note starts: `GoPro ` followed by the model's own name.
// The hdlr boxes carry "GoPro AVC" / "GoPro AMB" / "GoPro TCD" strings too,
// and in a fast-start file those could come first; the maker note is the
// only one that names the camera ("GoPro Max", "GoPro Hero13 Black"). The
// MAX2 has no "GoPro " string: it names itself in the global settings (MINF).
size_t findMaker(const Bytes &head)
{
    static const char kMark[] = "GoPro ";
    if (head.size() < sizeof(kMark))
        return std::string::npos;
    for (size_t i = 0; i + sizeof(kMark) <= head.size(); ++i) {
        if (!std::equal(std::begin(kMark), std::end(kMark) - 1, head.begin() + i))
            continue;
        const size_t w = i + 6;
        const auto at = [&](const char *s, size_t n) {
            return w + n <= head.size() &&
                   std::equal(s, s + n, head.begin() + w,
                              [](char a, char b) { return std::tolower(a) == std::tolower(b); });
        };
        if (at("Max", 3) || at("Hero", 4))
            return i;
    }
    return std::string::npos;
}

// The serial: the maker note carries it under an `SNb` tag whose next byte
// is a length, the serial itself ending at the NUL before `GoPro `. Falls
// back to the printable run before the NUL when the tag isn't there.
std::string printableBefore(const Bytes &head, size_t pos)
{
    for (size_t q = pos > 24 ? pos - 24 : 0; q + 4 <= pos; ++q) {
        if (head[q] == 'S' && head[q + 1] == 'N' && head[q + 2] == 'b') {
            const size_t begin = q + 4; // past the tag and its length byte
            if (begin < pos) {
                size_t end = pos; // the serial ends at its NUL
                while (end > begin && head[end - 1] == 0)
                    --end;
                return std::string(reinterpret_cast<const char *>(head.data() + begin),
                                   end - begin);
            }
        }
    }
    size_t begin = pos;
    while (begin && head[begin - 1] == 0)
        --begin;
    while (begin && std::isprint(head[begin - 1]))
        --begin;
    return std::string(reinterpret_cast<const char *>(head.data() + begin), pos - begin);
}

// The model after the maker note, up to the NUL padding.
std::string modelAfter(const Bytes &head, size_t pos)
{
    size_t end = pos + 6; // past "GoPro "
    while (end < head.size() && head[end] != 0)
        ++end;
    return std::string(reinterpret_cast<const char *>(head.data() + pos), end - pos);
}

// Whether `model` names a GoPro 360 camera: the MAX's maker note says "GoPro
// Max", the MAX2's global settings say "MAX2".
bool isMaxModel(std::string_view model)
{
    const std::string m = lower(std::string(model));
    return m.rfind("gopro max", 0) == 0 || m.rfind("max", 0) == 0;
}

// An open file and its GPMF sensor track: the data track whose samples are
// GPMF (tag `gpmd`; the first sample opens with `DEVC`). Closed with it.
struct GpmdFile {
    AVFormatContext *fmt = nullptr;
    int gpmd = -1;
    ~GpmdFile()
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
        if (avformat_find_stream_info(fmt, nullptr) < 0) {
            avformat_close_input(&fmt);
            return false;
        }
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            const AVCodecParameters *p = fmt->streams[i]->codecpar;
            if (p->codec_type == AVMEDIA_TYPE_DATA && (p->codec_tag == MKTAG('g', 'p', 'm', 'd') ||
                                                       p->codec_tag == MKTAG('d', 'e', 'v', 'c'))) {
                gpmd = static_cast<int>(i);
                break;
            }
        }
        return true;
    }
    std::string formatTag(const char *key) const
    {
        const AVDictionaryEntry *e = av_dict_get(fmt->metadata, key, nullptr, 0);
        return e && e->value ? e->value : "";
    }
    // Every sample of the sensor track: its presentation time in
    // microseconds and its bytes, in order. The other streams are discarded
    // unread. False, with `err`, when the track can't be read to its end.
    // `progress` (0..1, by the samples' time through the file) follows it:
    // the samples are spread over the whole file, a seek each. When it asks
    // to stop, false with `stopped` set and `err` empty.
    bool samples(std::vector<std::pair<int64_t, Bytes>> &out, std::string &err,
                 const camera::ReadProgress &progress = {}, bool *stopped = nullptr)
    {
        out.clear();
        if (gpmd < 0)
            return true;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            fmt->streams[i]->discard =
                static_cast<int>(i) == gpmd ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        AVPacket *pkt = av_packet_alloc();
        if (!pkt) {
            err = "out of memory reading the GoPro telemetry";
            return false;
        }
        const AVRational us{1, AV_TIME_BASE};
        const int64_t fileUs = fmt->duration > 0 ? fmt->duration : 0;
        int rc = 0;
        while ((rc = av_read_frame(fmt, pkt)) >= 0) {
            if (pkt->stream_index == gpmd && pkt->size > 0 && pkt->pts != AV_NOPTS_VALUE) {
                out.emplace_back(av_rescale_q(pkt->pts, fmt->streams[gpmd]->time_base, us),
                                 Bytes(pkt->data, pkt->data + pkt->size));
                if (progress && fileUs > 0 &&
                    !progress(
                        std::clamp(static_cast<double>(out.back().first) / fileUs, 0.0, 1.0))) {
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
            err = "the GoPro telemetry can't be read: " + avError(rc);
            return false;
        }
        return true;
    }
    // The sensor track's first sample; false when there is none.
    bool firstSample(Bytes &out)
    {
        if (gpmd < 0)
            return false;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            fmt->streams[i]->discard =
                static_cast<int>(i) == gpmd ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        AVPacket *pkt = av_packet_alloc();
        if (!pkt)
            return false;
        bool found = false;
        while (!found && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == gpmd && pkt->size > 0) {
                out.assign(pkt->data, pkt->data + pkt->size);
                found = true;
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        return found;
    }
    // The camera clock (STMP, microseconds) at the start of the sensor
    // track's first sample: its CameraOrientation's, whose row 0 is video
    // frame 0, else its first stream's. False when there is none.
    bool firstStmp(int64_t &us)
    {
        if (gpmd < 0)
            return false;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            fmt->streams[i]->discard =
                static_cast<int>(i) == gpmd ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        AVPacket *pkt = av_packet_alloc();
        if (!pkt)
            return false;
        bool found = false;
        while (!found && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == gpmd && pkt->size > 0) {
                const orbiscore::GpmfSample s =
                    orbiscore::ParseGpmfSensorSample(pkt->data, pkt->size);
                for (const orbiscore::GpmfStream &st : s)
                    if (st.dataTag == "CORI") {
                        us = st.stmpUs;
                        found = true;
                    }
                if (!found && !s.empty()) {
                    us = s.front().stmpUs;
                    found = true;
                }
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        return found;
    }
};

// A chapter of a GoPro take: `GS`, the two-digit chapter, the take's
// four-digit number (GS012266, GS022266, ...).
struct Chapter {
    int chapter = 0;
    std::string take;
};
std::optional<Chapter> chapterOf(const fs::path &p)
{
    const std::string s = p.stem().string();
    if (s.size() != 8 || (s[0] != 'G' && s[0] != 'g') || (s[1] != 'S' && s[1] != 's') ||
        !std::all_of(s.begin() + 2, s.end(), [](unsigned char c) { return std::isdigit(c); }))
        return std::nullopt;
    const int ch = std::stoi(s.substr(2, 2));
    if (ch < 1)
        return std::nullopt;
    return Chapter{ch, s.substr(4)};
}
fs::path chapterPath(const fs::path &like, int chapter, const std::string &take)
{
    char name[16];
    std::snprintf(name, sizeof name, "%.2s%02d%s", like.stem().string().c_str(), chapter,
                  take.c_str());
    return like.parent_path() / (name + like.extension().string());
}

// Defined below, beside the other global-settings readers.
Bytes readSettingsGpmf(const std::string &path);
std::string settingsText(const Bytes &gpmf, const char *tag);

// The serial in the maker note of `path`, else in the global settings
// (CASN): the MAX2 has only the latter.
std::string serialOf(const std::string &path)
{
    const Bytes head = readHead(path, 65536);
    if (const size_t mark = findMaker(head); mark != std::string::npos)
        return printableBefore(head, mark);
    const Bytes settings = readSettingsGpmf(path);
    return settings.empty() ? std::string() : settingsText(settings, "CASN");
}

// The chapters after `out`'s own file, as `out.parts` after it: the later
// chapter numbers of the same take beside it, from the same camera, with the
// same streams, each placed by the camera's clock (the sensor track's first
// STMP). Measured on a three-chapter take: each chapter starts exactly where
// the one before ends (482.5600 s on, its video 482.5600 s long). A chapter
// number that isn't there doesn't end the take: the next one that is starts
// where the clock puts it, on the frame grid, leaving a gap. One that doesn't
// follow on (another camera, other streams, starting before the one before
// ends) ends the clip there. Then the two ends of the take: the first
// chapter's name when this file is a later one and the first isn't beside it
// (`missingFirst`, the clip starts here), and the next chapter's name when
// the last is as long as the camera writes one (`mayContinueIn`).
void findChapters(ClipMetadata &out, const orbiscore::InsvStreamInfo &s0,
                  const orbiscore::GoproMode &mode)
{
    const fs::path self(out.path);
    const auto ch = chapterOf(self);
    if (!ch)
        return;
    std::error_code ec;
    if (ch->chapter > 1) {
        const fs::path first = chapterPath(self, 1, ch->take);
        if (!fs::exists(first, ec))
            out.missingFirst = first.filename().string();
    }
    int64_t prevStmp = 0;
    {
        GpmdFile f;
        if (!f.open(out.path) || !f.firstStmp(prevStmp))
            return; // no clock to place the next chapter by
    }
    int lastChapter = ch->chapter;
    for (int c = ch->chapter + 1; c <= 99; ++c) {
        const fs::path next = chapterPath(self, c, ch->take);
        if (!fs::exists(next, ec))
            continue; // missing, or past the take's end: a later one is placed by its clock
        const std::string np = next.string();
        if (serialOf(np) != out.serial) {
            orbiscore::Warn("[camera] %s is named like the next chapter of %s but isn't "
                            "from the same camera; the clip ends before it\n",
                            np.c_str(), out.path.c_str());
            break;
        }
        orbiscore::LensDemuxer demux;
        std::string err;
        if (!demux.open(
                np, [](const auto *, const auto *, auto *, std::string &) { return true; }, err) ||
            demux.lensCount() != 2 || demux.lens(0).width != s0.width ||
            demux.lens(0).height != s0.height || std::abs(demux.lens(0).fps - s0.fps) > 1e-3) {
            orbiscore::Warn("[camera] %s continues %s but its video isn't like it%s%s; the "
                            "clip ends before it\n",
                            np.c_str(), out.path.c_str(), err.empty() ? "" : ": ", err.c_str());
            break;
        }
        const int64_t durUs = demux.lens(0).durationUs;
        demux.close();
        int64_t stmp = 0;
        {
            GpmdFile f;
            if (!f.open(np) || !f.firstStmp(stmp)) {
                orbiscore::Warn("[camera] %s has no camera clock to place it by; the clip "
                                "ends before it\n",
                                np.c_str());
                break;
            }
        }
        const Part &prev = out.parts.back();
        Part part{np, {{np, 0}, {np, 1}}, prev.startUs + prev.durationUs, durUs, {}};
        const int64_t onUs = stmp - prevStmp;
        const int64_t slackUs = 100000;
        if (onUs < prev.durationUs - slackUs) {
            orbiscore::Warn("[camera] %s starts before %s ends (%.3f s on, not %.3f); the "
                            "clip ends before it\n",
                            np.c_str(), prev.path.c_str(), onUs * 1e-6, prev.durationUs * 1e-6);
            break;
        }
        if (onUs > prev.durationUs + slackUs && s0.fps > 0.0) {
            part.startUs =
                prev.startUs + std::llround(std::round(onUs * 1e-6 * s0.fps) * 1e6 / s0.fps);
            orbiscore::Warn("[camera] %s starts %.3f s after %s, not %.3f: a gap in the "
                            "clip\n",
                            np.c_str(), onUs * 1e-6, prev.path.c_str(), prev.durationUs * 1e-6);
        }
        out.parts.push_back(std::move(part));
        prevStmp = stmp;
        lastChapter = c;
    }
    // The last chapter as long as the camera writes one: the take may go on
    // in the next chapter's file, which isn't here (or isn't this take's).
    // The camera ends a chapter on a whole telemetry packet (26 frames,
    // 1.04 s at 25 fps), and has ended one a packet early (481.52 s, its
    // neighbours 482.56 s); within two seconds of the length counts as full.
    constexpr double kFullChapterSlackSec = 2.0;
    if (const Part &last = out.parts.back();
        mode.chapterSec > 0.0 && lastChapter < 99 &&
        static_cast<double>(last.durationUs) * 1e-6 >= mode.chapterSec - kFullChapterSlackSec)
        out.mayContinueIn = chapterPath(self, lastChapter + 1, ch->take).filename().string();
    if (out.parts.size() > 1) {
        const Part &last = out.parts.back();
        out.durationMs = (last.startUs + last.durationUs) / 1000;
        orbiscore::Warn("[camera] %s: a take in %zu chapters, %.3f s\n", out.path.c_str(),
                        out.parts.size(),
                        static_cast<double>(last.startUs + last.durationUs) * 1e-6);
    }
}

// The file beside `path` with the same stem and extension `ext` (either
// case), "" when there is none.
std::string sibling(const fs::path &path, const std::string &ext)
{
    std::error_code ec;
    std::string up = ext;
    std::transform(up.begin(), up.end(), up.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    for (const std::string &e : {up, lower(ext)}) {
        const fs::path p = path.parent_path() / (path.stem().string() + e);
        if (fs::exists(p, ec))
            return p.string();
    }
    return {};
}

// The global settings GPMF (moov/udta/GPMF), empty when the file has none
// or can't be read. The MAX writes it at the front, in the `moov` it puts
// before the media.
Bytes readSettingsGpmf(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    f.seekg(0, std::ios::end);
    const uint64_t fileEnd = static_cast<uint64_t>(std::max<std::streamoff>(f.tellg(), 0));
    // The box named `type` among the boxes from `from` to `to`: its payload's
    // start and end.
    const auto find = [&](uint64_t from, uint64_t to, const char *type, uint64_t &start,
                          uint64_t &end) {
        uint64_t at = from;
        while (at + 8 <= to) {
            uint8_t h[16];
            f.clear();
            f.seekg(static_cast<std::streamoff>(at));
            if (!f.read(reinterpret_cast<char *>(h), 8))
                return false;
            uint64_t size =
                (uint64_t(h[0]) << 24) | (uint64_t(h[1]) << 16) | (uint64_t(h[2]) << 8) | h[3];
            uint64_t header = 8;
            if (size == 1) {
                if (!f.read(reinterpret_cast<char *>(h + 8), 8))
                    return false;
                size = 0;
                for (int k = 8; k < 16; ++k)
                    size = size << 8 | h[k];
                header = 16;
            } else if (size == 0) {
                size = to - at;
            }
            if (size < header || at + size > to)
                return false;
            if (std::equal(type, type + 4, reinterpret_cast<const char *>(h + 4))) {
                start = at + header;
                end = at + size;
                return true;
            }
            at += size;
        }
        return false;
    };
    uint64_t moovA, moovB, udtaA, udtaB, gpmfA, gpmfB;
    if (!find(0, fileEnd, "moov", moovA, moovB) || !find(moovA, moovB, "udta", udtaA, udtaB) ||
        !find(udtaA, udtaB, "GPMF", gpmfA, gpmfB) || gpmfB - gpmfA > (1u << 20))
        return {};
    Bytes b(gpmfB - gpmfA);
    f.clear();
    f.seekg(static_cast<std::streamoff>(gpmfA));
    if (!f.read(reinterpret_cast<char *>(b.data()), static_cast<std::streamsize>(b.size())))
        return {};
    return b;
}

// A tag's whole-number values (GPMF types b B s S l L j J, big endian);
// empty when the settings don't have it or it holds something else.
std::vector<int64_t> settingsInts(const Bytes &gpmf, const char *tag)
{
    std::vector<int64_t> out;
    orbiscore::WalkGpmf(gpmf.data(), gpmf.size(), [&](const orbiscore::GpmfEvent &e) {
        if (e.isStruct || e.tag != std::string_view(tag, 4))
            return true;
        const bool isSigned = std::islower(static_cast<unsigned char>(e.type));
        const size_t width = std::tolower(e.type) == 'b'   ? 1
                             : std::tolower(e.type) == 's' ? 2
                             : std::tolower(e.type) == 'l' ? 4
                             : std::tolower(e.type) == 'j' ? 8
                                                           : 0;
        if (width == 0 || e.payload.size() % width != 0)
            return false;
        for (size_t at = 0; at < e.payload.size(); at += width) {
            uint64_t v = 0;
            for (size_t k = 0; k < width; ++k)
                v = v << 8 | static_cast<uint8_t>(e.payload[at + k]);
            if (isSigned && width < 8 && (v >> (8 * width - 1)) != 0)
                v |= ~uint64_t(0) << (8 * width);
            out.push_back(static_cast<int64_t>(v));
        }
        return false;
    });
    return out;
}

// A tag's text (GPMF type c), up to its NUL; "" when the settings don't
// have it or it holds something else.
std::string settingsText(const Bytes &gpmf, const char *tag)
{
    std::string out;
    orbiscore::WalkGpmf(gpmf.data(), gpmf.size(), [&](const orbiscore::GpmfEvent &e) {
        if (e.isStruct || e.tag != std::string_view(tag, 4))
            return true;
        out = std::string(e.payload);
        if (const size_t z = out.find('\0'); z != std::string::npos)
            out.resize(z);
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        return false;
    });
    return out;
}

// The sensor track's packets parsed, each with its video time, as
// orbiscore's GoPro motion functions take them.
void parseSamples(const std::vector<std::pair<int64_t, Bytes>> &packets,
                  std::vector<orbiscore::GpmfSample> &samples, std::vector<int64_t> &ptsUs)
{
    samples.reserve(packets.size());
    ptsUs.reserve(packets.size());
    for (const auto &[pts, bytes] : packets) {
        samples.push_back(orbiscore::ParseGpmfSensorSample(bytes.data(), bytes.size()));
        ptsUs.push_back(pts);
    }
}

} // namespace

CameraReader::Result GoproReader::read(const std::vector<orbiscore::InsvStreamInfo> &streams,
                                       ClipMetadata &out, std::string &err) const
{
    const Bytes head = readHead(out.path, 65536);
    // A 360 clip is exactly the two cube streams; a Hero's single-stream
    // MP4 isn't ours.
    if (streams.size() != 2)
        return Result::NotMine;
    const size_t mark = findMaker(head);
    const Bytes settings = readSettingsGpmf(out.path);
    // The MAX2 carries no "GoPro " maker note: its global settings name it
    // (MINF) and state the cube's projection (PRJT EACO). A MAX's maker note
    // names it.
    const std::string model =
        mark != std::string::npos ? modelAfter(head, mark) : settingsText(settings, "MINF");
    if (model.empty() || !(isMaxModel(model) || settingsText(settings, "PRJT") == "EACO"))
        return Result::NotMine;

    out.maker = "GoPro";
    out.model = model;
    out.serial =
        mark != std::string::npos ? printableBefore(head, mark) : settingsText(settings, "CASN");
    out.projection = Projection::EquiAngularCube;
    bool known = false;
    const orbiscore::GoproMode &mode =
        orbiscore::FindGoproMode(out.model, out.lensWidth, out.lensHeight, &known);
    out.captureMode = mode.name;
    if (!known && orbiscore::GoproModelMeasured(out.model)) {
        // A measured model at a strip size none of its rows has.
        out.untestedMode = StripSizeMode(out.lensWidth, out.lensHeight);
        orbiscore::Warn("[camera] %s: no %s mode at %s in the table; its IMU axes and "
                        "timing taken from the model's general values, untested\n",
                        out.path.c_str(), out.model.c_str(), out.untestedMode.c_str());
    } else if (!known) {
        out.untestedModel = true;
        orbiscore::Warn("[camera] %s: no table entry for the %s; its IMU axes and timing "
                        "taken as the MAX's 5.6K, untested\n",
                        out.path.c_str(), out.model.c_str());
    } else if (mode.provisional) {
        // The row's axes and layout are measured; its picture lag is still
        // taken from the MAX's.
        out.untestedModel = true;
        orbiscore::Warn("[camera] %s: the %s's picture lag is taken as the MAX's 5.6K; "
                        "untested\n",
                        out.path.c_str(), out.model.c_str());
    }

    // Where the faces are: the file's own numbers (PMOD, in the global
    // settings), else the table's, else the relations the 5.6K layout keeps
    // (centre = the stream's height, side = what's left halved, overlap =
    // twice the side's excess over the centre).
    if (const auto stated = orbiscore::LayoutFromPmod(settingsInts(settings, "PMOD"), out.lensWidth,
                                                      out.lensHeight)) {
        out.cubeLayout = *stated;
        if (known && !(mode.layout == *stated))
            orbiscore::Warn("[camera] %s: the file's cube layout (PMOD) differs from the "
                            "table's for the %s; taking the file's\n",
                            out.path.c_str(), mode.name);
    } else if (known) {
        out.cubeLayout = mode.layout;
        orbiscore::Warn("[camera] %s: no usable PMOD; the cube layout from the table\n",
                        out.path.c_str());
    } else {
        orbiscore::EacLayout &l = out.cubeLayout;
        l.centre = out.lensHeight;
        l.side = (out.lensWidth - l.centre) / 2;
        l.overlap = 2 * (l.side - l.centre);
        orbiscore::Warn("[camera] %s: no usable PMOD; the cube layout taken from the "
                        "stream size as the 5.6K's relations, untested\n",
                        out.path.c_str());
    }

    GpmdFile file;
    if (!file.open(out.path)) {
        err = "the GoPro file can't be opened for its metadata";
        return Result::Failed;
    }
    out.firmware = file.formatTag("firmware");
    if (out.firmware.empty())
        out.firmware = settingsText(settings, "FMWR");
    // "2025-04-14T15:46:51.000000Z" -> "2025-04-14T15:46:51".
    if (const std::string created = file.formatTag("creation_time"); created.size() >= 19)
        out.recordedLocal = created.substr(0, 19);

    // The two cube streams, in file order: lens A's faces first. No lens
    // calibration is filled: the cube's geometry is the layout above, and the
    // fisheye calibration in the file's settings describes the lenses before
    // the camera made the cube (the .LRV's picture).
    out.lenses.resize(2);
    out.lenses[0].source = {out.path, 0};
    out.lenses[1].source = {out.path, 1};
    out.calibrated = false;

    // The proxy beside it: the .LRV holds the two raw fisheye circles, not
    // cube faces, so it is listed for the Media panel but not wired as
    // Part::proxyLenses (whose picture must show the same sphere the same
    // way).
    const fs::path self(out.path);
    out.proxyPath = sibling(self, ".LRV");

    Part part{out.path, {}, 0, streams[0].durationUs, {}};
    for (const Lens &l : out.lenses)
        part.lenses.push_back(l.source);
    out.parts = {std::move(part)};
    // A take the camera split into chapters: the chapters after this one,
    // placed by the camera's clock, and whether the take begins or may go
    // on in a file that isn't here.
    findChapters(out, streams[0], mode);
    // Each chapter's .THM preview (the media pool reads the first through
    // readThumbnail), and the later chapters' .LRV: the clip's proxy is the
    // first chapter's.
    for (size_t k = 0; k < out.parts.size(); ++k) {
        const fs::path chapter(out.parts[k].path);
        for (const std::string &f :
             {sibling(chapter, ".THM"), k > 0 ? sibling(chapter, ".LRV") : std::string()})
            if (!f.empty())
                out.sideFiles.push_back(f);
    }

    // The motion: the gyro's rate, measured from the first two sensor
    // samples rather than assumed.
    std::vector<std::pair<int64_t, Bytes>> packets;
    std::string readErr;
    if (!file.samples(packets, readErr)) {
        // The clip itself is fine; only the motion is unknown.
        logUnread(out.path, "motion", readErr);
    } else if (packets.size() >= 2) {
        std::vector<orbiscore::GpmfSample> samples;
        std::vector<int64_t> ptsUs;
        parseSamples(packets, samples, ptsUs);
        if (const double rate = orbiscore::GoproGyroRateHz(samples, ptsUs); rate > 0.0) {
            out.hasMotion = true;
            out.imuRateHz = rate;
        }
        // The GPS facts, over every chapter of the take: rows and fixes, and
        // how long the track runs (gaps between chapters left out), which
        // gates the telemetry read and fills the Media information panel.
        int64_t gpsIntervals = 0;
        const auto countGps = [&](const std::vector<orbiscore::GpmfSample> &ss,
                                  const std::vector<int64_t> &pp) {
            out.gpsRecords += orbiscore::GoproGpsRecords(ss);
            std::string gerr;
            if (const auto t = orbiscore::MakeGoproGpsTrack(ss, pp, gerr)) {
                out.gpsFixes += static_cast<int64_t>(t->fixes.size());
                if (t->fixes.size() >= 2) {
                    out.gpsTrackSec +=
                        double(t->fixes.back().timeMs - t->fixes.front().timeMs) / 1000.0;
                    gpsIntervals += static_cast<int64_t>(t->fixes.size()) - 1;
                }
            }
        };
        countGps(samples, ptsUs);
        for (size_t k = 1; k < out.parts.size(); ++k) {
            GpmdFile pf;
            std::vector<std::pair<int64_t, Bytes>> pp;
            std::string perr;
            if (!pf.open(out.parts[k].path) || !pf.samples(pp, perr))
                continue;
            std::vector<orbiscore::GpmfSample> ss;
            std::vector<int64_t> pu;
            parseSamples(pp, ss, pu);
            countGps(ss, pu);
        }
        if (out.gpsTrackSec > 0.0 && gpsIntervals > 0)
            out.gpsRateHz = double(gpsIntervals) / out.gpsTrackSec;
    }
    return Result::Read;
}

// One file's motion: its gyro rows with the nearest accelerometer row, in
// camera body axes, on the file's own clock (frameTimes from its packets),
// mapped and timed by `mode`, the clip's row (its IMU axes and lag).
// `stopped` is set when `progress` asked the read to stop.
static std::optional<orbiscore::ImuTrack> imuOfFile(const std::string &path,
                                                    const orbiscore::GoproMode &mode,
                                                    const camera::ReadProgress &progress,
                                                    bool &stopped)
{
    GpmdFile file;
    std::string err;
    if (!file.open(path)) {
        logUnread(path, "motion", "the file can't be opened again to read its telemetry");
        return std::nullopt;
    }
    std::vector<std::pair<int64_t, Bytes>> packets;
    if (!file.samples(packets, err, progress, &stopped) || packets.size() < 2) {
        if (stopped)
            return std::nullopt;
        logUnread(path, "motion",
                  err.empty() ? "its sensor track has fewer than two samples" : err);
        return std::nullopt;
    }
    std::vector<orbiscore::GpmfSample> samples;
    std::vector<int64_t> ptsUs;
    parseSamples(packets, samples, ptsUs);
    auto track = orbiscore::MakeGoproImuTrack(samples, ptsUs, mode, err);
    if (!track)
        logUnread(path, "motion", err);
    return track;
}

// One file's GPS track, in that file's own video time.
static std::optional<orbiscore::GpsTrack> gpsOfFile(const std::string &path)
{
    GpmdFile file;
    std::string err;
    if (!file.open(path)) {
        logUnread(path, "GPS", "the file can't be opened again to read its telemetry");
        return std::nullopt;
    }
    std::vector<std::pair<int64_t, Bytes>> packets;
    if (!file.samples(packets, err) || packets.empty()) {
        logUnread(path, "GPS", err.empty() ? "its sensor track has no samples" : err);
        return std::nullopt;
    }
    std::vector<orbiscore::GpmfSample> samples;
    std::vector<int64_t> ptsUs;
    parseSamples(packets, samples, ptsUs);
    auto track = orbiscore::MakeGoproGpsTrack(samples, ptsUs, err);
    if (!track)
        logUnread(path, "GPS", err);
    return track;
}

std::optional<orbiscore::ImuTrack> GoproReader::readImu(const ClipMetadata &clip,
                                                        const ReadProgress &progress) const
{
    const orbiscore::GoproMode &mode =
        orbiscore::FindGoproMode(clip.model, clip.lensWidth, clip.lensHeight);
    bool stopped = false;
    if (clip.parts.size() <= 1)
        return imuOfFile(clip.path, mode, progress, stopped);
    // A take in chapters: each chapter's track by its own file, then one.
    // The chapters run on one camera clock (measured: each starts exactly
    // where the one before ends), and each keeps its own frame times.
    std::vector<orbiscore::ImuTrackPart> tracks;
    for (size_t k = 0; k < clip.parts.size(); ++k) {
        const Part &part = clip.parts[k];
        // Each chapter's share of the whole read is its share of the take.
        camera::ReadProgress partProgress;
        if (progress && clip.durationMs > 0) {
            const double total = static_cast<double>(clip.durationMs) * 1000.0;
            const double from = static_cast<double>(part.startUs) / total;
            const double span = static_cast<double>(part.durationUs) / total;
            partProgress = [&progress, from, span](double f) {
                return progress(std::clamp(from + f * span, 0.0, 1.0));
            };
        }
        auto track = imuOfFile(part.path, mode, partProgress, stopped);
        if (stopped)
            return std::nullopt;
        if (!track) {
            orbiscore::Warn("[camera] no motion data in %s, chapter %zu of %s\n", part.path.c_str(),
                            k + 1, clip.path.c_str());
            continue;
        }
        tracks.push_back({std::move(*track), static_cast<double>(part.startUs) * 1e-6,
                          static_cast<double>(part.durationUs) * 1e-6});
    }
    if (tracks.empty())
        return std::nullopt;
    return orbiscore::JoinImuTracks(std::move(tracks));
}

std::optional<orbiscore::GpsTrack> GoproReader::readGps(const ClipMetadata &clip) const
{
    // The MAX2's GPS9 rows, every chapter of the take on its own clock offset
    // (as readImu places them): timed by their packets in video time, so the
    // track needs no lining-up against the motion. The MAX's GPS5 is a
    // different row and isn't read yet (docs/formats/gopro-max.md, *Files
    // and streams*).
    std::vector<std::pair<std::string, int64_t>> files;
    if (clip.parts.empty())
        files.push_back({clip.path, 0});
    else
        for (const Part &p : clip.parts)
            files.push_back({p.path, p.startUs});
    orbiscore::GpsTrack out;
    for (const auto &[path, startUs] : files) {
        auto track = gpsOfFile(path);
        if (!track) {
            if (files.size() > 1)
                orbiscore::Warn("[camera] no GPS data in %s of %s\n", path.c_str(),
                                clip.path.c_str());
            continue;
        }
        const int64_t offsetMs = static_cast<int64_t>(std::llround(double(startUs) / 1000.0));
        for (orbiscore::GpsFix &f : track->fixes) {
            f.timeMs += offsetMs;
            if (!out.fixes.empty() && f.timeMs <= out.fixes.back().timeMs)
                continue;
            out.fixes.push_back(f);
        }
    }
    if (out.fixes.empty())
        return std::nullopt;
    return out;
}

std::optional<Thumbnail> GoproReader::readThumbnail(const std::string &path) const
{
    const fs::path p(path);
    if (lower(p.extension().string()) != ".360")
        return std::nullopt;
    const std::string thm = sibling(p, ".THM");
    if (thm.empty())
        return std::nullopt;
    std::ifstream f(thm, std::ios::binary);
    if (!f)
        return std::nullopt;
    const Bytes pic((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    orbiscore::Image rgb;
    std::string err;
    if (!orbiscore::DecodeStillPicture(pic, "mjpeg", 1024, rgb, err)) {
        orbiscore::Warn("[camera] the preview of %s doesn't decode: %s\n", path.c_str(),
                        err.c_str());
        return std::nullopt;
    }
    // The .THM is the two fisheye circles side by side (704x352 on the MAX),
    // the .LRV's picture, shown as it is.
    return ThumbnailFromRgb(rgb);
}

std::optional<std::string> GoproReader::clipFileFor(const std::string &path) const
{
    const fs::path p(path);
    const std::string ext = lower(p.extension().string());
    // The proxy and the cube file; the .THM preview belongs to the clip too,
    // but a clip claims only its proxy and its lens files, so ClipFileOf
    // would turn it away; the media pool reads it through readThumbnail.
    if (ext != ".lrv" && ext != ".360")
        return std::nullopt;
    if (p.stem().string().compare(0, 2, "GS") != 0)
        return std::nullopt;
    // A proxy names its own chapter's file: a clip claims only its own
    // file's proxy (ClipMetadata::proxyPath).
    if (ext == ".lrv") {
        const std::string own = sibling(p, ".360");
        return own.empty() ? (p.parent_path() / (p.stem().string() + ".360")).string() : own;
    }
    // A later chapter belongs to the earliest chapter of its take beside it
    // that takes it in (findChapters, past any chapter that's missing), so
    // each chapter is in exactly one clip; else it is a clip of its own. An
    // earlier chapter that doesn't take it in (the take ended before it)
    // isn't the end of the search: a chapter after that one may.
    if (const auto ch = chapterOf(p); ch && ch->chapter > 1) {
        std::error_code ec;
        for (int c = 1; c < ch->chapter; ++c) {
            const fs::path first = chapterPath(p, c, ch->take);
            if (!fs::exists(first, ec))
                continue;
            if (const auto clip = ReadClipMetadata(first.string()))
                for (const Part &part : clip->parts)
                    if (fs::equivalent(part.path, p, ec))
                        return first.string();
        }
    }
    return std::nullopt;
}

} // namespace camera

namespace camera {
namespace {

// A GPMF buffer's tags as a list: each with its type, size and count, and
// its first values. GPS positions and the serial don't show.
nlohmann::ordered_json gpmfJson(const Bytes &b, std::vector<std::string> &serials)
{
    using ojson = nlohmann::ordered_json;
    ojson tags = ojson::array();
    size_t listed = 0;
    orbiscore::WalkGpmf(b.data(), b.size(), [&](const orbiscore::GpmfEvent &e) {
        if (++listed > 400)
            return false;
        ojson t = {{"tag", std::string(e.tag)}, {"depth", e.depth}};
        if (e.isStruct) {
            tags.push_back(std::move(t));
            return true;
        }
        t["type"] = std::string(1, e.type ? e.type : '0');
        t["count"] = e.count;
        t["bytes"] = e.payload.size();
        const std::vector<uint8_t> v(e.payload.begin(), e.payload.end());
        if (e.tag == "GPS5" || e.tag == "GPS9" || e.tag == "GPSA")
            t["values"] = "left out: positions";
        else if (e.tag == "CASN") {
            const std::string sn(v.begin(), std::find(v.begin(), v.end(), uint8_t{0}));
            serials.push_back(sn);
            t["serial"] = report::SerialJson(sn);
        } else if (e.type == 'c' || e.type == 'U' || e.type == 'F')
            t["text"] = std::string(v.begin(), std::find(v.begin(), v.end(), uint8_t{0}));
        else
            t["first_bytes"] = report::Hex(v, 24);
        tags.push_back(std::move(t));
        return true;
    });
    if (listed > 400)
        tags.push_back({{"more", "the rest left out"}});
    return tags;
}

} // namespace

nlohmann::ordered_json GoproReader::report(const ClipMetadata *,
                                           const std::vector<std::string> &files) const
{
    using ojson = nlohmann::ordered_json;
    std::vector<std::string> serials;
    ojson perFile = ojson::array();
    for (const std::string &f : files) {
        ojson fj = {{"file", report::FileName(f)}};
        const Bytes head = readHead(f, 65536);
        const auto udta = orbiscore::ReadMp4UserBox(f, "GPMF", 1 << 16);
        if (const size_t mark = findMaker(head); mark != std::string::npos) {
            fj["model"] = modelAfter(head, mark);
            const std::string sn = printableBefore(head, mark);
            if (!sn.empty()) {
                serials.push_back(sn);
                fj["serial"] = report::SerialJson(sn);
            }
        } else if (udta) {
            // The MAX2 has no maker note: it names itself, and carries its
            // serial, in the device's settings.
            if (const std::string model = settingsText(*udta, "MINF"); !model.empty())
                fj["model"] = model;
            if (const std::string sn = settingsText(*udta, "CASN"); !sn.empty())
                fj["serial"] = report::SerialJson(sn);
        }
        // The device's settings, in the header's udta GPMF box.
        if (udta)
            fj["udta_gpmf"] = gpmfJson(*udta, serials);
        GpmdFile mp4;
        Bytes first;
        if (!mp4.open(f) || mp4.gpmd < 0)
            fj["gpmd"] = "no GPMF track";
        else if (!mp4.firstSample(first))
            fj["gpmd"] = "no samples";
        else
            fj["first_gpmd_sample"] = gpmfJson(first, serials);
        perFile.push_back(std::move(fj));
    }
    return {{"files", std::move(perFile)}, {"serials", serials}};
}

} // namespace camera
