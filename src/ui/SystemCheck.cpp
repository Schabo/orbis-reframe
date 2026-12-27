#include "SystemCheck.h"
#include "AppSettings.h"

#include "../core/GpuChoice.h"
#include "../core/VaapiDecode.h"
#include "../export/ReframeFlatten.h"
#include "../render/EquirectViewportWindow.h"

#ifdef ORBIS_REFRAME_HAVE_TRACKING
#include <SubjectTracker.h> // track::modelsAvailable
#endif
#ifdef ORBIS_REFRAME_HAVE_PLATE_SCAN
#include <PlateScanner.h> // privacy::modelAvailable
#endif

#include <QCheckBox>
#include <QCoreApplication>
#include <QMessageBox>
#include <QSettings>
#include <QStringList>
#include <QThread>

namespace syscheck {

namespace {

QString tr(const char *text) { return QCoreApplication::translate("syscheck", text); }

const QString kHiddenKey = QStringLiteral("startupWarnings/hidden");

} // namespace

bool hwEncoderAvailable() { return exportpipe::hwEncoderAvailable(); }

QString hwEncoderReport()
{
    QStringList lines;
    for (const bool h265 : {true, false})
        for (const QString &part : QString::fromStdString(exportpipe::hwEncoderReport(h265))
                                       .split(QStringLiteral("; "), Qt::SkipEmptyParts))
            lines << part;
    lines.removeDuplicates();
    return lines.join(QLatin1Char('\n'));
}

QString hwEncoderMissingText()
{
#ifdef _WIN32
    return tr("Exporting needs a hardware video encoder (NVIDIA NVENC or Vulkan "
              "video), and none was found. Editing and playback work, but File ▸ "
              "Export flat video… doesn't.\n\nWith an NVIDIA card, install or update "
              "the graphics driver from NVIDIA's website; it includes the encoder. "
              "With AMD or Intel, a newer driver may add Vulkan video encoding.");
#endif
    return tr("Exporting needs a hardware video encoder (NVIDIA NVENC, Vulkan "
              "video or VAAPI), and none was found. Editing and playback work, "
              "but File ▸ Export flat video… doesn't.\n\nWith an NVIDIA card, "
              "install the encoder library: on Debian, sudo apt install "
              "libnvidia-encode1 (NVIDIA's own driver installer includes it). "
              "With AMD, install the VA-API driver: sudo apt install "
              "mesa-va-drivers; with Intel, intel-media-va-driver.");
}

bool gpuVideoDecode()
{
    const core::GpuInfo *gpu = core::gpuChoice().best();
    if (!gpu)
        return false;
    // VA-API only asked when Vulkan video can't: it opens a device.
    return gpu->decodeH265 || core::vaapiDecodeSupport().h265;
}

QString gpuDecodeMissingText()
{
    return tr("Your graphics card or driver can't decode video on the GPU (Vulkan video or "
              "VA-API), so orbis-reframe decodes it on the processor instead. 5.7K and 8K clips "
              "will play slowly and may stutter; exports take longer.\n\nAn NVIDIA card from "
              "the GTX 16 / RTX 20 series onwards with a current driver decodes on the GPU. On "
              "AMD and Intel, install the VA-API driver: sudo apt install mesa-va-drivers; with "
              "Intel, intel-media-va-driver. A recent Mesa decodes with Vulkan video too.");
}

QString gpuFallbackNotice(const QString &what, bool decode, bool stitch, const QString &codec,
                          bool reset)
{
    if (decode && reset)
        return tr("%1 plays slowly: the graphics card was reset while decoding, so the "
                  "processor decodes until orbis-reframe restarts")
            .arg(what);
    if (decode && !codec.isEmpty())
        return (stitch ? tr("%1 plays slowly: the graphics card can't decode %2 video, and "
                            "couldn't stitch it (its memory may be full)")
                       : tr("%1 plays slowly: the graphics card can't decode %2 video"))
            .arg(what, codec);
    const QString text =
        decode && stitch
            ? tr("%1 plays slowly: the graphics card couldn't decode and stitch it (its "
                 "memory may be full)")
        : decode ? tr("%1 plays slowly: the graphics card couldn't decode it (its memory "
                      "may be full)")
                 : tr("%1 plays slowly: the graphics card couldn't stitch it (its memory may "
                      "be full)");
    return text.arg(what);
}

QString gpuDecodeFailedNotice(const QString &what)
{
    return tr("%1: the graphics card failed while decoding it (its memory may be full), so the "
              "processor took over. The graphics card is tried again shortly")
        .arg(what);
}

QString trackUnavailableReason()
{
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    if (track::modelsAvailable(track::TrackerParams{}))
        return {};
    return tr("Track subject needs the VitTrack model, which is missing or empty in %1. Reinstall "
              "orbis-reframe to get it back.")
        .arg(QString::fromStdString(track::defaultModelDir()));
#else
    return tr("This build of orbis-reframe can't track (it was built without OpenCV's "
              "tracking modules).");
#endif
}

QString plateScanUnavailableReason()
{
#ifdef ORBIS_REFRAME_HAVE_PLATE_SCAN
    const std::string param = privacy::defaultModelParam();
    if (privacy::modelAvailable(param))
        return {};
    return tr("Scanning needs the plate model, which is missing or empty (%1). Reinstall "
              "orbis-reframe "
              "to get it back.")
        .arg(QString::fromStdString(param));
#else
    return tr("This build can't scan (it was built without ncnn).");
#endif
}

namespace {

// One dialog for the startup problems, each with "Don't show this again"
// (per problem, stored in ~/.config/orbis-reframe/orbis-reframe.conf).
void showStartupWarning(QWidget *parent, bool decodeMissing, bool encoderMissing)
{
    const QStringList hidden = appSettings().value(kHiddenKey).toStringList();
    QStringList ids, texts;
    // First: it may be why the two below come up.
    const core::GpuChoice &choice = core::gpuChoice();
    if (choice.preferenceMissing && !hidden.contains(QStringLiteral("gpu-missing"))) {
        ids << QStringLiteral("gpu-missing");
        const core::GpuInfo *gpu = choice.best();
        texts << (gpu ? tr("The graphics card picked under View ▸ Graphics card, %1, isn't "
                           "there, so orbis-reframe runs on %2, the one it picks itself. Pick "
                           "another card there, or Automatic.")
                            .arg(QString::fromStdString(choice.preferenceName),
                                 QString::fromStdString(gpu->name))
                      : tr("The graphics card picked under View ▸ Graphics card, %1, isn't "
                           "there.")
                            .arg(QString::fromStdString(choice.preferenceName)));
    }
    if (decodeMissing && !hidden.contains(QStringLiteral("gpu-decode"))) {
        ids << QStringLiteral("gpu-decode");
        texts << gpuDecodeMissingText();
    }
    // "nvenc" from when NVENC was the only encoder: kept, so the warning
    // stays hidden for those who hid it then.
    if (encoderMissing && !hidden.contains(QStringLiteral("nvenc"))) {
        ids << QStringLiteral("nvenc");
        texts << hwEncoderMissingText();
    }
    if (ids.isEmpty())
        return;

    QMessageBox box(QMessageBox::Warning, tr("orbis-reframe"), texts.join(QStringLiteral("\n\n")),
                    QMessageBox::Ok, parent);
    box.setCheckBox(new QCheckBox(tr("Don't show this again")));
    box.exec();
    if (box.checkBox()->isChecked()) {
        QStringList now = hidden;
        now << ids;
        appSettings().setValue(kHiddenKey, now);
    }
}

} // namespace

void warnAtStartup(QWidget *parent, EquirectViewportWindow *viewport)
{
    if (!viewport || !viewport->physicalDeviceProperties())
        return;
    // The encoder probe may still be running (main() starts it): wait for it
    // on a thread, not here, then warn. The decode check there too: without
    // Vulkan video it opens a VA-API device. No parent for the thread, so
    // it's never destroyed while running; the warning is dropped if `parent`
    // is gone by then.
    QThread *wait = QThread::create([] {
        hwEncoderAvailable();
        gpuVideoDecode();
    });
    QObject::connect(wait, &QThread::finished, parent, [parent] {
        showStartupWarning(parent, !gpuVideoDecode(), !hwEncoderAvailable());
    });
    QObject::connect(wait, &QThread::finished, wait, &QObject::deleteLater);
    wait->start();
}

} // namespace syscheck
