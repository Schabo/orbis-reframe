#pragma once

// Composition guides drawn over the reframed picture (the viewport's alone,
// never the export): the polylines of each guide in the picture rect's
// pixels, with (0, 0) at its top left. The set and the geometry of the
// golden-mean guides and the harmonious triangles are ported from digiKam's
// ratio-crop guides, core/dplugins/editor/transform/ratiocrop/
// imageselectionwidget.cpp (updatePixmap(), drawGoldenMean(),
// drawHarmoniousTriangles()):
//
//   Copyright (C) 2007      Jaromir Malenko <malenko at email.cz>
//   Copyright (C) 2008      Roberto Castagnola <roberto dot castagnola at gmail dot com>
//   Copyright (C) 2004-2019 Gilles Caulier <caulier dot gilles at gmail dot com>
//
// That file is licensed under the GNU General Public License, version 2 or
// (at your option) any later version. This project is GPL-3.0-or-later; see
// THIRD_PARTY.md.
//
// Header-only and free of Qt / FFmpeg / Vulkan, like PaneLayout.h.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace guide {

enum Type : uint32_t {
    Thirds = 1u << 0,
    HarmoniousTriangles = 1u << 1,
    GoldenSections = 1u << 2,
    GoldenSpiral = 1u << 3,
    GoldenSpiralSections = 1u << 4,
    GoldenTriangles = 1u << 5,
};

inline constexpr float kPhi = 1.61803398875f;
inline constexpr float kInvPhi = 1.0f / kPhi;

struct Point {
    float x, y;
};

using Polyline = std::vector<Point>;

namespace detail {

struct Segment {
    float x0, y0, x1, y1;
};

inline void line(std::vector<Polyline> &out, float x0, float y0, float x1, float y1)
{
    out.push_back({{x0, y0}, {x1, y1}});
}

// One quarter of an ellipse in Qt's arc angles (0 at 3 o'clock, positive
// counter-clockwise on screen), as one open polyline.
inline void arc(std::vector<Polyline> &out, float cx, float cy, float rx, float ry, float startDeg)
{
    constexpr int kSteps = 24;
    constexpr float kPi = 3.14159265358979323846f;
    const float a0 = startDeg * (kPi / 180.0f);
    Polyline pts;
    pts.reserve(kSteps + 1);
    for (int i = 0; i <= kSteps; ++i) {
        const float a = a0 + float(i) / float(kSteps) * (kPi / 2.0f);
        pts.push_back({cx + rx * std::cos(a), cy - ry * std::sin(a)});
    }
    out.push_back(std::move(pts));
}

// Liang-Barsky: the part of the segment inside [0, w] x [0, h].
inline bool clip(Segment &s, float w, float h)
{
    float t0 = 0.0f, t1 = 1.0f;
    const float dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    const float p[4] = {-dx, dx, -dy, dy};
    const float q[4] = {s.x0, w - s.x0, s.y0, h - s.y0};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0f) {
            if (q[i] < 0.0f)
                return false;
            continue;
        }
        const float t = q[i] / p[i];
        if (p[i] < 0.0f)
            t0 = std::max(t0, t);
        else
            t1 = std::min(t1, t);
        if (t0 > t1)
            return false;
    }
    const float x0 = s.x0 + t0 * dx, y0 = s.y0 + t0 * dy;
    const float x1 = s.x0 + t1 * dx, y1 = s.y0 + t1 * dy;
    s = {x0, y0, x1, y1};
    return true;
}

} // namespace detail

// The polylines of the guides in `mask` for a w x h rect. flipH / flipV
// mirror the guides about the rect's centre (the asymmetric ones; the others
// are symmetric anyway), as digiKam's flips do. On a portrait frame they are
// laid out on the transposed rect and swapped back, so the golden-mean
// guides follow the long side.
inline std::vector<Polyline> polylines(uint32_t mask, bool flipH, bool flipV, float w, float h)
{
    std::vector<Polyline> out;
    if (mask == 0 || !(w > 0.0f && h > 0.0f))
        return out;

    // DigiKam's guides are laid out around the rect's centre; so are these,
    // in a landscape working rect, then mirrored, moved into the frame's
    // pixels (transposing a portrait frame's back) and clipped to it.
    const bool portrait = h > w;
    const float gw = portrait ? h : w;
    const float gh = portrait ? w : h;
    const float hw = gw * 0.5f, hh = gh * 0.5f;

    if (mask & Thirds) {
        const float x1 = -hw + gw / 3.0f, x2 = hw - gw / 3.0f;
        const float y1 = -hh + gh / 3.0f, y2 = hh - gh / 3.0f;
        detail::line(out, x1, -hh, x1, hh);
        detail::line(out, x2, -hh, x2, hh);
        detail::line(out, -hw, y1, hw, y1);
        detail::line(out, -hw, y2, hw, y2);
    }

    if (mask & HarmoniousTriangles) {
        // The diagonal and the perpendiculars from the other two corners to
        // it; a perpendicular leaves the top (or the right) edge h^2/w from
        // the corner.
        const float dst = gh * gh / gw;
        detail::line(out, -hw, -hh, hw, hh);
        detail::line(out, -hw + dst, -hh, -hw, hh);
        // In a square frame the two perpendiculars are the same anti-diagonal.
        if (std::abs(dst - gw) > 1e-4f)
            detail::line(out, hw, -hh, hw - dst, hh);
    }

    if (mask & GoldenSections) {
        const float v1 = -hw + gw * (1.0f - kInvPhi), v2 = -hw + gw * kInvPhi;
        const float h1 = -hh + gh * (1.0f - kInvPhi), h2 = -hh + gh * kInvPhi;
        detail::line(out, v1, -hh, v1, hh);
        detail::line(out, v2, -hh, v2, hh);
        detail::line(out, -hw, h1, hw, h1);
        detail::line(out, -hw, h2, hw, h2);
    }

    // The golden mean's nested rects, as digiKam lays them out.
    const float wg = gw * kInvPhi, hg = gh * kInvPhi;
    const float r1x = -hw, r1y = -hh, r1w = wg, r1h = gh;
    const float r2x = wg - hw, r2y = hh - hg, r2w = gw - wg, r2h = hg;
    const float r3x = hw - r2w * kInvPhi, r3y = -hh, r3w = r2w * kInvPhi, r3h = gh - r2h;
    const float r4x = r2x, r4y = r1y, r4w = r3x - r2x, r4h = r3h * kInvPhi;
    const float r4b = r4y + r4h;
    const float r5x = r4x, r5y = r4b, r5w = r4w * kInvPhi, r5h = r3h - r4h;
    const float r5b = r5y + r5h, r5r = r5x + r5w;
    const float r6x = r5r, r6y = r5b - r5h * kInvPhi, r6w = r3x - r5r, r6h = r5h * kInvPhi;
    const float r6r = r6x + r6w;
    const float r7x = r6r - r6w * kInvPhi, r7y = r4b, r7w = r6w * kInvPhi, r7h = r5h - r6h;
    const float r1r = r1x + r1w, r1b = r1y + r1h, r2r = r2x + r2w;

    if (mask & GoldenTriangles) {
        detail::line(out, r1x, r1b, r2r, r1y);
        detail::line(out, r1x, r1y, r2r - r1w, r1b);
        detail::line(out, r1r, r1y, r2r, r1b);
    }

    if (mask & GoldenSpiralSections) {
        detail::line(out, r1r, r1y, r1r, r1b);
        detail::line(out, r2x, r2y, r2r, r2y);
        detail::line(out, r3x, r3y, r3x, r3y + r3h);
        detail::line(out, r4x, r4b, r4x + r4w, r4b);
        detail::line(out, r5r, r5y, r5r, r5y + r5h);
        detail::line(out, r6x, r6y, r6r, r6y);
        detail::line(out, r7x, r7y, r7x, r7y + r7h);
    }

    if (mask & GoldenSpiral) {
        detail::arc(out, r1r, r1y, r1w, r1h, 180.0f);
        detail::arc(out, r2x, r2y, r2w, r2h, 270.0f);
        detail::arc(out, r3x, r3y + r3h, r3w, r3h, 0.0f);
        detail::arc(out, r4x + r4w, r4y + r4h, r4w, r4h, 90.0f);
        detail::arc(out, r5r, r5y, r5w, r5h, 180.0f);
        detail::arc(out, r6x, r6y, r6w, r6h, 270.0f);
        detail::arc(out, r7x, r7y + r7h, r7w, r7h, 0.0f);
    }

    // Mirror, move into the frame's pixels (transposing a portrait frame's
    // back before the mirror), then clip each segment to the rect; a piece
    // that leaves the rect and comes back starts its own polyline.
    std::vector<Polyline> kept;
    for (Polyline &line : out) {
        for (Point &p : line) {
            float x = p.x + hw, y = p.y + hh;
            if (portrait)
                std::swap(x, y);
            if (flipH)
                x = w - x;
            if (flipV)
                y = h - y;
            p = {x, y};
        }
        Polyline cur;
        const auto flush = [&] {
            if (cur.size() >= 2)
                kept.push_back(std::move(cur));
            cur.clear();
        };
        for (size_t i = 0; i + 1 < line.size(); ++i) {
            detail::Segment s{line[i].x, line[i].y, line[i + 1].x, line[i + 1].y};
            if (!detail::clip(s, w, h)) {
                flush();
                continue;
            }
            const Point a{s.x0, s.y0}, b{s.x1, s.y1};
            if (cur.empty() || cur.back().x != a.x || cur.back().y != a.y)
                cur.push_back(a);
            cur.push_back(b);
        }
        flush();
    }
    return kept;
}

} // namespace guide
