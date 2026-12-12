// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/dji/DjiGps.h>

#include <cmath>
#include <numbers>

namespace orbiscore {
namespace {

constexpr double kDeg = std::numbers::pi / 180.0;

} // namespace

GpsTrack MakeDjiGpsTrack(const std::vector<DjiFrameMeta> &f, uint64_t firstFrameUs)
{
    GpsTrack t;
    const DjiFrameMeta *last = nullptr;
    for (const DjiFrameMeta &m : f) {
        if (!m.hasDrone || !m.hasPosition)
            continue;
        if (last && last->latitude == m.latitude && last->longitude == m.longitude &&
            last->velocityN == m.velocityN && last->velocityE == m.velocityE &&
            last->altitudeM == m.altitudeM)
            continue;
        last = &m;
        GpsFix x;
        x.timeMs = static_cast<int64_t>(std::llround(
            (static_cast<double>(m.timestampUs) - static_cast<double>(firstFrameUs)) / 1000.0));
        x.latitude = m.latitude;
        x.longitude = m.longitude;
        x.altitudeM = m.altitudeM;
        x.speedMps = std::hypot(m.velocityN, m.velocityE);
        x.headingDeg = x.speedMps > 0.5
                           ? std::fmod(std::atan2(m.velocityE, m.velocityN) / kDeg + 360.0, 360.0)
                           : std::nan("");
        t.fixes.push_back(x);
    }
    return t;
}

} // namespace orbiscore
