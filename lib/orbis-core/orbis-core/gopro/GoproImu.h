// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/gopro/GoproModels.h>
#include <orbis-core/gopro/Gpmf.h>
#include <orbis-core/metadata/Imu.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace orbiscore {

// The gyroscope's rate in a file's GPMF sensor samples, Hz: the median of
// its per-sample dTSMP / dSTMP (801.589 Hz on a MAX gyro that calls itself
// 800). 0 when the samples carry no usable gyroscope. `ptsUs` is each
// sample's packet time in the video, one per sample.
double GoproGyroRateHz(const std::vector<GpmfSample> &samples, const std::vector<int64_t> &ptsUs);

// One file's motion as the stabilizer's ImuTrack: its gyro rows with the
// nearest accelerometer row, in camera body axes (each stream's MTRX
// applied), on the camera's own clock, with one frame time per sample from
// its packet time (`ptsUs`, one per sample). Mapped to the sphere and timed
// by `mode`'s IMU axes and picture lag (docs/formats/gopro-max.md,
// *Telemetry*, *Gyro axes*). nullopt, with `err` saying why, when the
// samples carry no usable gyroscope.
std::optional<ImuTrack> MakeGoproImuTrack(const std::vector<GpmfSample> &samples,
                                          const std::vector<int64_t> &ptsUs, const GoproMode &mode,
                                          std::string &err);

} // namespace orbiscore
