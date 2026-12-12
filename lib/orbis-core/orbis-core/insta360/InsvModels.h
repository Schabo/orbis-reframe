// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/stitch/LensModel.h>
#include <orbis-core/stitch/LensProfile.h>
#include <orbis-core/stitch/SeamCorrection.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// What differs between models that write Insta360's `.insv` (Insta360's own,
// and the Antigravity A1) and isn't in the file: measured or documented per
// model, one row each (docs/formats/). Everything a file does say is read
// from it instead.

namespace orbiscore {

// How a model's 56-token calibration string (docs/formats/insta360-x5.md
// §5.3) lays out its distortion terms, idx 16-23.
enum class InsvDistortionReading {
    // The X5's: p1 p2, then thin prism s1..s4 at r^2 / r^4 / r^2 / r^4;
    // idx 22-23 unread. Its chart fits best this way.
    ThinPrism,
    // Gyroflow's (telemetry-parser's `insta360_v6`): the tangential pair
    // in the other order and growing with r^2 (idx 18-19), then thin prism
    // at r^2 (idx 20-21) and at r^4 (idx 22-23).
    GrowingTangential,
};

// Each field's default is its "not known" value (null, 0, false, empty), so
// a row names only what is known of its model. The IMU axes, the mount, the
// telemetry tick, the capture time and the file names are stated in every
// row, even where they match another's: each is measured or read per model,
// never taken from another row.
struct InsvModel {
    const char *name = nullptr;  // the trailer's model field, "Insta360 X5"
    const char *maker = nullptr; // "Insta360"

    // IMU sensor axis -> stitched sphere (+X right, +Y up, -Z forward), see
    // ImuTrack::axisMap. X5: "z,-x,-y", measured 2026-09-25 by fitting
    // essential-matrix camera rotation from raw renders against the
    // (correctly synced) gyro: three view directions of VID_20250904_193105
    // agree to a few degrees, and a gravity fit on another clip found the same
    // permutation (docs/formats/insta360-x5.md §6.3).
    const char *imuAxes = nullptr;

    // The lens-profile names (0x101 field 145, or lensProfiles below) for
    // the standard and premium lens guards. A = standard, S = premium, as
    // the X4 writes its guard setting by hand (field 68: 4 `ProtectA` with
    // the Standard guard, 5 `ProtectS` with the Premium; guardSettings);
    // the X5's ProtectorA / ProtectorS / ProtectorAS carry identical data.
    // Null when the model's files carry no profile table and the row has
    // none (the X6: no field 145, so the stitch takes every lens as bare).
    const char *standardGuard = nullptr;
    const char *premiumGuard = nullptr;

    // What the camera's lens-guard setting (field 68, telemetry-parser's
    // `offset_states`) means on the model's files, by value; a value not
    // listed isn't used (and is logged). Empty when the model's files
    // don't carry the field, or what it says isn't known.
    struct GuardSettingValue {
        int64_t value = -1;
        LensGuardSetting setting = LensGuardSetting::Bare;
    };
    std::span<const GuardSettingValue> guardSettings = {};
    // When the guard setting is `guardSettingAuto` (the camera detects the
    // guard itself), what the detection found (field 104,
    // `guard_detected_type`) by value, in place of the setting's own
    // reading; a value not listed leaves it. -1 / empty when the model has
    // no such setting or what it says isn't known.
    int64_t guardSettingAuto = -1;
    std::span<const GuardSettingValue> guardDetections = {};

    // The focal reference window's width (LensCalibExt::focalRefW) for files
    // that don't carry field 27. The X5's 5312; the X6's 7680 (its clips
    // carry the field, docs/formats/insta360-x6.md). 0 when not known:
    // FindInsvFocalReference then takes it from the calibration.
    double focalRefW = 0;

    // Capture modes by the square lens picture's width; unused entries are
    // {0, nullptr}.
    // 5.7K+ records the same stream shape as 5.7K, so it can't be told apart
    // (docs/formats/insta360-x5.md §3.3).
    struct CaptureMode {
        int lensWidth = 0;
        const char *name = nullptr; // "8K"
    };
    CaptureMode captureModes[4] = {};

    // The capture mode named for a lens picture `lensWidth` wide, or "".
    const char *captureMode(int lensWidth) const;

    // How the lenses sit in the picture: the turn from the stitch's lens
    // frame to the sphere's forward and up, as yaw, pitch, roll in degrees
    // (StitchParams::outYawDeg / outPitchDeg / outRollDeg). The calibration
    // places the lenses relative to each other; how the camera is held isn't
    // in the file. Insta360's cameras: {180, 0, 0}, lens 0's opposite
    // forward and the lenses level. The Antigravity A1 carries its lenses
    // looking down and up.
    double mountDeg[3] = {0, 0, 0};

    // The trailer's telemetry clock tick (IMU, exposure and field 24
    // timestamps), in microseconds: 1 on the X5 / X6, 1000 on the ONE X2,
    // whose stamps are milliseconds (docs/formats/insta360-one-x2.md §8).
    // 0 where it isn't the model's but the firmware's: each file's is then
    // told from its exposure records (FindInsvTelemetryTickUs).
    double telemetryTickUs = 0;

    // File names on the card, taken from the clip's own (`VID_…`, the file
    // with the trailer). `clipToken`: the lens token in the clip's name
    // (`_00_`), null when the names carry none (the A1's `VID_<date>_<time>
    // _<n>.insv`). `secondLensToken`: the token that names the second lens's
    // file in its place when the clip's file holds one lens only (null: the
    // model always writes both lenses into one file). The proxy's prefix,
    // token in place of `clipToken` (null with it) and extension:
    // `LRV_…_01_….lrv` on the X5, `PRX_….prx` on the A1.
    const char *clipToken = nullptr;
    const char *secondLensToken = nullptr;
    const char *proxyPrefix = nullptr;
    const char *proxyToken = nullptr;
    const char *proxyExt = nullptr;
    // The proxy holds both fisheyes side by side in one stream; true when
    // lens 0 (the clip's first stream, or its `clipToken` file) is the left
    // half: the ONE X2 and the A1, where the X5 puts it on the right.
    bool proxyLens0Left = false;

    // How a flight controller's attitude track (InsvTelemetry::attitude)
    // turns into "up" for the IMU: body <- IMU = Ry(attitudeTiltDeg) *
    // R(imuMount)^T, about the body's right axis. `imuMount` is field 69's
    // value {w, x, y, z}, used only when a file with an attitude track
    // doesn't carry the field. The tilt is the camera's pitch in the airframe,
    // which the file doesn't say. Unused without an attitude track ({1, 0, 0,
    // 0}, 0 on the cameras).
    double imuMount[4] = {1, 0, 0, 0};
    double attitudeTiltDeg = 0;

    // The correction the model's files need on top of their own lens
    // calibration, in the per-clip seam fit's terms (orbiscore::SeamCorrection:
    // lens 1's turn and centre, both lenses' radius), as offsets from the
    // file's values, so each camera keeps its own calibration under it
    // (StitchParams::modelCorrection): measured where the file's calibration
    // alone keeps the lenses apart at the seam on every clip of the model.
    // Not applied over a chart calibration, which replaces the file's. None
    // ({}) on the cameras whose calibration lines the lenses up as it is.
    SeamCorrection lensCorrection = {};

    // The axes of the orientation a timelapse records in place of the gyro
    // (record 0x1800, InsvTelemetry::timelapse_quats) -> the stitched sphere,
    // a signed permutation as imuAxes. Null when unknown: the timelapse then
    // isn't stabilized. X5: "y,z,x", measured on the six sample timelapses
    // (2026-11-05) -- body +z is world up within 2-4 deg, the bike's lean
    // lies across the travel the picture shows only under this map, and
    // its turns go the way the GPS course does (docs/formats/insta360-x5.md
    // §3.5).
    const char *timelapseQuatAxes = nullptr;

    // When a frame's picture was taken, from the frame's time in the
    // trailer (field 24 and the exposure record) and the IMU's latency
    // (field 28): `midExposure` true, each sensor row at the middle of its
    // exposure, the centre row at the frame's time + field 28 +
    // captureLagMs - that frame's exposure time (record 0x400) / 2; false,
    // at the frame's time + field 28 + captureLagMs whatever the exposure.
    // X5 and A1: true, -0.5 ms, by the per-clip sync measurement
    // (stitch::MeasureClipSync) on three windows of every sample clip
    // against the window's exposure and readout time: the best lag fell by
    // half of each ms of exposure on both (X5 0.3-10 ms on 19 clips, 0.31 ms
    // RMS left; A1 0.4-5 ms on 16, 0.10 ms), the readout time (6-21 ms)
    // moved it by nothing (docs/formats/insta360-x5.md §7.1).
    bool midExposure = false;
    double captureLagMs = 0;

    // The longest file the camera writes, in seconds of video: a longer
    // recording goes on in another file (docs/formats/insta360-x5.md §1).
    // A last part about this long, with nothing beside it to continue it,
    // may have lost its continuation -- the first file doesn't say it goes
    // on. X5: 29 min 59 s, per Insta360 (its `_019` holds 1799.8 s). 0 when
    // not known: no such guess.
    double fileLimitSec = 0;

    // The axes of the gravity a 360 photo stores (record 0x300: one unit
    // vector, repeated, and no gyro) -> the stitched sphere, a signed
    // permutation as imuAxes. Null when unknown: photos aren't levelled.
    // X5: "-z,-x,y", video's imuAxes turned half a turn about the vertical,
    // measured 2026-11-25 on the Interval series in the samples: the horizon
    // it gives lies on the real one all round on a photo 14 deg off level in
    // a curve and on one 3.6 deg off (docs/formats/insta360-x5.md §3.6).
    const char *photoGravityAxes = nullptr;

    // The lens-profile table (0x101 field 145) for a file of the model that
    // carries none -- the X5's photos don't (§3.6) -- so a lens guard can
    // still be set on them. X5: the table its videos carry, byte for byte
    // the same on every file of both X5s sampled (two cameras, firmware
    // v1.5.6 to v1.11.10). Empty when not known: such a file stitches as a
    // bare lens.
    std::span<const LensProfile> lensProfiles = {};

    // The calibration strings carry each lens's radial model -- focal
    // length (fx, fy) and radial distortion (k1-k4) -- in the other lens's
    // place: true on the X5. Every string makes lens 0's picture 0.57 % the
    // larger, while a chart, Insta360 Studio's All-off export and the
    // camera's own stitched preview all make lens 1 the larger by about as
    // much; the chart's fitted focal lengths are the file's, exchanged,
    // within 0.05 %. Exchanged, the template stitch is 0.11 deg from
    // Studio's All-off in the seam band (median, two clips) against 0.45,
    // and the chart's reprojection falls on both lenses; fx alone does less
    // (docs/formats/insta360-x5.md §5.3). False on the A1, whose string
    // matches Studio as it stands (an exchange puts it 0.3 % off), and where
    // unmeasured. The same on photos: the lenses are the same, and the X5's
    // photos' seam is the sharper exchanged too, though the camera's own
    // stitch of a photo uses the strings as written (§3.6).
    bool radialModelsExchanged = false;

    // The calibration string's two blocks are the lenses the other way
    // round: block 0 is track 1's lens, block 1 track 0's. Each block's yaw
    // and pitch are then given in its lens's frame turned a half turn about
    // the optical axis, and change sign; its roll doesn't. True on the X4
    // Air: its lenses meet ~1.4 deg apart at the seam in every mode with the
    // blocks in order, 0.07-0.15 deg (with GrowingTangential) reversed,
    // nothing fitted, and the camera's own stitched thumbnail agrees
    // (docs/formats/insta360-x4.md). True on the X4 too: 0.13-0.17 deg
    // reversed, 0.5-0.67 in order. Their trailers say nothing the X5's
    // doesn't (field 80, `TRACK0_STREAM10`, on all three), and on the X5
    // reversed blocks double the seam error: a model's fact, not the file's.
    bool calibrationBlocksReversed = false;

    // How the model's calibration string lays out its distortion terms.
    InsvDistortionReading distortionReading = InsvDistortionReading::ThinPrism;

    // The angle across the image circle of the "Parameters" string
    // (metadata field 5, ParseParametersString), in degrees, for a model
    // whose files carry no MEI string: the lenses are then calibrated from
    // field 5 as equidistant lenses that reach this angle at the circle's
    // radius, which the file doesn't give. The radius is taken in field
    // 27's window, as the MEI strings' fx are (the centres in the string's
    // frame), and the angle is measured in that reading. 0: not calibrated
    // from field 5.
    double parametersFovDeg = 0;

    // lensCorrection for the model's photos where it differs from its
    // videos' -- the same strings, the lenses placed another way by the
    // camera's photo pipeline. Null: a photo takes lensCorrection.
    const SeamCorrection *photoLensCorrection = nullptr;

    // lensCorrection for a video, or for a photo (photoLensCorrection where
    // the model has one).
    const SeamCorrection &lensCorrectionFor(bool photo) const
    {
        return photo && photoLensCorrection ? *photoLensCorrection : lensCorrection;
    }
};

// The model's corrections to its files' lens calibration, in place: its
// blocks put on their lenses (InsvModel::calibrationBlocksReversed), its
// distortion terms read its way (InsvModel::distortionReading), the radial
// models exchanged (InsvModel::radialModelsExchanged). A no-op for a model
// that needs none, or a calibration without two lenses.
void ApplyInsvModelCalibration(const InsvModel &model, CameraCalibration &calib);

// Every row measured on a model of its own.
std::span<const InsvModel> InsvModels();

// The row for `model` (the trailer's model field). A model without its own
// row gets a general one, not another model's: only what the measured rows
// agree on, and "not known" (null, empty, 0, false) for everything one
// model alone measured, such as the X5's exchanged radial models or its
// photos' gravity axes. `*known` (if given) is set false then, so the
// caller can say the camera is untested.
const InsvModel &FindInsvModel(std::string_view model, bool *known = nullptr);

// The width of the sensor window a calibration's fx / fy are given in
// (LensCalibExt::focalRefW), and where it came from: field 27's
// `cropDstW` when the file carries it ("field 27"), else the model's
// focalRefW ("model"), else half the width of the calibration's own frame
// ("calibration"), which holds both lenses side by side: each lens's whole
// sensor window. That is exact where the camera doesn't crop the window
// (the A1's 5248, the X5's photos' 5376) and a few percent large where it
// does (X5 video 1.2 %, the ONE X2 5.6 %), still nearer than another
// model's number for a sensor of another size. {0, nullptr} when the
// calibration has no frame either.
struct InsvFocalReference {
    double w = 0;
    const char *from = nullptr;
};
InsvFocalReference FindInsvFocalReference(double cropDstW, const InsvModel &model,
                                          const CameraCalibration &calib);

// The telemetry clock tick of `model`'s file `filePath`, in microseconds:
// the row's (InsvModel::telemetryTickUs), or where the row has none, the
// file's own (ReadInsvTelemetryTickUs; `fps` is the video's rate). 0 when
// neither says.
double FindInsvTelemetryTickUs(const InsvModel &model, const std::string &filePath, double fps);

} // namespace orbiscore
