// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/dji/DjiMeta.h>
#include <orbis-core/dji/DjiModels.h>
#include <orbis-core/metadata/Imu.h>

#include <optional>
#include <vector>

namespace orbiscore {

// The sensor's readout, seconds: DJI's line time over all its lines (the
// stream is the whole frame scaled), 9.4 ms on the Avata 360 at 100 fps,
// 16.2 ms in its 24-60 fps modes; 0 when the file doesn't say.
double DjiReadoutSec(const DjiClipMeta &meta);

// The camera's fused attitude as an orientation track: 4 kHz on the Avata
// 360, the only motion its files record (no raw gyro, docs/formats/dji-360.md
// §4). Each frame's batch is stamped with its first sample's time on a 32-bit
// device clock, so it is put back on the frame's 64-bit one by their small
// difference; the samples are timed by a straight line of stamp against
// sample count over the neighbouring batches (a stamp alone sits on a 250 us
// grid). Times stay on the frames' clock, device us. Each frame is taken at
// the middle of its readout, half of it (DjiReadoutSec) after its own
// stamp, which is where the picture's rotation lines up with the attitude's
// (measured 4.4-5.8 ms on seven 100 fps clips, against 4.7; 7.4-9.7 ms on
// five at 30 and 60 fps, against 8.1). `frames` are every sample's frame
// metadata, the video at `fps`; the orientation is mapped to the sphere by
// `model`'s IMU axes. nullopt with fewer than two batches.
std::optional<ImuTrack> MakeDjiAttitudeTrack(const std::vector<DjiFrameMeta> &frames,
                                             const DjiClipMeta &meta, const DjiModel &model,
                                             double fps);

} // namespace orbiscore
