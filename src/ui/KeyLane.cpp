#include "KeyLane.h"

#include "Theme.h"

#include <QCoreApplication>
#include <QKeySequence>
#include <QMap>

#include <algorithm>
#include <cstdlib>

namespace keylane {

namespace {

using Span = std::pair<qint64, qint64>;

// The stretches tinted in a key lane after a Ctrl sweep over `swept` flips
// the keys in it: what was tinted outside the sweep, and what of the sweep
// wasn't -- so the tint still covers exactly the selected keys.
QVector<Span> flipSpans(QVector<Span> spans, Span swept)
{
    std::sort(spans.begin(), spans.end());
    QVector<Span> merged; // the tint as disjoint stretches
    for (const auto &s : spans) {
        if (!merged.isEmpty() && s.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, s.second);
        else
            merged.push_back(s);
    }
    QVector<Span> out;
    const auto add = [&out](qint64 from, qint64 to) {
        if (to > from)
            out.push_back({from, to});
    };
    qint64 uncovered = swept.first; // the sweep's start not yet tinted before
    for (const auto &[from, to] : merged) {
        add(from, std::min(to, swept.first));
        add(std::max(from, swept.second), to);
        if (to >= swept.first && from <= swept.second) {
            add(uncovered, std::min(from, swept.second));
            uncovered = std::max(uncovered, to);
        }
    }
    add(uncovered, swept.second);
    std::sort(out.begin(), out.end());
    return out;
}

void drawDiamond(QPainter &p, int x, int cy, int s)
{
    const QPointF d[4] = {{double(x), double(cy - s)},
                          {double(x + s), double(cy)},
                          {double(x), double(cy + s)},
                          {double(x - s), double(cy)}};
    p.drawPolygon(d, 4);
}

} // namespace

Hit hitAt(const QPoint &pos, const Keys &keys, int cy, const XAt &xAt, const Shown &shown)
{
    // Forgiving: the diamonds are 6 px wide, a click shouldn't need a pixel.
    constexpr int kGrabPx = 6;
    // The offset keys come first: they're small, just above the diamond row
    // (a tighter grab).
    const int oy = cy - kOffsetKeyUpPx;
    for (int j = 0; j < keys.offsetMs.size(); ++j) {
        const qint64 ms = keys.offsetMs[j];
        if (shown(ms) && std::abs(pos.x() - xAt(ms)) <= kGrabPx && std::abs(pos.y() - oy) <= 5)
            return {j, keys.offsetGroup.value(j, 0)};
    }
    if (std::abs(pos.y() - cy) <= kGrabPx)
        for (int j = 0; j < keys.ms.size(); ++j)
            if (shown(keys.ms[j]) && std::abs(pos.x() - xAt(keys.ms[j])) <= kGrabPx)
                return {j, 0};
    return {};
}

bool Selection::fits(const Keys &now) const
{
    if (now.ms != clipKeys)
        return false;
    if (offsetGroup <= 0)
        return true;
    // A picked offset key goes when its key does (a delete, an undo).
    const int i = now.offsetMs.indexOf(keys.value(0));
    return i >= 0 && now.offsetGroup.value(i, 0) == offsetGroup;
}

int Selection::wholeGroup(const Keys &now) const
{
    if (!any() || overlay || offsetGroup > 0)
        return 0;
    const int at = now.ms.indexOf(keys.first());
    const int g = at >= 0 ? now.group.value(at, 0) : 0;
    if (g <= 0)
        return 0;
    int inGroup = 0;
    for (int j = 0; j < now.ms.size(); ++j) {
        if (now.group.value(j, 0) != g)
            continue;
        ++inGroup;
        if (!keys.contains(now.ms[j]))
            return 0;
    }
    return inGroup == keys.size() ? g : 0;
}

Selection Selection::ofOffsetKey(int clipId, const Keys &keys, int index)
{
    Selection s;
    s.clipId = clipId;
    s.clipKeys = keys.ms;
    s.offsetGroup = keys.offsetGroup.value(index, 0);
    s.keys = {keys.offsetMs.value(index)};
    return s;
}

Selection Selection::clickedInGroup(int id, const Keys &now, int index) const
{
    const int g = now.group.value(index, 0);
    QVector<qint64> all;
    for (int j = 0; j < now.ms.size(); ++j)
        if (now.group.value(j, 0) == g)
            all.push_back(now.ms[j]);
    std::sort(all.begin(), all.end());
    Selection s;
    s.clipId = id;
    s.clipKeys = now.ms;
    if (clipId == id && !overlay && all.size() > 1 && keys == all) {
        s.keys = {now.ms[index]}; // just this key, on its own
        return s;
    }
    s.keys = all;
    if (all.size() > 1)
        s.spans.push_back({all.first(), all.last()});
    return s;
}

Selection Selection::swept(const Selection &base, int clipId, const QVector<qint64> &clipKeys,
                           const QVector<qint64> &caught, Span span, bool flip)
{
    // (Offset keys and the clip's own aren't selected together.)
    Selection s = base.offsetGroup > 0 ? Selection() : base;
    s.clipId = clipId;
    s.clipKeys = clipKeys;
    if (flip)
        s.spans = flipSpans(s.spans, span);
    else
        s.spans.push_back(span);
    for (const qint64 ms : caught) {
        if (!s.keys.contains(ms))
            s.keys.push_back(ms);
        else if (flip)
            s.keys.removeOne(ms);
    }
    std::sort(s.keys.begin(), s.keys.end());
    return s;
}

void paintLane(QPainter &p, const QRect &lane, const Selection *selection, const XAt &xAt)
{
    if (lane.width() <= 0)
        return;
    const theme::Colors &tc = theme::colors();
    p.fillRect(lane, tc.shade);
    p.setPen(tc.shade);
    p.drawLine(lane.left(), lane.top() - 1, lane.right(), lane.top() - 1);
    if (!selection)
        return;
    QColor tint = tc.accent;
    tint.setAlpha(70);
    for (const auto &[from, to] : selection->spans) {
        const int x0 = std::max(lane.left(), xAt(from));
        const int x1 = std::min(lane.right(), xAt(to));
        if (x1 >= x0)
            p.fillRect(QRect(x0, lane.top(), x1 - x0 + 1, lane.height()), tint);
    }
}

void paintKeys(QPainter &p, const QVector<qint64> &keys, const Selection *selection, int hovered,
               int cy, const XAt &xAt, const Shown &shown)
{
    const theme::Colors &tc = theme::colors();
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    for (int j = 0; j < keys.size(); ++j) {
        if (!shown(keys[j]))
            continue;
        const bool hov = j == hovered;
        const bool sel = selection && selection->keys.contains(keys[j]);
        p.setBrush(hov || sel ? tc.accent : tc.text);
        drawDiamond(p, xAt(keys[j]), cy, hov ? 5 : sel ? 4 : 3);
    }
    p.restore();
}

void paintGroups(QPainter &p, const Keys &keys, const Selection *selection, const Hit &hover,
                 int cy, const QRect &bounds, const XAt &xAt, const Shown &shown)
{
    const theme::Colors &tc = theme::colors();
    QMap<int, std::pair<int, int>> boxes; // group -> leftmost, rightmost x
    for (int j = 0; j < keys.ms.size(); ++j) {
        const int g = keys.group.value(j, 0);
        if (g <= 0 || !shown(keys.ms[j]))
            continue;
        const int x = xAt(keys.ms[j]);
        const auto it = boxes.find(g);
        if (it == boxes.end()) {
            boxes.insert(g, {x, x});
        } else {
            it->first = std::min(it->first, x);
            it->second = std::max(it->second, x);
        }
    }
    if (boxes.isEmpty())
        return;
    const int picked = selection ? selection->wholeGroup(keys) : 0;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(Qt::NoBrush);
    for (auto it = boxes.cbegin(); it != boxes.cend(); ++it) {
        const QRect box =
            QRect(it->first - 6, cy - 7, it->second - it->first + 13, 15).intersected(bounds);
        if (box.width() <= 0 || box.height() <= 0)
            continue;
        p.setPen(QPen(it.key() == picked ? tc.accent : tc.waveform, 1));
        p.drawRoundedRect(QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
    }
    for (int j = 0; j < keys.offsetMs.size(); ++j) {
        const int g = keys.offsetGroup.value(j, 0);
        const qint64 ms = keys.offsetMs[j];
        if (g <= 0 || !boxes.contains(g) || !shown(ms))
            continue;
        const bool sel = selection && selection->offsetGroup == g && selection->keys.contains(ms);
        const bool hov = hover.group == g && hover.index == j;
        p.setBrush(hov || sel ? tc.accent : tc.shade);
        p.setPen(QPen(g == picked ? tc.accent : tc.waveform, 1));
        drawDiamond(p, xAt(ms), cy - kOffsetKeyUpPx, hov ? 4 : sel ? 3 : 2);
    }
    p.restore();
}

void addMenuActions(QMenu &menu, const MenuState &state, Act *picked)
{
    const auto tr = [](const char *text) { return QCoreApplication::translate("KeyLane", text); };
    const auto add = [&](const QString &text, const char *name, Act act) {
        QAction *a = menu.addAction(text);
        a->setObjectName(QLatin1String(name));
        a->setEnabled(state.enabled);
        QObject::connect(a, &QAction::triggered, &menu, [picked, act] { *picked = act; });
        return a;
    };
    const Selection *sel = state.selection && state.selection->any() ? state.selection : nullptr;
    const bool keysHere = sel && sel->offsetGroup == 0;
    const qsizetype before = menu.actions().size();
    // The selected keys come first, unless the click is on a diamond outside
    // the selection: then Copy keyframe leads. Then a copied block, which
    // pastes at the playhead.
    const bool inSelection = keysHere && sel->keys.contains(state.keyMs);
    const auto addCopyKey = [&] { add(tr("Copy keyframe"), "keyframeCopyAction", Act::CopyKey); };
    if (state.keyMs >= 0 && !inSelection)
        addCopyKey();
    if (keysHere)
        add(tr("Copy keyframes (%1)").arg(sel->keys.size()), "keysCopyAction", Act::CopySelected);
    if (state.pasteCount > 0)
        add(tr("Paste keyframes (%1)").arg(state.pasteCount), "keysPasteAction", Act::Paste);
    if (sel && !keysHere) {
        add(tr("Delete offset keyframe"), "offsetKeyDeleteAction", Act::DeleteSelected);
    } else if (keysHere) {
        add(tr("Delete keyframes (%1)").arg(sel->keys.size()), "keysDeleteAction",
            Act::DeleteSelected);
        if (state.wholeGroup > 0) {
            QAction *a = add(tr("Ungroup keyframes"), "keysUngroupAction", Act::Ungroup);
            a->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_G));
            a->setToolTip(tr("Leave the keys as they look: the group's offset and zoom go into "
                             "each of them"));
        } else {
            QAction *a = add(tr("Group keyframes (%1)").arg(sel->keys.size()), "keysGroupAction",
                             Act::Group);
            a->setShortcut(QKeySequence(Qt::Key_G));
            a->setToolTip(tr("Offset and zoom these keys together, as one group"));
        }
    }
    if (inSelection)
        addCopyKey();
    if (menu.actions().size() > before)
        menu.addSeparator();
}

} // namespace keylane
