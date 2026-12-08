// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/stab/ImageTurnTracker.h>

#include <opencv2/features.hpp> // goodFeaturesToTrack (imgproc before 5)
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace orbiscore {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kLatMaxDeg = 70.0; // the caps are stretched too far to track well

void dirOf(double x, double y, int w, int h, double d[3])
{
    const double lon = ((x + 0.5) / w - 0.5) * 2.0 * kPi;
    const double lat = (0.5 - (y + 0.5) / h) * kPi;
    d[0] = std::cos(lat) * std::sin(lon);
    d[1] = std::sin(lat);
    d[2] = -std::cos(lat) * std::cos(lon);
}

// The rotation vector of a row-major rotation matrix.
void rotationVector(const double R[9], double v[3])
{
    const double c = std::clamp((R[0] + R[4] + R[8] - 1.0) / 2.0, -1.0, 1.0);
    const double a = std::acos(c);
    const double s = std::sin(a);
    const double k = a < 1e-9 ? 0.5 : a / (2.0 * s);
    v[0] = (R[7] - R[5]) * k;
    v[1] = (R[2] - R[6]) * k;
    v[2] = (R[3] - R[1]) * k;
}

} // namespace

struct ImageTurnTracker::Impl {
    cv::Mat prev;
    double prevT = 0.0;
    bool havePrev = false;
    std::vector<ImageTurn> turns;
};

ImageTurnTracker::ImageTurnTracker() : m(std::make_unique<Impl>()) {}
ImageTurnTracker::~ImageTurnTracker() = default;

void ImageTurnTracker::beginWindow()
{
    m->havePrev = false;
}

const std::vector<ImageTurn>& ImageTurnTracker::turns() const
{
    return m->turns;
}

void ImageTurnTracker::addFrame(const uint8_t* gray, int w, int h, double tSec)
{
    const cv::Mat cur = cv::Mat(h, w, CV_8UC1, const_cast<uint8_t*>(gray)).clone();
    if (!m->havePrev || cur.size() != m->prev.size()) {
        m->prev = cur;
        m->prevT = tSec;
        m->havePrev = true;
        return;
    }
    cv::Mat mask = cv::Mat::zeros(h, w, CV_8UC1);
    const int capPx = static_cast<int>(h * (0.5 - kLatMaxDeg / 180.0));
    mask(cv::Rect(0, capPx, w, h - 2 * capPx)).setTo(255);
    std::vector<cv::Point2f> p0, p1;
    cv::goodFeaturesToTrack(m->prev, p0, 1500, 0.005, 6.0, mask);
    std::vector<std::array<double, 3>> a, b;
    if (p0.size() >= 40) {
        std::vector<uint8_t> st;
        std::vector<float> err;
        cv::calcOpticalFlowPyrLK(m->prev, cur, p0, p1, st, err, cv::Size(21, 21), 3);
        for (size_t i = 0; i < p0.size(); ++i) {
            // Across the longitude wrap a track jumps the width: left out.
            if (!st[i] || std::fabs(p1[i].x - p0[i].x) > w / 4.0)
                continue;
            std::array<double, 3> da, db;
            dirOf(p0[i].x, p0[i].y, w, h, da.data());
            dirOf(p1[i].x, p1[i].y, w, h, db.data());
            a.push_back(da);
            b.push_back(db);
        }
    }
    const double t0 = m->prevT;
    m->prev = cur;
    m->prevT = tSec;
    if (a.size() < 40)
        return;

    // The rotation carrying a onto b; then again from the features within
    // twice the median miss of it, twice.
    std::vector<bool> keep(a.size(), true);
    double R[9];
    for (int round = 0; round < 3; ++round) {
        double S[9] = {};
        size_t n = 0;
        for (size_t i = 0; i < a.size(); ++i)
            if (keep[i]) {
                ++n;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        S[3 * r + c] += a[i][r] * b[i][c];
            }
        if (n < 30)
            return;
        BestRotation(S, R);
        std::vector<double> miss(a.size());
        for (size_t i = 0; i < a.size(); ++i) {
            double e = 0;
            for (int r = 0; r < 3; ++r) {
                const double ra = R[3 * r] * a[i][0] + R[3 * r + 1] * a[i][1] + R[3 * r + 2] * a[i][2];
                e += (ra - b[i][r]) * (ra - b[i][r]);
            }
            miss[i] = std::sqrt(e);
        }
        std::vector<double> kept;
        for (size_t i = 0; i < a.size(); ++i)
            if (keep[i])
                kept.push_back(miss[i]);
        std::nth_element(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(kept.size() / 2),
                         kept.end());
        const double limit = 2.0 * std::max(kept[kept.size() / 2], 1e-4);
        for (size_t i = 0; i < a.size(); ++i)
            keep[i] = miss[i] <= limit;
    }
    // R carries what the camera saw at t0 to where it sees it at t1: the
    // camera itself turned the other way.
    ImageTurn t;
    t.t0 = t0;
    t.t1 = tSec;
    rotationVector(R, t.rot);
    for (double& v : t.rot)
        v = -v;
    m->turns.push_back(t);
}

} // namespace orbiscore
