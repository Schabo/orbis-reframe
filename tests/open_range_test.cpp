// openrange: the times another app hands over with a clip (--in / --out)
// read as seconds whatever the locale, and placed in the clip: counted from
// the named file's start in its recording, an edge outside the clip moved to
// that end, and the whole clip when nothing is left between them.

#include "support/ModelTest.h"

#include "OpenRange.h"

#include <clocale>

using openrange::Asked;
using openrange::parseSeconds;
using openrange::place;

void testParseSeconds()
{
    CHECK(parseSeconds("12.345") == 12345);
    CHECK(parseSeconds("40") == 40000);
    CHECK(parseSeconds("0.0004") == 0 && parseSeconds("0.0005") == 1);
    CHECK(parseSeconds("-2.5") == -2500);
    for (const char *bad :
         {"", "1,5", "12.3s", "abc", "1e3", "nan", "inf", " 1", "1e999", "9999999999"})
        CHECK(!parseSeconds(bad));
    // A decimal comma in the C library's locale doesn't change how '.' reads.
    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8")) {
        CHECK(parseSeconds("12.345") == 12345 && !parseSeconds("12,345"));
        std::setlocale(LC_NUMERIC, "C");
    }
}

void testPlace()
{
    constexpr qint64 kClip = 30000;
    // Inside the clip, from its first file: as given.
    auto p = place({1000, 9000}, 0, kClip);
    CHECK(p.inMs == 1000 && p.outMs == 9000 && !p.inMoved && !p.outMoved && !p.whole);
    // Either alone: the other edge is the clip's own.
    p = place({5000, std::nullopt}, 0, kClip);
    CHECK(p.inMs == 5000 && p.outMs == kClip && !p.outMoved);
    p = place({std::nullopt, 7000}, 0, kClip);
    CHECK(p.inMs == 0 && p.outMs == 7000 && !p.inMoved);
    // A later part, 20 s into the recording: its times count from there.
    p = place({1000, 5000}, 20000, kClip);
    CHECK(p.inMs == 21000 && p.outMs == 25000 && !p.whole);
    // Past either end: moved to it, and said so.
    p = place({-2000, 45000}, 0, kClip);
    CHECK(p.inMs == 0 && p.outMs == kClip && p.inMoved && p.outMoved && !p.whole);
    p = place({1000, 15000}, 20000, kClip);
    CHECK(p.inMs == 21000 && p.outMs == kClip && !p.inMoved && p.outMoved);
    // Out not after in: the whole clip.
    p = place({9000, 9000}, 0, kClip);
    CHECK(p.whole && p.reversed && p.inMs == 0 && p.outMs == kClip);
    p = place({9000, 1000}, 0, kClip);
    CHECK(p.whole && p.reversed);
    // Both past the same end: nothing left between them, the whole clip.
    p = place({31000, 40000}, 0, kClip);
    CHECK(p.whole && !p.reversed && p.inMs == 0 && p.outMs == kClip);
    p = place({35000, std::nullopt}, 0, kClip);
    CHECK(p.whole && !p.reversed);
    // Nothing asked: the whole clip, nothing moved.
    p = place({}, 20000, kClip);
    CHECK(p.inMs == 0 && p.outMs == kClip && !p.inMoved && !p.outMoved && !p.whole);
}

int main()
{
    testParseSeconds();
    testPlace();
    return modeltest::finish("open_range_test");
}
