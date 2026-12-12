// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/dji/DjiModels.h>

namespace orbiscore {
namespace {

// The Avata 360's 3000 px modes: the whole 3840 px frame at 0.78125, by the
// image circle's place in the frame and by the seam (docs/formats/dji-360.md
// §3).
const int kAvata360ScaledSizes[] = {3000};

// The Avata 360's 360 video modes as DJI names them (its spec page; 4K is
// the 100 fps mode a firmware update added), by their lens stream sizes on
// our clips (docs/formats/dji-360.md, *Modes and sample clips*). The file
// names no mode itself.
const DjiModel::Mode kAvata360Modes[] = {{3840, "8K"}, {3000, "6K"}, {1920, "4K"}};

// Where the Avata 360's body shows in each lens's picture (the rear duct and
// its arms, up to ~91 deg off the axis -- inside the overlap behind the
// drone), as LensMask::clearDeg every 2 degrees: measured from our six
// clips, the body being what stays put in a lens's picture while the scene
// moves past (docs/formats/dji-360.md §3.2), drawn half a degree in and over
// the next 2 degrees either side. The file's own occlusion polygon
// (occlusion_pt_x/y) is zero on the Avata 360.
// clang-format off: 12 samples (24 degrees) a row
const double kAvata360MasterMask[kDjiMaskSamples] = {
    93.9, 95.1, 95.9, 96.1, 96.1, 96.4, 96.5, 96.6, 97.0, 97.4, 97.9, 98.4,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 97.2, 96.9, 96.6, 96.3, 96.3, 96.0, 95.9, 95.7,
    95.6, 95.5, 95.4, 95.4, 95.4, 95.4, 95.4, 94.9, 94.3, 93.9, 93.5, 93.3,
    93.1, 92.9, 92.5, 92.5, 92.6, 92.6, 92.7, 92.9, 93.1, 93.3, 93.6, 93.9,
    94.2, 94.0, 93.9, 93.8, 93.8, 93.8, 93.8, 93.8, 93.8, 93.9, 93.9, 94.1,
    94.1, 94.2, 94.4, 94.7, 95.2, 95.2, 95.8, 96.9, 97.3, 97.3, 97.2, 97.0,
    96.9, 96.8, 96.6, 96.4, 96.3, 96.3, 95.7, 95.7, 93.3, 93.3, 93.0, 93.0,
};
const double kAvata360SlaveMask[kDjiMaskSamples] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 98.1, 97.8, 97.6, 97.4, 97.3, 97.2,
    96.9, 96.3, 96.3, 96.3, 96.9, 97.1, 97.8, 98.2, 98.6, 99.0, 97.2, 97.2,
    97.2, 97.2, 97.0, 97.0, 94.3, 94.3, 94.3, 94.3, 94.2, 93.5, 93.5, 93.5,
    93.6, 93.6, 94.2, 94.6, 94.1, 93.8, 93.4, 93.0, 92.6, 92.5, 92.4, 92.0,
    92.0, 92.1, 92.1, 91.9, 91.5, 91.2, 91.2, 92.3, 92.4, 92.8, 92.9, 93.3,
    93.7, 93.7, 95.6, 95.4, 95.2, 94.4, 94.3, 94.3, 94.3, 94.3, 95.1, 95.2,
    95.3, 95.4, 95.4, 95.4, 96.2, 98.3, 0, 0, 0, 0, 0, 0,
    0, 98.8, 98.4, 98.1, 98.0, 98.0, 98.5, 98.8, 98.9, 0, 0, 0,
};
// clang-format on

// The Avata 360 flies its camera with the lens axes vertical, the master
// lens up, and the drone's nose a quarter turn from the master picture's
// top: the mount turns the master's axis to the sphere's up and the nose to
// its forward. The nose measured on our clip from the sun against the
// drone's own attitude (docs/formats/dji-360.md §3); the picture reaches
// ~100 deg off each lens's axis before the frame's edge and the housing.
const DjiModel kModels[] = {
    {
        .productName = "DJI Avata360",
        .name = "DJI Avata 360",
        .schema = &DjiSchemaEagle4,
        .masterTrack = 0,
        .mountDeg = {90.0, -90.0, 90.0},
        .fovDeg = 200.0,
        .mask = {kAvata360MasterMask, kAvata360SlaveMask},
        .imuAxes = "y,x,-z",
        .scaledSizes = kAvata360ScaledSizes,
        .modes = kAvata360Modes,
    },
};

// For a product not in the table: the schema tried in turn, the master on
// the first track, the lens axes as the Avata 360's.
const DjiModel kUnknown = {
    .productName = "",
    .name = "",
    .schema = &DjiSchemaEagle4,
    .masterTrack = 0,
    .mountDeg = {90.0, -90.0, 90.0},
    .fovDeg = 200.0,
    .imuAxes = "y,x,-z",
};

const DjiSchemaFn kSchemas[] = {&DjiSchemaEagle4, &DjiSchemaOq101};

} // namespace

std::span<const DjiModel> DjiModels() { return kModels; }

std::span<const DjiSchemaFn> DjiSchemas() { return kSchemas; }

const char *DjiModel::captureMode(int lensWidth) const
{
    for (const Mode &m : modes)
        if (m.name && m.lensWidth == lensWidth)
            return m.name;
    return "";
}

bool DjiModel::scaledFromFrame(int size) const
{
    for (const int s : scaledSizes)
        if (s == size)
            return true;
    return false;
}

const DjiModel &FindDjiModel(std::string_view productName, bool *known)
{
    for (const DjiModel &m : kModels) {
        if (productName == m.productName) {
            if (known)
                *known = true;
            return m;
        }
    }
    if (known)
        *known = false;
    return kUnknown;
}

} // namespace orbiscore
