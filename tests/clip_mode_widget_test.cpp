// Clip mode's strip (ClipModeWidget), driven with QTest on the offscreen
// platform: the clips' lanes, selecting with a first click and seeking with a
// second, the video's track, the ruler, dragging an edge (let go once), the
// zoom, and the right-click menu's request. Exit code is the failure count.

#include "ClipModeWidget.h"
#include "Theme.h"

#include "../core/ClipItem.h"

#include <QApplication>
#include <QSignalSpy>
#include <QTest>

#include <cstdio>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

void testClipMode()
{
    ClipModeWidget w;
    w.resize(1010, 200); // about 100 ms per pixel over the 99 s video
    w.show();
    w.setVideo(QStringLiteral("ride.insv"), 99000, 30.0);
    // Two overlapping clips: two lanes. The third fits after the first.
    w.setClips({{1, QStringLiteral("video 1"), 10000, 30000, false},
                {2, QStringLiteral("video 2"), 20000, 40000, true},
                {3, QStringLiteral("video 3"), 50000, 60000, true}});
    const QRect c1 = w.clipRect(1), c2 = w.clipRect(2), c3 = w.clipRect(3);
    CHECK(c1.isValid() && c2.isValid() && c3.isValid());
    CHECK(c2.top() > c1.top()); // stacked where they overlap
    CHECK(c3.top() == c1.top());
    CHECK(c1.top() > w.videoRect().bottom());
    CHECK(std::abs(w.msAt(c1.left()) - 10000) <= 100);

    QSignalSpy select(&w, &ClipModeWidget::selectRequested);
    QSignalSpy seek(&w, &ClipModeWidget::seekRequested);
    QSignalSpy scrub(&w, &ClipModeWidget::scrubRequested);
    QSignalSpy drag(&w, &ClipModeWidget::edgeDragged);
    QSignalSpy release(&w, &ClipModeWidget::edgeReleased);

    // A first click on a clip selects it; the playhead stays.
    QTest::mouseClick(&w, Qt::LeftButton, {}, c1.center());
    CHECK(select.size() == 1 && select.last().at(0).toInt() == 1);
    CHECK(seek.isEmpty());
    w.setSelected(1);
    // A second one moves the playhead there.
    QTest::mouseClick(&w, Qt::LeftButton, {}, c1.center());
    CHECK(select.size() == 1);
    CHECK(seek.size() >= 1 &&
          std::abs(seek.last().at(0).toLongLong() - w.msAt(c1.center().x())) <= 40);

    // The video's track: back to the video, then seeks.
    QTest::mouseClick(&w, Qt::LeftButton, {}, w.videoRect().center());
    CHECK(select.size() == 2 && select.last().at(0).toInt() == 0);
    w.setSelected(0);
    seek.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, w.videoRect().center());
    CHECK(select.size() == 2 && seek.size() >= 1);

    // The ruler seeks in one click, whatever is selected.
    w.setSelected(1);
    seek.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, QPoint(w.xAt(70000), w.rulerRect().center().y()));
    CHECK(seek.size() >= 1 && std::abs(seek.first().at(0).toLongLong() - 70000) <= 2);

    // Dragging the selected clip's out edge shows it where it's dragged, and
    // lets it go once.
    const QPoint edge(c1.right() + 1, c1.center().y());
    const auto moveTo = [&](qint64 ms) {
        const QPointF at(w.xAt(ms), edge.y());
        QMouseEvent move(QEvent::MouseMove, at, w.mapToGlobal(at), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
        QApplication::sendEvent(&w, &move);
    };
    QTest::mousePress(&w, Qt::LeftButton, {}, edge);
    moveTo(35000);
    CHECK(release.isEmpty() && scrub.isEmpty());
    CHECK(!drag.isEmpty() && drag.last().at(0).toInt() == 1);
    CHECK(std::abs(drag.last().at(1).toLongLong() - 35000) <= 40);
    CHECK(std::abs(w.clipRect(1).right() + 1 - w.xAt(35000)) <= 1); // drawn as dragged
    // Not past the in: at least the shortest clip.
    moveTo(5000);
    CHECK(drag.last().at(1).toLongLong() == 10000 + ClipItem::kMinTrimMs);
    QTest::mouseRelease(&w, Qt::LeftButton, {}, QPoint(w.xAt(5000), edge.y()));
    CHECK(release.size() == 1 && release.last().at(0).toInt() == 1);
    CHECK(!release.last().at(1).toBool()); // its out
    CHECK(release.last().at(2).toLongLong() == 10000 + ClipItem::kMinTrimMs);
    // Until the clips are fed again, drawn as they were.
    CHECK(std::abs(w.clipRect(1).right() + 1 - w.xAt(30000)) <= 1);

    // A click on an edge lets it go where it was.
    drag.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, edge);
    CHECK(drag.isEmpty() && release.size() == 2 && release.last().at(2).toLongLong() == 30000);

    // An unselected clip's edge selects it and trims it.
    select.clear();
    const QPoint in3(c3.left(), c3.center().y());
    QTest::mousePress(&w, Qt::LeftButton, {}, in3);
    CHECK(select.size() == 1 && select.last().at(0).toInt() == 3);
    QTest::mouseRelease(&w, Qt::LeftButton, {}, in3);

    // Right-click on a clip asks for its menu.
    QSignalSpy menu(&w, &ClipModeWidget::menuRequested);
    QContextMenuEvent ctx(QContextMenuEvent::Mouse, c2.center(), w.mapToGlobal(c2.center()));
    QApplication::sendEvent(&w, &ctx);
    CHECK(menu.size() == 1 && menu.last().at(0).toInt() == 2);

    // The zoom keeps the playhead where it is, and 0 shows all of it.
    w.setPosition(50000);
    const int before = w.xAt(50000);
    w.zoom(1);
    CHECK(std::abs(w.xAt(50000) - before) <= 1 && w.videoRect().width() > w.width());
    w.zoom(0);
    CHECK(std::abs(w.xAt(50000) - before) <= 1 && w.videoRect().width() < w.width());
}

// The keyframe lane: clicking and sweeping keys, groups and their offset keys,
// as in a timeline clip's lane.
void testKeyLane()
{
    ClipModeWidget w;
    w.resize(1010, 200);
    w.show();
    w.setVideo(QStringLiteral("ride.insv"), 99000, 30.0);
    w.setClips({{1, QStringLiteral("video 1"), 10000, 60000, false},
                {2, QStringLiteral("video 2"), 70000, 90000, false}});
    CHECK(w.keyLaneRect().isEmpty());
    w.setSelected(1);
    // One key before the clip's in: not shown, never caught.
    const keylane::Keys keys{
        {5000, 15000, 25000, 35000, 45000, 60000}, {0, 0, 3, 3, 3, 0}, {25000, 40000}, {3, 3}};
    w.setKeys(keys);
    const QRect lane = w.keyLaneRect();
    CHECK(lane.left() == w.clipRect(1).left() && lane.right() == w.clipRect(1).right());
    QSignalSpy seek(&w, &ClipModeWidget::seekRequested);
    QSignalSpy changed(&w, &ClipModeWidget::keySelectionChanged);
    const auto at = [&](qint64 ms) { return QPoint(w.xAt(ms), lane.center().y()); };
    const auto sweep = [&](qint64 from, qint64 to, Qt::KeyboardModifiers mods = {}) {
        QTest::mousePress(&w, Qt::LeftButton, mods, at(from));
        for (int i = 1; i <= 4; ++i) {
            const QPointF p = at(from + (to - from) * i / 4);
            QMouseEvent move(QEvent::MouseMove, p, w.mapToGlobal(p), Qt::NoButton, Qt::LeftButton,
                             mods);
            QApplication::sendEvent(&w, &move);
        }
        QTest::mouseRelease(&w, Qt::LeftButton, mods, at(to));
    };
    const auto selected = [&] { return w.keySelection().keys; };

    // A click on a key goes to it and selects nothing.
    QTest::mouseClick(&w, Qt::LeftButton, {}, at(15000));
    CHECK(seek.size() == 1 && seek.last().at(0).toLongLong() == 15000 && selected().isEmpty());
    // A sweep selects, also the key on the clip's out; Ctrl flips.
    sweep(50000, 65000);
    CHECK(selected() == (QVector<qint64>{60000}) && w.keySelection().clipId == 1);
    sweep(3000, 30000, Qt::ControlModifier);
    CHECK(selected() == (QVector<qint64>{15000, 25000, 60000}) && w.selectedKeyGroup() == 0);
    sweep(12000, 18000, Qt::ControlModifier);
    CHECK(selected() == (QVector<qint64>{25000, 60000}));
    // A click between keys clears it, one with Ctrl doesn't.
    QTest::mouseClick(&w, Qt::LeftButton, Qt::ControlModifier, at(20000));
    CHECK(selected().size() == 2);
    changed.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, at(20000));
    CHECK(selected().isEmpty() && changed.size() == 1);

    // A grouped key: its group, then the key alone.
    QTest::mouseClick(&w, Qt::LeftButton, {}, at(35000));
    CHECK(selected() == (QVector<qint64>{25000, 35000, 45000}) && w.selectedKeyGroup() == 3);
    CHECK(seek.last().at(0).toLongLong() == 35000);
    QTest::mouseClick(&w, Qt::LeftButton, {}, at(35000));
    CHECK(selected() == (QVector<qint64>{35000}) && w.selectedKeyGroup() == 0);
    // An offset key, above the row: alone. A Ctrl sweep starts anew from it.
    const QPoint offset = at(40000) - QPoint(0, keylane::kOffsetKeyUpPx);
    QTest::mouseClick(&w, Qt::LeftButton, {}, offset);
    CHECK(w.keySelection().offsetGroup == 3 && selected() == (QVector<qint64>{40000}));
    CHECK(seek.last().at(0).toLongLong() == 40000);
    sweep(12000, 18000, Qt::ControlModifier);
    CHECK(w.keySelection().offsetGroup == 0 && selected() == (QVector<qint64>{15000}));

    // The menu names the key under the pointer, and picks an offset key.
    QSignalSpy menu(&w, &ClipModeWidget::menuRequested);
    const auto rightClick = [&](const QPoint &p) {
        QContextMenuEvent e(QContextMenuEvent::Mouse, p, w.mapToGlobal(p));
        QApplication::sendEvent(&w, &e);
    };
    rightClick(at(25000));
    CHECK(menu.size() == 1 && menu.last().at(0).toInt() == 1 &&
          menu.last().at(2).toLongLong() == 25000);
    rightClick(offset);
    CHECK(menu.last().at(2).toLongLong() == -1 && w.keySelection().offsetGroup == 3);

    // It stays while the clip has the same keys, and goes with them, with the
    // offset key, or with the clip selected.
    w.setKeys(keys);
    CHECK(w.keySelection().any());
    keylane::Keys fewer = keys;
    fewer.offsetMs.removeLast();
    fewer.offsetGroup.removeLast();
    w.setKeys(fewer);
    CHECK(!w.keySelection().any());
    sweep(12000, 30000);
    CHECK(selected().size() == 2);
    fewer.ms.removeLast();
    fewer.group.removeLast();
    w.setKeys(fewer);
    CHECK(!w.keySelection().any());
    sweep(12000, 30000);
    w.setSelected(2);
    CHECK(!w.keySelection().any());
}

} // namespace

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    theme::apply(app, theme::themes().first());
    testClipMode();
    testKeyLane();
    if (g_failures == 0)
        std::printf("clip_mode_widget_test: all checks passed\n");
    return g_failures;
}
