// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/Image.h>
#include <orbis-core/media/LensDemuxer.h>

#include <cstdint>
#include <string>
#include <vector>

// Random-access and sequential decode of an Insta360 `.insv` file's fisheye
// video streams.
//
// An `.insv` carries one HEVC video stream per lens (two on the X5, index 0 and
// 1, each 3840x3840) plus audio. This opens the container and decodes fisheye
// frames -- either a single frame at an arbitrary timestamp (readFrameAt, for a
// still / spike / scrub) or the stream played strictly forward (seekTo +
// readNextPair, for NativeStitchSource driving live playback).
//
// The demux, decoders and seeking are LensDemuxer's, shared with
// VulkanVideoDecoder; this adds the decoder set-up and the RGB conversion.
// The decoders are FFmpeg's software ones, or with a VA-API device given to
// open() the GPU's through VA-API: its frames are copied to memory and
// converted the same way, so everything after the decode is shared.
// FFmpeg-dependent, hence in its own static lib (`orbiscore_media`); the
// projection/gyro core (`insv`) stays dependency-free. Cleanroom otherwise --
// no Qt, no Vulkan.
//
// One FisheyeDemux instance holds a single shared demux read position plus a
// persistent decoder per lens. Do not interleave readFrameAt() with the
// sequential API on the same instance -- readFrameAt() re-seeks and resets the
// sequential playhead. NativeStitchSource uses only the sequential API;
// tools/orbis_stitch uses only readFrameAt().

struct AVBufferRef;
struct AVFrame;
struct SwsContext;

namespace orbiscore {

class FisheyeDemux {
public:
    FisheyeDemux() = default;
    ~FisheyeDemux();
    FisheyeDemux(const FisheyeDemux &) = delete;
    FisheyeDemux &operator=(const FisheyeDemux &) = delete;

    // Opens `path`, inventories its video streams, and spins up a persistent
    // decoder per lens. Returns false with `err` set on failure.
    bool open(const std::string &path, std::string &err);
    // The same for lenses that may come from several files (LensDemuxer::open).
    bool open(const std::vector<LensSource> &lenses, std::string &err);
    // A clip in parts, played back to back (LensDemuxer::open).
    bool open(const std::vector<ClipPart> &parts, std::string &err);
    // The same, decoded by `vaapiDevice`'s hardware decoder (an FFmpeg
    // VA-API device; the decoders keep their own references). Only H.264
    // and H.265, whose decoders give the same pixels everywhere: a JPEG
    // decoder needn't. Each lens's first frame is decoded here, since FFmpeg
    // sets the hardware decoder up only then; false with `err` set if a
    // stream isn't one of those codecs, or the device can't decode it (its
    // profile, or a full graphics memory) -- no lens falls back to the
    // software decoder. The caller opens again without the device then.
    bool open(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice, std::string &err);

    int lensCount() const { return m_demux.lensCount(); }
    const InsvStreamInfo &lens(int i) const { return m_demux.lens(i); }
    // Lens `i`'s picture, as a read gives it: its part of the stream's frame
    // (LensSource::rect), the whole frame for a lens with a stream of its
    // own. Smaller than lens(i)'s size where lenses share a frame (a photo
    // series, a proxy).
    int lensWidth(int i) const;
    int lensHeight(int i) const;

    // Decodes lens `lens`'s frame at ~`timestampMs` into `out` (RGB24): seekTo
    // + decode forward to the first frame at or after the timestamp. Moves the
    // sequential playhead. Returns false with `err` set on
    // failure.
    bool readFrameAt(int lens, int64_t timestampMs, Image &out, std::string &err);

    // Positions the shared playhead so the next readNextPair() returns the first
    // fully-decoded frame pair at or after `timestampMs`. A target a little
    // ahead, with no keyframe since the last pair read, decodes forward from
    // there instead of from the keyframe again (LensDemuxer). Returns false
    // with `err` set on failure.
    bool seekTo(int64_t timestampMs, std::string &err);
    // See LensDemuxer::seekToUs.
    bool seekToUs(int64_t fromUs, std::string &err);

    // The keyframe nearest `timestampMs` (lens 0's index), in ms as a read
    // reports its frame (MsOfUs), so seekTo() of it lands on that keyframe
    // and decodes nothing else; `timestampMs` itself if the index is
    // unavailable. For scrubbing.
    int64_t nearestKeyframeMs(int64_t timestampMs) const;
    // See orbiscore::KeyframesAroundMs.
    void keyframesAroundMs(int64_t timestampMs, int64_t &before, int64_t &after) const;

    // Returns the next lens-0 / lens-1 fisheye frame pair (RGB24) in play order,
    // each lens its part of its frame (LensSource::rect: a camera's proxy holds
    // both in one),
    // decoding strictly forward -- no per-call seek, no decoder flush.
    // `*pts` (may be null) gets the pair's presentation time.
    // Returns false with `err` empty at end-of-stream, or `err` set on error.
    // A pair that fails to convert is an error and is gone: the next call
    // returns the pair after it. Requires exactly 2 lens streams.
    bool readNextPair(Image &out0, Image &out1, FramePts *pts, std::string &err);

    // The same pair as the decoder gave it, without the RGB conversion: luma
    // and the interleaved CbCr plane, NV12 (8-bit) or P010 (16-bit samples,
    // the 10 bits at the top). For a consumer that converts the planes itself
    // -- the GPU stitch's ycbcr conversion and the viewport's fused view.
    struct Planes {
        // One lens's part of its picture (LensSource::rect), the pointer its
        // first row, `yStride` / `uvStride` bytes apart.
        struct Lens {
            const uint8_t *y = nullptr;
            int yStride = 0;
            const uint8_t *uv = nullptr;
            int uvStride = 0;
            int width = 0; // the lens's picture, luma samples
            int height = 0;
        };
        Lens lens[2];
        int bitDepth = 8; // 8 (NV12) or 10 (P010)
        YcbcrCoding ycbcr;
    };
    // `out` points into the decoder's frame or this instance's own buffers:
    // valid until the next read on this instance.
    bool readNextPairPlanes(Planes &out, FramePts *pts, std::string &err);

private:
    void close();
    // `frm` as RGB24 into `out`, a hardware frame copied to memory first;
    // false with `err` set if that or swscale fails.
    bool convert(const AVFrame *frm, const InsvStreamInfo &stream, Image &out, std::string &err);
    // Hardware frame `frm` into m_planar (through m_download); false with
    // `err` set.
    bool download(const AVFrame *frm, std::string &err);
    // m_sws made anew for `w` x `h` `srcFmt` to RGB24; false (and none) if
    // swscale can't.
    bool makeSws(int w, int h, int srcFmt);
    // m_swsSrc and m_swsDst made; false with `err` set (and closed) if not.
    bool makeConvertFrames(std::string &err);
    // Cuts lens `lens`'s part (m_rect) out of `img`; a whole frame stays.
    void crop(int lens, Image &img) const;
    // Lens `lens`'s part of `from` into `out` (`from` itself: a whole frame).
    void cropInto(int lens, const Image &from, Image &out) const;

    // open()'s for both: the decoder set-up, null for the software decoders.
    bool openWith(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice, std::string &err);

    LensDemuxer m_demux;
    // A hardware frame copied to memory (NV12 / P010), and the same as the
    // software decoder's planar pictures for the conversion; their buffers
    // kept from frame to frame.
    AVFrame *m_download = nullptr;
    AVFrame *m_planar = nullptr;
    // The same for readNextPairPlanes(): one copied hardware frame per lens
    // (a proxy holds both in one), and the interleaved CbCr of a software
    // decoder's planar picture.
    AVFrame *m_hold[2] = {nullptr, nullptr};
    std::vector<uint8_t> m_uvScratch[2];
    Image m_frame; // both lenses' frame converted, kept for the next (readNextPair)
    SwsContext *m_sws = nullptr;
    AVFrame *m_swsSrc = nullptr; // convert()'s frames for swscale, kept from call to call
    AVFrame *m_swsDst = nullptr;
    int m_swsW = 0, m_swsH = 0; // the size and source format m_sws was made for
    int m_swsFmt = -1;
    int m_swsSrcFullRange = -1; // last range fed to sws_setColorspaceDetails (-1 = unset)
    int m_swsCoefId = -1;       // last SWS_CS_* matrix id set
    LensRect m_rect[2];         // each lens's part of its frame, the first part's
};

} // namespace orbiscore
