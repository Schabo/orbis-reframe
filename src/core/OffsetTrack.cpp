#include "OffsetTrack.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kTwoPi = 2.0f * kPi;

// The turn from `a` to `b` the short way: the signed difference wrapped into
// (-pi, pi], so one crossing the +/-pi seam doesn't go round the other way.
float turn(float a, float b)
{
    float d = std::fmod(b - a, kTwoPi);
    if (d < -kPi)
        d += kTwoPi;
    else if (d > kPi)
        d -= kTwoPi;
    return d;
}

// The zoom is a factor on the field of view; the effective field of view is
// clamped to the view's own range anyway, so the factor only needs to keep
// clear of zero and the absurd.
constexpr float kMinZoom = 0.05f;
constexpr float kMaxZoom = 20.0f;

// The offset with its fields in range; false when a rotation is not a number.
bool clamped(const GroupOffset &in, GroupOffset *out)
{
    if (!std::isfinite(in.yaw) || !std::isfinite(in.pitch) || !std::isfinite(in.roll))
        return false;
    *out = in;
    out->zoom = std::clamp(in.zoom, kMinZoom, kMaxZoom);
    return true;
}

} // namespace

GroupOffset OffsetTrack::at(qint64 timeMs) const
{
    const auto b = keytrack::bracket(m_keys, timeMs, [](const OffsetKey &a, const OffsetKey &b) {
        return a.offset == b.offset;
    });
    if (!b.lo)
        return {};
    if (b.lo == b.hi)
        return b.lo->offset;
    // Every angle of an offset goes round like the view's own: a pitch over
    // the top takes the short way back.
    const auto angle = [&](float GroupOffset::*f) {
        const float from = b.lo->offset.*f, to = b.hi->offset.*f;
        return from + b.move.along(turn(from, to), turn(b.before->offset.*f, from),
                                   turn(to, b.after->offset.*f));
    };
    const float from = b.lo->offset.zoom, to = b.hi->offset.zoom;
    GroupOffset out;
    out.yaw = angle(&GroupOffset::yaw);
    out.pitch = angle(&GroupOffset::pitch);
    out.roll = angle(&GroupOffset::roll);
    out.zoom =
        from + b.move.along(to - from, from - b.before->offset.zoom, b.after->offset.zoom - to);
    return out;
}

bool OffsetTrack::set(qint64 timeMs, const GroupOffset &offset, qint64 snapMs)
{
    GroupOffset o;
    if (!clamped(offset, &o))
        return false;
    const int near = keytrack::indexNear(m_keys, timeMs, snapMs);
    if (near >= 0) {
        if (m_keys[near].offset == o)
            return false;
        m_keys[near].offset = o;
        return true;
    }
    m_keys.insert(keytrack::lowerBound(m_keys, timeMs),
                  OffsetKey{timeMs, o, keytrack::kNewKeyEase});
    return true;
}

bool OffsetTrack::removeNear(qint64 timeMs, qint64 snapMs)
{
    return keytrack::removeNear(m_keys, timeMs, snapMs);
}

bool OffsetTrack::setEase(qint64 timeMs, qint64 snapMs, keytrack::Ease ease)
{
    return keytrack::setEase(m_keys, timeMs, snapMs, ease);
}

void OffsetTrack::setKeys(const QList<OffsetKey> &keys)
{
    QList<OffsetKey> sorted;
    for (OffsetKey k : keys) {
        GroupOffset o;
        if (!clamped(k.offset, &o))
            continue;
        k.offset = o;
        const auto it = keytrack::lowerBound(sorted, k.timeMs);
        if (it != sorted.end() && it->timeMs == k.timeMs)
            *it = k;
        else
            sorted.insert(it, k);
    }
    m_keys = sorted;
}
