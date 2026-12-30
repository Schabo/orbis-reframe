#pragma once

#include <QMenu>
#include <QPainter>
#include <QPoint>
#include <QRect>
#include <QVector>

#include <functional>
#include <utility>

// A clip's keyframe lane: which of its keys are selected, what a click or a
// sweep selects, how the keys and their groups are drawn, and what the menu
// offers for them. The timeline's clips and clip mode's strip share it, so
// keyframes are selected and grouped the same way in both. Times are the
// clip's source ms.
namespace keylane {

// A group's offset key diamonds sit on the group's box's top edge, this far
// above the view key diamonds' row.
constexpr int kOffsetKeyUpPx = 7;

// The keys a lane shows.
struct Keys {
    QVector<qint64> ms;
    QVector<int> group; // per key: its keyframe group's id (0 = none)
    // The groups' offset keys (OffsetKey), and each one's group.
    QVector<qint64> offsetMs;
    QVector<int> offsetGroup;
};

// Where a source time is drawn, and whether a key there is shown at all.
using XAt = std::function<int(qint64)>;
using Shown = std::function<bool(qint64)>;

// A key under the pointer: an index into Keys::ms, or with `group` set into
// Keys::offsetMs. None: index < 0.
struct Hit {
    int index = -1;
    int group = 0;
};
// The key at `pos` in a lane whose diamonds are at `cy`, forgiven a few px.
Hit hitAt(const QPoint &pos, const Keys &keys, int cy, const XAt &xAt, const Shown &shown);

// Keys selected in a clip's lane. View state, dropped when the clip's keys
// change.
struct Selection {
    int clipId = 0;
    bool overlay = false; // an overlay clip's look keys
    int offsetGroup = 0;  // > 0: `keys` are this group's offset key times
    QVector<qint64> keys; // sorted
    // The stretches swept to select them, tinted in the lane.
    QVector<std::pair<qint64, qint64>> spans;
    QVector<qint64> clipKeys; // the clip's keys when they were selected

    bool any() const { return !keys.isEmpty(); }
    // The clip's keys, now `now`, are still the ones it was made on.
    bool fits(const Keys &now) const;
    // The keyframe group it picks out: every key of one group, and nothing
    // else. 0 when it isn't one group.
    int wholeGroup(const Keys &now) const;

    // One offset key, alone.
    static Selection ofOffsetKey(int clipId, const Keys &keys, int index);
    // After a click on the grouped key `index`: its whole group -- the offset
    // then moves all of them together -- or, with that group selected
    // already, the key alone.
    Selection clickedInGroup(int clipId, const Keys &keys, int index) const;
    // `base` with a sweep over `span` that caught the keys `caught`: they're
    // added, or with `flip` those selected already are taken out. Worked out
    // from the press's selection on every move, so a key the sweep leaves
    // again is as it was.
    static Selection swept(const Selection &base, int clipId, const QVector<qint64> &clipKeys,
                           const QVector<qint64> &caught, std::pair<qint64, qint64> span,
                           bool flip);
};

// The lane itself: the clip's colour shaded under a thin line; with
// `selection`, the stretches swept tinted.
void paintLane(QPainter &p, const QRect &lane, const Selection *selection, const XAt &xAt);
// The key diamonds, at `cy`: the hovered one reads as clickable, the selected
// ones are in the accent colour.
void paintKeys(QPainter &p, const QVector<qint64> &keys, const Selection *selection, int hovered,
               int cy, const XAt &xAt, const Shown &shown);
// A box around each group's diamonds, inside `bounds`, in the accent colour
// when the whole group is selected (the offset then acts on it), with the
// group's offset keys as small diamonds on its top edge.
void paintGroups(QPainter &p, const Keys &keys, const Selection *selection, const Hit &hover,
                 int cy, const QRect &bounds, const XAt &xAt, const Shown &shown);

// What the clip menu does with the keys.
enum class Act {
    None,
    CopyKey, // the one right-clicked
    CopySelected,
    Paste, // at the playhead
    DeleteSelected,
    Group,
    Ungroup
};
struct MenuState {
    const Selection *selection = nullptr; // null: none in this clip
    int wholeGroup = 0;                   // Selection::wholeGroup
    qint64 keyMs = -1;                    // the key right-clicked, -1 = none
    int pasteCount = 0;                   // keys copied that can go in here
    bool enabled = true;                  // off with several clips selected
};
// The menu's entries for them, first in it, and a separator. `*picked` is the
// one chosen, once the menu has closed.
void addMenuActions(QMenu &menu, const MenuState &state, Act *picked);

} // namespace keylane
