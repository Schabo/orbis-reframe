#pragma once

#include "ClipMeasure.h"

#include <orbis-core/stab/AxisMapFit.h>

#include <atomic>
#include <cstdint>
#include <string>

// Which way the clip's IMU sits in its picture, measured: low-res
// unstabilized frames stitched over up to half a minute of the clip, the
// camera's turn between them tracked in the picture
// (orbiscore::ImageTurnTracker), fitted against the gyro
// (orbiscore::FitImuAxisMap). For a clip recorded with the turns the
// manual's clip report section asks for: a camera whose IMU axes aren't
// known, or a check of a reader's. Seconds of GPU stitch and tracking; run
// it off the GUI thread. Needs OpenCV (built only with orbiscore_optical).

namespace stitch {

struct ClipAxisMapResult : orbiscore::AxisMapFitResult {
    std::string readerAxisMap; // the map the clip's reader gives its IMU
    MeasureFailure failure = MeasureFailure::None;
};

ClipAxisMapResult MeasureClipAxisMap(
    const std::string &clipPath, int64_t trimInMs, int64_t trimOutMs,
    const std::atomic<bool> *cancel = nullptr,
    PreviewStitchConfig::LensGuard lensGuard = PreviewStitchConfig::LensGuard::Premium,
    const LensCalibration *calibration = nullptr);

} // namespace stitch
