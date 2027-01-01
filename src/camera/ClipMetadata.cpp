#include "ClipMetadata.h"

#include "DjiReader.h"
#include "GoproReader.h"
#include "Insta360Reader.h"

#include <orbis-core/Log.h>
#include <orbis-core/media/LensDemuxer.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <system_error>

namespace camera {
namespace {

// Asked in turn; the first that knows the file reads it.
const std::vector<const CameraReader *> &readers()
{
    static const Insta360Reader insta360;
    static const DjiReader dji;
    static const GoproReader gopro;
    static const std::vector<const CameraReader *> all = {&insta360, &dji, &gopro};
    return all;
}

// A file as it was read.
struct Stamp {
    std::string path;
    std::filesystem::file_time_type mtime;
    std::uintmax_t size = 0;
};

struct Cached {
    std::filesystem::file_time_type mtime;
    std::uintmax_t size = 0;
    std::shared_ptr<const ClipMetadata> clip;
    const CameraReader *reader = nullptr;
    // The clip's other files (a lens in a file of its own, a later part of a
    // split recording): a change to one is a change to the clip.
    std::vector<Stamp> others;
    std::optional<Stamp> folder; // its folder, by its time alone
};

std::mutex g_mx;
std::map<std::string, Cached> g_cache;

// The file as it is now; false if it can't be looked at.
bool stat(const std::string &path, std::filesystem::file_time_type &mtime, std::uintmax_t &size)
{
    std::error_code ec;
    mtime = std::filesystem::last_write_time(path, ec);
    if (ec)
        return false;
    size = std::filesystem::file_size(path, ec);
    return !ec;
}

// The cached entry for `path`, read if it's missing or the file changed.
// Reads run outside the lock; two threads may read the same new file once
// each.
Cached lookup(const std::string &path, std::string *err, ReadFailure *why)
{
    if (why)
        *why = ReadFailure::Unreadable;
    std::filesystem::file_time_type mtime;
    std::uintmax_t size = 0;
    if (!stat(path, mtime, size)) {
        if (err)
            *err = "file not found";
        return {};
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (auto it = g_cache.find(path);
            it != g_cache.end() && it->second.mtime == mtime && it->second.size == size &&
            std::all_of(it->second.others.begin(), it->second.others.end(),
                        [](const Stamp &o) {
                            std::filesystem::file_time_type m;
                            std::uintmax_t n = 0;
                            return stat(o.path, m, n) && m == o.mtime && n == o.size;
                        }) &&
            [&] {
                const auto &d = it->second.folder;
                std::error_code ec;
                return !d || std::filesystem::last_write_time(d->path, ec) == d->mtime;
            }())
            return it->second;
    }

    ClipRead r = ReadClipFresh(path);
    if (!r.clip) {
        if (err)
            *err = r.error;
        if (why && r.unknownVideo)
            *why = ReadFailure::NotCamera;
        return {};
    }
    Cached c{mtime, size, std::move(r.clip), r.reader, {}};
    // The folder, for a part of the recording that turns up or goes (a file
    // added or removed changes the folder's time).
    if (Stamp d{std::filesystem::path(path).parent_path().string(), {}, 0}; !d.path.empty()) {
        std::error_code ec;
        d.mtime = std::filesystem::last_write_time(d.path, ec);
        if (!ec)
            c.folder = std::move(d);
    }
    for (const Part &part : c.clip->parts)
        for (const LensSource &l : part.lenses) {
            Stamp o{l.path, {}, 0};
            if (o.path != path &&
                std::none_of(c.others.begin(), c.others.end(),
                             [&](const Stamp &x) { return x.path == o.path; }) &&
                stat(o.path, o.mtime, o.size))
                c.others.push_back(std::move(o));
        }
    std::lock_guard<std::mutex> lk(g_mx);
    g_cache[path] = c;
    return c;
}

} // namespace

const std::vector<const CameraReader *> &CameraReaders() { return readers(); }

ClipRead ReadClipFresh(const std::string &path)
{
    ClipRead r;
    std::string e;
    orbiscore::LensDemuxer demux;
    if (!demux.open(
            path, [](const auto *, const auto *, auto *, std::string &) { return true; }, e)) {
        r.error = "demux open failed: " + e;
        return r;
    }
    for (int i = 0; i < demux.lensCount(); ++i)
        r.streams.push_back(demux.lens(i));
    demux.close();

    auto clip = std::make_shared<ClipMetadata>();
    clip->path = path;
    const orbiscore::InsvStreamInfo &s0 = r.streams.front(); // open() fails without a video stream
    clip->lensWidth = s0.width;
    clip->lensHeight = s0.height;
    // DJI Osmo 360 split recording mode: both streams are 3840x1920, each
    // lens using half the width (1920x1920). Adjust so they map to the 4K mode.
    if (clip->lensWidth == 3840 && clip->lensHeight == 1920 && r.streams.size() == 2) {
        // Check if the second stream has the same dimensions (split recording)
        if (r.streams[1].width == 3840 && r.streams[1].height == 1920) {
            clip->lensWidth = clip->lensHeight = 1920;
        }
    }
    clip->fps = s0.fps;
    clip->durationMs = s0.durationMs;
    for (const CameraReader *reader : readers()) {
        switch (reader->read(r.streams, *clip, e)) {
        case CameraReader::Result::NotMine:
            continue;
        case CameraReader::Result::Failed:
            r.reader = reader;
            r.error = e;
            return r;
        case CameraReader::Result::Read:
            // A reader that knows no parts: the clip is one.
            if (clip->parts.empty()) {
                Part one{path, {}, 0, s0.durationUs, {}};
                for (const Lens &l : clip->lenses)
                    one.lenses.push_back(l.source);
                clip->parts.push_back(std::move(one));
            }
            r.reader = reader;
            r.clip = std::move(clip);
            return r;
        }
    }
    r.error = "not a recognised 360 camera file";
    r.unknownVideo = true;
    return r;
}

std::shared_ptr<const ClipMetadata> ReadClipMetadata(const std::string &path, std::string *err,
                                                     ReadFailure *why)
{
    return lookup(path, err, why).clip;
}

namespace {

// Whether `clip` takes `path` in as one of its files: a part's clip or lens
// file, a proxy (the clip's or a part's), or a side file.
bool Claims(const ClipMetadata &clip, const std::string &path)
{
    const auto same = [&](const std::string &other) {
        std::error_code ec;
        return !other.empty() && std::filesystem::equivalent(other, path, ec);
    };
    if (same(clip.proxyPath))
        return true;
    for (const Part &part : clip.parts) {
        if (same(part.path))
            return true;
        for (const LensSource &l : part.lenses)
            if (same(l.path))
                return true;
        for (const LensSource &l : part.proxyLenses)
            if (same(l.path))
                return true;
    }
    for (const std::string &f : clip.sideFiles)
        if (same(f))
            return true;
    return false;
}

} // namespace

std::string ClipFileOf(const std::string &path, std::string *err, std::string *partFile)
{
    if (partFile)
        *partFile = path;
    for (const CameraReader *r : readers()) {
        const std::optional<std::string> clipFile = r->clipFileFor(path);
        if (!clipFile)
            continue;
        const std::string name = std::filesystem::path(*clipFile).filename().string();
        std::error_code ec;
        if (!std::filesystem::exists(*clipFile, ec)) {
            if (err)
                *err = "part of the clip " + name + ", which isn't in the same folder";
            return {};
        }
        std::string e;
        const auto clip = ReadClipMetadata(*clipFile, &e);
        if (!clip) {
            if (err)
                *err = "part of the clip " + name + ", which can't be read (" + e + ")";
            return {};
        }
        if (!Claims(*clip, path)) {
            if (err)
                *err = "named as part of the clip " + name + ", which doesn't match it";
            return {};
        }
        if (partFile)
            *partFile = *clipFile;
        // A reader names a later part's own file for its proxy or lens file
        // (the part's file read alone claims them); that file may itself be
        // a later part of a take, which then opens whole. Kept at the part
        // when the take doesn't take `path` in.
        const std::string take = ClipFileOf(*clipFile);
        if (!take.empty() && take != *clipFile)
            if (const auto whole = ReadClipMetadata(take); whole && Claims(*whole, path))
                return take;
        return *clipFile;
    }
    return path;
}

std::vector<orbiscore::AudioPart> ClipAudioParts(const std::string &path)
{
    // Asked for every sound on the timeline whenever it changes, music files
    // too, which lookup() would open each time: remember which aren't clips.
    static std::mutex mx;
    static std::map<std::string, Stamp> notClips;
    Stamp now{path, {}, 0};
    if (!stat(path, now.mtime, now.size))
        return {{path, 0}};
    {
        std::lock_guard<std::mutex> lk(mx);
        if (const auto it = notClips.find(path);
            it != notClips.end() && it->second.mtime == now.mtime && it->second.size == now.size)
            return {{path, 0}};
    }
    const Cached c = lookup(path, nullptr, nullptr);
    if (!c.clip) {
        std::lock_guard<std::mutex> lk(mx);
        notClips[path] = now;
        return {{path, 0}};
    }
    if (c.clip->parts.size() < 2)
        return {{path, 0}};
    std::vector<orbiscore::AudioPart> parts;
    for (const Part &p : c.clip->parts)
        parts.push_back({p.path, p.startUs});
    return parts;
}

std::optional<orbiscore::ImuTrack> ReadClipImu(const std::string &path,
                                               const ReadProgress &progress)
{
    const Cached c = lookup(path, nullptr, nullptr);
    if (!c.clip || !c.clip->hasMotion)
        return std::nullopt;
    return c.reader->readImu(*c.clip, progress);
}

ClipTelemetry ReadClipTelemetry(const std::string &path, const ReadProgress &progress,
                                const ImuRead &imuRead)
{
    ClipTelemetry out;
    const Cached c = lookup(path, nullptr, nullptr);
    if (!c.clip) {
        if (imuRead)
            imuRead(nullptr);
        return out;
    }
    bool stopped = false;
    const ReadProgress follow = [&](double f) {
        stopped = progress && !progress(f);
        return !stopped;
    };
    out.gps = c.reader->readTelemetry(
        *c.clip, progress ? follow : ReadProgress(), [&](std::optional<orbiscore::ImuTrack> &&imu) {
            if (stopped) {
                if (imuRead)
                    imuRead(nullptr);
                return false;
            }
            if (imu)
                out.imu = std::make_shared<const orbiscore::ImuTrack>(std::move(*imu));
            // The track to whoever stabilizes the clip now; the motion worked
            // out from it after (as long again), unless the read is stopped
            // meanwhile: the read's progress stays at the end, and returning
            // false still stops it.
            if (imuRead)
                imuRead(out.imu);
            if (out.imu) {
                stopped = progress && !progress(1.0);
                if (!stopped)
                    out.motion = orbiscore::BuildMotion(*out.imu, [&] {
                        stopped = stopped || (progress && !progress(1.0));
                        return stopped;
                    });
            }
            return !stopped && c.clip->gpsFixes > 0;
        });
    if (stopped)
        return {};
    // The match is by the accelerometer, which a per-frame orientation doesn't have.
    if (!out.gps || !out.gps->clockStamped || !c.clip->hasMotion || c.clip->orientationPerFrame)
        return out;
    const auto fit =
        orbiscore::AlignGpsByAcceleration(*out.gps, out.motion.forwardG, out.motion.stepSec);
    if (!fit) {
        orbiscore::Warn("[camera] GPS in %s: its speed doesn't match the IMU clearly; timed "
                        "by the camera's clock alone\n",
                        path.c_str());
        return out;
    }
    orbiscore::Warn("[camera] GPS in %s lined up with the IMU: it ran %.2f s behind the video "
                    "at the start, %.2f s at the end\n",
                    path.c_str(), fit->shifts.front().second, fit->shifts.back().second);
    for (orbiscore::GpsFix &f : out.gps->fixes)
        f.timeMs = fit->videoMs(f.timeMs);
    return out;
}

std::optional<orbiscore::GpsTrack> CameraReader::readTelemetry(const ClipMetadata &clip,
                                                               const ReadProgress &progress,
                                                               const ImuReady &imuReady) const
{
    std::optional<orbiscore::ImuTrack> imu;
    if (clip.hasMotion)
        imu = readImu(clip, progress);
    if (!imuReady(std::move(imu)))
        return std::nullopt;
    return readGps(clip);
}

std::optional<Thumbnail> ReadClipThumbnail(const std::string &path)
{
    for (const CameraReader *r : readers())
        if (auto t = r->readThumbnail(path))
            return t;
    return std::nullopt;
}

} // namespace camera
