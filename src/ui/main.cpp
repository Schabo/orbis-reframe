// Before any Qt header: QVulkanInstance defines VK_NO_PROTOTYPES (see
// EquirectViewportWindow.cpp).
#include <vulkan/vulkan.h>

#include <QApplication>
#include <QSettings>
#include <QSysInfo>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QProcess>
#include <QTextDocument>
#include <QVersionNumber>
#include <QVulkanInstance>
#include <QWidget>

#include "AppSettings.h"
#include "GpuSetting.h"
#include "MainWindow.h"
#include "SmokeTest.h"
#include "Theme.h"

#include "../camera/ClipReport.h"
#include "ClipReportMeasure.h"
#include "../core/DataPaths.h"
#include "../core/GpuChoice.h"
#include "../core/VaapiDecode.h"
#include "../core/OpenRange.h"
#include "../core/ProjectFolder.h"
#include "../core/Log.h"
#include "../core/Version.h"
#include "../export/ReframeFlatten.h"
#include "../core/VulkanHwDevice.h" // core::SharedVulkanDeviceScope

extern "C" {
#include <libavutil/log.h>
}

#ifdef ORBISCORE_HAVE_VOICE
#include <orbis-core/audio/VoiceIsolator.h>
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

#include <clocale>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

#ifdef _WIN32
// The Windows program is a GUI one, so starting it from Explorer opens no
// console window. Started from a terminal, it writes to that terminal --
// --version, --help, --clip-report and the log -- unless its output is
// already redirected somewhere.
void attachParentConsole()
{
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if ((err && err != INVALID_HANDLE_VALUE) || !AttachConsole(ATTACH_PARENT_PROCESS))
        return;
    std::freopen("CONOUT$", "w", stdout);
    std::freopen("CONOUT$", "w", stderr);
}
#endif

// Qt word-wraps a tooltip only when it is rich text; a long plain one is shown
// as one line, as wide as the screen. Turn every long plain tooltip into rich
// text as it is set, keeping its line breaks.
class ToolTipWrapper : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::ToolTipChange) {
            if (auto *w = qobject_cast<QWidget *>(watched)) {
                const QString tip = w->toolTip();
                if (tip.size() > 60 && !Qt::mightBeRichText(tip))
                    w->setToolTip(QStringLiteral("<p>%1</p>")
                                      .arg(tip.toHtmlEscaped().replace(QLatin1Char('\n'),
                                                                       QStringLiteral("<br>"))));
            }
        }
        return false;
    }
};

// FFmpeg's libraries write their own log to stderr, at a level meant for a
// command-line tool: how a container's atoms parsed, which decoder options
// were ignored. In the app that is noise about files the user can't change --
// a screen recording whose metadata atom only parses loosely gets a "UDTA
// parsing failed retrying raw" warning, twice, while the library page makes
// its thumbnail -- and what actually fails is reported in the window instead.
// Send it to the opt-in log, so ORBIS_VERBOSE=1 brings all of it back (with
// FFmpeg's own verbose level on top), and leave errors on stderr, where a bug
// report picks them up.
void routeFfmpegLogToOrbisLog()
{
    av_log_set_level(core::log::Verbose() ? AV_LOG_VERBOSE : AV_LOG_WARNING);
    av_log_set_callback([](void *context, int level, const char *fmt, va_list args) {
        if (level > av_log_get_level() || (level > AV_LOG_ERROR && !core::log::Verbose()))
            return;
        // The context prefix ("[mov,mp4,… @ 0x…]") says which demuxer, decoder
        // or filter spoke, which is the useful half of a verbose log.
        char line[1024];
        int prefix = 1;
        if (av_log_format_line2(context, level, fmt, args, line, sizeof(line), &prefix) < 0)
            return;
        if (level <= AV_LOG_ERROR)
            std::fprintf(stderr, "[ffmpeg] %s", line);
        else
            core::log::Info("[ffmpeg] %s", line);
    });
}

// `--clip-report FILE... [-o report.json]`: the report on the take, to the
// file or to stdout; the GPU list stands in for Help > About's diagnostics,
// which need the window. 0 on success.
int clipReportCommand(int argc, char *argv[], int at)
{
    std::vector<std::string> files;
    std::string out;
    bool measure = false, pictures = false;
    for (int i = at + 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            out = argv[++i];
        else if (std::strcmp(argv[i], "--measure") == 0)
            measure = true;
        else if (std::strcmp(argv[i], "--pictures") == 0)
            pictures = true;
        else
            files.emplace_back(argv[i]);
    }
    if (files.empty() || (pictures && out.empty())) {
        std::fprintf(stderr, "Usage: orbis-reframe --clip-report FILE... [--measure] "
                             "[--pictures] [-o report.json]\n"
                             "(--pictures writes them beside the report, so it needs -o)\n");
        return 2;
    }
    std::vector<std::string> diag = {std::string("orbis-reframe ") + core::version::string()};
#ifdef _WIN32
    diag.push_back("System: " + QSysInfo::prettyProductName().toStdString() + " " +
                   QSysInfo::kernelVersion().toStdString() + " " +
                   QSysInfo::currentCpuArchitecture().toStdString());
#else
    if (utsname u{}; uname(&u) == 0)
        diag.push_back(std::string("System: ") + u.sysname + " " + u.release + " " + u.machine);
#endif
    const core::GpuChoice &choice = core::gpuChoice();
    if (choice.gpus.empty())
        diag.push_back("GPU: none found (no Vulkan device)");
    for (int i : choice.order) {
        const core::GpuInfo &gpu = choice.gpus[static_cast<size_t>(i)];
        diag.push_back(
            std::string(i == choice.bestIndex() ? "Decode and stitch on: " : "Also found: ") +
            core::describeGpu(gpu) +
            (i == choice.bestIndex()
                 ? std::string(", Vulkan video decode: H.264 ") + (gpu.decodeH264 ? "yes" : "no") +
                       ", H.265 " + (gpu.decodeH265 ? "yes" : "no")
                 : std::string()));
        if (i == choice.bestIndex() && (!gpu.decodeH264 || !gpu.decodeH265))
            diag.push_back(core::describeVaapiDecode());
    }
    diag.push_back("Made on the command line: no viewport, no encoders checked");
    camera::ClipReport report = camera::MakeClipReport(files, diag);
    const auto stage = [](const std::string &what) { std::fprintf(stderr, "%s\n", what.c_str()); };
    if (measure)
        reportx::AddMeasurements(report, nullptr, stage);
    if (pictures)
        reportx::AddPictures(report, nullptr, stage);
    const std::string text = report.text();
    if (out.empty()) {
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    std::ofstream f(out, std::ios::binary);
    f << text;
    if (!f) {
        std::fprintf(stderr, "orbis-reframe: can't write %s\n", out.c_str());
        return 1;
    }
    std::fprintf(stderr, "Clip report written to %s (%zu KB)\n", out.c_str(),
                 (text.size() + 1023) / 1024);
    // The pictures beside it, named after it.
    std::string stem = out;
    if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, ".json") == 0)
        stem.resize(stem.size() - 5);
    for (const camera::ClipReport::Picture &p : report.pictures) {
        const std::string name = stem + "-" + p.name;
        std::ofstream pf(name, std::ios::binary);
        pf.write(reinterpret_cast<const char *>(p.jpeg.data()),
                 static_cast<std::streamsize>(p.jpeg.size()));
        if (!pf) {
            std::fprintf(stderr, "orbis-reframe: can't write %s\n", name.c_str());
            return 1;
        }
        std::fprintf(stderr, "  %s\n", name.c_str());
    }
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    // First, so that the GPU device goes as main ends (VulkanHwDevice.h).
    core::SharedVulkanDeviceScope gpuDevice;
#ifdef _WIN32
    attachParentConsole();
#endif
    // Answered before anything Qt or Vulkan starts, so they work without a
    // Wayland session or GPU (scripts, package checks, bug reports).
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("orbis-reframe %s\n", core::version::string());
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf(
                "Usage: orbis-reframe [clip.insv | project.orp]\n"
                "       orbis-reframe [--in SECONDS] [--out SECONDS] clip.insv\n"
                "       orbis-reframe --clip-report FILE... [--measure] [--pictures] [-o "
                "report.json]\n"
                "\n"
                "Video editor for 360-degree camera footage.\n"
                "\n"
                "  --in, --out SECONDS    open the clip trimmed to start or end there:\n"
                "                         seconds from the first frame of the file named,\n"
                "                         with '.' as the decimal point (12.345). The clip\n"
                "                         starts with the frame at --in (or the next one)\n"
                "                         and ends just before the frame at --out. Only\n"
                "                         with a clip. A time past either end of the clip\n"
                "                         is moved to that end; an --out not after --in\n"
                "                         opens the whole clip\n"
                "  --clip-report FILE...  write a clip report on FILE's recording (its\n"
                "                         files, metadata and what the app makes of it;\n"
                "                         no pictures, positions or folder names) to\n"
                "                         stdout, or to the file -o names. --measure\n"
                "                         adds the app's measurements (uses the GPU),\n"
                "                         --pictures a few small frames beside it\n"
                "  --version              print the version and exit\n"
                "  -h, --help             print this help and exit\n");
            return 0;
        }
        if (std::strcmp(argv[i], "--clip-report") == 0)
            return clipReportCommand(argc, argv, i);
    }

#ifndef _WIN32
    // Wayland only, no X11/XWayland fallback. Setting this
    // before QApplication is constructed means a missing/broken Wayland
    // plugin fails startup instead of silently falling back to xcb.
    qputenv("QT_QPA_PLATFORM", "wayland");

    // Qt 6.8's Wayland plugin (Debian 13) loads the Vulkan loader by its
    // unversioned name, libvulkan.so, which only libvulkan-dev installs:
    // without it Vulkan "isn't there". Name the runtime library instead;
    // respects an explicit override.
    if (qEnvironmentVariableIsEmpty("QT_VULKAN_LIB"))
        qputenv("QT_VULKAN_LIB", "libvulkan.so.1");
#endif

    QApplication app(argc, argv);
    // What to open, read once Qt has taken its own options out of argv: a
    // clip or a project, and for a clip the range another app hands over.
    QString opened;
    openrange::Asked range;
    for (int i = 1; i < argc; ++i) {
        const bool in = std::strcmp(argv[i], "--in") == 0;
        if (in || std::strcmp(argv[i], "--out") == 0) {
            const auto ms = i + 1 < argc ? openrange::parseSeconds(argv[i + 1]) : std::nullopt;
            if (!ms) {
                std::fprintf(stderr, "orbis-reframe: %s takes a time in seconds, such as 12.345\n",
                             argv[i]);
                return 2;
            }
            (in ? range.inMs : range.outMs) = ms;
            ++i;
        } else if (opened.isEmpty()) {
            opened = QString::fromLocal8Bit(argv[i]);
        }
    }
    if (range.any() && (opened.isEmpty() || projectfolder::isProjectFile(opened))) {
        std::fprintf(stderr, "orbis-reframe: --in and --out go with a clip to open\n");
        return 2;
    }
    // QApplication has applied the user's locale to the C library; a decimal
    // comma there makes strtod / printf in FFmpeg and the other libraries
    // misread and miswrite '.' numbers (an X5 clip's calibration, filter
    // options). Put numbers back to "C" before any thread starts; widgets
    // format through QLocale, which still follows the user's language.
    std::setlocale(LC_NUMERIC, "C");
#ifdef ORBISCORE_HAVE_VOICE
    // The voice noise modes' DeepFilterNet model ships with the app (installed
    // next to it, or the source tree in a dev build); ORBIS_DFN_MODEL_DIR wins.
    if (qEnvironmentVariableIsEmpty("ORBIS_DFN_MODEL_DIR"))
        orbiscore::VoiceIsolator::setModelDirectory(core::paths::modelDir("deepfilternet3"));
#endif
    // Qt's Wayland text-input-v3 warns "Try to disable surface X with focusing
    // surface Y" whenever focus has already moved to another surface (e.g. a
    // file dialog closing) before it disables input on the old one -- it
    // disables it regardless, so the warning is noise. QT_LOGGING_RULES
    // still overrides it.
    QLoggingCategory::setFilterRules(QStringLiteral("qt.qpa.wayland.textinput.warning=false"));
    // Before anything opens a file: the encoder probe below is the first.
    routeFfmpegLogToOrbisLog();
    // Explicit rather than taken from the binary name: it names the cache
    // directory (~/.cache/orbis-reframe).
    QApplication::setApplicationName(QStringLiteral("orbis-reframe"));
    QApplication::setApplicationVersion(QString::fromUtf8(core::version::string()));

    // The theme: palette and stylesheet from one set of colour tokens
    // (Theme.h). No system theme under the target Wayland / Sway setup; the
    // user picks one under View ▸ Theme.
    theme::apply(app, theme::byId(appSettings().value(QStringLiteral("ui/theme")).toString()));
    app.installEventFilter(new ToolTipWrapper(&app));
    // The graphics card picked under View ▸ Graphics card, before anything
    // asks which GPU to run on (the viewport, the encoder probe below).
    gpusetting::applyAtStartup();

    QVulkanInstance vulkanInstance;
    // 1.1: the viewport imports decoded lens frames from the decoder's device
    // (external memory, dedicated allocation -- core in 1.1).
    vulkanInstance.setApiVersion(QVersionNumber(1, 1));
    // QVulkanWindow on Wayland picks VK_COLOR_SPACE_PASS_THROUGH_EXT whenever
    // the surface lists it (so the driver doesn't create a second colour-
    // management surface), but never enables the extension that defines it --
    // invalid usage the validation layer flags. Enabling it makes that valid.
    if (vulkanInstance.supportedExtensions().contains("VK_EXT_swapchain_colorspace"))
        vulkanInstance.setExtensions({"VK_EXT_swapchain_colorspace"});
#ifndef NDEBUG
    vulkanInstance.setLayers({"VK_LAYER_KHRONOS_validation"});
    // QVulkanWindow keeps one render-done semaphore per frame in flight (2)
    // rather than per swapchain image (3 here), so the layer reports it being
    // re-signalled while a present may still hold it. That is inside Qt and
    // not fixable through its API; hide just that report (swapchain-related
    // VUID-vkQueueSubmit-pSignalSemaphores-00067) so real ones stay visible.
    vulkanInstance.installDebugOutputFilter([](QVulkanInstance::DebugMessageSeverityFlags,
                                               QVulkanInstance::DebugMessageTypeFlags,
                                               const void *message) {
        const auto *data = static_cast<const VkDebugUtilsMessengerCallbackDataEXT *>(message);
        return data->pMessageIdName &&
               std::strcmp(data->pMessageIdName, "VUID-vkQueueSubmit-pSignalSemaphores-00067") ==
                   0 &&
               data->pMessage && std::strstr(data->pMessage, "VkSwapchainKHR");
    });
#endif
    // No Vulkan, or Vulkan without a GPU: say so in a window, not just on a
    // terminal the user may not have.
    QString vulkanProblem;
    if (!vulkanInstance.create()) {
        vulkanProblem =
            QObject::tr("Vulkan couldn't be started (error %1).").arg(vulkanInstance.errorCode());
    } else {
        uint32_t devices = 0;
        vkEnumeratePhysicalDevices(vulkanInstance.vkInstance(), &devices, nullptr);
        if (devices == 0)
            vulkanProblem = QObject::tr("Vulkan found no graphics card.");
    }
    if (!vulkanProblem.isEmpty()) {
#ifdef _WIN32
        const QString text =
            vulkanProblem + QLatin1Char(' ') +
            QObject::tr("orbis-reframe needs a graphics card with Vulkan support.\n\n"
                        "Install or update the card's graphics driver from its maker's "
                        "website (NVIDIA, AMD or Intel) and restart the computer.");
#else
        const QString text =
            vulkanProblem + QLatin1Char(' ') +
            QObject::tr("orbis-reframe needs a graphics card with Vulkan support.\n\n"
                        "Install the card's Vulkan driver and restart the computer. With an "
                        "NVIDIA card, on Debian: sudo apt install nvidia-driver nvidia-vulkan-icd. "
                        "With AMD or Intel: sudo apt install mesa-vulkan-drivers. "
                        "\"vulkaninfo --summary\" (package vulkan-tools) should then list the "
                        "card.");
#endif
        std::fprintf(stderr, "%s\n", text.toLocal8Bit().constData());
        QMessageBox::critical(nullptr, QStringLiteral("orbis-reframe"), text);
        return 1;
    }

    // The export encoder probe (a throwaway encoder open per backend, a
    // Vulkan / VAAPI device each on AMD and Intel) on its own thread, so it
    // doesn't hold up the window; the startup warning waits for it.
    exportpipe::probeHwEncodersInBackground();

    // The window in a scope of its own: a restart (View ▸ Graphics card)
    // starts the new orbis-reframe after it's gone, with the project's lock.
    int exitCode = 0;
    QStringList restartArgs;
    bool restart = false;
    {
        MainWindow window(&vulkanInstance); // the size comes from the last close

        // A path on the command line: a *.orp file loads that project, anything
        // else is opened as a source clip. The open and the first stitch happen on
        // the playback worker thread, so the window shows immediately with a
        // "Buffering…" indicator until the first frame lands. Without one, the
        // window starts on the project library.
        if (!opened.isEmpty())
            window.openPath(opened, range);
        else
            window.showLibrary();

        window.show();
        window.restoreStartupWindowState();
        // The GPU smoke test (tests/release/gpu_smoke.sh) drives the app from a
        // script; nothing of it exists without the variable.
        if (!qEnvironmentVariableIsEmpty("ORBIS_SMOKE_TEST"))
            new SmokeTest(&window, qEnvironmentVariable("ORBIS_SMOKE_TEST"), &app);
        exitCode = app.exec();
        restart = window.restartRequested();
        restartArgs = window.restartArguments();
    }
    if (restart) {
        // An AppImage's own path is its mount point's, gone once this
        // process ends: start the AppImage file again instead.
        const QString self = qEnvironmentVariableIsEmpty("APPIMAGE")
                                 ? QCoreApplication::applicationFilePath()
                                 : qEnvironmentVariable("APPIMAGE");
        QProcess next;
        next.setProgram(self);
        next.setArguments(restartArgs);
#ifndef _WIN32
        // Nothing of this process's open files: the AppImage runtime gives
        // the app a descriptor on its mount, and one passed on would keep the
        // old mount (and its runtime) alive as long as the new orbis-reframe.
        next.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors);
#endif
        if (!next.startDetached())
            std::fprintf(stderr, "couldn't start orbis-reframe again (%s)\n",
                         self.toLocal8Bit().constData());
    }
    return exitCode;
}
