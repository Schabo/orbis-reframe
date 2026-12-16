// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/gopro/GoproGps.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace orbiscore {
namespace {

int32_t be32s(const uint8_t *p)
{
    const uint32_t v =
        (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    return int32_t(v);
}

uint16_t be16u(const uint8_t *p) { return uint16_t(p[0]) << 8 | p[1]; }

// The GPS9 row's own scales (a MAX2 file states them: 1e7, 1e7, 1000, 1000,
// 100, 1, 1000, 100, 1), used when a stream's SCAL is short or zero.
double scaleOf(const GpmfStream &st, size_t i, double fallback)
{
    if (i < st.scales.size() && st.scales[i] != 0.0)
        return st.scales[i];
    return fallback;
}

constexpr double kDefaultScales[9] = {1e7, 1e7, 1000.0, 1000.0, 100.0, 1.0, 1000.0, 100.0, 1.0};

} // namespace

int64_t GoproGpsRecords(const std::vector<GpmfSample> &samples)
{
    int64_t n = 0;
    for (const GpmfSample &s : samples)
        for (const GpmfStream &st : s)
            if (st.dataTag == "GPS9" && st.count > 0 && st.payload.size() >= st.count * 32)
                n += static_cast<int64_t>(st.count);
    return n;
}

std::optional<GpsTrack> MakeGoproGpsTrack(const std::vector<GpmfSample> &samples,
                                          const std::vector<int64_t> &ptsUs, std::string &err)
{
    GpsTrack track;
    bool sawStream = false;
    for (size_t i = 0; i < samples.size() && i < ptsUs.size(); ++i) {
        const GpmfStream *st = nullptr;
        for (const GpmfStream &s : samples[i])
            if (s.dataTag == "GPS9") {
                st = &s;
                break;
            }
        if (!st || st->count == 0 || st->payload.size() < st->count * 32)
            continue;
        sawStream = true;
        const int64_t packetMs = static_cast<int64_t>(std::llround(double(ptsUs[i]) / 1000.0));
        // The GPS clock of the packet's first row: days since the epoch the
        // camera counts from, and seconds of its day, each by its own SCAL.
        const auto clockMs = [&st](size_t row) {
            const uint8_t *p = st->payload.data() + row * 32;
            const double days = be32s(p + 20) / scaleOf(*st, 5, kDefaultScales[5]);
            const double secs = be32s(p + 24) / scaleOf(*st, 6, kDefaultScales[6]);
            return days * 86400000.0 + secs * 1000.0;
        };
        const double firstMs = clockMs(0);
        for (size_t r = 0; r < st->count; ++r) {
            const uint8_t *p = st->payload.data() + r * 32;
            const uint16_t fix = be16u(p + 30);
            const double lat = be32s(p) / scaleOf(*st, 0, kDefaultScales[0]);
            const double lon = be32s(p + 4) / scaleOf(*st, 1, kDefaultScales[1]);
            if (fix == 0 || (lat == 0.0 && lon == 0.0) || std::abs(lat) > 90.0 ||
                std::abs(lon) > 180.0)
                continue;
            GpsFix f;
            f.timeMs = packetMs + static_cast<int64_t>(std::llround(clockMs(r) - firstMs));
            if (!track.fixes.empty() && f.timeMs <= track.fixes.back().timeMs)
                continue;
            f.latitude = lat;
            f.longitude = lon;
            f.altitudeM = be32s(p + 8) / scaleOf(*st, 2, kDefaultScales[2]);
            f.speedMps = std::max(0.0, be32s(p + 12) / scaleOf(*st, 3, kDefaultScales[3]));
            f.headingDeg = std::nan("");
            track.fixes.push_back(f);
        }
    }
    if (!sawStream) {
        err = "its sensor track has no GPS stream";
        return std::nullopt;
    }
    if (track.fixes.empty()) {
        err = "its GPS stream has no position fix";
        return std::nullopt;
    }
    // The heading the row doesn't carry: the bearing of the movement since
    // the previous fix, where that movement is more than jitter.
    constexpr double kDeg = std::numbers::pi / 180.0;
    for (size_t i = 1; i < track.fixes.size(); ++i) {
        const GpsFix &a = track.fixes[i - 1];
        const GpsFix &b = track.fixes[i];
        const double dy = (b.latitude - a.latitude) * kDeg;
        const double dx =
            (b.longitude - a.longitude) * kDeg * std::cos((a.latitude + b.latitude) * 0.5 * kDeg);
        if (std::hypot(dx, dy) < 1.0 / 6371000.0)
            continue;
        double hdg = std::atan2(dx, dy) / kDeg;
        track.fixes[i].headingDeg = std::fmod(std::fmod(hdg, 360.0) + 360.0, 360.0);
    }
    return track;
}

} // namespace orbiscore
