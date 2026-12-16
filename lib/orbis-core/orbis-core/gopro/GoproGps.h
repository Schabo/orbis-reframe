// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/gopro/Gpmf.h>
#include <orbis-core/metadata/Gps.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace orbiscore {

// How many GPS rows the samples carry, fixes or not: the count behind the
// Media information panel's GPS line (a track with rows but no fix is
// recorded, with no position).
int64_t GoproGpsRecords(const std::vector<GpmfSample> &samples);

// One file's GPS9 stream (the MAX2's nine-value row: latitude, longitude,
// altitude, the 2D and 3D speeds, days, seconds of the day, DOP and fix,
// each scaled by its own SCAL) as a GpsTrack in video time. A packet's rows
// are timed from its packet time (`ptsUs`, one per sample) by their own
// clock stamps' distance from the packet's first row, so a fix is timed as
// the IMU's rows in the same packet are. Rows with no fix (fix 0, or a zero
// position) are left out; each fix's heading comes from the movement since
// the previous one. nullopt, with `err` saying why, when the samples carry
// no GPS9 stream or no fix in it.
std::optional<GpsTrack> MakeGoproGpsTrack(const std::vector<GpmfSample> &samples,
                                          const std::vector<int64_t> &ptsUs, std::string &err);

} // namespace orbiscore
