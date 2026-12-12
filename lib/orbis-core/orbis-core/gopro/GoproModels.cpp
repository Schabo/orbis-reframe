// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/gopro/GoproModels.h>

#include <algorithm>
#include <cctype>
#include <string_view>

namespace orbiscore {
namespace {

const GoproMode kModes[] = {
    // The MAX's 5.6K: the layout measured against FFmpeg's stitch and
    // stated by the file's PMOD; the axes and the lag measured from the
    // picture's own frame-to-frame turn on two clips (*Gyro axes*); the
    // chapter length every full chapter seen has (*Chapters*).
    {
        .model = "GoPro Max",
        .width = 4096,
        .height = 1344,
        .name = "5.6K",
        .layout = {.centre = 1344, .side = 1376, .overlap = 64},
        .imuAxes = "-y,x,z",
        .pictureLagSec = 0.010,
        .chapterSec = 482.56,
    },
};

// A model or mode not in the table: the MAX's IMU axes and picture lag, no
// layout of its own (the file's, else the size's relations, which the
// reader works out).
const GoproMode kUnmeasured = {
    .model = "",
    .name = "",
    .imuAxes = "-y,x,z",
    .pictureLagSec = 0.010,
};

bool sameModel(std::string_view a, const char *b)
{
    const std::string_view bv(b);
    return a.size() == bv.size() &&
           std::equal(a.begin(), a.end(), bv.begin(), [](unsigned char x, unsigned char y) {
               return std::tolower(x) == std::tolower(y);
           });
}

} // namespace

std::span<const GoproMode> GoproModes() { return kModes; }

const GoproMode &FindGoproMode(std::string_view model, int width, int height, bool *known)
{
    for (const GoproMode &m : kModes)
        if (sameModel(model, m.model) && m.width == width && m.height == height) {
            if (known)
                *known = true;
            return m;
        }
    if (known)
        *known = false;
    return kUnmeasured;
}

bool GoproModelMeasured(std::string_view model)
{
    for (const GoproMode &m : kModes)
        if (sameModel(model, m.model))
            return true;
    return false;
}

std::optional<EacLayout> LayoutFromPmod(const std::vector<int64_t> &pmod, int width, int height)
{
    // PMOD = [32, 1408, 1376] on every 5.6K file: half the overlap, then
    // 1408 (the centre face and the overlap, or a side region and half the
    // overlap: the one mode can't tell), then a side region. The centre is
    // what the side regions leave of the strip, and a face: as tall as wide.
    if (pmod.size() != 3 || pmod[0] <= 0 || pmod[2] <= 0 || pmod[2] > width)
        return std::nullopt;
    EacLayout l;
    l.overlap = static_cast<int>(2 * pmod[0]);
    l.side = static_cast<int>(pmod[2]);
    l.centre = width - 2 * l.side;
    if (!l.fits(width) || l.centre != height)
        return std::nullopt;
    return l;
}

} // namespace orbiscore
