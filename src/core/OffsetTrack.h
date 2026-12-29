#pragma once

#include "KeyTrack.h" // keytrack::Ease

#include <QList>

#include <cstdint>

// An offset layer: a small keyframe track of a view's offset -- yaw, pitch
// and roll in the view's own frame, and a zoom on the field of view -- that
// sits on top of a stretch of a clip's keyframes. A keyframe group owns one
// (ReframeTrack); a 360 transition will own one too.
//
// A track has no notion of where its keys apply: the owner decides that and
// asks for the offset at a time (at()). One key holds its offset throughout,
// none is no offset, more make a move eased like view keys.
struct GroupOffset {
    float yaw = 0.0f;
    float pitch = 0.0f;
    float roll = 0.0f;
    float zoom = 1.0f; // the field of view is multiplied by this (1 = as keyed)

    bool isIdentity() const { return yaw == 0.0f && pitch == 0.0f && roll == 0.0f && zoom == 1.0f; }
    bool operator==(const GroupOffset &) const = default;
};

// A keyframe of an offset layer: the offset at one moment, with its own ease
// on the move to the next key (keytrack::Ease).
struct OffsetKey {
    qint64 timeMs = 0;
    GroupOffset offset;
    keytrack::Ease ease = keytrack::Ease::Linear; // the move to the next offset key

    bool operator==(const OffsetKey &) const = default;
};

class OffsetTrack {
public:
    bool operator==(const OffsetTrack &) const = default;

    bool isEmpty() const { return m_keys.isEmpty(); }
    const QList<OffsetKey> &keys() const { return m_keys; }

    // The offset at timeMs: held before the first key and after the last,
    // eased (by the earlier key's ease) between two. No keys: no offset.
    GroupOffset at(qint64 timeMs) const;

    // Put `offset` at timeMs, replacing the key within snapMs (which keeps
    // its time and ease); a new key gets keytrack::kNewKeyEase. Offsets are
    // clamped to their valid ranges (the zoom). True if anything changed.
    bool set(qint64 timeMs, const GroupOffset &offset, qint64 snapMs);
    // Remove the key nearest timeMs if one is within snapMs.
    bool removeNear(qint64 timeMs, qint64 snapMs);
    // Ease of the move from the key at timeMs (within snapMs, else the last
    // one before) to the next (keytrack::setEase). True if it changed.
    bool setEase(qint64 timeMs, qint64 snapMs, keytrack::Ease ease);
    // Put the keys as given (loading a project): sorted by time, no snapping,
    // a repeated time keeps the last, an empty list clears them.
    void setKeys(const QList<OffsetKey> &keys);
    void clear() { m_keys.clear(); }

private:
    QList<OffsetKey> m_keys; // sorted by timeMs, unique times
};
