#pragma once

// Composition guides drawn over the reframed picture (the viewport's alone,
// never the export): the line segments of each guide in the picture rect's
// pixels, with (0, 0) at its top left. The set and its shapes are digiKam's
// Composition Guide, the ones photographers know.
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

struct Segment {
    float x0, y0, x1, y1;
};

namespace detail {

inline void line(std::vector<Segment> &out, float x0, float y0, float x1, float y1)
{
    out.push_back({x0, y0, x1, y1});
}

// One quarter of an ellipse in Qt's arc angles (0 at 3 o'clock, positive
// counter-clockwise on screen), as short segments.
inline void arc(std::vector<Segment> &out, float cx, float cy, float rx, float ry, float startDeg)
{
    constexpr int kSteps = 24;
    constexpr float kPi = 3.14159265358979323846f;
    const float a0 = startDeg * (kPi / 180.0f);
    auto at = [&](float a) { return std::pair{cx + rx * std::cos(a), cy - ry * std::sin(a)}; };
    auto p = at(a0);
    for (int i = 1; i <= kSteps; ++i) {
        const auto q = at(a0 + float(i) / float(kSteps) * (kPi / 2.0f));
        line(out, p.first, p.second, q.first, q.second);
        p = q;
    }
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

// The segments of the guides in `mask` for a w x h rect. flipH / flipV mirror
// the guides about the rect's centre (the asymmetric ones; the others are
// symmetric anyway), as digiKam's flips do.
inline std::vector<Segment> segments(uint32_t mask, bool flipH, bool flipV, float w, float h)
{
    std::vector<Segment> out;
    if (mask == 0 || !(w > 0.0f && h > 0.0f))
        return out;

    // DigiKam's guides are laid out around the rect's centre; so are these,
    // then mirrored, moved into the rect's pixels and clipped to it.
    const float hw = w * 0.5f, hh = h * 0.5f;

    if (mask & Thirds) {
        const float x1 = -hw + w / 3.0f, x2 = hw - w / 3.0f;
        const float y1 = -hh + h / 3.0f, y2 = hh - h / 3.0f;
        detail::line(out, x1, -hh, x1, hh);
        detail::line(out, x2, -hh, x2, hh);
        detail::line(out, -hw, y1, hw, y1);
        detail::line(out, -hw, y2, hw, y2);
    }

    if (mask & HarmoniousTriangles) {
        // The diagonal and the perpendiculars from the other two corners to
        // it; a perpendicular leaves the top (or the right) edge h^2/w from
        // the corner.
        const float dst = h * h / w;
        detail::line(out, -hw, -hh, hw, hh);
        detail::line(out, -hw + dst, -hh, -hw, hh);
        // In a square frame the two perpendiculars are the same anti-diagonal.
        if (std::abs(dst - w) > 1e-4f)
            detail::line(out, hw, -hh, hw - dst, hh);
    }

    if (mask & GoldenSections) {
        const float v1 = -hw + w * (1.0f - kInvPhi), v2 = -hw + w * kInvPhi;
        const float h1 = -hh + h * (1.0f - kInvPhi), h2 = -hh + h * kInvPhi;
        detail::line(out, v1, -hh, v1, hh);
        detail::line(out, v2, -hh, v2, hh);
        detail::line(out, -hw, h1, hw, h1);
        detail::line(out, -hw, h2, hw, h2);
    }

    // The golden mean's nested rects, as digiKam lays them out.
    const float wg = w * kInvPhi, hg = h * kInvPhi;
    const float r1x = -hw, r1y = -hh, r1w = wg, r1h = h;
    const float r2x = wg - hw, r2y = hh - hg, r2w = w - wg, r2h = hg;
    const float r3x = hw - r2w * kInvPhi, r3y = -hh, r3w = r2w * kInvPhi, r3h = h - r2h;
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

    // Mirror about the centre, then move into the rect's pixels.
    for (Segment &s : out) {
        float p[4] = {s.x0, s.y0, s.x1, s.y1};
        if (flipH) {
            p[0] = -p[0];
            p[2] = -p[2];
        }
        if (flipV) {
            p[1] = -p[1];
            p[3] = -p[3];
        }
        s = {p[0] + hw, p[1] + hh, p[2] + hw, p[3] + hh};
    }

    // Clip to the rect: a portrait frame's harmonious-triangle perpendiculars
    // reach past the horizontal edges.
    std::vector<Segment> kept;
    kept.reserve(out.size());
    for (Segment s : out)
        if (detail::clip(s, w, h))
            kept.push_back(s);
    return kept;
}

} // namespace guide
