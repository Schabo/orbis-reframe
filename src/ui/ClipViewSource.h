#pragma once

#include <PictureSource.h> // exportpipe::PictureSource

#include "ReframeExportController.h" // ReframeExportController::ClipJob

#include <orbis-core/stab/GyroStabilizer.h> // orbiscore::StabConfig

#include <memory>
#include <string>

namespace stitch {
class NativeStitchSource;
}

// A 360 clip's view as a layer's pictures (exportpipe::PictureSource): the
// other clip of a transition, drawn over the main picture in playback, the
// export and a screenshot. It renders the clip the way the export does --
// its own stitch (lens guards, depth-aware seam, seam fine-tune, privacy
// blur, capture-time correction), its reframe path and stabilization at
// each frame's own time, its colour grade -- through the fused GPU pass
// (else an equirect reprojected on the CPU).
class ClipViewSource : public exportpipe::PictureSource {
public:
    struct Spec {
        ReframeExportController::ClipJob job;
        // The stitch's equirect width (2:1); 0 = the preview's automatic
        // size. Only the CPU fallback reprojects from it.
        int stitchWidth = 0;
        // The clip's frame rate. Its stabilizer, when job.stab is null, is
        // built on open() (ClipJob::buildStab: waits for the clip's motion
        // data, so not on the GUI thread).
        double fps = 0.0;
    };

    explicit ClipViewSource(Spec spec);
    ~ClipViewSource() override;

    // prepare() + openOwn().
    bool open(std::string &err, const std::atomic<bool> *cancel) override;
    // What the view needs besides a source: the stabilizer (waits for the
    // clip's motion data, so not on the GUI thread) and the frame rate.
    // False when `cancel` (optional) ended the wait.
    bool prepare(const std::atomic<bool> *cancel = nullptr);
    // Open its own stitch of the clip, with the clip's settings on it; with
    // `cpuDecode` decoded on the CPU (NativeStitchSource::SetCpuDecode).
    bool openOwn(std::string &err, bool cpuDecode = false);
    // Render the next frame of `src` -- a stitch of this clip opened by
    // someone else (playback's, lent to a transition layer), with the
    // clip's stitch settings already on it -- into `out`. Needs prepare().
    // False at the end or on an error (src.GetLastError()).
    bool readFrom(stitch::NativeStitchSource &src, exportpipe::VideoFrame &out);

    double fps() const override { return m_fps; }
    void setOutputSize(int width, int height) override;
    const exportpipe::VideoFrame *frameAtUs(int64_t us) override;
    bool readNext(exportpipe::VideoFrame &out) override;
    bool refused() const override { return m_refused; }
    const std::string &lastError() const override { return m_error; }

private:
    // Render the next frame into `out`. False at the end or on error.
    bool read(exportpipe::VideoFrame &out);

    Spec m_spec;
    std::unique_ptr<stitch::NativeStitchSource> m_src;
    double m_fps = 30.0;
    int m_w = 1280, m_h = 720;
    exportpipe::VideoFrame m_cur; // what frameAtUs() handed out last
    bool m_haveCur = false;
    exportpipe::VideoFrame m_next; // read ahead of it, not handed out yet
    bool m_haveNext = false;
    std::string m_error;
    bool m_refused = false; // the last read's frame was refused for its blur
};
