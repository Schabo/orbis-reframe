#include "SubjectTracker.h"

#include "DataPaths.h"

#include "../core/KeyCurve.h"

#include <orbis-core/stab/GyroStabilizer.h> // orbiscore::leanWindowFromStrength
#include <ReframeRenderer.h>                // exportpipe::RenderRectilinear

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/tracking.hpp>       // TrackerCSRT (contrib)
#include <opencv2/video/tracking.hpp> // TrackerVit, TrackerNano

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <numbers>
#include <utility>

namespace track {

namespace {

constexpr double kPi = std::numbers::pi;

using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

std::string vitPath(const std::string &dir) { return dir + "/vittrack.onnx"; }
std::string nanoBackbonePath(const std::string &dir)
{
    return dir + "/nanotrack_backbone_sim.onnx";
}
std::string nanoHeadPath(const std::string &dir) { return dir + "/nanotrack_head_sim.onnx"; }

std::string modelDirOf(const TrackerParams &p)
{
    return p.modelDir.empty() ? defaultModelDir() : p.modelDir;
}

// A square rectilinear view of the stabilized sphere.
struct Crop {
    double yaw = 0.0, pitch = 0.0, fov = 1.0; // centre (stabilized) + FOV, radians
    int size = 512;

    double tanHalf() const { return std::tan(fov * 0.5); }
    Vec3 pixelToDir(double px, double py) const
    {
        return viewPointToStab(px / size, py / size, yaw, pitch, 0.0, fov, 0.0, 1.0);
    }
    double pxToAngle(double px) const { return 2.0 * std::atan(px / size * tanHalf()); }
    double angleToPx(double ang) const { return std::tan(ang * 0.5) / tanHalf() * size; }
};

cv::Mat renderCrop(const uint8_t *eq, int w, int h, const Crop &c, const float stab[9])
{
    exportpipe::ReframeView v;
    v.pose.yaw = static_cast<float>(c.yaw);
    v.pose.pitch = static_cast<float>(c.pitch);
    v.pose.fov = view::fovFor<double>(static_cast<float>(c.fov), 0.0, 1.0); // rectilinear, square
    v.pose.distortion = 0.0f;
    v.aspect = 1.0f;
    std::copy(stab, stab + 9, v.stab);
    cv::Mat rgba(c.size, c.size, CV_8UC4);
    exportpipe::RenderRectilinear(eq, w, h, rgba.data, c.size, c.size, v);
    cv::Mat bgr;
    cv::cvtColor(rgba, bgr, cv::COLOR_RGBA2BGR);
    return bgr;
}

// How far the box's centre is off the crop's, as a fraction of the crop.
double offCentre(const cv::Rect &box, const Crop &c)
{
    return std::hypot(box.x + box.width * 0.5 - c.size * 0.5,
                      box.y + box.height * 0.5 - c.size * 0.5) /
           c.size;
}

// One OpenCV tracker behind a common init / update(score).
struct Tracker {
    TrackerKind kind = TrackerKind::Csrt;
    std::string modelDir;
    cv::Ptr<cv::Tracker> t;

    void create()
    {
        if (kind == TrackerKind::Vit) {
            cv::TrackerVit::Params p;
            p.net = vitPath(modelDir);
            t = cv::TrackerVit::create(p);
        } else if (kind == TrackerKind::Nano) {
            cv::TrackerNano::Params p;
            p.backbone = nanoBackbonePath(modelDir);
            p.neckhead = nanoHeadPath(modelDir);
            t = cv::TrackerNano::create(p);
        } else {
            t = cv::TrackerCSRT::create();
        }
    }
    void init(const cv::Mat &img, const cv::Rect &box)
    {
        // CSRT gets a fresh object (its init() doesn't reset all state); the
        // ONNX trackers just re-init, so the net isn't reloaded every time.
        if (!t || kind == TrackerKind::Csrt)
            create();
        t->init(img, box);
    }
    // Score in [0,1]; CSRT has none -> 1 on success, 0 on failure.
    double update(const cv::Mat &img, cv::Rect &box)
    {
        const bool ok = t->update(img, box);
        if (kind == TrackerKind::Vit)
            return static_cast<cv::TrackerVit *>(t.get())->getTrackingScore();
        if (kind == TrackerKind::Nano)
            return static_cast<cv::TrackerNano *>(t.get())->getTrackingScore();
        return ok ? 1.0 : 0.0;
    }
};

} // namespace

std::string defaultModelDir()
{
    if (const char *e = std::getenv("ORBIS_TRACK_MODEL_DIR"))
        return e;
    return core::paths::modelDir("vittrack");
}

bool modelsAvailable(const TrackerParams &params)
{
    using core::paths::modelFileUsable;
    const std::string dir = modelDirOf(params);
    switch (params.kind) {
    case TrackerKind::Csrt:
        return true;
    case TrackerKind::Nano:
        return modelFileUsable(nanoBackbonePath(dir)) && modelFileUsable(nanoHeadPath(dir));
    case TrackerKind::Vit:
    case TrackerKind::Hybrid:
        return modelFileUsable(vitPath(dir));
    }
    return false;
}

struct SubjectTracker::Impl {
    TrackerParams p;
    Tracker tracker;  // Hybrid: CSRT
    Tracker verifier; // Hybrid: VitTrack
    Crop crop;
    double tgtYaw = 0.0, tgtPitch = 0.0, tgtW = 0.0, tgtH = 0.0;
    struct VerifyEntry {
        cv::Mat img;
        cv::Rect box;
    };
    std::deque<VerifyEntry> recentGood; // verified crops, oldest first
    // Hybrid, the box's size and centre.
    struct SizeRef {
        VerifyEntry seen;
        int64_t tMs;
        // VitTrack's box on `seen` itself against seen.box: its size as a
        // ratio, its centre's offset in box widths / heights.
        double biasW, biasH, biasX, biasY;
        int steps; // size measurements between the user's box and seen.box
    };
    std::vector<SizeRef> sizeRefs;   // oldest first, the user's box in front
    size_t sizeRef = 0;              // the one measured against now
    double csrtW = 0.0, csrtH = 0.0; // CSRT's own box on the last frame, radians
    // The subject's centre off CSRT's, in widths / heights of the subject's box.
    double offX = 0.0, offY = 0.0;
    // The last frame; CSRT's last init; when sizeRef was last chosen.
    int64_t lastMs = 0, initMs = 0, chosenMs = 0;
    bool keepDebug = false;
    std::vector<uint8_t> debugCrop;
    int debugBox[4] = {0, 0, 0, 0};
    double debugFov = 0.0;
    Timing timing;

    bool hybrid() const { return p.kind == TrackerKind::Hybrid; }
    double fovFor(double sizeRad) const
    {
        return std::clamp(sizeRad * p.fovFactor, p.minFovRad, p.maxFovRad);
    }
    cv::Rect centredBox(const Crop &c) const
    {
        const double w = c.angleToPx(tgtW), h = c.angleToPx(tgtH);
        return cv::Rect(cvRound(c.size * 0.5 - w * 0.5), cvRound(c.size * 0.5 - h * 0.5),
                        std::max(4, cvRound(w)), std::max(4, cvRound(h)));
    }
    Crop verifyCropAt() const
    {
        Crop c;
        c.size = p.verifyCrop;
        c.yaw = tgtYaw;
        c.pitch = tgtPitch;
        c.fov = fovFor(std::max(tgtW, tgtH));
        return c;
    }
    void initTracker(const cv::Mat &img, int64_t tMs)
    {
        tracker.init(img, centredBox(crop));
        csrtW = tgtW;
        csrtH = tgtH;
        offX = offY = 0.0;
        initMs = tMs;
    }
    void addSizeRef(const cv::Mat &img, const cv::Rect &box, int64_t tMs)
    {
        cv::Rect self;
        verifier.init(img, box);
        verifier.update(img, self);
        const int steps = sizeRefs.empty() ? 0 : sizeRefs[sizeRef].steps + 1;
        sizeRefs.push_back({{img, box},
                            tMs,
                            double(std::max(1, self.width)) / box.width,
                            double(std::max(1, self.height)) / box.height,
                            (self.x - box.x + (self.width - box.width) * 0.5) / box.width,
                            (self.y - box.y + (self.height - box.height) * 0.5) / box.height,
                            steps});
    }
    double findRef(const SizeRef &ref, const cv::Mat &cur, const Crop &vc, cv::Rect &box)
    {
        verifier.init(ref.seen.img, ref.seen.box);
        const double score = verifier.update(cur, box);
        return offCentre(box, vc) <= p.verifyOffFrac && !box.empty() ? score : 0.0;
    }
    // Each size is measured from an earlier one, and the errors add up: so
    // against the kept crop with the fewest such steps behind it that VitTrack
    // still finds the subject by, else the one it finds it best by.
    void chooseSizeRef(const cv::Mat &cur, const Crop &vc, int64_t tMs)
    {
        double best = -1.0;
        int steps = 0;
        for (size_t i = 0; i < sizeRefs.size(); ++i) {
            const SizeRef &ref = sizeRefs[i];
            if (i > 0 && double(tMs - ref.tMs) < p.sizeRefMs)
                break;
            const bool trusted = best >= p.sizeTrust;
            if (trusted && ref.steps >= steps)
                continue;
            cv::Rect box;
            const double score = findRef(ref, cur, vc, box);
            if (score >= p.sizeTrust || (!trusted && score > best)) {
                best = score;
                steps = ref.steps;
                sizeRef = i;
            }
        }
        // Room for more: the crop with the most steps goes, of those before
        // the last few seconds.
        if (sizeRefs.size() > 40) {
            size_t drop = 1;
            for (size_t i = 1; i + 8 < sizeRefs.size(); ++i)
                if (i != sizeRef && (drop == sizeRef || sizeRefs[i].steps > sizeRefs[drop].steps))
                    drop = i;
            sizeRefs.erase(sizeRefs.begin() + std::ptrdiff_t(drop));
            sizeRef -= drop < sizeRef;
        }
    }
    // Draws the target's size and centre to what VitTrack finds of the subject in `cur`
    // (the verify crop `vc`, centred on the target).
    void correctSize(const cv::Mat &cur, const Crop &vc, int64_t tMs)
    {
        const bool due = double(tMs - chosenMs) >= p.sizeRefEveryMs;
        if (due) {
            chooseSizeRef(cur, vc, tMs);
            chosenMs = tMs;
        }
        const SizeRef &ref = sizeRefs[sizeRef];
        cv::Rect box;
        const bool found = findRef(ref, cur, vc, box) >= p.sizeScore;
        if (found) {
            const double pull = 1.0 - std::exp(-double(tMs - lastMs) / p.sizePullMs);
            const double w = vc.pxToAngle(box.width / std::pow(ref.biasW, p.sizeUnbias));
            const double h = vc.pxToAngle(box.height / std::pow(ref.biasH, p.sizeUnbias));
            tgtW *= std::pow(w / tgtW, pull);
            tgtH *= std::pow(h / tgtH, pull);
            if (p.centrePullMs > 0.0) {
                const double cpull = 1.0 - std::exp(-double(tMs - lastMs) / p.centrePullMs);
                offX += cpull * ((box.x + box.width * 0.5 - vc.size * 0.5) / vc.angleToPx(tgtW) -
                                 ref.biasX * p.sizeUnbias);
                offY += cpull * ((box.y + box.height * 0.5 - vc.size * 0.5) / vc.angleToPx(tgtH) -
                                 ref.biasY * p.sizeUnbias);
            }
        }
        // Only what is still the subject is kept: a crop of the road, kept
        // once, would be recognised as the road from then on.
        if (due && found)
            addSizeRef(cur, centredBox(vc), tMs);
    }
    void keep(const cv::Mat &img, const cv::Rect &box)
    {
        if (!keepDebug)
            return;
        debugCrop.assign(img.data, img.data + img.total() * img.elemSize());
        debugBox[0] = box.x;
        debugBox[1] = box.y;
        debugBox[2] = box.width;
        debugBox[3] = box.height;
        debugFov = crop.fov;
    }
};

SubjectTracker::SubjectTracker(const TrackerParams &params)
    : d(std::make_unique<Impl>())
{
    d->p = params;
    const std::string dir = modelDirOf(params);
    d->tracker.kind = params.kind == TrackerKind::Hybrid ? TrackerKind::Csrt : params.kind;
    d->tracker.modelDir = dir;
    d->verifier.kind = TrackerKind::Vit;
    d->verifier.modelDir = dir;
}

SubjectTracker::~SubjectTracker() = default;

void SubjectTracker::setKeepDebug(bool on) { d->keepDebug = on; }
const std::vector<uint8_t> &SubjectTracker::debugCrop() const { return d->debugCrop; }
const int *SubjectTracker::debugBox() const { return d->debugBox; }
double SubjectTracker::debugFovRad() const { return d->debugFov; }
const SubjectTracker::Timing &SubjectTracker::timing() const { return d->timing; }

bool SubjectTracker::start(const uint8_t *eqRgba, int w, int h, const float stab[9],
                           const Seed &seed, int64_t tMs, std::string &err)
{
    if (!modelsAvailable(d->p)) {
        err = "tracking model not found in " + modelDirOf(d->p);
        return false;
    }
    d->tgtYaw = seed.yaw;
    d->tgtPitch = seed.pitch;
    d->tgtW = std::max(seed.width, 1e-3);
    d->tgtH = std::max(seed.height, 1e-3);
    d->crop = Crop{};
    d->crop.size = d->p.crop;
    d->crop.yaw = d->tgtYaw;
    d->crop.pitch = d->tgtPitch;
    d->crop.fov = d->fovFor(std::max(d->tgtW, d->tgtH));
    d->recentGood.clear();
    d->sizeRefs.clear();
    d->sizeRef = 0;
    d->lastMs = d->chosenMs = tMs;
    d->timing = Timing{};
    try {
        const cv::Mat img = renderCrop(eqRgba, w, h, d->crop, stab);
        d->initTracker(img, tMs);
        d->keep(img, d->centredBox(d->crop));
        if (d->hybrid()) {
            const Crop vc = d->verifyCropAt();
            d->recentGood.push_back({renderCrop(eqRgba, w, h, vc, stab), d->centredBox(vc)});
            d->verifier.create(); // loads the net now, so a bad file fails here
            d->addSizeRef(d->recentGood.back().img, d->recentGood.back().box, tMs);
        }
    } catch (const cv::Exception &e) {
        err = e.what();
        return false;
    }
    return true;
}

TrackSample SubjectTracker::step(const uint8_t *eqRgba, int w, int h, const float stab[9],
                                 int64_t tMs)
{
    Impl &s = *d;
    TrackSample out;
    out.tMs = tMs;

    auto c0 = Clock::now();
    const cv::Mat img = renderCrop(eqRgba, w, h, s.crop, stab);
    s.timing.cropMs += msSince(c0);

    cv::Rect box;
    auto t0 = Clock::now();
    double score = s.tracker.update(img, box);
    s.timing.trackerMs += msSince(t0);
    s.keep(img, box);

    double cx = box.x + box.width * 0.5, cy = box.y + box.height * 0.5;
    if (s.hybrid()) {
        // CSRT always moves the target; VitTrack decides whether to trust it.
        // Its size changes as CSRT's box does, from what it was corrected to.
        const double w1 = s.crop.pxToAngle(std::max(1, box.width));
        const double h1 = s.crop.pxToAngle(std::max(1, box.height));
        s.tgtW *= w1 / s.csrtW;
        s.tgtH *= h1 / s.csrtH;
        s.csrtW = w1;
        s.csrtH = h1;
        cx += s.offX * s.crop.angleToPx(s.tgtW);
        cy += s.offY * s.crop.angleToPx(s.tgtH);
        yawPitchFromDir(s.crop.pixelToDir(cx, cy), s.tgtYaw, s.tgtPitch);
        auto v0 = Clock::now();
        const Crop vc = s.verifyCropAt();
        const cv::Mat cur = renderCrop(eqRgba, w, h, vc, stab);
        // Reference: the verified crop refLag good frames back -- or, while
        // lost, the last good appearance.
        const Impl::VerifyEntry &ref = s.recentGood.front();
        s.verifier.init(ref.img, ref.box);
        cv::Rect vbox;
        const double vs = s.verifier.update(cur, vbox);
        score = offCentre(vbox, vc) <= s.p.verifyOffFrac ? vs : 0.0;
        if (score >= s.p.lostScore) {
            s.recentGood.push_back({cur, s.centredBox(vc)});
            while (static_cast<int>(s.recentGood.size()) > std::max(1, s.p.refLag))
                s.recentGood.pop_front();
            s.correctSize(cur, vc, tMs);
        }
        s.timing.verifyMs += msSince(v0);
    }
    out.score = score;
    out.good = score >= s.p.lostScore;
    if (out.good && !s.hybrid()) {
        yawPitchFromDir(s.crop.pixelToDir(cx, cy), s.tgtYaw, s.tgtPitch);
        s.tgtW = s.crop.pxToAngle(box.width);
        s.tgtH = s.crop.pxToAngle(box.height);
    }

    // Re-centre (same frame, re-rendered) when the subject has drifted
    // off-centre or its size no longer suits the crop FOV, or CSRT's box has
    // got too far from the corrected size. Hybrid follows CSRT even while
    // unverified: the verifier may find it again.
    if (out.good || s.hybrid()) {
        const double offC =
            std::hypot(cx - s.crop.size * 0.5, cy - s.crop.size * 0.5) / s.crop.size;
        const double want = s.fovFor(std::max(s.tgtW, s.tgtH));
        const bool sizeOff = want < s.crop.fov * 0.7 || want > s.crop.fov * 1.4;
        const auto apart = [&s](double a, double b) {
            return std::max(a, b) > s.p.sizeOffRatio * std::min(a, b);
        };
        const bool csrtOff = s.hybrid() && out.good && double(tMs - s.initMs) >= s.p.sizeReinitMs &&
                             (apart(s.tgtW, s.csrtW) || apart(s.tgtH, s.csrtH) ||
                              std::hypot(s.offX, s.offY) > s.p.centreOff);
        if (offC > s.p.recenterFrac || sizeOff || csrtOff || s.p.recenterFrac <= 0.0) {
            s.crop.yaw = s.tgtYaw;
            s.crop.pitch = s.tgtPitch;
            s.crop.fov = want;
            auto r0 = Clock::now();
            const cv::Mat img2 = renderCrop(eqRgba, w, h, s.crop, stab);
            s.timing.cropMs += msSince(r0);
            s.initTracker(img2, tMs);
            out.reinit = true;
            ++s.timing.reinits;
        }
    }

    s.lastMs = tMs;
    out.yaw = s.tgtYaw;
    out.pitch = s.tgtPitch;
    out.size = std::max(s.tgtW, s.tgtH);
    out.width = s.tgtW;
    out.height = s.tgtH;
    return out;
}

// --- path -> keys ---------------------------------------------------------

namespace {

void fillGaps(std::vector<double> &v, const std::vector<bool> &good)
{
    const int n = static_cast<int>(v.size());
    int prev = -1;
    for (int i = 0; i < n; ++i) {
        if (!good[size_t(i)])
            continue;
        if (prev < 0) {
            for (int j = 0; j < i; ++j)
                v[size_t(j)] = v[size_t(i)];
        } else if (i - prev > 1) {
            for (int j = prev + 1; j < i; ++j)
                v[size_t(j)] = v[size_t(prev)] +
                               (v[size_t(i)] - v[size_t(prev)]) * (j - prev) / double(i - prev);
        }
        prev = i;
    }
    if (prev >= 0)
        for (int j = prev + 1; j < n; ++j)
            v[size_t(j)] = v[size_t(prev)];
}

std::vector<double> gaussSmooth(const std::vector<double> &v, double sigmaSamples)
{
    if (sigmaSamples < 0.5)
        return v;
    const int r = static_cast<int>(std::ceil(3.0 * sigmaSamples));
    const int n = static_cast<int>(v.size());
    std::vector<double> out(v.size());
    for (int i = 0; i < n; ++i) {
        double sum = 0.0, wsum = 0.0;
        for (int k = -r; k <= r; ++k) {
            const int j = std::clamp(i + k, 0, n - 1);
            const double g = std::exp(-0.5 * k * k / (sigmaSamples * sigmaSamples));
            sum += g * v[size_t(j)];
            wsum += g;
        }
        out[size_t(i)] = sum / wsum;
    }
    return out;
}

// The curve between key i and the next, at tMs.
PathKey onCurve(const std::vector<PathKey> &k, size_t i, int64_t tMs)
{
    const PathKey &a = k[i], &b = k[i + 1];
    const double span = double(b.tMs - a.tMs);
    const double u = span > 0.0 ? double(tMs - a.tMs) / span : 0.0;
    const auto at = [&](double PathKey::*f) {
        const double d = b.*f - a.*f;
        const double in =
            i > 0 ? keycurve::speedAt(a.*f - k[i - 1].*f, double(a.tMs - k[i - 1].tMs), d, span)
                  : 0.0;
        const double out = i + 2 < k.size() ? keycurve::speedAt(d, span, k[i + 2].*f - b.*f,
                                                                double(k[i + 2].tMs - b.tMs))
                                            : 0.0;
        return a.*f + keycurve::along(u, d, span, in, out);
    };
    return {tMs, at(&PathKey::yaw), at(&PathKey::pitch)};
}

// The path's samples between keys i and i + 1 (`at`: the keys' indices in the
// path) furthest off the curve: how far, and which.
std::pair<double, size_t> worstOff(const std::vector<PathKey> &path, const std::vector<PathKey> &k,
                                   const std::vector<size_t> &at, size_t i)
{
    std::pair<double, size_t> worst{0.0, at[i]};
    for (size_t j = at[i] + 1; j < at[i + 1]; ++j) {
        const PathKey c = onCurve(k, i, path[j].tMs);
        const double e = angleBetween(dirFromYawPitch(path[j].yaw, path[j].pitch),
                                      dirFromYawPitch(c.yaw, c.pitch));
        if (e > worst.first)
            worst = {e, j};
    }
    return worst;
}

// The indices of the samples to keep: where the curve is furthest off, one
// more between two keys until it's within `tol` everywhere, then those the
// curve does without are taken out again.
std::vector<size_t> chooseKeys(const std::vector<PathKey> &path, double tol)
{
    std::vector<size_t> at{0, path.size() - 1};
    const auto keysAt = [&path](const std::vector<size_t> &idx) {
        std::vector<PathKey> k;
        for (const size_t i : idx)
            k.push_back(path[i]);
        return k;
    };
    for (bool added = true; added;) {
        added = false;
        const std::vector<PathKey> k = keysAt(at);
        std::vector<size_t> more;
        for (size_t i = 0; i + 1 < at.size(); ++i) {
            more.push_back(at[i]);
            const auto [off, where] = worstOff(path, k, at, i);
            if (off > tol) {
                more.push_back(where);
                added = true;
            }
        }
        more.push_back(at.back());
        at = std::move(more);
    }
    // A key shapes the curve two moves to either side: only those are looked
    // at again.
    for (size_t i = 1; i + 1 < at.size();) {
        const size_t from = i >= 3 ? i - 3 : 0, to = std::min(at.size(), i + 4);
        std::vector<size_t> near(at.begin() + std::ptrdiff_t(from),
                                 at.begin() + std::ptrdiff_t(to));
        near.erase(near.begin() + std::ptrdiff_t(i - from));
        const std::vector<PathKey> k = keysAt(near);
        bool within = true;
        // The outermost move has a speed from a key not in `near`; it doesn't
        // depend on this key.
        const size_t first = from > 0 ? 1 : 0;
        const size_t last = near.size() - 1 - (to < at.size() ? 1 : 0);
        for (size_t m = first; within && m < last; ++m)
            within = worstOff(path, k, near, m).first <= tol;
        if (within)
            at.erase(at.begin() + std::ptrdiff_t(i));
        else
            ++i;
    }
    return at;
}

} // namespace

PathKey alongKeys(const std::vector<PathKey> &keys, int64_t tMs)
{
    if (tMs <= keys.front().tMs || keys.size() < 2)
        return {tMs, keys.front().yaw, keys.front().pitch};
    if (tMs >= keys.back().tMs)
        return {tMs, keys.back().yaw, keys.back().pitch};
    const auto next = std::upper_bound(keys.begin(), keys.end(), tMs,
                                       [](int64_t t, const PathKey &k) { return t < k.tMs; });
    return onCurve(keys, size_t(next - keys.begin()) - 1, tMs);
}

std::vector<PathKey> reduceToKeys(const std::vector<TrackSample> &samples, double fps,
                                  const ReduceParams &params, std::vector<PathKey> *smoothed)
{
    const size_t n = samples.size();
    if (n == 0)
        return {};
    std::vector<double> y(n), p(n);
    std::vector<bool> good(n);
    for (size_t i = 0; i < n; ++i) {
        y[i] = samples[i].yaw;
        p[i] = samples[i].pitch;
        good[i] = samples[i].good;
    }
    for (size_t i = 1; i < n; ++i) { // unwrap yaw
        while (y[i] - y[i - 1] > kPi)
            y[i] -= 2.0 * kPi;
        while (y[i] - y[i - 1] < -kPi)
            y[i] += 2.0 * kPi;
    }
    fillGaps(y, good);
    fillGaps(p, good);
    const double sigma = orbiscore::leanWindowFromStrength(params.smoothStrength) * fps / 3.0;
    const std::vector<double> ys = gaussSmooth(y, sigma), ps = gaussSmooth(p, sigma);

    std::vector<PathKey> path(n);
    for (size_t i = 0; i < n; ++i)
        path[i] = {samples[i].tMs, ys[i], ps[i]};
    std::vector<PathKey> keys;
    if (n == 1)
        keys = path;
    else
        for (const size_t i : chooseKeys(path, params.tolRad))
            keys.push_back(path[i]);
    if (smoothed)
        *smoothed = std::move(path);
    return keys;
}

} // namespace track
