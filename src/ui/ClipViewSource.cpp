#include "ClipViewSource.h"

#include <NativeStitchSource.h>
#include <ReframeRenderer.h> // exportpipe::RenderRectilinear

#include <algorithm>
#include <cmath>
#include <utility>

ClipViewSource::ClipViewSource(Spec spec)
    : m_spec(std::move(spec))
{
    // Known before prepare(): LentClipView asks for its frames, half a frame
    // ahead, before the stabilizer is built.
    if (m_spec.fps > 0.0)
        m_fps = m_spec.fps;
}

ClipViewSource::~ClipViewSource() = default;

bool ClipViewSource::open(std::string &err, const std::atomic<bool> *cancel)
{
    if (!prepare(cancel)) {
        err.clear();
        return false;
    }
    return openOwn(err);
}

bool ClipViewSource::prepare(const std::atomic<bool> *cancel)
{
    if (!m_spec.job.buildStab([cancel](double) { return !cancel || !cancel->load(); }))
        return false;
    if (m_spec.fps > 0.0)
        m_fps = m_spec.fps;
    return true;
}

bool ClipViewSource::openOwn(std::string &err, bool cpuDecode)
{
    const ReframeExportController::ClipJob &job = m_spec.job;
    stitch::PreviewStitchConfig sc;
    sc.width = m_spec.stitchWidth & ~1;
    sc.height = sc.width / 2 & ~1;
    sc.lensGuard = job.lensGuard;
    sc.lensCalibration = job.lensCalibration;
    sc.method = job.stitchMethod;
    sc.seamColourBlend = job.seamColourBlend;
    sc.seamFlow = job.seamFlow;
    m_src = std::make_unique<stitch::NativeStitchSource>();
    m_src->SetCpuDecode(cpuDecode);
    if (!m_src->Open(job.clipPath.toStdString(), sc)) {
        err = m_src->GetLastError();
        m_src.reset();
        return false;
    }
    m_src->SetCaptureTiming(ReframeExportController::captureTimingFor(job.stab));
    m_src->SetSeamCorrection(job.seamCorrection);
    m_src->SetLensColour(job.lensColour);
    if (job.blur && !m_src->SetBlurQuads(job.blur)) {
        err = "this stitch can't apply the privacy blur: " + job.clipPath.toStdString();
        m_src.reset();
        return false;
    }
    if (m_src->GetInfo().fps > 0.0)
        m_fps = m_src->GetInfo().fps;
    return true;
}

void ClipViewSource::setOutputSize(int width, int height)
{
    m_w = std::max(4, width & ~3); // the fused pass's needs
    m_h = std::max(2, height & ~1);
}

bool ClipViewSource::read(exportpipe::VideoFrame &out)
{
    if (!m_src)
        return false;
    if (readFrom(*m_src, out))
        return true;
    m_error = m_src->GetLastError(); // empty at the end of the clip
    m_refused = m_src->GetLastFailure() == stitch::IStitchSource::ReadFailure::TooManyBlurRegions;
    return false;
}

bool ClipViewSource::readFrom(stitch::NativeStitchSource &src, exportpipe::VideoFrame &out)
{
    const ReframeExportController::ClipJob &job = m_spec.job;
    // The film grain's frame: the source frame's number -- a layer doesn't
    // know its timeline time, and the grain only has to change with the
    // picture.
    color::Grade grade = job.colorGrade;
    const double fps = m_spec.fps;
    // The view and stabilization at the frame's own time, as the export.
    auto poseAt = [&job, &grade, fps](const orbiscore::FramePts &pts, view::Pose &pose,
                                      float stab[9]) {
        grade.effects.setFrame(fx::frameAt(pts.ms, fps));
        if (job.poseAt)
            job.poseAt(pts.ms, pose);
        if (job.stab) {
            float m[3][3];
            job.stab->correctionMatrix(pts.sec(), m);
            std::copy(&m[0][0], &m[0][0] + 9, stab);
        }
    };
    stitch::Frame f;
    if (src.GpuViewAvailable()) {
        ReframeExportController::applyPanes(src, job, m_w, m_h); // at this size
        f = src.ReadViewFrame(m_w, m_h, poseAt, &grade);         // poseAt sets its frame
    }
    // Without the fused view, or no longer with it (the GPU's decoder failed
    // just now, and the clip went on without the all-GPU path).
    if (!src.GpuViewAvailable()) {
        const stitch::Frame eq = src.ReadFrame();
        if (!eq.rgba.empty()) {
            exportpipe::ReframeView view;
            poseAt({eq.timestamp_ms, eq.timestamp_us}, view.pose, view.stab);
            view.aspect = float(m_w) / m_h;
            view.colorGrade = grade;
            f.rgba.resize(size_t(m_w) * m_h * 4);
            const std::vector<exportpipe::PaneView> panes =
                ReframeExportController::paneViews(job, m_w, m_h, eq.timestamp_ms, view.pose);
            if (panes.empty())
                exportpipe::RenderRectilinear(eq.rgba.data(), eq.width, eq.height, f.rgba.data(),
                                              m_w, m_h, view);
            else
                exportpipe::RenderRectilinearPanes(
                    eq.rgba.data(), eq.width, eq.height, f.rgba.data(), m_w, m_h, panes,
                    ReframeExportController::fillRgba(job.split), view);
            f.width = m_w;
            f.height = m_h;
            f.timestamp_ms = eq.timestamp_ms;
            f.timestamp_us = eq.timestamp_us;
        }
    }
    if (f.rgba.empty())
        return false;
    out.ptsMs = f.timestamp_ms;
    out.ptsUs = f.timestamp_us;
    out.width = f.width;
    out.height = f.height;
    out.rgba = std::move(f.rgba);
    return true;
}

const exportpipe::VideoFrame *ClipViewSource::frameAtUs(int64_t us)
{
    m_refused = false;
    if (!m_src)
        return nullptr;
    const double halfFrameUs = 5e5 / m_fps;
    // Behind the frame shown, or well ahead of it: jump there. The source
    // seeks to the first frame at or after a time, so half a frame early:
    // that's the frame whose window holds `us`, as below. At `us` itself it
    // can be the next one, which at a transition layer's end lies past the
    // layer's span. The seek is to the ms: the loop below settles on the
    // exact frame.
    if (!m_haveCur || us + halfFrameUs < m_cur.ptsUs || us > m_cur.ptsUs + 1000000) {
        m_haveCur = m_haveNext = false;
        if (!m_src->SeekTo(
                std::max<int64_t>(0, int64_t(std::floor((us - halfFrameUs) / 1000.0))))) {
            m_error = m_src->GetLastError();
            return nullptr;
        }
        if (!read(m_cur))
            return nullptr;
        m_haveCur = true;
    }
    // Else on: the frame whose time window [pts - half, pts + half) holds
    // `us`, as the export conforms the main clip's -- in exact times, as
    // there.
    for (;;) {
        if (!m_haveNext) {
            if (!read(m_next)) {
                // A frame too busy to blur: not the end, and no picture to
                // hold up in its place (refused()) -- the export stops there.
                if (m_refused)
                    return nullptr;
                break; // the end: the last one stays
            }
            m_haveNext = true;
        }
        if (m_next.ptsUs - halfFrameUs > us)
            break;
        std::swap(m_cur, m_next);
        m_haveNext = false;
    }
    return &m_cur;
}

bool ClipViewSource::readNext(exportpipe::VideoFrame &out)
{
    m_refused = false;
    if (m_haveNext) {
        out = std::move(m_next);
        m_haveNext = false;
        return true;
    }
    return read(out);
}
