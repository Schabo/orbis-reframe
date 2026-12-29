#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <ClipMetadata.h> // camera::ClipMetadata

#include "IStitchSource.h" // stitch::PreviewStitchConfig::LensGuard

namespace orbiscore {
struct CameraCalibration;
struct StitchParams;
} // namespace orbiscore

// What the per-clip measurements (MeasureClipSeam, MeasureClipSync) share:
// why one gave no result, and the set-up step both start with.

namespace stitch {

// Why a measurement gave no result, in kinds the app can put in plain words;
// the result's message says it technically, for the log.
enum class MeasureFailure {
    None, // measured
    Cancelled,
    Unreadable,      // the file, or its frames, can't be read
    NotCamera,       // a video, but not a 360 camera file
    Unsupported,     // a camera file this stitch can't set up (layout, no calibration)
    NoGyro,          // no IMU track, or none the stabilizer can use
    TooLittleDetail, // the picture gave the fit too little to go on
    GpuReset,        // the graphics card was reset meanwhile: may work now
};

// Reads `clipPath`'s metadata and sets its stitch up as NativeStitchSource
// would for the old stitcher, `lensGuard` and `calibration` (the camera's
// own, or null for the file's; without the camera model's lens correction). None on success, with
// `clip` (optional) set; otherwise the kind, with `err`.
MeasureFailure PrepareClipMeasurement(const std::string &clipPath,
                                      PreviewStitchConfig::LensGuard lensGuard,
                                      const LensCalibration *calibration,
                                      orbiscore::CameraCalibration &calib,
                                      orbiscore::StitchParams &params, std::string &err,
                                      std::shared_ptr<const camera::ClipMetadata> *clip = nullptr);

// A clip file's IMU track, waited for on the calling thread: the app's one
// background read of each file (TelemetryCache::trackWait), so a measurement
// doesn't read the file again beside it. Null when the file has none, or
// `progress` returned false. Empty: the measurement reads the file itself
// (tests, tools).
using ImuWait =
    std::function<std::shared_ptr<const orbiscore::ImuTrack>(const camera::ReadProgress &progress)>;

// `clipPath`'s IMU track through `wait`, or read from the file when that's
// empty. `cancel` (optional) ends a wait early, with null.
std::shared_ptr<const orbiscore::ImuTrack>
MeasurementImu(const std::string &clipPath, const ImuWait &wait, const std::atomic<bool> *cancel);

// The time a measurement reads its frame at, for `ms` in `clip`: a video's
// nearest keyframe (orbiscore::SnapToKeyframeMs), so the seek decodes one
// frame; `ms` itself in a series of photos, where every photo is a keyframe
// and snapping would put frames spread over a short series onto the same
// few photos.
int64_t MeasureFrameMs(const camera::ClipMetadata &clip, int64_t ms, double fps);

} // namespace stitch
