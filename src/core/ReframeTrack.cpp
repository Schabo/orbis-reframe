#include "ReframeTrack.h"

#include "KeyTrack.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kTwoPi = 2.0f * kPi;

float lerp(float a, float b, float t) { return a + (b - a) * t; }

// Shortest-arc interpolation: step along the signed angular difference wrapped
// into (-pi, pi], so a path crossing the equirect seam (or, in pitch, a pole)
// takes the short way.
float lerpAngle(float a, float b, float t)
{
    float d = std::fmod(b - a, kTwoPi);
    if (d < -kPi)
        d += kTwoPi;
    else if (d > kPi)
        d -= kTwoPi;
    return a + d * t;
}

} // namespace

namespace {

// `a` narrowed into (-pi, pi]: the turn the short way round.
float wrapPi(float a)
{
    a = std::fmod(a + kPi, kTwoPi);
    if (a < 0.0f)
        a += kTwoPi;
    return a - kPi;
}

// A pose's rotation, view to world, is Ry(yaw) Rx(pitch) Rz(roll) -- the
// order the projection undoes in reverse (view_projection.glsl).
struct Mat3 {
    float m[3][3];
};

Mat3 rotation(float yaw, float pitch, float roll)
{
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const float cr = std::cos(roll), sr = std::sin(roll);
    return {{{cy * cr + sy * sp * sr, -cy * sr + sy * sp * cr, sy * cp},
             {cp * sr, cp * cr, -sp},
             {-sy * cr + cy * sp * sr, sy * sr + cy * sp * cr, cy * cp}}};
}

Mat3 mul(const Mat3 &a, const Mat3 &b)
{
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

Mat3 transposed(const Mat3 &a)
{
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[j][i];
    return r;
}

Mat3 poseRotation(float yaw, float pitch, float roll) { return rotation(yaw, pitch, roll); }

// The (yaw, pitch, roll) of a rotation: the solution with the pitch within
// the poles, and the twin turned half round (the same rotation, over the
// other side). At a pole yaw and roll turn about the same axis: the roll is
// pinned to `asRoll` and the yaw takes the rest.
void euler(const Mat3 &r, float asRoll, float out[2][3])
{
    const float cp = std::hypot(r.m[1][0], r.m[1][1]);
    float yaw, pitch, roll;
    if (cp < 1e-5f) {
        pitch = r.m[1][2] < 0.0f ? kPi / 2.0f : -kPi / 2.0f;
        roll = asRoll;
        yaw = pitch > 0.0f ? std::atan2(r.m[0][1], r.m[0][0]) + roll
                           : std::atan2(-r.m[0][1], r.m[0][0]) - roll;
    } else {
        pitch = std::atan2(-r.m[1][2], cp);
        yaw = std::atan2(r.m[0][2], r.m[2][2]);
        roll = std::atan2(r.m[1][0], r.m[1][1]);
    }
    out[0][0] = wrapPi(yaw);
    out[0][1] = pitch;
    out[0][2] = wrapPi(roll);
    out[1][0] = wrapPi(yaw + kPi);
    out[1][1] = wrapPi(kPi - pitch);
    out[1][2] = wrapPi(roll + kPi);
}

// The angles of `r` nearest `pose`'s: a small offset moves a pose's angles a
// little, never flips them half round.
void anglesNear(const Mat3 &r, const ReframePose &pose, ReframePose *out)
{
    float e[2][3];
    euler(r, pose.roll, e);
    const auto dist = [&](int i) {
        return std::abs(wrapPi(e[i][0] - pose.yaw)) + std::abs(wrapPi(e[i][1] - pose.pitch)) +
               std::abs(wrapPi(e[i][2] - pose.roll));
    };
    const int best = dist(1) < dist(0) ? 1 : 0;
    out->yaw = e[best][0];
    out->pitch = e[best][1];
    out->roll = e[best][2];
}

// The pose between two keys: every field the view's, shortest arc for yaw,
// pitch and roll.
ReframePose blend(const ReframePose &from, const ReframePose &to, float t)
{
    ReframePose out;
    out.yaw = lerpAngle(from.yaw, to.yaw, t);
    out.pitch = lerpAngle(from.pitch, to.pitch, t);
    out.roll = lerpAngle(from.roll, to.roll, t);
    out.fov = from.fov + (to.fov - from.fov) * t;
    if (from.distortionIsAuto() && to.distortionIsAuto())
        out.distortion = view::kAutoDistortion;
    else
        out.distortion = lerp(static_cast<float>(view::distortionOf(from)),
                              static_cast<float>(view::distortionOf(to)), t);
    out.panini = lerp(from.panini, to.panini, t);
    out.fisheye = lerp(from.fisheye, to.fisheye, t);
    return out;
}

} // namespace

GroupOffset groupOffsetBetween(const ReframePose &from, const ReframePose &to)
{
    const Mat3 r = mul(transposed(poseRotation(from.yaw, from.pitch, from.roll)),
                       poseRotation(to.yaw, to.pitch, to.roll));
    float e[2][3];
    euler(r, 0.0f, e);
    GroupOffset o;
    o.yaw = e[0][0];
    o.pitch = e[0][1];
    o.roll = e[0][2];
    o.zoom = from.fov > 0.0 ? static_cast<float>(to.fov / from.fov) : 1.0f;
    return o;
}

ReframePose withGroupOffset(const ReframePose &pose, const GroupOffset &o)
{
    ReframePose out = pose;
    if (o.yaw != 0.0f || o.pitch != 0.0f || o.roll != 0.0f) {
        // The offset turns about the view's own axes: the key's orientation,
        // then the offset -- so a Group yaw shifts the picture across the
        // frame the same way whichever way the camera is pointed.
        const Mat3 r =
            mul(poseRotation(pose.yaw, pose.pitch, pose.roll), rotation(o.yaw, o.pitch, o.roll));
        anglesNear(r, pose, &out);
    }
    out.fov = std::clamp(pose.fov * o.zoom, view::kMinFov, view::maxFov(pose));
    return out;
}

ReframePose withoutGroupOffset(const ReframePose &pose, const GroupOffset &o)
{
    ReframePose out = pose;
    if (o.yaw != 0.0f || o.pitch != 0.0f || o.roll != 0.0f) {
        const Mat3 r = mul(poseRotation(pose.yaw, pose.pitch, pose.roll),
                           transposed(rotation(o.yaw, o.pitch, o.roll)));
        anglesNear(r, pose, &out);
    }
    out.fov = std::clamp(pose.fov / o.zoom, view::kMinFov, view::maxFov(pose));
    return out;
}

QList<qint64> ReframeTrack::keyTimes() const
{
    QList<qint64> times;
    times.reserve(m_keys.size());
    for (const ReframeKey &k : m_keys)
        times.append(k.timeMs);
    return times;
}

int ReframeTrack::replaceSpan(qint64 fromMs, qint64 toMs, const QList<ReframeKey> &keys,
                              int intoGroup)
{
    if (toMs < fromMs)
        std::swap(fromMs, toMs);
    m_keys.removeIf([&](const ReframeKey &k) { return k.timeMs >= fromMs && k.timeMs <= toMs; });
    const bool fresh = intoGroup == kNewGroup;
    const int group = fresh ? newGroup() : intoGroup;
    for (ReframeKey k : keys) {
        k.timeMs = std::clamp(k.timeMs, fromMs, toMs);
        if (group != 0)
            k.group = group;
        const auto it = keytrack::lowerBound(m_keys, k.timeMs);
        if (it != m_keys.end() && it->timeMs == k.timeMs) {
            it->pose = k.pose;
            it->group = k.group;
        } else {
            m_keys.insert(it, k);
        }
    }
    pruneGroups();
    // A new group starts with its transform keyframe: an identity offset at
    // its first key, the group's transform applied as it is until more keys
    // are added. A group that was already there keeps its offset keys.
    if (fresh) {
        for (const ReframeKey &k : m_keys)
            if (k.group == group) {
                m_groups[group].setKeys({OffsetKey{k.timeMs, GroupOffset{}}});
                break;
            }
    }
    return group;
}

int ReframeTrack::groupAt(qint64 timeMs) const
{
    // The key at or before timeMs decides; before the first key, the first
    // key's group.
    int before = 0;
    bool have = false;
    for (const ReframeKey &k : m_keys) {
        if (k.timeMs <= timeMs) {
            before = k.group;
            have = true;
        } else if (!have) {
            return k.group;
        }
    }
    return have ? before : 0;
}

// The group a new key at `it`'s place belongs to: the group of the two keys
// around it when they share one -- a group is one unbroken run of keys, and
// a key added inside it joins it -- else 0.
static int groupAround(const QList<ReframeKey> &keys, QList<ReframeKey>::const_iterator it)
{
    if (it == keys.begin() || it == keys.end())
        return 0;
    const auto prev = std::prev(it);
    return prev->group > 0 && prev->group == it->group ? it->group : 0;
}

void ReframeTrack::upsert(qint64 timeMs, const ReframePose &pose, qint64 snapMs)
{
    const int near = keytrack::indexNear(m_keys, timeMs, snapMs);
    if (near >= 0) {
        // The pose is the view as it shows; the key keeps its own pose under
        // its group's offset at its own time, and keeps its group, time and ease.
        ReframeKey &k = m_keys[near];
        k.pose = withoutGroupOffset(pose, groupOffsetAt(k.group, k.timeMs));
        return;
    }
    const auto it = keytrack::lowerBound(m_keys, timeMs);
    const int group = groupAround(m_keys, it);
    const ReframePose stored =
        group > 0 ? withoutGroupOffset(pose, groupOffsetAt(group, timeMs)) : pose;
    m_keys.insert(it, ReframeKey{timeMs, stored, keytrack::Ease::Linear, group});
}

void ReframeTrack::setKey(qint64 timeMs, const ReframePose &pose, keytrack::Ease ease,
                          qint64 snapMs)
{
    const int near = keytrack::indexNear(m_keys, timeMs, snapMs);
    if (near >= 0) {
        // A pasted key keeps the group it lands in, and stores the view under
        // the group's offset, as any key of the group does.
        ReframeKey &k = m_keys[near];
        k.pose = k.group > 0 ? withoutGroupOffset(pose, groupOffsetAt(k.group, k.timeMs)) : pose;
        k.ease = ease;
        return;
    }
    const auto it = keytrack::lowerBound(m_keys, timeMs);
    const int group = groupAround(m_keys, it);
    const ReframePose stored =
        group > 0 ? withoutGroupOffset(pose, groupOffsetAt(group, timeMs)) : pose;
    m_keys.insert(it, ReframeKey{timeMs, stored, ease, group});
}

int ReframeTrack::newGroup() const
{
    int max = 0;
    for (const ReframeKey &k : m_keys)
        max = std::max(max, k.group);
    if (!m_groups.isEmpty())
        max = std::max(max, m_groups.lastKey());
    return max + 1;
}

bool ReframeTrack::setKeysGroup(const QList<qint64> &timesMs, int group)
{
    bool changed = false;
    for (ReframeKey &k : m_keys) {
        if (timesMs.contains(k.timeMs) && k.group != group) {
            k.group = group;
            changed = true;
        }
    }
    if (changed)
        pruneGroups();
    return changed;
}

bool ReframeTrack::ungroup(int group)
{
    if (group <= 0)
        return false;
    const OffsetTrack offset = m_groups.take(group);
    bool changed = !offset.isEmpty();
    for (ReframeKey &k : m_keys) {
        if (k.group != group)
            continue;
        // Fold the offset at the key's own time in, so the keys keep the
        // views they had at their moments (a move between them may change).
        k.pose = withGroupOffset(k.pose, offset.at(k.timeMs));
        k.group = 0;
        changed = true;
    }
    return changed;
}

GroupOffset ReframeTrack::groupOffsetAt(int group, qint64 timeMs) const
{
    const auto it = m_groups.constFind(group);
    return it == m_groups.cend() ? GroupOffset{} : it->at(timeMs);
}

const QList<OffsetKey> &ReframeTrack::groupOffsetKeys(int group) const
{
    static const QList<OffsetKey> none;
    const auto it = m_groups.constFind(group);
    return it == m_groups.cend() ? none : it->keys();
}

bool ReframeTrack::setGroupOffset(int group, qint64 timeMs, const GroupOffset &offset,
                                  qint64 snapMs)
{
    if (group <= 0)
        return false;
    OffsetTrack track = m_groups.value(group);
    if (!track.set(timeMs, offset, snapMs))
        return false;
    m_groups[group] = track;
    return true;
}

bool ReframeTrack::removeGroupOffsetKeyNear(int group, qint64 timeMs, qint64 snapMs)
{
    const auto it = m_groups.find(group);
    if (it == m_groups.end() || !it->removeNear(timeMs, snapMs))
        return false;
    if (it->isEmpty())
        m_groups.erase(it);
    return true;
}

bool ReframeTrack::setGroupOffsetEase(int group, qint64 timeMs, qint64 snapMs, keytrack::Ease ease)
{
    const auto it = m_groups.find(group);
    return it != m_groups.end() && it->setEase(timeMs, snapMs, ease);
}

void ReframeTrack::setGroupOffsetKeys(int group, const QList<OffsetKey> &keys)
{
    if (group <= 0)
        return;
    OffsetTrack track;
    track.setKeys(keys);
    if (track.isEmpty())
        m_groups.remove(group);
    else
        m_groups[group] = track;
}

QList<int> ReframeTrack::groupIds() const
{
    QList<int> ids;
    for (const ReframeKey &k : m_keys)
        if (k.group > 0 && !ids.contains(k.group))
            ids.append(k.group);
    for (auto it = m_groups.cbegin(); it != m_groups.cend(); ++it)
        if (!ids.contains(it.key()))
            ids.append(it.key());
    std::sort(ids.begin(), ids.end());
    return ids;
}

ReframePose ReframeTrack::effectivePose(const ReframeKey &key) const
{
    return key.group > 0 ? withGroupOffset(key.pose, groupOffsetAt(key.group, key.timeMs))
                         : key.pose;
}

void ReframeTrack::pruneGroups()
{
    QList<int> live;
    for (const ReframeKey &k : m_keys)
        if (k.group > 0 && !live.contains(k.group))
            live.append(k.group);
    for (auto it = m_groups.begin(); it != m_groups.end();) {
        if (live.contains(it.key()))
            ++it;
        else
            it = m_groups.erase(it);
    }
}

bool ReframeTrack::setEase(qint64 timeMs, qint64 snapMs, keytrack::Ease ease)
{
    return keytrack::setEase(m_keys, timeMs, snapMs, ease);
}

bool ReframeTrack::removeNear(qint64 timeMs, qint64 snapMs)
{
    const bool removed = keytrack::removeNear(m_keys, timeMs, snapMs);
    if (removed)
        pruneGroups();
    return removed;
}

bool ReframeTrack::removeTimes(const QList<qint64> &timesMs)
{
    const bool removed = keytrack::removeTimes(m_keys, timesMs);
    if (removed)
        pruneGroups();
    return removed;
}

bool ReframeTrack::removeOutside(qint64 fromMs, qint64 toMs)
{
    const bool removed = keytrack::removeOutside(m_keys, fromMs, toMs);
    if (removed)
        pruneGroups();
    return removed;
}

ReframePose ReframeTrack::sample(qint64 timeMs) const
{
    return sampleWithGroupOffset(timeMs, 0, {});
}

ReframePose ReframeTrack::sampleWithGroupOffset(qint64 timeMs, int group,
                                                const GroupOffset &overrideOffset) const
{
    const int overrideGroup = group;
    // Group `group`'s offset at any time: the override when one is given (a
    // preview), else from its offset keys.
    const auto offsetOf = [&](int g, qint64 at) {
        return overrideGroup == g && g > 0 ? overrideOffset : groupOffsetAt(g, at);
    };
    // A key's pose with its group's offset at the playhead: the offset moves
    // a key wherever it has a share of the view -- a hold, a move between two
    // keys of one group, or one end of a move at an edge.
    const auto atPlayhead = [&](const ReframeKey &k) {
        return k.group > 0 ? withGroupOffset(k.pose, offsetOf(k.group, timeMs)) : k.pose;
    };
    const auto [lo, hi, t] =
        keytrack::bracket(m_keys, timeMs, [&](const ReframeKey &a, const ReframeKey &b) {
            return effectivePose(a) == effectivePose(b);
        });
    if (!lo)
        return {};
    if (lo == hi)
        return atPlayhead(*lo);
    if (lo->group > 0 && lo->group == hi->group)
        return withGroupOffset(blend(lo->pose, hi->pose, t), offsetOf(lo->group, timeMs));
    // An edge, or a move between two groups: each end shows its own group's
    // offset at the playhead, and the two blend -- the group's share fades
    // out across the edge.
    return blend(atPlayhead(*lo), atPlayhead(*hi), t);
}

bool ReframeTrack::groupCovers(int group, qint64 timeMs) const
{
    if (group <= 0)
        return false;
    qint64 first = 0, last = 0;
    bool have = false;
    for (const ReframeKey &k : m_keys) {
        if (k.group != group)
            continue;
        if (!have) {
            first = k.timeMs;
            have = true;
        }
        last = k.timeMs;
    }
    return have && timeMs >= first && timeMs <= last;
}

bool ReframeTrack::offsetForView(qint64 timeMs, int group, const ReframePose &view,
                                 GroupOffset *offset) const
{
    // Only within the group's own keys: at an edge of its span the group's
    // offset is a share of the blend, and the offset that shows `view` there
    // is a huge one -- not a keyframe to set (the caller says so).
    if (!groupCovers(group, timeMs))
        return false;
    const auto [lo, hi, t] =
        keytrack::bracket(m_keys, timeMs, [&](const ReframeKey &a, const ReframeKey &b) {
            return effectivePose(a) == effectivePose(b);
        });
    if (!lo)
        return false;
    if (lo == hi) {
        if (lo->group != group)
            return false;
        *offset = groupOffsetBetween(lo->pose, view);
        return true;
    }
    if (lo->group == group && hi->group == group) {
        *offset = groupOffsetBetween(blend(lo->pose, hi->pose, t), view);
        return true;
    }
    // The group's last key itself, with a plain key after it: the view there
    // is that key's moved pose alone. Any other mix (a gap in an old file's
    // group) is no place to key an offset.
    const bool loIn = lo->group == group, hiIn = hi->group == group;
    if (loIn == hiIn)
        return false;
    const float w = loIn ? 1.0f - t : t;
    if (w < 1.0f - 1e-6f)
        return false;
    *offset = groupOffsetBetween((loIn ? *lo : *hi).pose, view);
    return true;
}
