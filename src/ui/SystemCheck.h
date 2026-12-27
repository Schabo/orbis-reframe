#pragma once

#include <QString>

class QWidget;
class EquirectViewportWindow;

// What this computer can't do, said once and plainly: checks for the things a
// missing package or an unsupported GPU takes away, and the texts that explain
// them -- shared by the startup warning, the export pre-check, Help > About and
// the panels.
namespace syscheck {

// A hardware video encoder the export can use (FFmpeg's NVENC, Vulkan-video
// or VAAPI wrapper; exportpipe::hwEncoderAvailable).
bool hwEncoderAvailable();
QString hwEncoderMissingText();
// Why each encoder can't be used, one per line, for both codecs
// (exportpipe::hwEncoderReport).
QString hwEncoderReport();

// Whether the GPU the clips decode on (core::gpuChoice) decodes H.265 (the
// X5's codec in every mode), with Vulkan video or VA-API. Without either,
// clips decode on the CPU: slow for 5.7K / 8K. False without a GPU.
bool gpuVideoDecode();
QString gpuDecodeMissingText();
// The edit toolbar's notice for a clip (`what`: "Clip 2") that plays on the
// CPU because its GPU decode or stitch didn't start
// (stitch::GpuFallback). `codec` set: the card decodes video, but not this
// codec -- not a memory problem, so it doesn't say "memory". `reset`: the
// card was reset while decoding and isn't used for it until a restart.
QString gpuFallbackNotice(const QString &what, bool decode, bool stitch, const QString &codec,
                          bool reset);
// The same for a clip whose GPU decode did start and failed part-way.
QString gpuDecodeFailedNotice(const QString &what);

// Empty when Track subject / the plate scan can run; else why not (not in
// this build, or the model file is missing).
QString trackUnavailableReason();
QString plateScanUnavailableReason();

// Once the viewport has started Vulkan: warns about a missing GPU video
// decode or hardware encoder in one dialog, with "Don't show this again"
// (per problem, stored in ~/.config/orbis-reframe/orbis-reframe.conf). The
// dialog comes once the encoder probe has finished, which this doesn't
// wait for.
void warnAtStartup(QWidget *parent, EquirectViewportWindow *viewport);

} // namespace syscheck
