// src/ui/PlaybackController: a clip faster than the decoder keeps up with
// (a 16x fast forward) makes the clock wait for the picture, so the picture
// never falls far behind it and the next clip starts at its own speed rather
// than racing to catch up. On a BlankClipSource that takes 4 ms a frame
// (250 frames/s, where 16x of 25 fps needs 400), no GPU. And a run of frames
// the source refuses for its blur doesn't make the clock wait: the decoder
// is past them, only the picture stays.

#include "BlankClipSource.h"
#include "PlaybackController.h"
#include "PlaybackTuning.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

constexpr double kFps = 25.0;
constexpr int64_t kDurationMs = 60000;
constexpr qint64 kFastOutMs = 32000; // 0 .. 32 s at 16x: 2 s on the timeline
constexpr qint64 kSlowOutMs = 34000; // then 32 .. 34 s at 1x: 2 s more

// Every frame read, with when: (steady ns, source ms).
std::mutex g_mx;
std::vector<std::pair<qint64, qint64>> g_reads;

class SlowSource : public BlankClipSource {
public:
    SlowSource()
        : BlankClipSource(kFps, kDurationMs, false)
    {
    }
    stitch::Frame ReadFrame() override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        stitch::Frame f = BlankClipSource::ReadFrame();
        if (f.timestamp_ms >= 0) {
            std::lock_guard<std::mutex> lk(g_mx);
            g_reads.emplace_back(PlaybackController::steadyNs(), f.timestamp_ms);
        }
        return f;
    }
};

// A source time's place on the timeline (the two segments below).
qint64 timelineOf(qint64 sourceMs)
{
    return sourceMs < kFastOutMs ? sourceMs / 16 : kFastOutMs / 16 + (sourceMs - kFastOutMs);
}

// Refuses the frames of [kRefusedFromMs, kRefusedToMs) for their blur, as a
// stitch with more privacy regions than it takes does; 30 ms a frame, a
// little faster than the clip plays.
constexpr qint64 kRefusedFromMs = 2000;
constexpr qint64 kRefusedToMs = 5000;

class RefusingSource : public BlankClipSource {
public:
    RefusingSource()
        : BlankClipSource(kFps, kDurationMs, false)
    {
    }
    stitch::Frame ReadFrame() override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        stitch::Frame f = BlankClipSource::ReadFrame();
        m_refused = f.timestamp_ms >= kRefusedFromMs && f.timestamp_ms < kRefusedToMs;
        if (m_refused)
            f.rgba.clear(); // no picture, its time kept
        return f;
    }
    const std::string &GetLastError() const override { return m_refused ? m_why : m_none; }
    ReadFailure GetLastFailure() const override
    {
        return m_refused ? ReadFailure::TooManyBlurRegions : ReadFailure::None;
    }

private:
    bool m_refused = false;
    const std::string m_why = "too many privacy regions";
    const std::string m_none;
};

void testRefusedRun()
{
    PlaybackController controller;
    controller.setSourceFactory([] { return std::make_unique<RefusingSource>(); });
    PlaybackController::Segment seg;
    seg.sourcePath = QStringLiteral("refusing.360");
    seg.inMs = 0;
    seg.outMs = 6000;
    seg.clipId = 1;
    seg.fps = kFps;
    seg.sourceDurationMs = kDurationMs;

    // The clock's place at each hold: none inside the refused run, nor long
    // after it (the decoder never falls behind here).
    qint64 at = 0;
    std::vector<qint64> holds;
    bool ended = false;
    QObject::connect(&controller, &PlaybackController::positionChanged,
                     [&](qint64 ms, qint64) { at = ms; });
    QObject::connect(&controller, &PlaybackController::clockHeldChanged, [&](bool h) {
        if (h)
            holds.push_back(at);
    });
    QObject::connect(&controller, &PlaybackController::playingChanged, [&](bool playing) {
        if (!playing)
            ended = true;
    });

    QEventLoop loop;
    controller.setTimeline({seg});
    QTimer::singleShot(500, &controller, [&] { controller.play(); });
    QTimer::singleShot(15000, &loop, [&] { loop.quit(); }); // a hang fails below
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (ended)
            loop.quit();
    });
    poll.start(50);
    loop.exec();
    CHECK(ended);
    size_t late = 0;
    for (qint64 ms : holds)
        late += ms > 0 ? 1 : 0; // the first is the start's preroll
    std::printf("playback_pace_test: refused run: %zu hold(s) after the start\n", late);
    CHECK(late == 0);
}

void testFastThenSlow()
{
    PlaybackController controller;
    controller.setSourceFactory([] { return std::make_unique<SlowSource>(); });

    // One file split in two: the first part at 16x, the rest at 1x.
    PlaybackController::Segment fast;
    fast.sourcePath = QStringLiteral("slow.360");
    fast.inMs = 0;
    fast.outMs = kFastOutMs;
    fast.speed = 16.0;
    fast.clipId = 1;
    fast.fps = kFps;
    fast.sourceDurationMs = kDurationMs;
    PlaybackController::Segment slow = fast;
    slow.inMs = kFastOutMs;
    slow.outMs = kSlowOutMs;
    slow.speed = 1.0;
    slow.clipId = 2;

    std::vector<std::pair<qint64, qint64>> clock; // (steady ns, timeline ms)
    bool held = false;
    bool ended = false;
    QObject::connect(&controller, &PlaybackController::positionChanged,
                     [&](qint64 ms, qint64 atNs) { clock.emplace_back(atNs, ms); });
    QObject::connect(&controller, &PlaybackController::clockHeldChanged,
                     [&](bool h) { held = held || h; });
    QObject::connect(&controller, &PlaybackController::playingChanged, [&](bool playing) {
        if (!playing)
            ended = true;
    });

    QEventLoop loop;
    controller.setTimeline({fast, slow});
    QTimer::singleShot(500, &controller, [&] { controller.play(); });
    QTimer::singleShot(20000, &loop, [&] { loop.quit(); }); // a hang fails below
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (ended)
            loop.quit();
    });
    poll.start(50);
    loop.exec();
    CHECK(ended);

    // How far the clock ever ran ahead of the newest frame read by then. It
    // ran on unchecked before: 750 ms behind by the cut (the decoder making
    // 250 of the 400 frames a second the clip plays), which the 1x part then
    // played through at the decoder's pace.
    std::vector<std::pair<qint64, qint64>> reads;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        reads = g_reads;
    }
    qint64 worst = 0;
    size_t r = 0;
    qint64 newest = -1;
    for (const auto &[atNs, ms] : clock) {
        while (r < reads.size() && reads[r].first <= atNs)
            newest = std::max(newest, timelineOf(reads[r++].second));
        if (newest >= 0 && ms < kSlowOutMs - 50)
            worst = std::max(worst, ms - newest);
    }
    std::printf("playback_pace_test: %zu reads, %zu ticks, clock at most %lld ms ahead\n",
                reads.size(), clock.size(), static_cast<long long>(worst));
    CHECK(!reads.empty() && !clock.empty());
    CHECK(held); // it did wait
    CHECK(worst <= playbacktuning::kMaxBehindMs + 100);
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    testFastThenSlow();
    testRefusedRun();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("playback_pace_test: all passed\n");
    return 0;
}
