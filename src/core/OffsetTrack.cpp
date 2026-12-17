#include "OffsetTrack.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kTwoPi = 2.0f * kPi;

float lerp(float a, float b, float t) { return a + (b - a) * t; }

// Shortest-arc interpolation: step along the signed angular difference wrapped
// into (-pi, pi], so a turn crossing the +/-pi seam takes the short way.
float lerpAngle(float a, float b, float t)
{
    float d = std::fmod(b - a, kTwoPi);
    if (d < -kPi)
        d += kTwoPi;
    else if (d > kPi)
        d -= kTwoPi;
    return a + d * t;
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
    const auto [lo, hi, t] =
        keytrack::bracket(m_keys, timeMs, [](const OffsetKey &a, const OffsetKey &b) {
            return a.offset == b.offset;
        });
    if (!lo)
        return {};
    if (lo == hi)
        return lo->offset;
    // Every angle of an offset goes round like the view's own: a pitch over
    // the top takes the short way back.
    GroupOffset out;
    out.yaw = lerpAngle(lo->offset.yaw, hi->offset.yaw, t);
    out.pitch = lerpAngle(lo->offset.pitch, hi->offset.pitch, t);
    out.roll = lerpAngle(lo->offset.roll, hi->offset.roll, t);
    out.zoom = lerp(lo->offset.zoom, hi->offset.zoom, t);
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
    m_keys.insert(keytrack::lowerBound(m_keys, timeMs), OffsetKey{timeMs, o});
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
