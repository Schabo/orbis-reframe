// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/stab/AxisMapFit.h> // orbiscore::ImageTurn

#include <cstdint>
#include <memory>
#include <vector>

// The camera's turn between consecutive frames of an unstabilized
// equirect, from the picture alone: features tracked from one frame to the
// next, turned into directions on the sphere, and the rotation that best
// carries the one set onto the other (BestRotation), with the features
// that don't follow it -- the rider and the stick, which turn with the
// camera, near things, a passing car -- left out. What FitImuAxisMap fits
// the gyro against. Needs OpenCV -> orbiscore_optical; pimpl'd so this
// header pulls in none.

namespace orbiscore {

class ImageTurnTracker {
public:
    ImageTurnTracker();
    ~ImageTurnTracker();
    ImageTurnTracker(const ImageTurnTracker &) = delete;
    ImageTurnTracker &operator=(const ImageTurnTracker &) = delete;

    // A new run of frames (after a seek): the next frame pairs with none.
    void beginWindow();
    // The next frame: 8-bit grey 2:1 equirect in the stitch's convention
    // (+X right, +Y up, -Z forward at the centre), at video time `tSec`.
    void addFrame(const uint8_t *gray, int w, int h, double tSec);
    // A turn per frame pair that had features enough to tell.
    const std::vector<ImageTurn> &turns() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace orbiscore
