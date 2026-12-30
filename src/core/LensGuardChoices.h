#pragma once

#include "SourceStitch.h"

// The lens guards a clip can be stitched for: those its file has a profile
// for, and those its camera was calibrated with (Calibrate lenses). A chart
// calibration is made through the guard and has it in the lens model, so it
// needs no profile from the file: a camera that records none can still be
// stitched for a guard this way, and only this way.
struct LensGuardChoices {
    using LensGuard = stitch::PreviewStitchConfig::LensGuard;

    stitch::LensGuardProfiles file; // what the clip's file carries
    bool calibratedStandard = false;
    bool calibratedPremium = false;

    // Both kinds as one, which is what there is to pick from.
    stitch::LensGuardProfiles offered() const
    {
        return {file.standard || calibratedStandard, file.premium || calibratedPremium,
                file.setting};
    }

    // The guard `s` is stitched for: its calibration's when it has one;
    // without, the file's profile or bare lenses.
    LensGuard stitchedFor(const SourceStitch &s) const
    {
        return s.lensCalibration ? static_cast<LensGuard>(s.lensCalibration->lensGuard)
                                 : file.usable(s.lensGuard);
    }

    // The guard a new clip starts with, `g` being the app's default. That a
    // guard was calibrated once doesn't say this clip was filmed with it, so
    // it's taken only where the file says that a guard was fitted.
    LensGuard forNewClip(LensGuard g) const
    {
        return file.setting ? offered().forNewClip(g) : file.forNewClip(g);
    }

    // Whether "Apply to all clips" puts the guard `g` of a clip with the
    // choices `from` onto a clip with these. A guard goes wherever it can be
    // stitched. None goes only where there is something to choose, and not
    // from a camera that records no guards onto one that does: there it is
    // rather the camera's silence than bare lenses.
    bool takes(LensGuard g, const LensGuardChoices &from) const
    {
        if (g != LensGuard::None)
            return offered().has(g);
        return offered().any() && from.offered().any() && (from.file.any() || !file.any());
    }
};
