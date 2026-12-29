// ClipItem: trims (the clamp and minimum gap), reframe keys (snap, delete,
// sampling), overlay look keys and the colour grade.
// Standalone (no event loop: same-thread signals fire inside emit); the
// exit code is the failure count.

#include "support/ModelTest.h"

#include <array>
#include <cmath>

namespace {

void testClipItemTrim()
{
    ClipItem c;
    c.sourceDurationMs = 10000;
    c.fps = 30.0;
    c.resetEditsToFullSource();
    CHECK(c.trimInMs == 0 && c.trimOutMs == 10000);
    CHECK(c.trimmedDurationMs() == 10000);

    CHECK(c.setTrimIn(3000));
    CHECK(c.trimInMs == 3000 && c.trimOutMs == 10000);
    CHECK(!c.setTrimIn(3000)); // no-op returns false

    // in can't cross out: it's pinned kMinTrimMs below it
    CHECK(c.setTrimIn(999999));
    CHECK(c.trimInMs == 10000 - ClipItem::kMinTrimMs && c.trimOutMs == 10000);

    c.clearTrim();
    CHECK(c.trimInMs == 0 && c.trimOutMs == 10000);

    // out clamps: negative -> 0 -> pulled up to in + gap
    CHECK(c.setTrimOut(-50));
    CHECK(c.trimInMs == 0 && c.trimOutMs == ClipItem::kMinTrimMs);

    // a clip shorter than the min gap always spans whole
    ClipItem tiny;
    tiny.sourceDurationMs = 40;
    tiny.resetEditsToFullSource();
    CHECK(!tiny.setTrimIn(10));
    CHECK(tiny.trimInMs == 0 && tiny.trimOutMs == 40);
}

void testClipItemReframe()
{
    ClipItem c;
    c.sourceDurationMs = 10000;
    c.fps = 25.0; // frameDurationMs == 40
    c.resetEditsToFullSource();
    CHECK(c.frameDurationMs() == 40);

    CHECK(c.upsertReframeKey(1000, {0.5f, 0.0f, 0.0f, 1.3f})); // {yaw,pitch,roll,fov}
    CHECK(c.reframe.count() == 1);
    CHECK(c.upsertReframeKey(1020, {0.6f, 0.0f, 0.2f, 1.3f})); // within a frame -> overwrite
    CHECK(c.reframe.count() == 1);
    CHECK(c.reframe.keys()[0].pose.roll > 0.19f && c.reframe.keys()[0].pose.roll < 0.21f);
    CHECK(!c.removeReframeKeyNear(5000)); // nothing near
    CHECK(c.removeReframeKeyNear(1010));  // within the delete snap
    CHECK(c.reframe.isEmpty());
    CHECK(!c.clearReframe()); // already empty

    // roll interpolates shortest-arc like yaw, across the +/-pi seam
    c.upsertReframeKey(0, {0.0f, 0.0f, 3.0f, 1.3f});
    c.upsertReframeKey(1000, {0.0f, 0.0f, -3.0f, 1.3f});
    const float midRoll = c.reframe.sample(500).roll;
    CHECK(c.reframe.sample(-100).roll == 3.0f && c.reframe.sample(2000).roll == -3.0f); // held
    CHECK(midRoll > 3.0f || midRoll < -3.0f); // went the short way (through +/-pi), not through 0
    c.clearReframe();

    // replaceSpan (Track subject): keys inside [from, to] go, the new ones
    // land sorted (clamped into the span), keys outside stay
    c.upsertReframeKey(500, {0.1f, 0.0f, 0.0f, 1.3f});
    c.upsertReframeKey(1500, {0.2f, 0.0f, 0.0f, 1.3f});
    c.upsertReframeKey(2500, {0.3f, 0.0f, 0.0f, 1.3f});
    c.upsertReframeKey(4000, {0.4f, 0.0f, 0.0f, 1.3f});
    c.reframe.replaceSpan(1000, 3000,
                          {{2000, {1.0f, 0.1f, 0.0f, 1.0f}},
                           {1000, {0.9f, 0.1f, 0.0f, 1.0f}},
                           {3500, {1.1f, 0.1f, 0.0f, 1.0f}}});
    CHECK(c.reframe.count() == 5);
    CHECK(c.reframe.keyTimes() == QList<qint64>({500, 1000, 2000, 3000, 4000}));
    CHECK(c.reframe.keys()[1].pose.yaw > 0.89f && c.reframe.keys()[1].pose.yaw < 0.91f);
    CHECK(c.reframe.keys()[3].pose.yaw > 1.09f); // the 3500 key, clamped to 3000
    CHECK(c.reframe.keys()[4].pose.yaw > 0.39f && c.reframe.keys()[4].pose.yaw < 0.41f);
    c.clearReframe();

    // resetEditsToFullSource wipes an authored path
    c.upsertReframeKey(2000, {});
    c.resetEditsToFullSource();
    CHECK(c.reframe.isEmpty());
}

// InsetKeyTrack's key handling directly (it shares keytrack:: with
// ReframeTrack): snap-overwrite keeps the key's time, the look is clamped,
// keys stay sorted, the nearest key within the snap goes, and sample() holds
// before the first / after the last key and is linear between.
void testInsetKeyTrack()
{
    auto look = [](float cx, float opacity) {
        inset::Look l;
        l.centerX = cx;
        l.opacity = opacity;
        return l;
    };
    InsetKeyTrack k;
    CHECK(k.sample(500) == inset::Look{}); // empty: the default look
    k.upsert(3000, look(0.8f, 1.0f), 40);
    k.upsert(1000, look(0.2f, 2.0f), 40); // opacity clamped to 1
    CHECK(k.count() == 2 && k.keys()[0].timeMs == 1000 && k.keys()[1].timeMs == 3000);
    CHECK(k.keys()[0].look.opacity == 1.0f);
    k.upsert(1030, look(0.4f, 0.5f), 40); // within the snap -> overwrite, time kept
    CHECK(k.count() == 2 && k.keys()[0].timeMs == 1000 && k.keys()[0].look.centerX == 0.4f);

    CHECK(k.sample(0).centerX == 0.4f);    // held before the first key
    CHECK(k.sample(9000).centerX == 0.8f); // and after the last
    const inset::Look mid = k.sample(2000);
    CHECK(std::abs(mid.centerX - 0.6f) < 1e-5f && std::abs(mid.opacity - 0.75f) < 1e-5f);

    k.upsert(1100, look(0.5f, 1.0f), 40); // 70 ms from 1000: a new key
    CHECK(k.count() == 3 && k.keys()[1].timeMs == 1100);
    CHECK(!k.removeNear(2000, 40));
    CHECK(k.removeNear(1080, 100)); // both within 100: the nearer (1100) goes
    CHECK(k.count() == 2 && k.keys()[0].timeMs == 1000 && k.keys()[1].timeMs == 3000);
}

// Moves start and stop gently (keytrack::eased's softStart / softEnd): the
// speed ramps from and to 0, never jumps; carrying on through a key, it
// doesn't slow down.
void testSoftMoves()
{
    using keytrack::Ease;
    using keytrack::eased;
    for (Ease e : {Ease::Linear, Ease::Out, Ease::In})
        for (int soft = 0; soft < 4; ++soft) {
            const bool s0 = soft & 1, s1 = soft & 2;
            CHECK(eased(e, 0.0f, s0, s1) == 0.0f && eased(e, 1.0f, s0, s1) == 1.0f);
            float prev = 0.0f;
            bool rising = true;
            for (int i = 1; i <= 100; ++i) {
                const float v = eased(e, i / 100.0f, s0, s1);
                rising &= v >= prev;
                prev = v;
            }
            CHECK(rising);
        }
    // From rest: barely moving at first (a jump would be 1x pace or more).
    CHECK(eased(Ease::Linear, 0.01f, true, false) / 0.01f < 0.1f);
    CHECK(eased(Ease::Out, 0.01f, true, false) / 0.01f < 0.1f);
    // ... and into rest.
    CHECK((1.0f - eased(Ease::Linear, 0.99f, false, true)) / 0.01f < 0.1f);
    CHECK((1.0f - eased(Ease::In, 0.99f, false, true)) / 0.01f < 0.1f);
    // The ramp is an S-curve: no acceleration as it leaves rest, so the
    // distance grows with t^3 there (an even ramp's with t^2: ratio 1/4) ...
    const float ramp = keytrack::kSoftRamp;
    CHECK(std::abs(eased(Ease::Linear, 0.002f, true, false) /
                       eased(Ease::Linear, 0.004f, true, false) -
                   0.125f) < 0.01f);
    // ... and it covers what an even ramp would: by its end, (ramp/2) of the
    // (1 - ramp/2) the move takes in all.
    CHECK(std::abs(eased(Ease::Linear, ramp, true, false) - (ramp / 2) / (1 - ramp / 2)) < 1e-6f);
    // Soft at both ends, Linear is symmetric; in between at its pace.
    CHECK(std::abs(eased(Ease::Linear, 0.5f, true, true) - 0.5f) < 1e-6f);
    CHECK(std::abs(eased(Ease::Linear, 0.1f, true, true) + eased(Ease::Linear, 0.9f, true, true) -
                   1.0f) < 1e-6f);

    // Through a key: a pan 0 -> 1 -> 2 at an even pace eases out of the first
    // key and into the last, and doesn't stop at the middle one.
    ReframeTrack r;
    r.upsert(0, {0.0f, 0.0f, 0.0f, 1.0f}, 40);
    r.upsert(1000, {1.0f, 0.0f, 0.0f, 1.0f}, 40);
    r.upsert(2000, {2.0f, 0.0f, 0.0f, 1.0f}, 40);
    const auto speed = [&r](qint64 ms) {
        return (r.sample(ms + 5).yaw - r.sample(ms - 5).yaw) / 10;
    };
    CHECK(speed(10) < 0.1f * speed(1000));
    CHECK(speed(1990) < 0.1f * speed(1000));
    CHECK(speed(1000) > 0.001f);                                     // no stop at the middle key
    CHECK(std::abs(speed(995) - speed(1005)) < 0.05f * speed(1000)); // nor a jump
    // A hold (the same view twice) stops the motion: leaving it starts from rest.
    r.upsert(3000, {2.0f, 0.0f, 0.0f, 1.0f}, 40);
    r.upsert(4000, {3.0f, 0.0f, 0.0f, 1.0f}, 40);
    CHECK(speed(3010) < 0.1f * speed(3500));
}

// Easing (keytrack::): a key's ease shapes the move to the next key, the
// segment is found from anywhere in it or near its key, there's none before
// the first / at the last key, and re-authoring a key keeps its ease.
void testKeyEasing()
{
    using keytrack::Ease;
    CHECK(keytrack::eased(Ease::Linear, 0.25f) == 0.25f);
    CHECK(keytrack::eased(Ease::Out, 0.5f) == 0.75f); // ahead: fast, then slow
    CHECK(keytrack::eased(Ease::In, 0.5f) == 0.25f);  // behind: slow, then fast
    for (Ease e : {Ease::Linear, Ease::Out, Ease::In})
        CHECK(keytrack::eased(e, 0.0f) == 0.0f && keytrack::eased(e, 1.0f) == 1.0f);
    CHECK(keytrack::easeFromName(keytrack::easeName(Ease::Out)) == Ease::Out);
    CHECK(keytrack::easeFromName(keytrack::easeName(Ease::In)) == Ease::In);
    CHECK(keytrack::easeFromName("") == Ease::Linear);
    CHECK(keytrack::easeFromName("bounce") == Ease::Linear); // a newer build's

    ReframeTrack r;
    r.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0f}, 40);
    r.upsert(2000, {1.0f, 0.0f, 0.0f, 2.0f}, 40);
    r.upsert(3000, {2.0f, 0.0f, 0.0f, 2.0f}, 40);
    CHECK(r.keys()[0].ease == keytrack::kNewKeyEase); // until another is picked
    CHECK(r.setEases({1000, 2000, 3000}, Ease::Linear));
    CHECK(keytrack::segmentAt(r.keys(), 500, 150) == -1); // before the first key
    CHECK(keytrack::segmentAt(r.keys(), 1500, 150) == 0);
    CHECK(keytrack::segmentAt(r.keys(), 1900, 150) == 1);  // near the 2000 key: its segment
    CHECK(keytrack::segmentAt(r.keys(), 3000, 150) == -1); // the last key has none
    CHECK(keytrack::segmentAt(r.keys(), 2950, 150) == -1);
    CHECK(!r.setEase(3000, 150, Ease::Out));
    CHECK(r.setEase(1500, 150, Ease::Out));
    CHECK(!r.setEase(1000, 150, Ease::Out)); // already so
    CHECK(r.keys()[0].ease == Ease::Out && r.keys()[1].ease == Ease::Linear);
    // Out from the first key: it starts from rest (softened), so at half
    // time it's 2/3 of the way, not 3/4.
    const ReframePose mid = r.sample(1500);
    CHECK(std::abs(mid.yaw - 2.0f / 3.0f) < 1e-5f && std::abs(mid.fov - 5.0 / 3.0) < 1e-5);
    // The next segment stays linear, from rest (Out ended there) to rest (the
    // last key): symmetric, half way at half time.
    CHECK(std::abs(r.sample(2500).yaw - 1.5f) < 1e-5f);
    CHECK(r.sample(1000).yaw == 0.0f && r.sample(2000).yaw == 1.0f); // keys hit exactly
    r.upsert(1010, {0.1f, 0.0f, 0.0f, 1.0f}, 40);                    // re-authored: the ease stays
    CHECK(r.count() == 3 && r.keys()[0].ease == Ease::Out);
    r.upsert(1500, {0.5f, 0.0f, 0.0f, 1.0f}, 40); // a new key in the segment
    CHECK(r.keys()[1].timeMs == 1500 && r.keys()[1].ease == keytrack::kNewKeyEase);

    InsetKeyTrack k;
    inset::Look a, b;
    a.centerX = 0.2f;
    b.centerX = 0.6f;
    k.upsert(0, a, 40);
    k.upsert(1000, b, 40);
    const InsetKeyTrack linear = k;
    CHECK(k.setEase(500, 150, Ease::In));
    CHECK(!(k == linear)); // the ease is part of the track's value (undo, change checks)
    // In, into the last key (soft end): 1/3 of the way at half time.
    CHECK(std::abs(k.sample(500).centerX - (0.2f + 0.4f / 3.0f)) < 1e-5f);
}

// A Smooth move's speed, per second, at `ms` of a value read by `at`.
template <class At> double speedOf(At at, qint64 ms) { return (at(ms + 1) - at(ms - 1)) * 500.0; }

// Smooth (keytrack::Ease::Smooth): one curve through the keys. It hits every
// key, passes through at the same speed on both sides, never swings past a
// key, and rests only where the motion starts, stops, holds or turns back.
void testSmoothMoves()
{
    using keytrack::Ease;
    CHECK(keytrack::easeFromName(keytrack::easeName(Ease::Smooth)) == Ease::Smooth);
    const auto key = [](ReframeTrack &r, qint64 ms, float yaw, double fov = 1.0,
                        Ease e = Ease::Smooth) { r.setKey(ms, {yaw, 0.0f, 0.0f, fov}, e, 0); };

    // Two keys: from rest to rest over the whole move, symmetric.
    ReframeTrack two;
    key(two, 0, 0.0f);
    key(two, 1000, 1.0f);
    CHECK(two.sample(0).yaw == 0.0f && two.sample(1000).yaw == 1.0f);
    CHECK(std::abs(two.sample(500).yaw - 0.5f) < 1e-6f);
    CHECK(std::abs(two.sample(200).yaw + two.sample(800).yaw - 1.0f) < 1e-6f);
    CHECK(two.sample(10).yaw < 0.001f); // an even pace would be at 0.01

    // Uneven keys, one after another, with moves of very different speeds.
    ReframeTrack r;
    const QList<std::pair<qint64, float>> at{{0, 0.0f},     {400, 0.3f},  {1000, 0.5f},
                                             {3000, 0.52f}, {3300, 1.4f}, {4000, 1.1f},
                                             {5000, 1.1f},  {6000, 0.2f}};
    for (const auto &[ms, yaw] : at)
        key(r, ms, yaw, 1.0 + double(yaw));
    const auto yaw = [&r](qint64 ms) { return double(r.sample(ms).yaw); };
    const auto fov = [&r](qint64 ms) { return r.sample(ms).fov; };
    for (int i = 0; i < at.size(); ++i) {
        const auto [ms, v] = at[i];
        CHECK(r.sample(ms).yaw == v);
        if (i + 1 < at.size()) { // within its two keys all the way
            const double lo = std::min(v, at[i + 1].second), hi = std::max(v, at[i + 1].second);
            bool within = true;
            for (qint64 t = ms; t <= at[i + 1].first; t += 5)
                within &= yaw(t) >= lo - 1e-6 && yaw(t) <= hi + 1e-6 && fov(t) >= 1.0 + lo - 1e-6 &&
                          fov(t) <= 1.0 + hi + 1e-6;
            CHECK(within);
        }
        // No step in the speed at the key: linear ones would have steps of up
        // to 3; these 4 ms of the steepest move gain 0.25.
        if (i > 0 && i + 1 < at.size())
            CHECK(std::abs(speedOf(yaw, ms - 2) - speedOf(yaw, ms + 2)) < 0.3);
    }
    CHECK(speedOf(yaw, 400) > 0.3);             // carries on
    CHECK(std::abs(speedOf(yaw, 3300)) < 0.05); // turns back
    CHECK(std::abs(speedOf(yaw, 4000)) < 0.05); // a hold ...
    CHECK(yaw(4500) == yaw(4000));              // ... stays put
    CHECK(speedOf(yaw, 5) < 0.1 && std::abs(speedOf(yaw, 5995)) < 0.1);

    // Meeting another ease: at that move's own speed there.
    for (const Ease other : {Ease::Linear, Ease::Out, Ease::In}) {
        ReframeTrack m;
        key(m, 0, 0.0f);
        key(m, 1000, 1.0f, 1.0, other);
        key(m, 2000, 2.0f);
        key(m, 3000, 3.0f);
        const auto my = [&m](qint64 ms) { return double(m.sample(ms).yaw); };
        CHECK(std::abs(speedOf(my, 997) - speedOf(my, 1003)) < 0.05);
        CHECK(std::abs(speedOf(my, 1997) - speedOf(my, 2003)) < 0.05);
        // Slow to fast starts, and Fast to slow ends, at rest.
        CHECK((speedOf(my, 1000) < 0.05) == (other == Ease::In));
        CHECK((speedOf(my, 2000) < 0.05) == (other == Ease::Out));
    }

    // Across the seam the short way, at an even speed.
    ReframeTrack s;
    key(s, 0, 2.9f);
    key(s, 1000, 3.1f);
    key(s, 2000, -2.9831853f); // 3.3
    key(s, 3000, -2.7831853f); // 3.5
    CHECK(std::abs(s.sample(1500).yaw - 3.2f) < 1e-3f);
    const auto sy = [&s](qint64 ms) { return double(s.sample(ms).yaw); };
    CHECK(std::abs(speedOf(sy, 1500) - 0.2) < 0.01);

    // Picture in picture keys and a group's offset keys move alike.
    InsetKeyTrack k;
    OffsetTrack o;
    for (int i = 0; i < 3; ++i) {
        inset::Look l;
        l.centerX = 0.2f + 0.2f * float(i * i);
        k.upsert(i * 1000, l, 0);
        o.set(i * 1000, {0.1f * float(i * i), 0.0f, 0.0f, 1.0f + float(i)}, 0);
    }
    const auto kx = [&k](qint64 ms) { return double(k.sample(ms).centerX); };
    const auto oy = [&o](qint64 ms) { return double(o.at(ms).yaw); };
    CHECK(speedOf(kx, 1000) > 0.3 && std::abs(speedOf(kx, 997) - speedOf(kx, 1003)) < 0.02);
    CHECK(speedOf(oy, 1000) > 0.15 && std::abs(speedOf(oy, 997) - speedOf(oy, 1003)) < 0.01);
}

// Several keys' eases at once, and what they have in common.
void testEaseOfSeveral()
{
    using keytrack::Ease;
    ReframeTrack r;
    for (int i = 0; i < 4; ++i)
        r.setKey(i * 1000, {float(i), 0.0f, 0.0f, 1.0}, Ease::Linear, 0);
    CHECK(r.setEases({1000, 2000}, Ease::Smooth) && !r.setEases({1000, 2000}, Ease::Smooth));
    CHECK(!r.setEases({1500}, Ease::Out)); // no key there
    CHECK(r.keys()[0].ease == Ease::Linear && r.keys()[1].ease == Ease::Smooth &&
          r.keys()[2].ease == Ease::Smooth && r.keys()[3].ease == Ease::Linear);
    const keytrack::EaseOfKeys same = keytrack::easeOf(r.keys(), {1000, 2000, 3000});
    CHECK(same.moves && same.ease == Ease::Smooth); // the last key has no move
    const keytrack::EaseOfKeys mixed = keytrack::easeOf(r.keys(), {0, 1000});
    CHECK(mixed.moves && !mixed.ease);
    CHECK(!keytrack::easeOf(r.keys(), {3000}).moves);
    CHECK(keytrack::movesSmoothly(r.keys()));
    CHECK(r.setEases({0, 1000, 2000}, Ease::Linear) && r.setEases({3000}, Ease::Smooth));
    CHECK(!keytrack::movesSmoothly(r.keys())); // only the last: nothing to shape
}

// The field of view and the distortion between keys: two Auto keys stay
// Auto (the blended angle picks the distortion), a fixed one blends with
// what an Auto one shows.
void testWideViewKeys()
{
    constexpr double deg = 3.14159265358979 / 180.0;
    ReframeTrack r;
    ReframePose narrow, wide;
    narrow.fov = 80.0 * deg;
    wide.fov = 180.0 * deg;
    r.upsert(0, narrow, 40);
    r.upsert(1000, wide, 40);
    ReframePose mid = r.sample(500);
    CHECK(std::abs(mid.fov - 130.0 * deg) < 1e-9 && mid.distortionIsAuto());
    CHECK(std::abs(view::distortionOf(mid) - view::autoDistortion(130.0 * deg)) < 1e-12);

    wide.distortion = 0.6f; // fixed; narrow's Auto shows 0
    r.upsert(1000, wide, 40);
    mid = r.sample(500);
    CHECK(!mid.distortionIsAuto() && std::abs(mid.distortion - 0.3f) < 1e-6f);
    CHECK(r.sample(1000).distortion == 0.6f && r.sample(0).distortionIsAuto());
    // Keys that differ only in distortion are a move.
    ReframeTrack s;
    ReframePose flat = narrow;
    flat.distortion = 0.0f;
    ReframePose bent = narrow;
    bent.distortion = 1.0f;
    s.upsert(0, flat, 40);
    s.upsert(1000, bent, 40);
    CHECK(std::abs(s.sample(500).distortion - 0.5f) < 1e-6f);
}

// Pitch goes round like yaw and roll: between keys at 170 and -170 degrees
// the view goes 20 degrees over the top, not 340 back through level; keys
// within the poles blend exactly as a plain blend does.
void testPitchOverTheTop()
{
    constexpr double deg = 3.14159265358979 / 180.0;
    ReframeTrack r;
    r.upsert(0, {0.0f, float(170.0 * deg), 0.0f, 1.0f}, 40);
    r.upsert(1000, {0.0f, float(-170.0 * deg), 0.0f, 1.0f}, 40);
    CHECK(std::abs(std::abs(r.sample(500).pitch) - 180.0 * deg) < 1e-5);
    CHECK(std::abs(r.sample(250).pitch) > 170.0 * deg);
    // Within the poles, to the bit, at the most two keys there can differ
    // (Natural going 0 -> 1 alongside reads back the blend's t).
    ReframeTrack s;
    const float lo = float(-89.0 * deg), hi = float(89.0 * deg);
    ReframePose a{0.0f, lo, 0.0f, 1.0f}, b{0.0f, hi, 0.0f, 1.0f};
    b.panini = 1.0f;
    s.upsert(0, a, 40);
    s.upsert(1000, b, 40);
    for (qint64 ms : {100, 333, 500, 871}) {
        const ReframePose p = s.sample(ms);
        CHECK(p.panini > 0.0f && p.panini < 1.0f && p.pitch == lo + (hi - lo) * p.panini);
    }
}

void testClipItemColor()
{
    ClipItem c;
    CHECK(c.color == ColorGrade{}); // defaults, all neutral

    ColorGrade g;
    g.exposureEv = 1.5f;
    g.contrast = -20.0f;
    g.saturation = 40.0f;
    g.temperature = -10.0f;
    CHECK(c.setColorGrade(g));
    CHECK(c.color == g);
    CHECK(!c.setColorGrade(g)); // no-op returns false

    // clamped to each field's own range
    ColorGrade extreme;
    extreme.exposureEv = 999.0f;
    extreme.contrast = 999.0f;
    extreme.saturation = -999.0f;
    extreme.temperature = -999.0f;
    CHECK(c.setColorGrade(extreme));
    CHECK(c.color.exposureEv == ColorGrade::kMaxExposureEv);
    CHECK(c.color.contrast == ColorGrade::kMaxPercent);
    CHECK(c.color.saturation == ColorGrade::kMinPercent);
    CHECK(c.color.temperature == ColorGrade::kMinPercent);
}

// The camera's own up axis in the world: a pose's rotation (Ry Rx Rz)
// applied to (0, 1, 0).
static std::array<float, 3> poseUp(const ReframePose &p)
{
    const float cy = std::cos(p.yaw), sy = std::sin(p.yaw);
    const float cp = std::cos(p.pitch), sp = std::sin(p.pitch);
    const float cr = std::cos(p.roll), sr = std::sin(p.roll);
    return {-cy * sr + sy * sp * cr, cp * cr, sy * sr + cy * sp * cr};
}

// Keyframe groups: an offset applied on top of the group's keys when the
// track is sampled -- a rotation in the view's own frame and a zoom on the
// field of view -- so the keys themselves stay as tracked, the offset clamps
// inside the sample, and ungrouping folds the offset in without moving the
// picture.
void testKeyGroups()
{
    ReframeTrack plain;
    plain.upsert(0, {0.2f, 0.1f, 0.0f, 1.5}, 40);
    plain.upsert(1000, {0.6f, 0.0f, 0.3f, 1.0}, 40);
    const ReframeTrack grouped = [&] {
        ReframeTrack r = plain;
        const int g = r.newGroup();
        CHECK(g == 1);
        CHECK(r.setKeysGroup({0, 1000}, g));
        CHECK(!r.setKeysGroup({0, 1000}, g)); // already so
        CHECK(r.keys()[0].group == g && r.keys()[1].group == g);
        return r;
    }();
    // No offset yet: bit-identical to the same keys ungrouped.
    for (qint64 ms : {qint64(0), qint64(250), qint64(500), qint64(1000)})
        CHECK(grouped.sample(ms) == plain.sample(ms));

    ReframeTrack r = grouped;
    const GroupOffset half = {0.5f, 0.0f, 0.0f, 2.0f};
    CHECK(r.setGroupOffset(1, 0, half, 40));
    CHECK(!r.setGroupOffset(1, 0, half, 40)); // unchanged
    const ReframePose a = r.sample(0), b = r.sample(1000);
    // The shown pose is the key's with the offset applied in its own frame.
    CHECK(a == withGroupOffset(r.keys()[0].pose, half));
    CHECK(b == withGroupOffset(r.keys()[1].pose, half));
    CHECK(std::abs(a.fov - 3.0) < 1e-6 && std::abs(b.fov - 2.0) < 1e-6);
    // The keys themselves still hold the tracked poses.
    CHECK(std::abs(r.keys()[0].pose.yaw - 0.2f) < 1e-6f &&
          std::abs(r.keys()[0].pose.fov - 1.5) < 1e-9);
    // A key's shown pose is effectivePose(), and the offset comes back out.
    CHECK(r.effectivePose(r.keys()[0]) == a);
    const ReframePose back = withoutGroupOffset(a, half);
    CHECK(std::abs(back.yaw - r.keys()[0].pose.yaw) < 1e-5f);
    CHECK(std::abs(back.pitch - r.keys()[0].pose.pitch) < 1e-5f);
    CHECK(std::abs(back.fov - r.keys()[0].pose.fov) < 1e-5);
    // A yaw offset turns about the view's own up axis, not the world's: on a
    // view looking steeply down the camera's up axis stays put, where turning
    // about the world's vertical would swing it round.
    {
        const ReframePose down{-0.4f, -1.4f, 0.2f, 1.0};
        const ReframePose turned = withGroupOffset(down, {0.3f, 0.0f, 0.0f, 1.0f});
        const std::array<float, 3> before = poseUp(down), after = poseUp(turned);
        for (int i = 0; i < 3; ++i)
            CHECK(std::abs(before[i] - after[i]) < 1e-5f);
        CHECK(std::abs(turned.yaw - down.yaw) > 0.05f); // it did turn
        // And a roll turns about the view's forward axis: the up axes differ.
        const ReframePose rolled = withGroupOffset(down, {0.0f, 0.0f, 0.3f, 1.0f});
        const std::array<float, 3> rup = poseUp(rolled);
        CHECK(std::abs(rup[0] - before[0]) + std::abs(rup[1] - before[1]) +
                  std::abs(rup[2] - before[2]) >
              0.05f);
    }
    // Any offset and pose: the inverse and the difference agree.
    for (float p : {0.0f, 0.9f, -1.4f, 2.0f}) {
        const ReframePose key{0.3f, p, 0.2f, 1.2};
        const GroupOffset o{0.25f, -0.15f, 0.1f, 1.3f};
        const ReframePose shown = withGroupOffset(key, o);
        const ReframePose out = withoutGroupOffset(shown, o);
        CHECK(std::abs(view::withinPoles(out).pitch - view::withinPoles(key).pitch) < 1e-4f);
        const GroupOffset got = groupOffsetBetween(key, shown);
        CHECK(std::abs(got.yaw - o.yaw) < 1e-4f && std::abs(got.pitch - o.pitch) < 1e-4f &&
              std::abs(got.roll - o.roll) < 1e-4f && std::abs(got.zoom - o.zoom) < 1e-4f);
    }

    // The offset tilts pitch without a stop (the view goes over the top) and
    // clamps the field of view at the projection's.
    ReframeTrack c;
    c.upsert(0, {0.0f, 1.5f, 0.0f, 1.0}, 40);
    const int cg = c.newGroup();
    c.setKeysGroup({0}, cg);
    c.setGroupOffset(cg, 0, {0.0f, 0.5f, 0.0f, 0.01}, 40);
    // Pitch keeps going over the top (no stop), in the pose nearest the key's.
    CHECK(std::abs(view::withinPoles(c.sample(0)).pitch -
                   view::withinPoles(withGroupOffset(c.keys()[0].pose, {0.0f, 0.5f, 0.0f, 1.0f}))
                       .pitch) < 1e-6f);
    CHECK(c.sample(0).pitch < -1.0f || c.sample(0).pitch > 1.0f); // past straight up
    CHECK(c.sample(0).fov == view::kMinFov);
    c.setGroupOffset(cg, 0, {0.0f, 0.0f, 0.0f, 100.0}, 40);
    CHECK(c.sample(0).fov == view::maxFov(c.keys()[0].pose));
    CHECK(c.removeGroupOffsetKeyNear(cg, 0, 40)); // no offset keys: zero offset
    CHECK(c.groupOffsetAt(cg, 0) == GroupOffset{});
    CHECK(std::abs(c.sample(0).pitch - 1.5f) < 1e-6f);

    // A hand-set key inside a group: the view given is the one that shows, so
    // the key stores the pose without the offset and keeps its group.
    const ReframePose set{0.9f, -0.2f, 0.1f, 1.2};
    r.upsert(0, set, 40);
    CHECK(r.keys()[0].group == 1);
    CHECK(std::abs(r.sample(0).yaw - set.yaw) < 1e-6f);
    CHECK(std::abs(r.sample(0).fov - set.fov) < 1e-6);

    // No jump across a group's edge: a key in the group next to one outside
    // it interpolates between the shown poses.
    ReframeTrack edge;
    edge.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    edge.upsert(1000, {0.2f, 0.0f, 0.0f, 1.0}, 40);
    const int eg = edge.newGroup();
    edge.setKeysGroup({0}, eg);
    edge.setGroupOffset(eg, 0, {0.4f, 0.0f, 0.0f, 1.0}, 40);
    CHECK(std::abs(edge.sample(0).yaw - 0.4f) < 1e-6f);
    CHECK(std::abs(edge.sample(500).yaw - 0.3f) < 1e-6f);
    CHECK(std::abs(edge.sample(1000).yaw - 0.2f) < 1e-6f);

    // Ungrouping folds the offset into the keys: the picture does not move.
    ReframeTrack u = grouped;
    u.setGroupOffset(1, 0, {0.5f, 0.0f, 0.0f, 2.0}, 40);
    const ReframePose before = u.sample(0);
    CHECK(u.ungroup(1));
    CHECK(u.keys()[0].group == 0 && u.keys()[1].group == 0 && u.groupIds().isEmpty());
    CHECK(std::abs(u.sample(0).yaw - before.yaw) < 1e-6f);
    CHECK(std::abs(u.sample(0).fov - before.fov) < 1e-6);

    // A group with nothing left in it is forgotten, offset and all; the next
    // group takes a fresh id.
    ReframeTrack p = grouped;
    p.setGroupOffset(1, 0, {0.5f, 0.0f, 0.0f, 2.0}, 40);
    CHECK(p.removeNear(0, 40)); // one key left: the group and its offset stay
    CHECK(p.groupIds() == QList<int>({1}) && !p.groupOffsetAt(1, 0).isIdentity());
    CHECK(p.removeNear(1000, 40));
    CHECK(p.groupIds().isEmpty());
    p.upsert(500, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    CHECK(p.newGroup() == 1); // no key or offset left holding it

    // Track subject's span goes in as a fresh group.
    ReframeTrack t;
    const int t1 =
        t.replaceSpan(1000, 2000, {{1500, {0.1f, 0.0f, 0.0f, 1.0}}}, ReframeTrack::kNewGroup);
    const int t2 =
        t.replaceSpan(1000, 2000, {{1500, {0.2f, 0.0f, 0.0f, 1.0}}}, ReframeTrack::kNewGroup);
    CHECK(t1 > 0 && t2 > 0); // the replaced group is gone, the new keys are grouped
    CHECK(t.keys()[0].group == t2);
    // Its transform starts as one identity offset key at the group's first key.
    CHECK(t.groupOffsetKeys(t2).size() == 1);
    if (t.groupOffsetKeys(t2).size() == 1) {
        CHECK(t.groupOffsetKeys(t2)[0].timeMs == 1500);
        CHECK(t.groupOffsetKeys(t2)[0].offset.isIdentity());
    }
    CHECK(t.groupIds() == QList<int>({t2}));
    t.replaceSpan(1000, 2000, {{1500, {0.2f, 0.0f, 0.0f, 1.0}}}, 0);
    CHECK(t.keys()[0].group == 0);

    // A group is one unbroken run of keys: a key added between two of its
    // keys joins it, and pasting onto one of them keeps it in the group. Its
    // stored pose is under the group's offset, as any key of the group's is.
    ReframeTrack k = grouped;
    k.upsert(500, withGroupOffset({0.5f, 0.1f, 0.1f, 1.2}, k.groupOffsetAt(1, 500)), 40);
    CHECK(k.count() == 3);
    CHECK(k.keys()[1].timeMs == 500 && k.keys()[1].group == 1);
    CHECK(std::abs(k.sample(500).yaw -
                   withGroupOffset({0.5f, 0.1f, 0.1f, 1.2}, k.groupOffsetAt(1, 500)).yaw) < 1e-4f);
    k.setKey(0, withGroupOffset({0.1f, 0.0f, 0.0f, 1.0}, k.groupOffsetAt(1, 0)),
             keytrack::Ease::Out, 40);
    CHECK(k.keys()[0].group == 1 && k.keys()[1].group == 1 && k.keys().last().group == 1);
    // Added between plain keys, or before or after the group: ungrouped.
    ReframeTrack k2;
    k2.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    k2.upsert(1000, {0.1f, 0.0f, 0.0f, 1.0}, 40);
    k2.upsert(2000, {0.2f, 0.0f, 0.0f, 1.0}, 40);
    const int kg = k2.newGroup();
    k2.setKeysGroup({1000, 2000}, kg);
    k2.upsert(500, {0.05f, 0.0f, 0.0f, 1.0}, 40); // before it
    CHECK(k2.keys()[1].timeMs == 500 && k2.keys()[1].group == 0);
    k2.upsert(3000, {0.3f, 0.0f, 0.0f, 1.0}, 40); // after it
    CHECK(k2.keys().last().group == 0);

    // A re-track that starts inside a group writes into that group and keeps
    // its offset keys (the framing survives); groupAt says which group the
    // playhead is inside of.
    {
        ReframeTrack tr;
        tr.replaceSpan(0, 1000, {{0, {0.0f, 0.0f, 0.0f, 1.0}}, {500, {0.1f, 0.0f, 0.0f, 1.0}}},
                       ReframeTrack::kNewGroup);
        const int g = tr.keys()[0].group;
        CHECK(g > 0);
        CHECK(tr.setGroupOffset(g, 0, {0.3f, 0.0f, 0.0f, 1.0}, 40));
        CHECK(tr.groupAt(250) == g);
        const int kept = tr.replaceSpan(
            400, 900, {{600, {0.2f, 0.0f, 0.0f, 1.0}}, {700, {0.3f, 0.0f, 0.0f, 1.0}}}, g);
        CHECK(kept == g);
        CHECK(tr.groupOffsetKeys(g).size() == 1); // still its one offset key
        CHECK(std::abs(tr.groupOffsetAt(g, 600).yaw - 0.3f) < 1e-6f);
        CHECK(tr.keys()[0].group == g && tr.keys().last().group == g);
        CHECK(tr.groupAt(-100) == g); // before it: the first key's group
    }
    // The key at or before the playhead decides; before the first key, the
    // first key's group.
    {
        ReframeTrack tr;
        tr.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);    // plain
        tr.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0}, 40); // the group's
        tr.upsert(2000, {0.0f, 0.0f, 0.0f, 1.0}, 40); // plain
        const int g = tr.newGroup();
        tr.setKeysGroup({1000}, g);
        CHECK(tr.groupAt(-100) == 0); // before the first key: its group (plain)
        CHECK(tr.groupAt(500) == 0);  // the key before has no group
        CHECK(tr.groupAt(1000) == g);
        CHECK(tr.groupAt(1500) == g);
        CHECK(tr.groupAt(2000) == 0);
    }
    {
        ReframeTrack tr;
        tr.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
        CHECK(tr.groupAt(0) == 0); // no group at all
    }
}

// A group's offset is its own little key track: one offset key holds its value
// throughout; two make a move (a slow zoom over the group), eased like view
// keys; between two keys of the group the offset is sampled at the playhead,
// so an offset key between view keys takes effect too.
void testKeyGroupOffsetTrack()
{
    // The group's view keys hold one shot (fov 1.0); the offset zooms 1 -> 2.
    ReframeTrack r;
    r.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    r.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    const int g = r.newGroup();
    r.setKeysGroup({0, 1000}, g);
    CHECK(r.setGroupOffset(g, 0, {0.0f, 0.0f, 0.0f, 1.0}, 40));
    CHECK(r.setGroupOffset(g, 1000, {0.0f, 0.0f, 0.0f, 2.0}, 40));
    CHECK(r.groupOffsetKeys(g).size() == 2);
    CHECK(std::abs(r.groupOffsetAt(g, 500).zoom - 1.5f) < 1e-5f); // even at rest at both ends
    CHECK(std::abs(r.sample(500).fov - 1.5) < 1e-5);
    CHECK(std::abs(r.sample(1000).fov - 2.0) < 1e-6);
    CHECK(std::abs(r.sample(0).fov - 1.0) < 1e-6);
    // Held after the last offset key, and before the first.
    CHECK(std::abs(r.sample(5000).fov - 2.0) < 1e-6);

    // An offset key between two view keys of the group is sampled there.
    CHECK(r.setGroupOffset(g, 500, {0.0f, 0.0f, 0.0f, 3.0}, 40));
    CHECK(std::abs(r.sample(500).fov - 3.0) < 1e-6);
    CHECK(!r.setGroupOffset(g, 520, {0.0f, 0.0f, 0.0f, 3.0}, 40)); // within snap: same key
    CHECK(r.groupOffsetKeys(g).size() == 3);
    CHECK(r.removeGroupOffsetKeyNear(g, 500, 40));
    CHECK(std::abs(r.sample(500).fov - 1.5) < 1e-5);

    // The offset key's ease shapes its move.
    CHECK(r.setGroupOffsetEase(g, 0, 40, keytrack::Ease::Out));
    const float out = r.groupOffsetAt(g, 500).zoom;
    CHECK(out > 1.5f);                                           // ahead of even, starting fast
    CHECK(!r.setGroupOffsetEase(g, 0, 40, keytrack::Ease::Out)); // already so
    r.setGroupOffsetEase(g, 0, 40, keytrack::Ease::Linear);
    CHECK(std::abs(r.groupOffsetAt(g, 500).zoom - 1.5f) < 1e-5f);

    // Across a group's edge the move is continuous, and the offset at the
    // key's own time is in the key's shown pose.
    ReframeTrack e;
    e.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    e.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    e.upsert(2000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    const int eg = e.newGroup();
    e.setKeysGroup({1000, 2000}, eg);
    e.setGroupOffset(eg, 1000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    e.setGroupOffset(eg, 2000, {0.0f, 0.0f, 0.0f, 2.0}, 40);
    const double justBefore = e.sample(998).fov, atKey = e.sample(1000).fov,
                 justAfter = e.sample(1002).fov;
    CHECK(std::abs(atKey - 1.0) < 1e-6);
    CHECK(std::abs(justBefore - atKey) < 0.01 && std::abs(justAfter - atKey) < 0.01);
    CHECK(std::abs(e.sample(1500).fov - 1.5) < 1e-5);
    const double beforeLast = e.sample(1998).fov, afterLast = e.sample(2002).fov;
    CHECK(std::abs(beforeLast - 2.0) < 0.01 && std::abs(afterLast - 2.0) < 0.01);

    // Re-authoring a grouped key stores its view under the offset at its time.
    CHECK(e.setGroupOffset(eg, 2000, {0.0f, 0.0f, 0.0f, 2.0}, 40) == false);
    e.upsert(2000, {0.0f, 0.0f, 0.0f, 0.8}, 40);
    CHECK(std::abs(e.sample(2000).fov - 0.8) < 1e-6);
    CHECK(std::abs(e.keys()[2].pose.fov - 0.4) < 1e-6); // stored without the x2

    // Ungrouping folds each key's offset at its own time into it.
    ReframeTrack u = r;
    const double at0 = u.sample(0).fov, at1 = u.sample(1000).fov;
    CHECK(u.ungroup(g));
    CHECK(std::abs(u.sample(0).fov - at0) < 1e-6);
    CHECK(std::abs(u.sample(1000).fov - at1) < 1e-6);

    // Previewing an offset edit not yet keyed: the view with the offset
    // replaced at the playhead.
    ReframeTrack v;
    v.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    v.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    const int vg = v.newGroup();
    v.setKeysGroup({0, 1000}, vg);
    v.setGroupOffset(vg, 0, {0.0f, 0.0f, 0.0f, 1.5}, 40);
    CHECK(v.sampleWithGroupOffset(500, vg, {0.0f, 0.0f, 0.0f, 1.5}) == v.sample(500));
    CHECK(std::abs(v.sampleWithGroupOffset(500, vg, {0.0f, 0.0f, 0.0f, 2.0}).fov - 2.0) < 1e-6);
    CHECK(std::abs(v.sampleWithGroupOffset(500, 0, {}).fov - v.sample(500).fov) < 1e-9);
    CHECK(std::abs(v.sample(500).fov - 1.5) < 1e-6); // the stored offset is untouched

    // Setting a whole offset track as given (a project load) keeps close keys.
    ReframeTrack l;
    l.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    const int lg = l.newGroup();
    l.setKeysGroup({0}, lg);
    l.setGroupOffsetKeys(lg, {{0, {0.0f, 0.0f, 0.0f, 1.0}, keytrack::Ease::Out},
                              {100, {0.0f, 0.0f, 0.0f, 2.0}, keytrack::Ease::Linear}});
    CHECK(l.groupOffsetKeys(lg).size() == 2);
    CHECK(l.groupOffsetKeys(lg)[0].ease == keytrack::Ease::Out);
    l.setGroupOffsetKeys(lg, {});
    CHECK(l.groupOffsetKeys(lg).isEmpty());
}

// The offset a view shows: offsetForView is the inverse of the sampling, so a
// previewed view keyed at the playhead stays as it was shown -- on a held
// key, between two group keys, and on the edge where the group's share fades
// into a plain neighbour. Off the group altogether it has no share to key.
void testGroupOffsetForView()
{
    ReframeTrack r;
    r.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    r.upsert(1000, {0.5f, 0.1f, 0.2f, 1.0}, 40);
    r.upsert(2000, {0.8f, 0.0f, 0.0f, 1.0}, 40); // plain
    r.upsert(3000, {1.0f, 0.0f, 0.0f, 1.0}, 40); // plain
    const int g = r.newGroup();
    r.setKeysGroup({0, 1000}, g);
    const GroupOffset want{0.3f, 0.1f, 0.2f, 1.4f};
    r.setGroupOffset(g, 0, want, 40);
    r.setGroupOffset(g, 1000, want, 40);

    const auto near = [](const GroupOffset &a, const GroupOffset &b) {
        return std::abs(a.yaw - b.yaw) < 1e-4f && std::abs(a.pitch - b.pitch) < 1e-4f &&
               std::abs(a.roll - b.roll) < 1e-4f && std::abs(a.zoom - b.zoom) < 1e-4f;
    };
    GroupOffset got;
    // From the group's first keyframe to its last (on the keys, between
    // them, held on a one-key group): the offset comes back out exactly.
    for (qint64 ms : {qint64(0), qint64(500), qint64(1000)}) {
        const ReframePose view = r.sampleWithGroupOffset(ms, g, want);
        CHECK(r.offsetForView(ms, g, view, &got));
        CHECK(near(got, want));
    }
    CHECK(r.groupCovers(g, 0) && r.groupCovers(g, 1000) && !r.groupCovers(g, -1));
    // Before the group's first key, after its last, or between plain keys:
    // no offset keyframe goes there (a blend's share is not a place to key).
    CHECK(!r.groupCovers(g, -500) && !r.groupCovers(g, 1500));
    for (qint64 ms : {qint64(-500), qint64(1500), qint64(2500)}) {
        CHECK(!r.offsetForView(ms, g, r.sampleWithGroupOffset(ms, g, want), &got));
    }
    CHECK(!r.offsetForView(500, 0, r.sample(500), &got)); // no group

    // Next to the group's edge a Smooth move leans on the key outside: the
    // offset still comes back out, whatever it was before, and the view
    // passes the edge without a step in its speed.
    ReframeTrack s;
    for (int i = 0; i < 5; ++i)
        s.upsert(i * 1000, {0.2f * float(i), 0.05f * float(i * i), 0.0f, 1.0}, 40);
    const int sg = s.newGroup();
    s.setKeysGroup({1000, 2000}, sg);
    s.setGroupOffset(sg, 1000, {0.05f, 0.02f, 0.0f, 1.0f}, 40);
    for (qint64 ms : {qint64(1000), qint64(1200), qint64(1500), qint64(1900)}) {
        const ReframePose view = s.sampleWithGroupOffset(ms, sg, want);
        CHECK(s.offsetForView(ms, sg, view, &got));
        CHECK(near(got, want));
    }
    const auto sYaw = [&s](qint64 ms) { return double(s.sample(ms).yaw); };
    for (qint64 ms : {qint64(1000), qint64(2000)}) {
        CHECK(speedOf(sYaw, ms) > 0.05);
        CHECK(std::abs(speedOf(sYaw, ms - 2) - speedOf(sYaw, ms + 2)) < 0.02);
    }

    // A one-key group covers its own key and nothing else.
    ReframeTrack b;
    b.upsert(0, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    b.upsert(1000, {0.0f, 0.0f, 0.0f, 1.0}, 40);
    const int bg = b.newGroup();
    b.setKeysGroup({0}, bg);
    b.setGroupOffset(bg, 0, {0.4f, 0.0f, 0.0f, 1.0}, 40);
    CHECK(b.groupCovers(bg, 0) && !b.groupCovers(bg, 1));
    CHECK(b.offsetForView(0, bg, b.sample(0), &got));
    CHECK(std::abs(got.yaw - 0.4f) < 1e-4f);
    CHECK(!b.offsetForView(450, bg, b.sample(450), &got));
    // At the group's edge the offset still fades into the plain neighbour.
    CHECK(std::abs(b.sample(500).yaw - 0.2f) < 0.01f); // half the offset at half way
}

} // namespace

int main()
{
    testClipItemTrim();
    testClipItemReframe();
    testInsetKeyTrack();
    testKeyEasing();
    testSmoothMoves();
    testEaseOfSeveral();
    testSoftMoves();
    testWideViewKeys();
    testKeyGroups();
    testKeyGroupOffsetTrack();
    testGroupOffsetForView();
    testPitchOverTheTop();
    testClipItemColor();
    return modeltest::finish("clip_item_test");
}
