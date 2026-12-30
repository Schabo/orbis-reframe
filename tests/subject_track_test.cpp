// src/track's reduceToKeys: a tracked path becomes a few reframe keys, and
// the smooth curve through them -- what the app plays between Smooth keys --
// stays within the tolerance of the smoothed path, without steps in its
// speed. The tracker itself takes a real clip (tools/track_subject).

#include "ReframeTrack.h"
#include "SubjectTracker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            ++g_failures;                                                                          \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
        }                                                                                          \
    } while (0)

constexpr double kDeg = std::numbers::pi / 180.0;

// 20 s of a subject that drifts, passes close by at 90 deg/s, then stays put;
// across the +/-180 seam, lost for half a second.
std::vector<track::TrackSample> pathAt(double fps)
{
    std::vector<track::TrackSample> samples;
    for (int i = 0; i < int(20.0 * fps); ++i) {
        const double s = i / fps;
        track::TrackSample t;
        t.tMs = std::llround(s * 1000.0);
        double yaw = 140.0 + 8.0 * std::sin(0.7 * s) + 90.0 / (1.0 + std::exp(-4.0 * (s - 10.0)));
        if (yaw > 180.0)
            yaw -= 360.0;
        t.yaw = yaw * kDeg;
        t.pitch = (-20.0 - 12.0 * std::exp(-(s - 10.0) * (s - 10.0))) * kDeg;
        t.good = s < 14.0 || s > 14.5;
        samples.push_back(t);
    }
    return samples;
}

void testReduce(double fps)
{
    const std::vector<track::TrackSample> samples = pathAt(fps);
    track::ReduceParams params;
    std::vector<track::PathKey> smoothed;
    const std::vector<track::PathKey> keys = track::reduceToKeys(samples, fps, params, &smoothed);
    CHECK(smoothed.size() == samples.size());
    CHECK(keys.size() >= 5 && keys.size() < 60);
    CHECK(keys.front().tMs == samples.front().tMs && keys.back().tMs == samples.back().tMs);

    ReframeTrack app;
    bool rising = true;
    for (size_t i = 0; i < keys.size(); ++i) {
        rising &= i == 0 || keys[i].tMs > keys[i - 1].tMs;
        app.setKey(keys[i].tMs, {float(keys[i].yaw), float(keys[i].pitch), 0.0f, 2.0},
                   keytrack::Ease::Smooth, 0);
    }
    CHECK(rising);

    double worst = 0.0, step = 0.0, apart = 0.0, before = 0.0;
    for (size_t i = 0; i < smoothed.size(); ++i) {
        const track::PathKey c = track::alongKeys(keys, smoothed[i].tMs);
        worst = std::max(worst, std::hypot((c.yaw - smoothed[i].yaw) * std::cos(c.pitch),
                                           c.pitch - smoothed[i].pitch)); // across the sphere
        const ReframePose p = app.sample(smoothed[i].tMs);
        apart =
            std::max({apart, std::abs(double(p.yaw) - c.yaw), std::abs(double(p.pitch) - c.pitch)});
        // The speed over 40 ms, against the 40 ms before.
        const double speed = (track::alongKeys(keys, smoothed[i].tMs + 40).yaw - c.yaw) / 0.04;
        const double last = (c.yaw - track::alongKeys(keys, smoothed[i].tMs - 40).yaw) / 0.04;
        step = std::max(step, std::abs(speed - last));
        before = std::max(before, std::abs(speed));
    }
    std::printf("  %.0f fps: %zu keys, %.2f deg off at most, speed to %.0f deg/s, step %.1f\n", fps,
                keys.size(), worst / kDeg, before / kDeg, step / kDeg);
    CHECK(worst <= params.tolRad * 1.01);
    CHECK(apart < 1e-5); // the app plays the curve they were chosen for
    CHECK(before > 60.0 * kDeg && step < 20.0 * kDeg);
}

// The wobble of the tracker's box doesn't reach the camera: a subject at a
// steady 10 deg/s, its position swinging by 0.8 deg three times in 2 s, which
// makes the raw path's speed 2 to 18 deg/s.
void testWobble()
{
    for (const double fps : {30.0, 100.0}) {
        std::vector<track::TrackSample> samples;
        for (int i = 0; i < int(12.0 * fps); ++i) {
            const double s = i / fps;
            track::TrackSample t;
            t.tMs = std::llround(s * 1000.0);
            t.yaw = (10.0 * s + 0.8 * std::sin(2.0 * std::numbers::pi * 1.5 * s)) * kDeg;
            t.good = true;
            samples.push_back(t);
        }
        const std::vector<track::PathKey> keys = track::reduceToKeys(samples, fps);
        double least = 1e9, most = 0.0;
        for (int64_t ms = 2000; ms < 10000; ms += 20) {
            const double speed =
                (track::alongKeys(keys, ms + 20).yaw - track::alongKeys(keys, ms).yaw) / 0.02 /
                kDeg;
            least = std::min(least, speed);
            most = std::max(most, speed);
        }
        std::printf("  wobble at %.0f fps: %zu keys, %.1f to %.1f deg/s\n", fps, keys.size(), least,
                    most);
        CHECK(least > 8.0 && most < 12.0);
    }
}

void testShortPaths()
{
    std::vector<track::TrackSample> samples = pathAt(30.0);
    CHECK(track::reduceToKeys({}, 30.0).empty());
    samples.resize(1);
    CHECK(track::reduceToKeys(samples, 30.0).size() == 1);
    samples = pathAt(30.0);
    samples.resize(2);
    const std::vector<track::PathKey> two = track::reduceToKeys(samples, 30.0);
    CHECK(two.size() == 2);
    CHECK(track::alongKeys(two, -100).yaw == two[0].yaw);
    CHECK(track::alongKeys(two, 10000).yaw == two[1].yaw);
    for (track::TrackSample &s : samples = pathAt(30.0)) // standing still
        s.yaw = s.pitch = 0.1;
    CHECK(track::reduceToKeys(samples, 30.0).size() == 2);
}

} // namespace

int main()
{
    for (const double fps : {25.0, 100.0})
        testReduce(fps);
    testWobble();
    testShortPaths();
    if (g_failures == 0)
        std::printf("subject_track_test: ok\n");
    else
        std::printf("subject_track_test: %d check(s) FAILED\n", g_failures);
    return g_failures ? 1 : 0;
}
