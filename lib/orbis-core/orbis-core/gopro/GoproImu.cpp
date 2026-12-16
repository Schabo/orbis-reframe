// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/gopro/GoproImu.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace orbiscore {
namespace {

constexpr double kG = 9.80665;

// One motion stream of the track, every sample's rows lined up: the rows
// themselves, the rate measured from dTSMP/dSTMP between samples, and the
// clock pair of each sample (its first row's camera time and the packet's
// video time). STMP is the first row's time: the streams' STMPs inside one
// sample agree to ~1.7 ms, which only holds for a common start.
struct MotionStream {
    double rateHz = 0.0;
    int64_t t0Us = 0; // the first sample's STMP
    std::vector<GpmfStream> chunks;
    std::vector<int64_t> ptsUs; // per chunk: the packet's video time

    // Rows are found by name and data tag; a chunk missing either is skipped.
    static const GpmfStream *find(const std::vector<GpmfStream> &s, const char *name,
                                  const char *tag)
    {
        for (const GpmfStream &st : s)
            if (st.name == name && st.dataTag == tag)
                return &st;
        return nullptr;
    }

    bool ready() const { return chunks.size() >= 2 && rateHz > 0.0; }

    // The camera time of row `n` of chunk `i`, microseconds: forward from
    // the chunk's STMP at the measured rate (the backward reading puts every
    // join of a clip out of order). A chunk's rows then end ~1 ms before the
    // next chunk's STMP —
    // the per-chunk STMP gaps run slightly longer than the rows they bound —
    // and MakeGoproImuTrack clamps the join to stay strictly ordered if a chunk's own
    // rate ever dips below the median far enough to close that margin.
    int64_t rowUs(size_t i, size_t n) const
    {
        return chunks[i].stmpUs +
               static_cast<int64_t>(std::llround(static_cast<double>(n) * 1e6 / rateHz));
    }

    // Measure the rate and clock from the parsed chunks. False when the
    // stream isn't there or its clock doesn't advance.
    bool collect(const std::vector<GpmfSample> &samples, const std::vector<int64_t> &packetPtsUs,
                 const char *name, const char *tag)
    {
        for (size_t i = 0; i < samples.size() && i < packetPtsUs.size(); ++i) {
            const GpmfStream *st = find(samples[i], name, tag);
            if (!st || st->payload.empty())
                continue;
            chunks.push_back(*st);
            ptsUs.push_back(packetPtsUs[i]);
        }
        if (chunks.size() < 2)
            return false;
        // The rate: the median of the per-chunk dTSMP / dSTMP — 801.589 Hz
        // on a gyro that calls itself 800. The global dTSMP / dSTMP over the
        // whole track is not that: the camera stops mid-sample at the end
        // of a clip, and the last chunk's 128 rows against its full STMP
        // span drag GS012267's global fit down to 790.6 Hz.
        std::vector<double> rates;
        rates.reserve(chunks.size() - 1);
        for (size_t i = 1; i < chunks.size(); ++i) {
            const int64_t dt = chunks[i].stmpUs - chunks[i - 1].stmpUs;
            const uint64_t dn = chunks[i].tsmp - chunks[i - 1].tsmp;
            if (dt > 0 && dn != 0)
                rates.push_back(static_cast<double>(dn) * 1e6 / static_cast<double>(dt));
        }
        if (rates.empty())
            return false;
        std::sort(rates.begin(), rates.end());
        rateHz = rates[rates.size() / 2];
        t0Us = chunks.front().stmpUs;
        return true;
    }
};

// A stream's rows as body-axis doubles: raw / SCAL, then MTRX (measured:
// MTRX rotates sensor axes to camera body axes, applied as MTRX @ v). A
// stream without MTRX states the same thing as ORIN, the stored order and
// signs ("ZXY": body x, y, z come from stored components 1, 2, 0;
// lowercase is negative) -- the MAX2's. ORIN is applied only when MTRX
// isn't there: MTRX is the matrix that was measured on the MAX, and the
// two say the same thing in different shapes.
bool orinToBody(const std::string &orin, double m[9])
{
    if (orin.size() != 3)
        return false;
    std::fill(m, m + 9, 0.0);
    bool seen[3] = {};
    for (size_t i = 0; i < 3; ++i) {
        const unsigned char c = static_cast<unsigned char>(orin[i]);
        const char up = static_cast<char>(std::toupper(c));
        const int axis = up == 'X' ? 0 : up == 'Y' ? 1 : up == 'Z' ? 2 : -1;
        if (axis < 0 || seen[axis])
            return false;
        seen[axis] = true;
        m[axis * 3 + static_cast<int>(i)] = std::islower(c) ? -1.0 : 1.0;
    }
    return true;
}

std::vector<std::array<double, 3>> bodyRows(const GpmfStream &st)
{
    std::vector<std::array<double, 3>> out;
    const std::vector<int16_t> raw = st.rowsI16();
    const size_t rows = raw.size() / 3;
    out.reserve(rows);
    const double scal = st.scal != 0.0 ? st.scal : 1.0;
    double m[9];
    bool mapped = false;
    if (st.hasMtrx) {
        std::copy(st.mtrx, st.mtrx + 9, m);
        mapped = true;
    } else {
        mapped = orinToBody(st.inputAxes, m);
    }
    for (size_t r = 0; r < rows; ++r) {
        double v[3] = {raw[r * 3] / scal, raw[r * 3 + 1] / scal, raw[r * 3 + 2] / scal};
        double b[3];
        if (mapped) {
            for (int k = 0; k < 3; ++k)
                b[k] = m[k * 3] * v[0] + m[k * 3 + 1] * v[1] + m[k * 3 + 2] * v[2];
        } else {
            b[0] = v[0];
            b[1] = v[1];
            b[2] = v[2];
        }
        out.push_back({b[0], b[1], b[2]});
    }
    return out;
}

} // namespace

double GoproGyroRateHz(const std::vector<GpmfSample> &samples, const std::vector<int64_t> &ptsUs)
{
    MotionStream gyro;
    return gyro.collect(samples, ptsUs, "Gyroscope", "GYRO") ? gyro.rateHz : 0.0;
}

std::optional<ImuTrack> MakeGoproImuTrack(const std::vector<GpmfSample> &samples,
                                          const std::vector<int64_t> &ptsUs, const GoproMode &mode,
                                          std::string &err)
{
    MotionStream gyro, accel;
    if (!gyro.collect(samples, ptsUs, "Gyroscope", "GYRO")) {
        err = "its sensor track has no usable gyroscope";
        return std::nullopt;
    }
    accel.collect(samples, ptsUs, "Accelerometer", "ACCL");

    // The rows, in body axes: gyro rad/s (raw / SCAL, measured against the
    // camera's own CORI attitude to a 0.995 median ratio), accel in g.
    struct Row {
        int64_t us;
        double gyro[3];
        double accel[3];
    };
    std::vector<Row> rows;
    {
        size_t total = 0;
        for (const GpmfStream &c : gyro.chunks)
            total += c.count;
        rows.reserve(total);
    }
    // The accelerometer rides along with each gyro row: its nearest sample
    // (4 gyro rows per accel row at the measured 800/200 Hz; the
    // stabilizer's own low-pass makes the step harmless).
    struct AccelRow {
        int64_t us;
        std::array<double, 3> body; // g
    };
    std::vector<AccelRow> aRows;
    size_t ai = 0; // the nearest accel row so far; times are ascending
    int64_t aPrevUs = INT64_MIN;
    const auto nearestAccel = [&](int64_t us, double out[3]) {
        out[0] = out[1] = out[2] = 0.0;
        if (aRows.empty())
            return;
        while (ai + 1 < aRows.size() &&
               std::abs(aRows[ai + 1].us - us) <= std::abs(aRows[ai].us - us))
            ++ai;
        out[0] = aRows[ai].body[0] / kG;
        out[1] = aRows[ai].body[1] / kG;
        out[2] = aRows[ai].body[2] / kG;
    };

    // A chunk whose own rate sits just above the median can close the ~1 ms
    // margin its rows leave before the next chunk's STMP and land a row on
    // or past the join. The track's clock is the camera's, two rows of one
    // stream never share a microsecond, and the stabilizer integrates
    // differences: keep the join strictly increasing.
    const auto advance = [](int64_t &prev, int64_t us) {
        if (us <= prev)
            us = prev + 1;
        prev = us;
        return us;
    };
    int64_t prevUs = INT64_MIN;

    for (size_t i = 0; i < accel.chunks.size(); ++i) {
        const std::vector<std::array<double, 3>> b = bodyRows(accel.chunks[i]);
        for (size_t n = 0; n < b.size(); ++n)
            aRows.push_back({advance(aPrevUs, accel.rowUs(i, n)), b[n]});
    }

    for (size_t i = 0; i < gyro.chunks.size(); ++i) {
        const std::vector<std::array<double, 3>> g = bodyRows(gyro.chunks[i]);
        for (size_t n = 0; n < g.size(); ++n) {
            Row r;
            r.us = advance(prevUs, gyro.rowUs(i, n));
            r.gyro[0] = g[n][0];
            r.gyro[1] = g[n][1];
            r.gyro[2] = g[n][2];
            nearestAccel(r.us, r.accel);
            rows.push_back(r);
        }
    }
    if (rows.size() < 2) {
        err = "its gyroscope carries no rows";
        return std::nullopt;
    }

    ImuTrack track;
    track.samples.reserve(rows.size());
    for (const Row &r : rows) {
        ImuSample s;
        s.timestamp = static_cast<uint64_t>(r.us);
        for (int k = 0; k < 3; ++k) {
            s.accel[k] = r.accel[k];
            s.gyro[k] = r.gyro[k];
        }
        track.samples.push_back(s);
    }
    // The samples are in camera body axes (MTRX applied above). The map to
    // the stitch's world (+X right, +Y up, -Z forward) isn't in the file: the
    // table's, measured from the picture's own turn.
    track.axisMap = mode.imuAxes;

    // One frameTimes pair per sensor sample: video time is the packet's PTS
    // and the track time that sample's gyro STMP, so each pair is exact by
    // construction and the model interpolates between them (measured: the
    // fit's residuals stay under 0.7 ms, the slope within 5 ppm of 1).
    // The picture's motion lines up with the gyro later than the packet
    // pairs say, by the table's lag -- most likely the sensor's middle row
    // read that long after the frame's time.
    const int64_t t0 = gyro.t0Us;
    for (size_t i = 0; i < gyro.chunks.size(); ++i) {
        track.frameTimes.push_back(
            {static_cast<double>(gyro.ptsUs[i]) / 1e6,
             static_cast<double>(gyro.chunks[i].stmpUs - t0) / 1e6 + mode.pictureLagSec});
    }
    track.hasOffset = true;
    track.offsetSec = track.frameTimes.empty() ? 0.0 : track.frameTimes.front().trackSec;
    track.captureScale = 1.0; // measured: the clocks agree to under 5 ppm
    return track;
}

} // namespace orbiscore
