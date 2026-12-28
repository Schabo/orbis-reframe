#pragma once

#include <IStitchSource.h>                // stitch::PreviewStitchConfig::LensGuard (POD; no FFmpeg)
#include <LensCalibration.h>              // stitch::LensCalibration (plain data)
#include <orbis-core/stitch/LensColour.h> // orbiscore::LensColour (POD)
#include <orbis-core/stitch/SeamCorrection.h> // orbiscore::SeamCorrection (POD)

#include <cmath>
#include <limits>
#include <optional>

// What belongs to a 360 source file rather than to one clip cut from it:
// how its two lens pictures are joined (the user's choices, SourceStitch) and
// what was measured from it (SourceMeasured). Every clip of the file carries
// a copy of both (Timeline::setSourceStitch and the like set them on all of
// them), so the viewport, the exports and the tracker read them from the
// clip; clips of one file never differ in them. Unused on a flat clip.

// How the source's two lens pictures are joined (Stitching panel): what was
// fitted over the lenses when it was filmed, and the stitching method (see
// stitch::PreviewStitchConfig::Method).
struct SourceStitch {
    stitch::PreviewStitchConfig::LensGuard lensGuard =
        stitch::PreviewStitchConfig::LensGuard::Premium;
    stitch::PreviewStitchConfig::Method stitchMethod = stitch::PreviewStitchConfig::Method::New;
    // The new stitcher's seam colour blend (stitch::PreviewStitchConfig::
    // seamColourBlend); used only with Method::New.
    bool seamColourBlend = true;
    // Its seam flow (stitch::PreviewStitchConfig::seamFlow); likewise.
    bool seamFlow = true;
    // The camera's own lens calibration (Calibrate lenses) in place of the
    // one its file carries; none = the file's. A copy, not a reference to
    // the app's: the project stitches the same wherever it is opened,
    // whatever is calibrated later.
    std::optional<stitch::LensCalibration> lensCalibration;

    bool operator==(const SourceStitch &) const = default;
};

// What was measured from the source (in the background, ClipMeasurements).
// Not an edit: nothing undoes it.
struct SourceMeasured {
    // Video<->IMU sync fine-tune, ms, added to the trailer-derived offset
    // (stitch::MeasureClipSync). NaN = not measured yet.
    double syncAdjustMs = std::numeric_limits<double>::quiet_NaN();

    // Seam alignment fine-tune (stitch::MeasureClipSeam), a correction of
    // the lens calibration. Measured under a lens-guard profile, recorded in
    // seamAdjustGuard (stitch::PreviewStitchConfig::LensGuard as int; -1 =
    // not measured) -- a different guard setting needs a new measurement.
    orbiscore::SeamCorrection seamCorrection;
    int seamAdjustGuard = -1;
    // Lens colour (stitch::MeasureClipLensColour): how the two lenses differ
    // in colour, matched in the stitch. Measured with the seam correction
    // under a lens-guard profile, recorded in lensColourGuard (-1 = not
    // measured).
    orbiscore::LensColour lensColour;
    int lensColourGuard = -1;

    // Two not measured are the same (a NaN equals nothing).
    bool operator==(const SourceMeasured &o) const
    {
        return (syncAdjustMs == o.syncAdjustMs ||
                (std::isnan(syncAdjustMs) && std::isnan(o.syncAdjustMs))) &&
               seamCorrection == o.seamCorrection && seamAdjustGuard == o.seamAdjustGuard &&
               lensColour == o.lensColour && lensColourGuard == o.lensColourGuard;
    }
};
