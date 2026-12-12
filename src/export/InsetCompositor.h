#pragma once

#include "ColorLut.h" // color::Grade
#include "InsetGeometry.h"
#include "PictureSource.h"
#include "StillSource.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Composites the flat main-track clips and the video tracks' insets into the
// export's output frames. Runs on the NV12 (or, for a 10-bit export, P010)
// frame just before it's encoded, so the GPU export path (frames reprojected
// straight to NV12 / P010) and the CPU fallback (RGBA -> NV12 through
// swscale) share one implementation -- the same way the colour grade is
// applied in both. Placement and edge / corner /
// border shading are inset::place / inset::shade, exactly what the viewport
// draws. A layer that covers its rect fully on whole pixels -- a flat clip
// filling the frame, mostly -- is decoded to NV12 at its size and copied in;
// the rest are blended per pixel, across the cores.
//
// Each clip's frames come from its own FlatVideoReader (or PictureSource,
// for a 360 clip's view), opened on first use and closed once the export is
// past the clip.

namespace exportpipe {

class FlatVideoReader;

struct InsetClipJob {
    std::string path;
    int64_t startMs = 0;  // timeline position
    int64_t trimInMs = 0; // source time
    int64_t trimOutMs = 0;
    double speed = 1.0;
    double aspect = 16.0 / 9.0; // display width / height
    int64_t fadeInMs = 0;
    int64_t fadeOutMs = 0;
    // Opacity over the clip, on top of the look's and the fades: a straight
    // ramp from rampFrom at its start to rampTo at its end (a transition's
    // other clip).
    float rampFrom = 1.0f;
    float rampTo = 1.0f;
    inset::Frame frame;
    // The look at a source time (keyframes sampled; fades not applied).
    // Called on the export thread.
    std::function<inset::Look(int64_t sourceMs)> lookAt;
    // How it comes on and goes off: where lookAt's look is drawn, moved at
    // the clip's edges (inset::moved).
    inset::Motion motion;
    // A flat main-track clip's colour grade (ReframeView::colorGrade);
    // default = none.
    color::Grade colorGrade;
    // A title (or a dip's black): its pictures from this instead of a
    // file's frames (`path` unused), asked for at each frame. A title's is
    // placed by its own numbers (Still::widthPerSize, inset::anchored) and
    // shape. Blended by its alpha, like every picture.
    std::shared_ptr<StillSource> still;
    // A 360 clip's view (a transition's other clip): its frames from this
    // instead of a file's (`path` names it in messages). It carries its own
    // grade.
    PictureSource::Factory picture;

    int64_t spanMs() const
    {
        return static_cast<int64_t>(std::llround((trimOutMs - trimInMs) / speed));
    }
    int64_t endMs() const { return startMs + spanMs(); }
};

// An output frame's timeline time, twice. `ms` rounded: where the clips'
// spans, fades and keyframes are placed, so a cut lands on the same frame
// for the layers as for the main track (whose frames are given out by
// their rounded times too). `us` exact: which of a clip's pictures shows
// (PictureSource::frameAtUs) -- rounded, the output frames of a clip on
// the output's frame grid land either side of its frames by turns, and the
// clip repeats and drops frames.
struct TimelineTime {
    int64_t ms = 0;
    int64_t us = 0;
    // Output frame `k` at `fps`.
    static TimelineTime ofFrame(int64_t k, double fps)
    {
        const double frameMs = 1000.0 / fps;
        return {std::llround(k * frameMs), std::llround(k * frameMs * 1000.0)};
    }
    // A time that is a whole ms (a screenshot's).
    static TimelineTime ofMs(int64_t ms) { return {ms, ms * 1000}; }
};

class InsetCompositor {
public:
    // `jobs` bottom-most first (drawn in that order). `fps`: the output's
    // frame rate, which numbers the frames a flat clip's film grain is drawn
    // for (fx::frameAt: the frame its picture first shows at); 0 = the same
    // grain on every picture.
    InsetCompositor(std::vector<InsetClipJob> jobs, int outW, int outH, double fps = 0.0);
    ~InsetCompositor();

    bool empty() const { return m_jobs.empty(); }
    // Set (by whoever runs it) when the user cancels: a layer still opening
    // stops waiting (PictureSource::open), and composite() fails, its
    // `err` saying "cancelled".
    void setCancel(const std::atomic<bool> *cancel) { m_cancel = cancel; }

    // Blend every inset showing at timeline time `at` into an NV12
    // frame (BT.709 limited range, like the export's) -- or, with `p010`, a
    // P010 one (16-bit samples, the 10-bit code in the high bits; strides in
    // bytes). False (with `err`) when a clip's file can't be read.
    bool composite(const TimelineTime &at, uint8_t *y, int yStride, uint8_t *uv, int uvStride,
                   std::string &err, bool p010 = false);
    // The same into a packed RGB (bytesPerPixel 3) or RGBA (4) picture of
    // the output size -- the screenshot button's still.
    bool compositeRgb(const TimelineTime &at, uint8_t *rgb, int stride, int bytesPerPixel,
                      std::string &err);

    // Blend one RGBA picture (picW x picH, already the rect's size or any
    // size -- it is sampled by position; alpha premultiplied, so a video's
    // opaque frame and a title's transparent one go the same way) into NV12
    // at `rect` with `opacity`.
    // Exposed for tests.
    static void blendNv12(const uint8_t *rgba, int picW, int picH, const inset::Rect &rect,
                          float opacity, uint32_t borderRgb, uint8_t *y, int yStride, uint8_t *uv,
                          int uvStride, int outW, int outH);
    // The same into P010 (strides in bytes).
    static void blendP010(const uint8_t *rgba, int picW, int picH, const inset::Rect &rect,
                          float opacity, uint32_t borderRgb, uint8_t *y, int yStride, uint8_t *uv,
                          int uvStride, int outW, int outH);

    static void blendRgb(const uint8_t *rgba, int picW, int picH, const inset::Rect &rect,
                         float opacity, uint32_t borderRgb, uint8_t *rgb, int stride,
                         int bytesPerPixel, int outW, int outH);

private:
    struct State;
    // The picture to draw for job `i` at `at` and where: false if
    // it isn't showing (or on error: `err` set). With `nv12` (the output
    // is), one that's a plain copy (opaque, square, on whole even pixels)
    // comes as NV12 of the rect's size, to copy; else RGBA, to blend.
    struct Layer {
        std::shared_ptr<const std::vector<uint8_t>> keep; // a still's picture, held
        const uint8_t *rgba = nullptr;
        const uint8_t *nv12 = nullptr;
        int w = 0, h = 0;
        inset::Rect rect;
        float opacity = 0.0f;
        uint32_t borderRgb = 0;
    };
    bool layerAt(size_t i, const TimelineTime &at, bool nv12, Layer &layer, std::string &err);
    std::vector<InsetClipJob> m_jobs;
    std::vector<std::unique_ptr<State>> m_states;
    int m_outW, m_outH;
    double m_fps;
    const std::atomic<bool> *m_cancel = nullptr;
};

} // namespace exportpipe
