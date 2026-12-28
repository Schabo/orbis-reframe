#include "NativeStitchSource.h"

#include "../core/Log.h"
#include "../core/VaapiDecode.h"    // core::sharedVaapiDevice, decoderChoice
#include "../core/VulkanHwDevice.h" // core::sharedVulkanDevice
#include "ClipSeamAnalysis.h"

#include <orbis-core/stitch/LensModel.h>         // orbiscore::CameraCalibration
#include <orbis-core/stitch/FisheyeProjection.h> // orbiscore::FisheyeStitcher, StitchParams
#include <orbis-core/stitch/EacCubeStitcher.h>   // orbiscore::EacCubeStitcher (in-camera cubemap)
#include <orbis-core/Image.h>                    // orbiscore::Image
#include <orbis-core/media/FisheyeDemux.h>       // orbiscore::FisheyeDemux
#include <orbis-core/stitch/SeamFlow.h>          // SeamFlowStrips, MeasureSeamFlowStrips
#ifdef ORBIS_SEAM_FLOW
#include <orbis-core/stitch/SeamFlowEstimator.h> // orbiscore::SeamFlowEstimator (OpenCV)
#endif
#include <VulkanFisheyeStitcher.h> // render::VulkanFisheyeStitcher

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
}
#include <orbis-core/media/VulkanVideoDecoder.h> // orbiscore::VulkanVideoDecoder (stage 2, GPU decode)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <string>

namespace stitch {

namespace {

// The frame a read gives when it has no picture: empty, its buffer kept.
void NoFrame(Frame &f, const orbiscore::FramePts &pts = {})
{
    f.rgba.clear();
    f.width = 0;
    f.height = 0;
    f.timestamp_ms = pts.ms;
    f.timestamp_us = pts.us;
}

// RGB24 (orbiscore::Image) -> interleaved RGBA (stitch::Frame), opaque alpha.
void ToRgbaFrame(const orbiscore::Image &eq, const orbiscore::FramePts &pts, Frame &f)
{
    f.width = eq.w;
    f.height = eq.h;
    f.timestamp_ms = pts.ms;
    f.timestamp_us = pts.us;
    const size_t n = static_cast<size_t>(eq.w) * static_cast<size_t>(eq.h);
    f.rgba.resize(n * 4);
    const uint8_t *src = eq.rgb.data();
    uint8_t *dst = f.rgba.data();
    for (size_t i = 0; i < n; ++i) {
        dst[i * 4 + 0] = src[i * 3 + 0];
        dst[i * 4 + 1] = src[i * 3 + 1];
        dst[i * 4 + 2] = src[i * 3 + 2];
        dst[i * 4 + 3] = 255;
    }
}

// `next` as the stitch's parameters, where the lenses are in the decoded
// frame kept from `p` (openDecode's, not the stitcher's).
void keepLensRect(orbiscore::StitchGpuParams &p, const orbiscore::StitchGpuParams &next)
{
    float rect[2][4];
    std::memcpy(rect, p.lensRect, sizeof rect);
    p = next;
    std::memcpy(p.lensRect, rect, sizeof rect);
}

render::VulkanLensInput toRenderInput(const orbiscore::VulkanLensFrame &lf)
{
    render::VulkanLensInput in;
    in.image = lf.image;
    in.format = lf.format;
    in.layout = lf.layout;
    in.access = lf.access;
    in.semaphore = lf.semaphore;
    in.semWaitValue = lf.semWaitValue;
    in.width = lf.width;
    in.height = lf.height;
    in.usage = lf.usage;
    return in;
}

// What the decoder's next use of a frame waits for: the frame as it came
// in, until a stitcher call submits work on it -- then that call writes
// what the work signals, also when it fails waiting for the work, which may
// still be running. A caller starts its outcomes here and always hands them
// back.
render::VulkanLensOutcome asIs(const render::VulkanLensInput &in)
{
    return {in.semWaitValue, in.layout, in.access};
}

orbiscore::VulkanLensFrameResult toResult(const render::VulkanLensOutcome &o)
{
    return {o.semSignalValue, o.newLayout, o.newAccess};
}

} // namespace

const orbiscore::LensProfile *LensGuardProfile(const camera::ClipMetadata &clip,
                                               PreviewStitchConfig::LensGuard guard)
{
    const std::optional<orbiscore::LensProfile> *p = nullptr;
    switch (guard) {
    case PreviewStitchConfig::LensGuard::Standard:
        p = &clip.standardGuard;
        break;
    case PreviewStitchConfig::LensGuard::Premium:
        p = &clip.premiumGuard;
        break;
    case PreviewStitchConfig::LensGuard::None:
        break;
    }
    return p && *p ? &**p : nullptr;
}

bool DualFisheyeStitchSetup(const camera::ClipMetadata &clip, PreviewStitchConfig::LensGuard guard,
                            const LensCalibration *calibration, bool modelCorrection,
                            orbiscore::CameraCalibration &calib, orbiscore::StitchParams &params,
                            std::string &err, bool *guardFound)
{
    if (clip.projection != camera::Projection::DualFisheye || clip.lenses.size() != 2) {
        err = "not a dual-fisheye clip";
        return false;
    }
    if (!clip.calibrated) {
        err = "no extended (MEI) lens calibration in the file";
        return false;
    }
    calib.lensesExt = {clip.lenses[0].calibration, clip.lenses[1].calibration};
    for (int i = 0; i < 2; ++i) {
        params.lensPose[i] = clip.lenses[i].pose;
        params.thetaK5[i] = clip.lenses[i].k5;
        params.lensMask[i] = clip.lenses[i].mask;
    }
    params.lensModel = clip.lenses[0].model;
    params.outYawDeg = clip.mountYawDeg;
    params.outPitchDeg = clip.mountPitchDeg;
    params.outRollDeg = clip.mountRollDeg;
    const orbiscore::LensProfile *bare = clip.bareLens ? &*clip.bareLens : nullptr;
    if (calibration && !calibration->matchesFile(calib.lensesExt[0], calib.lensesExt[1])) {
        std::fprintf(stderr,
                     "[stitch] the lens calibration of %s isn't for this file's "
                     "camera calibration; stitching with the file's\n",
                     calibration->created.c_str());
        calibration = nullptr;
    }
    if (calibration) {
        // The guard was over the lenses when the chart was filmed: it is in
        // the calibration, so the lens is taken as it is.
        ApplyLensCalibration(*calibration, calib.lensesExt[0], calib.lensesExt[1]);
        orbiscore::ApplyLensProfile(params, bare, nullptr);
        if (guardFound)
            *guardFound = true;
        return true;
    }
    if (modelCorrection)
        params.modelCorrection = clip.lensCorrection;
    const orbiscore::LensProfile *acc = LensGuardProfile(clip, guard);
    bool found = orbiscore::ApplyLensProfile(params, bare, acc);
    if (guard != PreviewStitchConfig::LensGuard::None && !acc)
        found = false;
    if (guardFound)
        *guardFound = found;
    return true;
}

NativeStitchSource::NativeStitchSource() = default;

// Proxy mode: the camera's preview file runs at its own rate (the X5's at
// 29.97 for a 120 fps clip, the Avata 360's at 25 for 100 fps), and a frame
// or two short. The clip keeps its own frames -- every frame time a full file
// has, so steps, trims, seeks and the timeline work as ever -- each showing
// the proxy frame on screen at that time: the last one at or before it
// (`held`), found by reading on while the next one (`ahead`) is due. The
// proxy's times are the clip's (ClipMetadata::proxySources): both files start
// at the same frame on most cameras (field 24 ties a proxy to its clip), or
// the proxy a few frames earlier, before 0, by camera::Part::proxyLeadUs (the
// DJI Osmo 360 II's). Past the proxy's last frame it holds that.
struct NativeStitchSource::ProxyGrid {
    struct Span {
        int64_t startUs = 0;
        int64_t durationUs = 0;
    };
    std::vector<Span> parts; // the clip's, as its full files have them
    double fps = 0.0;        // the clip's frame rate
    double proxyFrameUs = 0.0;
    int64_t nextUs = 0;   // the clip frame the next read hands out; -1 past the end
    int64_t handedUs = 0; // the clip frame the last read handed out

    // The proxy frames: on the GPU decode path AVFrame pairs, else images.
    AVFrame *held[2] = {};
    AVFrame *ahead[2] = {};
    orbiscore::Image heldImg[2], aheadImg[2];
    bool heldValid = false, aheadValid = false, aheadEnd = false;
    orbiscore::FramePts heldPts, aheadPts;

    ~ProxyGrid() { drop(); }
    void drop()
    {
        for (int i = 0; i < 2; ++i) {
            av_frame_free(&held[i]);
            av_frame_free(&ahead[i]);
        }
        heldImg[0] = heldImg[1] = aheadImg[0] = aheadImg[1] = orbiscore::Image{};
        heldValid = aheadValid = aheadEnd = false;
    }
    // Frame `j` of part `p`, to the microsecond.
    int64_t frameUs(const Span &p, int64_t j) const
    {
        return p.startUs + std::llround(static_cast<double>(j) * 1e6 / fps);
    }
    // The clip's first frame at or after `us` (exact, on the frame times
    // frameUs gives); -1 past its last.
    int64_t frameAtOrAfter(int64_t us) const
    {
        for (const Span &p : parts) {
            if (us >= p.startUs + p.durationUs)
                continue;
            const int64_t local = std::max<int64_t>(0, us - p.startUs);
            int64_t j = static_cast<int64_t>(std::ceil(static_cast<double>(local) * fps * 1e-6));
            while (j > 0 && frameUs(p, j - 1) >= p.startUs + local)
                --j;
            while (frameUs(p, j) < p.startUs + local)
                ++j;
            const int64_t t = frameUs(p, j);
            if (t < p.startUs + p.durationUs)
                return t;
        }
        return -1;
    }
    // Reads on until `held` is the proxy frame on screen at nextUs: `read`
    // fills `ahead` (false at the end, with `err` empty; on error, set).
    // False when there is none.
    template <class Read> bool settle(const Read &read, std::string &err)
    {
        // A proxy frame within half a ms of the clip frame is that frame
        // (the two round their times apart).
        constexpr int64_t kSlackUs = 500;
        for (;;) {
            if (!aheadValid && !aheadEnd) {
                if (read())
                    aheadValid = true;
                else if (!err.empty())
                    return false;
                else
                    aheadEnd = true;
            }
            if (aheadValid && (!heldValid || aheadPts.us <= nextUs + kSlackUs)) {
                for (int i = 0; i < 2; ++i) {
                    av_frame_free(&held[i]);
                    std::swap(held[i], ahead[i]);
                    std::swap(heldImg[i], aheadImg[i]);
                }
                heldPts = aheadPts;
                heldValid = true;
                aheadValid = false;
                continue;
            }
            return heldValid;
        }
    }
    // The handed-out pair's times, then on to the next clip frame. `repeat`:
    // the clip frame before it showed the same proxy frame -- told by the
    // times alone, so a seek and playing on into a frame agree.
    void advance(orbiscore::FramePts *pts, bool &repeat)
    {
        constexpr int64_t kSlackUs = 500; // as settle()'s
        if (pts) {
            pts->ms = orbiscore::MsOfUs(nextUs);
            pts->us = heldPts.us;
        }
        handedUs = nextUs;
        const int64_t prevUs = nextUs - std::llround(1e6 / fps);
        repeat = false;
        for (const Span &p : parts)
            if (nextUs >= p.startUs && nextUs < p.startUs + p.durationUs)
                repeat = prevUs >= p.startUs - kSlackUs && heldPts.us <= prevUs + kSlackUs;
        nextUs = frameAtOrAfter(nextUs + 1);
    }
    // A seek to the first clip frame at or after `fromUs`: where the decoder
    // goes (us), a proxy frame before the clip frame there, so settle()
    // finds the one on screen.
    int64_t seekToUs(int64_t fromUs)
    {
        drop();
        nextUs = frameAtOrAfter(fromUs);
        const int64_t at = nextUs < 0 ? fromUs : nextUs;
        // Before 0 at the clip's start, for a proxy that starts ahead of it.
        return at - std::llround(proxyFrameUs);
    }
};

bool NativeStitchSource::proxyLensSize(const std::vector<orbiscore::ClipPart> &proxies, int &w,
                                       int &h, double &frameUs, std::string &err)
{
    orbiscore::LensDemuxer demux;
    if (!demux.open(
            proxies, [](const auto *, const auto *, auto *, std::string &) { return true; }, err))
        return false;
    const orbiscore::InsvStreamInfo &s = demux.lens(0);
    const orbiscore::LensRect &r0 = proxies[0].lenses[0].rect;
    const orbiscore::LensRect &r1 = proxies[0].lenses[1].rect;
    w = static_cast<int>(std::lround(r0.w * s.width));
    h = static_cast<int>(std::lround(r0.h * s.height));
    // Square fisheyes, both alike: two halves of a 2:1 frame.
    if (w <= 0 || w != h || r1.w != r0.w || r1.h != r0.h || demux.lens(1).width != s.width ||
        demux.lens(1).height != s.height) {
        err = "a " + std::to_string(s.width) + "x" + std::to_string(s.height) +
              " picture, not two lenses side by side";
        return false;
    }
    frameUs = s.fps > 0.0 ? 1e6 / s.fps : 1e6 / 30.0;
    return true;
}

void NativeStitchSource::forgetSeamFrames()
{
    seam_window_.reset();
    seam_colour_window_.reset();
    seam_flow_window_.reset();
    seam_fade_window_.reset();
    if (gpu_)
        gpu_->resetSeamFlow();
}

bool NativeStitchSource::readPairVk(AVFrame *&f0, AVFrame *&f1, orbiscore::FramePts *pts,
                                    std::string &err)
{
    picture_repeat_ = false;
    if (!proxy_) {
        orbiscore::FramePts own;
        if (!pts)
            pts = &own;
        if (!vdec_->readNextPair(f0, f1, pts, err))
            return false;
        last_clip_us_ = pts->us;
        if (stills_)
            forgetSeamFrames();
        return true;
    }
    ProxyGrid &g = *proxy_;
    err.clear();
    if (g.nextUs < 0)
        return false;
    const auto read = [&] { return vdec_->readNextPair(g.ahead[0], g.ahead[1], &g.aheadPts, err); };
    if (!g.settle(read, err))
        return false;
    f0 = av_frame_clone(g.held[0]);
    f1 = av_frame_clone(g.held[1]);
    if (!f0 || !f1) {
        av_frame_free(&f0);
        av_frame_free(&f1);
        err = "out of memory";
        return false;
    }
    g.advance(pts, picture_repeat_);
    last_clip_us_ = g.handedUs;
    return true;
}

bool NativeStitchSource::readPairCpu(orbiscore::Image &a, orbiscore::Image &b,
                                     orbiscore::FramePts *pts, std::string &err)
{
    picture_repeat_ = false;
    if (!proxy_) {
        orbiscore::FramePts own;
        if (!pts)
            pts = &own;
        if (!demux_->readNextPair(a, b, pts, err))
            return false;
        last_clip_us_ = pts->us;
        if (stills_)
            forgetSeamFrames();
        return true;
    }
    ProxyGrid &g = *proxy_;
    err.clear();
    if (g.nextUs < 0)
        return false;
    const auto read = [&] {
        return demux_->readNextPair(g.aheadImg[0], g.aheadImg[1], &g.aheadPts, err);
    };
    if (!g.settle(read, err))
        return false;
    a = g.heldImg[0];
    b = g.heldImg[1];
    g.advance(pts, picture_repeat_);
    last_clip_us_ = g.handedUs;
    return true;
}
NativeStitchSource::~NativeStitchSource()
{
    // Held / kept frames go before the decoder.
    while (!kept_.empty())
        ReleaseKeptPair(kept_.begin()->first);
    proxy_.reset();
    // Tear the GPU stitch down before the decoder: on the all-GPU path the
    // stitcher borrows the decoder's VkDevice.
    gpu_.reset();
    vdec_.reset();
}

bool NativeStitchSource::Open(const std::string &clip_path, const PreviewStitchConfig &config)
{
    while (!kept_.empty())
        ReleaseKeptPair(kept_.begin()->first);
    proxy_.reset();
    vdec_.reset();
    demux_.reset();
    stitcher_.reset();
    cube_.reset();
    gpu_.reset();
    info_ = ClipInfo{};
    last_error_.clear();
    gpu_fallback_ = {};
    gpu_decoder_failed_ = false;
    upload_failed_ = false;
    mixed_coding_ = false;
    decode_failures_ = 0;
    gpu_released_ = false;
    has_proxy_ = false;

    std::string err;
    const auto clip = camera::ReadClipMetadata(clip_path, &err);
    if (!clip) {
        last_error_ = err + ": " + clip_path;
        return false;
    }
    if (clip->projection == camera::Projection::EquiAngularCube)
        return openCube(*clip, config);
    orbiscore::CameraCalibration calib;
    orbiscore::StitchParams params;
    bool guardFound = true;
    const LensCalibration *lensCal = config.lensCalibration ? &*config.lensCalibration : nullptr;
    if (!DualFisheyeStitchSetup(*clip, config.lensGuard, lensCal,
                                config.method == PreviewStitchConfig::Method::New, calib, params,
                                err, &guardFound)) {
        last_error_ = err + ": " + clip_path;
        return false;
    }
    if (!guardFound)
        std::fprintf(stderr, "[NativeStitchSource] no lens-guard profile in the file; "
                             "stitching as a bare lens\n");
    info_.width = clip->lensWidth;
    info_.height = clip->lensHeight;
    info_.fps = clip->fps;
    info_.duration_ms = clip->durationMs;
    stills_ = clip->photoCount > 0;

    // The picture's files: the clip's own, or in proxy mode its preview
    // files, whose lenses are smaller (the calibration, stated at a reference
    // size, scales to them as to the full files).
    lens_sources_ = clip->partSources();
    has_proxy_ = !clip->proxySources().empty();
    int lensW = info_.width, lensH = info_.height;
    if (config.proxy) {
        auto grid = std::make_unique<ProxyGrid>();
        const std::vector<orbiscore::ClipPart> proxies = clip->proxySources();
        if (proxies.empty()) {
            core::log::Info("[NativeStitchSource] no preview file for every part of %s; playing "
                            "the full file\n",
                            clip_path.c_str());
        } else if (proxyLensSize(proxies, lensW, lensH, grid->proxyFrameUs, err)) {
            for (const camera::Part &p : clip->parts)
                grid->parts.push_back({p.startUs, p.durationUs});
            grid->fps = info_.fps > 0.0 ? info_.fps : 30.0;
            lens_sources_ = proxies;
            proxy_ = std::move(grid);
            core::log::Info("[NativeStitchSource] playing from the preview file %s (%dx%d a "
                            "lens)\n",
                            proxies[0].lenses[0].path.c_str(), lensW, lensH);
        } else {
            lensW = info_.width;
            lensH = info_.height;
            core::log::Info("[NativeStitchSource] the preview file of %s doesn't fit (%s); "
                            "playing the full file\n",
                            clip_path.c_str(), err.c_str());
        }
    }

    eq_w_ = config.width > 0 ? config.width : AutoPreviewWidth(lensW, info_.fps);
    eq_h_ = config.width > 0 && config.height > 0 ? config.height : eq_w_ / 2;

    params.depthSeam = config.depthSeam();
    method_ = config.method;
    seam_colour_on_ = config.seamColourBlendOn();
    seam_colour_window_.reset();
    clip_path_ = clip_path;
    lens_guard_ = config.lensGuard;
    lens_calibration_ = config.lensCalibration;
    analysis_dirty_ = true;
    seam_state_ = orbiscore::SeamState{};
    if (!seam_costs_)
        seam_costs_ = std::make_unique<orbiscore::SeamCosts>();
    if (!cut_stats_)
        cut_stats_ = std::make_unique<orbiscore::SeamCutStats>();
    auto stitcher = std::make_unique<orbiscore::FisheyeStitcher>();
    lens_w_ = lensW;
    lens_h_ = lensH;
    if (!stitcher->configure(calib, lensW, lensH, params)) {
        last_error_ = "FisheyeStitcher::configure failed: " + clip_path;
        return false;
    }
    gpu_params_ = stitcher->gpuParams();
    // The seam flow: its grid over the overlap both lenses see, carried in
    // every frame's params for the GPU's strip pass. On the GPU stitch when
    // there is one (settleSeamFlow, once that's known), else with OpenCV.
    seam_flow_on_ = false;
    seam_flow_grid_ = {};
    seam_flow_gpu_ = false;
    seam_flow_window_.reset();
    seam_fade_window_.reset();
    seam_flow_field_.reset();
    if (config.seamFlowOn()) {
        seam_flow_grid_ = orbiscore::SeamFlowGridFor(*stitcher);
        if (!seam_flow_grid_.valid()) {
            core::log::Info("[NativeStitchSource] the lenses share too little round the seam for "
                            "the seam flow; stitching without it\n");
        } else {
            seam_flow_on_ = true;
            gpu_params_.seamFlowCols = seam_flow_grid_.cols;
            gpu_params_.seamFlowRows = seam_flow_grid_.rows;
            gpu_params_.seamFlowStripRad = seam_flow_grid_.stripRad;
            gpu_params_.seamFlowReachRad = seam_flow_grid_.reachRad;
            if (!seam_flow_strips_)
                seam_flow_strips_ = std::make_unique<orbiscore::SeamFlowStrips>();
#ifdef ORBIS_SEAM_FLOW
            if (!seam_flow_estimator_)
                seam_flow_estimator_ = std::make_shared<orbiscore::SeamFlowEstimator>();
#endif
        }
    }
    seam_window_.configure(stitcher->baselineM(), gpu_params_.bandRad);
    seam_window_.setLensColour(params.lensColour);
    calib_ = calib;
    params_ = params;
    stitcher_ = std::move(stitcher);
    seam_flow_wanted_ = seam_flow_on_;
    gpu_released_ = false;
    resume_seek_ = false;
    resume_from_us_ = 0;
    return openDecode();
}

bool NativeStitchSource::openCube(const camera::ClipMetadata &clip,
                                  const PreviewStitchConfig &config)
{
    const std::string &path = clip.path;
    if (clip.lenses.size() != 2) {
        last_error_ = "expected the two cube streams: " + path;
        return false;
    }
    info_.width = clip.lensWidth;
    info_.height = clip.lensHeight;
    info_.fps = clip.fps;
    info_.duration_ms = clip.durationMs;
    // The preview file (.LRV) holds the raw fisheyes, not the cube: the
    // full file always gives the picture.
    lens_sources_ = clip.partSources();
    if (config.proxy)
        core::log::Info("[NativeStitchSource] %s: a cubemap clip plays from its own file\n",
                        path.c_str());
    // A face is a stream's height for 90 deg, so the full sphere is four
    // faces around (AutoPreviewWidth's lens width, here two faces).
    eq_w_ = config.width > 0 ? config.width : AutoPreviewWidth(2 * clip.lensHeight, info_.fps);
    eq_h_ = config.width > 0 && config.height > 0 ? config.height : eq_w_ / 2;
    auto cube = std::make_unique<orbiscore::EacCubeStitcher>();
    const orbiscore::EacLayout &layout = clip.cubeLayout;
    if (!cube->configure(clip.lensWidth, clip.lensHeight, layout, eq_w_, eq_h_)) {
        last_error_ = "the streams (" + std::to_string(clip.lensWidth) + "x" +
                      std::to_string(clip.lensHeight) + ") don't hold the cube layout " +
                      std::to_string(layout.side) + " | " + std::to_string(layout.centre) + " | " +
                      std::to_string(layout.side) + " (overlap " + std::to_string(layout.overlap) +
                      "): " + path;
        return false;
    }

    // Nothing to measure: the camera joined the lenses, and the file's
    // overlap is cross-faded by the map itself.
    params_ = orbiscore::StitchParams{};
    params_.depthSeam = false;
    method_ = config.method;
    seam_colour_on_ = false;
    seam_colour_window_.reset();
    seam_flow_on_ = seam_flow_wanted_ = false;
    seam_flow_grid_ = {};
    seam_flow_gpu_ = false;
    seam_flow_window_.reset();
    seam_fade_window_.reset();
    seam_flow_field_.reset();
    seam_state_ = orbiscore::SeamState{};
    if (!seam_costs_)
        seam_costs_ = std::make_unique<orbiscore::SeamCosts>();
    if (!cut_stats_)
        cut_stats_ = std::make_unique<orbiscore::SeamCutStats>();
    clip_path_ = path;
    lens_guard_ = config.lensGuard;
    lens_calibration_ = config.lensCalibration;
    analysis_dirty_ = true;
    calib_ = orbiscore::CameraCalibration{};
    lens_w_ = clip.lensWidth;
    lens_h_ = clip.lensHeight;

    gpu_params_ = orbiscore::StitchGpuParams{};
    gpu_params_.eacCube = 1;
    gpu_params_.cubeCentre = layout.centre;
    gpu_params_.cubeSide = layout.side;
    gpu_params_.cubeOverlap = layout.overlap;
    gpu_params_.fisheyeW = clip.lensWidth;
    gpu_params_.fisheyeH = clip.lensHeight;
    for (int k = 0; k < 9; ++k) {
        const float id = (k % 4 == 0) ? 1.0f : 0.0f;
        gpu_params_.outRot[k] = id;
        gpu_params_.worldToLens[0][k] = gpu_params_.worldToLens[1][k] = id;
    }
    cube_ = std::move(cube);
    gpu_released_ = false;
    resume_seek_ = false;
    resume_from_us_ = 0;
    return openDecode();
}

bool NativeStitchSource::codingsDiffer(const orbiscore::VulkanVideoDecoder &vdec)
{
    const orbiscore::YcbcrCoding &a = vdec.lens(0).ycbcr;
    const orbiscore::YcbcrCoding &b = vdec.lens(1).ycbcr;
    if (a == b)
        return false;
    const auto text = [](const orbiscore::YcbcrCoding &c) {
        const char *matrix = c.matrix == orbiscore::YcbcrMatrix::Bt601    ? "BT.601"
                             : c.matrix == orbiscore::YcbcrMatrix::Bt2020 ? "BT.2020"
                                                                          : "BT.709";
        return std::string(matrix) + (c.fullRange ? " full range" : " limited range");
    };
    std::fprintf(stderr,
                 "[NativeStitchSource] %s: lens 0 is %s, lens 1 %s; decoding to memory, where "
                 "each is converted by its own\n",
                 clip_path_.c_str(), text(a).c_str(), text(b).c_str());
    mixed_coding_ = true;
    return true;
}

bool NativeStitchSource::adoptLensDecoder(std::unique_ptr<orbiscore::VulkanVideoDecoder> &vdec,
                                          std::string &err)
{
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t qf = 0;
    VkDeviceQueueCreateFlags qflags = 0;
    vdec->deviceHandles(inst, phys, dev, qf, qflags);
    auto gpu = std::make_unique<render::VulkanFisheyeStitcher>();
    // The stitcher's ycbcr conversion is built for one image format, so ask
    // the decoder what it actually produces rather than infer it from the
    // stream's bit depth. A format the stitcher can't sample (or none) fails
    // initAdopt.
    const VkFormat lensFormat = vdec->frameFormat();
    auto ql = vdec->queueLock(qf, 0);
    if (!gpu->initAdopt(inst, phys, dev, qf, qflags,
                        {std::move(ql.lock), std::move(ql.unlock), vdec->deviceKeepAlive(),
                         core::sharedPipelineCache(dev)},
                        err, lensFormat, vdec->lens(0).ycbcr))
        return false;
    vdec_ = std::move(vdec);
    gpu_ = std::move(gpu);
    const auto &lenses = lens_sources_[0].lenses;
    for (int i = 0; i < 2 && i < static_cast<int>(lenses.size()); ++i) {
        const orbiscore::LensRect &r = lenses[i].rect;
        gpu_params_.lensRect[i][0] = static_cast<float>(r.x);
        gpu_params_.lensRect[i][1] = static_cast<float>(r.y);
        gpu_params_.lensRect[i][2] = static_cast<float>(r.w);
        gpu_params_.lensRect[i][3] = static_cast<float>(r.h);
    }
    settleSeamFlow();
    return true;
}

bool NativeStitchSource::DecodesOnCpu() const
{
    return (demux_ && !vaapi_decode_) ||
           (vdec_ && vdec_->decode() == orbiscore::VulkanVideoDecoder::Decode::Cpu);
}

bool NativeStitchSource::openDecode()
{
    gpu_fallback_ = {};
    gpu_fallback_.failures = decode_failures_;
    // Where each lens is in the frame the stitch samples: the decoder's
    // whole frame, or its half of a proxy's (the CPU decode cuts the halves
    // out itself, so its lenses are whole frames).
    for (int i = 0; i < 2; ++i) {
        const orbiscore::LensRect whole;
        gpu_params_.lensRect[i][0] = static_cast<float>(whole.x);
        gpu_params_.lensRect[i][1] = static_cast<float>(whole.y);
        gpu_params_.lensRect[i][2] = static_cast<float>(whole.w);
        gpu_params_.lensRect[i][3] = static_cast<float>(whole.h);
    }
    // settleSeamFlow may have turned the seam flow off for want of a GPU
    // stitch last time; this time there may be one.
    if (seam_flow_wanted_ && !seam_flow_on_) {
        seam_flow_on_ = true;
        gpu_params_.seamFlowCols = seam_flow_grid_.cols;
        gpu_params_.seamFlowRows = seam_flow_grid_.rows;
    }

    // The decoders in order: Vulkan video, VA-API, the processor; or the one
    // ORBIS_DECODER names. VA-API only where Vulkan video can't decode the
    // clip at all, or the device was lost while it decoded (VA-API is then
    // the first, core::vulkanDecodeOrder): a Vulkan decode that failed
    // otherwise (graphics memory) goes to the CPU as before, from where
    // playback tries the GPU again.
    const core::DecoderChoice choice = core::decoderChoice();
    // Nor, once the GPU's decoder has failed part-way, either of them.
    bool tryVaapi = choice == core::DecoderChoice::Vaapi && !gpu_decoder_failed_;
    vaapi_decode_ = false;

    // --- Stage 2: all-GPU (Vulkan video decode -> GPU stitch on one device) ---
    // Set when the GPU should have decoded and didn't (GetGpuFallback), or
    // decodes video but not this codec: a GPU without any video decode is
    // said once at startup instead, not per clip.
    bool decodeFailed = gpu_decoder_failed_;
    // Set when Vulkan video should have decoded and the decoder or the
    // stitch on its device didn't start -- most often the graphics memory is
    // full. The clip then decodes to memory as before, from where playback
    // tries the GPU again, rather than taking GPU memory for an upload.
    bool vulkanBroke = false;
    std::string decodeCodec;
    const bool noGpuStitch = std::getenv("ORBIS_NO_GPU_STITCH") != nullptr;
    const bool tryVulkan =
        (choice == core::DecoderChoice::Any || choice == core::DecoderChoice::Vulkan) &&
        !noGpuStitch;
    if (choice == core::DecoderChoice::Any && !tryVulkan && !gpu_decoder_failed_)
        tryVaapi = true;
    // Vulkan video, if it's its turn now: true when the clip is open on it.
    const auto openVulkanVideo = [&](core::VulkanDecodeOrder turn) {
        if (cpu_decode_ || gpu_decoder_failed_ || mixed_coding_ || !tryVulkan ||
            core::vulkanDecodeOrder() != turn)
            return false;
        auto vdec = std::make_unique<orbiscore::VulkanVideoDecoder>();
        std::string derr;
        // The process's one Vulkan device, which the stitch below adopts and
        // a Vulkan export encoder runs on too; the decoder keeps its own
        // reference.
        AVBufferRef *hw = core::vulkanDecodeDevice(turn, &device_gen_);
        if (!hw && core::vulkanDecodeOrder() != turn)
            return false; // another clip's decode has just lost the device
        const bool opened = vdec->open(hw, lens_sources_, derr);
        av_buffer_unref(&hw);
        if (opened && codingsDiffer(*vdec))
            return false;
        std::string gerr;
        if (opened && adoptLensDecoder(vdec, gerr)) {
            core::log::Info("[NativeStitchSource] all-GPU path: Vulkan video decode + "
                            "compute stitch\n");
            return true;
        }
        const bool lost = core::sharedDeviceLost(device_gen_);
        const char *why = lost ? "the graphics card was reset" : "the graphics memory may be full";
        if (opened) {
            decodeFailed = true;
            vulkanBroke = !lost;
        } else {
            decodeCodec = vdec->unsupportedCodec();
            decodeFailed = !vdec->unsupported() || !decodeCodec.empty();
            vulkanBroke = !vdec->unsupported() && !lost;
        }
        const bool vaapiNext = turn == core::VulkanDecodeOrder::First &&
                               choice == core::DecoderChoice::Any && !vulkanBroke;
        tryVaapi = tryVaapi || vaapiNext;
        // Names the decoder tried next, so the log never claims a CPU
        // decode for a clip VA-API then takes.
        const char *next = vaapiNext ? "trying VA-API" : "CPU decode";
        if (opened)
            std::fprintf(stderr,
                         "[NativeStitchSource] GPU stitch on the decoder's device failed (%s; "
                         "%s); %s\n",
                         gerr.c_str(), why, next);
        else
            std::fprintf(stderr,
                         "[NativeStitchSource] Vulkan video decode unavailable (%s%s%s); %s\n",
                         derr.c_str(), vdec->unsupported() ? "" : "; ",
                         vdec->unsupported() ? "" : why, next);
        return false;
    };
    const auto vulkanOff = [] { return core::vulkanDecodeOrder() == core::VulkanDecodeOrder::Off; };
    if (openVulkanVideo(core::VulkanDecodeOrder::First))
        return true;
    if (!cpu_decode_ && !gpu_decoder_failed_ && tryVulkan &&
        core::vulkanDecodeOrder() != core::VulkanDecodeOrder::First) {
        decodeFailed = true; // until VA-API takes the clip
        if (choice == core::DecoderChoice::Any)
            tryVaapi = true;
    }
    if (mixed_coding_ && choice == core::DecoderChoice::Any && !gpu_decoder_failed_)
        tryVaapi = true; // its pictures copied to memory, below

    // --- Stage 2 too: VA-API or CPU decode, the pictures uploaded into
    // Vulkan frames on the same device: the all-GPU path from there on. Not
    // for a series of stills (their pictures needn't be 4:2:0), nor where
    // the clip is to stay off the graphics card's memory (SetCpuDecode, or
    // Vulkan video failing for want of it), or an upload has failed.
    if (!cpu_decode_ && !stills_ && !vulkanBroke && !upload_failed_ && !mixed_coding_ &&
        !noGpuStitch) {
        const auto tryUpload = [&](orbiscore::VulkanVideoDecoder::Decode kind,
                                   AVBufferRef *va) -> int {
            const char *name =
                kind == orbiscore::VulkanVideoDecoder::Decode::Vaapi ? "VA-API" : "CPU";
            auto vdec = std::make_unique<orbiscore::VulkanVideoDecoder>();
            std::string uerr;
            AVBufferRef *hw = core::sharedVulkanDevice(&device_gen_);
            const bool opened = vdec->open(hw, lens_sources_, uerr, kind, va);
            av_buffer_unref(&hw);
            if (opened && codingsDiffer(*vdec))
                return -1;
            if (opened && adoptLensDecoder(vdec, uerr))
                return 1;
            std::fprintf(stderr,
                         "[NativeStitchSource] %s decode into GPU lens frames "
                         "unavailable (%s)\n",
                         name, uerr.c_str());
            // The decoder ran but its pictures can't be stitched from Vulkan
            // frames here: no other decoder's would be either.
            return !opened && !vdec->uploadRefused() ? 0 : -1;
        };
        int got = 0;
        if (tryVaapi) {
            if (AVBufferRef *va = core::sharedVaapiDevice()) {
                got = tryUpload(orbiscore::VulkanVideoDecoder::Decode::Vaapi, va);
                av_buffer_unref(&va);
                if (got > 0) {
                    vaapi_decode_ = true;
                    core::log::Info("[NativeStitchSource] VA-API decode (frames uploaded) + "
                                    "compute stitch\n");
                }
            }
        }
        // Its second turn, after a lost device: where VA-API can't.
        if (got == 0 && openVulkanVideo(core::VulkanDecodeOrder::AfterVaapi))
            return true;
        if (got == 0 && !vulkanBroke) {
            got = tryUpload(orbiscore::VulkanVideoDecoder::Decode::Cpu, nullptr);
            if (got > 0)
                core::log::Info("[NativeStitchSource] CPU decode (frames uploaded) + compute "
                                "stitch\n");
        }
        if (got > 0) {
            // As below: a VA-API clip is on the GPU's decoder, a CPU one fell
            // back if Vulkan video should have decoded it.
            gpu_fallback_.decode = decodeFailed && !vaapi_decode_;
            gpu_fallback_.codec = vaapi_decode_ ? std::string() : decodeCodec;
            gpu_fallback_.reset = gpu_fallback_.decode && !gpu_decoder_failed_ && vulkanOff();
            return true;
        }
    }

    // --- Stage 1 / fallback: VA-API or CPU decode + (GPU or CPU) stitch ---
    // VA-API decodes on the GPU but hands its frames over in memory, as the
    // CPU decode does: the stitch takes them the same way.
    auto demux = std::make_unique<orbiscore::FisheyeDemux>();
    std::string err;
    if (!cpu_decode_ && tryVaapi) {
        if (AVBufferRef *va = core::sharedVaapiDevice()) {
            std::string verr;
            vaapi_decode_ = demux->open(lens_sources_, va, verr);
            av_buffer_unref(&va);
            if (!vaapi_decode_)
                std::fprintf(stderr,
                             "[NativeStitchSource] VA-API decode unavailable (%s); CPU decode\n",
                             verr.c_str());
        } else {
            std::fprintf(stderr, "[NativeStitchSource] no VA-API decode (%s); CPU decode\n",
                         core::vaapiDecodeSupport().why.c_str());
        }
    }
    if (!vaapi_decode_ && !demux->open(lens_sources_, err)) {
        last_error_ = "demux open failed: " + err + ": " + clip_path_;
        return false;
    }
    if (!std::getenv("ORBIS_NO_GPU_STITCH")) {
        auto gpu = std::make_unique<render::VulkanFisheyeStitcher>();
        std::string gerr;
        if (gpu->init(gerr))
            gpu_ = std::move(gpu);
        else
            std::fprintf(stderr, "[NativeStitchSource] GPU stitch unavailable (%s); using CPU\n",
                         gerr.c_str());
    }
    if (vaapi_decode_)
        core::log::Info("[NativeStitchSource] VA-API decode (frames copied to memory) + %s "
                        "stitch\n",
                        gpu_ ? "GPU" : "CPU");
    // A clip VA-API decodes is on the GPU's decoder, if not its fastest path.
    gpu_fallback_.decode = decodeFailed && !vaapi_decode_;
    gpu_fallback_.codec = vaapi_decode_ ? std::string() : decodeCodec;
    gpu_fallback_.reset = gpu_fallback_.decode && !gpu_decoder_failed_ && vulkanOff();
    gpu_fallback_.stitch = !gpu_ && !std::getenv("ORBIS_NO_GPU_STITCH");
    demux_ = std::move(demux);
    settleSeamFlow();
    return true;
}

void NativeStitchSource::settleSeamFlow()
{
    if (!seam_flow_on_)
        return;
    if (gpu_) {
        gpu_->resetSeamFlow();
        return;
    }
    if (!seam_flow_estimator_) {
        core::log::Info("[NativeStitchSource] no seam flow without a GPU stitch in this build "
                        "(the CPU's needs OpenCV); stitching without it\n");
        seam_flow_on_ = false;
        gpu_params_.seamFlowCols = gpu_params_.seamFlowRows = 0;
    }
}

bool NativeStitchSource::decodeAnotherWay()
{
    const bool upload = vdec_ && vdec_->uploadFailed();
    const bool decoder =
        !DecodesOnCpu() && (vdec_ ? vdec_->decoderFailed() : demux_ && demux_->decoderFailed());
    if ((!upload && !decoder) || !kept_.empty() ||
        (vdec_ && device_gen_ != core::sharedVulkanGeneration()))
        return false;
    if (upload) {
        upload_failed_ = true;
    } else {
        gpu_decoder_failed_ = true;
        ++decode_failures_;
    }
    std::fprintf(stderr, "[NativeStitchSource] %s (%s); going on with %s\n",
                 upload ? "a picture didn't go into the graphics memory"
                        : "the graphics card's decoder failed",
                 last_error_.c_str(), upload ? "the pictures in memory" : "CPU decode");
    dropDecode();
    return true;
}

template <class Op> bool NativeStitchSource::orOnCpu(const Op &op)
{
    if (op())
        return true;
    std::string first;
    // Twice at most: the decoder, then the upload of the processor's pictures.
    while (decodeAnotherWay()) {
        if (first.empty())
            first = last_error_;
        if (op())
            return true;
        if (last_error_.empty() || blur_refused_)
            return false; // the clip's end, or the frame was read and refused
    }
    if (!first.empty())
        last_error_ = first;
    return false;
}

bool NativeStitchSource::SeekTo(int64_t timestamp_ms)
{
    const bool quick = quick_seek_;
    return orOnCpu([&] {
        quick_seek_ = quick;
        return seekFromUs(orbiscore::FirstUsOfMs(timestamp_ms < 0 ? 0 : timestamp_ms));
    });
}

bool NativeStitchSource::seekFromUs(int64_t from_us)
{
    blur_refused_ = false;
    ReleaseHeldPair(); // a held frame goes before the decoder moves on
    // Wanted until the seek is done: a read after one that failed seeks
    // here again first, never reads on from where the decoder was.
    resume_seek_ = true;
    resume_from_us_ = from_us;
    if (!ResumeGpu())
        return false;
    const bool quick = quick_seek_;
    quick_seek_ = false;
    scrub_frame_ = quick;
    seam_window_.reset(); // the frames measured so far are about another stretch
    if (!quick)           // a scrub's frame keeps the last frame's seam
        seam_state_ = orbiscore::SeamState{};
    seam_colour_window_.reset();
    seam_flow_window_.reset();
    seam_fade_window_.reset();
    if (gpu_)
        gpu_->resetSeamFlow();
    if (!quick) {
        seam_flow_field_.reset();
        seam_flow_gpu_ = false;
    }
    if ((seam_colour_on_ || seam_flow_on_) && !quick && !stills_ && from_us > 0 &&
        !preRollSeam(from_us))
        return false;
    if (!seekDecoder(from_us))
        return false;
    resume_seek_ = false;
    return true;
}

bool NativeStitchSource::preRollSeam(int64_t from_us)
{
    // The seam colour blend pools the quarter second before a frame, the seam flow
    // the few frames before it: measure them now, so the frame the seek
    // lands on is stitched as playback into it has it. Every frame before
    // that one (the first at or after from_us) counts, so read on until a
    // frame at or after from_us; that one is read again after the seek.
    // The flow's frames are pictures: in proxy mode the preview file's, as
    // playing on measures them (each once, not its repeats).
    const double frameMs = proxy_          ? proxy_->proxyFrameUs * 1e-3
                           : info_.fps > 0 ? 1000.0 / info_.fps
                                           : 33.4;
    const int64_t flowFrom =
        seam_flow_on_ ? from_us - std::llround((orbiscore::kSeamFlowFrames - 0.5) * frameMs) * 1000
                      : INT64_MAX;
    int64_t from = from_us;
    if (seam_colour_on_)
        from = from_us - seam_colour_window_.lookBackMs() * 1000;
    from = std::min(from, flowFrom);
    if (!seekDecoder(std::max<int64_t>(0, from)))
        return false;
    for (;;) {
        int64_t pts = 0;
        bool colourMeasured = false;
        bool flowMeasured = false;
        if (!measureNextSeamFrame(pts, flowFrom, from_us, &colourMeasured, &flowMeasured)) {
            if (!last_error_.empty())
                return false; // not the frame playing into the target would show
            break;            // the clip ends before it: the frames so far
        }
        if (last_clip_us_ >= from_us)
            break; // the seek's own frame: measured when it's read
        if (colourMeasured)
            seam_colour_window_.add(pts, *cut_stats_, gpu_params_.bandRad);
        if (flowMeasured)
            addSeamFlow();
    }
    return true;
}

#ifdef ORBIS_SEAM_FLOW
bool NativeStitchSource::addSeamFlow()
{
    if (!seam_flow_estimator_ || !seam_flow_strips_)
        return false;
    orbiscore::SeamFlowField f;
    if (!seam_flow_estimator_->estimate(*seam_flow_strips_, f))
        return false;
    if (seam_colour_on_) {
        orbiscore::SeamFadeFrame fade;
        orbiscore::MeasureSeamFadeFrame(*seam_flow_strips_, f, fade);
        seam_fade_window_.add(std::move(fade));
    }
    seam_flow_window_.add(std::move(f));
    auto solved = std::make_shared<orbiscore::SeamFlowField>();
    seam_flow_window_.solve(*solved);
    seam_flow_field_ = std::move(solved);
    return true;
}
#else
// A build without OpenCV has no CPU seam flow: settleSeamFlow turns the seam
// flow off unless the GPU stitch measures it, so nothing comes here.
bool NativeStitchSource::addSeamFlow() { return false; }
#endif

bool NativeStitchSource::seekDecoder(int64_t from_us)
{
    std::string err;
    if (proxy_)
        from_us = proxy_->seekToUs(from_us);
    if (vdec_) {
        if (!vdec_->seekToUs(from_us, err)) {
            last_error_ = "seek failed: " + gpuError(err);
            return false;
        }
        return true;
    }
    if (!demux_) {
        last_error_ = "SeekTo before a successful Open";
        return false;
    }
    if (!demux_->seekToUs(from_us, err)) {
        last_error_ = "seek failed: " + err;
        return false;
    }
    return true;
}

void NativeStitchSource::copyGpuTiming()
{
    const render::StitchTiming &t = gpu_->lastTiming();
    last_timing_.seamMs = seam_ms_;
    last_timing_.fenceWaitMs = t.fenceWaitMs;
    last_timing_.stitchGpuMs = t.stitchGpuMs;
    last_timing_.reframeGpuMs = t.reframeGpuMs;
    last_timing_.copyMs = t.copyMs;
}

int64_t NativeStitchSource::NearestKeyframeMs(int64_t timestamp_ms) const
{
    if (vdec_)
        return vdec_->nearestKeyframeMs(timestamp_ms);
    if (demux_)
        return demux_->nearestKeyframeMs(timestamp_ms);
    return timestamp_ms;
}

void NativeStitchSource::KeyframesAround(int64_t timestamp_ms, int64_t &before,
                                         int64_t &after) const
{
    before = after = -1;
    if (vdec_)
        vdec_->keyframesAroundMs(timestamp_ms, before, after);
    else if (demux_)
        demux_->keyframesAroundMs(timestamp_ms, before, after);
}

void NativeStitchSource::readGpuAllVulkan(Frame &frame)
{
    ReleaseHeldPair(); // a held frame goes before the decoder moves on
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    orbiscore::FramePts pts;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool got = readPairVk(f0, f1, &pts, err);
    last_timing_ = ReadTiming{};
    last_timing_.decodeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!got) {
        last_error_ = gpuError(err); // empty at EOS
        NoFrame(frame);
        return;
    }
    resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it

    orbiscore::VulkanLensFrame lf0, lf1;
    vdec_->lockPair(f0, f1, lf0, lf1);

    frame.width = eq_w_;
    frame.height = eq_h_;
    frame.timestamp_ms = pts.ms;
    frame.timestamp_us = pts.us;
    std::string gerr;
    render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
    orbiscore::StitchGpuParams params = paramsWithSeam(pts, in0, in1);
    // As the seam measure (if any) left them.
    render::VulkanLensOutcome oc0 = asIs(in0), oc1 = asIs(in1);
    std::string blurErr;
    const bool blurred = blurQuadsAt(pts, params, blurErr);
    const bool ok =
        blurred && gpu_->stitchVk(in0, in1, params, eq_w_, eq_h_, frame.rgba, &oc0, &oc1, gerr);
    vdec_->unlockPair(f0, f1, toResult(oc0), toResult(oc1));
    vdec_->freeFrame(f0);
    vdec_->freeFrame(f1);

    if (!blurred) {
        refuseFrame(std::move(blurErr));
        refusedFrame(frame, pts);
        return;
    }
    if (!ok) {
        last_error_ = "GPU stitchVk failed: " + gpuError(gerr, true);
        NoFrame(frame);
        return;
    }
    copyGpuTiming();
}

void NativeStitchSource::SetSeamCorrection(const orbiscore::SeamCorrection &c)
{
    if (!stitcher_ || c == params_.seam || method_ == PreviewStitchConfig::Method::New)
        return;
    params_.seam = c;
    if (stitcher_->configure(calib_, lens_w_, lens_h_, params_)) {
        keepLensRect(gpu_params_, stitcher_->gpuParams()); // RS fields: set in paramsAt
        seam_window_.configure(stitcher_->baselineM(),
                               gpu_params_.bandRad); // frames measured on the old one go
    }
    analysis_dirty_ = true;
}

void NativeStitchSource::SetLensColour(const orbiscore::LensColour &c)
{
    if (!stitcher_ || c == params_.lensColour || method_ == PreviewStitchConfig::Method::New)
        return;
    params_.lensColour = c;
    seam_window_.setLensColour(c); // the frames' residuals are measured against it
    analysis_dirty_ = true;
    if (stitcher_->configure(calib_, lens_w_, lens_h_, params_))
        keepLensRect(gpu_params_, stitcher_->gpuParams());
}

void NativeStitchSource::SetCaptureTiming(CaptureTiming timing, int64_t untilMs,
                                          CaptureTiming after)
{
    std::lock_guard<std::mutex> lk(rs_mx_);
    capture_timing_ = std::move(timing);
    capture_until_ms_ = untilMs;
    capture_after_ = std::move(after);
}

bool NativeStitchSource::SetBlurQuads(BlurQuadsFn fn)
{
    std::lock_guard<std::mutex> lk(rs_mx_);
    blur_quads_ = std::move(fn);
    return true;
}

void NativeStitchSource::SetSeamAnalysisEnabled(bool on)
{
    analysis_enabled_ = on;
    analysis_dirty_ = true;
}

void NativeStitchSource::ConfigureSeamWindow(orbiscore::SeamWindow &w) const
{
    if (!stitcher_)
        return;
    w.configure(stitcher_->baselineM(), gpu_params_.bandRad);
    w.setLensColour(params_.lensColour);
}

bool NativeStitchSource::MeasureNextSeamFrame(orbiscore::SeamWindow &w, int64_t &pts_ms)
{
    return orOnCpu([&] { return measureNextSeamFrame(w, pts_ms); });
}

bool NativeStitchSource::measureNextSeamFrame(orbiscore::SeamWindow &w, int64_t &pts_ms)
{
    last_error_.clear();
    blur_refused_ = false;
    if (cube_) {
        last_error_ = "a cubemap clip has no seam to measure";
        return false;
    }
    if (!resumeForRead())
        return false;
    float q[orbiscore::kSeamDepthBins];
    orbiscore::FramePts pts;
    if (vdec_) {
        ReleaseHeldPair();
        AVFrame *f0 = nullptr;
        AVFrame *f1 = nullptr;
        std::string err;
        if (!readPairVk(f0, f1, &pts, err)) {
            last_error_ = gpuError(err); // empty at EOS
            return false;
        }
        resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it
        orbiscore::VulkanLensFrame lf0, lf1;
        vdec_->lockPair(f0, f1, lf0, lf1);
        render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
        orbiscore::StitchGpuParams p = gpu_params_;
        pts_ms = pts.ms;
        w.measureTable(pts_ms, q);
        std::copy(q, q + orbiscore::kSeamDepthBins, p.seamQ);
        render::VulkanLensOutcome o0 = asIs(in0), o1 = asIs(in1);
        const bool ok =
            gpu_->measureSeamVk(in0, in1, p, *seam_costs_, cut_stats_.get(), &o0, &o1, err);
        vdec_->unlockPair(f0, f1, toResult(o0), toResult(o1));
        vdec_->freeFrame(f0);
        vdec_->freeFrame(f1);
        if (!ok) {
            last_error_ = "seam measure failed: " + gpuError(err, true);
            return false;
        }
    } else if (demux_ && stitcher_) {
        orbiscore::Image a, b;
        std::string err;
        if (!readPairCpu(a, b, &pts, err)) {
            last_error_ = err;
            return false;
        }
        resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it
        pts_ms = pts.ms;
        w.measureTable(pts_ms, q);
        orbiscore::MeasureSeamCutStats(*stitcher_, a, b, q, *cut_stats_);
        orbiscore::MeasureSeamCosts(*stitcher_, a, b, *seam_costs_);
    } else {
        last_error_ = "MeasureNextSeamFrame before a successful Open";
        return false;
    }
    w.add(pts_ms, *seam_costs_, *cut_stats_);
    return true;
}

orbiscore::StitchGpuParams NativeStitchSource::paramsAt(const orbiscore::FramePts &pts) const
{
    orbiscore::StitchGpuParams p = gpu_params_;
    p.blur.clear();
    CaptureTiming ct;
    {
        std::lock_guard<std::mutex> lk(rs_mx_);
        // copy: call rotationAt outside the lock
        ct = pts.ms < capture_until_ms_ ? capture_timing_ : capture_after_;
    }
    if (!ct.active())
        return p;
    const double t = pts.sec();
    constexpr int kTaps = orbiscore::StitchGpuParams::kRsTaps;
    for (int i = 0; i < 2; ++i)
        for (int k = 0; k < kTaps; ++k)
            ct.rotationAt(t,
                          ct.lensOffsetSec[i] +
                              (static_cast<double>(k) / (kTaps - 1) - 0.5) * ct.readoutSec[i],
                          p.rsRot[i][k]);
    p.rsActive = 1;
    p.rsUseColumns = ct.scanColumns ? 1 : 0;
    return p;
}

bool NativeStitchSource::blurQuadsAt(const orbiscore::FramePts &pts, orbiscore::StitchGpuParams &p,
                                     std::string &err) const
{
    p.blur.clear();
    BlurQuadsFn blur;
    {
        std::lock_guard<std::mutex> lk(rs_mx_);
        blur = blur_quads_;
    }
    if (!blur)
        return true;
    std::vector<orbiscore::BlurQuad> quads;
    blur(pts.ms, quads);
    if (orbiscore::prepareBlurQuads(quads, p.blur))
        return true;
    // Never some of them: the ones left out would show what they cover.
    const long long ms = pts.ms;
    char at[32];
    std::snprintf(at, sizeof at, "%lld:%02lld.%03lld", ms / 60000, ms / 1000 % 60, ms % 1000);
    err = std::to_string(p.blur.size()) + " privacy regions at " + at +
          " in the file; the blur takes at most " + std::to_string(orbiscore::kMaxBlurQuads) +
          " in one frame";
    p.blur.clear();
    return false;
}

void NativeStitchSource::refuseFrame(std::string err)
{
    last_error_ = std::move(err);
    blur_refused_ = true;
}

void NativeStitchSource::refusedFrame(Frame &out, const orbiscore::FramePts &pts)
{
    NoFrame(out, pts);
}

IStitchSource::ReadFailure NativeStitchSource::GetLastFailure() const
{
    if (blur_refused_)
        return ReadFailure::TooManyBlurRegions;
    return last_error_.empty() ? ReadFailure::None : ReadFailure::Error;
}

bool NativeStitchSource::seamStateFor(int64_t pts_ms,
                                      const std::function<bool(const float *q)> &measure)
{
    if (analysis_dirty_) {
        analysis_dirty_ = false;
        analysis_.reset();
        if (analysis_enabled_ && params_.depthSeam && !clip_path_.empty())
            analysis_ = SeamAnalysisFor(
                {clip_path_, lens_guard_, params_.seam, params_.lensColour, lens_calibration_});
    }
    if (analysis_ && analysis_->stateAt(pts_ms, seam_state_))
        return true; // as every path stitches this frame
    float q[orbiscore::kSeamDepthBins];
    seam_window_.measureTable(pts_ms, q);
    if (!measure(q))
        return false;
    seam_window_.add(pts_ms, *seam_costs_, *cut_stats_);
    seam_window_.solve(pts_ms, seam_state_);
    seam_window_.dropBefore(pts_ms - seam_window_.lookBackMs());
    return true;
}

orbiscore::StitchGpuParams NativeStitchSource::paramsWithSeam(const orbiscore::FramePts &pts,
                                                              render::VulkanLensInput &in0,
                                                              render::VulkanLensInput &in1)
{
    orbiscore::StitchGpuParams p = paramsAt(pts);
    seam_ms_ = 0.0;
    // A repeat of the frame before's picture: the new stitcher's measures of
    // it are there already. The depth-aware seam (the old stitcher) measures
    // every frame, as on the full file.
    const bool quickScrub = scrub_frame_;
    const bool scrub = quickScrub || (picture_repeat_ && !p.depthActive);
    scrub_frame_ = false;
    if (scrub) {
        // A scrub's passing frame: no seam measurement, the last frame's
        // seam (the depth seam's from its analysis where it has the frame).
        if (seam_colour_on_)
            repeatSeamColour(pts.ms, p, picture_repeat_ && !quickScrub);
        if (seam_flow_on_)
            p.seamFlowGpu = seam_flow_gpu_;
        if (p.depthActive) {
            seamStateFor(pts.ms, [](const float *) { return false; });
            std::copy(seam_state_.q, seam_state_.q + orbiscore::kSeamDepthBins, p.seamQ);
            p.seamBlend = seam_state_.blend;
        }
        return p;
    }
    if (seam_colour_on_ || seam_flow_on_) {
        // The new stitcher's layers measured in the overlap at the
        // template's geometry (no depth table: it has none) -- the lenses'
        // colour, the seam flow's strips -- in one submission of their own,
        // so this frame's stitch uses them.
        const auto t0 = std::chrono::steady_clock::now();
        render::VulkanLensOutcome o0 = asIs(in0), o1 = asIs(in1);
        std::string err;
        const bool measured =
            seam_flow_on_
                ? gpu_->measureSeamFlowVk(in0, in1, p, seam_colour_on_ ? cut_stats_.get() : nullptr,
                                          &o0, &o1, err)
                : gpu_->measureSeamCutVk(in0, in1, p, *cut_stats_, &o0, &o1, err);
        in0.semWaitValue = o0.semSignalValue;
        in0.layout = o0.newLayout;
        in1.semWaitValue = o1.semSignalValue;
        in1.layout = o1.newLayout;
        if (!measured)
            seamMeasureFailed(err);
        if (seam_colour_on_)
            applySeamColour(pts.ms, p, [&] { return measured; });
        if (seam_flow_on_) {
            if (measured)
                seam_flow_gpu_ = true;
            p.seamFlowGpu = seam_flow_gpu_;
        }
        seam_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                       .count();
    }
    if (!p.depthActive)
        return p;
    const auto t0 = std::chrono::steady_clock::now();
    seamStateFor(pts.ms, [&](const float *q) {
        // The cut is measured on the table of the frames before, in the same
        // submission as the cost volume.
        orbiscore::StitchGpuParams m = p;
        std::copy(q, q + orbiscore::kSeamDepthBins, m.seamQ);
        render::VulkanLensOutcome o0 = asIs(in0), o1 = asIs(in1);
        std::string err;
        const bool measured =
            gpu_->measureSeamVk(in0, in1, m, *seam_costs_, cut_stats_.get(), &o0, &o1, err);
        in0.semWaitValue = o0.semSignalValue;
        in0.layout = o0.newLayout;
        in1.semWaitValue = o1.semSignalValue;
        in1.layout = o1.newLayout;
        if (!measured && !seam_warned_) {
            seam_warned_ = true;
            std::fprintf(stderr,
                         "[NativeStitchSource] seam depth measure failed (%s); "
                         "keeping the last table\n",
                         err.c_str());
        }
        return measured;
    });
    std::copy(seam_state_.q, seam_state_.q + orbiscore::kSeamDepthBins, p.seamQ);
    p.seamBlend = seam_state_.blend;
    seam_ms_ =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return p;
}

void NativeStitchSource::heldSeamColour(orbiscore::StitchGpuParams &p) const
{
    p.seamColourActive = 1;
    std::copy(&seam_colour_table_[0][0], &seam_colour_table_[0][0] + orbiscore::kSeamDepthBins * 3,
              &p.seamColour[0][0]);
    std::copy(&seam_veil_[0][0], &seam_veil_[0][0] + orbiscore::kSeamDepthBins * 3,
              &p.seamVeil[0][0]);
}

void NativeStitchSource::repeatSeamColour(int64_t pts_ms, orbiscore::StitchGpuParams &p, bool solve)
{
    // A repeat of the frame before's picture is solved at its own time from
    // the frames measured, as playing on and a seek's pre-roll (which measures
    // but doesn't solve) both have them; a scrub's frame keeps the last table.
    if (solve) {
        seam_colour_window_.solve(pts_ms, &seam_colour_table_[0][0], &seam_veil_[0][0]);
        seam_colour_window_.dropBefore(pts_ms - seam_colour_window_.lookBackMs());
    }
    heldSeamColour(p);
}

bool NativeStitchSource::applySeamColour(int64_t pts_ms, orbiscore::StitchGpuParams &p,
                                         const std::function<bool()> &measure)
{
    if (!measure())
        return false;
    seam_colour_window_.add(pts_ms, *cut_stats_, gpu_params_.bandRad);
    seam_colour_window_.solve(pts_ms, &seam_colour_table_[0][0], &seam_veil_[0][0]);
    seam_colour_window_.dropBefore(pts_ms - seam_colour_window_.lookBackMs());
    heldSeamColour(p);
    return true;
}

void NativeStitchSource::seamMeasureFailed(const std::string &err)
{
    if (!seam_warned_) {
        seam_warned_ = true;
        std::fprintf(stderr,
                     "[NativeStitchSource] seam %s measure failed (%s); "
                     "stitching without it\n",
                     seam_flow_on_ ? "flow" : "colour", err.c_str());
    }
    // Without the flow from the next frame on, so the colour blend still
    // measures.
    seam_flow_on_ = false;
    seam_flow_gpu_ = false;
}

bool NativeStitchSource::measureNextSeamFrame(int64_t &pts_ms, int64_t flowFromUs, int64_t untilUs,
                                              bool *colourMeasured, bool *flowMeasured)
{
    last_error_.clear();
    *colourMeasured = false;
    *flowMeasured = false;
    orbiscore::FramePts pts;
    if (vdec_) {
        ReleaseHeldPair();
        AVFrame *f0 = nullptr;
        AVFrame *f1 = nullptr;
        std::string err;
        if (!readPairVk(f0, f1, &pts, err)) {
            last_error_ = gpuError(err); // empty at EOS
            return false;
        }
        pts_ms = pts.ms;
        orbiscore::VulkanLensFrame lf0, lf1;
        vdec_->lockPair(f0, f1, lf0, lf1);
        render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
        render::VulkanLensOutcome o0 = asIs(in0), o1 = asIs(in1);
        // Measured as playback measures this frame: with its capture-time
        // correction, which moves what the strips see.
        const orbiscore::StitchGpuParams p = paramsAt(pts);
        const bool measure =
            last_clip_us_ < untilUs && !picture_repeat_; // a repeat: measured already
        const bool flow = measure && seam_flow_on_ && last_clip_us_ >= flowFromUs;
        bool ok = true;
        if (flow)
            ok = gpu_->measureSeamFlowVk(in0, in1, p, seam_colour_on_ ? cut_stats_.get() : nullptr,
                                         &o0, &o1, err);
        else if (measure && seam_colour_on_)
            ok = gpu_->measureSeamCutVk(in0, in1, p, *cut_stats_, &o0, &o1, err);
        if (flow && ok)
            seam_flow_gpu_ = true;
        *colourMeasured = ok && measure && seam_colour_on_;
        vdec_->unlockPair(f0, f1, toResult(o0), toResult(o1));
        vdec_->freeFrame(f0);
        vdec_->freeFrame(f1);
        if (!ok)
            seamMeasureFailed(err); // as playing into the frame has it
    } else if (demux_ && stitcher_) {
        orbiscore::Image a, b;
        std::string err;
        if (!readPairCpu(a, b, &pts, err)) {
            last_error_ = err;
            return false;
        }
        pts_ms = pts.ms;
        if (last_clip_us_ >= untilUs || picture_repeat_) // a repeat: measured already
            return true;
        const float none[orbiscore::kSeamDepthBins] = {};
        if (seam_colour_on_) {
            orbiscore::MeasureSeamCutStats(*stitcher_, a, b, none, *cut_stats_);
            *colourMeasured = true;
        }
        if (seam_flow_on_ && last_clip_us_ >= flowFromUs) {
            if (gpu_) {
                // Measured as playback measures this frame (with its
                // capture-time correction).
                if (gpu_->measureSeamFlow(a.rgb.data(), b.rgb.data(), paramsAt(pts), err))
                    seam_flow_gpu_ = true;
                else
                    seamMeasureFailed(err);
            } else {
                orbiscore::MeasureSeamFlowStrips(*stitcher_, seam_flow_grid_, a, b,
                                                 *seam_flow_strips_);
                *flowMeasured = true;
            }
        }
    } else {
        last_error_ = "seam pre-roll before a successful Open";
        return false;
    }
    return true;
}

bool NativeStitchSource::SensorRowOf(const double eqDir[3], int &lens, double &rowFrac) const
{
    if (!stitcher_ || lens_h_ <= 0)
        return false;
    const orbiscore::Mat3 &R = stitcher_->outRotation(); // stitch world = outRot * eqDir
    const orbiscore::Vec3 w{R.m[0][0] * eqDir[0] + R.m[0][1] * eqDir[1] + R.m[0][2] * eqDir[2],
                            R.m[1][0] * eqDir[0] + R.m[1][1] * eqDir[1] + R.m[1][2] * eqDir[2],
                            R.m[2][0] * eqDir[0] + R.m[2][1] * eqDir[1] + R.m[2][2] * eqDir[2]};
    double u[2], v[2], th[2];
    bool ok[2];
    for (int i = 0; i < 2; ++i)
        ok[i] = stitcher_->project(i, w, u[i], v[i], th[i]);
    constexpr double kSeamBandRad = 12.0 * std::numbers::pi / 180.0;
    if (ok[0] && ok[1] && std::fabs(th[0] - th[1]) < kSeamBandRad)
        return false; // blended from both lenses
    if (!ok[0] && !ok[1])
        return false;
    lens = (ok[0] && (!ok[1] || th[0] < th[1])) ? 0 : 1;
    rowFrac = v[lens] / static_cast<double>(lens_h_);
    return rowFrac >= 0.0 && rowFrac <= 1.0;
}

bool NativeStitchSource::GpuReframeAvailable() const
{
    return vdec_ && gpu_ && (gpu_->reframeReady() || gpu_->viewReady());
}

bool NativeStitchSource::GpuViewAvailable() const { return vdec_ && gpu_ && gpu_->viewReady(); }

FlatFrame NativeStitchSource::ReadFlatFrame(int outW, int outH, const view::Pose *pose,
                                            const float stab[9], const color::Grade *colorGrade)
{
    return ReadFlatFrame(
        outW, outH,
        [pose, stab](const orbiscore::FramePts &, view::Pose &p, float s[9]) {
            if (pose)
                p = *pose;
            if (stab)
                std::copy(stab, stab + 9, s);
        },
        colorGrade);
}

FlatFrame NativeStitchSource::ReadFlatFrame(int outW, int outH, const FramePoseFn &perFrame,
                                            const color::Grade *colorGrade)
{
    FlatFrame frame;
    if (!orOnCpu([&] { return readFlatFrame(outW, outH, perFrame, colorGrade, frame); }))
        return FlatFrame{};
    return frame;
}

bool NativeStitchSource::readFlatFrame(int outW, int outH, const FramePoseFn &perFrame,
                                       const color::Grade *colorGrade, FlatFrame &frame)
{
    blur_refused_ = false;
    if (!resumeForRead())
        return false;
    if (!GpuReframeAvailable()) {
        last_error_ = "ReadFlatFrame without the all-GPU reproject path";
        return false;
    }
    // The fused pass unless it's missing or ORBIS_FLAT_VIA_EQUIRECT asks for
    // the stitch to an equirect and a reproject from it (for comparisons).
    const bool fused =
        GpuViewAvailable() && (!gpu_->reframeReady() || !std::getenv("ORBIS_FLAT_VIA_EQUIRECT"));
    orbiscore::FramePts pts;
    frame.p010 = fused && flat_ten_bit_;
    if (!readView(outW, outH, perFrame, colorGrade,
                  !fused       ? FlatPath::ViaEquirect
                  : frame.p010 ? FlatPath::FusedP010
                               : FlatPath::FusedNv12,
                  frame.data, pts))
        return false;
    frame.timestamp_ms = pts.ms;
    frame.timestamp_us = pts.us;
    frame.width = outW;
    frame.height = outH;
    return true;
}

Frame NativeStitchSource::ReadViewFrame(int outW, int outH, const FramePoseFn &perFrame,
                                        const color::Grade *colorGrade)
{
    Frame frame;
    if (!orOnCpu([&] { return readViewFrame(outW, outH, perFrame, colorGrade, frame); }))
        return Frame{};
    return frame;
}

bool NativeStitchSource::readViewFrame(int outW, int outH, const FramePoseFn &perFrame,
                                       const color::Grade *colorGrade, Frame &frame)
{
    blur_refused_ = false;
    if (!resumeForRead())
        return false;
    if (!GpuViewAvailable()) {
        last_error_ = "ReadViewFrame without the fused GPU view path";
        return false;
    }
    orbiscore::FramePts pts;
    if (!readView(outW, outH, perFrame, colorGrade, FlatPath::FusedRgba, frame.rgba, pts))
        return false;
    frame.timestamp_ms = pts.ms;
    frame.timestamp_us = pts.us;
    frame.width = outW;
    frame.height = outH;
    return true;
}

void NativeStitchSource::SetViewPanes(std::vector<ViewPane> panes, PanePoseFn poseAt,
                                      uint32_t fillRgba)
{
    panes_ = panes.size() > 1 ? std::move(panes) : std::vector<ViewPane>{};
    pane_pose_ = std::move(poseAt);
    pane_fill_ = fillRgba;
}

bool NativeStitchSource::readView(int outW, int outH, const FramePoseFn &perFrame,
                                  const color::Grade *colorGrade, FlatPath path,
                                  std::vector<uint8_t> &out, orbiscore::FramePts &pts)
{
    ReleaseHeldPair(); // a held frame goes before the decoder moves on
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    pts = {};
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool got = readPairVk(f0, f1, &pts, err);
    last_timing_ = ReadTiming{};
    last_timing_.decodeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!got) {
        last_error_ = gpuError(err); // empty at EOS
        return false;
    }
    resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it

    orbiscore::VulkanLensFrame lf0, lf1;
    vdec_->lockPair(f0, f1, lf0, lf1);

    view::Pose pose; // forward view, the reproject's default
    float stab[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (perFrame)
        perFrame(pts, pose, stab);
    std::string gerr;
    render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
    orbiscore::StitchGpuParams params = paramsWithSeam(pts, in0, in1);
    render::VulkanLensOutcome oc0 = asIs(in0), oc1 = asIs(in1);
    std::string blurErr;
    const bool blurred = blurQuadsAt(pts, params, blurErr);
    const render::VulkanFisheyeStitcher::ViewFormat fmt =
        path == FlatPath::FusedRgba   ? render::VulkanFisheyeStitcher::ViewFormat::Rgba
        : path == FlatPath::FusedP010 ? render::VulkanFisheyeStitcher::ViewFormat::P010
                                      : render::VulkanFisheyeStitcher::ViewFormat::Nv12;
    // Split screen: every pane's view of this frame into the one frame.
    std::vector<render::VulkanFisheyeStitcher::ViewRect> views(panes_.size());
    for (size_t i = 0; i < panes_.size(); ++i) {
        render::VulkanFisheyeStitcher::ViewRect &v = views[i];
        if (i == 0)
            v.pose = pose;
        else if (pane_pose_)
            pane_pose_(pts.ms, static_cast<int>(i), v.pose);
        v.x = panes_[i].x;
        v.y = panes_[i].y;
        v.w = panes_[i].w;
        v.h = panes_[i].h;
    }
    const bool ok =
        blurred &&
        (!views.empty()
             ? (path == FlatPath::ViaEquirect
                    ? gpu_->stitchAndReframeViewsVk(in0, in1, params, eq_w_, eq_h_, outW, outH,
                                                    views, stab, colorGrade, pane_fill_, out, &oc0,
                                                    &oc1, gerr)
                    : gpu_->renderViewsVk(in0, in1, params, outW, outH, views, stab, colorGrade,
                                          fmt, pane_fill_, out, &oc0, &oc1, gerr))
         : path == FlatPath::ViaEquirect
             ? gpu_->stitchAndReframeVk(in0, in1, params, eq_w_, eq_h_, outW, outH, &pose, stab,
                                        colorGrade, out, &oc0, &oc1, gerr)
             : gpu_->renderViewVk(in0, in1, params, outW, outH, &pose, stab, colorGrade, fmt, out,
                                  &oc0, &oc1, gerr));
    vdec_->unlockPair(f0, f1, toResult(oc0), toResult(oc1));
    vdec_->freeFrame(f0);
    vdec_->freeFrame(f1);

    if (!blurred) {
        refuseFrame(std::move(blurErr));
        return false;
    }
    if (!ok) {
        last_error_ = std::string(path == FlatPath::ViaEquirect ? "GPU stitchAndReframeVk"
                                                                : "GPU renderViewVk") +
                      " failed: " + gpuError(gerr, true);
        return false;
    }
    copyGpuTiming();
    return true;
}

struct NativeStitchSource::HeldPair {
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    orbiscore::StitchGpuParams params;
    orbiscore::FramePts pts;
};

int NativeStitchSource::KeepNextPair(orbiscore::FramePts &pts)
{
    int handle = 0;
    orOnCpu([&] { return (handle = keepNextPair(pts)) != 0; });
    return handle;
}

int NativeStitchSource::keepNextPair(orbiscore::FramePts &pts)
{
    blur_refused_ = false;
    if (!resumeForRead())
        return 0;
    if (!GpuViewAvailable()) {
        last_error_ = "KeepNextPair without the fused view path";
        return 0;
    }
    auto h = std::make_unique<HeldPair>();
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool got = readPairVk(h->f0, h->f1, &h->pts, err);
    last_timing_ = ReadTiming{};
    last_timing_.decodeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!got) {
        last_error_ = gpuError(err); // empty at EOS
        return 0;
    }
    resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it
    orbiscore::VulkanLensFrame lf0, lf1;
    vdec_->lockPair(h->f0, h->f1, lf0, lf1);
    render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
    h->params = paramsWithSeam(h->pts, in0, in1);
    vdec_->unlockPair(h->f0, h->f1, toResult(asIs(in0)), toResult(asIs(in1)));
    std::string blurErr;
    if (!blurQuadsAt(h->pts, h->params, blurErr)) {
        vdec_->freeFrame(h->f0);
        vdec_->freeFrame(h->f1);
        refuseFrame(std::move(blurErr));
        return 0;
    }
    pts = h->pts;
    const int id = next_kept_++;
    kept_.emplace(id, std::move(h));
    return id;
}

bool NativeStitchSource::RenderKeptViews(int handle, int canvasW, int canvasH,
                                         const std::vector<ViewRect> &views, const float stab[9],
                                         uint32_t clearRgba, std::vector<uint8_t> &rgba)
{
    const auto it = kept_.find(handle);
    if (it == kept_.end()) {
        last_error_ = "RenderKeptViews without that kept pair";
        return false;
    }
    HeldPair &h = *it->second;
    std::vector<render::VulkanFisheyeStitcher::ViewRect> vr(views.size());
    for (size_t i = 0; i < views.size(); ++i) {
        vr[i].pose = views[i].pose;
        vr[i].x = views[i].x;
        vr[i].y = views[i].y;
        vr[i].w = views[i].w;
        vr[i].h = views[i].h;
    }
    orbiscore::VulkanLensFrame lf0, lf1;
    vdec_->lockPair(h.f0, h.f1, lf0, lf1);
    render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
    render::VulkanLensOutcome oc0 = asIs(in0), oc1 = asIs(in1);
    std::string gerr;
    const bool ok = gpu_->renderViewsVk(in0, in1, h.params, canvasW, canvasH, vr, stab, clearRgba,
                                        rgba, &oc0, &oc1, gerr);
    vdec_->unlockPair(h.f0, h.f1, toResult(oc0), toResult(oc1));
    if (ok) {
        copyGpuTiming();
        return true;
    }
    last_error_ = "GPU renderViewsVk failed: " + gpuError(gerr);
    return false;
}

void NativeStitchSource::ReleaseKeptPair(int handle)
{
    const auto it = kept_.find(handle);
    if (it == kept_.end())
        return;
    vdec_->freeFrame(it->second->f0);
    vdec_->freeFrame(it->second->f1);
    kept_.erase(it);
    if (handle == held_)
        held_ = 0;
}

size_t NativeStitchSource::KeptPairBytes() const
{
    return vdec_ ? static_cast<size_t>(vdec_->pairPictureBytes()) : 0;
}

bool NativeStitchSource::HoldNextPair(orbiscore::FramePts &pts)
{
    ReleaseHeldPair();
    held_ = KeepNextPair(pts);
    if (!held_ && last_error_ == "KeepNextPair without the fused view path")
        last_error_ = "HoldNextPair without the fused view path";
    return held_ != 0;
}

bool NativeStitchSource::RenderHeldViews(int canvasW, int canvasH,
                                         const std::vector<ViewRect> &views, const float stab[9],
                                         uint32_t clearRgba, std::vector<uint8_t> &rgba)
{
    if (!held_) {
        last_error_ = "RenderHeldViews without a held pair";
        return false;
    }
    return RenderKeptViews(held_, canvasW, canvasH, views, stab, clearRgba, rgba);
}

void NativeStitchSource::ReleaseHeldPair()
{
    if (held_)
        ReleaseKeptPair(held_);
}

bool NativeStitchSource::LensFramesAvailable() const
{
    return vdec_ && gpu_ && gpu_->lensExportReady() && !std::getenv("ORBIS_PLAYBACK_EQUIRECT");
}

void NativeStitchSource::TrimLensFrames()
{
    if (gpu_)
        gpu_->trimLensRing();
}

bool NativeStitchSource::ReleaseGpu()
{
    // A clip that fell back to the CPU holds nothing there, but is let go
    // too: ResumeGpu tries the GPU again.
    if (gpu_released_ || !kept_.empty() || (!vdec_ && !gpu_ && !gpu_fallback_.any()))
        return false; // nothing there, or frames kept on it
    // The next try is afresh, whatever failed before.
    gpu_decoder_failed_ = false;
    upload_failed_ = false;
    dropDecode();
    return true;
}

void NativeStitchSource::dropDecode()
{
    // The stitch first: on the all-GPU path it borrows the decoder's device.
    // Its lens ring lives on while a viewport shows one of its frames.
    gpu_.reset();
    if (proxy_)
        proxy_->drop(); // its frames are the decoder's
    vdec_.reset();
    demux_.reset(); // the CPU decode's: openDecode tries the GPU again
    gpu_released_ = true;
    resume_seek_ = true;
}

std::string NativeStitchSource::gpuError(std::string err, bool pairRead)
{
    if (err.empty() || !vdec_ || !core::sharedDeviceLost(device_gen_, gpu_ && gpu_->deviceLost()))
        return err;
    if (pairRead)
        resume_from_us_ = last_clip_us_;
    return "the graphics card was reset (" + err + ")";
}

bool NativeStitchSource::ResumeGpu()
{
    if (vdec_ && device_gen_ != core::sharedVulkanGeneration()) {
        // The device is lost: nothing on it works any more, the kept frames
        // included.
        while (!kept_.empty())
            ReleaseKeptPair(kept_.begin()->first);
        dropDecode();
    }
    if (!gpu_released_)
        return true;
    const auto t0 = std::chrono::steady_clock::now();
    if (!openDecode())
        return false; // still released: a later call tries again
    gpu_released_ = false;
    core::log::Info(
        "[NativeStitchSource] back on the %s in %.0f ms: %s\n",
        AllGpu()        ? (vaapi_decode_    ? "GPU (VA-API decode)"
                           : DecodesOnCpu() ? "GPU (CPU decode)"
                                            : "GPU")
        : vaapi_decode_ ? "GPU (VA-API decode to memory)"
                        : "CPU",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
        clip_path_.c_str());
    return true;
}

bool NativeStitchSource::resumeForRead()
{
    if (!ResumeGpu())
        return false;
    if (!resume_seek_)
        return true;
    // Where the source was: the frame after the last one read, or the
    // target of a seek that failed. SeekTo clears the flag once it has
    // worked; its pre-roll measures the seam into that frame as playing on
    // would have.
    return seekFromUs(resume_from_us_);
}

bool NativeStitchSource::ReadLensFrame(render::LensFrame &out)
{
    return orOnCpu([&] { return readLensFrame(out); });
}

bool NativeStitchSource::readLensFrame(render::LensFrame &out)
{
    blur_refused_ = false;
    ReleaseHeldPair(); // a held frame goes before the decoder moves on
    if (!resumeForRead())
        return false;
    if (!LensFramesAvailable()) {
        last_error_ = "ReadLensFrame without the all-GPU lens export path";
        return false;
    }
    AVFrame *f0 = nullptr;
    AVFrame *f1 = nullptr;
    orbiscore::FramePts pts;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool got = readPairVk(f0, f1, &pts, err);
    last_timing_ = ReadTiming{};
    last_timing_.decodeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!got) {
        last_error_ = gpuError(err); // empty at EOS
        return false;
    }
    resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it

    orbiscore::VulkanLensFrame lf0, lf1;
    vdec_->lockPair(f0, f1, lf0, lf1);
    std::string gerr;
    render::VulkanLensInput in0 = toRenderInput(lf0), in1 = toRenderInput(lf1);
    orbiscore::StitchGpuParams params = paramsWithSeam(pts, in0, in1);
    render::VulkanLensOutcome oc0 = asIs(in0), oc1 = asIs(in1);
    std::string blurErr;
    const bool blurred = blurQuadsAt(pts, params, blurErr);
    const bool ok = blurred && gpu_->fillLensFrameVk(in0, in1, params, out, &oc0, &oc1, gerr);
    vdec_->unlockPair(f0, f1, toResult(oc0), toResult(oc1));
    vdec_->freeFrame(f0);
    vdec_->freeFrame(f1);
    if (!blurred) {
        // Not decoded again: the next read goes on past it.
        refuseFrame(std::move(blurErr));
        out = render::LensFrame{};
        out.timestamp_ms = pts.ms;
        out.timestamp_us = pts.us;
        return false;
    }
    if (!ok) {
        // Most often the graphics memory is full for the moment: the next
        // read decodes this pair again rather than going on without it.
        last_error_ = "GPU fillLensFrameVk failed: " + gpuError(gerr);
        resume_from_us_ = last_clip_us_;
        resume_seek_ = true;
        return false;
    }
    out.timestamp_ms = pts.ms;
    out.timestamp_us = pts.us;
    copyGpuTiming();
    return true;
}

void NativeStitchSource::readCpuDecode(Frame &f)
{
    orbiscore::Image &a = cpu_lens_[0];
    orbiscore::Image &b = cpu_lens_[1];
    orbiscore::FramePts pts;
    std::string err;
    if (!readPairCpu(a, b, &pts, err)) {
        last_error_ = err; // empty on a clean end-of-stream
        NoFrame(f);
        return;
    }
    resume_from_us_ = last_clip_us_ + 1; // a resume carries on after it

    // A scrub's passing frame is stitched with the last frame's seam, as the
    // GPU path.
    const bool quickScrub = scrub_frame_;
    const bool scrub = quickScrub || (picture_repeat_ && !params_.depthSeam); // as the GPU path
    scrub_frame_ = false;
    // Depth-aware seam: the cost volume on the CPU here (no GPU-resident
    // lenses to run the GPU pass on).
    if (params_.depthSeam) {
        const auto t0 = std::chrono::steady_clock::now();
        seamStateFor(pts.ms, [&](const float *q) { // as the GPU path
            if (scrub)
                return false;
            orbiscore::MeasureSeamCutStats(*stitcher_, a, b, q, *cut_stats_);
            orbiscore::MeasureSeamCosts(*stitcher_, a, b, *seam_costs_);
            return true;
        });
        last_timing_.seamMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count();
    }
    const float *seamQ = params_.depthSeam ? seam_state_.q : nullptr;
    const orbiscore::SeamBlend *blend = params_.depthSeam ? &seam_state_.blend : nullptr;
    // The seam colour blend: the lenses' colour in the overlap at the
    // template's geometry, as the GPU path.
    orbiscore::StitchGpuParams p = paramsAt(pts);
    if (seam_colour_on_ && scrub) {
        repeatSeamColour(pts.ms, p, picture_repeat_ && !quickScrub);
    } else if (seam_colour_on_) {
        const auto t0 = std::chrono::steady_clock::now();
        applySeamColour(pts.ms, p, [&] {
            const float none[orbiscore::kSeamDepthBins] = {};
            orbiscore::MeasureSeamCutStats(*stitcher_, a, b, none, *cut_stats_);
            return true;
        });
        last_timing_.seamMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count();
    }
    // The seam flow: with the GPU stitch measured in its submission (below),
    // else its strips and flow on the CPU too.
    const bool flowOnGpu = seam_flow_on_ && gpu_;
    if (flowOnGpu) {
        p.seamFlowGpu = seam_flow_gpu_; // a scrub's frame: the last field
    } else if (seam_flow_on_) {
        if (!scrub) {
            const auto t0 = std::chrono::steady_clock::now();
            orbiscore::MeasureSeamFlowStrips(*stitcher_, seam_flow_grid_, a, b, *seam_flow_strips_);
            addSeamFlow();
            // On top of the seam colour blend's time when it measured this frame.
            last_timing_.seamMs =
                (seam_colour_on_ ? last_timing_.seamMs : 0.0) +
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                    .count();
        }
        p.seamFlow = seam_flow_field_;
        // With the colour blend, the fade between the lenses from its frames
        // and this frame's colour.
        if (seam_colour_on_ && seam_flow_field_ && !seam_flow_field_->empty() &&
            seam_fade_window_.size() > 0) {
            auto f = std::make_shared<orbiscore::SeamFlowField>(*seam_flow_field_);
            seam_fade_window_.solve(&p.seamColour[0][0], f->fade);
            p.seamFlow = std::move(f);
        }
    }

    // Measured as for any frame (as the GPU path), then the blur.
    std::string blurErr;
    if (!blurQuadsAt(pts, p, blurErr)) {
        refuseFrame(std::move(blurErr));
        refusedFrame(f, pts);
        return;
    }
    if (gpu_) {
        f.width = eq_w_;
        f.height = eq_h_;
        f.timestamp_ms = pts.ms;
        f.timestamp_us = pts.us;
        std::string gerr;
        if (seamQ) {
            std::copy(seamQ, seamQ + orbiscore::kSeamDepthBins, p.seamQ);
            p.seamBlend = *blend;
        }
        const bool measureFlow = flowOnGpu && !scrub;
        if (gpu_->stitch(a.rgb.data(), b.rgb.data(), p, eq_w_, eq_h_, f.rgba, gerr, measureFlow)) {
            if (measureFlow)
                seam_flow_gpu_ = true;
            return;
        }
        std::fprintf(stderr, "[NativeStitchSource] GPU stitch failed (%s); falling back to CPU\n",
                     gerr.c_str());
        gpu_.reset();
        gpu_fallback_.stitch = true;
        // The CPU's seam flow from the next frame on, where there is one.
        if (seam_flow_on_ && !seam_flow_estimator_)
            seam_flow_on_ = false;
    }

    orbiscore::Image eq;
    eq.alloc(eq_w_, eq_h_);
    if (cube_) {
        // The cube's CPU stitch has no privacy blur: a frame that needs one
        // isn't shown unblurred.
        if (!p.blur.empty()) {
            refuseFrame("the privacy blur needs the GPU stitch for this clip");
            refusedFrame(f, pts);
            return;
        }
        cube_->renderEquirect(a, b, eq);
        ToRgbaFrame(eq, pts, f);
        return;
    }
    stitcher_->renderEquirect(a, b, eq, seamQ, blend, p.blur.data(),
                              static_cast<int>(p.blur.size()),
                              p.seamColourActive ? &p.seamColour[0][0] : nullptr, p.seamFlow.get(),
                              p.seamColourActive ? &p.seamVeil[0][0] : nullptr);
    ToRgbaFrame(eq, pts, f);
}

Frame NativeStitchSource::ReadFrame()
{
    Frame f;
    ReadFrameInto(f);
    return f;
}

void NativeStitchSource::ReadFrameInto(Frame &into)
{
    orOnCpu([&] {
        readFrameInto(into);
        return !into.rgba.empty();
    });
}

void NativeStitchSource::readFrameInto(Frame &into)
{
    blur_refused_ = false;
    if (!resumeForRead()) {
        NoFrame(into);
        return;
    }
    if (vdec_) {
        readGpuAllVulkan(into);
        return;
    }
    if (demux_ && (stitcher_ || cube_)) {
        readCpuDecode(into);
        return;
    }
    last_error_ = "ReadFrame before a successful Open";
    NoFrame(into);
}

Frame NativeStitchSource::GetFrame(int64_t timestamp_ms)
{
    if (!SeekTo(timestamp_ms))
        return Frame{};
    return ReadFrame();
}

std::unique_ptr<IStitchSource> MakeStitchSource() { return std::make_unique<NativeStitchSource>(); }

} // namespace stitch
