// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/dji/DjiMeta.h>
#include <orbis-core/stitch/LensModel.h>

// A DJI lens calibration (DjiDewarp) in the stitch's terms: its
// theta-polynomial (LensModel::ThetaPoly) and its place in the camera
// (docs/formats/dji-360.md §3).

namespace orbiscore {

// A lens's pose from DJI's yaw / pitch / roll (camera from rig,
// Ry(yaw) Rz(roll) Rx(pitch - 90) in image axes, x right and y down;
// docs/formats/dji-360.md §3) in the stitch's terms (LensPose): its lens
// frame is the image's turned half a turn about the optical axis, so lens ->
// rig is that turn on both sides of the transposed rotation. The whole pose
// goes into the mount; the calibration's own angles stay 0.
LensPose DjiLensPose(const DjiDewarp &d);

// One lens of a DJI calibration as the stitch takes it: the
// theta-polynomial in the calibration's fields, its frame as lens `index`'s
// half of a side-by-side frame of two (LensCalibExt's convention), the fifth
// term beside, and the pose (DjiLensPose).
struct DjiLens {
    LensCalibExt calibration;
    double k5 = 0;
    LensPose pose;
};
DjiLens MakeDjiLens(const DjiDewarp &d, int index);

} // namespace orbiscore
