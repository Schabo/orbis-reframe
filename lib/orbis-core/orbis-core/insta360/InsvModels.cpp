// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/insta360/InsvModels.h>
#include <orbis-core/insta360/InsvTrailer.h>

#include <utility>

namespace orbiscore {
namespace {

// The X5's lens-profile table (field 145), as its videos carry it
// (InsvModel::lensProfiles): the image height in mm by the off-axis angle in
// degrees, and the field of view. The three guards carry the same curve.
const LensProfile kX5LensProfiles[] = {
    {"bare", {0, 0.03159, -8.4149999999999999e-05, 2.2010000000000002e-06, -1.284e-08, 0}, 200},
    {"ProtectorA",
     {0, 0.032190650500000001, -9.3724499999999993e-05, 2.5248e-06, -1.4999999999999999e-08, 0},
     195},
    {"ProtectorS",
     {0, 0.032190650500000001, -9.3724499999999993e-05, 2.5248e-06, -1.4999999999999999e-08, 0},
     195},
    {"ProtectorAS",
     {0, 0.032190650500000001, -9.3724499999999993e-05, 2.5248e-06, -1.4999999999999999e-08, 0},
     195},
    {"InvisibleDiveWater",
     {0.00023800000000000001, 0.031119999999999998, 7.306e-06, 4.4270000000000001e-07,
      -3.8920000000000002e-09, 0},
     190},
    {"InvisibleDiveAir",
     {0, 0.029933856599999999, 4.8687399999999997e-05, -6.7840000000000004e-07, 1.2e-09, 0},
     190},
};

// The X5's photos' lens correction (Interval series; docs/formats/
// insta360-x5.md §3.6): the same strings as its videos, but a photo states
// no track order (field 80), so its blocks are read in order, and the
// camera's own stitch of each photo (record 2) turns lens 1 its own way
// (yaw +0.43, pitch -0.60 deg on 13 photos). The per-clip seam fit pooled
// over the odd and over the even photos of the Demo series (77, Premium
// guard), which agree within 0.02 deg and 0.002 %, the mean of the two: on
// each half the other's fit brings the lenses from 0.31-0.33 to 0.05-0.10
// deg apart at the seam (0.08 on all; the strings as read before with the
// correction fitted to them, 0.19).
// One series from one camera.
const SeamCorrection kX5PhotoLensCorrection = {{0.51, -0.465, 0.01}, {0.00040, 0.00073}, 0.999185};

// The guard setting (field 68) as the X5 writes it: 0 bare, 5 with either
// of its guards (docs/formats/insta360-x5.md §5.4), so a guard but not
// which. The X4 Air's bare clip writes 0 too.
const InsvModel::GuardSettingValue kBareOrFittedGuardSettings[] = {
    {0, LensGuardSetting::Bare},
    {5, LensGuardSetting::Fitted},
};

// The X4's lens profiles: its files carry no table (no field 145), so these
// are measured (docs/formats/insta360-x4.md): each guard draws the picture
// larger than the bare lens by a constant scale, +1.4 % Standard and
// +1.6 % Premium. Two methods on one camera agree within 0.2 percentage
// points: the per-clip seam fit over 32 frames of the 5.7K 50 street clips
// (+1.3 / +1.55 % against the bare clip), and the lenses' agreement on the
// chart in the 8K chart clips (+1.50 / +1.58 %, the bare clip's 0.28 deg
// regained to 0.34-0.38). A constant, since only the seam (~90 deg) is
// measured; the chart's per-lens fits scatter more than the guards move.
// The polynomials are the ratio only (ApplyLensProfile divides one by the
// other), and no field of view, so the stitch keeps its own.
const LensProfile kX4LensProfiles[] = {
    {"bare", {0, 1, 0, 0, 0, 0}, 0},
    {"ProtectorA", {0, 1.014, 0, 0, 0, 0}, 0},
    {"ProtectorS", {0, 1.016, 0, 0, 0, 0}, 0},
};

// The X4's guard setting (field 68; docs/formats/insta360-x4.md): set by
// hand, 4 (`ProtectA`) with the Standard guard and 5 (`ProtectS`) with the
// Premium; 6 (`ProtectAuto`) when the camera detects the guard itself, and
// then field 104 says what it found (kX4GuardDetections). Auto with
// nothing found (104 = 3, `Off`) is taken as bare: so read on every 5.7K 50
// sample, guarded or not, and the camera's own stitched thumbnail is bare
// on all of them, so a guard it missed is the user's to pick. 0 (`Common`)
// by telemetry-parser's name, not seen on an X4.
const InsvModel::GuardSettingValue kX4GuardSettings[] = {
    {0, LensGuardSetting::Bare},
    {4, LensGuardSetting::Standard},
    {5, LensGuardSetting::Premium},
    {6, LensGuardSetting::Bare},
};

// The X4's guard detection under auto (field 104): a guard found (1 `A`,
// 2 `S`, 4 `AS`) is a guard fitted, not which: the one clip seen, HDR video
// with the Premium guard, reads 4, and its seam lines up at the Premium
// guard's +1.5 to +1.75 %; which guard 1 and 2 are isn't known.
const InsvModel::GuardSettingValue kX4GuardDetections[] = {
    {1, LensGuardSetting::Fitted},
    {2, LensGuardSetting::Fitted},
    {4, LensGuardSetting::Fitted},
};

// The X3's guard setting (field 68; docs/formats/insta360-x3.md): 6
// (`ProtectAuto`) on every clip seen, all filmed bare, the detection (field
// 104) finding nothing. Its files carry no guard profiles and no guarded clip
// has been seen, so no other value is read.
const InsvModel::GuardSettingValue kX3GuardSettings[] = {
    {6, LensGuardSetting::Bare},
};

// The X3's 3K 100 (InsvModel::CaptureMode::lensCorrection), whose lenses sit
// 0.3 deg apart at the seam with the file's calibration, the same string as
// in the other modes, which it lines up. About the middle of the per-clip
// seam fit (orbiscore::EstimateSeamAlignment) on the two takes there are, two
// days apart: 0.02-0.11 deg left on both, over three stretches each. One
// camera measured.
constexpr SeamCorrection kX3Mode3kCorrection = {{0.0, 0.51, 0.0}, {-0.0036, 0.0}, 1.0008};

const InsvModel kModels[] = {
    {
        .name = "Insta360 X5",
        .maker = "Insta360",
        .imuAxes = "z,-x,-y",
        .standardGuard = "ProtectorA",
        .premiumGuard = "ProtectorS",
        .guardSettings = kBareOrFittedGuardSettings,
        .focalRefW = 5312.0,
        .captureModes = {{3840, "8K"}, {2880, "5.7K"}, {1920, "4K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = "_00_",
        .proxyPrefix = "LRV",
        .proxyToken = "_01_",
        .proxyExt = ".lrv",
        .proxyLens0Left = false,
        .timelapseQuatAxes = "y,z,x",
        .midExposure = true,
        .captureLagMs = -0.5,
        .fileLimitSec = 1799.0,
        .photoGravityAxes = "-z,-x,y",
        .lensProfiles = kX5LensProfiles,
        .photoLensCorrection = &kX5PhotoLensCorrection,
    },
    // IMU axes: the X5's "z,-x,-y", confirmed 2026-11-11 on an 8K 30
    // Standard clip with deliberate yaw/pitch/roll (docs/formats/insta360-x6.md):
    // residual_stab --diagnose horizon ~0.4 deg, correction/raw ratio 1.02 at
    // scale 1; residual pan lowest vs z,x,y and -x,y,-z on the same stretch.
    // File names and proxy layout: the X5's (one .insv + .lrv per take; no
    // X6 proxy checked yet). Timelapse orientation:
    // no X6 timelapse seen yet. Capture time: the X5's, unmeasured. Photos:
    // none seen yet. Calibration: its blocks placed as its field 80 says and
    // its 56-token string read as Gyroflow does, as on the X5 and X4 Air;
    // not measured on an X6 clip.
    {
        .name = "Insta360 X6",
        .maker = "Insta360",
        .imuAxes = "z,-x,-y",
        .focalRefW = 7680.0,
        .captureModes = {{3840, "8K"}, {3008, "6K"}, {1920, "4K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = "_00_",
        .proxyPrefix = "LRV",
        .proxyToken = "_01_",
        .proxyExt = ".lrv",
        .proxyLens0Left = false,
        .midExposure = true,
        .captureLagMs = -0.5,
    },
    // Measured on three clips from one camera, bare lenses, 8K 30, 6K 30 and
    // 4K 50 (docs/formats/insta360-x4.md). IMU axes: the X5's "z,-x,-y", the
    // only signed permutation that leaves no pan under Direction lock on clips
    // turned about every axis (residual_stab --diagnose; any one sign flipped
    // leaves 3-13 times as much). Capture time: the X5's, the per-clip sync
    // fine-tune finding -0.2 to +0.3 ms on all three. Lens sizes: 3840² 8K,
    // 3008² 6K (the X6's), 1920² 4K. Focal reference: field 27's 7424, which
    // every clip carries. File names and proxy: the X5's (one .insv + .lrv,
    // lens 0 on the proxy's right; playback from the proxy lines up in every
    // mode). Guards: its files carry the X5's profile table; whether the
    // camera's guards are named as the X5's isn't known, so they are looked
    // up in that table as the X5's are. Calibration: its blocks reversed,
    // as its field 80 says (PlaceInsvCalibrationBlocks), with the distortion
    // terms read as Gyroflow does, takes the lenses from ~1.4 deg apart at
    // the seam to 0.07-0.15 deg in every mode, with nothing fitted; each
    // alone does less. Lens correction: none. Timelapses, photos, the file
    // length: none seen yet.
    {
        .name = "Insta360 X4 Air",
        .maker = "Insta360",
        .imuAxes = "z,-x,-y",
        .standardGuard = "ProtectorA",
        .premiumGuard = "ProtectorS",
        .guardSettings = kBareOrFittedGuardSettings,
        .focalRefW = 7424.0,
        .captureModes = {{3840, "8K"}, {3008, "6K"}, {1920, "4K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = "_00_",
        .proxyPrefix = "LRV",
        .proxyToken = "_01_",
        .proxyExt = ".lrv",
        .proxyLens0Left = false,
        .midExposure = true,
        .captureLagMs = -0.5,
    },
    // Measured on 23 clips from one camera, every 360 video mode (8K, 5.7K+,
    // 5.7K, 4K up to 100 fps), hand-held (docs/formats/insta360-x4.md). IMU
    // axes: the X5's "z,-x,-y", on a clip turned about every axis under
    // Direction lock: any one sign flipped, or two axes swapped, leaves 3-13
    // times the pan. Capture time: the X5's, the per-clip sync fine-tune
    // finding +0.2 ms. Lens sizes: 3840² 8K, 2880² 5.7K and 5.7K+ alike,
    // 1920² 4K. Focal reference: field 27, which every clip carries and
    // which differs by mode (5632 at 8K and 5.7K+, 5760 at 5.7K and 4K), so
    // no model value. Calibration: the 40-token string only, in an
    // 8000x6000 frame per lens the video is a centred square of
    // (VideoWindowOf), its blocks reversed as its field 80 says: the lenses
    // 0.13-0.17 deg apart at the seam, 0.5-0.67 in order, and the camera's
    // thumbnail agrees.
    // Guards: no profile table in the files, so the row's own, measured
    // (kX4LensProfiles), the X5's overshooting them; the guard setting set
    // by hand says which guard (kX4GuardSettings). File names and proxy:
    // the X5's (one .insv + .lrv, lens 0 on the proxy's right; playback
    // from the proxy lines up in every mode, a 25 fps proxy at 100 fps and
    // half the rate at 48 to 60). Timelapses, photos and the file length:
    // none seen yet.
    {
        .name = "Insta360 X4",
        .maker = "Insta360",
        .imuAxes = "z,-x,-y",
        .standardGuard = "ProtectorA",
        .premiumGuard = "ProtectorS",
        .guardSettings = kX4GuardSettings,
        .guardSettingAuto = 6,
        .guardDetections = kX4GuardDetections,
        .captureModes = {{3840, "8K"}, {2880, "5.7K"}, {1920, "4K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = "_00_",
        .proxyPrefix = "LRV",
        .proxyToken = "_01_",
        .proxyExt = ".lrv",
        .proxyLens0Left = false,
        .midExposure = true,
        .captureLagMs = -0.5,
        .lensProfiles = kX4LensProfiles,
    },
    // A lens per file at 5.7K, proxy LRV_…_11_….insv, telemetry in ms, no
    // lens-guard profiles (docs/formats/insta360-one-x2.md §1, §6, §8). IMU
    // axes: "z,x,y", the X5's turned 180° about sphere X -- measured on both
    // sample takes by fitting the image rotation of four unstabilized views
    // against the gyro (doc §8). Capture time: one lag, the X5's from
    // before its exposure term was found; the ONE X2's own isn't measured
    // (its millisecond timestamps scatter the per-clip sync measurement by
    // about a millisecond, more than its short exposures move it).
    {
        .name = "Insta360 ONE X2",
        .maker = "Insta360",
        .imuAxes = "z,x,y",
        .focalRefW = 2880.0,
        .captureModes = {{2880, "5.7K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1000.0,
        .clipToken = "_00_",
        .secondLensToken = "_10_",
        .proxyPrefix = "LRV",
        .proxyToken = "_11_",
        .proxyExt = ".insv",
        .proxyLens0Left = true,
        .midExposure = false,
        .captureLagMs = -2.3,
    },
    // Measured on fourteen takes from one camera, bare lenses, every 360 video
    // mode, LOG, Active HDR, a timelapse and a TimeShift
    // (docs/formats/insta360-x3.md): the ONE X2's file per lens at 5.7K,
    // one file with both lenses side by side at 4K and 3K, each kind's proxy
    // with a token of its own; lens 0 the proxy's left half on all six. IMU
    // axes: "-z,-x,y", the X5's turned 180 deg about sphere Y, from the clip
    // report's axis fit on every take (95-100 % of the picture's turns
    // explained, gyro scale 0.98-1.01); no clip turned about each axis on
    // purpose yet. Capture time: the X5's, the per-clip sync fine-tune finding
    // 0.0 to +0.9 ms, but for a 3K take whose lens 1 is a frame behind lens 0.
    // Calibration: the 40-token string, in order (no field 80), which leaves
    // the lenses 0.05-0.18 deg apart at the seam at 5.7K and 4K, so no lens
    // correction there; 3K has its own (kX3Mode3kCorrection). A timelapse
    // records the gyro, not an orientation. Photos, the file length: none
    // seen yet.
    {
        .name = "Insta360 X3",
        .maker = "Insta360",
        .imuAxes = "-z,-x,y",
        .guardSettings = kX3GuardSettings,
        .focalRefW = 5760.0,
        .captureModes = {{2880, "5.7K"}, {1920, "4K"}, {1472, "3K", &kX3Mode3kCorrection}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = "_00_",
        .secondLensToken = "_10_",
        .proxyPrefix = "LRV",
        .proxyToken = "_11_",
        .proxyExt = ".lrv",
        .oneFileProxyToken = "_01_",
        .proxyLens0Left = true,
        .midExposure = true,
        .captureLagMs = -0.5,
    },
    // The Dual-Lens 360 Mod (docs/formats/insta360-one-r.md), measured on 86
    // takes from two cameras (81 and 5), firmware v1.1.43 to v2.0.8. The
    // ONE X2's three files; lens 0 the LRV's left half on all 70 proxies.
    // The telemetry tick is the firmware's (ms to v1.2.66, us from v2.0.0),
    // so each file's is told from its exposure record. Its only calibration
    // is field 5, read as equidistant lenses whose circle spans 194 deg: the
    // per-clip seam fit's radius term is +0.06 % (camera A) and +0.03 %
    // (camera B) at the median, so the angle holds on both units. IMU axes:
    // "-z,x,-y", the ONE X2's turned 180 deg about sphere Y, from the clip
    // report's axis fit on six takes with turns, both cameras, v1 and v2
    // firmware (87-99 % of the picture's turns explained, 2-17 deg off the
    // permutation); no clip turned about each axis on purpose yet. Capture
    // time: the ONE X2's lag; the per-clip sync on these takes scatters from
    // -6 to +2 ms around it and doesn't tell another. Lens correction: lens
    // 1's turn alone, since the file's calibration leaves the lenses apart
    // at the seam on every take (0.38 deg mean, 0.08-0.60). The two units'
    // own medians of the per-clip seam fit differ (yaw +0.79 / +0.19, pitch
    // -0.63 / -1.33 deg), so part of the turn is each camera's own: the row
    // takes the mean of the two, each camera one sample of the model, not
    // the median over all takes, 81 of them camera A's. Roll: the median
    // over all takes. With it 0.17 deg on camera A and 0.16 on camera B,
    // worse on 2 of 86.
    {
        .name = "Insta360 OneR",
        .maker = "Insta360",
        .imuAxes = "-z,x,-y",
        .focalRefW = 2880.0,
        .captureModes = {{2880, "5.7K"}},
        .mountDeg = {180.0, 0.0, 0.0},
        .telemetryTickUs = 0.0,
        .clipToken = "_00_",
        .secondLensToken = "_10_",
        .proxyPrefix = "LRV",
        .proxyToken = "_11_",
        .proxyExt = ".insv",
        .proxyLens0Left = true,
        .lensCorrection = {{0.49, -0.98, 0.05}, {0.0, 0.0}, 1.0},
        .midExposure = false,
        .captureLagMs = -2.3,
        .parametersFovDeg = 194.0,
    },
    // A 360 drone writing Insta360's .insv (docs/formats/antigravity-a1.md):
    // both lenses in one file, the proxy PRX_….prx with the clip's own name,
    // no lens-guard profiles, field 27 in the file. The 5.2K and 4K lens
    // sizes are from the spec sheet (no clips yet). IMU axes: "-x,y,-z" in
    // the sphere its mount gives, measured on two flight stretches of turns
    // by fitting the image rotation of four unstabilized views against the
    // gyro (1.3 deg from the free fit, gain ~1; raw +y is also where the
    // accelerometer puts "up" in a hover). Attitude: field 69 as on all
    // three sample clips; the camera sits pitched up 9.7 deg in the
    // airframe, fitted from the attitude's rotation against the gyro on all
    // three (9.5-9.9 deg; one unit measured). Lens correction: the median of
    // the per-clip seam fit (orbiscore::EstimateSeamAlignment) over 17 sample
    // clips in every mode, term by term: the lenses 0.14 deg apart at the
    // seam on average, against 0.42 with the file's calibration alone, and
    // the sharpest seam of the corrections tried. One unit measured, its
    // calibration the same in every clip (docs/formats/antigravity-a1.md).
    // Calibration blocks in order, as its field 80 says
    // (PlaceInsvCalibrationBlocks): reversed, the lenses are 0.66 deg apart
    // at the seam against 0.42, worse on all 17 clips.
    {
        .name = "Antigravity A1",
        .maker = "Antigravity",
        .imuAxes = "-x,y,-z",
        .focalRefW = 5248.0,
        .captureModes = {{3840, "8K"}, {2624, "5.2K"}, {1920, "4K"}},
        .mountDeg = {-90.0, 90.0, 0.0},
        .telemetryTickUs = 1.0,
        .clipToken = nullptr,
        .proxyPrefix = "PRX",
        .proxyToken = nullptr,
        .proxyExt = ".prx",
        .proxyLens0Left = true,
        .imuMount = {0.5, 0.5, -0.5, 0.5},
        .attitudeTiltDeg = 9.7,
        .lensCorrection = {{0.006, 0.238, 0.468}, {-0.000749, 0.000016}, 0.998714},
        .midExposure = true,
        .captureLagMs = -0.5,
    },
};

// The row for a model without its own (FindInsvModel): what the measured
// rows agree on, and "not known" for what one model alone measured, so no
// model's own corrections land on another camera's files.
// - Agreed on: the IMU axes (the X5's, X6's and X4 Air's), Insta360's mount,
//   the 1 us telemetry tick (X5, X6, X4 Air, A1), the capture time (X5,
//   X4 Air, A1), the X line's file names and preview (X5, X6, X4 Air), and
//   the mode names by lens size (each size named alike in every row that
//   has it).
// - Looked up in the file only: the guard profiles' names, which a file
//   without its own table doesn't find (no lensProfiles), so it stitches as
//   a bare lens.
// - The guard setting: 0 bare and 5 a guard, which every row that reads it
//   agrees on (the X4 says which guard with its 5, the X5 doesn't).
// - Not known: the focal reference (FindInsvFocalReference takes it from
//   the calibration), the timelapse and photo orientation axes (not
//   stabilized, not levelled), the file length limit (no guess that a part
//   is missing), any lens correction.
const InsvModel kOtherInsta360 = {
    .name = "general Insta360",
    .maker = "Insta360",
    .imuAxes = "z,-x,-y",
    .standardGuard = "ProtectorA",
    .premiumGuard = "ProtectorS",
    .guardSettings = kBareOrFittedGuardSettings,
    .captureModes = {{3840, "8K"}, {3008, "6K"}, {2880, "5.7K"}, {1920, "4K"}},
    .mountDeg = {180.0, 0.0, 0.0},
    .telemetryTickUs = 1.0,
    .clipToken = "_00_",
    .proxyPrefix = "LRV",
    .proxyToken = "_01_",
    .proxyExt = ".lrv",
    .proxyLens0Left = false,
    .midExposure = true,
    .captureLagMs = -0.5,
};

} // namespace

std::span<const InsvModel> InsvModels() { return kModels; }

const char *InsvModel::captureMode(int lensWidth) const
{
    for (const CaptureMode &m : captureModes)
        if (m.name && m.lensWidth == lensWidth)
            return m.name;
    return "";
}

const SeamCorrection &InsvModel::lensCorrectionFor(bool photo, int lensWidth) const
{
    if (photo)
        return photoLensCorrection ? *photoLensCorrection : lensCorrection;
    for (const CaptureMode &m : captureModes)
        if (m.name && m.lensWidth == lensWidth && m.lensCorrection)
            return *m.lensCorrection;
    return lensCorrection;
}

const InsvModel &FindInsvModel(std::string_view model, bool *known)
{
    for (const InsvModel &m : kModels) {
        if (model == m.name) {
            if (known)
                *known = true;
            return m;
        }
    }
    if (known)
        *known = false;
    return kOtherInsta360;
}

InsvFocalReference FindInsvFocalReference(double cropDstW, const InsvModel &model,
                                          const CameraCalibration &calib)
{
    if (cropDstW > 0)
        return {cropDstW, "field 27"};
    if (model.focalRefW > 0)
        return {model.focalRefW, "model"};
    if (!calib.lensesExt.empty() && calib.lensesExt[0].w > 0)
        return {calib.lensesExt[0].w * 0.5, "calibration"};
    return {};
}

double FindInsvTelemetryTickUs(const InsvModel &model, const std::string &filePath, double fps)
{
    if (model.telemetryTickUs > 0)
        return model.telemetryTickUs;
    return ReadInsvTelemetryTickUs(filePath, fps);
}

} // namespace orbiscore
