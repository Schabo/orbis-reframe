// GuideGeometry.h: the composition guides' segments for a picture rect --
// the thirds, the golden sections, harmonious and golden triangles, the
// golden spiral and its sections, mirrors and clips. The exit code is the
// failure count.

#include "support/ModelTest.h"

#include "GuideGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; }

bool inside(const std::vector<guide::Segment> &segs, float w, float h)
{
    for (const guide::Segment &s : segs) {
        if (s.x0 < -1e-3f || s.x0 > w + 1e-3f || s.x1 < -1e-3f || s.x1 > w + 1e-3f)
            return false;
        if (s.y0 < -1e-3f || s.y0 > h + 1e-3f || s.y1 < -1e-3f || s.y1 > h + 1e-3f)
            return false;
    }
    return true;
}

bool hasVertical(const std::vector<guide::Segment> &segs, float x, float h)
{
    for (const guide::Segment &s : segs)
        if (near(s.x0, x) && near(s.x1, x) && near(std::min(s.y0, s.y1), 0.0f) &&
            near(std::max(s.y0, s.y1), h))
            return true;
    return false;
}

bool hasHorizontal(const std::vector<guide::Segment> &segs, float y, float w)
{
    for (const guide::Segment &s : segs)
        if (near(s.y0, y) && near(s.y1, y) && near(std::min(s.x0, s.x1), 0.0f) &&
            near(std::max(s.x0, s.x1), w))
            return true;
    return false;
}

bool hasSegment(const std::vector<guide::Segment> &segs, float x0, float y0, float x1, float y1)
{
    for (const guide::Segment &s : segs) {
        if ((near(s.x0, x0) && near(s.y0, y0) && near(s.x1, x1) && near(s.y1, y1)) ||
            (near(s.x0, x1) && near(s.y0, y1) && near(s.x1, x0) && near(s.y1, y0)))
            return true;
    }
    return false;
}

std::vector<guide::Segment> mirrored(const std::vector<guide::Segment> &segs, float w, float h,
                                     bool flipH, bool flipV)
{
    std::vector<guide::Segment> out = segs;
    for (guide::Segment &s : out) {
        if (flipH) {
            s.x0 = w - s.x0;
            s.x1 = w - s.x1;
        }
        if (flipV) {
            s.y0 = h - s.y0;
            s.y1 = h - s.y1;
        }
    }
    return out;
}

bool sameSegments(std::vector<guide::Segment> a, std::vector<guide::Segment> b)
{
    auto norm = [](const guide::Segment &s) {
        return std::array<float, 4>{s.x0, s.y0, s.x1, s.y1};
    };
    std::vector<std::array<float, 4>> na, nb;
    for (const guide::Segment &s : a)
        na.push_back(norm(s));
    for (const guide::Segment &s : b)
        nb.push_back(norm(s));
    auto less = [](const std::array<float, 4> &p, const std::array<float, 4> &q) {
        return std::lexicographical_compare(p.begin(), p.end(), q.begin(), q.end());
    };
    std::sort(na.begin(), na.end(), less);
    std::sort(nb.begin(), nb.end(), less);
    if (na.size() != nb.size())
        return false;
    for (size_t i = 0; i < na.size(); ++i)
        for (size_t c = 0; c < 4; ++c)
            if (!near(na[i][c], nb[i][c]))
                return false;
    return true;
}

void testEmpty()
{
    CHECK(guide::segments(0, false, false, 1920.0f, 1080.0f).empty());
    CHECK(guide::segments(guide::Thirds, false, false, 0.0f, 1080.0f).empty());
    CHECK(guide::segments(guide::Thirds, false, false, 1920.0f, 0.0f).empty());
}

void testThirds()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto segs = guide::segments(guide::Thirds, false, false, w, h);
    CHECK(segs.size() == 4);
    CHECK(hasVertical(segs, w / 3, h));
    CHECK(hasVertical(segs, 2 * w / 3, h));
    CHECK(hasHorizontal(segs, h / 3, w));
    CHECK(hasHorizontal(segs, 2 * h / 3, w));
}

void testGoldenSections()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto segs = guide::segments(guide::GoldenSections, false, false, w, h);
    CHECK(segs.size() == 4);
    CHECK(hasVertical(segs, w * (1.0f - guide::kInvPhi), h));
    CHECK(hasVertical(segs, w * guide::kInvPhi, h));
    CHECK(hasHorizontal(segs, h * (1.0f - guide::kInvPhi), w));
    CHECK(hasHorizontal(segs, h * guide::kInvPhi, w));
}

void testHarmoniousTriangles()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto segs = guide::segments(guide::HarmoniousTriangles, false, false, w, h);
    CHECK(segs.size() == 3);
    CHECK(hasSegment(segs, 0, 0, w, h)); // the diagonal
    CHECK(inside(segs, w, h));
    // The other two are perpendicular to the diagonal, from the other
    // corners to it: their direction dotted with the diagonal is zero.
    const float dst = h * h / w;
    CHECK(hasSegment(segs, dst, 0, 0, h));
    CHECK(hasSegment(segs, w, 0, w - dst, h));
    const float d1x = -dst, d1y = h;
    CHECK(std::abs(d1x * w + d1y * h) < 1e-2f);
    // A portrait frame's perpendiculars leave the horizontal edge: clipped.
    const auto tall = guide::segments(guide::HarmoniousTriangles, false, false, 1080.0f, 1920.0f);
    CHECK(tall.size() == 3);
    CHECK(inside(tall, 1080.0f, 1920.0f));
    // A square frame's two perpendiculars are the same anti-diagonal: drawn
    // once.
    const auto square = guide::segments(guide::HarmoniousTriangles, false, false, 1080.0f, 1080.0f);
    CHECK(square.size() == 2);
    CHECK(inside(square, 1080.0f, 1080.0f));
}

void testGoldenTrianglesAndSections()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto tri = guide::segments(guide::GoldenTriangles, false, false, w, h);
    CHECK(tri.size() == 3);
    CHECK(inside(tri, w, h));
    const auto sec = guide::segments(guide::GoldenSpiralSections, false, false, w, h);
    CHECK(sec.size() == 7);
    CHECK(inside(sec, w, h));
}

void testGoldenSpiral()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto segs = guide::segments(guide::GoldenSpiral, false, false, w, h);
    CHECK(segs.size() > 50);
    CHECK(inside(segs, w, h));
    // The arcs are one continuous spiral: each segment starts where the one
    // before it ended.
    for (size_t i = 1; i < segs.size(); ++i)
        if (!near(segs[i].x0, segs[i - 1].x1) || !near(segs[i].y0, segs[i - 1].y1)) {
            CHECK(false);
            break;
        }
    // It starts at the rect's top-left corner.
    CHECK(near(segs.front().x0, 0.0f) && near(segs.front().y0, 0.0f));
}

void testFlipAndCombine()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto tri = guide::segments(guide::HarmoniousTriangles, false, false, w, h);
    const auto triH = guide::segments(guide::HarmoniousTriangles, true, false, w, h);
    const auto triV = guide::segments(guide::HarmoniousTriangles, false, true, w, h);
    CHECK(sameSegments(triH, mirrored(tri, w, h, true, false)));
    CHECK(sameSegments(triV, mirrored(tri, w, h, false, true)));

    const auto spiral = guide::segments(guide::GoldenSpiral, false, false, w, h);
    const auto spiralH = guide::segments(guide::GoldenSpiral, true, false, w, h);
    CHECK(sameSegments(spiralH, mirrored(spiral, w, h, true, false)));
    CHECK(!sameSegments(spiralH, spiral));

    // Combinations are the union of the individual guides.
    const auto both = guide::segments(guide::Thirds | guide::GoldenSections, false, false, w, h);
    const auto thirds = guide::segments(guide::Thirds, false, false, w, h);
    const auto golden = guide::segments(guide::GoldenSections, false, false, w, h);
    CHECK(both.size() == thirds.size() + golden.size());
    const auto all = guide::segments(guide::Thirds | guide::HarmoniousTriangles |
                                         guide::GoldenSections | guide::GoldenSpiral |
                                         guide::GoldenSpiralSections | guide::GoldenTriangles,
                                     false, false, w, h);
    CHECK(inside(all, w, h));
    CHECK(all.size() ==
          thirds.size() + golden.size() +
              guide::segments(guide::HarmoniousTriangles, false, false, w, h).size() +
              spiral.size() +
              guide::segments(guide::GoldenSpiralSections, false, false, w, h).size() +
              guide::segments(guide::GoldenTriangles, false, false, w, h).size());
}

} // namespace

int main()
{
    testEmpty();
    testThirds();
    testGoldenSections();
    testHarmoniousTriangles();
    testGoldenTrianglesAndSections();
    testGoldenSpiral();
    testFlipAndCombine();
    return modeltest::finish("guide_geometry_test");
}
