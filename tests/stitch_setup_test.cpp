// stitch::DualFisheyeStitchSetup and the camera model's correction to its
// files' lens calibration (orbiscore::InsvModel::lensCorrection): which cameras
// carry one, that the set-up applies it only when asked (the new stitcher)
// and only over the file's calibration, not a chart calibration, and that
// the stitch applies it as it does the seam correction, the two composing;
// where the per-clip measurements read their frames (MeasureFrameMs); and
// which fallbacks to the CPU can pass (GpuFallback).
// No GPU, no clip. Exit code is the failure count.

#include "ClipMeasure.h"
#include "LensCalibration.h"
#include "NativeStitchSource.h"

#include <ClipMetadata.h>
#include <orbis-core/insta360/Calibration.h> // orbiscore::Insta360LensPose
#include <orbis-core/stitch/FisheyeProjection.h>
#include <orbis-core/stitch/SeamAlignment.h> // orbiscore::SnapToKeyframeMs
#include <orbis-core/insta360/InsvModels.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

// A lens of the A1's (docs/formats/antigravity-a1.md): MEI, pitch -90.
orbiscore::LensCalibExt a1Lens(int i)
{
    orbiscore::LensCalibExt e;
    e.xi = 1.50377;
    e.fx = i ? 3754.78 : 3742.54;
    e.fy = i ? 3755.14 : 3741.81;
    e.cx = i ? 7875.89 : 2620.87;
    e.cy = i ? 2606.19 : 2617.55;
    e.yaw = i ? -179.449 : -177.49;
    e.pitch = i ? -89.922 : -89.95;
    e.roll = i ? 89.441 : 90.397;
    e.tz = i ? -0.071126 : 0.0;
    e.k[0] = -0.0563;
    e.k[1] = 0.2038;
    e.k[2] = -0.5345;
    e.w = 10496;
    e.h = 5248;
    e.focalRefW = 5248;
    return e;
}

camera::ClipMetadata a1Clip()
{
    camera::ClipMetadata c;
    c.model = "Antigravity A1";
    c.projection = camera::Projection::DualFisheye;
    c.lenses.resize(2);
    for (int i = 0; i < 2; ++i)
        c.lenses[i].calibration = a1Lens(i), c.lenses[i].pose = orbiscore::Insta360LensPose(i);
    c.calibrated = true;
    const orbiscore::InsvModel &m = orbiscore::FindInsvModel(c.model);
    c.lensCorrection = m.lensCorrection;
    c.mountYawDeg = m.mountDeg[0];
    c.mountPitchDeg = m.mountDeg[1];
    c.mountRollDeg = m.mountDeg[2];
    return c;
}

void testModels()
{
    // Insta360's videos calibrated from their MEI strings line the lenses up
    // as they are; a model calibrated from field 5 alone (the ONE R's) and
    // the A1's need a correction.
    for (const orbiscore::InsvModel &m : orbiscore::InsvModels()) {
        const bool none = m.lensCorrection == orbiscore::SeamCorrection{};
        if (std::string(m.maker) == "Insta360")
            CHECK(none == (m.parametersFovDeg == 0.0));
        else
            CHECK(!none);
        // A model without a photo correction gives a photo its videos'.
        if (!m.photoLensCorrection)
            CHECK(m.lensCorrectionFor(true, 0) == m.lensCorrection);
        // A video at a mode with a correction of its own takes that one, at
        // any other size the model's.
        CHECK(m.lensCorrectionFor(false, 0) == m.lensCorrection);
        for (const orbiscore::InsvModel::CaptureMode &mode : m.captureModes)
            if (mode.name)
                CHECK(m.lensCorrectionFor(false, mode.lensWidth) ==
                      (mode.lensCorrection ? *mode.lensCorrection : m.lensCorrection));
    }
    // The X3 needs one at 3K alone: lens 1 about half a degree in pitch and
    // its centre a third of a percent across.
    const orbiscore::InsvModel &x3 = orbiscore::FindInsvModel("Insta360 X3");
    const orbiscore::SeamCorrection none;
    CHECK(x3.lensCorrectionFor(false, 2880) == none && x3.lensCorrectionFor(false, 1920) == none);
    const orbiscore::SeamCorrection &x3k = x3.lensCorrectionFor(false, 1472);
    CHECK(x3k.lens1RotDeg[1] > 0.4 && x3k.lens1RotDeg[1] < 0.6 && x3k.lens1Centre[0] < -0.003 &&
          x3k.lens1Centre[0] > -0.004);
    // The X5's photos need one of their own (InsvModel::photoLensCorrection):
    // lens 1 turned about half a degree in yaw and pitch, where its videos
    // need none.
    const orbiscore::InsvModel &x5 = orbiscore::FindInsvModel("Insta360 X5");
    CHECK(x5.photoLensCorrection && x5.lensCorrection == orbiscore::SeamCorrection{});
    const orbiscore::SeamCorrection &photo = x5.lensCorrectionFor(true, 0);
    CHECK(photo.lens1RotDeg[0] > 0.3 && photo.lens1RotDeg[0] < 0.7 && photo.lens1RotDeg[1] < -0.3 &&
          photo.lens1RotDeg[1] > -0.7);
}

void testSetup()
{
    const camera::ClipMetadata clip = a1Clip();
    const orbiscore::SeamCorrection none;
    std::string err;
    {
        orbiscore::CameraCalibration cal;
        orbiscore::StitchParams p;
        CHECK(stitch::DualFisheyeStitchSetup(clip, stitch::PreviewStitchConfig::LensGuard::None,
                                             nullptr, true, cal, p, err));
        CHECK(p.modelCorrection == clip.lensCorrection);
    }
    {
        // The old stitcher and its per-clip fit: the file's as it is.
        orbiscore::CameraCalibration cal;
        orbiscore::StitchParams p;
        CHECK(stitch::DualFisheyeStitchSetup(clip, stitch::PreviewStitchConfig::LensGuard::None,
                                             nullptr, false, cal, p, err));
        CHECK(p.modelCorrection == none);
    }
    {
        // A chart calibration replaces the file's, and the turn with it.
        stitch::LensCalibration chart;
        for (int i = 0; i < 2; ++i) {
            chart.fileLenses[i] = clip.lenses[i].calibration;
            chart.lenses[i] = clip.lenses[i].calibration;
        }
        chart.lenses[1].pitch += 0.2;
        orbiscore::CameraCalibration cal;
        orbiscore::StitchParams p;
        CHECK(stitch::DualFisheyeStitchSetup(clip, stitch::PreviewStitchConfig::LensGuard::None,
                                             &chart, true, cal, p, err));
        CHECK(p.modelCorrection == none);
        CHECK(cal.lensesExt[1].pitch == chart.lenses[1].pitch);
    }
    {
        // One for another camera's file: the file's, with the turn.
        stitch::LensCalibration other;
        for (int i = 0; i < 2; ++i) {
            other.fileLenses[i] = clip.lenses[i].calibration;
            other.lenses[i] = clip.lenses[i].calibration;
        }
        other.fileLenses[0].cx += 1.0;
        orbiscore::CameraCalibration cal;
        orbiscore::StitchParams p;
        CHECK(stitch::DualFisheyeStitchSetup(clip, stitch::PreviewStitchConfig::LensGuard::None,
                                             &other, true, cal, p, err));
        CHECK(p.modelCorrection == clip.lensCorrection);
    }
}

// The largest difference between two stitchers' lens models.
double lensDiff(const orbiscore::FisheyeStitcher &a, const orbiscore::FisheyeStitcher &b, int lens)
{
    const orbiscore::LensProjection &x = a.lensProjection(lens);
    const orbiscore::LensProjection &y = b.lensProjection(lens);
    double d = std::max({std::fabs(x.fx - y.fx), std::fabs(x.fy - y.fy), std::fabs(x.cx - y.cx),
                         std::fabs(x.cy - y.cy)});
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 3; ++k)
            d = std::max(d, std::fabs(x.worldToLens.m[r][k] - y.worldToLens.m[r][k]));
    return d;
}

void testStitchCorrection()
{
    // The model's correction moves the lenses exactly as the same seam
    // correction would, and the two compose: turns and centres add, scales
    // multiply.
    const camera::ClipMetadata clip = a1Clip();
    orbiscore::CameraCalibration cal;
    orbiscore::StitchParams base;
    std::string err;
    CHECK(stitch::DualFisheyeStitchSetup(clip, stitch::PreviewStitchConfig::LensGuard::None,
                                         nullptr, false, cal, base, err));
    const orbiscore::SeamCorrection &m = clip.lensCorrection;
    orbiscore::StitchParams model = base, viaSeam = base;
    model.modelCorrection = m;
    viaSeam.seam = m;
    orbiscore::FisheyeStitcher a, b, c;
    CHECK(a.configure(cal, 3840, 3840, base));
    CHECK(b.configure(cal, 3840, 3840, model));
    CHECK(c.configure(cal, 3840, 3840, viaSeam));
    CHECK(lensDiff(a, b, 1) > 1e-3); // lens 1 moves (~0.5 deg)
    CHECK(lensDiff(b, c, 0) == 0.0 && lensDiff(b, c, 1) == 0.0);

    orbiscore::SeamCorrection s;
    s.lens1RotDeg[0] = 0.1;
    s.lens1RotDeg[2] = -0.2;
    s.lens1Centre[1] = 0.0003;
    s.radialScale = 1.002;
    orbiscore::StitchParams both = base, summed = base;
    both.modelCorrection = m;
    both.seam = s;
    for (int i = 0; i < 3; ++i)
        summed.seam.lens1RotDeg[i] = m.lens1RotDeg[i] + s.lens1RotDeg[i];
    for (int i = 0; i < 2; ++i)
        summed.seam.lens1Centre[i] = m.lens1Centre[i] + s.lens1Centre[i];
    summed.seam.radialScale = m.radialScale * s.radialScale;
    orbiscore::FisheyeStitcher d, e;
    CHECK(d.configure(cal, 3840, 3840, both));
    CHECK(e.configure(cal, 3840, 3840, summed));
    CHECK(lensDiff(d, e, 0) < 1e-9 && lensDiff(d, e, 1) < 1e-9);
}

} // namespace

// A video's measured frames sit on its keyframes; a series of photos keeps
// each time, so frames spread over a 75-photo series (2.5 s at 30 fps) land
// on different photos instead of all on the first and the 61st.
void testMeasureFrameMs()
{
    camera::ClipMetadata video;
    CHECK(stitch::MeasureFrameMs(video, 1100, 30.0) == 2000);
    CHECK(stitch::MeasureFrameMs(video, 900, 30.0) == 0);
    CHECK(stitch::MeasureFrameMs(video, 1100, 30.0) == orbiscore::SnapToKeyframeMs(1100, 30.0));

    camera::ClipMetadata series;
    series.photoCount = 75;
    CHECK(stitch::MeasureFrameMs(series, 1100, 30.0) == 1100);
    CHECK(stitch::MeasureFrameMs(series, 156, 30.0) == 156);
}

// Playback tries the GPU again for a clip that fell back for want of graphics
// memory, not for one the card can't decode or has been reset on.
void testGpuFallbackMayPass()
{
    CHECK(!stitch::GpuFallback{}.mayPass());
    CHECK((stitch::GpuFallback{true, false, {}, false}.mayPass()));
    CHECK((stitch::GpuFallback{false, true, {}, false}.mayPass()));
    CHECK(!(stitch::GpuFallback{true, false, "H.264", false}.mayPass()));
    CHECK(!(stitch::GpuFallback{true, false, {}, true}.mayPass()));
    // The stitch fell back too: that can come back.
    CHECK((stitch::GpuFallback{true, true, "H.264", false}.mayPass()));
    CHECK((stitch::GpuFallback{true, true, {}, true}.mayPass()));
}

int main()
{
    testModels();
    testSetup();
    testStitchCorrection();
    testMeasureFrameMs();
    testGpuFallbackMayPass();
    if (g_failures == 0)
        std::printf("stitch_setup_test: all checks passed\n");
    return g_failures;
}
