// Standalone checks for the cleanroom stitch core (orbis-core): calibration
// string parsing, lens profiles, the linear-algebra helpers, and
// FisheyeStitcher geometry, the trailer's thumbnail record, the lens streams'
// Y'CbCr conversion. All synthetic -- no
// .insv file, no FFmpeg, no Qt -- so it links only the dependency-free `insv`
// and `orbiscore_metadata` libs and runs anywhere. Exit code
// is the failure count. Mirrors the model tests' harness (tests/support/ModelTest.h).

#include <orbis-core/stitch/BlurQuads.h>
#include <orbis-core/insta360/Calibration.h>
#include <orbis-core/dji/DjiGps.h>
#include <orbis-core/dji/DjiImu.h>
#include <orbis-core/dji/DjiLens.h>
#include <orbis-core/dji/DjiMeta.h>
#include <orbis-core/dji/DjiModels.h>
#include <orbis-core/gopro/GoproGps.h>
#include <orbis-core/gopro/GoproImu.h>
#include <orbis-core/gopro/GoproModels.h>
#include <orbis-core/gopro/Gpmf.h>
#include <orbis-core/stitch/EacCubeStitcher.h>
#include <orbis-core/stitch/FisheyeProjection.h>
#include <orbis-core/metadata/Gps.h>
#include <orbis-core/Image.h>
#include <orbis-core/insta360/InsvImu.h>
#include <orbis-core/insta360/InsvModels.h>
#include <orbis-core/insta360/InsvTrailer.h>
#include <orbis-core/Log.h>
#include <orbis-core/media/Mp4Box.h>
#include <orbis-core/media/Mp4BoxTree.h>
#include <orbis-core/Protobuf.h>
#include <orbis-core/stab/AxisMapFit.h>
#include <orbis-core/stab/GyroStabilizer.h>
#include <orbis-core/stab/Motion.h>
#include <orbis-core/stitch/SeamAlignment.h>
#include <orbis-core/stitch/SeamColourBlend.h>
#include <orbis-core/stitch/SeamCut.h>
#include <orbis-core/stitch/SeamFade.h>
#include <orbis-core/stitch/SeamDepth.h>
#include <orbis-core/stitch/SeamFlow.h>
#include <orbis-core/stitch/SeamWindow.h>
#include <orbis-core/Smooth.h>
#include <orbis-core/Ycbcr.h>
#include <cstring>
#include <optional>

#include "support/CommaLocale.h"
#include "support/TestTrailer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

using testtrailer::Bytes;
using testtrailer::insvTrailer;
using testtrailer::TrailerRecord;

constexpr double kPi = std::numbers::pi;
constexpr double kDeg = kPi / 180.0;

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

orbiscore::CameraCalibration x5Calibration(); // below

// Stitch parameters with Insta360's lens poses, as the camera's reader sets
// them; the stitch's own default is no camera's.
orbiscore::StitchParams insta360Params()
{
    orbiscore::StitchParams p;
    for (int i = 0; i < 2; ++i)
        p.lensPose[i] = orbiscore::Insta360LensPose(i);
    return p;
}

// The short "Parameters" maker-note string from the X5 sample clips: an
// equidistant lens per side, which the extended parser rejects.
const char *kX5Params = "2 2663.208 2705.380 2687.820 0.326 -0.017 89.997 "
                        "2648.963 8071.630 2687.090 -0.283 -0.065 88.577 10752 5376 1137";

// The exact extended MEI calibration string from the X5 sample clip
// VID_20250904_193105 (plaintext in the .insv trailer / the .lrv.pb sidecar).
const char *kX5Extended = "2_2.000000_4294.030_4293.860_2703.310_2684.030_0.241_0.068_89.993_"
                          "0.000000_0.000000_0.000000_"
                          "0.22969893_1.60199785_-1.24233508_-3.16975212_0.00000000_"
                          "-0.00144594_0.00040147_-0.00395632_-0.00326463_0.00195414_0.00044626_"
                          "0.01116405_0.00953672_10752_5376_113_"
                          "2.000000_4277.660_4277.270_8073.210_2692.040_-0.088_-0.141_88.580_"
                          "0.000774_0.000174_-0.031796_"
                          "0.24695949_1.25187707_0.26544470_-5.21495152_0.00000000_"
                          "-0.00144929_-0.00059055_0.00577204_0.01037207_-0.00314844_-0.00378038_"
                          "-0.00842754_-0.02442369_10752_5376_113_394240";

void testExtendedCalibration()
{
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseExtendedCalibrationString(kX5Extended, c));
    CHECK(c.lensesExt.size() == 2);
    if (c.lensesExt.size() != 2)
        return;
    const auto &e0 = c.lensesExt[0];
    const auto &e1 = c.lensesExt[1];
    CHECK(near(e0.xi, 2.0, 1e-9));
    CHECK(near(e0.fx, 4294.030, 1e-3) && near(e0.fy, 4293.860, 1e-3));
    CHECK(near(e0.cx, 2703.310, 1e-3) && near(e0.cy, 2684.030, 1e-3));
    CHECK(near(e0.yaw, 0.241, 1e-3) && near(e0.pitch, 0.068, 1e-3));
    CHECK(near(e0.k[0], 0.22969893, 1e-6) && near(e0.k[3], -3.16975212, 1e-6));
    CHECK(near(e0.w, 10752.0, 1e-6) && near(e0.h, 5376.0, 1e-6));
    CHECK(near(e1.cx, 8073.210, 1e-3)); // back lens: offset in the side-by-side frame
    CHECK(near(e1.k[0], 0.24695949, 1e-6));
    // Idx 16-23 Gyroflow's way: the pair the other way round, its growth
    // with r^2, thin prism at r^2 (s[0], s[2]) and at r^4 (s[1], s[3]).
    CHECK(e0.p[0] == 0.00040147 && e0.p[1] == -0.00144594);
    CHECK(e0.pr[0] == -0.00326463 && e0.pr[1] == -0.00395632);
    CHECK(e0.s[0] == 0.00195414 && e0.s[2] == 0.00044626 && e0.s[1] == 0.01116405 &&
          e0.s[3] == 0.00953672);
    // The old reading, to recognise what was measured against it: idx 16-21
    // as p1 p2 s1..s4, nothing growing.
    {
        orbiscore::LensCalibExt t = e0;
        orbiscore::ThinPrismReading(t);
        CHECK(t.p[0] == -0.00144594 && t.p[1] == 0.00040147 && t.s[0] == -0.00395632 &&
              t.s[1] == -0.00326463 && t.s[2] == 0.00195414 && t.s[3] == 0.00044626 &&
              t.pr[0] == 0 && t.pr[1] == 0);
    }

    // Field 80 puts the blocks on their lenses: TRACK0_STREAM10 reverses
    // them, each one's yaw and pitch turned and its centre in its lens's
    // half; TRACK0_STREAM00 or nothing leaves them. Reversing is its own
    // inverse.
    {
        orbiscore::CameraCalibration x = c;
        orbiscore::PlaceInsvCalibrationBlocks(orbiscore::kInsvTrack0Stream10, x);
        const auto &r0 = x.lensesExt[0], &r1 = x.lensesExt[1];
        CHECK(r0.fx == e1.fx && r0.k[0] == e1.k[0] && r0.pr[0] == e1.pr[0] && r0.tz == e1.tz);
        CHECK(near(r0.cx, 8073.210 - 5376.0, 1e-9) && near(r1.cx, 2703.310 + 5376.0, 1e-9));
        CHECK(r0.yaw == -e1.yaw && r0.pitch == -e1.pitch && r0.roll == e1.roll);
        CHECK(r1.fx == e0.fx && r1.yaw == -e0.yaw && r1.pitch == -e0.pitch && r1.roll == e0.roll);
        orbiscore::ReverseInsvCalibrationBlocks(x.lensesExt[0], x.lensesExt[1]);
        CHECK(near(x.lensesExt[0].cx, e0.cx, 1e-9) && x.lensesExt[0].yaw == e0.yaw &&
              x.lensesExt[1].cx == e1.cx && x.lensesExt[1].fx == e1.fx);
        for (const int64_t order : {int64_t{0}, int64_t{2}}) {
            orbiscore::CameraCalibration y = c;
            orbiscore::PlaceInsvCalibrationBlocks(order, y);
            CHECK(y.lensesExt[0].fx == e0.fx && y.lensesExt[0].cx == e0.cx &&
                  y.lensesExt[1].yaw == e1.yaw);
        }
    }

    // A model without a row of its own gets the general one, none of the
    // X5's own corrections: its strings stand as they are, no photo axes,
    // timelapse axes, guard table, lens correction or file limit; what the
    // measured rows agree on stays.
    {
        bool known = true;
        const orbiscore::InsvModel &m = orbiscore::FindInsvModel("Insta360 X9", &known);
        const orbiscore::InsvModel &x5 = orbiscore::FindInsvModel("Insta360 X5");
        CHECK(!known && &m != &x5);
        for (const orbiscore::InsvModel &row : orbiscore::InsvModels())
            CHECK(&row != &m);
        CHECK(!m.photoGravityAxes && !m.timelapseQuatAxes && !m.photoLensCorrection &&
              m.lensProfiles.empty() && m.fileLimitSec == 0.0 &&
              m.lensCorrection == orbiscore::SeamCorrection{} && m.focalRefW == 0.0 &&
              m.parametersFovDeg == 0.0);
        CHECK(std::string(m.maker) == "Insta360" && std::string(m.imuAxes) == x5.imuAxes &&
              m.telemetryTickUs == 1.0 && m.mountDeg[0] == 180.0 && m.midExposure &&
              m.captureLagMs == x5.captureLagMs);
        CHECK(
            std::string(m.captureMode(3840)) == "8K" && std::string(m.captureMode(3008)) == "6K" &&
            std::string(m.captureMode(2880)) == "5.7K" && std::string(m.captureMode(1920)) == "4K");
        // Each size named alike in every measured row that names it.
        for (const orbiscore::InsvModel &row : orbiscore::InsvModels())
            for (const orbiscore::InsvModel::CaptureMode &mode : row.captureModes)
                if (mode.name && *m.captureMode(mode.lensWidth))
                    CHECK(std::string(m.captureMode(mode.lensWidth)) == mode.name);

        // The focal reference: field 27, else the row's, else half the
        // calibration's frame (the X5's 10752: 5376, its photos' window).
        const orbiscore::InsvFocalReference f27 = orbiscore::FindInsvFocalReference(5312, m, c);
        CHECK(f27.w == 5312 && std::string(f27.from) == "field 27");
        const orbiscore::InsvFocalReference row = orbiscore::FindInsvFocalReference(0, x5, c);
        CHECK(row.w == 5312 && std::string(row.from) == "model");
        const orbiscore::InsvFocalReference frame = orbiscore::FindInsvFocalReference(0, m, c);
        CHECK(frame.w == 5376 && std::string(frame.from) == "calibration");
        CHECK(!orbiscore::FindInsvFocalReference(0, m, orbiscore::CameraCalibration{}).from);
    }

    // The X4 has a row of its own: the X5's axes and timing, the focal
    // reference from each file's field 27 alone, its blocks reversed as the
    // X4 Air's but its 40-token string read as written, its own guard
    // profiles and guard setting, none of the X5's own corrections.
    {
        bool known = false;
        const orbiscore::InsvModel &x4 = orbiscore::FindInsvModel("Insta360 X4", &known);
        const orbiscore::InsvModel &x5 = orbiscore::FindInsvModel("Insta360 X5");
        CHECK(known && std::string(x4.name) == "Insta360 X4");
        CHECK(std::string(x4.imuAxes) == x5.imuAxes && x4.midExposure &&
              x4.captureLagMs == x5.captureLagMs && x4.telemetryTickUs == 1.0 &&
              x4.mountDeg[0] == 180.0);
        CHECK(std::string(x4.captureMode(3840)) == "8K" &&
              std::string(x4.captureMode(2880)) == "5.7K" &&
              std::string(x4.captureMode(1920)) == "4K" && !*x4.captureMode(3008));
        CHECK(x4.focalRefW == 0.0 && std::string(x4.standardGuard) == "ProtectorA" &&
              std::string(x4.premiumGuard) == "ProtectorS" && x4.lensProfiles.size() == 3);
        // The guards draw the picture larger by a constant +1.4 % (Standard)
        // and +1.6 % (Premium); bare leaves the stitch's field of view.
        const orbiscore::LensProfile *bare = nullptr;
        const orbiscore::LensProfile *standard = nullptr;
        const orbiscore::LensProfile *premium = nullptr;
        for (const orbiscore::LensProfile &p : x4.lensProfiles) {
            if (p.name == "bare")
                bare = &p;
            if (p.name == x4.standardGuard)
                standard = &p;
            if (p.name == x4.premiumGuard)
                premium = &p;
        }
        CHECK(bare && standard && premium);
        if (bare && standard && premium) {
            orbiscore::StitchParams pb, ps, pp;
            CHECK(orbiscore::ApplyLensProfile(pb, bare, nullptr) && !pb.accessory &&
                  pb.fovDeg == orbiscore::StitchParams{}.fovDeg);
            CHECK(orbiscore::ApplyLensProfile(ps, bare, standard) && ps.accessory &&
                  ps.fovDeg == orbiscore::StitchParams{}.fovDeg);
            CHECK(orbiscore::ApplyLensProfile(pp, bare, premium) && pp.accessory);
            orbiscore::FisheyeStitcher ss, sp;
            const orbiscore::CameraCalibration x5 = x5Calibration();
            CHECK(ss.configure(x5, 3840, 3840, ps) && sp.configure(x5, 3840, 3840, pp));
            for (const double deg : {5.0, 60.0, 92.0})
                CHECK(near(ss.accessoryScale(deg * kDeg), 1.014, 1e-9) &&
                      near(sp.accessoryScale(deg * kDeg), 1.016, 1e-9));
        }
        // Field 68: set by hand it names the guard; auto (6) is bare, as the
        // camera's own stitch takes it.
        const auto settingOf = [](const orbiscore::InsvModel &m,
                                  int64_t v) -> std::optional<orbiscore::LensGuardSetting> {
            for (const orbiscore::InsvModel::GuardSettingValue &g : m.guardSettings)
                if (g.value == v)
                    return g.setting;
            return std::nullopt;
        };
        CHECK(settingOf(x4, 4) == orbiscore::LensGuardSetting::Standard &&
              settingOf(x4, 5) == orbiscore::LensGuardSetting::Premium &&
              settingOf(x4, 6) == orbiscore::LensGuardSetting::Bare &&
              settingOf(x4, 0) == orbiscore::LensGuardSetting::Bare && !settingOf(x4, 1));
        // Under auto (6), the detection's finding: a guard found is a guard
        // fitted, nothing found (3) leaves auto's bare.
        bool detections = x4.guardSettingAuto == 6 && !x4.guardDetections.empty();
        for (const orbiscore::InsvModel::GuardSettingValue &g : x4.guardDetections)
            detections =
                detections && g.value != 3 && g.setting == orbiscore::LensGuardSetting::Fitted;
        CHECK(detections);
        CHECK(x5.guardSettingAuto == -1 && x5.guardDetections.empty());
        // The X5 (and every other row that reads it) says only that a guard
        // is fitted.
        CHECK(settingOf(x5, 5) == orbiscore::LensGuardSetting::Fitted &&
              settingOf(x5, 0) == orbiscore::LensGuardSetting::Bare && !settingOf(x5, 4) &&
              !settingOf(x5, 6));
        CHECK(settingOf(orbiscore::FindInsvModel("Insta360 X9"), 5) ==
                  orbiscore::LensGuardSetting::Fitted &&
              settingOf(orbiscore::FindInsvModel("Insta360 X4 Air"), 5) ==
                  orbiscore::LensGuardSetting::Fitted &&
              orbiscore::FindInsvModel("Insta360 X6").guardSettings.empty());
        CHECK(x4.lensCorrection == orbiscore::SeamCorrection{} && !x4.photoGravityAxes &&
              !x4.timelapseQuatAxes && !x4.photoLensCorrection && x4.fileLimitSec == 0.0);
    }

    // The X4 Air has a row of its own: the X5's axes and timing, the X6's
    // 6K, its own focal reference, and none of the X5's own corrections.
    {
        bool known = false;
        const orbiscore::InsvModel &air = orbiscore::FindInsvModel("Insta360 X4 Air", &known);
        const orbiscore::InsvModel &x5 = orbiscore::FindInsvModel("Insta360 X5");
        CHECK(known && std::string(air.name) == "Insta360 X4 Air");
        CHECK(std::string(air.imuAxes) == x5.imuAxes && air.midExposure &&
              air.captureLagMs == x5.captureLagMs && air.telemetryTickUs == 1.0);
        CHECK(std::string(air.captureMode(3840)) == "8K" &&
              std::string(air.captureMode(3008)) == "6K" &&
              std::string(air.captureMode(1920)) == "4K" && !*air.captureMode(2880));
        CHECK(air.focalRefW == 7424.0);
        CHECK(air.lensCorrection == orbiscore::SeamCorrection{} && air.lensProfiles.empty() &&
              !air.photoGravityAxes && !air.timelapseQuatAxes && air.fileLimitSec == 0.0);
    }

    // Tolerates the string embedded in a longer buffer (as it sits in a
    // protobuf field in the trailer, between binary framing bytes).
    orbiscore::CameraCalibration c2;
    const std::string embedded =
        std::string("\x01\x02\x03prefix", 9) + kX5Extended + std::string("\x00\x04end", 5);
    CHECK(orbiscore::ParseExtendedCalibrationString(embedded, c2));
    CHECK(c2.lensesExt.size() == 2);

    // Rejects strings that aren't the 56-token extended form; leaves `out` empty.
    orbiscore::CameraCalibration c3;
    CHECK(!orbiscore::ParseExtendedCalibrationString(kX5Params, c3)); // short "p2_" form
    CHECK(c3.lensesExt.empty());
    CHECK(!orbiscore::ParseExtendedCalibrationString("2_1_2_3", c3));
    CHECK(!orbiscore::ParseExtendedCalibrationString("", c3));
    CHECK(!orbiscore::ParseExtendedCalibrationString("2_2.0_junk", c3));
    CHECK(c3.lensesExt.empty());

    // The file's '.' decimals parse the same under a decimal-comma locale.
    const testlocale::CommaLocale comma;
    if (comma.name().empty()) {
        std::printf("  (no decimal-comma locale installed; skipping the locale check)\n");
        return;
    }
    orbiscore::CameraCalibration c4;
    CHECK(orbiscore::ParseExtendedCalibrationString(kX5Extended, c4));
    CHECK(c4.lensesExt.size() == 2 && near(c4.lensesExt[0].fx, 4294.030, 1e-3));
}

// The X4 Air's 56-token string, from VID_20261127_141150_00_040 (all three
// of its sample clips carry the same).
const char *kX4AirExtended = "2_2.314940_7093.390_7095.350_3848.150_3831.200_-0.220_-0.117_90.276_"
                             "0.000000_0.000000_0.000000_"
                             "0.93873376_-1.51756144_1.01080120_6.25545835_0.00000000_"
                             "-0.00108112_-0.00338524_0.00581263_0.01053473_-0.00196211_0.00425178_"
                             "-0.00228095_0.02821509_15360_7680_131_"
                             "2.314940_7106.750_7104.750_11524.300_3878.300_-0.320_-0.033_90.333_"
                             "-0.000064_-0.000243_-0.033471_"
                             "0.92102736_-1.16229129_-1.12088037_11.53356743_0.00000000_"
                             "-0.00251254_-0.00212784_-0.00138653_0.00790690_0.00194149_0.00072563_"
                             "0.00698074_0.00634377_15360_7680_131_394240";

// The X4 Air's field 80 (TRACK0_STREAM10) puts each block on its lens (the
// blocks reversed, yaw and pitch turned with them), and the parser reads
// the distortion terms as Gyroflow's insta360_v6 does; the stitch then
// lands each ray where that formula, as written (docs/formats/
// insta360-x5.md §5.3), puts it.
void testX4AirCalibration()
{
    orbiscore::CameraCalibration raw;
    CHECK(orbiscore::ParseExtendedCalibrationString(kX4AirExtended, raw));
    if (raw.lensesExt.size() != 2)
        return;
    for (orbiscore::LensCalibExt &e : raw.lensesExt)
        e.focalRefW = 7424;
    orbiscore::CameraCalibration c = raw;
    orbiscore::PlaceInsvCalibrationBlocks(orbiscore::kInsvTrack0Stream10, c);
    for (int t = 0; t < 2; ++t) {
        const orbiscore::LensCalibExt &b = raw.lensesExt[1 - t];
        const orbiscore::LensCalibExt &e = c.lensesExt[t];
        CHECK(e.fx == b.fx && e.k[0] == b.k[0] && e.tz == b.tz && e.roll == b.roll);
        CHECK(near(e.cx, b.cx + (t == 0 ? -7680 : 7680), 1e-9) && e.cy == b.cy);
        CHECK(e.yaw == -b.yaw && e.pitch == -b.pitch);
    }

    orbiscore::StitchParams params;
    for (int i = 0; i < 2; ++i)
        params.lensPose[i] = orbiscore::Insta360LensPose(i);
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3008, 3008, params));
    // The block's idx 11-23 as insta360_v6's d0..d12, in the order the
    // string has them (LensModel.h has where the parser puts each).
    for (int t = 0; t < 2; ++t) {
        const orbiscore::LensCalibExt &b = raw.lensesExt[1 - t];
        const double d[13] = {b.k[0],  b.k[1],  b.k[2], b.k[3], 0,      b.p[1], b.p[0],
                              b.pr[1], b.pr[0], b.s[0], b.s[2], b.s[1], b.s[3]};
        const orbiscore::LensProjection &L = st.lensProjection(t);
        for (double a : {0.0, 0.7, 1.9, 3.1, 4.4, 5.6})
            for (double deg : {20.0, 55.0, 88.0}) {
                const double th = deg * kDeg;
                // A ray off lens t's axis, in the world.
                const orbiscore::Mat3 &w = L.worldToLens;
                const orbiscore::Vec3 l{std::sin(th) * std::cos(a), std::sin(th) * std::sin(a),
                                        std::cos(th)};
                const orbiscore::Vec3 world{w.m[0][0] * l.x + w.m[1][0] * l.y + w.m[2][0] * l.z,
                                            w.m[0][1] * l.x + w.m[1][1] * l.y + w.m[2][1] * l.z,
                                            w.m[0][2] * l.x + w.m[1][2] * l.y + w.m[2][2] * l.z};
                double u, v, theta;
                CHECK(st.project(t, world, u, v, theta));
                const double x = -l.x / (l.z + L.xi), y = -l.y / (l.z + L.xi);
                const double r2 = x * x + y * y, r4 = r2 * r2;
                const double radial = 1 + d[0] * r2 + d[1] * r4 + d[2] * r4 * r2 + d[3] * r4 * r4 +
                                      d[4] * r4 * r4 * r2;
                const double px = d[5] + d[7] * r2, py = d[6] + d[8] * r2;
                const double xd =
                    x * radial + (r2 + 2 * x * x) * px + 2 * x * y * py + d[9] * r2 + d[11] * r4;
                const double yd =
                    y * radial + (r2 + 2 * y * y) * py + 2 * x * y * px + d[10] * r2 + d[12] * r4;
                CHECK(near(u, L.cx + L.fx * xd, 1e-6) && near(v, L.cy + L.fy * yd, 1e-6));
            }
    }
}

// The ONE X2's 40-token offset_v3 (metadata field 54) from the sample clip
// VID_20250816_103807_00_001 (docs/formats/insta360-one-x2.md §7).
const char *kOneX2V3 = "2_1.728590_2322.610_2322.410_1528.430_1521.450_0.799_-0.157_178.977_"
                       "0.000000_0.000000_0.000000_0.22791584_-0.14894706_-0.96843737_"
                       "-0.00185287_0.00115803_6080_3040_41_"
                       "1.728590_2318.480_2318.720_4554.650_1542.810_-0.848_-0.368_1.421_"
                       "0.000174_-0.001947_-0.021072_0.24361213_-0.22786462_-0.84430271_"
                       "0.00129106_-0.00041729_6080_3040_41_199680";

// A ONE R-shaped "Parameters" string (metadata field 5): per lens the image
// circle's radius and centre and the three angles, then the frame and one
// token (docs/formats/insta360-one-r.md). Lopsided numbers, so a value read
// from the wrong place shows.
const char *kOneRParams = "2_1480.5_1515.25_1518.75_-0.25_0.75_-178.75_"
                          "1478.25_4563.5_1516_0.625_0.5_0.125_6080_3040_3105";

void testParametersCalibration()
{
    std::printf("  field 5 calibration\n");
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseParametersString(kOneRParams, 194.0, c));
    CHECK(c.lensesExt.size() == 2);
    if (c.lensesExt.size() != 2)
        return;
    // The radius reaches half the field of view: fx = r / (97 deg in rad).
    const double halfFov = 97.0 * std::numbers::pi / 180.0;
    const auto &e0 = c.lensesExt[0];
    const auto &e1 = c.lensesExt[1];
    CHECK(near(e0.fx, 1480.5 / halfFov, 1e-9) && e0.fy == e0.fx);
    CHECK(near(e1.fx, 1478.25 / halfFov, 1e-9) && e1.fy == e1.fx);
    CHECK(e0.cx == 1515.25 && e0.cy == 1518.75 && e1.cx == 4563.5 && e1.cy == 1516.0);
    CHECK(e0.yaw == -0.25 && e0.pitch == 0.75 && e0.roll == -178.75);
    CHECK(e1.yaw == 0.625 && e1.pitch == 0.5 && e1.roll == 0.125);
    CHECK(e0.w == 6080.0 && e0.h == 3040.0 && e1.w == 6080.0 && e1.h == 3040.0);
    // Nothing of the MEI model: no mirror, no distortion.
    CHECK(e0.xi == 0.0 && e0.k[0] == 0.0 && e0.p[0] == 0.0 && e0.s[0] == 0.0);

    // As the maker notes hand it over (spaces), and the X5's, which has the
    // same shape.
    orbiscore::CameraCalibration x5;
    CHECK(orbiscore::ParseParametersString(kX5Params, 190.0, x5) && x5.lensesExt.size() == 2 &&
          x5.lensesExt[1].cx == 8071.630 && x5.lensesExt[0].w == 10752.0);

    // No angle, too few numbers, or not two lenses: nothing, `out` untouched.
    orbiscore::CameraCalibration bad;
    CHECK(!orbiscore::ParseParametersString(kOneRParams, 0.0, bad));
    CHECK(!orbiscore::ParseParametersString(kOneRParams, 400.0, bad));
    CHECK(!orbiscore::ParseParametersString("2_1480.5_1515.25_1518.75_-0.25_0.75_-178.75_6080_3040",
                                            194.0, bad));
    CHECK(!orbiscore::ParseParametersString("3_1480.5_1515.25_1518.75_-0.25_0.75_-178.75_"
                                            "1478.25_4563.5_1516_0.625_0.5_0.125_6080_3040",
                                            194.0, bad));
    CHECK(!orbiscore::ParseParametersString("", 194.0, bad));
    CHECK(bad.lensesExt.empty());

    // The stitch takes it as a theta-polynomial with no terms.
    for (auto &e : c.lensesExt)
        e.focalRefW = 2880.0;
    orbiscore::StitchParams params = insta360Params();
    params.lensModel = orbiscore::LensModel::ThetaPoly;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 2880, 2880, params));
}

// Where the video frame cuts a lens's circle short, the seam band ends at
// the frame's edge, not the circle's: a lens sampled past it would drop out
// of the blend at once. Where the circle fits, the band is the field of
// view's, to the bit.
void testFrameCutsBand()
{
    std::printf("  seam band inside the frame\n");
    // ONE R-shaped: an equidistant circle of ~98 deg in a 2880 frame that
    // ends ~94 deg out on its sides.
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseParametersString(kOneRParams, 194.0, c));
    for (auto &e : c.lensesExt)
        e.focalRefW = 2880.0;
    orbiscore::StitchParams params = insta360Params();
    params.lensModel = orbiscore::LensModel::ThetaPoly;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 2880, 2880, params));
    // With no distortion the radius is fx * theta, so a lens leaves its
    // frame first towards the nearest side.
    double edge = std::numbers::pi;
    for (int i = 0; i < 2; ++i) {
        const orbiscore::LensProjection &L = st.lensProjection(i);
        const double d = std::min({L.cx, L.cy, 2879.0 - L.cx, 2879.0 - L.cy});
        edge = std::min(edge, d / L.fx);
    }
    CHECK(edge > 93.0 * kDeg && edge < 95.0 * kDeg);
    const orbiscore::StitchGpuParams g = st.gpuParams();
    CHECK(near(params.seamDeg * kDeg + g.bandRad, edge, 1e-6));
    CHECK(near(g.thetaRef, edge + orbiscore::StitchParams::kSeamMarginDeg * kDeg, 1e-6));
    double u, v, theta;
    const orbiscore::Vec3 seam = st.seamDir(0.0, 0.0);
    CHECK(st.project(0, seam, u, v, theta) && theta < edge);

    // The X5's circle fits its frame: the band of the field of view, bare
    // (100 deg) and behind a guard (97.5).
    for (const double fov : {200.0, 195.0}) {
        orbiscore::StitchParams x5 = insta360Params();
        x5.fovDeg = fov;
        orbiscore::FisheyeStitcher s5;
        CHECK(s5.configure(x5Calibration(), 3840, 3840, x5));
        const orbiscore::StitchGpuParams g5 = s5.gpuParams();
        const double feather = std::min(x5.featherDeg, 0.5 * fov - x5.seamDeg -
                                                           orbiscore::StitchParams::kSeamMarginDeg);
        CHECK(g5.bandRad == static_cast<float>(feather * kDeg));
        CHECK(g5.thetaRef == static_cast<float>(0.5 * fov * kDeg));
    }
}

void testCalibrationV3()
{
    std::printf("  offset_v3 calibration\n");
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseCalibrationV3String(kOneX2V3, c));
    CHECK(c.lensesExt.size() == 2);
    if (c.lensesExt.size() != 2)
        return;
    const auto &e0 = c.lensesExt[0];
    const auto &e1 = c.lensesExt[1];
    CHECK(near(e0.xi, 1.72859, 1e-9));
    CHECK(near(e0.fx, 2322.610, 1e-3) && near(e0.fy, 2322.410, 1e-3));
    CHECK(near(e0.cx, 1528.430, 1e-3) && near(e0.cy, 1521.450, 1e-3));
    CHECK(near(e0.roll, 178.977, 1e-3));
    CHECK(near(e0.k[0], 0.22791584, 1e-9) && near(e0.k[2], -0.96843737, 1e-9));
    CHECK(e0.k[3] == 0.0 && e0.s[0] == 0.0 && e0.s[3] == 0.0); // not in this form
    CHECK(near(e0.p[0], -0.00185287, 1e-9) && near(e0.p[1], 0.00115803, 1e-9));
    CHECK(e0.w == 6080.0 && e0.h == 3040.0 && e0.type == 41);
    CHECK(near(e1.cx, 4554.650, 1e-3) && near(e1.tz, -0.021072, 1e-9));
    CHECK(near(e1.p[1], -0.00041729, 1e-9));

    // Too short, or not a calibration at all: nothing, `out` untouched.
    orbiscore::CameraCalibration bad;
    CHECK(!orbiscore::ParseCalibrationV3String(kX5Params, bad)); // 16 tokens
    CHECK(!orbiscore::ParseCalibrationV3String("", bad));
    CHECK(bad.lensesExt.empty());

    // The stitch takes it as it takes the X5's: fx in field 27's window
    // (2880 on the ONE X2), cx / cy in the 3040-wide lens half.
    for (auto &e : c.lensesExt)
        e.focalRefW = 2880.0;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 2880, 2880, insta360Params()));
}

// The X4's 40-token offset_v3 (field 54) from its sample clip
// sample_X4_8K_30fps (all 23 X4 sample clips carry the same): an
// 8000x6000 frame per lens, its blocks the lenses the other way round
// (docs/formats/insta360-x4.md).
const char *kX4V3 = "2_1.948170_4608.840_4607.510_3994.960_3021.870_-0.427_0.656_89.819_"
                    "0.000000_0.000000_0.000000_0.38217175_1.35711718_-4.04738426_"
                    "-0.00041762_0.00005786_16000_6000_71_"
                    "1.948170_4599.240_4597.920_12008.280_3010.430_0.249_0.602_89.399_"
                    "-0.001355_-0.000200_-0.031408_0.38551643_1.30710852_-3.96573710_"
                    "0.00053776_-0.00013640_16000_6000_71_197632";

// The video shows a square window centred on each lens's calibration
// frame: the whole frame where it is square, as on every camera but the
// X4, whose 8000x6000 frame shows its middle 6000x6000.
void testVideoWindow()
{
    std::printf("  lens video window\n");
    orbiscore::LensCalibExt sq;
    sq.w = 10752, sq.h = 5376;
    for (int i = 0; i < 2; ++i) {
        const orbiscore::LensVideoWindow w = orbiscore::VideoWindowOf(sq, i);
        CHECK(w.x0 == (i == 0 ? 0.0 : 5376.0) && w.y0 == 0.0 && w.side == 5376.0);
    }
    orbiscore::LensCalibExt noH;
    noH.w = 10752;
    const orbiscore::LensVideoWindow nw = orbiscore::VideoWindowOf(noH, 1);
    CHECK(nw.x0 == 5376.0 && nw.y0 == 0.0 && nw.side == 5376.0);

    orbiscore::CameraCalibration raw;
    CHECK(orbiscore::ParseCalibrationV3String(kX4V3, raw));
    if (raw.lensesExt.size() != 2)
        return;
    for (int i = 0; i < 2; ++i) {
        const orbiscore::LensVideoWindow w = orbiscore::VideoWindowOf(raw.lensesExt[i], i);
        CHECK(w.x0 == (i == 0 ? 1000.0 : 9000.0) && w.y0 == 0.0 && w.side == 6000.0);
    }
    for (orbiscore::LensCalibExt &e : raw.lensesExt)
        e.focalRefW = 5632; // field 27 at 8K
    orbiscore::CameraCalibration c = raw;
    orbiscore::PlaceInsvCalibrationBlocks(orbiscore::kInsvTrack0Stream10, c);
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3840, 3840, insta360Params()));
    for (int t = 0; t < 2; ++t) {
        // Lens t's block is the string's block 1 - t, its centre in that
        // block's own 8000-wide half.
        const orbiscore::LensCalibExt &b = raw.lensesExt[1 - t];
        const double cxOwn = b.cx - (1 - t) * 8000.0;
        const orbiscore::LensProjection &L = st.lensProjection(t);
        CHECK(near(L.cx, (cxOwn - 1000.0) * 3840.0 / 6000.0, 1e-9));
        CHECK(near(L.cy, b.cy * 3840.0 / 6000.0, 1e-9));
        CHECK(near(L.fx, b.fx * 3840.0 / 5632.0, 1e-9));
        // Near the picture's middle, where the read from the frame's corner
        // put it ~485 px above.
        CHECK(std::abs(L.cx - 1920.0) < 20 && std::abs(L.cy - 1920.0) < 20);
    }
}

// The extrinsics compose pitch, then yaw, then roll. With the Antigravity
// A1's pitch -90, yaw then turns about the lens's own axis, so it doesn't
// tilt that axis: the two lens axes stay opposite to within the roll
// residuals (0.4 and 0.56 deg here, 0.17 deg apart). Composed yaw last,
// lens 0's 2.5 deg yaw deviation tilted its axis 2.9 deg off lens 1's.
void testExtrinsicsOrder()
{
    std::printf("  extrinsics: pitch, yaw, roll\n");
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseCalibrationV3String(
        "2_1.5_3742.5_3741.8_2620.9_2617.6_-177.49_-89.95_90.397_0_0_0_"
        "-0.056_0.204_-0.534_0.0008_0.00004_10496_5248_155_"
        "1.5_3754.8_3755.1_7875.9_2606.2_-179.449_-89.922_89.441_-0.0001_0.00002_"
        "-0.071_-0.050_0.170_-0.499_0.0001_0.00003_10496_5248_155_197632",
        c));
    for (auto &e : c.lensesExt)
        e.focalRefW = 5248.0;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3840, 3840, insta360Params()));
    if (!st.ready())
        return;
    // Each lens's optical axis in the world is its worldToLens's third row.
    const double *a0 = st.lensProjection(0).worldToLens.m[2];
    const double *a1 = st.lensProjection(1).worldToLens.m[2];
    const double dot = a0[0] * a1[0] + a0[1] * a1[1] + a0[2] * a1[2];
    const double offOppositeDeg = std::acos(std::clamp(-dot, -1.0, 1.0)) * 180.0 / M_PI;
    CHECK(offOppositeDeg < 0.3);
}

// The X5 calibration as the reader hands it over: with field 27's focal
// reference, which the string doesn't carry.
orbiscore::CameraCalibration x5Calibration()
{
    orbiscore::CameraCalibration c;
    CHECK(orbiscore::ParseExtendedCalibrationString(kX5Extended, c));
    for (orbiscore::LensCalibExt &e : c.lensesExt)
        e.focalRefW = 5312.0;
    return c;
}

void testMeiProjection()
{
    orbiscore::CameraCalibration c = x5Calibration();

    // fx / fy are in field 27's sensor window: no reference, no stitch; the
    // X6's larger window gives a shorter focal length in video pixels.
    {
        orbiscore::CameraCalibration noRef = c;
        noRef.lensesExt[1].focalRefW = 0;
        orbiscore::FisheyeStitcher st;
        CHECK(!st.configure(noRef, 3840, 3840, insta360Params()));
        orbiscore::CameraCalibration wide = c;
        for (orbiscore::LensCalibExt &e : wide.lensesExt)
            e.focalRefW = 7680.0;
        orbiscore::FisheyeStitcher a, b;
        CHECK(a.configure(c, 3840, 3840, insta360Params()));
        CHECK(b.configure(wide, 3840, 3840, insta360Params()));
        CHECK(near(b.lensProjection(0).fx, a.lensProjection(0).fx * 5312.0 / 7680.0, 1e-9));
    }

    // configure() needs the extended calibration.
    orbiscore::FisheyeStitcher none;
    CHECK(!none.configure(orbiscore::CameraCalibration{}, 3840, 3840, insta360Params()));
    CHECK(!none.ready());

    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3840, 3840, insta360Params()));
    CHECK(st.ready());

    const orbiscore::LensProjection &l0 = st.lensProjection(0);
    // cx/cy scaled sensor(5376) -> video(3840): 2703.31 * 3840/5376.
    CHECK(near(l0.cx, 2703.310 * 3840.0 / 5376.0, 1e-2));
    CHECK(near(l0.cy, 2684.030 * 3840.0 / 5376.0, 1e-2));
    // fx scaled by 3840/5312.
    CHECK(near(l0.fx, 4294.030 * 3840.0 / 5312.0, 1e-2));

    // World +Z is within the lens's small (~0.24 deg) extrinsic tilt of its
    // optical axis, so it must project very close to the principal point.
    double u, v, theta;
    CHECK(st.project(0, orbiscore::Vec3{0, 0, 1}, u, v, theta));
    CHECK(near(theta, 0.0, 0.02)); // rad; extrinsic yaw/pitch ~ 0.25 deg
    CHECK(near(u, l0.cx, 15.0) && near(v, l0.cy, 15.0));
    // The lens's own optical axis (worldToLens^T * +Z) projects to the
    // principal point to sub-pixel.
    const orbiscore::Mat3 &w2l = l0.worldToLens;
    const orbiscore::Vec3 axis{w2l.m[2][0], w2l.m[2][1], w2l.m[2][2]}; // 3rd row = w2l^T col 2
    CHECK(st.project(0, axis, u, v, theta));
    CHECK(near(theta, 0.0, 1e-6));
    CHECK(near(u, l0.cx, 1e-3) && near(v, l0.cy, 1e-3));

    // radiusForTheta is monotonic and ~1 at thetaRef under MEI.
    double prev = -1;
    for (double deg = 0; deg <= 95; deg += 5) {
        const double r = st.radiusForTheta(deg * kDeg);
        CHECK(std::isfinite(r) && r >= prev - 1e-9);
        prev = r;
    }
    CHECK(near(st.radiusForTheta(100 * kDeg), 1.0, 1e-6));

    // An off-axis ray lands a sane distance from the centre (inside the frame).
    CHECK(st.project(0, orbiscore::normalize(orbiscore::Vec3{0.5, 0.0, 1.0}), u, v, theta));
    const double rad = std::hypot(u - l0.cx, v - l0.cy);
    CHECK(rad > 10.0 && rad < 3840.0);

    // Directly behind lens 0's axis (theta = 180) is past the cutoff.
    const orbiscore::Vec3 behind{-axis.x, -axis.y, -axis.z};
    CHECK(!st.project(0, behind, u, v, theta));
}

// The DJI Avata 360's master lens (docs/formats/dji-360.md §2.1) as a
// reader hands it over: the theta-polynomial, the 3840 calibration frame as
// one half of a side-by-side frame, no pose of its own.
orbiscore::LensCalibExt avataLens()
{
    orbiscore::LensCalibExt e;
    e.fx = 1039.390, e.fy = 1039.506, e.cx = 1933.663, e.cy = 1912.346;
    const double k[4] = {0.07275, -0.02460, 0.01725, -0.00826};
    std::copy(k, k + 4, e.k);
    e.p[0] = 0.00022, e.p[1] = -0.00184;
    e.w = 7680, e.h = 3840, e.focalRefW = 3840;
    return e;
}

void testThetaPolyProjection()
{
    orbiscore::CameraCalibration c;
    c.lensesExt = {avataLens(), avataLens()};
    c.lensesExt[1].cx += 3840;
    orbiscore::StitchParams p = insta360Params();
    p.lensModel = orbiscore::LensModel::ThetaPoly;
    p.thetaK5[0] = p.thetaK5[1] = 0.00108;
    p.lensPose[0] = p.lensPose[1] = orbiscore::LensPose{};
    p.lensPose[1].mount[0] = p.lensPose[1].mount[8] = -1; // a half turn about y
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 1920, 1920, p));
    CHECK(st.gpuParams().thetaPoly == 1);
    CHECK(near(st.gpuParams().k5[1], 0.00108, 1e-9));

    // The 1920 stream is the 3840 frame at half size.
    const orbiscore::LensProjection &l0 = st.lensProjection(0);
    CHECK(near(l0.fx, 1039.390 / 2, 1e-9) && near(l0.cx, 1933.663 / 2, 1e-9));
    double u, v, theta;
    CHECK(st.project(0, orbiscore::Vec3{0, 0, 1}, u, v, theta));
    CHECK(near(theta, 0.0, 1e-9) && near(u, l0.cx, 1e-9) && near(v, l0.cy, 1e-9));
    CHECK(st.project(1, orbiscore::Vec3{0, 0, -1}, u, v, theta));
    CHECK(near(theta, 0.0, 1e-9) && near(u, st.lensProjection(1).cx, 1e-9));
    CHECK(near(st.lensProjection(1).cx, 1933.663 / 2, 1e-9));

    // Against the formula, in the calibration's image axes (x right, y down:
    // our lens frame's negated), with the tangential pair.
    const double th = 70 * kDeg, ph = 25 * kDeg;
    const orbiscore::Vec3 ray{-std::sin(th) * std::cos(ph), -std::sin(th) * std::sin(ph),
                              std::cos(th)};
    CHECK(st.project(0, ray, u, v, theta));
    CHECK(near(theta, th, 1e-9));
    const double t2 = th * th;
    const double td =
        th *
        (1 + t2 * (0.07275 + t2 * (-0.02460 + t2 * (0.01725 + t2 * (-0.00826 + t2 * 0.00108)))));
    const double x = td * std::cos(ph), y = td * std::sin(ph), r2 = td * td;
    const double p1 = 0.00022, p2 = -0.00184;
    const double xd = x + 2 * p1 * x * y + p2 * (r2 + 2 * x * x);
    const double yd = y + p1 * (r2 + 2 * y * y) + 2 * p2 * x * y;
    CHECK(near(u, (1039.390 * xd + 1933.663) / 2, 1e-9));
    CHECK(near(v, (1039.506 * yd + 1912.346) / 2, 1e-9));

    // The radius grows to past the frame's edge across the seam band, and
    // is 1 at the edge angle.
    double prev = -1;
    for (double deg = 0; deg <= 100; deg += 2.5) {
        const double r = st.radiusForTheta(deg * kDeg);
        CHECK(std::isfinite(r) && r > prev);
        prev = r;
    }
    CHECK(near(st.radiusForTheta(100 * kDeg), 1.0, 1e-9));

    // MEI by default.
    orbiscore::FisheyeStitcher mei;
    CHECK(mei.configure(x5Calibration(), 3840, 3840, insta360Params()));
    CHECK(mei.gpuParams().thetaPoly == 0);
}

// A DJI djmd sample (docs/formats/dji-360.md §2.1) with the Avata 360's
// clip header and a lens pair at PanoDewarpParams field `panoField`, the
// tangential pair packed or one field per value.
std::vector<uint8_t> djiFirstSample(uint32_t panoField, bool packedP)
{
    using testtrailer::Bytes;
    Bytes header;
    header.pbString(1, "dvtm_AVATA360.proto").pbString(5, "SERIAL0001").pbString(6, "01.00.06.00");
    header.pbVarint(9, 250472750).pbString(10, "DJI Avata360");
    Bytes lro, res;
    lro.pbVarint(1, 2443);
    res.pbVarint(1, 3840).pbVarint(2, 3840);
    Bytes clip;
    clip.pbBytes(1, header.b).pbBytes(11, lro.b).pbBytes(12, res.b);
    const auto dewarp = [&](double fx, double cx, double yaw, double p1, double p2) {
        Bytes d;
        d.pbFloat(1, float(fx)).pbFloat(2, float(fx)).pbFloat(3, float(cx)).pbFloat(4, 1912.0f);
        d.pbFloat(5, 0.07f).pbFloat(6, -0.02f).pbFloat(7, 0.017f).pbFloat(8, -0.008f);
        d.pbFloat(10, 3840).pbFloat(11, 3840).pbFloat(12, float(yaw)).pbFloat(13, 90.0f);
        d.pbFloat(14, 0.5f).pbFloat(15, 0.001f).pbFloat(24, 8.0f);
        if (packedP) {
            Bytes p;
            p.f32(float(p1)).f32(float(p2));
            d.pbBytes(20, p.b);
        } else {
            d.pbFloat(20, float(p1)).pbFloat(20, float(p2));
        }
        Bytes zero; // field 27, tangent_coeff: zeros, not the pair
        zero.f32(0).f32(0);
        d.pbBytes(27, zero.b);
        Bytes q; // field 26, cam_imu_extri_q, unnormalised; a zero field left out
        q.pbFloat(1, 2.0f).pbFloat(4, 2.0f * 0.0111f);
        d.pbBytes(26, q.b);
        return d.b;
    };
    Bytes temperatureOnly;
    temperatureOnly.pbFloat(25, 23.0f);
    Bytes pano;
    pano.pbBytes(1, temperatureOnly.b).pbBytes(2, temperatureOnly.b);
    pano.pbBytes(3, dewarp(1035.9, 1907.7, -179.1, 0.00005, 0.00054));
    pano.pbBytes(4, dewarp(1039.4, 1933.7, -0.07, 0.00022, -0.00184));
    Bytes colour, cam, video;
    colour.pbVarint(1, 19);
    cam.pbBytes(4, colour.b);
    video.pbVarint(1, 1920).pbVarint(2, 1920).pbFloat(3, 100.0f).pbVarint(5, 10);
    Bytes stream;
    stream.pbBytes(2, cam.b).pbBytes(3, video.b).pbBytes(panoField, pano.b);
    Bytes sample;
    sample.pbBytes(1, clip.b).pbBytes(2, stream.b);
    return sample.b;
}

// A lens mask (orbiscore::LensMask): lens 0 sees its own camera from 92 deg off
// its axis between the image angles 60 and 120 deg. There lens 0 is left
// out -- of the feather, the seam's measurements, the flow's strips -- and
// lens 1 used; everywhere else nothing changes.
void testLensMask()
{
    orbiscore::LensMask m;
    m.clearDeg.assign(180, 0.0);
    for (int k = 30; k <= 60; ++k) // 60..120 deg
        m.clearDeg[k] = 92.0;
    CHECK(near(m.clearRadAt(90 * kDeg), 92 * kDeg, 1e-12));
    CHECK(near(m.clearRadAt(59 * kDeg), 92 * kDeg, 1e-12)); // the cautious side of 58..60
    CHECK(m.clearRadAt(10 * kDeg) > 1e6);
    CHECK(near(m.clearRadAt(-270 * kDeg), 92 * kDeg, 1e-12)); // angles wrap

    orbiscore::CameraCalibration c;
    c.lensesExt = {avataLens(), avataLens()};
    c.lensesExt[1].cx += 3840;
    orbiscore::StitchParams p = insta360Params();
    p.lensModel = orbiscore::LensModel::ThetaPoly;
    p.thetaK5[0] = p.thetaK5[1] = 0.00108;
    p.lensPose[0] = p.lensPose[1] = orbiscore::LensPose{};
    p.lensPose[1].mount[0] = p.lensPose[1].mount[8] = -1;
    orbiscore::FisheyeStitcher plain, st;
    CHECK(plain.configure(c, 1920, 1920, p));
    CHECK(!plain.hasLensMask() && plain.gpuParams().maskActive == 0);
    p.lensMask[0] = m;
    CHECK(st.configure(c, 1920, 1920, p));
    CHECK(st.hasLensMask() && st.gpuParams().maskActive == 1);

    // Lens 0's frame is the image's negated: image angle a, off-axis th.
    auto dirAt = [](double aDeg, double thDeg) {
        const double a = aDeg * kDeg, th = thDeg * kDeg;
        return orbiscore::Vec3{-std::sin(th) * std::cos(a), -std::sin(th) * std::sin(a),
                               std::cos(th)};
    };
    const orbiscore::Vec3 masked = dirAt(90, 95), beside = dirAt(0, 95), inside = dirAt(90, 89);
    double u, v, th;
    CHECK(st.project(0, masked, u, v, th));
    CHECK(near(std::atan2(v - st.lensProjection(0).cy, u - st.lensProjection(0).cx), 90 * kDeg,
               0.02));
    CHECK(!st.lensClear(0, masked) && st.lensClear(1, masked));
    CHECK(st.lensClear(0, beside) && st.lensClear(0, inside));
    CHECK(plain.lensClear(0, masked));

    // The table: where lens 0's mask starts in the masked bin, about 2 deg
    // past the seam circle (its 92 deg; elevation is towards lens 0).
    {
        double e, t;
        int i0, i1;
        st.seamPosition(masked, e, i0, i1, t);
        const orbiscore::StitchGpuParams g = st.gpuParams();
        CHECK(near(g.seamClear[i0][0], -2.0 * kDeg, 0.3 * kDeg));
        CHECK(g.seamClear[i0][1] > 80 * kDeg); // lens 1 has no mask
        CHECK(near(e, -5.0 * kDeg, 0.2 * kDeg));
    }

    // The feather: lens 0 gives its weight over to lens 1 past its mask, the
    // same as without a mask away from it.
    double w[2], wp[2];
    st.seamBlendWeights(masked, nullptr, w);
    CHECK(w[0] > 0.0); // the plain cross-fade still has lens 0 there
    st.clearFade(masked, w);
    CHECK(w[0] == 0.0 && near(w[1], 1.0, 0.05));
    for (const orbiscore::Vec3 &d : {beside, inside, dirAt(200, 91)}) {
        st.seamBlendWeights(d, nullptr, w);
        plain.seamBlendWeights(d, nullptr, wp);
        st.clearFade(d, w);
        CHECK(w[0] == wp[0] && w[1] == wp[1]);
    }

    // The seam's statistics leave out the samples lens 0 has masked, and the
    // flow's strips show lens 1's picture in lens 0's there.
    orbiscore::Image l0, l1;
    l0.alloc(1920, 1920);
    l1.alloc(1920, 1920);
    std::fill(l0.rgb.begin(), l0.rgb.end(), uint8_t(200));
    std::fill(l1.rgb.begin(), l1.rgb.end(), uint8_t(100));
    orbiscore::SeamCutStats stats, statsPlain;
    orbiscore::MeasureSeamCutStats(st, l0, l1, nullptr, stats);
    orbiscore::MeasureSeamCutStats(plain, l0, l1, nullptr, statsPlain);
    double e, t;
    int i0, i1;
    st.seamPosition(masked, e, i0, i1, t);
    const double band = st.gpuParams().bandRad, lo = st.gpuParams().seamClear[i0][0];
    int cut = 0, kept = 0;
    for (int r = 0; r < orbiscore::kSeamCutRows; ++r) {
        const double re = orbiscore::SeamCutRowE(r, band);
        if (re < lo - 1.0 * kDeg)
            cut += stats.cell[i0][r].n == 0 && statsPlain.cell[i0][r].n > 0;
        else if (re > lo + 1.0 * kDeg)
            kept += stats.cell[i0][r].n == statsPlain.cell[i0][r].n && stats.cell[i0][r].n > 0;
    }
    CHECK(cut >= 1 && kept >= 1);
    for (int b : {0, 40, 100})
        for (int r = 0; r < orbiscore::kSeamCutRows; ++r)
            if (b != i0 && b != i1 && std::abs(b - i0) > 3)
                CHECK(stats.cell[b][r].n == statsPlain.cell[b][r].n);

    const orbiscore::SeamFlowGrid grid = orbiscore::SeamFlowGridFor(st);
    CHECK(grid.valid());
    orbiscore::SeamFlowStrips strips;
    orbiscore::MeasureSeamFlowStrips(st, grid, l0, l1, strips);
    int copied = 0, own = 0;
    for (int y = 0; y < grid.rows; ++y)
        for (int x = 0; x < grid.cols; ++x) {
            const orbiscore::Vec3 d = st.seamDir(grid.phiOf(x), grid.eOf(y));
            const size_t at = static_cast<size_t>(y) * grid.cols + x;
            if (strips.grey[1][at] == 0)
                continue;
            if (!st.lensClear(0, d))
                copied += strips.grey[0][at] == strips.grey[1][at];
            else
                own += strips.grey[0][at] == 200;
        }
    CHECK(copied > 0 && own > grid.rows * grid.cols / 2);
}

// The DJI table: the Avata 360 is a row, by the product name its files
// carry; another product isn't, and gets the general row -- the Eagle4
// schema first (the reader tries each in turn), the master on the first
// track, the Avata 360's mount, field of view and axes, no body masks and
// no mode names.
void testDjiModels()
{
    bool known = false;
    const orbiscore::DjiModel &avata = orbiscore::FindDjiModel("DJI Avata360", &known);
    CHECK(known && std::string(avata.name) == "DJI Avata 360");
    CHECK(&avata.schema() == &orbiscore::DjiSchemaEagle4() && avata.masterTrack == 0);
    CHECK(std::string(avata.imuAxes) == "y,x,-z" && avata.fovDeg == 200.0);
    CHECK(avata.mountDeg[0] == 90.0 && avata.mountDeg[1] == -90.0 && avata.mountDeg[2] == 90.0);
    CHECK(avata.mask[0].size() == orbiscore::kDjiMaskSamples &&
          avata.mask[1].size() == orbiscore::kDjiMaskSamples);
    CHECK(std::string(avata.captureMode(3840)) == "8K" &&
          std::string(avata.captureMode(3000)) == "6K" &&
          std::string(avata.captureMode(1920)) == "4K" && !*avata.captureMode(2880));
    CHECK(avata.scaledFromFrame(3000) && !avata.scaledFromFrame(3840));

    const orbiscore::DjiModel &other = orbiscore::FindDjiModel("DJI Osmo 360", &known);
    CHECK(!known && &other != &avata && !*other.name);
    for (const orbiscore::DjiModel &row : orbiscore::DjiModels())
        CHECK(&row != &other);
    CHECK(&other.schema() == &orbiscore::DjiSchemaEagle4() && other.masterTrack == 0);
    CHECK(std::string(other.imuAxes) == avata.imuAxes && other.fovDeg == avata.fovDeg);
    CHECK(other.mask[0].empty() && other.mask[1].empty() && !*other.captureMode(1920) &&
          !other.scaledFromFrame(3000));
    CHECK(orbiscore::DjiSchemas().size() == 2 &&
          &orbiscore::DjiSchemas()[0]() == &orbiscore::DjiSchemaEagle4() &&
          &orbiscore::DjiSchemas()[1]() == &orbiscore::DjiSchemaOq101());
}

// The fused attitude as an orientation track: each frame's batch of 40 at
// 4 kHz, the samples timed along the stamps, up and north from the
// quaternion (identity: the IMU's -z up, +x north), the row's axes, and
// each frame half the readout after its stamp.
void testDjiAttitudeTrack()
{
    orbiscore::DjiClipMeta meta;
    meta.imuRateHz = 4000;
    meta.lroNsPerLine = 2443; // 9.38 ms over 3840 lines
    meta.sensorHeight = 3840;
    std::vector<orbiscore::DjiFrameMeta> frames(5);
    for (size_t k = 0; k < frames.size(); ++k) {
        frames[k].timestampUs = 5000000 + 10000 * k;
        frames[k].attitudeUs = frames[k].timestampUs;
        frames[k].attitude.assign(40, {1.0f, 0.0f, 0.0f, 0.0f});
    }
    const double readout = orbiscore::DjiReadoutSec(meta);
    CHECK(std::abs(readout - 2443e-9 * 3840) < 1e-15);
    const orbiscore::DjiModel &avata = orbiscore::FindDjiModel("DJI Avata360");
    const auto track = orbiscore::MakeDjiAttitudeTrack(frames, meta, avata, 100.0);
    CHECK(track && track->samples.empty() && track->axisMap == "y,x,-z");
    if (!track)
        return;
    CHECK(track->orientation.size() == 200 && track->frameTimes.size() == 5);
    if (track->orientation.size() == 200) {
        CHECK(track->orientation[0].timestamp == 5000000 &&
              track->orientation[199].timestamp == 5000000 + 199 * 250);
        const orbiscore::OrientationSample &o = track->orientation[0];
        CHECK(o.up[0] == 0.0 && o.up[1] == 0.0 && o.up[2] == -1.0);
        CHECK(o.north[0] == 1.0 && o.north[1] == 0.0 && o.north[2] == 0.0);
    }
    if (track->frameTimes.size() == 5) {
        CHECK(track->frameTimes[2].videoSec == 0.02 &&
              std::abs(track->frameTimes[2].trackSec - (0.02 + 0.5 * readout)) < 1e-12);
        CHECK(track->hasOffset && track->offsetSec == track->frameTimes[0].trackSec &&
              track->readoutSec == readout);
    }

    // One batch can't be timed.
    frames.resize(1);
    CHECK(!orbiscore::MakeDjiAttitudeTrack(frames, meta, avata, 100.0));
}

// A DJI lens in the stitch's terms: the calibration in lens `index`'s half
// of a side-by-side frame, k5 beside it, and the pose -- a lens at pitch 90
// looks along the rig's axis (the identity), one turned a half turn in yaw
// the other way.
void testDjiLens()
{
    orbiscore::DjiDewarp d;
    d.fx = 1000;
    d.fy = 1001;
    d.cx = 1900;
    d.cy = 1910;
    d.k[0] = 0.1;
    d.k[3] = 0.4;
    d.k[4] = 0.5;
    d.p[0] = 0.01;
    d.p[1] = 0.02;
    d.width = d.height = 3840;
    d.pitch = 90;
    const orbiscore::DjiLens master = orbiscore::MakeDjiLens(d, 0);
    const orbiscore::DjiLens slave = orbiscore::MakeDjiLens(d, 1);
    CHECK(master.calibration.fx == 1000 && master.calibration.fy == 1001);
    CHECK(master.calibration.cx == 1900 && slave.calibration.cx == 1900 + 3840 &&
          slave.calibration.cy == 1910);
    CHECK(master.calibration.k[0] == 0.1 && master.calibration.k[3] == 0.4 && master.k5 == 0.5);
    CHECK(master.calibration.p[0] == 0.01 && master.calibration.p[1] == 0.02);
    CHECK(master.calibration.w == 7680 && master.calibration.h == 3840 &&
          master.calibration.focalRefW == 3840);
    CHECK(master.calibration.yaw == 0 && master.calibration.pitch == 0 &&
          master.calibration.roll == 0);
    for (int i = 0; i < 9; ++i)
        CHECK(std::abs(master.pose.mount[i] - (i % 4 == 0 ? 1.0 : 0.0)) < 1e-12);
    d.yaw = 180;
    const orbiscore::DjiLens back = orbiscore::MakeDjiLens(d, 1);
    CHECK(std::abs(back.pose.mount[0] + 1) < 1e-12 && std::abs(back.pose.mount[4] - 1) < 1e-12 &&
          std::abs(back.pose.mount[8] + 1) < 1e-12);
}

// The drone's GPS as a track: a fix where its part changes, timed from the
// clip's first frame, speed and course from the NED velocity, no course
// while it hovers.
void testDjiGpsTrack()
{
    std::vector<orbiscore::DjiFrameMeta> f(5);
    for (size_t k = 0; k < f.size(); ++k) {
        f[k].timestampUs = 1000000 + 10000 * k;
        f[k].hasDrone = f[k].hasPosition = true;
        f[k].latitude = 59.0;
        f[k].longitude = 18.0 + (k < 2 ? 0.0 : 0.001);
        f[k].altitudeM = 30;
    }
    f[1].hasPosition = false; // no fix in this frame
    f[3] = f[2];              // the drone's part unchanged
    f[3].timestampUs = 1030000;
    f[4].velocityE = 3; // flying east
    f[4].velocityN = 4;
    const orbiscore::GpsTrack t = orbiscore::MakeDjiGpsTrack(f, 1000000);
    CHECK(t.fixes.size() == 3 && !t.clockStamped);
    if (t.fixes.size() == 3) {
        CHECK(t.fixes[0].timeMs == 0 && t.fixes[1].timeMs == 20 && t.fixes[2].timeMs == 40);
        CHECK(t.fixes[1].longitude == 18.001 && t.fixes[1].altitudeM == 30);
        CHECK(std::isnan(t.fixes[0].headingDeg) && t.fixes[0].speedMps == 0);
        CHECK(t.fixes[2].speedMps == 5 &&
              std::abs(t.fixes[2].headingDeg - std::atan2(3.0, 4.0) * 180 / std::numbers::pi) <
                  1e-9);
    }
}

void testDjiMeta()
{
    // The Avata 360's schema (pano at 5) reads the pair, packed or not; the
    // Osmo 360's (pano at 6) finds no calibration in the same sample.
    for (const bool packed : {true, false}) {
        const auto s = djiFirstSample(5, packed);
        CHECK(orbiscore::DjiProductName(s) == "DJI Avata360");
        const auto m = orbiscore::ParseDjiClipMeta(s, orbiscore::DjiSchemaEagle4());
        CHECK(m && m->calibrated && m->slot == orbiscore::DjiSlot::NativeRefineFar);
        if (!m)
            continue;
        CHECK(m->productName == "DJI Avata360" && m->firmware == "01.00.06.00");
        CHECK(m->clipTimestampUs == 250472750 && m->lroNsPerLine == 2443);
        CHECK(m->sensorWidth == 3840 && m->width == 1920 && m->bitDepth == 10);
        CHECK(m->hasColorMode && m->colorMode == 19);
        CHECK(orbiscore::DjiLogProfile(m->colorMode) == "D-Log M");
        CHECK(near(m->master.fx, 1039.4, 1e-3) && near(m->slave.yaw, -179.1, 1e-4));
        CHECK(near(m->master.p[0], 0.00022, 1e-9) && near(m->master.p[1], -0.00184, 1e-9));
        CHECK(near(m->master.k[4], 0.001, 1e-9) && near(m->master.lensModel, 8, 0));
        // The extrinsic, normalised.
        CHECK(m->master.hasImuQ && near(m->master.imuQ[0], 1.0 / std::hypot(1.0, 0.0111), 1e-6) &&
              near(m->master.imuQ[3], 0.0111 / std::hypot(1.0, 0.0111), 1e-6) &&
              m->master.imuQ[1] == 0.0 && m->master.imuQ[2] == 0.0);
        const auto wrong = orbiscore::ParseDjiClipMeta(s, orbiscore::DjiSchemaOq101());
        CHECK(wrong && !wrong->calibrated);
    }
    CHECK(orbiscore::ParseDjiClipMeta(djiFirstSample(6, true), orbiscore::DjiSchemaOq101())
              ->calibrated);

    // A later sample: only the frame; the drone's GPS and attitude, a
    // negative attitude as int32 (a ten-byte varint).
    using testtrailer::Bytes;
    Bytes header, vel, att, pos, gps, drone, frame, sample;
    header.pbVarint(1, 7).pbVarint(2, 250542750);
    vel.pbFloat(1, -0.6f).pbFloat(2, -1.8f);
    att.pbVarint(1, uint64_t(int64_t(-5))).pbVarint(2, 19).pbVarint(3, 1781);
    pos.pbDouble(2, 47.25).pbDouble(3, -122.5);
    gps.pbBytes(1, pos.b).pbVarint(2, 121833);
    drone.pbBytes(2, vel.b).pbBytes(3, att.b).pbBytes(4, gps.b);
    // The fused attitude: the batch's first-sample stamp (32-bit), its vsync
    // and three quaternions, the third with w left out (zero).
    Bytes q0, q1, q2, cur, fused, imu;
    q0.pbFloat(1, 1.0f);
    q1.pbFloat(1, 0.5f).pbFloat(2, 0.5f).pbFloat(3, -0.5f).pbFloat(4, 0.5f);
    q2.pbFloat(2, 1.0f);
    cur.pbVarint(1, 250542370).pbVarint(2, 3).pbBytes(3, q0.b).pbBytes(3, q1.b).pbBytes(3, q2.b);
    fused.pbBytes(1, cur.b);
    imu.pbBytes(2, fused.b);
    frame.pbBytes(1, header.b).pbBytes(3, imu.b).pbBytes(4, drone.b);
    sample.pbBytes(3, frame.b);
    const auto f = orbiscore::ParseDjiFrameMeta(sample.b);
    CHECK(f && f->hasDrone && f->hasPosition);
    if (f) {
        CHECK(f->timestampUs == 250542750);
        CHECK(near(f->latitude, 47.25, 1e-12) && near(f->longitude, -122.5, 1e-12));
        CHECK(near(f->altitudeM, 121.833, 1e-9));
        CHECK(near(f->velocityN, -0.6, 1e-6) && near(f->velocityE, -1.8, 1e-6));
        CHECK(near(f->pitchDeg, -0.5, 1e-9) && near(f->rollDeg, 1.9, 1e-9) &&
              near(f->yawDeg, 178.1, 1e-9));
        CHECK(f->attitudeUs == 250542370 && f->attitude.size() == 3);
        if (f->attitude.size() == 3) {
            CHECK(f->attitude[0] == (std::array<float, 4>{1, 0, 0, 0}));
            CHECK(f->attitude[1] == (std::array<float, 4>{0.5f, 0.5f, -0.5f, 0.5f}));
            CHECK(f->attitude[2] == (std::array<float, 4>{0, 1, 0, 0}));
        }
    }
    CHECK(!orbiscore::ParseDjiClipMeta(sample.b, orbiscore::DjiSchemaEagle4()));
}

// The X5's field-145 lens profiles (theta deg -> mm) as read from the sample
// footage.
orbiscore::InsvMakerNotes x5LensProfiles()
{
    orbiscore::InsvMakerNotes n;
    n.lens_profiles.push_back({"bare", {0, 0.03159, -8.415e-05, 2.201e-06, -1.284e-08, 0}, 200});
    n.lens_profiles.push_back(
        {"ProtectorA", {0, 0.0321906505, -9.37245e-05, 2.5248e-06, -1.5e-08, 0}, 195});
    return n;
}

void testLensProfile()
{
    const orbiscore::InsvMakerNotes notes = x5LensProfiles();
    CHECK(orbiscore::FindLensProfile(notes, "ProtectorA") != nullptr);
    CHECK(orbiscore::FindLensProfile(notes, "ProtectorX") == nullptr);

    const orbiscore::LensProfile *bareProfile = orbiscore::FindLensProfile(notes, "bare");
    orbiscore::StitchParams bare;
    CHECK(orbiscore::ApplyLensProfile(bare, bareProfile, nullptr));
    CHECK(!bare.accessory && near(bare.fovDeg, 200, 1e-9));

    orbiscore::StitchParams guard;
    CHECK(orbiscore::ApplyLensProfile(guard, bareProfile,
                                      orbiscore::FindLensProfile(notes, "ProtectorA")));
    CHECK(guard.accessory && near(guard.fovDeg, 195, 1e-9));

    // An accessory profile without the bare one to scale against.
    orbiscore::StitchParams missing;
    CHECK(!orbiscore::ApplyLensProfile(missing, nullptr,
                                       orbiscore::FindLensProfile(notes, "ProtectorA")));
    CHECK(!missing.accessory);

    orbiscore::CameraCalibration c = x5Calibration();
    orbiscore::FisheyeStitcher sb, sg;
    CHECK(sb.configure(c, 3840, 3840, bare));
    CHECK(sg.configure(c, 3840, 3840, guard));

    // The guard pushes the seam-angle image ~2.3 % further out (measured seam
    // fit: 2.0-2.5 %), and nothing at the centre.
    CHECK(near(sb.accessoryScale(92 * kDeg), 1.0, 1e-12));
    CHECK(near(sg.accessoryScale(92 * kDeg), 1.024, 0.002));
    CHECK(near(sg.accessoryScale(0.0), 0.0321906505 / 0.03159, 1e-3));

    const orbiscore::LensProjection &l0 = sg.lensProjection(0);
    const orbiscore::Mat3 &w2l = l0.worldToLens;
    const orbiscore::Mat3 l2w = orbiscore::transpose(w2l);
    const orbiscore::Vec3 at92 =
        orbiscore::apply(l2w, orbiscore::Vec3{std::sin(92 * kDeg), 0, std::cos(92 * kDeg)});
    double ub, vb, ug, vg, t;
    CHECK(sb.project(0, at92, ub, vb, t));
    CHECK(sg.project(0, at92, ug, vg, t));
    const double rb = std::hypot(ub - l0.cx, vb - l0.cy), rg = std::hypot(ug - l0.cx, vg - l0.cy);
    CHECK(near(rg / rb, 1.024, 0.003));

    // Edge normalisation follows the FOV: ~1 at 97.5 deg with guards.
    CHECK(near(sg.radiusForTheta(97.5 * kDeg), 1.0, 1e-6));
    // ...and the seam band ends inside it.
    const orbiscore::StitchGpuParams gp = sg.gpuParams();
    CHECK(gp.accessory == 1);
    CHECK((gp.seamRad + gp.bandRad) / kDeg <=
          97.5 - orbiscore::StitchParams::kSeamMarginDeg + 1e-4);
}

void testLinearAlgebra()
{
    // rotations are orthonormal: transpose(R) * R == I
    for (double a : {0.3, -1.2, 2.7}) {
        for (const orbiscore::Mat3 &R :
             {orbiscore::rotX(a), orbiscore::rotY(a), orbiscore::rotZ(a)}) {
            const orbiscore::Mat3 I = orbiscore::mul(orbiscore::transpose(R), R);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    CHECK(near(I.m[i][j], i == j ? 1.0 : 0.0, 1e-9));
        }
    }
    // rotZ(90deg) maps +X -> +Y
    const orbiscore::Vec3 x = orbiscore::apply(orbiscore::rotZ(kPi / 2), orbiscore::Vec3{1, 0, 0});
    CHECK(near(x.x, 0.0, 1e-9) && near(x.y, 1.0, 1e-9) && near(x.z, 0.0, 1e-9));
    // mul is real composition: (Ry * Rx) applied == Ry(Rx v)
    const orbiscore::Mat3 Ry = orbiscore::rotY(0.7), Rx = orbiscore::rotX(-0.4);
    const orbiscore::Vec3 v{0.2, -0.5, 0.9};
    const orbiscore::Vec3 a = orbiscore::apply(orbiscore::mul(Ry, Rx), v);
    const orbiscore::Vec3 b = orbiscore::apply(Ry, orbiscore::apply(Rx, v));
    CHECK(near(a.x, b.x, 1e-9) && near(a.y, b.y, 1e-9) && near(a.z, b.z, 1e-9));
}

void testSyntheticRender()
{
    // lens 0 solid red, lens 1 solid blue.
    orbiscore::Image l0, l1;
    l0.alloc(800, 800);
    l1.alloc(800, 800);
    for (size_t i = 0; i < l0.rgb.size(); i += 3) {
        l0.rgb[i] = 220;     // R
        l1.rgb[i + 2] = 220; // B
    }

    orbiscore::FisheyeStitcher st;
    orbiscore::CameraCalibration c = x5Calibration();
    CHECK(st.configure(c, 800, 800, insta360Params()));

    orbiscore::Image eq = st.renderEquirect(l0, l1, 512);
    CHECK(eq.w == 512 && eq.h == 256);

    auto px = [&](int x, int y) {
        const size_t o = (static_cast<size_t>(y) * eq.w + x) * 3;
        return std::array<int, 3>{eq.rgb[o], eq.rgb[o + 1], eq.rgb[o + 2]};
    };
    // With outYaw = 180, equirect lon = 0 (centre column) maps to world
    // -Z-then-flipped = lens 0 (red); lon = +-180 (edge) maps to lens 1 (blue).
    const auto centre = px(eq.w / 2, eq.h / 2);
    const auto edge = px(2, eq.h / 2);
    CHECK(centre[0] > centre[2]);                 // centre is reddish
    CHECK(edge[2] > edge[0]);                     // edge is bluish
    CHECK(centre[0] + centre[1] + centre[2] > 0); // not a black hole
}

} // namespace

// Depth-aware seam: the seam frame, lens centres, the q table lookup and
// the per-lens rays.
void testSeamDepthGeometry()
{
    orbiscore::CameraCalibration c = x5Calibration();
    orbiscore::StitchParams p = insta360Params();
    p.depthSeam = true;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3840, 3840, p));

    // Seam frame: orthonormal, the axis along lens 0's optical axis.
    const orbiscore::Vec3 &a = st.seamAxis(), &u = st.seamU(), &v = st.seamV();
    auto dot = [](const orbiscore::Vec3 &x, const orbiscore::Vec3 &y) {
        return x.x * y.x + x.y * y.y + x.z * y.z;
    };
    CHECK(near(dot(a, a), 1.0, 1e-9) && near(dot(u, u), 1.0, 1e-9) && near(dot(v, v), 1.0, 1e-9));
    CHECK(near(dot(a, u), 0.0, 1e-9) && near(dot(a, v), 0.0, 1e-9) && near(dot(u, v), 0.0, 1e-9));
    const double *z0 = st.lensProjection(0).worldToLens.m[2];
    CHECK(dot(a, orbiscore::Vec3{z0[0], z0[1], z0[2]}) > 0.999);

    // Lens 0 in front along its axis, lens 1 behind: |tz| = 31.8 mm apart.
    const orbiscore::Vec3 c0 = st.lensCentre(0), c1 = st.lensCentre(1);
    CHECK(near(dot(c0, a), 0.031796 / 2, 1e-6) && near(dot(c1, a), -0.031796 / 2, 1e-6));

    // q = 0 leaves the ray alone; q > 0 pushes each lens's ray away from its
    // own axis, by ~ q * baseline / 2 rad on the seam.
    const orbiscore::Vec3 d = st.seamDir(1.0, 0.0);
    const orbiscore::Vec3 r0 = st.lensRay(0, d, 0.0);
    CHECK(near(r0.x, d.x, 1e-12) && near(r0.y, d.y, 1e-12) && near(r0.z, d.z, 1e-12));
    const double q = 2.0; // 0.5 m
    const orbiscore::Vec3 s0 = st.lensRay(0, d, q), s1 = st.lensRay(1, d, q);
    CHECK(near(std::asin(dot(s0, a)), -q * 0.031796 / 2, 1e-4)); // towards lens 1's side
    CHECK(near(std::asin(dot(s1, a)), +q * 0.031796 / 2, 1e-4));

    // The table: linear in azimuth between bin centres, full inside the blend
    // band, faded to 0 past band + ramp; nothing without a table or when off.
    float table[orbiscore::kSeamDepthBins];
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        table[b] = static_cast<float>(b);
    const double binRad = 2 * kPi / orbiscore::kSeamDepthBins;
    CHECK(near(st.seamQAt(st.seamDir(10.5 * binRad, 0.0), table), 10.0, 1e-6));
    CHECK(near(st.seamQAt(st.seamDir(11.0 * binRad, 0.0), table), 10.5, 1e-6));
    CHECK(near(st.seamQAt(st.seamDir(0.0, 0.0), table), 0.5 * (127 + 0), 1e-6)); // wraps
    CHECK(near(st.seamQAt(st.seamDir(10.5 * binRad, 2 * kDeg), table), 10.0, 1e-6));
    CHECK(st.seamQAt(st.seamDir(10.5 * binRad, 40 * kDeg), table) == 0.0);
    const double mid = st.seamQAt(st.seamDir(10.5 * binRad, 15 * kDeg), table); // in the ramp
    CHECK(mid > 0.5 && mid < 9.5);
    CHECK(st.seamQAt(st.seamDir(10.5 * binRad, 0.0), nullptr) == 0.0);
    orbiscore::FisheyeStitcher off;
    CHECK(off.configure(c, 3840, 3840, insta360Params()));
    CHECK(off.seamQAt(off.seamDir(10.5 * binRad, 0.0), table) == 0.0);

    // --baseline < 0 swaps the lenses.
    orbiscore::StitchParams pf = p;
    pf.baselineM = -0.05;
    orbiscore::FisheyeStitcher flipped;
    CHECK(flipped.configure(c, 3840, 3840, pf));
    CHECK(near(dot(flipped.lensCentre(0), flipped.seamAxis()), -0.025, 1e-9));
}

// SeamPatchScore matches texture, not shading: the same texture under two
// different brightness planes is a match, a shared gradient over two
// different textures (glare from a low sun on the seam) is not.
void testSeamPatchScore()
{
    constexpr int N = orbiscore::kSeamPatchAz * orbiscore::kSeamPatchEl;
    uint32_t seed = 12345;
    auto noise = [&] { // -1..1
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / (1u << 23) - 1.0;
    };
    double t0[N], t1[N];
    for (int s = 0; s < N; ++s)
        t0[s] = noise(), t1[s] = noise();
    auto score = [&](auto &&x, auto &&y, bool (*keep)(int), float &ncc, float &tex) {
        double sums[orbiscore::kSeamPatchSums] = {};
        for (int s = 0; s < N; ++s)
            if (keep(s)) {
                const double a = s % orbiscore::kSeamPatchAz - 7.5;
                const double e = s / orbiscore::kSeamPatchAz - 7.5;
                orbiscore::SeamPatchAccumulate(sums, s, x(s, a, e), y(s, a, e));
            }
        orbiscore::SeamPatchScore(sums, ncc, tex);
    };
    auto all = [](int) { return true; };
    // A corner of the patch outside the lens: the plane still comes out exactly.
    auto corner = [](int s) {
        return !(s % orbiscore::kSeamPatchAz < 6 && s / orbiscore::kSeamPatchAz < 6);
    };
    float ncc, tex;
    for (auto keep : {+all, +corner}) {
        score([&](int s, double a, double e) { return 100 + 10 * t0[s] + 3 * a + 1 * e; },
              [&](int s, double a, double e) { return 140 + 10 * t0[s] - 2 * a - 6 * e; }, keep,
              ncc, tex);
        CHECK(ncc > 0.999f);
        CHECK(near(tex, 10 * std::sqrt(1.0 / 3), 0.6)); // the texture's std, not the gradient's
        score([&](int s, double, double e) { return 128 + 10 * e + 4 * t0[s]; },
              [&](int s, double, double e) { return 128 + 10 * e + 4 * t1[s]; }, keep, ncc, tex);
        CHECK(std::fabs(ncc) < 0.2f);
    }
    // Flat but for the plane: no NCC; under a quarter of the samples: none at all.
    score([](int, double a, double) { return 50 + 4 * a; },
          [](int, double, double e) { return 60 + 2 * e; }, +all, ncc, tex);
    CHECK(ncc == 0.0f && tex < 0.01f);
    score([&](int s, double, double) { return 100 + 10 * t0[s]; },
          [&](int s, double, double) { return 100 + 10 * t0[s]; }, +[](int s) { return s < N / 5; },
          ncc, tex);
    CHECK(ncc < -1.5f);
}

// The seam window's depth table on a synthetic cost volume: a near object
// over one arc of bins, far elsewhere, and textureless bins that must follow
// their neighbours.
void testSeamDepthWindow()
{
    constexpr int B = orbiscore::kSeamDepthBins, K = orbiscore::kSeamDepthCands;
    const double band = 5.0 * kDeg;
    auto costs = std::make_unique<orbiscore::SeamCosts>();
    auto stats = std::make_unique<orbiscore::SeamCutStats>(); // no cells: the cut keeps out of it
    auto fill = [&](double nearQ) {
        for (int b = 0; b < B; ++b) {
            const double truth = (b >= 40 && b < 70) ? nearQ : 0.0;
            const bool textured = !(b == 55 || b == 100);
            for (int k = 0; k < K; ++k) {
                const double dq = orbiscore::SeamCandQ(k) - truth;
                costs->ncc[b][k] =
                    static_cast<float>(textured ? 0.95 - 0.8 * std::min(std::fabs(dq), 1.0) : 0.0);
                costs->texture[b][k] = textured ? 30.0f : 0.5f;
            }
        }
    };
    orbiscore::SeamWindow w;
    w.configure(0.032, band);
    orbiscore::SeamState s;
    CHECK(!w.solve(1000, s));
    fill(1.8);
    w.add(1000, *costs, *stats);
    CHECK(w.solve(1000, s));
    const float *q = s.q;
    CHECK(near(q[50], 1.8, 0.1) && near(q[60], 1.8, 0.1));
    CHECK(near(q[55], 1.8, 0.15)); // textureless: from its neighbours
    CHECK(near(q[10], 0.0, 0.1) && near(q[100], 0.0, 0.1) && near(q[120], 0.0, 0.1));
    CHECK(q[40 - 3] < 0.3 && q[70 + 2] < 0.3); // the edge stays an edge

    // A rival depth that matches clearly better for one frame (the road
    // behind a crash bar) doesn't take the bins over, even at that frame:
    // the frames either side outvote it. With a one-frame window it does.
    auto rival = [&](double nearQ, double farQ, int from, int to) {
        fill(nearQ);
        for (int b = from; b < to; ++b)
            for (int k = 0; k < K; ++k) {
                const double qq = orbiscore::SeamCandQ(k);
                const double dn = std::fabs(qq - nearQ), df = std::fabs(qq - farQ);
                costs->ncc[b][k] = static_cast<float>(
                    std::max(0.70 - 0.8 * std::min(dn, 1.0), 0.95 - 0.8 * std::min(df, 1.0)));
            }
    };
    orbiscore::SeamWindow single;
    single.tuning.depthHalfMs = 0;
    single.configure(0.032, band);
    w.reset();
    for (int f = 0; f < 15; ++f) {
        if (f == 7)
            rival(1.8, 0.3, 55, 62);
        else
            fill(1.8);
        w.add(1000 + 33 * f, *costs, *stats);
        single.add(1000 + 33 * f, *costs, *stats);
    }
    orbiscore::SeamState s1;
    w.solve(1000 + 33 * 7, s);
    single.solve(1000 + 33 * 7, s1);
    CHECK(s.q[58] > 1.6);
    CHECK(s1.q[58] < 1.0);

    // The object moves closer and stays there: the table follows within the
    // window, and doesn't move before the window reaches the change.
    for (int f = 15; f < 30; ++f) {
        fill(2.4);
        w.add(1000 + 33 * f, *costs, *stats);
    }
    w.solve(1000 + 33 * 20, s);
    CHECK(near(s.q[60], 2.4, 0.1));
    w.solve(1000 + 33 * 10, s);
    CHECK(near(s.q[60], 1.8, 0.1));
    // A frame not after the latest starts over.
    fill(1.2);
    w.add(500, *costs, *stats);
    w.solve(500, s);
    CHECK(near(s.q[60], 1.2, 0.1));
    w.reset();
    CHECK(w.empty() && !w.solve(500, s));
}

// The depth confidence on matches that can't tell the distance: one clean
// peak counts fully; a smooth ramp, a repeated texture and scattered peaks
// of the same height don't. And the table stays within the shift range the
// camera's baseline gives (the X5's shift: the A1 stops at ~0.7 m).
void testSeamDepthUniqueness()
{
    constexpr int B = orbiscore::kSeamDepthBins, K = orbiscore::kSeamDepthCands;
    auto costs = std::make_unique<orbiscore::SeamCosts>();
    auto data = std::make_unique<orbiscore::SeamDepthFrame>();
    const orbiscore::SeamDepthTuning tuning;
    auto confidence = [&](const std::function<double(int)> &ncc) {
        for (int b = 0; b < B; ++b)
            for (int k = 0; k < K; ++k) {
                costs->ncc[b][k] = static_cast<float>(ncc(k));
                costs->texture[b][k] = 30.0f;
            }
        orbiscore::SeamDepthData(*costs, 0.032, tuning, *data); // the X5's 32 mm
        return data->meanConf;
    };
    const double clean = confidence([](int k) {
        const double dq = orbiscore::SeamCandQ(k) - 1.0;
        return 0.9 * std::exp(-dq * dq / (2 * 0.15 * 0.15));
    });
    const double ramp = confidence([](int k) { return 0.2 + 0.7 * k / (K - 1.0); });
    const double periodic =
        confidence([](int k) { return 0.45 + 0.45 * std::cos(2 * std::numbers::pi * k / 8.0); });
    const double scattered = confidence([](int k) {
        static const double v[] = {0.3, 0.5, 0.82, 0.4, 0.35, 0.6, 0.85, 0.3, 0.45, 0.7};
        return v[k % 10];
    });
    CHECK(clean > 0.95);
    CHECK(ramp < 0.05);
    CHECK(periodic < 0.05);
    CHECK(scattered < 0.2);

    // A1 (71 mm): the best match at 2.5 1/m (a 10 deg shift) is out of
    // range; the table takes the weaker one at 1.0 1/m.
    for (int b = 0; b < B; ++b)
        for (int k = 0; k < K; ++k) {
            const double q = orbiscore::SeamCandQ(k);
            costs->ncc[b][k] = static_cast<float>(
                std::max(0.95 - 2.0 * std::fabs(q - 2.5), 0.8 - 2.0 * std::fabs(q - 1.0)));
            costs->texture[b][k] = 30.0f;
        }
    float x5[B], a1[B];
    orbiscore::SeamDepthData(*costs, 0.032, tuning, *data);
    orbiscore::SolveSeamDepth(&data->data[0][0], 0.032, tuning, x5);
    orbiscore::SeamDepthData(*costs, 0.071, tuning, *data);
    orbiscore::SolveSeamDepth(&data->data[0][0], 0.071, tuning, a1);
    CHECK(near(x5[20], 2.5, 0.15));
    CHECK(near(a1[20], 1.0, 0.15));
    for (int b = 0; b < B; ++b)
        CHECK(0.071 * a1[b] <= orbiscore::kSeamShiftMaxRad + 1e-6);
}

// The state at a frame is the same whichever way it is reached: played into
// from the start of the clip, or from lookBackMs() before it (a seek, an
// export's own pass), each frame's cut statistics measured on the window's
// measureTable(). The scene changes from frame to frame and the statistics
// depend on the table they were measured on, so a shorter run-up would
// differ.
void testSeamWindowPathIndependence()
{
    constexpr int B = orbiscore::kSeamDepthBins, K = orbiscore::kSeamDepthCands,
                  R = orbiscore::kSeamCutRows;
    const double band = 5.0 * kDeg;
    auto costs = std::make_unique<orbiscore::SeamCosts>();
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    orbiscore::LensColour clip;
    clip.logRatio[0] = 0.05;
    auto frame = [&](int f, const float *qMeas) {
        const double nearQ = 1.0 + 0.03 * f;
        const int from = 30 + f % 7;
        for (int b = 0; b < B; ++b) {
            const double truth = b >= from && b < from + 25 ? nearQ : 0.0;
            for (int k = 0; k < K; ++k) {
                const double dq = orbiscore::SeamCandQ(k) - truth;
                costs->ncc[b][k] = static_cast<float>(0.95 - 0.8 * std::min(std::fabs(dq), 1.0) -
                                                      0.02 * ((b * 7 + f * 3) % 5));
                costs->texture[b][k] = 30.0f;
            }
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
                c.n = 64;
                c.texture = 20;
                // Agreement where the table measured on is right.
                c.zsad =
                    static_cast<float>(r == 4 ? 2.0 + 10.0 * std::fabs(qMeas[b] - truth) : 12.0);
                for (int k = 0; k < 3; ++k) {
                    c.nColour[k] = 64;
                    c.mean[1][k] = 100;
                    c.mean[0][k] =
                        static_cast<float>(100 + (k == 0 ? 6 + f % 5 : 0) + (b > 90 ? 8 : 0));
                }
            }
        }
    };
    auto feed = [&](orbiscore::SeamWindow &w, int from, int to) {
        for (int f = from; f <= to; ++f) {
            float q[B];
            w.measureTable(1000 + 33 * f, q);
            frame(f, q);
            w.add(1000 + 33 * f, *costs, *stats);
        }
    };
    orbiscore::SeamWindow played, seeked, short_;
    for (orbiscore::SeamWindow *w : {&played, &seeked, &short_}) {
        w->configure(0.032, band);
        w->setLensColour(clip);
    }
    const int n = 60, at = 40;
    feed(played, 0, n);
    const int64_t t = 1000 + 33 * at;
    int first = 0;
    while (1000 + 33 * first < t - played.lookBackMs())
        ++first;
    int last = at;
    while (1000 + 33 * (last + 1) <= t + played.lookAheadMs())
        ++last;
    feed(seeked, first, last);
    feed(short_, first + 6, last);
    orbiscore::SeamState a, b, c;
    CHECK(played.solve(t, a) && seeked.solve(t, b) && short_.solve(t, c));
    CHECK(std::memcmp(a.q, b.q, sizeof a.q) == 0);
    CHECK(std::memcmp(&a.blend, &b.blend, sizeof a.blend) == 0);
    CHECK(std::memcmp(&a.blend, &c.blend, sizeof a.blend) != 0); // the run-up matters

    // Half precision round trip.
    for (float v : {0.0f, 1.0f, -2.5f, 0.0123f, 3.2f, 1e-6f, 65504.0f})
        CHECK(near(orbiscore::HalfToFloat(orbiscore::FloatToHalf(v)), v,
                   std::fabs(v) / 1024.0 + 1e-7));
}

// Privacy blur quads: (s, t) <-> direction round trip, corners, rejects, cells.
// Seam alignment fine-tune on synthetic lens pictures: a textured sphere
// seen through a stitch with a known correction, from which the estimator,
// starting at none, has to find its way back -- with a stretch of near
// content (parallax) that it must not take for the calibration.
namespace {

// Grey texture on the sphere: plane waves of ~1.5-2.5 deg wavelength in
// scattered directions, so every block matches in one place only.
double seamTexture(const orbiscore::Vec3 &d, int seed)
{
    double v = 128.0;
    for (int j = 0; j < 7; ++j) {
        const double t = 1.7 * j + 0.9 * seed, f = 150.0 + 17.0 * ((j * 5 + seed) % 7);
        const orbiscore::Vec3 k{std::cos(t) * std::sin(1.1 * t + 0.4),
                                std::sin(t) * std::sin(1.1 * t + 0.4), std::cos(1.1 * t + 0.4)};
        v += 15.0 * std::sin(f * (k.x * d.x + k.y * d.y + k.z * d.z) + 0.7 * j + seed);
    }
    return std::clamp(v, 0.0, 255.0);
}

// Lens i's picture around the seam (78..102 deg off lens 0's axis) through
// `st`. Between azimuths nearFrom..nearTo (deg) the scene is 1/nearQ m away,
// so each lens sees it from its own centre.
orbiscore::Image seamLensPicture(const orbiscore::FisheyeStitcher &st, int lens, int size, int seed,
                                 double nearFrom, double nearTo, double nearQ)
{
    orbiscore::Image im;
    im.alloc(size, size);
    const orbiscore::Mat3 l2w = orbiscore::transpose(st.lensProjection(0).worldToLens);
    const orbiscore::Vec3 c = st.lensCentre(lens);
    constexpr double step = 0.05;
    for (double th = 78.0; th <= 102.0; th += step)
        for (double a = 0.0; a < 360.0; a += step) {
            const orbiscore::Vec3 d = orbiscore::apply(
                l2w, {std::cos(a * kDeg) * std::sin(th * kDeg),
                      std::sin(a * kDeg) * std::sin(th * kDeg), std::cos(th * kDeg)});
            orbiscore::Vec3 scene = d;
            if (a >= nearFrom && a < nearTo) {
                // The point on the sphere of radius 1/q that lens `lens` sees
                // along d: |c + s d| = 1/q.
                const double R = 1.0 / nearQ, cd = c.x * d.x + c.y * d.y + c.z * d.z;
                const double cc = c.x * c.x + c.y * c.y + c.z * c.z;
                const double s = -cd + std::sqrt(cd * cd - cc + R * R);
                scene = orbiscore::normalize({c.x + s * d.x, c.y + s * d.y, c.z + s * d.z});
            }
            double u, v, t;
            if (!st.project(lens, d, u, v, t))
                continue;
            const int x = static_cast<int>(std::lround(u)), y = static_cast<int>(std::lround(v));
            if (x < 0 || y < 0 || x >= size || y >= size)
                continue;
            const auto g = static_cast<uint8_t>(std::lround(seamTexture(scene, seed)));
            uint8_t *p = &im.rgb[(static_cast<size_t>(y) * size + x) * 3];
            p[0] = p[1] = p[2] = g;
        }
    return im;
}

} // namespace

void testSeamAlignment()
{
    const orbiscore::CameraCalibration cal = x5Calibration();
    constexpr int kSize = 1536;
    orbiscore::StitchParams truthParams = insta360Params();
    truthParams.seam = {{0.3, -0.4, 0.15}, {0.002, -0.0015}, 1.0015};
    orbiscore::FisheyeStitcher truth;
    CHECK(truth.configure(cal, kSize, kSize, truthParams));

    // Far everywhere but 140..220 deg, 3 m away there.
    std::vector<orbiscore::SeamFrame> frames;
    for (int seed = 0; seed < 2; ++seed)
        frames.push_back(orbiscore::MakeSeamFrame(
            seamLensPicture(truth, 0, kSize, seed, 140.0, 220.0, 1.0 / 3.0),
            seamLensPicture(truth, 1, kSize, seed, 140.0, 220.0, 1.0 / 3.0)));

    const orbiscore::StitchParams none = insta360Params();
    const orbiscore::SeamAlignmentResult r =
        orbiscore::EstimateSeamAlignment(cal, none, kSize, kSize, frames);
    std::printf("seam alignment: %s\n", r.message.c_str());
    CHECK(r.ok);
    CHECK(r.offsetBeforeDeg > 0.3 && r.offsetAfterDeg < 0.04);
    // Roll and the scale are pinned down; a tilt and the principal point's
    // shift across the seam look alike there, so only their sum is.
    CHECK(near(r.correction.lens1RotDeg[2], 0.15, 0.03));
    CHECK(near(r.correction.radialScale, 1.0015, 0.0003));

    // The correction applied, the lenses agree on far content.
    orbiscore::StitchParams fitted = insta360Params();
    fitted.seam = r.correction;
    CHECK(orbiscore::MeasureSeamOffset(cal, fitted, kSize, kSize, frames) < 0.04);
    CHECK(orbiscore::MeasureSeamOffset(cal, none, kSize, kSize, frames) > 0.3);
}

// Lenses well over a degree apart: measured as that far, not as the few
// blocks a narrow search would find agreeing, and fitted.
void testSeamAlignmentFarOff()
{
    const orbiscore::CameraCalibration cal = x5Calibration();
    constexpr int kSize = 1536;
    orbiscore::StitchParams truthParams = insta360Params();
    truthParams.seam = {{1.6, -1.2, 0.4}, {0.0, 0.0}, 1.0};
    orbiscore::FisheyeStitcher truth;
    CHECK(truth.configure(cal, kSize, kSize, truthParams));
    std::vector<orbiscore::SeamFrame> frames;
    for (int seed = 0; seed < 2; ++seed)
        frames.push_back(
            orbiscore::MakeSeamFrame(seamLensPicture(truth, 0, kSize, seed, 0.0, 0.0, 1.0),
                                     seamLensPicture(truth, 1, kSize, seed, 0.0, 0.0, 1.0)));

    const orbiscore::StitchParams none = insta360Params();
    const double before = orbiscore::MeasureSeamOffset(cal, none, kSize, kSize, frames);
    std::printf("seam offset, far off: %.3f deg\n", before);
    CHECK(before > 1.0);
    const orbiscore::SeamAlignmentResult r =
        orbiscore::EstimateSeamAlignment(cal, none, kSize, kSize, frames);
    std::printf("seam alignment, far off: %s\n", r.message.c_str());
    CHECK(r.ok && !r.notImproved);
    CHECK(r.offsetBeforeDeg > 1.0 && r.offsetAfterDeg < 0.05);
    CHECK(near(r.correction.lens1RotDeg[2], 0.4, 0.05));
}

// The seam cut's blend: weights from the per-bin cut and fade, the plain
// cross-fade without one.
void testSeamBlend()
{
    orbiscore::CameraCalibration c = x5Calibration();
    orbiscore::StitchParams p = insta360Params();
    p.depthSeam = true;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(c, 3840, 3840, p));
    const double band = st.gpuParams().bandRad;
    const double phi = 1.234;

    // No blend, or one not measured yet (fade 0): today's cross-fade.
    orbiscore::SeamBlend none;
    for (double e : {-6.0, -2.0, 0.0, 1.0, 4.5}) {
        const orbiscore::Vec3 d = st.seamDir(phi, e * kDeg);
        double w[2], wz[2];
        st.seamBlendWeights(d, nullptr, w);
        st.seamBlendWeights(d, &none, wz);
        for (int i = 0; i < 2; ++i)
            CHECK(w[i] == st.seamBlendWeight(i, d) && wz[i] == w[i]);
    }

    // A narrow fade around a cut 1 deg towards lens 0: lens 0 alone above
    // it, lens 1 alone below, half and half on it, adding up to 1.
    orbiscore::SeamBlend narrow;
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b) {
        narrow.cut[b] = static_cast<float>(1.0 * kDeg);
        narrow.fade[b] = static_cast<float>(0.75 * kDeg);
    }
    double w[2];
    st.seamBlendWeights(st.seamDir(phi, 1.0 * kDeg), &narrow, w);
    CHECK(near(w[0], 0.5, 1e-4) && near(w[0] + w[1], 1.0, 1e-12));
    st.seamBlendWeights(st.seamDir(phi, 1.8 * kDeg), &narrow, w);
    CHECK(w[0] == 1.0 && w[1] == 0.0);
    st.seamBlendWeights(st.seamDir(phi, 0.2 * kDeg), &narrow, w);
    CHECK(w[0] == 0.0 && w[1] == 1.0);
    st.seamBlendWeights(st.seamDir(phi, 1.4 * kDeg), &narrow, w);
    CHECK(w[0] > 0.8 && w[0] < 1.0);

    // The full band around the seam circle is today's cross-fade (up to the
    // lens axes being a little off the seam frame's).
    orbiscore::SeamBlend wide;
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        wide.fade[b] = static_cast<float>(band);
    for (double e : {-4.0, -1.0, 0.0, 2.0, 4.0}) {
        const orbiscore::Vec3 d = st.seamDir(phi, e * kDeg);
        st.seamBlendWeights(d, &wide, w);
        CHECK(near(w[0], st.seamBlendWeight(0, d), 0.02) &&
              near(w[1], st.seamBlendWeight(1, d), 0.02));
    }

    // The lens colour: lens 0 20 % brighter in red, 10 % darker in blue, and
    // green rising 1 % per degree towards lens 0. Both lenses go to the
    // geometric mean, the slope held at the band's edge beyond it, the
    // frame's residual added.
    orbiscore::StitchParams pc = p;
    pc.lensColour.logRatio[0] = std::log(1.2);
    pc.lensColour.logRatio[2] = std::log(0.9);
    pc.lensColour.slope[1] = 0.01;
    orbiscore::FisheyeStitcher sc;
    CHECK(sc.configure(c, 3840, 3840, pc));
    double lg[2][3], vl[2][3];
    sc.lensLogGains(sc.seamDir(phi, 2.0 * kDeg), nullptr, lg, vl);
    CHECK(near(lg[1][0] - lg[0][0], std::log(1.2), 1e-6) && near(lg[0][0] + lg[1][0], 0.0, 1e-12));
    CHECK(near(lg[1][1] - lg[0][1], 0.02, 1e-6));
    CHECK(near(lg[1][2] - lg[0][2], std::log(0.9), 1e-6));
    const double edgeG = 0.01 * band / kDeg;
    sc.lensLogGains(sc.seamDir(phi, band + 20.0 * kDeg), nullptr, lg, vl);
    CHECK(near(lg[1][1] - lg[0][1], edgeG, 1e-6) && near(lg[1][0] - lg[0][0], std::log(1.2), 1e-6));
    sc.lensLogGains(sc.seamDir(phi, -60.0 * kDeg), nullptr, lg, vl);
    CHECK(near(lg[1][1] - lg[0][1], -edgeG, 1e-6));
    orbiscore::SeamBlend residual;
    residual.colour[0] = 0.15f;
    residual.colour[2] = -0.05f;
    sc.lensLogGains(sc.seamDir(phi, 0.0), &residual, lg, vl);
    CHECK(near(lg[1][0] - lg[0][0], orbiscore::kLensColourMaxLog, 1e-6)); // bounded
    CHECK(near(lg[1][2] - lg[0][2], std::log(0.9) - 0.05, 1e-6));
    // The GPU gets the same, per radian.
    CHECK(near(sc.gpuParams().lensColourSlope[1], 0.01 / kDeg, 1e-6));
    // The local correction: whole in the band, half way along the ramp past
    // it, gone beyond; the sum bounded.
    orbiscore::SeamBlend local;
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        local.local[b][1] = 0.1f;
    sc.lensLogGains(sc.seamDir(phi, 1.0 * kDeg), &local, lg, vl);
    CHECK(near(lg[1][1] - lg[0][1], 0.01 + 0.1, 1e-6));
    sc.lensLogGains(sc.seamDir(phi, band + 0.5 * orbiscore::kLensColourLocalRampDeg * kDeg), &local,
                    lg, vl);
    CHECK(near(lg[1][1] - lg[0][1], edgeG + 0.05, 1e-6));
    sc.lensLogGains(sc.seamDir(phi, band + orbiscore::kLensColourLocalRampDeg * kDeg + 0.01),
                    &local, lg, vl);
    CHECK(near(lg[1][1] - lg[0][1], edgeG, 1e-6));
    local.local[3][0] = local.local[4][0] = 0.25f;
    sc.lensLogGains(
        sc.seamDir((3.5 + 0.5) * 2.0 * std::numbers::pi / orbiscore::kSeamDepthBins, 0.0), &local,
        lg, vl);
    CHECK(near(lg[1][0] - lg[0][0], orbiscore::kLensColourMaxLog, 1e-6));
    CHECK(vl[0][1] == 0.0 && vl[1][1] == 0.0);
    // The veiling light likewise, to the lens that has it.
    orbiscore::SeamBlend veiled;
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        veiled.veil[b][1] = -0.1f; // lens 1
    sc.lensLogGains(sc.seamDir(phi, 1.0 * kDeg), &veiled, lg, vl);
    CHECK(vl[0][1] == 0.0 && near(vl[1][1], 0.1, 1e-6) && vl[1][0] == 0.0);
    sc.lensLogGains(sc.seamDir(phi, band + 0.5 * orbiscore::kLensColourLocalRampDeg * kDeg),
                    &veiled, lg, vl);
    CHECK(near(vl[1][1], 0.05, 1e-6));
    sc.lensLogGains(sc.seamDir(phi, -band - orbiscore::kLensColourLocalRampDeg * kDeg - 0.01),
                    &veiled, lg, vl);
    CHECK(vl[1][1] == 0.0);
    // Taken out in linear light: a dark level loses relatively more than a
    // bright one, never below kLensVeilKeep of its light; nothing over the
    // knee; still rising with the level.
    const auto lin = [](double v) { return std::pow(v / 255.0, orbiscore::kLensVeilGamma); };
    CHECK(orbiscore::LensVeilRemove(100.0, 0.0) == 100.0);
    CHECK(near(lin(orbiscore::LensVeilRemove(150.0, 0.1)), lin(150.0) - 0.1, 1e-9));
    CHECK(near(lin(orbiscore::LensVeilRemove(40.0, 0.1)), orbiscore::kLensVeilKeep * lin(40.0),
               1e-9));
    CHECK(orbiscore::LensVeilRemove(orbiscore::kLensColourKneeHi, 0.2) ==
          orbiscore::kLensColourKneeHi);
    double lastV = -1.0;
    for (double v = 0.5; v <= 255.0; v += 0.5) {
        const double out = orbiscore::LensVeilRemove(v, 0.15);
        CHECK(out > lastV);
        lastV = out;
    }

    // Highlights: the gain eases to 1 over the knee, a channel still rising.
    CHECK(near(orbiscore::LensColourGain(0.1, 100.0), std::exp(0.1), 1e-12));
    CHECK(orbiscore::LensColourGain(0.1, orbiscore::kLensColourKneeHi) == 1.0);
    CHECK(orbiscore::LensColourGain(-0.1, 255.0) == 1.0);
    for (double lgv : {-0.5 * orbiscore::kLensColourMaxLog, 0.5 * orbiscore::kLensColourMaxLog}) {
        double last = 0.0;
        for (double v = 0.5; v <= 255.0; v += 0.5) {
            const double out = v * orbiscore::LensColourGain(lgv, v);
            CHECK(out > last);
            last = out;
        }
    }

    // Off: the render ignores the blend -- the plain cross-fade, as without
    // one; with the new stitcher's seam colour blend that too, unless its
    // seam flow brings a fade: its narrow one then.
    orbiscore::FisheyeStitcher off;
    CHECK(off.configure(c, 3840, 3840, insta360Params()));
    orbiscore::Image l0, l1;
    l0.alloc(3840, 3840);
    l1.alloc(3840, 3840);
    std::fill(l0.rgb.begin(), l0.rgb.end(), uint8_t{200});
    std::fill(l1.rgb.begin(), l1.rgb.end(), uint8_t{50});
    const orbiscore::Image plain = off.renderEquirect(l0, l1, 512);
    orbiscore::Image withBlend;
    withBlend.alloc(512, 256);
    off.renderEquirect(l0, l1, withBlend, nullptr, &narrow);
    CHECK(withBlend.rgb == plain.rgb);
    const std::vector<float> noVeil(orbiscore::kSeamDepthBins * 3, 0.0f), noColour = noVeil;
    orbiscore::Image colourOnly;
    colourOnly.alloc(512, 256);
    off.renderEquirect(l0, l1, colourOnly, nullptr, nullptr, nullptr, 0, noColour.data(), nullptr,
                       noVeil.data());
    CHECK(colourOnly.rgb == plain.rgb);
    // A still flow field whose fade is narrow everywhere: fewer mixed
    // pixels, only those within the narrow fade.
    orbiscore::SeamFlowField still;
    still.grid = orbiscore::SeamFlowGridFor(off);
    still.v.assign(static_cast<size_t>(still.grid.rows) * still.grid.cols * 4, 0.0f);
    still.fade.assign(still.grid.cols, 0.0f);
    orbiscore::Image narrowFade;
    narrowFade.alloc(512, 256);
    off.renderEquirect(l0, l1, narrowFade, nullptr, nullptr, nullptr, 0, noColour.data(), &still,
                       noVeil.data());
    auto mixed = [](const orbiscore::Image &im) {
        int n = 0;
        for (size_t i = 0; i < im.rgb.size(); i += 3)
            n += im.rgb[i] > 52 && im.rgb[i] < 198;
        return n;
    };
    CHECK(mixed(narrowFade) > 0 && mixed(narrowFade) * 4 < mixed(plain));
    // ... and where its fade takes the whole band, the plain cross-fade's
    // share of mixed pixels again (up to the lens axes being a little off
    // the seam frame's).
    still.fade.assign(still.grid.cols, 1.0f);
    off.renderEquirect(l0, l1, narrowFade, nullptr, nullptr, nullptr, 0, noColour.data(), &still,
                       noVeil.data());
    CHECK(std::abs(mixed(narrowFade) - mixed(plain)) * 10 < mixed(plain));
}

namespace {

// Costs that match at infinity everywhere: the depth side quiet, for the
// cut and colour tests.
std::unique_ptr<orbiscore::SeamCosts> farCosts()
{
    auto c = std::make_unique<orbiscore::SeamCosts>();
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        for (int k = 0; k < orbiscore::kSeamDepthCands; ++k) {
            c->ncc[b][k] =
                static_cast<float>(0.95 - 0.8 * std::min(std::fabs(orbiscore::SeamCandQ(k)), 1.0));
            c->texture[b][k] = 30.0f;
        }
    return c;
}

// The state of a window holding `stats` alone, at band half-width `band`.
orbiscore::SeamState solveOne(const orbiscore::SeamCutStats &stats, double band,
                              const orbiscore::LensColour &clip = {})
{
    orbiscore::SeamWindow w;
    w.configure(0.032, band);
    w.setLensColour(clip);
    w.add(1000, *farCosts(), stats);
    orbiscore::SeamState s;
    w.solve(1000, s);
    return s;
}

} // namespace

// The seam window's cut on synthetic statistics: the lenses agree best on
// one row everywhere but an arc where no row agrees (an occlusion).
void testSeamCutWindow()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 5.0 * kDeg, narrow = orbiscore::kSeamCutFadeDeg * kDeg;
    const double half = 1e-4; // the state's half precision
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    auto costs = farCosts();
    auto fill = [&](int bestRow, float bestZsad) {
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &cell = stats->cell[b][r];
                cell.n = 64;
                cell.texture = 20;
                cell.zsad = (b >= 80 && b < 90) ? 40.0f : (r == bestRow ? bestZsad : 12.0f);
            }
    };
    fill(6, 2.0f);
    orbiscore::SeamState s = solveOne(*stats, band);
    const orbiscore::SeamBlend &bl = s.blend;
    CHECK(near(bl.cut[20], orbiscore::SeamCutRowE(6, band), half) &&
          near(bl.fade[20], narrow, half));
    CHECK(near(bl.cut[84], 0.0, half) && near(bl.fade[84], band, half)); // occluded: the full fade
    CHECK(bl.fade[79] > narrow && bl.fade[79] < band);                   // widening gradually
    CHECK(near(bl.fade[76], narrow, half));
    for (int b = 0; b < B; ++b) // inside the band
        CHECK(std::fabs(bl.cut[b]) + bl.fade[b] <= band + half);

    // One frame of a slightly better row among its neighbours doesn't move
    // the cut there ...
    orbiscore::SeamWindow w;
    w.configure(0.032, band);
    for (int f = 0; f < 9; ++f) {
        if (f == 4)
            fill(2, 1.5f);
        else
            fill(6, 2.0f);
        w.add(1000 + 33 * f, *costs, *stats);
    }
    w.solve(1000 + 33 * 4, s);
    CHECK(near(bl.cut[20], orbiscore::SeamCutRowE(6, band), half));
    // ... a clearly better one, kept up, does.
    w.reset();
    fill(2, 0.5f);
    for (int f = 0; f < 9; ++f)
        w.add(1000 + 33 * f, *costs, *stats);
    w.solve(1000 + 33 * 4, s);
    CHECK(near(bl.cut[20], orbiscore::SeamCutRowE(2, band), half));

    // Rows the lenses don't both see are never cut through.
    fill(6, 2.0f);
    for (int b = 0; b < B; ++b)
        stats->cell[b][6].n = 10;
    s = solveOne(*stats, band);
    for (int b = 0; b < 80; ++b)
        CHECK(!near(bl.cut[b], orbiscore::SeamCutRowE(6, band), half));

    // The colour residual against the clip's lens colour: lens 0 (120, 100,
    // 80) against lens 1 (100, 100, 100) where the lenses agree; nothing
    // usable (clipped) over bins 20..39; and bins 60..63 far off (a
    // reflection each lens sees differently).
    fill(6, 2.0f);
    auto colours = [&](float red0) {
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &cell = stats->cell[b][r];
                for (int k = 0; k < 3; ++k)
                    cell.nColour[k] = b >= 20 && b < 40 ? 0.0f : 64.0f;
                const float m0[3] = {red0, 100, 80};
                for (int k = 0; k < 3; ++k)
                    cell.mean[0][k] = m0[k], cell.mean[1][k] = 100;
                if (b >= 60 && b < 64)
                    cell.mean[0][1] = 160;
            }
    };
    colours(120);
    orbiscore::LensColour clip;
    clip.logRatio[0] = std::log(1.15);
    clip.logRatio[2] = std::log(0.8);
    s = solveOne(*stats, band, clip);
    const float *g = bl.colour;
    const double r120 = std::log(1.2 / 1.15), r100 = -std::log(1.15);
    CHECK(near(g[0], r120, half) && near(g[1], 0.0, half) && near(g[2], 0.0, half));
    // Over the frames within half a second either side: one frame of equal
    // reds among 31 moves it a 31st of the way.
    w.reset();
    w.setLensColour(clip);
    auto run = [&](const std::function<void(int)> &frame) {
        w.reset();
        for (int f = 0; f <= 30; ++f) {
            frame(f);
            w.add(1000 + 33 * f, *costs, *stats);
        }
        w.solve(1000 + 33 * 15, s);
    };
    run([&](int f) { colours(f == 15 ? 100.0f : 120.0f); });
    CHECK(near(g[0], (30 * r120 + r100) / 31, 2 * half));
    // A frame with flare (veiling light on most of the seam, unevenly: a
    // wide spread) or with nothing usable is left out.
    run([&](int f) {
        colours(120);
        if (f == 15)
            for (int b = 0; b < 100; ++b)
                for (int r = 0; r < R; ++r)
                    stats->cell[b][r].mean[1][1] = 100.0f * (1.1f + 0.05f * (b % 10));
    });
    CHECK(near(g[0], r120, half));
    run([&](int f) {
        colours(120);
        if (f == 15)
            for (int b = 0; b < B; ++b)
                for (int r = 0; r < R; ++r)
                    for (float &n : stats->cell[b][r].nColour)
                        n = 0;
    });
    CHECK(near(g[0], r120, half));
    // Measured against a new lens colour at once; bounded.
    clip.logRatio[0] = std::log(1.2);
    w.setLensColour(clip);
    w.solve(1000 + 33 * 15, s);
    CHECK(near(g[0], 0.0, half));
    colours(150); // log(1.5 / 1.2) = 0.22: bounded
    s = solveOne(*stats, band, clip);
    CHECK(near(g[0], orbiscore::kLensColourResidualMaxLog, half));
}

// The new stitcher's seam colour blend: the fade across the seam; a known
// per-bin colour ratio recovered from one frame's cells, with a sky clipped
// in blue and a flare patch on one lens; the window pooling a frame with
// the second before it, starting afresh after a seek; the CPU stitch moving each lens half of it
// near the seam and nothing far from it. The seam flow (SeamFlow.h): the share across the seam, the
// grid, the field's lookup, the window over frames, the warp through the stitch, and the anchor on
// bright featureless strips.
void testSeamFlow()
{
    std::printf("  seam flow\n");
    const double reach = 8.0 * kDeg;
    CHECK(orbiscore::SeamFlowShare(reach, reach) == 0.0 &&
          orbiscore::SeamFlowShare(-reach, reach) == 1.0);
    CHECK(orbiscore::SeamFlowShare(20 * kDeg, reach) == 0.0);
    CHECK(near(orbiscore::SeamFlowShare(0.0, reach), 0.5, 1e-12));
    CHECK(near(orbiscore::SeamFlowShare(0.3 * reach, reach) +
                   orbiscore::SeamFlowShare(-0.3 * reach, reach),
               1.0, 1e-12));
    CHECK(orbiscore::SeamFlowShare(0.2 * reach, reach) >
          orbiscore::SeamFlowShare(0.6 * reach, reach));

    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 3840, 3840, insta360Params()));
    if (!st.ready())
        return;
    const orbiscore::SeamFlowGrid g = orbiscore::SeamFlowGridFor(st);
    CHECK(g.valid() && g.cols == static_cast<int>(std::lround(360.0 * orbiscore::kSeamFlowPxDeg)));
    CHECK(g.cols % 4 == 0); // the GPU's strip pass packs four columns
    CHECK(g.stripRad > 1.0 * kDeg && g.stripRad <= 11.0 * kDeg + 1e-6);
    CHECK(g.rows ==
          static_cast<int>(std::lround(2.0 * g.stripRad / kDeg * orbiscore::kSeamFlowPxDeg)) + 1);
    CHECK(near(g.xOf(g.phiOf(17.0)), 17.0, 1e-9) && near(g.yOf(g.eOf(5.0)), 5.0, 1e-9));
    if (!g.valid())
        return;

    // F10 = (a, b) everywhere, F01 = (-a, -b).
    const float a = 0.004f, b = -0.002f;
    orbiscore::SeamFlowField f;
    f.grid = g;
    f.v.resize(static_cast<size_t>(g.rows) * g.cols * 4);
    for (size_t k = 0; k < f.v.size(); k += 4) {
        f.v[k] = a;
        f.v[k + 1] = b;
        f.v[k + 2] = -a;
        f.v[k + 3] = -b;
    }
    float out[4];
    f.at(-0.5, -3.0, out); // wraps round in x, clamps in y
    CHECK(near(out[0], a, 1e-7) && near(out[3], -b, 1e-7));

    auto dist = [](const orbiscore::Vec3 &p, const orbiscore::Vec3 &q) {
        return std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) +
                         (p.z - q.z) * (p.z - q.z));
    };
    // On the seam both lenses move half way, to the same place; past the
    // reach neither does.
    const orbiscore::Vec3 onSeam = st.seamDir(1.0, 0.0);
    CHECK(dist(st.seamFlowRay(0, onSeam, f), st.seamDir(1.0 + 0.5 * a, 0.5 * b)) < 1e-6);
    CHECK(dist(st.seamFlowRay(1, onSeam, f), st.seamDir(1.0 - 0.5 * a, -0.5 * b)) < 1e-6);
    const orbiscore::Vec3 far = st.seamDir(1.0, 9.0 * kDeg);
    const orbiscore::Vec3 farW = st.seamFlowRay(0, far, f);
    CHECK(farW.x == far.x && farW.y == far.y && farW.z == far.z);
    // Half way to the reach on lens 0's side lens 0 moves less than half.
    const double e = 0.5 * reach, share = orbiscore::SeamFlowShare(e, reach);
    CHECK(share > 0.0 && share < 0.5);
    CHECK(dist(st.seamFlowRay(0, st.seamDir(1.0, e), f),
               st.seamDir(1.0 + share * a, e + share * b)) < 1e-6);

    // A zero field is the template, to the byte; a field moves the seam only.
    orbiscore::Image l0, l1;
    l0.alloc(3840, 3840);
    l1.alloc(3840, 3840);
    for (int y = 0; y < 3840; ++y)
        for (int x = 0; x < 3840; ++x)
            for (int c = 0; c < 3; ++c) {
                const size_t i = (static_cast<size_t>(y) * 3840 + x) * 3 + c;
                l0.rgb[i] = static_cast<uint8_t>((x * 7 + y * 3 + c * 40) & 255);
                l1.rgb[i] = static_cast<uint8_t>((x * 5 + y * 11 + c * 70) & 255);
            }
    const orbiscore::Image plain = st.renderEquirect(l0, l1, 1024);
    orbiscore::SeamFlowField zero = f;
    std::fill(zero.v.begin(), zero.v.end(), 0.0f);
    orbiscore::Image zeroEq, flowEq;
    zeroEq.alloc(1024, 512);
    flowEq.alloc(1024, 512);
    st.renderEquirect(l0, l1, zeroEq, nullptr, nullptr, nullptr, 0, nullptr, &zero);
    st.renderEquirect(l0, l1, flowEq, nullptr, nullptr, nullptr, 0, nullptr, &f);
    CHECK(zeroEq.rgb == plain.rgb);
    size_t changed = 0, changedFar = 0;
    for (int y = 0; y < 512; ++y)
        for (int x = 0; x < 1024; ++x) {
            const size_t i = (static_cast<size_t>(y) * 1024 + x) * 3;
            if (flowEq.rgb[i] == plain.rgb[i])
                continue;
            ++changed;
            const double lat = (0.5 - (y + 0.5) / 512) * std::numbers::pi;
            const double lon = ((x + 0.5) / 1024 - 0.5) * 2.0 * std::numbers::pi;
            const orbiscore::Vec3 dir =
                orbiscore::apply(st.outRotation(), {std::cos(lat) * std::sin(lon), std::sin(lat),
                                                    -std::cos(lat) * std::cos(lon)});
            const orbiscore::Vec3 &ax = st.seamAxis();
            changedFar += std::fabs(dir.x * ax.x + dir.y * ax.y + dir.z * ax.z) >= std::sin(reach);
        }
    CHECK(changed > 1000 && changedFar == 0);

    // The window: the mean of the last kSeamFlowFrames frames; another grid
    // starts it again.
    orbiscore::SeamFlowWindow w;
    for (int k = 0; k <= orbiscore::kSeamFlowFrames + 1; ++k) {
        orbiscore::SeamFlowField fk = zero;
        std::fill(fk.v.begin(), fk.v.end(), static_cast<float>(k));
        w.add(std::move(fk));
    }
    CHECK(w.size() == orbiscore::kSeamFlowFrames);
    orbiscore::SeamFlowField mean;
    w.solve(mean);
    const double want = (2.0 + orbiscore::kSeamFlowFrames + 1) / 2.0; // frames 2 .. N + 1
    CHECK(!mean.empty() && near(mean.v.front(), want, 1e-5) && near(mean.v.back(), want, 1e-5));
    orbiscore::SeamFlowField other = zero;
    other.grid.rows -= 2;
    other.v.resize(static_cast<size_t>(other.grid.rows) * other.grid.cols * 4);
    w.add(std::move(other));
    CHECK(w.size() == 1);
    w.reset();
    w.solve(mean);
    CHECK(mean.empty());

    // The anchor: bright flat sky gets the pattern, the same in both
    // lenses; a dark flat area and a textured one are left as they are.
    orbiscore::SeamFlowStrips raw;
    raw.grid.cols = 720;
    raw.grid.rows = 40;
    raw.grid.stripRad = static_cast<float>(5 * kDeg);
    raw.grid.reachRad = static_cast<float>(8 * kDeg);
    const int AC = raw.grid.cols, AR = raw.grid.rows;
    for (int i = 0; i < 2; ++i) {
        raw.grey[i].resize(static_cast<size_t>(AC) * AR);
        for (int y = 0; y < AR; ++y)
            for (int x = 0; x < AC; ++x) {
                uint8_t v = 0;
                if (x < 240)
                    v = static_cast<uint8_t>(240 - i); // bright, flat; one level apart
                else if (x < 480)
                    v = 90; // dark, flat
                else
                    v = static_cast<uint8_t>(((x / 3 + y / 3) % 2) ? 60 : 200); // a checkerboard
                raw.grey[i][static_cast<size_t>(y) * AC + x] = v;
            }
    }
    orbiscore::SeamFlowStrips anchored;
    orbiscore::AnchorSeamFlowStrips(raw, anchored);
    CHECK(anchored.grid == raw.grid);
    double skySq = 0;
    int skyN = 0, samePattern = 0, darkKept = 0, texKept = 0, darkN = 0, texN = 0;
    for (int y = 0; y < AR; ++y)
        for (int x = 0; x < AC; ++x) {
            const size_t k = static_cast<size_t>(y) * AC + x;
            const int d0 = anchored.grey[0][k] - raw.grey[0][k],
                      d1 = anchored.grey[1][k] - raw.grey[1][k];
            if (x >= 20 && x < 220) {
                skySq += d0 * d0;
                ++skyN;
                samePattern += std::abs(d0 - d1) <= 1;
            } else if (x >= 260 && x < 460) {
                darkKept += d0 == 0 && d1 == 0;
                ++darkN;
            } else if (x >= 500 && x < 700) {
                texKept += d0 == 0 && d1 == 0;
                ++texN;
            }
        }
    const double skyRms = std::sqrt(skySq / skyN);
    CHECK(skyRms > 0.6 * orbiscore::kSeamFlowAnchorAmp &&
          skyRms < 1.4 * orbiscore::kSeamFlowAnchorAmp);
    CHECK(samePattern > 0.95 * skyN);
    CHECK(darkKept == darkN);
    CHECK(texKept == texN);
    // The pattern is the position's alone.
    CHECK(orbiscore::SeamFlowAnchorNoise(123, 45) == orbiscore::SeamFlowAnchorNoise(123, 45));
    CHECK(orbiscore::SeamFlowAnchorNoise(123, 45) != orbiscore::SeamFlowAnchorNoise(124, 45));
}

void testSeamColourBlend()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    CHECK(orbiscore::SeamColourFade(0.0) == 1.0 && orbiscore::SeamColourFade(12.0 * kDeg) == 1.0);
    CHECK(near(orbiscore::SeamColourFade(21.0 * kDeg), 0.5, 1e-9));
    CHECK(near(orbiscore::SeamColourFade(-21.0 * kDeg), 0.5, 1e-9));
    CHECK(orbiscore::SeamColourFade(30.0 * kDeg) == 0.0 &&
          orbiscore::SeamColourFade(-50.0 * kDeg) == 0.0);

    const double band = 5.0 * kDeg;
    auto truth = [](int b, int k) { return 0.08 * std::sin(2.0 * std::numbers::pi * b / B + k); };
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    // Lens 0 at exp(L / 2) of the scene, lens 1 at exp(-L / 2); the scene's
    // level changes across the band and with the channel.
    auto fill = [&](const std::function<double(int, int)> &L) {
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
                c.n = 64;
                c.texture = 20;
                c.zsad = 2;
                for (int k = 0; k < 3; ++k) {
                    const double scene = 60.0 + 10.0 * r + 15.0 * k;
                    c.nColour[k] = 64;
                    c.mean[0][k] = static_cast<float>(scene * std::exp(0.5 * L(b, k)));
                    c.mean[1][k] = static_cast<float>(scene * std::exp(-0.5 * L(b, k)));
                }
            }
    };
    fill(truth);
    for (int b = 0; b < 10; ++b) // a sky clipped in blue
        for (int r = 0; r < R; ++r)
            stats->cell[b][r].nColour[2] = 0;
    const double scatter[R] = {0.3, -0.25, 0.1, -0.15, 0.35, -0.3, 0.2, -0.05, 0.25};
    for (int b = 60; b < 64; ++b) // flare on lens 0: its cells scattered
        for (int r = 0; r < R; ++r)
            for (int k = 0; k < 3; ++k)
                stats->cell[b][r].mean[0][k] *= static_cast<float>(std::exp(scatter[r]));
    float table[B * 3];
    CHECK(orbiscore::MeasureSeamColour(*stats, band, orbiscore::SeamColourTuning{}, table));
    double worst = 0, worstSky = 0, worstFlare = 0;
    for (int b = 0; b < B; ++b)
        for (int k = 0; k < 3; ++k) {
            const double d = std::fabs(table[b * 3 + k] - truth(b, k));
            (b < 10 && k == 2    ? worstSky
             : b >= 60 && b < 64 ? worstFlare
                                 : worst) = std::max(b < 10 && k == 2    ? worstSky
                                                     : b >= 60 && b < 64 ? worstFlare
                                                                         : worst,
                                                     d);
        }
    // The smoothing's own loss on a 128-bin sine, more next to the stretches
    // filled from one side; blue across the 28-degree clipped sky from its
    // two sides; the flare left out and filled from either side.
    CHECK(worst < 0.006);
    CHECK(worstSky < 0.015);
    CHECK(worstFlare < 0.008);

    // Bounded; a frame with nothing usable is no correction.
    fill([](int, int) { return 0.4; });
    CHECK(orbiscore::MeasureSeamColour(*stats, band, orbiscore::SeamColourTuning{}, table));
    CHECK(near(table[50 * 3 + 1], orbiscore::kSeamColourMaxLog, 1e-6));
    for (int b = 0; b < B; ++b)
        for (int r = 0; r < R; ++r)
            stats->cell[b][r].n = 0;
    CHECK(!orbiscore::MeasureSeamColour(*stats, band, orbiscore::SeamColourTuning{}, table));
    CHECK(table[50 * 3 + 1] == 0.0f);

    // The window: a frame's table pools it and the frames in the
    // kSeamColourWindowMs before it, the nearer weighing more -- never the
    // frames after it. Frames 33 ms apart, the lenses 10 % apart in green up
    // to 1000 ms, then 0.
    orbiscore::SeamColourWindow win;
    float t[orbiscore::kSeamDepthBins * 3];
    auto step = [&](int64_t pts) {
        fill([pts](int, int k) { return k == 1 && pts <= 1000 ? 0.1 : 0.0; });
        win.add(pts, *stats, band);
    };
    step(0);
    CHECK(win.solve(0, t) && near(t[20 * 3 + 1], 0.1, 1e-6)); // one frame: its own
    for (int64_t pts = 33; pts <= 2000; pts += 33)
        step(pts);
    CHECK(win.solve(990, t) && near(t[20 * 3 + 1], 0.1, 1e-6));  // later frames don't count
    CHECK(win.solve(2000, t) && near(t[20 * 3 + 1], 0.0, 1e-6)); // all of its window at 0
    // Half a window on: the older half, weighing less.
    CHECK(win.solve(1000 + orbiscore::kSeamColourWindowMs / 2, t));
    CHECK(t[20 * 3 + 1] > 0.015 && t[20 * 3 + 1] < 0.04);
    CHECK(near(t[20 * 3], 0.0, 1e-6));
    win.dropBefore(1500);
    CHECK(!win.solve(1400, t)); // none left up to it
    CHECK(win.solve(2000, t) && near(t[20 * 3 + 1], 0.0, 1e-6));
    // A frame earlier than the last (a seek back) starts afresh.
    fill([](int, int) { return 0.05; });
    win.add(100, *stats, band);
    CHECK(win.solve(100, t) && near(t[20 * 3 + 1], 0.05, 1e-6));
    win.reset();
    CHECK(win.empty() && !win.solve(100, t) && t[20 * 3 + 1] == 0.0f);

    // The rows near the seam circle count most: here the lenses differ by
    // 0.05 there and more towards the band's edges (rim falloff), and the
    // table follows the seam's value, not the band's typical one (0.075 with
    // every row alike).
    fill([](int, int) { return 0.0; });
    for (int b = 0; b < B; ++b)
        for (int r = 0; r < R; ++r) {
            const double e = orbiscore::SeamCutRowE(r, band) / band; // -1..1
            const double L = 0.05 + 0.1 * e * e;
            for (int k = 0; k < 3; ++k) {
                const double scene = 60.0 + 10.0 * r + 15.0 * k;
                stats->cell[b][r].mean[0][k] = static_cast<float>(scene * std::exp(0.5 * L));
                stats->cell[b][r].mean[1][k] = static_cast<float>(scene * std::exp(-0.5 * L));
            }
        }
    CHECK(orbiscore::MeasureSeamColour(*stats, band, orbiscore::SeamColourTuning{}, table));
    CHECK(std::fabs(table[40 * 3 + 1] - 0.05) < 0.01);

    // The CPU stitch: uniform grey lenses, green 10 % apart in the table
    // everywhere. Lens 0 alone (past the band) gets darker in green by
    // exp(-0.05) times the fade, lens 1 brighter; past 30 deg nothing moves.
    orbiscore::Image l0, l1;
    l0.alloc(800, 800);
    l1.alloc(800, 800);
    std::fill(l0.rgb.begin(), l0.rgb.end(), uint8_t(100));
    std::fill(l1.rgb.begin(), l1.rgb.end(), uint8_t(100));
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 800, 800, insta360Params()));
    std::vector<float> green(B * 3, 0.0f);
    for (int b = 0; b < B; ++b)
        green[b * 3 + 1] = 0.1f;
    double L[3];
    st.seamColourLog(st.seamDir(1.0, 3.0 * kDeg), green.data(), L);
    CHECK(near(L[1], 0.1, 1e-6) && L[0] == 0.0);
    st.seamColourLog(st.seamDir(1.0, -21.0 * kDeg), green.data(), L);
    CHECK(near(L[1], 0.05, 1e-6));
    orbiscore::Image plain, matched;
    plain.alloc(256, 128);
    matched.alloc(256, 128);
    st.renderEquirect(l0, l1, plain);
    st.renderEquirect(l0, l1, matched, nullptr, nullptr, nullptr, 0, green.data());
    int checked = 0, wrong = 0;
    const double bandRad = st.gpuParams().bandRad;
    for (int y = 0; y < 128; y += 3)
        for (int x = 0; x < 256; x += 3) {
            const double lat = (0.5 - (y + 0.5) / 128) * std::numbers::pi;
            const double lon = ((x + 0.5) / 256 - 0.5) * 2.0 * std::numbers::pi;
            const orbiscore::Vec3 dir = orbiscore::apply(
                st.outRotation(), orbiscore::Vec3{std::cos(lat) * std::sin(lon), std::sin(lat),
                                                  -std::cos(lat) * std::cos(lon)});
            double e, t;
            int i0, i1;
            st.seamPosition(dir, e, i0, i1, t);
            const size_t o = (static_cast<size_t>(y) * 256 + x) * 3;
            if (plain.rgb[o + 1] == 0)
                continue; // outside both circles
            const int g = matched.rgb[o + 1], g0 = plain.rgb[o + 1];
            if (std::fabs(e) < bandRad + 0.5 * kDeg)
                continue; // blended from both
            const double want =
                g0 * std::exp((e > 0 ? -0.05 : 0.05) * orbiscore::SeamColourFade(e));
            ++checked;
            if (std::abs(g - want) > 0.75 || matched.rgb[o] != plain.rgb[o])
                ++wrong;
        }
    CHECK(checked > 1000 && wrong == 0);

    // The veiling light it takes out: lens 0's (> 0) in the band, half of it
    // half way through the ramp past it, none beyond; none at all leaves the
    // stitch as it was, bit for bit.
    std::vector<float> veil(B * 3, 0.0f);
    orbiscore::Image unveiled;
    unveiled.alloc(256, 128);
    st.renderEquirect(l0, l1, unveiled, nullptr, nullptr, nullptr, 0, nullptr, nullptr,
                      veil.data());
    CHECK(unveiled.rgb == plain.rgb);
    for (int b = 0; b < B; ++b)
        veil[b * 3 + 1] = 0.04f;
    double vl[2][3];
    st.seamVeil(st.seamDir(1.0, 3.0 * kDeg), veil.data(), vl);
    CHECK(near(vl[0][1], 0.04, 1e-6) && vl[1][1] == 0.0 && vl[0][0] == 0.0);
    const double rampRad = orbiscore::kLensColourLocalRampDeg * kDeg;
    st.seamVeil(st.seamDir(1.0, -(bandRad + 0.5 * rampRad)), veil.data(), vl);
    CHECK(near(vl[0][1], 0.02, 1e-6));
    st.seamVeil(st.seamDir(1.0, bandRad + rampRad + 0.1 * kDeg), veil.data(), vl);
    CHECK(vl[0][1] == 0.0);
    orbiscore::Image veiled;
    veiled.alloc(256, 128);
    st.renderEquirect(l0, l1, veiled, nullptr, nullptr, nullptr, 0, nullptr, nullptr, veil.data());
    int darker = 0, moved = 0;
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 256; ++x) {
            const double lat = (0.5 - (y + 0.5) / 128) * std::numbers::pi;
            const double lon = ((x + 0.5) / 256 - 0.5) * 2.0 * std::numbers::pi;
            const orbiscore::Vec3 dir = orbiscore::apply(
                st.outRotation(), orbiscore::Vec3{std::cos(lat) * std::sin(lon), std::sin(lat),
                                                  -std::cos(lat) * std::cos(lon)});
            double e, t;
            int i0, i1;
            st.seamPosition(dir, e, i0, i1, t);
            const size_t o = (static_cast<size_t>(y) * 256 + x) * 3;
            if (plain.rgb[o + 1] == 0)
                continue;
            if (e > 0 && e < bandRad)
                darker += veiled.rgb[o + 1] < plain.rgb[o + 1] - 3;
            if (std::fabs(e) > bandRad + rampRad || veiled.rgb[o] != plain.rgb[o])
                moved += veiled.rgb[o + 1] != plain.rgb[o + 1] || veiled.rgb[o] != plain.rgb[o];
        }
    CHECK(darker > 50 && moved == 0);
}

// The fade from the lenses' difference near the seam after the seam flow
// (SeamFade.h): a brightness step in one lens widens it there and only
// there, a colour ratio the seam colour blend matches doesn't, nor does a
// shift the flow lines up; older frames count less; along the seam it
// spreads and changes smoothly.
void testSeamFade()
{
    orbiscore::SeamFlowGrid g;
    g.cols = 2520;
    g.rows = 78;
    g.stripRad = static_cast<float>(5.5 * kDeg);
    g.reachRad = static_cast<float>(8.0 * kDeg);
    const int C = g.cols, R = g.rows;
    CHECK(orbiscore::SeamFadeRows(g) == 2 * (static_cast<int>(2.0 * (R - 1) / 11.0) / 2) + 1);
    CHECK(orbiscore::SeamFadeRowY(g, orbiscore::SeamFadeRows(g) / 2) ==
          (R - 1) / 2); // the middle one on the seam
    // A textured picture; lens 1 the same, shifted `sx` pixels along the
    // seam, times `gain`, `add` grey levels brighter in columns [a, b).
    auto picture = [&](double x, int y) { // round the seam in whole periods
        const double a = 2.0 * std::numbers::pi * x / C;
        return 128.0 + 50.0 * std::sin(125 * a) * std::cos(y * 0.23) +
               30.0 * std::sin(19 * a + y * 0.11);
    };
    auto strips = [&](double sx, double gain, double add, int a, int b) {
        orbiscore::SeamFlowStrips s;
        s.grid = g;
        for (int i = 0; i < 2; ++i)
            s.grey[i].resize(static_cast<size_t>(C) * R);
        for (int y = 0; y < R; ++y)
            for (int x = 0; x < C; ++x) {
                const size_t k = static_cast<size_t>(y) * C + x;
                s.grey[0][k] = static_cast<uint8_t>(std::clamp(picture(x, y), 1.0, 255.0));
                const double v = gain * picture(x - sx, y) + (x >= a && x < b ? add : 0.0);
                s.grey[1][k] = static_cast<uint8_t>(std::clamp(v, 1.0, 255.0));
            }
        return s;
    };
    auto field = [&](double sx) { // F01 = +sx px, F10 = -sx px
        orbiscore::SeamFlowField f;
        f.grid = g;
        f.v.resize(static_cast<size_t>(C) * R * 4);
        const float d = static_cast<float>(sx * 2.0 * std::numbers::pi / C);
        for (size_t k = 0; k < f.v.size(); k += 4) {
            f.v[k] = -d;
            f.v[k + 1] = 0.0f;
            f.v[k + 2] = d;
            f.v[k + 3] = 0.0f;
        }
        return f;
    };
    const std::vector<float> noColour(orbiscore::kSeamDepthBins * 3, 0.0f);
    auto shares = [&](const orbiscore::SeamFlowStrips &s, const orbiscore::SeamFlowField &f,
                      const float *colour) {
        orbiscore::SeamFadeFrame fr;
        orbiscore::MeasureSeamFadeFrame(s, f, fr);
        std::vector<float> sh;
        orbiscore::SeamFadeShares(fr, colour, sh);
        return sh;
    };

    // Alike: narrow everywhere. A step of 40 levels in one lens over
    // [1000, 1100): the whole band there, narrow away from it.
    std::vector<float> sh = shares(strips(0, 1, 0, 0, 0), field(0), noColour.data());
    CHECK(*std::max_element(sh.begin(), sh.end()) == 0.0f);
    sh = shares(strips(0, 1, 40, 1000, 1100), field(0), noColour.data());
    CHECK(sh[1050] == 1.0f && sh[900] == 0.0f && sh[1200] == 0.0f);

    // Lens 1 20 % brighter everywhere: a difference (~25 levels) unless the
    // seam colour blend's ratio is given, which matches it.
    sh = shares(strips(0, 1.2, 0, 0, 0), field(0), noColour.data());
    CHECK(sh[1500] > 0.3f);
    std::vector<float> ratio(orbiscore::kSeamDepthBins * 3, static_cast<float>(-std::log(1.2)));
    sh = shares(strips(0, 1.2, 0, 0, 0), field(0), ratio.data());
    CHECK(*std::max_element(sh.begin(), sh.end()) < 0.05f);

    // Lens 1 shifted 20 px (a near thing): apart without the flow, alike
    // with it.
    sh = shares(strips(20, 1, 0, 0, 0), field(0), noColour.data());
    CHECK(sh[1500] > 0.5f);
    sh = shares(strips(20, 1, 0, 0, 0), field(20), noColour.data());
    CHECK(*std::max_element(sh.begin(), sh.end()) < 0.05f);

    // The window: the step two frames back counts 0.6 of its own; after
    // more frames without it, gone. Spread and smoothed along the seam: the
    // stretch stays wide inside, falls off over a few degrees round its ends,
    // and nowhere does a column step far from its neighbour.
    orbiscore::SeamFadeWindow w;
    orbiscore::SeamFadeFrame step, alike;
    orbiscore::MeasureSeamFadeFrame(strips(0, 1, 40, 1000, 1100), field(0), step);
    orbiscore::MeasureSeamFadeFrame(strips(0, 1, 0, 0, 0), field(0), alike);
    w.add(step);
    w.add(alike);
    w.add(alike);
    w.solve(noColour.data(), sh);
    CHECK(static_cast<int>(sh.size()) == C);
    CHECK(near(sh[1050], 0.6, 0.01) && sh[1300] == 0.0f);
    for (int x = 0; x < C; ++x)
        CHECK(std::fabs(sh[x] - sh[(x + 1) % C]) < 0.05f);
    CHECK(sh[1000] > 0.4f && sh[970] < sh[985] && sh[985] < sh[1000] && sh[960] < 0.01f);
    for (int k = 0; k < orbiscore::kSeamFlowFrames; ++k)
        w.add(alike);
    w.solve(noColour.data(), sh);
    CHECK(*std::max_element(sh.begin(), sh.end()) == 0.0f);
    w.reset();
    w.solve(noColour.data(), sh);
    CHECK(sh.empty());

    // A stitch with such a fade: narrow where the share is 0, the whole
    // band where it is 1 (seamBlendWeights with the field).
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 3840, 3840, insta360Params()));
    orbiscore::SeamFlowField sf = field(0);
    sf.grid = orbiscore::SeamFlowGridFor(st);
    sf.v.assign(static_cast<size_t>(sf.grid.rows) * sf.grid.cols * 4, 0.0f);
    sf.fade.assign(sf.grid.cols, 0.0f);
    for (int x = sf.grid.cols / 2; x < sf.grid.cols; ++x)
        sf.fade[x] = 1.0f;
    orbiscore::SeamBlend nf;
    orbiscore::SeamVeilFade(noColour.data(), st.gpuParams().bandRad, nf);
    double wn[2], ww[2];
    st.seamBlendWeights(st.seamDir(0.5 * std::numbers::pi, 1.0 * kDeg), &nf, wn, &sf);
    st.seamBlendWeights(st.seamDir(1.5 * std::numbers::pi, 1.0 * kDeg), &nf, ww, &sf);
    CHECK(wn[0] == 1.0 && ww[0] > 0.6 && ww[0] < 0.9);
}

// The new stitcher's fade: narrow on the seam circle, widened to the whole
// band by a stretch's veiling light (as the old stitcher's cut), and the
// weights it gives.
void testSeamVeilFade()
{
    constexpr int B = orbiscore::kSeamDepthBins;
    const double band = 7.5 * kDeg, narrow = orbiscore::kSeamCutFadeDeg * kDeg;
    CHECK(near(orbiscore::SeamFadeRad(0.0, band), narrow, 1e-12));
    CHECK(near(orbiscore::SeamFadeRad(1.0, band), band, 1e-12));
    // Never wider than the band.
    CHECK(near(orbiscore::SeamFadeRad(0.0, 0.5 * kDeg), 0.5 * kDeg, 1e-12));
    CHECK(orbiscore::SeamVeilShare(0.0) == 0.0);
    // Either lens.
    CHECK(near(orbiscore::SeamVeilShare(-0.5 * orbiscore::kLensVeilWide), 0.5, 1e-12));
    CHECK(orbiscore::SeamVeilShare(3.0 * orbiscore::kLensVeilWide) == 1.0);

    // No veil but in bin 10 (lens 0's, green only counts) and bin 11 (lens
    // 1's, half the full-band amount).
    std::vector<float> veil(B * 3, 0.0f);
    veil[10 * 3 + 0] = veil[10 * 3 + 2] = 0.5f;
    veil[10 * 3 + 1] = static_cast<float>(orbiscore::kLensVeilWide);
    veil[11 * 3 + 1] = static_cast<float>(-0.5 * orbiscore::kLensVeilWide);
    orbiscore::SeamBlend f;
    f.cut[3] = 1.0f;
    f.colour[0] = 0.25f;
    orbiscore::SeamVeilFade(veil.data(), band, f);
    for (int b = 0; b < B; ++b)
        CHECK(f.cut[b] == 0.0f);
    CHECK(near(f.fade[0], narrow, 1e-6) && near(f.fade[10], band, 1e-6));
    CHECK(near(f.fade[11], 0.5 * (narrow + band), 1e-6));
    CHECK(f.colour[0] == 0.25f); // the rest untouched

    // The weights on an X5 stitcher without the depth-aware seam: lens 0
    // alone a degree off the seam where there's no veil, both mixed there
    // where the fade takes the whole band, and half and half on the seam.
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 3840, 3840, insta360Params()));
    const double bandX5 = st.gpuParams().bandRad;
    std::vector<float> wide(B * 3, 0.0f);
    for (int b = 0; b < B; ++b)
        wide[b * 3 + 1] = static_cast<float>(orbiscore::kLensVeilWide);
    orbiscore::SeamBlend fn, fw;
    orbiscore::SeamVeilFade(std::vector<float>(B * 3, 0.0f).data(), bandX5, fn);
    orbiscore::SeamVeilFade(wide.data(), bandX5, fw);
    const double phi = 1.234;
    double w[2];
    st.seamBlendWeights(st.seamDir(phi, 1.0 * kDeg), &fn, w);
    CHECK(w[0] == 1.0 && w[1] == 0.0);
    st.seamBlendWeights(st.seamDir(phi, -1.0 * kDeg), &fn, w);
    CHECK(w[0] == 0.0 && w[1] == 1.0);
    st.seamBlendWeights(st.seamDir(phi, 0.0), &fn, w);
    CHECK(near(w[0], 0.5, 1e-9) && near(w[0] + w[1], 1.0, 1e-12));
    st.seamBlendWeights(st.seamDir(phi, 1.0 * kDeg), &fw, w);
    CHECK(w[0] > 0.6 && w[0] < 0.9 && near(w[0] + w[1], 1.0, 1e-12));
}

// The local correction round the seam: a stretch where the lenses differ
// (a low sun's veil in one lens) gets it, the rest of the seam doesn't, nor
// does a stretch with no data of its own; it follows flare frames.
void testLensColourLocal()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 5.0 * kDeg;
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    auto costs = farCosts();
    auto fill = [&](double veil) {
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
                c.n = 64;
                c.texture = 20;
                c.zsad = 2;
                for (int k = 0; k < 3; ++k) // nothing usable there (clipped)
                    c.nColour[k] = b < 20 ? 0.0f : 64.0f;
                for (int k = 0; k < 3; ++k) {
                    c.mean[1][k] = 120;
                    c.mean[0][k] = 120;
                }
                if (b >= 30 && b < 50) // lens 1 veiled: lens 0 darker
                    for (int k = 0; k < 3; ++k)
                        c.mean[0][k] = static_cast<float>(120 * std::exp(-veil));
            }
    };
    fill(0.2);
    orbiscore::SeamWindow w;
    w.configure(0.032, band);
    w.add(1000, *costs, *stats);
    orbiscore::SeamState s;
    w.solve(1000, s);
    const orbiscore::SeamBlend &bl = s.blend;
    CHECK(near(bl.local[40][1], -0.2, 0.01));
    CHECK(near(bl.local[90][1], 0.0, 1e-4));
    CHECK(bl.local[5][1] == 0.0f);        // no data of its own, out of reach: none
    CHECK(near(bl.colour[1], 0.0, 1e-4)); // the whole seam: the rest agrees
    // Over the frames within ~40 ms: with one 10 ms later that has none,
    // about half.
    fill(0.0);
    w.add(1010, *costs, *stats);
    w.solve(1010, s);
    CHECK(bl.local[40][1] < -0.08 && bl.local[40][1] > -0.12);
    // A veil over most of the seam, growing along it (flare towards the
    // sun): the whole-seam residual leaves those frames out, the local
    // correction follows them; where the lenses are further apart than any
    // gain (past bin ~70) it is taken for light lens 1 adds instead.
    for (int b = 20; b < B; ++b)
        for (int r = 0; r < R; ++r)
            for (int k = 0; k < 3; ++k)
                stats->cell[b][r].mean[0][k] =
                    static_cast<float>(120 * std::exp(-0.05 - 0.004 * (b - 20)));
    for (int t = 1043; t < 2000; t += 33)
        w.add(t, *costs, *stats);
    w.solve(1043 + 33 * 28, s);
    CHECK(near(bl.colour[1], 0.0, 1e-4));
    CHECK(near(bl.local[50][1], -0.05 - 0.004 * 30, 0.02) && bl.veil[50][1] == 0.0f);
    CHECK(bl.veil[110][1] < -0.05f && bl.veil[110][0] < -0.05f &&
          std::fabs(bl.local[110][1]) < 0.05);
}

// Veiling light in lens 1 over bins 30..49 (light added, the same at every
// level, in linear light), the lenses 5 % apart in gain everywhere: the
// veil is found where it is and nowhere else, taken out of lens 1, and the
// colour match then sees only the gain. Cells all about as bright can't
// tell a veil from a gain: none.
void testLensVeil()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 5.0 * kDeg;
    const double veil[3] = {0.08, 0.06, 0.04};
    auto enc = [](double lin) { return 255.0 * std::pow(lin, 1.0 / orbiscore::kLensVeilGamma); };
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    auto fill = [&](bool levels) {
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
                c.n = 64;
                c.texture = 20;
                c.zsad = 2;
                const double clean = levels ? 0.03 + 0.07 * ((r + b) % R) : 0.2;
                for (int k = 0; k < 3; ++k) {
                    c.nColour[k] = 64;
                    c.mean[0][k] = static_cast<float>(1.05 * enc(clean));
                    c.mean[1][k] =
                        static_cast<float>(enc(clean + (b >= 30 && b < 50 ? veil[k] : 0.0)));
                }
            }
    };
    fill(true);
    std::vector<float> v(B * 3);
    orbiscore::LensVeilPerBin(*stats, v.data());
    for (int k = 0; k < 3; ++k) {
        CHECK(near(v[40 * 3 + k], -veil[k], 0.01) && near(v[35 * 3 + k], -veil[k], 0.01));
        CHECK(v[90 * 3 + k] == 0.0f && v[10 * 3 + k] == 0.0f);
    }
    const orbiscore::SeamState s = solveOne(*stats, band);
    const orbiscore::SeamBlend &bl = s.blend;
    CHECK(near(bl.veil[40][1], -veil[1], 0.01) && bl.veil[90][1] == 0.0f);
    CHECK(near(bl.colour[1], std::log(1.05), 0.01));
    CHECK(std::fabs(bl.local[40][1]) < 0.02 && std::fabs(bl.local[90][1]) < 0.01);

    // The new stitcher's seam colour blend finds it the same way and matches
    // the colour with it taken out: the 5 % gain alone, there as elsewhere.
    // The veil is held kSeamVeilWindowMs: a frame 100 ms on without one has
    // none.
    orbiscore::SeamColourWindow win;
    win.add(0, *stats, band);
    std::vector<float> table(B * 3), wv(B * 3);
    CHECK(win.solve(0, table.data(), wv.data()));
    for (int k = 0; k < 3; ++k)
        CHECK(near(wv[40 * 3 + k], v[40 * 3 + k], 1e-6) && wv[90 * 3 + k] == 0.0f);
    CHECK(near(table[40 * 3 + 1], std::log(1.05), 0.01) &&
          near(table[90 * 3 + 1], std::log(1.05), 0.01));
    for (int b = 0; b < B; ++b)
        for (int r = 0; r < R; ++r)
            for (int k = 0; k < 3; ++k)
                stats->cell[b][r].mean[1][k] = stats->cell[b][r].mean[0][k] / 1.05f;
    win.add(100, *stats, band);
    CHECK(win.solve(100, table.data(), wv.data()) && wv[40 * 3 + 1] == 0.0f);

    // One level everywhere, lens 1 brighter there: a gain, not a veil.
    fill(false);
    orbiscore::LensVeilPerBin(*stats, v.data());
    CHECK(v[40 * 3 + 1] == 0.0f);
}

// A channel clipped in a stretch (a bright sky's blue) leaves the others
// usable there: red is matched where only blue is clipped; blue isn't
// given the neighbouring stretches' correction.
void testLensColourClippedChannel()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 5.0 * kDeg;
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    for (int b = 0; b < B; ++b)
        for (int r = 0; r < R; ++r) {
            orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
            c.n = 64;
            c.texture = 20;
            c.zsad = 2;
            const bool sky = b >= 100;
            for (int k = 0; k < 3; ++k) {
                c.nColour[k] = sky && k == 2 ? 0.0f : 64.0f;
                c.mean[1][k] = 120;
                c.mean[0][k] =
                    sky && k != 2 ? 132.0f : (b >= 90 && b < 100 && k == 2 ? 150.0f : 120.0f);
            }
        }
    const orbiscore::SeamState s = solveOne(*stats, band);
    const orbiscore::SeamBlend &bl = s.blend;
    CHECK(near(bl.local[110][0], std::log(1.1), 0.01));
    CHECK(near(bl.local[95][2], std::log(1.25), 0.01));
    CHECK(bl.local[110][2] == 0.0f);
}

// The local correction is measured where the lenses meet: a sky the seam
// cuts through agrees, the trees further across the band differ (a small
// offset in their shadows); matched on the trees, the sky would split.
void testLensColourWhereTheyMeet()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 6.0 * kDeg;
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    for (int b = 0; b < B; ++b)
        for (int r = 0; r < R; ++r) {
            orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
            c.n = 64;
            c.texture = 20;
            c.zsad = 2;
            for (int k = 0; k < 3; ++k) {
                c.nColour[k] = 64;
                c.mean[1][k] = 150;
                c.mean[0][k] = r <= 2 ? 150.0f : static_cast<float>(150 * 1.1);
            }
        }
    const double rowStep = 2.0 * orbiscore::SeamCutRowMax(band) / (R - 1);
    std::vector<float> meet(B, static_cast<float>(orbiscore::SeamCutRowE(0, band)));
    std::vector<float> reach(B, static_cast<float>(rowStep));
    std::vector<float> v(B * 3), w(B * 3);
    const double none[3] = {0, 0, 0};
    orbiscore::LensColourPerBin(*stats, band, orbiscore::LensColour{}, none, meet.data(),
                                reach.data(), v.data(), w.data());
    CHECK(std::fabs(v[10 * 3 + 1]) < 0.005 && w[10 * 3 + 1] > 64);
    orbiscore::LensColourPerBin(*stats, band, orbiscore::LensColour{}, none, nullptr, nullptr,
                                v.data(), w.data());
    CHECK(near(v[10 * 3 + 1], std::log(1.1), 0.005));
}

// FitLensColour on synthetic statistics: a known constant and slope across
// the band, with frames of flare mixed in, clipped and disagreeing cells.
void testFitLensColour()
{
    constexpr int B = orbiscore::kSeamDepthBins, R = orbiscore::kSeamCutRows;
    const double band = 7.5 * kDeg;
    const double a[3] = {0.02, -0.01, -0.06}, slope[3] = {0.004, 0.0, -0.008}; // per degree
    std::vector<std::unique_ptr<orbiscore::SeamCutStats>> frames;
    for (int f = 0; f < 24; ++f) {
        auto s = std::make_unique<orbiscore::SeamCutStats>();
        const bool flare = f % 6 == 2; // 4 of 24
        for (int b = 0; b < B; ++b)
            for (int r = 0; r < R; ++r) {
                orbiscore::SeamCutStats::Cell &c = s->cell[b][r];
                c.n = 64;
                for (float &n : c.nColour)
                    n = 64;
                c.texture = 20;
                c.zsad = (b * 7 + r + f) % 23 == 0 ? 30.0f : 4.0f; // some disagree
                const double e = orbiscore::SeamCutRowE(r, band) / kDeg;
                // Scene colour varies by bin and frame; a little noise per cell.
                const double base = 60.0 + 100.0 * ((b * 13 + f * 5) % 17) / 17.0;
                for (int k = 0; k < 3; ++k) {
                    const double noise =
                        0.01 * (((b * 31 + r * 17 + k * 7 + f * 3) % 11) - 5) / 5.0;
                    double L = a[k] + slope[k] * e + noise;
                    if (flare && b < 80)
                        L -= 0.1 +
                             0.03 * (b % 10); // the up lens's veil, uneven, on most of the seam
                    if (c.zsad > 10)
                        L += 0.4; // what disagrees is off too, and must not count
                    c.mean[1][k] = static_cast<float>(base);
                    c.mean[0][k] = static_cast<float>(base * std::exp(L));
                }
                if ((b + r) % 19 == 0) // clipped in lens 0
                    c.mean[0][1] = 245.0f;
            }
        frames.push_back(std::move(s));
    }
    std::vector<const orbiscore::SeamCutStats *> ptrs;
    for (const auto &s : frames)
        ptrs.push_back(s.get());
    const orbiscore::LensColourFit r = orbiscore::FitLensColour(ptrs, band);
    std::printf("lens colour: %s\n", r.message.c_str());
    CHECK(r.ok && r.frames == 20 && r.flareFrames == 4);
    for (int k = 0; k < 3; ++k)
        CHECK(near(r.colour.logRatio[k], a[k], 0.004) && near(r.colour.slope[k], slope[k], 0.0005));
    CHECK(r.colour.spread < 0.2);

    // The residual of an ordinary frame against it is ~0; a flare frame's
    // isn't taken.
    double res[3];
    CHECK(orbiscore::LensColourResidual(*frames[0], band, r.colour, res));
    for (int k = 0; k < 3; ++k)
        CHECK(near(res[k], 0.0, 0.006));
    CHECK(!orbiscore::LensColourResidual(*frames[2], band, r.colour, res));

    // A difference on one side of the seam in every frame (3 of the 8
    // stretches) doesn't move the clip's value.
    for (const auto &s : frames)
        for (int b = 0; b < 48; ++b)
            for (int r = 0; r < R; ++r)
                for (int k = 0; k < 3; ++k)
                    s->cell[b][r].mean[0][k] *= 0.85f;
    ptrs.clear();
    for (const auto &s : frames)
        ptrs.push_back(s.get());
    const orbiscore::LensColourFit sided = orbiscore::FitLensColour(ptrs, band);
    std::printf("lens colour, one side darker: %s\n", sided.message.c_str());
    CHECK(sided.ok);
    for (int k = 0; k < 3; ++k)
        CHECK(near(sided.colour.logRatio[k], a[k], 0.004));

    // Blue clipped over half the seam: red and green still from all of it,
    // blue from the rest.
    for (const auto &st : frames)
        for (int b = 0; b < 64; ++b)
            for (int r = 0; r < R; ++r)
                st->cell[b][r].nColour[2] = 0;
    const orbiscore::LensColourFit clipped = orbiscore::FitLensColour(ptrs, band);
    std::printf("lens colour, blue clipped on half the seam: %s\n", clipped.message.c_str());
    CHECK(clipped.ok && clipped.cells == sided.cells);
    for (int k = 0; k < 3; ++k)
        CHECK(near(clipped.colour.logRatio[k], a[k], 0.006) &&
              near(clipped.colour.slope[k], slope[k], 0.001));

    // Too few frames: no fit.
    ptrs.resize(2);
    CHECK(!orbiscore::FitLensColour(ptrs, band).ok);
}

// The cut statistics on synthetic lens pictures: the lenses agree on far
// content; on content 0.33 m away only once the depth table says so.
void testSeamCutStats()
{
    const orbiscore::CameraCalibration cal = x5Calibration();
    constexpr int kSize = 1536;
    orbiscore::StitchParams p = insta360Params();
    p.depthSeam = true;
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(cal, kSize, kSize, p));
    const double nearQ = 3.0;
    const orbiscore::Image l0 = seamLensPicture(st, 0, kSize, 1, 140.0, 220.0, nearQ);
    const orbiscore::Image l1 = seamLensPicture(st, 1, kSize, 1, 140.0, 220.0, nearQ);
    // Bins whose patch lies wholly inside / outside the near stretch, by
    // lens 0's azimuth (seamLensPicture's) at the patch centre.
    const orbiscore::Mat3 &w2l = st.lensProjection(0).worldToLens;
    auto nearBin = [&](int b, int r) {
        double phi, e, lo = 400, hi = -400;
        for (int s : {0, orbiscore::kSeamCutPatchAz - 1}) {
            orbiscore::SeamCutSample(b, r, s, st.gpuParams().bandRad, phi, e);
            const orbiscore::Vec3 d = orbiscore::apply(w2l, st.seamDir(phi, e));
            double a = std::atan2(d.y, d.x) / kDeg;
            if (a < 0)
                a += 360;
            lo = std::min(lo, a), hi = std::max(hi, a);
        }
        return hi - lo > 180 ? 0 : (lo > 142 && hi < 218) ? 1 : (hi < 138 || lo > 222) ? -1 : 0;
    };
    auto disagreement = [&](const float *table, int want) {
        auto stats = std::make_unique<orbiscore::SeamCutStats>();
        orbiscore::MeasureSeamCutStats(st, l0, l1, table, *stats);
        double sum = 0;
        int n = 0;
        for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
            for (int r = 0; r < orbiscore::kSeamCutRows; ++r) {
                const orbiscore::SeamCutStats::Cell &c = stats->cell[b][r];
                if (nearBin(b, r) != want || c.n < 32)
                    continue;
                sum += c.zsad / (c.texture + 4.0);
                ++n;
            }
        CHECK(n > 50);
        return sum / std::max(n, 1);
    };
    float far[orbiscore::kSeamDepthBins] = {}, depth[orbiscore::kSeamDepthBins];
    for (int b = 0; b < orbiscore::kSeamDepthBins; ++b)
        depth[b] = nearBin(b, orbiscore::kSeamCutRows / 2) >= 0 ? static_cast<float>(nearQ) : 0.0f;
    const double farAtFar = disagreement(far, -1), nearAtFar = disagreement(far, 1);
    const double nearAtDepth = disagreement(depth, 1);
    std::printf(
        "seam cut: disagreement far %.3f, near with the far table %.3f, with its depth %.3f\n",
        farAtFar, nearAtFar, nearAtDepth);
    CHECK(farAtFar < 0.2 && nearAtDepth < 0.2);
    CHECK(nearAtFar > 0.5);

    // Lens 1 a fifth darker: the lens colour fit finds it from the lens
    // pictures, and the stitched colours of the two lenses then meet.
    orbiscore::Image dark = l1;
    for (auto &v : dark.rgb)
        v = static_cast<uint8_t>(std::lround(v * 0.8));
    auto stats = std::make_unique<orbiscore::SeamCutStats>();
    orbiscore::MeasureSeamCutStats(st, l0, dark, depth, *stats);
    const std::vector<const orbiscore::SeamCutStats *> three(3, stats.get());
    const orbiscore::LensColourFit fit = orbiscore::FitLensColour(three, st.gpuParams().bandRad);
    std::printf("seam cut: lens colour %s\n", fit.message.c_str());
    CHECK(fit.ok);
    for (int k = 0; k < 3; ++k)
        CHECK(near(std::exp(fit.colour.logRatio[k]), 1.25, 0.02) &&
              std::fabs(fit.colour.slope[k]) < 0.002);
}

void testBlurQuads()
{
    auto dirOf = [](double lonDeg, double latDeg, float out[3]) {
        const double lon = lonDeg * std::numbers::pi / 180.0;
        const double lat = latDeg * std::numbers::pi / 180.0;
        out[0] = static_cast<float>(std::cos(lat) * std::sin(lon));
        out[1] = static_cast<float>(std::sin(lat));
        out[2] = static_cast<float>(-std::cos(lat) * std::cos(lon));
    };
    // A plate-sized (2 x 0.5 deg) quad, a bit to the right and down, slightly
    // skewed: TL, TR, BR, BL.
    orbiscore::BlurQuad q;
    dirOf(30.0, -10.0, q.corner[0]);
    dirOf(32.0, -10.1, q.corner[1]);
    dirOf(32.1, -10.6, q.corner[2]);
    dirOf(30.0, -10.5, q.corner[3]);
    orbiscore::BlurQuadFrame f;
    CHECK(orbiscore::prepareBlurQuad(q, f));
    // ~4:1 -> kBlurCellsShort cells on the short side, ~4x that along the long one.
    CHECK(f.cells[1] == orbiscore::kBlurCellsShort);
    CHECK(f.cells[0] >= 3.6 * orbiscore::kBlurCellsShort &&
          f.cells[0] <= 4.4 * orbiscore::kBlurCellsShort);

    const double st[][2] = {{0.5, 0.5}, {0.1, 0.9}, {0.95, 0.02}, {0.3, 0.7}};
    for (const auto &p : st) {
        double d[3], s = -1, t = -1;
        orbiscore::blurQuadDir(f, p[0], p[1], d);
        CHECK(orbiscore::blurQuadST(f, d, s, t));
        CHECK(near(s, p[0], 1e-5) && near(t, p[1], 1e-5));
    }
    // The corners map to the unit square's corners.
    const double cst[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int k = 0; k < 4; ++k) {
        double d[3];
        orbiscore::blurQuadDir(f, cst[k][0], cst[k][1], d);
        CHECK(near(d[0], q.corner[k][0], 1e-6) && near(d[1], q.corner[k][1], 1e-6) &&
              near(d[2], q.corner[k][2], 1e-6));
    }
    // Outside: beside it, and the antipode.
    float out[3];
    double s, t;
    dirOf(29.0, -10.2, out);
    const double od[3] = {out[0], out[1], out[2]};
    CHECK(!orbiscore::blurQuadST(f, od, s, t));
    const double anti[3] = {-f.c[0], -f.c[1], -f.c[2]};
    CHECK(!orbiscore::blurQuadST(f, anti, s, t));
    // Feather: full inside, zero on the edge.
    CHECK(near(orbiscore::blurQuadWeight(0.5, 0.5), 1.0, 1e-12));
    CHECK(near(orbiscore::blurQuadWeight(0.0, 0.5), 0.0, 1e-12));
    // Every tap of a cell lies in that cell.
    const int ns = static_cast<int>(f.cells[0]);
    CHECK(orbiscore::blurCellCount(f) == ns * static_cast<int>(f.cells[1]));
    CHECK(orbiscore::blurCellCount(f) <= orbiscore::kBlurCellsPerQuad);
    const int probe = 3 * ns + 11; // cell (11, 3)
    for (int i = 0; i < orbiscore::kBlurCellTaps; ++i)
        for (int j = 0; j < orbiscore::kBlurCellTaps; ++j) {
            double d[3], ts, tt;
            orbiscore::blurCellTapDir(f, probe, i, j, d);
            CHECK(orbiscore::blurQuadST(f, d, ts, tt));
            CHECK(std::floor(ts * f.cells[0]) == 11.0);
            CHECK(std::floor(tt * f.cells[1]) == 3.0);
        }
    // The mix: a cell centre takes that cell alone; the weights sum to 1
    // and change smoothly (no jump at a cell's edge); past the outer
    // centres the nearest cells repeat.
    {
        int cell[4];
        double w[4];
        orbiscore::blurCellMix(f, 11.5 / f.cells[0], 3.5 / f.cells[1], cell, w);
        CHECK(cell[0] == probe && near(w[0], 1.0, 1e-9));
        auto at = [&](double s, double t, int want) {
            orbiscore::blurCellMix(f, s, t, cell, w);
            double sum = 0.0, got = 0.0;
            for (int n = 0; n < 4; ++n) {
                sum += w[n];
                if (cell[n] == want)
                    got += w[n];
            }
            CHECK(near(sum, 1.0, 1e-12));
            return got;
        };
        const double edge = 12.0 / f.cells[0], tm = 3.5 / f.cells[1];
        CHECK(near(at(edge - 1e-7, tm, probe), at(edge + 1e-7, tm, probe), 1e-5));
        CHECK(near(at(edge, tm, probe), 0.5, 1e-6));
        CHECK(near(at(0.0, 0.0, 0), 1.0, 1e-12));
        CHECK(near(at(1.0, 1.0, orbiscore::blurCellCount(f) - 1), 1.0, 1e-12));
    }
    // Degenerate: all corners the same.
    orbiscore::BlurQuad z;
    for (auto &c : z.corner)
        dirOf(10.0, 0.0, c);
    CHECK(!orbiscore::prepareBlurQuad(z, f));
}

// A frame's regions past the 64 the stitch once held: prepareBlurQuads takes
// kMaxBlurQuads and refuses one more, and the CPU stitch blurs the 200th as
// it does the first -- the last region changes the picture exactly as it
// does on its own.
void testManyBlurQuads()
{
    // Region k of a grid round the sphere: 3 x 1.5 deg, 20 to a row of 18 deg
    // apart, rows 10 deg apart from -60 deg up, none touching another.
    auto quadAt = [](int k) {
        auto dirOf = [](double lonDeg, double latDeg, float out[3]) {
            const double lon = lonDeg * std::numbers::pi / 180.0;
            const double lat = latDeg * std::numbers::pi / 180.0;
            out[0] = static_cast<float>(std::cos(lat) * std::sin(lon));
            out[1] = static_cast<float>(std::sin(lat));
            out[2] = static_cast<float>(-std::cos(lat) * std::cos(lon));
        };
        const double lon = -171.0 + 18.0 * (k % 20), lat = -60.0 + 10.0 * (k / 20);
        orbiscore::BlurQuad q;
        dirOf(lon, lat, q.corner[0]);
        dirOf(lon + 3.0, lat, q.corner[1]);
        dirOf(lon + 3.0, lat - 1.5, q.corner[2]);
        dirOf(lon, lat - 1.5, q.corner[3]);
        return q;
    };
    std::vector<orbiscore::BlurQuad> quads;
    for (int k = 0; k < orbiscore::kMaxBlurQuads; ++k)
        quads.push_back(quadAt(k));
    std::vector<orbiscore::BlurQuadFrame> prepared;
    CHECK(orbiscore::prepareBlurQuads(quads, prepared));
    CHECK(prepared.size() == quads.size());
    // A degenerate one covers nothing: it doesn't count.
    orbiscore::BlurQuad z;
    for (auto &c : z.corner)
        c[0] = 1.0f;
    quads.push_back(z);
    CHECK(orbiscore::prepareBlurQuads(quads, prepared));
    CHECK(prepared.size() == static_cast<size_t>(orbiscore::kMaxBlurQuads));
    quads.back() = quadAt(orbiscore::kMaxBlurQuads);
    CHECK(!orbiscore::prepareBlurQuads(quads, prepared));
    CHECK(prepared.size() == static_cast<size_t>(orbiscore::kMaxBlurQuads) + 1);

    // The CPU stitch with 200: what the last adds is what it does alone.
    constexpr int kMany = 200;
    orbiscore::Image l0, l1;
    l0.alloc(800, 800);
    l1.alloc(800, 800);
    for (int y = 0; y < 800; ++y)
        for (int x = 0; x < 800; ++x)
            for (int c = 0; c < 3; ++c) {
                const size_t i = (static_cast<size_t>(y) * 800 + x) * 3 + c;
                l0.rgb[i] = static_cast<uint8_t>((x * 37 + y * 13 + c * 40) & 255);
                l1.rgb[i] = static_cast<uint8_t>((x * 29 + y * 41 + c * 70) & 255);
            }
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 800, 800, insta360Params()));
    auto render = [&](int from, int to) {
        std::vector<orbiscore::BlurQuad> qs;
        for (int k = from; k < to; ++k)
            qs.push_back(quadAt(k));
        std::vector<orbiscore::BlurQuadFrame> f;
        CHECK(orbiscore::prepareBlurQuads(qs, f));
        orbiscore::Image eq;
        eq.alloc(1024, 512);
        st.renderEquirect(l0, l1, eq, nullptr, nullptr, f.data(), static_cast<int>(f.size()));
        return eq;
    };
    const orbiscore::Image plain = render(0, 0), last = render(kMany - 1, kMany);
    const orbiscore::Image most = render(0, kMany - 1), all = render(0, kMany);
    size_t byLast = 0, mismatched = 0;
    for (size_t i = 0; i < plain.rgb.size(); ++i) {
        const bool alone = last.rgb[i] != plain.rgb[i];
        byLast += alone;
        if (alone != (all.rgb[i] != most.rgb[i]) || (alone && all.rgb[i] != last.rgb[i]))
            ++mismatched;
    }
    CHECK(byLast > 50);
    CHECK(mismatched == 0);
}

// Overlapping regions: region A's fading edge runs across region B's
// interior. There the picture is fully blurred whichever comes first -- A's
// low weight doesn't let the picture through B (BlurQuads.h).
void testOverlappingBlurQuads()
{
    auto dirOf = [](double lonDeg, double latDeg, float out[3]) {
        const double lon = lonDeg * std::numbers::pi / 180.0;
        const double lat = latDeg * std::numbers::pi / 180.0;
        out[0] = static_cast<float>(std::cos(lat) * std::sin(lon));
        out[1] = static_cast<float>(std::sin(lat));
        out[2] = static_cast<float>(-std::cos(lat) * std::cos(lon));
    };
    auto quad = [&](double lon0, double lon1, double lat0, double lat1) {
        orbiscore::BlurQuad q;
        dirOf(lon0, lat0, q.corner[0]);
        dirOf(lon1, lat0, q.corner[1]);
        dirOf(lon1, lat1, q.corner[2]);
        dirOf(lon0, lat1, q.corner[3]);
        return q;
    };
    // A's right-hand feather (~lon 16.8 .. 20) lies inside B's interior.
    const orbiscore::BlurQuad a = quad(-20.0, 20.0, 10.0, -10.0), b = quad(14.0, 40.0, 5.0, -5.0);
    // A 2 px checker: every cell's mean is the same grey, so a blurred pixel
    // is that grey whichever regions' colours make it.
    orbiscore::Image l0, l1;
    for (orbiscore::Image *im : {&l0, &l1}) {
        im->alloc(800, 800);
        for (int y = 0; y < 800; ++y)
            for (int x = 0; x < 800; ++x)
                for (int c = 0; c < 3; ++c)
                    im->rgb[(static_cast<size_t>(y) * 800 + x) * 3 + c] =
                        ((x / 2 + y / 2) & 1) ? 220 : 40;
    }
    orbiscore::FisheyeStitcher st;
    CHECK(st.configure(x5Calibration(), 800, 800, insta360Params()));
    constexpr int W = 1024, H = 512;
    auto render = [&](const std::vector<orbiscore::BlurQuad> &qs) {
        std::vector<orbiscore::BlurQuadFrame> f;
        CHECK(orbiscore::prepareBlurQuads(qs, f));
        orbiscore::Image eq;
        eq.alloc(W, H);
        st.renderEquirect(l0, l1, eq, nullptr, nullptr, f.data(), static_cast<int>(f.size()));
        return eq;
    };
    std::vector<orbiscore::BlurQuadFrame> fa, fb;
    CHECK(orbiscore::prepareBlurQuads({a}, fa) && orbiscore::prepareBlurQuads({b}, fb));
    const orbiscore::Image plain = render({}), onlyB = render({b});
    const orbiscore::Image ab = render({a, b}), ba = render({b, a});
    // Each region's weight at pixel (x, y), 0 outside it.
    auto weight = [&](const orbiscore::BlurQuadFrame &f, int x, int y) {
        const double lat = (0.5 - (y + 0.5) / H) * std::numbers::pi;
        const double lon = ((x + 0.5) / W - 0.5) * 2.0 * std::numbers::pi;
        const double d[3] = {std::cos(lat) * std::sin(lon), std::sin(lat),
                             -std::cos(lat) * std::cos(lon)};
        double s, t;
        return orbiscore::blurQuadST(f, d, s, t) ? orbiscore::blurQuadWeight(s, t) : 0.0;
    };
    const orbiscore::Image onlyA = render({a});
    // Pixels in A's fading edge and B's interior: off B's own blur, and how
    // much of the plain picture's detail is left (its distance from the grey).
    // Pixels in one region only: as that region renders alone.
    size_t n = 0, lone = 0, loneOff = 0;
    double offAb = 0, offBa = 0, detailPlain = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const double wa = weight(fa[0], x, y), wb = weight(fb[0], x, y);
            const size_t i = (static_cast<size_t>(y) * W + x) * 3;
            if ((wa > 0.0) != (wb > 0.0)) {
                ++lone;
                const orbiscore::Image &alone = wa > 0.0 ? onlyA : onlyB;
                for (int c = 0; c < 3; ++c)
                    loneOff +=
                        ab.rgb[i + c] != alone.rgb[i + c] || ba.rgb[i + c] != alone.rgb[i + c];
            }
            if (wb < 1.0 || wa <= 0.0 || wa > 0.5)
                continue;
            ++n;
            for (int c = 0; c < 3; ++c) {
                offAb += std::abs(int(ab.rgb[i + c]) - int(onlyB.rgb[i + c]));
                offBa += std::abs(int(ba.rgb[i + c]) - int(onlyB.rgb[i + c]));
                detailPlain += std::abs(int(plain.rgb[i + c]) - int(onlyB.rgb[i + c]));
            }
        }
    const double k = n ? 1.0 / (3.0 * n) : 0.0;
    std::printf("overlapping blur: %zu px, off B's blur by %.2f (A first) / %.2f (B first), "
                "plain picture %.1f; %zu px in one region, %zu values off it alone\n",
                n, offAb * k, offBa * k, detailPlain * k, lone, loneOff);
    CHECK(n > 50);
    CHECK(detailPlain * k > 30.0); // the picture there has detail to hide
    CHECK(offAb * k < 3.0);
    CHECK(offBa * k < 3.0);
    CHECK(lone > 1000);
    CHECK(loneOff == 0);
}

// A file that ends in a minimal Insta360 trailer holding one record:
// `payload` with id `id`, right before the 78-byte footer (sequential layout).
std::string writeTrailerFile(const char *name, uint16_t id, const std::vector<uint8_t> &payload)
{
    auto put32 = [](uint8_t *p, uint32_t v) {
        for (int i = 0; i < 4; ++i)
            p[i] = uint8_t(v >> (8 * i));
    };
    std::vector<uint8_t> footer(78, 0);
    footer[0] = uint8_t(id);
    footer[1] = uint8_t(id >> 8);
    put32(&footer[2], uint32_t(payload.size()));
    put32(&footer[38], uint32_t(payload.size() + footer.size()));
    std::memcpy(&footer[78 - 32], "8db42d694ccc418790edff439fe026bf", 32);
    const std::string path = (std::filesystem::temp_directory_path() / name).string();
    std::ofstream f(path, std::ios::binary);
    const std::vector<uint8_t> video(64, 0x11); // stands in for the MP4 boxes
    f.write(reinterpret_cast<const char *>(video.data()), std::streamsize(video.size()));
    f.write(reinterpret_cast<const char *>(payload.data()), std::streamsize(payload.size()));
    f.write(reinterpret_cast<const char *>(footer.data()), std::streamsize(footer.size()));
    return path;
}

void testTrailerThumbnail()
{
    // The X5's layout, shrunk: 40-byte header, then an 8x4 NV12 picture.
    const int w = 8, h = 4;
    std::vector<uint8_t> rec(40 + w * h * 3 / 2);
    auto put32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i)
            rec[at + i] = uint8_t(v >> (8 * i));
    };
    put32(0, 1);
    put32(4, uint32_t(rec.size()));
    put32(8, 1);
    put32(16, w);
    put32(20, h);
    for (size_t i = 40; i < rec.size(); ++i)
        rec[i] = uint8_t(i);

    const std::string ok = writeTrailerFile("insv_test_thumb.insv", 0x200, rec);
    const auto thumb = orbiscore::ReadInsvThumbnail(ok);
    CHECK(thumb.has_value());
    if (thumb) {
        CHECK(thumb->width == w && thumb->height == h);
        CHECK(thumb->nv12.size() == size_t(w * h * 3 / 2));
        CHECK(!thumb->nv12.empty() && thumb->nv12.front() == 40 &&
              thumb->nv12.back() == uint8_t(rec.size() - 1));
        CHECK(!thumb->flat);
        CHECK(thumb->coding.matrix == orbiscore::YcbcrMatrix::Bt601 && !thumb->coding.fullRange);
    }
    std::filesystem::remove(ok);

    // The Antigravity A1's layout, shrunk: a 64-byte header, then a flat
    // 6x4 view in rows 8 bytes apart; the padding is left out.
    {
        const int aw = 6, ah = 4, stride = 8;
        std::vector<uint8_t> a1(64 + stride * ah * 3 / 2, 0xee);
        auto put = [&](size_t at, uint32_t v) {
            for (int i = 0; i < 4; ++i)
                a1[at + i] = uint8_t(v >> (8 * i));
        };
        std::fill(a1.begin(), a1.begin() + 64, 0);
        put(4, 64);
        put(8, uint32_t(stride * ah * 3 / 2));
        put(24, aw);
        put(28, ah);
        put(32, stride);
        for (int row = 0; row < ah * 3 / 2; ++row)
            for (int x = 0; x < aw; ++x)
                a1[size_t(64 + row * stride + x)] = uint8_t(row * 10 + x);
        const std::string path = writeTrailerFile("insv_test_thumb_a1.insv", 0x200, a1);
        const auto t = orbiscore::ReadInsvThumbnail(path);
        CHECK(t.has_value());
        if (t) {
            CHECK(t->width == aw && t->height == ah && t->flat);
            CHECK(t->coding.matrix == orbiscore::YcbcrMatrix::Bt709 && t->coding.fullRange);
            CHECK(t->nv12.size() == size_t(aw * ah * 3 / 2));
            bool rows = t->nv12.size() == size_t(aw * ah * 3 / 2);
            for (int row = 0; rows && row < ah * 3 / 2; ++row)
                for (int x = 0; x < aw; ++x)
                    rows = rows && t->nv12[size_t(row * aw + x)] == uint8_t(row * 10 + x);
            CHECK(rows);
        }
        std::filesystem::remove(path);

        // A picture size that doesn't match the rows: nothing.
        put(8, uint32_t(stride * ah * 3 / 2 - 1));
        const std::string bad = writeTrailerFile("insv_test_thumb_a1_bad.insv", 0x200, a1);
        CHECK(!orbiscore::ReadInsvThumbnail(bad).has_value());
        std::filesystem::remove(bad);
    }

    // A size that doesn't match the header (another model's JPEG), no 0x200
    // record, no trailer at all: nothing.
    rec.pop_back();
    const std::string bad = writeTrailerFile("insv_test_thumb_bad.insv", 0x200, rec);
    CHECK(!orbiscore::ReadInsvThumbnail(bad).has_value());
    std::filesystem::remove(bad);
    const std::string other = writeTrailerFile("insv_test_thumb_other.insv", 0x400, rec);
    CHECK(!orbiscore::ReadInsvThumbnail(other).has_value());
    std::filesystem::remove(other);
    CHECK(!orbiscore::ReadInsvThumbnail("/nonexistent/clip.insv").has_value());
}

// --- a whole X5-shaped trailer, built record by record ---------------------

// The extended (MEI) calibration string's shape: "2_" then >= 55 numbers.
std::string extendedCalibrationString()
{
    std::string s = "2";
    for (int i = 0; i < 60; ++i)
        s += "_" + std::to_string(i % 7) + "." + std::to_string(i);
    return s;
}

// A file the way the X5 writes one: MP4 boxes (`ftyp`, `moov`), then the
// `inst` trailer to EOF with its offsets table (testtrailer::insvTrailer).
std::string writeX5Trailer(const char *name, const std::vector<TrailerRecord> &records)
{
    auto box = [](const char *type, size_t payloadBytes) {
        Bytes h;
        const uint32_t size = uint32_t(8 + payloadBytes);
        h.u8(uint8_t(size >> 24)).u8(uint8_t(size >> 16)).u8(uint8_t(size >> 8)).u8(uint8_t(size));
        h.str(type).raw(std::vector<uint8_t>(payloadBytes, 0x22));
        return h.b;
    };
    const std::string path = (std::filesystem::temp_directory_path() / name).string();
    std::ofstream f(path, std::ios::binary);
    for (const auto &part : {box("ftyp", 16), box("moov", 40), insvTrailer(records, true)})
        f.write(reinterpret_cast<const char *>(part.data()), std::streamsize(part.size()));
    return path;
}

// Record 0x101: the maker-notes strings first (tag, 1-byte length -- what
// ParseMakerNotes reads), then the protobuf fields timing and IMU scaling use,
// the colour profile (22; the raw-gyro one is filmed in I-Log, the other has
// none), the extended calibration (field 111) and the lens-profile table (145).
std::vector<uint8_t> metadataRecord(bool rawGyro)
{
    Bytes m;
    m.pbString(1, "IAHEA2500000001").pbString(2, "Insta360 X5").pbString(3, "v1.5.6_build1");
    m.pbString(5, "2_1.0_2.0_3.0");
    m.pbVarint(7, 20250904193105ull);
    if (rawGyro) {
        m.pbString(22, "I_Log");
        Bytes crop; // window_crop_info: src 5376², dst 5312²
        crop.pbVarint(1, 5376).pbVarint(2, 5376).pbVarint(3, 5312).pbVarint(4, 5312);
        m.pbBytes(27, crop.b);
        m.pbVarint(68, 5);  // a lens guard fitted
        m.pbVarint(104, 2); // the guard detection's finding
    }
    m.pbVarint(24, 2468081984ull);
    m.pbDouble(25, 21.244);
    m.pbDouble(28, 1.6);
    if (rawGyro) {
        m.pbVarint(62, 1);
        Bytes cfg;
        cfg.pbVarint(1, 32).pbVarint(2, 2000);
        m.pbBytes(65, cfg.b);
    }
    m.pbString(111, extendedCalibrationString());
    Bytes table;
    {
        Bytes poly;
        poly.pbString(1, "bare");
        for (double c : {0.0, 0.05, -1e-5, 2e-8, 0.0, 0.0})
            poly.pbDouble(2, c);
        table.pbBytes(1, poly.b);
        Bytes protector;
        protector.pbString(1, "ProtectorA");
        Bytes packed;
        for (double c : {0.0, 0.049, 0.0, 0.0, 0.0, 0.0})
            packed.f64(c);
        protector.pbBytes(2, packed.b); // packed doubles
        table.pbBytes(1, protector.b);
        Bytes fov;
        fov.pbString(1, "bare").pbDouble(2, 200.0);
        table.pbBytes(2, fov.b);
        Bytes fov2;
        fov2.pbString(1, "ProtectorA").pbDouble(2, 195.0);
        table.pbBytes(2, fov2.b);
    }
    m.pbBytes(145, table.b);
    return m.b;
}

// Record 0x700 decoded: acquired fixes only, each once although the file
// repeats it every 100 ms, the hemispheres as signs, and field 98.3 to line
// it up with the video.
void testGps()
{
    using testtrailer::gpsRecord;
    constexpr uint64_t t0 = 1757003465000ull;
    Bytes gps;
    for (int i = 0; i < 10; ++i) // no fix yet
        gps.raw(gpsRecord(t0 - 1000, 'V', 0, 0, 0, 0, 0, 0, 0));
    for (int i = 0; i < 30; ++i) { // three fixes, each over 10 records
        const int k = i / 10;
        gps.raw(gpsRecord(t0 + uint64_t(k) * 1000 + 999, 'A', 33.5 + k * 0.001, 'S', 70.25,
                          k == 2 ? 'O' : 'W', 10.0 + k, 350.0 + k * 10.0, -2.5));
    }
    for (int i = 0; i < 25; ++i) // the signal lost: the last fix repeats
        gps.raw(gpsRecord(t0 + 2999, 'A', 33.502, 'S', 70.25, 'W', 12.0, 10.0, -2.5));
    gps.raw(gpsRecord(t0 + 1500, 'A', 1, 'N', 1, 'E', 0, 0, 0)); // out of order
    gps.raw(gpsRecord(t0 + 9000, 'A', 33.6, 'N', 70.3, 'E', 0.0, -1.0, 4.0));
    gps.raw(std::vector<uint8_t>(20, 0)); // a cut-off record, ignored

    Bytes meta;
    meta.pbString(2, "Insta360 X5");
    Bytes times; // field 98: first / last frame device us, Unix ms, frames
    times.pbVarint(1, 2468081984ull).pbVarint(2, 2510815317ull).pbVarint(3, t0 + 871);
    times.pbVarint(4, t0 + 43604).pbVarint(5, 1282);
    meta.pbBytes(98, times.b);

    const std::string path =
        writeX5Trailer("insv_test_gps.insv", {{0x101, meta.b}, {0x700, gps.b}});
    const auto g = orbiscore::ReadInsvGps(path);
    CHECK(g && g->first_frame_unix_ms == int64_t(t0 + 871));
    CHECK(g && g->fixes.size() == 4);
    if (g && g->fixes.size() == 4) {
        const orbiscore::InsvGpsFix &a = g->fixes[0];
        CHECK(a.unix_ms == int64_t(t0 + 999));
        CHECK(a.latitude == -33.5 && a.longitude == -70.25);
        CHECK(a.speed_mps == 10.0 && a.heading_deg == 350.0 && a.altitude_m == -2.5);
        CHECK(g->fixes[2].longitude == -70.25); // 'O' is west
        CHECK(g->fixes[3].unix_ms == int64_t(t0 + 9000));
        CHECK(g->fixes[3].latitude == 33.6 && g->fixes[3].longitude == 70.3);
        CHECK(g->fixes[3].heading_deg == -1.0); // standing still: kept as written
    }
    // The count for the Media information panel is unchanged by the decode.
    const auto t = orbiscore::ReadInsvTelemetry(path);
    CHECK(t && t->gps_records == 67 && t->gps_fixes == 57);
    std::filesystem::remove(path);

    // No field 98 (Insta360's trimmed exports), no GPS record, no trailer.
    const std::string bare =
        writeX5Trailer("insv_test_gps_bare.insv", {{0x101, metadataRecord(false)}, {0x700, gps.b}});
    const auto b = orbiscore::ReadInsvGps(bare);
    CHECK(b && b->first_frame_unix_ms == 0 && b->fixes.size() == 4);
    std::filesystem::remove(bare);
    const std::string none =
        writeX5Trailer("insv_test_gps_none.insv", {{0x101, metadataRecord(false)}});
    const auto n = orbiscore::ReadInsvGps(none);
    CHECK(n && n->fixes.empty());
    std::filesystem::remove(none);
    CHECK(!orbiscore::ReadInsvGps("/nonexistent/clip.insv"));
}

// The anchors record 0xa00: its lists, and the highlight marks (list 1)
// timed from the first frame. The bytes are an X5 clip's with two marks
// (docs/formats/insta360-x5.md §4.3).
void testHighlights()
{
    Bytes marked; // list 1: two marks; lists 2, 3, 4, 16, 17, 18 empty
    marked.u8(1).u32(2).u64(75928729).u64(86128627);
    for (uint8_t t : {2, 3, 4, 16, 17, 18})
        marked.u8(t).u32(0);
    CHECK(marked.b.size() == 51);
    const auto lists = orbiscore::ParseInsvAnchors(marked.b);
    CHECK(lists.size() == 7);
    if (lists.size() == 7) {
        CHECK(lists[0].type == orbiscore::kAnchorHighlights && lists[0].timestamps.size() == 2);
        CHECK(lists[0].timestamps[1] == 86128627);
        CHECK(lists[6].type == 18 && lists[6].timestamps.empty());
    }
    Bytes none; // what every clip without marks has: 35 bytes, all counts 0
    for (uint8_t t : {1, 2, 3, 4, 16, 17, 18})
        none.u8(t).u32(0);
    CHECK(none.b.size() == 35 && orbiscore::ParseInsvAnchors(none.b).size() == 7);
    // A list running past the end: the ones before it are kept.
    Bytes cut;
    cut.u8(2).u32(0).u8(1).u32(3).u64(1);
    const auto c = orbiscore::ParseInsvAnchors(cut.b);
    CHECK(c.size() == 1 && c[0].type == 2);
    CHECK(orbiscore::ParseInsvAnchors({}).empty());

    Bytes meta;
    meta.pbString(2, "Insta360 X5").pbVarint(24, 70062121);
    Bytes later; // stored out of order, as a second list 1 might be
    later.u8(1).u32(1).u64(80000000).raw(marked.b);
    const std::string path =
        writeX5Trailer("insv_test_marks.insv", {{0x101, meta.b}, {0xa00, later.b}});
    const auto h = orbiscore::ReadInsvHighlights(path);
    CHECK(h && h->since_first_frame_sec.size() == 3);
    if (h && h->since_first_frame_sec.size() == 3) {
        CHECK(std::abs(h->since_first_frame_sec[0] - 5.866608) < 1e-6);
        CHECK(std::abs(h->since_first_frame_sec[1] - 9.937879) < 1e-6);
        CHECK(std::abs(h->since_first_frame_sec[2] - 16.066506) < 1e-6);
    }
    CHECK(h && h->time_map_offset_ms == 0 && h->frame_sec.empty());
    // In ms ticks (the ONE X2's), the same marks are a thousand times as far.
    const auto ms = orbiscore::ReadInsvHighlights(path, 1000.0);
    CHECK(ms && !ms->since_first_frame_sec.empty() &&
          std::abs(ms->since_first_frame_sec[0] - 5866.608) < 1e-3);
    std::filesystem::remove(path);

    // No field 24 to time them by, no anchors record, no trailer.
    Bytes model;
    model.pbString(2, "Insta360 X5");
    const std::string untimed =
        writeX5Trailer("insv_test_marks_untimed.insv", {{0x101, model.b}, {0xa00, marked.b}});
    const auto u = orbiscore::ReadInsvHighlights(untimed);
    CHECK(u && u->since_first_frame_sec.empty());
    std::filesystem::remove(untimed);
    const std::string bare = writeX5Trailer("insv_test_marks_none.insv", {{0x101, meta.b}});
    const auto b = orbiscore::ReadInsvHighlights(bare);
    CHECK(b && b->since_first_frame_sec.empty());
    std::filesystem::remove(bare);
    CHECK(!orbiscore::ReadInsvHighlights("/nonexistent/clip.insv"));
}

void testTrailerRecords()
{
    // 0x300, raw counts (field 62): u64 time + 6 x u16, value = raw - 0x8000;
    // +-32 g and +-2000 deg/s full scale (field 65).
    Bytes imu;
    for (int i = 0; i < 3; ++i) {
        imu.u64(1000000 + uint64_t(i) * 1000);
        imu.u16(0x8000 + 1024).u16(0x8000).u16(0x8000 - 1024); // accel: +1 g, 0, -1 g
        imu.u16(0x8000 + 16384).u16(0x8000).u16(0x8000);       // gyro x: 1000 deg/s
    }
    // 0x400: u64 time, f64 exposure seconds.
    Bytes exposure;
    exposure.u64(1000500).f64(1.0 / 500).u64(1033833).f64(1.0 / 1000);
    // 0x700: 53-byte records at 10 Hz, the fix new once a second; the first
    // second without a fix.
    Bytes gps;
    for (int i = 0; i < 30; ++i) {
        Bytes r;
        r.u64(1757003465ull + uint64_t(i / 10)).u16(0).u8(i < 10 ? 'V' : 'A');
        r.raw(std::vector<uint8_t>(53 - 11, 0));
        gps.raw(r.b);
    }
    // 0x8000 TimeMap: one trim, (video ms, source ms) pairs 2002 ms apart.
    Bytes timeMap;
    timeMap.u32(32).u32(1).u32(3 * 16).u32(3).raw(std::vector<uint8_t>(16, 0));
    timeMap.f64(100.0).f64(2002.0).f64(2102.0);
    for (double v : {0.0, 33.37, 66.73})
        timeMap.f64(v).f64(v + 2002.0);
    // An unknown record, stepped over.
    const std::vector<uint8_t> unknown(37, 0x5a);

    const std::string path = writeX5Trailer("insv_test_x5.insv", {{0x101, metadataRecord(true)},
                                                                  {0x300, imu.b},
                                                                  {0x400, exposure.b},
                                                                  {0x1c00, unknown},
                                                                  {0x700, gps.b},
                                                                  {0x8000, timeMap.b}});

    // The record list a clip report shows: every record with its size, the
    // locator table too, no payload read.
    const auto list = orbiscore::ListInsvRecords(path);
    CHECK(list.has_value());
    if (list) {
        std::vector<std::pair<uint16_t, uint32_t>> got;
        for (const auto &r : list->records)
            got.push_back({r.id, r.size});
        const auto has = [&](uint16_t id, size_t size) {
            return std::count(got.begin(), got.end(), std::make_pair(id, uint32_t(size))) == 1;
        };
        CHECK(has(0x300, imu.b.size()) && has(0x400, exposure.b.size()) &&
              has(0x1c00, unknown.size()) && has(0x700, gps.b.size()) &&
              has(0x8000, timeMap.b.size()) && got.front().first == 0x0);
        CHECK(list->trailer_size > 0 && got.size() == 7);
    }
    CHECK(!orbiscore::ListInsvRecords(path + ".missing"));

    const auto notes = orbiscore::ReadInsvMakerNotes(path);
    CHECK(notes.has_value());
    if (notes) {
        CHECK(notes->serial_number == "IAHEA2500000001");
        CHECK(notes->model == "Insta360 X5");
        CHECK(notes->firmware == "v1.5.6_build1");
        CHECK(notes->parameters == "2 1.0 2.0 3.0"); // underscores read as spaces
        CHECK(notes->lens_profiles.size() == 2);
        CHECK(notes->crop_dst_w == 5312.0);
        CHECK(notes->creation_time == 20250904193105ull);
        CHECK(notes->lens_guard_setting == 5 && notes->guard_detected == 2);
        const orbiscore::LensProfile *bare = orbiscore::FindLensProfile(*notes, "bare");
        CHECK(bare && near(bare->poly[1], 0.05, 1e-12) && near(bare->poly[3], 2e-8, 1e-20));
        CHECK(bare && bare->fov_deg == 200.0);
        const orbiscore::LensProfile *protector = orbiscore::FindLensProfile(*notes, "ProtectorA");
        CHECK(protector && near(protector->poly[1], 0.049, 1e-12) && protector->fov_deg == 195.0);
        CHECK(!orbiscore::FindLensProfile(*notes, "InvisibleDiveAir"));
    }

    const auto t = orbiscore::ReadInsvTelemetry(path);
    CHECK(t.has_value());
    if (t) {
        CHECK(t->first_frame_timestamp == 2468081984ull);
        CHECK(near(t->rolling_shutter_ms, 21.244, 1e-12));
        CHECK(near(t->gyro_timestamp_ms, 1.6, 1e-12));
        CHECK(t->gamma_mode == "I_Log");
        CHECK(orbiscore::InsvLogProfile(t->gamma_mode) == "I-Log");
        CHECK(orbiscore::InsvLogProfile("log") == "LOG"); // the ONE R's
        CHECK(orbiscore::InsvLogProfile("standard").empty() &&
              orbiscore::InsvLogProfile("linear").empty() &&
              orbiscore::InsvLogProfile("vivid").empty() && orbiscore::InsvLogProfile("").empty());
        CHECK(t->imu.size() == 3);
        if (t->imu.size() == 3) {
            CHECK(t->imu[1].timestamp == 1001000);
            CHECK(near(t->imu[0].accel[0], 1.0, 1e-12) && near(t->imu[0].accel[2], -1.0, 1e-12));
            CHECK(near(t->imu[0].gyro[0], 1000.0 * std::numbers::pi / 180.0, 1e-9));
            CHECK(t->imu[0].gyro[1] == 0.0);
        }
        CHECK(t->exposure.size() == 2);
        if (t->exposure.size() == 2)
            CHECK(t->exposure[1].timestamp == 1033833 &&
                  t->exposure[1].exposure_time == 1.0 / 1000);
        CHECK(t->gps_records == 30 && t->gps_fixes == 20);
        CHECK(near(t->gps_rate_hz, 1.0, 1e-9) && near(t->gps_track_s, 3.0, 1e-9));
        CHECK(near(t->time_map_offset_ms, 2002.0, 1e-9));
    }
    // A capped read stops early.
    const auto capped = orbiscore::ReadInsvTelemetry(path, 2);
    CHECK(capped && capped->imu.size() == 2);

    const auto ext = orbiscore::ReadInsvExtendedCalibrationString(path);
    CHECK(ext && *ext == extendedCalibrationString());

    // Everything after `moov`: the trailer, footer and all.
    const std::vector<uint8_t> raw = orbiscore::ExtractRawTrailer(path);
    CHECK(raw.size() == std::filesystem::file_size(path) - 24 - 48);
    CHECK(raw.size() >= 32 &&
          std::memcmp(raw.data() + raw.size() - 32, "8db42d694ccc418790edff439fe026bf", 32) == 0);
    std::filesystem::remove(path);

    // Without field 62 the IMU layout is guessed from the record length: 56
    // bytes of doubles, already in g and rad/s.
    Bytes doubles;
    for (int i = 0; i < 2; ++i) {
        doubles.u64(5000 + uint64_t(i));
        for (double v : {0.0, 0.0, 1.0, 0.1, 0.2, 0.3})
            doubles.f64(v);
    }
    const std::string d = writeX5Trailer("insv_test_x5_doubles.insv",
                                         {{0x101, metadataRecord(false)}, {0x300, doubles.b}});
    const auto td = orbiscore::ReadInsvTelemetry(d);
    CHECK(td && td->imu.size() == 2);
    if (td && td->imu.size() == 2)
        CHECK(td->imu[1].timestamp == 5001 && td->imu[1].accel[2] == 1.0 &&
              td->imu[1].gyro[2] == 0.3);
    CHECK(td && td->exposure.empty() && td->gps_records == 0 && td->time_map_offset_ms == 0.0);
    CHECK(td && td->gamma_mode.empty()); // no field 22
    const auto nd = orbiscore::ReadInsvMakerNotes(d);
    CHECK(nd && nd->crop_dst_w == 0.0);        // no field 27
    CHECK(nd && nd->lens_guard_setting == -1); // no field 68
    std::filesystem::remove(d);

    // No trailer (no magic), no moov: nothing, and no crash.
    const std::string plain =
        (std::filesystem::temp_directory_path() / "insv_test_plain.mp4").string();
    {
        std::ofstream f(plain, std::ios::binary);
        const std::vector<char> junk(200, 0x33);
        f.write(junk.data(), std::streamsize(junk.size()));
    }
    CHECK(!orbiscore::ReadInsvMakerNotes(plain).has_value());
    CHECK(!orbiscore::ReadInsvTelemetry(plain).has_value());
    CHECK(!orbiscore::ReadInsvExtendedCalibrationString(plain).has_value());
    CHECK(orbiscore::ExtractRawTrailer(plain).empty());
    std::filesystem::remove(plain);
    CHECK(!orbiscore::ReadInsvTelemetry("/nonexistent/clip.insv").has_value());
}

// A ONE X2-shaped trailer: a plain record chain (no offsets table), the
// 40-token offset_v3 in field 54 and no 56-token string, and telemetry
// stamped in milliseconds, which ReadInsvTelemetry hands out in microseconds
// at the model's tick (docs/formats/insta360-one-x2.md §4, §7, §8).
void testOneX2Trailer()
{
    std::printf("  ONE X2 trailer\n");
    Bytes meta;
    meta.pbString(1, "IXSE0000000001").pbString(2, "Insta360 ONE X2").pbString(3, "v1.0.92_build1");
    meta.pbString(22, "linear");
    meta.pbVarint(24, 4407);
    meta.pbDouble(25, 36.94);
    Bytes crop; // window_crop_info: src 3040², dst 2880²
    crop.pbVarint(1, 3040).pbVarint(2, 3040).pbVarint(3, 2880).pbVarint(4, 2880);
    meta.pbBytes(27, crop.b);
    meta.pbDouble(28, -12.0);
    meta.pbString(54, kOneX2V3);
    Bytes imu; // 56-byte doubles, 2 ms apart
    for (int i = 0; i < 3; ++i) {
        imu.u64(2800 + uint64_t(i) * 2);
        for (double v : {0.0, 0.0, 1.0, 0.1, 0.2, 0.3})
            imu.f64(v);
    }
    Bytes exposure; // one per frame, 40 ms apart
    exposure.u64(4412).f64(0.001).u64(4452).f64(0.001);

    const std::string path =
        (std::filesystem::temp_directory_path() / "insv_test_onex2.insv").string();
    {
        std::ofstream f(path, std::ios::binary);
        const std::vector<uint8_t> video(64, 0x11); // stands in for the MP4 boxes
        const std::vector<uint8_t> t = insvTrailer({{0xa00, std::vector<uint8_t>(35, 0)},
                                                    {0x300, imu.b},
                                                    {0x400, exposure.b},
                                                    {0x101, meta.b}},
                                                   false);
        f.write(reinterpret_cast<const char *>(video.data()), std::streamsize(video.size()));
        f.write(reinterpret_cast<const char *>(t.data()), std::streamsize(t.size()));
    }

    const auto notes = orbiscore::ReadInsvMakerNotes(path);
    CHECK(notes && notes->model == "Insta360 ONE X2" && notes->crop_dst_w == 2880.0);
    CHECK(notes && notes->offset_v3 == kOneX2V3);
    CHECK(notes && notes->lens_profiles.empty());
    CHECK(!orbiscore::ReadInsvExtendedCalibrationString(path).has_value());

    bool known = false;
    const orbiscore::InsvModel &model = orbiscore::FindInsvModel("Insta360 ONE X2", &known);
    CHECK(known && model.telemetryTickUs == 1000.0);
    CHECK(model.secondLensToken && std::string(model.secondLensToken) == "_10_");
    CHECK(std::string(model.captureMode(2880)) == "5.7K");

    const auto raw = orbiscore::ReadInsvTelemetry(path); // the file's own ticks
    CHECK(raw && raw->imu.size() == 3 && raw->imu[1].timestamp == 2802);
    const auto t = orbiscore::ReadInsvTelemetry(path, 0, model.telemetryTickUs);
    CHECK(t.has_value());
    if (t) {
        CHECK(t->imu.size() == 3 && t->imu[1].timestamp == 2802000);
        CHECK(t->imu.size() == 3 && t->imu[2].accel[2] == 1.0 && t->imu[2].gyro[1] == 0.2);
        CHECK(t->exposure.size() == 2 && t->exposure[1].timestamp == 4452000);
        CHECK(t->first_frame_timestamp == 4407000);
        CHECK(near(t->gyro_timestamp_ms, -12.0, 1e-12)); // already ms, unscaled
        CHECK(near(t->rolling_shutter_ms, 36.94, 1e-12));
        CHECK(t->gamma_mode == "linear");
    }
    std::filesystem::remove(path);
}

// A ONE R-shaped trailer on each side of its firmware's change of clock
// (docs/formats/insta360-one-r.md): field 5 the only calibration, and the
// exposure record a frame apart in milliseconds on 1.x, in microseconds on
// 2.x, which is how the tick is told; the row has none of its own.
void testOneRTrailer()
{
    std::printf("  ONE R trailer\n");
    const auto write = [](const char *name, uint64_t step, uint64_t firstFrame) {
        Bytes meta;
        meta.pbString(1, "IXSE0000000002")
            .pbString(2, "Insta360 OneR")
            .pbString(3, "v1.2.66_build1");
        meta.pbString(5, kOneRParams);
        meta.pbVarint(24, firstFrame);
        Bytes exposure; // one a frame
        for (int i = 0; i < 9; ++i)
            exposure.u64(firstFrame - 2 * step + uint64_t(i) * step).f64(0.004);
        const std::string path = (std::filesystem::temp_directory_path() / name).string();
        std::ofstream f(path, std::ios::binary);
        const std::vector<uint8_t> video(64, 0x11); // stands in for the MP4 boxes
        const std::vector<uint8_t> t = insvTrailer({{0x400, exposure.b}, {0x101, meta.b}}, false);
        f.write(reinterpret_cast<const char *>(video.data()), std::streamsize(video.size()));
        f.write(reinterpret_cast<const char *>(t.data()), std::streamsize(t.size()));
        return path;
    };
    const std::string ms = write("insv_test_oner_ms.insv", 40, 49632);       // 25 fps, 1.x
    const std::string us = write("insv_test_oner_us.insv", 33367, 78069087); // 29.97, 2.x

    const auto notes = orbiscore::ReadInsvMakerNotes(ms);
    CHECK(notes && notes->model == "Insta360 OneR" && notes->offset_v3.empty());
    CHECK(notes && notes->parameters.find("2 1480.5 1515.25 ") == 0);
    CHECK(!orbiscore::ReadInsvExtendedCalibrationString(ms).has_value());

    bool known = false;
    const orbiscore::InsvModel &model = orbiscore::FindInsvModel("Insta360 OneR", &known);
    CHECK(known && model.telemetryTickUs == 0.0 && model.parametersFovDeg > 180.0);
    CHECK(model.secondLensToken && std::string(model.secondLensToken) == "_10_");
    CHECK(model.proxyToken && std::string(model.proxyToken) == "_11_" &&
          std::string(model.proxyExt) == ".insv");
    CHECK(std::string(model.captureMode(2880)) == "5.7K");

    const double ntsc = 30000.0 / 1001.0;
    CHECK(orbiscore::ReadInsvTelemetryTickUs(ms, 25.0) == 1000.0);
    CHECK(orbiscore::ReadInsvTelemetryTickUs(us, ntsc) == 1.0);
    CHECK(orbiscore::FindInsvTelemetryTickUs(model, ms, 25.0) == 1000.0);
    CHECK(orbiscore::FindInsvTelemetryTickUs(model, us, ntsc) == 1.0);
    // At a rate the steps aren't a frame of (slow motion, timelapse), or
    // none given: not known.
    CHECK(orbiscore::ReadInsvTelemetryTickUs(ms, 100.0) == 0.0);
    CHECK(orbiscore::ReadInsvTelemetryTickUs(us, 25.0) == 0.0);
    CHECK(orbiscore::ReadInsvTelemetryTickUs(ms, 0.0) == 0.0);
    // A row with a tick of its own keeps it, whatever the file says.
    CHECK(orbiscore::FindInsvTelemetryTickUs(orbiscore::FindInsvModel("Insta360 ONE X2"), us,
                                             ntsc) == 1000.0);
    const auto t = orbiscore::ReadInsvTelemetry(ms, 0, 1000.0);
    CHECK(t && t->first_frame_timestamp == 49632000ull && t->exposure.size() == 9 &&
          t->exposure[2].timestamp == 49632000ull);
    std::filesystem::remove(ms);
    std::filesystem::remove(us);

    // A file without the exposure record: not known.
    const std::string none = writeX5Trailer("insv_test_oner_none.insv", {{0x101, Bytes().b}});
    CHECK(orbiscore::ReadInsvTelemetryTickUs(none, 25.0) == 0.0);
    std::filesystem::remove(none);
    CHECK(orbiscore::ReadInsvTelemetryTickUs("/nonexistent/clip.insv", 25.0) == 0.0);
}

// An Antigravity A1-shaped trailer: the offsets table is the only index, each
// record starts a slot and no header follows it, so the walker takes every
// record's id and size from its table entry (docs/formats/antigravity-a1.md).
// Slow motion and timelapse (docs/formats/antigravity-a1.md, *Slow motion
// and timelapse*): the rates of fields 195 / 196, the interval of fields 30 /
// 59 and the frame times of record 0x600, and the capture scale they give.
void testCaptureTiming()
{
    auto rate = [](uint64_t num, uint64_t den) {
        Bytes r;
        r.pbVarint(1, num).pbVarint(2, den);
        return r.b;
    };
    // 4K Slow Motion: captured at 100, stored at 29.97.
    {
        Bytes m;
        m.pbBytes(195, rate(100000, 1000)).pbBytes(196, rate(29970, 1000));
        const std::string path = writeX5Trailer("insv_test_slowmo.insv", {{0x101, m.b}});
        const auto t = orbiscore::ReadInsvTelemetry(path);
        CHECK(t && t->capture_fps == 100.0 && t->stored_fps == 29.97);
        CHECK(t && t->timelapse_interval_ms == 0.0 && t->frame_timestamps.empty());
        CHECK(t && std::fabs(orbiscore::CaptureScale(*t, 29.97) - 0.2997) < 1e-12);
        std::filesystem::remove(path);
    }
    // Timelapse, one frame every 2 s at 29.97: the frames' own times (2.002 s
    // apart, as the A1 writes them) win over the interval field.
    {
        Bytes m;
        m.pbBytes(195, rate(30000, 1001)).pbBytes(196, rate(30000, 1001));
        m.pbVarint(30, 2000).pbVarint(59, 1);
        Bytes stamps;
        for (int i = 0; i < 150; ++i)
            stamps.u64(477724154ull + uint64_t(i) * 2002000ull);
        const std::string path =
            writeX5Trailer("insv_test_timelapse.insv", {{0x101, m.b}, {0x600, stamps.b}});
        const auto t = orbiscore::ReadInsvTelemetry(path);
        CHECK(t && t->timelapse_interval_ms == 2000.0 && t->frame_timestamps.size() == 150);
        CHECK(t && t->frame_timestamps.front() == 477724154ull);
        CHECK(t && std::fabs(orbiscore::CaptureScale(*t, 29.97) - 60.0) < 1e-9);
        std::filesystem::remove(path);
    }
    // Without frame times the interval gives it; without field 196 the
    // video's rate stands in; a normal clip (equal rates, or none) is 1.
    {
        orbiscore::InsvTelemetry t;
        t.timelapse_interval_ms = 2000.0;
        CHECK(std::fabs(orbiscore::CaptureScale(t, 30000.0 / 1001.0) - 2.0 * 30000.0 / 1001.0) <
              1e-12);
        t.timelapse_interval_ms = 0.0;
        t.capture_fps = t.stored_fps = 60000.0 / 1001.0;
        CHECK(orbiscore::CaptureScale(t, 59.94) == 1.0);
        CHECK(orbiscore::CaptureScale(orbiscore::InsvTelemetry{}, 29.97) == 1.0);
        CHECK(orbiscore::CaptureScale(orbiscore::InsvTelemetry{}, 0.0) == 1.0);
    }
}

// A timelapse's orientation record (0x1800) and frame times (0x600) as the X5
// writes them, read back and turned into an orientation-only track: the
// stray run left out, the frames timed by their own centre entries.
void testTimelapseOrientation()
{
    std::printf("  timelapse orientation record\n");
    Bytes m;
    m.pbVarint(24, 902745035).pbDouble(25, 21.244).pbVarint(30, 2000).pbVarint(59, 1);
    Bytes frames, quats;
    std::vector<uint64_t> f;
    for (int i = 0; i <= 6; ++i) // one more than there are frames, 2.0 / 2.1 s apart
        f.push_back(902745035ull + uint64_t(i) * 2000000ull + (i > 2 ? 100000ull : 0ull));
    for (uint64_t t : f)
        frames.u64(t);
    // A turn about the record's z (world up) of 0.1 rad a frame.
    auto run = [&](double centreSec, double yaw) {
        for (int k = -5; k <= 5; ++k)
            quats.f64(centreSec + k * 0.0021244)
                .f64(std::cos(yaw / 2))
                .f64(0)
                .f64(0)
                .f64(std::sin(yaw / 2));
    };
    run(287.0, 0.0); // stray, ~615 s early as on _091
    for (size_t n = 0; n + 1 < f.size(); ++n)
        run(f[n] * 1e-6 - 0.0005, 0.1 * static_cast<double>(n));
    const std::string path = writeX5Trailer("insv_test_tlquat.insv",
                                            {{0x101, m.b}, {0x600, frames.b}, {0x1800, quats.b}});
    const auto t = orbiscore::ReadInsvTelemetry(path);
    std::filesystem::remove(path);
    CHECK(t && t->imu.empty() && t->timelapse_quats.size() == 77 &&
          t->frame_timestamps.size() == 7);
    if (!t)
        return;
    // Seconds to the µs of the frame times' clock.
    CHECK(t->timelapse_quats[11].timestamp ==
          uint64_t(std::llround((902.745035 - 0.0005 - 5 * 0.0021244) * 1e6)));
    CHECK(std::fabs(t->timelapse_quats[0].q[0] - 1.0) < 1e-12);

    const double fps = 30000.0 / 1001.0;
    const orbiscore::ImuTrack track = orbiscore::MakeInsvImuTrack(
        orbiscore::InsvTelemetry(*t), fps, orbiscore::FindInsvModel("Insta360 X5"));
    CHECK(track.samples.empty() && track.orientation.size() == 66 && track.frameTimes.size() == 6);
    CHECK(track.axisMap == std::string("y,z,x"));
    // Frame 3 is 6.1 s after frame 0, by its own entries.
    CHECK(std::fabs(track.frameTimes[3].trackSec - track.frameTimes[0].trackSec - 6.1) < 1e-6);
    CHECK(std::fabs(track.frameTimes[3].videoSec - 3.0 / fps) < 1e-12);
    // Up is the record's world z in its axes, north its world x: frame 1
    // turned 0.1 rad about up.
    const orbiscore::OrientationSample &o = track.orientation[11 + 5];
    CHECK(std::fabs(o.up[2] - 1.0) < 1e-9);
    CHECK(std::fabs(o.north[0] - std::cos(0.1)) < 1e-9 &&
          std::fabs(o.north[1] - std::sin(0.1)) < 1e-9);

    // The motion overlays: the lean from the orientation, no G-forces.
    const orbiscore::MotionTrack motion = orbiscore::BuildMotion(track);
    CHECK(!motion.empty());
    bool lean = false, g = false;
    for (size_t i = 0; i < motion.size(); ++i) {
        lean = lean || std::isfinite(motion.leanDeg[i]);
        g = g || std::isfinite(motion.lateralG[i]) || std::isfinite(motion.forwardG[i]);
    }
    CHECK(lean && !g);
}

void testA1Trailer()
{
    std::printf("  Antigravity A1 trailer\n");
    Bytes meta;
    meta.pbString(1, "A1000000000000000001").pbString(2, "Antigravity A1");
    meta.pbString(3, "10.0.397.3_5.5").pbString(54, kOneX2V3);
    meta.pbVarint(24, 1000300);
    meta.pbDouble(25, 21.247);
    for (float v : {0.5f, 0.5f, -0.5f, 0.5f}) // field 69, unpacked as the A1 writes it
        meta.pbFloat(69, v);
    // Attitude: x, y, z, w then velocity N, E, D; the third quaternion isn't
    // unit and is dropped.
    Bytes attitude;
    const float s30 = 0.25881904f, c30 = 0.96592583f; // 30 deg about body y
    attitude.u64(1000000).f32(0).f32(0).f32(0).f32(1).f32(1.5f).f32(-2.0f).f32(0.25f);
    attitude.u64(1020000).f32(0).f32(s30).f32(0).f32(c30).f32(0).f32(0).f32(0);
    attitude.u64(1040000).f32(0).f32(0).f32(0).f32(0.5f).f32(0).f32(0).f32(0);
    Bytes imu; // 56-byte doubles, 1 ms apart
    for (int i = 0; i < 4; ++i) {
        imu.u64(1000000 + uint64_t(i) * 1000);
        for (double v : {0.0, 0.0, 1.0, 0.1, 0.2, 0.3})
            imu.f64(v);
    }
    Bytes exposure;
    exposure.u64(1000300).f64(0.001).u64(1033667).f64(0.001);

    const std::string path =
        (std::filesystem::temp_directory_path() / "insv_test_a1.insv").string();
    {
        std::ofstream f(path, std::ios::binary);
        const std::vector<uint8_t> video(64, 0x11); // stands in for the MP4 boxes
        const std::vector<uint8_t> t = insvTrailer({{0x101, meta.b},
                                                    {0x300, imu.b},
                                                    {0x400, exposure.b},
                                                    {0x2500, attitude.b},
                                                    {0x3800, std::vector<uint8_t>(40, 0x5a)}},
                                                   true, 256);
        f.write(reinterpret_cast<const char *>(video.data()), std::streamsize(video.size()));
        f.write(reinterpret_cast<const char *>(t.data()), std::streamsize(t.size()));
    }

    const auto notes = orbiscore::ReadInsvMakerNotes(path);
    CHECK(notes && notes->model == "Antigravity A1" && notes->firmware == "10.0.397.3_5.5");
    CHECK(notes && notes->offset_v3 == kOneX2V3);
    bool known = false;
    const orbiscore::InsvModel &model = orbiscore::FindInsvModel("Antigravity A1", &known);
    CHECK(known && std::string(model.maker) == "Antigravity" && model.telemetryTickUs == 1.0);
    CHECK(!model.secondLensToken && !model.clipToken);
    CHECK(std::string(model.captureMode(3840)) == "8K");
    CHECK(std::string(model.captureMode(2624)) == "5.2K");
    CHECK(model.mountDeg[0] == -90.0 && model.mountDeg[1] == 90.0 && model.mountDeg[2] == 0.0);
    CHECK(std::string(model.imuAxes) == "-x,y,-z");
    // Insta360's cameras keep the stitch's default: lens 0's opposite forward.
    const orbiscore::StitchParams defaults;
    for (const orbiscore::InsvModel &m : orbiscore::InsvModels())
        if (std::string(m.maker) == "Insta360")
            CHECK(m.mountDeg[0] == defaults.outYawDeg && m.mountDeg[1] == defaults.outPitchDeg &&
                  m.mountDeg[2] == defaults.outRollDeg);
    const auto t = orbiscore::ReadInsvTelemetry(path);
    CHECK(t.has_value());
    if (t) {
        CHECK(t->imu.size() == 4 && t->imu[3].timestamp == 1003000);
        CHECK(t->exposure.size() == 2 && t->exposure[1].timestamp == 1033667);
        CHECK(t->first_frame_timestamp == 1000300);
        CHECK(near(t->rolling_shutter_ms, 21.247, 1e-12));
        CHECK(t->has_imu_mount && t->imu_mount[0] == 0.5 && t->imu_mount[1] == 0.5 &&
              t->imu_mount[2] == -0.5 && t->imu_mount[3] == 0.5);
        CHECK(t->attitude.size() == 2);
        if (t->attitude.size() == 2) {
            const orbiscore::AttitudeSample &a = t->attitude[0];
            CHECK(a.timestamp == 1000000 && a.q[0] == 1.0 && a.q[1] == 0.0 && a.q[3] == 0.0);
            CHECK(a.velocity_ned[0] == 1.5 && a.velocity_ned[1] == -2.0 &&
                  a.velocity_ned[2] == 0.25);
            const orbiscore::AttitudeSample &b = t->attitude[1];
            CHECK(b.timestamp == 1020000 && near(b.q[0], c30, 1e-6) && near(b.q[2], s30, 1e-6));
        }
    }
    std::filesystem::remove(path);
}

// A drone's GPS without field 98 (the Antigravity A1): its fixes lined up
// with the video by matching their speeds against the flight controller's
// velocity, timed by field 24 on the IMU's clock. Not when the speed hardly
// changes, or when another shift fits as well.
void testGpsAlignedBySpeed()
{
    std::printf("  GPS lined up by the flight controller's speed\n");
    // Speeding up, a turn and braking: no two stretches alike.
    const auto speed = [](double t) {
        return t < 4.0 ? 2.0 * t : 8.0 + 3.0 * std::sin(0.4 * (t - 4.0)) * std::exp(-0.03 * t);
    };
    constexpr uint64_t kFirstFrameUs = 2000000, kFirstFrameUnixMs = 1793220455470ull;
    const auto clip = [&](const char *name, bool hover) {
        Bytes meta;
        meta.pbString(2, "Antigravity A1").pbString(54, kOneX2V3).pbVarint(24, kFirstFrameUs);
        Bytes attitude; // 50 Hz from just before the first frame, the speed north-east
        for (int k = -10; k < 1500; ++k) {
            const double t = k * 0.02, v = hover ? 0.1 : speed(t);
            attitude.u64(kFirstFrameUs + int64_t(k) * 20000).f32(0).f32(0).f32(0).f32(1);
            attitude.f32(float(v * 0.6)).f32(float(v * 0.8)).f32(0.3f);
        }
        Bytes gps; // a fix every 1.6 s from 1.13 s into the video
        for (int k = 0; k < 18; ++k) {
            const double t = 1.13 + k * 1.6;
            gps.raw(testtrailer::gpsRecord(kFirstFrameUnixMs + uint64_t(std::llround(t * 1000)),
                                           'A', 43.3, 'N', 73.6, 'W', hover ? 0.1 : speed(t), 190.0,
                                           105.0));
        }
        const std::string path = (std::filesystem::temp_directory_path() / name).string();
        std::ofstream f(path, std::ios::binary);
        const std::vector<uint8_t> video(64, 0x11);
        const std::vector<uint8_t> t =
            insvTrailer({{0x101, meta.b}, {0x700, gps.b}, {0x2500, attitude.b}}, true, 256);
        f.write(reinterpret_cast<const char *>(video.data()), std::streamsize(video.size()));
        f.write(reinterpret_cast<const char *>(t.data()), std::streamsize(t.size()));
        return path;
    };
    const std::string flying = clip("insv_test_gps_speed.insv", false);
    const auto g = orbiscore::ReadInsvGps(flying);
    CHECK(g && g->fixes.size() == 18 && g->aligned_by_speed);
    CHECK(g && std::llabs(g->first_frame_unix_ms - int64_t(kFirstFrameUnixMs)) <= 2);
    std::filesystem::remove(flying);
    const std::string hovering = clip("insv_test_gps_hover.insv", true);
    const auto h = orbiscore::ReadInsvGps(hovering);
    CHECK(h && h->fixes.size() == 18 && h->first_frame_unix_ms == 0 && !h->aligned_by_speed);
    std::filesystem::remove(hovering);

    // A speed that repeats every 3.2 s fits two fixes on as well as on time.
    std::vector<orbiscore::SpeedSample> reference, fixes;
    for (int k = 0; k < 1500; ++k)
        reference.push_back({k * 0.02, 6.0 + 3.0 * std::sin(2.0 * kPi * k * 0.02 / 3.2)});
    for (int k = 0; k < 15; ++k)
        fixes.push_back({k * 1.6, 6.0 + 3.0 * std::sin(2.0 * kPi * (k * 1.6 + 0.7) / 3.2)});
    CHECK(!orbiscore::AlignGpsBySpeed(fixes, reference));
    // The same fixes against a speed that doesn't repeat: on time.
    reference.clear(), fixes.clear();
    for (int k = 0; k < 1500; ++k)
        reference.push_back({k * 0.02, speed(k * 0.02)});
    for (int k = 0; k < 15; ++k)
        fixes.push_back({k * 1.6, speed(k * 1.6 + 0.7)});
    const auto shift = orbiscore::AlignGpsBySpeed(fixes, reference);
    CHECK(shift && near(*shift, 0.7, 0.002));
    CHECK(!orbiscore::AlignGpsBySpeed({fixes.begin(), fixes.begin() + 4}, reference)); // too few
}

// A ride as the camera's IMU records it: a vehicle taking corners between
// straights while it speeds up and slows down, leaning into each turn as a motorcycle
// does, the camera on it turned 40 deg off its travel and tilted 8 deg.
// Samples in the sphere's axes (+X right, +Y up, -Z forward), 500 Hz.
namespace ride {
using M3 = std::array<std::array<double, 3>, 3>;
M3 mul(const M3 &a, const M3 &b)
{
    M3 c{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k)
                c[i][j] += a[i][k] * b[k][j];
    return c;
}
M3 rotY(double a)
{
    return {{{std::cos(a), 0, std::sin(a)}, {0, 1, 0}, {-std::sin(a), 0, std::cos(a)}}};
}
M3 rotZ(double a)
{
    return {{{std::cos(a), -std::sin(a), 0}, {std::sin(a), std::cos(a), 0}, {0, 0, 1}}};
}
M3 rotX(double a)
{
    return {{{1, 0, 0}, {0, std::cos(a), -std::sin(a)}, {0, std::sin(a), std::cos(a)}}};
}

constexpr double kG = 9.80665;
struct Ride {
    double turnRate; // rad/s amplitude, 0: straight on
    double speed(double t) const { return 12.0 + 3.0 * std::sin(2 * kPi * t / 23.0); }
    double accel(double t) const { return 3.0 * 2 * kPi / 23.0 * std::cos(2 * kPi * t / 23.0); }
    // Positive turning right: from 10 s on, a corner every 10 s (4 s long,
    // left and right in turn) with straights between.
    double turn(double t) const
    {
        if (t < 10.0)
            return 0.0;
        const double u = std::fmod(t - 10.0, 10.0);
        const double side = std::fmod(std::floor((t - 10.0) / 10.0), 2.0) == 0.0 ? 1.0 : -1.0;
        return u < 4.0 ? side * turnRate * std::sin(kPi * u / 4.0) : 0.0;
    }
    // The heading the turns add up to: each corner turns by 8 rad/s * rate / pi.
    double heading(double t) const
    {
        if (t < 10.0)
            return 0.0;
        double psi = 0.0;
        const int corners = static_cast<int>(std::floor((t - 10.0) / 10.0));
        for (int c = 0; c < corners; ++c)
            psi += (c % 2 == 0 ? 1.0 : -1.0) * turnRate * 8.0 / kPi;
        const double u = std::min(std::fmod(t - 10.0, 10.0), 4.0);
        return psi + (corners % 2 == 0 ? 1.0 : -1.0) * turnRate * 4.0 / kPi *
                         (1.0 - std::cos(kPi * u / 4.0));
    }
    double lean(double t) const { return std::atan(speed(t) * turn(t) / kG); } // positive right
    // Camera body -> world: the heading (turning right is clockwise from
    // above), the lean about the travel (-Z), then the mount.
    M3 orientation(double t) const
    {
        return mul(mul(rotY(-heading(t)), rotZ(-lean(t))), mul(rotY(40 * kDeg), rotX(8 * kDeg)));
    }
};

orbiscore::ImuTrack record(const Ride &r, double seconds)
{
    orbiscore::ImuTrack track;
    track.hasOffset = true;
    const double dt = 0.002, h = 1e-4;
    for (double t = 0.0; t < seconds; t += dt) {
        orbiscore::ImuSample s;
        s.timestamp = static_cast<uint64_t>(std::llround(t * 1e6));
        const M3 q = r.orientation(t);
        // Specific force in g: the acceleration plus gravity's reaction (up).
        const double psi = r.heading(t);
        const double fwd[3] = {std::sin(psi), 0, -std::cos(psi)},
                     right[3] = {std::cos(psi), 0, std::sin(psi)};
        const double lat = r.speed(t) * r.turn(t);
        double world[3];
        for (int k = 0; k < 3; ++k)
            world[k] = (r.accel(t) * fwd[k] + lat * right[k]) / kG + (k == 1 ? 1.0 : 0.0);
        for (int i = 0; i < 3; ++i)
            s.accel[i] = q[0][i] * world[0] + q[1][i] * world[1] + q[2][i] * world[2];
        // Body rate from R(t-h)^T R(t+h) ~ I + 2h [w]x.
        const M3 a = r.orientation(t - h), b = r.orientation(t + h);
        M3 d{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k)
                    d[i][j] += a[k][i] * b[k][j];
        s.gyro[0] = (d[2][1] - d[1][2]) / (4 * h);
        s.gyro[1] = (d[0][2] - d[2][0]) / (4 * h);
        s.gyro[2] = (d[1][0] - d[0][1]) / (4 * h);
        track.samples.push_back(s);
    }
    return track;
}
} // namespace ride

// The lean and the acceleration along and across the travel, with the camera
// turned off the travel and tilted on the vehicle.
void testMotion()
{
    std::printf("  motion: lean and G about the travel, a turned and tilted mount\n");
    const ride::Ride weave{0.35};
    const orbiscore::MotionTrack m = orbiscore::BuildMotion(ride::record(weave, 90.0));
    CHECK(m.size() > 8900 && m.travelFit > 0.9);
    // Against the truth smoothed as the track is (0.25 s lean, 0.5 s G).
    std::vector<double> lean, lat, fwd;
    for (size_t i = 0; i < m.size(); ++i) {
        const double t = static_cast<double>(i) * m.stepSec;
        lean.push_back(weave.lean(t) / kDeg);
        lat.push_back(weave.speed(t) * weave.turn(t) / ride::kG);
        fwd.push_back(weave.accel(t) / ride::kG);
    }
    lean = orbiscore::GaussianSmooth(lean, m.stepSec, 0.25);
    lat = orbiscore::GaussianSmooth(lat, m.stepSec, 0.5);
    fwd = orbiscore::GaussianSmooth(fwd, m.stepSec, 0.5);
    double leanErr = 0, latErr = 0, fwdErr = 0, maxLean = 0;
    for (size_t i = 500; i + 500 < m.size(); ++i) { // the smoothing's ends aside
        leanErr = std::max(leanErr, std::fabs(m.leanDeg[i] - lean[i]));
        latErr = std::max(latErr, std::fabs(m.lateralG[i] - lat[i]));
        fwdErr = std::max(fwdErr, std::fabs(m.forwardG[i] - fwd[i]));
        maxLean = std::max(maxLean, std::fabs(lean[i]));
    }
    std::printf("    lean to %.1f deg off by %.2f, lateral G by %.3f, forward G by %.3f\n", maxLean,
                leanErr, latErr, fwdErr);
    CHECK(maxLean > 25.0);
    CHECK(leanErr < 2.5 && latErr < 0.04 && fwdErr < 0.04);

    // Straight on: nothing to fit the travel to, so the camera's forward --
    // 40 deg off it, so the speeding up shows mostly along it.
    const ride::Ride straight{0.0};
    const orbiscore::MotionTrack s = orbiscore::BuildMotion(ride::record(straight, 60.0));
    CHECK(s.size() > 5900 && s.travelFit == 0.0);
    double sLean = 0, sFwd = 0, sRatio = 0;
    for (size_t i = 500; i + 500 < s.size(); ++i) {
        const double t = static_cast<double>(i) * s.stepSec;
        sLean = std::max(sLean, double(std::fabs(s.leanDeg[i])));
        sFwd = std::max(
            sFwd, std::fabs(s.forwardG[i] - std::cos(40 * kDeg) * straight.accel(t) / ride::kG));
        sRatio = std::max(sRatio, double(std::fabs(s.forwardG[i])));
    }
    // The level is gravity averaged over ~20 s, where 60 s of speeding up and
    // slowing down every 23 s leave part of a cycle: ~0.7 deg, 0.012 g.
    CHECK(sLean < 0.5 && sFwd < 0.015 && sRatio > 0.02);

    orbiscore::ImuTrack noAccel = ride::record(weave, 5.0);
    for (orbiscore::ImuSample &x : noAccel.samples)
        x.accel[0] = x.accel[1] = x.accel[2] = 0.0;
    CHECK(orbiscore::BuildMotion(noAccel).empty());
    CHECK(orbiscore::BuildMotion({}).empty());

    // Stopped part-way (the app closing): asked again as it goes, and ends
    // empty at the next ask; never stopped, the same as without.
    const orbiscore::ImuTrack weaveTrack = ride::record(weave, 90.0);
    int asks = 0;
    CHECK(orbiscore::BuildMotion(weaveTrack, [&] { return ++asks >= 3; }).empty());
    CHECK(asks == 3);
    asks = 0;
    const orbiscore::MotionTrack whole = orbiscore::BuildMotion(weaveTrack, [&] {
        ++asks;
        return false;
    });
    const auto same = [](const std::vector<float> &a, const std::vector<float> &b) {
        return a.size() == b.size() &&
               std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
    };
    CHECK(asks > 3 && same(whole.leanDeg, m.leanDeg) && same(whole.forwardG, m.forwardG) &&
          same(whole.lateralG, m.lateralG) && whole.travelFit == m.travelFit);
}

// A stabilizer's build stopped part-way (a clip's settings changed again, the
// app closing): asked through every pass, not-ready at the first stop, and
// what it caches untouched -- the next build is the same as one never
// stopped. Never stopped, the same as without a stop.
void testStabilizerStop()
{
    std::printf("  stabilizer: a build stopped part-way\n");
    const orbiscore::ImuTrack track = ride::record(ride::Ride{0.35}, 90.0);
    const orbiscore::StabConfig level =
        orbiscore::StabConfig::preset(orbiscore::StabMode::HorizonLock);
    orbiscore::GyroStabilizer plain;
    plain.build(track, level);
    CHECK(plain.ready());
    const auto sameAs = [&](const orbiscore::GyroStabilizer &g) {
        int same = 0, looked = 0;
        for (double t = 0.0; t < 90.0; t += 0.45, ++looked) {
            float a[3][3], b[3][3];
            plain.correctionMatrix(t, a);
            g.correctionMatrix(t, b);
            same += std::memcmp(a, b, sizeof a) == 0;
        }
        return looked == 200 && same == looked;
    };

    int asks = 0;
    orbiscore::GyroStabilizer asked;
    asked.build(track, level, 0.0, [&] {
        ++asks;
        return false;
    });
    // The samples' passes, a few thousand samples apart, and the bias fit's
    // evaluations: some hundreds on 90 s of 1 kHz.
    std::printf("    %zu samples, %d asks\n", track.samples.size(), asks);
    CHECK(asks > static_cast<int>(track.samples.size() / 4096) * 4 && sameAs(asked));

    for (const int at : {1, asks / 3, asks - 1}) {
        int n = 0;
        orbiscore::GyroStabilizer g;
        g.build(track, level, 0.0, [&] { return ++n >= at; });
        float m[3][3];
        g.correctionMatrix(10.0, m);
        CHECK(n == at && !g.ready() && m[0][0] == 1.0f && m[0][1] == 0.0f && m[1][1] == 1.0f);
        g.build(track, level);
        CHECK(g.ready() && sameAs(g));
    }
}

// A GPS track timed by the camera's clock stamp, running behind the video by
// 2.1 s at the start and 1.5 s ten minutes later, lined up against the
// acceleration the IMU felt.
void testGpsAlignedByAcceleration()
{
    std::printf("  GPS lined up by the IMU's acceleration\n");
    const double step = 0.01, seconds = 600.0;
    // A speed that changes now and then, not in a repeating pattern.
    const auto speed = [](double t) {
        return 15.0 + 4.0 * std::sin(2 * kPi * t / 37.0) +
               2.5 * std::sin(2 * kPi * t / 13.3 + 1.0) + 1.5 * std::sin(2 * kPi * t / 5.9 + 2.0);
    };
    const auto behind = [&](double t) { return 2.1 - 0.6 * t / seconds; };
    std::vector<float> forwardG;
    for (double t = 0.0; t < seconds; t += step)
        forwardG.push_back(float((speed(t + 0.001) - speed(t - 0.001)) / 0.002 / ride::kG));
    orbiscore::GpsTrack track;
    track.clockStamped = true;
    for (double t = 0.4; t < seconds; t += 1.0) // a fix a second, stamped late
        track.fixes.push_back(
            {std::llround((t + behind(t)) * 1e3), 45.0, 7.0, speed(t), 90.0, 10.0});
    const auto fit = orbiscore::AlignGpsByAcceleration(track, forwardG, step);
    CHECK(fit && fit->shifts.size() >= 4);
    if (fit) {
        double worst = 0.0;
        for (double t = 30.0; t < seconds - 30.0; t += 10.0)
            worst = std::max(worst, std::fabs(fit->shiftAt(t) - behind(t)));
        std::printf("    shift off by %.0f ms at most\n", worst * 1e3);
        CHECK(worst < 0.08);
        CHECK(fit->videoMs(2500) == 2500 - std::llround(fit->shiftAt(2.5) * 1e3));
    }

    // Standing still, or a steady speed: nothing to match.
    orbiscore::GpsTrack steady = track;
    for (orbiscore::GpsFix &f : steady.fixes)
        f.speedMps = 0.0;
    CHECK(!orbiscore::AlignGpsByAcceleration(steady, forwardG, step));
    // A speed that has nothing to do with the IMU's.
    orbiscore::GpsTrack other = track;
    for (size_t i = 0; i < other.fixes.size(); ++i)
        other.fixes[i].speedMps = speed(3.7 * double(i) + 100.0);
    CHECK(!orbiscore::AlignGpsByAcceleration(other, forwardG, step));
    CHECK(!orbiscore::AlignGpsByAcceleration({}, forwardG, step));
}

// The Y'CbCr -> R'G'B' rows the viewport converts lens planes with must match
// the stitch's Vulkan ycbcr conversion for every matrix, range and depth.
// GoPro's GPMF framing, and the one detail of it a plausible reader gets
// wrong: the element count is 16-bit and its high byte shares the field a
// naive reader calls `size` (u16 LE), so the two readings agree while the
// count fits in 8 bits and disagree on the gyroscope — which carries 833 rows
// a sample, and is the stream the whole feature needs. A reader that then
// validates its payload ends stops walking and reports the gyro once per track
// instead of once per sample. Measured over 18 sensor-track blobs of the MAX
// clips: 527 tag boundaries land where they should for the naive reading,
// 829 for this one (docs/formats/gopro-max.md, *Telemetry*). The numbers are
// GS012267's first sensor sample.
namespace {

// Big endian, as GPMF writes its numbers.
Bytes beOf(uint64_t v, int n)
{
    Bytes b;
    for (int i = n - 1; i >= 0; --i)
        b.u8(uint8_t(v >> (8 * i)));
    return b;
}
Bytes be64b(uint64_t v) { return beOf(v, 8); }
Bytes be32b(uint32_t v) { return beOf(v, 4); }
Bytes be16b(uint16_t v) { return beOf(v, 2); }
Bytes f32b(float f)
{
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    return beOf(bits, 4);
}
Bytes gText(const char *s)
{
    Bytes b;
    for (; *s; ++s)
        b.u8(uint8_t(*s));
    return b;
}
// `count` rows of three big-endian int16, each axis one greater than the last
// so a wrong stride or byte order shows up.
Bytes gRows(uint16_t count, int16_t base)
{
    Bytes b;
    for (uint16_t i = 0; i < count; ++i)
        for (int k = 0; k < 3; ++k)
            b.raw(be16b(uint16_t(int16_t(base + k))).b);
    return b;
}

// tag | type | bytes per sample | count (u16 BE) | payload, padded to 4.
Bytes gScalar(const char *tag, char type, const Bytes &payload, uint16_t count = 1)
{
    Bytes b;
    for (int i = 0; i < 4; ++i)
        b.u8(uint8_t(tag[i]));
    b.u8(uint8_t(type)).u8(uint8_t(payload.b.size() / (count ? count : 1)));
    b.raw(be16b(count).b);
    Bytes p = payload;
    while (p.b.size() & 3)
        p.b.push_back(0);
    b.raw(p.b);
    return b;
}
// A nest: tag | 0 | structure size | repeat (u16 BE) | nested tags, the
// payload size × repeat bytes (GoPro's framing; the body is already a
// multiple of 4, so either structure size describes it).
Bytes gNest(const char *tag, const Bytes &body, uint8_t structSize = 1)
{
    Bytes b;
    for (int i = 0; i < 4; ++i)
        b.u8(uint8_t(tag[i]));
    b.u8(0).u8(structSize);
    b.raw(be16b(uint16_t(body.b.size() / structSize)).b);
    b.raw(body.b);
    return b;
}
Bytes gMtrx()
{
    const float m[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};
    Bytes b;
    for (int i = 0; i < 9; ++i)
        b.raw(f32b(m[i]).b);
    return b;
}

// One sensor sample: the accelerometer with its 209 rows and the gyroscope
// with 833 (past what fits in a byte), each its own STRM in the DEVC, and
// between them a tag of a type the parser doesn't know, which the walk steps
// over by its size. The gyroscope's STRM states its size in 4-byte
// structures, the others in bytes. A later sample of the same track: its
// streams' STMP `laterUs` on, and `before` samples' rows before it in TSMP.
// `orin` (the MAX2's) replaces each stream's MTRX with its ORIN.
Bytes gSensorSample(int64_t laterUs = 0, uint32_t before = 0, const char *orin = nullptr)
{
    Bytes accBody;
    accBody.raw(gScalar("STMP", 'J', be64b(uint64_t(170287 + laterUs))).b);
    accBody.raw(gScalar("TSMP", 'L', be32b(209 * (before + 1))).b);
    accBody.raw(gScalar("STNM", 'c', gText("Accelerometer")).b);
    if (orin)
        accBody.raw(gScalar("ORIN", 'c', gText(orin)).b);
    else
        accBody.raw(gScalar("MTRX", 'f', gMtrx()).b);
    accBody.raw(gScalar("SIUN", 'c', gText("m/s2")).b);
    accBody.raw(gScalar("SCAL", 's', be16b(417)).b);
    accBody.raw(gScalar("ACCL", 's', gRows(209, 3648), 209).b);

    // Its payload opens like a tag header, which must not matter: the walk
    // goes by the declared size.
    Bytes odd;
    odd.raw(gText("STRM").b).u8(0).u8(1).raw(be16b(4).b);
    Bytes oddBody;
    oddBody.raw(gScalar("STNM", 'c', gText("Odd")).b);
    oddBody.raw(gScalar("ODDD", '#', odd, 1).b);

    Bytes gyroBody;
    gyroBody.raw(gScalar("STMP", 'J', be64b(uint64_t(171973 + laterUs))).b);
    gyroBody.raw(gScalar("TSMP", 'L', be32b(833 * (before + 1))).b);
    gyroBody.raw(gScalar("STNM", 'c', gText("Gyroscope")).b);
    if (orin)
        gyroBody.raw(gScalar("ORIN", 'c', gText(orin)).b);
    else
        gyroBody.raw(gScalar("MTRX", 'f', gMtrx()).b);
    gyroBody.raw(gScalar("SIUN", 'c', gText("rad/s")).b);
    gyroBody.raw(gScalar("SCAL", 's', be16b(939)).b);
    gyroBody.raw(gScalar("GYRO", 's', gRows(833, 53), 833).b);

    Bytes devcBody;
    devcBody.raw(gScalar("DVID", 'L', be32b(1)).b);
    devcBody.raw(gScalar("DVNM", 'c', gText(orin ? "MAX2" : "GoPro Max")).b);
    devcBody.raw(gNest("STRM", accBody).b);
    devcBody.raw(gNest("STRM", oddBody).b);
    devcBody.raw(gNest("STRM", gyroBody, 4).b);
    return gNest("DEVC", devcBody);
}

// One sample of the MAX2's GPS stream: `rows` GPS9 records (its 32-byte row:
// latitude, longitude, altitude, the 2D and 3D speeds, days, seconds, DOP
// and fix, each row one greater in the fields that matter), SCALed per
// field as the file states them. `noFix` writes fix 0 in every row.
Bytes gGps9Sample(int32_t secs0, int rows, bool noFix = false)
{
    Bytes scal;
    for (uint32_t v : {10000000u, 10000000u, 1000u, 1000u, 100u, 1u, 1000u, 100u, 1u})
        scal.raw(be32b(v).b);
    Bytes gps;
    for (int r = 0; r < rows; ++r) {
        gps.raw(be32b(uint32_t(454273737 + 100 * r)).b);
        gps.raw(be32b(uint32_t(69892255 + 100 * r)).b);
        gps.raw(be32b(uint32_t(2529278 + 22 * r)).b);
        gps.raw(be32b(uint32_t(284 + 100 * r)).b);
        gps.raw(be32b(uint32_t(12 + r)).b);
        gps.raw(be32b(9845).b);
        gps.raw(be32b(uint32_t(secs0 + 100 * r)).b);
        gps.raw(be16b(135).b);
        gps.raw(be16b(noFix ? 0 : 3).b);
    }
    Bytes body;
    body.raw(gScalar("STMP", 'J', be64b(207554)).b);
    body.raw(gScalar("TSMP", 'L', be32b(uint32_t(rows))).b);
    body.raw(
        gScalar("STNM", 'c', gText("GPS (Lat., Long., Alt., 2D, 3D, days, secs, DOP, fix)")).b);
    body.raw(gScalar("SIUN", 'c', gText("degdegmm/sm/s")).b);
    body.raw(gScalar("SCAL", 'l', scal, 9).b);
    body.raw(gScalar("GPSA", 'F', gText("MSLV")).b);
    body.raw(gScalar("GPS9", '?', gps, uint16_t(rows)).b);
    Bytes devcBody;
    devcBody.raw(gNest("STRM", body).b);
    return gNest("DEVC", devcBody);
}

} // namespace

void testGoproGpmf()
{
    const Bytes one = gSensorSample();
    CHECK(orbiscore::WalkGpmf(one.b.data(), one.b.size(),
                              [](const orbiscore::GpmfEvent &) { return true; }));
    const auto sample = orbiscore::ParseGpmfSensorSample(one.b.data(), one.b.size());
    CHECK(sample.size() == 3);
    if (sample.size() == 3) {
        const auto &acc = sample[0];
        CHECK(acc.name == "Accelerometer" && acc.unit == "m/s2");
        CHECK(acc.stmpUs == 170287 && acc.tsmp == 209 && acc.scal == 417);
        CHECK(acc.dataTag == "ACCL" && acc.count == 209);
        CHECK(acc.rowsI16().size() == 209 * 3);
        CHECK(acc.rowsI16().size() >= 3 && acc.rowsI16()[0] == 3648 && acc.rowsI16()[1] == 3649 &&
              acc.rowsI16()[2] == 3650);
        CHECK(acc.hasMtrx && acc.mtrx[0] == 0.0 && acc.mtrx[1] == -1.0 && acc.mtrx[3] == 1.0 &&
              acc.mtrx[4] == 0.0 && acc.mtrx[8] == 1.0);
        CHECK(sample[1].name == "Odd" && sample[1].dataTag.empty());
        // The repeat count is 16 bits: 833 rows, not the 65 of its low byte.
        const auto &gyro = sample[2];
        CHECK(gyro.name == "Gyroscope" && gyro.unit == "rad/s");
        CHECK(gyro.stmpUs == 171973 && gyro.tsmp == 833 && gyro.scal == 939);
        CHECK(gyro.dataTag == "GYRO" && gyro.count == 833);
        CHECK(gyro.rowsI16().size() == 833 * 3);
        CHECK(!gyro.rowsI16().empty() && gyro.rowsI16()[0] == 53);
    }

    // Two samples back to back, each a top-level DEVC.
    Bytes two;
    two.raw(one.b);
    two.raw(one.b);
    const auto track = orbiscore::ParseGpmfSensorTrack(two.b.data(), two.b.size());
    CHECK(track.size() == 2);
    CHECK(track.size() == 2 && track[0].size() == 3 && track[1].size() == 3);
    CHECK(track.size() == 2 && track[1].size() == 3 && track[1][2].count == 833);

    // A sample cut short: the second DEVC's size runs past the buffer, so the
    // walk stops there and the first sample is all the track gives.
    const Bytes cut{std::vector<uint8_t>(two.b.begin(), two.b.end() - 16)};
    CHECK(!orbiscore::WalkGpmf(cut.b.data(), cut.b.size(),
                               [](const orbiscore::GpmfEvent &) { return true; }));
    CHECK(orbiscore::ParseGpmfSensorTrack(cut.b.data(), cut.b.size()).size() == 1);

    // Not GPMF at all: empty, rather than a walk off into the buffer.
    const Bytes junk = gText("AAAA");
    CHECK(orbiscore::ParseGpmfSensorTrack(junk.b.data(), junk.b.size()).empty());
    CHECK(orbiscore::ParseGpmfSensorSample(nullptr, 0).empty());

    // The MAX2's streams state ORIN instead of MTRX.
    const Bytes orin = gSensorSample(0, 0, "ZXY");
    const auto max2 = orbiscore::ParseGpmfSensorSample(orin.b.data(), orin.b.size());
    CHECK(max2.size() == 3);
    if (max2.size() == 3) {
        CHECK(max2[0].inputAxes == "ZXY" && !max2[0].hasMtrx);
        CHECK(max2[2].inputAxes == "ZXY" && !max2[2].hasMtrx);
    }
    CHECK(sample[0].inputAxes.empty() && sample[2].inputAxes.empty());
}

// The GoPro table and the file's own layout: the MAX's and the MAX2's 5.6K
// are rows (any case in the model's name); another model or size isn't, and
// gets the MAX's general IMU axes and lag (a MAX2's other mode keeps the
// MAX2's), with no layout, mode name or chapter length -- the reader then
// opens the clip as an untested mode or model. PMOD gives the layout a strip
// can hold, and nothing for one it can't.
void testGoproModes()
{
    bool known = false;
    const orbiscore::GoproMode &max = orbiscore::FindGoproMode("GoPro MAX", 4096, 1344, &known);
    CHECK(known && std::string(max.name) == "5.6K" && std::string(max.imuAxes) == "-y,x,z");
    CHECK((max.layout == orbiscore::EacLayout{1344, 1376, 64}) && max.pictureLagSec == 0.010);
    CHECK(max.layout.fits(4096));
    const orbiscore::GoproMode &max2 = orbiscore::FindGoproMode("MAX2", 4096, 1344, &known);
    // The MAX2's own row: its axes (measured on MAX2 footage, §4), the
    // file's PMOD layout, and a lag still the MAX's, so it stays untested.
    CHECK(known && std::string(max2.name) == "5.6K" && std::string(max2.imuAxes) == "-x,z,y");
    CHECK((max2.layout == orbiscore::EacLayout{1344, 1376, 64}) && max2.pictureLagSec == 0.010);
    CHECK(max2.chapterSec == 0.0 && max2.provisional);
    CHECK(max.chapterSec == 482.56 && !max.provisional);
    for (const orbiscore::GoproMode &row : orbiscore::GoproModes())
        CHECK(row.imuAxes && row.name);
    orbiscore::FindGoproMode("GoPro Max", 2944, 960, &known);
    CHECK(!known);
    // A MAX2 mode without a row keeps the MAX2's axes, not the MAX's.
    const orbiscore::GoproMode &max2Other = orbiscore::FindGoproMode("MAX2", 2944, 960, &known);
    CHECK(!known && std::string(max2Other.name).empty() && max2Other.layout.centre == 0);
    CHECK(std::string(max2Other.imuAxes) == "-x,z,y" && max2Other.provisional);
    CHECK(orbiscore::GoproModelMeasured("GoPro MAX") && orbiscore::GoproModelMeasured("MAX2"));

    const auto stated = orbiscore::LayoutFromPmod({32, 1408, 1376}, 4096, 1344);
    CHECK(stated && (*stated == orbiscore::EacLayout{1344, 1376, 64}));
    // The MAX2 states a fourth number, not understood, after the three.
    const auto max2Pmod = orbiscore::LayoutFromPmod({32, 1408, 1376, 32}, 4096, 1344);
    CHECK(max2Pmod && (*max2Pmod == orbiscore::EacLayout{1344, 1376, 64}));
    CHECK(!orbiscore::LayoutFromPmod({32, 1408, 1376}, 2944, 960)); // a 192 px wide centre face
    CHECK(!orbiscore::LayoutFromPmod({32, 1408}, 4096, 1344));
    CHECK(!orbiscore::LayoutFromPmod({0, 1408, 1376}, 4096, 1344));
    CHECK(!orbiscore::LayoutFromPmod({700, 1408, 1376}, 4096, 1344)); // overlap wider than face
}

// A GoPro file's motion from its sensor samples: the gyro's rate measured
// from the samples' clocks, the rows in body axes (MTRX applied, gyro raw /
// SCAL, accel raw / SCAL in g, the nearest accel row beside each gyro row),
// on the camera's clock, the row's axes, and one frame time per sample
// from its packet time, the row's lag later.
void testGoproImuTrack()
{
    const Bytes a = gSensorSample(), b = gSensorSample(1040000, 1);
    const std::vector<orbiscore::GpmfSample> samples = {
        orbiscore::ParseGpmfSensorSample(a.b.data(), a.b.size()),
        orbiscore::ParseGpmfSensorSample(b.b.data(), b.b.size())};
    const std::vector<int64_t> ptsUs = {0, 1001000};
    const double rate = 833e6 / 1040000.0;
    CHECK(std::abs(orbiscore::GoproGyroRateHz(samples, ptsUs) - rate) < 1e-9);
    CHECK(orbiscore::GoproGyroRateHz({samples[0]}, {0}) == 0.0);

    const orbiscore::GoproMode &max = orbiscore::FindGoproMode("GoPro Max", 4096, 1344);
    std::string err;
    const auto track = orbiscore::MakeGoproImuTrack(samples, ptsUs, max, err);
    CHECK(track && err.empty());
    if (!track)
        return;
    CHECK(track->samples.size() == 2 * 833 && track->axisMap == "-y,x,z");
    bool ascending = true;
    for (size_t i = 1; i < track->samples.size(); ++i)
        ascending = ascending && track->samples[i].timestamp > track->samples[i - 1].timestamp;
    CHECK(ascending && track->samples[0].timestamp == 171973);
    // Row 833 starts the second sample at its own STMP.
    CHECK(track->samples[833].timestamp == 171973 + 1040000);
    // MTRX turns sensor (x, y, z) into body (-y, x, z).
    const orbiscore::ImuSample &s0 = track->samples[0];
    const double kG = 9.80665;
    CHECK(std::abs(s0.gyro[0] - -54.0 / 939) < 1e-12 && std::abs(s0.gyro[1] - 53.0 / 939) < 1e-12 &&
          std::abs(s0.gyro[2] - 55.0 / 939) < 1e-12);
    CHECK(std::abs(s0.accel[0] - -3649.0 / 417 / kG) < 1e-12 &&
          std::abs(s0.accel[1] - 3648.0 / 417 / kG) < 1e-12 &&
          std::abs(s0.accel[2] - 3650.0 / 417 / kG) < 1e-12);
    CHECK(track->frameTimes.size() == 2 && track->hasOffset && track->captureScale == 1.0);
    if (track->frameTimes.size() == 2) {
        CHECK(track->frameTimes[0].videoSec == 0.0 && track->frameTimes[0].trackSec == 0.010);
        CHECK(track->frameTimes[1].videoSec == 1.001 &&
              std::abs(track->frameTimes[1].trackSec - (1.04 + 0.010)) < 1e-12);
        CHECK(track->offsetSec == track->frameTimes[0].trackSec);
    }

    // A stream without MTRX states ORIN instead (the MAX2's "ZXY"): the
    // stored (x, y, z) become body (y, z, x).
    const Bytes o = gSensorSample(0, 0, "ZXY");
    const Bytes o2 = gSensorSample(1040000, 1, "ZXY");
    const std::vector<orbiscore::GpmfSample> orinSamples = {
        orbiscore::ParseGpmfSensorSample(o.b.data(), o.b.size()),
        orbiscore::ParseGpmfSensorSample(o2.b.data(), o2.b.size())};
    const auto orinTrack = orbiscore::MakeGoproImuTrack(orinSamples, ptsUs, max, err);
    CHECK(orinTrack && !orinTrack->samples.empty());
    if (orinTrack && !orinTrack->samples.empty()) {
        const orbiscore::ImuSample &o0 = orinTrack->samples[0];
        CHECK(std::abs(o0.gyro[0] - 54.0 / 939) < 1e-12 &&
              std::abs(o0.gyro[1] - 55.0 / 939) < 1e-12 &&
              std::abs(o0.gyro[2] - 53.0 / 939) < 1e-12);
        CHECK(std::abs(o0.accel[0] - 3649.0 / 417 / kG) < 1e-12 &&
              std::abs(o0.accel[1] - 3650.0 / 417 / kG) < 1e-12 &&
              std::abs(o0.accel[2] - 3648.0 / 417 / kG) < 1e-12);
    }
    // The MAX2's row turns that body onto the sphere by its own map.
    const auto orinMax2 = orbiscore::MakeGoproImuTrack(
        orinSamples, ptsUs, orbiscore::FindGoproMode("MAX2", 4096, 1344), err);
    CHECK(orinMax2 && orinMax2->axisMap == "-x,z,y");

    // No gyroscope in the samples: nothing, and why.
    std::vector<orbiscore::GpmfSample> accelOnly = samples;
    for (orbiscore::GpmfSample &s : accelOnly)
        std::erase_if(s, [](const orbiscore::GpmfStream &st) { return st.dataTag == "GYRO"; });
    CHECK(!orbiscore::MakeGoproImuTrack(accelOnly, ptsUs, max, err) && !err.empty());
}

// The MAX2's GPS9 stream: each row's nine values scaled by their own SCAL,
// the fix filtering the rows without one, and the fixes timed in video time
// from their packet's time by their clock stamps' distance from its first.
void testGoproGps()
{
    const Bytes a = gGps9Sample(44279000, 3);
    const Bytes b = gGps9Sample(44280000, 2);
    const std::vector<orbiscore::GpmfSample> samples = {
        orbiscore::ParseGpmfSensorSample(a.b.data(), a.b.size()),
        orbiscore::ParseGpmfSensorSample(b.b.data(), b.b.size())};
    const std::vector<int64_t> ptsUs = {0, 1000000};
    CHECK(orbiscore::GoproGpsRecords(samples) == 5);
    CHECK(samples.size() == 2 && samples[0].size() == 1 && samples[0][0].scales.size() == 9 &&
          samples[0][0].scales[0] == 1e7 && samples[0][0].scales[6] == 1000.0);

    std::string err;
    const auto track = orbiscore::MakeGoproGpsTrack(samples, ptsUs, err);
    CHECK(track && err.empty());
    if (!track)
        return;
    CHECK(track->fixes.size() == 5);
    if (track->fixes.size() != 5)
        return;
    const int64_t wantMs[5] = {0, 100, 200, 1000, 1100};
    for (size_t i = 0; i < 5; ++i)
        CHECK(track->fixes[i].timeMs == wantMs[i]);
    const orbiscore::GpsFix &f0 = track->fixes[0];
    CHECK(std::abs(f0.latitude - 45.4273737) < 1e-9 && std::abs(f0.longitude - 6.9892255) < 1e-9 &&
          std::abs(f0.altitudeM - 2529.278) < 1e-9 && std::abs(f0.speedMps - 0.284) < 1e-12 &&
          std::isnan(f0.headingDeg));
    const orbiscore::GpsFix &f1 = track->fixes[1];
    CHECK(std::abs(f1.speedMps - 0.384) < 1e-12);
    // North-east at the same rate in both: ~35 degrees clockwise from north.
    CHECK(std::abs(f1.headingDeg - 35.0) < 1.0);

    // A stream whose rows never locked: records, but no track.
    const Bytes noFix = gGps9Sample(44279000, 3, true);
    const std::vector<orbiscore::GpmfSample> noFixSamples = {
        orbiscore::ParseGpmfSensorSample(noFix.b.data(), noFix.b.size())};
    CHECK(orbiscore::GoproGpsRecords(noFixSamples) == 3);
    CHECK(!orbiscore::MakeGoproGpsTrack(noFixSamples, {0}, err) && !err.empty());

    // No GPS stream at all (the sensor sample above): neither records nor track.
    const Bytes plain = gSensorSample();
    const std::vector<orbiscore::GpmfSample> plainSamples = {
        orbiscore::ParseGpmfSensorSample(plain.b.data(), plain.b.size())};
    CHECK(orbiscore::GoproGpsRecords(plainSamples) == 0);
    CHECK(!orbiscore::MakeGoproGpsTrack(plainSamples, {0}, err) && !err.empty());
}

// The GoPro MAX's in-camera cubemap: the two strips' faces onto the sphere.
// What this pins is the layout docs/formats/gopro-max.md measured on real
// clips -- each strip is SIDE | CENTRE | SIDE (4096 = 1376 | 1344 | 1376),
// one stream carries the front belt (FRONT/LEFT/RIGHT) and the other the
// back belt (BACK/TOP/DOWN), DOWN/BACK/TOP stored turned, and each side face
// cut at the lens boundary with the 64 px both lenses see between its
// halves, cross-faded -- plus the face ids the seam metric reads back. All
// synthetic, so it needs no clip; camera_test measures the real picture.
void testEacCube()
{
    const int SW = 4096, SH = 1344; // the 5.6K layout
    const int SIDE = 1376, CENTRE = 1344, SPAN = 1312, OVERLAP = 64;
    const orbiscore::EacLayout L{CENTRE, SIDE, OVERLAP};
    const int OW = 720, OH = 360; // 2 px a degree

    {
        orbiscore::EacCubeStitcher st;
        CHECK(st.configure(SW, SH, L, OW, OH));
        CHECK(st.outWidth() == OW && st.outHeight() == OH);
        CHECK(st.centreWidth() == CENTRE && st.sideSpan() == SPAN && st.overlap() == OVERLAP);
        // A layout the strip can't hold: widths that don't add up to it,
        // no overlap, or an overlap as wide as the face.
        orbiscore::EacCubeStitcher bad;
        CHECK(!bad.configure(SW + 1, SH, L, OW, OH));
        CHECK(!bad.configure(SW, SH, {CENTRE, SIDE + 1, OVERLAP}, OW, OH));
        CHECK(!bad.configure(SW, SH, {CENTRE, SIDE, 0}, OW, OH));
        CHECK(!bad.configure(SW, SH, {CENTRE, SIDE, SIDE / 2}, OW, OH));
        // Another layout of the same strip is taken as given: the centre
        // face where it says.
        orbiscore::EacCubeStitcher other;
        CHECK(other.configure(SW, SH, {1296, 1400, 80}, OW, OH));
        CHECK(other.centreWidth() == 1296 && other.sideSpan() == 1320 && other.overlap() == 80);
    }

    // Each strip region a flat level, so a direction's level says which
    // stream and region it was read from.
    auto flat = [](orbiscore::Image &img, int left, int centre, int right) {
        img.alloc(SW, SH);
        for (int y = 0; y < SH; ++y)
            for (int x = 0; x < SW; ++x) {
                const int v = x < SIDE ? left : (x < SIDE + CENTRE ? centre : right);
                uint8_t *p = &img.rgb[(size_t(y) * SW + x) * 3];
                p[0] = p[1] = p[2] = uint8_t(v);
            }
    };
    orbiscore::Image a, b;
    flat(a, 20, 40, 60);
    flat(b, 100, 120, 140);

    orbiscore::EacCubeStitcher st;
    CHECK(st.configure(SW, SH, L, OW, OH));
    orbiscore::Image eq;
    std::vector<int16_t> owner(size_t(OW) * OH);
    st.renderEquirect(a, b, eq, owner.data());
    CHECK(eq.w == OW && eq.h == OH);

    auto at = [&](double lonDeg, double latDeg) {
        int x = int(std::lround((lonDeg / 360.0 + 0.5) * OW - 0.5));
        const int y = int(std::lround((0.5 - latDeg / 180.0) * OH - 0.5));
        return size_t(y) * OW + size_t((x % OW + OW) % OW);
    };
    auto level = [&](double lonDeg, double latDeg) { return int(eq.rgb[at(lonDeg, latDeg) * 3]); };
    auto face = [&](double lonDeg, double latDeg) { return int(owner[at(lonDeg, latDeg)]); };
    using F = orbiscore::EacCubeStitcher;

    // Stream 0 (a) carries LEFT | FRONT | RIGHT, stream 1 (b) DOWN | BACK |
    // TOP: measured against FFmpeg's gopromax stitch.
    CHECK(level(0, 0) == 40 && face(0, 0) == F::kFront);
    CHECK(level(-90, 0) == 20 && face(-90, 0) == F::kLeft);
    CHECK(level(90, 0) == 60 && face(90, 0) == F::kRight);
    CHECK(level(180, 0) == 120 && face(180, 0) == F::kBack);
    CHECK(level(0, -89) == 100 && face(0, -89) == F::kDown);
    CHECK(level(0, 89) == 140 && face(0, 89) == F::kTop);
    CHECK(face(44, 0) == F::kFront && face(46, 0) == F::kRight);

    // The orientation of every face: a strip whose pixel says where in the
    // strip it is (x in R/G, y in B, coarse), read back at a direction and
    // compared with where the measured map puts that direction. Checked at
    // the centre of each face and towards two of its edges.
    auto coded = [](orbiscore::Image &img) {
        img.alloc(SW, SH);
        for (int y = 0; y < SH; ++y)
            for (int x = 0; x < SW; ++x) {
                uint8_t *p = &img.rgb[(size_t(y) * SW + x) * 3];
                p[0] = uint8_t(x / 16); // 0..255 along the strip
                p[1] = uint8_t(x % 16 * 16);
                p[2] = uint8_t(y * 255 / (SH - 1));
            }
    };
    coded(a);
    coded(b);
    st.renderEquirect(a, b, eq, nullptr, /*blend=*/false);
    auto stripX = [&](double lon, double lat) { return eq.rgb[at(lon, lat) * 3] * 16.0; };
    auto stripY = [&](double lon, double lat) {
        return eq.rgb[at(lon, lat) * 3 + 2] / 255.0 * (SH - 1);
    };
    // FRONT upright: lon runs with the strip's x, up is its first row.
    CHECK(std::abs(stripX(0, 0) - (SIDE + CENTRE / 2.0)) < 24);
    CHECK(stripX(30, 0) > stripX(-30, 0) + 400);
    CHECK(stripY(0, 30) < stripY(0, -30) - 400);
    // RIGHT runs on from FRONT towards the back; LEFT ends where FRONT starts.
    CHECK(stripX(80, 0) < stripX(120, 0));
    CHECK(stripX(-120, 0) < stripX(-80, 0) && stripX(-80, 0) < SIDE);
    // BACK is turned: going up (towards TOP) runs along the strip's x, and
    // lon runs down its rows.
    CHECK(stripX(180, 30) > stripX(180, -30) + 400);
    CHECK(std::abs(stripY(150, 0) - stripY(-150, 0)) > 400);

    // The lens boundary at the middle of every side face: each half where
    // the measured map puts it, the overlap between them. At lon 90 (RIGHT's
    // middle) the hard cut reads the strip just before 2720 + 656 or just
    // after 2720 + 720 -- never inside the overlap.
    {
        const double x89 = stripX(89, 0), x91 = stripX(91, 0);
        CHECK(std::abs(x89 - (SIDE + CENTRE + SPAN / 2.0)) < 24);
        CHECK(std::abs(x91 - (SIDE + CENTRE + SPAN / 2.0 + OVERLAP)) < 24);
    }

    // The cross-fade: a strip whose overlap holds 200 and is 0 elsewhere --
    // the blend reads the overlap near each lens boundary, so the picture
    // lifts there, peaks at the boundary, and nowhere on the front or back.
    auto overlapOnly = [&](orbiscore::Image &img) {
        img.alloc(SW, SH);
        for (int y = 0; y < SH; ++y)
            for (int x = 0; x < SW; ++x) {
                const int lx = x < SIDE ? x : x - SIDE - CENTRE;
                const bool inOv =
                    (x < SIDE || x >= SIDE + CENTRE) && lx >= SPAN / 2 && lx < SPAN / 2 + OVERLAP;
                uint8_t *p = &img.rgb[(size_t(y) * SW + x) * 3];
                p[0] = p[1] = p[2] = inOv ? 200 : 0;
            }
    };
    overlapOnly(a);
    overlapOnly(b);
    orbiscore::Image soft, hard;
    st.renderEquirect(a, b, soft);
    st.renderEquirect(a, b, hard, nullptr, /*blend=*/false);
    auto lv = [&](const orbiscore::Image &img, double lon, double lat) {
        return int(img.rgb[at(lon, lat) * 3]);
    };
    CHECK(lv(hard, 89, 0) == 0 && lv(hard, 91, 0) == 0); // hard cut: no overlap read
    // The blend reads it: at the boundary each half reaches the overlap's
    // edge (half its level), and a degree on one half is inside it. The fade
    // spans the overlap, half of it (~2.2 deg) each side of the boundary:
    // three degrees off it, one lens alone again.
    CHECK(lv(soft, 90, 0) > 60 && lv(soft, 91, 0) > 20 && lv(soft, 89, 0) > 20);
    CHECK(lv(soft, 93, 0) == 0 && lv(soft, 87, 0) == 0);
    CHECK(lv(soft, -90, 0) > 60 && lv(soft, 0, 89.9) > 0);
    CHECK(lv(soft, 0, 0) == 0 && lv(soft, 180, 0) == 0);
    CHECK(lv(soft, 80, 0) == 0); // 10 deg off the boundary: one lens alone

    // The seam ratio: nothing to say about a strip that isn't a belt.
    {
        orbiscore::Image small, other;
        small.alloc(2048, SH);
        other.alloc(2048, SH);
        CHECK(std::isnan(orbiscore::EacCubeStitcher::SeamRatio(small, other, L)));
    }
}

void testYcbcrRows()
{
    using orbiscore::YcbcrMatrix;
    // BT.709 full range, 8-bit: the X5's, and the constants the viewport used
    // before the conversion came from the stream.
    float r[3][4];
    orbiscore::YcbcrToRgbRows({YcbcrMatrix::Bt709, true}, 8, r);
    CHECK(near(r[0][0], 1.0, 1e-6) && near(r[0][1], 0.0, 1e-6) && near(r[0][2], 1.5748, 1e-4));
    CHECK(near(r[1][1], -0.1873, 1e-4) && near(r[1][2], -0.4681, 1e-4));
    CHECK(near(r[2][1], 1.8556, 1e-4) && near(r[2][2], 0.0, 1e-6));
    CHECK(near(r[0][3], -1.5748 * 128.0 / 255.0, 1e-4));

    struct Weights {
        YcbcrMatrix m;
        double kr, kb;
    };
    for (const Weights w :
         {Weights{YcbcrMatrix::Bt601, 0.299, 0.114}, Weights{YcbcrMatrix::Bt709, 0.2126, 0.0722},
          Weights{YcbcrMatrix::Bt2020, 0.2627, 0.0593}}) {
        for (const bool full : {false, true}) {
            for (const int depth : {8, 10}) {
                orbiscore::YcbcrToRgbRows({w.m, full}, depth, r);
                const double step = depth == 8 ? 1.0 : 4.0;
                const double maxCode = depth == 8 ? 255.0 : 1023.0;
                // A code value as the plane's texel reads it (10-bit: P010).
                const auto texel = [&](double code) {
                    return depth == 8 ? code / 255.0 : code * 64.0 / 65535.0;
                };
                // Encode R'G'B' as the stream would, then convert back.
                const auto roundTrip = [&](double R, double G, double B, double out[3]) {
                    const double y = w.kr * R + (1 - w.kr - w.kb) * G + w.kb * B;
                    const double cb = (B - y) / (2 * (1 - w.kb));
                    const double cr = (R - y) / (2 * (1 - w.kr));
                    const double yc = full ? y * maxCode : 16 * step + 219 * step * y;
                    const double cs = full ? maxCode : 224 * step;
                    const double t[3] = {texel(yc), texel(128 * step + cs * cb),
                                         texel(128 * step + cs * cr)};
                    for (int i = 0; i < 3; ++i)
                        out[i] = r[i][0] * t[0] + r[i][1] * t[1] + r[i][2] * t[2] + r[i][3];
                };
                const double colours[][3] = {{0, 0, 0}, {1, 1, 1}, {1, 0, 0},
                                             {0, 1, 0}, {0, 0, 1}, {0.2, 0.5, 0.8}};
                for (const auto &c : colours) {
                    double out[3];
                    roundTrip(c[0], c[1], c[2], out);
                    for (int i = 0; i < 3; ++i)
                        CHECK(near(out[i], c[i], 1e-5));
                }
            }
        }
    }
}

// An MP4's box tree for a clip report: containers descended into (a sample
// entry's codec box too), many boxes of one type counted past the limit,
// small leaves' bytes kept, and where bytes stop reading as boxes.
void testMp4BoxTree()
{
    const auto box = [](const char *type, const std::vector<uint8_t> &payload) {
        Bytes h;
        const uint32_t size = uint32_t(8 + payload.size());
        h.u8(uint8_t(size >> 24)).u8(uint8_t(size >> 16)).u8(uint8_t(size >> 8)).u8(uint8_t(size));
        h.raw(std::vector<uint8_t>(type, type + 4)).raw(payload);
        return h.b;
    };
    Bytes udta;
    udta.raw(box("\xa9xyz", std::vector<uint8_t>(12, 'x')));
    for (int i = 0; i < 20; ++i)
        udta.raw(box("free", {}));
    Bytes avc1;
    avc1.raw(std::vector<uint8_t>(78, 0)).raw(box("avcC", {1, 2, 3}));
    Bytes stsd;
    stsd.u32(0).u32(0x01000000).raw(box("avc1", avc1.b));
    Bytes moovBody;
    moovBody.raw(box("udta", udta.b))
        .raw(box("trak", box("mdia", box("minf", box("stbl", box("stsd", stsd.b))))));
    Bytes file;
    file.raw(box("ftyp", std::vector<uint8_t>(8, 'f')))
        .raw(box("moov", moovBody.b))
        .raw(box("mdat", std::vector<uint8_t>(100, 0)));
    const size_t boxesEnd = file.b.size();
    file.raw(std::vector<uint8_t>(50, 0xff)); // a trailer: no box
    const std::string path =
        (std::filesystem::temp_directory_path() / "orbis_box_tree.mp4").string();
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(file.b.data()), std::streamsize(file.b.size()));
    }
    const auto tree = orbiscore::ReadMp4BoxTree(path, 600, 16, 256);
    CHECK(tree.has_value());
    if (tree) {
        CHECK(tree->boxesEnd == int64_t(boxesEnd) && tree->fileSize == int64_t(file.b.size()));
        CHECK(!tree->truncated);
        int frees = 0, summaries = 0;
        bool xyz = false, avcC = false;
        for (const auto &b : tree->boxes) {
            if (b.type == "free" && b.moreOfType == 0)
                ++frees;
            if (b.type == "free" && b.moreOfType > 0) {
                ++summaries;
                CHECK(b.moreOfType == 4 && b.size == 4 * 8 && b.depth == 2);
            }
            if (b.type == "\xa9xyz")
                xyz = b.content.size() == 12 && b.depth == 2;
            if (b.type == "avcC")
                avcC = b.depth == 7 && b.content == std::vector<uint8_t>{1, 2, 3};
        }
        CHECK(frees == 16 && summaries == 1 && xyz && avcC);
        CHECK(tree->boxes.front().type == "ftyp" && tree->boxes.front().content.size() == 8);
    }
    // A cap on the listing: what's past it isn't listed, and says so.
    const auto few = orbiscore::ReadMp4BoxTree(path, 3);
    CHECK(few && few->truncated && few->boxes.size() == 3);
    std::filesystem::remove(path);
    CHECK(!orbiscore::ReadMp4BoxTree(path));
}

// The video track's frame rate from the MP4's header, for the tools that
// read only the metadata: the `vide` track, not the first, at its timescale
// over the duration most samples have; mdhd's version 1 times are 64-bit.
void testMp4VideoFrameRate()
{
    std::printf("  MP4 video frame rate\n");
    const auto be32 = [](Bytes &b, uint32_t v) {
        b.u8(uint8_t(v >> 24)).u8(uint8_t(v >> 16)).u8(uint8_t(v >> 8)).u8(uint8_t(v));
    };
    const auto box = [&](const char *type, const std::vector<uint8_t> &payload) {
        Bytes h;
        be32(h, uint32_t(8 + payload.size()));
        h.raw(std::vector<uint8_t>(type, type + 4)).raw(payload);
        return h.b;
    };
    const auto trak = [&](const char *handler, uint8_t version, uint32_t timescale,
                          std::vector<std::pair<uint32_t, uint32_t>> stts) {
        Bytes hdlr;
        hdlr.u32(0)
            .u32(0)
            .raw(std::vector<uint8_t>(handler, handler + 4))
            .raw(std::vector<uint8_t>(12, 0));
        Bytes mdhd;
        mdhd.u8(version)
            .raw(std::vector<uint8_t>(3, 0))
            .raw(std::vector<uint8_t>(version == 1 ? 16 : 8, 0));
        be32(mdhd, timescale);
        mdhd.raw(std::vector<uint8_t>(version == 1 ? 8 : 4, 0)).u32(0);
        Bytes table;
        table.u32(0);
        be32(table, uint32_t(stts.size()));
        for (const auto &[count, delta] : stts) {
            be32(table, count);
            be32(table, delta);
        }
        Bytes mdia;
        mdia.raw(box("mdhd", mdhd.b))
            .raw(box("hdlr", hdlr.b))
            .raw(box("minf", box("stbl", box("stts", table.b))));
        return box("trak", box("mdia", mdia.b));
    };
    const auto write = [&](const char *name, const std::vector<uint8_t> &moov) {
        Bytes file;
        file.raw(box("ftyp", std::vector<uint8_t>(8, 'f')))
            .raw(box("mdat", std::vector<uint8_t>(64, 0)));
        if (!moov.empty())
            file.raw(box("moov", moov));
        file.raw(std::vector<uint8_t>(40, 0xff)); // a trailer: no box
        const std::string path = (std::filesystem::temp_directory_path() / name).string();
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(file.b.data()), std::streamsize(file.b.size()));
        return path;
    };
    Bytes ntsc; // sound first, then 29.97 fps video with a longer first frame
    ntsc.raw(trak("soun", 0, 48000, {{100, 1024}}))
        .raw(trak("vide", 0, 30000, {{1, 1500}, {99, 1001}}));
    const std::string a = write("orbis_fps_ntsc.mp4", ntsc.b);
    CHECK(std::fabs(orbiscore::ReadMp4VideoFrameRate(a) - 30000.0 / 1001.0) < 1e-9);
    const std::string b = write("orbis_fps_v1.mp4", trak("vide", 1, 90000, {{50, 3600}}));
    CHECK(std::fabs(orbiscore::ReadMp4VideoFrameRate(b) - 25.0) < 1e-9);
    // No video track, no moov, no file: 0.
    const std::string c = write("orbis_fps_sound.mp4", trak("soun", 0, 48000, {{100, 1024}}));
    CHECK(orbiscore::ReadMp4VideoFrameRate(c) == 0.0);
    const std::string d = write("orbis_fps_none.mp4", {});
    CHECK(orbiscore::ReadMp4VideoFrameRate(d) == 0.0);
    for (const std::string &p : {a, b, c, d})
        std::filesystem::remove(p);
    CHECK(orbiscore::ReadMp4VideoFrameRate("/nonexistent/clip.mp4") == 0.0);
}

// A protobuf message decoded without its schema: text stays text (even
// text that would parse as fields), nested messages are decoded, other
// bytes stay bytes, and a buffer that isn't a whole message is refused.
void testSchemalessProtobuf()
{
    Bytes inner;
    inner.pbVarint(1, 3840).pbVarint(2, 3840);
    Bytes msg;
    msg.pbString(2, "Insta360 X5").pbVarint(24, 146623515).pbDouble(25, 21.244);
    msg.pbBytes(19, inner.b).pbBytes(31, {0xff, 0xfe, 0x00, 0x01}).pbFloat(9, 1.5f);
    const auto fields = orbiscore::DecodeProtobuf(msg.b);
    CHECK(fields && fields->size() == 6);
    if (fields && fields->size() == 6) {
        const auto &f = *fields;
        CHECK(f[0].number == 2 && f[0].isText && !f[0].isMessage &&
              std::string(f[0].bytes.begin(), f[0].bytes.end()) == "Insta360 X5");
        CHECK(f[1].number == 24 && f[1].wireType == 0 && f[1].varint == 146623515);
        CHECK(f[2].wireType == 1 && f[2].bytes.size() == 8);
        CHECK(f[3].isMessage && f[3].message.size() == 2 && f[3].message[1].varint == 3840);
        CHECK(!f[4].isMessage && !f[4].isText && f[4].bytes.size() == 4);
        CHECK(f[5].wireType == 5 && f[5].number == 9);
    }
    std::vector<uint8_t> cut = msg.b;
    cut.pop_back();
    CHECK(!orbiscore::DecodeProtobuf(cut));
    CHECK(!orbiscore::DecodeProtobuf({0x00, 0x01})); // field 0
    CHECK(!orbiscore::DecodeProtobuf({0x0b}));       // a group
    CHECK(orbiscore::DecodeProtobuf({}).has_value() && orbiscore::DecodeProtobuf({})->empty());
    CHECK(orbiscore::IsPrintableText({'a', 0xc3, 0xa9, '\n'}));
    CHECK(!orbiscore::IsPrintableText({'a', 0xc3}) && !orbiscore::IsPrintableText({'a', 0x01}) &&
          !orbiscore::IsPrintableText({}));
}

// Warnings reach the innermost capture of their thread, and stderr.
void testLogCapture()
{
    orbiscore::Warn("orbiscore_test: a warning nobody captures (expected)\n");
    orbiscore::LogCapture outer;
    orbiscore::Warn("outer %d\n", 1);
    {
        orbiscore::LogCapture inner;
        orbiscore::Warn("inner %s", "two");
        CHECK(inner.lines() == std::vector<std::string>{"inner two"});
    }
    orbiscore::Warn("outer %d\n", 3);
    CHECK((outer.lines() == std::vector<std::string>{"outer 1", "outer 3"}));
}

// The IMU axis map and lag from synthetic picture turns: the gyro turned
// by a known map and shifted by a known lag; and a picture that turns with
// none of the gyro's motion gives no fit.
void testAxisMapFit()
{
    // BestRotation recovers a rotation from the vectors it moved.
    {
        const double ang = 0.7, c = std::cos(ang), s = std::sin(ang);
        const double Rz[9] = {c, -s, 0, s, c, 0, 0, 0, 1};
        const double vs[4][3] = {{1, 0, 0}, {0, 1, 0}, {0.3, 0.2, 0.9}, {-0.5, 0.4, 0.1}};
        double S[9] = {};
        for (const auto &a : vs) {
            double b[3];
            for (int r = 0; r < 3; ++r)
                b[r] = Rz[3 * r] * a[0] + Rz[3 * r + 1] * a[1] + Rz[3 * r + 2] * a[2];
            for (int r = 0; r < 3; ++r)
                for (int k = 0; k < 3; ++k)
                    S[3 * r + k] += a[r] * b[k];
        }
        double R[9];
        orbiscore::BestRotation(S, R);
        for (int i = 0; i < 9; ++i)
            CHECK(near(R[i], Rz[i], 1e-9));
    }
    // A camera turning about all three axes in turn, the gyro at 1 kHz.
    orbiscore::ImuTrack track;
    const auto omega = [](double t, double w[3]) {
        w[0] = 0.8 * std::sin(2.0 * t) * (std::fmod(t, 6.0) < 2.0 ? 1.0 : 0.2);
        w[1] = 0.6 * std::sin(3.1 * t + 1.0) *
               (std::fmod(t, 6.0) >= 2.0 && std::fmod(t, 6.0) < 4.0 ? 1.0 : 0.2);
        w[2] = 0.7 * std::sin(2.6 * t + 2.0) * (std::fmod(t, 6.0) >= 4.0 ? 1.0 : 0.2);
    };
    for (int i = 0; i < 13000; ++i) {
        orbiscore::ImuSample s;
        s.timestamp = 5000000 + uint64_t(i) * 1000;
        omega(i * 1e-3, s.gyro);
        track.samples.push_back(s);
    }
    track.offsetSec = 0.5; // video 0 is half a second into the track
    // "z,-x,-y": sphere x = sensor z, y = -sensor x, z = -sensor y.
    const auto toSphere = [](const double g[3], double out[3]) {
        out[0] = g[2];
        out[1] = -g[0];
        out[2] = -g[1];
    };
    const double lagSec = 0.012; // the picture's motion shows 12 ms later on the gyro
    std::vector<orbiscore::ImageTurn> turns;
    for (int f = 0; f < 300; ++f) {
        orbiscore::ImageTurn t;
        t.t0 = f / 30.0;
        t.t1 = (f + 1) / 30.0;
        double g[3] = {0, 0, 0};
        for (double x = t.t0; x < t.t1; x += 1e-4) {
            double w[3];
            omega(0.5 + x + lagSec, w);
            for (int k = 0; k < 3; ++k)
                g[k] += w[k] * 1e-4;
        }
        toSphere(g, t.rot);
        turns.push_back(t);
    }
    const auto fit = orbiscore::FitImuAxisMap(track, turns);
    CHECK(fit.ok && fit.axisMap == "z,-x,-y");
    CHECK(near(fit.lagMs, 12.0, 1.01) && fit.explained > 0.99 && fit.offPermutationDeg < 1.0);
    CHECK(near(fit.gyroScale, 1.0, 0.02));
    // Mirrored in time (the picture's turns reversed): no map explains it.
    std::vector<orbiscore::ImageTurn> wrong = turns;
    for (size_t i = 0; i < wrong.size(); ++i)
        for (int k = 0; k < 3; ++k)
            wrong[i].rot[k] = turns[wrong.size() - 1 - i].rot[k];
    CHECK(!orbiscore::FitImuAxisMap(track, wrong).ok);
    CHECK(!orbiscore::FitImuAxisMap(track, {}).ok);
}

int main()
{
    testExtendedCalibration();
    testX4AirCalibration();
    testVideoWindow();
    testCalibrationV3();
    testParametersCalibration();
    testFrameCutsBand();
    testExtrinsicsOrder();
    testMeiProjection();
    testThetaPolyProjection();
    testLensMask();
    testDjiMeta();
    testDjiModels();
    testDjiAttitudeTrack();
    testDjiLens();
    testDjiGpsTrack();
    testLensProfile();
    testLinearAlgebra();
    testSyntheticRender();
    testSeamDepthGeometry();
    testSeamPatchScore();
    testSeamDepthWindow();
    testSeamDepthUniqueness();
    testSeamWindowPathIndependence();
    testSeamAlignment();
    testSeamAlignmentFarOff();
    testSeamBlend();
    testSeamCutWindow();
    testSeamCutStats();
    testFitLensColour();
    testLensVeil();
    testLensColourClippedChannel();
    testLensColourWhereTheyMeet();
    testLensColourLocal();
    testSeamColourBlend();
    testSeamVeilFade();
    testSeamFade();
    testSeamFlow();
    testBlurQuads();
    testManyBlurQuads();
    testOverlappingBlurQuads();
    testTrailerThumbnail();
    testTrailerRecords();
    testHighlights();
    testGps();
    testOneX2Trailer();
    testOneRTrailer();
    testA1Trailer();
    testCaptureTiming();
    testTimelapseOrientation();
    testGpsAlignedBySpeed();
    testMotion();
    testStabilizerStop();
    testGpsAlignedByAcceleration();
    testGoproGpmf();
    testGoproModes();
    testGoproImuTrack();
    testGoproGps();
    testEacCube();
    testYcbcrRows();
    testMp4BoxTree();
    testMp4VideoFrameRate();
    testSchemalessProtobuf();
    testLogCapture();
    testAxisMapFit();

    if (g_failures == 0)
        std::printf("orbiscore_test: all checks passed\n");
    else
        std::printf("orbiscore_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
