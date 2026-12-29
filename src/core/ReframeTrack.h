#pragma once

#include "KeyTrack.h"       // keytrack::Ease
#include "OffsetTrack.h"    // OffsetTrack, GroupOffset, OffsetKey
#include "ViewProjection.h" // view::Pose

#include <QList>
#include <QMap>

#include <cstdint>

// The authored pan/tilt/zoom path for a clip: a time-ordered set of camera
// pose keyframes that the viewport follows during playback and scrubbing.
// The key search / insert / remove and the easing between keys are keytrack::
// (KeyTrack.h), shared with InsetKeyTrack; the interpolation is this class's
// own.
//
// Pure value type (no QObject) so it's trivially testable and
// serialisable. Each ClipItem holds one; Timeline wraps every mutation in a
// signal.
//
// A keyframe's pose is a view's (view::Pose). yaw and roll are unbounded
// radians (the reprojection wraps them via cos/sin), so interpolation takes
// the shortest angular path across the +/-pi seam, and pitch over a pole. The
// field of view goes straight from one value to the other. Between
// two Auto keys the distortion stays Auto, following the blended field of
// view (a zoom out turns into the wide look by itself); otherwise the two
// keys' distortions blend, an Auto key's being the one it shows. Natural
// (the Panini amount) goes straight too. A Smooth move's curve is each
// field's own, and none swings past a key.

using ReframePose = view::Pose;

struct ReframeKey {
    qint64 timeMs = 0;
    ReframePose pose;
    keytrack::Ease ease = keytrack::Ease::Linear; // the move to the next key
    int group = 0;                                // 0 = in no group

    bool operator==(const ReframeKey &) const = default;
};

// A keyframe group's offset, applied on top of the group's keys when the
// track is sampled (never baked into the keys): a rotation in the view's own
// frame and a zoom on its field of view, so one field moves the whole group
// and zeroing it returns the group to its keys. The offset layer itself is
// OffsetTrack (OffsetTrack.h), owned per group here.
//
// `pose` with the offset `o` on top: the offset turns about the view's own
// axes (the key's orientation, then the offset -- so a Group yaw moves the
// picture across the frame the same way whichever way the camera is pointed)
// and scales the field of view. withoutGroupOffset is its inverse: the key
// pose behind a view shown with `o`.
ReframePose withGroupOffset(const ReframePose &pose, const GroupOffset &o);
ReframePose withoutGroupOffset(const ReframePose &pose, const GroupOffset &o);
// The view-frame offset that turns `from` into `to` (its pitch within the
// poles): what withGroupOffset(withGroupOffset(from, o)) is the inverse of.
GroupOffset groupOffsetBetween(const ReframePose &from, const ReframePose &to);

class ReframeTrack {
public:
    bool operator==(const ReframeTrack &) const = default;

    bool isEmpty() const { return m_keys.isEmpty(); }
    int count() const { return static_cast<int>(m_keys.size()); }
    const QList<ReframeKey> &keys() const { return m_keys; }
    QList<qint64> keyTimes() const;

    // Insert a key at timeMs, or overwrite the pose of an existing key whose
    // time is within snapMs of timeMs (so re-authoring at "the same" playhead
    // frame updates rather than piles up near-duplicates). An overwritten key
    // keeps its ease; a new one gets keytrack::kNewKeyEase.
    void upsert(qint64 timeMs, const ReframePose &pose, qint64 snapMs);

    // Put `pose` and `ease` at timeMs, replacing the key within snapMs (which
    // keeps its time): a keyframe copied from another moment or clip.
    void setKey(qint64 timeMs, const ReframePose &pose, keytrack::Ease ease, qint64 snapMs);

    // Ease of the move from the key at timeMs (within snapMs, else the last
    // one before) to the next. True if it changed (keytrack::setEase).
    bool setEase(qint64 timeMs, qint64 snapMs, keytrack::Ease ease);
    // Ease of the keys at exactly these times. True if any changed.
    bool setEases(const QList<qint64> &timesMs, keytrack::Ease ease);

    // Remove the key nearest timeMs if one is within snapMs. Returns true if a
    // key was removed.
    bool removeNear(qint64 timeMs, qint64 snapMs);

    // Remove the keys at exactly these times. True if any was removed.
    bool removeTimes(const QList<qint64> &timesMs);

    // Remove the keys outside [fromMs, toMs]; keys on either end stay. True
    // if any was removed.
    bool removeOutside(qint64 fromMs, qint64 toMs);

    void clear()
    {
        m_keys.clear();
        m_groups.clear();
    }

    // The group id that puts replaceSpan()'s new keys in a fresh group of
    // their own, with its one identity offset key at the group's first key.
    static constexpr int kNewGroup = -1;
    // Drop every key in [fromMs, toMs] and put `keys` there instead (a tracked
    // path replacing that span). Keys outside the span are clamped into it;
    // keys sharing a time keep the last. Keys outside the span stay. `group`
    // is the group the new keys go into: 0 leaves them ungrouped, an existing
    // group id puts them there -- its offset keys stay, so a re-track inside a
    // group keeps the framing -- and kNewGroup makes a fresh one. Returns the
    // group the keys ended in (0 when ungrouped).
    int replaceSpan(qint64 fromMs, qint64 toMs, const QList<ReframeKey> &keys, int group = 0);

    // The group the view at timeMs is inside of: the group of the key at or
    // before timeMs (the first key's, before the first), or 0 when that key
    // is in no group.
    int groupAt(qint64 timeMs) const;
    // Whether timeMs is within the group's keys, its first to its last: where
    // an offset keyframe of the group goes.
    bool groupCovers(int group, qint64 timeMs) const;

    // Keyframe groups. A key is in at most one group; group 0 is none. The
    // group ids number from 1 within the track; a group with no keys left is
    // forgotten (with its offset keys) by whatever removes the keys.
    int newGroup() const; // an id no key and no offset in this track uses
    // Put the keys at exactly these times into the group `group` (0 takes
    // them out). True if any changed.
    bool setKeysGroup(const QList<qint64> &timesMs, int group);
    // Fold the group's offset (at each key's time) into its keys and ungroup
    // them, so the keys look as they did at their own moments.
    bool ungroup(int group);
    // The group's offset at timeMs: its offset keys bracketing the time, eased
    // like view keys and held before the first and after the last. Zero when
    // it has none.
    GroupOffset groupOffsetAt(int group, qint64 timeMs) const;
    // The group's offset keys, sorted by time; empty when it has none.
    const QList<OffsetKey> &groupOffsetKeys(int group) const;
    // Put `offset` into the group's offset track at timeMs, replacing the key
    // within snapMs (which keeps its time and ease); a new key gets
    // keytrack::kNewKeyEase. True if it changed.
    bool setGroupOffset(int group, qint64 timeMs, const GroupOffset &offset, qint64 snapMs);
    // Remove the group's offset key nearest timeMs if one is within snapMs.
    bool removeGroupOffsetKeyNear(int group, qint64 timeMs, qint64 snapMs);
    // Ease of the move from the group's offset key at timeMs (within snapMs,
    // else the last one before) to the next. True if it changed.
    bool setGroupOffsetEase(int group, qint64 timeMs, qint64 snapMs, keytrack::Ease ease);
    // Put the group's offset keys as given (loading a project): sorted by
    // time, no snapping, a repeated time keeps the last, an empty list clears
    // them.
    void setGroupOffsetKeys(int group, const QList<OffsetKey> &keys);
    // The group ids that have keys or an offset, ascending.
    QList<int> groupIds() const;

    // A key's pose as it shows: its own pose with its group's offset at the
    // key's time applied.
    ReframePose effectivePose(const ReframeKey &key) const;

    // Pose at timeMs: the first key's pose at or before the first key, the last
    // key's pose at or after the last, otherwise interpolated between the two
    // bracketing keys, eased by the earlier one's ease. A key's group offset
    // at timeMs is applied to the key wherever it applies -- a hold, two keys
    // of one group, or a group key at an edge, where its share blends toward
    // the other key -- so an offset keyframe at the playhead always shows.
    // Returns a default pose if the track is empty (callers are expected to
    // check isEmpty() and free-look instead).
    ReframePose sample(qint64 timeMs) const;
    // sample() with group `group`'s offset at timeMs replaced by `offset`: the
    // preview of a group offset edit not yet keyed (group 0 = sample()).
    ReframePose sampleWithGroupOffset(qint64 timeMs, int group, const GroupOffset &offset) const;
    // The offset group `group` shows in `view` at timeMs: the inverse of what
    // sample() applies there, so keying it shows `view`. False outside the
    // group's own keys (groupCovers), where its offset would be only a share
    // of a blend, and where no offset keyframe goes.
    bool offsetForView(qint64 timeMs, int group, const ReframePose &view,
                       GroupOffset *offset) const;

private:
    keytrack::Bracket<ReframeKey> bracketAt(qint64 timeMs) const;
    // The pose between two keys of one group, without the group's offset;
    // `offset` is what the group shows at timeMs.
    ReframePose insideGroup(const keytrack::Bracket<ReframeKey> &b, qint64 timeMs,
                            const GroupOffset &offset) const;
    void pruneGroups(); // forget the offset keys of groups with no view keys left

    QList<ReframeKey> m_keys;        // sorted by timeMs, unique times
    QMap<int, OffsetTrack> m_groups; // by group id: its offset layer
};
