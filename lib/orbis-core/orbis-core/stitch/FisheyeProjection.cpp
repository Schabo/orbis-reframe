// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/stitch/FisheyeProjection.h>
#include <orbis-core/stitch/SeamColourBlend.h>
#include <orbis-core/stitch/SeamCut.h>
#include <orbis-core/stitch/SeamFlow.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numbers>
#include <thread>
#include <vector>

namespace orbiscore {

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kDeg = kPi / 180.0;
} // namespace

// --- linear algebra -------------------------------------------------------

Vec3 normalize(const Vec3 &v)
{
    const double n = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return n > 1e-12 ? Vec3{v.x / n, v.y / n, v.z / n} : Vec3{0, 0, 1};
}

Vec3 apply(const Mat3 &a, const Vec3 &v)
{
    return {a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z,
            a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
            a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}

Mat3 mul(const Mat3 &a, const Mat3 &b)
{
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

Mat3 transpose(const Mat3 &a)
{
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[j][i];
    return r;
}

Mat3 rotX(double a)
{
    const double c = std::cos(a), s = std::sin(a);
    return Mat3{{{1, 0, 0}, {0, c, -s}, {0, s, c}}};
}
Mat3 rotY(double a)
{
    const double c = std::cos(a), s = std::sin(a);
    return Mat3{{{c, 0, s}, {0, 1, 0}, {-s, 0, c}}};
}
Mat3 rotZ(double a)
{
    const double c = std::cos(a), s = std::sin(a);
    return Mat3{{{c, -s, 0}, {s, c, 0}, {0, 0, 1}}};
}

// --- lens profiles ------------------------------------------------------

bool ApplyLensProfile(StitchParams &params, const LensProfile *bare, const LensProfile *acc)
{
    params.accessory = false;
    if (bare && bare->fov_deg > 0)
        params.fovDeg = bare->fov_deg;
    if (!acc)
        return bare != nullptr;
    if (!bare || bare->poly[1] <= 0 || acc->poly[1] <= 0)
        return false;
    params.accessory = true;
    for (int i = 0; i < 6; ++i) {
        params.barePoly[i] = bare->poly[i];
        params.accessoryPoly[i] = acc->poly[i];
    }
    if (acc->fov_deg > 0)
        params.fovDeg = acc->fov_deg;
    return true;
}

// --- FisheyeStitcher ----------------------------------------------------

bool FisheyeStitcher::configure(const CameraCalibration &cal, int streamW, int streamH,
                                const StitchParams &params)
{
    m_ready = false;
    if (cal.lensesExt.size() != 2 || streamW <= 0 || streamH <= 0)
        return false;

    m_params = params;
    m_streamW = streamW;
    m_streamH = streamH;
    m_accessory = params.accessory;
    m_thetaSeamRad = params.seamDeg * kDeg;

    // sensor -> video scaling for the MEI intrinsics (insv-stitch
    // x5_pipeline.py `_sensor_to_video`): fx/fy divide by the focal
    // reference window's width, cx/cy by the side of the square the video
    // shows of the lens's frame (the whole frame where it is square).
    for (const LensCalibExt &e : cal.lensesExt)
        if (!(e.focalRefW > 0))
            return false;

    for (int i = 0; i < 2; ++i) {
        const LensCalibExt &e = cal.lensesExt[i];

        // Extrinsic: the lens's mount, then yaw/pitch/roll (deg) as the
        // deviation from it, the roll counted from the camera's zero (90 on
        // Insta360's, a fixed sensor clock; LensPose). The
        // calibration's image axes are ours with x and y negated (a 180 deg
        // turn about the optical axis, see LensProjection), so its yaw/pitch
        // (about x / y) flip sign too; roll (about z) doesn't. Measured: the
        // seam match improves on every sample clip.
        double ax = -e.yaw * kDeg;
        double ay = -e.pitch * kDeg;
        double az = (e.roll - params.lensPose[i].rollZeroDeg) * kDeg;
        if (i == 1) {
            const SeamCorrection &m = params.modelCorrection;
            ax += (m.lens1RotDeg[0] + params.seam.lens1RotDeg[0]) * kDeg;
            ay += (m.lens1RotDeg[1] + params.seam.lens1RotDeg[1]) * kDeg;
            az += (m.lens1RotDeg[2] + params.seam.lens1RotDeg[2]) * kDeg;
        }
        // Composed Rz Rx Ry: pitch first, then yaw, then roll. On the X5 the
        // angles are all near zero and any order gives the same lens, but
        // the Antigravity A1 stores pitch -90 (yaw and roll about the same
        // axis) and the ONE X2 roll ~180: only this order fits the seam on
        // both (Rz Ry Rx tilts the A1's lens 0 2.9 deg off lens 1's axis and
        // finds no seam; Rx Rz Ry breaks the ONE X2's), and it leaves the
        // per-clip seam fit only small corrections on all three cameras.
        const Mat3 corr = mul(mul(rotZ(az), rotX(ax)), rotY(ay));
        Mat3 mount;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                mount.m[r][c] = params.lensPose[i].mount[r * 3 + c];
        m_lens[i].worldToLens = transpose(mul(mount, corr));

        // The video shows a square window of the lens's frame (VideoWindowOf).
        const LensVideoWindow win = VideoWindowOf(e, i);
        const double cxLocal = e.cx - win.x0;
        const double cyLocal = e.cy - win.y0;
        const double sVideoPerSensor = static_cast<double>(streamW) / win.side;
        const double sVideoPerCrop = static_cast<double>(streamW) / e.focalRefW;
        m_lens[i].model = params.lensModel;
        m_lens[i].xi = e.xi;
        m_lens[i].k5 = params.thetaK5[i];
        const double radialScale = params.modelCorrection.radialScale * params.seam.radialScale;
        m_lens[i].fx = e.fx * sVideoPerCrop * radialScale;
        m_lens[i].fy = e.fy * sVideoPerCrop * radialScale;
        m_lens[i].cx = cxLocal * sVideoPerSensor;
        m_lens[i].cy = cyLocal * sVideoPerSensor;
        if (i == 1) {
            m_lens[i].cx +=
                (params.modelCorrection.lens1Centre[0] + params.seam.lens1Centre[0]) * streamW;
            m_lens[i].cy +=
                (params.modelCorrection.lens1Centre[1] + params.seam.lens1Centre[1]) * streamW;
        }
        for (int k = 0; k < 4; ++k) {
            m_lens[i].k[k] = e.k[k];
            m_lens[i].s[k] = e.s[k];
        }
        m_lens[i].p[0] = e.p[0];
        m_lens[i].p[1] = e.p[1];
        m_lens[i].pr[0] = e.pr[0];
        m_lens[i].pr[1] = e.pr[1];
    }

    // The circle edge sits at half the usable FOV, and the seam band must end
    // inside it (with lens guards past ~97.5 deg is the guard's rim). Where
    // the video frame cuts a lens's circle short, the frame's edge is the
    // picture's: a lens sampled past it drops out of the blend at once, and
    // that step shows as a line along the seam. The ONE R's frame ends at
    // ~94 deg off axis on four sides (its circle at ~98), the ONE X2's at
    // ~93.5, the X4's 8K at ~96.
    const double circleRad = 0.5 * params.fovDeg * kDeg;
    const double frameRad =
        std::min(frameEdgeThetaRad(0, circleRad), frameEdgeThetaRad(1, circleRad));
    const double halfFovDeg =
        std::min(0.5 * params.fovDeg, frameRad / kDeg + StitchParams::kSeamMarginDeg);
    m_thetaRefRad = std::max(halfFovDeg * kDeg, 1e-3);
    const double featherDeg = std::clamp(halfFovDeg - params.seamDeg - StitchParams::kSeamMarginDeg,
                                         1.0, params.featherDeg);
    m_bandRad = std::max(featherDeg * kDeg, 1e-4);
    m_thetaMaxRad = (params.seamDeg + featherDeg + 2.0) * kDeg;

    m_outRot = mul(mul(rotY(params.outYawDeg * kDeg), rotX(params.outPitchDeg * kDeg)),
                   rotZ(params.outRollDeg * kDeg));

    // Seam frame: the lenses' common axis (lens 0's optical axis, the third
    // row of its worldToLens, against lens 1's), and a basis of the seam
    // plane with u as close to world up as the axis allows.
    {
        const double *z0 = m_lens[0].worldToLens.m[2];
        const double *z1 = m_lens[1].worldToLens.m[2];
        m_seamAxis = normalize(Vec3{z0[0] - z1[0], z0[1] - z1[1], z0[2] - z1[2]});
        const Vec3 &a = m_seamAxis;
        Vec3 ref{0, 1, 0};
        if (std::fabs(a.y) > 0.9)
            ref = Vec3{1, 0, 0};
        const double d = ref.x * a.x + ref.y * a.y + ref.z * a.z;
        m_seamU = normalize(Vec3{ref.x - d * a.x, ref.y - d * a.y, ref.z - d * a.z});
        const Vec3 &u = m_seamU;
        m_seamV = Vec3{a.y * u.z - a.z * u.y, a.z * u.x - a.x * u.z, a.x * u.y - a.y * u.x};
    }
    // Lens 1 sits |tz| behind lens 0 along the axis (docs/formats/insta360-x5.md,
    // offset_v3 fields 8-10); the lateral tx/ty (< 1 mm) are ignored.
    double baseline = std::fabs(params.baselineM);
    if (baseline == 0.0)
        baseline = std::fabs(cal.lensesExt[1].tz - cal.lensesExt[0].tz);
    if (baseline <= 0.0 || baseline > 0.2)
        baseline = 0.032;
    m_halfBaseline = (params.baselineM < 0.0 ? -0.5 : 0.5) * baseline;
    // The depth shift pushes a lens's ray outward by up to a few degrees;
    // let it sample up to the circle edge (the edge weight fades it there).
    if (params.depthSeam)
        m_thetaMaxRad = std::max(m_thetaMaxRad, m_thetaRefRad);

    buildMaskTable();
    m_ready = true;
    return true;
}

void FisheyeStitcher::buildMaskTable()
{
    m_hasMask = !m_params.lensMask[0].empty() || !m_params.lensMask[1].empty();
    if (!m_hasMask)
        return;
    // Per bin and lens, walking from the lens's own side of the seam
    // outwards, the elevation where its picture first shows its mask; the
    // most cautious of a few azimuths across the bin. Past where the lens is
    // sampled at all (project's reach) nothing is masked.
    constexpr int kSub = 5;
    constexpr double kStepRad = 0.05 * kDeg;
    const double reach = m_thetaMaxRad - m_thetaSeamRad + 2.0 * kDeg;
    auto masked = [&](int i, const Vec3 &dir, bool &seen) {
        double u, v, theta;
        seen = project(i, dir, u, v, theta);
        if (!seen || m_params.lensMask[i].empty())
            return false;
        const double az = std::atan2(v - m_lens[i].cy, u - m_lens[i].cx);
        return theta > m_params.lensMask[i].clearRadAt(az);
    };
    for (int b = 0; b < kSeamDepthBins; ++b) {
        double lo = -0.5 * kPi, hi = 0.5 * kPi;
        for (int s = 0; s < kSub; ++s) {
            const double phi = (b + (s + 0.5) / kSub) * (2.0 * kPi / kSeamDepthBins);
            for (double e = reach; e > -reach; e -= kStepRad) { // lens 0: from its side down
                bool seen;
                if (masked(0, seamDir(phi, e), seen)) {
                    lo = std::max(lo, e);
                    break;
                }
                if (!seen && e < 0.0)
                    break;
            }
            for (double e = -reach; e < reach; e += kStepRad) { // lens 1: from its side up
                bool seen;
                if (masked(1, seamDir(phi, e), seen)) {
                    hi = std::min(hi, e);
                    break;
                }
                if (!seen && e > 0.0)
                    break;
            }
        }
        m_clear[b][0] = static_cast<float>(lo);
        m_clear[b][1] = static_cast<float>(hi);
    }
}

bool FisheyeStitcher::lensClear(int lens, const Vec3 &dir) const
{
    if (!m_hasMask)
        return true;
    double e, t;
    int i0, i1;
    seamPosition(dir, e, i0, i1, t);
    if (lens == 0)
        return e > std::max(m_clear[i0][0], m_clear[i1][0]);
    return e < std::min(m_clear[i0][1], m_clear[i1][1]);
}

void FisheyeStitcher::clearFade(const Vec3 &dir, double w[2]) const
{
    if (!m_hasMask)
        return;
    double e, t;
    int i0, i1;
    seamPosition(dir, e, i0, i1, t);
    const double lo = std::max(m_clear[i0][0], m_clear[i1][0]);
    const double hi = std::min(m_clear[i0][1], m_clear[i1][1]);
    double s0, s1;
    if (hi <= lo) {
        s0 = e > 0.5 * (lo + hi) ? 1.0 : 0.0;
        s1 = 1.0 - s0;
    } else {
        const double ramp = std::min(kLensMaskRampDeg * kDeg, 0.5 * (hi - lo));
        auto smooth = [](double x) {
            return x <= 0.0 ? 0.0 : x >= 1.0 ? 1.0 : x * x * (3.0 - 2.0 * x);
        };
        s0 = smooth((e - lo) / ramp);
        s1 = smooth((hi - e) / ramp);
        if (s0 >= 1.0 && s1 >= 1.0)
            return;
    }
    const double w0 = w[0], w1 = w[1];
    w[0] = s0 * (w0 + (1.0 - s1) * w1);
    w[1] = s1 * (w1 + (1.0 - s0) * w0);
}

Vec3 FisheyeStitcher::lensCentre(int lens) const
{
    const double h = lens == 0 ? m_halfBaseline : -m_halfBaseline;
    return {h * m_seamAxis.x, h * m_seamAxis.y, h * m_seamAxis.z};
}

Vec3 FisheyeStitcher::seamDir(double phi, double e) const
{
    const double ce = std::cos(e), se = std::sin(e);
    const double cp = std::cos(phi), sp = std::sin(phi);
    return {ce * (cp * m_seamU.x + sp * m_seamV.x) + se * m_seamAxis.x,
            ce * (cp * m_seamU.y + sp * m_seamV.y) + se * m_seamAxis.y,
            ce * (cp * m_seamU.z + sp * m_seamV.z) + se * m_seamAxis.z};
}

void FisheyeStitcher::seamPosition(const Vec3 &dir, double &e, int &i0, int &i1, double &t) const
{
    const double sa = dir.x * m_seamAxis.x + dir.y * m_seamAxis.y + dir.z * m_seamAxis.z;
    e = std::asin(std::clamp(sa, -1.0, 1.0));
    const double pu = dir.x * m_seamU.x + dir.y * m_seamU.y + dir.z * m_seamU.z;
    const double pv = dir.x * m_seamV.x + dir.y * m_seamV.y + dir.z * m_seamV.z;
    double phi = std::atan2(pv, pu);
    if (phi < 0)
        phi += 2 * kPi;
    const double f = phi / (2 * kPi) * kSeamDepthBins - 0.5;
    const double fl = std::floor(f);
    t = f - fl;
    i0 = (static_cast<int>(fl) + kSeamDepthBins) % kSeamDepthBins;
    i1 = (i0 + 1) % kSeamDepthBins;
}

double FisheyeStitcher::seamQAt(const Vec3 &dir, const float *seamQ) const
{
    if (!m_params.depthSeam || !seamQ)
        return 0.0;
    double e, t;
    int i0, i1;
    seamPosition(dir, e, i0, i1, t);
    e = std::fabs(e);
    const double rampRad = m_params.depthRampDeg * kDeg;
    double ramp = 1.0;
    if (e >= m_bandRad + rampRad)
        return 0.0;
    if (e > m_bandRad)
        ramp = 0.5 * (1.0 + std::cos(kPi * (e - m_bandRad) / rampRad));
    return ramp * (seamQ[i0] * (1.0 - t) + seamQ[i1] * t);
}

Vec3 FisheyeStitcher::lensRay(int lens, const Vec3 &dir, double q) const
{
    if (q == 0.0)
        return dir;
    const Vec3 c = lensCentre(lens);
    return normalize(Vec3{dir.x - q * c.x, dir.y - q * c.y, dir.z - q * c.z});
}

double FisheyeStitcher::seamFadeShare(const Vec3 &dir, const SeamFlowField &f) const
{
    const int C = f.grid.cols;
    if (static_cast<int>(f.fade.size()) != C || C <= 0)
        return 1.0;
    double phi = std::atan2(dir.x * m_seamV.x + dir.y * m_seamV.y + dir.z * m_seamV.z,
                            dir.x * m_seamU.x + dir.y * m_seamU.y + dir.z * m_seamU.z);
    if (phi < 0)
        phi += 2.0 * kPi;
    const double x = f.grid.xOf(phi);
    const double fx = std::floor(x);
    const double a = x - fx;
    const int x0 = ((static_cast<int>(fx) % C) + C) % C;
    const int x1 = (x0 + 1) % C;
    return f.fade[x0] * (1.0 - a) + f.fade[x1] * a;
}

Vec3 FisheyeStitcher::seamFlowRay(int lens, const Vec3 &dir, const SeamFlowField &f) const
{
    const SeamFlowGrid &g = f.grid;
    const double sa = dir.x * m_seamAxis.x + dir.y * m_seamAxis.y + dir.z * m_seamAxis.z;
    if (f.empty() || std::fabs(sa) >= std::sin(static_cast<double>(g.reachRad)))
        return dir;
    const double e = std::asin(sa);
    double phi = std::atan2(dir.x * m_seamV.x + dir.y * m_seamV.y + dir.z * m_seamV.z,
                            dir.x * m_seamU.x + dir.y * m_seamU.y + dir.z * m_seamU.z);
    if (phi < 0)
        phi += 2.0 * kPi;
    const double b = SeamFlowShare(e, g.reachRad);
    const double share = lens == 0 ? b : 1.0 - b;
    float v[4];
    f.at(g.xOf(phi), g.yOf(e), v);
    const float *d = lens == 0 ? v : v + 2; // lens 0 by F10, lens 1 by F01
    return seamDir(phi + share * d[0], e + share * d[1]);
}

StitchGpuParams FisheyeStitcher::gpuParams() const
{
    StitchGpuParams p{};
    for (int i = 0; i < 2; ++i) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                p.worldToLens[i][r * 3 + c] = static_cast<float>(m_lens[i].worldToLens.m[r][c]);
        p.cx[i] = static_cast<float>(m_lens[i].cx);
        p.cy[i] = static_cast<float>(m_lens[i].cy);
        p.xi[i] = static_cast<float>(m_lens[i].xi);
        p.k5[i] = static_cast<float>(m_lens[i].k5);
        p.fx[i] = static_cast<float>(m_lens[i].fx);
        p.fy[i] = static_cast<float>(m_lens[i].fy);
        for (int k = 0; k < 4; ++k) {
            p.kdist[i][k] = static_cast<float>(m_lens[i].k[k]);
            p.sdist[i][k] = static_cast<float>(m_lens[i].s[k]);
        }
        p.pdist[i][0] = static_cast<float>(m_lens[i].p[0]);
        p.pdist[i][1] = static_cast<float>(m_lens[i].p[1]);
        p.prdist[i][0] = static_cast<float>(m_lens[i].pr[0]);
        p.prdist[i][1] = static_cast<float>(m_lens[i].pr[1]);
    }
    p.thetaPoly = m_lens[0].model == LensModel::ThetaPoly ? 1 : 0;
    p.accessory = m_accessory ? 1 : 0;
    for (int k = 0; k < 6; ++k) {
        p.barePoly[k] = static_cast<float>(m_params.barePoly[k]);
        p.accessoryPoly[k] = static_cast<float>(m_params.accessoryPoly[k]);
    }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            p.outRot[r * 3 + c] = static_cast<float>(m_outRot.m[r][c]);
    p.thetaRef = static_cast<float>(m_thetaRefRad);
    p.seamRad = static_cast<float>(m_thetaSeamRad);
    p.bandRad = static_cast<float>(m_bandRad);
    p.thetaMaxRad = static_cast<float>(m_thetaMaxRad);
    p.edgeStartFrac = static_cast<float>(m_params.edgeStartFrac);
    p.edgeEndFrac = static_cast<float>(m_params.edgeEndFrac);
    for (int c = 0; c < 3; ++c) {
        p.lensColour[c] = static_cast<float>(m_params.lensColour.logRatio[c]);
        p.lensColourSlope[c] = static_cast<float>(m_params.lensColour.slope[c] / kDeg);
    }
    p.fisheyeW = m_streamW;
    p.fisheyeH = m_streamH;
    p.depthActive = m_params.depthSeam ? 1 : 0;
    const Vec3 *basis[3] = {&m_seamAxis, &m_seamU, &m_seamV};
    float *dst[3] = {p.seamAxis, p.seamU, p.seamV};
    for (int b = 0; b < 3; ++b) {
        dst[b][0] = static_cast<float>(basis[b]->x);
        dst[b][1] = static_cast<float>(basis[b]->y);
        dst[b][2] = static_cast<float>(basis[b]->z);
    }
    p.halfBaseline = static_cast<float>(m_halfBaseline);
    p.depthRampRad = static_cast<float>(m_params.depthRampDeg * kDeg);
    p.maskActive = m_hasMask ? 1 : 0;
    if (m_hasMask)
        std::memcpy(p.seamClear, m_clear, sizeof p.seamClear);
    return p;
}

namespace {
// MEI radial term g(theta) = [sin(theta) / (cos(theta) + xi)] * radialPoly, i.e.
// the sampled radius (in units of fx) as a function of off-axis angle for the
// rotationally-symmetric part of the Mei model.
double meiRadial(double theta, double xi, const double k[4])
{
    const double st = std::sin(theta), ct = std::cos(theta);
    const double denom = ct + xi;
    if (denom < 1e-6)
        return 1e9;
    const double rho = st / denom; // = sqrt(x^2 + y^2) before distortion
    const double r2 = rho * rho, r4 = r2 * r2;
    const double radial = 1.0 + k[0] * r2 + k[1] * r4 + k[2] * r2 * r4 + k[3] * r4 * r4;
    return rho * radial;
}

// The theta-polynomial's theta_d(theta): the sampled radius in units of fx.
double thetaPolyRadial(double theta, const double k[4], double k5)
{
    const double t2 = theta * theta;
    return theta * (1.0 + t2 * (k[0] + t2 * (k[1] + t2 * (k[2] + t2 * (k[3] + t2 * k5)))));
}

// The sampled radius of lens L at off-axis angle theta, before the
// tangential terms, in units of fx.
double lensRadial(const LensProjection &L, double theta)
{
    return L.model == LensModel::ThetaPoly ? thetaPolyRadial(theta, L.k, L.k5)
                                           : meiRadial(theta, L.xi, L.k);
}
} // namespace

double FisheyeStitcher::frameEdgeThetaRad(int i, double circleRad) const
{
    // Per azimuth, the off-axis angle where the lens's sample point reaches
    // the frame's edge (the stitch's in-frame test: 0 .. size - 1),
    // bisected between the axis and the circle's edge; the smallest over the
    // azimuths. A circle inside its frame gives circleRad.
    const Mat3 lensToWorld = transpose(m_lens[i].worldToLens);
    const auto inFrame = [&](double theta, double phi) {
        const Vec3 d{std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi),
                     std::cos(theta)};
        double u, v, th;
        return projectUnbounded(i, apply(lensToWorld, d), u, v, th) && u >= 0.0 && v >= 0.0 &&
               u <= m_streamW - 1.0 && v <= m_streamH - 1.0;
    };
    constexpr int kAzimuths = 720;
    double edge = circleRad;
    for (int a = 0; a < kAzimuths; ++a) {
        const double phi = 2.0 * kPi * a / kAzimuths;
        double lo = 0.0, hi = edge;
        if (inFrame(hi, phi))
            continue;
        for (int k = 0; k < 40; ++k) {
            const double mid = 0.5 * (lo + hi);
            (inFrame(mid, phi) ? lo : hi) = mid;
        }
        edge = std::min(edge, lo);
    }
    return edge;
}

double FisheyeStitcher::accessoryScale(double theta) const
{
    if (!m_accessory)
        return 1.0;
    const double *b = m_params.barePoly;
    const double *a = m_params.accessoryPoly;
    const double t = std::max(theta / kDeg, 1e-3);
    double pb = 0, pa = 0;
    for (int i = 5; i >= 0; --i) {
        pb = pb * t + b[i];
        pa = pa * t + a[i];
    }
    return pb > 1e-9 && pa > 0 ? pa / pb : 1.0;
}

double FisheyeStitcher::radiusForTheta(double theta) const
{
    // Normalised so it returns ~1 at thetaRef (the FOV edge), which is what
    // circleEdgeWeight() expects. Uses lens 0's intrinsics (the two lenses
    // differ only marginally, and this only drives edge feather).
    const double tref = std::max(m_thetaRefRad, 1e-3);
    const double ref = lensRadial(m_lens[0], tref) * accessoryScale(tref);
    return ref > 1e-9 ? lensRadial(m_lens[0], theta) * accessoryScale(theta) / ref : 0.0;
}

bool FisheyeStitcher::project(int i, const Vec3 &world, double &u, double &v, double &theta) const
{
    // Past the reach, out early: most of the sphere is, for each lens.
    const Vec3 d = normalize(apply(m_lens[i].worldToLens, world));
    theta = std::acos(std::clamp(d.z, -1.0, 1.0));
    if (theta > m_thetaMaxRad)
        return false;
    return projectUnbounded(i, world, u, v, theta);
}

bool FisheyeStitcher::projectUnbounded(int i, const Vec3 &world, double &u, double &v,
                                       double &theta) const
{
    const Vec3 d = normalize(apply(m_lens[i].worldToLens, world));
    theta = std::acos(std::clamp(d.z, -1.0, 1.0));

    const LensProjection &L = m_lens[i];
    // Calibration image axes (u right, v down): our lens frame has both
    // flipped. See LensProjection.
    double x, y, r2, radial;
    if (L.model == LensModel::ThetaPoly) {
        const double td = thetaPolyRadial(theta, L.k, L.k5);
        const double rho = std::hypot(d.x, d.y);
        const double sc = rho > 1e-12 ? td / rho : 0.0;
        x = -d.x * sc;
        y = -d.y * sc;
        r2 = td * td;
        radial = 1.0;
    } else {
        const double denom = d.z + L.xi;
        if (denom < 1e-6)
            return false;
        x = -d.x / denom;
        y = -d.y / denom;
        r2 = x * x + y * y;
        const double r4 = r2 * r2;
        const double *k = L.k;
        radial = 1.0 + k[0] * r2 + k[1] * r4 + k[2] * r2 * r4 + k[3] * r4 * r4;
    }
    const double r4 = r2 * r2;
    double xd =
        x * radial + 2 * L.p[0] * x * y + L.p[1] * (r2 + 2 * x * x) + L.s[0] * r2 + L.s[1] * r4;
    double yd =
        y * radial + L.p[0] * (r2 + 2 * y * y) + 2 * L.p[1] * x * y + L.s[2] * r2 + L.s[3] * r4;
    if (L.pr[0] != 0 || L.pr[1] != 0) {
        xd += r2 * (2 * L.pr[0] * x * y + L.pr[1] * (r2 + 2 * x * x));
        yd += r2 * (L.pr[0] * (r2 + 2 * y * y) + 2 * L.pr[1] * x * y);
    }
    const double acc = accessoryScale(theta);
    u = L.cx + L.fx * xd * acc;
    v = L.cy + L.fy * yd * acc;
    return true;
}

namespace {
// Feather weight for a lens near the seam: full up to (seam - band), ramping to
// 0 at (seam + band).
double seamWeight(double theta, double seamRad, double bandRad)
{
    if (theta <= seamRad - bandRad)
        return 1.0;
    if (theta >= seamRad + bandRad)
        return 0.0;
    const double t = (theta - (seamRad - bandRad)) / (2 * bandRad);
    return 0.5 * (1.0 + std::cos(kPi * t));
}

// Weight for a lens as its sample radius approaches the imaged circle edge:
// full up to `startFrac`, cosine ramp to 0 by `endFrac` (r/radius units).
double circleEdgeWeight(double rr, double startFrac, double endFrac)
{
    if (rr <= startFrac)
        return 1.0;
    if (rr >= endFrac || endFrac <= startFrac)
        return rr >= endFrac ? 0.0 : 1.0;
    const double t = (rr - startFrac) / (endFrac - startFrac);
    return 0.5 * (1.0 + std::cos(kPi * t));
}
} // namespace

double FisheyeStitcher::seamBlendWeight(int lens, const Vec3 &dir) const
{
    const double *z = m_lens[lens].worldToLens.m[2]; // the lens's optical axis
    const double c = z[0] * dir.x + z[1] * dir.y + z[2] * dir.z;
    return seamWeight(std::acos(std::clamp(c, -1.0, 1.0)), m_thetaSeamRad, m_bandRad);
}

void FisheyeStitcher::seamBlendWeights(const Vec3 &dir, const SeamBlend *blend, double w[2],
                                       const SeamFlowField *fadeField) const
{
    double e = 0, t = 0;
    int i0 = 0, i1 = 0;
    if (blend)
        seamPosition(dir, e, i0, i1, t);
    if (!blend || blend->fade[i0] <= 0.0f || blend->fade[i1] <= 0.0f) {
        w[0] = seamBlendWeight(0, dir);
        w[1] = seamBlendWeight(1, dir);
        return;
    }
    // The cross-fade's cosine ramp (seamWeight), centred on the bin's cut
    // with its own half-width; the two weights add up to 1.
    const double cut = blend->cut[i0] * (1.0 - t) + blend->cut[i1] * t;
    double fade = blend->fade[i0] * (1.0 - t) + blend->fade[i1] * t;
    if (fadeField && !fadeField->fade.empty())
        fade = std::max(fade, SeamFadeRad(seamFadeShare(dir, *fadeField), m_bandRad));
    const double x = (e - cut) / fade;
    w[0] = x >= 1.0 ? 1.0 : x <= -1.0 ? 0.0 : 0.5 * (1.0 + std::sin(0.5 * kPi * x));
    w[1] = 1.0 - w[0];
}

void FisheyeStitcher::lensLogGains(const Vec3 &dir, const SeamBlend *blend, double lg[2][3],
                                   double veil[2][3]) const
{
    for (int i = 0; i < 2; ++i)
        for (int c = 0; c < 3; ++c)
            veil[i][c] = 0.0;
    const double sa = dir.x * m_seamAxis.x + dir.y * m_seamAxis.y + dir.z * m_seamAxis.z;
    double residual[3] = {0, 0, 0}, L[3];
    if (blend)
        for (int c = 0; c < 3; ++c)
            residual[c] = blend->colour[c];
    LensColourLog(m_params.lensColour, std::asin(std::clamp(sa, -1.0, 1.0)), m_bandRad, residual,
                  L);
    if (blend) {
        // The local correction and the veiling light round the seam, in the
        // band and faded out past it; the sum bounded as the rest.
        double e, t;
        int i0, i1;
        seamPosition(dir, e, i0, i1, t);
        e = std::fabs(e);
        const double rampRad = kLensColourLocalRampDeg * kDeg;
        if (e < m_bandRad + rampRad) {
            const double a =
                e > m_bandRad ? 0.5 * (1.0 + std::cos(kPi * (e - m_bandRad) / rampRad)) : 1.0;
            for (int c = 0; c < 3; ++c) {
                L[c] = std::clamp(
                    L[c] + a * (blend->local[i0][c] * (1.0 - t) + blend->local[i1][c] * t),
                    -kLensColourMaxLog, kLensColourMaxLog);
                const double v = a * (blend->veil[i0][c] * (1.0 - t) + blend->veil[i1][c] * t);
                veil[0][c] = std::max(v, 0.0);
                veil[1][c] = std::max(-v, 0.0);
            }
        }
    }
    for (int c = 0; c < 3; ++c) {
        lg[0][c] = -0.5 * L[c];
        lg[1][c] = 0.5 * L[c];
    }
}

void FisheyeStitcher::seamColourLog(const Vec3 &dir, const float *table, double L[3]) const
{
    double e, t;
    int i0, i1;
    seamPosition(dir, e, i0, i1, t);
    const double a = SeamColourFade(e);
    for (int c = 0; c < 3; ++c)
        L[c] = a * (table[i0 * 3 + c] * (1.0 - t) + table[i1 * 3 + c] * t);
}

void FisheyeStitcher::seamVeil(const Vec3 &dir, const float *table, double veil[2][3]) const
{
    for (int i = 0; i < 2; ++i)
        for (int c = 0; c < 3; ++c)
            veil[i][c] = 0.0;
    double e, t;
    int i0, i1;
    seamPosition(dir, e, i0, i1, t);
    e = std::fabs(e);
    const double rampRad = kLensColourLocalRampDeg * kDeg;
    if (e >= m_bandRad + rampRad)
        return;
    const double a = e > m_bandRad ? 0.5 * (1.0 + std::cos(kPi * (e - m_bandRad) / rampRad)) : 1.0;
    for (int c = 0; c < 3; ++c) {
        const double v = a * (table[i0 * 3 + c] * (1.0 - t) + table[i1 * 3 + c] * t);
        veil[0][c] = std::max(v, 0.0);
        veil[1][c] = std::max(-v, 0.0);
    }
}

double FisheyeStitcher::edgeWeight(double thetaRad) const
{
    return circleEdgeWeight(radiusForTheta(thetaRad), m_params.edgeStartFrac, m_params.edgeEndFrac);
}

void FisheyeStitcher::renderEquirect(const Image &lens0, const Image &lens1, Image &out,
                                     const float *seamQ, const SeamBlend *blend,
                                     const BlurQuadFrame *blur, int blurCount,
                                     const float *seamColour, const SeamFlowField *flow,
                                     const float *seamVeil) const
{
    if (flow && flow->empty())
        flow = nullptr;
    if (!m_ready || out.w <= 0 || out.h <= 0)
        return;

    const int W = out.w, H = out.h;
    const Image *lim[2] = {&lens0, &lens1};

    // Lens i's sample position and blend weight for world dir `dir`: the
    // seam feather `ws` (from dir itself), the circle edge from the ray
    // actually sampled. False = no contribution.
    auto sampleAt = [&](int i, const Vec3 &ray, double ws, double &u, double &v, double &w) {
        w = ws;
        if (w <= 0.0)
            return false;
        double theta;
        if (!project(i, ray, u, v, theta))
            return false;
        if (u < 0 || v < 0 || u > lim[i]->w - 1.0 || v > lim[i]->h - 1.0)
            return false;
        w *= edgeWeight(theta);
        return w > 0.0;
    };

    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    std::atomic<int> nextRow{0};

    // The fade between the lenses: the depth-aware seam's cut, or with the
    // new stitcher's seam colour blend the narrow fade its veiling light
    // widens (SeamVeilFade), else the plain cross-fade.
    const bool narrow = !m_params.depthSeam && seamVeil && flow && !flow->fade.empty();
    SeamBlend veilFade;
    if (narrow)
        SeamVeilFade(seamVeil, m_bandRad, veilFade);
    const SeamBlend *fade = m_params.depthSeam ? blend : narrow ? &veilFade : nullptr;

    // The blended lenses at stitch-world direction `dir`, [0, 255].
    auto shade = [&](const Vec3 &dir, double rgb[3]) {
        const double q = seamQAt(dir, seamQ);
        double ws[2], lg[2][3], veil[2][3];
        seamBlendWeights(dir, fade, ws, narrow ? flow : nullptr);
        clearFade(dir, ws);
        lensLogGains(dir, m_params.depthSeam ? blend : nullptr, lg, veil);
        if (seamVeil)
            this->seamVeil(dir, seamVeil, veil);
        if (seamColour) {
            double L[3];
            seamColourLog(dir, seamColour, L);
            for (int c = 0; c < 3; ++c) {
                lg[0][c] -= 0.5 * L[c];
                lg[1][c] += 0.5 * L[c];
            }
        }
        double acc[3] = {0, 0, 0};
        double wsum = 0;
        auto add = [&](int i, const Vec3 &ray, double weight) {
            double u, v, w;
            if (!sampleAt(i, ray, weight, u, v, w))
                return;
            const auto s = lim[i]->sample(u, v);
            for (int c = 0; c < 3; ++c) {
                const double v = LensVeilRemove(s[c], veil[i][c]);
                acc[c] += w * LensColourGain(lg[i][c], v) * v;
            }
            wsum += w;
        };
        // Each lens's ray, shifted by the depth-aware seam or the seam flow.
        for (int i = 0; i < 2; ++i)
            if (ws[i] > 0.0)
                add(i, flow ? seamFlowRay(i, dir, *flow) : lensRay(i, dir, q), ws[i]);
        // The seam flow can move a sample past what its lens sees, where the
        // narrow fade asks no other lens: either lens then, whatever the fade
        // says, at its own share of the flow (both show the same thing
        // there), else at the template's geometry.
        for (int k = 0; k < 2 && flow && wsum <= 1e-6; ++k) {
            acc[0] = acc[1] = acc[2] = wsum = 0;
            for (int i = 0; i < 2; ++i)
                if (lensClear(i, dir))
                    add(i, k == 0 ? seamFlowRay(i, dir, *flow) : dir, 1.0);
        }
        for (int c = 0; c < 3; ++c)
            rgb[c] = wsum > 1e-6 ? acc[c] / wsum : 0.0;
    };

    // The blur's cell colours first (the stitch's pass 5): the mean of each
    // cell's taps, rendered through outRot as the quads are in the sphere
    // frame. One job per cell.
    std::vector<double> blurCells(
        static_cast<size_t>(std::max(blurCount, 0)) * kBlurCellsPerQuad * 3, 0.0);
    {
        std::atomic<int> nextCell{0};
        const int jobs = std::max(blurCount, 0) * kBlurCellsPerQuad;
        auto cellWorker = [&] {
            for (int j = nextCell.fetch_add(1); j < jobs; j = nextCell.fetch_add(1)) {
                const int k = j / kBlurCellsPerQuad, cell = j % kBlurCellsPerQuad;
                if (cell >= blurCellCount(blur[k]))
                    continue;
                double sum[3] = {0, 0, 0};
                for (int ti = 0; ti < kBlurCellTaps; ++ti)
                    for (int tj = 0; tj < kBlurCellTaps; ++tj) {
                        double td[3], c[3];
                        blurCellTapDir(blur[k], cell, ti, tj, td);
                        shade(apply(m_outRot, Vec3{td[0], td[1], td[2]}), c);
                        for (int ch = 0; ch < 3; ++ch)
                            sum[ch] += c[ch];
                    }
                for (int ch = 0; ch < 3; ++ch)
                    blurCells[static_cast<size_t>(j) * 3 + ch] =
                        sum[ch] / (kBlurCellTaps * kBlurCellTaps);
            }
        };
        if (jobs > 0) {
            std::vector<std::thread> pool;
            pool.reserve(hw);
            for (unsigned i = 0; i < hw; ++i)
                pool.emplace_back(cellWorker);
            for (auto &t : pool)
                t.join();
        }
    }

    auto worker = [&] {
        for (int y = nextRow.fetch_add(1); y < H; y = nextRow.fetch_add(1)) {
            const double lat = (0.5 - (y + 0.5) / H) * kPi;
            const double cl = std::cos(lat), sl = std::sin(lat);
            for (int x = 0; x < W; ++x) {
                const double lon = ((x + 0.5) / W - 0.5) * 2.0 * kPi;
                const Vec3 sphere{cl * std::sin(lon), sl, -cl * std::cos(lon)};
                const Vec3 dir = apply(m_outRot, sphere);
                double rgb[3];
                shade(dir, rgb);
                // Privacy blur: the quads are in the sphere frame
                // (fisheye_stitch_common.glsl blurredLenses). Overlapping
                // regions combine as BlurQuads.h says.
                const double sd[3] = {sphere.x, sphere.y, sphere.z};
                double blurRgb[3] = {0, 0, 0}, weightSum = 0, cover = 0;
                for (int k = 0; k < blurCount; ++k) {
                    double s, t;
                    if (!blurQuadST(blur[k], sd, s, t))
                        continue;
                    const double w = blurQuadWeight(s, t);
                    if (w <= 0.0)
                        continue;
                    int cell[4];
                    double cw[4], mix[3] = {0, 0, 0};
                    blurCellMix(blur[k], s, t, cell, cw);
                    const double *cells =
                        &blurCells[static_cast<size_t>(k) * kBlurCellsPerQuad * 3];
                    for (int n = 0; n < 4; ++n)
                        for (int ch = 0; ch < 3; ++ch)
                            mix[ch] += cw[n] * cells[cell[n] * 3 + ch];
                    // The first region's colour as it is (a lone region
                    // renders as it always has), later ones into the
                    // weighted mean.
                    for (int ch = 0; ch < 3; ++ch) {
                        if (weightSum > 0.0)
                            blurRgb[ch] += (mix[ch] - blurRgb[ch]) * (w / (weightSum + w));
                        else
                            blurRgb[ch] = mix[ch];
                    }
                    weightSum += w;
                    cover += w - cover * w;
                }
                for (int ch = 0; ch < 3; ++ch)
                    rgb[ch] += (blurRgb[ch] - rgb[ch]) * cover;
                uint8_t *px = &out.rgb[(static_cast<std::size_t>(y) * W + x) * 3];
                for (int c = 0; c < 3; ++c)
                    px[c] = static_cast<uint8_t>(std::clamp(rgb[c] + 0.5, 0.0, 255.0));
            }
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(hw);
    for (unsigned i = 0; i < hw; ++i)
        pool.emplace_back(worker);
    for (auto &t : pool)
        t.join();
}

Image FisheyeStitcher::renderEquirect(const Image &lens0, const Image &lens1, int width,
                                      const float *seamQ, const SeamBlend *blend) const
{
    Image out;
    out.alloc(width, width / 2);
    renderEquirect(lens0, lens1, out, seamQ, blend);
    return out;
}

} // namespace orbiscore
