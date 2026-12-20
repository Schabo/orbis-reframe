#pragma once

#include <orbis-core/audio/AudioPart.h>        // orbiscore::AudioPart
#include <orbis-core/metadata/Gps.h>           // orbiscore::GpsTrack
#include <orbis-core/metadata/Imu.h>           // orbiscore::ImuTrack
#include <orbis-core/stitch/EacCubeStitcher.h> // orbiscore::EacLayout
#include <orbis-core/stitch/LensModel.h>       // orbiscore::LensCalibExt, orbiscore::LensPose
#include <orbis-core/stitch/LensProfile.h>     // orbiscore::LensProfile
#include <orbis-core/stitch/LensSource.h>      // orbiscore::LensSource
#include <orbis-core/stab/Motion.h>            // orbiscore::MotionTrack
#include <orbis-core/stitch/SeamCorrection.h>  // orbiscore::SeamCorrection
#include <orbis-core/Ycbcr.h>                  // orbiscore::YcbcrCoding

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// One description of a 360 clip, whichever camera recorded it. Each camera
// family has a reader that fills it from the file (CameraReader.h); the rest
// of the app reads clips only through here, so what differs between cameras
// is data in this description, not a code path per camera.
//
// No Qt, no Vulkan. Needs FFmpeg for the video streams (part of `camera`).

namespace camera {

// How the camera stores the sphere.
enum class Projection {
    DualFisheye,     // two opposite fisheye lenses, stitched here
    EquiAngularCube, // the camera stitched already: six equi-angular cube
                     // faces across two streams (the GoPro MAX,
                     // docs/formats/gopro-max.md)
};

// Where a lens's picture comes from: a file and its n-th video stream (the
// decoders take the same type).
using LensSource = orbiscore::LensSource;

struct Lens {
    LensSource source;
    // The lens's calibration (orbiscore::LensCalibExt), read as `model` says;
    // valid when ClipMetadata::calibrated. The theta-polynomial's fifth
    // term is `k5` (k1..k4 are the calibration's).
    orbiscore::LensModel model = orbiscore::LensModel::Mei;
    orbiscore::LensCalibExt calibration;
    double k5 = 0.0;
    // Where it sits in the camera, which the calibration's angles are
    // counted from (orbiscore::LensPose, orbiscore::StitchParams::lensPose).
    orbiscore::LensPose pose;
    // Where its picture shows the camera itself (orbiscore::LensMask,
    // orbiscore::StitchParams::lensMask); empty for a lens that sees only the
    // scene.
    orbiscore::LensMask mask;
};

// The camera's own preview picture: the whole sphere as an equirectangular
// frame, or (`flat`) a view the camera chose, as on the Antigravity A1. NV12
// (a full-size Y plane, then interleaved U/V at half size), coded as
// `coding` says.
struct Thumbnail {
    int width = 0;
    int height = 0;
    bool flat = false;
    orbiscore::YcbcrCoding coding{orbiscore::YcbcrMatrix::Bt601, false};
    std::vector<uint8_t> nv12; // width * height * 3 / 2 bytes
};

// A stretch of the clip in files of its own: a recording longer than the
// camera's file limit continues in further files (the X5 every 29 min 59 s,
// docs/formats/insta360-x5.md §1), which play back to back as one clip.
struct Part {
    std::string path;               // its clip file
    std::vector<LensSource> lenses; // in lens order, as Lens::source
    int64_t startUs = 0;            // its first frame, in clip time
    int64_t durationUs = 0;
    // The same lenses in the camera's low-res proxy of this part, in lens
    // order: one stream, each lens its half of the frame. Only the picture
    // comes from it -- calibration, motion and timing stay the part's own.
    // Empty when the part has no proxy beside it.
    std::vector<LensSource> proxyLenses;
    // A photo of a series: one frame, shown for durationUs (ClipPart::stillUs).
    bool still = false;
};

struct ClipMetadata {
    std::string path;

    std::string maker; // "Insta360"
    std::string model; // "Insta360 X5", as the file names it
    std::string firmware;
    std::string serial;
    // A model the reader knows the family of but has measured nothing on
    // (orbiscore::FindInsvModel's general row, a DJI product not in the
    // DJI reader's table): the clip opens with the family's general values,
    // and its seam, level and stabilization may be off. The app says so.
    bool untestedModel = false;
    // A model the reader has measured, filmed in a mode it hasn't (a lens
    // size its table has no row for): the mode as the app names it -- the
    // camera's name for it, or the lens picture's size ("3200 px a lens",
    // LensSizeMode). Empty otherwise. The clip opens with the values
    // measured in the model's other modes, which may not hold; the app says
    // so, as for an untested model.
    std::string untestedMode;

    Projection projection = Projection::DualFisheye;
    // Projection::EquiAngularCube: where each stream's faces are along its
    // strip -- the file's own numbers where it states them, else the
    // reader's table for the camera and mode.
    orbiscore::EacLayout cubeLayout;
    std::vector<Lens> lenses; // front lens first; the sources are the first part's
    // The clip's files: one part for a clip in one file, the first being
    // `path`'s. `durationMs` is the whole clip's; the other facts below are
    // the first part's unless they say otherwise.
    std::vector<Part> parts;
    // A recording that isn't all here. A part between two that are leaves a
    // gap in `parts` where it belongs (a part's startUs past the end of the
    // one before), placed by the camera's clock. `missingFirst`: the file
    // the recording starts in (its name), when this file continues it and
    // that one isn't beside it -- certain, since the file or the camera's
    // naming says which file that is (an Insta360 file's field 26, the
    // GoPro MAX's chapter 1); the clip then starts here. `mayContinueIn`: the file name
    // the recording would go on in, when the last part is as long as the
    // camera writes a file (the reader's model or mode row:
    // InsvModel::fileLimitSec, GoproMode::chapterSec) and nothing continues
    // it -- a guess, the files don't say they go on. Both "" otherwise.
    std::string missingFirst;
    std::string mayContinueIn;
    // A series of photos played as a video, a photo a frame (Part::still):
    // how many; 0 for a video.
    int photoCount = 0;
    // A file of the clip that Insta360 software re-wrote with stretches cut
    // out or its speed changed (orbiscore::InsvTimeMap::plainTrim): the clip is
    // lined up with the camera's clock by one offset a file, so
    // stabilization, highlight marks and GPS can be off in it.
    bool unevenTimeMap = false;
    // Every part's lens sources, as the decoders take them.
    std::vector<orbiscore::ClipPart> partSources() const
    {
        std::vector<orbiscore::ClipPart> s;
        for (const Part &p : parts)
            s.push_back({p.startUs, p.lenses, p.still ? p.durationUs : 0});
        return s;
    }
    // The same from the camera's proxies (Part::proxyLenses); empty unless
    // every part has one.
    std::vector<orbiscore::ClipPart> proxySources() const
    {
        std::vector<orbiscore::ClipPart> s;
        for (const Part &p : parts) {
            if (p.proxyLenses.empty())
                return {};
            s.push_back({p.startUs, p.proxyLenses, p.still ? p.durationUs : 0});
        }
        return s;
    }
    bool calibrated = false; // every lens has its calibration from the file
    // How the lenses sit in the picture: the turn from the stitch's lens
    // frame to the sphere's forward and up, yaw / pitch / roll in degrees
    // (orbiscore::StitchParams::outYawDeg / outPitchDeg / outRollDeg). The
    // camera's, not the file's: the calibration places the lenses relative
    // to each other, not how the camera is held.
    double mountYawDeg = 180.0;
    double mountPitchDeg = 0.0;
    double mountRollDeg = 0.0;
    // The camera model's correction on top of the file's lens calibration
    // (orbiscore::InsvModel::lensCorrection, orbiscore::StitchParams::modelCorrection).
    orbiscore::SeamCorrection lensCorrection;

    // Every lens stream's picture: decoded size, rate, length.
    int lensWidth = 0;
    int lensHeight = 0;
    double fps = 0.0;
    int64_t durationMs = 0;
    // The camera's name for the resolution it was filmed at ("8K"), or "".
    std::string captureMode;

    // The colour profile, as the file names it ("standard", "I_Log"; "" when
    // it doesn't say), and the log profile by its maker's name ("I-Log"), ""
    // when it wasn't filmed in log. A log clip looks flat until the maker's
    // LUT for that profile is applied.
    std::string colorProfile;
    std::string logProfile;

    // The lens shape with nothing in front of it and with each lens guard
    // (accessory profiles: orbiscore::ApplyLensProfile); empty when neither
    // the file nor its camera's model has one.
    std::optional<orbiscore::LensProfile> bareLens;
    std::optional<orbiscore::LensProfile> standardGuard;
    std::optional<orbiscore::LensProfile> premiumGuard;
    // What was in front of the lenses by the camera's own setting (an
    // Insta360's field 68, read as its model writes it:
    // orbiscore::InsvModel::guardSettings): bare, a guard (the X5, which
    // doesn't say which), or the guard by name (the X4); empty when the file
    // doesn't say.
    std::optional<orbiscore::LensGuardSetting> guardSetting;

    // When recording started, by the camera's own clock: local time with no
    // zone, "YYYY-MM-DDThh:mm:ss"; "" when the file doesn't say. The date a
    // title shows, and what the Media information panel lists.
    std::string recordedLocal;

    // The highlight marks set while recording, as video ms from the first
    // frame, in time order, every part's; empty when the files have none. Marks outside the
    // video (a trimmed file's cut-off part) are left out.
    std::vector<int64_t> highlightMs;

    // The camera's low-res proxy next to the clip (the first part's), "" if
    // not found; its lenses are Part::proxyLenses.
    std::string proxyPath;
    // The take's other files beside the clip that the app doesn't read for
    // it -- the GoPro MAX's `.THM` preview and its later chapters' `.LRV`,
    // the DJI Avata 360's `.SRT` -- every part's that were there when the
    // clip was read. They belong to the clip: removing it from the file
    // system takes them too.
    std::vector<std::string> sideFiles;

    // What the file records besides the picture. Facts for the Media
    // information panel; the motion track itself comes from ReadClipImu.
    // `hasMotion`: the file records how the camera moved -- an IMU
    // (`imuRateHz`), or in a timelapse the camera's own orientation per
    // frame in its place (`orientationPerFrame`; no IMU, so no
    // accelerometer either; in a series of photos up alone, `heading`).
    bool hasMotion = false;
    double imuRateHz = 0.0;
    bool orientationPerFrame = false;
    // The motion data says which way the camera turned (a gyro, or an
    // orientation with a heading): false for a series of photos, which hold
    // only which way is up -- levelled, but no direction can be held.
    bool heading = true;
    int64_t exposureRecords = 0; // every part's together
    double rollingShutterMs = 0.0;
    // When the video doesn't play in real time: seconds of the camera's
    // clock per second of video (orbiscore::CaptureScale; 1 for a normal clip),
    // what the motion data and the GPS are timed by. In slow motion the rate
    // the sensor captured at (`captureFps`, 0 = as stored), in a timelapse
    // the time between frames (`timelapseIntervalSec`, 0 = not one).
    double captureScale = 1.0;
    double captureFps = 0.0;
    double timelapseIntervalSec = 0.0;
    // The motion data's clock tick in microseconds, as the reader found it
    // (on an Insta360, orbiscore::FindInsvTelemetryTickUs); 0 where it isn't
    // known, and then the motion, marks and GPS aren't used.
    double telemetryTickUs = 0.0;
    // GPS track: presence only, never positions -- the panel is what people
    // screenshot for bug reports. The track itself comes from ReadClipTelemetry.
    // The counts and seconds are every part's together.
    int64_t gpsRecords = 0;
    int64_t gpsFixes = 0;     // records with an acquired position
    double gpsRateHz = 0.0;   // position updates per second
    double gpsTrackSec = 0.0; // seconds of track, gaps left out
};

// Why ReadClipMetadata gave no clip.
enum class ReadFailure {
    Unreadable, // missing, not a video, or a camera reader failed on it
    NotCamera,  // a video, but no camera reader knows it
};

// The clip at `path`, read once and cached (until the file changes). Null
// with `err` (technical words) and `why` set when it can't be read or no
// camera reader knows it. Safe from any thread.
std::shared_ptr<const ClipMetadata>
ReadClipMetadata(const std::string &path, std::string *err = nullptr, ReadFailure *why = nullptr);

// The file that names the clip `path` belongs to: for another file of a
// take -- a lens's own file or the camera's proxy (the ONE X2's
// `VID_…_10_…` and `LRV_…_11_….insv`) -- the take's clip file, once that
// file is read and claims `path`; for any other file `path` itself. A file
// of a later part of a split take (its proxy, a GoPro chapter's `.LRV`)
// leads on to the take's first file when that one takes it in too, so the
// take opens whole from any of its files. Empty, with `err` set, when `path`
// is named as such a file but its clip file isn't there or doesn't claim
// it. `partFile`, if given, gets the file the camera's reader names for
// `path` (for a later part's proxy, that part's own file), or `path` when
// none does. Safe from any thread.
std::string ClipFileOf(const std::string &path, std::string *err = nullptr,
                       std::string *partFile = nullptr);

// Where `path`'s sound comes from: each part of the clip it names, from
// where it starts in the clip -- or `path` alone at 0 when it isn't a clip
// (a music file) or is one file. Safe from any thread.
std::vector<orbiscore::AudioPart> ClipAudioParts(const std::string &path);

// How far a long read has come, 0..1, called on the reading thread. A
// reader that can't tell calls it once, at 1, or not at all. Returning false
// asks the read to stop: it then gives nothing, as if the clip had none (a
// reader too quick to bother may finish anyway).
using ReadProgress = std::function<bool(double fraction)>;

// The clip's IMU, lined up with its video. Not cached: a long clip's track is
// tens of MB. nullopt when the clip has none (or can't be read). A take in
// chapters on a memory card can take seconds: `progress` follows it.
std::optional<orbiscore::ImuTrack> ReadClipImu(const std::string &path,
                                               const ReadProgress &progress = {});

// What the overlays read from a clip besides the picture, lined up with its
// video: the GPS track, and the vehicle's lean and G-forces from the IMU
// (orbiscore::BuildMotion). A GPS track the camera timed only by its clock stamp
// (GpsTrack::clockStamped) is matched against that motion
// (orbiscore::AlignGpsByAcceleration). Not cached, like the IMU: read when an
// overlay needs it, seconds for a long clip, so off the GUI thread. Each part
// is empty when the clip has none (or can't be read). `imu` is the track the
// motion was worked out from (ReadClipImu), for whoever stabilizes the clip:
// one read of the file serves both. `progress` follows the IMU's read, as
// ReadClipImu's; stopped, the result is empty. `imuRead`, if given, gets the
// track as soon as it's read (null when the clip has none), before the
// motion is worked out from it -- that takes as long again as the read --
// so a stabilizer needn't wait for it; it's asked again, at 1, before and
// while the motion is worked out, and stops it there too.
struct ClipTelemetry {
    std::optional<orbiscore::GpsTrack> gps;
    orbiscore::MotionTrack motion;
    std::shared_ptr<const orbiscore::ImuTrack> imu;
};
using ImuRead = std::function<void(const std::shared_ptr<const orbiscore::ImuTrack> &imu)>;
ClipTelemetry ReadClipTelemetry(const std::string &path, const ReadProgress &progress = {},
                                const ImuRead &imuRead = {});

// The camera's own preview picture, nullopt when the file has none.
std::optional<Thumbnail> ReadClipThumbnail(const std::string &path);

} // namespace camera
