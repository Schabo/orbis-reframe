// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/dji/DjiMeta.h>

#include <span>
#include <string>
#include <string_view>

// What differs between DJI's 360 products and isn't in the file: the
// metadata schema, which track holds the master lens, how the camera holds
// its lenses, how far off its axis each lens's picture is usable, where the
// product's own body shows, and the attitude's axes. Measured per product,
// one row each, only for what our own clips show (docs/formats/dji-360.md,
// *Modes and sample clips*). Everything a file does say is read from it.

namespace orbiscore {

// Samples round a lens's picture in a mask (LensMask::clearDeg): every 2
// degrees.
inline constexpr int kDjiMaskSamples = 180;

// A schema by its getter (DjiSchemaEagle4, DjiSchemaOq101).
using DjiSchemaFn = const DjiSchema &(*)();

// Each field's default is its "not known" value (null, 0, empty). The
// schema, the master track, the mount, the field of view and the IMU axes
// are stated in every row: each is measured per product, never taken from
// another row.
struct DjiModel {
    struct Mode {
        int lensWidth = 0;
        const char *name = nullptr; // "8K"
    };

    const char *productName = nullptr; // as clip_meta_header names it, "DJI Avata360"
    const char *name = nullptr;        // as we show it, "DJI Avata 360"; "" for the file's
    DjiSchemaFn schema = nullptr;
    int masterTrack = 0; // the lens stream that holds the master lens
    // How the camera holds its lenses: yaw, pitch, roll in degrees, the
    // master lens's axis and the product's forward turned to the sphere's
    // (ClipMetadata::mountYawDeg / mountPitchDeg / mountRollDeg in the app).
    double mountDeg[3] = {0, 0, 0};
    // The usable field of view, degrees (StitchParams::fovDeg).
    double fovDeg = 0;
    // Where the master lens's picture and the other's show the product's
    // own body (LensMask::clearDeg, kDjiMaskSamples each); empty for none.
    std::span<const double> mask[2] = {};
    // The fused attitude's IMU axes in the sphere's (ImuTrack::axisMap),
    // measured against the picture's own rotation (docs/formats/dji-360.md §4).
    const char *imuAxes = nullptr;
    // Lens stream sizes (square) our clips show to be the whole calibration
    // frame scaled, though not by a whole factor. Another size off a whole
    // factor might be a crop, so the reader logs it.
    std::span<const int> scaledSizes = {};
    // The product's names for its 360 video modes by lens stream size.
    std::span<const Mode> modes = {};

    // The mode named for a lens stream `lensWidth` wide, or "".
    const char *captureMode(int lensWidth) const;
    // Whether a `size` square lens stream is one of scaledSizes.
    bool scaledFromFrame(int size) const;
};

// Every row measured on a product of its own.
std::span<const DjiModel> DjiModels();

// The row for `productName` (the first sample's, DjiProductName). A product
// without its own row gets a general one: the Eagle4 schema, the master on
// the first track, the Avata 360's mount, field of view and attitude axes
// (the only product measured), no masks or mode names. `*known` (if given)
// is set false then, so the caller can say the product is untested and try
// the other schemas (DjiSchemas).
const DjiModel &FindDjiModel(std::string_view productName, bool *known = nullptr);

// Every schema a product might use, in the order to try them on a product
// without a row.
std::span<const DjiSchemaFn> DjiSchemas();

} // namespace orbiscore
