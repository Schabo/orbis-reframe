// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/stitch/EacCubeStitcher.h> // orbiscore::EacLayout

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What differs between GoPro's 360 cameras and their recording modes and
// isn't in the file: measured per model and mode, one row each
// (docs/formats/gopro-max.md, *Modes and sample clips*). A new mode is a new
// row: nothing that reads a clip looks at a size or a model's name itself.

namespace orbiscore {

// Each field's default is its "not known" value (null, 0, empty). The IMU
// axes and the picture's lag are stated in every row: each is measured per
// model and mode, never taken from another row. A row whose lag isn't
// measured yet sets `provisional` and takes the MAX's, so a clip opens
// marked untested even though its row is found.
struct GoproMode {
    const char *model = nullptr; // as the file names it, "GoPro Max"
    int width = 0, height = 0;   // each cube stream's size
    const char *name = nullptr;  // the camera's name for the mode, "5.6K"
    // Where the cube's faces sit in each stream; used only when the file
    // doesn't state it (PMOD, LayoutFromPmod).
    EacLayout layout = {};
    // IMU body axis -> stitched sphere (+X right, +Y up, -Z forward), see
    // ImuTrack::axisMap.
    const char *imuAxes = nullptr;
    // How long after the frame times the picture shows the gyro's motion,
    // seconds.
    double pictureLagSec = 0;
    // How long the camera writes a chapter before it goes on in the next,
    // seconds; 0 when not measured.
    double chapterSec = 0;
    // A row with a field still taken from another mode (its lag), so the
    // clip opens marked untested.
    bool provisional = false;
};

// Every row measured on a mode of its own.
std::span<const GoproMode> GoproModes();

// The row for `model` (the file's name for it, any case) at `width` x
// `height`. A mode without its own row gets a general one: the model's IMU
// axes and lag where the table has them (the MAX's, or the MAX2's), and no
// name, layout or chapter length. `*known` (if given) is set false then, so
// the caller can say the mode is untested.
const GoproMode &FindGoproMode(std::string_view model, int width, int height,
                               bool *known = nullptr);

// Whether there is a row for `model` (any case) in any mode: a clip from it
// in a mode with no row is an untested mode, not an untested model.
bool GoproModelMeasured(std::string_view model);

// The cube layout the global settings' PMOD states for `width` x `height`
// strips, if they can hold it with the centre face square (as measured).
std::optional<EacLayout> LayoutFromPmod(const std::vector<int64_t> &pmod, int width, int height);

} // namespace orbiscore
