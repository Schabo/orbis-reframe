// The whole main window on the offscreen platform, without a GPU: no Vulkan
// instance (the viewport keeps its state but never renders) and stand-ins
// for the clip probe and the stitch source (ClipBackend), so "camera files"
// are any file named *.insv and frames are flat grey; audio and overlay
// files are generated (support/TestMedia). Driven like a user would: menu
// actions and buttons found by objectName, keys, file dialogs and message
// boxes answered from a timer, and the timeline / media pool's signals (their
// own mouse handling has its own tests). Covers the start screen, opening and
// adding clips, playback across a cut and stopping when the last clip goes,
// edits by key and their undo, the media pool, audio and overlay tracks, the
// Colour section, the View and Help menus, Save as, autosave recovery,
// locating a moved file, and closing with unsaved changes; also full screen, overlay layers, Track
// subject's box mode, the menu entries that ask for files, and the tiles to add on a single-click
// desktop. Exit code is the failure count.

#include "AppSettings.h"
#include "ClipBackend.h"
#include "ClipFactsCache.h"
#include "ClipMeasurements.h"
#include "ClipModeWidget.h"
#include "ClipMetadata.h"
#include "GpuSetting.h"
#include "MainWindow.h"
#include "MediaCopier.h"
#include "MediaImporter.h"
#include "TakeFiles.h"
#include "panels/GaugePanel.h"
#include "SettingsPanel.h"
#include "SettingsSidebar.h"
#include "panels/AudioPanel.h"
#include "panels/StabilizationPanel.h"
#include "MediaPoolPanel.h"
#include "EffectsPanel.h"
#include "PlayerBar.h"
#include "PlateScanCache.h"
#include "ProjectFiles.h"
#include "Theme.h"
#include "TimelineWidget.h"
#include "TabSidebar.h"
#include "TitlePresets.h"
#include "TitlesPanel.h"
#include "TransitionsPanel.h"
#include "UntestedCameraNotice.h"
#include "WaveformCache.h"
#include "panels/MediaInfoPanel.h"
#include "panels/ReframePanel.h"
#include "support/TestMedia.h"
#include "support/TestTrailer.h"
#include "support/TestZip.h"

#include "../core/Autosave.h"
#include "../core/DataPaths.h"
#include "../core/MediaPool.h"
#include "../core/LensCalibrationStore.h"
#include "../core/LookPresets.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

#include <QAbstractButton>
#include <QAbstractEventDispatcher>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressDialog>
#include <QProxyStyle>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWindow>

#include <algorithm>
#include <atomic>
#include <clocale>
#include <condition_variable>
#include <cmath>
#include <numbers>
#include <cstdio>
#include <functional>
#include <mutex>
#include <optional>
#include <map>
#include <memory>
#include <set>

namespace {

int g_failures = 0;

// Set when Qt reports two shortcuts matching one key, while a key press
// watches the messages (pressWatched).
bool g_ambiguousShortcut = false;
QtMessageHandler g_previousMessageHandler = nullptr;

void watchAmbiguousShortcut(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    if (msg.contains(QLatin1String("Ambiguous shortcut overload")))
        g_ambiguousShortcut = true;
    if (g_previousMessageHandler)
        g_previousMessageHandler(type, context, msg);
}

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

template <typename T> T *find(QObject *root, const char *name)
{
    T *w = root->findChild<T *>(QLatin1String(name));
    if (!w)
        std::printf("FAIL  no %s named \"%s\"\n", T::staticMetaObject.className(), name);
    return w;
}

// Every stand-in clip: 4 s of 30 fps, the X5's 8K sphere.
constexpr int64_t kClipMs = 4000;
constexpr double kFps = 30.0;
constexpr int64_t kSourceCameraMarkMs = 2000;

std::atomic<int> g_framesServed{0};
// A stand-in clip whose file name contains "_h264_" reports that the GPU
// decodes video but not its codec, as NativeStitchSource does.
const QString kH264Mark = QStringLiteral("_h264_");
// ... decoded on the processor since the graphics card was reset.
const QString kResetMark = QStringLiteral("_reset_");
// ... decoded on the graphics card until its decoder fails at the tenth frame
// read.
const QString kFailsMark = QStringLiteral("_fails_");
// One whose name contains "_proxy_" has a camera preview file, and plays from
// it when the config asks (View ▸ Play from preview files).
const QString kProxyMark = QStringLiteral("_proxy_");
// One whose name contains "_busy_" has frames in [kBusyFromMs, kBusyToMs)
// with more privacy regions than the blur takes: refused, as
// NativeStitchSource refuses them. g_busyServedAfter counts its frames from
// kBusyToMs on that were read.
const QString kBusyMark = QStringLiteral("_busy_");
constexpr int64_t kBusyFromMs = 1000;
constexpr int64_t kBusyToMs = 2000;
std::atomic<int> g_busyServedAfter{0};
// One whose name contains "_late_" doesn't finish opening while g_holdLate
// is set: a clip whose first frame takes a while.
const QString kLateMark = QStringLiteral("_late_");
std::atomic<bool> g_holdLate{false};
std::mutex g_openedMutex;
std::set<std::string> g_opened; // paths the stand-in source was opened on
std::map<std::string, stitch::PreviewStitchConfig> g_openedWith; // the last open's config

bool wasOpened(const QString &path)
{
    std::lock_guard<std::mutex> lock(g_openedMutex);
    return g_opened.count(path.toStdString()) > 0;
}

bool lastOpenedWith(const QString &path, stitch::PreviewStitchConfig::LensGuard guard,
                    stitch::PreviewStitchConfig::Method method)
{
    std::lock_guard<std::mutex> lock(g_openedMutex);
    const auto it = g_openedWith.find(path.toStdString());
    return it != g_openedWith.end() && it->second.lensGuard == guard && it->second.method == method;
}

// Flat grey equirect frames, small, one per 1/30 s.
class StandInSource : public stitch::IStitchSource {
public:
    bool Open(const std::string &path, const stitch::PreviewStitchConfig &config) override
    {
        if (!QFile::exists(QString::fromStdString(path))) {
            m_error = "no such file";
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(g_openedMutex);
            g_opened.insert(path);
            g_openedWith[path] = config;
        }
        m_info = {7680, 3840, kFps, kClipMs};
        // The second clip a lighter grey: which clip a picture came from.
        m_grey = QString::fromStdString(path).endsWith(QLatin1String("_002.insv")) ? 200 : 128;
        if (QString::fromStdString(path).contains(kH264Mark))
            m_fallback = {true, false, "H.264"};
        if (QString::fromStdString(path).contains(kResetMark))
            m_fallback = {true, false, {}, true};
        m_fails = QString::fromStdString(path).contains(kFailsMark);
        m_hasProxy = QString::fromStdString(path).contains(kProxyMark);
        m_proxy = m_hasProxy && config.proxy;
        m_busy = QString::fromStdString(path).contains(kBusyMark);
        if (QString::fromStdString(path).contains(kLateMark))
            while (g_holdLate)
                QThread::msleep(5);
        return true;
    }
    const stitch::ClipInfo &GetInfo() const override { return m_info; }
    stitch::Frame GetFrame(int64_t ms) override
    {
        SeekTo(ms);
        return ReadFrame();
    }
    // The first frame at or after `ms`, as the real sources seek (their
    // times rounded to the ms, as ReadFrame's).
    bool SeekTo(int64_t ms) override
    {
        m_refused = false;
        m_frame = static_cast<int64_t>(std::floor(ms * kFps / 1000.0));
        while (frameMs(m_frame) < ms)
            ++m_frame;
        return true;
    }
    static int64_t frameMs(int64_t frame) { return std::llround(frame * 1000.0 / kFps); }
    stitch::Frame ReadFrame() override
    {
        stitch::Frame f;
        const int64_t ms = frameMs(m_frame);
        m_refused = false;
        if (ms >= m_info.duration_ms)
            return f;
        if (m_busy && ms >= kBusyFromMs && ms < kBusyToMs) {
            m_refused = true;
            m_error = "300 privacy regions at 0:01.000 in the file";
            f.timestamp_ms = ms;
            ++m_frame;
            return f;
        }
        if (m_busy && ms >= kBusyToMs)
            ++g_busyServedAfter;
        f.width = 64;
        f.height = 32;
        f.rgba.assign(size_t(f.width) * f.height * 4, m_grey);
        f.timestamp_ms = ms;
        f.timestamp_us = std::llround(m_frame * 1e6 / kFps);
        ++m_frame;
        ++g_framesServed;
        if (m_fails && ++m_read == 10) {
            m_fallback = {true};
            m_fallback.failures = 1;
        }
        return f;
    }
    const std::string &GetLastError() const override { return m_error; }
    ReadFailure GetLastFailure() const override
    {
        return m_refused ? ReadFailure::TooManyBlurRegions : IStitchSource::GetLastFailure();
    }
    stitch::GpuFallback GetGpuFallback() const override { return m_fallback; }
    bool UsingProxy() const override { return m_proxy; }
    bool HasProxy() const override { return m_hasProxy; }

private:
    stitch::ClipInfo m_info;
    stitch::GpuFallback m_fallback;
    bool m_fails = false; // kFailsMark
    int m_read = 0;
    bool m_hasProxy = false;
    bool m_proxy = false;
    bool m_busy = false;    // kBusyMark
    bool m_refused = false; // the last read was a busy frame
    int64_t m_frame = 0;
    uint8_t m_grey = 128;
    std::string m_error;
};

// The files the stand-in counts an audio stream in; the rest have none.
std::mutex g_soundFilesMx;
QSet<QString> g_soundFiles;

ClipBackend standIns()
{
    ClipBackend b;
    b.probe = [](const std::string &path, stitch::ClipProbe &out, std::string &err) {
        if (!QFile::exists(QString::fromStdString(path))) {
            err = "no such file";
            return false;
        }
        out = {7680, 3840, kFps, kClipMs, {}};
        // The Media tab preview's file carries a camera highlight mark.
        if (QFileInfo(QString::fromStdString(path)).fileName() ==
            QLatin1String("VID_20260101_130000_00_003.insv"))
            out.highlight_ms = {kSourceCameraMarkMs};
        // A ONE X2 take's lens-1 file and proxy are its VID_…_00_… clip
        // (camera::ClipFileOf does this by reading the clip).
        QString clip = QString::fromStdString(path);
        const QString name = QFileInfo(clip).fileName();
        if (name.startsWith(QLatin1String("VID_")) && name.contains(QLatin1String("_10_")))
            clip.replace(clip.lastIndexOf(QLatin1String("_10_")), 4, QStringLiteral("_00_"));
        else if (name.startsWith(QLatin1String("LRV_")) && name.contains(QLatin1String("_11_"))) {
            clip.replace(clip.lastIndexOf(QLatin1String("_11_")), 4, QStringLiteral("_00_"));
            clip.replace(clip.lastIndexOf(QLatin1String("LRV_")), 4, QStringLiteral("VID_"));
        }
        if (clip != QString::fromStdString(path))
            out.clip_path = clip.toStdString();
        // ... and needs its lens-1 file.
        const QString second = QString(clip).replace(QLatin1String("_00_"), QLatin1String("_10_"));
        if (second != clip && QFile::exists(second))
            out.other_files = {second.toStdString()};
        // A two-file take is a ONE X2's, which records no lens-guard
        // profiles; the one-file clips stand in for an X5's, which has both.
        out.lens_guards = out.other_files.empty() ? stitch::LensGuardProfiles::all()
                                                  : stitch::LensGuardProfiles{};
        return true;
    };
    b.audioStreamCount = [](const std::string &path) {
        std::lock_guard lock(g_soundFilesMx);
        return g_soundFiles.contains(QString::fromStdString(path)) ? 1 : 0;
    };
    b.makeSource = [] { return std::make_unique<StandInSource>(); };
    b.measure = false;
    return b;
}

void writeFile(const QString &path)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write("not really a camera file");
}

// Whether this system can move a file to the trash. Wine, which runs the
// Windows build's tests on Linux, has no Recycle Bin ("Not implemented");
// Linux desktops and Windows do.
bool trashWorks()
{
    static const bool works = [] {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("probe.txt"));
        writeFile(path);
        QFile probe(path);
        const bool ok = probe.moveToTrash();
        if (ok)
            QFile::remove(probe.fileName()); // now its place in the trash
        else
            std::printf("  (no trash on this system: moving to it isn't checked)\n");
        return ok;
    }();
    return works;
}

// Runs the event loop until `done` (called once per turn: it may consume
// what it checks) or `ms` pass.
template <typename F> bool waitFor(F done, int ms = 5000)
{
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() >= ms)
            return false;
        QTest::qWait(10);
    }
    return true;
}

// whenDialog() calls still waiting for their dialog, or answering it.
int g_dialogAnswers = 0;

// A dialog the test didn't expect: printed as a failure and closed, so the
// code blocked in its exec() goes on.
void failDialog(QWidget *modal, const char *what)
{
    const auto *box = qobject_cast<QMessageBox *>(modal);
    std::printf("FAIL  %s: %s\n", what,
                box ? qPrintable(box->text()) : qPrintable(modal->windowTitle()));
    ++g_failures;
    // A message box without an escape button ignores close().
    if (auto *dialog = qobject_cast<QDialog *>(modal))
        dialog->reject();
    else
        modal->close();
}

// For the whole run: a modal dialog that is up for a few seconds while no
// whenDialog() waits for one has nobody to answer it -- an error box after
// an answered file dialog, say -- and would hold the test until ctest's
// timeout. It fails and is closed instead. A progress dialog is the app at
// work, not a question; whatever waits for the work times out on its own.
void watchUnansweredDialogs()
{
    struct State {
        QPointer<QWidget> modal;
        QElapsedTimer up;
    };
    auto state = std::make_shared<State>();
    auto *timer = new QTimer(qApp);
    timer->setInterval(100);
    QObject::connect(timer, &QTimer::timeout, [state] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal || g_dialogAnswers > 0 || qobject_cast<QProgressDialog *>(modal)) {
            state->modal = nullptr;
            return;
        }
        if (state->modal != modal) {
            state->modal = modal;
            state->up.start();
            return;
        }
        if (state->up.elapsed() >= 3000) {
            state->modal = nullptr;
            failDialog(modal, "unanswered dialog");
        }
    });
    timer->start();
}

// Answers the next modal dialog (a file dialog, a message box, one of ours)
// with `fn` once it is up -- the code that opens it is blocked in exec().
// Gives up after a few seconds, so a dialog that never comes fails the check
// that follows instead of hanging the test.
void whenDialog(std::function<void(QWidget *)> fn)
{
    ++g_dialogAnswers;
    auto *timer = new QTimer;
    auto *elapsed = new QElapsedTimer;
    elapsed->start();
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, [timer, elapsed, fn] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal && elapsed->elapsed() < 5000)
            return;
        timer->stop();
        timer->deleteLater();
        delete elapsed;
        if (modal) {
            fn(modal);
        } else {
            std::printf("FAIL  no dialog came up\n");
            ++g_failures;
        }
        // After fn: its dialog is up until fn has answered it.
        --g_dialogAnswers;
    });
    timer->start();
}

void answerFileDialog(const QString &path)
{
    whenDialog([path](QWidget *w) {
        auto *dialog = qobject_cast<QFileDialog *>(w);
        CHECK(dialog);
        if (!dialog) {
            w->close();
            return;
        }
        // Typed into the file name field: selectFile() is lost while the
        // dialog's directory listing is still loading.
        auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        CHECK(name);
        if (name)
            name->setText(path);
        static_cast<QDialog *>(dialog)->accept(); // QFileDialog's own is protected
    });
}

// For `ms`: any modal dialog that comes up is a failure (its text printed)
// and is closed, so it can't hang the test.
void failOnDialog(int ms)
{
    auto *timer = new QTimer;
    auto *elapsed = new QElapsedTimer;
    elapsed->start();
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, [timer, elapsed, ms] {
        if (QWidget *modal = QApplication::activeModalWidget())
            failDialog(modal, "unexpected dialog");
        if (elapsed->elapsed() < ms)
            return;
        timer->stop();
        timer->deleteLater();
        delete elapsed;
    });
    timer->start();
}

// Presses the dialog's button whose text has `text` (mnemonics ignored). A
// message box answers from its own text and details; the media removal
// confirmation is a QDialog with a text label and a details editor.
// `shows` must be in the text. `details`, `message` and `title` get the
// details, the text and the window title when they aren't null.
void answerMessageBox(const QString &text, const QString &shows = {}, QString *details = nullptr,
                      QString *message = nullptr, QString *title = nullptr)
{
    whenDialog([text, shows, details, message, title](QWidget *w) {
        auto *box = qobject_cast<QMessageBox *>(w);
        QString boxText, boxDetails;
        if (box) {
            boxText = box->text();
            boxDetails = box->detailedText();
        } else {
            if (auto *label = w->findChild<QLabel *>(QStringLiteral("mediaRemovalText")))
                boxText = label->text();
            if (auto *edit = w->findChild<QTextEdit *>(QStringLiteral("mediaRemovalDetails")))
                boxDetails = edit->toPlainText();
        }
        CHECK(box || !boxText.isEmpty());
        if (!box && boxText.isEmpty()) {
            w->close();
            return;
        }
        if (!shows.isEmpty())
            CHECK(boxText.contains(shows));
        if (details)
            *details = boxDetails;
        if (message)
            *message = boxText;
        if (title)
            *title = w->windowTitle();
        const QList<QAbstractButton *> buttons =
            box ? box->buttons() : w->findChildren<QAbstractButton *>();
        for (QAbstractButton *b : buttons)
            if (b->text().remove(QLatin1Char('&')) == text) {
                b->click();
                return;
            }
        std::printf("FAIL  no \"%s\" button in \"%s\"\n", qPrintable(text), qPrintable(boxText));
        ++g_failures;
        w->close();
    });
}

struct Ctx {
    MainWindow *w = nullptr;
    Project *project = nullptr;
    Timeline *timeline = nullptr;
    TimelineWidget *timelineWidget = nullptr;
    QString dir;
    QString clipA, clipB, wav, mp4, hlgMp4, orp;
};

QAction *action(const Ctx &c, const char *name) { return find<QAction>(c.w, name); }

void trigger(const Ctx &c, const char *name)
{
    if (QAction *a = action(c, name))
        a->trigger();
}

// A key press on the window, through the window system's path like a real
// one (QShortcuts included).
void key(const Ctx &c, int k, Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    // A closed dialog doesn't hand activation back on the offscreen platform.
    if (!c.w->isActiveWindow()) {
        c.w->activateWindow();
        if (!QTest::qWaitForWindowActive(c.w))
            std::printf("      (the window didn't become active)\n");
    }
    QTest::keyClick(c.w->windowHandle(), Qt::Key(k), mods);
    QApplication::processEvents();
}

// Moves the playhead (as a click on the ruler does) and waits for it.
bool seekTo(const Ctx &c, qint64 ms)
{
    emit c.timelineWidget->seekRequested(ms);
    return waitFor([&] { return c.timelineWidget->playhead() == ms; });
}

// Ends the edits so far as one undo step, between edits meant to be undone
// one by one: what the app does once kUndoCoalesceMs has passed without an
// edit, without waiting for it. First the playback thread handles what the
// window sent it, and the window what came back -- the playhead's clip and
// source position, which the next edit (a split) starts from.
void settle(const Ctx &c)
{
    QCoreApplication::processEvents();
    if (auto *playback = c.w->findChild<QThread *>(QStringLiteral("playbackThread")))
        QMetaObject::invokeMethod(
            QAbstractEventDispatcher::instance(playback), [] { }, Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents();
    c.project->commitPendingUndoPoint();
}

int trackIdWhere(const Ctx &c, const std::function<bool(const Track &)> &pred)
{
    for (int i = 0; i < c.timeline->trackCount(); ++i)
        if (pred(c.timeline->trackAt(i)))
            return c.timeline->trackAt(i).id;
    return 0;
}

const Track *track(const Ctx &c, int id) { return c.timeline->trackById(id); }

// --- the sections, in the order main() runs them --------------------------

void testStartScreen(const Ctx &c)
{
    auto *pages = c.w->findChild<QStackedWidget *>();
    CHECK(pages);
    CHECK(pages &&
          pages->currentWidget() == c.w->findChild<QWidget *>(QStringLiteral("projectLibrary")));
    // Editor-only actions wait for a project.
    if (QAction *a = action(c, "saveProjectAction"))
        CHECK(!a->isEnabled());
    if (QAction *a = action(c, "addAudioTrackAction"))
        CHECK(!a->isEnabled());
#ifdef ORBIS_REFRAME_HAVE_LENS_CALIBRATION
    // Calibrating a camera needs no project.
    QAction *calibrate = action(c, "calibrateLensesAction");
    CHECK(calibrate && calibrate->isEnabled());
#endif
}

// Opening another file of a take by a relative path, as from the command
// line: the take's clip, by its absolute lead path, its other file in the
// pool -- so the check finds the take missing when that file goes.
void testOpenTakeFile(const Ctx &c)
{
    const QString dir = QDir(c.dir).filePath(QStringLiteral("x2open"));
    QDir().mkpath(dir);
    const QString lead = dir + QStringLiteral("/VID_20250817_090000_00_001.insv");
    const QString second = dir + QStringLiteral("/VID_20250817_090000_10_001.insv");
    for (const QString &f : {lead, second})
        writeFile(f);
    const QString cwd = QDir::currentPath();
    QDir::setCurrent(dir);
    c.w->openPath(QFileInfo(second).fileName());
    QDir::setCurrent(cwd);
    CHECK(c.timeline->count() == 1);
    if (c.timeline->count() == 1)
        CHECK(c.timeline->clipAt(0).sourcePath == lead);
    MediaPool *pool = c.project->mediaPool();
    CHECK(pool->count() == 1 && pool->item(lead) &&
          pool->item(lead)->companions == QStringList{second});
    CHECK(QFile::remove(second));
    CHECK(c.project->recheckMissingMedia().gone == QStringList{lead});
}

struct WindowSettings {
    QRect geometry;
    bool maximized = false;
};

WindowSettings storedWindowSettings()
{
    QSettings settings = appSettings();
    settings.sync();
    return {settings.value(QStringLiteral("mainWindow/geometry")).toRect(),
            settings.value(QStringLiteral("mainWindow/maximized"), false).toBool()};
}

void clearWindowSettings()
{
    QSettings settings = appSettings();
    settings.remove(QStringLiteral("mainWindow/geometry"));
    settings.remove(QStringLiteral("mainWindow/maximized"));
    settings.sync();
}

// The order main.cpp uses: show the normal window, then apply the saved state.
void startWindow(MainWindow &window)
{
    window.show();
    window.restoreStartupWindowState();
}

// The first start has no saved size. The offscreen platform does not clamp
// resize() before the window is shown.
// View ▸ Graphics card: the saved GPU reads back as it was saved (a name
// with a comma, which an INI file would split), as plain text in the file;
// Automatic and an unreadable value are no GPU. The menu is there with
// Automatic checked.
void testGpuSetting()
{
    core::GpuInfo gpu;
    gpu.name = "llvmpipe (LLVM 21.1.8, 256 bits)";
    gpu.vendorId = 0x10005;
    gpu.deviceId = 0x2f04;
    for (size_t i = 0; i < gpu.uuid.size(); ++i)
        gpu.uuid[i] = static_cast<uint8_t>(0xa0 + i);
    gpusetting::save(nullptr);
    CHECK(!gpusetting::saved());
    gpusetting::save(&gpu);
    const auto back = gpusetting::saved();
    CHECK(back && back->uuid == gpu.uuid && back->vendorId == gpu.vendorId &&
          back->deviceId == gpu.deviceId && back->name == gpu.name);
    QSettings settings = appSettings();
    CHECK(settings.value(QStringLiteral("gpu/uuid")).toString() ==
          QStringLiteral("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"));
    settings.setValue(QStringLiteral("gpu/uuid"), QStringLiteral("not hex"));
    settings.sync();
    CHECK(!gpusetting::saved());
    gpusetting::save(nullptr);
    CHECK(!appSettings().contains(QStringLiteral("gpu/uuid")));

    MainWindow w(nullptr, standIns());
    auto *automatic = w.findChild<QAction *>(QStringLiteral("gpuAutomaticAction"));
    CHECK(automatic && automatic->isChecked());
    CHECK(w.findChild<QMenu *>(QStringLiteral("graphicsCardMenu")));
}

// The settings tab that was open comes back by its page's name; the number an
// earlier version saved, in the order its tabs had, is read once. Media
// information, saved folded when it was a section among others, is open: on a
// tab of its own it has nothing to unfold it with.
void testSettingsTabRemembered()
{
    const QString oldKey = QStringLiteral("sidebars/settingsTab");
    const QString folded = QStringLiteral("sidebars/sections/mediaInfoPanel");
    {
        QSettings settings = appSettings();
        settings.remove(QStringLiteral("sidebars/settingsPage"));
        settings.setValue(oldKey, 1); // Audio, then the second tab
        settings.setValue(folded, false);
    }
    {
        MainWindow w(nullptr, standIns());
        auto *sidebar = w.findChild<SettingsSidebar *>();
        CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::AudioTab);
        CHECK(!appSettings().contains(oldKey));
        if (!sidebar)
            return;
        CHECK(sidebar->sections().last()->objectName() == QLatin1String("mediaInfoPanel") &&
              sidebar->sections().last()->isExpanded());
        sidebar->setCurrentIndex(SettingsSidebar::PrivacyTab);
    }
    {
        MainWindow w(nullptr, standIns());
        auto *sidebar = w.findChild<SettingsSidebar *>();
        CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::PrivacyTab);
    }
    QSettings settings = appSettings();
    settings.remove(QStringLiteral("sidebars/settingsPage"));
    settings.remove(folded);
}

void testFirstStartSize()
{
    clearWindowSettings();
    CHECK(!storedWindowSettings().geometry.isValid());
    CHECK(!storedWindowSettings().maximized);
    {
        MainWindow w(nullptr, standIns());
        CHECK(w.size() == QSize(1280, 760));
        CHECK(!storedWindowSettings().geometry.isValid());
    }
    CHECK(!storedWindowSettings().geometry.isValid());
}

// A close writes the size, and the next start restores it.
void testNormalCloseRestoresSize()
{
    QSize size;
    {
        MainWindow w(nullptr, standIns());
        w.resize(780, 640); // inside the offscreen platform's 800x800 screen
        size = w.size();
        CHECK(w.close());
    }
    const WindowSettings saved = storedWindowSettings();
    CHECK(saved.geometry.isValid());
    CHECK(saved.geometry.size() == size);
    CHECK(!saved.maximized);
    {
        MainWindow w(nullptr, standIns());
        CHECK(w.size() == size);
        CHECK(!w.isMaximized());
    }
}

// A resize alone writes nothing. The destructor sends no close event.
void testResizeAloneWritesNothing()
{
    const WindowSettings saved = storedWindowSettings();
    {
        MainWindow w(nullptr, standIns());
        CHECK(w.size() == saved.geometry.size());
        w.resize(700, 600); // inside the offscreen platform's 800x800 screen
        QApplication::processEvents();
        CHECK(storedWindowSettings().geometry == saved.geometry);
        CHECK(!storedWindowSettings().maximized);
    }
    CHECK(storedWindowSettings().geometry == saved.geometry);
}

// Cancel on close keeps the saved size and the unsaved change.
void testCancelKeepsSavedGeometry(const Ctx &c)
{
    const WindowSettings saved = storedWindowSettings();
    {
        MainWindow w(nullptr, standIns());
        CHECK(w.size() == saved.geometry.size());
        w.openProject(c.orp);
        auto *project = w.findChild<Project *>();
        QAction *addAudio = find<QAction>(&w, "addAudioTrackAction");
        CHECK(project && addAudio);
        if (addAudio)
            addAudio->trigger();
        CHECK(project && project->modified());
        w.show();
        w.resize(760, 620); // a different size, which a close would save
        QApplication::processEvents();
        const WindowSettings beforeCancel = storedWindowSettings();
        answerMessageBox(QStringLiteral("Cancel"));
        CHECK(!w.close());
        CHECK(w.isVisible());
        CHECK(storedWindowSettings().geometry == beforeCancel.geometry);
        CHECK(storedWindowSettings().maximized == beforeCancel.maximized);
    }
    // The destructor sends no close event either.
    CHECK(storedWindowSettings().geometry == saved.geometry);
    CHECK(!storedWindowSettings().maximized);
    {
        MainWindow w(nullptr, standIns());
        CHECK(w.size() == saved.geometry.size());
    }
}

// A close in full screen does not make the next start open full screen.
// It opens at the size from before full screen. The offscreen window's
// minimum width is wider than its 800x800 screen, so relax it to take the
// user's size.
void testFullScreenCloseKeepsNormalSize()
{
    QSize normal;
    {
        MainWindow w(nullptr, standIns());
        w.setMinimumSize(1, 1);
        w.show();
        QApplication::processEvents();
        w.resize(760, 620); // inside the offscreen platform's 800x800 screen
        QApplication::processEvents();
        QTest::qWait(150); // the normal-geometry timer
        normal = w.size();
        CHECK(normal == QSize(760, 620));
        w.showFullScreen();
        QApplication::processEvents();
        // Some offscreen platforms don't report the window going full screen.
        if (!(w.windowState() & Qt::WindowFullScreen)) {
            w.setWindowState(w.windowState() | Qt::WindowFullScreen);
            QApplication::processEvents();
        }
        CHECK(w.windowState() & Qt::WindowFullScreen);
        CHECK(w.close());
    }
    CHECK(storedWindowSettings().geometry.size() == normal);
    CHECK(!storedWindowSettings().maximized);
    {
        MainWindow w(nullptr, standIns());
        CHECK(!(w.windowState() & Qt::WindowFullScreen));
        CHECK(w.size() == normal);
    }
}

// A close while maximized keeps the size from before maximizing, so leaving
// the maximized state returns there. The offscreen window's minimum width is
// wider than its 800x800 screen, so relax it to take the user's size.
void testMaximizedCloseKeepsNormalSize()
{
    const QSize maximizedSize(790, 700); // inside the offscreen platform's 800x800 screen
    {
        MainWindow w(nullptr, standIns());
        w.setMinimumSize(1, 1);
        w.show();
        QApplication::processEvents();
        w.resize(maximizedSize);
        QApplication::processEvents();
        QTest::qWait(150); // the normal-geometry timer
        CHECK(w.size() == maximizedSize);
        // A compositor's maximize request: the resize to the maximized size
        // arrives before the window reports the maximized state.
        w.windowHandle()->setWindowState(Qt::WindowMaximized);
        QApplication::processEvents();
        QTest::qWait(150); // let a transition resize reach the timer
        CHECK(w.isMaximized());
        CHECK(w.close());
    }
    CHECK(storedWindowSettings().geometry.size() == maximizedSize);
    CHECK(storedWindowSettings().maximized);
}

// The restart after the maximized close opens maximized. De-maximizing
// returns to the normal size. The normal close then keeps that size for the
// next restart, which opens normal.
void testNormalCloseAfterMaximizedRestart()
{
    const QSize maximizedSize(790, 700); // inside the offscreen platform's 800x800 screen
    {
        MainWindow w(nullptr, standIns());
        // The saved state waits for the startup method, after show().
        CHECK(!w.isMaximized());
        w.setMinimumSize(1, 1);
        startWindow(w);
        CHECK(w.isMaximized());
        w.showNormal();
        QApplication::processEvents();
        CHECK(!w.isMaximized());
        CHECK(w.size() == maximizedSize);
        CHECK(w.close());
    }
    CHECK(storedWindowSettings().geometry.size() == maximizedSize);
    CHECK(!storedWindowSettings().maximized);
    {
        MainWindow w(nullptr, standIns());
        w.setMinimumSize(1, 1);
        startWindow(w);
        CHECK(!w.isMaximized());
        CHECK(w.size() == maximizedSize);
    }
}

// A size saved on a bigger screen (here 4000x3000 on the offscreen
// platform's 800x800 one) comes back no bigger than the screen, or than the
// window's minimum size where that is bigger -- also as the size to return
// to from a saved maximized state, and as the size the next close saves.
void testOversizedSavedSize()
{
    const WindowSettings before = storedWindowSettings();
    const auto save = [](const QRect &geometry, bool maximized) {
        QSettings settings = appSettings();
        settings.setValue(QStringLiteral("mainWindow/geometry"), geometry);
        settings.setValue(QStringLiteral("mainWindow/maximized"), maximized);
        settings.sync();
    };
    const auto fits = [](const MainWindow &w) {
        const QSize screen = w.screen()->availableGeometry().size();
        const QSize bound = screen.expandedTo(w.minimumSize()).expandedTo(w.minimumSizeHint());
        return w.width() <= bound.width() && w.height() <= bound.height();
    };
    const QRect huge(0, 0, 4000, 3000);
    save(huge, false);
    {
        MainWindow w(nullptr, standIns());
        CHECK(fits(w));
        startWindow(w);
        CHECK(!w.isMaximized() && fits(w));
        CHECK(w.close());
    }
    CHECK(storedWindowSettings().geometry.width() < huge.width());
    CHECK(storedWindowSettings().geometry.height() < huge.height());
    save(huge, true);
    {
        MainWindow w(nullptr, standIns());
        startWindow(w);
        CHECK(w.isMaximized());
        w.showNormal();
        QApplication::processEvents();
        CHECK(!w.isMaximized() && fits(w));
    }
    save(before.geometry, before.maximized);
}

// The window keeps its normal size between starts. A close writes it, with
// whether the window was maximized. A resize alone and a cancelled close
// write nothing.
void testWindowGeometry(const Ctx &c)
{
    std::printf("  window size\n");
    testFirstStartSize();
    testNormalCloseRestoresSize();
    testResizeAloneWritesNothing();
    testCancelKeepsSavedGeometry(c);
    testFullScreenCloseKeepsNormalSize();
    testMaximizedCloseKeepsNormalSize();
    testNormalCloseAfterMaximizedRestart();
    testOversizedSavedSize();
}

// The Media tab's two file-system removals: both ask first, Cancel leaves
// the file, and a take loses its companion files too.
struct RemovalControls {
    QAction *trash = nullptr;
    QAction *wipe = nullptr;
    MediaPoolPanel *panel = nullptr;
    MediaPool *pool = nullptr;
};

QString addRemovalFile(const Ctx &c, MediaPool *pool, const QString &name,
                       const QStringList &companions = {})
{
    const QString path = QDir(c.dir).filePath(name);
    writeFile(path);
    for (const QString &file : companions)
        writeFile(QDir(c.dir).filePath(file));
    MediaItem item;
    item.path = path;
    item.kind = MediaItem::Kind::Audio;
    item.durationMs = 1000;
    for (const QString &file : companions)
        item.companions << QDir(c.dir).filePath(file);
    CHECK(pool->add(item));
    return path;
}

void testRemoveBasics(const Ctx &c, const RemovalControls &ui)
{
    // Cancel: nothing changes.
    const QString kept = addRemovalFile(c, ui.pool, QStringLiteral("kept.wav"));
    ui.panel->selectPaths({kept});
    CHECK(ui.trash->isEnabled() && ui.wipe->isEnabled());
    answerMessageBox(QStringLiteral("Cancel"));
    ui.trash->trigger();
    CHECK(QFile::exists(kept) && ui.pool->contains(kept));

    // For good: the file and its item go.
    const QString wiped = addRemovalFile(c, ui.pool, QStringLiteral("wiped.wav"));
    ui.panel->selectPaths({wiped});
    answerMessageBox(QStringLiteral("Delete permanently"));
    ui.wipe->trigger();
    CHECK(!QFile::exists(wiped) && !ui.pool->contains(wiped));

    // To the trash: the file leaves the disk and the pool too.
    if (!trashWorks())
        return;
    const QString binned = addRemovalFile(c, ui.pool, QStringLiteral("binned.wav"));
    ui.panel->selectPaths({binned});
    QString trashTitle;
    answerMessageBox(QStringLiteral("Move to trash"), {}, nullptr, nullptr, &trashTitle);
    ui.trash->trigger();
    CHECK(trashTitle == QStringLiteral("Move to trash"));
    CHECK(!QFile::exists(binned) && !ui.pool->contains(binned));
}

void testRemoveCompanions(const Ctx &c, const RemovalControls &ui)
{
    // A take's companion goes with it.
    const QString lead =
        addRemovalFile(c, ui.pool, QStringLiteral("take.wav"), {QStringLiteral("take-2.wav")});
    ui.panel->selectPaths({lead});
    answerMessageBox(QStringLiteral("Delete permanently"));
    ui.wipe->trigger();
    CHECK(!QFile::exists(lead) && !QFile::exists(QDir(c.dir).filePath("take-2.wav")) &&
          !ui.pool->contains(lead));

    // A companion that can't be removed: the lead file goes, the item stays,
    // and the warning names the companion.
    const QString blocked = addRemovalFile(c, ui.pool, QStringLiteral("blocked.wav"),
                                           {QStringLiteral("blocked-2.wav")});
    const QString blockedOther = QDir(c.dir).filePath(QStringLiteral("blocked-2.wav"));
    CHECK(QFile::remove(blockedOther));
    CHECK(QDir().mkpath(blockedOther));
    writeFile(blockedOther + QStringLiteral("/keep.txt"));
    ui.panel->selectPaths({blocked});
    answerMessageBox(QStringLiteral("Delete permanently"));
    answerMessageBox(QStringLiteral("OK"), QStringLiteral("blocked-2.wav"));
    ui.wipe->trigger();
    CHECK(!QFile::exists(blocked) && QFileInfo(blockedOther).isDir() && ui.pool->contains(blocked));
    CHECK(ui.pool->item(blocked) && ui.pool->item(blocked)->missing);

    // Gone between the selection and the click: treated as removed.
    const QString vanished = addRemovalFile(c, ui.pool, QStringLiteral("vanished.wav"));
    ui.panel->selectPaths({vanished});
    CHECK(ui.wipe->isEnabled());
    CHECK(QFile::remove(vanished));
    answerMessageBox(QStringLiteral("Delete permanently"));
    ui.wipe->trigger();
    CHECK(!ui.pool->contains(vanished));

    // A recording split over two files: the later part goes too.
    const QString part1 = QDir(c.dir).filePath(QStringLiteral("split-1.wav"));
    const QString part2 = QDir(c.dir).filePath(QStringLiteral("split-2.wav"));
    writeFile(part1);
    writeFile(part2);
    MediaItem split;
    split.path = part1;
    split.kind = MediaItem::Kind::Audio;
    split.durationMs = 2000;
    split.parts = {{part1, 0, 1000}, {part2, 1000, 1000}};
    CHECK(ui.pool->add(split));
    ui.panel->selectPaths({part1});
    answerMessageBox(QStringLiteral("Delete permanently"));
    ui.wipe->trigger();
    CHECK(!QFile::exists(part1) && !QFile::exists(part2) && !ui.pool->contains(part1));
}

void testRemoveProxies(const Ctx &c)
{
    // The camera reader names the take's proxies, the clip's own and each
    // part's, once each, and its side files; those not on the disk are left
    // out. A file it can't read has none.
    MediaItem cameraTake;
    cameraTake.path = QDir(c.dir).filePath(QStringLiteral("take-1.insv"));
    cameraTake.kind = MediaItem::Kind::Clip360;
    cameraTake.parts = {{cameraTake.path, 0, 1000},
                        {QDir(c.dir).filePath(QStringLiteral("take-2.insv")), 1000, 1000}};
    camera::ClipMetadata metadata;
    metadata.proxyPath = QDir(c.dir).filePath(QStringLiteral("LRV_take-1.lrv")).toStdString();
    metadata.parts.resize(2);
    metadata.parts[0].proxyLenses = {{metadata.proxyPath, 0, {}}};
    metadata.parts[1].proxyLenses = {
        {QDir(c.dir).filePath(QStringLiteral("LRV_take-2.lrv")).toStdString(), 0, {}}};
    const QString proxy1 = QString::fromStdString(metadata.proxyPath);
    const QString proxy2 = QString::fromStdString(metadata.parts[1].proxyLenses.front().path);
    writeFile(proxy1); // proxy2 stays off the disk
    CHECK(takefiles::proxyFiles(metadata) == QStringList{proxy1});
    CHECK(!takefiles::proxyFiles(metadata).contains(proxy2));
    const QString side1 = QDir(c.dir).filePath(QStringLiteral("take-1.THM"));
    const QString side2 = QDir(c.dir).filePath(QStringLiteral("take-2.THM"));
    writeFile(side1); // side2 stays off the disk
    camera::ClipMetadata withSides = metadata;
    withSides.sideFiles = {side1.toStdString(), side2.toStdString()};
    CHECK(takefiles::takeFiles(cameraTake, &withSides) ==
          (QStringList{cameraTake.path, cameraTake.parts[1].path, proxy1, side1}));
    const QStringList collected = takefiles::takeFiles(cameraTake, &metadata);
    CHECK(collected == (QStringList{cameraTake.path, cameraTake.parts[1].path, proxy1}));
    CHECK(takefiles::takeFiles(cameraTake, nullptr) ==
          (QStringList{cameraTake.path, cameraTake.parts[1].path}));

    // The reader is asked for every item but audio; a video can name a
    // proxy too.
    MediaItem video;
    video.path = QDir(c.dir).filePath(QStringLiteral("phone.insv"));
    video.kind = MediaItem::Kind::Video;
    bool asked = false;
    const QStringList fromVideo = takefiles::takeFiles(video, [&](const QString &path) {
        asked = true;
        CHECK(path == video.path);
        return std::make_shared<const camera::ClipMetadata>(metadata);
    });
    CHECK(asked);
    CHECK(fromVideo == (QStringList{video.path, proxy1}));

    MediaItem audio;
    audio.path = QDir(c.dir).filePath(QStringLiteral("music.mp3"));
    audio.kind = MediaItem::Kind::Audio;
    int audioReads = 0;
    const QStringList fromAudio = takefiles::takeFiles(audio, [&](const QString &) {
        ++audioReads;
        return std::shared_ptr<const camera::ClipMetadata>();
    });
    CHECK(audioReads == 0);
    CHECK(fromAudio == QStringList{audio.path});
}

void testRemoveNoBackupDialog(const Ctx &c, const RemovalControls &ui)
{
    // A clip with no backup wav beside it: the dialog must not name one.
    const QString plainClip = addRemovalFile(c, ui.pool, QStringLiteral("plain.insv"));
    const QString absentBackup = QDir(c.dir).filePath(QStringLiteral("plain_backup.wav"));
    CHECK(!QFile::exists(absentBackup));
    CHECK(takefiles::backupAudioFiles({plainClip}).isEmpty());
    ui.panel->selectPaths({plainClip});
    QString plainDetails, plainMessage, plainTitle;
    bool grip = false, initialWide = false, sameRowClosed = false, sameRowOpen = false,
         grewBefore = false, grewAfter = false, shrankAfter = false;
    whenDialog([&](QWidget *w) {
        auto *dialog = qobject_cast<QDialog *>(w);
        CHECK(dialog);
        if (!dialog) {
            w->close();
            return;
        }
        grip = dialog->isSizeGripEnabled();
        plainTitle = dialog->windowTitle();
        if (auto *label = w->findChild<QLabel *>(QStringLiteral("mediaRemovalText")))
            plainMessage = label->text();
        else
            CHECK(false);
        const QSize first = dialog->size();
        // The layout alone would wrap the message into a narrow column.
        initialWide = dialog->minimumWidth() >= 440 && first.width() >= dialog->minimumWidth();
        dialog->resize(first.width() + 120, first.height() + 80);
        grewBefore = dialog->width() > first.width() && dialog->height() > first.height();
        auto *showDetails =
            w->findChild<QPushButton *>(QStringLiteral("mediaRemovalDetailsButton"));
        CHECK(showDetails && showDetails->isVisible());
        CHECK(showDetails && showDetails->text() == QStringLiteral("&Show details\u2026"));
        CHECK(showDetails && showDetails->shortcut() == QKeySequence(Qt::ALT | Qt::Key_S));
        auto *details = w->findChild<QTextEdit *>(QStringLiteral("mediaRemovalDetails"));
        CHECK(details && !details->isVisible());
        QAbstractButton *go = nullptr;
        for (QAbstractButton *b : w->findChildren<QAbstractButton *>())
            if (b->text().remove(QLatin1Char('&')) == QLatin1String("Delete permanently"))
                go = b;
        CHECK(go);
        const auto sameRow = [dialog](QWidget *a, QWidget *b) {
            const QRect ra(a->mapTo(dialog, QPoint(0, 0)), a->size());
            const QRect rb(b->mapTo(dialog, QPoint(0, 0)), b->size());
            return ra.top() < rb.bottom() && rb.top() < ra.bottom() && ra.left() < rb.left();
        };
        if (showDetails && go)
            sameRowClosed = sameRow(showDetails, go);
        if (showDetails)
            showDetails->click();
        CHECK(details && details->isVisible());
        CHECK(showDetails && showDetails->text() == QStringLiteral("&Hide details\u2026"));
        CHECK(showDetails && showDetails->shortcut() == QKeySequence(Qt::ALT | Qt::Key_H));
        if (showDetails)
            showDetails->click();
        CHECK(details && !details->isVisible());
        CHECK(showDetails && showDetails->text() == QStringLiteral("&Show details\u2026"));
        CHECK(showDetails && showDetails->shortcut() == QKeySequence(Qt::ALT | Qt::Key_S));
        if (showDetails)
            showDetails->click();
        CHECK(details && details->isVisible());
        CHECK(showDetails && showDetails->text() == QStringLiteral("&Hide details\u2026"));
        CHECK(showDetails && showDetails->shortcut() == QKeySequence(Qt::ALT | Qt::Key_H));
        if (details)
            plainDetails = details->toPlainText();
        if (showDetails && go)
            sameRowOpen = sameRow(showDetails, go);
        const QSize second = dialog->size();
        dialog->resize(second.width() + 120, second.height() + 80);
        grewAfter = dialog->width() > second.width() && dialog->height() > second.height();
        const QSize third = dialog->size();
        dialog->resize(third.width() - 80, third.height() - 50);
        shrankAfter = dialog->width() < third.width() && dialog->height() < third.height();
        if (go)
            go->click();
        else
            dialog->reject();
    });
    ui.wipe->trigger();
    CHECK(grip);
    CHECK(initialWide);
    CHECK(plainTitle == QStringLiteral("Delete permanently"));
    CHECK(sameRowClosed);
    CHECK(sameRowOpen);
    CHECK(grewBefore);
    CHECK(grewAfter);
    CHECK(shrankAfter);
    CHECK(!plainDetails.isEmpty() && plainDetails.contains(plainClip));
    CHECK(plainMessage.contains(QStringLiteral("plain.insv")));
    CHECK(!plainMessage.contains(QStringLiteral("_backup.wav")));
    CHECK(!plainDetails.contains(QStringLiteral("_backup.wav")));
    CHECK(!QFile::exists(plainClip) && !QFile::exists(absentBackup) &&
          !ui.pool->contains(plainClip));
}

void testRemoveBackupAudio(const Ctx &c, const RemovalControls &ui)
{
    // A file named like an X6 clip still has a backup sound file: the name
    // rule finds it. Both go, and both join the confirmation's list. The
    // wav's own pool item goes too.
    const QString backupClip = addRemovalFile(c, ui.pool, QStringLiteral("x6.insv"));
    const QString backupWav = QDir(c.dir).filePath(QStringLiteral("x6_backup.wav"));
    testmedia::writeWav(backupWav.toStdString(), testmedia::kWavRate, [](int) { return 0.0; });
    MediaItem backupItem;
    backupItem.path = backupWav;
    backupItem.kind = MediaItem::Kind::Audio;
    backupItem.durationMs = 1000;
    CHECK(ui.pool->add(backupItem));
    CHECK(media::isBackupAudio(backupWav));
    ui.panel->selectPaths({backupClip});
    QString details;
    answerMessageBox(QStringLiteral("Delete permanently"), {}, &details);
    ui.wipe->trigger();
    CHECK(!QFile::exists(backupClip) && !QFile::exists(backupWav) &&
          !ui.pool->contains(backupClip) && !ui.pool->contains(backupWav));
    CHECK(details.contains(backupClip) && details.contains(backupWav));

    // A backup sound file on the timeline stays; the clip goes.
    const QString keptClip = addRemovalFile(c, ui.pool, QStringLiteral("x6kept.insv"));
    const QString keptWav = QDir(c.dir).filePath(QStringLiteral("x6kept_backup.wav"));
    testmedia::writeWav(keptWav.toStdString(), testmedia::kWavRate, [](int) { return 0.0; });
    MediaItem keptItem;
    keptItem.path = keptWav;
    keptItem.kind = MediaItem::Kind::Audio;
    keptItem.durationMs = 1000;
    CHECK(ui.pool->add(keptItem));
    const int audioTrack = c.timeline->addTrack(Track::Kind::Audio);
    CHECK(audioTrack != 0);
    CHECK(c.timeline->addAudioClip(audioTrack, keptWav, 1000, 0) != 0);
    ui.panel->selectPaths({keptClip});
    answerMessageBox(QStringLiteral("Delete permanently"));
    ui.wipe->trigger();
    CHECK(!QFile::exists(keptClip) && QFile::exists(keptWav) && !ui.pool->contains(keptClip) &&
          ui.pool->contains(keptWav));
}

void testRemoveTimelineGuard(const Ctx &c, const RemovalControls &ui)
{
    // The file is only on an audio track. The panel disables the removal
    // actions for it; a request that still names it is refused, says which
    // file stays, and deletes nothing.
    const QString usedClip = addRemovalFile(c, ui.pool, QStringLiteral("used-timeline.wav"));
    const QString freeClip = addRemovalFile(c, ui.pool, QStringLiteral("free-timeline.wav"));
    testmedia::writeWav(usedClip.toStdString(), testmedia::kWavRate, [](int) { return 0.0; });
    const int usedTrack = c.timeline->addTrack(Track::Kind::Audio);
    CHECK(usedTrack != 0);
    CHECK(c.timeline->addAudioClip(usedTrack, usedClip, 1000, 500) != 0);
    ui.panel->setInUse({usedClip});
    ui.panel->selectPaths({usedClip});
    CHECK(!ui.trash->isEnabled() && !ui.wipe->isEnabled());
    CHECK(ui.trash->toolTip().contains(QStringLiteral("timeline")));

    QString notice, noticeTitle;
    whenDialog([&](QWidget *w) {
        auto *box = qobject_cast<QMessageBox *>(w);
        CHECK(box);
        if (box) {
            notice = box->text();
            noticeTitle = box->windowTitle();
        }
        w->close();
    });
    emit ui.panel->deletePermanentlyRequested({usedClip, freeClip});
    CHECK(noticeTitle == QStringLiteral("Files in use"));
    CHECK(notice.contains(QStringLiteral("used-timeline.wav")));
    CHECK(!notice.contains(QStringLiteral("free-timeline.wav")));
    CHECK(QFile::exists(usedClip) && QFile::exists(freeClip) && ui.pool->contains(usedClip) &&
          ui.pool->contains(freeClip));
}

void testRemoveFromFileSystem(const Ctx &c)
{
    std::printf("  remove from file system\n");
    RemovalControls ui;
    ui.trash = action(c, "mediaMoveToTrashAction");
    ui.wipe = action(c, "mediaDeletePermanentlyAction");
    ui.panel = c.w->findChild<MediaPoolPanel *>();
    ui.pool = c.project->mediaPool();
    if (!ui.trash || !ui.wipe || !ui.panel)
        return;
    testRemoveBasics(c, ui);
    testRemoveCompanions(c, ui);
    testRemoveProxies(c);
    testRemoveNoBackupDialog(c, ui);
    testRemoveBackupAudio(c, ui);
    testRemoveTimelineGuard(c, ui);
}

// Shift+Delete / Ctrl+Shift+Delete on the timeline remove the selected clips
// and their files. Another clip that plays the same file keeps it; a
// selection of several clips loses all their takes.
void testTimelineFileRemoval(const Ctx &c)
{
    std::printf("  timeline file removal\n");
    settle(c);
    while (c.timeline->count() > 0)
        c.timeline->removeClip(c.timeline->clipAt(0).id);
    writeFile(c.clipA);
    writeFile(c.clipB);
    const int a = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    const int b = c.timeline->appendClip(c.clipB, kClipMs, kFps);
    const int duplicate = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    settle(c);
    c.w->activateWindow();
    CHECK(QTest::qWaitForWindowActive(c.w));
    c.timelineWidget->setFocus();
    CHECK(c.timelineWidget->hasFocus());

    // A second clip still plays A: the file stays, and the notice names it.
    emit c.timelineWidget->clipSelected(a);
    QString noticeTitle, noticeText;
    whenDialog([&](QWidget *w) {
        auto *box = qobject_cast<QMessageBox *>(w);
        if (box) {
            noticeTitle = box->windowTitle();
            noticeText = box->text();
        }
        w->close();
    });
    key(c, Qt::Key_Delete, Qt::ShiftModifier);
    CHECK(QFile::exists(c.clipA));
    CHECK(c.timeline->clipById(a));
    CHECK(noticeTitle == QStringLiteral("Files in use"));
    CHECK(noticeText.contains(QFileInfo(c.clipA).fileName()));
    c.timeline->removeClip(duplicate);
    settle(c);

    // Both clips selected: both takes go to the trash.
    if (trashWorks()) {
        c.timelineWidget->setSelectedClips({a, b}, {});
        QString trashTitle;
        answerMessageBox(QStringLiteral("Move to trash"), {}, nullptr, nullptr, &trashTitle);
        key(c, Qt::Key_Delete, Qt::ShiftModifier);
        CHECK(trashTitle == QStringLiteral("Move to trash"));
        CHECK(!QFile::exists(c.clipA) && !QFile::exists(c.clipB));
        CHECK(c.timeline->count() == 0);
        CHECK(!c.project->mediaPool()->contains(c.clipA));
        CHECK(!c.project->mediaPool()->contains(c.clipB));
        CHECK(c.timelineWidget->selectedMainClipIds().isEmpty());
    } else {
        c.timeline->removeClip(a); // as the trash would have left it
        c.timeline->removeClip(b);
        c.project->mediaPool()->remove({c.clipA, c.clipB});
        settle(c);
    }

    // With no clip left, K has nothing to key and says so.
    if (auto *notice = find<QLabel>(c.w, "editNotice"); notice && c.timeline->count() == 0) {
        key(c, Qt::Key_K);
        CHECK(notice->text().contains(QLatin1String("put one on the timeline first")));
    }

    // The same for a permanent delete.
    writeFile(c.clipA);
    writeFile(c.clipB);
    const int a2 = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    const int b2 = c.timeline->appendClip(c.clipB, kClipMs, kFps);
    settle(c);
    c.w->activateWindow();
    CHECK(QTest::qWaitForWindowActive(c.w));
    c.timelineWidget->setFocus();
    c.timelineWidget->setSelectedClips({a2, b2}, {});
    QString wipeTitle;
    answerMessageBox(QStringLiteral("Delete permanently"), {}, nullptr, nullptr, &wipeTitle);
    key(c, Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier);
    CHECK(wipeTitle == QStringLiteral("Delete permanently"));
    CHECK(!QFile::exists(c.clipA) && !QFile::exists(c.clipB));
    CHECK(c.timeline->count() == 0);
    CHECK(!c.project->mediaPool()->contains(c.clipA));
    CHECK(!c.project->mediaPool()->contains(c.clipB));

    // A project file saved earlier still names these sources.
    writeFile(c.clipA);
    writeFile(c.clipB);
}

// The reviewer's anchor scenario on the real window: click A, drag A to the
// end, then Shift+click C. A right-click also sets the anchor.
void testShiftRangeAfterReorder(const Ctx &c)
{
    std::printf("  shift range after reorder\n");
    settle(c);
    while (c.timeline->count() > 0)
        c.timeline->removeClip(c.timeline->clipAt(0).id);
    writeFile(c.clipA);
    writeFile(c.clipB);
    const int a = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    const int b = c.timeline->appendClip(c.clipB, kClipMs, kFps);
    const int cc = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    settle(c);
    c.w->activateWindow();
    CHECK(QTest::qWaitForWindowActive(c.w));
    TimelineWidget *w = c.timelineWidget;
    const auto *vs = w->findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
    const int left = 180 + 3;
    const int width = w->width() - left - 3 - (vs && vs->isVisible() ? 12 : 0);
    const qint64 total = c.timeline->totalDurationMs();
    const auto x = [&](qint64 ms) { return left + int(ms * width / total); };
    const int y = 14 + 25;
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, QPoint(x(2000), y));
    CHECK(w->selectedMainClipIds() == (QVector<int>{a}));
    QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, QPoint(x(2000), y));
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(w, QPoint(x(2000 + 9000 * i / 8), y));
    QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, QPoint(x(11000), y));
    settle(c);
    CHECK(c.timeline->count() == 3 && c.timeline->clipAt(0).id == b &&
          c.timeline->clipAt(1).id == cc && c.timeline->clipAt(2).id == a);
    QTest::mouseClick(w, Qt::LeftButton, Qt::ShiftModifier, QPoint(x(6000), y));
    CHECK(w->selectedMainClipIds() == (QVector<int>{cc, a}));

    // A right-click also makes that clip the last clicked one: select B,
    // right-click A, close the menu, then Shift+click C. The range runs from
    // A, not from B.
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, QPoint(x(2000), y));
    CHECK(w->selectedMainClipIds() == (QVector<int>{b}));
    QTimer::singleShot(0, [] {
        if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget()))
            QTest::keyClick(menu, Qt::Key_Escape);
    });
    const QPoint at(x(10000), y);
    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, at, w->mapToGlobal(at));
    QApplication::sendEvent(w, &menuEvent);
    QTest::mouseClick(w, Qt::LeftButton, Qt::ShiftModifier, QPoint(x(6000), y));
    CHECK(w->selectedMainClipIds() == (QVector<int>{cc, a}));
}

// Escape leaves Export range mode first, keeping the clip selection; the
// next Escape clears the selection.
void testEscapeOrder(const Ctx &c)
{
    std::printf("  escape order\n");
    settle(c);
    const int a = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    settle(c);
    c.w->activateWindow();
    CHECK(QTest::qWaitForWindowActive(c.w));
    emit c.timelineWidget->clipSelected(a);
    CHECK(c.timelineWidget->selectedMainClipIds() == (QVector<int>{a}));
    c.timelineWidget->setRangeSelectMode(true);
    key(c, Qt::Key_Escape);
    CHECK(!c.timelineWidget->rangeSelectMode());
    CHECK(c.timelineWidget->selectedMainClipIds() == (QVector<int>{a}));
    key(c, Qt::Key_Escape);
    CHECK(c.timelineWidget->selectedMainClipIds().isEmpty());
}

void testOpenClip(const Ctx &c)
{
    c.w->openClip(c.clipA);
    auto *pages = c.w->findChild<QStackedWidget *>();
    CHECK(pages && pages->currentWidget() == find<QSplitter>(c.w, "editorSplitter"));
    CHECK(c.timeline->count() == 1);
    if (c.timeline->count() == 1)
        CHECK(c.timeline->clipAt(0).sourceDurationMs == kClipMs);
    if (QAction *a = action(c, "saveProjectAction"))
        CHECK(a->isEnabled());
    // Whatever goes on the timeline goes into the media pool too.
    CHECK(c.project->mediaPool()->contains(c.clipA));
}

// A clip opened with an in point before its start says so on the edit
// toolbar, and the notice's few seconds start once its first frame is on
// screen, not when the window is: an 8K clip can take seconds to show.
void testOpenClipNoticeWaitsForPicture(const Ctx &c)
{
    auto *notice = find<QLabel>(c.w, "editNotice");
    auto *clear = c.w->findChild<QTimer *>(QStringLiteral("editNoticeClear"));
    if (!notice || !clear) {
        CHECK(clear);
        return;
    }
    const QString path = QDir(c.dir).filePath(QStringLiteral("VID_20260101_150000") + kLateMark +
                                              QStringLiteral("008.insv"));
    writeFile(path);
    g_holdLate = true;
    c.w->openClip(path, {.inMs = -1000, .outMs = {}});
    CHECK(notice->text().contains(QLatin1String("starts at its first frame")));
    QTest::qWait(300);
    CHECK(!clear->isActive()); // held: no picture yet
    CHECK(!notice->text().isEmpty());
    g_holdLate = false;
    CHECK(waitFor([&] { return clear->isActive(); }));
    CHECK(notice->text().contains(QLatin1String("starts at its first frame")));
    c.w->openClip(c.clipA); // as testOpenClip left it
}

// The stand-in source is opened on the playback thread and its frames reach
// the viewport, which keeps the latest one without a renderer to take it.
void testPlayback(const Ctx &c)
{
    EquirectViewportWindow *viewport = c.w->viewport();
    CHECK(waitFor([] { return g_framesServed.load() > 0; }));
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    auto *time = find<QToolButton>(c.w, "playerTime");
    if (!play || !time)
        return;
    const QString start = time->text();
    play->click();
    CHECK(waitFor([&] { return time->text() != start; })); // the playhead moves
    play->click();                                         // pause
    // The play and pause reach the window before the next test: one landing
    // there could put "No sound output found" over the notice it checks.
    settle(c);
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::shared_ptr<const render::LensFrame> lens;
    CHECK(waitFor([&] { return viewport->TakePendingFrame(width, height, rgba, lens); }));
    CHECK(width == 64 && height == 32 && !lens);
}

// Media ▸ Add clip to timeline… through its file dialog.
void testAddClipByMenu(const Ctx &c)
{
    answerFileDialog(c.clipB);
    trigger(c, "addClipAction");
    CHECK(c.timeline->count() == 2);
    if (c.timeline->count() == 2)
        CHECK(c.timeline->clipAt(1).sourcePath == c.clipB);
    CHECK(c.timeline->totalDurationMs() == 2 * kClipMs);
}

// Across the cut, the second clip's source is opened and playback goes on.
void testPlayAcrossCut(const Ctx &c)
{
    CHECK(seekTo(c, kClipMs - 200));
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    if (!play)
        return;
    play->click();
    CHECK(waitFor([&] { return c.timelineWidget->playhead() > kClipMs + 200; }));
    play->click();
    CHECK(wasOpened(c.clipB));
}

void testNavigationKeys(const Ctx &c)
{
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 0; }));
    key(c, Qt::Key_End);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == c.timeline->totalDurationMs(); }));
    key(c, Qt::Key_Up); // back to the cut
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == kClipMs; }));
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 0; }));
    key(c, Qt::Key_Right); // a frame
    const qint64 frame = c.timeline->stepFrames(0, 1);
    CHECK(frame > 0);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == frame; }));
    key(c, Qt::Key_Down); // on to the cut
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == kClipMs; }));
    key(c, Qt::Key_Right, Qt::ShiftModifier); // a second
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == kClipMs + 1000; }));
}

// The editor's keys belong to the main window, not to every window of the
// app: with a non-modal window in front, End and Space stay that window's
// and Esc closes it. (With the focus in the viewport, an embedded window,
// they still reach the main window -- not seen here: without Vulkan the
// viewport never shows.)
void testKeysStayInTheirWindow(const Ctx &c)
{
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 0; }));
    QDialog dialog(c.w);
    dialog.setModal(false);
    dialog.show();
    CHECK(waitFor([&] { return QGuiApplication::focusWindow() == dialog.windowHandle(); }));
    QTest::keyClick(dialog.windowHandle(), Qt::Key_End);
    QTest::keyClick(dialog.windowHandle(), Qt::Key_Space);
    QTest::qWait(200);
    CHECK(c.timelineWidget->playhead() == 0);
    QTest::keyClick(dialog.windowHandle(), Qt::Key_Escape);
    CHECK(waitFor([&] { return !dialog.isVisible(); }));
    key(c, Qt::Key_End); // the main window's again
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == c.timeline->totalDurationMs(); }));
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 0; }));
}

// A key a trim left on clip 1's trim-out (clip 2's first frame) is reached
// with Shift+Down on clip 1's last frame, where K replaces it and Shift+K
// deletes it -- not clip 2's.
void testKeyOnTrimOut(const Ctx &c)
{
    if (c.timeline->count() < 2)
        return;
    const int a = c.timeline->clipAt(0).id;
    const qint64 out = c.timeline->clipAt(0).trimOutMs;
    c.timeline->upsertClipReframeKey(a, out, {});
    CHECK(seekTo(c, 500));
    key(c, Qt::Key_Down, Qt::ShiftModifier);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == kClipMs - 1; }));
    settle(c);
    key(c, Qt::Key_K);
    CHECK(c.timeline->clipAt(0).reframe.keyTimes() == QList<qint64>{out});
    CHECK(c.timeline->clipAt(1).reframe.isEmpty());
    key(c, Qt::Key_K, Qt::ShiftModifier);
    CHECK(c.timeline->clipAt(0).reframe.isEmpty());
    settle(c);
}

// A number field keeps the keys it edits with, but a letter types nothing
// in a number and reaches its shortcut: K with the cursor still in the
// Reframe panel's field of view keys the value typed there (committed first,
// as Enter would).
void testNumberFieldLetters(const Ctx &c)
{
    if (c.timeline->count() < 1)
        return;
    const int a = c.timeline->clipAt(0).id;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *fov = find<QDoubleSpinBox>(c.w, "reframeFov");
    CHECK(fov && fov->isVisibleTo(c.w));
    if (!fov || !fov->isVisibleTo(c.w))
        return;
    CHECK(seekTo(c, 1500));
    settle(c);
    const qint64 at = c.timeline->clipAt(0).sourceAtLocalMs(1500);
    CHECK(!c.timeline->clipById(a)->reframe.keyTimes().contains(at));
    fov->setFocus();
    CHECK(QTest::qWaitForWindowActive(c.w) && fov->hasFocus());
    const double was = fov->value();
    key(c, Qt::Key_Up); // the field's own: a step up, not to the cut before
    CHECK(fov->hasFocus() && c.timelineWidget->playhead() == 1500 &&
          std::fabs(fov->value() - (was + 1.0)) < 1e-6);
    fov->selectAll();
    QTest::keyClicks(fov, QStringLiteral("100"));
    key(c, Qt::Key_K);
    const ClipItem *clip = c.timeline->clipById(a);
    const int k = clip->reframe.keyTimes().indexOf(at);
    CHECK(k >= 0);
    if (k >= 0)
        CHECK(std::fabs(clip->reframe.keys()[k].pose.fov - 100.0 * std::numbers::pi / 180.0) <
              1e-3);
    CHECK(fov->hasFocus());
    key(c, Qt::Key_K, Qt::ShiftModifier); // and off again
    CHECK(!c.timeline->clipById(a)->reframe.keyTimes().contains(at));
    fov->clearFocus();
    settle(c);
}

// Keys swept in a clip's key lane: Delete removes those (not the selected
// clip) as one undo step; Escape drops the selection, after which Delete
// acts on the clip again.
void testKeyLaneDelete(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo || c.timeline->count() < 2)
        return;
    settle(c);
    const int a = c.timeline->clipAt(0).id;
    for (qint64 t : {500, 1500, 2500, 3500})
        c.timeline->upsertClipReframeKey(a, t, {});
    settle(c);
    // Where the widget draws a time: the content starts after the headers
    // and its margin; the lane is the main row's bottom (rows unscrolled).
    TimelineWidget *w = c.timelineWidget;
    const auto *vs = w->findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
    CHECK(vs && vs->value() == 0);
    if (!vs || vs->value() != 0)
        return;
    const int left = 180 + 3;
    const int width = w->width() - left - 3 - (vs->isVisible() ? 12 : 0);
    const qint64 total = c.timeline->totalDurationMs();
    const auto lane = [&](qint64 ms) {
        return QPoint(left + int(ms * width / total), 14 + 50 - 5);
    };
    QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, lane(1000));
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(w, lane(1000 + 2000 * i / 8));
    QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, lane(3000));
    CHECK(w->selectedKeys() == (QVector<qint64>{1500, 2500}));
    key(c, Qt::Key_Delete);
    CHECK(c.timeline->count() >= 2 && c.timeline->clipAt(0).id == a);
    CHECK(c.timeline->clipAt(0).reframe.keyTimes() == (QList<qint64>{500, 3500}));
    CHECK(!w->hasKeySelection());
    undo->trigger();
    CHECK(c.timeline->clipAt(0).reframe.keyTimes() == (QList<qint64>{500, 1500, 2500, 3500}));

    settle(c);
    QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, lane(1000));
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(w, lane(1000 + 2000 * i / 8));
    QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, lane(3000));
    CHECK(w->hasKeySelection());
    key(c, Qt::Key_Escape);
    CHECK(!w->hasKeySelection());
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    settle(c);
}

// Copy keyframe / Paste keyframe in the Reframe section: the key at the
// playhead goes to the clipboard, and the copy lands at a later playhead with
// its view and easing.
// A selected video clip always holds the playhead, so the panels and K act
// on the clip in view: selecting one away from the playhead moves it to the
// clip's first frame, one under it leaves it be, and the playhead leaving
// the clip -- a seek, or playing on -- ends the selection.
void testSelectionHoldsPlayhead(const Ctx &c)
{
    if (c.timeline->count() < 2)
        return;
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    QAction *undo = action(c, "undoAction");
    if (!play || !undo)
        return;
    const int a = c.timeline->clipAt(0).id;
    const int b = c.timeline->clipAt(1).id;
    const qint64 startB = c.timeline->clipToTimeline(1, 0);
    const auto selected = [&] { return c.timelineWidget->selectedMainClipIds(); };
    CHECK(seekTo(c, 500));
    settle(c);

    // Under the playhead: it stays.
    emit c.timelineWidget->clipSelected(a);
    settle(c);
    CHECK(c.timelineWidget->playhead() == 500 && selected() == QVector<int>{a});
    // Away from it: to its first frame, and K keys it.
    emit c.timelineWidget->clipSelected(b);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == startB; }));
    settle(c);
    CHECK(selected() == QVector<int>{b});
    const int keysA = c.timeline->clipById(a)->reframe.count();
    const int keysB = c.timeline->clipById(b)->reframe.count();
    key(c, Qt::Key_K);
    CHECK(c.timeline->clipById(a)->reframe.count() == keysA);
    CHECK(c.timeline->clipById(b)->reframe.count() == keysB + 1);
    settle(c);
    undo->trigger();
    settle(c);
    CHECK(c.timeline->clipById(c.timeline->clipAt(1).id)->reframe.count() == keysB);

    // Moving inside it keeps it; leaving it ends it, and the next clip isn't
    // selected in its place.
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(1).id);
    settle(c);
    CHECK(seekTo(c, startB + 300));
    settle(c);
    CHECK(selected() == QVector<int>{c.timeline->clipAt(1).id});
    CHECK(seekTo(c, 500));
    settle(c);
    CHECK(selected().isEmpty());

    // While playing: the selection holds once the playhead is in it, though
    // ticks from before the seek still come in; playing on stays in it.
    play->click();
    CHECK(waitFor([&] { return c.timelineWidget->playhead() > 600; }));
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(1).id);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() > startB + 300; }));
    CHECK(selected() == QVector<int>{c.timeline->clipAt(1).id});
    play->click();
    settle(c);
    CHECK(seekTo(c, 500));
    settle(c);
    CHECK(selected().isEmpty());
}

void testReframeKeyCopyPaste(const Ctx &c)
{
    if (c.timeline->count() < 1)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *copy = find<QPushButton>(c.w, "reframeKeyCopyButton");
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!copy || !paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 at = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    c.timeline->upsertClipReframeKey(a, at, {0.5f, 0.0f, 0.0f, 1.2});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, at, keytrack::Ease::Out);
    CHECK(copy->isEnabled());
    copy->click();
    CHECK(paste->isEnabled());
    CHECK(paste->text() == "Paste keyframe");
    CHECK(seekTo(c, 2000));
    settle(c);
    CHECK(!copy->isEnabled()); // no key there yet
    paste->click();
    const ClipItem *clip = c.timeline->clipById(a);
    const qint64 pasted = clip->sourceAtLocalMs(2000);
    const int i = clip->reframe.keyTimes().indexOf(pasted);
    CHECK(i >= 0);
    if (i >= 0)
        CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.5f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.fov - 1.2) < 1e-4 &&
              clip->reframe.keys()[i].ease == keytrack::Ease::Out);
    c.timeline->clearClipReframe(a);
    settle(c);
}

// A keyframe copied on clip 1 pastes onto clip 2 at the playhead, with the
// copy's view and easing; clip 1 keeps its key.
void testReframeKeyPasteOnOtherClip(const Ctx &c)
{
    if (c.timeline->count() < 2)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *copy = find<QPushButton>(c.w, "reframeKeyCopyButton");
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!copy || !paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 atA = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    c.timeline->upsertClipReframeKey(a, atA, {0.7f, -0.1f, 0.0f, 1.05});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, atA, keytrack::Ease::Out);
    CHECK(copy->isEnabled());
    copy->click();
    CHECK(paste->isEnabled());

    const int b = c.timeline->clipAt(1).id;
    emit c.timelineWidget->clipSelected(b);
    CHECK(seekTo(c, kClipMs + 1500));
    settle(c);
    paste->click();
    const ClipItem *clip = c.timeline->clipById(b);
    CHECK(clip && clip->reframe.count() == 1);
    if (clip && clip->reframe.count() == 1) {
        const qint64 atB = clip->sourceAtLocalMs(1500);
        CHECK(clip->reframe.keyTimes() == QList<qint64>{atB});
        const int i = clip->reframe.keyTimes().indexOf(atB);
        if (i >= 0)
            CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.7f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[i].pose.pitch + 0.1f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[i].pose.fov - 1.05) < 1e-4 &&
                  clip->reframe.keys()[i].ease == keytrack::Ease::Out);
    }
    CHECK(c.timeline->clipAt(0).reframe.count() == 2);
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// Paste within 0.15 s of a key removes that key and writes the copy at the
// playhead; a key further away stays. Both pasted keys keep the copy's view
// and easing.
void testReframeKeyPasteReplacesNearKey(const Ctx &c)
{
    if (c.timeline->count() < 2)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *copy = find<QPushButton>(c.w, "reframeKeyCopyButton");
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!copy || !paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 atA = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    c.timeline->upsertClipReframeKey(a, atA, {0.3f, 0.1f, 0.0f, 1.1});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, atA, keytrack::Ease::Out);
    CHECK(copy->isEnabled());
    copy->click();

    const int b = c.timeline->clipAt(1).id;
    const qint64 t = 1000;
    c.timeline->upsertClipReframeKey(b, t, {-0.4f, 0.0f, 0.0f, 0.9});
    c.timeline->upsertClipReframeKey(b, 3000, {});
    c.timeline->setClipReframeEase(b, t, keytrack::Ease::In);
    settle(c);
    emit c.timelineWidget->clipSelected(b);
    CHECK(seekTo(c, kClipMs + t + 100));
    settle(c);
    CHECK(c.timeline->clipAt(1).reframe.count() == 2);
    paste->click();
    const ClipItem *clip = &c.timeline->clipAt(1);
    CHECK(clip->reframe.count() == 2);
    CHECK(clip->reframe.keyTimes() == (QList<qint64>{t + 100, 3000}));
    int i = clip->reframe.keyTimes().indexOf(t + 100);
    if (i >= 0)
        CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.3f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.pitch - 0.1f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.fov - 1.1) < 1e-4 &&
              clip->reframe.keys()[i].ease == keytrack::Ease::Out);

    CHECK(seekTo(c, kClipMs + t + 200));
    settle(c);
    paste->click();
    clip = &c.timeline->clipAt(1);
    CHECK(clip->reframe.count() == 2);
    CHECK(clip->reframe.keyTimes() == (QList<qint64>{t + 200, 3000}));
    i = clip->reframe.keyTimes().indexOf(t + 200);
    if (i >= 0)
        CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.3f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.pitch - 0.1f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.fov - 1.1) < 1e-4 &&
              clip->reframe.keys()[i].ease == keytrack::Ease::Out);
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// Paste keyframe is one undo step: undo removes the pasted key and keeps the
// clip's other key, and redo brings the pasted key back. Undo rebuilds the
// timeline, so the clip is looked up by its place.
void testReframeKeyPasteUndo(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    QAction *redo = action(c, "redoAction");
    if (!undo || !redo || c.timeline->count() < 2)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *copy = find<QPushButton>(c.w, "reframeKeyCopyButton");
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!copy || !paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 atA = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    c.timeline->upsertClipReframeKey(a, atA, {0.2f, -0.2f, 0.0f, 1.15});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, atA, keytrack::Ease::In);
    CHECK(copy->isEnabled());
    copy->click();

    const int b = c.timeline->clipAt(1).id;
    c.timeline->upsertClipReframeKey(b, 1000, {-0.2f, 0.0f, 0.0f, 0.8});
    c.timeline->upsertClipReframeKey(b, 3000, {});
    c.timeline->setClipReframeEase(b, 1000, keytrack::Ease::In);
    settle(c); // clip 2's own keys are a step of their own
    emit c.timelineWidget->clipSelected(b);
    CHECK(seekTo(c, kClipMs + 2000));
    settle(c);
    CHECK(c.timeline->clipAt(1).reframe.count() == 2);
    CHECK(undo->isEnabled());
    paste->click();
    CHECK(c.timeline->clipAt(1).reframe.keyTimes() == (QList<qint64>{1000, 2000, 3000}));

    undo->trigger();
    CHECK(c.timeline->count() == 2);
    CHECK(c.timeline->clipAt(1).sourcePath == c.clipB);
    CHECK(c.timeline->clipAt(1).reframe.keyTimes() == (QList<qint64>{1000, 3000}));
    const ClipItem *clip = &c.timeline->clipAt(1);
    int i = clip->reframe.keyTimes().indexOf(1000);
    if (i >= 0)
        CHECK(std::abs(clip->reframe.keys()[i].pose.yaw + 0.2f) < 1e-4f &&
              clip->reframe.keys()[i].ease == keytrack::Ease::In);
    CHECK(undo->isEnabled()); // the clip's own keys are still one step back
    CHECK(redo->isEnabled());

    redo->trigger();
    CHECK(c.timeline->count() == 2);
    clip = &c.timeline->clipAt(1);
    CHECK(clip->reframe.keyTimes() == (QList<qint64>{1000, 2000, 3000}));
    i = clip->reframe.keyTimes().indexOf(2000);
    if (i >= 0)
        CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.2f) < 1e-4f &&
              std::abs(clip->reframe.keys()[i].pose.fov - 1.15) < 1e-4 &&
              clip->reframe.keys()[i].ease == keytrack::Ease::In);
    CHECK(c.timeline->clipAt(0).reframe.count() == 2); // clip 1 kept its keys
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// A selected block of keyframes copies and pastes onto another clip with its
// spacing, poses and eases; one undo removes both pasted keys.
void testReframeKeyBlockCopyPaste(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo || c.timeline->count() < 2)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 first = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    const qint64 second = c.timeline->clipAt(0).sourceAtLocalMs(2000);
    c.timeline->upsertClipReframeKey(a, first, {0.6f, 0.0f, 0.0f, 1.2});
    c.timeline->upsertClipReframeKey(a, second, {-0.4f, 0.2f, 0.0f, 0.9});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, first, keytrack::Ease::Out);
    c.timeline->setClipReframeEase(a, second, keytrack::Ease::In);
    settle(c);
    emit c.timelineWidget->keysCopyRequested(a, QVector<qint64>{first, second});
    CHECK(paste->isEnabled());
    CHECK(paste->text() == "Paste keyframes (2)");

    const int b = c.timeline->clipAt(1).id;
    emit c.timelineWidget->clipSelected(b);
    CHECK(seekTo(c, kClipMs + 2500));
    settle(c);
    paste->click();
    const ClipItem *clip = c.timeline->clipById(b);
    CHECK(clip && clip->reframe.keyTimes() == (QList<qint64>{2500, 3500}));
    if (clip && clip->reframe.count() == 2) {
        const int i = clip->reframe.keyTimes().indexOf(2500);
        const int j = clip->reframe.keyTimes().indexOf(3500);
        CHECK(i >= 0 && j >= 0);
        if (i >= 0 && j >= 0)
            CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.6f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[i].pose.fov - 1.2) < 1e-4 &&
                  clip->reframe.keys()[i].ease == keytrack::Ease::Out &&
                  std::abs(clip->reframe.keys()[j].pose.yaw + 0.4f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[j].pose.pitch - 0.2f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[j].pose.fov - 0.9) < 1e-4 &&
                  clip->reframe.keys()[j].ease == keytrack::Ease::In);
    }
    CHECK(undo->isEnabled());
    undo->trigger();
    CHECK(c.timeline->count() == 2);
    CHECK(c.timeline->clipAt(1).reframe.isEmpty());
    CHECK(c.timeline->clipAt(0).reframe.count() == 3); // clip 1 kept its keys
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// Paste keyframes from the clip menu uses the request's clip and source time,
// not the playback clip: the playhead stays on clip 1 while the block lands
// on clip 2. One undo removes both pasted keys.
void testReframeKeyMenuPaste(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo || c.timeline->count() < 2)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1500));
    settle(c);
    const qint64 first = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    const qint64 second = c.timeline->clipAt(0).sourceAtLocalMs(2000);
    c.timeline->upsertClipReframeKey(a, first, {0.5f, -0.1f, 0.0f, 1.15});
    c.timeline->upsertClipReframeKey(a, second, {-0.5f, 0.1f, 0.0f, 0.85});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, first, keytrack::Ease::Out);
    c.timeline->setClipReframeEase(a, second, keytrack::Ease::In);
    settle(c);
    emit c.timelineWidget->keysCopyRequested(a, QVector<qint64>{first, second});

    const int b = c.timeline->clipAt(1).id;
    emit c.timelineWidget->keysPasteRequested(b, 2000);
    const ClipItem *clip = c.timeline->clipById(b);
    CHECK(clip && clip->reframe.keyTimes() == (QList<qint64>{2000, 3000}));
    if (clip && clip->reframe.count() == 2) {
        const int i = clip->reframe.keyTimes().indexOf(2000);
        const int j = clip->reframe.keyTimes().indexOf(3000);
        CHECK(i >= 0 && j >= 0);
        if (i >= 0 && j >= 0)
            CHECK(std::abs(clip->reframe.keys()[i].pose.yaw - 0.5f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[i].pose.pitch + 0.1f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[i].pose.fov - 1.15) < 1e-4 &&
                  clip->reframe.keys()[i].ease == keytrack::Ease::Out &&
                  std::abs(clip->reframe.keys()[j].pose.yaw + 0.5f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[j].pose.pitch - 0.1f) < 1e-4f &&
                  std::abs(clip->reframe.keys()[j].pose.fov - 0.85) < 1e-4 &&
                  clip->reframe.keys()[j].ease == keytrack::Ease::In);
    }
    CHECK(c.timelineWidget->playhead() == 1500);
    CHECK(c.timeline->clipAt(0).reframe.count() == 3); // clip 1 is untouched
    CHECK(undo->isEnabled());
    undo->trigger();
    CHECK(c.timeline->count() == 2);
    CHECK(c.timeline->clipAt(1).reframe.isEmpty());
    CHECK(c.timeline->clipAt(0).reframe.count() == 3);
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// A block that runs past the clip's end keeps the keys inside the trim and
// tells the user how many were dropped.
void testReframeKeyPasteTrimNotice(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo || c.timeline->count() < 2)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    if (!paste)
        return;
    const int a = c.timeline->clipAt(0).id;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const qint64 first = c.timeline->clipAt(0).sourceAtLocalMs(1000);
    const qint64 second = c.timeline->clipAt(0).sourceAtLocalMs(2000);
    c.timeline->upsertClipReframeKey(a, first, {0.1f, 0.0f, 0.0f, 1.2});
    c.timeline->upsertClipReframeKey(a, second, {-0.1f, 0.0f, 0.0f, 0.9});
    c.timeline->upsertClipReframeKey(a, c.timeline->clipAt(0).sourceAtLocalMs(3000), {});
    settle(c);
    c.timeline->setClipReframeEase(a, first, keytrack::Ease::Out);
    c.timeline->setClipReframeEase(a, second, keytrack::Ease::In);
    settle(c);
    emit c.timelineWidget->keysCopyRequested(a, QVector<qint64>{first, second});
    CHECK(paste->text() == "Paste keyframes (2)");

    const int b = c.timeline->clipAt(1).id;
    c.timeline->setClipTrimOut(b, 3000);
    settle(c);
    emit c.timelineWidget->clipSelected(b);
    CHECK(seekTo(c, kClipMs + 2500));
    settle(c);
    paste->click();
    const ClipItem *clip = c.timeline->clipById(b);
    CHECK(clip && clip->reframe.keyTimes() == QList<qint64>{2500});
    auto *notice = find<QLabel>(c.w, "editNotice");
    CHECK(notice && notice->text() == "1 keyframe fell past the clip's end and wasn't pasted");
    undo->trigger();
    CHECK(c.timeline->clipAt(1).reframe.isEmpty());
    c.timeline->setClipTrimOut(c.timeline->clipAt(1).id, kClipMs);
    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    c.timeline->clearClipReframe(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Escape);
    settle(c);
}

// M sets a highlight mark at the playhead, on the clip under it, Shift+M
// deletes it (the Edit menu's Add mark / Delete mark), Ctrl+Up / Down reach
// it; each is one undo step.
void testMarkKeys(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    QAction *redo = action(c, "redoAction");
    CHECK(action(c, "addMarkAction") && action(c, "deleteMarkAction"));
    if (!undo || !redo || c.timeline->count() < 2)
        return;
    settle(c);
    const qint64 at = kClipMs + 1000; // clip 2, 1 s in
    CHECK(seekTo(c, at));
    key(c, Qt::Key_M);
    const auto marks = [&] { return c.timeline->clipAt(1).marks; };
    CHECK(marks().size() == 1 && c.timeline->clipAt(0).marks.isEmpty());
    if (marks().size() != 1)
        return;
    const qint64 mark = marks().first();
    CHECK(std::abs(mark - c.timeline->clipAt(1).sourceAtLocalMs(1000)) <= 40);
    key(c, Qt::Key_M); // there already
    CHECK(marks().size() == 1);
    settle(c);
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 0; }));
    key(c, Qt::Key_Down, Qt::ControlModifier);
    const qint64 markAt = kClipMs + c.timeline->clipAt(1).localAtSourceMs(mark);
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == markAt; }));
    key(c, Qt::Key_M, Qt::ShiftModifier);
    CHECK(marks().isEmpty());
    undo->trigger();
    CHECK(marks() == QList<qint64>{mark});
    undo->trigger();
    CHECK(marks().isEmpty());
    redo->trigger();
    CHECK(marks() == QList<qint64>{mark});
    redo->trigger();
    CHECK(marks().isEmpty());
    settle(c);
}

// One frame step onto a cut shows the next clip's first frame, though it
// starts a hair after the cut (its trim-in between two frames) -- not the
// last clip's frame left on screen, which would get the next clip's view.
void testStepOntoCut(const Ctx &c)
{
    EquirectViewportWindow *viewport = c.w->viewport();
    if (c.timeline->count() < 2 || !viewport)
        return;
    const int b = c.timeline->clipAt(1).id;
    c.timeline->setClipTrimIn(b, 10); // its first frame: source 33 ms
    const qint64 cut = c.timeline->clipAt(0).timelineDurationMs();
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::shared_ptr<const render::LensFrame> lens;
    const auto shownGrey = [&](int grey) {
        return waitFor([&] {
            return viewport->TakePendingFrame(width, height, rgba, lens) && !rgba.empty() &&
                   rgba[0] == grey;
        });
    };
    CHECK(seekTo(c, cut));
    CHECK(shownGrey(200));
    key(c, Qt::Key_Left); // a frame back: the first clip's last
    CHECK(waitFor([&] { return c.timelineWidget->playhead() < cut; }));
    CHECK(shownGrey(128));
    key(c, Qt::Key_Right); // and on again
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == cut; }));
    CHECK(shownGrey(200)); // the second clip's first
    settle(c);
    c.timeline->setClipTrimIn(b, 0);
    settle(c);
}

// Split, trim, restore, delete and speed on the video track, each undone.
// (Undo rebuilds the timeline, clip ids included: clips are looked up by
// their place.)
void testVideoEdits(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo)
        return;
    const auto clip = [&c](int index) -> const ClipItem * {
        return index < c.timeline->count() ? &c.timeline->clipAt(index) : nullptr;
    };

    settle(c); // the clip added before is its own undo step
    CHECK(seekTo(c, 1000));
    key(c, Qt::Key_S);
    CHECK(c.timeline->count() == 3);
    CHECK(c.timeline->totalDurationMs() == 2 * kClipMs);
    undo->trigger();
    CHECK(c.timeline->count() == 2);
    // The edit toolbar's scissors do the same.
    settle(c);
    if (auto *split = find<QToolButton>(c.w, "splitButton")) {
        split->click();
        CHECK(c.timeline->count() == 3);
        undo->trigger();
        CHECK(c.timeline->count() == 2);
    }

    settle(c);
    CHECK(seekTo(c, 1000));
    key(c, Qt::Key_BracketLeft); // trim in at the playhead
    CHECK(clip(0) && clip(0)->trimInMs == 1000);
    CHECK(c.timeline->totalDurationMs() == 2 * kClipMs - 1000);
    settle(c);
    CHECK(seekTo(c, 500));
    key(c, Qt::Key_R); // restore the clip under the playhead
    CHECK(clip(0) && clip(0)->trimInMs == 0 && clip(0)->trimOutMs == kClipMs);
    undo->trigger();
    CHECK(clip(0) && clip(0)->trimInMs == 1000);
    undo->trigger();
    CHECK(clip(0) && clip(0)->trimInMs == 0);
    CHECK(c.timeline->totalDurationMs() == 2 * kClipMs);

    // I / O trim too, and so do the toolbar's buttons.
    auto *inButton = find<QToolButton>(c.w, "trimInButton");
    auto *outButton = find<QToolButton>(c.w, "trimOutButton");
    for (const bool byKey : {true, false}) {
        if (!inButton || !outButton)
            break;
        settle(c);
        CHECK(seekTo(c, 3000));
        byKey ? key(c, Qt::Key_O) : outButton->click();
        CHECK(clip(0) && clip(0)->trimInMs == 0 && clip(0)->trimOutMs == 3000);
        settle(c);
        CHECK(seekTo(c, 1000));
        byKey ? key(c, Qt::Key_I) : inButton->click();
        CHECK(clip(0) && clip(0)->trimInMs == 1000 && clip(0)->trimOutMs == 3000);
        CHECK(c.timeline->count() == 2 && c.project->mediaPool()->clips().isEmpty());
        undo->trigger();
        undo->trigger();
        CHECK(clip(0) && clip(0)->trimInMs == 0 && clip(0)->trimOutMs == kClipMs);
    }

    // A clicked clip is the one Delete removes.
    settle(c);
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(1).id);
    key(c, Qt::Key_Delete);
    CHECK(c.timeline->count() == 1 && clip(0)->sourcePath == c.clipA);
    undo->trigger();
    CHECK(c.timeline->count() == 2 && clip(1) && clip(1)->sourcePath == c.clipB);
    key(c, Qt::Key_Escape); // clears the selection

    settle(c);
    emit c.timelineWidget->clipSpeedRequested(c.timeline->clipAt(0).id, 2.0);
    CHECK(c.timeline->totalDurationMs() == kClipMs / 2 + kClipMs);
    undo->trigger();
    CHECK(c.timeline->totalDurationMs() == 2 * kClipMs);
}

// The Colour section edits the clip under the playhead; Copy / Paste grade.
void testColour(const Ctx &c)
{
    auto *exposure = find<QSlider>(c.w, "colourExposure");
    auto *copy = find<QPushButton>(c.w, "colourCopy");
    auto *paste = find<QPushButton>(c.w, "colourPaste");
    QAction *undo = action(c, "undoAction");
    if (!exposure || !copy || !paste || !undo)
        return;
    settle(c);
    CHECK(seekTo(c, 500));
    exposure->setValue(10); // +1.0 EV
    CHECK(std::abs(c.timeline->clipAt(0).color.exposureEv - 1.0f) < 1e-4f);
    copy->click();
    CHECK(paste->isEnabled());
    CHECK(seekTo(c, kClipMs + 500));
    CHECK(waitFor([&] { return exposure->value() == 0; })); // shows the second clip's grade
    settle(c);
    paste->click();
    CHECK(std::abs(c.timeline->clipAt(1).color.exposureEv - 1.0f) < 1e-4f);
    undo->trigger();
    CHECK(c.timeline->clipAt(1).color.exposureEv == 0.0f);
    undo->trigger();
    CHECK(c.timeline->clipAt(0).color.exposureEv == 0.0f);

    // The LUT the app ships for HLG isn't offered for a clip that isn't HLG.
    if (auto *lut = find<QComboBox>(c.w, "colourLut"))
        CHECK(lut->findText(QStringLiteral("HLG to Rec.709")) < 0);
}

// An HLG clip: the Colour section asks for a LUT and offers the one the app
// ships for HLG; picking it gives the clip a copy (or, without a project
// folder, the file itself), listed once.
void testHlgClip(const Ctx &c)
{
    if (auto *sidebar = c.w->findChild<SettingsSidebar *>())
        sidebar->setCurrentIndex(SettingsSidebar::ColourTab); // the LUT's note is looked at
    auto *lut = find<QComboBox>(c.w, "colourLut");
    auto *wanted = find<QLabel>(c.w, "colourLutWanted");
    QAction *undo = action(c, "undoAction");
    const int before = c.timeline->count();
    emit c.timelineWidget->clipFilesDropped({c.hlgMp4}, before);
    CHECK(c.timeline->count() == before + 1);
    if (!lut || !wanted || !undo || c.timeline->count() != before + 1)
        return;
    // By position: undo rebuilds the clips with new ids.
    const auto clipLut = [&] {
        return c.timeline->count() > before
                   ? QFileInfo(c.timeline->clipAt(before).color.lut).fileName()
                   : QStringLiteral("(gone)");
    };
    CHECK(seekTo(c, c.timeline->clipToTimeline(before, 0) + 500));
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(before).id);
    CHECK(waitFor([&] { return wanted->isVisibleTo(c.w); }));
    CHECK(wanted->text().contains(QStringLiteral("HLG")));
    // A packaged build has no source-tree fallback, so until it's installed
    // there's no shipped LUT to offer (package.sh checks the package has it).
    const bool shipped = QFileInfo::exists(QString::fromStdString(core::paths::lutsDir()) +
                                           QStringLiteral("/HLG to Rec.709.cube"));
    if (!shipped)
        std::printf("  (skipped the HLG LUT offer: no shipped LUTs in this build)\n");
    else
        CHECK(waitFor([&] { return lut->findText(QStringLiteral("HLG to Rec.709")) > 0; }));
    const int hlg = lut->findText(QStringLiteral("HLG to Rec.709"));
    if (hlg > 0) {
        settle(c);
        lut->setCurrentIndex(hlg);
        emit lut->activated(hlg);
        CHECK(clipLut() == QStringLiteral("HLG to Rec.709.cube"));
        CHECK(lut->findText(QStringLiteral("HLG to Rec.709")) == lut->currentIndex());
        undo->trigger();
        CHECK(clipLut().isEmpty());
    }
    if (c.timeline->count() > before)
        c.timeline->removeClip(c.timeline->clipAt(before).id);
    settle(c);
}

// Stitching is per clip's file: the panel edits the clip under the playhead,
// playback re-opens that file with it, Apply to all clips copies it.
void testStitching(const Ctx &c)
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using M = stitch::PreviewStitchConfig::Method;
    auto *guard = find<QComboBox>(c.w, "stitchLensGuard");
    auto *method = find<QComboBox>(c.w, "stitchMethod");
    auto *all = find<QPushButton>(c.w, "stitchApplyToAll");
    QAction *undo = action(c, "undoAction");
    if (!guard || !method || !all || !undo)
        return;
    settle(c);
    CHECK(seekTo(c, 500));
    // New clips: the new stitcher.
    CHECK(guard->currentIndex() == int(G::Premium) && method->currentIndex() == int(M::New));
    guard->setCurrentIndex(int(G::None));
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::None);
    CHECK(c.timeline->clipAt(1).sourceStitch.lensGuard == G::Premium); // another file
    CHECK(waitFor([&] { return lastOpenedWith(c.clipA, G::None, M::New); }));
    settle(c);
    CHECK(seekTo(c, kClipMs + 500));
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::Premium); })); // the second clip's
    CHECK(waitFor([&] { return lastOpenedWith(c.clipB, G::Premium, M::New); }));
    method->setCurrentIndex(int(M::FixedSeam));
    CHECK(c.timeline->clipAt(1).sourceStitch.stitchMethod == M::FixedSeam &&
          c.timeline->clipAt(0).sourceStitch.lensGuard == G::None);
    CHECK(waitFor([&] { return lastOpenedWith(c.clipB, G::Premium, M::FixedSeam); }));
    settle(c);
    method->setCurrentIndex(int(M::DepthSeam));
    CHECK(c.timeline->clipAt(1).sourceStitch.stitchMethod == M::DepthSeam);
    CHECK(waitFor([&] { return lastOpenedWith(c.clipB, G::Premium, M::DepthSeam); }));
    settle(c);
    all->click();
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::Premium &&
          c.timeline->clipAt(0).sourceStitch.stitchMethod == M::DepthSeam);
    undo->trigger();
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::None &&
          c.timeline->clipAt(0).sourceStitch.stitchMethod == M::New);
    undo->trigger();
    CHECK(c.timeline->clipAt(1).sourceStitch.stitchMethod == M::FixedSeam);
    undo->trigger();
    CHECK(c.timeline->clipAt(1).sourceStitch.stitchMethod == M::New);
    undo->trigger();
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::Premium);
    CHECK(waitFor([&] {
        return guard->currentIndex() == int(G::Premium) && method->currentIndex() == int(M::New);
    }));
}

// A clip whose file records no lens-guard profiles (a ONE X2 take) comes in
// with None, and the panel shows it greyed out with a line saying why.
// Apply to all clips copies only the stitcher from it, and leaves
// its guard alone when applied from a clip that has profiles.
void testStitchingWithoutGuards(const Ctx &c)
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using M = stitch::PreviewStitchConfig::Method;
    auto *guard = find<QComboBox>(c.w, "stitchLensGuard");
    auto *method = find<QComboBox>(c.w, "stitchMethod");
    auto *section = find<SettingsPanel>(c.w, "stitchingPanel");
    const auto bare = [&] { return section->info().contains(QStringLiteral("no lens-guard")); };
    auto *all = find<QPushButton>(c.w, "stitchApplyToAll");
    QAction *undo = action(c, "undoAction");
    if (!guard || !method || !section || !all || !undo)
        return;
    settle(c);
    const QString dir = QDir(c.dir).filePath(QStringLiteral("x2guards"));
    QDir().mkpath(dir);
    const QString lead = dir + QStringLiteral("/VID_20250816_110155_00_004.insv");
    writeFile(lead);
    writeFile(dir + QStringLiteral("/VID_20250816_110155_10_004.insv"));
    const int n = c.timeline->count();
    CHECK(c.timeline->clipAt(n - 1).sourceStitch.lensGuard == G::Premium); // what it would inherit
    emit c.timelineWidget->clipFilesDropped({lead}, n);
    CHECK(waitFor([&] { return c.timeline->count() == n + 1; }));
    if (c.timeline->count() != n + 1)
        return;
    CHECK(c.timeline->clipAt(n).sourceStitch.lensGuard == G::None);

    // The clip added is selected, and the panels show it.
    CHECK(c.timelineWidget->selectedMainClipIds() == (QVector<int>{c.timeline->clipAt(n).id}));
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::None) && !guard->isEnabled(); }));
    key(c, Qt::Key_Escape); // clears the selection: the panels follow the playhead
    CHECK(c.timelineWidget->selectedMainClipIds().isEmpty());

    // Its panel: None, greyed out, the line shown; an X5 clip's isn't.
    qint64 start = 0;
    for (int i = 0; i < n; ++i)
        start += c.timeline->clipAt(i).timelineDurationMs();
    settle(c);
    CHECK(seekTo(c, start + 500));
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::None) && !guard->isEnabled(); }));
    CHECK(bare());
    CHECK(seekTo(c, 500));
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::Premium) && guard->isEnabled(); }));
    CHECK(!bare());

    // Apply to all from the X5 clip: the take keeps None.
    all->click();
    CHECK(c.timeline->clipAt(n).sourceStitch.lensGuard == G::None);
    // ... and from the take: only its stitcher goes onto the X5 clips.
    settle(c);
    CHECK(seekTo(c, start + 500));
    CHECK(waitFor([&] { return !guard->isEnabled(); }));
    method->setCurrentIndex(int(M::FixedSeam));
    settle(c);
    all->click();
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::Premium &&
          c.timeline->clipAt(0).sourceStitch.stitchMethod == M::FixedSeam);
    undo->trigger();
    undo->trigger();
    undo->trigger();
    CHECK(c.timeline->count() == n);
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::Premium &&
          c.timeline->clipAt(0).sourceStitch.stitchMethod == M::New);
}

// A camera that records no lens-guard profiles, calibrated through a guard
// (Calibrate lenses): the guard can be picked, and stitches with that
// calibration, the only model there is for it.
void testStitchingCalibratedGuard(const Ctx &c)
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    auto *guard = find<QComboBox>(c.w, "stitchLensGuard");
    auto *calibration = find<QComboBox>(c.w, "stitchCalibration");
    auto *section = find<SettingsPanel>(c.w, "stitchingPanel");
    const auto bare = [&] { return section->info().contains(QStringLiteral("no lens-guard")); };
    auto *all = find<QPushButton>(c.w, "stitchApplyToAll");
    QAction *undo = action(c, "undoAction");
    if (!guard || !calibration || !section || !all || !undo)
        return;
    settle(c);

    // A ONE X2 take the camera reader can read: its calibration is what the
    // kept one is found by.
    const QString dir = QDir(c.dir).filePath(QStringLiteral("x2calibrated"));
    QDir().mkpath(dir);
    const QString lead = dir + QStringLiteral("/VID_20250818_110155_00_004.insv");
    const QString second = dir + QStringLiteral("/VID_20250818_110155_10_004.insv");
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    for (const QString &path : {lead, second}) {
        const QString mp4 = path + QStringLiteral(".mp4");
        CHECK(testmedia::writeVideo(mp4.toStdString(), spec));
        CHECK(QFile::rename(mp4, path));
    }
    {
        testtrailer::Bytes meta, crop;
        meta.pbString(1, "IXSE0000000184").pbString(2, "Insta360 ONE X2").pbString(3, "v1.0.92");
        meta.pbVarint(24, 4407);
        crop.pbVarint(1, 3040).pbVarint(2, 3040).pbVarint(3, 2880).pbVarint(4, 2880);
        meta.pbBytes(27, crop.b);
        meta.pbString(54, "2_1.728590_2322.610_2322.410_1528.430_1521.450_0.799_-0.157_178.977_"
                          "0_0_0_0.2279_-0.1489_-0.9684_-0.0019_0.0012_6080_3040_41_"
                          "1.728590_2318.480_2318.720_4554.650_1542.810_-0.848_-0.368_1.421_"
                          "0.0002_-0.0019_-0.0211_0.2436_-0.2279_-0.8443_0.0013_-0.0004_6080_3040_"
                          "41_199680");
        const auto bytes = testtrailer::insvTrailer({{0x101, meta.b}}, false);
        QFile f(lead);
        CHECK(f.open(QIODevice::Append) && f.write(reinterpret_cast<const char *>(bytes.data()),
                                                   qint64(bytes.size())) == qint64(bytes.size()));
    }
    const auto meta = camera::ReadClipMetadata(lead.toStdString());
    CHECK(meta && meta->calibrated && meta->lenses.size() == 2 && !meta->standardGuard);
    if (!meta || meta->lenses.size() != 2)
        return;

    const int n = c.timeline->count();
    emit c.timelineWidget->clipFilesDropped({lead}, n);
    CHECK(waitFor([&] { return c.timeline->count() == n + 1; }));
    if (c.timeline->count() != n + 1)
        return;
    const auto stitched = [&] { return c.timeline->clipAt(n).sourceStitch; };
    // Shows the clip's settings again: another clip's, then its own.
    const auto reshow = [&] {
        settle(c);
        key(c, Qt::Key_Escape);
        CHECK(seekTo(c, 500));
        CHECK(waitFor([&] { return guard->currentIndex() == int(G::Premium); }));
        qint64 start = 0;
        for (int i = 0; i < n; ++i)
            start += c.timeline->clipAt(i).timelineDurationMs();
        CHECK(seekTo(c, start + 500));
        CHECK(waitFor([&] { return guard->currentIndex() != int(G::Premium); }));
    };
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::None) && !guard->isEnabled(); }));

    stitch::LensCalibration cal;
    cal.serial = meta->serial;
    cal.lensGuard = int(G::Standard);
    cal.created = "2026-12-30T10:00:00Z";
    for (int i = 0; i < 2; ++i) {
        cal.fileLenses[i] = cal.lenses[i] = meta->lenses[i].calibration;
        cal.lenses[i].fx += 20;
    }
    CHECK(lenscal::Save(cal));

    // Offered now, without changing the clip; the other guard still isn't.
    reshow();
    CHECK(guard->isEnabled() && !bare() && guard->currentIndex() == int(G::None));
    auto *model = qobject_cast<QStandardItemModel *>(guard->model());
    CHECK(model && model->item(int(G::Standard))->isEnabled() &&
          !model->item(int(G::Premium))->isEnabled());
    CHECK(!stitched().lensCalibration && stitched().lensGuard == G::None);
    CHECK(calibration->count() == 1);

    // Picked: with its calibration, and no file model to go back to.
    guard->setCurrentIndex(int(G::Standard));
    CHECK(stitched().lensGuard == G::Standard && stitched().lensCalibration == cal);
    CHECK(waitFor([&] {
        std::lock_guard<std::mutex> lock(g_openedMutex);
        const auto it = g_openedWith.find(lead.toStdString());
        return it != g_openedWith.end() && it->second.lensCalibration == cal;
    }));
    CHECK(guard->currentIndex() == int(G::Standard));
    CHECK(calibration->count() == 1 && !calibration->isEnabled());

    // Without the app's copy (the project on another computer), the clip's
    // own keeps the choice.
    QDir(lenscal::StoreDir()).removeRecursively();
    reshow();
    CHECK(guard->isEnabled() && guard->currentIndex() == int(G::Standard));
    CHECK(lenscal::Save(cal));

    // Apply to all: from an X5 clip with Standard guards onto this one, bare
    // again, brings the calibration too.
    settle(c);
    guard->setCurrentIndex(int(G::None));
    CHECK(stitched().lensGuard == G::None && !stitched().lensCalibration);
    settle(c);
    key(c, Qt::Key_Escape);
    CHECK(seekTo(c, 500));
    CHECK(waitFor([&] { return guard->currentIndex() == int(G::Premium); }));
    guard->setCurrentIndex(int(G::Standard));
    settle(c);
    all->click();
    CHECK(stitched().lensGuard == G::Standard && stitched().lensCalibration == cal);

    for (int i = 0; i < 20 && c.timeline->count() > n; ++i)
        undo->trigger();
    CHECK(c.timeline->count() == n);
    CHECK(c.timeline->clipAt(0).sourceStitch.lensGuard == G::Premium);
    QDir(lenscal::StoreDir()).removeRecursively();
    settle(c);
}

// A file previewed before its facts are read stitches with the lens guard
// its own profiles allow, not with every one open: a ONE X2 take, which
// records none, previews with None though the clip it would follow on the
// timeline has Premium.
void testPreviewLensGuard(const Ctx &c)
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    if (!panel || c.timeline->count() < 1)
        return;
    const QString dir = QDir(c.dir).filePath(QStringLiteral("x2preview"));
    QDir().mkpath(dir);
    const QString lead = dir + QStringLiteral("/VID_20250817_090000_00_007.insv");
    writeFile(lead);
    writeFile(dir + QStringLiteral("/VID_20250817_090000_10_007.insv"));
    CHECK(c.timeline->clipAt(c.timeline->count() - 1).sourceStitch.lensGuard == G::Premium);
    emit panel->filesDropped({lead});
    CHECK(waitFor([&] { return c.project->mediaPool()->contains(lead); }));
    emit panel->previewRequested(lead);
    CHECK(waitFor([&] { return wasOpened(lead); }));
    {
        std::lock_guard<std::mutex> lock(g_openedMutex);
        const auto it = g_openedWith.find(lead.toStdString());
        CHECK(it != g_openedWith.end() && it->second.lensGuard == G::None);
    }
    emit panel->previewRequested(lead); // pause
    key(c, Qt::Key_Escape);             // the timeline again
    settle(c);
}

// The Stitching section edits the file previewed from the Media tab: its own
// settings (MediaItem::stitch), not the timeline clip's. The preview stays
// and opens again with them; an undo of that is the pool's alone and keeps
// it. Apply to all reaches the timeline's files from there too.
void testPreviewStitching(const Ctx &c)
{
    using M = stitch::PreviewStitchConfig::Method;
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *row = find<QWidget>(c.w, "playerSourceRow");
    auto *guard = find<QComboBox>(c.w, "stitchLensGuard");
    auto *method = find<QComboBox>(c.w, "stitchMethod");
    auto *all = find<QPushButton>(c.w, "stitchApplyToAll");
    QAction *undo = action(c, "undoAction");
    if (!panel || !row || !guard || !method || !all || !undo || c.timeline->count() < 2)
        return;
    const QString clipD = QDir(c.dir).filePath(QStringLiteral("VID_20260101_140000_00_004.insv"));
    writeFile(clipD);
    emit panel->filesDropped({clipD});
    MediaPool *pool = c.project->mediaPool();
    CHECK(waitFor([&] { return pool->contains(clipD); }));
    settle(c);
    const SourceStitch timelineA = c.timeline->clipAt(0).sourceStitch;
    CHECK(seekTo(c, 500));
    CHECK(waitFor([&] { return method->currentIndex() == int(timelineA.stitchMethod); }));

    // Its own settings: its camera's, until it's edited.
    emit panel->previewRequested(clipD);
    CHECK(waitFor([&] { return wasOpened(clipD); }));
    emit panel->previewRequested(clipD); // pause
    CHECK(!pool->item(clipD)->stitch);
    CHECK(waitFor([&] {
        return guard->currentIndex() == int(c.project->fileStitch(clipD).lensGuard) &&
               method->currentIndex() == int(M::New);
    }));
    settle(c);
    method->setCurrentIndex(int(M::FixedSeam));
    CHECK(pool->item(clipD)->stitch && pool->item(clipD)->stitch->stitchMethod == M::FixedSeam);
    CHECK(c.timeline->clipAt(0).sourceStitch == timelineA); // not the timeline's clip
    CHECK(row->isVisibleTo(c.w));                           // still previewed
    CHECK(waitFor([&] {
        return lastOpenedWith(clipD, c.project->fileStitch(clipD).lensGuard, M::FixedSeam);
    }));
    settle(c);
    undo->trigger();
    CHECK(!pool->item(clipD)->stitch && row->isVisibleTo(c.w));
    CHECK(waitFor([&] { return method->currentIndex() == int(M::New); }));

    // Apply to all, from the file previewed: onto the timeline's files.
    settle(c);
    method->setCurrentIndex(int(M::DepthSeam));
    settle(c);
    all->click();
    CHECK(c.timeline->clipAt(0).sourceStitch.stitchMethod == M::DepthSeam &&
          c.timeline->clipAt(1).sourceStitch.stitchMethod == M::DepthSeam);
    undo->trigger();
    CHECK(c.timeline->clipAt(0).sourceStitch == timelineA);
    undo->trigger();
    CHECK(!pool->item(clipD)->stitch);

    // Back on the timeline, the section is its clip's file's again.
    key(c, Qt::Key_Escape);
    CHECK(!row->isVisibleTo(c.w));
    CHECK(waitFor([&] {
        return guard->currentIndex() == int(timelineA.lensGuard) &&
               method->currentIndex() == int(timelineA.stitchMethod);
    }));
    settle(c);
}

// A 360 file previewed from the Media tab has its own stabilization and
// colour (MediaItem::settings): the Colour and Stabilization sections edit
// them, not the timeline's clip; the picture shows its grade; an undo keeps
// the preview; and the file put on the timeline starts with a copy.
void testPreviewSettings(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *row = find<QWidget>(c.w, "playerSourceRow");
    auto *exposure = find<QSlider>(c.w, "colourExposure");
    auto *mode = find<QComboBox>(c.w, "stabilizationMode");
    QAction *undo = action(c, "undoAction");
    QAction *redo = action(c, "redoAction");
    if (!panel || !row || !exposure || !mode || !undo || !redo || c.timeline->count() < 1)
        return;
    const QString clipE = QDir(c.dir).filePath(QStringLiteral("VID_20260101_150000_00_005.insv"));
    writeFile(clipE);
    emit panel->filesDropped({clipE});
    MediaPool *pool = c.project->mediaPool();
    CHECK(waitFor([&] { return pool->contains(clipE); }));
    settle(c);
    CHECK(seekTo(c, 500));
    const ClipItem timelineA = c.timeline->clipAt(0);
    // The grade the frames presented bring (taken as the renderer would).
    EquirectViewportWindow *viewport = c.w->viewport();
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::shared_ptr<const render::LensFrame> lens;
    const auto showsGrade = [&](const ColorGrade &g) {
        return waitFor([&] {
            viewport->TakePendingFrame(width, height, rgba, lens);
            return viewport->CurrentColorGrade().adjust == g.packed();
        });
    };

    // None of its own yet: the sections show what a new clip would get.
    emit panel->previewRequested(clipE);
    CHECK(waitFor([&] { return wasOpened(clipE); }));
    emit panel->previewRequested(clipE); // pause
    CHECK(!pool->item(clipE)->settings);
    CHECK(waitFor([&] { return exposure->value() == 0; }));
    CHECK(showsGrade(ColorGrade{}));

    // An edit is the file's, and the picture shows it at once, paused (no
    // new frame comes); the timeline's clip is left alone.
    settle(c);
    viewport->TakePendingFrame(width, height, rgba, lens); // on screen by now
    exposure->setValue(10);                                // +1.0 EV
    const MediaItem *item = pool->item(clipE);
    CHECK(item && item->settings && std::abs(item->settings->color.exposureEv - 1.0f) < 1e-4f);
    CHECK(c.timeline->clipAt(0).color == timelineA.color);
    CHECK(row->isVisibleTo(c.w)); // still previewed
    CHECK(showsGrade(pool->item(clipE)->settings->color));
    // A frame the playback thread read the grades for before the edit and
    // hands over only now: its old grade doesn't come back (paused, no frame
    // would correct it).
    {
        EquirectViewportWindow::FrameView late;
        late.hasGrade = true;
        late.grade = ColorGrade{}.render();
        late.gradeVersion = 0; // read before any change
        viewport->SetFrame(1, 1, std::vector<uint8_t>(4, 0), nullptr, {}, late);
        CHECK(viewport->TakePendingFrame(width, height, rgba, lens)); // that one
        CHECK(viewport->CurrentColorGrade().adjust == pool->item(clipE)->settings->color.packed());
    }
    settle(c);
    mode->setCurrentIndex(mode->findData(int(StabilizationPanel::Mode::HorizonLock)));
    item = pool->item(clipE);
    CHECK(item->settings->stabilization.mode == orbiscore::StabMode::HorizonLock);
    CHECK(std::abs(item->settings->color.exposureEv - 1.0f) < 1e-4f); // kept
    CHECK(c.timeline->clipAt(0).stabilization == timelineA.stabilization);

    // Undone, still previewed: back to none of its own.
    settle(c);
    undo->trigger();
    CHECK(pool->item(clipE)->settings &&
          pool->item(clipE)->settings->stabilization.mode != orbiscore::StabMode::HorizonLock);
    undo->trigger();
    CHECK(!pool->item(clipE)->settings && row->isVisibleTo(c.w));
    CHECK(waitFor([&] { return exposure->value() == 0; }));
    CHECK(showsGrade(ColorGrade{}));
    redo->trigger();
    redo->trigger();
    CHECK(pool->item(clipE)->settings &&
          pool->item(clipE)->settings->stabilization.mode == orbiscore::StabMode::HorizonLock);
    CHECK(waitFor([&] { return exposure->value() == 10; }));

    // Back on the timeline, the sections are its clip's again.
    key(c, Qt::Key_Escape);
    CHECK(!row->isVisibleTo(c.w));
    const long timelineEv = std::lround(timelineA.color.exposureEv * 10.0f);
    CHECK(waitFor([&] { return exposure->value() == timelineEv; }));

    // A flat video has none of its own: previewed, the section stays the
    // timeline clip's, showing its grade, and an edit keeps the rest of it.
    emit panel->filesDropped({c.mp4});
    CHECK(waitFor([&] { return pool->contains(c.mp4); }));
    settle(c);
    ColorGrade graded = timelineA.color;
    graded.contrast = 20.0f;
    c.timeline->setClipColor(c.timeline->clipAt(0).id, graded); // an undo gave it a new id
    settle(c);
    auto *contrast = find<QSlider>(c.w, "colourContrast");
    emit panel->previewRequested(c.mp4);
    CHECK(waitFor([&] { return row->isVisibleTo(c.w); }));
    emit panel->previewRequested(c.mp4); // pause
    CHECK(contrast && contrast->value() == 20 && exposure->value() == timelineEv);
    // I / O leave the timeline's clip, which isn't the one shown, alone.
    if (auto *notice = find<QLabel>(c.w, "editNotice")) {
        const ClipItem unseen = c.timeline->clipAt(0);
        for (const auto k : {Qt::Key_I, Qt::Key_O}) {
            notice->clear();
            key(c, k);
            CHECK(notice->text().contains(QLatin1String("back to the timeline")));
            CHECK(row->isVisibleTo(c.w));
            CHECK(c.timeline->clipAt(0) == unseen);
        }
    }
    exposure->setValue(timelineEv + 5);
    CHECK(c.timeline->clipAt(0).color.contrast == 20.0f);
    key(c, Qt::Key_Escape);
    CHECK(!row->isVisibleTo(c.w));
    settle(c);
    undo->trigger();
    undo->trigger();
    CHECK(c.timeline->clipAt(0).color == timelineA.color);

    // Put on the timeline, it starts with a copy of them.
    const int before = c.timeline->count();
    emit panel->addToTimelineRequested({clipE});
    CHECK(c.timeline->count() == before + 1);
    if (c.timeline->count() == before + 1) {
        const ClipItem &added = c.timeline->clipAt(before);
        CHECK(added.sourcePath == clipE);
        CHECK(added.stabilization == pool->item(clipE)->settings->stabilization);
        CHECK(added.color == pool->item(clipE)->settings->color);
        settle(c);
        undo->trigger();
        CHECK(c.timeline->count() == before);
    }
    settle(c);
}

// The file name a screenshot of what's shown is suggested under, without
// taking it; empty when there's none to take.
QString screenshotName(const Ctx &c)
{
    QAction *shot = action(c, "screenshotAction");
    if (!shot || !shot->isEnabled())
        return {};
    QString name;
    whenDialog([&name](QWidget *w) {
        if (auto *dialog = qobject_cast<QFileDialog *>(w))
            if (auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
                name = QFileInfo(edit->text()).fileName();
        w->close();
    });
    shot->trigger();
    return name;
}

// Clip mode: clips cut from a 360 video previewed (I / O), shown on the strip
// in the timeline's place. The one selected plays by itself, from 0 to its
// out, and is what the keys and the sidebar edit -- kept in the media pool,
// with an undo that takes the panel and the picture back too -- while the
// timeline's clips stay as they are. It looks the same as its copy on the
// timeline, at a keyframe and between two.
void testClipMode(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *strip = find<ClipModeWidget>(c.w, "clipModeWidget");
    auto *time = find<QToolButton>(c.w, "playerTime");
    auto *exposure = find<QSlider>(c.w, "colourExposure");
    auto *mode = find<QComboBox>(c.w, "stabilizationMode");
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    auto *notice = find<QLabel>(c.w, "editNotice");
    QAction *undo = action(c, "undoAction");
    QAction *redo = action(c, "redoAction");
    if (!panel || !strip || !time || !exposure || !mode || !sidebar || !notice || !undo || !redo)
        return;
    const QString video = QDir(c.dir).filePath(QStringLiteral("VID_20260101_160000_00_006.insv"));
    writeFile(video);
    emit panel->filesDropped({video});
    MediaPool *pool = c.project->mediaPool();
    CHECK(waitFor([&] { return pool->contains(video); }));
    CHECK(seekTo(c, 500));
    settle(c);
    const ClipItem timelineA = c.timeline->clipAt(0);
    const int timelineClips = c.timeline->count();
    const auto untouched = [&] {
        if (c.timeline->count() != timelineClips)
            return false;
        ClipItem now = c.timeline->clipAt(0);
        now.id = timelineA.id; // an undo gives it another
        return now == timelineA;
    };
    const auto shows = [&](qint64 ms, qint64 durationMs) {
        return waitFor([&] {
            return time->text() == PlayerBar::formatTime(ms, kFps) + QStringLiteral(" / ") +
                                       PlayerBar::formatTime(durationMs, kFps);
        });
    };
    EquirectViewportWindow *viewport = c.w->viewport();
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::shared_ptr<const render::LensFrame> lens;
    const auto showsGrade = [&](float ev) {
        return waitFor([&] {
            viewport->TakePendingFrame(width, height, rgba, lens);
            return std::abs(viewport->CurrentColorGrade().adjust[0] - ev) < 1e-4f;
        });
    };
    const auto tabOn = [&](const char *name) {
        auto *b = find<QToolButton>(sidebar, name);
        return b && b->isEnabled();
    };

    // The video: the strip in the timeline's place, a clip's sections off.
    CHECK(strip->isHidden() && tabOn("overlaySettingsTab"));
    emit panel->previewRequested(video);
    CHECK(waitFor([&] { return wasOpened(video); }));
    emit panel->previewRequested(video); // pause
    CHECK(!strip->isHidden() && c.timelineWidget->isHidden());
    CHECK(!tabOn("overlaySettingsTab") && !tabOn("titleSettingsTab") &&
          !tabOn("transitionSettingsTab") && tabOn("audioSettingsTab"));
    CHECK(!viewport->BoxSelectMode());
    key(c, Qt::Key_S);
    CHECK(notice->text().contains(QLatin1String("aren't split")) && untouched());
    key(c, Qt::Key_O);
    CHECK(notice->text().contains(QLatin1String("O ends the selected clip")));
    for (const auto k : {Qt::Key_BracketLeft, Qt::Key_BracketRight, Qt::Key_R}) {
        notice->clear();
        key(c, k);
        CHECK(notice->text().contains(QLatin1String("Only a clip is trimmed")) && untouched());
    }

    // The toolbar's in / out buttons do what I / O do.
    auto *inButton = find<QToolButton>(c.w, "trimInButton");
    auto *outButton = find<QToolButton>(c.w, "trimOutButton");
    if (!inButton || !outButton)
        return;
    outButton->click();
    CHECK(notice->text().contains(QLatin1String("O ends the selected clip")));
    emit strip->seekRequested(1000);
    CHECK(shows(1000, kClipMs));
    settle(c);
    inButton->click();
    CHECK(pool->clips().size() == 1);
    if (pool->clips().size() != 1)
        return;
    const int byButton = pool->clips()[0].id;
    CHECK(strip->selected() == byButton && shows(0, kClipMs - 1000));
    settle(c);
    emit strip->seekRequested(3000);
    CHECK(shows(2000, kClipMs - 1000));
    outButton->click();
    CHECK(shows(2000, 2000));
    if (const MediaClip *m = pool->clip(byButton))
        CHECK(m->clip.trimInMs == 1000 && m->clip.trimOutMs == 3000);
    CHECK(untouched());
    settle(c);
    pool->removeClip(byButton);
    CHECK(pool->clips().isEmpty() && strip->selected() == 0 && !strip->isHidden());
    settle(c);

    // I: a clip from the playhead to the end, selected, shown from 0. No
    // keyframe, and not a trace on the timeline.
    emit strip->seekRequested(1000);
    CHECK(shows(1000, kClipMs));
    settle(c);
    key(c, Qt::Key_I);
    CHECK(pool->clips().size() == 1);
    if (pool->clips().size() != 1)
        return;
    const int id = pool->clips()[0].id;
    const auto kept = [&]() -> const ClipItem & {
        static const ClipItem none;
        const MediaClip *m = pool->clip(id);
        return m ? m->clip : none;
    };
    CHECK(strip->selected() == id && kept().trimInMs == 1000 && kept().trimOutMs == kClipMs);
    CHECK(kept().reframe.isEmpty() && shows(0, kClipMs - 1000));
    settle(c);

    QAction *exportIt = action(c, "exportAction");
    CHECK(exportIt && exportIt->isEnabled() &&
          exportIt->text().contains(QLatin1String("selected clip")));
    // A screenshot is named after the clip, with its own time.
    emit strip->seekRequested(1500);
    CHECK(shows(500, kClipMs - 1000));
    CHECK(screenshotName(c) == "video 1_00m00s500.png");

    // O ends it at the playhead, which stays there.
    emit strip->seekRequested(3000);
    CHECK(shows(2000, kClipMs - 1000));
    key(c, Qt::Key_O);
    CHECK(kept().trimOutMs == 3000 && shows(2000, 2000));
    key(c, Qt::Key_Home);
    CHECK(shows(0, 2000));
    key(c, Qt::Key_End);
    CHECK(shows(2000, 2000));
    settle(c);

    // Played, it stops at its out.
    key(c, Qt::Key_Home);
    CHECK(shows(0, 2000));
    key(c, Qt::Key_Space);
    CHECK(waitFor([&] { return time->text().startsWith(PlayerBar::formatTime(2000, kFps)); }));
    QTest::qWait(200);
    CHECK(shows(2000, 2000));

    // O while playing: the clip ends there, and the video is selected again
    // and plays on past it, with the view it had; I starts the next clip. O
    // is one undo.
    {
        const auto position = [&] { return strip->position(); };
        key(c, Qt::Key_Escape);
        CHECK(strip->selected() == 0);
        emit strip->seekRequested(500);
        CHECK(shows(500, kClipMs));
        settle(c);
        viewport->SetPose({0.7f, 0.1f, 0.0f, 1.2f});
        key(c, Qt::Key_Space);
        CHECK(waitFor([&] { return position() > 600; }));
        key(c, Qt::Key_I);
        const int first = strip->selected();
        CHECK(first > 0 && first != id);
        const qint64 in = position();
        CHECK(waitFor([&] { return position() > in + 400; }));
        settle(c);
        const qint64 at = position();
        key(c, Qt::Key_O);
        const MediaClip *cut = pool->clip(first);
        CHECK(cut && std::abs(cut->clip.trimOutMs - at) <= 100);
        CHECK(strip->selected() == 0 && !strip->isHidden());
        const qint64 end = cut ? cut->clip.trimOutMs : 0;
        CHECK(waitFor([&] { return position() > end + 300; })); // plays on
        CHECK(std::abs(viewport->Pose().yaw - 0.7f) < 1e-4f);
        key(c, Qt::Key_I);
        const int second = strip->selected();
        CHECK(second > 0 && second != first);
        key(c, Qt::Key_Space); // pause
        settle(c);
        pool->removeClip(second);
        settle(c);
        undo->trigger();
        undo->trigger(); // the second clip's removal and its start
        CHECK(!pool->clip(second) && pool->clip(first) && pool->clip(first)->clip.trimOutMs == end);
        undo->trigger(); // O
        CHECK(pool->clip(first) && pool->clip(first)->clip.trimOutMs == kClipMs);
        pool->removeClip(first);
        settle(c);
        emit panel->clipOpenRequested(id);
        CHECK(strip->selected() == id);
        settle(c);
    }

    // K sets its keyframes, the sidebar its colour and stabilization.
    emit strip->seekRequested(1500);
    CHECK(shows(500, 2000));
    viewport->SetPose({0.4f, 0.1f, 0.0f, 1.3f});
    key(c, Qt::Key_K);
    emit strip->seekRequested(2500);
    CHECK(shows(1500, 2000));
    viewport->SetPose({1.2f, -0.2f, 0.0f, 1.0f});
    key(c, Qt::Key_K);
    CHECK(kept().reframe.keyTimes() == (QList<qint64>{1500, 2500}));
    settle(c);
    exposure->setValue(10); // +1.0 EV
    CHECK(std::abs(kept().color.exposureEv - 1.0f) < 1e-4f && showsGrade(1.0f));
    settle(c);
    mode->setCurrentIndex(mode->findData(int(StabilizationPanel::Mode::HorizonLock)));
    CHECK(kept().stabilization.mode == orbiscore::StabMode::HorizonLock);
    settle(c);
    CHECK(untouched() && !pool->item(video)->settings); // nor the video's own

    // Undone: still selected, the panel and the picture as before.
    undo->trigger();
    CHECK(strip->selected() == id && !strip->isHidden());
    CHECK(kept().stabilization.mode != orbiscore::StabMode::HorizonLock);
    CHECK(waitFor(
        [&] { return mode->currentData().toInt() != int(StabilizationPanel::Mode::HorizonLock); }));
    undo->trigger();
    CHECK(strip->selected() == id && kept().color.exposureEv == 0.0f);
    CHECK(exposure->value() == 0 && showsGrade(0.0f) && shows(1500, 2000));
    redo->trigger();
    CHECK(exposure->value() == 10 && showsGrade(1.0f));

    // An edge dragged out of the clip shows the frames there, and trims once.
    const int64_t out = kept().trimOutMs;
    emit strip->edgeDragged(id, 3500);
    CHECK(waitFor([&] { return strip->isVisibleTo(c.w); }) && kept().trimOutMs == out);
    emit strip->edgeReleased(id, false, 3500);
    CHECK(kept().trimOutMs == 3500 && shows(2500, 2500));
    settle(c);
    undo->trigger();
    CHECK(kept().trimOutMs == out && shows(2000, 2000));
    settle(c);

    // The same frames of it here and of its copy on the timeline.
    struct Look {
        view::Pose pose;
        pane::Split split;
        color::Grade grade;
    };
    const auto look = [&] {
        settle(c);
        QTest::qWait(100);
        viewport->TakePendingFrame(width, height, rgba, lens);
        return Look{viewport->Pose(), viewport->Split(), viewport->CurrentColorGrade()};
    };
    std::vector<Look> here;
    for (const qint64 ms : {500, 1000}) { // a keyframe, between two
        emit strip->seekRequested(1000 + ms);
        CHECK(shows(ms, 2000));
        here.push_back(look());
    }
    CHECK(std::abs(here[0].pose.yaw - 0.4f) < 1e-4f && here[1].pose.yaw > 0.5f);
    QMenu *menu = nullptr;
    QTimer::singleShot(0, c.w, [&] {
        menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *a : menu->actions())
            if (a->text().contains(QLatin1String("Add to timeline")))
                a->trigger();
        menu->close();
    });
    emit strip->menuRequested(id, c.w->mapToGlobal(QPoint(10, 10)));
    CHECK(menu && c.timeline->count() == timelineClips + 1);
    CHECK(!strip->isHidden() && strip->selected() == id); // still cutting
    const int last = c.timeline->count() - 1;
    CHECK(c.timeline->clipAt(last).reframe == kept().reframe);
    settle(c);
    // Its keyframes swept in the strip's lane: G groups them, the Group
    // fields come up, K keys the group's offset; copied and pasted at the
    // playhead; Shift+G ungroups them. Delete takes the keys, not the clip.
    // All of it one undo each, the clip's copy untouched.
    {
        auto *groupFields = find<QWidget>(c.w, "reframeGroupZoom");
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
        const auto sweepAll = [&] {
            const int y = strip->keyLaneRect().center().y();
            const QPoint from(strip->xAt(1100), y), to(strip->xAt(2900), y);
            QTest::mousePress(strip, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 4; ++i)
                QTest::mouseMove(strip, from + (to - from) * i / 4);
            QTest::mouseRelease(strip, Qt::LeftButton, {}, to);
        };
        sweepAll();
        CHECK(strip->keySelection().keys == (QVector<qint64>{1500, 2500}));
        key(c, Qt::Key_G);
        const QList<int> groups = kept().reframe.groupIds();
        CHECK(groups.size() == 1 && strip->selectedKeyGroup() == groups.value(0));
        CHECK(groupFields && groupFields->isVisibleTo(c.w));
        settle(c);
        emit strip->seekRequested(2000);
        CHECK(shows(1000, 2000));
        key(c, Qt::Key_Escape); // the keys first, then the clip
        CHECK(!strip->keySelection().any() && strip->selected() == id);
        CHECK(groupFields && !groupFields->isVisibleTo(c.w));
        sweepAll();
        settle(c);
        view::Pose turned = viewport->Pose();
        turned.yaw += 0.3f;
        viewport->SetPose(turned);
        key(c, Qt::Key_K);
        CHECK(kept().reframe.keyTimes() == (QList<qint64>{1500, 2500})); // no view key
        CHECK(kept().reframe.groupOffsetKeys(groups.value(0)).size() == 2);
        settle(c);
        undo->trigger();
        CHECK(kept().reframe.groupOffsetKeys(groups.value(0)).size() == 1);
        sweepAll();
        CHECK(strip->selectedKeyGroup() == groups.value(0));
        key(c, Qt::Key_G, Qt::ShiftModifier);
        CHECK(kept().reframe.groupIds().isEmpty() && kept().reframe.count() == 2);
        settle(c);
        sweepAll();
        const auto pick = [&](const char *name) {
            QTimer::singleShot(0, c.w, [name, w = c.w] {
                auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                auto *a = m ? m->findChild<QAction *>(QLatin1String(name)) : nullptr;
                CHECK(a && a->isEnabled());
                if (a)
                    a->trigger();
                if (m)
                    m->close();
            });
            emit strip->menuRequested(id, c.w->mapToGlobal(QPoint(10, 10)));
            settle(c);
        };
        pick("keysCopyAction");
        emit strip->seekRequested(1700);
        CHECK(shows(700, 2000));
        pick("keysPasteAction");
        CHECK(kept().reframe.keyTimes() == (QList<qint64>{1500, 1700, 2500, 2700}));
        undo->trigger();
        CHECK(kept().reframe.count() == 2);
        sweepAll();
        key(c, Qt::Key_Delete);
        CHECK(kept().reframe.isEmpty() && strip->selected() == id);
        settle(c);
        undo->trigger();
        CHECK(kept().reframe.keyTimes() == (QList<qint64>{1500, 2500}));
        undo->trigger(); // the ungrouping
        CHECK(kept().reframe.groupIds() == groups);
        undo->trigger(); // G
        CHECK(kept().reframe.groupIds().isEmpty());
        CHECK(c.timeline->clipAt(last).reframe == kept().reframe);
    }
    // Its copy is called after it, renamed too, and takes its settings from
    // it again: from its menu here, staying in clip mode, or from its own on
    // the timeline, which also goes to it.
    {
        const auto copy = [&]() -> const ClipItem & { return c.timeline->clipAt(last); };
        const auto updateItem = [&](bool trigger) {
            bool on = false;
            QTimer::singleShot(0, c.w, [&, w = c.w] {
                auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                auto *a = m ? m->findChild<QAction *>("mediaClipUpdateAction") : nullptr;
                CHECK(a);
                on = a && a->isEnabled();
                if (on && trigger)
                    a->trigger();
                if (m)
                    m->close();
            });
            emit strip->menuRequested(id, c.w->mapToGlobal(QPoint(10, 10)));
            settle(c);
            return on;
        };
        CHECK(copy().name == "video 1" && copy().mediaClipId == id);
        CHECK(!updateItem(false)); // the same still
        pool->renameClip(id, "bridge");
        CHECK(copy().name == "bridge" && !strip->isHidden() && strip->selected() == id);
        settle(c);
        undo->trigger();
        CHECK(copy().name == "video 1" && !strip->isHidden() && strip->selected() == id);
        exposure->setValue(-10);
        CHECK(kept().color.exposureEv == -1.0f && copy().color.exposureEv == 1.0f);
        settle(c);
        const int copyId = copy().id;
        CHECK(updateItem(true));
        CHECK(copy().color.exposureEv == -1.0f && copy().id == copyId);
        CHECK(!strip->isHidden() && strip->selected() == id && !updateItem(false));
        CHECK(notice->text().contains(QLatin1String("Updated video 1")));
        settle(c);
        // Undone, the timeline shows what changed, as for any edit of it.
        undo->trigger();
        CHECK(strip->isHidden() && copy().color.exposureEv == 1.0f);
        CHECK(kept().color.exposureEv == -1.0f);
        settle(c);
        emit c.timelineWidget->clipUpdateRequested(copy().id);
        CHECK(copy().color.exposureEv == -1.0f && strip->isHidden());
        settle(c);
        undo->trigger();
        settle(c);
        emit c.timelineWidget->clipModeRequested(copy().id, 2000);
        CHECK(!strip->isHidden() && strip->selected() == id && shows(1000, 2000));
        undo->trigger(); // the exposure here
        CHECK(kept().color.exposureEv == 1.0f && strip->selected() == id);
        settle(c);
    }
    // Its speed, from its menu: it plays that much shorter, the strip stays
    // in the video's time and the playhead on its frame. The copy keeps its
    // own. Of a clip not selected too.
    const auto pickSpeed = [&](double speed) {
        QTimer::singleShot(0, c.w, [&] {
            auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            auto *speeds = m ? m->findChild<QMenu *>(QStringLiteral("clipSpeedMenu")) : nullptr;
            CHECK(speeds);
            for (QAction *a : speeds ? speeds->actions() : QList<QAction *>())
                if (a->data().toDouble() == speed)
                    a->trigger();
            if (m)
                m->close();
        });
        emit strip->menuRequested(id, c.w->mapToGlobal(QPoint(10, 10)));
        settle(c);
    };
    emit strip->seekRequested(2000);
    CHECK(shows(1000, 2000));
    pickSpeed(2.0);
    CHECK(kept().speed == 2.0 && c.timeline->clipAt(last).speed == 1.0);
    CHECK(shows(500, 1000) && strip->position() == 2000);
    CHECK(kept().trimInMs == 1000 && kept().trimOutMs == 3000);
    undo->trigger();
    CHECK(kept().speed == 1.0 && shows(1000, 2000));
    emit strip->seekRequested(3000);
    CHECK(shows(2000, 2000));
    key(c, Qt::Key_Escape);
    CHECK(strip->selected() == 0 && !strip->isHidden() && shows(3000, kClipMs));
    pickSpeed(4.0);
    CHECK(strip->selected() == 0 && kept().speed == 4.0);
    undo->trigger();
    CHECK(kept().speed == 1.0 && strip->selected() == 0);
    CHECK(exposure->value() == 0); // the video's own again
    CHECK(exportIt && !exportIt->text().contains(QLatin1String("selected clip")));
    key(c, Qt::Key_Escape);
    CHECK(strip->isHidden() && !c.timelineWidget->isHidden() && tabOn("overlaySettingsTab"));
    for (size_t i = 0; i < here.size(); ++i) {
        CHECK(seekTo(c, c.timeline->clipToTimeline(last, i ? 1000 : 500)));
        const Look there = look();
        CHECK(std::abs(there.pose.yaw - here[i].pose.yaw) < 1e-4f &&
              std::abs(there.pose.pitch - here[i].pose.pitch) < 1e-4f &&
              std::abs(there.pose.fov - here[i].pose.fov) < 1e-4f);
        CHECK(there.split == here[i].split && there.grade == here[i].grade);
    }
    c.timeline->removeClip(c.timeline->clipAt(last).id);
    CHECK(untouched());
    settle(c);

    // Clicked in the Media tab it opens in its video; dropped on the timeline
    // a copy goes where it was dropped, selected.
    CHECK(seekTo(c, 0)); // in the clip it's dropped before
    settle(c);
    emit c.timelineWidget->mediaClipsDropped({id}, 0);
    CHECK(c.timeline->count() == timelineClips + 1);
    CHECK(c.timeline->clipAt(0).reframe == kept().reframe);
    settle(c);
    QTest::qWait(200); // the playhead has gone into it, and it stays selected
    CHECK(c.timelineWidget->selectedMainClipIds() == QVector<int>{c.timeline->clipAt(0).id});
    CHECK(c.timelineWidget->playhead() == 0);
    c.timeline->removeClip(c.timeline->clipAt(0).id);
    settle(c);
    emit panel->clipOpenRequested(id);
    CHECK(!strip->isHidden() && strip->selected() == id && shows(0, 2000));

    // Delete takes the selected clip out, an undo brings it back.
    key(c, Qt::Key_Delete);
    CHECK(pool->clips().isEmpty() && strip->selected() == 0 && !strip->isHidden());
    settle(c);
    undo->trigger();
    CHECK(pool->clips().size() == 1 && !strip->isHidden());
    pool->removeClip(id);
    settle(c);
    key(c, Qt::Key_Escape);
    CHECK(strip->isHidden() && untouched());
    CHECK(seekTo(c, 500));
    settle(c);
}

// Direction lock: picking it holds the direction under the playhead, the
// button takes it again where the playhead is now, and pasting it onto a
// clip of another file holds that clip's first frame.
void testDirectionLock(const Ctx &c)
{
    auto *mode = find<QComboBox>(c.w, "stabilizationMode");
    auto *lock = find<QPushButton>(c.w, "stabilizationLockDirection");
    auto *where = find<QLabel>(c.w, "stabilizationDirectionStatus");
    QAction *undo = action(c, "undoAction");
    if (!mode || !lock || !where || !undo)
        return;
    const int a = c.timeline->clipAt(0).id;
    const int b = c.timeline->clipAt(1).id;
    const orbiscore::StabConfig beforeA = c.timeline->clipAt(0).stabilization;
    const orbiscore::StabConfig beforeB = c.timeline->clipAt(1).stabilization;
    settle(c);
    CHECK(seekTo(c, 1500));
    settle(c);
    mode->setCurrentIndex(mode->findData(int(StabilizationPanel::Mode::DirectionLock)));
    const orbiscore::StabConfig *s = &c.timeline->clipById(a)->stabilization;
    CHECK(s->mode == orbiscore::StabMode::DirectionLock && s->lockDirection);
    CHECK(std::fabs(s->directionSec - 1.5f) < 0.01f);
    CHECK(waitFor([&] { return where->text().contains(QLatin1String("00:00:01")); }));

    settle(c);
    CHECK(seekTo(c, 3000));
    settle(c);
    lock->click();
    s = &c.timeline->clipById(a)->stabilization;
    CHECK(std::fabs(s->directionSec - 3.0f) < 0.01f);

    settle(c);
    emit c.timelineWidget->stabilizationCopyRequested(a);
    emit c.timelineWidget->stabilizationPasteRequested(b);
    const ClipItem *cb = c.timeline->clipById(b);
    CHECK(cb && cb->stabilization.lockDirection);
    if (cb)
        CHECK(std::fabs(cb->stabilization.directionSec - cb->trimInMs / 1000.0f) < 0.01f);

    for (int i = 0; i < 3; ++i)
        undo->trigger();
    CHECK(c.timeline->clipAt(0).stabilization == beforeA);
    CHECK(c.timeline->clipAt(1).stabilization == beforeB);

    // Custom's Lock direction: off at first, the direction row with it;
    // ticking it holds the direction under the playhead, unticking lets go.
    auto *custom = find<QCheckBox>(c.w, "stabilizationCustomLockDirection");
    if (!custom)
        return;
    QWidget *body = mode->parentWidget();
    // Undo rebuilt the timeline, ids included: the first clip by position.
    settle(c);
    CHECK(seekTo(c, 2000));
    settle(c);
    mode->setCurrentIndex(mode->findData(int(StabilizationPanel::Mode::Custom)));
    s = &c.timeline->clipAt(0).stabilization;
    CHECK(s->mode == orbiscore::StabMode::Custom && !s->lockDirection);
    CHECK(custom->isVisibleTo(body) && !custom->isChecked() && !lock->isVisibleTo(body));
    custom->setChecked(true);
    s = &c.timeline->clipAt(0).stabilization;
    CHECK(s->mode == orbiscore::StabMode::Custom && s->lockDirection);
    CHECK(std::fabs(s->directionSec - 2.0f) < 0.01f);
    CHECK(lock->isVisibleTo(body));
    CHECK(waitFor([&] { return where->text().contains(QLatin1String("00:00:02")); }));
    custom->setChecked(false);
    s = &c.timeline->clipAt(0).stabilization;
    CHECK(s->mode == orbiscore::StabMode::Custom && !s->lockDirection && !lock->isVisibleTo(body));
    for (int i = 0; i < 3; ++i)
        undo->trigger();
    CHECK(c.timeline->clipAt(0).stabilization == beforeA);
}

// Split screen from its section: a grid gives the new panes Fill panes'
// views; the pane picked in the Reframe section (or by a click in the view)
// is what keys go to; Fill panes keys every pane; undo takes it all back.
void testSplitScreen(const Ctx &c)
{
    auto *layout = find<QComboBox>(c.w, "splitLayoutCombo");
    auto *paneCombo = find<QComboBox>(c.w, "activePaneCombo");
    auto *gap = find<QDoubleSpinBox>(c.w, "splitGapBox");
    auto *fill = find<QPushButton>(c.w, "fillPanesButton");
    QAction *undo = action(c, "undoAction");
    if (!layout || !paneCombo || !gap || !fill || !undo)
        return;
    EquirectViewportWindow *v = c.w->viewport();
    const int a = c.timeline->clipAt(0).id;
    const ClipItem before = c.timeline->clipAt(0);
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    CHECK(!paneCombo->isVisibleTo(c.w) && !gap->isVisibleTo(c.w));
    v->SetPose({0.5f, 0.0f, 0.0f, 1.2f}); // pane 1 looks this way
    const int grid = layout->findData(int(pane::Layout::Grid));
    layout->setCurrentIndex(grid);
    emit layout->activated(grid);
    const ClipItem *clip = c.timeline->clipById(a);
    CHECK(clip->split.layout == pane::Layout::Grid && clip->paneCount() == 4);
    const qint64 at = clip->sourceAtLocalMs(1000);
    if (before.reframe.isEmpty()) {
        // Pane 1 keeps the view the others were turned from, keyed.
        CHECK(clip->reframe.count() == 1);
        if (clip->reframe.count() == 1)
            CHECK(clip->reframe.keys()[0].timeMs == at &&
                  std::fabs(clip->reframe.keys()[0].pose.yaw - 0.5f) < 1e-4f);
    } else {
        CHECK(clip->reframe.keyTimes() == before.reframe.keyTimes()); // pane 1 untouched
    }
    const QList<qint64> pane1Keys = clip->reframe.keyTimes();
    for (int i = 1; i < 4; ++i) {
        const ReframeTrack &t = clip->paneTrack(i);
        CHECK(t.count() == 1);
        if (t.count() == 1)
            CHECK(t.keys()[0].timeMs == at &&
                  std::fabs(t.keys()[0].pose.yaw -
                            (0.5f + pane::fillYawOffset(pane::Layout::Grid, i))) < 1e-4f);
    }
    // The viewport draws the grid; its own pose is the active pane's.
    CHECK(v->Split().layout == pane::Layout::Grid);
    CHECK(paneCombo->isVisibleTo(c.w) && paneCombo->count() == 4 && gap->isVisibleTo(c.w));
    CHECK(std::fabs(v->ViewAspect() - 16.0f / 9.0f) < 0.05f); // a quarter of 16:9 is 16:9

    // Pane 3 (bottom left) picked: the view shows it, keys go to it.
    settle(c);
    emit paneCombo->activated(2);
    CHECK(v->ActivePane() == 2);
    CHECK(std::fabs(v->Yaw() - (0.5f + pane::fillYawOffset(pane::Layout::Grid, 2))) < 1e-4f);
    CHECK(seekTo(c, 2000));
    key(c, Qt::Key_K);
    clip = c.timeline->clipById(a);
    CHECK(clip->paneTrack(2).count() == 2 && clip->reframe.keyTimes() == pane1Keys);
    key(c, Qt::Key_K, Qt::ShiftModifier); // and come off it
    CHECK(c.timeline->clipById(a)->paneTrack(2).count() == 1);

    // Fill panes: a key in every pane at the playhead.
    settle(c);
    fill->click();
    clip = c.timeline->clipById(a);
    for (int i = 0; i < 4; ++i)
        CHECK(clip->paneTrack(i).keyTimes().contains(clip->sourceAtLocalMs(2000)));

    // The divider.
    settle(c);
    gap->setValue(1.0);
    CHECK(std::fabs(c.timeline->clipById(a)->split.gap - 0.01f) < 1e-6f);

    // Side by side: the panes are named by where they are; pane 3 isn't
    // there, so the view steers pane 1.
    settle(c);
    const int side = layout->findData(int(pane::Layout::SideBySide));
    layout->setCurrentIndex(side);
    emit layout->activated(side);
    CHECK(c.timeline->clipById(a)->paneCount() == 2);
    CHECK(paneCombo->count() == 2 && paneCombo->itemText(1) == QLatin1String("Right"));
    CHECK(v->EffectiveActivePane() == 0);

    // Large + small: a size and a corner in place of the divider.
    auto *insetSize = find<QDoubleSpinBox>(c.w, "splitInsetSizeBox");
    auto *insetCorner = find<QComboBox>(c.w, "splitInsetCornerCombo");
    if (insetSize && insetCorner) {
        CHECK(!insetSize->isVisibleTo(c.w) && !insetCorner->isVisibleTo(c.w));
        settle(c);
        const int inset = layout->findData(int(pane::Layout::Inset));
        layout->setCurrentIndex(inset);
        emit layout->activated(inset);
        CHECK(insetSize->isVisibleTo(c.w) && insetCorner->isVisibleTo(c.w));
        CHECK(!gap->isVisibleTo(c.w));
        CHECK(paneCombo->count() == 2 && paneCombo->itemText(1) == QLatin1String("Small"));
        insetSize->setValue(20.0);
        const int topLeft = insetCorner->findData(int(pane::Corner::TopLeft));
        insetCorner->setCurrentIndex(topLeft);
        emit insetCorner->activated(topLeft);
        const pane::Split now = c.timeline->clipById(a)->split;
        CHECK(now.layout == pane::Layout::Inset && std::fabs(now.insetSize - 0.2f) < 1e-6f &&
              now.insetCorner == pane::Corner::TopLeft);
        CHECK(v->Split() == now);
    }

    // Undo back to before the split (undo rebuilds the clips: new ids).
    settle(c);
    const auto unsplit = [&] {
        const ClipItem &first = c.timeline->clipAt(0);
        return first.split == before.split && first.panes[0].isEmpty() &&
               first.panes[1].isEmpty() && first.panes[2].isEmpty();
    };
    for (int i = 0; i < 12 && !unsplit(); ++i)
        undo->trigger();
    CHECK(unsplit());
    CHECK(c.timeline->clipAt(0).reframe.keyTimes() == before.reframe.keyTimes());
    c.w->viewport()->SetActivePane(0);
    emit paneCombo->activated(0);
    settle(c);
}

// On a split clip, copy and paste act on the picked pane's camera: a
// selection of pane 2's keys copies them, a paste writes pane 2's track, and
// the clip's own track (pane 1) is untouched; one undo removes the paste.
void testSplitPaneKeyCopyPaste(const Ctx &c)
{
    auto *paneCombo = find<QComboBox>(c.w, "activePaneCombo");
    auto *paste = find<QPushButton>(c.w, "reframeKeyPasteButton");
    QAction *undo = action(c, "undoAction");
    if (!paneCombo || !paste || !undo || c.timeline->count() < 1)
        return;
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    if (sidebar)
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    const int a = c.timeline->clipAt(0).id;
    const ClipItem before = c.timeline->clipAt(0);
    settle(c);
    CHECK(seekTo(c, 500));
    settle(c);
    pane::Split split;
    split.layout = pane::Layout::SideBySide;
    c.timeline->setClipSplit(a, split);
    const ClipItem *clip = c.timeline->clipById(a);
    CHECK(clip && clip->paneCount() == 2);
    if (!clip || clip->paneCount() != 2)
        return;
    const qint64 first = clip->sourceAtLocalMs(500);
    const qint64 second = clip->sourceAtLocalMs(1500);
    c.timeline->upsertClipReframeKey(a, first, {0.6f, 0.0f, 0.0f, 1.2}, 1);
    c.timeline->upsertClipReframeKey(a, second, {-0.4f, 0.2f, 0.0f, 0.9}, 1);
    c.timeline->setClipReframeEase(a, first, keytrack::Ease::Out, 1);
    settle(c);
    emit paneCombo->activated(1);
    CHECK(c.w->viewport()->ActivePane() == 1);
    const QList<qint64> ownKeys = c.timeline->clipById(a)->reframe.keyTimes();

    emit c.timelineWidget->keysCopyRequested(a, QVector<qint64>{first, second});
    CHECK(paste->isEnabled() && paste->text() == "Paste keyframes (2)");
    CHECK(seekTo(c, 2500));
    settle(c);
    paste->click();
    clip = c.timeline->clipById(a);
    const qint64 at = clip->sourceAtLocalMs(2500);
    const qint64 at2 = at + (second - first);
    CHECK(clip->paneTrack(1).keyTimes() == (QList<qint64>{first, second, at, at2}));
    CHECK(clip->reframe.keyTimes() == ownKeys);
    const int i = clip->paneTrack(1).keyTimes().indexOf(at);
    const int j = clip->paneTrack(1).keyTimes().indexOf(at2);
    if (i >= 0 && j >= 0) {
        const auto &keys = clip->paneTrack(1).keys();
        CHECK(std::abs(keys[i].pose.yaw - 0.6f) < 1e-4f && keys[i].ease == keytrack::Ease::Out &&
              std::abs(keys[j].pose.yaw + 0.4f) < 1e-4f &&
              std::abs(keys[j].pose.pitch - 0.2f) < 1e-4f);
    }
    undo->trigger();
    clip = c.timeline->clipById(a);
    if (!clip) // undo rebuilds the clips: new ids
        clip = &c.timeline->clipAt(0);
    CHECK(clip->paneTrack(1).keyTimes() == (QList<qint64>{first, second}));
    CHECK(clip->reframe.keyTimes() == ownKeys);

    // Back to before the split.
    settle(c);
    const auto unsplit = [&] {
        const ClipItem &now = c.timeline->clipAt(0);
        return now.split == before.split && now.panes[0].isEmpty();
    };
    for (int k = 0; k < 6 && !unsplit(); ++k)
        undo->trigger();
    CHECK(unsplit());
    c.w->viewport()->SetActivePane(0);
    emit paneCombo->activated(0);
    key(c, Qt::Key_Escape);
    settle(c);
}

// Effects: the Effects tab's Add puts a vignette on the clip at the
// playhead, the Colour & effects tab's Effects section showing it and the viewport
// drawing it; the section edits it and turns it off; a drop onto the other
// clip puts one there, and Remove takes it off; the grain and the sharpen
// beside it; undo takes it all back.
void testEffects(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    auto *amount = find<QSlider>(c.w, "vignetteAmount");
    auto *on = find<QCheckBox>(c.w, "vignetteOn");
    auto *remove = find<QToolButton>(c.w, "vignetteRemove");
    auto *section = find<SettingsPanel>(c.w, "clipEffectsPanel");
    const auto none = [&] { return section->info().startsWith(QStringLiteral("No effects")); };
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    CHECK(find<QWidget>(c.w, "effectsPanel") && find<QWidget>(c.w, "clipEffectsPanel"));
    if (!undo || !amount || !on || !remove || !section || !sidebar || c.timeline->count() < 2)
        return;
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    sidebar->setCurrentIndex(SettingsSidebar::ColourTab);
    const int a = c.timeline->clipAt(0).id;
    CHECK(c.timeline->clipById(a)->effects.isEmpty() && none());
    // The library's first tile is the sharpen's (they're in the order they
    // run); pick the vignette's.
    auto *library = find<QListWidget>(c.w, "effectList");
    CHECK(library && library->count() == 3 &&
          library->item(0)->text() == QStringLiteral("Sharpen") &&
          library->currentItem() == library->item(0));
    if (!library || library->count() < 2)
        return;
    library->setCurrentItem(library->item(1));
    CHECK(library->currentItem()->text() == QStringLiteral("Vignette"));
    sidebar->setCurrentIndex(SettingsSidebar::VideoTab);
    sidebar->setOpen(false); // opened by the effect
    trigger(c, "effectAddAction");
    CHECK(sidebar->isOpen());
    const ClipItem *clip = c.timeline->clipById(a);
    CHECK(clip->effects.vignette && *clip->effects.vignette == fx::Vignette{});
    CHECK(sidebar->currentIndex() == SettingsSidebar::ColourTab);
    CHECK(!none() && amount->isVisibleTo(c.w) && amount->value() == -30);
    CHECK(c.w->viewport()->CurrentColorGrade().effects == clip->effects.render());

    settle(c);
    amount->setValue(-70);
    CHECK(c.timeline->clipById(a)->effects.vignette->amount == -70.0f);
    settle(c);
    on->setChecked(false);
    CHECK(!c.timeline->clipById(a)->effects.vignette->on && !amount->isEnabled());
    CHECK(!c.w->viewport()->CurrentColorGrade().hasEffects());
    settle(c);
    on->setChecked(true);
    CHECK(c.w->viewport()->CurrentColorGrade().hasEffects());

    // Dropped on the second clip: there too, that clip selected.
    settle(c);
    const int b = c.timeline->clipAt(1).id;
    emit c.timelineWidget->effectDropped(b, QString::fromLatin1(fx::kVignette));
    CHECK(c.timeline->clipById(b)->effects.vignette.has_value());
    CHECK(amount->value() == -30); // the section shows b's
    settle(c);
    remove->click();
    CHECK(c.timeline->clipById(b)->effects.isEmpty() && none());
    CHECK(c.timeline->clipById(a)->effects.vignette.has_value());

    // Grain beside the vignette: its own rows, edited on their own.
    settle(c);
    emit c.timelineWidget->effectDropped(a, QString::fromLatin1(fx::kGrain));
    auto *grainAmount = find<QSlider>(c.w, "grainAmount");
    auto *grainColour = find<QSlider>(c.w, "grainColour");
    auto *grainRemove = find<QToolButton>(c.w, "grainRemove");
    CHECK(grainAmount && grainColour && grainRemove);
    if (!grainAmount || !grainColour || !grainRemove)
        return;
    clip = c.timeline->clipById(a);
    CHECK(clip->effects.grain && *clip->effects.grain == fx::Grain{} && clip->effects.vignette);
    CHECK(grainAmount->isVisibleTo(c.w) && grainAmount->value() == 25 && amount->isVisibleTo(c.w) &&
          amount->value() == -70);
    settle(c);
    grainColour->setValue(40);
    CHECK(c.timeline->clipById(a)->effects.grain->colour == 40.0f &&
          c.timeline->clipById(a)->effects.vignette->amount == -70.0f);
    CHECK(c.w->viewport()->CurrentColorGrade().effects ==
          c.timeline->clipById(a)->effects.render());
    settle(c);
    grainRemove->click();
    CHECK(!c.timeline->clipById(a)->effects.grain && c.timeline->clipById(a)->effects.vignette &&
          !grainAmount->isVisibleTo(c.w));

    // Sharpen: its rows above the vignette's (it runs first), its defaults,
    // edited on their own, off and on.
    settle(c);
    emit c.timelineWidget->effectDropped(a, QString::fromLatin1(fx::kSharpen));
    auto *sharpenAmount = find<QSlider>(c.w, "sharpenAmount");
    auto *sharpenRadius = find<QSlider>(c.w, "sharpenRadius");
    auto *sharpenThreshold = find<QSlider>(c.w, "sharpenThreshold");
    auto *sharpenOn = find<QCheckBox>(c.w, "sharpenOn");
    auto *sharpenRemove = find<QToolButton>(c.w, "sharpenRemove");
    CHECK(sharpenAmount && sharpenRadius && sharpenThreshold && sharpenOn && sharpenRemove);
    if (!sharpenAmount || !sharpenRadius || !sharpenThreshold || !sharpenOn || !sharpenRemove)
        return;
    clip = c.timeline->clipById(a);
    CHECK(clip->effects.sharpen && *clip->effects.sharpen == fx::Sharpen{} &&
          clip->effects.vignette);
    CHECK(sharpenAmount->isVisibleTo(c.w) && sharpenAmount->value() == 50 &&
          sharpenRadius->value() == 100 && sharpenThreshold->value() == 2 &&
          sharpenAmount->maximum() == 200 && sharpenThreshold->maximum() == 20);
    CHECK(sharpenAmount->mapTo(c.w, QPoint()).y() < amount->mapTo(c.w, QPoint()).y());
    settle(c);
    sharpenRadius->setValue(180);
    CHECK(c.timeline->clipById(a)->effects.sharpen->radius == 180.0f &&
          c.timeline->clipById(a)->effects.vignette->amount == -70.0f);
    CHECK(c.w->viewport()->CurrentColorGrade().effects ==
          c.timeline->clipById(a)->effects.render());
    CHECK(c.w->viewport()->CurrentColorGrade().effects.sharpens());
    settle(c);
    sharpenOn->setChecked(false);
    CHECK(!c.timeline->clipById(a)->effects.sharpen->on && !sharpenRadius->isEnabled() &&
          !c.w->viewport()->CurrentColorGrade().effects.sharpens());
    settle(c);
    sharpenRemove->click();
    CHECK(!c.timeline->clipById(a)->effects.sharpen && c.timeline->clipById(a)->effects.vignette &&
          !sharpenAmount->isVisibleTo(c.w));

    // Undo back to none (undo rebuilds the clips: new ids).
    settle(c);
    const auto clean = [&] {
        return c.timeline->clipAt(0).effects.isEmpty() && c.timeline->clipAt(1).effects.isEmpty();
    };
    for (int i = 0; i < 16 && !clean(); ++i)
        undo->trigger();
    CHECK(clean());
    emit c.timelineWidget->clipSelected(0);
    settle(c);
}

// Colour looks: the Effects tab's Black & White on the clip at the playhead,
// the section's Colour look group showing it and the viewport drawing it;
// Strength; Custom LUT asks for a .cube and copies it into the project's
// looks/ (not luts/), the look list offers it to the other clip; a look tile
// replaces a clip's look; a missing file is said; Remove; undo.
void testLooks(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    auto *choice = find<QComboBox>(c.w, "lookChoice");
    auto *strength = find<QSlider>(c.w, "lookStrength");
    auto *remove = find<QToolButton>(c.w, "lookRemove");
    auto *problem = find<QLabel>(c.w, "lookProblem");
    auto *looks = find<QListWidget>(c.w, "lookList");
    CHECK(choice && strength && remove && problem && looks && c.timeline->count() >= 2);
    if (!undo || !choice || !strength || !remove || !problem || !looks || c.timeline->count() < 2)
        return;
    CHECK(looks->count() == 5 && looks->item(0)->text() == QStringLiteral("Black & White") &&
          looks->item(1)->text() == QStringLiteral("Deep sky") &&
          looks->item(2)->text() == QStringLiteral("Teal & orange") &&
          looks->item(3)->text() == QStringLiteral("Faded film") &&
          looks->item(4)->text() == QStringLiteral("Custom LUT"));
    settle(c);
    CHECK(seekTo(c, 1000));
    settle(c);
    const int a = c.timeline->clipAt(0).id;
    const int b = c.timeline->clipAt(1).id;
    CHECK(!choice->isVisibleTo(c.w));
    looks->setCurrentRow(0);
    trigger(c, "lookAddAction");
    const ClipItem *clip = c.timeline->clipById(a);
    CHECK(clip->effects.look && clip->effects.look->preset == "bw" &&
          clip->effects.look->lut.empty());
    CHECK(choice->isVisibleTo(c.w) && choice->currentText() == QStringLiteral("Black & White") &&
          strength->value() == 100 && !problem->isVisibleTo(c.w));
    color::Grade g = c.w->viewport()->CurrentColorGrade();
    CHECK(g.hasLook() && g.look == color::look::presetLut(color::look::kBlackWhite));
    settle(c);
    strength->setValue(40);
    CHECK(c.timeline->clipById(a)->effects.look->strength == 40.0f);
    CHECK(std::abs(c.w->viewport()->CurrentColorGrade().lookMix - 0.4f) < 1e-6f);

    // Custom LUT on the other clip: the file dialog, then a copy in looks/.
    std::string cube = "LUT_3D_SIZE 2\n";
    for (int i = 0; i < 8; ++i)
        cube += std::to_string((i & 1) * 0.9) + ' ' + std::to_string(((i >> 1) & 1) * 0.8) + ' ' +
                std::to_string((i >> 2) & 1) + '\n';
    const QString file = QDir(c.dir).filePath(QStringLiteral("Downloads/Warm look.cube"));
    QDir().mkpath(QFileInfo(file).absolutePath());
    {
        QFile f(file);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(cube.data(), qint64(cube.size()));
    }
    settle(c);
    whenDialog([&](QWidget *w) {
        auto *files = qobject_cast<QFileDialog *>(w);
        CHECK(files);
        if (!files) {
            w->close();
            return;
        }
        files->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"))->setText(file);
        static_cast<QDialog *>(files)->accept();
    });
    emit c.timelineWidget->effectDropped(b, QString::fromLatin1(EffectsPanel::kCustomLook));
    const QString copy = QDir(c.dir).filePath(QStringLiteral("Ride/looks/Warm look.cube"));
    clip = c.timeline->clipById(b);
    CHECK(clip->effects.look && clip->effects.look->lut == copy.toStdString() &&
          clip->effects.look->preset.empty() && QFile::exists(copy));
    CHECK(!QFile::exists(QDir(c.dir).filePath(QStringLiteral("Ride/luts/Warm look.cube"))));
    CHECK(choice->currentText() == QStringLiteral("Warm look") && strength->value() == 100);
    // The Colour section's LUT list doesn't offer it.
    if (auto *lut = find<QComboBox>(c.w, "colourLut"))
        CHECK(lut->findText(QStringLiteral("Warm look")) < 0);
    // Cancelling Custom LUT changes nothing.
    settle(c);
    whenDialog([](QWidget *w) { static_cast<QDialog *>(w)->reject(); });
    emit c.timelineWidget->effectDropped(a, QString::fromLatin1(EffectsPanel::kCustomLook));
    CHECK(c.timeline->clipById(a)->effects.look->preset == "bw");

    // The look list on clip a offers b's file; picking it gives a that look.
    settle(c);
    emit c.timelineWidget->clipSelected(a);
    settle(c);
    const int warm = choice->findText(QStringLiteral("Warm look"));
    CHECK(warm >= 0 && choice->currentText() == QStringLiteral("Black & White"));
    choice->setCurrentIndex(warm);
    emit choice->activated(warm);
    CHECK(c.timeline->clipById(a)->effects.look->lut == copy.toStdString() &&
          c.timeline->clipById(a)->effects.look->strength == 40.0f);

    // Black & White dropped on b replaces its file, at full strength.
    settle(c);
    emit c.timelineWidget->effectDropped(b, EffectsPanel::lookTile(QStringLiteral("bw")));
    clip = c.timeline->clipById(b);
    CHECK(clip->effects.look && clip->effects.look->preset == "bw" &&
          clip->effects.look->lut.empty());

    // A look file that's gone: said in the section, nothing applied.
    settle(c);
    fx::ClipEffects gone = c.timeline->clipById(b)->effects;
    gone.look->preset.clear();
    gone.look->lut = QDir(c.dir).filePath(QStringLiteral("nowhere.cube")).toStdString();
    c.timeline->setClipEffects(b, gone);
    CHECK(problem->isVisibleTo(c.w) && problem->text().contains(QStringLiteral("isn't applied")));
    CHECK(!c.timeline->clipById(b)->renderGrade().hasLook());
    settle(c);
    remove->click();
    CHECK(!c.timeline->clipById(b)->effects.look && !choice->isVisibleTo(c.w) &&
          !problem->isVisibleTo(c.w));

    settle(c);
    const auto clean = [&] {
        return c.timeline->clipAt(0).effects.isEmpty() && c.timeline->clipAt(1).effects.isEmpty();
    };
    for (int i = 0; i < 16 && !clean(); ++i)
        undo->trigger();
    CHECK(clean());
    emit c.timelineWidget->clipSelected(0);
    settle(c);
}

// Duplicate (the clip menu): the copy lands after the clip and is selected,
// so the panels edit it; one undo step takes it away.
void testDuplicateClip(const Ctx &c)
{
    auto *exposure = find<QSlider>(c.w, "colourExposure");
    QAction *undo = action(c, "undoAction");
    if (!exposure || !undo)
        return;
    settle(c);
    const int before = c.timeline->count();
    const int a = c.timeline->clipAt(0).id;
    emit c.timelineWidget->clipDuplicateRequested(a);
    CHECK(c.timeline->count() == before + 1);
    if (c.timeline->count() != before + 1)
        return;
    const int copy = c.timeline->clipAt(1).id;
    CHECK(copy != a && c.timeline->clipAt(1).sourcePath == c.timeline->clipAt(0).sourcePath);
    CHECK(c.timeline->totalDurationMs() == (before + 1) * kClipMs);
    settle(c);
    exposure->setValue(-10); // the selected clip: the copy
    CHECK(std::abs(c.timeline->clipById(copy)->color.exposureEv + 1.0f) < 1e-4f);
    CHECK(c.timeline->clipById(a)->color.exposureEv == 0.0f);
    undo->trigger();
    undo->trigger();
    CHECK(c.timeline->count() == before);
    emit c.timelineWidget->clipSelected(0); // nothing selected again
}

// Files dropped on the Media tab are probed on worker threads; Add to
// timeline puts audio on a new audio track at the playhead.
void testMediaPool(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    if (!panel)
        return;
    emit panel->filesDropped({c.wav, c.mp4});
    MediaPool *pool = c.project->mediaPool();
    CHECK(waitFor([&] { return pool->contains(c.wav) && pool->contains(c.mp4); }));
    if (const MediaItem *m = pool->item(c.wav)) {
        CHECK(m->kind == MediaItem::Kind::Audio);
        CHECK(std::abs(m->durationMs - 3000) <= 50);
    }
    if (const MediaItem *m = pool->item(c.mp4)) {
        CHECK(m->kind == MediaItem::Kind::Video);
        CHECK(m->width == 320 && m->height == 180);
    }

    CHECK(seekTo(c, 1000));
    const int tracks = c.timeline->trackCount();
    settle(c);
    emit panel->addToTimelineRequested({c.wav});
    const int audioTrack = trackIdWhere(
        c, [&](const Track &t) { return t.group() == Track::Group::Audio && !t.clips.isEmpty(); });
    CHECK(audioTrack != 0);
    if (const Track *t = track(c, audioTrack)) {
        CHECK(t->clips.size() == 1);
        CHECK(t->clips.first().sourcePath == c.wav && t->clips.first().startMs == 1000);
    }
    if (QAction *undo = action(c, "undoAction"))
        undo->trigger();
    CHECK(c.timeline->trackCount() == tracks);
}

// Delete and Backspace follow the focus: in the Media tab's list or grid they
// remove the selected files, on the timeline they edit it. The view claims
// the keys, so Qt sees one match, not the window's Delete as well (an
// "Ambiguous shortcut overload" that runs neither). A file used on the
// timeline stays, and the key doesn't fall through to the timeline. A click
// on the timeline gives it the keys back.
void testDeleteKeyFollowsFocus(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *sources = find<TabSidebar>(c.w, "sourcesSidebar");
    MediaPoolList *list = panel ? panel->list() : nullptr;
    MediaPoolGrid *grid = panel ? panel->grid() : nullptr;
    if (!panel || !sources || !list || !grid)
        return;
    sources->setOpen(true);
    sources->setCurrentIndex(0); // Media
    QStringList files;
    for (const char *name : {"VID_20260101_140000_00_004.insv", "VID_20260101_141000_00_005.insv",
                             "VID_20260101_142000_00_006.insv", "VID_20260101_143000_00_007.insv"})
        files << QDir(c.dir).filePath(QLatin1String(name));
    for (const QString &path : files)
        writeFile(path);
    MediaPool *pool = c.project->mediaPool();
    const auto allIn = [&] {
        return std::all_of(files.begin(), files.end(),
                           [&](const QString &f) { return pool->contains(f); });
    };
    emit panel->filesDropped(files);
    CHECK(waitFor(allIn));
    if (!allIn())
        return;

    c.w->activateWindow();
    (void)QTest::qWaitForWindowActive(c.w);
    const auto pressWatched = [&](int k, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        g_ambiguousShortcut = false;
        g_previousMessageHandler = qInstallMessageHandler(watchAmbiguousShortcut);
        key(c, k, mods);
        qInstallMessageHandler(g_previousMessageHandler);
        g_previousMessageHandler = nullptr;
        return !g_ambiguousShortcut;
    };
    const auto focusOn = [&](QWidget *view, MediaPoolPanel::ViewMode mode, const QString &path) {
        panel->setViewMode(mode);
        panel->selectPaths({path});
        CHECK(waitFor([&] { return panel->selectedPaths() == QStringList{path}; }));
        c.w->activateWindow();
        CHECK(QTest::qWaitForWindowActive(c.w));
        view->setFocus();
        CHECK(waitFor([&] { return view->hasFocus(); }));
    };
    const int clips = c.timeline->count();

    // List and grid, Delete and Backspace: the file goes, the timeline stays.
    focusOn(list, MediaPoolPanel::ViewMode::List, files[0]);
    CHECK(pressWatched(Qt::Key_Delete));
    CHECK(waitFor([&] { return !pool->contains(files[0]); }));
    CHECK(c.timeline->count() == clips);
    focusOn(grid, MediaPoolPanel::ViewMode::Grid, files[1]);
    CHECK(pressWatched(Qt::Key_Delete));
    CHECK(waitFor([&] { return !pool->contains(files[1]); }));
    CHECK(c.timeline->count() == clips);
    focusOn(list, MediaPoolPanel::ViewMode::List, files[2]);
    CHECK(pressWatched(Qt::Key_Backspace));
    CHECK(waitFor([&] { return !pool->contains(files[2]); }));
    CHECK(c.timeline->count() == clips);

    // Shift+Delete and Ctrl+Shift+Delete are the Media tab's own file
    // actions there; the timeline's new shortcuts must not take them.
    const QString trashFile =
        QDir(c.dir).filePath(QStringLiteral("VID_20260101_144000_00_008.insv"));
    const QString wipeFile =
        QDir(c.dir).filePath(QStringLiteral("VID_20260101_145000_00_009.insv"));
    for (const QString &path : {trashFile, wipeFile})
        writeFile(path);
    emit panel->filesDropped({trashFile, wipeFile});
    CHECK(waitFor([&] { return pool->contains(trashFile) && pool->contains(wipeFile); }));
    if (clips > 0)
        emit c.timelineWidget->clipSelected(c.timeline->clipAt(0).id);
    settle(c);
    if (trashWorks()) {
        focusOn(list, MediaPoolPanel::ViewMode::List, trashFile);
        QString trashTitle;
        answerMessageBox(QStringLiteral("Move to trash"), {}, nullptr, nullptr, &trashTitle);
        CHECK(pressWatched(Qt::Key_Delete, Qt::ShiftModifier));
        CHECK(waitFor([&] { return !pool->contains(trashFile); }));
        CHECK(trashTitle == QStringLiteral("Move to trash"));
        CHECK(!QFile::exists(trashFile) && c.timeline->count() == clips);
    } else {
        pool->remove({trashFile});
    }
    focusOn(list, MediaPoolPanel::ViewMode::List, wipeFile);
    QString wipeTitle;
    answerMessageBox(QStringLiteral("Delete permanently"), {}, nullptr, nullptr, &wipeTitle);
    CHECK(pressWatched(Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier));
    CHECK(waitFor([&] { return !pool->contains(wipeFile); }));
    CHECK(wipeTitle == QStringLiteral("Delete permanently"));
    CHECK(!QFile::exists(wipeFile) && c.timeline->count() == clips);

    // A file on the timeline can't be removed; Delete must not delete the
    // timeline's selected clip instead.
    const int used = c.timeline->appendClip(files[3], kClipMs, kFps);
    CHECK(used > 0);
    c.timelineWidget->clearKeySelection();
    emit c.timelineWidget->trackClipSelected(-1);
    emit c.timelineWidget->clipSelected(used);
    settle(c);
    focusOn(list, MediaPoolPanel::ViewMode::List, files[3]);
    CHECK(pressWatched(Qt::Key_Delete));
    settle(c);
    CHECK(pool->contains(files[3]));
    CHECK(c.timeline->clipById(used) != nullptr);

    // A click on the timeline takes the focus: Delete deletes the selected
    // clip there and leaves the Media tab's selected file. A ruler click
    // only seeks.
    QTest::mouseClick(c.timelineWidget, Qt::LeftButton, Qt::NoModifier, QPoint(100, 5));
    CHECK(waitFor([&] { return c.timelineWidget->hasFocus(); }));
    c.timelineWidget->clearKeySelection();
    emit c.timelineWidget->clipSelected(used);
    CHECK(pressWatched(Qt::Key_Delete));
    CHECK(waitFor([&] { return c.timeline->clipById(used) == nullptr; }));
    CHECK(pool->contains(files[3]));
    CHECK(c.timeline->count() == clips);

    // Ctrl+A selects every clip on the timeline. The Media list keeps the
    // key: with its focus, Ctrl+A does not touch the timeline's selection.
    c.timelineWidget->setSelectedClips({}, {});
    CHECK(pressWatched(Qt::Key_A, Qt::ControlModifier));
    CHECK(c.timelineWidget->selectedMainClipIds().size() == c.timeline->count());
    c.w->activateWindow();
    CHECK(QTest::qWaitForWindowActive(c.w));
    list->setFocus();
    CHECK(waitFor([&] { return list->hasFocus(); }));
    c.timelineWidget->setSelectedClips({}, {});
    CHECK(pressWatched(Qt::Key_A, Qt::ControlModifier));
    CHECK(c.timelineWidget->selectedMainClipIds().isEmpty());
    c.timelineWidget->setFocus();
    CHECK(waitFor([&] { return c.timelineWidget->hasFocus(); }));

    pool->remove({files[3]});
}

// A ONE X2 take is three files: lens 0 (the clip), lens 1, the proxy. A
// folder of them imports as one clip, the take's; all three dropped on the
// timeline add it once. No error for the other two.
void testTakeFiles(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    if (!panel)
        return;
    const QString dir = QDir(c.dir).filePath(QStringLiteral("x2card"));
    QDir().mkpath(dir);
    const QString lead = dir + QStringLiteral("/VID_20250816_103807_00_001.insv");
    const QString second = dir + QStringLiteral("/VID_20250816_103807_10_001.insv");
    const QString proxy = dir + QStringLiteral("/LRV_20250816_103807_11_001.insv");
    for (const QString &f : {lead, second, proxy})
        writeFile(f);
    MediaPool *pool = c.project->mediaPool();
    const int items = pool->count();
    failOnDialog(1500);
    emit panel->filesDropped({dir});
    CHECK(waitFor([&] { return pool->contains(lead); }));
    QTest::qWait(1500); // every probe in, and no dialog
    CHECK(pool->count() == items + 1);
    CHECK(!pool->contains(second) && !pool->contains(proxy));
    if (const MediaItem *m = pool->item(lead))
        CHECK(m->companions == QStringList{second});
    pool->remove({lead});

    const int clips = c.timeline->count();
    failOnDialog(500);
    emit c.timelineWidget->clipFilesDropped({second, lead, proxy}, clips);
    QTest::qWait(500);
    CHECK(c.timeline->count() == clips + 1);
    if (c.timeline->count() == clips + 1)
        CHECK(c.timeline->clipAt(clips).sourcePath == lead);
    // In the pool as probed, the lens-1 file with it.
    if (const MediaItem *m = pool->item(lead))
        CHECK(m->companions == QStringList{second});
    if (QAction *undo = action(c, "undoAction"))
        undo->trigger();
    CHECK(c.timeline->count() == clips);
    pool->remove({lead});
}

// Add audio track, an audio file dropped on it, a split and a delete by key
// on the selected clip.
void testAudioTrack(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    if (!undo)
        return;
    settle(c);
    const int tracks = c.timeline->trackCount();
    trigger(c, "addAudioTrackAction");
    CHECK(c.timeline->trackCount() == tracks + 1);
    const int id = trackIdWhere(
        c, [](const Track &t) { return t.group() == Track::Group::Audio && t.clips.isEmpty(); });
    CHECK(id != 0);
    emit c.timelineWidget->audioFilesDropped({c.wav}, id, 500);
    const Track *t = track(c, id);
    CHECK(t && t->clips.size() == 1);
    if (!t || t->clips.size() != 1)
        return;
    const int clipId = t->clips.first().id;
    emit c.timelineWidget->trackClipSelected(clipId);
    CHECK(seekTo(c, 2000));
    settle(c);
    key(c, Qt::Key_S); // splits the selected audio clip, selects the right half
    t = track(c, id);
    CHECK(t && t->clips.size() == 2);
    settle(c);
    key(c, Qt::Key_Delete);
    t = track(c, id);
    CHECK(t && t->clips.size() == 1 && t->clips.first().id == clipId);
    if (t && !t->clips.isEmpty())
        CHECK(t->clips.first().trimOutMs - t->clips.first().trimInMs == 1500);
    undo->trigger(); // the delete
    undo->trigger(); // the split
    // Undo rebuilds the tracks, with the ids they had.
    t = track(c, id);
    CHECK(t && t->clips.size() == 1 && t->clips.first().sourcePath == c.wav);
    if (!t || t->clips.isEmpty())
        return;
    // A video clip clicked after the audio clip (the widget has it selected by
    // the time it says so): the Audio tab and Delete go to the video clip.
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    emit c.timelineWidget->trackClipSelected(t->clips.first().id);
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::AudioTab &&
          sidebar->audio()->scope() == QLatin1String("Selected audio clip"));
    const int clips = c.timeline->count();
    const int video = c.timeline->clipAt(clips - 1).id;
    c.timelineWidget->setSelectedClips({video}, {});
    emit c.timelineWidget->clipSelected(video);
    CHECK(sidebar && sidebar->audio()->scope() != QLatin1String("Selected audio clip"));
    settle(c);
    key(c, Qt::Key_Delete);
    t = track(c, id);
    CHECK(c.timeline->count() == clips - 1 && !c.timeline->clipById(video));
    CHECK(t && t->clips.size() == 1);
    undo->trigger();
    CHECK(c.timeline->count() == clips);
    key(c, Qt::Key_Escape);
}

// Add overlay track, a video dropped on it: its pictures reach the viewport
// as an inset; K sets a key on the selected overlay.
void testOverlay(const Ctx &c)
{
    const int tracks = c.timeline->trackCount();
    trigger(c, "addOverlayTrackAction");
    CHECK(c.timeline->trackCount() == tracks + 1);
    const int id = trackIdWhere(
        c, [](const Track &t) { return t.kind == Track::Kind::Video && t.clips.isEmpty(); });
    CHECK(id != 0);
    emit c.timelineWidget->videoFilesDropped({c.mp4}, id, 0);
    const Track *t = track(c, id);
    CHECK(t && t->clips.size() == 1);
    if (!t || t->clips.size() != 1)
        return;
    const int clipId = t->clips.first().id;
    CHECK(seekTo(c, 1000));
    CHECK(waitFor([&] {
        const auto insets = c.w->viewport()->Insets();
        return insets.size() == 1 && insets.front().clipId == clipId && insets.front().rgba;
    }));
    emit c.timelineWidget->trackClipSelected(clipId);
    key(c, Qt::Key_K);
    const TrackClip *clip = c.timeline->trackClipById(clipId);
    CHECK(clip && clip->insetKeys.count() == 1);
    auto *keyCount = find<QLabel>(c.w, "overlayKeyCount");
    CHECK(keyCount && keyCount->text() == QStringLiteral("1 key"));
    CHECK(seekTo(c, 1500)); // the overlay is 2 s long
    key(c, Qt::Key_K);
    clip = c.timeline->trackClipById(clipId);
    CHECK(clip && clip->insetKeys.count() == 2);
    CHECK(keyCount && keyCount->text() == QStringLiteral("2 keys"));
    // Keys selected in its lane are deleted together (here the first).
    if (clip && clip->insetKeys.count() == 2) {
        const qint64 first = clip->insetKeys.keys()[0].timeMs;
        const qint64 second = clip->insetKeys.keys()[1].timeMs;
        emit c.timelineWidget->trackClipKeysDeleteRequested(clipId, {first});
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->insetKeys.count() == 1 && clip->insetKeys.keys()[0].timeMs == second);
        CHECK(keyCount && keyCount->text() == QStringLiteral("1 key"));
        CHECK(seekTo(c, 1000));
        key(c, Qt::Key_K); // back as it was
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->insetKeys.count() == 2);
    }
    // Its tab's Animation: sliding in from the left, on top of its keys; the
    // Overlay tab's (titles') stays out of it.
    auto *motionIn = find<QComboBox>(c.w, "overlayMotionIn");
    auto *motionInLength = find<QDoubleSpinBox>(c.w, "overlayMotionInLength");
    auto *titleIn = find<QComboBox>(c.w, "titleMotionIn");
    CHECK(motionIn && motionIn->isEnabled() && titleIn && !titleIn->isEnabled());
    const auto insetX = [&]() -> std::optional<float> {
        for (const auto &d : c.w->viewport()->Insets())
            if (d.clipId == clipId && d.rgba)
                return d.look.centerX;
        return std::nullopt;
    };
    CHECK(seekTo(c, 500));
    std::optional<float> restX;
    CHECK(waitFor([&] { return (restX = insetX()).has_value(); }));
    if (motionIn && motionInLength && restX) {
        motionInLength->setValue(1.0);
        motionIn->setCurrentIndex(1); // slide in from the left
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->motion.in.kind == inset::Motion::Kind::Slide &&
              clip->motion.in.side == inset::Motion::Side::Left && clip->motion.in.ms == 1000);
        CHECK(waitFor([&] {
            const std::optional<float> x = insetX();
            return x && *x < *restX - 0.01f;
        }));
    }
    key(c, Qt::Key_Escape);
}

// A flat video dropped on the main track: a main clip of its own, drawn as
// a full-frame layer; the 360-only panels say they don't apply, and the
// Reframe section offers Fit instead.
void testFlatMainClip(const Ctx &c)
{
    if (auto *sidebar = c.w->findChild<SettingsSidebar *>())
        sidebar->setCurrentIndex(SettingsSidebar::VideoTab); // Reframe's fit is looked at
    const int before = c.timeline->count();
    emit c.timelineWidget->clipFilesDropped({c.mp4}, before);
    CHECK(c.timeline->count() == before + 1);
    if (c.timeline->count() != before + 1)
        return;
    const ClipItem &flat = c.timeline->clipAt(before);
    const int id = flat.id;
    CHECK(flat.flat && flat.sourceWidth == 320 && flat.sourceHeight == 180);
    CHECK(c.project->mediaPool()->item(c.mp4) &&
          c.project->mediaPool()->item(c.mp4)->kind == MediaItem::Kind::Video);
    const qint64 start = c.timeline->clipToTimeline(before, 0);
    CHECK(seekTo(c, start + 500));
    CHECK(waitFor([&] {
        for (const auto &d : c.w->viewport()->Insets())
            if (d.clipId == id && d.rgba && d.look.width == 1.0f)
                return true;
        return false;
    }));
    emit c.timelineWidget->clipSelected(id);
    auto *stab = find<SettingsPanel>(c.w, "stabilizationPanel");
    auto *privacy = find<SettingsPanel>(c.w, "privacyPanel");
    auto *stitching = find<SettingsPanel>(c.w, "stitchingPanel");
    CHECK(stab && !stab->isApplicable() && privacy && !privacy->isApplicable());
    CHECK(stitching && !stitching->isApplicable());
    auto *fit = find<QComboBox>(c.w, "reframeFitCombo");
    CHECK(fit && fit->isVisibleTo(c.w) && fit->currentIndex() == 0);
    if (fit)
        emit fit->activated(1);
    CHECK(c.timeline->clipById(id)->fit == ClipItem::Fit::Fill);
    // Locked in place: the viewport doesn't let it be picked up and dragged.
    for (const auto &d : c.w->viewport()->Insets())
        if (d.clipId == id)
            CHECK(d.locked);
    // Its colour grade reaches the picture, paused (the frame doesn't change).
    ColorGrade grey;
    grey.saturation = -100.0f;
    c.timeline->setClipColor(id, grey);
    CHECK(waitFor([&] {
        for (const auto &d : c.w->viewport()->Insets())
            if (d.clipId == id && d.colorGrade.adjust == grey.packed())
                return true;
        return false;
    }));
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    key(c, Qt::Key_T); // nothing to track on a flat clip
    CHECK(!c.w->viewport()->BoxSelectMode());
#endif
    // Back on a 360 clip, everything applies again.
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(0).id);
    CHECK(stab && stab->isApplicable() && fit && !fit->isVisibleTo(c.w));
    CHECK(stitching && stitching->isApplicable());
    c.timeline->removeClip(id);
    settle(c);
}

// The Media tab's preview: a file plays in the viewport in the timeline's
// place, without going on the timeline -- by the play button on its picture,
// Space in the list, or previewRequested -- and the player bar's keys move in
// it. Esc, the player bar's button, a click on the timeline or an edit
// bring the timeline back where it was. A flat video's picture is its
// layer; an audio file has none. Looking around writes no keys.
void testMediaPreview(const Ctx &c)
{
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *row = find<QWidget>(c.w, "playerSourceRow");
    auto *label = find<QLabel>(c.w, "playerSourceLabel");
    auto *back = find<QToolButton>(c.w, "playerBackToTimelineButton");
    auto *time = find<QToolButton>(c.w, "playerTime");
    auto *bar = find<PlayerBar>(c.w, "playerBar");
    if (!panel || !row || !label || !back || !time || !bar)
        return;
    const QString clipC = QDir(c.dir).filePath(QStringLiteral("VID_20260101_130000_00_003.insv"));
    writeFile(clipC);
    emit panel->filesDropped({clipC});
    MediaPool *pool = c.project->mediaPool();
    CHECK(waitFor([&] { return pool->contains(clipC); }));
    CHECK(seekTo(c, 1500));
    settle(c);
    const int clips = c.timeline->count();
    // A key at the timeline's playhead, for K / Shift+K in the preview below.
    QAction *undoKey = action(c, "undoAction");
    const int keysBefore = c.timeline->clipAt(0).reframe.count();
    c.timeline->upsertClipReframeKey(c.timeline->clipAt(0).id,
                                     c.timeline->clipAt(0).sourceAtLocalMs(1500),
                                     {0.5f, 0.0f, 0.0f, 1.2});
    settle(c);
    const auto shows = [&](qint64 ms, qint64 durationMs, double fps) {
        return time->text() == PlayerBar::formatTime(ms, fps) + QStringLiteral(" / ") +
                                   PlayerBar::formatTime(durationMs, fps);
    };

    // A 360 clip not on the timeline: it plays, the timeline stays.
    // Media information is about it meanwhile.
    auto *info = find<MediaInfoPanel>(c.w, "mediaInfoPanel");
    const auto infoNames = [&](const QString &path) {
        for (const QLabel *l : info->findChildren<QLabel *>())
            if (l->text() == QFileInfo(path).fileName())
                return true;
        return false;
    };
    const QString clipScope = info ? info->scope() : QString();
    emit panel->previewRequested(clipC);
    CHECK(waitFor([&] { return wasOpened(clipC); }));
    CHECK(info && info->scope() == QLatin1String("Previewed file") && infoNames(clipC));
    CHECK(row->isVisibleTo(c.w) && label->text().contains(QFileInfo(clipC).fileName()));
    CHECK(waitFor([&] { return time->text().endsWith(PlayerBar::formatTime(kClipMs, kFps)); }));
    const QString started = time->text();
    CHECK(waitFor([&] { return time->text() != started; })); // playing
    emit panel->previewRequested(clipC);                     // again: pause
    CHECK(c.timelineWidget->playhead() == 1500 && c.timeline->count() == clips);
    // The playback keys move in the file.
    key(c, Qt::Key_Home);
    CHECK(waitFor([&] { return shows(0, kClipMs, kFps); }));
    key(c, Qt::Key_Right);
    CHECK(waitFor([&] { return shows(std::llround(std::ceil(1000.0 / kFps)), kClipMs, kFps); }));
    key(c, Qt::Key_End);
    CHECK(waitFor([&] { return shows(kClipMs, kClipMs, kFps); }));
    CHECK(c.timelineWidget->playhead() == 1500);
    // Its camera's mark: Ctrl+Up goes to it.
    key(c, Qt::Key_Up, Qt::ControlModifier);
    CHECK(waitFor([&] { return shows(kSourceCameraMarkMs, kClipMs, kFps); }));
    // A screenshot is of the file, at its time.
    CHECK(screenshotName(c).startsWith(QFileInfo(clipC).completeBaseName() + "_00m"));
    CHECK(row->isVisibleTo(c.w));
    // Looking around is only looking: no key, even armed.
    const int keys = c.timeline->clipAt(0).reframe.count();
    key(c, Qt::Key_A);
    emit c.w->viewport()->lookCommitted();
    key(c, Qt::Key_A);
    CHECK(c.timeline->clipAt(0).reframe.count() == keys && row->isVisibleTo(c.w));
    // Nor do the keyframe keys and buttons: they'd act on the timeline's
    // clip, with the view from before the preview. They say so, and the
    // preview stays. A view typed into the Reframe panel is only looking too.
    auto *notice = find<QLabel>(c.w, "editNotice");
    auto *deleteKey = find<QToolButton>(c.w, "reframeDeleteKeyButton");
    auto *deleteAll = find<QToolButton>(c.w, "reframeDeleteAllButton");
    auto *reframePanel = c.w->findChild<ReframePanel *>();
    const auto refused = [&](const std::function<void()> &act) {
        if (notice)
            notice->clear();
        act();
        CHECK(row->isVisibleTo(c.w));
        CHECK(c.timeline->clipAt(0).reframe.count() == keys && keys > 0);
        CHECK(notice && notice->text().contains(QLatin1String("takes no keyframes")));
    };
    refused([&] { key(c, Qt::Key_K); });
    refused([&] { key(c, Qt::Key_K, Qt::ShiftModifier); });
    refused([&] { key(c, Qt::Key_K, Qt::ControlModifier | Qt::ShiftModifier); });
    // (The buttons are off: with the video selected there's no clip.)
    CHECK(deleteKey && deleteAll && !deleteKey->isEnabled() && !deleteAll->isEnabled());
    CHECK(reframePanel);
    if (reframePanel) {
        key(c, Qt::Key_A);
        emit reframePanel->poseEdited({0.25f, 0.1f, 0.0f, 1.0});
        key(c, Qt::Key_A);
        CHECK(c.timeline->clipAt(0).reframe.count() == keys && row->isVisibleTo(c.w));
        refused([&] { emit reframePanel->pasteKeyframeRequested(); });
    }
    // Esc: the timeline again, where it was.
    key(c, Qt::Key_Escape);
    CHECK(!row->isVisibleTo(c.w));
    CHECK(info && info->scope() == clipScope && !infoNames(clipC));
    CHECK(waitFor([&] {
        return time->text().startsWith(PlayerBar::formatTime(1500, bar->frameRate()) +
                                       QStringLiteral(" / "));
    }));
    CHECK(c.timelineWidget->playhead() == 1500);
    if (undoKey) {
        undoKey->trigger(); // the key set for the test
        CHECK(c.timeline->clipAt(0).reframe.count() == keysBefore);
    }

    // A flat video: its picture is a full-frame layer. A click on the
    // timeline goes back to it.
    emit panel->previewRequested(c.mp4);
    CHECK(waitFor([&] {
        for (const auto &d : c.w->viewport()->Insets())
            if (d.rgba && d.look.width == 1.0f)
                return true;
        return false;
    }));
    CHECK(row->isVisibleTo(c.w) && label->text().contains(QFileInfo(c.mp4).fileName()));
    CHECK(screenshotName(c).startsWith(QFileInfo(c.mp4).completeBaseName() + "_00m"));
    emit c.timelineWidget->seekRequested(500);
    CHECK(!row->isVisibleTo(c.w));
    CHECK(waitFor([&] { return c.timelineWidget->playhead() == 500; }));

    // An audio file, by Space on its row; the player bar's button back.
    MediaPoolList *list = panel->list();
    QTreeWidgetItem *wavItem = nullptr;
    for (int i = 0; i < list->topLevelItemCount(); ++i)
        for (int j = 0; j < list->topLevelItem(i)->childCount(); ++j)
            if (list->topLevelItem(i)->child(j)->data(0, MediaPoolPanel::PathRole) == c.wav)
                wavItem = list->topLevelItem(i)->child(j);
    CHECK(wavItem);
    if (wavItem) {
        list->setCurrentItem(wavItem);
        list->setFocus();
        key(c, Qt::Key_Space);
        CHECK(row->isVisibleTo(c.w) && label->text().contains(QFileInfo(c.wav).fileName()));
        CHECK(screenshotName(c).isEmpty()); // no picture
        key(c, Qt::Key_Space);              // pause
        back->click();
        CHECK(!row->isVisibleTo(c.w));
        CHECK(!list->hasFocus()); // Space plays the timeline again
    }

    // The play button on a file's picture. M / Shift+M then mark the file,
    // not the timeline, and the preview stays -- through their undo too.
    // A clip made from the file takes its marks, a copy of them.
    QTreeWidgetItem *clipItem = nullptr;
    for (int i = 0; i < list->topLevelItemCount(); ++i)
        for (int j = 0; j < list->topLevelItem(i)->childCount(); ++j)
            if (list->topLevelItem(i)->child(j)->data(0, MediaPoolPanel::PathRole) == clipC)
                clipItem = list->topLevelItem(i)->child(j);
    CHECK(clipItem);
    QAction *undo = action(c, "undoAction");
    if (clipItem && undo) {
        list->scrollToItem(clipItem);
        const QRect r = list->visualItemRect(clipItem);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                          list->thumbRect(r).center());
        CHECK(row->isVisibleTo(c.w) && label->text().contains(QFileInfo(clipC).fileName()));
        emit panel->previewRequested(clipC); // pause
        const auto fileMarks = [&] {
            const MediaItem *m = pool->item(clipC);
            return m ? m->marks : QList<qint64>();
        };
        const int timelineMarks = c.timeline->clipAt(0).marks.size();
        const qint64 mark = std::llround(std::ceil(1000.0 / kFps));
        key(c, Qt::Key_Home);
        key(c, Qt::Key_Right);
        CHECK(waitFor([&] { return shows(mark, kClipMs, kFps); }));
        key(c, Qt::Key_M);
        CHECK(row->isVisibleTo(c.w));
        CHECK(fileMarks() == QList<qint64>{mark});
        CHECK(c.timeline->clipAt(0).marks.size() == timelineMarks);
        key(c, Qt::Key_Home);
        key(c, Qt::Key_Down, Qt::ControlModifier); // back to it
        CHECK(waitFor([&] { return shows(mark, kClipMs, kFps); }));
        settle(c);
        key(c, Qt::Key_M, Qt::ShiftModifier);
        CHECK(fileMarks().isEmpty() && row->isVisibleTo(c.w));
        settle(c);
        undo->trigger();
        CHECK(fileMarks() == QList<qint64>{mark});
        CHECK(row->isVisibleTo(c.w) && label->text().contains(QFileInfo(clipC).fileName()));
        CHECK(waitFor([&] { return shows(mark, kClipMs, kFps); }));
        settle(c);
        emit panel->addToTimelineRequested({clipC});
        CHECK(c.timeline->count() == clips + 1);
        if (c.timeline->count() == clips + 1) {
            CHECK(c.timeline->clipAt(clips).marks == QList<qint64>{mark});
            settle(c);
            pool->removeMark(clipC, mark);
            CHECK(fileMarks().isEmpty() && c.timeline->clipAt(clips).marks == QList<qint64>{mark});
            settle(c);
            undo->trigger(); // the mark
            undo->trigger(); // the clip
        }
        settle(c);
        undo->trigger(); // the file's mark
        CHECK(fileMarks().isEmpty());
        settle(c);
    }
    CHECK(c.timeline->count() == clips);
    pool->remove({clipC});
    settle(c);
}

// The Transitions tab's "Add at the nearest cut": a crossfade at the cut
// nearest the playhead, selected, the Transition tab showing it -- why it
// doesn't play with no footage past the trims, its duration edited there;
// Delete removes it, undo puts it back, a click on a clip deselects it.
void testTransition(const Ctx &c)
{
    QAction *undo = action(c, "undoAction");
    CHECK(find<QWidget>(c.w, "transitionsPanel") && c.timeline->count() == 2);
    if (!undo || c.timeline->count() != 2)
        return;
    settle(c);
    CHECK(seekTo(c, kClipMs - 300));
    if (auto *bar = c.w->findChild<SettingsSidebar *>())
        bar->setCurrentIndex(SettingsSidebar::ColourTab); // what a clip brings back below
    trigger(c, "transitionAddAction");
    const int left = c.timeline->clipAt(0).id;
    const Transition *t = c.timeline->transitionAfter(left);
    CHECK(t && t->durationMs == Transition::kDefaultMs && c.timeline->transitions().size() == 1);
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::TransitionTab);
    auto *duration = find<QDoubleSpinBox>(c.w, "transitionDuration");
    auto *note = find<QLabel>(c.w, "transitionNote");
    CHECK(duration && duration->isEnabled() && std::abs(duration->value() - 1.0) < 1e-6);
    // Untrimmed clips: no footage past the cut, so it doesn't play.
    CHECK(note && note->isVisibleTo(c.w) &&
          note->text().startsWith(QStringLiteral("Doesn't play")));
    // With room past the trims, it plays in full.
    settle(c);
    c.timeline->setClipTrimOut(left, kClipMs - 1000);
    c.timeline->setClipTrimIn(c.timeline->clipAt(1).id, 1000);
    CHECK(note && !note->isVisibleTo(c.w));
    settle(c);
    if (duration)
        duration->setValue(1.5);
    t = c.timeline->transitionAfter(left);
    CHECK(t && t->durationMs == 1500);
    CHECK(c.timeline->transitionSpan(*t).durationMs == 1500);
    // A dip to black put on the same cut replaces it, keeping its length.
    emit c.timelineWidget->transitionDropped(left, QStringLiteral("dipToBlack"));
    t = c.timeline->transitionAfter(left);
    CHECK(t && t->type == Transition::Type::DipToBlack && t->durationMs == 1500);
    CHECK(c.timeline->transitions().size() == 1);

    settle(c);
    key(c, Qt::Key_Delete); // the selected transition, not a clip or key
    CHECK(c.timeline->transitions().isEmpty() && c.timeline->count() == 2);
    CHECK(duration && !duration->isEnabled());
    undo->trigger();
    CHECK(c.timeline->transitions().size() == 1);
    // Clicking a clip selects it instead.
    const int leftNow = c.timeline->clipAt(0).id; // undo gave the clips new ids
    emit c.timelineWidget->transitionSelected(leftNow);
    CHECK(duration && duration->isEnabled());
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::TransitionTab);
    // (Clips picked with a rectangle or Ctrl leave the tab alone.)
    emit c.timelineWidget->clipSelectionChanged({c.timeline->clipAt(1).id}, {});
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::TransitionTab);
    emit c.timelineWidget->clipSelected(c.timeline->clipAt(0).id);
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::ColourTab);
    CHECK(duration && !duration->isEnabled());
    key(c, Qt::Key_Escape);
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::ColourTab);

    // Back as it was: no transition, the clips untrimmed.
    settle(c);
    c.timeline->removeTransition(leftNow);
    c.timeline->clearClipTrim(c.timeline->clipAt(0).id);
    c.timeline->clearClipTrim(c.timeline->clipAt(1).id);
    settle(c);
}

// The Overlays tab's "Add to timeline": a title at the playhead, selected, the
// Overlay tab showing its text; typing there edits it (the K shortcut
// doesn't set a key), the picture reaches the viewport, and Duration sets
// its length.
void testTitle(const Ctx &c)
{
    CHECK(find<QWidget>(c.w, "titlesPanel"));
    // How to use each of the left sidebar's tile pages: behind its info icon.
    for (const char *name : {"titlesPanelInfo", "transitionsPanelInfo", "effectsPanelInfo"}) {
        auto *info = find<QToolButton>(c.w, name);
        CHECK(info && !info->isHidden());
        if (!info)
            continue;
        info->click();
        QWidget *popup = QApplication::activePopupWidget();
        CHECK(popup && popup->objectName() == QLatin1String("infoPopup"));
        if (!popup)
            continue;
        auto *text = popup->findChild<QLabel *>(QStringLiteral("infoText"));
        CHECK(text && text->text().startsWith(QLatin1String("Drag a")));
        QTest::keyClick(popup, Qt::Key_Escape);
        CHECK(!QApplication::activePopupWidget());
    }
    CHECK(seekTo(c, 500));
    trigger(c, "titleAddToTimelineAction");
    int clipId = 0;
    for (int i = 0; i < c.timeline->trackCount(); ++i)
        for (const TrackClip &tc : c.timeline->trackAt(i).clips)
            if (tc.isTitle())
                clipId = tc.id;
    const TrackClip *clip = c.timeline->trackClipById(clipId);
    CHECK(clip && clip->startMs == 500 && clip->title->text == QStringLiteral("Title"));
    if (!clip)
        return;
    // The settings sidebar is on the Overlay tab.
    auto *sidebar = c.w->findChild<SettingsSidebar *>();
    CHECK(sidebar && sidebar->currentIndex() == SettingsSidebar::TitleTab);
    auto *text = find<QPlainTextEdit>(c.w, "titleText");
    CHECK(text && text->isVisibleTo(c.w) && text->toPlainText() == QStringLiteral("Title"));
    CHECK(waitFor([&] {
        for (const auto &d : c.w->viewport()->Insets())
            if (d.clipId == clipId && d.rgba && d.width > d.height)
                return true;
        return false;
    }));
    if (text) {
        text->setFocus();
        text->moveCursor(QTextCursor::End);
        key(c, Qt::Key_K);
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->title->text == QStringLiteral("Titlek") && clip->insetKeys.isEmpty());
        text->clearFocus();
    }
    // Its duration, from the tab: the start stays, the end moves.
    auto *duration = find<QDoubleSpinBox>(c.w, "titleDuration");
    CHECK(duration && std::abs(duration->value() - 5.0) < 1e-6);
    if (duration)
        duration->setValue(8.0);
    clip = c.timeline->trackClipById(clipId);
    CHECK(clip && clip->startMs == 500 && clip->timelineDurationMs() == 8000);
    // Left-aligned from the Text section: the text stays where it was (its
    // position becomes the text's left edge), and one undo puts both back.
    auto *left = find<QPushButton>(c.w, "titleAlignLeft");
    QAction *undo = action(c, "undoAction");
    if (clip && left && undo) {
        settle(c);
        const float x0 = clip->look.centerX;
        left->click();
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->title->align == title::Align::Left && clip->look.centerX < x0 - 0.01f);
        undo->trigger();
        clip = nullptr; // undo rebuilds the timeline, ids included
        for (int i = 0; i < c.timeline->trackCount(); ++i)
            for (const TrackClip &tc : c.timeline->trackAt(i).clips)
                if (tc.isTitle())
                    clip = &tc;
        CHECK(clip && clip->title->align == title::Align::Centre && clip->look.centerX == x0);
        if (clip)
            clipId = clip->id;
    }
    // An animation from the Animation section: on the clip, one undo step.
    auto *motionIn = find<QComboBox>(c.w, "titleMotionIn");
    if (clip && motionIn && undo) {
        emit c.w->viewport()->insetPressed(clipId); // the undo let go of the selection
        settle(c);
        motionIn->setCurrentIndex(1); // slide in from the left
        clip = c.timeline->trackClipById(clipId);
        CHECK(clip && clip->motion.in.kind == inset::Motion::Kind::Slide &&
              clip->motion.in.side == inset::Motion::Side::Left);
        undo->trigger();
        clip = nullptr;
        for (int i = 0; i < c.timeline->trackCount(); ++i)
            for (const TrackClip &tc : c.timeline->trackAt(i).clips)
                if (tc.isTitle())
                    clip = &tc;
        CHECK(clip && clip->motion.isNone());
        if (clip)
            clipId = clip->id;
    }
    // The Picture in picture tab shows overlay videos only.
    auto *overlayX = find<QDoubleSpinBox>(c.w, "overlayDuration");
    CHECK(overlayX && !overlayX->isEnabled());
    c.timeline->removeTrackClip(clipId);
    settle(c);
}

// The Overlays tab's ready-made titles: a tile per preset, dragged out as its
// id; adding one, by the tab or by a drop, gives an ordinary title with the
// preset's style and place. A date tile writes the clip's recording date,
// where its file says.
void testTitlePresets(const Ctx &c)
{
    const QList<titlepresets::Preset> &presets = titlepresets::all();
    auto *list = find<QListWidget>(c.w, "titleList");
    CHECK(list && list->count() == presets.size());
    if (!list || list->count() != presets.size())
        return;
    const auto titles = [&c] {
        QList<const TrackClip *> out;
        for (int i = 0; i < c.timeline->trackCount(); ++i)
            for (const TrackClip &tc : c.timeline->trackAt(i).clips)
                if (tc.isTitle())
                    out << &tc;
        return out;
    };
    const auto added = [&](const titlepresets::Preset &p, qint64 atMs) {
        const QList<const TrackClip *> all = titles();
        const TrackClip *clip = all.size() == 1 ? all.front() : nullptr;
        CHECK(clip && clip->startMs == atMs && clip->look == p.look.clamped());
        CHECK(clip && clip->title->align == p.style.align && clip->title->box == p.style.box &&
              clip->title->shadow == p.style.shadow && clip->title->outline == p.style.outline);
        return clip;
    };
    for (int row = 0; row < list->count(); ++row) {
        const titlepresets::Preset &p = presets[row];
        CHECK(p.style == p.style.clamped() && p.look == p.look.clamped());
        std::unique_ptr<QMimeData> mime(list->model()->mimeData({list->model()->index(row, 0)}));
        CHECK(mime && mime->data(QString::fromLatin1(title::kMimeType)) == p.id.toLatin1());
    }

    // An animated tile plays while the mouse is over it, and is back at
    // rest when it leaves; a still one stays as it is.
    {
        const auto tileImage = [list](int row) {
            return list->item(row)->icon().pixmap(list->iconSize()).toImage();
        };
        // Only a tile on screen plays: the Overlays tab showing.
        TabSidebar *sources = nullptr;
        for (QObject *o = list; o && !sources; o = o->parent())
            sources = qobject_cast<TabSidebar *>(o);
        const int tabBefore = sources ? sources->currentIndex() : 0;
        const bool openBefore = sources && sources->isOpen();
        if (sources) {
            sources->setOpen(true);
            sources->setCurrentIndex(1); // Media, Titles, Transitions
        }
        settle(c);
        CHECK(list->isVisible());
        const int sliding =
            int(titlepresets::find(QStringLiteral("lower-third-slide")) - presets.data());
        const QImage rest = tileImage(sliding);
        const auto pointAt = [list](int row) {
            QCursor::setPos(
                list->viewport()->mapToGlobal(list->visualItemRect(list->item(row)).center()));
        };
        list->scrollToItem(list->item(sliding));
        pointAt(sliding);
        emit list->itemEntered(list->item(sliding));
        QTest::qWait(100); // sliding in
        const QImage early = tileImage(sliding);
        // A Leave while still on it changes nothing (it keeps sliding); off
        // it, the tile rests.
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(list->viewport(), &leave);
        QTest::qWait(150);
        CHECK(early != rest && tileImage(sliding) != early && tileImage(sliding) != rest);
        QCursor::setPos(c.w->mapToGlobal(QPoint(c.w->width() / 2, c.w->height() / 2)));
        QTest::qWait(100);
        CHECK(tileImage(sliding) == rest);
        const QImage plain = tileImage(0);
        list->scrollToItem(list->item(0));
        pointAt(0);
        emit list->itemEntered(list->item(0));
        QTest::qWait(150);
        CHECK(tileImage(0) == plain);
        QCoreApplication::sendEvent(list->viewport(), &leave);
        if (sources) {
            sources->setCurrentIndex(tabBefore);
            sources->setOpen(openBefore);
        }
    }

    // From the tab, at the playhead.
    CHECK(seekTo(c, 500));
    const titlepresets::Preset *lower = titlepresets::find(QStringLiteral("lower-third"));
    CHECK(lower);
    if (!lower)
        return;
    list->setCurrentRow(int(lower - presets.data()));
    trigger(c, "titleAddToTimelineAction");
    const TrackClip *clip = added(*lower, 500);
    CHECK(clip && clip->title->text == lower->style.text);
    if (clip)
        c.timeline->removeTrackClip(clip->id);

    // Dropped on the timeline; a date tile's date is a field (the clip's
    // under it, moment by moment).
    const titlepresets::Preset *date = titlepresets::find(QStringLiteral("date-place"));
    CHECK(date);
    if (!date)
        return;
    emit c.timelineWidget->titleDropped(0, 700, date->id);
    clip = added(*date, 700);
    camera::MediaInfo info;
    std::string err;
    const QDateTime recorded =
        camera::ProbeMediaInfo(c.timeline->clipAt(0).sourcePath.toStdString(), info, err)
            ? recordedTime(info)
            : QDateTime();
    CHECK(clip && clip->title->text == QStringLiteral("{date}\nPlace"));
    if (clip)
        c.timeline->removeTrackClip(clip->id);

    // A clock: its field kept in the text; the Text section says when the
    // clip under it doesn't know its recording time.
    const titlepresets::Preset *clock = titlepresets::find(QStringLiteral("clock"));
    CHECK(clock);
    if (!clock)
        return;
    emit c.timelineWidget->titleDropped(0, 700, clock->id);
    clip = added(*clock, 700);
    CHECK(clip && clip->title->text == QStringLiteral("{time}"));
    auto *note = c.w->findChild<QLabel *>(QStringLiteral("titleClockNote"));
    CHECK(note && note->isHidden() == recorded.isValid());
    CHECK(note && (recorded.isValid() || note->text().startsWith(QStringLiteral("Clip"))));
    if (clip)
        c.timeline->removeTrackClip(clip->id);

    // An id this build doesn't know: the plain title.
    emit c.timelineWidget->titleDropped(0, 700, QStringLiteral("no-such-tile"));
    clip = added(presets.front(), 700);
    CHECK(clip && clip->title->text == QStringLiteral("Title"));
    if (clip)
        c.timeline->removeTrackClip(clip->id);
    settle(c);
}

// The Overlays tab's gauges: a tile per preset, dragged out as its id;
// adding one gives a gauge with the preset's kind and place, in the
// system's units, and the Overlay tab shows its Gauge section in the place of
// Text and Look -- and the title's again for a title.
void testGaugePresets(const Ctx &c)
{
    const QList<titlepresets::GaugePreset> &presets = titlepresets::gauges();
    auto *list = find<QListWidget>(c.w, "gaugeList");
    CHECK(list && list->count() == presets.size());
    if (!list || list->count() != presets.size())
        return;
    for (int row = 0; row < list->count(); ++row) {
        const titlepresets::GaugePreset &p = presets[row];
        CHECK(p.style == p.style.clamped() && p.look == p.look.clamped());
        CHECK(!titlepresets::find(p.id)); // never a title's id
        std::unique_ptr<QMimeData> mime(list->model()->mimeData({list->model()->index(row, 0)}));
        CHECK(mime && mime->data(QString::fromLatin1(title::kMimeType)) == p.id.toLatin1());
    }
    const auto gauges = [&c] {
        QList<const TrackClip *> out;
        for (int i = 0; i < c.timeline->trackCount(); ++i)
            for (const TrackClip &tc : c.timeline->trackAt(i).clips)
                if (tc.isGauge())
                    out << &tc;
        return out;
    };
    const titlepresets::GaugePreset *bar = titlepresets::findGauge("gauge-altitude-bar");
    CHECK(bar);
    if (!bar)
        return;
    emit c.timelineWidget->titleDropped(0, 900, bar->id);
    settle(c);
    const QList<const TrackClip *> added = gauges();
    const TrackClip *clip = added.size() == 1 ? added.front() : nullptr;
    CHECK(clip && clip->startMs == 900 && clip->look == bar->look.clamped());
    CHECK(clip && clip->gauge->kind == gauge::Kind::Bar &&
          clip->gauge->reads == gauge::Reads::Altitude &&
          clip->gauge->units == title::defaultUnits() &&
          clip->gauge->max ==
              gauge::defaultRange(gauge::Kind::Bar, gauge::Reads::Altitude, title::defaultUnits())
                  .max);
    auto *gaugePanel = c.w->findChild<GaugePanel *>(QStringLiteral("gaugePanel"));
    auto *textPanel = c.w->findChild<QWidget *>(QStringLiteral("titleTextPanel"));
    CHECK(gaugePanel && textPanel && !gaugePanel->isHidden() && textPanel->isHidden());
    // The clip under it has no GPS: the section says so.
    auto *note = c.w->findChild<QLabel *>(QStringLiteral("gaugeNote"));
    CHECK(note && !note->isHidden() && note->text().startsWith(QStringLiteral("Clip")));
    // Another kind: its own scale and rows, and a note about what it reads
    // -- the stand-in clips have neither GPS nor motion.
    auto *kind = c.w->findChild<QComboBox *>(QStringLiteral("gaugeKind"));
    auto *maxBox = c.w->findChild<QDoubleSpinBox *>(QStringLiteral("gaugeMax"));
    auto *reads = c.w->findChild<QWidget *>(QStringLiteral("gaugeReads"));
    CHECK(kind && kind->count() == 6 && maxBox && reads);
    const auto pick = [&](gauge::Kind k) {
        kind->setCurrentIndex(int(k));
        emit kind->activated(int(k));
        settle(c);
        return c.timeline->trackClipById(clip->id)->gauge;
    };
    if (kind && maxBox && reads && clip) {
        const std::optional<gauge::Style> lean = pick(gauge::Kind::Lean);
        CHECK(lean && lean->kind == gauge::Kind::Lean && lean->max == 60.0 && lean->min == -60.0);
        CHECK(!maxBox->isHidden() && reads->isHidden());
        CHECK(note && note->text().contains(QStringLiteral("no motion data")) &&
              !note->text().contains(QStringLiteral("GPS")));
        maxBox->setValue(45.0);
        CHECK(c.timeline->trackClipById(clip->id)->gauge->min == -45.0);
        const std::optional<gauge::Style> g = pick(gauge::Kind::GForce);
        CHECK(g && g->max == 1.0 && g->min == -1.0 && maxBox->decimals() == 2);
        maxBox->setValue(0.5);
        CHECK(c.timeline->trackClipById(clip->id)->gauge->max == 0.5);
        const std::optional<gauge::Style> route = pick(gauge::Kind::Route);
        CHECK(route && route->kind == gauge::Kind::Route && maxBox->isHidden() &&
              reads->isHidden());
        CHECK(note && note->text().contains(QStringLiteral("no GPS")));
        // Seen ahead by default, how far a setting; the whole trip has none.
        auto *view = c.w->findChild<QComboBox *>(QStringLiteral("gaugeRouteView"));
        auto *ahead = c.w->findChild<QDoubleSpinBox *>(QStringLiteral("gaugeAhead"));
        CHECK(view && ahead && !view->isHidden() && !ahead->isHidden());
        CHECK(route->routeView == gauge::RouteView::Ahead && route->aheadS == 90.0);
        if (view && ahead) {
            ahead->setValue(120.0);
            CHECK(c.timeline->trackClipById(clip->id)->gauge->aheadS == 120.0);
            view->setCurrentIndex(int(gauge::RouteView::Trip));
            emit view->activated(int(gauge::RouteView::Trip));
            settle(c);
            CHECK(c.timeline->trackClipById(clip->id)->gauge->routeView == gauge::RouteView::Trip);
            CHECK(ahead->isHidden());
        }
    }
    // Edited from the section: the gauge on the timeline.
    if (kind && clip) {
        kind->setCurrentIndex(0);
        emit kind->activated(0);
        CHECK(c.timeline->trackClipById(clip->id)->gauge->kind == gauge::Kind::Dial);
        CHECK(c.timeline->trackClipById(clip->id)->gauge->min == 0.0); // a scale from 0 again
    }
    // A title: Text and Look back.
    emit c.timelineWidget->titleDropped(0, 900 + title::kDefaultSpanMs, QStringLiteral("plain"));
    settle(c);
    CHECK(gaugePanel && textPanel && gaugePanel->isHidden() && !textPanel->isHidden());
    for (const TrackClip *g : gauges())
        c.timeline->removeTrackClip(g->id);
    for (int i = 0; i < c.timeline->trackCount(); ++i)
        for (const TrackClip &tc : c.timeline->trackAt(i).clips)
            if (tc.isTitle()) {
                c.timeline->removeTrackClip(tc.id);
                break;
            }
    settle(c);
}

// A second overlay track: the selected overlay's Bring forward puts its
// track above the other (the first overlay track draws on top).
void testOverlayLayers(const Ctx &c)
{
    const auto overlayTracks = [&c] {
        QList<int> ids;
        for (int i = 0; i < c.timeline->trackCount(); ++i)
            if (c.timeline->trackAt(i).kind == Track::Kind::Video)
                ids << c.timeline->trackAt(i).id;
        return ids;
    };
    settle(c);
    trigger(c, "addOverlayTrackAction");
    const QList<int> before = overlayTracks();
    CHECK(before.size() == 2);
    if (before.size() != 2)
        return;
    emit c.timelineWidget->videoFilesDropped({c.mp4}, before.last(), 0);
    const Track *t = track(c, before.last());
    CHECK(t && t->clips.size() == 1);
    if (!t || t->clips.isEmpty())
        return;
    emit c.timelineWidget->trackClipSelected(t->clips.first().id);
    auto *forward = find<QAbstractButton>(c.w, "overlayBringForward");
    auto *backward = find<QAbstractButton>(c.w, "overlaySendBackward");
    if (!forward || !backward)
        return;
    CHECK(forward->isEnabled() && !backward->isEnabled());
    forward->click();
    CHECK(overlayTracks() == (QList<int>{before.last(), before.first()}));
    CHECK(!forward->isEnabled() && backward->isEnabled());
    // A folded overlay track stays folded through an undo, which rebuilds
    // the tracks.
    c.timelineWidget->setSoundCollapsed(before.first(), true);
    settle(c);
    backward->click();
    CHECK(overlayTracks() == before);
    QAction *undo = action(c, "undoAction");
    if (undo)
        undo->trigger();
    // (Asked by the tracks there now: a rebuild with new ids left the old
    // ones folded, matching no track.)
    CHECK(overlayTracks() == (QList<int>{before.last(), before.first()}));
    CHECK(c.timelineWidget->isSoundCollapsed(overlayTracks().last()));
    if (QAction *redo = action(c, "redoAction"))
        redo->trigger();
    CHECK(overlayTracks() == before);
    CHECK(c.timelineWidget->isSoundCollapsed(overlayTracks().first()));
    CHECK(!c.timelineWidget->isSoundCollapsed(overlayTracks().last()));
    c.timelineWidget->setSoundCollapsed(before.first(), false);
    key(c, Qt::Key_Escape);
}

// F11 shows only the picture and the player bar; Esc leaves.
void testFullScreen(const Ctx &c)
{
    auto *timelinePane = find<QWidget>(c.w, "timelinePane");
    if (!timelinePane)
        return;
    // The app's state, not isFullScreen(): Qt 6.12's offscreen platform
    // doesn't report the window going full screen.
    key(c, Qt::Key_F11);
    CHECK(c.w->fullScreenView());
    CHECK(!timelinePane->isVisible());
    key(c, Qt::Key_Escape);
    CHECK(!c.w->fullScreenView());
    CHECK(timelinePane->isVisible());
}

// Track subject (T): the picture takes a box instead of a look-around drag;
// Esc cancels.
void testTrackSubjectMode(const Ctx &c)
{
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    CHECK(seekTo(c, 500));
    key(c, Qt::Key_T);
    CHECK(c.w->viewport()->BoxSelectMode());
    key(c, Qt::Key_Escape);
    CHECK(!c.w->viewport()->BoxSelectMode());
#else
    (void)c;
#endif
}

// The Media menu's entries that ask for files, and File ▸ Open project….
void testMenuFileDialogs(const Ctx &c)
{
    settle(c);
    CHECK(seekTo(c, 1500));
    const int tracks = c.timeline->trackCount();
    answerFileDialog(c.wav);
    trigger(c, "addAudioAction");
    CHECK(c.timeline->trackCount() == tracks + 1);
    const int audioTrack = trackIdWhere(c, [&c](const Track &t) {
        return t.group() == Track::Group::Audio && !t.clips.isEmpty() &&
               t.clips.first().startMs == 1500;
    });
    CHECK(audioTrack != 0);

    settle(c);
    answerFileDialog(c.mp4);
    trigger(c, "addVideoAction");
    CHECK(trackIdWhere(c, [&c](const Track &t) {
              return t.kind == Track::Kind::Video && !t.clips.isEmpty() &&
                     t.clips.first().startMs == 1500;
          }) != 0);

    const QString more = QDir(c.dir).filePath(QStringLiteral("more.wav"));
    testmedia::writeWav(more.toStdString(), testmedia::kWavRate, [](int) { return 0.0; });
    answerFileDialog(more);
    trigger(c, "importFilesAction");
    CHECK(waitFor([&] { return c.project->mediaPool()->contains(more); }));

    // Open project… asks about the unsaved changes first.
    CHECK(c.project->modified());
    answerMessageBox(QStringLiteral("Discard"));
    answerFileDialog(c.project->filePath());
    const int savedTracks = [&c] {
        Project saved;
        saved.load(c.project->filePath());
        return saved.timeline()->trackCount();
    }();
    trigger(c, "openProjectAction");
    CHECK(c.timeline->trackCount() == savedTracks);
    CHECK(!c.project->modified());
}

void testViewMenu(const Ctx &c)
{
    QSettings settings = appSettings();
    trigger(c, "theme_light_Action");
    CHECK(settings.value(QStringLiteral("ui/theme")).toString() == QLatin1String("light"));
    trigger(c, "theme_ember_Action");
    CHECK(settings.value(QStringLiteral("ui/theme")).toString() == QLatin1String("ember"));

    // Preview size: a part of the project's stitch settings, undoable.
    QList<QAction *> sizes;
    for (QAction *a : c.w->findChildren<QAction *>())
        if (a->objectName().startsWith(QLatin1String("previewSize")) && a->isCheckable())
            sizes << a;
    CHECK(sizes.size() >= 2);
    for (QAction *a : sizes)
        if (!a->isChecked()) {
            const int before = c.project->previewStitch().width;
            settle(c);
            a->trigger();
            CHECK(a->isChecked());
            CHECK(c.project->previewStitch().width != before);
            if (QAction *undo = action(c, "undoAction"))
                undo->trigger();
            CHECK(c.project->previewStitch().width == before);
            break;
        }

    // Composition guides: per-user toggles, mirrors and colour in the app
    // settings (not the project), the viewport told.
    QAction *thirds = action(c, "guideThirdsAction");
    QAction *spiral = action(c, "guideGoldenSpiralAction");
    QAction *flipH = action(c, "guideFlipHAction");
    QAction *flipV = action(c, "guideFlipVAction");
    QAction *colour = action(c, "guideColourAction");
    CHECK(thirds && spiral && flipH && flipV && colour);
    if (thirds && spiral && flipH && flipV && colour) {
        EquirectViewportWindow *v = c.w->viewport();
        const EquirectViewportWindow::GuideStyle saved = v->Guides();
        const QVariant savedMask = settings.value(QStringLiteral("view/guides"));
        const QVariant savedFlipH = settings.value(QStringLiteral("view/guideFlipH"));
        const QVariant savedFlipV = settings.value(QStringLiteral("view/guideFlipV"));
        const QVariant savedColor = settings.value(QStringLiteral("view/guideColor"));
        const bool initThirds = thirds->isChecked();
        const bool initSpiral = spiral->isChecked();
        const bool initFlipH = flipH->isChecked();
        const bool initFlipV = flipV->isChecked();
        for (QAction *a : {thirds, spiral, flipH, flipV})
            if (a->isChecked())
                a->trigger();
        thirds->trigger();
        spiral->trigger();
        CHECK(thirds->isChecked() && spiral->isChecked());
        CHECK(v->Guides().mask == (guide::Thirds | guide::GoldenSpiral));
        CHECK(settings.value(QStringLiteral("view/guides")).toUInt() ==
              (guide::Thirds | guide::GoldenSpiral));
        flipH->trigger();
        CHECK(v->Guides().flipH && settings.value(QStringLiteral("view/guideFlipH")).toBool());
        flipV->trigger();
        CHECK(v->Guides().flipV && settings.value(QStringLiteral("view/guideFlipV")).toBool());
        thirds->trigger();
        CHECK(v->Guides().mask == guide::GoldenSpiral);
        spiral->trigger();
        flipH->trigger();
        flipV->trigger();
        CHECK(v->Guides().mask == 0 && !v->Guides().flipH && !v->Guides().flipV);

        whenDialog([](QWidget *w) {
            if (auto *dialog = qobject_cast<QColorDialog *>(w)) {
                dialog->setCurrentColor(QColor(255, 0, 0, 255));
                dialog->accept();
            } else {
                w->close();
            }
        });
        colour->trigger();
        CHECK(v->Guides().color[0] > 0.9f && v->Guides().color[1] < 0.1f);
        CHECK(settings.value(QStringLiteral("view/guideColor")).value<QColor>().red() == 255);

        // The guides submenu stays open while its toggles are clicked (real
        // clicks, not QAction::trigger).
        if (QMenu *menu = find<QMenu>(c.w, "compositionGuidesMenu")) {
            menu->popup(QPoint(200, 200));
            CHECK(waitFor([&] { return menu->isVisible(); }));
            const QPoint at = menu->actionGeometry(thirds).center();
            QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, at);
            CHECK(menu->isVisible() && thirds->isChecked());
            QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, at);
            CHECK(menu->isVisible() && !thirds->isChecked());
            menu->hide();
        }

        {
            const QSignalBlocker b1(thirds), b2(spiral), b3(flipH), b4(flipV);
            thirds->setChecked(initThirds);
            spiral->setChecked(initSpiral);
            flipH->setChecked(initFlipH);
            flipV->setChecked(initFlipV);
        }
        const auto restoreKey = [&settings](const char *key, const QVariant &val) {
            if (val.isValid())
                settings.setValue(QLatin1String(key), val);
            else
                settings.remove(QLatin1String(key));
        };
        restoreKey("view/guides", savedMask);
        restoreKey("view/guideFlipH", savedFlipH);
        restoreKey("view/guideFlipV", savedFlipV);
        restoreKey("view/guideColor", savedColor);
        v->SetGuides(saved);
    }
}

void testHelpAndSettingsDialogs(const Ctx &c)
{
    for (const char *name : {"shortcutHelpAction", "aboutAction", "projectSettingsAction"}) {
        bool shown = false;
        whenDialog([&shown](QWidget *w) {
            shown = qobject_cast<QDialog *>(w) != nullptr;
            w->close();
        });
        trigger(c, name);
        CHECK(waitFor([&] { return shown; }));
        if (!shown)
            std::printf("      (%s)\n", name);
    }
}

// File ▸ Save project as… and File ▸ New project…: a project folder named
// in the dialog, the project saved into it.
void fillProjectDialog(const Ctx &c, const QString &name)
{
    whenDialog([&c, name](QWidget *w) {
        auto *nameEdit = w->findChild<QLineEdit *>(QStringLiteral("projectName"));
        auto *location = w->findChild<QLineEdit *>(QStringLiteral("projectLocation"));
        CHECK(nameEdit && location);
        if (nameEdit && location) {
            nameEdit->setText(name);
            location->setText(c.dir);
        }
        if (auto *dialog = qobject_cast<QDialog *>(w))
            dialog->accept();
    });
}

void testSaveAs(const Ctx &c)
{
    // One that fails says why and leaves no folder, so the name is free.
    const QString lut = c.dir + "/unreadable.cube";
    {
        QFile f(lut);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("LUT_3D_SIZE 2\n") > 0);
    }
    const ColorGrade before = c.timeline->clipAt(0).color;
    ColorGrade g = before;
    g.lut = lut;
    c.timeline->setClipColor(c.timeline->clipAt(0).id, g);
    // Not checked: root can read anything, and on Windows Qt can't make a
    // file unreadable.
    QFile::setPermissions(lut, QFile::Permissions());
    if (!QFileInfo(lut).isReadable()) {
        const QString was = c.project->filePath();
        QString message;
        whenDialog([&c, &message](QWidget *w) {
            auto *nameEdit = w->findChild<QLineEdit *>(QStringLiteral("projectName"));
            auto *location = w->findChild<QLineEdit *>(QStringLiteral("projectLocation"));
            CHECK(nameEdit && location);
            nameEdit->setText(QStringLiteral("Ride"));
            location->setText(c.dir);
            answerMessageBox(QStringLiteral("OK"), {}, nullptr, &message);
            qobject_cast<QDialog *>(w)->accept();
        });
        trigger(c, "saveProjectAsAction");
        CHECK(message.contains("unreadable.cube"));
        CHECK(c.project->filePath() == was && c.project->modified());
        CHECK(!QFileInfo::exists(QDir(c.dir).filePath(QStringLiteral("Ride"))));
    }
    c.timeline->setClipColor(c.timeline->clipAt(0).id, before);
    CHECK(QFile::remove(lut));

    fillProjectDialog(c, QStringLiteral("Ride"));
    trigger(c, "saveProjectAsAction");
    const QString expected = QDir(c.dir).filePath(QStringLiteral("Ride/Ride.orp"));
    CHECK(c.project->filePath() == expected);
    CHECK(QFile::exists(expected));
    CHECK(!c.project->modified());
}

// Two sources whose seam measurement fails for different reasons: each
// clip's status line gives its own reason, not the last failure's, in plain
// words (the decoder's text is for the log).
void testMeasurementFailureReasons(const Ctx &c)
{
    std::printf("  measurement failure reasons\n");
    Project project;
    Timeline *t = project.timeline();
    const int garbage = t->appendClip(c.clipA, kClipMs, kFps); // not a video at all
    const int flat = t->appendClip(c.mp4, kClipMs, kFps);      // a video, not a 360 one
    // The old stitcher's measurements: the new stitcher measures nothing per clip.
    for (const QString &path : {c.clipA, c.mp4}) {
        SourceStitch s = project.fileStitch(path);
        s.lensGuard = stitch::PreviewStitchConfig::LensGuard::Premium;
        s.stitchMethod = stitch::PreviewStitchConfig::Method::DepthSeam;
        project.mediaPool()->setStitch(path, s);
    }
    ClipMeasurements measurements(&project, true);
    const auto status = [&](int id) { return measurements.stitchStatus(t->clipById(id)); };
    measurements.schedule();
    // The lens colour is tried after the seam, and fails for the same reason.
    CHECK(waitFor(
        [&] {
            return status(garbage).contains(QStringLiteral("or match")) &&
                   status(flat).contains(QStringLiteral("or match"));
        },
        20000));
    CHECK(status(flat) == QStringLiteral("Couldn't align this clip's seam or match its lens "
                                         "colours (not a 360 camera file)."));
    CHECK(status(garbage) == QStringLiteral("Couldn't align this clip's seam or match its lens "
                                            "colours (the file can't be read)."));
}

// A measurement that finishes after the project changed (another one
// opened in the same window) is dropped, not taken for the new project's
// clips -- nor when a value came meanwhile; in its own session it's taken.
// And a job still there when the measurements go is deleted with them. The
// seam measurement is a stand-in that gives a result at once.
void testMeasurementAcrossProjects(const Ctx &c)
{
    std::printf("  measurement across projects\n");
    orbiscore::SeamCorrection measured;
    measured.radialScale = 1.01;
    orbiscore::SeamCorrection other;
    other.radialScale = 0.99;
    const auto standIn = [&](const std::string &, int64_t, int64_t,
                             stitch::PreviewStitchConfig::LensGuard,
                             const stitch::LensCalibration *, const std::atomic<bool> *) {
        stitch::ClipSeamResult r;
        r.ok = true;
        r.correction = measured;
        return r;
    };
    const auto premium = stitch::PreviewStitchConfig::LensGuard::Premium;
    const auto project = [&](Project &p) {
        p.timeline()->appendClip(c.clipA, kClipMs, kFps);
        SourceStitch s = p.fileStitch(c.clipA); // the old stitcher's measurements
        s.lensGuard = premium;
        s.stitchMethod = stitch::PreviewStitchConfig::Method::DepthSeam;
        p.mediaPool()->setStitch(c.clipA, s);
    };
    // Runs schedule()'s queued pass and waits for the jobs it started:
    // their results are posted, not yet delivered.
    const auto finishJobs = [](ClipMeasurements &m) {
        m.schedule();
        QCoreApplication::sendPostedEvents(&m, QEvent::MetaCall);
        const QList<QThread *> jobs = m.findChildren<QThread *>();
        for (QThread *j : jobs)
            CHECK(j->wait(20000));
        return jobs;
    };
    const auto seamOf = [&](Project &p) {
        orbiscore::SeamCorrection s;
        return p.timeline()->sourceSeamCorrection(c.clipA, s) ? std::optional(s) : std::nullopt;
    };

    { // Another project open by the time it comes.
        Project p;
        project(p);
        ClipMeasurements m(&p, true);
        m.setSeamMeasure(standIn);
        CHECK(!finishJobs(m).isEmpty());
        m.newSession();
        m.setPlaying(true); // nothing new starts
        QTest::qWait(300);
        CHECK(!seamOf(p));
    }
    { // A value came meanwhile (an undo, a load): it stays.
        Project p;
        project(p);
        ClipMeasurements m(&p, true);
        m.setSeamMeasure(standIn);
        CHECK(!finishJobs(m).isEmpty());
        p.timeline()->setSourceSeamCorrection(c.clipA, other, static_cast<int>(premium));
        m.setPlaying(true);
        QTest::qWait(300);
        CHECK(seamOf(p) == other);
    }
    { // In its own session: taken.
        Project p;
        project(p);
        ClipMeasurements m(&p, true);
        m.setSeamMeasure(standIn);
        CHECK(!finishJobs(m).isEmpty());
        m.setPlaying(true);
        QTest::qWait(300);
        CHECK(seamOf(p) == measured);
    }
    { // Gone with its result undelivered: the job's thread goes too.
        Project p;
        project(p);
        auto m = std::make_unique<ClipMeasurements>(&p, true);
        m->setSeamMeasure(standIn);
        QList<QPointer<QThread>> held;
        for (QThread *j : finishJobs(*m))
            held << j;
        CHECK(!held.isEmpty());
        m.reset();
        for (const QPointer<QThread> &j : held)
            CHECK(j.isNull());
    }
}

#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
// A sync measurement the graphics card's reset cut short runs again, a few
// times at most, and only then says why it failed. Another failure is kept
// at once. The measurement is a stand-in.
void testMeasuringAfterReset(const Ctx &c)
{
    std::printf("  measuring again after a GPU reset\n");
    const auto run = [&](stitch::MeasureFailure why, int failures) {
        std::atomic<int> started{0};
        Project p;
        p.timeline()->appendClip(c.clipA, kClipMs, kFps);
        ClipItem shown = p.timeline()->clipAt(0); // the panel's line is for a stabilized clip
        shown.stabilization.mode = orbiscore::StabMode::LeanFollow;
        ClipMeasurements m(&p, true);
        m.setSyncMeasure([&](const std::string &, int64_t, int64_t, const std::atomic<bool> *,
                             stitch::PreviewStitchConfig::LensGuard,
                             const stitch::LensCalibration *, const stitch::ImuWait &) {
            stitch::ClipSyncResult r;
            r.ok = ++started > failures;
            r.adjustMs = 3.0;
            r.failure = r.ok ? stitch::MeasureFailure::None : why;
            return r;
        });
        m.schedule();
        CHECK(waitFor([&] {
            return !std::isnan(p.fileMeasured(c.clipA).syncAdjustMs) ||
                   m.syncStatus(&shown).contains(QStringLiteral("couldn't"));
        }));
        m.schedule(); // nothing more to start
        QTest::qWait(300);
        return std::make_pair(started.load(), m.syncStatus(&shown));
    };
    const auto reset = stitch::MeasureFailure::GpuReset;
    const auto once = run(reset, 1);
    CHECK(once.first == 2 && once.second.contains(QStringLiteral("fine-tuned")));
    const auto always = run(reset, 1000);
    CHECK(always.first == 1 + ClipMeasurements::kResetRetries &&
          always.second.contains(QStringLiteral("the graphics card was reset")));
    const auto unreadable = run(stitch::MeasureFailure::Unreadable, 1000);
    CHECK(unreadable.first == 1 &&
          unreadable.second.contains(QStringLiteral("the file can't be read")));
}
#endif

// A file previewed from the Media tab, not on the timeline, is measured too:
// not before it has been shown for a moment (clicking through the Media tab
// starts nothing), first of all files, the value kept for the file. Another
// file shown in its place stops what runs for it -- not for a file the
// timeline or a clip cut from it needs, and with no failure for the one
// stopped. The seam
// measurement is a stand-in; the others fail on these files, which aren't
// videos.
void testPreviewMeasuring()
{
    std::printf("  preview measuring\n");
    std::atomic<int> started{0};
    std::atomic<bool> hold{false};
    orbiscore::SeamCorrection measured;
    measured.radialScale = 1.02;
    const auto standIn = [&](const std::string &, int64_t, int64_t,
                             stitch::PreviewStitchConfig::LensGuard,
                             const stitch::LensCalibration *, const std::atomic<bool> *cancel) {
        ++started;
        while (hold && !*cancel)
            QThread::msleep(5);
        stitch::ClipSeamResult r;
        r.ok = !*cancel;
        r.correction = measured;
        return r;
    };
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/VID_20260102_100000_00_001.insv";
    const QString b = tmp.path() + "/VID_20260102_110000_00_002.insv";
    const QString on = tmp.path() + "/VID_20260102_120000_00_003.insv";
    for (const QString &f : {a, b, on})
        writeFile(f);
    Project p;
    for (const QString &f : {a, b, on}) {
        CHECK(p.mediaPool()->add({f, MediaItem::Kind::Clip360, kClipMs, 3840, 1920, kFps}));
        SourceStitch s; // the old stitcher: the new one measures no seam
        s.stitchMethod = stitch::PreviewStitchConfig::Method::DepthSeam;
        p.mediaPool()->setStitch(f, s);
    }
    ClipMeasurements m(&p, true);
    m.setSeamMeasure(standIn);
    const auto seamOf = [&](const QString &path) {
        orbiscore::SeamCorrection s;
        return p.fileSeamCorrection(path, s) ? std::optional(s) : std::nullopt;
    };

    // Shown, then another before the moment is up: nothing.
    m.setPreviewPath(a);
    QTest::qWait(ClipMeasurements::kPreviewDelayMs / 2);
    m.setPreviewPath(b);
    QTest::qWait(ClipMeasurements::kPreviewDelayMs / 2 + 200);
    CHECK(started == 0 && !seamOf(a));
    // Shown for the moment: measured, kept for the file.
    CHECK(waitFor([&] { return seamOf(b).has_value(); }, ClipMeasurements::kPreviewDelayMs + 5000));
    CHECK(seamOf(b) == measured && !seamOf(a));

    // Stopped when another is shown: no value, no failure.
    hold = true;
    started = 0;
    m.setPreviewPath(a);
    CHECK(waitFor([&] { return started > 0; }, ClipMeasurements::kPreviewDelayMs + 5000));
    m.setPreviewPath(QString());
    QTest::qWait(500);
    CHECK(!seamOf(a));
    ClipItem shownA;
    shownA.sourcePath = a;
    shownA.sourceStitch = p.fileStitch(a);
    CHECK(!m.stitchStatus(&shownA).contains(QStringLiteral("Couldn't")));

    // A file on the timeline goes on when its preview ends.
    p.timeline()->appendClip(on, kClipMs, kFps, 3840, 1920);
    started = 0;
    m.setPreviewPath(on);
    CHECK(waitFor([&] { return started > 0; }, ClipMeasurements::kPreviewDelayMs + 5000));
    m.setPreviewPath(QString());
    QTest::qWait(300);
    hold = false;
    CHECK(waitFor([&] { return seamOf(on).has_value(); }, 5000));

    // So does one with a clip cut from it, which needs no preview at all.
    const QString cut = tmp.path() + "/VID_20260102_130000_00_004.insv";
    writeFile(cut);
    CHECK(p.mediaPool()->add({cut, MediaItem::Kind::Clip360, kClipMs, 3840, 1920, kFps}));
    p.mediaPool()->setStitch(cut, p.fileStitch(on));
    ClipItem clip;
    clip.sourcePath = cut;
    clip.sourceDurationMs = kClipMs;
    clip.fps = kFps;
    clip.resetEditsToFullSource();
    m.schedule();
    QTest::qWait(300);
    CHECK(!seamOf(cut)); // not in use yet
    hold = true;
    started = 0;
    const int id = p.mediaPool()->addClip(clip);
    CHECK(id > 0);
    m.setPreviewPath(cut);
    m.schedule();
    CHECK(waitFor([&] { return started > 0; }, 5000));
    m.setPreviewPath(QString());
    QTest::qWait(300);
    hold = false;
    CHECK(waitFor([&] { return seamOf(cut).has_value(); }, 5000));
    CHECK(p.mediaClip(id)->clip.measured.seamCorrection == measured);
    for (QThread *j : m.findChildren<QThread *>())
        j->wait(20000);
}

// An import still being probed when another project opens leaves nothing
// behind in it: not its count of files, not a failure already in, and its
// files not yet started aren't probed. The next project's import counts and
// reports only its own. Project A's "held" probes wait until B's import has
// started.
void testImportAcrossProjects(const Ctx &c)
{
    std::printf("  import across projects\n");
    struct Gate {
        std::mutex mx;
        std::condition_variable cv;
        bool open = false;
        QStringList probed;
    };
    auto gate = std::make_shared<Gate>();
    const ClipProbeFn base = standIns().probe;
    const ClipProbeFn probe = [gate, base](const std::string &path, stitch::ClipProbe &out,
                                           std::string &err) {
        const QString name = QFileInfo(QString::fromStdString(path)).fileName();
        {
            std::unique_lock lock(gate->mx);
            gate->probed << name;
            if (name.contains(QLatin1String("held")))
                gate->cv.wait(lock, [&] { return gate->open; });
        }
        return base(path, out, err);
    };
    const QString dir = QDir(c.dir).filePath(QStringLiteral("importswitch"));
    QDir().mkpath(dir);
    const auto file = [&](const char *name, bool exists) {
        const QString path = QDir(dir).filePath(QLatin1String(name));
        if (exists)
            writeFile(path);
        return path;
    };
    const QString aBad = file("a-bad.insv", false), a1 = file("a-held1.insv", true),
                  a2 = file("a-held2.insv", false), a3 = file("a-held3.insv", true),
                  b1 = file("b1.insv", true), b2 = file("b2.insv", false);

    Project p;
    QWidget window;
    MediaPoolPanel panel(p.mediaPool(), &window);
    TabSidebar sidebar(TabSidebar::Side::Left, QStringLiteral("importSidebar"), &window);
    MediaImporter importer(&p, &panel, &sidebar, probe, &window);
    auto *status = panel.findChild<QLabel *>(QStringLiteral("mediaPoolStatus"));
    CHECK(status);
    if (!status)
        return;

    // a-bad fails at once; two held ones take both pool threads, one waits.
    importer.import({aBad, a1, a2, a3});
    CHECK(waitFor([&] { return status->text() == QStringLiteral("Adding 3 files…"); }));
    CHECK(waitFor([&] {
        std::lock_guard lock(gate->mx);
        return gate->probed.size() == 3;
    }));
    importer.newSession();
    CHECK(status->text().isEmpty());
    importer.import({b1, b2});
    CHECK(status->text() == QStringLiteral("Adding 2 files…"));

    QString reported;
    whenDialog([&](QWidget *w) {
        if (auto *box = qobject_cast<QMessageBox *>(w))
            reported = box->text();
        w->close();
    });
    {
        std::lock_guard lock(gate->mx);
        gate->open = true;
    }
    gate->cv.notify_all();
    CHECK(waitFor([&] { return !reported.isEmpty(); }));
    CHECK(reported.contains(QLatin1String("b2.insv")));
    CHECK(!reported.contains(QLatin1String("a-")));
    CHECK(p.mediaPool()->contains(b1));
    CHECK(!p.mediaPool()->contains(a1));
    CHECK(status->text().isEmpty());
    std::lock_guard lock(gate->mx);
    CHECK(!gate->probed.contains(QStringLiteral("a-held3.insv")));
}

// Clips from a camera orbis-reframe opens untested, or from a camera it
// knows filmed in a mode it doesn't (stitch::ClipProbe::untested_model /
// untested_mode), are told about once the import is done: one dialog for
// every such camera and mode in it, with the sample-clips link, once per
// camera or mode while the app runs; Don't show this again keeps that
// camera, or that mode, quiet for good. A known camera's clip says nothing.
void testUntestedCamera(const Ctx &c)
{
    std::printf("  untested camera notice\n");
    using untestedcamera::Untested;
    const Untested x4{QStringLiteral("Insta360 X4"), {}};
    const Untested x3{QStringLiteral("Insta360 X3"), {}};
    const Untested x5At{QStringLiteral("Insta360 X5"), QStringLiteral("3200 px a lens")};
    const Untested x5At2{QStringLiteral("Insta360 X5"), QStringLiteral("2400 px a lens")};
    // Which cameras and modes are told about, by what, and the notice's
    // words.
    {
        CHECK(x4.key() == QLatin1String("Insta360 X4") &&
              x5At.key() == QLatin1String("Insta360 X5 at 3200 px a lens"));
        QSet<QString> told;
        CHECK((untestedcamera::toTell({x4, Untested{}, x4, x3}, {x3.key()}, told) ==
               QList<Untested>{x4}));
        CHECK(untestedcamera::toTell({x4}, {}, told).isEmpty());
        // A mode hidden or told keeps quiet only that mode.
        CHECK(
            (untestedcamera::toTell({x5At, x5At2}, {x5At.key()}, told) == QList<Untested>{x5At2}));
        CHECK((untestedcamera::toTell({x5At2, Untested{x5At.model, {}}}, {}, told) ==
               QList<Untested>{Untested{x5At.model, {}}}));
        const QString one = untestedcamera::noticeText({x4});
        CHECK(one.contains(QLatin1String("<b>Insta360 X4</b> isn't supported yet")) &&
              one.contains(QLatin1String("with this camera")) &&
              one.contains(untestedcamera::sampleClipsUrl().toString()));
        const QString two =
            untestedcamera::noticeText({x4, Untested{QStringLiteral("A <b> Cam"), {}}});
        CHECK(two.contains(QLatin1String("aren't supported yet")) &&
              two.contains(QLatin1String("these cameras.")) &&
              two.contains(QLatin1String("A &lt;b&gt; Cam")));
        const QString mode = untestedcamera::noticeText({x5At});
        CHECK(mode.contains(QLatin1String("<b>Insta360 X5</b> at <b>3200 px a lens</b> isn't "
                                          "supported yet")) &&
              mode.contains(QLatin1String("in this mode")) &&
              mode.contains(QLatin1String("other modes")) &&
              mode.contains(untestedcamera::sampleClipsUrl().toString()));
        const QString mixed = untestedcamera::noticeText({x4, x5At});
        CHECK(mixed.contains(QLatin1String("aren't supported yet")) &&
              mixed.contains(QLatin1String("these cameras or modes")) &&
              mixed.contains(QLatin1String("<b>Insta360 X4</b>")) &&
              mixed.contains(QLatin1String("<b>3200 px a lens</b>")));
    }

    const ClipProbeFn base = standIns().probe;
    const ClipProbeFn probe = [base](const std::string &path, stitch::ClipProbe &out,
                                     std::string &err) {
        if (!base(path, out, err))
            return false;
        const QString name = QFileInfo(QString::fromStdString(path)).fileName();
        if (name.startsWith(QLatin1String("x4-"))) {
            out.untested_model = "Insta360 X4";
        } else if (name.startsWith(QLatin1String("x3-"))) {
            out.untested_model = "Insta360 X3";
        } else if (name.startsWith(QLatin1String("x5mode-"))) {
            out.untested_model = "Insta360 X5";
            out.untested_mode = "3200 px a lens";
        }
        return true;
    };
    const QString dir = QDir(c.dir).filePath(QStringLiteral("untested"));
    QDir().mkpath(dir);
    const auto file = [&](const char *name) {
        const QString path = QDir(dir).filePath(QLatin1String(name));
        writeFile(path);
        return path;
    };
    Project p;
    QWidget window;
    MediaPoolPanel panel(p.mediaPool(), &window);
    TabSidebar sidebar(TabSidebar::Side::Left, QStringLiteral("untestedSidebar"), &window);
    MediaImporter importer(&p, &panel, &sidebar, probe, &window);

    // A known camera's clip: no dialog.
    failOnDialog(500);
    importer.import({file("x5.insv")});
    CHECK(waitFor([&] { return p.mediaPool()->contains(QDir(dir).filePath("x5.insv")); }));
    QTest::qWait(500);

    // Two clips of one untested camera and one of another: one dialog
    // naming both, with the link; Don't show this again ticked.
    QString text, link;
    whenDialog([&](QWidget *w) {
        if (auto *box = qobject_cast<QMessageBox *>(w)) {
            text = box->text();
            CHECK(box->checkBox());
            if (box->checkBox())
                box->checkBox()->setChecked(true);
        }
        w->close();
    });
    importer.import({file("x4-1.insv"), file("x4-2.insv"), file("x3-1.insv")});
    CHECK(waitFor([&] { return !text.isEmpty(); }));
    CHECK(text.contains(QLatin1String("Insta360 X4")) &&
          text.contains(QLatin1String("Insta360 X3")) &&
          text.count(QLatin1String("Insta360 X4")) == 1 &&
          text.contains(untestedcamera::sampleClipsUrl().toString()));
    CHECK(p.mediaPool()->contains(QDir(dir).filePath("x4-1.insv")));

    // Told already this run: nothing more for either.
    failOnDialog(500);
    importer.import({file("x4-3.insv"), file("x3-2.insv")});
    CHECK(waitFor([&] { return p.mediaPool()->contains(QDir(dir).filePath("x3-2.insv")); }));
    QTest::qWait(500);
    // Don't show this again: kept, for both cameras the dialog named.
    const QStringList hidden =
        appSettings().value(QStringLiteral("untestedCameras/hidden")).toStringList();
    CHECK(hidden.contains(QStringLiteral("Insta360 X4")) &&
          hidden.contains(QStringLiteral("Insta360 X3")));

    // A known camera in a mode it hasn't been measured in: its own dialog,
    // naming the mode, hidden for that mode only.
    text.clear();
    QString checkLabel;
    whenDialog([&](QWidget *w) {
        if (auto *box = qobject_cast<QMessageBox *>(w)) {
            text = box->text();
            if (box->checkBox()) {
                checkLabel = box->checkBox()->text();
                box->checkBox()->setChecked(true);
            }
        }
        w->close();
    });
    importer.import({file("x5mode-1.insv")});
    CHECK(waitFor([&] { return !text.isEmpty(); }));
    CHECK(text.contains(QLatin1String("<b>Insta360 X5</b> at <b>3200 px a lens</b>")) &&
          checkLabel.contains(QLatin1String("this mode")));
    const QStringList hiddenNow =
        appSettings().value(QStringLiteral("untestedCameras/hidden")).toStringList();
    CHECK(hiddenNow.contains(QStringLiteral("Insta360 X5 at 3200 px a lens")) &&
          !hiddenNow.contains(QStringLiteral("Insta360 X5")));
}

// A file replaced in place is read again (forget()); a read of the old file
// still under way or with its result queued is dropped, not kept as the new
// file's. The clip facts: a stand-in probe answering 1, then 2, as the
// highlight mark. The waveform: a 1 s file replaced by a 2 s one.
void testCachesAfterReplace(const Ctx &c)
{
    std::printf("  caches after replace\n");
    const QString clip = QDir(c.dir).filePath(QStringLiteral("facts.insv"));
    std::atomic<int> probes = 0;
    ClipFactsCache facts([&](const std::string &, stitch::ClipProbe &out, std::string &) {
        out.highlight_ms = {++probes};
        return true;
    });
    const auto settled = [](const std::function<bool()> &done) {
        for (int i = 0; i < 500 && !done(); ++i)
            QThread::msleep(10); // no events: the result stays queued
        QThread::msleep(50);
    };
    CHECK(facts.highlights(clip).isEmpty()); // read 1
    settled([&] { return probes == 1; });
    facts.forget({clip});
    CHECK(facts.highlights(clip).isEmpty()); // read 2
    settled([&] { return probes == 2; });
    QTest::qWait(100);
    CHECK(facts.highlights(clip) == QList<qint64>{2});
    // Read here and now (a preview), with a read in the background under
    // way: the facts at once, and the read in the background doesn't put
    // its own in when it's done.
    facts.forget({clip});
    CHECK(facts.highlights(clip).isEmpty()); // in the background
    const QList<qint64> now = facts.factsNow(clip).highlightMs;
    CHECK(now.size() == 1 && facts.highlights(clip) == now);
    settled([&] { return probes == 4; });
    QTest::qWait(100);
    CHECK(probes == 4 && facts.highlights(clip) == now);

    QTemporaryDir cacheDir;
    const QString wav = QDir(c.dir).filePath(QStringLiteral("replaced.wav"));
    const auto silence = [](int) { return 0.0; };
    testmedia::writeWav(wav.toStdString(), testmedia::kWavRate, silence);
    WaveformCache waves;
    waves.setDirectory(cacheDir.path());
    CHECK(!waves.peaks(wav, -1)); // scan of the 1 s file
    QThread::msleep(500);         // done, its result queued
    testmedia::writeWav(wav.toStdString(), 2 * testmedia::kWavRate, silence);
    waves.forget({wav});
    const auto length = [&] {
        const WaveformCache::Peaks p = waves.peaks(wav, -1);
        return p ? int(p->peaks.size()) : 0;
    };
    CHECK(waitFor([&] { return length() > 150; }));
    QTest::qWait(300);
    CHECK(length() > 150);
}

// An overlay's video replaced in place by one with sound: its sound can go
// on an audio track now (the stream count is read again, not the old file's
// none).
void testReplacedOverlaySound(const Ctx &c)
{
    std::printf("  replaced overlay sound\n");
    const QString video = QDir(c.dir).filePath(QStringLiteral("overlay-replaced.mp4"));
    CHECK(QFile::copy(c.mp4, video));
    trigger(c, "addOverlayTrackAction");
    const int trackId = trackIdWhere(
        c, [](const Track &t) { return t.kind == Track::Kind::Video && t.clips.isEmpty(); });
    CHECK(trackId != 0);
    emit c.timelineWidget->videoFilesDropped({video}, trackId, 0);
    const Track *t = track(c, trackId);
    CHECK(t && t->clips.size() == 1);
    if (!t || t->clips.size() != 1)
        return;
    const int clipId = t->clips.first().id;
    const auto soundTracks = [&] {
        return trackIdWhere(c, [&](const Track &a) {
            return a.kind == Track::Kind::Audio && !a.clips.isEmpty() &&
                   a.clips.first().sourcePath == video;
        });
    };
    emit c.timelineWidget->overlayAudioRequested(clipId);
    CHECK(soundTracks() == 0); // no sound in it
    // The media check (as when the window comes to the front), here to see
    // the file as it is: a replacement is a file that differs from that.
    emit qApp->applicationStateChanged(Qt::ApplicationActive);

    testmedia::VideoSpec spec;
    spec.luma = [](int frame, int, int) { return uint8_t(200 - frame); };
    CHECK(testmedia::writeVideo(video.toStdString(), spec));
    {
        std::lock_guard lock(g_soundFilesMx);
        g_soundFiles.insert(video);
    }
    emit qApp->applicationStateChanged(Qt::ApplicationActive); // the media check
    emit c.timelineWidget->overlayAudioRequested(clipId);
    CHECK(soundTracks() != 0);

    c.timeline->removeTrack(trackId);
    CHECK(soundTracks() == 0);
    std::lock_guard lock(g_soundFilesMx);
    g_soundFiles.remove(video);
}

// A grade pasted from elsewhere (another project's LUT) brings its LUT into
// this project's luts/ folder, as every other way a LUT reaches a clip does.
void testPasteGradeFromElsewhere(const Ctx &c)
{
    auto *copy = find<QPushButton>(c.w, "colourCopy");
    auto *paste = find<QPushButton>(c.w, "colourPaste");
    if (!copy || !paste || c.timeline->count() < 2)
        return;
    const QString outside = QDir(c.dir).filePath(QStringLiteral("Other/luts/Look.cube"));
    QDir().mkpath(QFileInfo(outside).absolutePath());
    {
        QFile f(outside);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("LUT_3D_SIZE 2\n");
        for (int i = 0; i < 8; ++i)
            f.write(QByteArray::number(i & 1) + ' ' + QByteArray::number((i >> 1) & 1) + ' ' +
                    QByteArray::number((i >> 2) & 1) + '\n');
    }
    ColorGrade g = c.timeline->clipAt(0).color;
    g.lut = outside;
    c.timeline->setClipColor(c.timeline->clipAt(0).id, g);
    CHECK(seekTo(c, 500));
    copy->click();
    CHECK(seekTo(c, c.timeline->clipToTimeline(1, 0) + 500));
    settle(c);
    paste->click();
    const QString pasted = c.timeline->clipAt(1).color.lut;
    CHECK(pasted == QDir(c.dir).filePath(QStringLiteral("Ride/luts/Look.cube")));
    CHECK(QFile::exists(pasted));
    for (int i = 0; i < 2; ++i) {
        ColorGrade none = c.timeline->clipAt(i).color;
        none.lut.clear();
        c.timeline->setClipColor(c.timeline->clipAt(i).id, none);
    }
    settle(c);
}

// Load LUT... takes a camera maker's zip as downloaded: with several .cube
// files in it the user picks one (the largest Rec.709 one offered first), and
// it is unpacked into the project's luts/ folder.
void testLoadLutFromZip(const Ctx &c)
{
    auto *lut = find<QComboBox>(c.w, "colourLut");
    QAction *undo = action(c, "undoAction");
    if (!lut || !undo || c.timeline->count() < 1)
        return;
    std::string cube = "LUT_3D_SIZE 2\n";
    for (int i = 0; i < 8; ++i)
        cube += std::to_string(i & 1) + ' ' + std::to_string((i >> 1) & 1) + ' ' +
                std::to_string((i >> 2) & 1) + '\n';
    const QString zipFile = QDir(c.dir).filePath(QStringLiteral("Downloads/Cam_LUTs.zip"));
    QDir().mkpath(QFileInfo(zipFile).absolutePath());
    {
        const std::string zip =
            testzip::makeZip({{"Cam_LUTs/Cam_to_HLG_s65.cube", "# a larger one\n# really\n" + cube},
                              {"__MACOSX/Cam_LUTs/._Cam_to_Rec709_s33.cube", "x"},
                              {"Cam_LUTs/Cam_to_Rec709_s33.cube", cube}});
        QFile f(zipFile);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(zip.data(), qint64(zip.size()));
    }
    CHECK(seekTo(c, 500));
    settle(c);
    QStringList offered;
    QString first;
    whenDialog([&](QWidget *w) {
        auto *files = qobject_cast<QFileDialog *>(w);
        CHECK(files);
        if (!files) {
            w->close();
            return;
        }
        files->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"))->setText(zipFile);
        whenDialog([&](QWidget *w) {
            auto *pick = qobject_cast<QInputDialog *>(w);
            CHECK(pick);
            if (!pick) {
                w->close();
                return;
            }
            offered = pick->comboBoxItems();
            first = pick->textValue();
            pick->accept();
        });
        static_cast<QDialog *>(files)->accept();
    });
    const int load = lut->count() - 1; // the picker's last item
    lut->setCurrentIndex(load);
    emit lut->activated(load);
    CHECK(offered == QStringList({QStringLiteral("Cam_to_HLG_s65.cube"),
                                  QStringLiteral("Cam_to_Rec709_s33.cube")}));
    CHECK(first == QStringLiteral("Cam_to_Rec709_s33.cube"));
    const QString picked = c.timeline->clipAt(0).color.lut;
    CHECK(picked == QDir(c.dir).filePath(QStringLiteral("Ride/luts/Cam_to_Rec709_s33.cube")));
    CHECK(QFile::exists(picked));
    CHECK(lut->currentText() == QStringLiteral("Cam_to_Rec709_s33"));
    undo->trigger();
    CHECK(c.timeline->clipAt(0).color.lut.isEmpty());
    settle(c);
}

// KDE's "single-click to open files and folders", as Qt's item views see it.
class SingleClickStyle : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;

    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr,
                  QStyleHintReturn *returnData = nullptr) const override
    {
        if (hint == SH_ItemView_ActivateItemOnSingleClick)
            return 1;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

// The tiles of the Overlays, Transitions and Effects tabs on a single-click
// desktop: a click on a tile only selects it, even where Qt reports that
// click as an activation; a double-click, Return or the keypad's Enter adds
// it. (The Media tab's own test covers its list.)
void testSingleClickDesktop()
{
    SingleClickStyle style;
    const auto check = [&style](auto *panel, const char *listName, auto signal) {
        panel->resize(400, 900);
        panel->show();
        CHECK(QTest::qWaitForWindowExposed(panel));
        auto *list = panel->template findChild<QListWidget *>(QString::fromLatin1(listName));
        CHECK(list && list->count() > 0);
        if (!list || list->count() == 0)
            return;
        list->setStyle(&style);
        QListWidgetItem *const item = list->item(0);
        const QPoint at = list->visualItemRect(item).center();
        QSignalSpy activated(list, &QListWidget::itemActivated);
        QSignalSpy added(panel, signal);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, at);
        CHECK(list->currentItem() == item);
        CHECK(activated.size() == 1); // the desktop setting is in effect
        CHECK(added.isEmpty());
        // 10 ms apart, or QTest spaces them 500 ms and they are two clicks.
        QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, at, 10);
        CHECK(added.size() == 1);
        QTest::keyClick(list, Qt::Key_Return);
        CHECK(added.size() == 2);
        QTest::keyClick(list, Qt::Key_Enter, Qt::KeypadModifier);
        CHECK(added.size() == 3);
        list->setStyle(nullptr);
    };
    {
        TitlesPanel titles;
        check(&titles, "titleList", &TitlesPanel::addTitleRequested);
        check(&titles, "gaugeList", &TitlesPanel::addTitleRequested);
    }
    {
        TransitionsPanel transitions;
        check(&transitions, "transitionList", &TransitionsPanel::addTransitionRequested);
    }
    {
        EffectsPanel effects;
        check(&effects, "effectList", &EffectsPanel::addEffectRequested);
        check(&effects, "lookList", &EffectsPanel::addEffectRequested);
    }
}

// Save As into a project folder takes the clips' LUTs and looks along, each
// into its own folder, and points the clips at the copies.
void testSaveAsTakesLuts()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    const QString lut = tmp.path() + "/Log.cube";
    const QString look = tmp.path() + "/Film.cube";
    for (const QString &path : {video, lut, look}) {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("LUT_3D_SIZE 2\n");
    }
    Project p;
    const int id = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
    ColorGrade g;
    g.lut = lut;
    p.timeline()->setClipColor(id, g);
    fx::ClipEffects e;
    e.look = fx::Look{};
    e.look->preset.clear();
    e.look->lut = look.toStdString();
    p.timeline()->setClipEffects(id, e);
    QString err;
    const QString file = projectfolder::create(tmp.path(), "Saved", &err);
    CHECK(!file.isEmpty());
    // One only a step back has, and a media file's own.
    MediaItem::Settings own;
    own.color.lut = lut;
    p.mediaPool()->setSettings(video, own);
    p.commitPendingUndoPoint();
    const QString later = tmp.path() + "/Later.cube";
    CHECK(QFile::copy(lut, later));
    g.lut = later;
    p.timeline()->setClipColor(id, g);
    p.commitPendingUndoPoint();
    const QString original = tmp.path() + "/original.orp";
    CHECK(p.save(original));
    p.timeline()->setClipSpeed(id, 2.0);
    p.commitPendingUndoPoint();

    const PlateScanCache scans;
    const quint64 changes = p.changeCount();
    const auto untouched = [&] {
        const ClipItem &c = p.timeline()->clipAt(0);
        return c.color.lut == later && c.effects.look &&
               c.effects.look->lut == look.toStdString() &&
               p.mediaPool()->item(video)->settings->color.lut == lut && p.filePath() == original &&
               p.modified() && p.changeCount() == changes && p.canUndo() && !p.canRedo();
    };
    // A LUT, a look or the project itself that can't be written: refused, and
    // the open project still names its own files.
    for (const char *blocked : {"/Saved/luts", "/Saved/looks"}) {
        QFile f(tmp.path() + blocked);
        CHECK(f.open(QIODevice::WriteOnly));
        f.close();
        err.clear();
        CHECK(!ProjectFiles::saveInto(p, scans, file, &err));
        CHECK(!err.isEmpty() && untouched() && !QFile::exists(file));
        CHECK(f.remove());
    }
    CHECK(QDir().mkpath(file));
    CHECK(!ProjectFiles::saveInto(p, scans, file, &err));
    CHECK(untouched());
    CHECK(QDir().rmdir(file));

    CHECK(ProjectFiles::saveInto(p, scans, file, &err));
    CHECK(p.filePath() == file && !p.modified() && p.changeCount() == changes);
    const QString luts = tmp.path() + "/Saved/luts/", looks = tmp.path() + "/Saved/looks/";
    const auto named = [&](const Project &project, const char *clipLut) {
        const ClipItem &c = project.timeline()->clipAt(0);
        return c.color.lut == luts + clipLut && c.effects.look &&
               c.effects.look->lut == (looks + "Film.cube").toStdString() &&
               project.mediaPool()->item(video)->settings->color.lut == luts + "Log.cube";
    };
    CHECK(named(p, "Later.cube"));
    for (const QString &copy : {luts + "Log.cube", luts + "Later.cube", looks + "Film.cube"})
        CHECK(QFile::exists(copy));
    // The copy stands on its own: opened after the folder has moved and the
    // originals are gone, and the steps back in this session too.
    p.undo(); // the speed
    CHECK(named(p, "Later.cube"));
    p.undo(); // the other LUT
    CHECK(named(p, "Log.cube"));
    p.redo();
    CHECK(named(p, "Later.cube"));
    for (const QString &from : {lut, later, look})
        CHECK(QFile::remove(from));
    CHECK(QDir().rename(tmp.path() + "/Saved", tmp.path() + "/Moved"));
    Project moved;
    CHECK(moved.load(tmp.path() + "/Moved/Saved.orp", &err));
    CHECK(moved.timeline()->clipAt(0).color.lut == tmp.path() + "/Moved/luts/Later.cube");
    CHECK(QFile::exists(moved.timeline()->clipAt(0).color.lut));
    CHECK(moved.timeline()->clipAt(0).effects.look->lut ==
          (tmp.path() + "/Moved/looks/Film.cube").toStdString());
}

// Changes autosaved but never saved are offered when the project opens.
void testRecovery(const Ctx &c)
{
    const QString orp = c.project->filePath();
    const int tracks = c.timeline->trackCount();
    trigger(c, "addAudioTrackAction");
    CHECK(c.project->modified());
    auto *autosave = c.w->findChild<Autosave *>();
    CHECK(autosave);
    if (!autosave)
        return;
    autosave->tick();
    CHECK(Autosave::hasRecovery(orp));

    answerMessageBox(QStringLiteral("Recover"));
    c.w->openProject(orp);
    CHECK(c.timeline->trackCount() == tracks + 1);
    CHECK(c.project->modified()); // recovered, not saved yet
    trigger(c, "saveProjectAction");
    CHECK(!c.project->modified());
    CHECK(!Autosave::hasRecovery(orp));
}

// Playback goes on past a missing clip (black for its span, a notice naming
// the file) to the clip after it, instead of stopping at the cut; a seek into
// it plays too.
void testPlayPastMissingClip(const Ctx &c)
{
    if (c.timeline->count() != 2)
        return;
    const int third = c.timeline->appendClip(c.clipA, kClipMs, kFps);
    const qint64 cut1 = c.timeline->clipAt(0).timelineDurationMs();
    const qint64 cut2 = cut1 + c.timeline->clipAt(1).timelineDurationMs();
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    auto *notice = find<QLabel>(c.w, "editNotice");
    if (play && notice) {
        CHECK(seekTo(c, cut1 - 200));
        play->click();
        CHECK(waitFor([&] { return c.timelineWidget->playhead() > cut1 + 100; }));
        const int served = g_framesServed.load(); // the missing clip's are blank
        CHECK(waitFor([&] { return c.timelineWidget->playhead() > cut2 + 300; }, 10000));
        play->click();
        CHECK(g_framesServed.load() > served); // the third clip's frames decoded
        CHECK(notice->text().contains(QFileInfo(c.clipB).fileName()));

        CHECK(seekTo(c, cut1 + 600));
        play->click();
        CHECK(waitFor([&] { return c.timelineWidget->playhead() > cut1 + 800; }));
        play->click();
    }
    c.timeline->removeClip(third);
}

// A clip with frames too busy to blur: playing goes through them -- left
// out, no retries, not on to the next clip -- and on in the same clip after
// them, with a notice that names them. Paused at one, the decoder waits for
// play rather than reading past it, and the player doesn't say it's
// buffering.
void testBlurRefused(const Ctx &c)
{
    const QString path = QDir(c.dir).filePath(QStringLiteral("VID_20260101_131000") + kBusyMark +
                                              QStringLiteral("006.insv"));
    writeFile(path);
    const int id = c.timeline->appendClip(path, kClipMs, kFps);
    auto *notice = find<QLabel>(c.w, "editNotice");
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    auto *buffering = find<QLabel>(c.w, "playerBuffering");
    if (notice && play && buffering) {
        qint64 start = 0;
        for (int i = 0; i < c.timeline->count() && c.timeline->clipAt(i).id != id; ++i)
            start += c.timeline->clipAt(i).timelineDurationMs();
        notice->clear();
        CHECK(seekTo(c, start + 500));
        g_busyServedAfter = 0;
        play->click();
        CHECK(waitFor([&] { return c.timelineWidget->playhead() > start + kBusyToMs + 500; }));
        play->click();
        CHECK(g_busyServedAfter.load() > 0); // the clip's own frames after them
        CHECK(notice->text().contains(QLatin1String("300 privacy regions")));

        // Paused into them: nothing read past, no "Buffering…"; play reads on.
        CHECK(seekTo(c, start + kBusyFromMs + 300));
        QTest::qWait(500);
        g_busyServedAfter = 0;
        QTest::qWait(300);
        CHECK(g_busyServedAfter.load() == 0);
        CHECK(buffering->isHidden());
        play->click();
        CHECK(waitFor([&] { return g_busyServedAfter.load() > 0; }));
        play->click();
    }
    c.timeline->removeClip(id);
}

// A clip the graphics card can't decode (its codec, not its memory): the
// edit toolbar names the codec when it plays, and says nothing of memory.
void testUndecodableCodec(const Ctx &c)
{
    const std::pair<QString, QString> cases[] = {
        {kH264Mark, QStringLiteral("can't decode H.264 video")},
        {kResetMark, QStringLiteral("the graphics card was reset while decoding")}};
    for (const auto &[mark, says] : cases) {
        const QString path = QDir(c.dir).filePath(QStringLiteral("VID_20260101_130000") + mark +
                                                  QStringLiteral("003.insv"));
        writeFile(path);
        const int id = c.timeline->appendClip(path, kClipMs, kFps);
        auto *notice = find<QLabel>(c.w, "editNotice");
        if (notice) {
            qint64 start = 0;
            for (int i = 0; i < c.timeline->count() && c.timeline->clipAt(i).id != id; ++i)
                start += c.timeline->clipAt(i).timelineDurationMs();
            CHECK(seekTo(c, start + 500));
            CHECK(waitFor([&] { return notice->text().contains(says); }));
            CHECK(!notice->text().contains(QLatin1String("memory")));
        }
        c.timeline->removeClip(id);
    }
}

// A clip whose GPU decode fails while it plays: the toolbar says so and that
// the processor took over, and the preview files aren't offered for it.
void testDecodeFailsPartWay(const Ctx &c)
{
    auto *notice = find<QLabel>(c.w, "editNotice");
    auto *bar = find<QWidget>(c.w, "proxyOfferBar");
    auto *play = find<QAbstractButton>(c.w, "playerPlayButton");
    if (!notice || !bar || !play)
        return;
    const QString path = QDir(c.dir).filePath(QStringLiteral("VID_20260101_135000") + kFailsMark +
                                              kProxyMark + QStringLiteral("003.insv"));
    writeFile(path);
    const int id = c.timeline->appendClip(path, kClipMs, kFps);
    qint64 start = 0;
    for (int i = 0; i < c.timeline->count() && c.timeline->clipAt(i).id != id; ++i)
        start += c.timeline->clipAt(i).timelineDurationMs();
    notice->clear();
    CHECK(seekTo(c, start + 100));
    CHECK(!notice->text().contains(QLatin1String("processor")));
    play->click();
    CHECK(
        waitFor([&] { return notice->text().contains(QLatin1String("the processor took over")); }));
    CHECK(notice->text().contains(QLatin1String("failed while decoding")));
    CHECK(bar->isHidden());
    play->click();
    c.timeline->removeClip(id);
}

// A clip the graphics card can't decode that has a camera preview file: the
// bar under the viewport offers the preview files instead of the toolbar's
// notice. Accepting sets View ▸ Play from preview files to Always and plays
// from it (the badge); a clip that decodes its preview file on the CPU says
// nothing. Don't ask again leaves later clips to the toolbar's notice.
void testProxyOffer(const Ctx &c)
{
    auto *bar = find<QWidget>(c.w, "proxyOfferBar");
    auto *text = find<QLabel>(c.w, "proxyOfferText");
    auto *accept = find<QAbstractButton>(c.w, "proxyOfferAccept");
    auto *decline = find<QAbstractButton>(c.w, "proxyOfferDecline");
    auto *notice = find<QLabel>(c.w, "editNotice");
    auto *badge = find<QLabel>(c.w, "playerProxy");
    QAction *always = action(c, "proxyAlwaysAction");
    if (!bar || !text || !accept || !decline || !notice || !badge || !always)
        return;
    const QSettings settings = appSettings();
    trigger(c, "proxyNeverAction");
    CHECK(bar->isHidden());
    notice->clear();

    // Appended, played into; removed again.
    auto playIn = [&](const QString &name) {
        const QString path = QDir(c.dir).filePath(name);
        writeFile(path);
        const int id = c.timeline->appendClip(path, kClipMs, kFps);
        qint64 start = 0;
        for (int i = 0; i < c.timeline->count() && c.timeline->clipAt(i).id != id; ++i)
            start += c.timeline->clipAt(i).timelineDurationMs();
        CHECK(seekTo(c, start + 500));
        return std::make_pair(path, id);
    };

    auto [first, firstId] = playIn(QStringLiteral("VID_20260101_140000") + kH264Mark + kProxyMark +
                                   QStringLiteral("004.insv"));
    CHECK(waitFor([&] { return !bar->isHidden(); }));
    CHECK(text->text().contains(QLatin1String("can't decode H.264 video")));
    CHECK(!notice->text().contains(QLatin1String("H.264"))); // said in the bar instead
    CHECK(badge->isHidden());
    accept->click();
    CHECK(bar->isHidden());
    CHECK(always->isChecked());
    CHECK(settings.value(QStringLiteral("player/proxies")).toString() == QLatin1String("always"));
    CHECK(waitFor([&] {
        std::lock_guard<std::mutex> lock(g_openedMutex);
        return g_openedWith[first.toStdString()].proxy;
    }));
    CHECK(seekTo(c, c.timelineWidget->playhead() + 100)); // a frame from the reopened source
    CHECK(waitFor([&] { return !badge->isHidden(); }));
    CHECK(!notice->text().contains(QLatin1String("H.264"))); // its preview file decodes fine
    c.timeline->removeClip(firstId);

    trigger(c, "proxyNeverAction");
    auto [second, secondId] = playIn(QStringLiteral("VID_20260101_141000") + kH264Mark +
                                     kProxyMark + QStringLiteral("005.insv"));
    CHECK(waitFor([&] { return !bar->isHidden(); }));
    CHECK(badge->isHidden());
    decline->click();
    CHECK(bar->isHidden());
    CHECK(!settings.value(QStringLiteral("player/offerProxies"), true).toBool());
    CHECK(!always->isChecked());
    c.timeline->removeClip(secondId);

    auto [third, thirdId] = playIn(QStringLiteral("VID_20260101_142000") + kH264Mark + kProxyMark +
                                   QStringLiteral("006.insv"));
    CHECK(waitFor([&] { return notice->text().contains(QLatin1String("H.264")); }));
    CHECK(bar->isHidden());
    c.timeline->removeClip(thirdId);
}

// A clip's file moved: it shows as missing, and Locate file… relinks it.
void testLocateMovedFile(const Ctx &c)
{
    const QString moved = QDir(c.dir).filePath(QStringLiteral("moved.insv"));
    CHECK(QFile::rename(c.clipB, moved));
    answerMessageBox(QStringLiteral("OK")); // the missing-media warning
    c.w->openProject(c.project->filePath());
    CHECK(waitFor([&] { return c.timeline->count() == 2 && c.timeline->clipAt(1).mediaMissing; }));
    testPlayPastMissingClip(c);

    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    if (!panel)
        return;
    answerFileDialog(moved);
    emit panel->locateRequested(c.clipB);
    CHECK(c.timeline->clipAt(1).sourcePath == moved);
    CHECK(!c.timeline->clipAt(1).mediaMissing);
    CHECK(c.project->mediaPool()->contains(moved));
}

// Locate file… also finds the other missing files of the folder that moved,
// but none from another folder: two cards can hold different recordings of
// one name and length. And no file is given to two of them.
void testLocateOtherFiles(const Ctx &c)
{
    std::printf("  locate file: the others with it\n");
    const QDir root(QDir(c.dir).filePath(QStringLiteral("locate")));
    const QDir now(root.filePath(QStringLiteral("now")));
    QDir().mkpath(now.path());
    const auto at = [&](const char *path) { return root.filePath(QLatin1String(path)); };

    Project p;
    QWidget window;
    MediaPoolPanel panel(p.mediaPool(), &window);
    TabSidebar sidebar(TabSidebar::Side::Left, QStringLiteral("locateSidebar"), &window);
    MediaImporter importer(&p, &panel, &sidebar, standIns().probe, &window);
    // Missing files, all of one length and size, as the stand-in reads them.
    const auto missing = [&](const QStringList &paths) {
        for (const MediaItem &m : QList<MediaItem>(p.mediaPool()->items()))
            p.mediaPool()->remove({m.path});
        for (const QString &path : paths) {
            MediaItem m;
            m.path = path;
            m.durationMs = kClipMs;
            m.width = 7680;
            m.height = 3840;
            p.mediaPool()->add(m);
            CHECK(p.mediaPool()->item(path) && p.mediaPool()->item(path)->missing);
        }
    };
    // What locating `path` at `picked` finds, as "old > new", the picked first.
    const auto located = [&](const QString &path, const QString &picked) {
        answerFileDialog(picked);
        QStringList out;
        for (const auto &[from, to] : importer.locate(path))
            out << from + QStringLiteral(" > ") + to.path;
        return out;
    };
    const auto pair = [](const QString &from, const QString &to) {
        return from + QStringLiteral(" > ") + to;
    };
    writeFile(at("now/one.insv"));
    writeFile(at("now/two.insv"));

    // The folder moved as a whole: one pick for both.
    missing({at("cardA/one.insv"), at("cardA/two.insv")});
    CHECK((located(at("cardA/one.insv"), at("now/one.insv")) ==
           QStringList{pair(at("cardA/one.insv"), at("now/one.insv")),
                       pair(at("cardA/two.insv"), at("now/two.insv"))}));

    // Another card's recordings, one of the picked file's name and one of
    // its neighbour's: neither is the file found here.
    missing({at("cardB/one.insv"), at("cardB/two.insv"), at("cardA/one.insv")});
    CHECK((located(at("cardA/one.insv"), at("now/one.insv")) ==
           QStringList{pair(at("cardA/one.insv"), at("now/one.insv"))}));

    // Picked under a new name that another missing file had: the file
    // is the picked one's alone.
    missing({at("cardA/one.insv"), at("cardA/two.insv")});
    CHECK((located(at("cardA/one.insv"), at("now/two.insv")) ==
           QStringList{pair(at("cardA/one.insv"), at("now/two.insv"))}));

    // The same, with a file of the take whose clip was picked.
    writeFile(at("now/VID_20260101_150000_00_001.insv"));
    writeFile(at("now/VID_20260101_150000_10_001.insv"));
    missing({at("cardA/ride.insv"), at("cardA/VID_20260101_150000_10_001.insv")});
    CHECK((located(at("cardA/ride.insv"), at("now/VID_20260101_150000_00_001.insv")) ==
           QStringList{pair(at("cardA/ride.insv"), at("now/VID_20260101_150000_00_001.insv"))}));
}

// The next message boxes -- not the progress dialogs between them, which are
// modal too -- answered in turn with these buttons; their texts go to
// `texts`.
void answerBoxes(const QStringList &buttons, QStringList *texts = nullptr)
{
    ++g_dialogAnswers;
    if (texts)
        texts->clear();
    auto *timer = new QTimer;
    timer->setInterval(10);
    QObject::connect(
        timer, &QTimer::timeout,
        [timer, texts, left = buttons, last = QPointer<QMessageBox>(), waited = 0]() mutable {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || box == last) {
                waited += 10;
                if (waited < 5000)
                    return;
                std::printf("FAIL  no box came up to answer \"%s\"\n", qPrintable(left.first()));
                ++g_failures;
                left.clear();
            } else {
                last = box;
                waited = 0;
                if (texts)
                    *texts << box->text();
                const QString wanted = left.takeFirst();
                QAbstractButton *button = nullptr;
                for (QAbstractButton *b : box->buttons())
                    if (b->text().remove(QLatin1Char('&')) == wanted)
                        button = b;
                CHECK(button);
                if (left.isEmpty())
                    timer->stop();
                button ? button->click() : box->reject();
            }
            if (left.isEmpty()) {
                timer->stop();
                timer->deleteLater();
                --g_dialogAnswers;
            }
        });
    timer->start();
}

// Copy files / folder into project…: the copies are in the project's media/
// and in the pool, whole takes, one step to undo; the originals are as they
// were.
void testCopyIntoProject(const Ctx &c)
{
    std::printf("  copy into project\n");
    const QDir root(QDir(c.dir).filePath(QStringLiteral("copy")));
    const auto at = [&](const char *path) { return root.filePath(QLatin1String(path)); };
    for (const char *dir : {"cardA", "cardB", "empty"})
        QDir().mkpath(at(dir));

    Project p;
    QWidget window;
    MediaPoolPanel panel(p.mediaPool(), &window);
    TabSidebar sidebar(TabSidebar::Side::Left, QStringLiteral("copySidebar"), &window);
    int saves = 0;
    MediaCopier copier(
        &p, &panel, &sidebar, standIns().probe,
        [&] {
            ++saves;
            const QString file = projectfolder::create(root.path(), QStringLiteral("Trip"));
            return p.save(file);
        },
        [&](const MediaCopier::Relinks &relinks) {
            for (const auto &[from, to] : relinks)
                p.relinkMedia(from, to);
        },
        &window);
    const auto done = [&] { return waitFor([&] { return !copier.busy(); }); };
    const QString media = at("Trip/media");

    // A two-file take, picked by both its files, its backup sound, and a
    // file that isn't media.
    const QString lens0 = at("cardA/VID_20260101_160000_00_001.insv");
    const QString lens1 = at("cardA/VID_20260101_160000_10_001.insv");
    const QString backup = at("cardA/VID_20260101_160000_00_001_backup.wav");
    const QString notes = at("cardA/notes.txt");
    for (const QString &f : {lens0, lens1, backup, notes})
        writeFile(f);

    // Not saved yet: asked to, and nothing happens when that's refused.
    answerBoxes({QStringLiteral("Cancel")});
    copier.copyIn({lens0});
    CHECK(saves == 0 && !copier.busy() && p.mediaPool()->count() == 0);

    // Saved, then the copy itself refused.
    QStringList said;
    answerBoxes({QStringLiteral("Save project as…"), QStringLiteral("Cancel")}, &said);
    copier.copyIn({lens0});
    CHECK(saves == 1 && copier.busy());
    CHECK(done());
    CHECK(said.size() == 2 && said[1].contains(QLatin1String("Copy 3 files")));
    CHECK(p.mediaPool()->count() == 0 && !QFileInfo::exists(media));

    answerBoxes({QStringLiteral("Copy"), QStringLiteral("OK")}, &said);
    copier.copyIn({lens1, lens0, notes});
    CHECK(waitFor([&] { return said.size() == 2 && !QApplication::activeModalWidget(); }));
    CHECK(done());
    CHECK(said.size() == 2 && said[1].contains(QLatin1String("notes.txt")));
    const QString copy0 = media + QStringLiteral("/VID_20260101_160000_00_001.insv");
    CHECK(p.mediaPool()->count() == 1);
    const MediaItem *item = p.mediaPool()->item(copy0);
    CHECK(item && !item->missing);
    CHECK(item && item->companions ==
                      QStringList{media + QStringLiteral("/VID_20260101_160000_10_001.insv")});
    CHECK(QFileInfo::exists(media + QStringLiteral("/VID_20260101_160000_00_001_backup.wav")));
    CHECK(QFileInfo::exists(lens0) && QFileInfo::exists(lens1) && QFileInfo::exists(backup));
    CHECK(panel.selectedPaths() == QStringList{copy0});
    p.undo();
    CHECK(p.mediaPool()->count() == 0 && QFileInfo::exists(copy0));

    // Again: nothing to copy, so nothing is asked; the copy is added.
    copier.copyIn({lens0});
    CHECK(done());
    CHECK(p.mediaPool()->count() == 1 && p.mediaPool()->contains(copy0));

    // A folder: another card's clip of the same name, and a file that's in
    // the project folder already. An empty one is said to be.
    writeFile(at("cardB/VID_20260101_160000_00_001.insv"));
    {
        QFile f(at("cardB/VID_20260101_160000_00_001.insv"));
        CHECK(f.open(QIODevice::Append) && f.write("another recording") > 0);
    }
    writeFile(media + QStringLiteral("/own.insv"));
    answerBoxes({QStringLiteral("OK"), QStringLiteral("Copy")}, &said);
    copier.copyIn({at("empty"), at("cardB"), media + QStringLiteral("/own.insv")});
    CHECK(done());
    CHECK(said.size() == 2 && said[0].contains(QLatin1String("No video or audio files")));
    CHECK(said.size() == 2 && said[1].contains(QLatin1String("Copy 1 file ")));
    CHECK(p.mediaPool()->count() == 3);
    CHECK(p.mediaPool()->contains(media + QStringLiteral("/own.insv")));
    CHECK(p.mediaPool()->contains(
        media + QStringLiteral("/VID_20260101_160000_00_001 2/VID_20260101_160000_00_001.insv")));

    // One the project uses from where it is: the copy takes its place.
    const QString used = at("cardA/used.insv");
    writeFile(used);
    MediaItem m;
    m.path = used;
    m.durationMs = kClipMs;
    m.marks = {500};
    CHECK(p.mediaPool()->add(m));
    answerBoxes({QStringLiteral("Copy")});
    copier.copyIn({used});
    CHECK(done());
    CHECK(p.mediaPool()->count() == 4 && !p.mediaPool()->contains(used));
    const MediaItem *copied = p.mediaPool()->item(media + QStringLiteral("/used.insv"));
    CHECK(copied && copied->marks == QList<qint64>{500});

    // The project folder moved: its media with it.
    QString error;
    CHECK(p.save(p.filePath(), &error));
    CHECK(QDir().rename(at("Trip"), at("Moved")) &&
          QFile::rename(at("Moved/Trip.orp"), at("Moved/Moved.orp")));
    Project moved;
    CHECK(moved.load(at("Moved/Moved.orp"), &error));
    CHECK(moved.mediaPool()->count() == 4);
    for (const MediaItem &m : moved.mediaPool()->items())
        CHECK(!m.missing && m.path.startsWith(at("Moved/media/")));
}

// Copy all media into project…, in the window: the clips on the timeline and
// their plate scans go over to the copies, playback opens them, one undo goes
// back to the originals; a missing file's clip is left, and named.
void testCopyAllIntoProject(const Ctx &c)
{
    std::printf("  copy all media into project\n");
    const QDir root(QDir(c.dir).filePath(QStringLiteral("copyAll")));
    const auto at = [&](const char *path) { return root.filePath(QLatin1String(path)); };
    QDir().mkpath(at("card"));
    const QString lens0 = at("card/VID_20260101_170000_00_001.insv");
    const QString lens1 = at("card/VID_20260101_170000_10_001.insv");
    const QString second = at("card/second.insv"), away = at("card/away.insv");
    const QString unused = at("card/unused.insv");
    for (const QString &f : {lens0, lens1, second, away, unused})
        writeFile(f);

    const QString orp = projectfolder::create(root.path(), QStringLiteral("All"));
    const QString media = projectfolder::mediaDir(orp);
    const QString own = media + QStringLiteral("/own.insv");
    QDir().mkpath(media);
    writeFile(own);
    const QString cache = projectfolder::cacheDir(orp);
    const QString key = PlateScanCache::newKey();
    {
        Project p;
        for (const QString &path : {lens0, second, lens0, away, own})
            p.timeline()->appendClip(path, kClipMs, kFps);
        p.timeline()->setClipPlateScan(p.timeline()->clipAt(0).id, key);
        MediaItem m;
        m.path = unused;
        m.durationMs = kClipMs;
        p.mediaPool()->add(m);
        CHECK(p.save(orp));
    }
    const QString scan = PlateScanCache::diskPathIn(cache, lens0, key);
    QDir().mkpath(QFileInfo(scan).absolutePath());
    writeFile(scan);
    QFile::rename(away, away + QStringLiteral(".off"));

    MainWindow w(nullptr, standIns());
    answerMessageBox(QStringLiteral("OK")); // the missing-media warning
    w.openProject(orp);
    auto *project = w.findChild<Project *>();
    QAction *copyAll = find<QAction>(&w, "copyAllAction");
    CHECK(project && copyAll);
    if (!project || !copyAll)
        return;
    const Timeline *timeline = project->timeline();
    const auto sources = [&] {
        QStringList out;
        for (int i = 0; i < timeline->count(); ++i)
            out << timeline->clipAt(i).sourcePath;
        return out;
    };
    const QStringList before = sources();
    CHECK((before == QStringList{lens0, second, lens0, away, own}));
    QStringList said;
    answerBoxes({QStringLiteral("Copy"), QStringLiteral("OK")}, &said);
    copyAll->trigger();
    CHECK(waitFor([&] { return said.size() == 2 && !QApplication::activeModalWidget(); }));
    CHECK(said.size() == 2 && said[0].contains(QLatin1String("Copy 4 files")));
    CHECK(said.size() == 2 && said[1].contains(QLatin1String("away.insv")));

    const QString copy0 = media + QStringLiteral("/VID_20260101_170000_00_001.insv");
    const QString copy2 = media + QStringLiteral("/second.insv");
    const QStringList after{copy0, copy2, copy0, away, own};
    CHECK(sources() == after);
    CHECK(QFileInfo::exists(media + QStringLiteral("/VID_20260101_170000_10_001.insv")));
    CHECK(project->mediaPool()->contains(media + QStringLiteral("/unused.insv")));
    CHECK(project->mediaPool()->count() == 5 && !project->mediaPool()->contains(lens0));
    CHECK(timeline->clipAt(0).plateScan == key);
    CHECK(QFileInfo::exists(PlateScanCache::diskPathIn(cache, copy0, key)));
    CHECK(QFileInfo::exists(scan)); // for an undo
    CHECK(waitFor([&] { return wasOpened(copy0); }));
    CHECK(!timeline->clipAt(0).mediaMissing && timeline->clipAt(3).mediaMissing);

    // One step, both ways.
    CHECK(project->canUndo());
    project->undo();
    CHECK(sources() == before && !project->canUndo());
    CHECK(project->mediaPool()->contains(lens0) && project->mediaPool()->contains(unused));
    project->redo();
    CHECK(sources() == after);

    // Again, with the missing one back: it alone, into media/ too. Then all
    // is there.
    QFile::rename(away + QStringLiteral(".off"), away);
    answerBoxes({QStringLiteral("Copy")}, &said);
    copyAll->trigger();
    CHECK(waitFor([&] { return sources().at(3) != away; }));
    CHECK(said.size() == 1 && said[0].contains(QLatin1String("Copy 1 file ")));
    CHECK(sources().at(3) == media + QStringLiteral("/away.insv"));
    answerBoxes({QStringLiteral("OK")}, &said);
    copyAll->trigger();
    CHECK(waitFor([&] { return said.size() == 1; }));
    CHECK(said.size() == 1 && said[0].contains(QLatin1String("in its folder already")));

    // Without the originals, from another place: all there.
    QString error;
    CHECK(project->save(project->filePath(), &error));
    CHECK(QDir(at("card")).removeRecursively());
    CHECK(project->recheckMissingMedia().gone.isEmpty());
}

// Saved in place, then reopened in a second window.
void testSaveAndReopen(const Ctx &c)
{
    QString error;
    CHECK(c.project->save(c.orp, &error));
    const int tracks = c.timeline->trackCount();
    trigger(c, "addAudioTrackAction");
    // The first clip split: the panels show its split on opening, before
    // anything is clicked.
    const pane::Split before = c.timeline->clipAt(0).split;
    pane::Split grid;
    grid.layout = pane::Layout::Grid;
    c.timeline->setClipSplit(c.timeline->clipAt(0).id, grid, 0);
    CHECK(c.project->modified());
    trigger(c, "saveProjectAction");
    CHECK(!c.project->modified());

    MainWindow again(nullptr, standIns());
    auto *project2 = again.findChild<Project *>();
    again.openProject(c.orp);
    CHECK(project2 && project2->timeline()->count() == c.timeline->count());
    CHECK(project2 && project2->timeline()->trackCount() == tracks + 1);
    CHECK(project2 && !project2->modified());
    auto *layout = find<QComboBox>(&again, "splitLayoutCombo");
    auto *paneCombo = find<QComboBox>(&again, "activePaneCombo");
    CHECK(layout && layout->currentData().toInt() == int(pane::Layout::Grid) &&
          layout->isEnabledTo(&again));
    CHECK(paneCombo && paneCombo->count() == 4);

    c.timeline->setClipSplit(c.timeline->clipAt(0).id, before, 0);
}

// Leaving a modified project asks first: Cancel stays, Discard leaves.
void testCloseWithChanges(const Ctx &c)
{
    trigger(c, "addAudioTrackAction");
    CHECK(c.project->modified());
    auto *pages = c.w->findChild<QStackedWidget *>();
    QWidget *library = c.w->findChild<QWidget *>(QStringLiteral("projectLibrary"));

    answerMessageBox(QStringLiteral("Cancel"));
    trigger(c, "projectLibraryAction");
    CHECK(pages && pages->currentWidget() != library);

    answerMessageBox(QStringLiteral("Discard"));
    trigger(c, "projectLibraryAction");
    CHECK(pages && pages->currentWidget() == library);
}

void testNewProject(const Ctx &c)
{
    fillProjectDialog(c, QStringLiteral("Second"));
    trigger(c, "newProjectAction");
    const QString expected = QDir(c.dir).filePath(QStringLiteral("Second/Second.orp"));
    CHECK(c.project->filePath() == expected);
    CHECK(QFile::exists(expected));
    CHECK(c.timeline->count() == 0);
    auto *pages = c.w->findChild<QStackedWidget *>();
    CHECK(pages && pages->currentWidget() == find<QSplitter>(c.w, "editorSplitter"));
}

// A file imported while New project's dialog or Open project's file picker
// is open (a card's probes finishing) is a change the save question before
// the dialog didn't cover: it's asked again before the project goes, and
// Cancel keeps the project with the file -- and takes back the new
// project's folder the dialog made.
void testLateImportAsksAgain(const Ctx &c)
{
    std::printf("  late import asks again\n");
    CHECK(c.project->save(c.project->filePath())); // no question before the dialog
    const QString current = c.project->filePath();
    MediaPool *pool = c.project->mediaPool();
    const auto lands = [pool](const QString &path) {
        MediaItem item;
        item.path = path;
        item.kind = MediaItem::Kind::Audio;
        item.durationMs = 3000;
        pool->add(item);
    };

    const QString late = QDir(c.dir).filePath(QStringLiteral("late-new.wav"));
    whenDialog([&](QWidget *w) {
        lands(late);
        answerMessageBox(QStringLiteral("Cancel"));
        auto *nameEdit = w->findChild<QLineEdit *>(QStringLiteral("projectName"));
        auto *location = w->findChild<QLineEdit *>(QStringLiteral("projectLocation"));
        CHECK(nameEdit && location);
        if (nameEdit && location) {
            nameEdit->setText(QStringLiteral("Fourth"));
            location->setText(c.dir);
        }
        if (auto *dialog = qobject_cast<QDialog *>(w))
            dialog->accept();
    });
    trigger(c, "newProjectAction");
    CHECK(c.project->filePath() == current);
    CHECK(pool->contains(late));
    CHECK(c.project->modified());
    CHECK(!QFileInfo::exists(QDir(c.dir).filePath(QStringLiteral("Fourth"))));

    CHECK(c.project->save(current));
    const QString lateOpen = QDir(c.dir).filePath(QStringLiteral("late-open.wav"));
    whenDialog([&](QWidget *w) {
        lands(lateOpen);
        answerMessageBox(QStringLiteral("Cancel"));
        auto *name = w->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        CHECK(name);
        if (name)
            name->setText(c.orp);
        static_cast<QDialog *>(w)->accept();
    });
    trigger(c, "openProjectAction");
    CHECK(c.project->filePath() == current);
    CHECK(pool->contains(lateOpen));
    CHECK(c.project->modified());

    pool->remove({late, lateOpen});
    CHECK(c.project->save(current));
}

// A new project starts from scratch: the settings shown for the last
// project's clip, its view direction and the reframe arm don't carry over.
void testNewProjectResets(const Ctx &c)
{
    auto *exposure = find<QSlider>(c.w, "colourExposure");
    auto *mode = find<QComboBox>(c.w, "stabilizationMode");
    auto *arm = find<QToolButton>(c.w, "reframeArmButton");
    if (!exposure || !mode || !arm)
        return;
    c.w->openProject(c.orp);
    CHECK(c.timeline->count() > 0);
    settle(c);
    CHECK(seekTo(c, 500));
    const int clipId = c.timeline->clipAt(0).id;
    c.timeline->setClipStabilization(
        clipId, orbiscore::StabConfig::preset(orbiscore::StabMode::LeanFollow));
    exposure->setValue(10); // +1.0 EV
    CHECK(waitFor([&] { return mode->currentIndex() != 0; }));
    arm->setChecked(true);
    c.w->viewport()->SetPose({1.0f, 0.3f, 0.1f, 1.0f});
    CHECK(c.project->save(c.project->filePath())); // nothing to ask about leaving

    fillProjectDialog(c, QStringLiteral("Third"));
    trigger(c, "newProjectAction");
    CHECK(c.timeline->count() == 0);
    CHECK(exposure->value() == 0 && !exposure->isEnabled());
    CHECK(mode->currentIndex() == 0);
    CHECK(!arm->isChecked());
    const EquirectViewportWindow *v = c.w->viewport();
    const ReframePose ahead;
    CHECK(v->Yaw() == ahead.yaw && v->Pitch() == ahead.pitch && v->Roll() == ahead.roll &&
          v->Pose().fov == ahead.fov && v->Pose().distortion == ahead.distortion);
}

// The Reframe panel's Natural and Fisheye reach the viewport's live pose (the
// viewport takes a pose field by field).
void testNaturalReachesViewport(const Ctx &c)
{
    c.w->openProject(c.orp);
    CHECK(c.timeline->count() > 0);
    settle(c);
    CHECK(seekTo(c, 500));
    auto *natural = find<QSlider>(c.w, "reframeNatural");
    if (!natural)
        return;
    natural->setValue(60);
    CHECK(waitFor([&] { return c.w->viewport()->Pose().panini == 0.6f; }));
    natural->setValue(0);
    CHECK(waitFor([&] { return c.w->viewport()->Pose().panini == 0.0f; }));
    // And Fisheye, up to the mirror ball.
    auto *fisheye = find<QSlider>(c.w, "reframeFisheye");
    if (!fisheye)
        return;
    fisheye->setValue(200);
    CHECK(waitFor([&] { return c.w->viewport()->Pose().fisheye == 2.0f; }));
    fisheye->setValue(0);
    CHECK(waitFor([&] { return c.w->viewport()->Pose().fisheye == 0.0f; }));
}

// Pitch has no limit: the Reframe panel's Pitch past 90 reaches the
// viewport as it is, a drag carries on over the top, and there, upside
// down, a drag across turns the other way so the picture follows the mouse.
void testPitchOverTheTop(const Ctx &c)
{
    c.w->openProject(c.orp);
    CHECK(c.timeline->count() > 0);
    settle(c);
    CHECK(seekTo(c, 500));
    auto *pitch = find<QDoubleSpinBox>(c.w, "reframePitch");
    if (!pitch)
        return;
    constexpr float kDeg = std::numbers::pi_v<float> / 180.0f;
    EquirectViewportWindow *v = c.w->viewport();
    pitch->setValue(135.0);
    CHECK(waitFor([&] { return std::abs(v->Pitch() - 135.0f * kDeg) < 1e-4f; }));

    const auto drag = [v](QPoint by) {
        const QPointF from(40, 40), to = from + by;
        QMouseEvent press(QEvent::MouseButtonPress, from, v->mapToGlobal(from), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &press);
        QMouseEvent move(QEvent::MouseMove, to, v->mapToGlobal(to), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
        QCoreApplication::sendEvent(v, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, to, v->mapToGlobal(to), Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &release);
    };
    v->SetPose({0.0f, 80.0f * kDeg, 0.0f, 1.2});
    drag({0, -60}); // up 0.3 rad: past straight up
    CHECK(v->Pitch() > 95.0f * kDeg && v->Pitch() < 100.0f * kDeg);
    float yaw = v->Yaw();
    drag({20, 0});
    CHECK(v->Yaw() > yaw); // over the top: the other way ...
    v->SetPose({0.0f, 0.0f, 0.0f, 1.2});
    drag({20, 0});
    CHECK(v->Yaw() < 0.0f); // ... from level
    v->SetPose({0.0f, 0.0f, 0.0f, 1.2});
}

// The last clip removed during playback: playing stops, and a clip added
// after it stays paused until Play.
void testEmptyTimelineStops(const Ctx &c)
{
    auto *play = find<QToolButton>(c.w, "playerPlayButton");
    if (!play)
        return;
    const QImage playIcon =
        theme::icon(QStringLiteral("play"), theme::IconTone::Accent).pixmap(16).toImage();
    const auto showsPlay = [&] { return play->icon().pixmap(16).toImage() == playIcon; };
    if (c.timeline->count() == 0)
        c.timeline->appendClip(c.clipA, kClipMs, kFps);
    CHECK(seekTo(c, 0));
    play->click();
    CHECK(waitFor([&] { return c.timelineWidget->playhead() > 300; }));
    CHECK(!showsPlay());
    const auto *trackButton = c.w->findChild<QPushButton *>(QStringLiteral("trackSubjectButton"));
    const bool canTrack = trackButton && trackButton->isEnabled(); // its model is here
    while (c.timeline->count() > 0)
        c.timeline->removeClip(c.timeline->clipAt(0).id);
    CHECK(waitFor(showsPlay));
    // A clip cut from a video is tracked with nothing on the timeline too.
    auto *panel = find<MediaPoolPanel>(c.w, "mediaPoolPanel");
    auto *track = find<QPushButton>(c.w, "trackSubjectButton");
    if (panel && track) {
        CHECK(!track->isEnabled());
        emit panel->previewRequested(c.clipA);
        emit panel->previewRequested(c.clipA); // pause
        key(c, Qt::Key_I);
        CHECK(c.project->mediaPool()->clips().size() == 1);
        CHECK(track->isEnabled() == canTrack);
        CHECK(!screenshotName(c).isEmpty());
        for (const MediaClip &m : QList<MediaClip>(c.project->mediaPool()->clips()))
            c.project->mediaPool()->removeClip(m.id);
        key(c, Qt::Key_Escape);
        settle(c);
    }
    c.timeline->appendClip(c.clipA, kClipMs, kFps);
    QTest::qWait(600);
    CHECK(showsPlay() && c.timelineWidget->playhead() == 0);
    // Play still works.
    play->click();
    CHECK(waitFor([&] { return c.timelineWidget->playhead() > 300; }));
    play->click();
}

// G groups the keyframes selected in a clip's keyframe lane, Shift+G
// ungroups the whole group; a selection holding a key already in a group
// is refused with a notice (a group is never split), and ungrouping wants
// the whole group selected.
void testKeyframeGroupKeys(const Ctx &c)
{
    std::printf("  keyframe group keys\n");
    c.w->openProject(c.orp);
    CHECK(c.timeline->count() > 0);
    settle(c);
    const int a = c.timeline->clipAt(0).id;
    for (qint64 t : {500, 1500, 2500, 3500})
        c.timeline->upsertClipReframeKey(a, t, {});
    settle(c);
    TimelineWidget *w = c.timelineWidget;
    const auto *vs = w->findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
    if (!vs || vs->value() != 0)
        return;
    const int left = 180 + 3;
    const int width = w->width() - left - 3 - (vs->isVisible() ? 12 : 0);
    const qint64 total = c.timeline->totalDurationMs();
    const auto lane = [&](qint64 ms) {
        return QPoint(left + int(ms * width / total), 14 + 50 - 5);
    };
    const auto sweep = [&](qint64 fromMs, qint64 toMs) {
        QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, lane(fromMs));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(w, lane(fromMs + (toMs - fromMs) * i / 8));
        QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, lane(toMs));
    };
    const ReframeTrack &track = c.timeline->clipById(a)->reframe;

    sweep(1000, 3000);
    CHECK(w->selectedKeys() == (QVector<qint64>{1500, 2500}));
    key(c, Qt::Key_G);
    settle(c);
    int g = 0;
    for (const ReframeKey &k : track.keys()) {
        if (k.timeMs == 1500 || k.timeMs == 2500) {
            CHECK(k.group > 0);
            if (g == 0)
                g = k.group;
            else
                CHECK(k.group == g);
        } else {
            CHECK(k.group == 0);
        }
    }
    CHECK(g > 0 && track.groupOffsetKeys(g).size() == 1); // its transform key

    // One key of the group alone: G refuses it, Shift+G asks for the whole
    // group.
    auto *notice = find<QLabel>(c.w, "editNotice");
    sweep(1300, 1700);
    CHECK(w->selectedKeys() == (QVector<qint64>{1500}));
    key(c, Qt::Key_G);
    if (notice)
        CHECK(
            waitFor([&] { return notice->text().contains(QLatin1String("already in a group")); }));
    CHECK(w->selectedKeyGroup() == 0);
    key(c, Qt::Key_G, Qt::ShiftModifier);
    if (notice)
        CHECK(waitFor([&] { return notice->text().contains(QLatin1String("whole group")); }));
    CHECK(g > 0 && !track.groupOffsetKeys(g).isEmpty()); // still one group

    // A selection with a gap left out (500 and 3500, not the group between
    // them) is refused too: a group is one unbroken run of keyframes.
    sweep(300, 700);
    CHECK(w->selectedKeys() == (QVector<qint64>{500}));
    QTest::mousePress(w, Qt::LeftButton, Qt::ControlModifier, lane(3300));
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(w, lane(3300 + 400 * i / 8));
    QTest::mouseRelease(w, Qt::LeftButton, Qt::ControlModifier, lane(3700));
    CHECK(w->selectedKeys() == (QVector<qint64>{500, 3500}));
    key(c, Qt::Key_G);
    if (notice)
        CHECK(waitFor([&] {
            return notice->text().contains(QLatin1String("between the first and the last"));
        }));
    CHECK(track.groupIds() == QList<int>({g}));

    // The whole group selected: Shift+G ungroups it.
    sweep(1000, 3000);
    CHECK(w->selectedKeyGroup() == g);
    key(c, Qt::Key_G, Qt::ShiftModifier);
    settle(c);
    for (const ReframeKey &k : track.keys())
        CHECK(k.group == 0);
    CHECK(track.groupIds().isEmpty());

    // Easing with several keys selected sets all of theirs, as one step; it
    // shows the one they share, or none where they differ.
    using keytrack::Ease;
    if (auto *ease = find<QComboBox>(c.w, "reframeEaseCombo")) {
        const auto pick = [&](Ease e) {
            const int i = ease->findData(int(e));
            ease->setCurrentIndex(i);
            emit ease->activated(i);
            settle(c);
        };
        const auto eases = [&] {
            QList<Ease> all;
            for (const ReframeKey &k :
                 c.timeline->clipAt(0).reframe.keys()) // an undo gives new ids
                all.append(k.ease);
            return all;
        };
        const Ease s = Ease::Smooth, l = Ease::Linear;
        sweep(1000, 3000);
        CHECK(eases() == (QList<Ease>{s, s, s, s}));
        CHECK(ease->isEnabled() && ease->currentData().toInt() == int(s));
        pick(l);
        CHECK(eases() == (QList<Ease>{s, l, l, s}));
        sweep(300, 3000);
        CHECK(w->selectedKeys().size() == 3);
        CHECK(ease->isEnabled() && ease->currentIndex() == -1); // Mixed
        pick(Ease::Out);
        CHECK(eases() == (QList<Ease>{Ease::Out, Ease::Out, Ease::Out, s}));
        c.project->undo();
        settle(c);
        CHECK(eases() == (QList<Ease>{s, l, l, s}));
    }

    c.timeline->clearClipReframe(c.timeline->clipAt(0).id);
    w->clearKeySelection();
    settle(c);
}

// With a keyframe group selected the view keys the group's offset: K sets
// an offset keyframe from the viewport's view, armed authoring keys a Group
// field edit and a viewport drag, and a change of Distortion is a keyframe
// edit instead (per keyframe, not an offset).
void testKeyframeGroupKeying(const Ctx &c)
{
    std::printf("  keyframe group keying\n");
    c.w->openProject(c.orp);
    CHECK(c.timeline->count() > 0);
    settle(c);
    const int a = c.timeline->clipAt(0).id;
    const qint64 at1500 = c.timeline->clipAt(0).sourceAtLocalMs(1500);
    const qint64 at2000 = c.timeline->clipAt(0).sourceAtLocalMs(2000);
    const qint64 at2500 = c.timeline->clipAt(0).sourceAtLocalMs(2500);
    for (qint64 t : {500, 1500, 2500, 3500})
        c.timeline->upsertClipReframeKey(a, t, {});
    const int g = c.timeline->addClipReframeGroup(a, QList<qint64>{1500, 2500}, 0);
    CHECK(g > 0);
    c.timeline->upsertClipReframeKey(a, 1500, ReframePose{0.1f, 0.0f, 0.0f, 2.0f});
    c.timeline->upsertClipReframeKey(a, 2500, ReframePose{0.4f, 0.0f, 0.0f, 2.0f});
    settle(c);
    TimelineWidget *w = c.timelineWidget;
    const auto *vs = w->findChild<QScrollBar *>(QStringLiteral("timelineVScroll"));
    if (!vs || vs->value() != 0)
        return;
    const int left = 180 + 3;
    const int width = w->width() - left - 3 - (vs->isVisible() ? 12 : 0);
    const qint64 total = c.timeline->totalDurationMs();
    const auto lane = [&](qint64 ms) {
        return QPoint(left + int(ms * width / total), 14 + 50 - 5);
    };
    // Select the whole group: sweep its keys in the lane.
    QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, lane(1000));
    for (int i = 1; i <= 8; ++i)
        QTest::mouseMove(w, lane(1000 + 2000 * i / 8));
    QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, lane(3000));
    CHECK(w->selectedKeyGroup() == g);

    EquirectViewportWindow *v = c.w->viewport();
    auto *arm = find<QToolButton>(c.w, "reframeArmButton");
    auto *zoom = find<QDoubleSpinBox>(c.w, "reframeGroupZoom");
    CHECK(arm && zoom);
    if (!arm || !zoom)
        return;

    // K keys the group's offset from the view the viewport shows.
    CHECK(seekTo(c, 1500));
    settle(c);
    ReframePose want = v->Pose();
    want.yaw += 0.25f;
    v->SetPose(want);
    key(c, Qt::Key_K);
    settle(c);
    {
        const ReframeTrack &track = c.timeline->clipById(a)->reframe;
        CHECK(track.groupOffsetKeys(g).size() == 1); // the group's transform key, replaced
        CHECK(std::abs(track.groupOffsetAt(g, at1500).yaw - 0.25f) < 0.02f);
        CHECK(std::abs(track.sample(at1500).yaw - want.yaw) < 0.02f);
    }

    // Armed authoring keys a Group field at the playhead at once.
    CHECK(seekTo(c, 2500));
    settle(c);
    arm->setChecked(true);
    zoom->setValue(150.0);
    settle(c);
    {
        const ReframeTrack &track = c.timeline->clipById(a)->reframe;
        CHECK(track.groupOffsetKeys(g).size() == 2);
        CHECK(std::abs(track.groupOffsetAt(g, at2500).zoom - 1.5f) < 0.02f);
    }

    // Armed, a viewport drag keys the offset the dragged view shows.
    CHECK(seekTo(c, 2000));
    settle(c);
    const float yawBefore = c.timeline->clipById(a)->reframe.sample(at2000).yaw;
    {
        const QPointF from(40, 40), to = from + QPoint(40, 0);
        QMouseEvent press(QEvent::MouseButtonPress, from, v->mapToGlobal(from), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &press);
        QMouseEvent move(QEvent::MouseMove, to, v->mapToGlobal(to), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
        QCoreApplication::sendEvent(v, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, to, v->mapToGlobal(to), Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &release);
    }
    settle(c);
    {
        const ReframeTrack &track = c.timeline->clipById(a)->reframe;
        CHECK(track.groupOffsetKeys(g).size() == 3);
        CHECK(std::abs(track.sample(at2000).yaw - yawBefore) > 0.05f);
        CHECK(std::abs(track.sample(at2000).yaw - v->Yaw()) < 0.02f);
    }

    // With the group selected, a changed Distortion is a keyframe edit: K
    // sets a view keyframe there, leaving the group's offset keys alone.
    arm->setChecked(false);
    settle(c);
    ReframePose bent = v->Pose();
    bent.distortion = 0.5f;
    v->SetPose(bent);
    key(c, Qt::Key_K);
    settle(c);
    {
        const ReframeTrack &track = c.timeline->clipById(a)->reframe;
        CHECK(track.groupOffsetKeys(g).size() == 3);
        const QList<qint64> times = track.keyTimes();
        const int i = times.indexOf(at2000);
        CHECK(i >= 0);
        if (i >= 0)
            CHECK(std::abs(track.keys()[i].pose.distortion - 0.5f) < 1e-6f);
    }

    // Outside the group's keyframes (before its first key, at 500 ms) K
    // refuses the group's offset with a notice and writes nothing. (The
    // distortion key at 2000 joined the group, so select it again.)
    {
        QTest::mousePress(w, Qt::LeftButton, Qt::NoModifier, lane(1000));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(w, lane(1000 + 2000 * i / 8));
        QTest::mouseRelease(w, Qt::LeftButton, Qt::NoModifier, lane(3000));
        CHECK(w->selectedKeyGroup() == g);
        auto *notice = find<QLabel>(c.w, "editNotice");
        CHECK(seekTo(c, 500));
        settle(c);
        ReframePose moved = v->Pose();
        moved.yaw += 0.2f;
        v->SetPose(moved);
        const int keysBefore = c.timeline->clipById(a)->reframe.count();
        key(c, Qt::Key_K);
        settle(c);
        if (notice)
            CHECK(waitFor([&] {
                return notice->text().contains(QLatin1String("between its first and last"));
            }));
        const ReframeTrack &track = c.timeline->clipById(a)->reframe;
        CHECK(track.count() == keysBefore);
        CHECK(track.groupOffsetKeys(g).size() == 3);
    }

    c.timeline->clearClipReframe(a);
    w->clearKeySelection();
    settle(c);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0); // failures before a crash still show
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // Settings, the project library's list and folder, caches: not the user's.
    QTemporaryDir home;
    qputenv("HOME", home.path().toLocal8Bit());
    appSettingsFolder(home.path() + QStringLiteral("/config"));
    qputenv("XDG_DATA_HOME", (home.path() + QStringLiteral("/data")).toLocal8Bit());
    qputenv("XDG_CACHE_HOME", (home.path() + QStringLiteral("/cache")).toLocal8Bit());
    // QFile::moveToTrash needs the data directory's parent to exist.
    for (const char *dir : {"/config", "/data", "/cache"})
        QDir().mkpath(home.path() + QLatin1String(dir));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
#ifdef _WIN32
    // Windows' data and cache folders don't follow XDG_*: Qt's test-mode
    // ones instead (under qttest), emptied so no earlier run's state is in
    // them.
    QStandardPaths::setTestModeEnabled(true);
    for (auto where : {QStandardPaths::AppDataLocation, QStandardPaths::AppLocalDataLocation,
                       QStandardPaths::CacheLocation, QStandardPaths::GenericDataLocation,
                       QStandardPaths::GenericCacheLocation}) {
        const QString dir = QStandardPaths::writableLocation(where);
        if (dir.contains(QLatin1String("qttest")))
            QDir(dir).removeRecursively();
    }
#endif
    QApplication app(argc, argv);
    // As the app does: QApplication applies the user's LC_NUMERIC, and a
    // decimal comma here would make this test write "0,9" into a LUT the
    // app parses with '.'.
    std::setlocale(LC_NUMERIC, "C");
    QApplication::setApplicationName(QStringLiteral("orbis-reframe"));
    theme::apply(app, theme::themes().first());
    watchUnansweredDialogs();

    Ctx c;
    c.dir = home.path();
    c.clipA = home.filePath(QStringLiteral("VID_20260101_120000_00_001.insv"));
    c.clipB = home.filePath(QStringLiteral("VID_20260101_121000_00_002.insv"));
    c.wav = home.filePath(QStringLiteral("tone.wav"));
    c.mp4 = home.filePath(QStringLiteral("phone.mp4"));
    c.hlgMp4 = home.filePath(QStringLiteral("phone-hlg.mp4"));
    c.orp = home.filePath(QStringLiteral("test.orp"));
    writeFile(c.clipA);
    writeFile(c.clipB);
    testmedia::writeWav(c.wav.toStdString(), 3 * testmedia::kWavRate, [](int i) {
        return 0.3 * std::sin(i * 2.0 * M_PI * 440.0 / testmedia::kWavRate);
    });
    testmedia::VideoSpec video;
    video.luma = [](int frame, int, int) { return uint8_t(40 + frame * 3); };
    CHECK(testmedia::writeVideo(c.mp4.toStdString(), video));
    video.hlg = true;
    CHECK(testmedia::writeVideo(c.hlgMp4.toStdString(), video));

    {
        MainWindow w(nullptr, standIns());
        w.resize(1280, 760);
        w.showLibrary();
        w.show();
        w.activateWindow();
        CHECK(QTest::qWaitForWindowActive(&w));
        c.w = &w;
        c.project = w.findChild<Project *>();
        c.timelineWidget = w.findChild<TimelineWidget *>();
        CHECK(c.project && c.timelineWidget);
        if (c.project && c.timelineWidget) {
            c.timeline = c.project->timeline();
            testStartScreen(c);
            testOpenClip(c);
            testPlayback(c);
            testOpenClipNoticeWaitsForPicture(c);
            testAddClipByMenu(c);
            testPlayAcrossCut(c);
            testUndecodableCodec(c);
            testDecodeFailsPartWay(c);
            testBlurRefused(c);
            testProxyOffer(c);
            testNavigationKeys(c);
            testKeysStayInTheirWindow(c);
            testKeyOnTrimOut(c);
            testNumberFieldLetters(c);
            testKeyLaneDelete(c);
            testSelectionHoldsPlayhead(c);
            testReframeKeyCopyPaste(c);
            testReframeKeyPasteOnOtherClip(c);
            testReframeKeyPasteReplacesNearKey(c);
            testReframeKeyPasteUndo(c);
            testReframeKeyBlockCopyPaste(c);
            testReframeKeyMenuPaste(c);
            testReframeKeyPasteTrimNotice(c);
            testStepOntoCut(c);
            testMarkKeys(c);
            testVideoEdits(c);
            testColour(c);
            testStitching(c);
            testStitchingWithoutGuards(c);
            testStitchingCalibratedGuard(c);
            testPreviewLensGuard(c);
            testPreviewStitching(c);
            testPreviewSettings(c);
            testDirectionLock(c);
            testSplitScreen(c);
            testSplitPaneKeyCopyPaste(c);
            testEffects(c);
            testDuplicateClip(c);
            testMediaPool(c);
            testDeleteKeyFollowsFocus(c);
            testTakeFiles(c);
            testAudioTrack(c);
            testOverlay(c);
            testReplacedOverlaySound(c);
            testOverlayLayers(c);
            testFlatMainClip(c);
            testMediaPreview(c);
            testHlgClip(c);
            testTitle(c);
            testTitlePresets(c);
            testGaugePresets(c);
            testTransition(c);
            testClipMode(c);
            testFullScreen(c);
            testTrackSubjectMode(c);
            testViewMenu(c);
            testHelpAndSettingsDialogs(c);
            testSaveAs(c);
            testPasteGradeFromElsewhere(c);
            testLoadLutFromZip(c);
            testLooks(c); // in a project folder: the file goes into its looks/
            testSaveAsTakesLuts();
            testSingleClickDesktop();
            testMeasurementFailureReasons(c);
            testMeasurementAcrossProjects(c);
            testPreviewMeasuring();
#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
            testMeasuringAfterReset(c);
#endif
            testImportAcrossProjects(c);
            testUntestedCamera(c);
            testCachesAfterReplace(c);
            testMenuFileDialogs(c);
            testRecovery(c);
            testLocateMovedFile(c);
            testLocateOtherFiles(c);
            testCopyIntoProject(c);
            testCopyAllIntoProject(c);
            testSaveAndReopen(c);
            testCloseWithChanges(c);
            testNewProject(c);
            testLateImportAsksAgain(c);
            testNewProjectResets(c);
            testNaturalReachesViewport(c);
            testPitchOverTheTop(c);
            testKeyframeGroupKeys(c);
            testKeyframeGroupKeying(c);
            testEmptyTimelineStops(c);
            testOpenTakeFile(c); // replaces the project
            testRemoveFromFileSystem(c);
            testTimelineFileRemoval(c);
            testEscapeOrder(c);
            testShiftRangeAfterReorder(c);
        }
    }
    testWindowGeometry(c);
    testGpuSetting();
    testSettingsTabRemembered();

    if (g_failures == 0)
        std::printf("main_window_test: all checks passed\n");
    else
        std::printf("main_window_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
