#pragma once

#include <algorithm>
#include <cmath>

// The curve of a smooth move through keyframes: a cubic between each two
// keys whose speed at a key is the same on either side, so the motion
// carries on through the keys instead of changing pace at each. The numbers
// only, with no notion of a key: KeyTrack.h asks for it between a track's
// keys, and the subject tracker to choose the keys such a curve needs.
namespace keycurve {

// The speed at a key, from the change `before` over the `beforeMs` up to it
// and the change `after` over the `afterMs` from it: what a parabola through
// the three keys has there. Limited so that neither side swings past its
// other key: at rest where the motion turns back, and never more than three
// times the slower side's even pace, which keeps a cubic within its ends.
inline double speedAt(double before, double beforeMs, double after, double afterMs)
{
    if (!(beforeMs > 0.0) || !(afterMs > 0.0))
        return 0.0;
    const double in = before / beforeMs, out = after / afterMs;
    if (in * out <= 0.0)
        return 0.0;
    const double through = (afterMs * in + beforeMs * out) / (beforeMs + afterMs);
    const double most = 3.0 * std::min(std::abs(in), std::abs(out));
    return std::copysign(std::min(std::abs(through), most), in);
}

// `speed` made fit for a move of `change` over `spanMs`: at rest when it goes
// the other way, and no faster than keeps the cubic within its ends.
inline double limited(double speed, double change, double spanMs)
{
    const double pace = spanMs > 0.0 ? change / spanMs : 0.0;
    if (speed * pace <= 0.0)
        return 0.0;
    return std::copysign(std::min(std::abs(speed), 3.0 * std::abs(pace)), pace);
}

// How far a move of `change` over `spanMs` has come at `u` (0..1 of its
// time), starting at `startSpeed` and ending at `endSpeed`.
inline double along(double u, double change, double spanMs, double startSpeed, double endSpeed)
{
    const double v = 1.0 - u;
    return change * u * u * (3.0 - 2.0 * u) + spanMs * u * v * (startSpeed * v - endSpeed * u);
}

} // namespace keycurve
