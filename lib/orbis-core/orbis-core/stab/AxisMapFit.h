// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/metadata/Imu.h>

#include <string>
#include <vector>

// Which way a camera's IMU sits in its picture, measured from a clip: the
// camera's turn between frames as the picture shows it, against the gyro
// integrated over the same time. Gives the lag between the two clocks, the
// sensor -> sphere map as the nearest signed axis permutation
// (ImuTrack::axisMap's syntax) and how well it fits. For a camera whose
// axes aren't known yet, or to check a reader's on a clip filmed with the
// turns the manual asks for (some pan, some tilt, some roll).

namespace orbiscore {

// The camera's own turn from video time t0 to t1 (seconds), as the picture
// shows it: a rotation vector in the stitched sphere's axes (+X right, +Y
// up, -Z forward), radians. A world point seen in direction d at t0 is seen
// in direction exp(-rot) d at t1.
struct ImageTurn {
    double t0 = 0.0;
    double t1 = 0.0;
    double rot[3] = {0, 0, 0};
};

struct AxisMapFitResult {
    bool ok = false;
    // Sensor -> sphere, "z,-x,-y": the nearest permutation, also when the
    // fit isn't clear enough to be `ok`; "" when there was nothing to fit.
    std::string axisMap;
    double lagMs = 0.0;                // the gyro's time minus the picture's, beyond `track`'s sync
    double magnitudeCorrelation = 0.0; // of the turns' sizes at that lag, map-free
    double explained = 0.0;            // 1 - residual / picture turns, both squared, with the map
    double offPermutationDeg = 0.0;    // the best rotation's distance from the map
    double gyroScale = 0.0; // median picture turn / gyro turn (1 when the scale is right)
    int intervals = 0;      // frame intervals used
    std::string message;    // why not ok, or a one-line summary
};

// Fits `turns` against the gyro of `track` (its raw samples, sensor axes;
// times through its sync: offsetSec, captureScale, clockRate, frameTimes).
// The lag is searched over +-`searchMs`. Needs turns big enough to see:
// intervals with a picture turn under `minTurnDeg` are left out.
AxisMapFitResult FitImuAxisMap(const ImuTrack &track, const std::vector<ImageTurn> &turns,
                               double searchMs = 60.0, double stepMs = 1.0,
                               double minTurnDeg = 0.05);

// The rotation R that best turns the vectors a_i into b_i (least squares,
// Horn's quaternion method), from S = sum a_i b_i^T. Row-major.
void BestRotation(const double S[9], double R[9]);

} // namespace orbiscore
