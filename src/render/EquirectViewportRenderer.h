#pragma once

// The viewport's Vulkan renderer (QVulkanWindowRenderer), private to the
// viewport: EquirectViewportWindow.cpp makes it, EquirectViewportRenderer.cpp
// holds its pipelines and resources, EquirectViewportRendererFrame.cpp
// records each frame.

// Before any Qt header: QVulkanInstance defines VK_NO_PROTOTYPES, and the
// renderer calls the Vulkan loader directly -- Qt's QVulkanDeviceFunctions
// are private ABI in Debian's Qt, which would pin the .deb to one Qt release.
#include <vulkan/vulkan.h>

#include "EquirectViewportWindow.h"
#include "VulkanLut.h"
#include "VulkanEffects.h"
#include "VulkanSharpen.h"
#include "EmbeddedShaders.h"
#include "FrameStats.h"

#include <QVulkanWindowRenderer>

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

struct PushConstants {
    float yaw;
    float pitch;
    float roll;
    float fovY;
    float aspect;
    float distortion;    // view::Lens::distortion
    float panini;        // view::Lens::panini (Natural)
    float fisheye;       // view::Lens::fisheye; std140: mat3 below aligns at offset 32
    float stab[12];      // 3 columns, each a vec3 padded to 16 bytes (col-major)
    float colorGrade[4]; // exposureEv, contrast%, saturation%, temperature%
    float colorLut[4];   // render::VulkanLutStore::pushValues
};

// inset.frag's push constants.
struct InsetPushConstants {
    float rect[4];   // x, y, w, h in output-rect px
    float origin[2]; // output rect's top-left, framebuffer px
    float radius;
    float border;
    float borderColor[4]; // rgb, a = opacity
    float grade[4];       // ColorGrade::packed(), all 0 = none
    float lut[4];         // render::VulkanLutStore::pushValues
};
static_assert(sizeof(InsetPushConstants) == 80, "InsetPushConstants must match inset.frag");

// marker.frag's push constants (the Track subject box).
struct MarkerPushConstants {
    float rect[4];   // x, y, w, h in output-rect px
    float origin[2]; // output rect's top-left, framebuffer px
    float border;
    float fill;
    float color[4]; // rgb, a = outline opacity
};
static_assert(sizeof(MarkerPushConstants) == 48, "MarkerPushConstants must match marker.frag");

// region.frag's push constants (the privacy-blur region outlines and the
// composition guides): which of the frame's points (RegionSlot's buffer)
// are this polygon's, or this open polyline's.
struct RegionPushConstants {
    float origin[2]; // output rect's top-left, framebuffer px
    float border;
    int32_t count;  // points in the shape
    float color[4]; // rgb, a = opacity
    int32_t first;  // its first point in the buffer
    int32_t open;   // 1: an open polyline (guides), 0: a closed polygon (outlines)
};
static_assert(sizeof(RegionPushConstants) == 40, "RegionPushConstants must match region.frag");

// Rendering-only concern: a pipeline that samples an equirect texture through a
// fullscreen-triangle reprojection shader. See EquirectViewportWindow.h for why
// frames are pushed in from outside rather than pulled from an IStitchSource
// here.
class EquirectViewportRenderer : public QVulkanWindowRenderer {
public:
    explicit EquirectViewportRenderer(EquirectViewportWindow *window)
        : m_window(window)
    {
    }

    // Picks the window's GPU (core::gpuChoice): the last moment
    // QVulkanWindow takes setPhysicalDeviceIndex, and the first its surface
    // exists to check presentation on.
    void preInitResources() override;
    void initResources() override;
    void releaseResources() override;
    void startNextFrame() override;

private:
    VkShaderModule loadShader(render::shaders::Spirv spirv) const;
    void createSampler();
    void createDescriptorSet();
    void createPipeline();
    // (Re)creates the sampled image + staging ring when the frame size changes
    // (or on the first call), and points the descriptor set at the new view.
    // False, with none of them, when the graphics memory has no room
    // (textureFailed); the next picture tries again.
    bool ensureTextureResources(uint32_t width, uint32_t height);
    bool textureFailed(uint32_t width, uint32_t height); // ensureTextureResources' failure
    void destroyTextureResources();
    // Records the barrier + buffer->image copy for staging slot `stagingSlot`
    // (already filled by the caller) into `cmd`. No submit, no wait.
    void recordTextureCopy(VkCommandBuffer cmd, uint32_t stagingSlot);
    // Blocking single upload for initResources only (placeholder / retained
    // frame restore) -- uses a one-time command buffer + vkQueueWaitIdle.
    void uploadTextureImmediate(int width, int height, const std::vector<uint8_t> &rgba);
    VkCommandBuffer beginOneTimeCommands() const;
    void endOneTimeCommands(VkCommandBuffer cmd) const;
    // A fullscreen-triangle graphics pipeline with equirect.vert and `frag`.
    // `blend`: straight alpha blending over what's drawn (the insets).
    // `pass`: for that render pass (single-sampled, one colour attachment,
    // no depth), not the window's.
    VkPipeline makePipeline(render::shaders::Spirv frag, VkPipelineLayout layout,
                            bool blend = false, VkRenderPass pass = VK_NULL_HANDLE);
    // The equirect (`lens` false) or lens pipeline for a view: `shaped`
    // (view::Lens::shaped) the shader's view-shape build, `effects`
    // (fx::Render::any) its effects build (EmbeddedShaders.h), made the first
    // time; if it can't be made, said once and the plain one (the shape
    // without effects, if that one can be made).
    VkPipeline viewPipeline(bool lens, bool shaped, bool effects = false);
    // The inset pipeline, or its effects build for a flat clip's picture
    // with effects; likewise.
    VkPipeline insetPipeline(bool effects);
    // The pipeline layouts' sets: `first`, the LUTs and, when there's a
    // ring, the effects and the colour look's LUT. Returns how many.
    uint32_t setLayouts(VkDescriptorSetLayout first, VkDescriptorSetLayout out[4]) const;

    // --- Picture-in-picture insets (inset.frag) ---
    // One per overlay on screen (PiP, title, gauge, a flat main clip), kept
    // by its clip so a picture isn't uploaded again when the overlays under
    // it change; freed when not drawn for a while.
    struct InsetSlot {
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        bool undefined = true;
        // One staging buffer per frame in flight, like the main texture.
        std::vector<VkBuffer> staging;
        std::vector<VkDeviceMemory> stagingMem;
        std::vector<void *> stagingMap;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE; // the set's
        uint64_t key = 0;                       // frameKey of the picture in `img`
        uint64_t lastUsed = 0;                  // m_frameCounter
        // The size that couldn't be made (out of memory): not tried again
        // until the picture's size changes.
        uint32_t failedW = 0, failedH = 0;
    };
    // The clip's id and which of that id's insets this frame it is (a clip
    // id may show twice, e.g. a dip's black).
    using InsetSlotKey = std::pair<int, int>;
    void createInsetResources();
    void destroyInsetResources();
    // The slot for `key`, made (with its descriptor set) on first use;
    // nullptr if no set could be had.
    InsetSlot *insetSlot(const InsetSlotKey &key);
    // (Re)size `slot` for a w x h picture; waits for the device if it had
    // to recreate it. False (slot left empty, logged) when the GPU has no
    // memory for it. Without `staging`, for a picture made on the GPU (the
    // sharpen's results): no upload buffers.
    bool ensureInsetSlot(InsetSlot &slot, uint32_t w, uint32_t h, bool staging = true);
    // Frees the slot's image and buffers; its descriptor set stays.
    void destroyInsetSlot(InsetSlot &slot);
    // Upload `rgba` into the slot's image, recorded into `cmd`.
    void recordInsetUpload(VkCommandBuffer cmd, InsetSlot &slot, const std::vector<uint8_t> &rgba);

    // --- Drawing lens frames (fisheye_view.frag) ---
    struct LensImport {
        VkImage img[render::LensSlot::kImages] = {};
        VkDeviceMemory mem[render::LensSlot::kImages] = {};
        VkImageView view[render::LensSlot::kImages] = {};
        uint64_t acquiredFill = 0; // fill last acquired from the exporter
        uint64_t lastUsed = 0;     // m_frameCounter
    };
    // Pipeline, layouts, per-frame UBOs / sets; decides m_lensCapable and
    // tells the window. Leaves the lens path off (not fatal) on any failure.
    void createLensResources();
    void destroyLensResources();
    // The (cached) import of `f`'s slot on this device; nullptr if it can't be
    // imported, with `lasting` set when it never can be (another GPU's).
    LensImport *importFor(const render::LensFrame &f, bool &lasting);
    // A lens frame that didn't import for want of room: lens frames off for
    // the controller (it sends equirects, a paused frame read again) until
    // tryLensFramesAgain, after a wait that doubles with each failure.
    void lensImportFailed();
    void tryLensFramesAgain();
    void destroyImport(LensImport &imp);
    // Hand `f` back once every GPU frame that may use it has finished.
    void retireLens(std::shared_ptr<const render::LensFrame> f);

    EquirectViewportWindow *m_window;

    // The grade's LUTs: set 1 of the equirect, lens and inset pipelines.
    render::VulkanLutStore m_luts;
    // The clips' effects: set 2 of the same, read by their effects builds.
    render::VulkanEffectsRing m_effects;
    // The film grain's frame (fx::Render::setFrame): one more for every new
    // picture, so the grain moves while playing and stays still on a paused
    // frame. Renderer thread.
    uint32_t m_grainFrame = 0;

    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    // viewPipeline's builds, by (shaped | effects << 1); [0] unused.
    VkPipeline m_pipelineVariants[4] = {};
    bool m_pipelineVariantFailed[4] = {};
    VkDescriptorSetLayout m_descriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;
    VkSampler m_sampler = VK_NULL_HANDLE;

    VkImage m_textureImage = VK_NULL_HANDLE;
    bool m_textureFailSaid = false; // textureFailed's message, once until it works again
    VkDeviceMemory m_textureMemory = VK_NULL_HANDLE;
    VkImageView m_textureView = VK_NULL_HANDLE;
    uint32_t m_texWidth = 0;
    uint32_t m_texHeight = 0;
    // True when m_textureImage has been (re)created but not written yet, so the
    // next upload transitions it from UNDEFINED rather than SHADER_READ_ONLY.
    bool m_textureUndefined = true;

    // Persistently-mapped host-visible staging buffers, one per frame in
    // flight. A per-frame texture upload is then just a memcpy into the current
    // slot + a copy recorded into that frame's own command buffer -- no
    // per-frame allocation and no vkQueueWaitIdle. Recreated (with the image)
    // only when the frame size changes.
    std::vector<VkBuffer> m_stagingBuffers;
    std::vector<VkDeviceMemory> m_stagingMemory;
    std::vector<void *> m_stagingMapped;

    // Last frame uploaded, retained so it can be re-uploaded if Vulkan
    // resources are torn down and rebuilt (Qt does this on some resize /
    // surface-recreation paths, notably under Wayland). Without this, a
    // paused frame vanishes on resize -- nothing re-pushes it, since the
    // playback clock only calls SetFrame() while playing or just after a seek.
    int m_lastWidth = 0;
    int m_lastHeight = 0;
    std::vector<uint8_t> m_lastRgba;

    // --- lens frames ---
    bool m_lensCapable = false;
    uint8_t m_deviceUuid[16] = {};
    VkPhysicalDeviceMemoryProperties m_memProps{};
    VkDescriptorSetLayout m_lensSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_lensPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_lensSets; // one per frame in flight
    std::vector<VkBuffer> m_lensUbo;         // the stitch Params, one per frame in flight
    std::vector<VkDeviceMemory> m_lensUboMem;
    std::vector<void *> m_lensUboMap;
    std::vector<VkBuffer> m_lensBlur; // its privacy blur regions (LensFrame::blurQuads), likewise
    std::vector<VkDeviceMemory> m_lensBlurMem;
    std::vector<void *> m_lensBlurMap;
    VkPipelineLayout m_lensPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_lensPipeline = VK_NULL_HANDLE;
    VkPipeline m_lensPipelineVariants[4] = {}; // as m_pipelineVariants
    bool m_lensPipelineVariantFailed[4] = {};
    VkSampler m_lensSampler = VK_NULL_HANDLE;
    VkSampler m_flowSampler = VK_NULL_HANDLE; // the seam flow field: wraps in u, clamps in v
    std::map<uint64_t, LensImport> m_imports; // by LensSlot::id
    // Lens frames off after a failed import (lensImportFailed) until this
    // time; the next wait. A slot that imports again resets the wait.
    static constexpr std::chrono::seconds kLensRetryFirst{1};
    static constexpr std::chrono::seconds kLensRetryMax{30};
    bool m_lensOff = false;
    std::chrono::steady_clock::time_point m_lensRetryAt{};
    std::chrono::seconds m_lensRetryWait = kLensRetryFirst;
    // What's on screen in lens mode. Survives releaseResources (like
    // m_lastRgba) so a rebuilt device re-imports it.
    std::shared_ptr<const render::LensFrame> m_currentLens;
    bool m_lensMode = false;
    struct Retired {
        std::shared_ptr<const render::LensFrame> frame;
        uint64_t releaseAt; // m_frameCounter at which no frame in flight uses it
    };
    std::deque<Retired> m_retired;
    uint64_t m_frameCounter = 0;

    // ORBIS_FRAME_STATS (FrameStats.h): render pacing, and for how many
    // renders each new picture stayed on screen.
    struct Stats {
        render::framestats::Clock::time_point windowStart{}, lastRender{};
        render::framestats::Samples interval, cpu;
        int newFrames = 0;
        int rendersOfCurrent = 0;
        int shownFor[5] = {}; // 1, 2, 3, 4, 5+ renders
        int poseChanges = 0;
        view::Pose lastPose;
    } m_stats;
    void statsFrameStart(bool newPicture);
    void statsFrameEnd(render::framestats::Clock::time_point start);

    // --- insets ---
    std::map<InsetSlotKey, InsetSlot> m_insetSlots;
    VkSampler m_insetSampler = VK_NULL_HANDLE;
    // Sets for kInsetPoolSets slots each; another one when they're all taken.
    static constexpr uint32_t kInsetPoolSets = 16;
    std::vector<VkDescriptorPool> m_insetPools;
    VkPipelineLayout m_insetPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_insetPipeline = VK_NULL_HANDLE;
    VkPipeline m_insetPipelineFx = VK_NULL_HANDLE; // insetPipeline
    bool m_insetPipelineFxFailed = false;

    // The Track subject box (marker.frag): no descriptors, push constants only.
    VkPipelineLayout m_markerPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_markerPipeline = VK_NULL_HANDLE;
    // The privacy-blur region outlines and the composition guides
    // (region.frag): their points in a storage buffer per frame in flight
    // (an outline follows its arcs, more points than push constants hold),
    // grown as a frame needs.
    struct RegionSlot {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        void *map = nullptr;
        VkDeviceSize bytes = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    std::vector<RegionSlot> m_regionSlots;
    std::vector<float> m_regionPoints; // this frame's, reused
    bool m_regionMemSaid = false;      // regionPoints' message, once
    // The composition guides' polylines, per pane: rebuilt only when the
    // style or the pane's size changes (the viewport redraws every frame).
    struct GuideCache {
        uint32_t mask = 0;
        bool flipH = false;
        bool flipV = false;
        float w = 0, h = 0;
        std::vector<guide::Polyline> lines;
    };
    std::vector<GuideCache> m_guideCache;
    VkDescriptorSetLayout m_regionSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_regionPool = VK_NULL_HANDLE;
    VkPipelineLayout m_regionPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_regionPipeline = VK_NULL_HANDLE;
    // Copy `pts` into frame `slot`'s buffer, growing it first if needed.
    // False when there's no memory for it: the outlines and guides are left out.
    bool regionPoints(uint32_t slot, const std::vector<float> &pts);
    void destroyRegionSlot(RegionSlot &slot);

    // --- The sharpen (EquirectViewportRendererSharpen.cpp) ---
    // A clip with a sharpen isn't drawn straight into the window: its views
    // (or a flat clip's picture) draw into m_canvas, the output rect's size
    // rounded up to whole 4 x 2 blocks, in their canvas mode
    // (clip_effects.glsl); that's copied into m_sharpen's canvas, sharpened
    // with the effects after it into RGBA8, and copied into a slot drawn
    // into the window as a full-output inset -- before the render pass, so
    // the insets and outlines still go on top. No compute on the graphics
    // queue, or no memory: drawn without the sharpen, said once.
    struct Canvas {
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        uint32_t failedW = 0, failedH = 0; // ensureCanvas's last failure
    };
    void createSharpenResources();
    void destroySharpenResources();
    // The canvas, the sharpen's buffers and the result slot `n` (0 the
    // view, 1 + i the i-th sharpened inset) for a w x h canvas; false when
    // there's no memory for them.
    bool ensureCanvas(uint32_t w, uint32_t h);
    InsetSlot *sharpenResult(int n, uint32_t w, uint32_t h);
    // The canvas build of a view's pipeline (as viewPipeline's, effects
    // always) and of the inset's (no blending), for m_canvasPass.
    VkPipeline canvasPipeline(bool lens, bool shaped);
    VkPipeline insetCanvasPipeline();
    // After the canvas pass: the canvas sharpened (`e`, its other effects,
    // against the frameW x frameH output rect) into `result`.
    void recordSharpened(VkCommandBuffer cmd, InsetSlot &result, const fx::Render &e,
                         VkDescriptorSet lookSet, int frameW, int frameH, bool labelAlpha);
    // Says once why a clip is shown without its sharpen.
    void sharpenUnavailable(const char *why);

    render::VulkanSharpen m_sharpen;
    VkRenderPass m_canvasPass = VK_NULL_HANDLE;
    Canvas m_canvas;
    VkPipeline m_canvasPipelines[4] = {}; // by lens | shaped << 1
    bool m_canvasPipelineFailed[4] = {};
    VkPipeline m_insetCanvasPipeline = VK_NULL_HANDLE;
    bool m_insetCanvasPipelineFailed = false;
    std::map<int, InsetSlot> m_sharpenResults; // sharpenResult's, sets from the inset pools
    bool m_sharpenSaid = false;
};
