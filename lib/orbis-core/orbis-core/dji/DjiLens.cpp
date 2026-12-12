// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/dji/DjiLens.h>

#include <orbis-core/stitch/FisheyeProjection.h> // Mat3, rotX / rotY / rotZ

#include <numbers>

namespace orbiscore {
namespace {

constexpr double kDeg = std::numbers::pi / 180.0;

} // namespace

LensPose DjiLensPose(const DjiDewarp &d)
{
    const Mat3 camFromRig =
        mul(mul(rotY(d.yaw * kDeg), rotZ(d.roll * kDeg)), rotX((d.pitch - 90.0) * kDeg));
    const Mat3 flip = rotZ(std::numbers::pi);
    const Mat3 m = mul(mul(flip, transpose(camFromRig)), flip);
    LensPose p;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            p.mount[r * 3 + c] = m.m[r][c];
    p.rollZeroDeg = 0.0;
    return p;
}

DjiLens MakeDjiLens(const DjiDewarp &d, int index)
{
    DjiLens l;
    LensCalibExt &e = l.calibration;
    e.fx = d.fx;
    e.fy = d.fy;
    e.cx = d.cx + index * d.width;
    e.cy = d.cy;
    for (int k = 0; k < 4; ++k)
        e.k[k] = d.k[k];
    e.p[0] = d.p[0];
    e.p[1] = d.p[1];
    e.w = 2.0 * d.width;
    e.h = d.height;
    e.focalRefW = d.width;
    l.k5 = d.k[4];
    l.pose = DjiLensPose(d);
    return l;
}

} // namespace orbiscore
