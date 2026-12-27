// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/media/LensDemuxer.h>

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Sequential decode of an .insv file's two fisheye streams into Vulkan
// frames: readNextPair() hands back two AVFrame*s carrying AVVkFrame (NV12 or
// P010, one 2-plane image each), which a Vulkan compute stitch samples
// directly. Where the pictures come from is the decode kind (open()):
// FFmpeg's Vulkan hwaccel, whose frames never leave the GPU; or, for a GPU
// whose Vulkan video can't decode the clip, VA-API or FFmpeg's software
// decoder, whose pictures are uploaded into frames of the same kind on the
// same device. A consumer can't tell the kinds apart, so a clip any of them
// decodes is stitched the same way.
//
// The decoder runs on an FFmpeg Vulkan hw device the caller creates
// (av_hwdevice_ctx_create with AV_HWDEVICE_TYPE_VULKAN) and passes to open();
// FFmpeg owns its VkInstance/VkDevice, and deviceHandles() exposes them so the
// compute stitch can run on the same device. A program with several decoders
// is best served by one device for all of them: creating one costs ~0.3 s,
// and on the NVIDIA driver it stalls other threads' presents meanwhile, so
// opening a clip mid-playback shouldn't create another. When decoders on
// several threads share it, a submission to it from outside FFmpeg must hold
// the queue's lock (queueLock()).
//
// Frames are allocated CONCURRENT across FFmpeg's queue families, so no
// queue-family ownership transfer is needed.
//
// The demux, decoders and seeking are LensDemuxer's, shared with FisheyeDemux;
// this adds the hwaccel set-up, the upload and the frame locking.
//
// Part of orbiscore_media (needs FFmpeg + Vulkan). Not thread-safe.

struct AVBufferRef;
struct AVFrame;

namespace orbiscore {

using VulkanVideoStreamInfo = InsvStreamInfo;

// One decoded fisheye frame's Vulkan handles, pulled from its AVVkFrame under
// the frame lock (see lockFrame). Consumed by render::VulkanFisheyeStitcher.
struct VulkanLensFrame {
    VkImage image = VK_NULL_HANDLE; // 2-plane: G8_B8R8_2PLANE_420_UNORM (NV12), or
                                    // G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16 (P010) for 10-bit
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkAccessFlags2 access = 0;              // the image's last access, as FFmpeg recorded it
    VkSemaphore semaphore = VK_NULL_HANDLE; // timeline
    uint64_t semWaitValue = 0;              // wait on this before reading
    int width = 0;
    int height = 0;
    VkImageUsageFlags usage = 0; // the frames pool's (plane copies need TRANSFER_SRC)
};

// What the consumer left the image as, written back into the AVVkFrame by
// unlockFrame so FFmpeg's next use of it syncs correctly. A consumer that
// did no GPU work on it hands back the VulkanLensFrame's own three.
struct VulkanLensFrameResult {
    uint64_t semSignalValue = 0; // the value the consumer signalled
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkAccessFlags2 access = 0; // its last access in newLayout
};

// Whether `hwDevice` (an FFmpeg Vulkan hw device) has a video decode queue
// for codec `codecId` (an AVCodecID); AV_CODEC_ID_NONE asks whether it
// decodes any video at all. FFmpeg opens the Vulkan hwaccel on any Vulkan
// device and only fails frame by frame ("Device does not support the
// VK_KHR_video_decode_queue extension": llvmpipe, other vendors' or older
// GPUs / drivers), so a decoder asks this up front.
bool VulkanCanDecode(const AVBufferRef *hwDevice, int codecId);

// A software decoder's 4:2:0 planar picture `src` (yuv420p, yuvj420p or
// yuv420p10) as the semi-planar one `dst` holds (NV12, or P010 for 10 bits;
// allocated, the same size): the luma copied, the chroma pairs interleaved,
// 10-bit samples moved to the top of their 16 bits. Exact. False, `dst`
// untouched, when the formats or sizes don't match that.
bool PlanarToSemiPlanar(const AVFrame *src, AVFrame *dst);

class VulkanVideoDecoder {
public:
    // Where the pictures are decoded (see the class comment).
    enum class Decode {
        Vulkan, // FFmpeg's Vulkan hwaccel
        Vaapi,  // VA-API, each picture copied to memory and uploaded
        Cpu,    // FFmpeg's software decoder, each picture uploaded
    };

    VulkanVideoDecoder();
    ~VulkanVideoDecoder();
    VulkanVideoDecoder(const VulkanVideoDecoder &) = delete;
    VulkanVideoDecoder &operator=(const VulkanVideoDecoder &) = delete;

    // Creates the per-lens decoders on `hwDevice` (an FFmpeg Vulkan hw
    // device; the decoder takes its own reference, the caller keeps its) and
    // decodes each lens's first frame. Returns false with `err` set if
    // `hwDevice` is null, or Vulkan video decode is unavailable or doesn't
    // start (caller falls back).
    bool open(AVBufferRef *hwDevice, const std::string &path, std::string &err);
    // The same for lenses that may come from several files (LensDemuxer::open).
    bool open(AVBufferRef *hwDevice, const std::vector<LensSource> &lenses, std::string &err);
    // A clip in parts, played back to back (LensDemuxer::open).
    bool open(AVBufferRef *hwDevice, const std::vector<ClipPart> &parts, std::string &err);
    // The same with the pictures decoded by `decode`; `vaapiDevice` is the
    // VA-API hw device for Decode::Vaapi (the decoders take their own
    // references), ignored otherwise. The Vulkan frames are on `hwDevice` in
    // every case. Decode::Vaapi and Decode::Cpu take 4:2:0 pictures of 8 or
    // 10 bits only: anything else fails open(), and so does a device that
    // can't take the upload (uploadRefused() then says so).
    bool open(AVBufferRef *hwDevice, const std::vector<ClipPart> &parts, std::string &err,
              Decode decode, AVBufferRef *vaapiDevice = nullptr);
    // After a failed open() with Decode::Vaapi or Decode::Cpu: true when the
    // pictures decoded but couldn't be put into Vulkan frames (no frame pool
    // of their format on the device, or the upload failed) -- another
    // decoder of the same clip would fail the same way. False when the
    // decoder itself didn't start.
    bool uploadRefused() const { return m_uploadRefused; }
    Decode decode() const { return m_decode; }
    // After a failed open(): true when the GPU can't decode this video at all
    // (no decode queue for the codec), false when it should have and the
    // decoder or its device failed to start (most often out of graphics
    // memory, or the device was lost: the caller, whose device it is, can
    // tell).
    bool unsupported() const { return m_unsupported; }
    // After a failed open() that was unsupported(): the codec's name
    // ("H.264") when the GPU decodes video, just not this codec; empty when
    // it has no video decode at all.
    const std::string &unsupportedCodec() const { return m_unsupportedCodec; }

    int lensCount() const { return m_demux.lensCount(); }
    const VulkanVideoStreamInfo &lens(int i) const { return m_demux.lens(i); }
    int64_t pairPictureBytes() const { return m_demux.pairPictureBytes(); }

    // FFmpeg's Vulkan device, for the compute stitch to adopt. `queueFlags`
    // are the flags FFmpeg created its queues with
    // (AVVulkanDeviceContext::queue_flags, FFmpeg 9+: INTERNALLY_SYNCHRONIZED
    // when the driver has VK_KHR_internally_synchronized_queues, which makes
    // vkGetDeviceQueue return NULL; retrieve with vkGetDeviceQueue2). 0 on
    // older FFmpeg. Valid after open().
    void deviceHandles(VkInstance &inst, VkPhysicalDevice &phys, VkDevice &dev,
                       uint32_t &computeQueueFamily, VkDeviceQueueCreateFlags &queueFlags) const;

    // The VkFormat of the images the decoders actually produce, read from the
    // first frame of each lens (decoded by open(), still handed out by the
    // next readNextPair): G8_B8R8_2PLANE_420_UNORM for 8-bit, G10X6..._3PACK16 for
    // Main 10, whatever the driver chose otherwise. VK_FORMAT_UNDEFINED if no
    // frame decodes or the two lenses differ.
    VkFormat frameFormat();

    // Frame-exact: the next readNextPair returns the frame at `timestampMs`.
    // A target a little ahead, with no keyframe since the last pair read,
    // decodes forward from there instead of from the keyframe again.
    bool seekTo(int64_t timestampMs, std::string &err);
    // See LensDemuxer::seekToUs.
    bool seekToUs(int64_t fromUs, std::string &err);
    // See FisheyeDemux::nearestKeyframeMs.
    int64_t nearestKeyframeMs(int64_t timestampMs) const;
    // See orbiscore::KeyframesAroundMs.
    void keyframesAroundMs(int64_t timestampMs, int64_t &before, int64_t &after) const;

    // Next lens-0 / lens-1 frame pair in play order (AVFrame* carrying
    // AVVkFrame). The caller owns them -- av_frame_free() both when done, after
    // unlockFrame(). Returns false with `err` empty at EOS, `err` set on error.
    bool readNextPair(AVFrame *&out0, AVFrame *&out1, FramePts *pts, std::string &err);
    // Whether the last readNextPair() failed in a decoder
    // (LensDemuxer::decoderFailed), or putting its pictures into Vulkan
    // frames (Decode::Vaapi, Decode::Cpu).
    bool decoderFailed() const { return m_demux.decoderFailed(); }
    bool uploadFailed() const { return m_uploadFailed; }

    // Take the frame lock and read its current Vulkan state into `lf`. Must be
    // paired with unlockFrame(). Call just before command submission.
    void lockFrame(AVFrame *f, VulkanLensFrame &lf);
    // A reference to the Vulkan hw device that keeps it (and its VkDevice)
    // alive past this decoder -- for GPU objects created on the device that
    // may outlive it (lens ring slots still shown by the viewport).
    std::shared_ptr<void> deviceKeepAlive() const;
    // FFmpeg's lock on queue (`family`, `index`) of the shared device -- the
    // one it takes around its own submissions. Hold it around any
    // vkQueueSubmit / vkQueueWaitIdle on that queue. The functions keep the
    // device alive. Valid after open().
    struct QueueLock {
        std::function<void()> lock, unlock;
    };
    QueueLock queueLock(uint32_t family, uint32_t index) const;
    // Write the post-submission state back and release the frame lock.
    void unlockFrame(AVFrame *f, const VulkanLensFrameResult &r);
    // The same for a pair from readNextPair. Both lenses of one stream share
    // a frame: it is locked once, both get its state, and r0 is written back.
    void lockPair(AVFrame *f0, AVFrame *f1, VulkanLensFrame &lf0, VulkanLensFrame &lf1);
    void unlockPair(AVFrame *f0, AVFrame *f1, const VulkanLensFrameResult &r0,
                    const VulkanLensFrameResult &r1);
    // av_frame_free() wrapper so callers need no FFmpeg headers.
    void freeFrame(AVFrame *&f);

private:
    void close();
    // Shared by the open()s: the device, then `openDemux` with the hwaccel
    // decoder set-up.
    bool
    open(AVBufferRef *hwDevice,
         const std::function<bool(const LensDemuxer::DecoderSetup &, std::string &)> &openDemux,
         std::string &err);
    // Decode::Vaapi / Decode::Cpu: the decoders as `m_decode` has them, then
    // a Vulkan frame pool per stream for the uploads.
    bool openUpload(const std::vector<ClipPart> &parts, AVBufferRef *vaapiDevice, std::string &err);
    // Decoder `stream`'s picture `in` (a VA-API frame or a software one) as
    // a Vulkan frame of its pool, into `out` (null on failure, `err` set).
    bool upload(int stream, const AVFrame *in, AVFrame *&out, std::string &err);
    class SideThread;

    LensDemuxer m_demux;
    AVBufferRef *m_hwDevice = nullptr;
    bool m_unsupported = false;
    std::string m_unsupportedCodec;
    Decode m_decode = Decode::Vulkan;
    bool m_uploadRefused = false;
    bool m_uploadFailed = false; // uploadFailed()
    // Per stream (one when both lenses share a picture): the Vulkan frames
    // the pictures are uploaded into, and the picture in memory in the pool's
    // format on its way there (a VA-API frame copied down, or a software
    // picture with its chroma interleaved), kept from frame to frame.
    AVBufferRef *m_upFrames[2] = {nullptr, nullptr};
    AVFrame *m_upStage[2] = {nullptr, nullptr};
    // Uploads lens 0's picture while the caller uploads lens 1's.
    std::unique_ptr<SideThread> m_side;
};

} // namespace orbiscore
