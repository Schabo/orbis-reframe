// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/dji/DjiMeta.h>
#include <orbis-core/metadata/Gps.h>

#include <cstdint>
#include <vector>

namespace orbiscore {

// The GPS track in video time from the frames: a fix wherever the drone's
// part changes (10 Hz on the Avata 360), at the first frame that has it.
// `f` are every sample's frame metadata; `firstFrameUs` is the clip's first
// frame's device time (DjiClipMeta::clipTimestampUs), which video time
// counts from.
GpsTrack MakeDjiGpsTrack(const std::vector<DjiFrameMeta> &f, uint64_t firstFrameUs);

} // namespace orbiscore
