// TimelineWidget's mouse handling (extra tracks), driven with QTest on the
// offscreen platform: audio clip select / move / cross-track move / trims,
// snapping, the track mute box, and that the main track still seeks and
// reorders; overlay (video) tracks above the main track; rows scrolling
// when the widget is shorter than them, also while a drag is held at
// their edge; folding a video's sound tracks; keyframe diamonds that
// highlight and seek; selecting keys in a clip's key lane and deleting them;
// gestures held while the model changes under them; the export range.
// Exit code is the failure count.
// ORBIS_TIMELINE_SHOT=<path> saves a picture of the widget at the end.

#include "TimelineWidget.h"
#include "Theme.h"
#include "../src/core/Transition.h"
#include "support/DragPos.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QLineEdit>
#include <QMenu>
#include <QTimer>
#include <QMimeData>
#include <QScrollBar>
#include <QUrl>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QWheelEvent>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>
#include <QToolTip>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

// Layout constants mirrored from TimelineWidget.cpp.
constexpr int kHeaderW = 180;
constexpr int kMarginX = 3;
constexpr int kRulerH = 14;
constexpr int kMainH = 50; // its key lane, kKeyLaneH = 11, along the bottom
constexpr int kTrackH = 28;
constexpr int kOverlayH = 36; // an overlay track's row: its clips' key lane, 9 px, at the bottom
constexpr int kRowGap = 2;
constexpr int kGroupGap = 8;                    // between two groups of tracks (and the main track)
constexpr int kWidth = kHeaderW + 3 + 1000 + 3; // 1000 px for the extent: 1 px = extent / 1000

// Row i's centre when all the tracks are in one group (the Audio group, as
// the Fixture's).
int trackY(int i)
{
    return kRulerH + kMainH + kRowGap + kGroupGap + i * (kTrackH + kRowGap) + kTrackH / 2;
}
int mainY() { return kRulerH + kMainH / 2; }

struct Fixture {
    TimelineWidget w;
    Fixture()
    {
        // Main track: 10 s + 10 s. Audio: clip 100 on track 1 at 2..12 s, clip
        // 101 on track 2 at 15..20 s. The extent is 20 s: x = 183 + ms / 20.
        TimelineWidget::Clip a, b;
        a.id = 1;
        a.label = "a";
        a.trimOutMs = a.sourceDurationMs = 10000;
        b.id = 2;
        b.label = "b";
        b.trimOutMs = b.sourceDurationMs = 10000;
        w.setClips({a, b});
        TimelineWidget::TrackView t1, t2;
        t1.id = 11;
        t1.name = "Music";
        TimelineWidget::TrackClipView m;
        m.id = 100;
        m.label = "song";
        m.startMs = 2000;
        m.trimInMs = 1000;
        m.trimOutMs = 11000;
        m.sourceDurationMs = 60000;
        m.moveTargets = {12};
        t1.clips = {m};
        t2.id = 12;
        t2.name = "Audio 2";
        TimelineWidget::TrackClipView n;
        n.id = 101;
        n.label = "fx";
        n.startMs = 15000;
        n.trimOutMs = n.sourceDurationMs = 5000;
        n.moveTargets = {11};
        t2.clips = {n};
        w.setTracks({t1, t2});
        w.resize(kWidth, w.sizeHint().height());
        w.show();
        w.setPlayhead(7000);
    }
    static int x(qint64 ms) { return kHeaderW + kMarginX + int(ms / 20); }
};

void drag(QWidget *w, QPoint from, QPoint to)
{
    QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, from);
    const int steps = 8;
    for (int i = 1; i <= steps; ++i)
        QTest::mouseMove(w, from + (to - from) * i / steps);
    QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, to);
}

void testSelectAndMove()
{
    Fixture f;
    QSignalSpy sel(&f.w, &TimelineWidget::trackClipSelected);
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);

    // A click selects without seeking.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(5000), trackY(0)));
    CHECK(sel.count() == 1 && sel.last().at(0).toInt() == 100);
    CHECK(seek.count() == 0 && moved.count() == 0);

    // Drag +1 s on the same track (away from any snap point).
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(6000), trackY(0)));
    CHECK(moved.count() == 1);
    if (moved.count() == 1) {
        CHECK(moved.last().at(0).toInt() == 100 && moved.last().at(1).toInt() == 11);
        CHECK(std::abs(moved.last().at(2).toLongLong() - 3000) <= 20);
    }

    // Drag down onto track 2 by +0.5 s.
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(5500), trackY(1)));
    CHECK(moved.count() == 2);
    if (moved.count() == 2) {
        CHECK(moved.last().at(1).toInt() == 12);
        CHECK(std::abs(moved.last().at(2).toLongLong() - 2500) <= 20);
    }

    // Snap: its start dropped 60 ms from the playhead (7 s) lands on it.
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(9940), trackY(0)));
    CHECK(moved.count() == 3 && moved.last().at(2).toLongLong() == 7000);
    // ... and its end dropped near the main cut (10 s) lands on it: end =
    // start + 10 s, so start 0.
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(3060), trackY(0)));
    CHECK(moved.count() == 4 && moved.last().at(2).toLongLong() == 0);

    // A click on empty track space clears the selection, without seeking.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(13000), trackY(0)));
    CHECK(sel.last().at(0).toInt() == -1);
    CHECK(seek.count() == 0);
}

void testLinkedStaysPut()
{
    // Clip 100 linked to a video clip: a drag changes neither its time nor,
    // with no other track that may hold it, its track.
    Fixture f;
    TimelineWidget::TrackView t1, t2;
    t1.id = 11;
    t2.id = 12;
    TimelineWidget::TrackClipView m;
    m.id = 100;
    m.startMs = 2000;
    m.trimOutMs = m.sourceDurationMs = 10000;
    m.linked = true;
    t1.clips = {m};
    f.w.setTracks({t1, t2});
    QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(8000), trackY(0)));
    CHECK(moved.count() == 0);
    drag(&f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(8000), trackY(1)));
    CHECK(moved.count() == 0);
}

void testOnlyOntoTracksThatHoldIt()
{
    // A music clip over a track not among its move targets (a video's own
    // sound) stays on its track; it still moves in time.
    Fixture f;
    TimelineWidget::TrackView t1, t2;
    t1.id = 11;
    t2.id = 12;
    t2.group = TimelineWidget::TrackView::Group::Main;
    TimelineWidget::TrackClipView m;
    m.id = 100;
    m.startMs = 2000;
    m.trimOutMs = m.sourceDurationMs = 5000;
    t1.clips = {m};
    f.w.setTracks({t2, t1});
    QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
    drag(&f.w, QPoint(Fixture::x(3000), trackY(1) + kGroupGap),
         QPoint(Fixture::x(3500), trackY(0)));
    CHECK(moved.count() == 1 && moved.last().at(1).toInt() == 11);
    if (moved.count() == 1)
        CHECK(std::abs(moved.last().at(2).toLongLong() - 2500) <= 20);
}

void testTrims()
{
    Fixture f;
    QSignalSpy in(&f.w, &TimelineWidget::trackClipTrimInRequested);
    QSignalSpy out(&f.w, &TimelineWidget::trackClipTrimOutRequested);

    // Left edge of clip 100 (at 2 s, trimIn 1 s) dragged right by 1.5 s.
    drag(&f.w, QPoint(Fixture::x(2000) + 1, trackY(0)), QPoint(Fixture::x(3500) + 1, trackY(0)));
    CHECK(in.count() == 1 && std::abs(in.last().at(1).toLongLong() - 2500) <= 20);
    // Left edge dragged far left: the start can't go below 0, so the in-point
    // stops 2 s earlier (at source 0... clamped to trimIn - start = -1 s => 0).
    drag(&f.w, QPoint(Fixture::x(2000) + 1, trackY(0)), QPoint(Fixture::x(0), trackY(0)));
    CHECK(in.count() == 2 && in.last().at(1).toLongLong() == 0);
    // Right edge (12 s) dragged to 14 s: trimOut 13 s.
    drag(&f.w, QPoint(Fixture::x(12000) - 1, trackY(0)), QPoint(Fixture::x(14000) - 1, trackY(0)));
    CHECK(out.count() == 1 && std::abs(out.last().at(1).toLongLong() - 13000) <= 40);
}

// A keyframe's diamond highlights on hover; a click seeks the playhead to
// that key's frame and selects its clip. A click just off it stays a plain
// clip click (selects, no seek, no reorder).
void testKeyDiamondClick()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {3000, 7000, 10000}; // the last on the trim-out
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.keySourceMs = {5000};
    f.w.setClips({a, b});

    const int keyY = kRulerH + kMainH - 5; // the diamonds' row
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    QSignalSpy sel(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy moved(&f.w, &TimelineWidget::clipMoved);

    // The hovered diamond is drawn in another colour, the others stay as
    // they were.
    const auto pixel = [&](qint64 ms) {
        return f.w.grab().toImage().pixelColor(Fixture::x(ms), kRulerH + kMainH - 6);
    };
    const QColor plain = pixel(3000), other = pixel(7000);
    QTest::mouseMove(&f.w, QPoint(Fixture::x(3000), keyY));
    CHECK(f.w.cursor().shape() == Qt::PointingHandCursor);
    CHECK(pixel(3000) != plain && pixel(7000) == other);
    QTest::mouseMove(&f.w, QPoint(Fixture::x(3000) + 20, keyY));
    CHECK(f.w.cursor().shape() == Qt::ArrowCursor);
    CHECK(pixel(3000) == plain);

    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(3000), keyY));
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == 3000);
    CHECK(sel.last().at(0).toInt() == 1);

    // Clip b's key at source 5 s sits at 15 s on the timeline.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(15000), keyY));
    CHECK(seek.count() == 2 && seek.last().at(0).toLongLong() == 15000);
    CHECK(sel.last().at(0).toInt() == 2);

    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(3000) + 10, keyY));
    CHECK(seek.count() == 2 && moved.count() == 0);

    // A key on a's trim-out (b's first frame) sits on a's last frame, 1 ms
    // before the cut, and selects a.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(10000), keyY));
    CHECK(seek.count() == 3 && seek.last().at(0).toLongLong() == 9999);
    CHECK(sel.last().at(0).toInt() == 1);
}

// A right-click on a reframe keyframe's diamond offers Copy keyframe. Choosing
// it selects the clip and asks for that key's copy. A right-click off a
// diamond offers no Copy keyframe.
void testReframeKeyCopyMenu()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {3000, 7000};
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.keySourceMs = {5000};
    f.w.setClips({a, b});
    const int keyY = kRulerH + kMainH - 5; // the diamonds' row

    QSignalSpy copy(&f.w, &TimelineWidget::reframeKeyCopyRequested);
    QSignalSpy sel(&f.w, &TimelineWidget::clipSelected);
    const auto menuAt = [&](QPoint at, bool choose) {
        QString text;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            QAction *act = menu->findChild<QAction *>(QStringLiteral("keyframeCopyAction"));
            if (act)
                text = act->text();
            if (act && choose)
                menu->setActiveAction(act);
            QTest::keyClick(menu, act && choose ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return text;
    };

    CHECK(menuAt(QPoint(Fixture::x(3000), keyY), false) == "Copy keyframe");
    CHECK(copy.isEmpty());
    CHECK(menuAt(QPoint(Fixture::x(3000), keyY), true) == "Copy keyframe");
    CHECK(copy.count() == 1 && copy.last().at(0).toInt() == 1 &&
          copy.last().at(1).toLongLong() == 3000);
    CHECK(sel.count() == 2 && sel.last().at(0).toInt() == 1);
    // Clip b's key asks for b's key.
    CHECK(menuAt(QPoint(Fixture::x(15000), keyY), true) == "Copy keyframe");
    CHECK(copy.count() == 2 && copy.last().at(0).toInt() == 2 &&
          copy.last().at(1).toLongLong() == 5000);
    // Off the diamonds, the clip's own menu has no Copy keyframe.
    CHECK(menuAt(QPoint(Fixture::x(4000), keyY), false).isEmpty());
    CHECK(copy.count() == 2);
}

// A right click on a diamond opens the clip menu. Copy keyframe leads when
// the diamond is not selected; the selection's actions come first when it is.
// The clip's own actions follow in both cases.
void testDiamondClipMenu()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {1000, 3000, 5000};
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    f.w.setClips({a, b});
    const int keyY = kRulerH + kMainH - 5;
    const auto lane = [&](qint64 ms) { return QPoint(Fixture::x(ms), keyY); };
    f.w.setReframeKeysCopied(2);

    QSignalSpy single(&f.w, &TimelineWidget::reframeKeyCopyRequested);
    const auto menuAt = [&](QPoint at, const char *choose) {
        QStringList items;
        QAction *chosen = nullptr;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (QAction *a : menu->actions())
                if (!a->isSeparator())
                    items << a->text();
            chosen = choose ? menu->findChild<QAction *>(QString::fromLatin1(choose)) : nullptr;
            if (chosen)
                menu->setActiveAction(chosen);
            QTest::keyClick(menu, chosen ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return items;
    };

    drag(&f.w, lane(500), lane(3500)); // selects 1000 and 3000
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));

    // A diamond outside the selection: Copy keyframe leads.
    QStringList items = menuAt(QPoint(Fixture::x(5000), keyY), nullptr);
    CHECK(items.indexOf("Copy keyframe") == 0);
    CHECK(items.indexOf("Copy keyframes (2)") > 0);
    CHECK(items.indexOf("Paste keyframes (2)") > items.indexOf("Copy keyframes (2)"));
    CHECK(items.indexOf("Delete keyframes (2)") > items.indexOf("Paste keyframes (2)"));
    CHECK(items.contains("Split here"));

    // A diamond in the selection: its actions come first.
    items = menuAt(QPoint(Fixture::x(3000), keyY), nullptr);
    CHECK(items.indexOf("Copy keyframes (2)") >= 0);
    CHECK(items.indexOf("Paste keyframes (2)") > items.indexOf("Copy keyframes (2)"));
    CHECK(items.indexOf("Delete keyframes (2)") > items.indexOf("Paste keyframes (2)"));
    CHECK(items.indexOf("Copy keyframe") > items.indexOf("Delete keyframes (2)"));
    CHECK(items.contains("Split here"));

    // Copy keyframe still works from the merged menu.
    menuAt(QPoint(Fixture::x(5000), keyY), "keyframeCopyAction");
    CHECK(single.count() == 1 && single.last().at(0).toInt() == 1 &&
          single.last().at(1).toLongLong() == 5000);
}

void dragWith(QWidget *w, QPoint from, QPoint to, Qt::KeyboardModifiers mods)
{
    QTest::mousePress(w, Qt::LeftButton, mods, from);
    const int steps = 8;
    for (int i = 1; i <= steps; ++i) {
        QMouseEvent move(QEvent::MouseMove, from + (to - from) * i / steps,
                         w->mapToGlobal(from + (to - from) * i / steps), Qt::NoButton,
                         Qt::LeftButton, mods);
        QApplication::sendEvent(w, &move);
    }
    QTest::mouseRelease(w, Qt::LeftButton, mods, to);
}

// The key lane: a drag along it selects the keys it sweeps (clamped to its
// clip) instead of moving the clip, Ctrl+drag flips, a click between keys
// or on the clip's body clears; a diamond click seeks and keeps the
// selection. Selected keys draw in the accent colour. Delete (the
// widget's deleteSelectedKeys, the clip menu) asks for them, once; the
// selection goes when the clip's keys change. The clip's ends stay trim
// handles at the lane's height.
void testKeyLane()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {1000, 2000, 3000, 4000, 6000, 10000}; // the last on the trim-out
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.keySourceMs = {5000};
    f.w.setClips({a, b});

    const int laneY = kRulerH + kMainH - 5;
    QSignalSpy moved(&f.w, &TimelineWidget::clipMoved);
    QSignalSpy sel(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    QSignalSpy del(&f.w, &TimelineWidget::keysDeleteRequested);
    const auto lane = [&](qint64 ms) { return QPoint(Fixture::x(ms), laneY); };

    drag(&f.w, lane(1500), lane(3500));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 3000}));
    CHECK(f.w.keySelectionClipId() == 1 && sel.last().at(0).toInt() == 1);
    CHECK(moved.isEmpty() && seek.isEmpty());
    const QColor accent = theme::colors().accent;
    const auto pixel = [&](qint64 ms) {
        return f.w.grab().toImage().pixelColor(Fixture::x(ms), kRulerH + kMainH - 6);
    };
    CHECK(pixel(2000) == accent && pixel(3000) == accent && pixel(1000) != accent);

    // Ctrl adds; a sweep past the clip's end stops at it (b's key isn't
    // caught, a's on the trim-out is).
    dragWith(&f.w, lane(5000), lane(17000), Qt::ControlModifier);
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 3000, 6000, 10000}));
    CHECK(f.w.keySelectionClipId() == 1);
    // Ctrl over selected keys takes them out and adds the others; the tint
    // follows.
    dragWith(&f.w, lane(2500), lane(6500), Qt::ControlModifier);
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 4000, 10000}));
    CHECK(pixel(2000) == accent && pixel(3000) != accent && pixel(4000) == accent &&
          pixel(6000) != accent);
    // Flipped from the press's selection: a key the sweep leaves again is
    // as it was.
    QTest::mousePress(&f.w, Qt::LeftButton, Qt::ControlModifier, lane(2500));
    for (const qint64 ms : {3500, 5000, 6500, 5000, 3500}) {
        QMouseEvent move(QEvent::MouseMove, lane(ms), f.w.mapToGlobal(lane(ms)), Qt::NoButton,
                         Qt::LeftButton, Qt::ControlModifier);
        QApplication::sendEvent(&f.w, &move);
    }
    QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::ControlModifier, lane(3500));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 3000, 4000, 10000}));
    CHECK(pixel(3000) == accent && pixel(6000) != accent);
    // A Ctrl click on the lane between keys keeps them.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ControlModifier, lane(5000));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 3000, 4000, 10000}));
    // Without Ctrl a sweep starts over.
    drag(&f.w, lane(3500), lane(4500));
    CHECK(f.w.selectedKeys() == QVector<qint64>{4000});

    // A diamond's click seeks and keeps it; the ruler too.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, lane(1000));
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == 1000);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(8000), 5));
    CHECK(f.w.selectedKeys() == QVector<qint64>{4000});
    // A click between keys clears it, so does one on the clip's body.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, lane(5000));
    CHECK(!f.w.hasKeySelection() && f.w.keySelectionClipId() == 0);
    drag(&f.w, lane(3500), lane(4500));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(5000), mainY()));
    CHECK(!f.w.hasKeySelection());
    // A sweep that catches nothing selects nothing.
    drag(&f.w, lane(4200), lane(5800));
    CHECK(!f.w.hasKeySelection());
    CHECK(moved.isEmpty());

    // Delete: one request with the selected keys; the selection is gone.
    drag(&f.w, lane(1500), lane(3500));
    f.w.deleteSelectedKeys();
    CHECK(del.count() == 1 && del.last().at(0).toInt() == 1 &&
          del.last().at(1).value<QVector<qint64>>() == (QVector<qint64>{2000, 3000}));
    CHECK(!f.w.hasKeySelection());
    f.w.deleteSelectedKeys();
    CHECK(del.count() == 1);

    // The same clips again keep a selection; other keys drop it.
    drag(&f.w, lane(1500), lane(3500));
    f.w.setClips({a, b});
    CHECK(f.w.selectedKeys() == (QVector<qint64>{2000, 3000}));
    a.keySourceMs = {1000, 2000, 4000, 6000, 10000};
    f.w.setClips({a, b});
    CHECK(!f.w.hasKeySelection());

    // The clip's menu deletes them; only the clip they're in offers it.
    const auto menuAt = [&](QPoint at, bool choose) {
        QString text;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            QAction *act = menu->findChild<QAction *>(QStringLiteral("keysDeleteAction"));
            if (act)
                text = act->text();
            if (act && choose)
                menu->setActiveAction(act);
            QTest::keyClick(menu, act && choose ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return text;
    };
    drag(&f.w, lane(1500), lane(4500));
    CHECK(menuAt(QPoint(Fixture::x(15000), mainY()), false).isEmpty());
    CHECK(menuAt(QPoint(Fixture::x(5000), mainY()), true) == "Delete keyframes (2)");
    CHECK(del.count() == 2 &&
          del.last().at(1).value<QVector<qint64>>() == (QVector<qint64>{2000, 4000}));

    // b's right end, at the lane's height, still trims.
    QSignalSpy trimOut(&f.w, &TimelineWidget::clipTrimOutRequested);
    drag(&f.w, QPoint(Fixture::x(20000) - 1, laneY), QPoint(Fixture::x(18000), laneY));
    CHECK(trimOut.count() == 1 && !f.w.hasKeySelection());
    CHECK(moved.isEmpty());
}

// The clip menu copies the keys selected in its lane: Copy keyframes (N) asks
// for their source times and keeps the selection. Without a selection it is
// not there.
void testKeyLaneCopy()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {1000, 3000, 5000};
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.keySourceMs = {5000};
    f.w.setClips({a, b});
    const int laneY = kRulerH + kMainH - 5;
    const auto lane = [&](qint64 ms) { return QPoint(Fixture::x(ms), laneY); };

    QSignalSpy copy(&f.w, &TimelineWidget::keysCopyRequested);
    QSignalSpy del(&f.w, &TimelineWidget::keysDeleteRequested);
    const auto menuAt = [&](QPoint at, bool choose) {
        QString text;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            QAction *act = menu->findChild<QAction *>(QStringLiteral("keysCopyAction"));
            if (act)
                text = act->text();
            if (act && choose)
                menu->setActiveAction(act);
            QTest::keyClick(menu, act && choose ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return text;
    };

    drag(&f.w, lane(500), lane(3500));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));
    CHECK(menuAt(QPoint(Fixture::x(4000), mainY()), true) == "Copy keyframes (2)");
    CHECK(copy.count() == 1 && copy.last().at(0).toInt() == 1 &&
          copy.last().at(1).value<QVector<qint64>>() == (QVector<qint64>{1000, 3000}));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));
    CHECK(del.isEmpty());

    f.w.clearKeySelection();
    CHECK(menuAt(QPoint(Fixture::x(4000), mainY()), false).isEmpty());
    CHECK(copy.count() == 1);
}

// The clip menu pastes a copied block at the playhead when the playhead is
// inside that clip. Without a copy, or with the playhead in another clip, the
// action is not there. The request carries the clicked clip and its source
// time at the playhead.
void testKeyLanePasteMenu()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    f.w.setClips({a, b});

    QSignalSpy paste(&f.w, &TimelineWidget::keysPasteRequested);
    const auto menuAt = [&](QPoint at, bool choose) {
        QString text;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            QAction *act = menu->findChild<QAction *>(QStringLiteral("keysPasteAction"));
            if (act)
                text = act->text();
            if (act && choose)
                menu->setActiveAction(act);
            QTest::keyClick(menu, act && choose ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return text;
    };

    const QPoint aBody(Fixture::x(4000), mainY());
    f.w.setPlayhead(4000);
    f.w.setReframeKeysCopied(0);
    CHECK(menuAt(aBody, false).isEmpty()); // nothing copied
    f.w.setReframeKeysCopied(2);
    CHECK(menuAt(aBody, true) == "Paste keyframes (2)");
    CHECK(paste.count() == 1 && paste.last().at(0).toInt() == 1 &&
          paste.last().at(1).toLongLong() == 4000);

    // The playhead is in clip b: b gets the action with b's source time.
    f.w.setPlayhead(12500);
    CHECK(menuAt(QPoint(Fixture::x(13000), mainY()), true) == "Paste keyframes (2)");
    CHECK(paste.count() == 2 && paste.last().at(0).toInt() == 2 &&
          paste.last().at(1).toLongLong() == 2500);

    // The playhead is outside clip a: no action on a.
    CHECK(menuAt(aBody, false).isEmpty());
    CHECK(paste.count() == 2);

    // A flat clip takes no reframe keys, so no action either.
    TimelineWidget::Clip flat = a;
    flat.flat = true;
    f.w.setClips({flat, b});
    f.w.setPlayhead(4000);
    f.w.setReframeKeysCopied(2);
    CHECK(menuAt(aBody, false).isEmpty());
    CHECK(paste.count() == 2);
}

// An overlay clip's key lane works as a video clip's: a sweep selects its
// look keys (clamped to it) instead of moving it, Ctrl adds, Delete and its
// menu ask for them; picking another clip clears them; its left end still
// trims; an audio clip has no lane.
void testOverlayKeyLane()
{
    Fixture f;
    TimelineWidget::TrackView music, cam;
    music.id = 11;
    music.name = "Music";
    TimelineWidget::TrackClipView song;
    song.id = 100;
    song.startMs = 2000;
    song.trimOutMs = song.sourceDurationMs = 5000;
    music.clips = {song};
    cam.id = 21;
    cam.name = "Cam";
    cam.video = true;
    cam.group = TimelineWidget::TrackView::Group::Overlay;
    TimelineWidget::TrackClipView pip;
    pip.id = 200;
    pip.label = "pip.mp4";
    pip.startMs = 4000;
    pip.trimOutMs = pip.sourceDurationMs = 6000;
    pip.keySourceMs = {1000, 3000, 6000}; // at 5, 7 and (on the trim-out) 9.999 s
    cam.clips = {pip};
    f.w.setTracks({music, cam});
    f.w.resize(kWidth, f.w.sizeHint().height());
    const int musicY = trackY(0);
    const int camTop = musicY + kTrackH / 2 + kRowGap + kGroupGap;
    const int laneY = camTop + kOverlayH - 5;
    const auto lane = [&](qint64 ms) { return QPoint(Fixture::x(ms), laneY); };

    QSignalSpy sel(&f.w, &TimelineWidget::trackClipSelected);
    QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
    QSignalSpy del(&f.w, &TimelineWidget::trackClipKeysDeleteRequested);
    QSignalSpy mainDel(&f.w, &TimelineWidget::keysDeleteRequested);

    drag(&f.w, lane(6000), lane(8000));
    CHECK(f.w.selectedKeys() == QVector<qint64>{3000});
    CHECK(f.w.keySelectionTrackClipId() == 200 && f.w.keySelectionClipId() == 0);
    CHECK(sel.last().at(0).toInt() == 200 && moved.isEmpty());
    CHECK(f.w.grab().toImage().pixelColor(Fixture::x(7000), laneY) == theme::colors().accent);
    dragWith(&f.w, lane(4500), lane(5500), Qt::ControlModifier);
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));
    drag(&f.w, lane(8500), lane(15000)); // past its end: stops there
    CHECK(f.w.selectedKeys() == QVector<qint64>{6000});
    f.w.deleteSelectedKeys();
    CHECK(del.count() == 1 && del.last().at(0).toInt() == 200 &&
          del.last().at(1).value<QVector<qint64>>() == QVector<qint64>{6000});
    CHECK(mainDel.isEmpty() && !f.w.hasKeySelection());

    // Its menu; a click on a video clip clears the selection; so do other
    // look keys.
    drag(&f.w, lane(6000), lane(8000));
    bool offered = false;
    bool copyOffered = false;
    QTimer::singleShot(0, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QAction *a =
            menu ? menu->findChild<QAction *>(QStringLiteral("keysDeleteAction")) : nullptr;
        offered = a && a->text() == "Delete keyframes (1)";
        copyOffered =
            menu && menu->findChild<QAction *>(QStringLiteral("keysCopyAction")) != nullptr;
        if (menu)
            QTest::keyClick(menu, Qt::Key_Escape);
    });
    const QPoint body(Fixture::x(6000), camTop + 10);
    QContextMenuEvent ce(QContextMenuEvent::Mouse, body, f.w.mapToGlobal(body));
    QApplication::sendEvent(&f.w, &ce);
    CHECK(offered && !copyOffered && f.w.hasKeySelection());
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(3000), mainY()));
    CHECK(!f.w.hasKeySelection());
    drag(&f.w, lane(6000), lane(8000));
    pip.keySourceMs = {1000, 3000};
    cam.clips = {pip};
    f.w.setTracks({music, cam});
    CHECK(!f.w.hasKeySelection());

    // Its left end trims at the lane's height; an audio clip's bottom just
    // moves it.
    QSignalSpy trimIn(&f.w, &TimelineWidget::trackClipTrimInRequested);
    drag(&f.w, QPoint(Fixture::x(4000), laneY), QPoint(Fixture::x(4500), laneY));
    CHECK(trimIn.count() == 1 && !f.w.hasKeySelection());
    drag(&f.w, QPoint(Fixture::x(3000), musicY + kTrackH / 2 - 3),
         QPoint(Fixture::x(3500), musicY + kTrackH / 2 - 3));
    CHECK(moved.count() == 1 && !f.w.hasKeySelection());
}

// Highlight marks: yellow dots on the clip's top edge, hovered and clicked
// like the diamonds; a mark and a key at the same time stay apart.
void testMarkDotClick()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimInMs = 1000;
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {4000};
    a.marks = {{500, false}, {4000, false}}; // the first trimmed out of view
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.marks = {{2000, false}};
    f.w.setClips({a, b});

    const int markY = kRulerH + TimelineWidget::kMarkInsetPx; // the dots' row
    const int keyY = kRulerH + kMainH - 5;
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    QSignalSpy sel(&f.w, &TimelineWidget::clipSelected);

    const auto at = [&](qint64 ms, int y) {
        return f.w.grab().toImage().pixelColor(Fixture::x(ms), y);
    };
    CHECK(at(3000, markY) == theme::colors().marker); // source 4 s, 3 s in
    CHECK(f.w.grab().toImage().pixelColor(Fixture::x(3000) + 10, markY) != theme::colors().marker);
    const QColor key = at(3000, keyY - 1);
    QTest::mouseMove(&f.w, QPoint(Fixture::x(3000), markY));
    CHECK(f.w.cursor().shape() == Qt::PointingHandCursor);
    CHECK(at(3000, keyY - 1) == key); // the key at the same time isn't lit
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(3000), markY));
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == 3000);
    CHECK(sel.last().at(0).toInt() == 1);
    // b's mark at source 2 s: 9 s (a) + 2 s.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(11000), markY));
    CHECK(seek.count() == 2 && seek.last().at(0).toLongLong() == 11000);
    // Where the trimmed-out mark would be: no dot, nothing to click.
    CHECK(at(0, markY) != theme::colors().marker);
    // The tooltip names it.
    const QPoint dot(Fixture::x(3000), markY);
    QHelpEvent he(QEvent::ToolTip, dot, f.w.mapToGlobal(dot));
    QApplication::sendEvent(&f.w, &he);
    CHECK(QToolTip::text().startsWith("Camera mark."));
    QToolTip::hideText();
}

// A mark's dot has its own menu: Delete mark for the user's, Hide mark for
// one set while recording; the clip menu shows hidden ones again, saying
// how many. The tooltip says which kind a dot is.
void testMarkMenus()
{
    Fixture f;
    TimelineWidget::Clip a;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.marks = {{2000, true}, {6000, false}};
    f.w.setClips({a});
    const int markY = kRulerH + TimelineWidget::kMarkInsetPx;

    // Right-click at `at`: the text of the menu's `name` action (empty if
    // none), chosen when `choose`.
    const auto menuAt = [&](QPoint at, const char *name, bool choose) {
        QString text;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            QAction *act = menu->findChild<QAction *>(QString::fromLatin1(name));
            if (act)
                text = act->text();
            if (act && choose)
                menu->setActiveAction(act);
            QTest::keyClick(menu, act && choose ? Qt::Key_Return : Qt::Key_Escape);
        });
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return text;
    };
    QSignalSpy del(&f.w, &TimelineWidget::markDeleteRequested);
    QSignalSpy hide(&f.w, &TimelineWidget::markHideRequested);
    QSignalSpy show(&f.w, &TimelineWidget::hiddenMarksShowRequested);
    CHECK(menuAt(QPoint(Fixture::x(2000), markY), "markRemoveAction", true) == "Delete mark");
    CHECK(del.count() == 1 && del.last().at(0).toInt() == 1 &&
          del.last().at(1).toLongLong() == 2000 && hide.isEmpty());
    CHECK(menuAt(QPoint(Fixture::x(6000), markY), "markRemoveAction", true) == "Hide mark");
    CHECK(hide.count() == 1 && hide.last().at(1).toLongLong() == 6000 && del.count() == 1);
    // Off the dots: the clip's menu, with no hidden marks to show.
    CHECK(menuAt(QPoint(Fixture::x(4000), mainY()), "markRemoveAction", false).isEmpty());
    CHECK(menuAt(QPoint(Fixture::x(4000), mainY()), "showHiddenMarksAction", false).isEmpty());
    a.hiddenMarks = 2;
    f.w.setClips({a});
    CHECK(menuAt(QPoint(Fixture::x(4000), mainY()), "showHiddenMarksAction", true) ==
          "Show hidden marks (2)");
    CHECK(show.count() == 1 && show.last().at(0).toInt() == 1);

    // The tooltips.
    const auto tip = [&](qint64 ms) {
        const QPoint dot(Fixture::x(ms), markY);
        QHelpEvent he(QEvent::ToolTip, dot, f.w.mapToGlobal(dot));
        QApplication::sendEvent(&f.w, &he);
        const QString t = QToolTip::text();
        QToolTip::hideText();
        return t;
    };
    CHECK(tip(2000) == "Your mark. Click to go to it; Right-click to delete it.");
    CHECK(tip(6000) == "Camera mark. Click to go to it; Right-click to hide it.");
}

void testHeaderAndMain()
{
    Fixture f;
    QSignalSpy mute(&f.w, &TimelineWidget::trackMuteToggled);
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    QSignalSpy reorder(&f.w, &TimelineWidget::clipMoved);

    // The "M" box sits at the right of the header.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(kHeaderW - 13, trackY(1)));
    CHECK(mute.count() == 1 && mute.last().at(0).toInt() == 12 && mute.last().at(1).toBool());
    // The main video track has none: picture only, its sound is on the
    // stream tracks.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(kHeaderW - 13, mainY()));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(20, mainY()));
    CHECK(mute.count() == 1);

    // Main track: a click selects that clip without seeking, a drag reorders.
    QSignalSpy sel(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy scrub(&f.w, &TimelineWidget::scrubRequested);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(14000), mainY()));
    CHECK(seek.count() == 0 && scrub.count() == 0);
    CHECK(sel.count() == 1 && sel.last().at(0).toInt() == 2); // clip "b", not the playhead's
    // A click on an empty spot of a track row clears both selections.
    Fixture f2;
    QSignalSpy sel2(&f2.w, &TimelineWidget::clipSelected);
    QSignalSpy audioSel2(&f2.w, &TimelineWidget::trackClipSelected);
    QTest::mouseClick(&f2.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(13000), trackY(0)));
    CHECK(sel2.count() == 1 && sel2.last().at(0).toInt() == 0);
    CHECK(audioSel2.count() == 1 && audioSel2.last().at(0).toInt() == -1);
    // Only the ruler seeks. A click: one exact seek on press, no scrub.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(4000), kRulerH / 2));
    CHECK(seek.count() == 1 && std::abs(seek.last().at(0).toLongLong() - 4000) <= 20);
    CHECK(scrub.count() == 0);
    // A drag: an exact seek on press, scrubs while it moves, one on release.
    drag(&f.w, QPoint(Fixture::x(1000), kRulerH / 2), QPoint(Fixture::x(6000), kRulerH / 2));
    CHECK(seek.count() == 3 && std::abs(seek.at(1).at(0).toLongLong() - 1000) <= 20 &&
          std::abs(seek.last().at(0).toLongLong() - 6000) <= 20);
    CHECK(scrub.count() > 2);
    // A drag across a track row doesn't scrub.
    const int scrubs = scrub.count();
    drag(&f.w, QPoint(Fixture::x(13000), trackY(0)), QPoint(Fixture::x(14000), trackY(0)));
    CHECK(scrub.count() == scrubs && seek.count() == 3);
    drag(&f.w, QPoint(Fixture::x(3000), mainY()), QPoint(Fixture::x(19000), mainY()));
    CHECK(reorder.count() == 1 && reorder.last().at(0).toInt() == 1 &&
          reorder.last().at(1).toInt() == 1);

    // The widget grows a row per track.
    const int h2 = f.w.sizeHint().height();
    f.w.setTracks({});
    CHECK(f.w.sizeHint().height() == h2 - 2 * (kTrackH + kRowGap) - kGroupGap);

    if (qEnvironmentVariableIsSet("ORBIS_TIMELINE_SHOT")) {
        Fixture g;
        // Fake waveforms: a swell on the audio clips, a noisy bed on the video.
        auto wave = [](int n, double level) {
            auto v = std::make_shared<std::vector<float>>(n);
            for (int i = 0; i < n; ++i)
                (*v)[i] = float(level * (0.3 + 0.7 * std::abs(std::sin(i / 40.0))) *
                                (0.6 + 0.4 * ((i * 7919) % 13) / 13.0));
            return TimelineWidget::Peaks(v);
        };
        TimelineWidget::Clip a, b;
        a.id = 1;
        a.label = "a";
        a.trimOutMs = a.sourceDurationMs = 10000;
        b = a;
        b.id = 2;
        b.label = "b";
        g.w.setClips({a, b});
        TimelineWidget::TrackView t1, t2;
        t1.id = 11;
        t1.name = "Music";
        TimelineWidget::TrackClipView m;
        m.id = 100;
        m.label = "song";
        m.startMs = 2000;
        m.trimOutMs = 10000;
        m.sourceDurationMs = 60000;
        m.fadeInMs = 2000;
        m.fadeOutMs = 1000;
        m.peaks = wave(6000, 0.8);
        t1.clips = {m};
        t2.id = 12;
        t2.name = "Audio 2";
        TimelineWidget::TrackClipView n = m;
        n.id = 101;
        n.label = "fx (-12 dB)";
        n.startMs = 15000;
        n.trimOutMs = 5000;
        n.fadeInMs = n.fadeOutMs = 0;
        n.gain = 0.25;
        t2.clips = {n};
        g.w.setTracks({t1, t2});
        g.w.setActiveClip(1); // under the playhead, but an audio clip is selected
        g.w.setSelectedTrackClip(100);
        g.w.grab().save(qEnvironmentVariable("ORBIS_TIMELINE_SHOT"));
        for (int i = 0; i < 8; ++i) // and zoomed in around the playhead
            g.w.zoomIn();
        g.w.grab().save(qEnvironmentVariable("ORBIS_TIMELINE_SHOT").replace(".png", "-zoom.png"));
    }
}

void wheel(QWidget *w, QPoint at, int delta, Qt::KeyboardModifiers mods)
{
    QWheelEvent ev(QPointF(at), QPointF(w->mapToGlobal(at)), QPoint(), QPoint(0, delta),
                   Qt::NoButton, mods, Qt::NoScrollPhase, false);
    QApplication::sendEvent(w, &ev);
}

// Where a ruler click at x seeks to.
qint64 rulerMs(QWidget *w, int x)
{
    QSignalSpy seek(w, SIGNAL(seekRequested(qint64)));
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, QPoint(x, kRulerH / 2));
    return seek.count() == 1 ? seek.last().at(0).toLongLong() : -1;
}

void testZoom()
{
    Fixture f; // extent 20 s over 1000 px: 20 ms / px
    const int x10 = Fixture::x(10000);
    CHECK(std::abs(rulerMs(&f.w, x10) - 10000) <= 20);

    // Ctrl+wheel one notch in, anchored at 10 s: 16 ms / px, 10 s stays put.
    wheel(&f.w, QPoint(x10, trackY(0)), 120, Qt::ControlModifier);
    CHECK(std::abs(rulerMs(&f.w, x10) - 10000) <= 20);
    CHECK(std::abs(rulerMs(&f.w, x10 + 100) - 11600) <= 20);

    // Plain wheel pans a tenth of the view (16 s) per notch: 1.6 s later.
    wheel(&f.w, QPoint(x10, trackY(0)), -120, Qt::NoModifier);
    CHECK(std::abs(rulerMs(&f.w, x10) - 11600) <= 20);

    // The view can't pan past the end: 16 s shown of 20, so it starts <= 4 s.
    for (int i = 0; i < 10; ++i)
        wheel(&f.w, QPoint(x10, trackY(0)), -120, Qt::NoModifier);
    CHECK(std::abs(rulerMs(&f.w, Fixture::x(0)) - 4000) <= 20);

    // Zoomed right in: capped at 1 s across the view.
    for (int i = 0; i < 40; ++i)
        f.w.zoomIn();
    CHECK(std::abs((rulerMs(&f.w, Fixture::x(20000)) - rulerMs(&f.w, Fixture::x(0))) - 1000) <= 5);

    // The view follows the playhead once it runs off screen (playback).
    f.w.setPlayhead(1000);
    const qint64 left = rulerMs(&f.w, Fixture::x(0));
    CHECK(left <= 1000 && left > 0); // paged so it's back in view, near the left

    // Fit: back to the original mapping.
    f.w.zoomToFit();
    CHECK(std::abs(rulerMs(&f.w, x10) - 10000) <= 20);
    // Zooming out past the whole is just fit.
    wheel(&f.w, QPoint(x10, trackY(0)), -120 * 5, Qt::ControlModifier);
    CHECK(std::abs(rulerMs(&f.w, x10) - 10000) <= 20);
}

void testTrackHeaders()
{
    Fixture f;
    QSignalSpy moved(&f.w, &TimelineWidget::trackMoved);
    QSignalSpy renamed(&f.w, &TimelineWidget::trackRenameRequested);

    // Drag track 1's header below track 2.
    drag(&f.w, QPoint(20, trackY(0)), QPoint(20, trackY(1) + 10));
    CHECK(moved.count() == 1 && moved.last().at(0).toInt() == 11 &&
          moved.last().at(1).toInt() == 1);
    // ... and a drag that ends where it started does nothing.
    drag(&f.w, QPoint(20, trackY(1)), QPoint(20, trackY(1) + 3));
    CHECK(moved.count() == 1);

    // Double-click the header: an edit box; typing + Enter renames.
    QTest::mouseDClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(20, trackY(1)));
    auto *edit = f.w.findChild<QLineEdit *>();
    CHECK(edit && edit->isVisible() && edit->text() == "Audio 2");
    if (edit) {
        QTest::keyClick(edit, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(edit, "Drums");
        QTest::keyClick(edit, Qt::Key_Return);
        CHECK(renamed.count() == 1 && renamed.last().at(0).toInt() == 12 &&
              renamed.last().at(1).toString() == "Drums");
        CHECK(!edit->isVisible());
        // Escape cancels.
        QTest::mouseDClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(20, trackY(0)));
        QTest::keyClicks(edit, "xx");
        QTest::keyClick(edit, Qt::Key_Escape);
        CHECK(renamed.count() == 1 && !edit->isVisible());
    }
}

// Drag `files` over the widget to `at` and drop them; returns whether the
// drag was accepted on entry.
bool dropFiles(QWidget *w, const QStringList &files, QPoint at)
{
    QMimeData mime;
    QList<QUrl> urls;
    for (const QString &f : files)
        urls << QUrl::fromLocalFile(f);
    mime.setUrls(urls);
    QDragEnterEvent enter(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(w, &enter);
    if (!enter.isAccepted())
        return false;
    QDragMoveEvent move(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(w, &move);
    QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(w, &drop);
    return true;
}

void testDrop()
{
    Fixture f;
    QSignalSpy dropped(&f.w, &TimelineWidget::audioFilesDropped);

    // Onto the second audio track at 5 s: that track, that time.
    CHECK(dropFiles(&f.w, {"/x/a.mp3", "/x/b.WAV", "/x/notes.txt"},
                    QPoint(Fixture::x(5000), trackY(1))));
    CHECK(dropped.count() == 1);
    if (dropped.count() == 1) {
        const QStringList paths = dropped.last().at(0).toStringList();
        CHECK(paths == QStringList({"/x/a.mp3", "/x/b.WAV"})); // the .txt is left out
        CHECK(dropped.last().at(1).toInt() == 12);
        CHECK(std::abs(dropped.last().at(2).toLongLong() - 5000) <= 20);
    }
    // Onto the video row: no track given (first with room / a new one); near
    // the playhead it snaps to it.
    CHECK(dropFiles(&f.w, {"/x/a.flac"}, QPoint(Fixture::x(7060), mainY())));
    CHECK(dropped.count() == 2 && dropped.last().at(1).toInt() == 0 &&
          dropped.last().at(2).toLongLong() == 7000);
    // Nothing it can take: refused.
    CHECK(!dropFiles(&f.w, {"/x/clip.lrv", "/x/a.txt"}, QPoint(Fixture::x(5000), trackY(0))));
    // Nothing on the video track: nothing to lay audio under.
    TimelineWidget empty;
    empty.resize(kWidth, empty.sizeHint().height());
    CHECK(!dropFiles(&empty, {"/x/a.mp3"}, QPoint(Fixture::x(0), mainY())));
}

void testDropClips()
{
    Fixture f;
    QSignalSpy clips(&f.w, &TimelineWidget::clipFilesDropped);
    QSignalSpy audio(&f.w, &TimelineWidget::audioFilesDropped);

    // At the cut nearest the pointer, wherever it's dropped: 7 s is past the
    // middle of the first clip -> between the two (index 1).
    CHECK(dropFiles(&f.w, {"/x/a.insv", "/x/b.INSV", "/x/a.lrv"},
                    QPoint(Fixture::x(7000), trackY(0))));
    CHECK(clips.count() == 1 && audio.count() == 0);
    if (clips.count() == 1) {
        CHECK(clips.last().at(0).toStringList() == QStringList({"/x/a.insv", "/x/b.INSV"}));
        CHECK(clips.last().at(1).toInt() == 1);
    }
    CHECK(dropFiles(&f.w, {"/x/a.insv"}, QPoint(Fixture::x(3000), mainY())));
    CHECK(clips.count() == 2 && clips.last().at(1).toInt() == 0);
    CHECK(dropFiles(&f.w, {"/x/a.insv"}, QPoint(Fixture::x(19000), mainY())));
    CHECK(clips.count() == 3 && clips.last().at(1).toInt() == 2);
    // With audio: the clips first, the audio where they start.
    CHECK(dropFiles(&f.w, {"/x/a.insv", "/x/m.mp3"}, QPoint(Fixture::x(12000), mainY())));
    CHECK(clips.count() == 4 && clips.last().at(1).toInt() == 1);
    CHECK(audio.count() == 1 && audio.last().at(1).toInt() == 0 &&
          audio.last().at(2).toLongLong() == 10000);

    // An empty timeline takes clips (and nothing else).
    TimelineWidget empty;
    empty.resize(kWidth, empty.sizeHint().height());
    QSignalSpy first(&empty, &TimelineWidget::clipFilesDropped);
    CHECK(dropFiles(&empty, {"/x/a.insv"}, QPoint(Fixture::x(500), mainY())));
    CHECK(first.count() == 1 && first.last().at(1).toInt() == 0);
}

// Overlay tracks are the last group, each with its audio track under it;
// their clips move only among overlay tracks, and video files drop onto them.
void testOverlayTracks()
{
    Fixture f;
    TimelineWidget::TrackView v1, s1, v2, a1;
    v1.id = 21;
    v1.name = "Cam";
    v1.video = true;
    v1.group = TimelineWidget::TrackView::Group::Overlay;
    s1.id = 31;
    s1.name = "Cam audio";
    s1.group = TimelineWidget::TrackView::Group::Overlay;
    s1.overlayAudio = true;
    TimelineWidget::TrackClipView pip;
    pip.id = 200;
    pip.label = "pip.mp4";
    pip.startMs = 4000;
    pip.trimOutMs = pip.sourceDurationMs = 6000;
    pip.keySourceMs = {1000, 3000, 6000}; // the last on the trim-out
    pip.moveTargets = {22};
    v1.clips = {pip};
    v2.id = 22;
    v2.name = "Overlay 2";
    v2.video = true;
    v2.group = TimelineWidget::TrackView::Group::Overlay;
    a1.id = 11;
    a1.name = "Music";
    TimelineWidget::TrackClipView m;
    m.id = 100;
    m.label = "song";
    m.startMs = 2000;
    m.trimOutMs = m.sourceDurationMs = 5000;
    a1.clips = {m};
    f.w.setTracks({a1, v1, s1, v2});
    f.w.resize(kWidth, f.w.sizeHint().height());

    // Rows: the main track; Music; Cam, Cam audio, Overlay 2 (the overlay
    // tracks' rows taller).
    const int mainRowY = mainY();
    const int musicY = trackY(0);
    const int camTop = musicY + kTrackH / 2 + kRowGap + kGroupGap;
    const int camY = camTop + kOverlayH / 2;
    const int soundY = camTop + kOverlayH + kRowGap + kTrackH / 2;
    const int ov2Y = soundY + kTrackH / 2 + kRowGap + kOverlayH / 2;
    CHECK(f.w.sizeHint().height() > ov2Y + kOverlayH / 2);

    // Each overlay header says its layer: the first overlay track in front.
    const auto tip = [&](int y) {
        QHelpEvent he(QEvent::ToolTip, QPoint(60, y), f.w.mapToGlobal(QPoint(60, y)));
        QApplication::sendEvent(&f.w, &he);
        return QToolTip::text();
    };
    CHECK(tip(camY).startsWith(QLatin1String("Layer 1 of 2: drawn in front")));
    CHECK(tip(ov2Y).startsWith(QLatin1String("Layer 2 of 2: drawn behind")));
    QToolTip::hideText();

    QSignalSpy sel(&f.w, &TimelineWidget::trackClipSelected);
    QSignalSpy clipSel(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(6000), camY));
    CHECK(sel.count() == 1 && sel.last().at(0).toInt() == 200);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(6000), mainRowY));
    CHECK(clipSel.count() >= 1 && clipSel.last().at(0).toInt() == 1);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(3000), musicY));
    CHECK(sel.last().at(0).toInt() == 100);

    // A look-key diamond seeks to its key and selects the overlay clip: the
    // key at source 3 s sits at 7 s on the timeline. Beside it, no seek.
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    const int camKeyY = camTop + kOverlayH - 5; // the diamonds' row, in its lane
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(7000), camKeyY));
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == 7000);
    CHECK(sel.last().at(0).toInt() == 200);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(7000) + 10, camKeyY));
    CHECK(seek.count() == 1 && moved.count() == 0);
    // One on the trim-out sits 1 ms before the clip's end, still inside it.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(10000), camKeyY));
    CHECK(seek.count() == 2 && seek.last().at(0).toLongLong() == 9999);

    // An overlay clip moves onto the other overlay track...
    drag(&f.w, QPoint(Fixture::x(6000), camY), QPoint(Fixture::x(6500), ov2Y));
    CHECK(moved.count() == 1 && moved.last().at(1).toInt() == 22);
    // ... but never onto an audio track (it keeps the last overlay row it
    // passed over), nor does the audio clip go onto an overlay track.
    drag(&f.w, QPoint(Fixture::x(6000), camY), QPoint(Fixture::x(6500), musicY));
    CHECK(moved.count() == 2 && moved.last().at(1).toInt() == 21);
    drag(&f.w, QPoint(Fixture::x(3000), musicY), QPoint(Fixture::x(3500), camY));
    CHECK(moved.count() == 3 && moved.last().at(1).toInt() == 11);

    // A header drag keeps an overlay track among the overlay tracks...
    QSignalSpy trackMoved(&f.w, &TimelineWidget::trackMoved);
    drag(&f.w, QPoint(20, camY), QPoint(20, musicY - kTrackH));
    CHECK(trackMoved.count() == 0); // (already the first)
    drag(&f.w, QPoint(20, camY), QPoint(20, ov2Y + kTrackH));
    CHECK(trackMoved.count() == 1 && trackMoved.last().at(0).toInt() == 21 &&
          trackMoved.last().at(1).toInt() == 3);
    // ... never between another one and its audio track; and the audio track
    // only moves with its overlay track.
    drag(&f.w, QPoint(20, ov2Y), QPoint(20, soundY + 2));
    CHECK(trackMoved.count() == 1); // (lands after the audio track: where it is)
    drag(&f.w, QPoint(20, ov2Y), QPoint(20, camY - 2));
    CHECK(trackMoved.count() == 2 && trackMoved.last().at(0).toInt() == 22 &&
          trackMoved.last().at(1).toInt() == 1);
    drag(&f.w, QPoint(20, soundY), QPoint(20, ov2Y + kTrackH));
    CHECK(trackMoved.count() == 2);

    // The "H" box hides an overlay track.
    QSignalSpy mute(&f.w, &TimelineWidget::trackMuteToggled);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(kHeaderW - 12, camY));
    CHECK(mute.count() == 1 && mute.last().at(0).toInt() == 21);

    // Video files drop onto an overlay track; onto an audio track or the
    // main track they go to the first overlay track with room (0).
    QSignalSpy videoDrop(&f.w, &TimelineWidget::videoFilesDropped);
    QSignalSpy audioDrop(&f.w, &TimelineWidget::audioFilesDropped);
    CHECK(dropFiles(&f.w, {"/x/cam.MP4", "/x/b.mov"}, QPoint(Fixture::x(12000), ov2Y)));
    CHECK(videoDrop.count() == 1 && audioDrop.count() == 0);
    if (videoDrop.count() == 1) {
        CHECK(videoDrop.last().at(0).toStringList() == QStringList({"/x/cam.MP4", "/x/b.mov"}));
        CHECK(videoDrop.last().at(1).toInt() == 22);
    }
    CHECK(dropFiles(&f.w, {"/x/cam.mp4"}, QPoint(Fixture::x(12000), musicY)));
    CHECK(videoDrop.count() == 2 && videoDrop.last().at(1).toInt() == 0);
    // Audio dropped on an overlay track, or its audio track, goes to the
    // Audio group; on a track there, onto it.
    CHECK(dropFiles(&f.w, {"/x/a.mp3"}, QPoint(Fixture::x(12000), camY)));
    CHECK(audioDrop.count() == 1 && audioDrop.last().at(1).toInt() == 0);
    CHECK(dropFiles(&f.w, {"/x/a.mp3"}, QPoint(Fixture::x(12000), soundY)));
    CHECK(audioDrop.count() == 2 && audioDrop.last().at(1).toInt() == 0);
    CHECK(dropFiles(&f.w, {"/x/a.mp3"}, QPoint(Fixture::x(12000), musicY)));
    CHECK(audioDrop.count() == 3 && audioDrop.last().at(1).toInt() == 11);

    if (const char *shot = std::getenv("ORBIS_TIMELINE_SHOT"))
        f.w.grab().save(QString::fromLocal8Bit(shot));
}

// Shorter than its rows (the window's splitter): the rows scroll under the
// ruler -- the wheel over the headers, Shift+wheel, or the scrollbar.
void testVerticalScroll()
{
    Fixture f;
    constexpr int kScrollH = 12;
    // The ruler, the main track and the first audio track; the second is
    // under the scrollbar.
    f.w.resize(kWidth, trackY(0) + kTrackH / 2 + kRowGap + kScrollH + 4);
    CHECK(f.w.minimumSizeHint().height() < f.w.height());
    auto *vscroll = f.w.findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
    CHECK(vscroll && vscroll->isVisible() && vscroll->maximum() > 0);

    QSignalSpy sel(&f.w, &TimelineWidget::trackClipSelected);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(17000), trackY(1)));
    CHECK(sel.count() == 0 || sel.last().at(0).toInt() != 101); // hidden: not hit

    // One notch down over the headers: a track's height.
    const int step = kTrackH + kRowGap;
    wheel(&f.w, QPoint(20, trackY(0)), -120, Qt::NoModifier);
    CHECK(vscroll && vscroll->value() == std::min(step, vscroll->maximum()));
    const int shift = vscroll ? vscroll->value() : 0;
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier,
                      QPoint(Fixture::x(17000), trackY(1) - shift));
    CHECK(sel.count() >= 1 && sel.last().at(0).toInt() == 101);
    // The ruler doesn't scroll: it still seeks.
    CHECK(rulerMs(&f.w, Fixture::x(0)) == 0);

    // Shift+wheel over the clips scrolls back up; a plain wheel there doesn't.
    wheel(&f.w, QPoint(Fixture::x(5000), trackY(0)), 120, Qt::NoModifier);
    CHECK(vscroll && vscroll->value() == shift);
    wheel(&f.w, QPoint(Fixture::x(5000), trackY(0)), 120, Qt::ShiftModifier);
    CHECK(vscroll && vscroll->value() == 0);

    // Tall enough again: no scrollbar, nothing scrolled.
    f.w.resize(kWidth, f.w.sizeHint().height());
    CHECK(vscroll && !vscroll->isVisible());
}

// Rows scrolled out of view come back while a drag is held near the top or
// bottom of the rows: a clip can be moved, and files dropped, onto a track
// that was hidden.
void testDragAutoScroll()
{
    constexpr int kScrollH = 12;
    const int h = trackY(0) + kTrackH / 2 + kRowGap + kScrollH + 4; // the second track hidden
    const QPoint bottom(Fixture::x(5000), h - kScrollH - 2);
    {
        Fixture f;
        f.w.resize(kWidth, h);
        auto *vscroll = f.w.findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
        CHECK(vscroll && vscroll->value() == 0 && vscroll->maximum() > 0);
        QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
        const QPoint from(Fixture::x(5000), trackY(0));
        QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(&f.w, from + QPoint(0, 6));
        CHECK(vscroll && vscroll->value() == 0); // not near the edge yet
        QTest::mouseMove(&f.w, bottom);
        QTest::qWait(400); // held there
        CHECK(vscroll && vscroll->value() == vscroll->maximum());
        QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier, bottom);
        CHECK(moved.count() == 1 && moved.last().at(1).toInt() == 12);
    }
    {
        // A header drag held at the bottom scrolls too.
        Fixture f;
        f.w.resize(kWidth, h);
        auto *vscroll = f.w.findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
        QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(60, trackY(0)));
        QTest::mouseMove(&f.w, QPoint(60, trackY(0) + 6));
        QTest::mouseMove(&f.w, QPoint(60, bottom.y()));
        QTest::qWait(400);
        CHECK(vscroll && vscroll->value() == vscroll->maximum());
        QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(60, bottom.y()));
    }
    {
        // A click near the bottom doesn't scroll.
        Fixture f;
        f.w.resize(kWidth, h);
        auto *vscroll = f.w.findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
        QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier,
                          QPoint(Fixture::x(5000), bottom.y()));
        QTest::mouseMove(&f.w, QPoint(Fixture::x(5000) + 1, bottom.y()));
        QTest::qWait(200);
        QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier,
                            QPoint(Fixture::x(5000) + 1, bottom.y()));
        CHECK(vscroll && vscroll->value() == 0);
    }
    {
        // A file drag held at the bottom, then dropped there: the hidden track.
        Fixture f;
        f.w.resize(kWidth, h);
        auto *vscroll = f.w.findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
        QSignalSpy dropped(&f.w, &TimelineWidget::audioFilesDropped);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile("/x/a.mp3")});
        QDragEnterEvent enter(testdrag::pos(bottom), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QApplication::sendEvent(&f.w, &enter);
        QTest::qWait(400);
        CHECK(vscroll && vscroll->value() == vscroll->maximum());
        // Scrolled to the end, the pointer is under the last track: onto it.
        const QPoint onto(bottom.x(), trackY(1) - (vscroll ? vscroll->value() : 0));
        QDragMoveEvent move(testdrag::pos(onto), Qt::CopyAction, &mime, Qt::LeftButton,
                            Qt::NoModifier);
        QApplication::sendEvent(&f.w, &move);
        QDropEvent drop(QPointF(onto), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&f.w, &drop);
        CHECK(dropped.count() == 1 && dropped.last().at(1).toInt() == 12);
    }
}

// A video track's own sound tracks fold away under it: the main track's by
// a click on its header, an overlay track's by its triangle. Folded tracks
// take no room and can't be hit; the rest move up.
void testFoldSound()
{
    using Group = TimelineWidget::TrackView::Group;
    Fixture f;
    TimelineWidget::TrackView mic, music, cam, camAudio;
    mic.id = 5;
    mic.name = "Camera mic";
    mic.group = Group::Main;
    TimelineWidget::TrackClipView s;
    s.id = 50;
    s.trimOutMs = s.sourceDurationMs = 10000;
    mic.clips = {s};
    music.id = 11;
    music.name = "Music";
    TimelineWidget::TrackClipView song = s;
    song.id = 100;
    song.startMs = 2000;
    music.clips = {song};
    cam.id = 21;
    cam.name = "Cam";
    cam.video = true;
    cam.group = Group::Overlay;
    camAudio.id = 31;
    camAudio.name = "Cam audio";
    camAudio.group = Group::Overlay;
    camAudio.overlayAudio = true;
    TimelineWidget::TrackClipView camSound = s;
    camSound.id = 300;
    camAudio.clips = {camSound};
    f.w.setTracks({mic, music, cam, camAudio});
    f.w.resize(kWidth, f.w.sizeHint().height());

    QVector<std::pair<int, bool>> toggled;
    QObject::connect(&f.w, &TimelineWidget::soundCollapsedToggled,
                     [&](int id, bool c) { toggled.push_back({id, c}); });
    QSignalSpy sel(&f.w, &TimelineWidget::trackClipSelected);
    const int step = kTrackH + kRowGap;
    const int micY = trackY(0) - kGroupGap;
    const int musicY = trackY(1);
    const int camY = trackY(2) + kGroupGap + (kOverlayH - kTrackH) / 2;
    const int camAudioY = trackY(3) + kGroupGap + kOverlayH - kTrackH;
    const int h = f.w.sizeHint().height();

    // The main track's header folds the mic away; Music moves up.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(60, mainY()));
    CHECK(toggled.size() == 1 && toggled.last() == std::make_pair(0, true));
    CHECK(f.w.isSoundCollapsed(0));
    CHECK(f.w.sizeHint().height() == h - step);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier,
                      QPoint(Fixture::x(5000), musicY - step));
    CHECK(sel.count() >= 1 && sel.last().at(0).toInt() == 100);

    // The overlay track's triangle folds its audio track; the rest of its
    // header doesn't (it drags / renames).
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(60, camY - step));
    CHECK(toggled.size() == 1);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(10, camY - step));
    CHECK(toggled.size() == 2 && toggled.last() == std::make_pair(21, true));
    CHECK(f.w.sizeHint().height() == h - 2 * step);
    const int sels = sel.count();
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier,
                      QPoint(Fixture::x(5000), camAudioY - step));
    CHECK(sel.count() == sels || sel.last().at(0).toInt() != 300);

    // Set from outside: no signal. A track list without the overlay keeps the
    // main track's state; a track without sound tracks has no triangle.
    f.w.setSoundCollapsed(21, false);
    f.w.setSoundCollapsed(0, false);
    CHECK(toggled.size() == 2 && f.w.sizeHint().height() == h);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(5000), micY));
    CHECK(sel.last().at(0).toInt() == 50);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(5000), camAudioY));
    CHECK(sel.last().at(0).toInt() == 300);
    f.w.setTracks({music});
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(60, mainY()));
    CHECK(toggled.size() == 2);

    if (const char *shot = std::getenv("ORBIS_TIMELINE_SHOT")) {
        f.w.setTracks({mic, music, cam, camAudio});
        f.w.setSoundCollapsed(21, true);
        f.w.resize(kWidth, f.w.sizeHint().height());
        f.w.grab().save(QString::fromLocal8Bit(shot).replace(".png", "-folded.png"));
    }
}

} // namespace

// A transition: a box over its cut, at the top of the main row -- a click
// selects it, its menu removes it, the trim edge below it still trims; a
// transition dragged from the Transitions tab lands on the nearest cut.
void testTransitions()
{
    Fixture f;
    QSignalSpy selected(&f.w, &TimelineWidget::transitionSelected);
    QSignalSpy clipSel(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy removed(&f.w, &TimelineWidget::transitionRemoveRequested);
    QSignalSpy dropped(&f.w, &TimelineWidget::transitionDropped);
    TimelineWidget::TransitionView t;
    t.leftClipId = 1; // the cut at 10 s
    t.durationMs = 2000;
    f.w.setTransitions({t});
    const int boxY = kRulerH + 3 + 8; // the box's middle

    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(10500), boxY));
    CHECK(selected.count() == 1 && selected.last().at(0).toInt() == 1);
    CHECK(clipSel.isEmpty());
    // Lower in the row, the cut's edge is a trim handle as before.
    QSignalSpy trimOut(&f.w, &TimelineWidget::clipTrimOutRequested);
    drag(&f.w, QPoint(Fixture::x(10000) - 1, kRulerH + kMainH - 6),
         QPoint(Fixture::x(9000), kRulerH + kMainH - 6));
    CHECK(trimOut.count() == 1 && selected.count() == 1);
    // Past the box: the clip.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(12000), boxY));
    CHECK(selected.count() == 1 && clipSel.count() >= 1);

    // Its menu removes it.
    bool found = false;
    QTimer::singleShot(0, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QAction *a =
            menu ? menu->findChild<QAction *>(QStringLiteral("transitionRemoveAction")) : nullptr;
        found = a != nullptr;
        if (!menu)
            return;
        if (a)
            menu->setActiveAction(a);
        QTest::keyClick(menu, a ? Qt::Key_Return : Qt::Key_Escape);
    });
    const QPoint at(Fixture::x(9800), boxY);
    QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
    QApplication::sendEvent(&f.w, &e);
    CHECK(found && removed.count() == 1 && removed.last().at(0).toInt() == 1);
    CHECK(selected.count() == 2); // the menu's transition is selected too

    // One that can't play still has a box to click.
    t.durationMs = 0;
    f.w.setTransitions({t});
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(10000) + 4, boxY));
    CHECK(selected.count() == 3);

    // A transition from the Transitions tab: onto the cut nearest the pointer.
    const auto dropTransition = [](QWidget *w, QPoint at) {
        QMimeData mime;
        mime.setData(QString::fromLatin1(Transition::kMimeType), "crossfade");
        QDragEnterEvent enter(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QApplication::sendEvent(w, &enter);
        if (!enter.isAccepted())
            return false;
        QDragMoveEvent move(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton,
                            Qt::NoModifier);
        QApplication::sendEvent(w, &move);
        QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(w, &drop);
        return true;
    };
    CHECK(dropTransition(&f.w, QPoint(Fixture::x(3000), trackY(0))));
    CHECK(dropped.count() == 1 && dropped.last().at(0).toInt() == 1 &&
          dropped.last().at(1).toString() == QLatin1String("crossfade"));
    // One clip: no cut to take it.
    TimelineWidget one;
    TimelineWidget::Clip c;
    c.id = 7;
    c.trimOutMs = c.sourceDurationMs = 5000;
    one.setClips({c});
    one.resize(kWidth, one.sizeHint().height());
    CHECK(!dropTransition(&one, QPoint(Fixture::x(1000), mainY())));
}

// The main clip's Speed menu: slow motion up to 2x, and fast forward at 4x,
// 8x and 16x, with the clip's own speed checked.
void testSpeedMenu()
{
    const auto speedsOffered = [](Fixture &f, qint64 atMs, double *checked = nullptr) {
        QList<double> speeds;
        QTimer::singleShot(0, [&] { // in the menu's own event loop
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            if (auto *speed = menu->findChild<QMenu *>(QStringLiteral("clipSpeedMenu")))
                for (QAction *a : speed->actions()) {
                    speeds << a->data().toDouble();
                    if (checked && a->isChecked())
                        *checked = a->data().toDouble();
                }
            QTest::keyClick(menu, Qt::Key_Escape);
        });
        const QPoint at(Fixture::x(atMs), mainY());
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return speeds;
    };
    const QList<double> all{0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 4.0, 8.0, 16.0};
    Fixture f;
    CHECK(speedsOffered(f, 14000) == all);

    // Clip "b" at 8x (10..11.25 s): the same speeds, 8x checked.
    Fixture g;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.trimOutMs = a.sourceDurationMs = 10000;
    b.id = 2;
    b.trimOutMs = b.sourceDurationMs = 10000;
    b.speed = 8.0;
    g.w.setClips({a, b});
    double checked = 0.0;
    CHECK(speedsOffered(g, 10500, &checked) == all);
    CHECK(checked == 8.0);
}

// The menu of a clip made from one cut in clip mode: it goes to that one, at
// the playhead's frame when that's in the clip, and updates from it while the
// two differ. Other clips have neither entry.
void testCutClipMenu()
{
    Fixture f;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.trimOutMs = a.sourceDurationMs = 10000;
    b.id = 2;
    b.trimInMs = 2000;
    b.trimOutMs = b.sourceDurationMs = 12000;
    b.cutClip = true;
    QSignalSpy go(&f.w, &TimelineWidget::clipModeRequested);
    QSignalSpy update(&f.w, &TimelineWidget::clipUpdateRequested);
    // The entry `name` in the clip's menu at `atMs`: 0 not there, 1 off, 2 on
    // (and then chosen).
    const auto choose = [&](qint64 atMs, const char *name) {
        int state = 0;
        QTimer::singleShot(0, [&] { // in the menu's own event loop
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            auto *entry = menu->findChild<QAction *>(QLatin1String(name));
            state = !entry ? 0 : entry->isEnabled() ? 2 : 1;
            if (state == 2) {
                menu->setActiveAction(entry);
                QTest::keyClick(menu, Qt::Key_Return);
            } else {
                QTest::keyClick(menu, Qt::Key_Escape);
            }
        });
        const QPoint at(Fixture::x(atMs), mainY());
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
        QApplication::sendEvent(&f.w, &e);
        return state;
    };
    f.w.setClips({a, b});
    f.w.setPlayhead(500);
    CHECK(choose(5000, "clipEditInClipModeAction") == 0 && choose(5000, "clipUpdateAction") == 0);
    CHECK(choose(15000, "clipEditInClipModeAction") == 2 && go.size() == 1);
    CHECK(go.last().at(0).toInt() == 2 && go.last().at(1).toLongLong() == -1);
    f.w.setPlayhead(13000);
    CHECK(choose(15000, "clipEditInClipModeAction") == 2);
    CHECK(go.last().at(1).toLongLong() == 5000);
    CHECK(choose(15000, "clipUpdateAction") == 1 && update.isEmpty());
    b.cutClipDiffers = true;
    f.w.setClips({a, b});
    CHECK(choose(15000, "clipUpdateAction") == 2);
    CHECK(update.size() == 1 && update.last().at(0).toInt() == 2);
}

// The main clip's menu: Duplicate asks for a copy of the clip clicked.
void testDuplicateMenu()
{
    Fixture f;
    QSignalSpy dup(&f.w, &TimelineWidget::clipDuplicateRequested);
    bool found = false;
    QTimer::singleShot(0, [&] { // in the menu's own event loop
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QAction *a =
            menu ? menu->findChild<QAction *>(QStringLiteral("clipDuplicateAction")) : nullptr;
        found = a != nullptr;
        if (!menu)
            return;
        if (a)
            menu->setActiveAction(a);
        QTest::keyClick(menu, a ? Qt::Key_Return : Qt::Key_Escape);
    });
    const QPoint at(Fixture::x(14000), mainY());
    QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
    QApplication::sendEvent(&f.w, &e);
    CHECK(found);
    CHECK(dup.count() == 1 && dup.last().at(0).toInt() == 2); // clip "b"
}

// The model changes under a held gesture (Delete or Ctrl+Z while the mouse
// is down, a waveform arriving): a gesture follows its clip by id, goes on
// when only the drawing or the other clips changed, and ends without an
// edit when its clip is gone or changed under it.
void testGestureAcrossModelChange()
{
    const auto mainClip = [](int id, qint64 ms) {
        TimelineWidget::Clip c;
        c.id = id;
        c.label = QString::number(id);
        c.trimOutMs = c.sourceDurationMs = ms;
        return c;
    };
    // Press, move a little, change the model, move on, release.
    const auto held = [](TimelineWidget &w, QPoint from, QPoint to,
                         const std::function<void()> &change) {
        QTest::mousePress(&w, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(&w, from + (to - from) / 4);
        change();
        QTest::mouseMove(&w, from + (to - from) / 2);
        QTest::mouseMove(&w, to);
        QTest::mouseRelease(&w, Qt::LeftButton, Qt::NoModifier, to);
    };

    { // The pressed clip deleted while its right edge is held: a clip
      // after it, then the last one.
        Fixture f;
        QSignalSpy out(&f.w, &TimelineWidget::clipTrimOutRequested);
        QSignalSpy in(&f.w, &TimelineWidget::clipTrimInRequested);
        QSignalSpy moved(&f.w, &TimelineWidget::clipMoved);
        const TimelineWidget::Clip b = mainClip(2, 10000);
        held(f.w, QPoint(Fixture::x(10000) - 1, mainY()), QPoint(Fixture::x(8000), mainY()),
             [&] { f.w.setClips({b}); });
        CHECK(out.isEmpty() && in.isEmpty() && moved.isEmpty());
        Fixture g;
        QSignalSpy out2(&g.w, &TimelineWidget::clipTrimOutRequested);
        const TimelineWidget::Clip a = mainClip(1, 10000);
        held(g.w, QPoint(Fixture::x(20000) - 1, mainY()), QPoint(Fixture::x(18000), mainY()),
             [&] { g.w.setClips({a}); });
        CHECK(out2.isEmpty());
        // ... and a reorder of a deleted clip.
        Fixture h;
        QSignalSpy moved2(&h.w, &TimelineWidget::clipMoved);
        held(h.w, QPoint(Fixture::x(3000), mainY()), QPoint(Fixture::x(19000), mainY()),
             [&] { h.w.setClips({b}); });
        CHECK(moved2.isEmpty());
    }
    { // A clip before it deleted: the trim goes on, on the same clip.
        TimelineWidget w;
        w.setClips({mainClip(1, 10000), mainClip(2, 5000), mainClip(3, 5000)});
        w.resize(kWidth, w.sizeHint().height());
        w.show();
        QSignalSpy out(&w, &TimelineWidget::clipTrimOutRequested);
        // Clip 3's right edge (20 s) to 18 s; with clip 1 gone it starts at 5 s.
        held(w, QPoint(Fixture::x(20000) - 1, mainY()), QPoint(Fixture::x(9000), mainY()),
             [&] { w.setClips({mainClip(2, 5000), mainClip(3, 5000)}); });
        CHECK(out.count() == 1 && out.last().at(0).toInt() == 3);
    }
    { // Undo changed the held clip's trim: the trim ends.
        Fixture f;
        QSignalSpy out(&f.w, &TimelineWidget::clipTrimOutRequested);
        TimelineWidget::Clip a = mainClip(1, 10000), b = mainClip(2, 10000);
        a.trimOutMs = 9000;
        held(f.w, QPoint(Fixture::x(10000) - 1, mainY()), QPoint(Fixture::x(8000), mainY()),
             [&] { f.w.setClips({a, b}); });
        CHECK(out.isEmpty());
    }
    { // The same tracks again, now with a waveform: a move and both trims
      // go on.
        // The Fixture's tracks; with `peaks` clip 100's waveform.
        const auto tracks = [](bool peaks) {
            TimelineWidget::TrackView t1, t2;
            t1.id = 11;
            t2.id = 12;
            TimelineWidget::TrackClipView m;
            m.id = 100;
            m.startMs = 2000;
            m.trimInMs = 1000;
            m.trimOutMs = 11000;
            m.sourceDurationMs = 60000;
            m.moveTargets = {12};
            if (peaks)
                m.peaks = std::make_shared<const std::vector<float>>(6000, 0.5f);
            t1.clips = {m};
            TimelineWidget::TrackClipView n;
            n.id = 101;
            n.startMs = 15000;
            n.trimOutMs = n.sourceDurationMs = 5000;
            n.moveTargets = {11};
            t2.clips = {n};
            return QVector<TimelineWidget::TrackView>{t1, t2};
        };
        Fixture f;
        QSignalSpy moved(&f.w, &TimelineWidget::trackClipMoved);
        QSignalSpy in(&f.w, &TimelineWidget::trackClipTrimInRequested);
        QSignalSpy out(&f.w, &TimelineWidget::trackClipTrimOutRequested);
        // Clip 100 moved 2 s later, onto track 12 (its clip at 15 s is clear
        // of 4..14 s).
        held(f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(7000), trackY(1)),
             [&] { f.w.setTracks(tracks(true)); });
        CHECK(moved.count() == 1 && moved.last().at(0).toInt() == 100 &&
              moved.last().at(1).toInt() == 12 &&
              std::abs(moved.last().at(2).toLongLong() - 4000) <= 20);
        f.w.setTracks(tracks(false));
        held(f.w, QPoint(Fixture::x(2000) + 1, trackY(0)), QPoint(Fixture::x(3500) + 1, trackY(0)),
             [&] { f.w.setTracks(tracks(true)); });
        CHECK(in.count() == 1 && std::abs(in.last().at(1).toLongLong() - 2500) <= 20);
        f.w.setTracks(tracks(false));
        held(f.w, QPoint(Fixture::x(12000) - 1, trackY(0)),
             QPoint(Fixture::x(14000) - 1, trackY(0)), [&] { f.w.setTracks(tracks(true)); });
        CHECK(out.count() == 1 && std::abs(out.last().at(1).toLongLong() - 13000) <= 40);
        // The moved clip deleted mid-drag: no move.
        f.w.setTracks(tracks(false));
        QVector<TimelineWidget::TrackView> without = tracks(false);
        without[0].clips.clear();
        held(f.w, QPoint(Fixture::x(5000), trackY(0)), QPoint(Fixture::x(7000), trackY(0)),
             [&] { f.w.setTracks(without); });
        CHECK(moved.count() == 1);
    }
}

// The leftmost or rightmost pixel that differs between two pictures of the
// same view, in rows [y0, y1]: the selection rectangle's border and fill.
int changedEdge(const QImage &with, const QImage &without, int y0, int y1, bool left)
{
    int found = -1;
    for (int x = 0; x < with.width(); ++x)
        for (int y = y0; y <= y1; ++y)
            if (with.pixel(x, y) != without.pixel(x, y)) {
                if (left)
                    return x;
                found = x;
            }
    return found;
}

// A left drag from empty space draws a rectangle; every clip it touches is
// selected. Ctrl+click toggles one, Shift+click takes a range, Ctrl+drag
// flips from the press's selection. The clip menu then acts on the whole set:
// only the actions that make sense for several clips stay enabled.
void testRubberBandSelection()
{
    Fixture f;
    int changes = 0;
    QVector<int> changedMain, changedTrack;
    QObject::connect(&f.w, &TimelineWidget::clipSelectionChanged,
                     [&](const QVector<int> &mainIds, const QVector<int> &trackIds) {
                         ++changes;
                         changedMain = mainIds;
                         changedTrack = trackIds;
                     });

    const QPoint from(Fixture::x(500), trackY(0));
    const QPoint to(Fixture::x(9000), mainY());
    QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier, from);
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(&f.w, from + (to - from) * i / 8);
    QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier, to);

    CHECK(changes == 1);
    CHECK(changedMain == (QVector<int>{1}) && changedTrack == (QVector<int>{100}));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1}));
    CHECK(f.w.selectedTrackClipIds() == (QVector<int>{100}));

    // Right-click a selected clip: the set stays, the bulk actions are on,
    // and the single-clip actions are greyed out.
    QVector<int> removedMain, removedTrack;
    QObject::connect(&f.w, &TimelineWidget::clipsRemoveRequested,
                     [&](const QVector<int> &mainIds, const QVector<int> &trackIds) {
                         removedMain = mainIds;
                         removedTrack = trackIds;
                     });
    bool removeText = false, splitEnabled = true, duplicateEnabled = true;
    bool trashEnabled = false, wipeEnabled = false, reportShown = false, reportEnabled = true;
    QTimer::singleShot(0, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipRemoveAction"))) {
            removeText = a->text().contains(QStringLiteral("2"));
            menu->setActiveAction(a);
        }
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipSplitAction")))
            splitEnabled = a->isEnabled();
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipDuplicateAction")))
            duplicateEnabled = a->isEnabled();
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipMoveToTrashAction")))
            trashEnabled = a->isEnabled();
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipDeletePermanentlyAction")))
            wipeEnabled = a->isEnabled();
        if (auto *a = menu->findChild<QAction *>(QStringLiteral("clipReportAction"))) {
            reportShown = true;
            reportEnabled = a->isEnabled();
        }
        QTest::keyClick(menu, Qt::Key_Return);
    });
    const QPoint at(Fixture::x(5000), mainY());
    QContextMenuEvent e(QContextMenuEvent::Mouse, at, f.w.mapToGlobal(at));
    QApplication::sendEvent(&f.w, &e);

    CHECK(removeText);
    CHECK(!splitEnabled && !duplicateEnabled);
    CHECK(trashEnabled && wipeEnabled);
    CHECK(reportShown && !reportEnabled); // a report is on one clip
    CHECK(removedMain == (QVector<int>{1}) && removedTrack == (QVector<int>{100}));

    // A plain click on an empty stretch clears the set.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(1000), trackY(1)));
    CHECK(f.w.selectedMainClipIds().isEmpty() && f.w.selectedTrackClipIds().isEmpty());

    // Shift+click takes a range between extra-track clips, and across the
    // main track and an extra track.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(5000), trackY(0)));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier,
                      QPoint(Fixture::x(17000), trackY(1)));
    CHECK(f.w.selectedMainClipIds().isEmpty() &&
          f.w.selectedTrackClipIds() == (QVector<int>{100, 101}));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(17000), trackY(1)));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, QPoint(Fixture::x(5000), mainY()));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 2}) &&
          f.w.selectedTrackClipIds() == (QVector<int>{100, 101}));

    // Ctrl+A selects every clip: both video clips and both audio clips.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(1000), trackY(1)));
    CHECK(f.w.selectedMainClipIds().isEmpty() && f.w.selectedTrackClipIds().isEmpty());
    QTest::keyClick(&f.w, Qt::Key_A, Qt::ControlModifier);
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 2}));
    CHECK(f.w.selectedTrackClipIds() == (QVector<int>{100, 101}));

    // A plain timeline: two video clips, and empty room below them for a
    // drag to start in.
    TimelineWidget w;
    TimelineWidget::Clip a, b;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    b.id = 2;
    b.label = "b";
    b.trimOutMs = b.sourceDurationMs = 10000;
    w.setClips({a, b});
    w.resize(kWidth, kRulerH + kMainH + 80);
    w.show();
    const QPoint aPoint(Fixture::x(4000), mainY());
    const QPoint bPoint(Fixture::x(14000), mainY());
    const int emptyY = kRulerH + kMainH + 20;
    const QPoint emptyPoint(Fixture::x(500), emptyY);

    // Ctrl+click toggles one clip.
    QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, aPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{1}));
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ControlModifier, bPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{1, 2}));
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ControlModifier, aPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{2}));
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ControlModifier, aPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{1, 2}));

    // Shift+click takes the range from the last clicked clip.
    QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, bPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{2}));
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ShiftModifier, aPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{1, 2}));

    // Ctrl+drag flips from the selection at the press; a clip the rectangle
    // leaves again goes back to how it was.
    QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, aPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{1}));
    QTest::mousePress(&w, Qt::LeftButton, Qt::ControlModifier, emptyPoint);
    QTest::mouseMove(&w, QPoint(Fixture::x(9000), mainY()));
    CHECK(w.selectedMainClipIds().isEmpty());
    QTest::mouseMove(&w, bPoint);
    CHECK(w.selectedMainClipIds() == (QVector<int>{2}));
    QTest::mouseMove(&w, QPoint(Fixture::x(9000), mainY()));
    CHECK(w.selectedMainClipIds().isEmpty());
    QTest::mouseRelease(&w, Qt::LeftButton, Qt::ControlModifier, QPoint(Fixture::x(9000), mainY()));
    CHECK(w.selectedMainClipIds().isEmpty());

    // Shift+click starts from the anchor clip's current rectangle, not the
    // point where it was clicked: move a to the end, then Shift+click b.
    QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, aPoint);
    QSignalSpy moved(&w, &TimelineWidget::clipMoved);
    drag(&w, aPoint, QPoint(Fixture::x(19000), mainY()));
    CHECK(moved.count() == 1 && moved.last().at(0).toInt() == 1 && moved.last().at(1).toInt() == 1);
    w.setClips({b, a});
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ShiftModifier, aPoint); // b is first now
    CHECK(w.selectedMainClipIds() == (QVector<int>{2, 1}));           // timeline order

    // The rectangle repaints on every move over empty space, and its start
    // stays on its timeline time when the view zooms.
    QTest::mousePress(&w, Qt::LeftButton, Qt::NoModifier, emptyPoint);
    const QImage withoutBand = w.grab().toImage();
    QTest::mouseMove(&w, QPoint(Fixture::x(1500), emptyY));
    QImage image = w.grab().toImage();
    const int startX = changedEdge(withoutBand, image, emptyY - 4, emptyY + 4, true);
    CHECK(startX >= Fixture::x(500) - 2 && startX <= Fixture::x(500) + 2);
    CHECK(changedEdge(withoutBand, image, emptyY - 4, emptyY + 4, false) >= Fixture::x(1500) - 2);
    QTest::mouseMove(&w, QPoint(Fixture::x(2500), emptyY));
    image = w.grab().toImage();
    CHECK(changedEdge(withoutBand, image, emptyY - 4, emptyY + 4, true) == startX);
    CHECK(changedEdge(withoutBand, image, emptyY - 4, emptyY + 4, false) >= Fixture::x(2500) - 2);
    wheel(&w, QPoint(Fixture::x(2000), emptyY), 120, Qt::ControlModifier);
    const QImage zoomed = w.grab().toImage();
    QTest::mouseRelease(&w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(2500), emptyY));
    const QImage zoomedWithout = w.grab().toImage();
    const int zoomedStartX = changedEdge(zoomed, zoomedWithout, emptyY - 4, emptyY + 4, true);
    CHECK(zoomedStartX < startX); // the start's time, not its old pixel

    // A selection made without a click still gives a Shift range its start:
    // one selected clip stands in for a lost anchor.
    TimelineWidget fresh;
    TimelineWidget::Clip first, second;
    first.id = 10;
    first.label = "first";
    first.trimOutMs = first.sourceDurationMs = 10000;
    second.id = 20;
    second.label = "second";
    second.trimOutMs = second.sourceDurationMs = 10000;
    fresh.setClips({first, second});
    fresh.resize(kWidth, kRulerH + kMainH + 80);
    fresh.show();
    fresh.setSelectedClips({first.id}, {});
    QTest::mouseClick(&fresh, Qt::LeftButton, Qt::ShiftModifier,
                      QPoint(Fixture::x(14000), mainY()));
    CHECK(fresh.selectedMainClipIds() == (QVector<int>{10, 20}));
}

// Five 4 s clips on the main track, ids 1..5, spanning the 20 s view.
struct FiveClips {
    TimelineWidget w;
    FiveClips()
    {
        QVector<TimelineWidget::Clip> clips;
        for (int id = 1; id <= 5; ++id) {
            TimelineWidget::Clip c;
            c.id = id;
            c.label = QString::number(id);
            c.trimOutMs = c.sourceDurationMs = 4000;
            clips.push_back(c);
        }
        w.setClips(clips);
        w.resize(kWidth, kRulerH + kMainH + 80);
        w.show();
    }
    // The middle of clip `id`.
    static QPoint at(int id) { return QPoint(Fixture::x((id - 1) * 4000 + 2000), mainY()); }
};

// Shift+click adds its range to what was selected before it, as the Media
// tab's lists do: clips picked with Ctrl stay, and a second Shift+click
// replaces only the first one's range. A plain click starts over.
void testShiftRangeAddsToSelection()
{
    FiveClips f;
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ControlModifier, f.at(1));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ControlModifier, f.at(3));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 3}));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, f.at(5));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 3, 4, 5}));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, f.at(4));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 3, 4}));

    // A Ctrl+click after a Shift range keeps that range for the next one.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ControlModifier, f.at(5));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 3, 4, 5}));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, f.at(2));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1, 2, 3, 4, 5}));

    // A plain click starts over: the next Shift range has nothing to add to.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, f.at(2));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{2}));
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, f.at(4));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{2, 3, 4}));

    // So does a selection set from outside (Esc, a panel): the clips it
    // dropped don't come back with the next Shift range.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ControlModifier, f.at(5));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{2, 3, 4, 5}));
    f.w.setSelectedClips({}, {});
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::ShiftModifier, f.at(4));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{4, 5}));
}

// With clips selected, the clip under the playhead (the active one while no
// clip is picked) doesn't look selected: only the set does, so what looks
// selected is what Delete and the clip menu act on.
void testSelectionOutranksPlayheadClip()
{
    FiveClips f;
    const QRect clip1(Fixture::x(0) + 1, kRulerH + 1, Fixture::x(4000) - Fixture::x(0) - 2,
                      kMainH - 2);
    const auto look = [&](int activeClipId, const QVector<int> &selected) {
        f.w.setActiveClip(activeClipId);
        f.w.setSelectedClips(selected, {});
        return f.w.grab().toImage().copy(clip1);
    };
    // With nothing selected, the active clip reads as selected...
    CHECK(look(1, {}) != look(-1, {}));
    // ...but not while other clips are.
    CHECK(look(1, {2, 3}) == look(-1, {2, 3}));
    // In the set, it still does.
    CHECK(look(1, {1, 3}) != look(-1, {3}));
}

// A source no longer than the shortest trim (100 ms) plays whole: its edges
// don't move when dragged (the test is built with _GLIBCXX_ASSERTIONS, so a
// clamp with its bounds the wrong way round aborts it).
void testTrimShortClip()
{
    for (const qint64 ms : {40, 100}) {
        TimelineWidget w;
        TimelineWidget::Clip a;
        a.id = 1;
        a.label = "a";
        a.trimOutMs = a.sourceDurationMs = ms;
        w.setClips({a});
        w.resize(kWidth, w.sizeHint().height());
        w.show();
        QSignalSpy in(&w, &TimelineWidget::clipTrimInRequested);
        QSignalSpy out(&w, &TimelineWidget::clipTrimOutRequested);
        const int left = kHeaderW + kMarginX, right = kWidth - kMarginX - 1;
        drag(&w, QPoint(left + 1, mainY()), QPoint(left + 300, mainY()));
        drag(&w, QPoint(right - 1, mainY()), QPoint(right - 300, mainY()));
        CHECK(in.count() <= 1 && (in.isEmpty() || in.last().at(1).toLongLong() == 0));
        CHECK(out.count() <= 1 && (out.isEmpty() || out.last().at(1).toLongLong() == ms));
        CHECK(in.count() + out.count() > 0); // the edges were grabbed
    }
}

// The export range: swept out in select mode (which then ends), a clip's
// span on a click, its handles in the ruler moving its ends (held where
// grabbed, snapping to a cut), and clamped / dropped when the timeline
// shortens. Outside select mode a drag on a clip is the clip's.
void testExportRange()
{
    Fixture f;
    QSignalSpy changed(&f.w, &TimelineWidget::exportRangeChanged);
    QSignalSpy mode(&f.w, &TimelineWidget::rangeSelectModeChanged);
    QSignalSpy selected(&f.w, &TimelineWidget::clipSelected);
    QSignalSpy moved(&f.w, &TimelineWidget::clipMoved);
    QSignalSpy seek(&f.w, &TimelineWidget::seekRequested);
    CHECK(!f.w.hasExportRange());

    // Swept over the main track, 3..8 s.
    f.w.setRangeSelectMode(true);
    CHECK(mode.count() == 1 && mode.last().at(0).toBool());
    drag(&f.w, QPoint(Fixture::x(3000), mainY()), QPoint(Fixture::x(8000), mainY()));
    CHECK(f.w.hasExportRange());
    CHECK(std::abs(f.w.exportRangeFromMs() - 3000) <= 20);
    CHECK(std::abs(f.w.exportRangeToMs() - 8000) <= 20);
    CHECK(!f.w.rangeSelectMode() && mode.count() == 2); // picked: the mode ends
    CHECK(selected.isEmpty() && moved.isEmpty());       // not a click / move on the clip
    CHECK(!changed.isEmpty() && changed.last().at(1).toLongLong() == f.w.exportRangeToMs());
    // The viewport showed the moving end, and lands on its last frame.
    QSignalSpy scrub(&f.w, &TimelineWidget::scrubRequested);
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == f.w.exportRangeToMs() - 1);
    seek.clear();

    // The start's handle (a tab right of its line in the ruler), grabbed 4
    // px in and moved 1 s on: the start moves 1 s.
    const qint64 from = f.w.exportRangeFromMs();
    drag(&f.w, QPoint(Fixture::x(from) + 4, kRulerH / 2),
         QPoint(Fixture::x(from + 1000) + 4, kRulerH / 2));
    CHECK(std::abs(f.w.exportRangeFromMs() - (from + 1000)) <= 20);
    // Shown in the viewport as it moves, and on release.
    CHECK(!scrub.isEmpty() && scrub.last().at(0).toLongLong() == f.w.exportRangeFromMs());
    CHECK(seek.count() == 1 && seek.last().at(0).toLongLong() == f.w.exportRangeFromMs());
    seek.clear();
    // The end's handle (left of its line), dragged to just short of the cut
    // at 10 s: it snaps onto it.
    const qint64 to = f.w.exportRangeToMs();
    drag(&f.w, QPoint(Fixture::x(to) - 4, kRulerH / 2), QPoint(Fixture::x(9960) - 4, kRulerH / 2));
    CHECK(f.w.exportRangeToMs() == 10000);
    CHECK(seek.last().at(0).toLongLong() == 9999); // the end's last frame
    seek.clear();
    // The playhead following the end (as MainWindow does with the scrubs):
    // moved in 2 px steps, the end doesn't stick to it -- it snaps to where
    // the playhead was at the press, not to the one the drag moves.
    {
        const auto follow = QObject::connect(&f.w, &TimelineWidget::scrubRequested, &f.w,
                                             [&](qint64 ms) { f.w.setPlayhead(ms); });
        const qint64 start = f.w.exportRangeFromMs();
        const int x0 = Fixture::x(start) + 4;
        QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(x0, kRulerH / 2));
        for (int i = 1; i <= 50; ++i)
            QTest::mouseMove(&f.w, QPoint(x0 + 2 * i, kRulerH / 2));
        QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(x0 + 100, kRulerH / 2));
        QObject::disconnect(follow);
        CHECK(std::abs(f.w.exportRangeFromMs() - (start + 2000)) <= 20);
        f.w.setPlayhead(7000);
        seek.clear();
    }
    // ... and can't cross the start.
    drag(&f.w, QPoint(Fixture::x(10000) - 4, kRulerH / 2), QPoint(Fixture::x(1000), kRulerH / 2));
    CHECK(f.w.exportRangeToMs() - f.w.exportRangeFromMs() == TimelineWidget::kMinRangeMs);

    // Not in select mode: a drag on the clip body is the clip's (a reorder).
    drag(&f.w, QPoint(Fixture::x(13000), mainY()), QPoint(Fixture::x(2000), mainY()));
    CHECK(moved.count() == 1);
    seek.clear();

    // Select mode, a click on clip b: its span. The ruler still seeks.
    f.w.setRangeSelectMode(true);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(16000), kRulerH / 2));
    CHECK(seek.count() == 1 && f.w.rangeSelectMode());
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(15000), mainY()));
    CHECK(f.w.exportRangeFromMs() == 10000 && f.w.exportRangeToMs() == 20000);
    CHECK(!f.w.rangeSelectMode());
    // A click on an empty stretch of a track picks nothing; the mode stays on.
    f.w.setRangeSelectMode(true);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(4000), trackY(1)));
    CHECK(f.w.exportRangeFromMs() == 10000 && f.w.exportRangeToMs() == 20000);
    CHECK(f.w.rangeSelectMode());
    f.w.setRangeSelectMode(false);

    // Clamped to the timeline; dropped when nothing of it is left.
    f.w.setExportRange(5000, 30000);
    CHECK(f.w.exportRangeFromMs() == 5000 && f.w.exportRangeToMs() == 20000);
    f.w.setExportRange(12000, 20000);
    TimelineWidget::Clip a;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    f.w.setClips({a});
    CHECK(!f.w.hasExportRange());
    CHECK(changed.last().at(0).toLongLong() == 0 && changed.last().at(1).toLongLong() == 0);

    // A drag that starts in the empty room below the last track makes no
    // range, and in select mode must not start a clip rectangle either: the
    // mode stays on and the selection stays as it was.
    f.w.resize(kWidth, f.w.sizeHint().height() + 80);
    f.w.setSelectedClips({1}, {});
    f.w.setRangeSelectMode(true);
    const QPoint below(Fixture::x(2500), f.w.height() - 32);
    QTest::mousePress(&f.w, Qt::LeftButton, Qt::NoModifier, below);
    QTest::mouseMove(&f.w, QPoint(Fixture::x(16000), below.y()));
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1}));
    QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::NoModifier, QPoint(Fixture::x(16000), below.y()));
    CHECK(f.w.rangeSelectMode());
    CHECK(!f.w.hasExportRange());
    CHECK(f.w.selectedMainClipIds() == (QVector<int>{1}));
    f.w.setRangeSelectMode(false);
    f.w.setSelectedClips({}, {});

    if (const char *shot = std::getenv("ORBIS_TIMELINE_RANGE_SHOT")) {
        f.w.setExportRange(2000, 7500);
        f.w.grab().save(QString::fromLocal8Bit(shot));
        f.w.setRangeSelectMode(true);
        f.w.grab().save(QString::fromLocal8Bit(shot).replace(".png", "-select.png"));
    }
}

// Keyframe groups: a click on a grouped diamond picks the whole group (and
// a click on it again narrows to that key alone); a Shift drag in the lane
// draws a box around the keys in it and asks for them to be grouped.
void testKeyGroupSelection()
{
    Fixture f;
    TimelineWidget::Clip a;
    a.id = 1;
    a.label = "a";
    a.trimOutMs = a.sourceDurationMs = 10000;
    a.keySourceMs = {1000, 3000, 5000, 7000};
    a.keyGroup = {1, 1, 0, 0};
    f.w.setClips({a});
    const int keyY = kRulerH + kMainH - 5;
    const auto at = [&](qint64 ms) { return QPoint(Fixture::x(ms), keyY); };

    QSignalSpy changed(&f.w, &TimelineWidget::keySelectionChanged);
    QSignalSpy grouped(&f.w, &TimelineWidget::keysGroupRequested);

    // Click a grouped key: the whole group is picked.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, at(1000));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));
    CHECK(f.w.selectedKeyGroup() == 1);
    CHECK(changed.count() >= 1);

    // Again on it: just that key, on its own.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, at(1000));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000}));
    CHECK(f.w.selectedKeyGroup() == 0);

    // The other key of the group picks the whole group again.
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, at(3000));
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000, 3000}));
    CHECK(f.w.selectedKeyGroup() == 1);

    // With nothing selected an ungrouped key picks no group.
    f.w.clearKeySelection();
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier, at(5000));
    CHECK(f.w.selectedKeys().isEmpty());
    CHECK(f.w.selectedKeyGroup() == 0);

    // Grouping is the G key's job now (the main window's); a Shift drag in
    // the lane is just a sweep, and asks for no group.
    QTest::mousePress(&f.w, Qt::LeftButton, Qt::ShiftModifier, at(4900));
    for (int i = 1; i <= 4; ++i)
        QTest::mouseMove(&f.w, at(4900 + (7100 - 4900) * i / 4));
    QTest::mouseRelease(&f.w, Qt::LeftButton, Qt::ShiftModifier, at(7100));
    CHECK(grouped.isEmpty());
    CHECK(f.w.selectedKeys() == (QVector<qint64>{5000, 7000}));

    // A group's offset key (the small diamond on its box's top edge): a click
    // picks it alone, and Delete asks to remove it.
    a.offsetKeyMs = {1000};
    a.offsetKeyGroup = {1};
    f.w.setClips({a});
    QSignalSpy offsetDeleted(&f.w, &TimelineWidget::groupOffsetKeyDeleteRequested);
    QTest::mouseClick(&f.w, Qt::LeftButton, Qt::NoModifier,
                      QPoint(Fixture::x(1000), keyY - 7)); // kOffsetKeyUpPx
    CHECK(f.w.selectedOffsetGroup() == 1);
    CHECK(f.w.selectedKeys() == (QVector<qint64>{1000}));
    CHECK(f.w.selectedKeyGroup() == 0);
    f.w.deleteSelectedKeys();
    CHECK(offsetDeleted.count() == 1);
    if (offsetDeleted.count() == 1) {
        CHECK(offsetDeleted.last().at(0).toInt() == 1);
        CHECK(offsetDeleted.last().at(1).toInt() == 1);
        CHECK(offsetDeleted.last().at(2).toLongLong() == 1000);
    }
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    testSelectAndMove();
    testLinkedStaysPut();
    testOnlyOntoTracksThatHoldIt();
    testTrims();
    testKeyDiamondClick();
    testReframeKeyCopyMenu();
    testDiamondClipMenu();
    testKeyLane();
    testKeyGroupSelection();
    testKeyLaneCopy();
    testKeyLanePasteMenu();
    testOverlayKeyLane();
    testMarkDotClick();
    testMarkMenus();
    testHeaderAndMain();
    testDuplicateMenu();
    testTransitions();
    testZoom();
    testTrackHeaders();
    testDrop();
    testDropClips();
    testOverlayTracks();
    testVerticalScroll();
    testDragAutoScroll();
    testFoldSound();
    testGestureAcrossModelChange();
    testSpeedMenu();
    testCutClipMenu();
    testRubberBandSelection();
    testShiftRangeAddsToSelection();
    testSelectionOutranksPlayheadClip();
    testTrimShortClip();
    testExportRange();
    if (g_failures == 0)
        std::printf("timeline_widget_test: all checks passed\n");
    else
        std::printf("timeline_widget_test: %d check(s) failed\n", g_failures);
    return g_failures;
}
