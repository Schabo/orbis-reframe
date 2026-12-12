// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/stab/AxisMapFit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace orbiscore {

namespace {

// Eigenvector of the largest eigenvalue of a symmetric 4x4 (Jacobi).
std::array<double, 4> topEigenvector(double a[4][4])
{
    double v[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    for (int sweep = 0; sweep < 50; ++sweep) {
        double off = 0;
        for (int p = 0; p < 4; ++p)
            for (int q = p + 1; q < 4; ++q)
                off += a[p][q] * a[p][q];
        if (off < 1e-30)
            break;
        for (int p = 0; p < 4; ++p)
            for (int q = p + 1; q < 4; ++q) {
                if (std::fabs(a[p][q]) < 1e-300)
                    continue;
                const double theta = (a[q][q] - a[p][p]) / (2 * a[p][q]);
                const double t =
                    (theta >= 0 ? 1 : -1) / (std::fabs(theta) + std::sqrt(theta * theta + 1));
                const double c = 1 / std::sqrt(t * t + 1), s = t * c;
                for (int k = 0; k < 4; ++k) {
                    const double akp = a[k][p], akq = a[k][q];
                    a[k][p] = c * akp - s * akq;
                    a[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 4; ++k) {
                    const double apk = a[p][k], aqk = a[q][k];
                    a[p][k] = c * apk - s * aqk;
                    a[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 4; ++k) {
                    const double vkp = v[k][p], vkq = v[k][q];
                    v[k][p] = c * vkp - s * vkq;
                    v[k][q] = s * vkp + c * vkq;
                }
            }
    }
    int best = 0;
    for (int i = 1; i < 4; ++i)
        if (a[i][i] > a[best][best])
            best = i;
    return {v[0][best], v[1][best], v[2][best], v[3][best]};
}

// Seconds after the track's earliest sample of video time `v`, as the
// stabilizer lines them up.
struct Clock {
    const ImuTrack &t;
    double slope() const { return t.captureScale * (1.0 + t.clockRate); }
    double at(double v) const
    {
        const auto &f = t.frameTimes;
        if (f.size() < 2)
            return t.offsetSec + v * slope();
        if (v <= f.front().videoSec)
            return f.front().trackSec + (v - f.front().videoSec) * slope();
        if (v >= f.back().videoSec)
            return f.back().trackSec + (v - f.back().videoSec) * slope();
        const auto it = std::upper_bound(
            f.begin(), f.end(), v, [](double x, const FrameTime &ft) { return x < ft.videoSec; });
        const FrameTime &b = *it;
        const FrameTime &a = *(it - 1);
        const double u = (v - a.videoSec) / (b.videoSec - a.videoSec);
        return a.trackSec + u * (b.trackSec - a.trackSec);
    }
};

// The gyro integrated from its first sample, at each sample (trapezoid).
struct Integral {
    std::vector<double> t;
    std::vector<std::array<double, 3>> c;
    explicit Integral(const std::vector<ImuSample> &s)
    {
        if (s.empty())
            return;
        const uint64_t t0 = s.front().timestamp;
        t.push_back(0);
        c.push_back({0, 0, 0});
        for (size_t i = 1; i < s.size(); ++i) {
            const double ti = static_cast<double>(s[i].timestamp - t0) * 1e-6;
            const double dt = ti - t.back();
            if (dt <= 0)
                continue;
            std::array<double, 3> next = c.back();
            for (int k = 0; k < 3; ++k)
                next[k] += 0.5 * (s[i].gyro[k] + s[i - 1].gyro[k]) * dt;
            t.push_back(ti);
            c.push_back(next);
        }
    }
    bool at(double x, std::array<double, 3> &out) const
    {
        if (t.size() < 2 || x < t.front() || x > t.back())
            return false;
        const size_t i = std::min<size_t>(
            t.size() - 1, std::max<size_t>(1, std::upper_bound(t.begin(), t.end(), x) - t.begin()));
        const double u = (x - t[i - 1]) / (t[i] - t[i - 1]);
        for (int k = 0; k < 3; ++k)
            out[k] = c[i - 1][k] + u * (c[i][k] - c[i - 1][k]);
        return true;
    }
};

double norm(const double v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

// The 24 signed permutations that are rotations, row-major: sphere = P sensor.
std::vector<std::array<double, 9>> properPermutations()
{
    std::vector<std::array<double, 9>> out;
    const int perms[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    for (const auto &p : perms)
        for (int signs = 0; signs < 8; ++signs) {
            std::array<double, 9> m{};
            for (int r = 0; r < 3; ++r)
                m[3 * r + p[r]] = (signs >> r) & 1 ? -1.0 : 1.0;
            const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) -
                               m[1] * (m[3] * m[8] - m[5] * m[6]) +
                               m[2] * (m[3] * m[7] - m[4] * m[6]);
            if (det > 0)
                out.push_back(m);
        }
    return out;
}

std::string mapString(const std::array<double, 9> &m)
{
    std::string s;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            if (m[3 * r + c] != 0) {
                if (!s.empty())
                    s += ',';
                if (m[3 * r + c] < 0)
                    s += '-';
                s += static_cast<char>('x' + c);
            }
    }
    return s;
}

} // namespace

void BestRotation(const double S[9], double R[9])
{
    const double sxx = S[0], sxy = S[1], sxz = S[2], syx = S[3], syy = S[4], syz = S[5], szx = S[6],
                 szy = S[7], szz = S[8];
    double n[4][4] = {{sxx + syy + szz, syz - szy, szx - sxz, sxy - syx},
                      {syz - szy, sxx - syy - szz, sxy + syx, szx + sxz},
                      {szx - sxz, sxy + syx, -sxx + syy - szz, syz + szy},
                      {sxy - syx, szx + sxz, syz + szy, -sxx - syy + szz}};
    const auto q = topEigenvector(n);
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    R[0] = w * w + x * x - y * y - z * z;
    R[1] = 2 * (x * y - w * z);
    R[2] = 2 * (x * z + w * y);
    R[3] = 2 * (x * y + w * z);
    R[4] = w * w - x * x + y * y - z * z;
    R[5] = 2 * (y * z - w * x);
    R[6] = 2 * (x * z - w * y);
    R[7] = 2 * (y * z + w * x);
    R[8] = w * w - x * x - y * y + z * z;
}

AxisMapFitResult FitImuAxisMap(const ImuTrack &track, const std::vector<ImageTurn> &turns,
                               double searchMs, double stepMs, double minTurnDeg)
{
    AxisMapFitResult out;
    if (track.samples.size() < 100) {
        out.message = "no gyro samples to fit against";
        return out;
    }
    std::vector<ImuSample> samples = track.samples;
    std::sort(samples.begin(), samples.end(),
              [](const ImuSample &a, const ImuSample &b) { return a.timestamp < b.timestamp; });
    const Integral integral(samples);
    const Clock clock{track};
    const double minTurn = minTurnDeg * std::numbers::pi / 180.0;
    std::vector<const ImageTurn *> used;
    for (const ImageTurn &t : turns)
        if (norm(t.rot) >= minTurn && t.t1 > t.t0)
            used.push_back(&t);
    if (used.size() < 30) {
        out.message =
            "too few frame intervals with a turn to see (" + std::to_string(used.size()) + ")";
        return out;
    }

    // The gyro's turn over each interval at lag `lag` seconds.
    const auto gyroTurns = [&](double lag, std::vector<std::array<double, 3>> &g,
                               std::vector<const ImageTurn *> &with) {
        g.clear();
        with.clear();
        for (const ImageTurn *t : used) {
            std::array<double, 3> a, b;
            if (!integral.at(clock.at(t->t0) + lag, a) || !integral.at(clock.at(t->t1) + lag, b))
                continue;
            g.push_back({b[0] - a[0], b[1] - a[1], b[2] - a[2]});
            with.push_back(t);
        }
    };

    // The lag first, from the turns' sizes alone, which no map changes.
    double bestLag = 0, bestCorr = -2;
    std::vector<std::array<double, 3>> g;
    std::vector<const ImageTurn *> with;
    for (double ms = -searchMs; ms <= searchMs + 1e-9; ms += stepMs) {
        gyroTurns(ms * 1e-3, g, with);
        if (g.size() < 30)
            continue;
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
        for (size_t i = 0; i < g.size(); ++i) {
            const double a = norm(with[i]->rot), b = norm(g[i].data());
            sa += a;
            sb += b;
            saa += a * a;
            sbb += b * b;
            sab += a * b;
        }
        const double n = static_cast<double>(g.size());
        const double cov = sab / n - sa / n * sb / n;
        const double va = saa / n - sa / n * sa / n, vb = sbb / n - sb / n * sb / n;
        const double corr = va > 0 && vb > 0 ? cov / std::sqrt(va * vb) : 0;
        if (corr > bestCorr) {
            bestCorr = corr;
            bestLag = ms;
        }
    }
    gyroTurns(bestLag * 1e-3, g, with);
    out.lagMs = bestLag;
    out.magnitudeCorrelation = bestCorr;
    out.intervals = static_cast<int>(g.size());
    if (g.size() < 30) {
        out.message = "the gyro doesn't cover the frames";
        return out;
    }

    // The map: the best rotation, then the nearest signed permutation.
    double S[9] = {};
    std::vector<double> ratio;
    for (size_t i = 0; i < g.size(); ++i) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                S[3 * r + c] += g[i][r] * with[i]->rot[c];
        const double gn = norm(g[i].data());
        if (gn > 0)
            ratio.push_back(norm(with[i]->rot) / gn);
    }
    double R[9];
    BestRotation(S, R);
    std::array<double, 9> best{};
    double bestScore = -1e300;
    for (const auto &p : properPermutations()) {
        // sum_i rot_i . (P g_i) = trace(P S^T)
        double score = 0;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                score += p[3 * r + c] * S[3 * c + r];
        if (score > bestScore) {
            bestScore = score;
            best = p;
        }
    }
    double tr = 0;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            tr += best[3 * r + c] * R[3 * r + c];
    out.offPermutationDeg =
        std::acos(std::clamp((tr - 1.0) / 2.0, -1.0, 1.0)) * 180.0 / std::numbers::pi;
    double res = 0, tot = 0;
    for (size_t i = 0; i < g.size(); ++i)
        for (int r = 0; r < 3; ++r) {
            double pg = 0;
            for (int c = 0; c < 3; ++c)
                pg += best[3 * r + c] * g[i][c];
            res += (with[i]->rot[r] - pg) * (with[i]->rot[r] - pg);
            tot += with[i]->rot[r] * with[i]->rot[r];
        }
    out.explained = tot > 0 ? 1.0 - res / tot : 0.0;
    std::nth_element(ratio.begin(), ratio.begin() + static_cast<std::ptrdiff_t>(ratio.size() / 2),
                     ratio.end());
    out.gyroScale = ratio.empty() ? 0.0 : ratio[ratio.size() / 2];
    out.axisMap = mapString(best);
    out.ok = bestCorr > 0.5 && out.explained > 0.5 && out.offPermutationDeg < 20.0;
    char buf[200];
    std::snprintf(buf, sizeof buf,
                  "%s map %s, lag %+.0f ms, %.0f%% of the picture's turns explained, %.1f deg off "
                  "the nearest permutation, %d intervals",
                  out.ok ? "fits:" : "no clear fit:", out.axisMap.c_str(), out.lagMs,
                  out.explained * 100.0, out.offPermutationDeg, out.intervals);
    out.message = buf;
    return out;
}

} // namespace orbiscore
