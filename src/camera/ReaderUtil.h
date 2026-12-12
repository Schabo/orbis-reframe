#pragma once

#include "ClipMetadata.h"

#include <orbis-core/Image.h>

#include <string>

// Small helpers the camera readers share.

namespace camera {

// An RGB24 picture as a Thumbnail: NV12, BT.601 limited range (the X5's own
// preview's coding), not flat. Odd sizes lose their last row / column.
Thumbnail ThumbnailFromRgb(const orbiscore::Image &rgb);

// "YYYY-MM-DDThh:mm:ss" from the 14 digits YYYYMMDDhhmmss, "" unless they
// make a date and time.
std::string LocalTimeFromDigits(const std::string &digits);

// A mode named by its lens picture's size, for one the reader has no name
// for (ClipMetadata::untestedMode): "3200 px a lens", or "3200×2400 px a
// lens" when the picture isn't square.
std::string LensSizeMode(int width, int height);

// The same for a camera that stitched the picture into cube strips (the
// GoPro MAX): "2944×960 px a strip".
std::string StripSizeMode(int width, int height);

} // namespace camera
