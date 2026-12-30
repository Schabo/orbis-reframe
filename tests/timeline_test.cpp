// Timeline, the main track: stream roles, mapping timeline time to clips,
// clip speed, insert / append / remove / move, split, the stitch a new clip
// starts with, keyboard navigation
// between cuts and keys, and the track queries behind adding files.
// Standalone (no event loop: same-thread signals fire inside emit); the
// exit code is the failure count.

#include "LensGuardChoices.h"
#include "support/ModelTest.h"

namespace {

// Which kind of mic an .insv audio stream is (docs/formats/insta360-x5.md): with
// two streams the first is the external mic, else the only one is the
// camera's.
void testStreamRoles()
{
    using R = Track::Role;
    CHECK(Track::roleOfStream(0, 1) == R::CameraMic);
    CHECK(Track::roleOfStream(0, 2) == R::ExternalMic);
    CHECK(Track::roleOfStream(1, 2) == R::CameraMic);
    CHECK(Track::roleOfStream(2, 3) == R::Free); // no known kind
    CHECK(Track::roleOfStream(1, 1) == R::Free);
}

void testTimelineMapping()
{
    Timeline tl;
    CHECK(tl.isEmpty());
    CHECK(tl.timelineToClip(0).clipIndex == -1);
    CHECK(tl.totalDurationMs() == 0);

    const int a = tl.appendClip("a.insv", 10000, 30.0);
    const int b = tl.appendClip("b.insv", 6000, 30.0);
    CHECK(tl.count() == 2);
    CHECK(a == 1 && b == 2); // ids are monotonic from 1
    CHECK(tl.totalDurationMs() == 16000);

    // trim a to [2000, 8000] -> it contributes 6000
    tl.setClipTrimIn(a, 2000);
    tl.setClipTrimOut(a, 8000);
    CHECK(tl.clipById(a)->trimmedDurationMs() == 6000);
    CHECK(tl.totalDurationMs() == 12000);

    auto p = tl.timelineToClip(3000);
    CHECK(p.clipIndex == 0 && p.clipLocalMs == 3000);
    p = tl.timelineToClip(6000); // the cut boundary belongs to the later clip
    CHECK(p.clipIndex == 1 && p.clipLocalMs == 0);
    p = tl.timelineToClip(9000);
    CHECK(p.clipIndex == 1 && p.clipLocalMs == 3000);
    p = tl.timelineToClip(999999); // past the end -> last clip, full span
    CHECK(p.clipIndex == 1 && p.clipLocalMs == 6000);
    p = tl.timelineToClip(-100); // before the start
    CHECK(p.clipIndex == 0 && p.clipLocalMs == 0);

    CHECK(tl.clipToTimeline(0, 3000) == 3000);
    CHECK(tl.clipToTimeline(1, 0) == 6000);
    CHECK(tl.clipToTimeline(1, 3000) == 9000);
    CHECK(tl.clipToTimeline(1, 999999) == 12000); // clamped to b's span
    CHECK(tl.clipToTimeline(5, 0) == 0);          // out-of-range index
}

void testClipSpeed()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 120.0);
    const int b = tl.appendClip("b.insv", 6000, 30.0);
    tl.setClipSpeed(a, 0.25); // 4x slow motion: a fills 40 s of timeline
    const ClipItem &ca = *tl.clipById(a);
    CHECK(ca.speed == 0.25);
    CHECK(ca.trimmedDurationMs() == 10000);
    CHECK(ca.timelineDurationMs() == 40000);
    CHECK(tl.totalDurationMs() == 46000);

    auto p = tl.timelineToClip(20000);
    CHECK(p.clipIndex == 0 && p.clipLocalMs == 20000);
    CHECK(ca.sourceAtLocalMs(p.clipLocalMs) == 5000); // timeline-local -> source
    CHECK(ca.localAtSourceMs(5000) == 20000);
    p = tl.timelineToClip(40000); // the cut belongs to b
    CHECK(p.clipIndex == 1 && p.clipLocalMs == 0);
    CHECK(tl.clipToTimeline(1, 1000) == 41000);

    // Trims stay in source time; the span follows them.
    tl.setClipTrimIn(a, 2000);
    CHECK(tl.clipById(a)->timelineDurationMs() == 32000);
    CHECK(tl.clipById(a)->sourceAtLocalMs(4000) == 3000);

    // Speed-up, clamping, junk.
    tl.setClipSpeed(b, 2.0);
    CHECK(tl.clipById(b)->timelineDurationMs() == 3000);
    tl.setClipSpeed(b, 4.0);
    CHECK(tl.clipById(b)->timelineDurationMs() == 1500);
    tl.setClipSpeed(b, 8.0);
    CHECK(tl.clipById(b)->speed == 8.0);
    CHECK(tl.clipById(b)->timelineDurationMs() == 750);
    tl.setClipSpeed(b, 16.0); // the fastest the Speed menu offers
    CHECK(tl.clipById(b)->speed == 16.0);
    CHECK(tl.clipById(b)->timelineDurationMs() == 375);
    tl.setClipSpeed(b, 100.0);
    CHECK(tl.clipById(b)->speed == ClipItem::kMaxSpeed);
    tl.setClipSpeed(b, 0.0);
    CHECK(tl.clipById(b)->speed == ClipItem::kMinSpeed);
    tl.setClipSpeed(b, std::numeric_limits<double>::quiet_NaN());
    CHECK(tl.clipById(b)->speed == ClipItem::kMinSpeed); // ignored

    // A split keeps the speed on both halves.
    const int right = tl.splitClip(a, 6000);
    CHECK(right != 0 && tl.clipById(right)->speed == 0.25 && tl.clipById(a)->speed == 0.25);
    CHECK(tl.clipById(a)->timelineDurationMs() == 16000);     // source [2000, 6000]
    CHECK(tl.clipById(right)->timelineDurationMs() == 16000); // source [6000, 10000]
}

void testKeyboardNavigation()
{
    Timeline tl;
    CHECK(tl.stepFrames(500, 1) == 0);                  // empty: clamped to [0, 0]
    const int a = tl.appendClip("a.insv", 10000, 30.0); // 33.3 ms frames
    tl.appendClip("b.insv", 6000, 25.0);                // 40 ms frames

    // Frame steps land on a frame's start, rounded up (a paused seek shows
    // the first frame at or after the target).
    CHECK(tl.stepFrames(0, 1) == 34);
    CHECK(tl.stepFrames(34, 1) == 67);
    CHECK(tl.stepFrames(67, -1) == 34);
    CHECK(tl.stepFrames(34, -1) == 0);
    CHECK(tl.stepFrames(0, -1) == 0); // nothing before the start
    CHECK(tl.stepFrames(50, 0) == 50);
    CHECK(tl.stepFrames(50, 1) == 100); // 50 shows frame 2 (67): on to frame 3
    // Across the cut: b's first frame, and back to a's last one.
    CHECK(tl.stepFrames(9990, 1) == 10000);
    CHECK(tl.stepFrames(10000, -1) == 9967);
    CHECK(tl.stepFrames(10000, 1) == 10040); // b's own frame rate
    // At the end.
    CHECK(tl.stepFrames(16000, 1) == 16000);
    CHECK(tl.stepFrames(16000, -1) == 15960);

    // Edit points: start, the cut, the end, an audio clip's start (its end
    // lies past the main timeline).
    const int t = tl.addTrack(Track::Kind::Audio);
    tl.addAudioClip(t, "song.mp3", 60000, 5000);
    CHECK(tl.adjacentEditPoint(0, 1) == 5000);
    CHECK(tl.adjacentEditPoint(5000, 1) == 10000);
    CHECK(tl.adjacentEditPoint(10000, 1) == 16000);
    CHECK(tl.adjacentEditPoint(16000, 1) == 16000); // nothing further
    CHECK(tl.adjacentEditPoint(10000, -1) == 5000);
    CHECK(tl.adjacentEditPoint(7000, -1) == 5000);
    CHECK(tl.adjacentEditPoint(0, -1) == 0);

    // Slow motion: a source frame spans more timeline.
    tl.setClipSpeed(a, 0.5);
    CHECK(tl.stepFrames(0, 1) == 68);
    CHECK(tl.stepFrames(68, 1) == 134);
    CHECK(tl.adjacentEditPoint(5000, 1) == 20000); // the cut moved
}

void testKeyNavigation()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 30.0);
    const int b = tl.appendClip("b.insv", 6000, 25.0);
    CHECK(tl.adjacentKey(0, 1) == 0); // no keys
    tl.upsertClipReframeKey(a, 1000, {});
    tl.upsertClipReframeKey(a, 8000, {});
    tl.upsertClipReframeKey(b, 2000, {}); // timeline 12000
    // Across clips, in timeline time.
    CHECK(tl.adjacentKey(0, 1) == 1000);
    CHECK(tl.adjacentKey(1000, 1) == 8000);
    CHECK(tl.adjacentKey(8000, 1) == 12000);
    CHECK(tl.adjacentKey(12000, 1) == 12000); // nothing further
    CHECK(tl.adjacentKey(12000, -1) == 8000);
    CHECK(tl.adjacentKey(1000, -1) == 1000);
    // A playhead a rounded ms off a key counts as on it.
    CHECK(tl.adjacentKey(7998, 1) == 12000);
    CHECK(tl.adjacentKey(1002, -1) == 1002);
    // Trimmed out of view: skipped. Trimming a's head moves b's key too.
    tl.setClipTrimIn(a, 2000);
    CHECK(tl.adjacentKey(0, 1) == 6000);
    CHECK(tl.adjacentKey(6000, 1) == 10000);
    // Slow motion stretches the key's place.
    tl.setClipSpeed(a, 0.5);
    CHECK(tl.adjacentKey(0, 1) == 12000);

    // An overlay clip's keys, when asked for: source -> timeline.
    const int t = tl.addTrack(Track::Kind::Video);
    const int o = tl.addVideoClip(t, "phone.mp4", 20000, 3000, 1080, 1920);
    tl.upsertTrackClipInsetKey(o, 500, {});
    tl.upsertTrackClipInsetKey(o, 4000, {});
    tl.upsertTrackClipInsetKey(o, 20000, {}); // on the trim-out: 1 ms before the end
    CHECK(tl.adjacentKey(0, 1, o) == 3500);
    CHECK(tl.adjacentKey(3500, 1, o) == 7000);
    CHECK(tl.adjacentKey(7000, 1, o) == 22999);
    if (const TrackClip *oc = tl.trackClipById(o)) { // K there replaces it
        tl.upsertTrackClipInsetKey(o, oc->sourceAtLocalMs(22999 - oc->startMs), {});
        CHECK(tl.trackClipById(o)->insetKeys.count() == 3);
    }
    CHECK(tl.adjacentKey(9000, -1, o) == 7000);
    CHECK(tl.adjacentKey(0, 1) == 12000); // the reframe keys, as before
}

// Ctrl+Up / Down: the marks of each main-track 360 clip's file, in
// timeline time, through trims, speed, a split and a second clip of the
// same file; a flat clip's file isn't asked.
void testMarkNavigation()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 30.0);
    tl.appendClip("b.insv", 6000, 25.0);
    QHash<QString, QList<qint64>> marks{{"a.insv", {1000, 8000}}, {"b.insv", {2000}}};
    QStringList asked;
    const Timeline::MarksOf of = [&](const QString &path) {
        asked << path;
        return marks.value(path);
    };
    CHECK(tl.adjacentMark(0, 1, {}) == 0); // nothing to ask
    CHECK(tl.adjacentMark(0, 1, of) == 1000);
    CHECK(tl.adjacentMark(1000, 1, of) == 8000);
    CHECK(tl.adjacentMark(8000, 1, of) == 12000);
    CHECK(tl.adjacentMark(12000, 1, of) == 12000); // nothing further
    CHECK(tl.adjacentMark(12000, -1, of) == 8000);
    CHECK(tl.adjacentMark(7998, 1, of) == 12000); // a rounded ms off: on it
    // Trimmed out of view: skipped; the later marks move with the trim.
    tl.setClipTrimIn(a, 2000);
    CHECK(tl.adjacentMark(0, 1, of) == 6000);
    CHECK(tl.adjacentMark(6000, 1, of) == 10000);
    // At double speed half as far.
    tl.setClipSpeed(a, 2.0);
    CHECK(tl.adjacentMark(0, 1, of) == 3000);
    CHECK(tl.adjacentMark(3000, 1, of) == 6000);
    // Split: both halves are the file's, each shows what's in its part.
    tl.setClipSpeed(a, 1.0);
    CHECK(tl.splitClip(a, 5000) != 0);
    CHECK(tl.adjacentMark(0, 1, of) == 6000);
    CHECK(tl.adjacentMark(6000, 1, of) == 10000);
    // A second clip of the same file: its marks too.
    tl.appendClip("a.insv", 10000, 30.0); // timeline 14000..24000
    CHECK(tl.adjacentMark(10000, 1, of) == 15000);
    CHECK(tl.adjacentMark(15000, 1, of) == 22000);
    // A flat clip has no camera marks: its file isn't asked.
    asked.clear();
    tl.appendClip("phone.mp4", 5000, 30.0, 1080, 1920, 0, true);
    marks.insert("phone.mp4", {100});
    CHECK(tl.adjacentMark(22000, 1, of) == 22000);
    CHECK(!asked.contains("phone.mp4"));
}

// The user's own marks and hidden camera marks: added within the source,
// refused on a mark already there, deleted or hidden at the playhead, kept
// through a trim, copied by a split and a duplicate, in source time at any
// speed; Ctrl+Up / Down over both kinds, hidden ones skipped; a flat clip
// has only its own.
void testUserMarks()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 30.0);
    const QList<qint64> camera{4000, 8000}; // a.insv's
    const Timeline::MarksOf of = [&](const QString &path) {
        return path == "a.insv" ? camera : QList<qint64>();
    };
    int changes = 0;
    QObject::connect(&tl, &Timeline::clipMarksChanged, [&](int id) { changes += id == a; });
    tl.addClipMark(a, 2000, camera);
    tl.addClipMark(a, 6000, camera);
    tl.addClipMark(a, 2020, camera); // within a frame of one: refused
    tl.addClipMark(a, 4010, camera); // on a camera mark: refused
    CHECK(tl.clipAt(0).marks == (QList<qint64>{2000, 6000}));
    CHECK(changes == 2);
    tl.addClipMark(a, 20000, camera); // past the end: on the last moment
    CHECK(tl.clipAt(0).marks.last() == 10000);
    tl.removeClipMark(a, 10000);
    // Both kinds shown, in order.
    const QList<ClipItem::Mark> shown = tl.clipAt(0).shownMarks(camera);
    CHECK(shown.size() == 4 && shown[0] == (ClipItem::Mark{2000, true}) &&
          shown[1] == (ClipItem::Mark{4000, false}) && shown[3] == (ClipItem::Mark{8000, false}));

    // Shift+M: the nearest within 150 ms -- the user's deleted, a camera
    // one hidden; nothing that far from any.
    changes = 0;
    tl.removeClipMarkNear(a, 6100, camera);
    CHECK(tl.clipAt(0).marks == QList<qint64>{2000});
    tl.removeClipMarkNear(a, 3900, camera);
    CHECK(tl.clipAt(0).hiddenMarks == QList<qint64>{4000});
    tl.removeClipMarkNear(a, 5000, camera);
    CHECK(changes == 2);
    CHECK(tl.clipAt(0).shownMarks(camera).size() == 2);
    // Navigation skips the hidden one.
    CHECK(tl.adjacentMark(0, 1, of) == 2000);
    CHECK(tl.adjacentMark(2000, 1, of) == 8000);
    // M on a hidden camera mark shows it again, rather than add a second.
    tl.addClipMark(a, 4000, camera);
    CHECK(tl.clipAt(0).hiddenMarks.isEmpty() && tl.clipAt(0).marks == QList<qint64>{2000});
    tl.setClipMarkHidden(a, 8000, true);
    tl.setClipMarkHidden(a, 4000, true);
    CHECK(tl.clipAt(0).hiddenMarks == (QList<qint64>{4000, 8000}));
    tl.showClipHiddenMarks(a);
    CHECK(tl.clipAt(0).hiddenMarks.isEmpty());
    tl.setClipMarkHidden(a, 8000, true);

    // A trim hides a mark outside it, doesn't delete it; Shift+M doesn't
    // reach past the trim.
    tl.setClipTrimIn(a, 3000);
    CHECK(tl.clipAt(0).marks == QList<qint64>{2000});
    CHECK(tl.adjacentMark(0, 1, of) == 1000); // camera 4000, 1 s in
    tl.removeClipMarkNear(a, 3050, camera);   // 2000 isn't in the clip
    CHECK(tl.clipAt(0).marks == QList<qint64>{2000});
    tl.setClipTrimIn(a, 0);
    CHECK(tl.adjacentMark(0, 1, of) == 2000);
    // At double speed: half as far, still at the same source time.
    tl.setClipSpeed(a, 2.0);
    CHECK(tl.adjacentMark(0, 1, of) == 1000);
    CHECK(tl.adjacentMark(1000, 1, of) == 2000);
    tl.setClipSpeed(a, 1.0);

    // Split: both halves keep both lists, each shows what's in its part.
    const int b = tl.splitClip(a, 5000);
    CHECK(b != 0);
    CHECK(tl.clipById(b)->marks == QList<qint64>{2000});
    CHECK(tl.clipById(b)->hiddenMarks == QList<qint64>{8000});
    CHECK(tl.adjacentMark(4000, 1, of) == 4000); // nothing after: 8000 hidden in b too
    // Hiding is per clip: shown again on b only.
    tl.setClipMarkHidden(b, 8000, false);
    CHECK(tl.clipById(a)->hiddenMarks == QList<qint64>{8000});
    CHECK(tl.adjacentMark(4000, 1, of) == 8000);
    // Duplicate: a copy with the same marks.
    const int d = tl.duplicateClip(a);
    CHECK(tl.clipById(d)->marks == QList<qint64>{2000} &&
          tl.clipById(d)->hiddenMarks == QList<qint64>{8000});

    // A flat clip: its own marks, no camera ones to hide.
    Timeline flat;
    const int f = flat.appendClip("phone.mp4", 5000, 30.0, 1920, 1080, 0, true);
    flat.addClipMark(f, 1000);
    flat.setClipMarkHidden(f, 1000, true);
    CHECK(flat.clipAt(0).marks == QList<qint64>{1000} && flat.clipAt(0).hiddenMarks.isEmpty());
    CHECK(flat.adjacentMark(0, 1, {}) == 1000);
    flat.removeClipMarkNear(f, 1100);
    CHECK(flat.clipAt(0).marks.isEmpty());
}

// A key a trim left on a clip's trim-out (the next clip's first frame) is
// reached on the clip's last frame, 1 ms before the cut, and a key set there
// -- the playhead's source time, as K takes it -- replaces it, at any speed.
void testKeyOnTrimOut()
{
    for (double speed : {1.0, 0.5, 2.0, 4.0}) {
        Timeline tl;
        const int a = tl.appendClip("a.insv", 10000, 30.0);
        tl.appendClip("b.insv", 6000, 25.0);
        tl.setClipSpeed(a, speed);
        tl.upsertClipReframeKey(a, 4000, {});
        tl.upsertClipReframeKey(a, 8000, {});
        tl.setClipTrimOut(a, 8000);
        const qint64 cut = tl.clipAt(0).timelineDurationMs();
        const qint64 at =
            tl.adjacentKey(tl.clipToTimeline(0, tl.clipAt(0).localAtSourceMs(4000)), 1);
        CHECK(at == cut - 1);
        const Timeline::Point pt = tl.timelineToClip(at);
        CHECK(pt.clipIndex == 0);
        tl.upsertClipReframeKey(a, tl.clipAt(0).sourceAtLocalMs(pt.clipLocalMs), {0.5f, 0, 0, 1});
        CHECK(tl.clipAt(0).reframe.keyTimes() == (QList<qint64>{4000, 8000}));
        CHECK(std::abs(tl.clipAt(0).reframe.sample(8000).yaw - 0.5f) < 1e-6f);
    }
}

void testTimelineStructure()
{
    Timeline tl;
    int inserted = 0, removed = 0, reordered = 0, trimTouched = 0, reframeTouched = 0;
    qint64 lastDuration = -1;
    QObject::connect(&tl, &Timeline::clipInserted, &tl, [&](int) { ++inserted; });
    QObject::connect(&tl, &Timeline::clipRemoved, &tl, [&](int) { ++removed; });
    QObject::connect(&tl, &Timeline::clipsReordered, &tl, [&] { ++reordered; });
    QObject::connect(&tl, &Timeline::clipTrimChanged, &tl,
                     [&](int, qint64, qint64) { ++trimTouched; });
    QObject::connect(&tl, &Timeline::clipReframeChanged, &tl, [&](int) { ++reframeTouched; });
    QObject::connect(&tl, &Timeline::durationChanged, &tl, [&](qint64 d) { lastDuration = d; });

    const int a = tl.appendClip("a.insv", 4000, 30.0);
    const int c = tl.appendClip("c.insv", 4000, 30.0);
    // insert b between them
    const int b = tl.insertClip(1, "b.insv", 4000, 30.0);
    CHECK(inserted == 3);
    CHECK(tl.count() == 3);
    CHECK(tl.indexOfId(a) == 0 && tl.indexOfId(b) == 1 && tl.indexOfId(c) == 2);
    CHECK(lastDuration == 12000);

    // out-of-range insert index clamps
    const int d = tl.insertClip(999, "d.insv", 2000, 30.0);
    CHECK(tl.indexOfId(d) == 3);
    CHECK(lastDuration == 14000);

    // move d to the front
    CHECK(tl.moveClip(d, 0));
    CHECK(reordered == 1);
    CHECK(tl.indexOfId(d) == 0 && tl.indexOfId(a) == 1);
    CHECK(!tl.moveClip(d, 0));   // already there -> no-op, no signal
    CHECK(!tl.moveClip(999, 1)); // unknown id
    CHECK(reordered == 1);

    // the order and the trims as the clips hold them
    tl.setClipTrimIn(a, 500);
    CHECK(trimTouched == 1);
    CHECK(tl.count() == 4);
    CHECK(tl.clipAt(0).sourcePath == "d.insv" && tl.clipAt(0).trimInMs == 0);
    CHECK(tl.clipAt(1).sourcePath == "a.insv" && tl.clipAt(1).trimInMs == 500 &&
          tl.clipAt(1).trimOutMs == 4000);

    // remove
    CHECK(tl.removeClip(b));
    CHECK(removed == 1);
    CHECK(tl.count() == 3 && tl.indexOfId(b) < 0);
    CHECK(!tl.removeClip(b)); // gone already
    CHECK(removed == 1);

    // reframe signal + unknown-id safety
    tl.upsertClipReframeKey(a, 1000, {});
    CHECK(reframeTouched == 1);
    tl.setClipTrimIn(999, 1000);            // must not crash / signal
    tl.upsertClipReframeKey(999, 1000, {}); // must not crash / signal
    CHECK(trimTouched == 1 && reframeTouched == 1);
    tl.replaceClipReframeSpan(a, 0, 2000, {{500, {}}, {1500, {}}}); // one edit, one signal
    CHECK(reframeTouched == 2 && tl.clipById(a)->reframe.count() == 2);
    tl.replaceClipReframeSpan(999, 0, 2000, {}); // unknown id: no signal
    CHECK(reframeTouched == 2);

    // a copied key lands with its pose and easing: one edit, one signal
    ReframeKey copied;
    copied.pose.yaw = 0.4f;
    copied.pose.fov = 1.3;
    copied.ease = keytrack::Ease::Out;
    tl.pasteClipReframeKeys(a, 2500, {copied});
    CHECK(reframeTouched == 3);
    {
        const ReframeTrack &t = tl.clipById(a)->reframe;
        const int i = t.keyTimes().indexOf(2500);
        CHECK(i >= 0);
        if (i >= 0)
            CHECK(t.keys()[i].ease == keytrack::Ease::Out &&
                  std::abs(t.keys()[i].pose.yaw - 0.4f) < 1e-6f &&
                  std::abs(t.keys()[i].pose.fov - 1.3) < 1e-6);
    }
    tl.pasteClipReframeKeys(999, 2500, {copied}); // unknown id: no signal
    CHECK(reframeTouched == 3);

    // colour: all four fields set together, one signal, unknown-id safety
    int colorTouched = 0;
    ColorGrade lastGrade;
    QObject::connect(&tl, &Timeline::clipColorChanged, &tl, [&](int, ColorGrade g) {
        ++colorTouched;
        lastGrade = g;
    });
    ColorGrade grade;
    grade.exposureEv = 1.0f;
    grade.saturation = -50.0f;
    tl.setClipColor(a, grade);
    CHECK(colorTouched == 1);
    CHECK(lastGrade == grade);
    CHECK(tl.clipById(a)->color == grade);
    tl.setClipColor(a, grade); // no-op -> no signal
    CHECK(colorTouched == 1);
    tl.setClipColor(999, grade); // unknown id -- must not crash / signal
    CHECK(colorTouched == 1);

    tl.clear();
    CHECK(tl.isEmpty() && lastDuration == 0);
}

// A block of copied keys lands with the earliest key at the base time and the
// others at their distance from it, poses and easings included: one edit, one
// signal. A key within 0.15 s of a target is removed first, so the pasted key
// takes the target time.
void testReframeKeyBlockPaste()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 30.0);
    int touched = 0;
    QObject::connect(&tl, &Timeline::clipReframeChanged, &tl, [&](int) { ++touched; });

    ReframeKey first;
    first.timeMs = 1000;
    first.pose.yaw = 0.2f;
    first.pose.fov = 1.1;
    first.ease = keytrack::Ease::In;
    ReframeKey second;
    second.timeMs = 3000;
    second.pose.yaw = -0.3f;
    second.pose.fov = 1.4;
    second.ease = keytrack::Ease::Out;
    // Out of order: the earliest key sets the base.
    CHECK(tl.pasteClipReframeKeys(a, 2500, {second, first}) == 0);
    CHECK(touched == 1);
    {
        const ReframeTrack &t = tl.clipById(a)->reframe;
        CHECK(t.keyTimes() == (QList<qint64>{2500, 4500}));
        const int i = t.keyTimes().indexOf(2500);
        const int j = t.keyTimes().indexOf(4500);
        CHECK(i >= 0 && j >= 0);
        if (i >= 0 && j >= 0)
            CHECK(std::abs(t.keys()[i].pose.yaw - 0.2f) < 1e-6f &&
                  std::abs(t.keys()[i].pose.fov - 1.1) < 1e-6 &&
                  t.keys()[i].ease == keytrack::Ease::In &&
                  std::abs(t.keys()[j].pose.yaw + 0.3f) < 1e-6f &&
                  std::abs(t.keys()[j].pose.fov - 1.4) < 1e-6 &&
                  t.keys()[j].ease == keytrack::Ease::Out);
    }
    tl.pasteClipReframeKeys(999, 2500, {first, second}); // unknown id: no signal
    CHECK(touched == 1);
    tl.pasteClipReframeKeys(a, 2500, {}); // no keys: no signal
    CHECK(touched == 1);

    // Targets 100 ms and 0 ms from keys already there: both are removed first,
    // and the pasted keys land at their target times.
    ReframeKey nearFirst;
    nearFirst.timeMs = 1000;
    nearFirst.pose.yaw = 0.9f;
    nearFirst.ease = keytrack::Ease::Out;
    ReframeKey nearSecond;
    nearSecond.timeMs = 3100;
    nearSecond.pose.yaw = -0.9f;
    nearSecond.ease = keytrack::Ease::In;
    CHECK(tl.pasteClipReframeKeys(a, 2400, {nearFirst, nearSecond}) == 0);
    CHECK(touched == 2);
    const ReframeTrack &t = tl.clipById(a)->reframe;
    CHECK(t.count() == 2 && t.keyTimes() == (QList<qint64>{2400, 4500}));
    const int i = t.keyTimes().indexOf(2400);
    const int j = t.keyTimes().indexOf(4500);
    if (i >= 0 && j >= 0)
        CHECK(std::abs(t.keys()[i].pose.yaw - 0.9f) < 1e-6f &&
              t.keys()[i].ease == keytrack::Ease::Out &&
              std::abs(t.keys()[j].pose.yaw + 0.9f) < 1e-6f &&
              t.keys()[j].ease == keytrack::Ease::In);
}

// Keys closer than 0.15 s keep their spacing through a paste. Keys that would
// land outside the clip's trim are dropped; the count says how many, and a
// paste with no key left makes no edit.
void testReframeKeyBlockPasteCloseAndTrim()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10000, 30.0);
    int touched = 0;
    QObject::connect(&tl, &Timeline::clipReframeChanged, &tl, [&](int) { ++touched; });

    ReframeKey closeFirst;
    closeFirst.timeMs = 1000;
    closeFirst.pose.yaw = 0.1f;
    ReframeKey closeSecond;
    closeSecond.timeMs = 1100;
    closeSecond.pose.yaw = 0.2f;
    CHECK(tl.pasteClipReframeKeys(a, 5000, {closeFirst, closeSecond}) == 0);
    CHECK(touched == 1);
    {
        const ReframeTrack &t = tl.clipById(a)->reframe;
        CHECK(t.keyTimes() == (QList<qint64>{5000, 5100}));
        const int i = t.keyTimes().indexOf(5000);
        const int j = t.keyTimes().indexOf(5100);
        if (i >= 0 && j >= 0)
            CHECK(std::abs(t.keys()[i].pose.yaw - 0.1f) < 1e-6f &&
                  std::abs(t.keys()[j].pose.yaw - 0.2f) < 1e-6f);
    }

    // Trim-out at 6000: a block at 5500 would put its second key at 7500.
    tl.setClipTrimOut(a, 6000);
    CHECK(touched == 1); // the keys in the clip stay
    ReframeKey inTrim;
    inTrim.timeMs = 1000;
    inTrim.pose.yaw = 0.3f;
    ReframeKey pastEnd;
    pastEnd.timeMs = 3000;
    pastEnd.pose.yaw = 0.4f;
    CHECK(tl.pasteClipReframeKeys(a, 5500, {inTrim, pastEnd}) == 1);
    CHECK(touched == 2);
    {
        const ReframeTrack &t = tl.clipById(a)->reframe;
        CHECK(t.keyTimes() == (QList<qint64>{5000, 5100, 5500}));
        const int i = t.keyTimes().indexOf(5500);
        if (i >= 0)
            CHECK(std::abs(t.keys()[i].pose.yaw - 0.3f) < 1e-6f);
    }

    // Both keys outside the trim: no edit, no signal, both counted.
    ReframeKey outsideFirst;
    outsideFirst.timeMs = 1000;
    ReframeKey outsideSecond;
    outsideSecond.timeMs = 2000;
    CHECK(tl.pasteClipReframeKeys(a, 6100, {outsideFirst, outsideSecond}) == 2);
    CHECK(touched == 2);
    CHECK(tl.clipById(a)->reframe.keyTimes() == (QList<qint64>{5000, 5100, 5500}));
}

void testTimelineSplit()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 20000, 30.0);
    tl.setClipTrimIn(a, 2000);
    tl.setClipTrimOut(a, 18000); // clip a spans source [2000, 18000)
    tl.upsertClipReframeKey(a, 5000, {0.5f, 0.0f, 0.0f, 1.2f});
    tl.upsertClipReframeKey(a, 15000, {1.0f, 0.0f, 0.0f, 1.0f});
    pane::Split side;
    side.layout = pane::Layout::SideBySide;
    tl.setClipSplit(a, side);
    tl.upsertClipReframeKey(a, 6000, {2.0f, 0.0f, 0.0f, 1.0f}, 1);

    // invalid split points -> 0, nothing changes
    CHECK(tl.splitClip(a, 2000) == 0);    // at the in-point
    CHECK(tl.splitClip(a, 2050) == 0);    // inside the min gap
    CHECK(tl.splitClip(a, 18000) == 0);   // at the out-point
    CHECK(tl.splitClip(999, 10000) == 0); // unknown id
    CHECK(tl.count() == 1);

    // valid split at source 10000
    const int b = tl.splitClip(a, 10000);
    CHECK(b != 0 && b != a);
    CHECK(tl.count() == 2);
    CHECK(tl.indexOfId(a) == 0 && tl.indexOfId(b) == 1);
    const ClipItem &left = tl.clipAt(0);
    const ClipItem &right = tl.clipAt(1);
    CHECK(left.trimInMs == 2000 && left.trimOutMs == 10000);
    CHECK(right.trimInMs == 10000 && right.trimOutMs == 18000);
    CHECK(right.sourcePath == left.sourcePath);
    // each half keeps the reframe keys inside it, every pane's
    CHECK(left.reframe.keyTimes() == QList<qint64>{5000});
    CHECK(right.reframe.keyTimes() == QList<qint64>{15000});
    CHECK(left.split == side && left.panes[0].keyTimes() == QList<qint64>{6000});
    CHECK(right.split == side && right.panes[0].isEmpty());
    // total trimmed length unchanged by a split
    CHECK(tl.totalDurationMs() == 16000);

    // A key on the cut goes to both halves.
    tl.upsertClipReframeKey(b, 14000, {});
    const int c = tl.splitClip(b, 14000);
    CHECK(tl.clipById(b)->reframe.keyTimes() == QList<qint64>{14000});
    CHECK(tl.clipById(c)->reframe.keyTimes() == (QList<qint64>{14000, 15000}));
}

// A trim removes the keys it leaves outside the clip, every pane's; keys on
// the in / out point stay. Widening the trim doesn't bring them back.
// A 360 clip's trims and splits land on frames: the one playback shows first
// at that time, or stops at. A saved trim and a flat clip's stay as they are.
void testTrimsLandOnFrames()
{
    const double fps = 30000.0 / 1001.0; // frame 30 at 1001 ms, 31 at 1034.4
    Timeline tl;
    const int a = tl.appendClip("a.insv", 10010, fps);
    const auto in = [&] { return tl.clipById(a)->trimInMs; };
    const auto out = [&] { return tl.clipById(a)->trimOutMs; };
    tl.setClipTrimIn(a, 1001); // a frame's own time
    CHECK(in() == 1001);
    tl.setClipTrimIn(a, 1035); // a frame's, rounded up: the same frame
    CHECK(in() == 1034);
    tl.setClipTrimIn(a, 1005); // between two: the next
    CHECK(in() == 1034);
    tl.setClipTrimOut(a, 5000); // frame 150 is at 5005
    CHECK(out() == 5005);
    tl.setClipTrimOut(a, 99999); // the source's end
    CHECK(out() == 10010);
    tl.setClipTrimIn(a, 99999); // the shortest clip: from a frame too
    CHECK(in() == 9910 || in() == 9877);

    tl.setClipTrims(a, 1005, 5000); // a saved project's
    CHECK(in() == 1005 && out() == 5000);
    tl.setClipTrimIn(a, 1005); // no move, no snap
    CHECK(in() == 1005);

    // A split, and a key at the cut kept on both sides.
    tl.upsertClipReframeKey(a, 2002, ReframePose{});
    const int right = tl.splitClip(a, 1980); // frame 60 is at 2002
    CHECK(right > 0 && out() == 2002 && tl.clipById(right)->trimInMs == 2002);
    CHECK(tl.clipById(a)->reframe.count() == 1 && tl.clipById(right)->reframe.count() == 1);

    const int flat = tl.appendClip("b.mp4", 10000, fps, 1920, 1080, 0, true);
    tl.setClipTrimIn(flat, 1005);
    tl.setClipTrimOut(flat, 5000);
    CHECK(tl.clipById(flat)->trimInMs == 1005 && tl.clipById(flat)->trimOutMs == 5000);
}

void testTrimRemovesKeys()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 20000, 30.0);
    pane::Split side;
    side.layout = pane::Layout::SideBySide;
    tl.setClipSplit(a, side);
    for (qint64 t : {1000, 4000, 9000, 16000})
        tl.upsertClipReframeKey(a, t, {});
    tl.upsertClipReframeKey(a, 2000, {}, 1);
    tl.upsertClipReframeKey(a, 12000, {}, 1);
    int reframeTouched = 0;
    QObject::connect(&tl, &Timeline::clipReframeChanged, &tl, [&](int) { ++reframeTouched; });

    tl.setClipTrimIn(a, 4000);
    CHECK(tl.clipById(a)->reframe.keyTimes() == (QList<qint64>{4000, 9000, 16000}));
    CHECK(tl.clipById(a)->panes[0].keyTimes() == QList<qint64>{12000});
    CHECK(reframeTouched == 1);
    tl.setClipTrimOut(a, 10000);
    CHECK(tl.clipById(a)->reframe.keyTimes() == (QList<qint64>{4000, 9000}));
    CHECK(tl.clipById(a)->panes[0].isEmpty());
    CHECK(reframeTouched == 2);
    tl.setClipTrimOut(a, 9500); // nothing left out: no reframe signal
    CHECK(reframeTouched == 2);
    tl.clearClipTrim(a);
    CHECK(tl.clipById(a)->reframe.keyTimes() == (QList<qint64>{4000, 9000}));
}

// A selection of keys removed at once (the timeline's key lane): only those
// times, only that pane, one signal; times without a key change nothing.
void testRemoveKeys()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 20000, 30.0);
    pane::Split side;
    side.layout = pane::Layout::SideBySide;
    tl.setClipSplit(a, side);
    for (qint64 t : {1000, 2000, 3000, 4000, 5000})
        tl.upsertClipReframeKey(a, t, {});
    tl.upsertClipReframeKey(a, 2000, {}, 1);
    int changes = 0;
    QObject::connect(&tl, &Timeline::clipReframeChanged, &tl, [&](int) { ++changes; });

    tl.removeClipReframeKeys(a, {2000, 3000, 4000});
    CHECK(tl.clipById(a)->reframe.keyTimes() == (QList<qint64>{1000, 5000}));
    CHECK(tl.clipById(a)->panes[0].keyTimes() == QList<qint64>{2000}); // the other pane's stays
    CHECK(changes == 1);
    tl.removeClipReframeKeys(a, {2500, 4000}); // no key there (any more)
    CHECK(changes == 1 && tl.clipById(a)->reframe.count() == 2);
    tl.removeClipReframeKeys(a, {2000}, 1);
    CHECK(tl.clipById(a)->panes[0].isEmpty() && changes == 2);
}

// Split screen: the layout and the pane cameras (ClipItem::paneTrack); the
// key edits address a pane; a flat clip refuses a split.
void testSplitScreen()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 20000, 30.0);
    int changes = 0;
    QObject::connect(&tl, &Timeline::clipReframeChanged, [&](int) { ++changes; });
    pane::Split grid;
    grid.layout = pane::Layout::Grid;
    std::vector<Timeline::PanePose> poses;
    for (int i = 0; i < 4; ++i)
        poses.push_back({i, {pane::fillYawOffset(grid.layout, i), 0.0f, 0.0f, 1.0f}});
    tl.setClipSplit(a, grid, 3000, &poses);
    CHECK(changes == 1); // one edit
    const ClipItem *c = tl.clipById(a);
    CHECK(c->paneCount() == 4);
    for (int i = 0; i < 4; ++i)
        CHECK(c->paneTrack(i).count() == 1 && c->paneTrack(i).keys()[0].timeMs == 3000);
    CHECK(&c->paneTrack(0) == &c->reframe && &c->paneTrack(7) == &c->reframe);
    CHECK(std::abs(c->paneTrack(3).keys()[0].pose.yaw - 3.14159265f) < 1e-5f);

    tl.setClipSplit(a, grid); // unchanged
    CHECK(changes == 1);
    tl.upsertClipReframeKey(a, 8000, {0.5f, 0.0f, 0.0f, 1.0f}, 2);
    CHECK(c->panes[1].count() == 2 && c->reframe.count() == 1);
    tl.removeClipReframeKeyNear(a, 8010, 2);
    CHECK(c->panes[1].count() == 1);
    tl.clearClipReframe(a, 3);
    CHECK(c->panes[2].isEmpty() && c->reframe.count() == 1);
    tl.replaceClipReframeSpan(a, 0, 20000, {ReframeKey{1000, {}, keytrack::Ease::Linear}}, 1);
    CHECK(c->panes[0].count() == 1 && c->panes[0].keys()[0].timeMs == 1000);

    // Next / previous key: the pane's, pane 0's on a clip with fewer panes.
    CHECK(tl.adjacentKey(0, 1, 0, 1) == 1000);
    CHECK(tl.adjacentKey(0, 1, 0, 0) == 3000);
    pane::Split side;
    side.layout = pane::Layout::SideBySide;
    tl.setClipSplit(a, side);
    CHECK(tl.adjacentKey(0, 1, 0, 3) == 3000);
    CHECK(c->panes[2].isEmpty() && c->panes[0].count() == 1); // kept

    // The gap is clamped.
    pane::Split wide = side;
    wide.gap = 1.0f;
    tl.setClipSplit(a, wide);
    CHECK(c->split.gap == pane::Split::kMaxGap);

    const int f = tl.appendClip("f.mp4", 5000, 30.0, 1920, 1080, 0, true);
    tl.setClipSplit(f, grid);
    CHECK(tl.clipById(f)->split.layout == pane::Layout::Single);
    CHECK(tl.clipById(f)->paneCount() == 1);
}

// Duplicate: a copy right after the clip, with its settings and its sound;
// the clips after it move right.
void testTimelineDuplicate()
{
    Timeline tl;
    const int a = tl.appendClip("a.insv", 20000, 30.0, 7680, 3840, 2);
    const int b = tl.appendClip("b.insv", 10000, 30.0, 7680, 3840, 2);
    tl.setClipTrimIn(a, 2000);
    tl.setClipTrimOut(a, 8000);
    tl.setClipSpeed(a, 2.0); // 3 s on the timeline
    tl.upsertClipReframeKey(a, 5000, {0.5f, 0.0f, 0.0f, 1.2f});
    ColorGrade g;
    g.contrast = 30.0f;
    tl.setClipColor(a, g);
    tl.setClipBlurPlates(a, true);
    pane::Split stacked;
    stacked.layout = pane::Layout::Stacked;
    tl.setClipSplit(a, stacked);

    CHECK(tl.duplicateClip(999) == 0);
    const int copy = tl.duplicateClip(a);
    CHECK(copy != 0 && copy != a && copy != b);
    CHECK(tl.count() == 3 && tl.indexOfId(copy) == 1 && tl.indexOfId(b) == 2);
    const ClipItem &c = *tl.clipById(copy);
    CHECK(c.sourcePath == "a.insv" && c.trimInMs == 2000 && c.trimOutMs == 8000);
    CHECK(c.speed == 2.0 && c.reframe.count() == 1 && c.color == g && c.blurPlates);
    CHECK(c.split == stacked);
    CHECK(tl.totalDurationMs() == 3000 + 3000 + 10000);

    // Each stream track: the original's sound, the copy's after it, then b's.
    const Track::Role roles[] = {Track::Role::CameraMic, Track::Role::ExternalMic};
    for (const Track::Role role : roles) {
        const Track *t = tl.trackById(tl.streamTrackId(role));
        CHECK(t && t->clips.size() == 3);
        if (!t || t->clips.size() != 3)
            continue;
        CHECK(t->clips[0].linkedClipId == a && t->clips[0].startMs == 0);
        CHECK(t->clips[1].linkedClipId == copy && t->clips[1].startMs == 3000);
        CHECK(t->clips[1].trimInMs == 2000 && t->clips[1].speed == 2.0);
        CHECK(t->clips[1].id != t->clips[0].id);
        CHECK(t->clips[2].linkedClipId == b && t->clips[2].startMs == 6000);
    }

    // Removing the copy takes only its own sound.
    tl.removeClip(copy);
    CHECK(tl.count() == 2);
    const Track *mic = tl.trackById(tl.streamTrackId(Track::Role::CameraMic));
    CHECK(mic && mic->clips.size() == 2 && mic->clips[0].linkedClipId == a);
}

// A clip put in whole keeps everything it has but its id and what belongs to
// its file, which every clip of the file shares.
void testInsertClipItem()
{
    Timeline from;
    const int a = from.appendClip("/v/a.insv", 20000, 30.0, 7680, 3840);
    from.setClipTrims(a, 1005, 9007); // not on frames
    from.upsertClipReframeKey(a, 2000, {0.5f, 0.1f, 0.0f, 1.2f});
    from.upsertClipReframeKey(a, 4000, {0.7f, 0.1f, 0.0f, 1.2f});
    const int group = from.addClipReframeGroup(a, {2000, 4000});
    CHECK(group > 0);
    from.setClipSpeed(a, 2.0);
    from.addClipMark(a, 3000);
    from.setClipBlurPlates(a, true);
    from.setSourceSyncAdjust("/v/a.insv", 4.5);
    const ClipItem clip = *from.clipById(a);

    Timeline tl;
    tl.appendClip("/v/b.insv", 5000, 30.0);
    tl.appendClip("/v/c.insv", 5000, 30.0);
    int insertedAt = -1;
    QObject::connect(&tl, &Timeline::clipInserted, [&](int index) {
        insertedAt = index;
        CHECK(tl.clipAt(index).speed == 2.0); // whole by the time anyone hears of it
    });
    const int id = tl.insertClipItem(1, clip, 2);
    CHECK(insertedAt == 1 && tl.count() == 3 && tl.indexOfId(id) == 1);
    const ClipItem &in = *tl.clipById(id);
    CHECK(in.trimInMs == 1005 && in.trimOutMs == 9007);
    CHECK(in.reframe.count() == 2 && in.reframe.keys()[1].group == group);
    CHECK(in.marks == QList<qint64>{3000} && in.blurPlates);
    CHECK(in.measured.syncAdjustMs == 4.5); // the file's first clip here
    int linked = 0;
    for (int i = 0; i < tl.trackCount(); ++i)
        for (const TrackClip &t : tl.trackAt(i).clips)
            linked += t.linkedClipId == id;
    CHECK(linked == 2); // its sound

    // The file's clips here keep what they have, and the new one takes it.
    tl.setSourceSyncAdjust("/v/a.insv", 6.0);
    const int again = tl.insertClipItem(99, clip); // past the end: at the end
    CHECK(again != id && tl.indexOfId(again) == 3);
    CHECK(tl.clipById(again)->measured.syncAdjustMs == 6.0);
    CHECK(tl.clipById(id)->measured.syncAdjustMs == 6.0);
}

// The guards a clip can be stitched for: its file's profiles and those its
// camera was calibrated with.
void testLensGuardChoices()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using S = orbiscore::LensGuardSetting;
    const LensGuardChoices x5{stitch::LensGuardProfiles::all()};
    const LensGuardChoices bare{};
    const LensGuardChoices standard{{}, true, false}; // no profiles, calibrated

    CHECK(!bare.offered().any());
    CHECK(standard.offered().has(G::Standard) && !standard.offered().has(G::Premium));

    // What a clip is stitched for: the calibration's guard, else the file's
    // profile, else bare -- a calibration it doesn't use changes nothing.
    SourceStitch s;
    s.lensGuard = G::Standard;
    CHECK(x5.stitchedFor(s) == G::Standard && bare.stitchedFor(s) == G::None);
    CHECK(standard.stitchedFor(s) == G::None);
    s.lensCalibration.emplace();
    s.lensCalibration->lensGuard = int(G::Standard);
    CHECK(standard.stitchedFor(s) == G::Standard && bare.stitchedFor(s) == G::Standard);

    // A new clip takes a calibrated guard only when its file says one was on.
    const LensGuardChoices premium{{}, false, true};
    CHECK(premium.forNewClip(G::Premium) == G::None);
    LensGuardChoices fitted = premium;
    fitted.file.setting = S::Fitted;
    CHECK(fitted.forNewClip(G::Premium) == G::Premium);
    fitted.file.setting = S::Bare;
    CHECK(fitted.forNewClip(G::Premium) == G::None);
    CHECK(x5.forNewClip(G::Premium) == G::Premium);

    // Apply to all clips.
    CHECK(standard.takes(G::Standard, x5) && !standard.takes(G::Premium, x5));
    CHECK(x5.takes(G::Standard, standard) && !bare.takes(G::Standard, x5));
    CHECK(standard.takes(G::None, standard) && standard.takes(G::None, x5));
    CHECK(!x5.takes(G::None, standard) && !x5.takes(G::None, bare)); // keeps its guards
    CHECK(x5.takes(G::None, x5) && !bare.takes(G::None, x5));
}

// A new 360 clip's lens guard is the nearest 360 clip's, narrowed to the
// profiles its file carries: a camera that records none (the ONE X2) gets
// None, as it would stitch bare anyway. Another clip of the same file keeps
// that file's guard as stored (an older project's Premium on an X2 clip
// renders the same and isn't rewritten).
void testInsertLensGuard()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    const stitch::LensGuardProfiles none{};
    const stitch::LensGuardProfiles standardOnly{true, false};
    CHECK(!none.any() && none.has(G::None) && !none.has(G::Premium));
    CHECK(standardOnly.usable(G::Premium) == G::None);
    CHECK(standardOnly.usable(G::Standard) == G::Standard);
    CHECK(stitch::LensGuardProfiles::all().usable(G::Premium) == G::Premium);

    Timeline tl;
    const int first = tl.appendClip("x2.insv", 10000, 30.0, 2880, 2880, 0, false, none);
    CHECK(tl.clipById(first)->sourceStitch.lensGuard == G::None); // not the Premium default
    CHECK(tl.clipById(first)->sourceStitch.stitchMethod ==
          stitch::PreviewStitchConfig::Method::New);
    const int x5 = tl.appendClip("x5.insv", 10000, 30.0, 3840, 3840);
    CHECK(tl.clipById(x5)->sourceStitch.lensGuard == G::Premium); // its own, not the clip before's
    setClipsStitch(tl, "x5.insv", G::Premium, stitch::PreviewStitchConfig::Method::DepthSeam,
                   std::nullopt);
    const int x2 = tl.appendClip("x2b.insv", 10000, 30.0, 2880, 2880, 0, false, none);
    CHECK(tl.clipById(x2)->sourceStitch.lensGuard == G::None);
    const int one = tl.appendClip("one.insv", 10000, 30.0, 3840, 3840, 0, false, standardOnly);
    CHECK(tl.clipById(one)->sourceStitch.lensGuard == G::None); // Premium, which it lacks
    const int x5b = tl.insertClip(2, "x5c.insv", 10000, 30.0, 3840, 3840, 0, false, standardOnly);
    CHECK(tl.clipById(x5b)->sourceStitch.lensGuard == G::None); // x5's Premium, which it lacks

    // A stored guard the file lacks stays with the file's other clips.
    setClipsStitch(tl, "x2.insv", G::Premium, stitch::PreviewStitchConfig::Method::DepthSeam,
                   std::nullopt);
    const int again = tl.appendClip("x2.insv", 10000, 30.0, 2880, 2880, 0, false, none);
    CHECK(tl.clipById(again)->sourceStitch.lensGuard == G::Premium);
}

// The camera's own lens-guard setting (an Insta360's field 68) decides
// whether a new file's clip has a guard; which one is the camera's where it
// names one (the X4), else Premium where the file has it, not the
// neighbour's. A file's other clips keep what the user chose for it.
void testInsertLensGuardFromCamera()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using S = orbiscore::LensGuardSetting;
    stitch::LensGuardProfiles bare = stitch::LensGuardProfiles::all();
    bare.setting = S::Bare;
    stitch::LensGuardProfiles guarded = stitch::LensGuardProfiles::all();
    guarded.setting = S::Fitted;
    stitch::LensGuardProfiles standardOnly{true, false, S::Fitted};
    CHECK(bare.forNewClip(G::Premium) == G::None && bare.forNewClip(G::Standard) == G::None);
    CHECK(guarded.forNewClip(G::None) == G::Premium &&
          guarded.forNewClip(G::Standard) == G::Standard);
    CHECK(standardOnly.forNewClip(G::None) == G::Standard);
    CHECK(standardOnly.forNewClip(G::Premium) == G::Standard);
    const stitch::LensGuardProfiles unsaid = stitch::LensGuardProfiles::all();
    CHECK(unsaid.forNewClip(G::None) == G::None && unsaid.forNewClip(G::Standard) == G::Standard);
    const stitch::LensGuardProfiles noProfiles{false, false, S::Fitted}; // nothing to stitch with
    CHECK(noProfiles.forNewClip(G::Premium) == G::None);
    // Named by the camera: that guard, whatever the neighbour has; named
    // without a profile for it, as a guard fitted.
    stitch::LensGuardProfiles standard = stitch::LensGuardProfiles::all();
    standard.setting = S::Standard;
    stitch::LensGuardProfiles premium = stitch::LensGuardProfiles::all();
    premium.setting = S::Premium;
    CHECK(standard.forNewClip(G::Premium) == G::Standard &&
          standard.forNewClip(G::None) == G::Standard);
    CHECK(premium.forNewClip(G::Standard) == G::Premium &&
          premium.forNewClip(G::None) == G::Premium);
    const stitch::LensGuardProfiles premiumOnlyNamedStandard{false, true, S::Standard};
    CHECK(premiumOnlyNamedStandard.forNewClip(G::None) == G::Premium);

    Timeline tl;
    const int a = tl.appendClip("bare.insv", 10000, 30.0, 3840, 3840, 0, false, bare);
    CHECK(tl.clipById(a)->sourceStitch.lensGuard == G::None); // not the Premium default
    const int b = tl.appendClip("guarded.insv", 10000, 30.0, 3840, 3840, 0, false, guarded);
    CHECK(tl.clipById(b)->sourceStitch.lensGuard == G::Premium); // the clip before is bare
    setClipsStitch(tl, "guarded.insv", G::Standard, stitch::PreviewStitchConfig::Method::New,
                   std::nullopt);
    const int c = tl.appendClip("guarded2.insv", 10000, 30.0, 3840, 3840, 0, false, guarded);
    CHECK(tl.clipById(c)->sourceStitch.lensGuard == G::Premium); // not the neighbour's Standard
    const int d = tl.appendClip("bare2.insv", 10000, 30.0, 3840, 3840, 0, false, bare);
    CHECK(tl.clipById(d)->sourceStitch.lensGuard == G::None);
    // The user's choice for a file holds for its other clips.
    setClipsStitch(tl, "bare.insv", G::Premium, stitch::PreviewStitchConfig::Method::New,
                   std::nullopt);
    const int e = tl.appendClip("bare.insv", 10000, 30.0, 3840, 3840, 0, false, bare);
    CHECK(tl.clipById(e)->sourceStitch.lensGuard == G::Premium);
}

// newClip: the clip insertClip would add, without adding it -- what the
// Media tab's preview plays a file as: the nearest 360 clip's
// stabilization, the file's own clips' stitch settings, else the defaults
// (not the nearest clip's).
void testNewClip()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    Timeline tl;
    {
        const ClipItem c = tl.newClip(0, "a.insv", 10000, 30.0, 3840, 3840);
        CHECK(c.stabilization.mode == orbiscore::StabMode::Off); // no clip to take it from
        CHECK(c.trimOutMs == 10000 && c.reframe.isEmpty());
    }
    const int a = tl.appendClip("a.insv", 10000, 30.0, 3840, 3840);
    orbiscore::StabConfig lean;
    lean.mode = orbiscore::StabMode::LeanFollow;
    tl.setClipStabilization(a, lean);
    setClipsStitch(tl, "a.insv", G::Standard, stitch::PreviewStitchConfig::Method::DepthSeam,
                   std::nullopt);
    tl.appendClip("flat.mp4", 5000, 30.0, 1920, 1080, 0, true);
    const ClipItem b = tl.newClip(tl.count(), "b.insv", 8000, 30.0, 3840, 3840);
    CHECK(b.stabilization.mode == orbiscore::StabMode::LeanFollow); // past the flat clip
    CHECK(b.sourceStitch.lensGuard == G::Premium && !b.flat);       // not a.insv's Standard
    const ClipItem again = tl.newClip(tl.count(), "a.insv", 10000, 30.0, 3840, 3840);
    CHECK(again.sourceStitch.stitchMethod == stitch::PreviewStitchConfig::Method::DepthSeam);
    CHECK(tl.count() == 2); // nothing went in
}

// Transitions: one per cut, kept at its cut through a split or a copy of
// the clip before it, dropped with the cut; what plays is shortened to the
// footage past the trims and to half of either clip.
void testTransitions()
{
    Timeline tl;
    int changed = 0;
    QObject::connect(&tl, &Timeline::transitionsChanged, [&changed] { ++changed; });
    const int a = tl.appendClip("a.insv", 20000, 30.0);
    const int b = tl.appendClip("b.insv", 20000, 30.0);
    const int c = tl.appendClip("c.insv", 20000, 30.0);
    tl.setClipTrimIn(a, 2000);
    tl.setClipTrimOut(a, 10000); // 8 s, 10 s past its end
    tl.setClipTrimIn(b, 3000);
    tl.setClipTrimOut(b, 13000); // 10 s, 3 s before its start

    CHECK(!tl.setTransition(c, Transition::Type::Crossfade, 1000)); // no clip after c
    CHECK(tl.setTransition(a, Transition::Type::Crossfade, 1000));
    CHECK(changed == 1);
    CHECK(!tl.setTransition(a, Transition::Type::Crossfade, 1000)); // unchanged
    CHECK(changed == 1);
    const Transition *t = tl.transitionAfter(a);
    CHECK(t && t->rightClipId == b && tl.transitions().size() == 1);
    if (!t)
        return;
    Timeline::TransitionSpan span = tl.transitionSpan(*t);
    CHECK(span.cutMs == 8000 && span.durationMs == 1000 && span.plays());
    CHECK(span.startMs() == 7500 && span.endMs() == 8500);
    CHECK(span.limit == Timeline::TransitionSpan::Limit::None);
    // The footage it shows past the trims, at each clip's speed.
    qint64 from = 0, to = 0;
    CHECK(tl.shownSourceRange(a, from, to) && from == 2000 && to == 10500);
    tl.setClipSpeed(b, 2.0);
    CHECK(tl.shownSourceRange(b, from, to) && from == 2000 && to == 13000);
    tl.setClipSpeed(b, 1.0);
    CHECK(tl.shownSourceRange(c, from, to) && from == 0 && to == 20000);
    CHECK(!tl.shownSourceRange(999, from, to));

    // Clamped to [kMinMs, kMaxMs]; then shortened by what there is: b has 3 s
    // before its trim-in, so 6 s at most...
    tl.setTransition(a, Transition::Type::Crossfade, 60000);
    t = tl.transitionAfter(a);
    CHECK(t->durationMs == Transition::kMaxMs);
    span = tl.transitionSpan(*t);
    CHECK(span.durationMs == 6000 && span.limit == Timeline::TransitionSpan::Limit::FootageAfter);
    // ... 1.5 s of it at double speed; and with nothing past a's end, none.
    tl.setClipSpeed(b, 2.0);
    CHECK(tl.transitionSpan(*tl.transitionAfter(a)).durationMs == 3000);
    tl.setClipSpeed(b, 1.0);
    tl.setClipTrimOut(a, 20000);
    span = tl.transitionSpan(*tl.transitionAfter(a));
    CHECK(span.durationMs == 0 && !span.plays());
    CHECK(span.limit == Timeline::TransitionSpan::Limit::FootageBefore);
    // A dip to black fades within the clips: no footage past the trims
    // needed, none shown; changing the type is a change.
    const int changedDip = changed;
    CHECK(tl.setTransition(a, Transition::Type::DipToBlack, 2000));
    CHECK(changed == changedDip + 1);
    span = tl.transitionSpan(*tl.transitionAfter(a));
    CHECK(span.durationMs == 2000 && span.limit == Timeline::TransitionSpan::Limit::None);
    CHECK(tl.shownSourceRange(a, from, to) && from == 2000 && to == 20000);
    CHECK(tl.shownSourceRange(b, from, to) && from == 3000 && to == 13000);
    tl.setTransition(a, Transition::Type::Crossfade, Transition::kMaxMs);
    // Half of the shorter clip at most.
    tl.setClipTrimIn(a, 15000);
    tl.setClipTrimOut(a, 18000); // 3 s
    span = tl.transitionSpan(*tl.transitionAfter(a));
    CHECK(span.durationMs == 3000 && span.limit == Timeline::TransitionSpan::Limit::ClipLength);

    // A split of the clip before keeps it at the cut: the right part's now.
    const int changedBefore = changed;
    const int a2 = tl.splitClip(a, 16500);
    CHECK(a2 != 0 && !tl.transitionAfter(a) && tl.transitionAfter(a2));
    CHECK(changed == changedBefore + 1);
    // So does a copy of it.
    const int a3 = tl.duplicateClip(a2);
    CHECK(!tl.transitionAfter(a2) && tl.transitionAfter(a3) &&
          tl.transitionAfter(a3)->rightClipId == b);
    // Splitting the clip after it changes nothing.
    tl.splitClip(b, 8000);
    CHECK(tl.transitionAfter(a3) && tl.transitionAfter(a3)->rightClipId == b);

    // A cut that goes takes its transition with it: a clip put in between,
    // a reorder, a removal.
    tl.setTransition(b, Transition::Type::Crossfade, 500); // b | its split part
    CHECK(tl.transitions().size() == 2);
    tl.insertClip(tl.indexOfId(b), "d.insv", 5000, 30.0); // between a3 and b
    CHECK(tl.transitions().size() == 1 && !tl.transitionAfter(a3));
    tl.moveClip(b, tl.count() - 1);
    CHECK(tl.transitions().isEmpty());
    tl.setTransition(a, Transition::Type::Crossfade, 500);
    CHECK(tl.removeTransition(a) && !tl.removeTransition(a));
    tl.setTransition(a, Transition::Type::Crossfade, 500);
    tl.removeClip(tl.clipAt(tl.indexOfId(a) + 1).id);
    CHECK(tl.transitions().isEmpty());
    tl.setTransition(a, Transition::Type::Crossfade, 500);
    tl.clear();
    CHECK(tl.transitions().isEmpty());
}

// Where added files go and what an audio clip links to: the first track
// with room, the nearest clip of the same footage, an overlay's own sound.
void testTrackQueries()
{
    Timeline t;
    t.appendClip("/v/ride.insv", 20000, 30.0);
    const int music = t.addTrack(Track::Kind::Audio, "Music");
    const int more = t.addTrack(Track::Kind::Audio, "More");
    t.addAudioClip(music, "/m/a.wav", 5000, 1000); // 1 s .. 6 s
    auto anyAudio = [](const Track &) { return true; };
    CHECK(t.freeTrackFor(0, 1000, false, anyAudio) != 0);
    CHECK(t.freeTrackFor(2000, 3000, false, [&](const Track &tr) { return tr.id == music; }) == 0);
    CHECK(t.freeTrackFor(2000, 3000, false,
                         [&](const Track &tr) { return tr.id == music || tr.id == more; }) == more);
    CHECK(t.freeTrackFor(6000, 7000, false, [&](const Track &tr) { return tr.id == music; }) ==
          music);                                        // touching the end is room
    CHECK(t.freeTrackFor(0, 1000, true, anyAudio) == 0); // no overlay track yet

    // An overlay of a file with sound: its audio track is made, and asking
    // again gives the same clip.
    const int ov = t.addTrack(Track::Kind::Video, "V1");
    CHECK(t.freeTrackFor(0, 1000, true, anyAudio) == ov);
    const int clip = t.addVideoClip(ov, "/v/phone.mp4", 4000, 2000, 1080, 1920);
    const int sound = t.addOverlaySound(clip);
    CHECK(sound != 0 && t.addOverlaySound(clip) == sound);
    int soundTrack = 0;
    const TrackClip *s = t.trackClipById(sound, &soundTrack);
    CHECK(s && s->linkedClipId == clip && s->startMs == 2000);
    CHECK(soundTrack == t.audioTrackId(ov));
    CHECK(t.addOverlaySound(sound) == 0); // not an overlay clip

    // Unlinked, it links back to its overlay; a main-track clip's sound to
    // that clip.
    t.linkAudioClip(sound, 0);
    if (const TrackClip *u = t.trackClipById(sound))
        CHECK(t.linkTargetFor(*u) == clip);
    TrackClip stray;
    stray.sourcePath = "/v/ride.insv";
    stray.sourceDurationMs = 20000;
    stray.trimInMs = 5000;
    stray.trimOutMs = 8000;
    stray.startMs = 5000;
    CHECK(t.linkTargetFor(stray) == t.clipAt(0).id);
    stray.sourcePath = "/v/other.insv";
    CHECK(t.linkTargetFor(stray) == 0);
}

} // namespace

int main()
{
    testStreamRoles();
    testTimelineMapping();
    testClipSpeed();
    testKeyboardNavigation();
    testKeyNavigation();
    testKeyOnTrimOut();
    testMarkNavigation();
    testUserMarks();
    testTrimsLandOnFrames();
    testTrimRemovesKeys();
    testRemoveKeys();
    testTimelineStructure();
    testReframeKeyBlockPaste();
    testReframeKeyBlockPasteCloseAndTrim();
    testTimelineSplit();
    testSplitScreen();
    testTimelineDuplicate();
    testInsertClipItem();
    testLensGuardChoices();
    testInsertLensGuard();
    testInsertLensGuardFromCamera();
    testNewClip();
    testTransitions();
    testTrackQueries();
    return modeltest::finish("timeline_test");
}
