#include "InsetCompositor.h"

#include "FlatVideoReader.h"
#include "ReframeRenderer.h" // GradeRgba

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace exportpipe {

namespace {

// BT.709 limited range, the export's encoding.
constexpr float kKr = 0.2126f, kKb = 0.0722f, kKg = 1.0f - kKr - kKb;

struct Yuv {
    float y, u, v;
};

Yuv toYuv(float r, float g, float b) // [0,1] rgb
{
    const float l = kKr * r + kKg * g + kKb * b;
    return {16.0f + 219.0f * l, 128.0f + 224.0f * (b - l) / (2.0f * (1.0f - kKb)),
            128.0f + 224.0f * (r - l) / (2.0f * (1.0f - kKr))};
}

uint8_t clamp8(float v) { return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L)); }

// The output frame's samples, read and written as values on the 8-bit scale
// (Y 16-235, as toYuv): NV12's bytes as they are, or P010's 16-bit words
// (the 10-bit code, x4, in the high bits) -- the 10-bit export.
struct Nv12Samples {
    using T = uint8_t;
    static float get(T v) { return v; }
    static T put(float v) { return clamp8(v); }
    static T widen(uint8_t v) { return v; }
};
struct P010Samples {
    using T = uint16_t;
    static float get(T v) { return v / 256.0f; }
    static T put(float v)
    {
        return static_cast<T>(std::clamp(std::lround(v * 4.0f), 0L, 1023L) << 6);
    }
    static T widen(uint8_t v) { return static_cast<T>(v << 8); }
};

// Sample x of row `row` (stride in bytes) of a plane of S::T.
template <typename S> typename S::T &at(uint8_t *plane, int stride, int row, int x)
{
    return reinterpret_cast<typename S::T *>(plane + size_t(row) * stride)[x];
}

// Bilinear sample of a premultiplied RGBA picture at pixel coordinates
// (texel centres at +0.5, edges clamped) -- what the viewport's linear
// sampler does. `out` is the straight colour; returns the alpha.
float sampleBilinear(const uint8_t *rgba, int w, int h, double fx, double fy, float out[3])
{
    fx = std::clamp(fx - 0.5, 0.0, double(w - 1));
    fy = std::clamp(fy - 0.5, 0.0, double(h - 1));
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float tx = static_cast<float>(fx - x0), ty = static_cast<float>(fy - y0);
    const uint8_t *p00 = rgba + (size_t(y0) * w + x0) * 4, *p10 = rgba + (size_t(y0) * w + x1) * 4;
    const uint8_t *p01 = rgba + (size_t(y1) * w + x0) * 4, *p11 = rgba + (size_t(y1) * w + x1) * 4;
    float v[4];
    for (int c = 0; c < 4; ++c) {
        const float top = p00[c] + (p10[c] - p00[c]) * tx;
        const float bot = p01[c] + (p11[c] - p01[c]) * tx;
        v[c] = (top + (bot - top) * ty) / 255.0f;
    }
    const float a = v[3];
    for (int c = 0; c < 3; ++c)
        out[c] = a >= 1.0f ? v[c] : a > 0.0f ? std::min(1.0f, v[c] / a) : 0.0f;
    return a;
}

// fn(begin, end) over rows [y0, y1) in bands of whole `step`s, across the
// cores; on this thread alone for a small area.
template <typename Fn> void parallelRows(int y0, int y1, int step, int64_t pixels, Fn fn)
{
    const unsigned hw = std::thread::hardware_concurrency();
    int workers = static_cast<int>(hw == 0 ? 4u : hw);
    if (pixels < 64 * 1024 || y1 - y0 < 2 * step)
        workers = 1;
    const int steps = (y1 - y0 + step - 1) / step;
    workers = std::clamp(workers, 1, std::max(1, steps));
    if (workers == 1) {
        fn(y0, y1);
        return;
    }
    const int band = (steps + workers - 1) / workers * step;
    std::vector<std::thread> pool;
    for (int b = y0 + band; b < y1; b += band)
        pool.emplace_back(fn, b, std::min(b + band, y1));
    fn(y0, std::min(y0 + band, y1));
    for (std::thread &t : pool)
        t.join();
}

// Whether `r` at `opacity` covers its pixels exactly as a copy of a picture
// of its own size would: opaque, square corners, no border, on whole pixels
// -- even ones, for NV12's chroma, in an output of even size. inset::shade
// then gives every pixel inside full coverage and every one outside none.
bool copyable(const inset::Rect &r, float opacity, int outW, int outH)
{
    const auto even = [](double v) {
        return std::abs(v - std::round(v)) < 1e-3 && (std::llround(v) & 1) == 0;
    };
    return opacity >= 1.0f && r.radius <= 0.0 && r.border <= 0.0 && !((outW | outH) & 1) &&
           even(r.x) && even(r.y) && even(r.w) && even(r.h);
}

// Copy an NV12 picture w x h (even) into the output at (rx, ry) (even),
// cropped to it; widened sample by sample into a P010 output.
template <typename S>
void copyNv12(const uint8_t *pic, int w, int h, int rx, int ry, uint8_t *yPlane, int yStride,
              uint8_t *uvPlane, int uvStride, int outW, int outH)
{
    const int x0 = std::max(0, rx), x1 = std::min(outW, rx + w);
    const int y0 = std::max(0, ry), y1 = std::min(outH, ry + h);
    if (x0 >= x1 || y0 >= y1)
        return;
    const uint8_t *picUv = pic + size_t(w) * h;
    const auto copyRow = [&](uint8_t *plane, int stride, int row, const uint8_t *src) {
        if constexpr (sizeof(typename S::T) == 1) {
            std::memcpy(plane + size_t(row) * stride + x0, src, size_t(x1 - x0));
        } else {
            for (int x = x0; x < x1; ++x)
                at<S>(plane, stride, row, x) = S::widen(src[x - x0]);
        }
    };
    parallelRows(y0, y1, 2, int64_t(x1 - x0) * (y1 - y0), [&](int b0, int b1) {
        for (int py = b0; py < b1; ++py)
            copyRow(yPlane, yStride, py, pic + size_t(py - ry) * w + (x0 - rx));
        for (int cy = b0 / 2; cy < b1 / 2; ++cy)
            copyRow(uvPlane, uvStride, cy, picUv + size_t(cy - ry / 2) * w + (x0 - rx));
    });
}

template <typename S>
void blendYuv(const uint8_t *rgba, int picW, int picH, const inset::Rect &r, float opacity,
              uint32_t borderRgb, uint8_t *yPlane, int yStride, uint8_t *uvPlane, int uvStride,
              int outW, int outH)
{
    if (r.empty() || opacity <= 0.0f || picW <= 0 || picH <= 0)
        return;
    const Yuv border = toYuv(((borderRgb >> 16) & 0xff) / 255.0f,
                             ((borderRgb >> 8) & 0xff) / 255.0f, (borderRgb & 0xff) / 255.0f);
    // Chroma blocks (2x2 luma) touching the rect.
    const int x0 = std::max(0, static_cast<int>(std::floor(r.x)) & ~1);
    const int y0 = std::max(0, static_cast<int>(std::floor(r.y)) & ~1);
    const int x1 = std::min(outW, static_cast<int>(std::ceil(r.x + r.w)) + 1);
    const int y1 = std::min(outH, static_cast<int>(std::ceil(r.y + r.h)) + 1);
    const double sx = picW / r.w, sy = picH / r.h;
    parallelRows(y0, y1, 2, int64_t(x1 - x0) * (y1 - y0), [&](int b0, int b1) {
        for (int by = b0; by < b1; by += 2) {
            for (int bx = x0; bx < x1; bx += 2) {
                float aSum = 0.0f, uSum = 0.0f, vSum = 0.0f;
                for (int dy = 0; dy < 2; ++dy) {
                    const int py = by + dy;
                    if (py >= outH)
                        continue;
                    for (int dx = 0; dx < 2; ++dx) {
                        const int px = bx + dx;
                        if (px >= outW)
                            continue;
                        const inset::Coverage c = inset::shade(px + 0.5, py + 0.5, r);
                        float a = c.alpha * opacity;
                        if (a <= 0.0f)
                            continue;
                        // The picture fills the rect.
                        float rgb[3];
                        // The border covers whatever the picture's alpha.
                        const float pa = sampleBilinear(rgba, picW, picH, (px + 0.5 - r.x) * sx,
                                                        (py + 0.5 - r.y) * sy, rgb);
                        a *= pa + (1.0f - pa) * c.border;
                        if (a <= 0.0f)
                            continue;
                        Yuv col = toYuv(rgb[0], rgb[1], rgb[2]);
                        if (c.border > 0.0f) {
                            col.y += (border.y - col.y) * c.border;
                            col.u += (border.u - col.u) * c.border;
                            col.v += (border.v - col.v) * c.border;
                        }
                        auto &yv = at<S>(yPlane, yStride, py, px);
                        const float yOld = S::get(yv);
                        yv = S::put(yOld + (col.y - yOld) * a);
                        aSum += a;
                        uSum += a * col.u;
                        vSum += a * col.v;
                    }
                }
                if (aSum <= 0.0f)
                    continue;
                // The block's chroma: the average coverage, premultiplied.
                const float a = aSum / 4.0f;
                auto &u = at<S>(uvPlane, uvStride, by / 2, bx);
                auto &v = at<S>(uvPlane, uvStride, by / 2, bx + 1);
                u = S::put(S::get(u) * (1.0f - a) + uSum / 4.0f);
                v = S::put(S::get(v) * (1.0f - a) + vSum / 4.0f);
            }
        }
    });
}

} // namespace

struct InsetCompositor::State {
    std::unique_ptr<FlatVideoReader> reader;
    std::unique_ptr<PictureSource> picture;
    bool failed = false;
    // The decoded frame graded (InsetClipJob::colorGrade), when it has one
    // (Nv12Converter::kPadding longer), and that as NV12 when it's copied.
    std::vector<uint8_t> graded;
    const VideoFrame *gradedFrom = nullptr;
    int64_t gradedPts = -1;
    float gradedRect[4] = {}; // where it was graded for (the effects)
    std::vector<uint8_t> gradedNv12;
    bool gradedNv12Done = false;
    Nv12Converter toNv12;
};

InsetCompositor::InsetCompositor(std::vector<InsetClipJob> jobs, int outW, int outH, double fps)
    : m_jobs(std::move(jobs))
    , m_outW(outW)
    , m_outH(outH)
    , m_fps(fps)
{
    for (size_t i = 0; i < m_jobs.size(); ++i)
        m_states.push_back(std::make_unique<State>());
}

InsetCompositor::~InsetCompositor() = default;

void InsetCompositor::blendNv12(const uint8_t *rgba, int picW, int picH, const inset::Rect &r,
                                float opacity, uint32_t borderRgb, uint8_t *yPlane, int yStride,
                                uint8_t *uvPlane, int uvStride, int outW, int outH)
{
    blendYuv<Nv12Samples>(rgba, picW, picH, r, opacity, borderRgb, yPlane, yStride, uvPlane,
                          uvStride, outW, outH);
}

void InsetCompositor::blendP010(const uint8_t *rgba, int picW, int picH, const inset::Rect &r,
                                float opacity, uint32_t borderRgb, uint8_t *yPlane, int yStride,
                                uint8_t *uvPlane, int uvStride, int outW, int outH)
{
    blendYuv<P010Samples>(rgba, picW, picH, r, opacity, borderRgb, yPlane, yStride, uvPlane,
                          uvStride, outW, outH);
}

bool InsetCompositor::layerAt(size_t i, const TimelineTime &at, bool nv12, Layer &layer,
                              std::string &err)
{
    const int64_t timelineMs = at.ms;
    const InsetClipJob &j = m_jobs[i];
    State &s = *m_states[i];
    if (timelineMs >= j.endMs()) {
        s.reader.reset(); // past it: free the decoder
        s.picture.reset();
        return false;
    }
    if (timelineMs < j.startMs || s.failed)
        return false;
    const int64_t localMs = timelineMs - j.startMs;
    const int64_t srcMs = j.trimInMs + static_cast<int64_t>(std::llround(localMs * j.speed));
    // The picture's: exact.
    const int64_t srcUs =
        j.trimInMs * 1000 + std::llround(double(at.us - j.startMs * 1000) * j.speed);
    inset::Look look = j.lookAt ? j.lookAt(srcMs) : inset::Look{};
    double aspect = j.aspect;
    Still still;
    if (j.still) {
        still = j.still->at(localMs);
        if (still.empty())
            return false;
        if (still.widthPerSize > 0.0) { // a title: placed by its picture
            look = inset::anchored(look, still.widthPerSize, still.anchorX);
            aspect = double(still.width) / std::max(1, still.height);
        }
    }
    look = inset::moved(look, j.motion, localMs, j.spanMs(), aspect,
                        double(m_outW) / std::max(1, m_outH));
    look.opacity *= inset::fadeGain(localMs, j.spanMs(), j.fadeInMs, j.fadeOutMs) *
                    inset::rampGain(localMs, j.spanMs(), j.rampFrom, j.rampTo);
    const inset::Rect rect = inset::place(look, j.frame, aspect, m_outW, m_outH);
    if (rect.empty() || look.opacity <= 0.0f)
        return false;
    if (j.still) { // blended, never copied
        layer = {still.rgba, still.rgba->data(), nullptr, still.width, still.height,
                 rect,       look.opacity,       0};
        return true;
    }
    if (j.picture) { // a 360 clip's view, rendered at the rect's size
        if (!s.picture) {
            s.picture = j.picture();
            if (!s.picture || !s.picture->open(err, m_cancel)) {
                const bool cancelled = m_cancel && m_cancel->load();
                err = j.path + ": " +
                      (cancelled     ? std::string("cancelled")
                       : err.empty() ? std::string("can't be read")
                                     : err);
                s.picture.reset();
                s.failed = true;
                return false;
            }
        }
        s.picture->setOutputSize(std::max(4, static_cast<int>(std::lround(rect.w)) & ~3),
                                 std::max(2, static_cast<int>(std::lround(rect.h)) & ~1));
        const VideoFrame *f = s.picture->frameAtUs(srcUs);
        if (!f) {
            if (!s.picture->lastError().empty())
                err = j.path + ": " + s.picture->lastError();
            return false;
        }
        layer = {{},        f->rgba.data(), nullptr,      f->width,
                 f->height, rect,           look.opacity, j.frame.borderRgb};
        return true;
    }
    if (!s.reader) {
        s.reader = std::make_unique<FlatVideoReader>();
        if (!s.reader->open(j.path, err)) {
            s.failed = true;
            return false;
        }
    }
    // A full-frame flat clip (or an inset like one) is copied into the
    // output as NV12, decoded straight to it at the rect's size; anything
    // else is blended from RGBA.
    const bool copy = nv12 && copyable(rect, look.opacity, m_outW, m_outH);
    const bool graded = !j.colorGrade.isNeutral();
    s.reader->setOutputFormat(copy && !graded ? FlatVideoReader::Format::Nv12
                                              : FlatVideoReader::Format::Rgba);
    if (copy) {
        s.reader->setOutputSize(static_cast<int>(std::lround(rect.w)),
                                static_cast<int>(std::lround(rect.h)));
    } else {
        // Decode at the rect's size (at most the source's): sampling is then
        // ~1:1 -- no aliasing from a big source shrunk by a bilinear tap.
        const auto &info = s.reader->info();
        s.reader->setOutputSize(
            std::min(info.width, std::max(2, static_cast<int>(std::lround(rect.w)))),
            std::min(info.height, std::max(2, static_cast<int>(std::lround(rect.h)))));
    }
    const VideoFrame *f = s.reader->frameAtUs(srcUs);
    if (!f) {
        if (!s.reader->lastError().empty())
            err = j.path + ": " + s.reader->lastError();
        return false;
    }
    layer = {{}, nullptr, nullptr, f->width, f->height, rect, look.opacity, j.frame.borderRgb};
    if (copy && !graded) {
        layer.nv12 = f->nv12.data();
        return true;
    }
    const uint8_t *rgba = f->rgba.data();
    if (graded) {
        const size_t bytes = size_t(f->width) * f->height * 4;
        // A flat clip's effects are placed against the output frame, so
        // they follow its rect.
        const float place[4] = {float(rect.x), float(rect.y), float(rect.w), float(rect.h)};
        // The grain's frame: the output frame the picture first shows at. A
        // picture shown again (a slower clip) keeps its grain, as a 360
        // clip's does.
        const uint32_t grain =
            j.colorGrade.effects.grain[0] != 0.0f ? fx::frameAt(timelineMs, m_fps) : 0u;
        if (s.gradedFrom != f || s.gradedPts != f->ptsMs ||
            s.graded.size() != bytes + Nv12Converter::kPadding ||
            (j.colorGrade.hasEffects() && !std::equal(place, place + 4, s.gradedRect))) {
            s.graded.resize(bytes + Nv12Converter::kPadding);
            std::memcpy(s.graded.data(), f->rgba.data(), bytes);
            if (grain != 0u) {
                color::Grade g = j.colorGrade;
                g.effects.setFrame(grain);
                GradeRgba(s.graded.data(), f->width, f->height, g, place, m_outW, m_outH);
            } else {
                GradeRgba(s.graded.data(), f->width, f->height, j.colorGrade, place, m_outW,
                          m_outH);
            }
            s.gradedFrom = f;
            s.gradedPts = f->ptsMs;
            std::copy(place, place + 4, s.gradedRect);
            s.gradedNv12Done = false;
        }
        rgba = s.graded.data();
        if (copy) {
            if (!s.gradedNv12Done && !s.toNv12.convert(rgba, f->width, f->height, s.gradedNv12)) {
                err = j.path + ": can't convert the graded picture";
                return false;
            }
            s.gradedNv12Done = true;
            layer.nv12 = s.gradedNv12.data();
            return true;
        }
    }
    layer.rgba = rgba;
    return true;
}

bool InsetCompositor::composite(const TimelineTime &at, uint8_t *y, int yStride, uint8_t *uv,
                                int uvStride, std::string &err, bool p010)
{
    for (size_t i = 0; i < m_jobs.size(); ++i) {
        Layer l;
        if (!layerAt(i, at, true, l, err)) {
            if (!err.empty())
                return false;
        } else if (l.nv12) {
            const int rx = static_cast<int>(std::lround(l.rect.x));
            const int ry = static_cast<int>(std::lround(l.rect.y));
            if (p010)
                copyNv12<P010Samples>(l.nv12, l.w, l.h, rx, ry, y, yStride, uv, uvStride, m_outW,
                                      m_outH);
            else
                copyNv12<Nv12Samples>(l.nv12, l.w, l.h, rx, ry, y, yStride, uv, uvStride, m_outW,
                                      m_outH);
        } else if (p010) {
            blendP010(l.rgba, l.w, l.h, l.rect, l.opacity, l.borderRgb, y, yStride, uv, uvStride,
                      m_outW, m_outH);
        } else {
            blendNv12(l.rgba, l.w, l.h, l.rect, l.opacity, l.borderRgb, y, yStride, uv, uvStride,
                      m_outW, m_outH);
        }
    }
    return true;
}

bool InsetCompositor::compositeRgb(const TimelineTime &at, uint8_t *rgb, int stride,
                                   int bytesPerPixel, std::string &err)
{
    for (size_t i = 0; i < m_jobs.size(); ++i) {
        Layer l;
        if (layerAt(i, at, false, l, err))
            blendRgb(l.rgba, l.w, l.h, l.rect, l.opacity, l.borderRgb, rgb, stride, bytesPerPixel,
                     m_outW, m_outH);
        else if (!err.empty())
            return false;
    }
    return true;
}

void InsetCompositor::blendRgb(const uint8_t *rgba, int picW, int picH, const inset::Rect &r,
                               float opacity, uint32_t borderRgb, uint8_t *out, int stride, int bpp,
                               int outW, int outH)
{
    if (r.empty() || opacity <= 0.0f || picW <= 0 || picH <= 0)
        return;
    const float border[3] = {((borderRgb >> 16) & 0xff) / 255.0f,
                             ((borderRgb >> 8) & 0xff) / 255.0f, (borderRgb & 0xff) / 255.0f};
    const int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    const int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    const int x1 = std::min(outW, static_cast<int>(std::ceil(r.x + r.w)) + 1);
    const int y1 = std::min(outH, static_cast<int>(std::ceil(r.y + r.h)) + 1);
    const double sx = picW / r.w, sy = picH / r.h;
    parallelRows(y0, y1, 1, int64_t(x1 - x0) * (y1 - y0), [&](int b0, int b1) {
        for (int py = b0; py < b1; ++py) {
            uint8_t *row = out + size_t(py) * stride;
            for (int px = x0; px < x1; ++px) {
                const inset::Coverage c = inset::shade(px + 0.5, py + 0.5, r);
                float a = c.alpha * opacity;
                if (a <= 0.0f)
                    continue;
                float col[3];
                const float pa = sampleBilinear(rgba, picW, picH, (px + 0.5 - r.x) * sx,
                                                (py + 0.5 - r.y) * sy, col);
                a *= pa + (1.0f - pa) * c.border;
                if (a <= 0.0f)
                    continue;
                uint8_t *p = row + size_t(px) * bpp;
                for (int k = 0; k < 3; ++k) {
                    const float v = col[k] + (border[k] - col[k]) * c.border;
                    p[k] = clamp8(p[k] + (v * 255.0f - p[k]) * a);
                }
            }
        }
    });
}

} // namespace exportpipe
