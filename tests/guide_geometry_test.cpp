// GuideGeometry.h: the composition guides' polylines for a picture rect --
// the thirds, the golden sections, harmonious and golden triangles, the
// golden spiral and its sections, mirrors, clipping, and the portrait
// (transposed) layout. The exit code is the failure count.

#include "support/ModelTest.h"

#include "GuideGeometry.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; }

bool inside(const std::vector<guide::Polyline> &lines, float w, float h)
{
    for (const guide::Polyline &l : lines)
        for (const guide::Point &p : l)
            if (p.x < -1e-3f || p.x > w + 1e-3f || p.y < -1e-3f || p.y > h + 1e-3f)
                return false;
    return true;
}

bool hasSegment(const std::vector<guide::Polyline> &lines, float x0, float y0, float x1, float y1)
{
    for (const guide::Polyline &l : lines)
        for (size_t i = 0; i + 1 < l.size(); ++i) {
            const guide::Point &a = l[i], &b = l[i + 1];
            if ((near(a.x, x0) && near(a.y, y0) && near(b.x, x1) && near(b.y, y1)) ||
                (near(a.x, x1) && near(a.y, y1) && near(b.x, x0) && near(b.y, y0)))
                return true;
        }
    return false;
}

bool hasVertical(const std::vector<guide::Polyline> &lines, float x, float h)
{
    return hasSegment(lines, x, 0, x, h);
}

bool hasHorizontal(const std::vector<guide::Polyline> &lines, float y, float w)
{
    return hasSegment(lines, 0, y, w, y);
}

std::vector<guide::Polyline> mirrored(const std::vector<guide::Polyline> &lines, float w, float h,
                                      bool flipH, bool flipV)
{
    std::vector<guide::Polyline> out = lines;
    for (guide::Polyline &l : out)
        for (guide::Point &p : l) {
            if (flipH)
                p.x = w - p.x;
            if (flipV)
                p.y = h - p.y;
        }
    return out;
}

bool samePolylines(const std::vector<guide::Polyline> &a, const std::vector<guide::Polyline> &b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].size() != b[i].size())
            return false;
        for (size_t j = 0; j < a[i].size(); ++j)
            if (!near(a[i][j].x, b[i][j].x) || !near(a[i][j].y, b[i][j].y))
                return false;
    }
    return true;
}

void testEmpty()
{
    CHECK(guide::polylines(0, false, false, 1920.0f, 1080.0f).empty());
    CHECK(guide::polylines(guide::Thirds, false, false, 0.0f, 1080.0f).empty());
    CHECK(guide::polylines(guide::Thirds, false, false, 1920.0f, 0.0f).empty());
}

void testThirds()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto lines = guide::polylines(guide::Thirds, false, false, w, h);
    CHECK(lines.size() == 4);
    CHECK(hasVertical(lines, w / 3, h));
    CHECK(hasVertical(lines, 2 * w / 3, h));
    CHECK(hasHorizontal(lines, h / 3, w));
    CHECK(hasHorizontal(lines, 2 * h / 3, w));
}

void testGoldenSections()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto lines = guide::polylines(guide::GoldenSections, false, false, w, h);
    CHECK(lines.size() == 4);
    CHECK(hasVertical(lines, w * (1.0f - guide::kInvPhi), h));
    CHECK(hasVertical(lines, w * guide::kInvPhi, h));
    CHECK(hasHorizontal(lines, h * (1.0f - guide::kInvPhi), w));
    CHECK(hasHorizontal(lines, h * guide::kInvPhi, w));
}

void testHarmoniousTriangles()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto lines = guide::polylines(guide::HarmoniousTriangles, false, false, w, h);
    CHECK(lines.size() == 3);
    CHECK(hasSegment(lines, 0, 0, w, h)); // the diagonal
    CHECK(inside(lines, w, h));
    // The other two are perpendicular to the diagonal, from the other
    // corners to it: their direction dotted with the diagonal is zero.
    const float dst = h * h / w;
    CHECK(hasSegment(lines, dst, 0, 0, h));
    CHECK(hasSegment(lines, w, 0, w - dst, h));
    const float d1x = -dst, d1y = h;
    CHECK(std::abs(d1x * w + d1y * h) < 1e-2f);
    // A portrait frame's perpendiculars leave the horizontal edge: clipped.
    const auto tall = guide::polylines(guide::HarmoniousTriangles, false, false, 1080.0f, 1920.0f);
    CHECK(tall.size() == 3);
    CHECK(inside(tall, 1080.0f, 1920.0f));
    // A square frame's two perpendiculars are the same anti-diagonal: drawn
    // once.
    const auto square =
        guide::polylines(guide::HarmoniousTriangles, false, false, 1080.0f, 1080.0f);
    CHECK(square.size() == 2);
    CHECK(inside(square, 1080.0f, 1080.0f));
    CHECK(hasSegment(square, 0, 1080, 1080, 0));
}

void testGoldenTrianglesAndSections()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto tri = guide::polylines(guide::GoldenTriangles, false, false, w, h);
    CHECK(tri.size() == 3);
    CHECK(inside(tri, w, h));
    const auto sec = guide::polylines(guide::GoldenSpiralSections, false, false, w, h);
    CHECK(sec.size() == 7);
    CHECK(inside(sec, w, h));
}

void testGoldenSpiral()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto lines = guide::polylines(guide::GoldenSpiral, false, false, w, h);
    CHECK(lines.size() == 7); // one open polyline per arc
    for (const guide::Polyline &l : lines)
        CHECK(l.size() == 25);
    CHECK(inside(lines, w, h));
    // It starts at the rect's top-left corner, and the arcs are one
    // continuous spiral: each starts where the one before it ended.
    CHECK(near(lines.front().front().x, 0.0f) && near(lines.front().front().y, 0.0f));
    for (size_t i = 1; i < lines.size(); ++i)
        CHECK(near(lines[i].front().x, lines[i - 1].back().x) &&
              near(lines[i].front().y, lines[i - 1].back().y));
}

// A portrait frame lays the guides out on the transposed rect: the result is
// the landscape layout with x and y swapped.
void testPortrait()
{
    const float lw = 1920.0f, lh = 1080.0f;
    const uint32_t all = guide::Thirds | guide::HarmoniousTriangles | guide::GoldenSections |
                         guide::GoldenSpiral | guide::GoldenSpiralSections | guide::GoldenTriangles;
    const auto land = guide::polylines(all, false, false, lw, lh);
    const auto port = guide::polylines(all, false, false, lh, lw);
    CHECK(land.size() == port.size());
    bool transposed = land.size() == port.size();
    for (size_t i = 0; i < land.size() && transposed; ++i) {
        if (land[i].size() != port[i].size()) {
            transposed = false;
            break;
        }
        for (size_t j = 0; j < land[i].size(); ++j)
            if (!near(port[i][j].x, land[i][j].y) || !near(port[i][j].y, land[i][j].x))
                transposed = false;
    }
    CHECK(transposed);
    CHECK(inside(port, lh, lw));
    // The mirror in portrait is about the portrait frame's centre.
    const auto portH = guide::polylines(all, true, false, lh, lw);
    CHECK(samePolylines(portH, mirrored(port, lh, lw, true, false)));
}

void testFlipAndCombine()
{
    const float w = 1920.0f, h = 1080.0f;
    const auto tri = guide::polylines(guide::HarmoniousTriangles, false, false, w, h);
    const auto triH = guide::polylines(guide::HarmoniousTriangles, true, false, w, h);
    const auto triV = guide::polylines(guide::HarmoniousTriangles, false, true, w, h);
    CHECK(samePolylines(triH, mirrored(tri, w, h, true, false)));
    CHECK(samePolylines(triV, mirrored(tri, w, h, false, true)));

    const auto spiral = guide::polylines(guide::GoldenSpiral, false, false, w, h);
    const auto spiralH = guide::polylines(guide::GoldenSpiral, true, false, w, h);
    CHECK(samePolylines(spiralH, mirrored(spiral, w, h, true, false)));
    CHECK(!samePolylines(spiralH, spiral));

    // Combinations are the union of the individual guides.
    const auto both = guide::polylines(guide::Thirds | guide::GoldenSections, false, false, w, h);
    const auto thirds = guide::polylines(guide::Thirds, false, false, w, h);
    const auto golden = guide::polylines(guide::GoldenSections, false, false, w, h);
    CHECK(both.size() == thirds.size() + golden.size());
    const auto all = guide::polylines(guide::Thirds | guide::HarmoniousTriangles |
                                          guide::GoldenSections | guide::GoldenSpiral |
                                          guide::GoldenSpiralSections | guide::GoldenTriangles,
                                      false, false, w, h);
    CHECK(inside(all, w, h));
    CHECK(all.size() ==
          thirds.size() + golden.size() +
              guide::polylines(guide::HarmoniousTriangles, false, false, w, h).size() +
              spiral.size() +
              guide::polylines(guide::GoldenSpiralSections, false, false, w, h).size() +
              guide::polylines(guide::GoldenTriangles, false, false, w, h).size());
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
    testPortrait();
    testFlipAndCombine();
    return modeltest::finish("guide_geometry_test");
}
