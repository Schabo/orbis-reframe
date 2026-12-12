// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/dji/DjiImu.h>

#include <orbis-core/Log.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace orbiscore {

double DjiReadoutSec(const DjiClipMeta &meta)
{
    return static_cast<double>(meta.lroNsPerLine) * 1e-9 * static_cast<double>(meta.sensorHeight);
}

std::optional<ImuTrack> MakeDjiAttitudeTrack(const std::vector<DjiFrameMeta> &frames,
                                             const DjiClipMeta &meta, const DjiModel &model,
                                             double fps)
{
    const double readoutSec = DjiReadoutSec(meta);
    struct Batch {
        double stampUs; // first sample, on the frames' clock
        double index;   // its count among all samples
        const DjiFrameMeta *frame;
    };
    std::vector<Batch> batches;
    size_t total = 0;
    for (const DjiFrameMeta &m : frames) {
        if (m.attitude.empty())
            continue;
        const auto behind = static_cast<int32_t>(static_cast<uint32_t>(m.timestampUs) -
                                                 static_cast<uint32_t>(m.attitudeUs));
        batches.push_back(
            {static_cast<double>(m.timestampUs) - behind, static_cast<double>(total), &m});
        total += m.attitude.size();
    }
    if (batches.size() < 2 || total < 2 || !(fps > 0.0))
        return std::nullopt;

    // The line over +-kHalf batches, by running sums; a slope far from the
    // stated rate (a batch count out of step with its stamps) is replaced by it.
    constexpr size_t kHalf = 50;
    const double statedUs = meta.imuRateHz > 0 ? 1e6 / meta.imuRateHz : 0.0;
    const size_t n = batches.size();
    std::vector<double> sx(n + 1, 0.0), sy(n + 1, 0.0), sxx(n + 1, 0.0), sxy(n + 1, 0.0);
    for (size_t k = 0; k < n; ++k) {
        const double x = batches[k].index, y = batches[k].stampUs - batches[0].stampUs;
        sx[k + 1] = sx[k] + x;
        sy[k + 1] = sy[k] + y;
        sxx[k + 1] = sxx[k] + x * x;
        sxy[k + 1] = sxy[k] + x * y;
    }
    size_t offRate = 0;
    const auto lineAt = [&](size_t k, double &a, double &b) {
        const size_t lo = k > kHalf ? k - kHalf : 0, hi = std::min(n, k + kHalf + 1);
        const double c = static_cast<double>(hi - lo);
        const double mx = (sx[hi] - sx[lo]) / c, my = (sy[hi] - sy[lo]) / c;
        const double vxx = (sxx[hi] - sxx[lo]) / c - mx * mx;
        b = vxx > 0.0 ? ((sxy[hi] - sxy[lo]) / c - mx * my) / vxx : statedUs;
        if (statedUs > 0.0 && std::abs(b - statedUs) > 0.05 * statedUs) {
            b = statedUs;
            ++offRate;
        }
        a = my - b * mx;
    };

    ImuTrack track;
    track.axisMap = model.imuAxes;
    track.orientation.reserve(total);
    const double t0 = batches[0].stampUs;
    for (size_t k = 0; k < n; ++k) {
        double a = 0.0, b = 0.0;
        lineAt(k, a, b);
        const std::vector<std::array<float, 4>> &q = batches[k].frame->attitude;
        for (size_t i = 0; i < q.size(); ++i) {
            const double w = q[i][0], x = q[i][1], y = q[i][2], z = q[i][3];
            const double norm = std::sqrt(w * w + x * x + y * y + z * z);
            if (norm < 0.5)
                continue;
            // World <- IMU, the world NED: world up (-z) and north (+x) in the
            // IMU's axes are the third row negated and the first row.
            const double s2 = 2.0 / (norm * norm);
            OrientationSample o;
            const double tUs = t0 + a + b * (batches[k].index + static_cast<double>(i));
            o.timestamp = static_cast<uint64_t>(std::llround(tUs));
            o.up[0] = -(s2 * (x * z - w * y));
            o.up[1] = -(s2 * (y * z + w * x));
            o.up[2] = -(1.0 - s2 * (x * x + y * y));
            o.north[0] = 1.0 - s2 * (y * y + z * z);
            o.north[1] = s2 * (x * y - w * z);
            o.north[2] = s2 * (x * z + w * y);
            track.orientation.push_back(o);
        }
    }
    if (offRate)
        Warn("dji: %zu of %zu attitude batches out of step with their stamps; timed at "
             "the stated %u Hz there\n",
             offRate, n, meta.imuRateHz);
    if (track.orientation.size() < 2)
        return std::nullopt;

    // Video frame k is the djmd track's sample k, both at the stream's rate;
    // track time counts from the earliest sample.
    const auto firstUs = static_cast<double>(track.orientation.front().timestamp);
    track.frameTimes.reserve(frames.size());
    for (size_t k = 0; k < frames.size(); ++k)
        track.frameTimes.push_back(
            {static_cast<double>(k) / fps,
             (static_cast<double>(frames[k].timestampUs) - firstUs) * 1e-6 + 0.5 * readoutSec});
    track.hasOffset = true;
    track.offsetSec = track.frameTimes.front().trackSec;
    track.readoutSec = readoutSec;
    return track;
}

} // namespace orbiscore
