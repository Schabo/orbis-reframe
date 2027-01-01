#include "MainWindow.h"
#include "AppSettings.h"
#include "Theme.h"

#include "AboutDialog.h"
#include "GpuSetting.h"
#include "ProjectLibraryPage.h"
#include "SystemCheck.h"

#include "../core/Log.h"

#include <QAbstractSpinBox>
#include <QPlainTextEdit>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QColorDialog>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QFile>
#include <QLocale>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPlatformSurfaceEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QShortcut>
#include <QStyle>
#include <QTextEdit>
#include <QTimer>
#include <QStackedWidget>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

#include <IStitchSource.h> // stitch::PreviewStitchConfig
#include "ClipMetadata.h"  // camera::ReadClipMetadata

#include "AudioPlayer.h"
#ifdef ORBIS_REFRAME_HAVE_TRACKING
#include "SubjectTrackController.h"
#endif
#ifdef ORBIS_REFRAME_HAVE_PLATE_SCAN
#include "PlateJobController.h" // ~MainWindow deletes m_plateJobs
#endif
#include "ClipMeasurements.h"
#include "ExportRunner.h"
#include "RenderJobs.h"
#include "MediaCopier.h"
#include "MediaImporter.h"
#include "MediaPoolPanel.h"
#include "TakeFiles.h"
#include "TitlePresets.h"
#include "TitlesPanel.h"
#include "TransitionsPanel.h"
#include "EffectsPanel.h"
#include "PlaybackController.h"
#include "ProjectFiles.h"
#include "ProjectSettingsDialog.h"
#include "SettingsPanel.h"
#include "SettingsSidebar.h"
#include "TabSidebar.h"
#include "TimelineWidget.h"
#include "TrackFiles.h"
#include "ThumbnailCache.h"
#include "../core/Autosave.h"
#include "../core/GuideGeometry.h"
#include "WaveformCache.h"
#include "ClipFactsCache.h"
#include "ClipModeWidget.h"
#include "TelemetryCache.h"
#include "PlayerBar.h"
#include "ProxyOfferBar.h"
#include "EditToolbar.h"
#include "UserManual.h"
#include "panels/AudioPanel.h"
#include "panels/ClipEffectsPanel.h"
#include "panels/ColourPanel.h"
#include "panels/MediaInfoPanel.h"
#include "panels/OverlayPanel.h"
#include "panels/GaugePanel.h"
#include "panels/AnimationPanel.h"
#include "panels/TitleLookPanel.h"
#include "panels/TitleTextPanel.h"
#include "panels/PrivacyPanel.h"
#include "panels/ReframePanel.h"
#include "panels/SplitScreenPanel.h"
#include "panels/StabilizationPanel.h"
#include "panels/StitchingPanel.h"
#include "../core/ClipItem.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/ProjectLibrary.h"
#include "../core/Timeline.h"
#include "../core/Version.h"
#include "../render/EquirectViewportWindow.h"

MainWindow::MainWindow(QVulkanInstance *vulkanInstance, ClipBackend clipBackend, QWidget *parent)
    : QMainWindow(parent)
    , m_clipBackend(std::move(clipBackend))
{
    setWindowTitle(QStringLiteral("orbis-reframe"));
    m_normalGeometryTimer = new QTimer(this);
    m_normalGeometryTimer->setSingleShot(true);
    m_normalGeometryTimer->setInterval(100); // the maximized state follows the resize
    connect(m_normalGeometryTimer, &QTimer::timeout, this, &MainWindow::noteNormalGeometry);

    QWidget *viewportContainer = createViewport(vulkanInstance);
    qApp->installEventFilter(this); // see eventFilter(): release text fields

    m_timelineWidget = new TimelineWidget(this);
    m_clipModeWidget = new ClipModeWidget(this); // in its place in clip mode
    m_clipModeWidget->hide();
    m_waveforms = new WaveformCache(this); // the timeline's waveforms (scanned in the background)
    m_clipFacts = new ClipFactsCache(m_clipBackend.probe, this);
    m_telemetry = new TelemetryCache({}, this);
    m_editToolbar = new EditToolbar(this);
    m_playerBar = new PlayerBar(this);
    m_proxyOfferBar = new ProxyOfferBar(this);

    setupModel();
    setupSourcesSidebar();
    setupLayout(viewportContainer);
    setupPages();
    setupPlayback();
    connectStitchAndStabilization();
    connectTimeline();
    connectOverlaysAndAudio();
    connectEdits();
    connectReframe();
    connectColour();
    connectEffects();
    connectMeasurements();
    connectPrivacy();
    connectTransitions();
    setupMenus();
    setupViewMenu();
    setupKeyboardShortcuts();
    connectController();
    connectClipMode();
    connectPlayerBar();
    setupMediaCheck();
    connectFullScreen();

    // The normal size, and the place where the platform lets a window choose
    // it, from the last close. The first start uses 1280x760. A saved
    // maximized state comes back on top of the normal size. A size saved on
    // a bigger screen is cut to this one's (the window's minimum size still
    // wins); otherwise leaving the maximized state -- a saved one, or the one
    // GNOME gives a window that big by itself -- gives a window bigger than
    // the screen.
    QSettings settings = appSettings();
    QRect normal = settings.value(QStringLiteral("mainWindow/geometry")).toRect();
    if (normal.isValid() && screen())
        normal.setSize(normal.size().boundedTo(screen()->availableGeometry().size()));
    if (normal.isValid())
        setGeometry(normal);
    else
        resize(1280, 760);
    m_normalGeometry = geometry();
    m_startMaximized = settings.value(QStringLiteral("mainWindow/maximized"), false).toBool();

    m_playbackThread->start();
    setEditorActive(false); // the library is shown until a project opens
}

void MainWindow::restoreStartupWindowState()
{
    if (!m_startMaximized)
        return;
    m_startMaximized = false;
    // A compositor may ignore the geometry set before show, and KDE Wayland
    // uses the size at the maximize request as the size to return to. Apply
    // the normal geometry again, then maximize in the same event turn.
    setGeometry(m_normalGeometry);
    showMaximized();
}

QWidget *MainWindow::createViewport(QVulkanInstance *vulkanInstance)
{
    m_viewport = new EquirectViewportWindow;
    m_viewport->setVulkanInstance(vulkanInstance);
    // Import decoded lens frames from the decoder's Vulkan device
    // (enabled only if supported; the viewport checks before using it).
    m_viewport->setDeviceExtensions({QByteArrayLiteral("VK_KHR_external_memory_fd")});
    // Once Vulkan is up: say if this GPU can't decode video or export.
    // Only the first time -- vulkanReady() repeats after a device loss.
    connect(
        m_viewport, &EquirectViewportWindow::vulkanReady, this,
        [this] { syscheck::warnAtStartup(this, m_viewport); }, Qt::SingleShotConnection);
    // The shaders write display-ready (gamma-encoded) colour, so the swapchain
    // must not encode it again: an *_SRGB format -- the first one a headless
    // Sway offers -- lifted every dark tone.
    m_viewport->setPreferredColorFormats({VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM});
    const auto viewportColors = [this] {
        const theme::Colors &tc = theme::colors();
        m_viewport->SetSurroundColor(tc.surround);
        m_viewport->SetMarkerColors(tc.accent, tc.success, tc.error);
    };
    viewportColors();
    connect(theme::notifier(), &theme::Notifier::changed, this, viewportColors);

    // Without Vulkan (tests) the viewport isn't shown -- it would only warn
    // that it can't start -- and a blank widget holds its place.
    QWidget *viewportContainer = nullptr;
    if (vulkanInstance) {
        // A viewport that can't start Vulkan stays grey for good (Qt doesn't
        // try again), so its place says why instead. Hiding the window also
        // releases what Vulkan it has.
        auto *stack = new QStackedWidget(this);
        QWidget *container = QWidget::createWindowContainer(m_viewport, stack);
        container->setFocusPolicy(Qt::StrongFocus);
        stack->addWidget(container);
        auto *failed = new QLabel(
            tr("The viewport can't show the picture: the graphics card's memory is probably "
               "full.\n\n"
               "Save the project, close other programs that use the graphics card (another "
               "orbis-reframe, games, a web browser) and start orbis-reframe again."),
            stack);
        failed->setWordWrap(true);
        failed->setAlignment(Qt::AlignCenter);
        failed->setContentsMargins(32, 32, 32, 32);
        stack->addWidget(failed);
        connect(m_viewport, &EquirectViewportWindow::vulkanFailed, stack,
                [stack, failed] { stack->setCurrentWidget(failed); });
        viewportContainer = stack;
    } else {
        m_unshownViewport.reset(m_viewport);
        viewportContainer = new QWidget(this);
        viewportContainer->setFocusPolicy(Qt::StrongFocus);
    }
    viewportContainer->setObjectName(QStringLiteral("viewport"));
    viewportContainer->setMinimumSize(320, 160);
    return viewportContainer;
}

void MainWindow::setupModel()
{
    // The edit model, owned by the GUI thread: a Project holding a Timeline.
    // The whole timeline is handed to PlaybackController as a segment list
    // (pushTimelineToController); it plays across the clips in timeline time.
    m_project = new Project(this);
    m_timeline = m_project->timeline();
    setupClipMode();
    m_autosave = new Autosave(m_project, Autosave::kDefaultIntervalMs, this);
    m_measurements = new ClipMeasurements(m_project, m_clipBackend.measure, this);
    m_measurements->setTracks(tracks());
    m_exports = new ExportRunner(this);
    connect(m_exports, &ExportRunner::busyChanged, this, [this] {
        updateExportEnabled();
        updateScreenshotEnabled();
    });
    connect(m_exports, &ExportRunner::stillFinished, this,
            [this](const QString &path, const QString &error) {
                if (error.isEmpty()) {
                    m_editToolbar->showNotice(tr("Saved %1").arg(QDir::toNativeSeparators(path)));
                } else {
                    m_editToolbar->showNotice(QString());
                    QMessageBox::warning(this, tr("Screenshot failed"), error);
                }
            });
    connect(m_measurements, &ClipMeasurements::statusChanged, this, [this] {
        updateSyncStatus();
        updateSeamStatus();
    });
    // More of a source's seam analysed: the frame on screen, if it is that
    // source's, is stitched again with it (playing, the next frames are).
    connect(m_measurements, &ClipMeasurements::seamAnalysed, this, [this](const QString &path) {
        const ClipItem *cur = shownClip();
        if (!m_playing && cur && cur->sourcePath == path)
            QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                      Qt::QueuedConnection);
    });
    // An older project's clips have their sound put on the stream tracks.
    m_project->setAudioStreamCounter(
        [this](const QString &path) { return audioStreamCount(path); });
    connect(m_project, &Project::modifiedChanged, this, [this](bool) { updateWindowTitle(); });
    connect(m_project, &Project::filePathChanged, this, [this](const QString &) {
        updateWindowTitle();
        updateCacheDirs(m_project->filePath());
    });
    updateWindowTitle();
}

void MainWindow::setupSourcesSidebar()
{
    // The left sidebar (sources), beside the viewport: the Media tab.
    m_sourcesSidebar =
        new TabSidebar(TabSidebar::Side::Left, QStringLiteral("sourcesSidebar"), this);
    // Resizable (file names can be long); the width is remembered per user.
    const int sourcesWidth = std::max(280, fontMetrics().height() * 17);
    m_sourcesSidebar->setPageWidthRange(200, sourcesWidth, 900);
    m_sourcesSidebar->setPageWidth(
        appSettings().value(QStringLiteral("sidebars/sourcesWidth"), sourcesWidth).toInt());
    connect(m_sourcesSidebar, &TabSidebar::pageWidthChanged, this, [](int width) {
        appSettings().setValue(QStringLiteral("sidebars/sourcesWidth"), width);
    });
    m_mediaPanel = new MediaPoolPanel(m_project->mediaPool());
    // The Media tab's view (list / grid), backup-audio filter and each
    // view's picture size are remembered per user; restored before the
    // first thumbnails are read.
    {
        QSettings settings = appSettings();
        m_mediaPanel->setViewMode(settings.value(QStringLiteral("mediaPool/view")).toString() ==
                                          QStringLiteral("grid")
                                      ? MediaPoolPanel::ViewMode::Grid
                                      : MediaPoolPanel::ViewMode::List);
        m_mediaPanel->setBackupAudioShown(
            settings.value(QStringLiteral("mediaPool/showBackupAudio"), false).toBool());
        m_mediaPanel->setListScale(
            settings.value(QStringLiteral("mediaPool/listScale"), 1.0).toDouble());
        m_mediaPanel->setGridScale(
            settings.value(QStringLiteral("mediaPool/gridScale"), 1.0).toDouble());
    }
    connect(
        m_mediaPanel, &MediaPoolPanel::viewModeChanged, this, [](MediaPoolPanel::ViewMode mode) {
            appSettings().setValue(QStringLiteral("mediaPool/view"),
                                   mode == MediaPoolPanel::ViewMode::Grid ? QStringLiteral("grid")
                                                                          : QStringLiteral("list"));
        });
    connect(m_mediaPanel, &MediaPoolPanel::backupAudioShownChanged, this, [](bool shown) {
        appSettings().setValue(QStringLiteral("mediaPool/showBackupAudio"), shown);
    });
    connect(m_mediaPanel, &MediaPoolPanel::listScaleChanged, this, [](double scale) {
        appSettings().setValue(QStringLiteral("mediaPool/listScale"), scale);
    });
    connect(m_mediaPanel, &MediaPoolPanel::gridScaleChanged, this, [](double scale) {
        appSettings().setValue(QStringLiteral("mediaPool/gridScale"), scale);
    });
    m_thumbnailCache = std::make_shared<ThumbnailCache>();
    m_mediaPanel->setThumbnailProvider(
        [cache = m_thumbnailCache](const MediaItem &item, const QSize &size) {
            return cache->get(item, size, &mediaThumbnail);
        });
    m_mediaPanel->setModeProvider(&mediaMode);
    m_sourcesSidebar->addTab(m_mediaPanel, QStringLiteral("film"), tr("Media"));
    m_titlesPanel = new TitlesPanel;
    m_sourcesSidebar->addTab(m_titlesPanel, QStringLiteral("shapes"), tr("Overlays"));
    connect(m_titlesPanel, &TitlesPanel::addTitleRequested, this,
            [this](const QString &presetId) { addTitle(0, m_lastTimelineMs, presetId); });
    m_transitionsPanel = new TransitionsPanel;
    m_sourcesSidebar->addTab(m_transitionsPanel, QStringLiteral("blend"), tr("Transitions"));
    m_effectsPanel = new EffectsPanel;
    m_sourcesSidebar->addTab(m_effectsPanel, QStringLiteral("sparkles"), tr("Effects"));
    m_sourcesSidebar->setToggleKeys(
        QKeySequence(Qt::CTRL | Qt::Key_B).toString(QKeySequence::NativeText));
    m_sourcesSidebar->setOpen(
        appSettings().value(QStringLiteral("sidebars/sourcesOpen"), true).toBool());
    connect(m_sourcesSidebar, &TabSidebar::openChanged, this, [](bool open) {
        appSettings().setValue(QStringLiteral("sidebars/sourcesOpen"), open);
    });
    m_mediaImport =
        new MediaImporter(m_project, m_mediaPanel, m_sourcesSidebar, m_clipBackend.probe, this);
    connect(m_mediaPanel, &MediaPoolPanel::importFilesRequested, m_mediaImport,
            &MediaImporter::importFiles);
    connect(m_mediaPanel, &MediaPoolPanel::importFolderRequested, m_mediaImport,
            &MediaImporter::importFolder);
    connect(m_mediaPanel, &MediaPoolPanel::filesDropped, m_mediaImport, &MediaImporter::import);
    m_mediaCopy = new MediaCopier(
        m_project, m_mediaPanel, m_sourcesSidebar, m_clipBackend.probe,
        [this] { return m_files->saveAs(m_clipPath); },
        [this](const MediaCopier::Relinks &relinks) { relinkMedia(relinks); }, this);
    connect(m_mediaPanel, &MediaPoolPanel::copyFilesRequested, m_mediaCopy,
            &MediaCopier::copyFiles);
    connect(m_mediaPanel, &MediaPoolPanel::copyFolderRequested, m_mediaCopy,
            &MediaCopier::copyFolder);
    connect(m_mediaPanel, &MediaPoolPanel::copyAllRequested, m_mediaCopy, &MediaCopier::copyAll);
    connect(m_mediaPanel, &MediaPoolPanel::addToTimelineRequested, this,
            &MainWindow::addMediaToTimeline);
    connect(m_mediaPanel, &MediaPoolPanel::previewRequested, this, &MainWindow::previewMedia);
    // The file previewed gone from the pool, or missing: the timeline again.
    const auto previewGone = [this] {
        const MediaItem *m = previewing() ? m_project->mediaPool()->item(m_sourcePath) : nullptr;
        if (previewing() && (!m || m->missing))
            leaveSource();
    };
    connect(m_project->mediaPool(), &MediaPool::changed, this, previewGone);
    connect(m_project->mediaPool(), &MediaPool::changed, this, &MainWindow::showSourceMarks);
    connect(m_project->mediaPool(), &MediaPool::changed, this, &MainWindow::sourceSettingsChanged);
    // The marks on the player bar's strip are the file previewed's.
    // (A clip of it selected: the clip's, placed where they play.)
    const auto clipMark = [this](qint64 shownMs) -> std::optional<qint64> {
        const ClipItem *c = clipSelected() ? shownClip() : nullptr;
        if (c)
            for (const ClipItem::Mark &m : c->shownMarks(m_sourceMarks))
                if (c->localAtSourceMs(m.sourceMs) == shownMs)
                    return m.sourceMs;
        return std::nullopt;
    };
    connect(m_playerBar, &PlayerBar::markDeleteRequested, this, [this, clipMark](qint64 ms) {
        if (const auto at = clipMark(ms))
            m_clipTimeline->removeClipMark(playheadClipId(), *at);
        else if (previewing() && !clipSelected())
            m_project->mediaPool()->removeMark(m_sourcePath, ms);
    });
    connect(m_playerBar, &PlayerBar::markHideRequested, this, [this, clipMark](qint64 ms) {
        if (const auto at = clipMark(ms))
            m_clipTimeline->setClipMarkHidden(playheadClipId(), *at, true);
        else if (previewing() && !clipSelected())
            m_project->mediaPool()->setMarkHidden(m_sourcePath, ms, true);
    });
    connect(m_playerBar, &PlayerBar::hiddenMarksShowRequested, this, [this] {
        if (clipSelected())
            m_clipTimeline->showClipHiddenMarks(playheadClipId());
        else if (previewing())
            m_project->mediaPool()->showHiddenMarks(m_sourcePath);
    });
    connect(m_project->mediaPool(), &MediaPool::missingChanged, this, previewGone);
    connect(m_mediaPanel, &MediaPoolPanel::locateRequested, this, &MainWindow::locateMedia);
    connect(m_mediaPanel, &MediaPoolPanel::clipReportRequested, this,
            [this](const QString &path) { showClipReport({path}); });
    connect(m_mediaPanel, &MediaPoolPanel::moveToTrashRequested, this,
            &MainWindow::moveMediaToTrash);
    connect(m_mediaPanel, &MediaPoolPanel::deletePermanentlyRequested, this,
            &MainWindow::deleteMediaPermanently);
}

void MainWindow::setupLayout(QWidget *viewportContainer)
{
    // Top: the sources sidebar, the viewport over its player bar, and the
    // settings sidebar (below). Bottom, across the full width: the timeline
    // under its edit toolbar.
    auto *viewColumn = new QVBoxLayout;
    viewColumn->setContentsMargins(0, 0, 0, 0);
    viewColumn->setSpacing(0);
    viewColumn->addWidget(viewportContainer, 1);
    viewColumn->addWidget(m_proxyOfferBar, 0);
    viewColumn->addWidget(m_playerBar, 0);
    auto *top = new QHBoxLayout;
    top->setContentsMargins(0, 0, 0, 0);
    top->setSpacing(0);
    top->addWidget(m_sourcesSidebar, 0);
    top->addLayout(viewColumn, 1);
    m_timelinePane = new QWidget(this);
    m_timelinePane->setObjectName(QStringLiteral("timelinePane"));
    auto *timelineLayout = new QVBoxLayout(m_timelinePane);
    timelineLayout->setContentsMargins(0, 0, 0, 0);
    timelineLayout->setSpacing(0);
    timelineLayout->addWidget(m_editToolbar, 0);
    timelineLayout->addWidget(m_timelineWidget, 1);
    timelineLayout->addWidget(m_clipModeWidget, 1);

    // Right: the settings sidebar. Each section is wired to Project /
    // PlaybackController / the clip under the playhead below.
    m_sidebar = new SettingsSidebar(this);
    m_stitchingPanel = m_sidebar->stitching();
    m_reframePanel = m_sidebar->reframe();
    m_reframePanel->setNoClip();
    m_splitScreenPanel = m_sidebar->splitScreen();
    m_splitScreenPanel->setNoClip();
    m_stabilizationPanel = m_sidebar->stabilization();
    m_stabilizationPanel->setNoClip(); // nothing open yet
    m_stitchingPanel->setNoClip();
    m_audioPanel = m_sidebar->audio();
    m_audioPanel->setNoClip();
    m_colourPanel = m_sidebar->colour();
    m_colourPanel->setNoClip();
    m_clipEffectsPanel = m_sidebar->effects();
    m_clipEffectsPanel->setNoClip();
    m_privacyPanel = m_sidebar->privacy(); // starts in its no-clip state
    m_overlayPanel = m_sidebar->overlay(); // starts with no overlay clip
    m_overlayAnimationPanel = m_sidebar->overlayAnimation();
    m_titleTextPanel = m_sidebar->titleText(); // ... and no title
    m_titleLookPanel = m_sidebar->titleLook();
    m_titleAnimationPanel = m_sidebar->titleAnimation();
    m_titlePlacementPanel = m_sidebar->titlePlacement();
    m_transitionPanel = m_sidebar->transition(); // ... and no transition
    m_mediaInfoPanel = m_sidebar->mediaInfo();   // starts in its no-clip state
    // Open / closed, its width, its tab and which sections are open are
    // remembered per user, like the left sidebar's.
    {
        QSettings settings = appSettings();
        m_sidebar->setPageWidth(
            settings.value(QStringLiteral("sidebars/settingsWidth"), m_sidebar->pageWidth())
                .toInt());
        m_sidebar->setOpen(settings.value(QStringLiteral("sidebars/settingsOpen"), true).toBool());
        // Earlier versions saved the tab's number, in the order they had.
        const QString oldTabKey = QStringLiteral("sidebars/settingsTab");
        if (settings.contains(oldTabKey)) {
            static constexpr const char *kOldTabs[] = {"videoSettings",      "audioSettings",
                                                       "overlaySettings",    "titleSettings",
                                                       "transitionSettings", "privacySettings"};
            const int old = settings.value(oldTabKey).toInt();
            if (old >= 0 && old < int(std::size(kOldTabs)) &&
                !settings.contains(QStringLiteral("sidebars/settingsPage")))
                settings.setValue(QStringLiteral("sidebars/settingsPage"),
                                  QString::fromLatin1(kOldTabs[old]));
            settings.remove(oldTabKey);
        }
        m_sidebar->setCurrentPage(
            settings.value(QStringLiteral("sidebars/settingsPage")).toString());
        for (SettingsPanel *section : m_sidebar->sections()) {
            if (!section->isCollapsible())
                continue; // folded in an earlier version, it couldn't be opened again
            const QString key = QStringLiteral("sidebars/sections/") + section->objectName();
            section->setExpanded(settings.value(key, section->isExpanded()).toBool());
            connect(section, &SettingsPanel::expandedToggled, this,
                    [key](bool expanded) { appSettings().setValue(key, expanded); });
        }
    }
    m_sidebar->setToggleKeys(
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B).toString(QKeySequence::NativeText));
    connect(m_sidebar, &TabSidebar::pageWidthChanged, this, [](int width) {
        appSettings().setValue(QStringLiteral("sidebars/settingsWidth"), width);
    });
    connect(m_sidebar, &TabSidebar::openChanged, this, [](bool open) {
        appSettings().setValue(QStringLiteral("sidebars/settingsOpen"), open);
    });
    connect(m_sidebar, &TabSidebar::currentChanged, this, [this] {
        appSettings().setValue(QStringLiteral("sidebars/settingsPage"), m_sidebar->currentPage());
    });

    top->addWidget(m_sidebar, 0);
    auto *topPane = new QWidget(this);
    topPane->setObjectName(QStringLiteral("viewerPane"));
    topPane->setLayout(top);

    // The split between them is dragged by the user and remembered per user;
    // the first time, the timeline gets the height its tracks want.
    m_editorPage = new QSplitter(Qt::Vertical, this);
    m_editorPage->setObjectName(QStringLiteral("editorSplitter"));
    m_editorPage->setChildrenCollapsible(false);
    m_editorPage->addWidget(topPane);
    m_editorPage->addWidget(m_timelinePane);
    m_editorPage->setStretchFactor(0, 1);
    m_editorPage->setStretchFactor(1, 0);
    {
        const QByteArray state =
            appSettings().value(QStringLiteral("layout/editorSplitter")).toByteArray();
        m_timelineHeightSet = !state.isEmpty() && m_editorPage->restoreState(state);
        if (!m_timelineHeightSet)
            m_editorPage->setSizes({1000, m_timelinePane->sizeHint().height()});
    }
    connect(m_editorPage, &QSplitter::splitterMoved, this, [this] {
        m_timelineHeightSet = true;
        appSettings().setValue(QStringLiteral("layout/editorSplitter"), m_editorPage->saveState());
    });
}

void MainWindow::setupPages()
{
    // The start screen (no project open) and the editor share the window.
    m_library = std::make_unique<ProjectLibrary>();
    m_files = std::make_unique<ProjectFiles>(m_project, m_library.get(), m_autosave,
                                             &m_privacy.scans(), this);
    m_trackFiles = std::make_unique<TrackFiles>(
        m_project, [this](int clipId) { addOverlayAudio(clipId); }, this);
    m_libraryPage = new ProjectLibraryPage(m_library.get(), this);
    m_libraryPage->setFlatThumbnail([](const QString &path, const QSize &size) {
        return mediaThumbnail({path, MediaItem::Kind::Video}, size);
    });
    // The cards' size is remembered per user.
    m_libraryPage->setCardScale(
        appSettings().value(QStringLiteral("projectLibrary/cardScale"), 1.0).toDouble());
    connect(m_libraryPage, &ProjectLibraryPage::cardScaleChanged, this, [](double scale) {
        appSettings().setValue(QStringLiteral("projectLibrary/cardScale"), scale);
    });
    connect(m_libraryPage, &ProjectLibraryPage::openRequested, this, &MainWindow::openProject);
    connect(m_libraryPage, &ProjectLibraryPage::newProjectRequested, this, &MainWindow::newProject);
    connect(m_libraryPage, &ProjectLibraryPage::openOtherRequested, this,
            &MainWindow::openProjectFile);
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(m_libraryPage);
    m_pages->addWidget(m_editorPage);
    m_pages->setCurrentWidget(m_libraryPage); // until a project opens (main.cpp)
    setCentralWidget(m_pages);
}

void MainWindow::makeGpuRoomForJob()
{
    QMetaObject::invokeMethod(m_controller, &PlaybackController::makeGpuRoom, true);
    m_measurements->yieldGpu();
}

void MainWindow::setupPlayback()
{
    // The controller runs on its own thread: opening a clip and its first
    // stitch block, which must not stall the GUI. No parent
    // -- ownership is handed to the thread via the finished/deleteLater wiring
    // below.
    m_controller = new PlaybackController;
    m_controller->setViewport(m_viewport);
    m_controller->setSourceFactory(m_clipBackend.makeSource);
    m_controller->setStabilizationProvider(m_stabilizers.provider());
    // A file's motion data is read in the background (TelemetryCache: a
    // GoPro take in chapters on a card takes seconds), once for the
    // stabilizers and the gauges alike: the stabilizers are built as soon as
    // its IMU track is in (the motion for the gauges is worked out after),
    // and a bar shows while the clip on screen's is read. The build is in
    // the background too (StabilizerCache), handed over by built().
    m_stabilizers.setTracks([this](const QString &path, bool &reading) {
        auto imu = m_telemetry->track(path);
        reading = !imu && m_telemetry->trackPending(path);
        return imu;
    });
    connect(m_telemetry, &TelemetryCache::progress, this, [this](const QString &path) {
        if (path == shownFilePath())
            updateReadProgress();
    });
    connect(m_telemetry, &TelemetryCache::trackReady, this, [this](const QString &path) {
        updateReadProgress();
        const ClipItem *shown = previewing() ? shownClip() : nullptr;
        bool stabilized =
            shown && shown->sourcePath == path && StabilizerCache::captureTimingOn(*shown);
        for (int i = 0; i < m_timeline->count() && !stabilized; ++i) {
            const ClipItem &c = m_timeline->clipAt(i);
            stabilized = c.sourcePath == path && StabilizerCache::captureTimingOn(c);
        }
        if (stabilized)
            ensureStabilizers();
    });
    connect(&m_stabilizers, &StabilizerCache::built, this, [this] {
        publishStabilizer();
        const ClipItem *shown = shownClip();
        if (!shown || !m_stabilizers.announces(*shown, shown->measured.syncAdjustMs))
            return; // another clip's
        updateSyncStatus();
        // Playing, the next frames bring the matrix and the capture-time
        // correction. Paused, the frame on screen takes the matrix, and is
        // stitched again: the capture-time correction is baked into
        // stitched frames.
        if (m_playing)
            return;
        applyStabilization(m_lastPositionMs);
        if (previewing())
            seekSource(m_sourcePositionMs, false);
        else
            QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                      Qt::QueuedConnection);
    });
    m_controller->setViewProvider(m_frameViews.provider());
    // The copy of every clip's reframe path and grade that presented frames
    // take their view from: refreshed with any change to them or the clips.
    const auto views = [this] { updateFrameViews(); };
    for (Timeline *t : {m_timeline, m_clipTimeline}) {
        connect(t, &Timeline::clipReframeChanged, this, views);
        connect(t, &Timeline::clipColorChanged, this, views);
        connect(t, &Timeline::clipEffectsChanged, this, views);
    }
    connect(m_timeline, &Timeline::clipInserted, this, views);
    connect(m_timeline, &Timeline::clipRemoved, this, views);
    connect(m_timeline, &Timeline::clipsReordered, this, views);
    views();
    m_playbackThread = new QThread(this);
    m_playbackThread->setObjectName(QStringLiteral("playbackThread"));
    m_controller->moveToThread(m_playbackThread);
    connect(m_playbackThread, &QThread::finished, m_controller, &QObject::deleteLater);
    // A lens frame the viewport had no room to import: the paused frame read
    // again (queued onto the controller's thread).
    connect(m_viewport, &EquirectViewportWindow::lensFramesLost, m_controller,
            &PlaybackController::viewportLostLensFrames);

    // Audio: a slave of m_controller's clock, entirely on the GUI thread --
    // see AudioPlayer's own comment for why. A normal child, unlike
    // m_controller.
    m_audioPlayer = new AudioPlayer(this);
}

void MainWindow::connectTimeline()
{
    // View -> controller. These connections cross the thread boundary, so Qt
    // queues them onto the worker's event loop automatically.
    connect(m_playerBar, &PlayerBar::playPauseClicked, m_controller,
            &PlaybackController::togglePlay);

    // Timeline widget -> controller / model. It works entirely in timeline
    // time.
    const auto seekTo = [this](qint64 timelineMs) {
        QMetaObject::invokeMethod(m_controller, "seek", Qt::QueuedConnection,
                                  Q_ARG(qint64, timelineMs));
    };
    const auto scrubTo = [this](qint64 timelineMs) {
        QMetaObject::invokeMethod(m_controller, "scrub", Qt::QueuedConnection,
                                  Q_ARG(qint64, timelineMs));
    };
    // A click on the timeline shows it again, if a Media tab file was.
    connect(m_timelineWidget, &TimelineWidget::seekRequested, this, [this, seekTo](qint64 ms) {
        leaveSource();
        seekTo(ms);
    });
    connect(m_timelineWidget, &TimelineWidget::scrubRequested, this, [this, scrubTo](qint64 ms) {
        leaveSource();
        scrubTo(ms);
    });
    // The player bar's progress strip scrubs like the ruler -- in the file
    // previewed while there is one.
    connect(m_playerBar, &PlayerBar::seekRequested, this, [this, seekTo](qint64 ms) {
        if (previewing())
            QMetaObject::invokeMethod(m_controller, "seekSource", Qt::QueuedConnection,
                                      Q_ARG(qint64, ms));
        else
            seekTo(ms);
    });
    connect(m_playerBar, &PlayerBar::scrubRequested, this, [this, scrubTo](qint64 ms) {
        if (previewing())
            QMetaObject::invokeMethod(m_controller, "scrubSource", Qt::QueuedConnection,
                                      Q_ARG(qint64, ms));
        else
            scrubTo(ms);
    });
    connect(m_playerBar, &PlayerBar::backToTimelineClicked, this, &MainWindow::leaveSource);
    connect(m_timelineWidget, &TimelineWidget::clipTrimInRequested, m_timeline,
            &Timeline::setClipTrimIn);
    connect(m_timelineWidget, &TimelineWidget::clipTrimOutRequested, m_timeline,
            &Timeline::setClipTrimOut);
    connect(m_timelineWidget, &TimelineWidget::clipMoved, m_timeline, &Timeline::moveClip);
    connect(m_timelineWidget, &TimelineWidget::clipRemoveRequested, m_timeline,
            &Timeline::removeClip);
    connect(m_timelineWidget, &TimelineWidget::clipSplitRequested, this,
            [this](int id, qint64 atSourceMs) { m_timeline->splitClip(id, atSourceMs); });
    connect(m_timelineWidget, &TimelineWidget::clipDuplicateRequested, this, [this](int id) {
        if (const int copy = m_timeline->duplicateClip(id))
            selectVideoClip(copy);
    });
    connect(m_timelineWidget, &TimelineWidget::clipSpeedRequested, m_timeline,
            &Timeline::setClipSpeed);
    // Highlight marks from a dot's menu and the clip menu.
    connect(m_timelineWidget, &TimelineWidget::markDeleteRequested, m_timeline,
            &Timeline::removeClipMark);
    connect(m_timelineWidget, &TimelineWidget::markHideRequested, this,
            [this](int id, qint64 ms) { m_timeline->setClipMarkHidden(id, ms, true); });
    connect(m_timelineWidget, &TimelineWidget::hiddenMarksShowRequested, m_timeline,
            &Timeline::showClipHiddenMarks);
    connect(m_timeline, &Timeline::clipMarksChanged, this, &MainWindow::refreshTimelineWidget);

    // Extra tracks. The widget edits them through Timeline; any change
    // comes back as tracksChanged, which redraws and re-feeds the mixer.
    connect(m_timelineWidget, &TimelineWidget::trackClipSelected, this,
            [this](int id) { selectTrackClip(id); });
    // Clicking a video clip selects it for the panels and the trim buttons,
    // without moving the playhead; 0 = back to following the playhead.
    connect(m_timelineWidget, &TimelineWidget::clipSelected, this,
            [this](int id) { selectVideoClip(id); });
    // A rectangle selection: several clips stay selected in the widget; the
    // panels follow a single one, or none.
    connect(m_timelineWidget, &TimelineWidget::clipSelectionChanged, this,
            &MainWindow::selectTimelineClips);
    connect(m_timelineWidget, &TimelineWidget::clipSelectionChanged, this,
            &MainWindow::leaveSource);
    // The clip menu's bulk edits.
    connect(m_timelineWidget, &TimelineWidget::clipsRemoveRequested, this,
            &MainWindow::removeTimelineClips);
    connect(m_timelineWidget, &TimelineWidget::clipsTrashRequested, this,
            [this](const QVector<int> &mainClipIds, const QVector<int> &trackClipIds) {
                removeTimelineClipsFromDisk(mainClipIds, trackClipIds, true);
            });
    connect(m_timelineWidget, &TimelineWidget::clipsDeletePermanentlyRequested, this,
            [this](const QVector<int> &mainClipIds, const QVector<int> &trackClipIds) {
                removeTimelineClipsFromDisk(mainClipIds, trackClipIds, false);
            });
    connect(m_timelineWidget, &TimelineWidget::clipReportRequested, this,
            [this](const QVector<int> &mainClipIds, const QVector<int> &trackClipIds) {
                QString path;
                for (const int id : mainClipIds)
                    if (const ClipItem *c = m_timeline->clipById(id))
                        path = c->sourcePath;
                for (const int id : trackClipIds)
                    if (const TrackClip *c = m_timeline->trackClipById(id); c && !c->isDrawn())
                        path = c->sourcePath;
                if (!path.isEmpty())
                    showClipReport({path});
            });
    // Clicking a clip, or any edit, shows the timeline again if a Media tab
    // file was shown: what's done is to the timeline.
    connect(m_timelineWidget, &TimelineWidget::clipSelected, this, &MainWindow::leaveSource);
    connect(m_timelineWidget, &TimelineWidget::trackClipSelected, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipInserted, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipRemoved, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipsReordered, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipTrimChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipReframeChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipMarksChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipFitChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipColorChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipStabilizationChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipPrivacyChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipSpeedChanged, this, &MainWindow::leaveSource);
    // A file's stitch settings changed in its preview reach its timeline
    // clips too: the preview stays.
    connect(m_timeline, &Timeline::clipStitchChanged, this, [this](int id) {
        const ClipItem *c = m_timeline->clipById(id);
        if (!c || c->sourcePath != m_sourcePath)
            leaveSource();
    });
    connect(m_timeline, &Timeline::tracksChanged, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::transitionsChanged, this, &MainWindow::leaveSource);
    connect(m_project, &Project::projectReset, this, &MainWindow::leaveSource);
    connect(m_timeline, &Timeline::clipRemoved, this, [this](int id) {
        if (id == m_selectedClipId)
            selectVideoClip(0);
    });
    connect(m_timelineWidget, &TimelineWidget::trackClipMoved, m_timeline,
            &Timeline::moveTrackClip);
    connect(m_timelineWidget, &TimelineWidget::trackClipTrimInRequested, m_timeline,
            &Timeline::setTrackClipTrimIn);
    connect(m_timelineWidget, &TimelineWidget::trackClipTrimOutRequested, m_timeline,
            &Timeline::setTrackClipTrimOut);
    connect(m_timelineWidget, &TimelineWidget::trackClipRemoveRequested, m_timeline,
            &Timeline::removeTrackClip);
    connect(m_timelineWidget, &TimelineWidget::audioClipLinkRequested, this,
            [this](int id, bool link) {
                const TrackClip *a = m_timeline->trackClipById(id);
                if (a)
                    m_timeline->linkAudioClip(id, link ? m_timeline->linkTargetFor(*a) : 0);
            });
    connect(m_timelineWidget, &TimelineWidget::trackClipSplitRequested, this,
            [this](int id, qint64 atMs) {
                if (const int right = m_timeline->splitTrackClip(id, atMs))
                    selectTrackClip(right);
            });
    connect(m_timelineWidget, &TimelineWidget::trackMuteToggled, this, [this](int id, bool muted) {
        if (const Track *t = m_timeline->trackById(id))
            m_timeline->setTrackAudio(id, t->gainDb, muted);
    });
    connect(m_timelineWidget, &TimelineWidget::trackRemoveRequested, m_timeline,
            &Timeline::removeTrack);
    connect(m_timelineWidget, &TimelineWidget::trackRenameRequested, m_timeline,
            &Timeline::setTrackName);
    connect(m_timelineWidget, &TimelineWidget::trackMoved, m_timeline, &Timeline::moveTrack);
    // Folded sound tracks are a view setting, not part of the project (no
    // undo, no unsaved change): the main track's are remembered per user,
    // an overlay track's for this session.
    m_timelineWidget->setSoundCollapsed(
        0, appSettings().value(QStringLiteral("timeline/videoSoundFolded"), false).toBool());
    connect(m_timelineWidget, &TimelineWidget::soundCollapsedToggled, this,
            [this](int videoTrackId, bool collapsed) {
                if (videoTrackId == 0)
                    appSettings().setValue(QStringLiteral("timeline/videoSoundFolded"), collapsed);
                fitTimelineHeight();
            });
    connect(m_timelineWidget, &TimelineWidget::addClipRequested, this,
            &MainWindow::addClipToTimeline);
    connect(m_timelineWidget, &TimelineWidget::clipFilesDropped, this, &MainWindow::addClipFiles);
    connect(m_timelineWidget, &TimelineWidget::addAudioTrackRequested, this,
            [this] { m_timeline->addTrack(Track::Kind::Audio); });
    connect(
        m_timelineWidget, &TimelineWidget::addAudioFileRequested, this,
        [this](int trackId, qint64 atMs) { selectAdded(m_trackFiles->pickAudio(trackId, atMs)); });
    connect(m_timelineWidget, &TimelineWidget::audioFilesDropped, this,
            [this](const QStringList &paths, int trackId, qint64 atMs) {
                selectAdded(m_trackFiles->addAudio(paths, trackId, atMs));
            });
    // Overlay (video) tracks.
    connect(m_timelineWidget, &TimelineWidget::addVideoTrackRequested, this,
            [this] { m_timeline->addTrack(Track::Kind::Video); });
    connect(
        m_timelineWidget, &TimelineWidget::addVideoFileRequested, this,
        [this](int trackId, qint64 atMs) { selectAdded(m_trackFiles->pickVideo(trackId, atMs)); });
    connect(m_timelineWidget, &TimelineWidget::videoFilesDropped, this,
            [this](const QStringList &paths, int trackId, qint64 atMs) {
                selectAdded(m_trackFiles->addVideo(paths, trackId, atMs));
            });
    connect(m_timelineWidget, &TimelineWidget::titleDropped, this, &MainWindow::addTitle);
}

void MainWindow::connectOverlaysAndAudio()
{
    // Picking an inset in the view selects its clip; dragging it moves it.
    // (Not a Media tab file's picture: it isn't the timeline's.)
    connect(m_viewport, &EquirectViewportWindow::insetPressed, this, [this](int clipId) {
        if (!previewing())
            selectTrackClip(clipId);
    });
    connect(m_viewport, &EquirectViewportWindow::insetMoved, this,
            [this](int clipId, float cx, float cy) {
                const TrackClip *c = previewing() ? nullptr : m_timeline->trackClipById(clipId);
                if (!c)
                    return;
                const qint64 src = c->sourceAtLocalMs(
                    std::clamp<qint64>(m_lastTimelineMs - c->startMs, 0, c->timelineDurationMs()));
                inset::Look l = c->lookAt(src);
                l.centerX = cx;
                l.centerY = cy;
                applyInsetLook(clipId, l);
            });
    // Picture in picture tab (overlay videos) and the Overlay tab's Position and timing
    // (titles) -> the selected overlay clip. Each only ever shows its kind.
    for (OverlayPanel *panel : {m_overlayPanel, m_titlePlacementPanel}) {
        connect(panel, &OverlayPanel::lookEdited, this, [this](const inset::Look &l) {
            if (const TrackClip *c = selectedOverlayClip())
                applyInsetLook(c->id, l);
        });
        connect(panel, &OverlayPanel::frameEdited, this, [this](const inset::Frame &f) {
            if (const TrackClip *c = selectedOverlayClip())
                m_timeline->setTrackClipInset(c->id, c->look, f);
        });
        connect(panel, &OverlayPanel::timingEdited, this,
                [this](qint64 fadeInMs, qint64 fadeOutMs, qint64 startMs, qint64 spanMs) {
                    int trackId = 0;
                    const TrackClip *c = selectedOverlayClip(&trackId);
                    if (!c)
                        return;
                    const int id = c->id;
                    // The length first: the fades are clamped to it.
                    if (spanMs != c->timelineDurationMs())
                        m_timeline->setTrackClipTrimOut(id, c->trimInMs +
                                                                std::llround(spanMs * c->speed));
                    m_timeline->setTrackClipFades(id, fadeInMs, fadeOutMs);
                    m_timeline->moveTrackClip(id, trackId, startMs);
                });
        connect(panel, &OverlayPanel::bringForwardRequested, this,
                [this] { moveSelectedOverlayLayer(-1); });
        connect(panel, &OverlayPanel::sendBackwardRequested, this,
                [this] { moveSelectedOverlayLayer(1); });
        connect(panel, &OverlayPanel::addKeyRequested, this, &MainWindow::setOverlayKeyAtPlayhead);
        connect(panel, &OverlayPanel::removeKeyRequested, this,
                &MainWindow::deleteOverlayKeyAtPlayhead);
        connect(panel, &OverlayPanel::clearKeysRequested, this, &MainWindow::clearOverlayKeys);
        connect(panel, &OverlayPanel::easeEdited, this, [this](keytrack::Ease e) {
            const TrackClip *c = selectedOverlayClip();
            if (!c)
                return;
            const QVector<qint64> keys = m_timelineWidget->selectedKeys();
            if (m_timelineWidget->keySelectionTrackClipId() == c->id && keys.size() > 1)
                m_timeline->setTrackClipInsetEases(c->id, keys, e);
            else
                m_timeline->setTrackClipInsetEase(
                    c->id, c->sourceAtLocalMs(m_lastTimelineMs - c->startMs), e);
        });
    }
    // Overlay tab's Text and Look -> the selected title. A new alignment pins
    // another point of the text: the title moves so its text stays put.
    const auto titleEdited = [this](const title::Style &t) {
        const TrackClip *c = selectedOverlayClip();
        if (!c || !c->isTitle())
            return;
        const OutputSettings &out = m_project->output();
        // Measured with the fields as they show at the playhead.
        const title::Clock clock = title::hasFields(c->title->text) || title::hasFields(t.text)
                                       ? renderjobs::titleClock(*m_timeline, fieldSources())
                                       : title::Clock();
        m_timeline->setTrackClipTitle(
            c->id, t,
            renderjobs::titleAnchorShift(*c->title, t, out.width, out.height,
                                         clock.at(m_lastTimelineMs), clock.gpsAt(m_lastTimelineMs),
                                         clock.motionAt(m_lastTimelineMs)));
    };
    connect(m_titleTextPanel, &TitleTextPanel::titleEdited, this, titleEdited);
    connect(m_titleLookPanel, &TitleLookPanel::titleEdited, this, titleEdited);
    // Either tab's Animation -> the selected overlay of its kind.
    for (AnimationPanel *panel : {m_overlayAnimationPanel, m_titleAnimationPanel}) {
        const bool drawn = panel == m_titleAnimationPanel;
        connect(panel, &AnimationPanel::motionEdited, this, [this, drawn](const inset::Motion &m) {
            const TrackClip *c = selectedOverlayClip();
            if (c && c->isDrawn() == drawn)
                m_timeline->setTrackClipMotion(c->id, m);
        });
    }
    connect(m_sidebar->gauge(), &GaugePanel::gaugeEdited, this, [this](const gauge::Style &g) {
        const TrackClip *c = selectedOverlayClip();
        if (c && c->isGauge())
            m_timeline->setTrackClipGauge(c->id, g);
    });
    // Waveforms arrive from background scans: redraw.
    connect(m_waveforms, &WaveformCache::ready, this, &MainWindow::refreshTimelineWidget);
    // A file's guard profiles and marks read in the background: the panel
    // may show it, the timeline its marks, and the preview its camera's
    // marks when it's the file previewed (the preview reads them as it
    // starts, but a file replaced in place meanwhile is read again).
    connect(m_clipFacts, &ClipFactsCache::ready, this, [this](const QString &path) {
        if (path == stitchingPath())
            syncStitchingPanel();
        if (m_clipFacts->highlights(path).isEmpty())
            return;
        refreshTimelineWidget();
        const MediaItem *m =
            previewing() && m_sourcePath == path ? m_project->mediaPool()->item(path) : nullptr;
        if (m && m->kind == MediaItem::Kind::Clip360) {
            m_sourceMarks = m_clipFacts->highlights(path);
            showSourceMarks();
        }
    });
    // A file's GPS and motion read in the background: the overlays reading
    // them, and the selected one's note on where there's none.
    // A file's GPS and motion in: the titles and gauges that read them, if
    // any do (a read for a stabilizer alone changes nothing here).
    connect(m_telemetry, &TelemetryCache::ready, this, [this](const QString &path) {
        if (!renderjobs::anyTitleTelemetry(*m_timeline))
            return;
        bool used = false;
        for (int i = 0; i < m_timeline->count() && !used; ++i)
            used = !m_timeline->clipAt(i).flat && m_timeline->clipAt(i).sourcePath == path;
        if (!used)
            return;
        pushInsetsToController();
        refreshOverlayPanel();
    });
    connect(m_timelineWidget, &TimelineWidget::overlayAudioRequested, this,
            &MainWindow::putOverlayAudioOnTrack);
    connect(m_timeline, &Timeline::tracksChanged, this, &MainWindow::onTracksChanged);
    // Audio panel -> the audio clip a section shows, and its track.
    connect(m_audioPanel, &AudioPanel::audioClipEdited, this,
            [this](int id, double gainDb, bool muted, qint64 fadeInMs, qint64 fadeOutMs,
                   qint64 startMs) {
                int trackId = 0;
                if (!editTimeline()->trackClipById(id, &trackId))
                    return;
                editTimeline()->setAudioClipLevel(id, gainDb, muted);
                editTimeline()->setTrackClipFades(id, fadeInMs, fadeOutMs);
                editTimeline()->moveTrackClip(id, trackId, startMs);
            });
    connect(m_audioPanel, &AudioPanel::trackLevelEdited, m_timeline, &Timeline::setTrackAudio);
    connect(m_audioPanel, &AudioPanel::noiseEdited, this,
            [this](int id, const orbiscore::NoiseReduction &noise) {
                editTimeline()->setAudioClipNoise(id, noise);
            });
    connect(m_project, &Project::projectReset, this, [this] {
        selectTrackClip(-1);
        m_selectedClipId = 0; // ids don't survive a load / undo
    });
}

void MainWindow::connectEdits()
{
    // Trim from the transport buttons / [ ] shortcuts acts on the clip under
    // the playhead, at m_lastPositionMs (that clip's *source* time -- the
    // transport bar only knows timeline time). Timeline owns the clamp /
    // min-gap validation.
    connect(m_editToolbar, &EditToolbar::splitRequested, this, [this] { splitAtPlayhead(); });
    connect(m_editToolbar, &EditToolbar::trimInRequested, this, [this] { inOutAtPlayhead(true); });
    connect(m_editToolbar, &EditToolbar::trimOutRequested, this,
            [this] { inOutAtPlayhead(false); });
    connect(m_editToolbar, &EditToolbar::trimCleared, this, [this] { clearTrim(); });

    // Any structural or trim change to the timeline -> rebuild the controller's
    // segments and repaint the widget, then keep the playhead on the same
    // source frame it was showing: its timeline position moves when its
    // own trim-in shifts, or when an earlier clip's length changes.
    connect(m_timeline, &Timeline::clipTrimChanged, this,
            [this](int, qint64, qint64) { remapPlayheadAfterEdit(); });
    connect(m_timeline, &Timeline::clipInserted, this, [this](int) { remapPlayheadAfterEdit(); });
    connect(m_timeline, &Timeline::clipRemoved, this, [this](int) { remapPlayheadAfterEdit(); });
    connect(m_timeline, &Timeline::clipsReordered, this, [this] { remapPlayheadAfterEdit(); });
    connect(m_timeline, &Timeline::clipSpeedChanged, this,
            [this](int, double) { remapPlayheadAfterEdit(); });
    connect(m_timeline, &Timeline::clipFitChanged, this, [this](int id, ClipItem::Fit fit) {
        pushInsetsToController();
        if (id == editClipId())
            m_reframePanel->setClip(true, fit == ClipItem::Fit::Fill);
    });
}

void MainWindow::connectReframe()
{
    // Reframe authoring. The viewport is a dumb pose display + input device; this
    // window is the only thing that knows both the playhead and the Timeline.
    //  * arm toggle gates whether a look gesture writes a keyframe;
    //  * a finished drag / a zoom notch (lookCommitted) writes one at the
    //    playhead when armed;
    //  * during a drag we stop pushing the sampled pose so the path doesn't
    //    fight the user's hand.
    connect(m_editToolbar, &EditToolbar::reframeArmedChanged, this,
            [this](bool armed) { m_reframeArmed = armed; });
    connect(m_viewport, &EquirectViewportWindow::draggingChanged, this, [this](bool active) {
        m_viewportDragging = active;
        m_frameViews.setDragging(active);
    });
    connect(m_viewport, &EquirectViewportWindow::lookCommitted, this, [this] {
        if (previewing() && !clipSelected()) // only looking around in a Media tab file
            return;
        // With a keyframe group selected the drag offsets the whole group, so
        // armed authoring keys an offset keyframe rather than a view one.
        if (m_reframeArmed && playheadClipId() && !keyGroupOffsetFromView(m_viewport->Pose()))
            editTimeline()->upsertClipReframeKey(playheadClipId(), playheadSourceMs(),
                                                 m_viewport->Pose(), playingPane());
        syncReframePanel(); // the drag / zoom moved the pose
    });
    // Split screen: a click on another pane steers it from now on.
    connect(m_viewport, &EquirectViewportWindow::activePaneChanged, this,
            &MainWindow::setActivePane);
    connect(m_reframePanel, &ReframePanel::activePaneEdited, this, &MainWindow::setActivePane);
    connect(
        m_splitScreenPanel, &SplitScreenPanel::splitEdited, this, [this](const pane::Split &split) {
            const ClipItem *c = editClip();
            if (!c || c->flat)
                return;
            // Panes a layout brings in without a camera of their own yet look
            // the way Fill panes points them, from pane 1's view at the playhead.
            std::vector<Timeline::PanePose> keys;
            const qint64 at = c->id == playheadClipId() ? playheadSourceMs() : c->trimInMs;
            view::Pose poses[pane::kMaxPanes];
            m_viewport->PanePoses(poses);
            const ReframePose base = c->id == playheadClipId() ? poses[0] : c->reframe.sample(at);
            for (const Timeline::PanePose &k : fillPoses(split, base))
                if (c->paneTrack(k.first).isEmpty())
                    keys.push_back(k);
            // A clip without keys has pane 1's view only as a free look,
            // which the next pane click or seek drops to straight ahead
            // -- away from the view the other panes were turned from.
            if (split.isSplit() && c->reframe.isEmpty())
                keys.insert(keys.begin(), {0, base});
            editTimeline()->setClipSplit(c->id, split, at, &keys);
        });
    connect(m_splitScreenPanel, &SplitScreenPanel::fillPanesRequested, this,
            &MainWindow::fillPanes);

    // Reframe panel: a numeric edit sets the live viewport pose and, when
    // authoring is armed, keyframes it at the playhead -- same as a drag.
    connect(m_reframePanel, &ReframePanel::fitEdited, this, [this](bool fill) {
        editTimeline()->setClipFit(editClipId(), fill ? ClipItem::Fit::Fill : ClipItem::Fit::Bars);
    });
    connect(m_reframePanel, &ReframePanel::poseEdited, this, [this](const ReframePose &p) {
        m_viewport->SetPose(p);
        if (!m_reframeArmed || !playheadClipId() || (previewing() && !clipSelected()))
            return; // a preview's look sets no key
        if (!keyGroupOffsetFromView(p))
            editTimeline()->upsertClipReframeKey(playheadClipId(), playheadSourceMs(), p,
                                                 playingPane());
    });
    // Easing needs no arming: it changes keys already there, not the path's
    // points. With a group's offset key picked, its move; with several view
    // keys selected (a group's, say), all of theirs.
    connect(m_reframePanel, &ReframePanel::easeEdited, this, [this](keytrack::Ease e) {
        if (refuseKeysInPreview())
            return;
        int clipId = 0, group = 0;
        qint64 at = 0;
        if (selectedKeys().offsetGroup && selectedKeyGroup(&clipId, &group, &at)) {
            const ClipItem *c = editTimeline()->clipById(clipId);
            editTimeline()->setClipReframeGroupOffsetEase(clipId, group, at, e, paneOf(*c));
            return;
        }
        if (const QList<qint64> keys = severalSelectedKeys(&clipId); !keys.isEmpty()) {
            const ClipItem *c = editTimeline()->clipById(clipId);
            editTimeline()->setClipReframeEases(clipId, keys, e, paneOf(*c));
            return;
        }
        if (playheadClipId())
            editTimeline()->setClipReframeEase(playheadClipId(), playheadSourceMs(), e,
                                               playingPane());
    });
    // A group's offset goes in like a view keyframe: while reframe authoring
    // is armed a change keys the offset at the playhead at once; otherwise it
    // only previews in the view and K sets the offset keyframe.
    connect(m_reframePanel, &ReframePanel::groupOffsetEdited, this, [this](const GroupOffset &o) {
        int clipId = 0, group = 0;
        qint64 at = 0;
        if (!selectedKeyGroup(&clipId, &group, &at) || refuseKeysInPreview())
            return;
        const ClipItem *c = editTimeline()->clipById(clipId);
        if (!c)
            return;
        if (m_reframeArmed) {
            if (!c->paneTrack(paneOf(*c)).groupCovers(group, at)) {
                m_editToolbar->showNotice(
                    tr("A group's offset goes between its first and last keyframes: move the "
                       "playhead there."));
                return;
            }
            editTimeline()->setClipReframeGroupOffset(clipId, group, at, o, paneOf(*c));
            return;
        }
        if (clipId == playheadClipId() && !m_viewportDragging) {
            const ReframePose shown =
                c->paneTrack(paneOf(*c)).sampleWithGroupOffset(playheadSourceMs(), group, o);
            m_viewport->SetPose(shown);
            m_reframePanel->setPose(shown);
        }
    });
    connect(m_timelineWidget, &TimelineWidget::keySelectionChanged, this, [this] {
        syncReframeEase();
        syncGroupControls();
        if (selectedOverlayClip())
            refreshOverlayPanel(); // its Easing field
    });
    connect(m_clipModeWidget, &ClipModeWidget::keySelectionChanged, this, [this] {
        syncReframeEase();
        syncGroupControls();
    });
    // G / Shift+G and the clip menu: the selection's keyframes into a group
    // or its group out again.
    connect(m_timelineWidget, &TimelineWidget::keysGroupRequested, this,
            [this](int, const QVector<qint64> &) { groupSelectedKeyframes(); });
    connect(m_timelineWidget, &TimelineWidget::keysUngroupRequested, this,
            [this](int, int) { ungroupSelectedKeyframes(); });
    connect(m_timelineWidget, &TimelineWidget::groupOffsetKeyDeleteRequested, this,
            [this](int clipId, int group, qint64 sourceMs) {
                const ClipItem *c = editTimeline()->clipById(clipId);
                if (!c || !group || refuseKeysInPreview())
                    return;
                editTimeline()->removeClipReframeGroupOffsetKey(clipId, group, sourceMs,
                                                                paneOf(*c));
            });
    // Copy / paste keyframes: the panel acts at the playhead, a diamond's
    // menu copies its key, a clip menu copies the selection.
    connect(m_reframePanel, &ReframePanel::copyKeyframeRequested, this,
            [this] { copyReframeKey(playheadClipId(), playheadSourceMs()); });
    connect(m_reframePanel, &ReframePanel::pasteKeyframeRequested, this, [this] {
        if (!refuseKeysInPreview())
            pasteReframeKeys(playheadClipId(), playheadSourceMs());
    });
    connect(m_timelineWidget, &TimelineWidget::reframeKeyCopyRequested, this,
            &MainWindow::copyReframeKey);
    connect(m_timelineWidget, &TimelineWidget::keysCopyRequested, this,
            &MainWindow::copyReframeKeys);
    connect(m_timelineWidget, &TimelineWidget::keysPasteRequested, this,
            &MainWindow::pasteReframeKeys);
    // Track subject: the panel arms a box select in the viewport; a drawn box
    // starts tracking from the playhead.
    m_reframePanel->setTrackUnavailable(syscheck::trackUnavailableReason());
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    connect(m_reframePanel, &ReframePanel::trackSubjectToggled, this,
            &MainWindow::setTrackSelecting);
    m_tracker = new SubjectTrackController(m_viewport, m_reframePanel->trackStopButton(), this);
    connect(m_reframePanel, &ReframePanel::trackStopRequested, m_tracker,
            &SubjectTrackController::stop);
    connect(m_tracker, &SubjectTrackController::progress, this, [this](qint64 ms, qint64 lostFor) {
        const SubjectTrackController::Run &run = m_tracker->run();
        showPlayheadInClip(run.clipId, ms);
        const QString t = QString::number((ms - run.req.fromMs) / 1000.0, 'f', 1);
        m_reframePanel->setTrackStatus(
            lostFor < 0 ? tr("%1 s tracked. Following the subject.").arg(t)
                        : tr("%1 s. Lost the subject %2 s ago; stopping keeps the path up to "
                             "where it was last seen.")
                              .arg(t)
                              .arg(lostFor / 1000.0, 0, 'f', 1));
    });
    connect(m_tracker, &SubjectTrackController::finished, this, &MainWindow::finishSubjectTracking);
#endif
    // The viewport's box select serves Track subject and "Blur a plate…".
    connect(m_viewport, &EquirectViewportWindow::boxSelected, this, [this](const QRectF &box) {
        if (m_plateSelecting)
            startPlateFollow(box);
        else
            startSubjectTracking(box);
    });
    connect(m_viewport, &EquirectViewportWindow::boxSelectCanceled, this, [this] {
        if (m_plateSelecting)
            setPlateSelecting(false);
        else
            setTrackSelecting(false);
    });
    // Export range on the toolbar: the timeline picks the part to export; its mode
    // ends by itself once one is picked (or Esc), and the button follows.
    connect(m_editToolbar, &EditToolbar::rangeSelectRequested, m_timelineWidget,
            &TimelineWidget::setRangeSelectMode);
    connect(m_timelineWidget, &TimelineWidget::rangeSelectModeChanged, m_editToolbar,
            &EditToolbar::setRangeSelecting);
    connect(m_editToolbar, &EditToolbar::zoomOutRequested, this, [this] { zoomTimeline(-1); });
    connect(m_editToolbar, &EditToolbar::zoomToFitRequested, this, [this] { zoomTimeline(0); });
    connect(m_editToolbar, &EditToolbar::zoomInRequested, this, [this] { zoomTimeline(1); });
    connect(m_editToolbar, &EditToolbar::deleteKeyRequested, this, [this] {
        if (!refuseKeysInPreview() && playheadClipId())
            editTimeline()->removeClipReframeKeyNear(playheadClipId(), playheadSourceMs(),
                                                     playingPane());
    });
    connect(m_timelineWidget, &TimelineWidget::keysDeleteRequested, this,
            [this](int clipId, const QVector<qint64> &keys) {
                // The keys the lane shows: that clip's active pane's.
                if (const ClipItem *c = editTimeline()->clipById(clipId))
                    editTimeline()->removeClipReframeKeys(clipId, keys, paneOf(*c));
            });
    connect(m_timelineWidget, &TimelineWidget::trackClipKeysDeleteRequested, this,
            [this](int clipId, const QVector<qint64> &keys) {
                // With none left, the look at the playhead stays (as Delete
                // all keyframes).
                if (const TrackClip *c = m_timeline->trackClipById(clipId))
                    m_timeline->removeTrackClipInsetKeys(
                        clipId, keys,
                        c->sourceAtLocalMs(std::clamp<qint64>(m_lastTimelineMs - c->startMs, 0,
                                                              c->timelineDurationMs())));
            });
    connect(m_editToolbar, &EditToolbar::clearReframeRequested, this, [this] {
        if (!refuseKeysInPreview() && playheadClipId())
            editTimeline()->clearClipReframe(playheadClipId(), playingPane());
    });
    for (Timeline *t : {m_timeline, m_clipTimeline})
        connect(t, &Timeline::clipReframeChanged, this, [this, t](int id) {
            if (t == m_timeline)
                refreshTimelineWidget(); // re-draw the keyframe diamonds
            else
                refreshClipStrip();
            if (id == playheadClipId()) {
                if (!m_viewportDragging)
                    applySampledPose(playheadSourceMs()); // reflect an edit/delete at once
                syncReframePanel();
            }
            if (id == editClipId())
                if (const ClipItem *c = t->clipById(id)) {
                    m_reframePanel->setPaneLayout(c->split.layout);
                    m_splitScreenPanel->setSplit(c->split);
                }
        });
}

void MainWindow::setupMenus()
{
    QMenu *fileMenu = menuBar()->addMenu(tr("&File"));
    QAction *newProjectAction =
        fileMenu->addAction(tr("&New project…"), this, &MainWindow::newProject);
    newProjectAction->setObjectName(QStringLiteral("newProjectAction"));
    newProjectAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_N));
    newProjectAction->setIcon(theme::icon(QStringLiteral("file-plus-2")));
    QAction *openProjectAction =
        fileMenu->addAction(tr("&Open project…"), this, &MainWindow::openProjectFile);
    openProjectAction->setObjectName(QStringLiteral("openProjectAction"));
    openProjectAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    openProjectAction->setIcon(theme::icon(QStringLiteral("folder-open")));
    QAction *libraryAction =
        fileMenu->addAction(tr("Project &library…"), this, &MainWindow::closeToLibrary);
    libraryAction->setObjectName(QStringLiteral("projectLibraryAction"));
    libraryAction->setIcon(theme::icon(QStringLiteral("layers")));
    fileMenu->addSeparator();
    QAction *saveProjectAction =
        fileMenu->addAction(tr("&Save project"), this, [this] { m_files->save(); });
    saveProjectAction->setObjectName(QStringLiteral("saveProjectAction"));
    saveProjectAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    saveProjectAction->setIcon(theme::icon(QStringLiteral("save")));
    QAction *saveProjectAsAction =
        fileMenu->addAction(tr("Save project &as…"), this, [this] { m_files->saveAs(m_clipPath); });
    saveProjectAsAction->setObjectName(QStringLiteral("saveProjectAsAction"));
    saveProjectAsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    // Their own enabled state (a clip open, undo history) is already off
    // while no project is open; these would act on the hidden editor.
    m_editorActions = {libraryAction, saveProjectAction, saveProjectAsAction};
    fileMenu->addSeparator();
    QAction *projectSettingsAction =
        fileMenu->addAction(tr("Project se&ttings…"), this, &MainWindow::editProjectSettings);
    projectSettingsAction->setObjectName(QStringLiteral("projectSettingsAction"));
    projectSettingsAction->setIcon(theme::icon(QStringLiteral("clapperboard")));
    m_editorActions += projectSettingsAction;
    fileMenu->addSeparator();

    // File -> Export flat video… (disabled until a clip is open).
    m_exportAction =
        fileMenu->addAction(tr("&Export flat video…"), this, &MainWindow::exportFlatVideo);
    m_exportAction->setObjectName(QStringLiteral("exportAction"));
    m_exportAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_E));
    m_exportAction->setIcon(theme::icon(QStringLiteral("upload")));
    m_exportAction->setEnabled(false);

    // File -> Clip report…: any file, also one the app won't open.
    QAction *clipReportAction =
        fileMenu->addAction(tr("Clip &report…"), this, &MainWindow::chooseClipReportFiles);
    clipReportAction->setObjectName(QStringLiteral("clipReportAction"));
    clipReportAction->setToolTip(tr("Describe a recording's files and metadata, without its "
                                    "pictures, for a problem report"));

    // Save screenshot: the player bar's button and Ctrl+Shift+P, in no menu
    // -- a window-level action (listed under Playback in the shortcut help).
    m_screenshotAction = new QAction(tr("Save &screenshot"), this);
    m_screenshotAction->setObjectName(QStringLiteral("screenshotAction"));
    m_screenshotAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    m_screenshotAction->setEnabled(false);
    connect(m_screenshotAction, &QAction::triggered, this, &MainWindow::takeScreenshot);
    addAction(m_screenshotAction);
    connect(m_playerBar, &PlayerBar::screenshotRequested, this, &MainWindow::takeScreenshot);

    fileMenu->addSeparator();
    // close() runs closeEvent() -> m_files->confirmDiscard(), so an unsaved
    // project still prompts before the app exits.
    QAction *quitAction = fileMenu->addAction(tr("&Quit"), this, &QWidget::close);
    quitAction->setObjectName(QStringLiteral("quitAction"));
    quitAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
    quitAction->setMenuRole(QAction::QuitRole);

    // Edit -> Undo/Redo. Project::undo()/redo() operate on whole-project
    // snapshots coalesced by a settle timer (see Project.cpp) -- there's no
    // per-action label, so these are just "Undo"/"Redo".
    QMenu *editMenu = menuBar()->addMenu(tr("&Edit"));
    m_undoAction = editMenu->addAction(tr("&Undo"), this, &MainWindow::undo);
    m_undoAction->setObjectName(QStringLiteral("undoAction"));
    m_undoAction->setShortcut(QKeySequence::Undo);
    m_undoAction->setEnabled(m_project->canUndo());
    m_redoAction = editMenu->addAction(tr("&Redo"), this, &MainWindow::redo);
    m_redoAction->setObjectName(QStringLiteral("redoAction"));
    m_redoAction->setShortcut(QKeySequence::Redo);
    m_redoAction->setEnabled(m_project->canRedo());
    connect(m_project, &Project::canUndoChanged, m_undoAction, &QAction::setEnabled);
    connect(m_project, &Project::canRedoChanged, m_redoAction, &QAction::setEnabled);
    // Highlight marks at the playhead, on the clip under it.
    editMenu->addSeparator();
    m_addMarkAction = editMenu->addAction(tr("Add &mark"), this, &MainWindow::addMarkAtPlayhead);
    m_addMarkAction->setObjectName(QStringLiteral("addMarkAction"));
    m_addMarkAction->setShortcut(QKeySequence(Qt::Key_M));
    m_deleteMarkAction =
        editMenu->addAction(tr("&Delete mark"), this, &MainWindow::deleteMarkAtPlayhead);
    m_deleteMarkAction->setObjectName(QStringLiteral("deleteMarkAction"));
    m_deleteMarkAction->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_M));
    m_editorActions += {m_addMarkAction, m_deleteMarkAction};

    // Media: into the project's media (the Media tab), or straight onto the
    // timeline.
    QMenu *mediaMenu = menuBar()->addMenu(tr("&Media"));
    QAction *importFilesAction =
        mediaMenu->addAction(tr("&Import files…"), m_mediaImport, &MediaImporter::importFiles);
    importFilesAction->setObjectName(QStringLiteral("importFilesAction"));
    importFilesAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_I));
    importFilesAction->setIcon(theme::icon(QStringLiteral("file-plus-2")));
    QAction *importFolderAction =
        mediaMenu->addAction(tr("Import &folder…"), m_mediaImport, &MediaImporter::importFolder);
    importFolderAction->setObjectName(QStringLiteral("importFolderAction"));
    importFolderAction->setIcon(theme::icon(QStringLiteral("folder-plus")));
    QAction *copyFilesAction =
        mediaMenu->addAction(tr("Copy files i&nto project…"), m_mediaCopy, &MediaCopier::copyFiles);
    copyFilesAction->setObjectName(QStringLiteral("copyFilesAction"));
    copyFilesAction->setIcon(theme::icon(QStringLiteral("download")));
    QAction *copyFolderAction = mediaMenu->addAction(tr("Copy fol&der into project…"), m_mediaCopy,
                                                     &MediaCopier::copyFolder);
    copyFolderAction->setObjectName(QStringLiteral("copyFolderAction"));
    QAction *copyAllAction = mediaMenu->addAction(tr("Copy all &media into project…"), m_mediaCopy,
                                                  &MediaCopier::copyAll);
    copyAllAction->setObjectName(QStringLiteral("copyAllAction"));
    mediaMenu->addSeparator();
    QAction *addClipAction =
        mediaMenu->addAction(tr("&Add clip to timeline…"), this, [this] { addClipToTimeline(); });
    addClipAction->setObjectName(QStringLiteral("addClipAction"));
    addClipAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A));
    QAction *addAudioAction = mediaMenu->addAction(tr("Add a&udio file…"), this, [this] {
        selectAdded(m_trackFiles->pickAudio(0, m_lastTimelineMs));
    });
    addAudioAction->setObjectName(QStringLiteral("addAudioAction"));
    addAudioAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M));
    QAction *addVideoAction = mediaMenu->addAction(tr("Add &picture in picture…"), this, [this] {
        selectAdded(m_trackFiles->pickVideo(0, m_lastTimelineMs));
    });
    addVideoAction->setObjectName(QStringLiteral("addVideoAction"));
    addVideoAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V));
    addVideoAction->setIcon(theme::icon(QStringLiteral("picture-in-picture-2")));
    mediaMenu->addSeparator();
    QAction *addAudioTrackAction = mediaMenu->addAction(
        tr("Add audio &track"), this, [this] { m_timeline->addTrack(Track::Kind::Audio); });
    addAudioTrackAction->setObjectName(QStringLiteral("addAudioTrackAction"));
    QAction *addOverlayTrackAction = mediaMenu->addAction(
        tr("Add &overlay track"), this, [this] { m_timeline->addTrack(Track::Kind::Video); });
    addOverlayTrackAction->setObjectName(QStringLiteral("addOverlayTrackAction"));
    m_editorActions += {importFilesAction,   importFolderAction,   copyFilesAction, copyAllAction,
                        copyFolderAction,    addClipAction,        addAudioAction,  addVideoAction,
                        addAudioTrackAction, addOverlayTrackAction};
    // About the camera, not a project: there in the project library too.
    mediaMenu->addSeparator();
    QAction *calibrateAction = mediaMenu->addAction(tr("&Calibrate camera lenses…"), this,
                                                    &MainWindow::openLensCalibration);
    calibrateAction->setObjectName(QStringLiteral("calibrateLensesAction"));
#ifndef ORBIS_REFRAME_HAVE_LENS_CALIBRATION
    calibrateAction->setEnabled(false);
#endif
}

void MainWindow::connectController()
{
    // Controller -> view.
    connect(m_controller, &PlaybackController::durationChanged, m_playerBar,
            &PlayerBar::setDuration);
    connect(
        m_controller, &PlaybackController::openFailed, this,
        [this](const QString &path, int clipId, const QString &error) {
            // Named by its clip as well as its file: two clips cut from
            // one recording share the file name.
            QString what = QFileInfo(path).fileName();
            if (const int i = m_timeline->indexOfId(clipId); i >= 0)
                what = tr("%1 (clip %2)").arg(what).arg(i + 1);
            // A file that's gone is the missing-media marks' to report
            // (found here too if it went since the last check): a line,
            // not a dialog on top of the missing-media warning.
            // For a take, any of its files (a ONE X2 clip's lens-1 file).
            // A part of a split recording that was never found.
            if (const ClipItem *c = m_timeline->clipById(clipId)) {
                for (const SourceGap &g : c->sourceGaps)
                    if (g.file.isEmpty() &&
                        path == PlaybackController::gapKey(c->sourcePath, g.fromMs)) {
                        m_editToolbar->showNotice(
                            tr("Can't play part of %1 (clip %2): a file of the recording "
                               "isn't there")
                                .arg(QFileInfo(c->sourcePath).fileName())
                                .arg(m_timeline->indexOfId(clipId) + 1));
                        return;
                    }
            }
            const MediaItem *item = m_project->mediaPool()->item(path);
            const QString gone = item                      ? media::firstMissingFile(*item)
                                 : QFileInfo::exists(path) ? QString()
                                                           : path;
            if (!gone.isEmpty()) {
                recheckMissingMedia();
                m_editToolbar->showNotice(
                    gone == path
                        ? tr("Can't play %1: the file is missing").arg(what)
                        : tr("Can't play %1: %2 is missing").arg(what, QFileInfo(gone).fileName()));
                return;
            }
            // The decoder's own words are for a bug report, not the
            // first thing the user reads.
            QMessageBox box(QMessageBox::Warning, tr("Playback error"),
                            tr("Can't play %1: the file can't be read.").arg(what), QMessageBox::Ok,
                            this);
            box.setDetailedText(error);
            box.exec();
        });
    // A clip that plays on the CPU because the GPU part didn't start: said
    // once per file, or a stutter looks like a bug. Short, to fit the
    // toolbar; what to do is in the manual, the details in the log.
    // "Clip 2", or the file's name when it's not on the timeline (the
    // Media tab's preview).
    const auto clipName = [this](const QString &path, int clipId) {
        const int i = m_timeline->indexOfId(clipId);
        return i >= 0 ? tr("Clip %1").arg(i + 1) : QFileInfo(path).fileName();
    };
    // A clip with a camera preview file it isn't playing from offers it
    // instead, in the bar under the viewport, with the same reason.
    connect(m_controller, &PlaybackController::gpuFallback, this,
            [this, clipName](const QString &path, int clipId, bool decode, bool stitch,
                             const QString &codec, bool reset, bool partWay, bool fromProxy,
                             bool proxyAvailable) {
                // The preview file is small enough to decode on the CPU.
                if (fromProxy && !stitch)
                    return;
                // Often back on the card in a moment, so no offer to change to the
                // preview files; a clip that then plays too slowly makes its own.
                if (partWay) {
                    if (!m_gpuFailureNoticed.contains(path))
                        m_editToolbar->showNotice(
                            syscheck::gpuDecodeFailedNotice(clipName(path, clipId)));
                    m_gpuFailureNoticed.insert(path);
                    return;
                }
                if (m_gpuFallbackNoticed.contains(path))
                    return;
                m_gpuFallbackNoticed.insert(path);
                const QString text = syscheck::gpuFallbackNotice(clipName(path, clipId), decode,
                                                                 stitch, codec, reset);
                if (!(proxyAvailable && offerProxies(text)))
                    m_editToolbar->showNotice(text);
            });
    connect(m_controller, &PlaybackController::gpuReset, this, [this] {
        m_editToolbar->showNotice(tr("The graphics card stopped responding and was reset. "
                                     "Playback goes on."),
                                  true); // until another: it comes while a clip opens
    });
    // A clip with frames too busy to blur: they're left out, never shown
    // unblurred, and the export stops at the first.
    connect(m_controller, &PlaybackController::blurRefused, this,
            [this, clipName](const QString &path, int clipId, const QString &error) {
                m_editToolbar->showNotice(
                    tr("%1: %2. Playback leaves such frames out; an export stops at the "
                       "first.")
                        .arg(clipName(path, clipId), error),
                    true); // until another notice: the export won't go through
            });
    // A clip too slow for this machine (decoded on the CPU by a GPU without
    // video decode, or decoding slower than it plays) with a preview file.
    connect(m_controller, &PlaybackController::proxyOffer, this,
            [this, clipName](const QString &path, int clipId, bool behind) {
                const QString what = clipName(path, clipId);
                offerProxies(behind ? tr("%1 plays slowly: this computer decodes it slower than "
                                         "it plays")
                                          .arg(what)
                                    : tr("%1 plays slowly: the graphics card can't decode "
                                         "video, so the processor does")
                                          .arg(what));
            });
    connect(m_proxyOfferBar, &ProxyOfferBar::accepted, this, [this] { setPlayFromProxies(true); });
    connect(m_proxyOfferBar, &ProxyOfferBar::dismissed, this,
            [this] { m_proxyOfferAnswered = true; });
    connect(m_proxyOfferBar, &ProxyOfferBar::declined, this,
            [] { appSettings().setValue(QStringLiteral("player/offerProxies"), false); });
    // The audio follows the seeks the controller has applied, not the
    // requests: the controller runs on its own thread, and ticks it queued
    // before taking a seek still carry the old position -- had the audio
    // seeked at the request, the next of those would read as a jump back.
    connect(m_controller, &PlaybackController::seeked, m_audioPlayer, &AudioPlayer::seek);
    // The seek into a clip just selected is applied: from here on, a
    // position outside it is the playhead leaving it. (An older seek still
    // in flight lands elsewhere and doesn't count.)
    connect(m_controller, &PlaybackController::seeked, this, [this](qint64 timelineMs) {
        if (m_selectSeekPending && m_timeline->timelineToClip(timelineMs).clipIndex ==
                                       m_timeline->indexOfId(m_selectedClipId))
            m_selectSeekPending = false;
    });
    connect(m_controller, &PlaybackController::sourceShownChanged, this,
            [this](bool shown, int epoch) {
                m_positionsAreSource = shown;
                m_positionsEpoch = epoch;
                if (m_leavingClip && (!shown || epoch == m_sourceEpoch)) {
                    m_leavingClip.reset(); // none of its frames any more
                    pushBlur();
                    updateFrameViews();
                    publishStabilizer();
                }
            });
    connect(m_controller, &PlaybackController::positionChanged, this,
            [this](qint64 timelineMs, qint64 atNs) {
                if (m_positionsAreSource) { // a Media tab file's (showSource)
                    if (!previewing() || m_positionsEpoch != m_sourceEpoch)
                        return; // of what was shown before
                    shownMovedTo(timelineMs);
                    m_audioPlayer->notePlaybackPosition(timelineMs, atNs);
                    return;
                }
                m_lastTimelineMs = timelineMs;
                showPlayhead(timelineMs);
                m_audioPlayer->notePlaybackPosition(timelineMs, atNs);
                bindActiveClipAt(timelineMs);
                if (selectedOverlayClip())
                    refreshOverlayPanel(); // keyed values / key buttons follow the playhead
            });
    connect(m_controller, &PlaybackController::playingChanged, m_playerBar, &PlayerBar::setPlaying);
    connect(m_controller, &PlaybackController::scrubbingChanged, m_measurements,
            &ClipMeasurements::setScrubbing);
    connect(m_measurements, &ClipMeasurements::gpuRoomWanted, m_controller,
            [this] { m_controller->makeGpuRoom(false); });
    connect(m_controller, &PlaybackController::playingChanged, this, [this](bool playing) {
        m_playing = playing;
        if (previewing())
            m_mediaPanel->setPreview(m_sourcePath, playing);
        m_measurements->setPlaying(playing);
        if (playing)
            return;
        if (m_measuredWhilePlaying) { // results held back while playing
            m_measuredWhilePlaying = false;
            pushSeamCorrection();
            const bool coming = ensureStabilizers(); // re-stitches when it's in
            applyStabilization(playheadSourceMs());
            updateSyncStatus();
            if (!coming)
                QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                          Qt::QueuedConnection); // re-stitch
        }
    });
    connect(m_timeline, &Timeline::clipInserted, m_measurements, &ClipMeasurements::schedule);
    // A trim moves the stretch of the source whose seam is analysed.
    connect(m_timeline, &Timeline::clipTrimChanged, m_measurements, &ClipMeasurements::schedule);
    connect(m_controller, &PlaybackController::bufferingChanged, m_playerBar,
            &PlayerBar::setBuffering);
    connect(m_controller, &PlaybackController::proxyChanged, m_playerBar, &PlayerBar::setFromProxy);
    connect(m_controller, &PlaybackController::pictureShown, m_editToolbar,
            [this] { m_editToolbar->holdNotice(false); });
    // The project says only when its config changes; View ▸ Play from
    // preview files counts from the start.
    pushPreviewConfig(m_project->previewStitch());
    // Every play/pause entry point (transport button, Space, export pausing
    // playback, reaching end-of-timeline) funnels through this one signal.
    // Off 1x the preview is silent (the player bar's speed).
    connect(m_controller, &PlaybackController::playingChanged, this, [this](bool playing) {
        if (playing && m_previewRate == 1.0)
            m_audioPlayer->play();
        else
            m_audioPlayer->pause();
        // Said once, where the user is looking when they expect sound; the
        // reason is in the log and Help > About.
        if (playing && !m_audioPlayer->hasOutput() && !m_noSoundNoticeShown) {
            m_noSoundNoticeShown = true;
            m_editToolbar->showNotice(tr("No sound output found — playing without sound"));
        }
    });
    // Hold the audio exactly while the video clock is frozen (a seek / stall)
    // so the two resume in step. Not bufferingChanged: that also fires
    // on ticks that merely find the queue empty while the clock runs on, and
    // holding the audio then chopped it for a second after every seek.
    connect(m_controller, &PlaybackController::clockHeldChanged, m_audioPlayer,
            &AudioPlayer::setHold);
}

void MainWindow::connectPlayerBar()
{
    // The player bar's speed and volume.
    connect(m_playerBar, &PlayerBar::speedChanged, this, [this](double speed) {
        m_previewRate = speed;
        QMetaObject::invokeMethod(m_controller,
                                  [ctrl = m_controller, speed] { ctrl->setRate(speed); });
        if (m_playing) {
            if (speed == 1.0) {
                m_audioPlayer->seek(m_lastTimelineMs);
                m_audioPlayer->play();
            } else {
                m_audioPlayer->pause();
            }
        }
    });
    {
        QSettings settings = appSettings();
        m_playerBar->setVolume(settings.value(QStringLiteral("player/volume"), 100).toInt());
        m_playerBar->setMuted(settings.value(QStringLiteral("player/muted"), false).toBool());
    }
    applyPreviewVolume();
    connect(m_playerBar, &PlayerBar::volumeChanged, this, [this](int percent) {
        appSettings().setValue(QStringLiteral("player/volume"), percent);
        applyPreviewVolume();
    });
    connect(m_playerBar, &PlayerBar::mutedChanged, this, [this](bool muted) {
        appSettings().setValue(QStringLiteral("player/muted"), muted);
        applyPreviewVolume();
    });
}

void MainWindow::setupMediaCheck()
{
    // Files going missing or coming back while the app runs: looked for every
    // 2 s while it's in front, and at once when it comes back to the front.
    m_mediaCheck = new QTimer(this);
    m_mediaCheck->setInterval(2000);
    connect(m_mediaCheck, &QTimer::timeout, this, &MainWindow::recheckMissingMedia);
    connect(qApp, &QGuiApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
                if (state == Qt::ApplicationActive) {
                    recheckMissingMedia();
                    m_mediaCheck->start();
                } else {
                    m_mediaCheck->stop();
                }
            });
    if (QGuiApplication::applicationState() == Qt::ApplicationActive)
        m_mediaCheck->start();
}

void MainWindow::connectFullScreen()
{
    // Full screen (the player bar's button, a double-click on the picture):
    // the player bar hides while the mouse rests.
    m_playerBarHide = new QTimer(this);
    m_playerBarHide->setSingleShot(true);
    m_playerBarHide->setInterval(2500);
    connect(m_playerBarHide, &QTimer::timeout, this, [this] {
        // Not while the mouse is on it (or a time is being typed).
        if (!m_fullScreen)
            return;
        if (m_playerBar->underMouse() || m_playerBar->isAncestorOf(QApplication::focusWidget()))
            m_playerBarHide->start();
        else
            m_playerBar->setVisible(false);
    });
    connect(m_playerBar, &PlayerBar::fullScreenClicked, this,
            [this] { setFullScreenView(!m_fullScreen); });
    connect(m_viewport, &EquirectViewportWindow::doubleClicked, this,
            [this] { setFullScreenView(!m_fullScreen); });
    connect(m_project, &Project::outputChanged, this, [this] { updatePlayerBar(); });
}

MainWindow::~MainWindow()
{
    delete m_measurements; // waits for a running one
    m_measurements = nullptr;
    delete m_exports; // waits for a screenshot being saved
    m_exports = nullptr;
    // Background jobs that stitch and draw into the viewport: stopped and
    // waited for while the viewport is still there.
#ifdef ORBIS_REFRAME_HAVE_PLATE_SCAN
    delete m_plateJobs;
    m_plateJobs = nullptr;
#endif
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    delete m_tracker;
    m_tracker = nullptr;
#endif
    m_playbackThread->quit();
    m_playbackThread->wait();
    m_unshownViewport.reset(); // its users are gone
}

namespace {

// A menu that stays open while its checkable entries are clicked: tick as
// many as you like, then leave. Qt closes a menu on any click of an action.
class StayOpenMenu : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QAction *a = actionAt(event->position().toPoint());
        if (event->button() == Qt::LeftButton && a && a->isCheckable() && a->isEnabled() &&
            a == activeAction()) {
            a->trigger();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }
};

// A widget that takes typed text, so it swallows the editor's single-key
// shortcuts while focused. Spin boxes report themselves as the focus widget,
// not their inner QLineEdit.
bool isTextEntry(const QWidget *w)
{
    return qobject_cast<const QAbstractSpinBox *>(w) || qobject_cast<const QLineEdit *>(w) ||
           qobject_cast<const QPlainTextEdit *>(w); // a title's text
}

// A title as the timeline and the Overlay tab name it: its first line.
QString titleLabel(const title::Style &t)
{
    const QString first = t.text.trimmed().section(QLatin1Char('\n'), 0, 0).trimmed();
    return first.isEmpty() ? MainWindow::tr("(empty title)") : first;
}

// A gauge as they name it: what it shows, and how.
QString gaugeLabel(const gauge::Style &g)
{
    switch (g.kind) {
    case gauge::Kind::Tape:
        return MainWindow::tr("Heading tape");
    case gauge::Kind::Lean:
        return MainWindow::tr("Lean dial");
    case gauge::Kind::GForce:
        return MainWindow::tr("G circle");
    case gauge::Kind::Route:
        return MainWindow::tr("Route");
    case gauge::Kind::Dial:
    case gauge::Kind::Bar:
        break;
    }
    const bool speed = g.reads == gauge::Reads::Speed;
    return g.kind == gauge::Kind::Dial
               ? (speed ? MainWindow::tr("Speed dial") : MainWindow::tr("Altitude dial"))
               : (speed ? MainWindow::tr("Speed bar") : MainWindow::tr("Altitude bar"));
}

// An overlay clip's name on the timeline and in the panels.
QString overlayLabel(const TrackClip &c)
{
    return c.isTitle()   ? titleLabel(*c.title)
           : c.isGauge() ? gaugeLabel(*c.gauge)
                         : QFileInfo(c.sourcePath).fileName();
}

} // namespace

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_fullScreen && event->type() == QEvent::MouseMove)
        showPlayerBarForAWhile();

    // Only the editor's own fields: a dialog's keep Enter (its default
    // button) and their focus.
    QWidget *fw = QApplication::focusWidget();
    if (!isTextEntry(fw) || fw->window() != this)
        return QMainWindow::eventFilter(watched, event);

    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        // Presses also arrive at the top-level QWindow before its widgets --
        // ignore those; the only bare QWindow that matters is the viewport.
        bool outside = false;
        if (watched == m_viewport) {
            outside = true;
        } else if (auto *w = qobject_cast<QWidget *>(watched)) {
            // Clicking the field itself (text, arrows) keeps it; clicking
            // another text field moves focus there on its own.
            bool inEntry = false;
            for (QWidget *p = w; p && !inEntry; p = p->parentWidget())
                inEntry = p == fw || isTextEntry(p);
            outside = !inEntry;
        }
        if (outside)
            fw->clearFocus();
        break;
    }
    case QEvent::ShortcutOverride:
        // A field keeps its own editing keys -- arrows, Home / End, Delete,
        // Backspace, Escape -- over the editor's unmodified shortcuts (a
        // spin box doesn't claim Up / Down itself); a text field every key
        // it types. A letter types nothing in a number field, so there it
        // reaches its shortcut (kept from the spin box, whose line edit
        // would claim it), with the value typed committed first, as Enter
        // would: K keys the number just typed. Ctrl / Alt ones always reach
        // the shortcuts.
        if (watched == fw) {
            const auto *ke = static_cast<QKeyEvent *>(event);
            if (!(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
                auto *number = qobject_cast<QAbstractSpinBox *>(fw);
                if (number && ke->key() >= Qt::Key_A && ke->key() <= Qt::Key_Z) {
                    number->interpretText();
                    event->ignore();
                } else {
                    event->accept();
                }
                return true;
            }
        }
        break;
    case QEvent::KeyPress:
        // A field that handles Enter / Escape itself (the timeline's rename box).
        if (watched == fw && !fw->property("ownsReturnEscape").toBool()) {
            const int key = static_cast<QKeyEvent *>(event)->key();
            if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape) {
                fw->clearFocus();
                return true;
            }
        }
        break;
    default:
        break;
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_files->confirmDiscard()) {
        // The next start opens at the normal size and place, then maximizes
        // if the window was. A close in full screen keeps the size from
        // before full screen. Cancelling the close keeps the old value.
        noteNormalGeometry();
        QSettings settings = appSettings();
        settings.setValue(QStringLiteral("mainWindow/geometry"), m_normalGeometry);
        settings.setValue(QStringLiteral("mainWindow/maximized"),
                          m_fullScreen ? m_wasMaximized : isMaximized());
        // Let the viewport release its swapchain while it's still shown.
        // Closing destroys the window, which hides it first and only then
        // tells QVulkanWindow (SurfaceAboutToBeDestroyed); with Qt 6.8 on
        // Wayland (Debian 13) the NVIDIA driver crashes destroying a swapchain
        // whose window is already hidden. Releasing twice is harmless.
        QPlatformSurfaceEvent aboutToGo(QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed);
        QCoreApplication::sendEvent(m_viewport, &aboutToGo);
        event->accept();
    } else
        event->ignore();
}

void MainWindow::moveEvent(QMoveEvent *event)
{
    QMainWindow::moveEvent(event);
    scheduleNormalGeometry();
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    scheduleNormalGeometry();
}

void MainWindow::scheduleNormalGeometry()
{
    // A maximized or full-screen window's size is not the size to return to.
    if (m_fullScreen || (windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)))
        return;
    m_normalGeometryTimer->start();
}

void MainWindow::noteNormalGeometry()
{
    // A maximized or full-screen window's size is not the size to return to.
    if (m_fullScreen || (windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)))
        return;
    m_normalGeometry = geometry();
}

void MainWindow::applySampledPose(qint64 sourceMs, bool clipChanged)
{
    const ClipItem *c = playheadClip();
    if (!c)
        return;
    // Every pane's view as it exports, the split first: the active pane is
    // the window's own pose, set after it.
    view::Pose poses[pane::kMaxPanes];
    for (int i = 0; i < c->paneCount(); ++i) {
        const ReframeTrack &t = c->paneTrack(i);
        poses[i] = t.isEmpty() ? ReframePose{} : t.sample(sourceMs);
    }
    m_viewport->SetPanes(c->flat ? pane::Split{} : c->split, poses);
    if (m_viewportDragging)
        return;
    const ReframeTrack &active = c->paneTrack(paneOf(*c));
    if (!active.isEmpty())
        m_viewport->SetPose(active.sample(sourceMs));
    else if (clipChanged)
        m_viewport->SetPose(ReframePose{});
    // else free look
}

int MainWindow::paneOf(const ClipItem &c) const
{
    const int pane = m_viewport->ActivePane();
    return pane < c.paneCount() ? pane : 0;
}

int MainWindow::playingPane() const
{
    const ClipItem *c = playheadClip();
    return c ? paneOf(*c) : 0;
}

void MainWindow::setActivePane(int pane)
{
    m_viewport->SetActivePane(pane); // a click there has done it already
    m_frameViews.setActivePane(m_viewport->ActivePane());
    m_reframePanel->setActivePane(m_viewport->ActivePane());
    refreshTimelineWidget(); // that pane's keyframe diamonds
    if (!m_playing)
        applySampledPose(playheadSourceMs());
    syncReframePanel();
}

std::vector<Timeline::PanePose> MainWindow::fillPoses(const pane::Split &split,
                                                      const ReframePose &base) const
{
    int outW = 0, outH = 0;
    m_viewport->OutputSize(outW, outH);
    const std::vector<pane::Rect> rects = pane::rects(split, outW, outH);
    std::vector<Timeline::PanePose> keys;
    for (int i = 1; i < split.count() && i < static_cast<int>(rects.size()); ++i) {
        ReframePose p = base;
        p.yaw = base.yaw + pane::fillYawOffset(split.layout, i);
        // 90 degrees across (rectilinear), within what the view allows.
        p.fov = std::clamp(pane::fovFor(std::numbers::pi / 2.0, rects[size_t(i)].aspect()),
                           view::kMinFov, view::maxFov(p));
        keys.push_back({i, p});
    }
    return keys;
}

void MainWindow::fillPanes()
{
    const ClipItem *c = playheadClip();
    if (!c || c->flat || !c->split.isSplit())
        return;
    view::Pose poses[pane::kMaxPanes];
    m_viewport->PanePoses(poses);
    const ReframePose base = poses[0];
    std::vector<Timeline::PanePose> keys = fillPoses(c->split, base);
    keys.insert(keys.begin(), {0, base}); // pane 1 keeps its view, keyed too
    editTimeline()->setClipSplit(c->id, c->split, playheadSourceMs(), &keys);
}

void MainWindow::syncReframePanel()
{
    m_reframePanel->setPose(m_viewport->Pose());
    const ClipItem *c = playheadClip();
    const ReframeTrack *t = c ? &c->paneTrack(paneOf(*c)) : nullptr;
    syncReframeEase();
    const bool atKey = t && keytrack::indexNear(t->keys(), playheadSourceMs(),
                                                ClipItem::kReframeDeleteSnapMs) >= 0;
    m_reframePanel->setKeyframeActions(atKey, m_copiedReframeKeys.size());
    m_timelineWidget->setReframeKeysCopied(m_copiedReframeKeys.size());
    syncGroupControls();
}

MainWindow::SelectedKeys MainWindow::selectedKeys() const
{
    if (clipSelected()) {
        const keylane::Selection &s = m_clipModeWidget->keySelection();
        if (!s.any() || s.clipId != m_mediaClipId) // another's, until the strip has this one
            return {};
        return {playheadClipId(), s.keys, s.offsetGroup, m_clipModeWidget->selectedKeyGroup()};
    }
    // The timeline's stay selected behind a preview.
    const int id = inClipMode() ? 0 : m_timelineWidget->keySelectionClipId();
    if (!id)
        return {};
    return {id, m_timelineWidget->selectedKeys(), m_timelineWidget->selectedOffsetGroup(),
            m_timelineWidget->selectedKeyGroup()};
}

QList<qint64> MainWindow::severalSelectedKeys(int *clipId) const
{
    const SelectedKeys sel = selectedKeys();
    if (sel.offsetGroup || sel.keys.size() < 2 || !editTimeline()->clipById(sel.clipId))
        return {};
    *clipId = sel.clipId;
    return sel.keys;
}

void MainWindow::syncReframeEase()
{
    // With a group's offset key picked, its move; with several view keys
    // selected, theirs; else the view key's move at the playhead.
    const ClipItem *c = playheadClip();
    const ReframeTrack *t = c ? &c->paneTrack(paneOf(*c)) : nullptr;
    int selClip = 0, selGroup = 0;
    qint64 selAt = 0;
    if (selectedKeys().offsetGroup && selectedKeyGroup(&selClip, &selGroup, &selAt)) {
        static const QList<OffsetKey> none;
        const ClipItem *sc = editTimeline()->clipById(selClip);
        const QList<OffsetKey> &keys =
            sc ? sc->paneTrack(paneOf(*sc)).groupOffsetKeys(selGroup) : none;
        const int i = keytrack::segmentAt(keys, selAt, ClipItem::kReframeDeleteSnapMs);
        m_reframePanel->setEase(i >= 0, i >= 0 ? keys[i].ease : keytrack::Ease::Linear);
    } else if (const QList<qint64> keys = severalSelectedKeys(&selClip); !keys.isEmpty()) {
        const ClipItem *sc = editTimeline()->clipById(selClip);
        const keytrack::EaseOfKeys of = keytrack::easeOf(sc->paneTrack(paneOf(*sc)).keys(), keys);
        m_reframePanel->setEase(of.moves, of.ease);
    } else if (t) {
        const int seg =
            keytrack::segmentAt(t->keys(), playheadSourceMs(), ClipItem::kReframeDeleteSnapMs);
        m_reframePanel->setEase(seg >= 0, seg >= 0 ? t->keys()[seg].ease : keytrack::Ease::Linear);
    } else {
        m_reframePanel->setEase(false, std::nullopt);
    }
}

bool MainWindow::selectedKeyGroup(int *clipId, int *group, qint64 *sourceMs) const
{
    const SelectedKeys sel = selectedKeys();
    const ClipItem *c = sel.clipId ? editTimeline()->clipById(sel.clipId) : nullptr;
    if (!c)
        return false;
    const int g = sel.offsetGroup ? sel.offsetGroup : sel.wholeGroup;
    if (!g)
        return false;
    *clipId = sel.clipId;
    *group = g;
    // The offset is edited at the playhead, like a view keyframe.
    *sourceMs = sel.clipId == playheadClipId() ? playheadSourceMs() : c->trimInMs;
    return true;
}

void MainWindow::syncGroupControls()
{
    int clipId = 0, group = 0;
    qint64 at = 0;
    const ClipItem *c =
        selectedKeyGroup(&clipId, &group, &at) ? editTimeline()->clipById(clipId) : nullptr;
    if (!c) {
        m_reframePanel->setGroupOffset(false, GroupOffset{});
        return;
    }
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    GroupOffset shown = track.groupOffsetAt(group, at);
    // While the viewport shows a change not yet keyed (a drag or a field with
    // the group selected) the fields show the offset that view stands for;
    // otherwise the group's own offset at the playhead.
    if (clipId == playheadClipId() && !m_playing) {
        const ReframePose pose = m_viewport->Pose();
        GroupOffset derived;
        if (pose != track.sample(at) && track.offsetForView(at, group, pose, &derived))
            shown = derived;
    }
    m_reframePanel->setGroupOffset(true, shown);
}

void MainWindow::copyReframeKey(int clipId, qint64 sourceMs)
{
    const ClipItem *c = editTimeline()->clipById(clipId);
    if (!c || c->flat)
        return;
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    const int i = keytrack::indexNear(track.keys(), sourceMs, ClipItem::kReframeDeleteSnapMs);
    if (i < 0)
        return;
    ReframeKey k = track.keys()[i];
    k.pose = track.effectivePose(k); // the view as it shows, without its group
    k.group = 0;
    m_copiedReframeKeys = {k};
    syncReframePanel(); // Paste keyframe is live now
}

void MainWindow::copyReframeKeys(int clipId, const QVector<qint64> &sourceMs)
{
    const ClipItem *c = editTimeline()->clipById(clipId);
    if (!c || c->flat)
        return;
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    const QList<qint64> times = track.keyTimes();
    QVector<ReframeKey> copied;
    for (const qint64 ms : sourceMs) {
        const int i = times.indexOf(ms);
        if (i >= 0) {
            ReframeKey k = track.keys()[i];
            k.pose = track.effectivePose(k);
            k.group = 0;
            copied.push_back(k);
        }
    }
    if (copied.isEmpty())
        return;
    m_copiedReframeKeys = copied;
    syncReframePanel(); // Paste keyframe is live now
}

void MainWindow::pasteReframeKeys(int clipId, qint64 sourceMs)
{
    const ClipItem *c = editTimeline()->clipById(clipId);
    if (m_copiedReframeKeys.isEmpty() || !c || c->flat)
        return;
    const int dropped =
        editTimeline()->pasteClipReframeKeys(clipId, sourceMs, m_copiedReframeKeys, paneOf(*c));
    if (dropped > 0)
        m_editToolbar->showNotice(
            dropped == 1
                ? tr("1 keyframe fell past the clip's end and wasn't pasted")
                : tr("%1 keyframes fell past the clip's end and weren't pasted").arg(dropped),
            false);
}

void MainWindow::deleteSelectedClipKeys()
{
    const auto [clipId, keys, offsetGroup, wholeGroup] = selectedKeys();
    const ClipItem *c = clipId ? editTimeline()->clipById(clipId) : nullptr;
    if (!c)
        return;
    if (offsetGroup > 0)
        editTimeline()->removeClipReframeGroupOffsetKey(clipId, offsetGroup, keys.value(0),
                                                        paneOf(*c));
    else
        editTimeline()->removeClipReframeKeys(clipId, keys, paneOf(*c));
}

void MainWindow::groupSelectedKeyframes()
{
    if (refuseKeysInPreview())
        return;
    // A main-track clip's view keys; an overlay clip's keys have no groups.
    const auto [clipId, keys, offsetGroup, wholeGroup] = selectedKeys();
    const ClipItem *c = clipId ? editTimeline()->clipById(clipId) : nullptr;
    if (!c || c->flat || keys.isEmpty() || offsetGroup > 0)
        return;
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    // A group is one unbroken run of keyframes.
    for (const ReframeKey &k : track.keys()) {
        if (!keys.contains(k.timeMs))
            continue;
        if (k.group > 0) {
            m_editToolbar->showNotice(
                tr("Those keyframes are already in a group: ungroup them first (Shift+G)."));
            return;
        }
    }
    int first = -1, last = -1;
    const QList<ReframeKey> &all = track.keys();
    for (int i = 0; i < all.size(); ++i)
        if (keys.contains(all[i].timeMs)) {
            if (first < 0)
                first = i;
            last = i;
        }
    for (int i = first; i >= 0 && i <= last; ++i)
        if (!keys.contains(all[i].timeMs)) {
            m_editToolbar->showNotice(
                tr("Select every keyframe between the first and the last to group them."));
            return;
        }
    editTimeline()->addClipReframeGroup(clipId, keys, paneOf(*c));
}

void MainWindow::ungroupSelectedKeyframes()
{
    if (refuseKeysInPreview())
        return;
    const auto [clipId, keys, offsetGroup, wholeGroup] = selectedKeys();
    const ClipItem *c = clipId ? editTimeline()->clipById(clipId) : nullptr;
    if (!c || c->flat || offsetGroup > 0)
        return;
    if (wholeGroup > 0) {
        editTimeline()->ungroupClipReframeGroup(clipId, wholeGroup, paneOf(*c));
        return;
    }
    // Keys of a group picked, but not the whole of it.
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    for (const ReframeKey &k : track.keys())
        if (k.group > 0 && keys.contains(k.timeMs)) {
            m_editToolbar->showNotice(tr("Select the whole group to ungroup it."));
            return;
        }
}

bool MainWindow::keyGroupOffsetFromView(const ReframePose &view)
{
    if (!playheadClipId())
        return false;
    int clipId = 0, group = 0;
    qint64 at = 0;
    if (!selectedKeyGroup(&clipId, &group, &at) || clipId != playheadClipId())
        return false;
    const ClipItem *c = editTimeline()->clipById(clipId);
    if (!c)
        return false;
    const ReframeTrack &track = c->paneTrack(paneOf(*c));
    // A view that changed the shape (Distortion, Natural, Fisheye) is a
    // keyframe edit: the group's offset carries none of them.
    const ReframePose sampled = track.sample(at);
    if (view.distortion != sampled.distortion || view.panini != sampled.panini ||
        view.fisheye != sampled.fisheye)
        return false;
    // An offset keyframe goes between the group's own keyframes; anywhere
    // else the offset would be only a share of a blend, and no keyframe of
    // the group is there to carry the view -- say so, and write nothing.
    if (!track.groupCovers(group, at)) {
        m_editToolbar->showNotice(
            tr("A group's offset goes between its first and last keyframes: move the playhead "
               "there."));
        return true;
    }
    GroupOffset o;
    if (!track.offsetForView(at, group, view, &o))
        return false; // a gap in an old file's group: no place for an offset
    editTimeline()->setClipReframeGroupOffset(clipId, group, at, o, paneOf(*c));
    return true;
}

void MainWindow::bindActiveClipAt(qint64 timelineMs)
{
    const Timeline::Point pt = m_timeline->timelineToClip(timelineMs);
    if (pt.clipIndex < 0) {
        m_clipId = 0;
        m_lastPositionMs = 0;
        return;
    }
    const ClipItem &c = m_timeline->clipAt(pt.clipIndex);
    const bool clipChanged = c.id != m_clipId;
    m_clipId = c.id;
    // A selected video clip always holds the playhead, so the panels and the
    // keys act on the one clip in view: the playhead leaving it -- playing,
    // scrubbing, stepping -- ends the selection. The panels then follow the
    // playhead, as with nothing selected. The next clip isn't selected in its
    // place: Delete would then take a clip out where it deletes the
    // keyframe at the playhead.
    if (m_selectedClipId > 0 && c.id != m_selectedClipId && !m_selectSeekPending)
        selectVideoClip(0);
    if (clipChanged) {
        pushSeamCorrection();
        m_measurements->setPriorityPath(c.sourcePath); // its seam analysed first
        updateSeamStatus();
    }
    m_timelineWidget->setActiveClip(editClipId());
    m_lastPositionMs = c.sourceAtLocalMs(pt.clipLocalMs); // this clip's source time
    // The stab matrix itself rides with each presented frame (the playback
    // controller's stabilization provider) -- setting it here from the clock
    // position would put it up to a frame out of step with the picture.
    if (clipChanged) {
        ensureStabilizers();
        updateSyncStatus();
    }
    // While playing, each presented frame brings its own view and grade
    // (FrameViewCache): set from the clock here, they would change a frame
    // apart from the picture at a cut.
    if (!m_viewportDragging && !m_playing)
        applySampledPose(m_lastPositionMs, clipChanged);
    if (!m_viewportDragging)
        syncReframePanel();
    if (clipChanged) {
        if (!m_playing)
            applyColorGrade(c);   // the viewport shows this clip
        if (!selectedVideoClip()) // the panels follow the playhead unless a clip is selected
            refreshClipPanels();
    }
}

const ClipItem *MainWindow::selectedVideoClip() const
{
    return m_selectedClipId > 0 ? m_timeline->clipById(m_selectedClipId) : nullptr;
}

int MainWindow::playheadClipId() const
{
    if (!inClipMode())
        return m_clipId;
    const ClipItem *c = clipSelected() ? shownClip() : nullptr;
    return c ? c->id : 0;
}

int MainWindow::editClipId() const
{
    if (inClipMode())
        return playheadClipId();
    if (const ClipItem *c = selectedVideoClip())
        return c->id;
    return m_clipId;
}

const ClipItem *MainWindow::editClip() const { return editTimeline()->clipById(editClipId()); }

const ClipItem *MainWindow::playheadClip() const
{
    return editTimeline()->clipById(playheadClipId());
}

void MainWindow::selectVideoClip(int clipId, bool showTab)
{
    if (clipId > 0 && !m_timeline->clipById(clipId))
        clipId = 0;
    if (showTab && clipId > 0 && clipId != m_selectedClipId)
        m_sidebar->showFor(SettingsSidebar::Selection::VideoClip);
    m_selectedClipId = clipId;
    m_selectSeekPending = false;
    if (clipId == 0) {
        m_selectedTrackClipId = -1;
        if (m_selectedTransition)
            selectTransition(0);
        m_timelineWidget->setSelectedTrackClip(-1);
        m_timelineWidget->setSelectedClips({}, {});
        refreshClipPanels();
        refreshOverlayPanel();
        return;
    }
    // One active clip at a time, also when the timeline has already put this
    // clip in its selection, as a click does: otherwise the panels and Delete
    // stay with the audio or overlay clip.
    if (m_selectedTrackClipId > 0) {
        m_selectedTrackClipId = -1;
        m_timelineWidget->setSelectedTrackClip(-1);
        refreshOverlayPanel();
    }
    // Already part of the selection (a right-click, or a pick made before the
    // widgets caught up): it becomes the active clip, the set stays.
    if (!m_timelineWidget->selectedMainClipIds().contains(clipId))
        m_timelineWidget->setSelectedClips({clipId}, {});
    if (m_selectedTransition)
        selectTransition(0);
    // The playhead goes into the clip selected, to its first frame, unless
    // it's in it already: what is edited is what is shown (bindActiveClipAt
    // keeps it so).
    const int index = m_timeline->indexOfId(clipId);
    if (m_timeline->timelineToClip(m_lastTimelineMs).clipIndex != index) {
        m_selectSeekPending = true;
        navigateTo(m_timeline->clipToTimeline(index, 0), false);
    }
    refreshClipPanels();
}

void MainWindow::refreshClipPanels()
{
    m_timelineWidget->setActiveClip(editClipId());
    const ClipItem *c = editClip();
    if (!c) {
        // The video previewed: a clip's sections are for its clips.
        const QString why =
            inClipMode() ? tr("Select a clip of the video, or start one with I.") : QString();
        for (SettingsPanel *p : {static_cast<SettingsPanel *>(m_reframePanel),
                                 static_cast<SettingsPanel *>(m_splitScreenPanel),
                                 static_cast<SettingsPanel *>(m_clipEffectsPanel),
                                 static_cast<SettingsPanel *>(m_privacyPanel)})
            p->setNotApplicable(why);
        m_privacyPanel->setNoClip();
        syncStabilizationPanel(); // none, or the file previewed's own
        syncColourPanel();        // likewise
        syncStitchingPanel();
        m_reframePanel->setNoClip();
        m_splitScreenPanel->setNoClip();
        m_clipEffectsPanel->setNoClip();
        refreshAudioPanel();
        return;
    }
    syncMediaInfoPanel(*c);
    syncColourPanel();
    syncEffectsPanel(*c);
    m_reframePanel->setNotApplicable(QString());
    m_clipEffectsPanel->setNotApplicable(QString());
    m_reframePanel->setClip(c->flat, c->fit == ClipItem::Fit::Fill);
    m_reframePanel->setPaneLayout(c->split.layout);
    m_splitScreenPanel->setNotApplicable(c->flat ? tr("A flat video isn't split into panes.")
                                                 : QString());
    m_splitScreenPanel->setSplit(c->split);
    m_reframePanel->setActivePane(paneOf(*c));
    syncStabilizationPanel();
    syncStitchingPanel();
    syncPrivacyPanel();
    refreshAudioPanel(); // the selected audio clip, if any, else this clip
    const ClipItem *playing = playheadClip();
    const bool keyed = playing && !playing->paneTrack(paneOf(*playing)).isEmpty();
    m_editToolbar->setHasReframeKeys(keyed);
    m_reframePanel->setClipUnkeyed(playing && !keyed);
}

TimelineWidget::Peaks MainWindow::waveformFor(const QString &path, int stream)
{
    const WaveformCache::Peaks p = m_waveforms->peaks(path, stream);
    return p ? TimelineWidget::Peaks(p, &p->peaks) : nullptr; // shares ownership with p
}

int MainWindow::audioStreamCount(const QString &path)
{
    auto it = m_audioTrackCounts.constFind(path);
    if (it == m_audioTrackCounts.constEnd())
        it = m_audioTrackCounts.insert(path, m_clipBackend.audioStreamCount(path.toStdString()));
    return *it;
}

void MainWindow::refreshTrackRows()
{
    QVector<TimelineWidget::TrackView> tracks;
    const auto moveTargets = [this](const Track &from, int clipId) {
        QVector<int> ids;
        for (int k = 0; k < m_timeline->trackCount(); ++k)
            if (const int id = m_timeline->trackAt(k).id;
                id != from.id && m_timeline->canHoldClip(id, clipId))
                ids.push_back(id);
        return ids;
    };
    for (int i = 0; i < m_timeline->trackCount(); ++i) {
        const Track &t = m_timeline->trackAt(i);
        TimelineWidget::TrackView v;
        v.id = t.id;
        v.name = t.name;
        v.muted = t.muted;
        v.video = t.kind == Track::Kind::Video;
        v.group = t.group() == Track::Group::Main    ? TimelineWidget::TrackView::Group::Main
                  : t.group() == Track::Group::Audio ? TimelineWidget::TrackView::Group::Audio
                                                     : TimelineWidget::TrackView::Group::Overlay;
        v.overlayAudio = t.role == Track::Role::OverlayAudio;
        for (const TrackClip &c : t.clips) {
            TimelineWidget::TrackClipView a;
            a.id = c.id;
            const ClipItem *of = c.linkedClipId ? m_timeline->clipById(c.linkedClipId) : nullptr;
            a.label =
                of && of->sourcePath == c.sourcePath ? renderjobs::clipLabel(*of) : overlayLabel(c);
            if (v.video) { // an overlay: no audio to draw, nothing to link
                a.startMs = c.startMs;
                a.trimInMs = c.trimInMs;
                a.trimOutMs = c.trimOutMs;
                a.sourceDurationMs = c.sourceDurationMs;
                a.speed = c.speed;
                a.fadeInMs = c.fadeInMs;
                a.fadeOutMs = c.fadeOutMs;
                a.missing = c.mediaMissing;
                for (const InsetKey &k : c.insetKeys.keys())
                    a.keySourceMs.push_back(k.timeMs);
                a.hasSound = !c.isDrawn() && !c.mediaMissing && audioStreamCount(c.sourcePath) > 0;
                a.moveTargets = moveTargets(t, c.id);
                v.clips.push_back(a);
                continue;
            }
            a.startMs = c.startMs;
            a.trimInMs = c.trimInMs;
            a.trimOutMs = c.trimOutMs;
            a.sourceDurationMs = c.sourceDurationMs;
            a.speed = c.speed;
            a.fadeInMs = c.fadeInMs;
            a.fadeOutMs = c.fadeOutMs;
            a.muted = c.muted;
            a.missing = c.mediaMissing;
            a.drawn = c.isDrawn();
            a.linked = c.linkedClipId != 0;
            if (!c.mediaMissing)
                a.peaks = waveformFor(c.sourcePath, c.stream);
            a.gain = std::pow(10.0, c.gainDb / 20.0);
            a.linkable = !a.linked && m_timeline->linkTargetFor(c) != 0;
            a.moveTargets = moveTargets(t, c.id);
            v.clips.push_back(a);
        }
        tracks.push_back(std::move(v));
    }
    m_timelineWidget->setTracks(tracks);
    m_timelineWidget->setSelectedTrackClip(m_selectedTrackClipId);
    fitTimelineHeight();
}

void MainWindow::fitTimelineHeight()
{
    // Until the user drags the split, the timeline is as tall as its tracks
    // need, but never more than 40 % of the editor; once dragged, their
    // height stays and extra tracks scroll.
    if (m_timelineHeightSet)
        return;
    const int total = m_editorPage->height();
    if (total <= 0)
        return;
    const int want = std::max(m_timelinePane->minimumSizeHint().height(),
                              std::min(m_timelinePane->sizeHint().height(), total * 2 / 5));
    m_editorPage->setSizes({total - want - m_editorPage->handleWidth(), want});
}

void MainWindow::selectTrackClip(int clipId, bool showTab)
{
    if (clipId > 0 && !m_timeline->trackClipById(clipId))
        clipId = -1;
    const bool changed = clipId != m_selectedTrackClipId;
    m_selectedTrackClipId = clipId;
    m_timelineWidget->setSelectedTrackClip(clipId);
    if (showTab && changed && clipId > 0) {
        using Selection = SettingsSidebar::Selection;
        const TrackClip *overlay = selectedOverlayClip();
        m_sidebar->showFor(!overlay             ? Selection::AudioClip
                           : overlay->isDrawn() ? Selection::Overlay
                                                : Selection::PipClip);
    }
    if (clipId > 0 && m_selectedTransition)
        selectTransition(0); // one selection at a time
    if (clipId > 0 && m_selectedClipId > 0) {
        m_selectedClipId = 0;
        refreshClipPanels();
    } else if (changed) {
        refreshAudioPanel();
    }
    if (clipId > 0) {
        // Already in the set (a right-click in a rectangle selection): keep
        // the set and only make this clip the active one.
        if (!m_timelineWidget->selectedTrackClipIds().contains(clipId))
            m_timelineWidget->setSelectedClips({}, {clipId});
    } else {
        m_timelineWidget->setSelectedClips({}, {});
    }
    refreshOverlayPanel();
}

QList<int> MainWindow::audioPanelClipIds(QString *scope) const
{
    // Every audio clip linked to `clipId`, in track order: a video clip's
    // camera mic and external mic, an overlay's sound.
    const auto linkedTo = [this](int clipId) {
        QList<int> ids;
        for (int i = 0; i < editTimeline()->trackCount(); ++i)
            for (const TrackClip &a : editTimeline()->trackAt(i).clips)
                if (a.linkedClipId == clipId)
                    ids.append(a.id);
        return ids;
    };
    int trackId = 0;
    if (m_selectedTrackClipId > 0 && !inClipMode() &&
        editTimeline()->trackClipById(m_selectedTrackClipId, &trackId)) {
        if (editTimeline()->trackById(trackId)->kind == Track::Kind::Video) {
            if (scope)
                *scope = tr("Selected PiP clip");
            return linkedTo(m_selectedTrackClipId);
        }
        if (scope)
            *scope = tr("Selected audio clip");
        return {m_selectedTrackClipId};
    }
    // Else the video clip selected or under the playhead.
    const int clipId = editClipId();
    if (!clipId)
        return {};
    if (scope)
        *scope = tr("This clip");
    return linkedTo(clipId);
}

void MainWindow::refreshAudioPanel()
{
    QString scope;
    QList<AudioClipState> states;
    for (int id : audioPanelClipIds(&scope)) {
        int trackId = 0;
        const TrackClip *a = editTimeline()->trackClipById(id, &trackId);
        const Track *t = a ? editTimeline()->trackById(trackId) : nullptr;
        if (!t)
            continue;
        AudioClipState st;
        st.clipId = id;
        st.trackId = trackId;
        st.kind = t->role == Track::Role::CameraMic     ? QStringLiteral("cameraMic")
                  : t->role == Track::Role::ExternalMic ? QStringLiteral("externalMic")
                                                        : QStringLiteral("clip");
        st.label = QFileInfo(a->sourcePath).fileName();
        st.gainDb = a->gainDb;
        st.muted = a->muted;
        st.fadeInMs = a->fadeInMs;
        st.fadeOutMs = a->fadeOutMs;
        st.spanMs = a->timelineDurationMs();
        st.startMs = a->startMs;
        st.linked = a->linkedClipId != 0;
        st.trackName = t->name;
        st.trackGainDb = t->gainDb;
        st.trackMuted = t->muted;
        st.noise = a->noise;
        states.append(st);
    }
    m_audioPanel->setClips(states, scope);
}

void MainWindow::rebuildModel(const std::function<void()> &change)
{
    m_rebindingModel = true;
    change();
    m_rebindingModel = false;
    if (std::exchange(m_timelineStale, false))
        syncTimeline();
    if (std::exchange(m_tracksStale, false))
        onTracksChanged();
}

void MainWindow::onTracksChanged()
{
    if (m_rebindingModel) {
        m_tracksStale = true;
        return;
    }
    if (m_selectedTrackClipId > 0 && !m_timeline->trackClipById(m_selectedTrackClipId))
        m_selectedTrackClipId = -1;
    refreshTrackRows();
    refreshAudioPanel();
    refreshOverlayPanel();
    pushInsetsToController();
    m_audioPlayer->setMix(renderjobs::mixClips(*m_timeline));
}

void MainWindow::selectAdded(std::optional<int> lastClipId)
{
    if (lastClipId)
        selectTrackClip(*lastClipId);
}

void MainWindow::addTitle(int trackId, qint64 atMs, const QString &presetId)
{
    if (refuseInClipMode(tr("Overlays go on the timeline: go back to it first (Esc)")))
        return;
    if (m_timeline->count() == 0)
        return; // the main track sets the length
    const titlepresets::GaugePreset *gaugePreset = titlepresets::findGauge(presetId);
    const titlepresets::Preset *preset = gaugePreset ? nullptr : titlepresets::find(presetId);
    if (!preset && !gaugePreset) {
        qWarning("[titles] no title preset \"%s\"; adding the plain one", qPrintable(presetId));
        preset = &titlepresets::all().front();
    }
    atMs = std::clamp<qint64>(atMs, 0, m_timeline->totalDurationMs());
    // The track given if it has room there, else the first that has, else a
    // new one.
    const qint64 endMs = atMs + title::kDefaultSpanMs;
    const int given = m_timeline->freeTrackFor(
        atMs, endMs, true, [trackId](const Track &t) { return t.id == trackId; });
    trackId = given
                  ? given
                  : m_timeline->freeTrackFor(atMs, endMs, true, [](const Track &) { return true; });
    if (!trackId)
        trackId = m_timeline->addTrack(Track::Kind::Video);
    const int id =
        gaugePreset
            ? m_timeline->addGaugeClip(trackId, atMs, titlepresets::gaugeStyleFor(*gaugePreset),
                                       title::kDefaultSpanMs, gaugePreset->look)
            : m_timeline->addTitleClip(trackId, atMs, titlepresets::styleFor(*preset),
                                       title::kDefaultSpanMs, preset->look, preset->motion);
    if (!id)
        return;
    selectTrackClip(id);
    m_sidebar->setCurrentIndex(SettingsSidebar::TitleTab);
    m_sidebar->setOpen(true);
}

void MainWindow::pushInsetsToController()
{
    if (m_rebindingModel) {
        m_tracksStale = true;
        return;
    }
    const OutputSettings &out = m_project->output();
    m_controller->setInsets(renderjobs::insetFeed(*m_timeline, out.width, out.height, m_privacy,
                                                  fieldSources(),
                                                  m_controller->layerLender())); // thread-safe
}

renderjobs::Tracks MainWindow::tracks() const
{
    return [telemetry = m_telemetry](const QString &path) { return telemetry->trackWait(path); };
}

QString MainWindow::shownFilePath() const
{
    if (previewing())
        return m_sourcePath;
    const ClipItem *c = m_timeline->clipById(m_clipId);
    return c && !c->flat ? c->sourcePath : QString();
}

void MainWindow::updateReadProgress()
{
    const QString path = shownFilePath();
    if (path.isEmpty() || !m_telemetry->trackPending(path)) {
        m_editToolbar->hideProgress();
        return;
    }
    m_editToolbar->showProgress(tr("Reading motion data from %1…").arg(QFileInfo(path).fileName()),
                                m_telemetry->progressOf(path));
}

renderjobs::FieldSources MainWindow::fieldSources(bool forRender)
{
    renderjobs::FieldSources out;
    out.tracks = tracks();
    const bool clock = renderjobs::anyTitleClock(*m_timeline);
    const bool gps = renderjobs::anyTitleTelemetry(*m_timeline);
    if (!clock && !gps)
        return out;
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        if (c.mediaMissing)
            continue;
        if (clock && !out.recorded.contains(c.sourcePath)) {
            auto it = m_recordedTimes.constFind(c.sourcePath);
            if (it == m_recordedTimes.constEnd()) {
                const camera::MediaInfo *info = mediaInfoFor(c.sourcePath);
                it = m_recordedTimes.insert(c.sourcePath, info ? recordedTime(*info) : QDateTime());
            }
            out.recorded.insert(c.sourcePath, *it);
        }
        if (!gps || c.flat)
            continue;
        if (forRender) {
            if (!out.late)
                out.late = std::make_shared<title::LateReadings>();
            out.late->add(c.sourcePath,
                          [wait = m_telemetry->readingsWait(c.sourcePath)](
                              const title::LateReadings::Progress &progress)
                              -> std::optional<title::LateReadings::Readings> {
                              const auto r = wait(progress);
                              if (!r)
                                  return std::nullopt;
                              return title::LateReadings::Readings{r->gps, r->motion};
                          });
        } else if (!out.gps.contains(c.sourcePath)) {
            const TelemetryCache::Readings r = m_telemetry->readings(c.sourcePath);
            out.gps.insert(c.sourcePath, r.gps);
            out.motion.insert(c.sourcePath, r.motion);
        }
    }
    return out;
}

QString MainWindow::titleClockNote(const TrackClip &c)
{
    if (!c.isDrawn())
        return {};
    const bool gaugeMotion = c.isGauge() && gauge::readsMotion(c.gauge->kind);
    const bool clock = c.isTitle() && title::hasClockFields(c.title->text);
    const bool gps = c.isGauge() ? !gaugeMotion : title::hasGpsFields(c.title->text);
    const bool motion = c.isGauge() ? gaugeMotion : title::hasMotionFields(c.title->text);
    const bool gForce =
        c.isGauge() ? c.gauge->kind == gauge::Kind::GForce : title::hasGForceField(c.title->text);
    if (!clock && !gps && !motion)
        return {};
    const renderjobs::FieldSources sources = fieldSources();
    const title::Clock readings = renderjobs::titleClock(*m_timeline, sources);
    QStringList unknown, noGps, partGps, noMotion, noG, noTravel;
    const qint64 endMs = c.startMs + c.timelineDurationMs();
    for (int i = 0; i < m_timeline->count(); ++i) {
        const qint64 from = m_timeline->clipToTimeline(i, 0);
        const qint64 to = from + m_timeline->clipAt(i).timelineDurationMs();
        // Under the title, or the last clip if the title runs past the end.
        const bool last = i == m_timeline->count() - 1 && c.startMs >= to;
        if (!(from < endMs && to > c.startMs) && !last)
            continue;
        const QString &path = m_timeline->clipAt(i).sourcePath;
        if (clock && !sources.recorded.value(path).isValid())
            unknown << QString::number(i + 1);
        // Nothing said of a file still being read: the note is set again
        // when it's in.
        if ((!gps && !motion) || m_telemetry->pending(path))
            continue;
        // A track may cover only part of its clip: looked at where the
        // title is over it, every half second.
        const qint64 a = last ? to - 1 : std::max(from, c.startMs);
        const qint64 b = last ? to : std::min(to, endMs);
        int have = 0, moving = 0, accelerating = 0, travelling = 0, looked = 0;
        for (qint64 t = a; t < b; t += 500, ++looked) {
            have += gps && readings.gpsAt(t).has_value();
            if (motion) {
                const std::optional<MotionTelemetry::Values> m = readings.motionAt(t);
                moving += m.has_value();
                accelerating += m && m->gKnown;
                travelling += m && m->travelKnown;
            }
        }
        if (gps && have == 0)
            noGps << QString::number(i + 1);
        else if (gps && have < looked)
            partGps << QString::number(i + 1);
        if (motion && moving == 0)
            noMotion << QString::number(i + 1);
        else if (gForce && accelerating == 0)
            noG << QString::number(i + 1);
        else if (gForce && travelling == 0)
            noTravel << QString::number(i + 1);
    }
    QStringList notes;
    if (!unknown.isEmpty())
        notes << (unknown.size() == 1
                      ? tr("Clip %1 doesn't say when it was recorded: the time shows --:-- and "
                           "the date nothing while the title is over it.")
                            .arg(unknown.front())
                      : tr("Clips %1 don't say when they were recorded: the time shows --:-- "
                           "and the date nothing while the title is over them.")
                            .arg(QLocale().createSeparatedList(unknown)));
    // A gauge stays empty where a title's fields show "--".
    const bool gauge = c.isGauge();
    if (!noGps.isEmpty())
        notes << (noGps.size() == 1
                      ? (gauge ? tr("Clip %1 has no GPS where the gauge is over it: the gauge "
                                    "stays empty there.")
                               : tr("Clip %1 has no GPS where the title is over it: speed, "
                                    "altitude and heading show -- there."))
                            .arg(noGps.front())
                      : (gauge ? tr("Clips %1 have no GPS where the gauge is over them: the "
                                    "gauge stays empty there.")
                               : tr("Clips %1 have no GPS where the title is over them: speed, "
                                    "altitude and heading show -- there."))
                            .arg(QLocale().createSeparatedList(noGps)));
    if (!partGps.isEmpty())
        notes << (partGps.size() == 1
                      ? (gauge ? tr("Clip %1 has GPS for only part of the time the gauge is "
                                    "over it: elsewhere the gauge stays empty.")
                               : tr("Clip %1 has GPS for only part of the time the title is "
                                    "over it: elsewhere speed, altitude and heading show --."))
                            .arg(partGps.front())
                      : (gauge ? tr("Clips %1 have GPS for only part of the time the gauge is "
                                    "over them: elsewhere the gauge stays empty.")
                               : tr("Clips %1 have GPS for only part of the time the title is "
                                    "over them: elsewhere speed, altitude and heading show --."))
                            .arg(QLocale().createSeparatedList(partGps)));
    if (!noMotion.isEmpty())
        notes << (noMotion.size() == 1
                      ? (gauge ? tr("Clip %1 has no motion data where the gauge is over it: "
                                    "the gauge stays empty there.")
                               : tr("Clip %1 has no motion data where the title is over it: "
                                    "lean and G-force show -- there."))
                            .arg(noMotion.front())
                      : (gauge ? tr("Clips %1 have no motion data where the gauge is over "
                                    "them: the gauge stays empty there.")
                               : tr("Clips %1 have no motion data where the title is over "
                                    "them: lean and G-force show -- there."))
                            .arg(QLocale().createSeparatedList(noMotion)));
    if (!noG.isEmpty())
        notes << (noG.size() == 1
                      ? (gauge ? tr("Clip %1 records how the camera turned but no G-force "
                                    "(a timelapse): the G circle stays empty there.")
                               : tr("Clip %1 records how the camera turned but no G-force "
                                    "(a timelapse): the G-force shows -- there."))
                            .arg(noG.front())
                      : (gauge ? tr("Clips %1 record how the camera turned but no G-force "
                                    "(timelapses): the G circle stays empty there.")
                               : tr("Clips %1 record how the camera turned but no G-force "
                                    "(timelapses): the G-force shows -- there."))
                            .arg(QLocale().createSeparatedList(noG)));
    if (!noTravel.isEmpty())
        notes << (noTravel.size() == 1
                      ? (gauge ? tr("Clip %1 hardly turns, so which way it travels isn't "
                                    "known: the G circle stays empty there.")
                               : tr("Clip %1 hardly turns, so which way it travels isn't "
                                    "known: the G-force shows -- there."))
                            .arg(noTravel.front())
                      : (gauge ? tr("Clips %1 hardly turn, so which way they travel isn't "
                                    "known: the G circle stays empty there.")
                               : tr("Clips %1 hardly turn, so which way they travel isn't "
                                    "known: the G-force shows -- there."))
                            .arg(QLocale().createSeparatedList(noTravel)));
    return notes.join(QLatin1Char(' '));
}

const TrackClip *MainWindow::selectedOverlayClip(int *trackId) const
{
    if (inClipMode())
        return nullptr; // the timeline's, not shown
    int tid = 0;
    const TrackClip *c = m_selectedTrackClipId > 0
                             ? m_timeline->trackClipById(m_selectedTrackClipId, &tid)
                             : nullptr;
    if (!c || m_timeline->trackById(tid)->kind != Track::Kind::Video)
        return nullptr;
    if (trackId)
        *trackId = tid;
    return c;
}

void MainWindow::refreshOverlayPanel()
{
    int trackId = 0;
    const TrackClip *c = selectedOverlayClip(&trackId);
    if (!c) {
        m_overlayPanel->setNoClip();
        m_overlayAnimationPanel->setNoClip();
        m_titleTextPanel->setNoTitle(QString());
        m_titleLookPanel->setNoTitle(QString());
        m_titleAnimationPanel->setNoClip();
        m_titlePlacementPanel->setNoClip();
        return;
    }
    // A title shows on the Overlay tab, an overlay video on the Picture in picture tab;
    // the other says where to look.
    OverlayPanel *panel = c->isDrawn() ? m_titlePlacementPanel : m_overlayPanel;
    m_sidebar->showGaugeSections(c->isGauge());
    if (c->isDrawn()) {
        const QString scope = c->isGauge() ? tr("Selected gauge") : tr("Selected title");
        m_titleAnimationPanel->setScope(scope);
        m_titlePlacementPanel->setScope(scope);
    }
    if (c->isTitle()) {
        m_titleTextPanel->setTitle(*c->title, titleClockNote(*c));
        m_titleLookPanel->setTitle(*c->title);
        m_titleAnimationPanel->setMotion(c->motion);
        const QString hint = tr("A title is selected: its settings are in the Overlay tab.");
        m_overlayPanel->setNoClip(hint);
        m_overlayAnimationPanel->setNoClip(hint);
    } else if (c->isGauge()) {
        m_sidebar->gauge()->setGauge(*c->gauge, titleClockNote(*c));
        m_titleAnimationPanel->setMotion(c->motion, false);
        const QString hint = tr("A gauge is selected: its settings are in the Overlay tab.");
        m_overlayPanel->setNoClip(hint);
        m_overlayAnimationPanel->setNoClip(hint);
    } else {
        m_overlayAnimationPanel->setMotion(c->motion);
        const QString hint = tr("A picture in picture is selected: its settings are in the "
                                "Picture in picture tab.");
        m_titleTextPanel->setNoTitle(hint);
        m_titleLookPanel->setNoTitle(hint);
        m_titleAnimationPanel->setNoClip(hint);
        m_titlePlacementPanel->setNoClip(hint);
    }
    OverlayPanel::State st;
    st.label = overlayLabel(*c);
    st.gauge = c->isGauge();
    st.trackName = m_timeline->trackById(trackId)->name;
    // The layer: the overlay tracks in order, the first in front.
    QStringList overlays;
    for (int i = 0; i < m_timeline->trackCount(); ++i) {
        const Track &t = m_timeline->trackAt(i);
        if (t.kind != Track::Kind::Video)
            continue;
        overlays << t.name;
        if (t.id == trackId)
            st.layer = int(overlays.size());
    }
    st.layerCount = int(overlays.size());
    if (st.layer > 1)
        st.behind = overlays[st.layer - 2];
    if (st.layer > 0 && st.layer < st.layerCount)
        st.inFrontOf = overlays[st.layer];
    st.playheadInClip = m_lastTimelineMs >= c->startMs && m_lastTimelineMs < c->endMs();
    const qint64 src = c->sourceAtLocalMs(
        std::clamp<qint64>(m_lastTimelineMs - c->startMs, 0, c->timelineDurationMs()));
    st.look = c->lookAt(src);
    st.frame = c->frame;
    st.fadeInMs = c->fadeInMs;
    st.fadeOutMs = c->fadeOutMs;
    st.spanMs = c->timelineDurationMs();
    st.maxSpanMs = std::llround((c->sourceDurationMs - c->trimInMs) / c->speed);
    st.startMs = c->startMs;
    st.keyCount = c->insetKeys.count();
    for (const InsetKey &k : c->insetKeys.keys())
        st.keyAtPlayhead |=
            st.playheadInClip && std::llabs(k.timeMs - src) <= Timeline::kInsetKeyDeleteSnapMs;
    const int seg = st.playheadInClip ? keytrack::segmentAt(c->insetKeys.keys(), src,
                                                            Timeline::kInsetKeyDeleteSnapMs)
                                      : -1;
    st.easeAvailable = seg >= 0;
    if (seg >= 0)
        st.ease = c->insetKeys.keys()[seg].ease;
    if (const QVector<qint64> keys = m_timelineWidget->selectedKeys();
        keys.size() > 1 && m_timelineWidget->keySelectionTrackClipId() == c->id) {
        const keytrack::EaseOfKeys of = keytrack::easeOf(c->insetKeys.keys(), keys);
        st.easeAvailable = of.moves;
        st.ease = of.ease;
    }
    panel->setState(st);
}

void MainWindow::moveSelectedOverlayLayer(int step)
{
    // Past the neighbouring overlay track (with its audio track): moveTrack
    // puts it before that track going up, after it going down.
    int trackId = 0;
    if (!selectedOverlayClip(&trackId))
        return;
    int prev = -1, next = -1, at = -1;
    for (int i = 0; i < m_timeline->trackCount(); ++i) {
        if (m_timeline->trackAt(i).kind != Track::Kind::Video)
            continue;
        if (m_timeline->trackAt(i).id == trackId)
            at = i;
        else if (at < 0)
            prev = i;
        else if (next < 0)
            next = i;
    }
    const int to = step < 0 ? prev : next;
    if (to >= 0)
        m_timeline->moveTrack(trackId, to);
}

void MainWindow::setOverlayKeyAtPlayhead()
{
    const TrackClip *c = selectedOverlayClip();
    if (!c)
        return;
    if (m_lastTimelineMs < c->startMs || m_lastTimelineMs >= c->endMs()) {
        m_editToolbar->showNotice(tr("Move the playhead into the overlay clip to set a key"),
                                  false);
        return;
    }
    const qint64 src = c->sourceAtLocalMs(m_lastTimelineMs - c->startMs);
    m_timeline->upsertTrackClipInsetKey(c->id, src, c->lookAt(src));
}

void MainWindow::deleteOverlayKeyAtPlayhead()
{
    if (const TrackClip *c = selectedOverlayClip())
        m_timeline->removeTrackClipInsetKeyNear(c->id,
                                                c->sourceAtLocalMs(m_lastTimelineMs - c->startMs));
}

void MainWindow::clearOverlayKeys()
{
    if (const TrackClip *c = selectedOverlayClip())
        m_timeline->clearTrackClipInsetKeys(
            c->id, c->sourceAtLocalMs(std::clamp<qint64>(m_lastTimelineMs - c->startMs, 0,
                                                         c->timelineDurationMs())));
}

void MainWindow::applyInsetLook(int clipId, const inset::Look &look)
{
    const TrackClip *c = m_timeline->trackClipById(clipId);
    if (!c)
        return;
    if (c->insetKeys.isEmpty()) {
        m_timeline->setTrackClipInset(clipId, look, c->frame);
        return;
    }
    // Keyed: the edit becomes a key at the playhead, which has to be over it.
    if (m_lastTimelineMs < c->startMs || m_lastTimelineMs >= c->endMs()) {
        m_editToolbar->showNotice(tr("Move the playhead into the overlay clip to set a key"),
                                  false);
        refreshOverlayPanel(); // put the fields back
        pushInsetsToController();
        return;
    }
    m_timeline->upsertTrackClipInsetKey(clipId, c->sourceAtLocalMs(m_lastTimelineMs - c->startMs),
                                        look);
}

void MainWindow::trimAtPlayhead(bool in)
{
    // A selected audio clip takes the trim, cut at the playhead's point
    // in it; the playhead has to be over the clip.
    int trackId = 0;
    if (const TrackClip *a = m_selectedTrackClipId > 0 && !inClipMode()
                                 ? m_timeline->trackClipById(m_selectedTrackClipId, &trackId)
                                 : nullptr) {
        if (m_lastTimelineMs <= a->startMs || m_lastTimelineMs >= a->endMs()) {
            m_editToolbar->showNotice(tr("Move the playhead into the selected clip to trim it"),
                                      false);
            return;
        }
        const qint64 src = a->sourceAtLocalMs(m_lastTimelineMs - a->startMs);
        if (in)
            m_timeline->setTrackClipTrimIn(a->id, src);
        else
            m_timeline->setTrackClipTrimOut(a->id, src);
        return;
    }
    // A selected video clip only if the playhead is over it (the playhead's
    // source time, playheadSourceMs(), is playheadClipId()'s).
    if (!playheadClipId()) {
        refuseInClipMode(tr("Only a clip is trimmed: select one, or start one with I"));
        return;
    }
    if (editClipId() != playheadClipId()) {
        m_editToolbar->showNotice(tr("Move the playhead into the selected clip to trim it"), false);
        return;
    }
    if (in)
        editTimeline()->setClipTrimIn(playheadClipId(), playheadSourceMs());
    else
        editTimeline()->setClipTrimOut(playheadClipId(), playheadSourceMs());
}

void MainWindow::addMarkAtPlayhead()
{
    // In a Media tab file previewed, on the file (an audio file takes none).
    if (previewing() && !clipSelected())
        m_project->mediaPool()->addMark(m_sourcePath, m_sourcePositionMs, m_sourceMarks);
    else if (const ClipItem *c = playheadClip())
        editTimeline()->addClipMark(c->id, playheadSourceMs(), cameraMarks(*c));
}

void MainWindow::deleteMarkAtPlayhead()
{
    if (previewing() && !clipSelected())
        m_project->mediaPool()->removeMarkNear(m_sourcePath, m_sourcePositionMs, m_sourceMarks);
    else if (const ClipItem *c = playheadClip())
        editTimeline()->removeClipMarkNear(c->id, playheadSourceMs(), cameraMarks(*c));
}

QList<qint64> MainWindow::cameraMarks(const ClipItem &c) const
{
    return c.flat ? QList<qint64>() : m_clipFacts->highlights(c.sourcePath);
}

void MainWindow::addKey(const QString &group, const QString &what, const QList<QKeySequence> &keys,
                        const std::function<void()> &fn, const QString &keysLabel)
{
    for (const QKeySequence &seq : keys) {
        // The main window's keys (Qt::WindowShortcut, the default), also with
        // the focus in the viewport: an embedded window, whose top-level
        // widget is this one. Not application-wide, or they would fire in a
        // non-modal window of the app that has the focus (Space would play,
        // Esc wouldn't reach the dialog).
        auto *sc = new QShortcut(seq, this);
        sc->setAutoRepeat(true);
        connect(sc, &QShortcut::activated, this, fn);
        m_editorShortcuts.push_back(sc);
    }
    m_keyHelp.append({group, what, keys, keysLabel});
}

void MainWindow::setupViewMenu()
{
    // View: what's seen while editing. The preview's stitch size
    // is part of the project's stitch settings (Project::previewStitch) but
    // changes only the preview, never the export.
    QMenu *viewMenu = menuBar()->addMenu(tr("&View"));
    viewMenu->setToolTipsVisible(true);
    const auto setPreview = [this](const std::function<void(stitch::PreviewStitchConfig &)> &edit) {
        stitch::PreviewStitchConfig cfg = m_project->previewStitch();
        edit(cfg);
        m_project->setPreviewStitch(cfg);
    };

    // 2:1 presets only -- equirect is 360x180 and the reprojection shader
    // assumes it. Width is the source of truth; height is always width / 2.
    // Above 3840, check real time for the clip's mode (tools/playback_bench).
    QMenu *sizeMenu = viewMenu->addMenu(tr("Preview &size"));
    sizeMenu->setObjectName(QStringLiteral("previewSizeMenu"));
    sizeMenu->setToolTipsVisible(true);
    const QString sizeTip =
        tr("Almost never matters: the viewport normally draws straight from the two lens "
           "pictures at full detail. Only when the graphics card or driver can't do that is a "
           "flat 360° preview stitched first, and this sets its size. Auto uses the clip's "
           "full detail, as much as plays smoothly at its frame rate.");
    m_previewSize = new QActionGroup(this);
    for (const int w : {0, 1920, 2560, 3072, 3840, 5120, 5760, 7680}) {
        QAction *a = sizeMenu->addAction(w == 0 ? tr("&Auto (match source)")
                                                : QStringLiteral("%1 x %2").arg(w).arg(w / 2));
        a->setObjectName(QStringLiteral("previewSize%1Action").arg(w));
        a->setData(w);
        a->setCheckable(true);
        a->setToolTip(sizeTip);
        m_previewSize->addAction(a);
        if (w == 0)
            sizeMenu->addSeparator();
    }
    connect(m_previewSize, &QActionGroup::triggered, this, [setPreview](QAction *a) {
        setPreview([a](stitch::PreviewStitchConfig &c) {
            c.width = a->data().toInt(); // 0 = Auto
            c.height = c.width / 2;
        });
    });
    m_editorActions += sizeMenu->menuAction();
    updatePreviewMenu(m_project->previewStitch());

    // Play from the camera's low-res preview files (.lrv, .prx, .LRF) where
    // the full files are too slow for this machine. Per user, not in the
    // project: it changes only what's seen while editing.
    QMenu *proxyMenu = viewMenu->addMenu(tr("Play from &preview files"));
    proxyMenu->setObjectName(QStringLiteral("proxyMenu"));
    proxyMenu->setToolTipsVisible(true);
    const QString proxyTip =
        tr("Play the clips from the low-resolution preview files the camera writes beside them, "
           "for a computer that can't play the full files smoothly. The picture is softer; "
           "the export and screenshots always use the full files.");
    m_proxyGroup = new QActionGroup(this);
    m_playFromProxies =
        appSettings().value(QStringLiteral("player/proxies")) == QStringLiteral("always");
    for (const bool always : {false, true}) {
        QAction *a = proxyMenu->addAction(always ? tr("&Always") : tr("&Never"));
        a->setObjectName(always ? QStringLiteral("proxyAlwaysAction")
                                : QStringLiteral("proxyNeverAction"));
        a->setData(always);
        a->setCheckable(true);
        a->setChecked(always == m_playFromProxies);
        a->setToolTip(proxyTip);
        m_proxyGroup->addAction(a);
    }
    connect(m_proxyGroup, &QActionGroup::triggered, this,
            [this](QAction *a) { setPlayFromProxies(a->data().toBool()); });
    m_editorActions += proxyMenu->menuAction();

    // What a viewport drag does, per user (QSettings viewport/dragGrab):
    // orbit turns the camera by the pixels dragged; grab keeps the sphere
    // point under the press under the cursor.
    QMenu *dragMenu = viewMenu->addMenu(tr("&Viewport drag"));
    dragMenu->setObjectName(QStringLiteral("viewportDragMenu"));
    dragMenu->setToolTipsVisible(true);
    const QString dragTip =
        tr("Orbit turns the view like a camera on a tripod -- yaw and pitch by the pixels "
           "dragged. Grab pulls the picture around: the point under the cursor when the drag "
           "starts stays under it. An input style only -- the picture's keyframes and the "
           "export don't change.");
    auto *dragGroup = new QActionGroup(this);
    const bool grabDrag = appSettings().value(QStringLiteral("viewport/dragGrab"), false).toBool();
    for (const bool grab : {false, true}) {
        QAction *a = dragMenu->addAction(grab ? tr("&Grab the picture") : tr("&Orbit the camera"));
        a->setObjectName(grab ? QStringLiteral("dragGrabAction")
                              : QStringLiteral("dragOrbitAction"));
        a->setData(grab);
        a->setCheckable(true);
        a->setChecked(grab == grabDrag);
        a->setToolTip(dragTip);
        dragGroup->addAction(a);
    }
    m_viewport->SetDragMode(grabDrag ? EquirectViewportWindow::DragMode::Grab
                                     : EquirectViewportWindow::DragMode::Orbit);
    connect(dragGroup, &QActionGroup::triggered, this, [this](QAction *a) {
        const bool grab = a->data().toBool();
        m_viewport->SetDragMode(grab ? EquirectViewportWindow::DragMode::Grab
                                     : EquirectViewportWindow::DragMode::Orbit);
        appSettings().setValue(QStringLiteral("viewport/dragGrab"), grab);
    });

    // Composition guides over the reframed picture, per user like the theme
    // and the preview files: they change only what's seen while editing,
    // never the export.
    auto *guideMenu = new StayOpenMenu(this);
    guideMenu->setTitle(tr("Composition &guides"));
    viewMenu->addMenu(guideMenu);
    guideMenu->setObjectName(QStringLiteral("compositionGuidesMenu"));
    const auto readGuides = [this] {
        QSettings s = appSettings();
        EquirectViewportWindow::GuideStyle g;
        const EquirectViewportWindow::GuideStyle defaults;
        const QColor defaultColor = QColor::fromRgbF(defaults.color[0], defaults.color[1],
                                                     defaults.color[2], defaults.color[3]);
        g.mask = s.value(QStringLiteral("view/guides"), 0).toUInt();
        g.flipH = s.value(QStringLiteral("view/guideFlipH"), false).toBool();
        g.flipV = s.value(QStringLiteral("view/guideFlipV"), false).toBool();
        const QColor c = s.value(QStringLiteral("view/guideColor"), defaultColor).value<QColor>();
        g.color[0] = c.redF();
        g.color[1] = c.greenF();
        g.color[2] = c.blueF();
        g.color[3] = c.alphaF();
        m_viewport->SetGuides(g);
        return g;
    };
    const EquirectViewportWindow::GuideStyle guides0 = readGuides();
    const auto saveGuides = [this](const EquirectViewportWindow::GuideStyle &g) {
        QSettings s = appSettings();
        s.setValue(QStringLiteral("view/guides"), g.mask);
        s.setValue(QStringLiteral("view/guideFlipH"), g.flipH);
        s.setValue(QStringLiteral("view/guideFlipV"), g.flipV);
        s.setValue(QStringLiteral("view/guideColor"),
                   QColor::fromRgbF(g.color[0], g.color[1], g.color[2], g.color[3]));
        m_viewport->SetGuides(g);
    };
    struct GuideToggle {
        const char *action;
        guide::Type type;
        const char *label;
    };
    static const GuideToggle kGuideToggles[] = {
        {"guideThirdsAction", guide::Thirds, QT_TR_NOOP("Rule of thirds")},
        {"guideHarmoniousTrianglesAction", guide::HarmoniousTriangles,
         QT_TR_NOOP("Harmonious triangles")},
        {"guideGoldenSectionsAction", guide::GoldenSections, QT_TR_NOOP("Golden sections")},
        {"guideGoldenSpiralAction", guide::GoldenSpiral, QT_TR_NOOP("Golden spiral")},
        {"guideGoldenSpiralSectionsAction", guide::GoldenSpiralSections,
         QT_TR_NOOP("Golden spiral sections")},
        {"guideGoldenTrianglesAction", guide::GoldenTriangles, QT_TR_NOOP("Golden triangles")},
    };
    for (const GuideToggle &t : kGuideToggles) {
        QAction *a = guideMenu->addAction(tr(t.label));
        a->setObjectName(QString::fromLatin1(t.action));
        a->setCheckable(true);
        a->setChecked((guides0.mask & t.type) != 0);
        const uint32_t bit = t.type;
        connect(a, &QAction::toggled, this, [this, saveGuides, bit](bool on) {
            EquirectViewportWindow::GuideStyle g = m_viewport->Guides();
            g.mask = on ? (g.mask | bit) : (g.mask & ~bit);
            saveGuides(g);
        });
    }
    guideMenu->addSeparator();
    QAction *flipHAction = guideMenu->addAction(tr("Flip &horizontally"));
    flipHAction->setObjectName(QStringLiteral("guideFlipHAction"));
    flipHAction->setCheckable(true);
    flipHAction->setChecked(guides0.flipH);
    connect(flipHAction, &QAction::toggled, this, [this, saveGuides](bool on) {
        EquirectViewportWindow::GuideStyle g = m_viewport->Guides();
        g.flipH = on;
        saveGuides(g);
    });
    QAction *flipVAction = guideMenu->addAction(tr("Flip &vertically"));
    flipVAction->setObjectName(QStringLiteral("guideFlipVAction"));
    flipVAction->setCheckable(true);
    flipVAction->setChecked(guides0.flipV);
    connect(flipVAction, &QAction::toggled, this, [this, saveGuides](bool on) {
        EquirectViewportWindow::GuideStyle g = m_viewport->Guides();
        g.flipV = on;
        saveGuides(g);
    });
    QAction *colourAction = guideMenu->addAction(tr("&Colour…"));
    colourAction->setObjectName(QStringLiteral("guideColourAction"));
    connect(colourAction, &QAction::triggered, this, [this, saveGuides] {
        EquirectViewportWindow::GuideStyle g = m_viewport->Guides();
        const QColor current = QColor::fromRgbF(g.color[0], g.color[1], g.color[2], g.color[3]);
        const QColor picked = QColorDialog::getColor(current, this, tr("Composition guide colour"),
                                                     QColorDialog::ShowAlphaChannel);
        if (!picked.isValid())
            return;
        g.color[0] = picked.redF();
        g.color[1] = picked.greenF();
        g.color[2] = picked.blueF();
        g.color[3] = picked.alphaF();
        saveGuides(g);
    });
    m_editorActions += guideMenu->menuAction();

    // The app's colours, per user (QSettings ui/theme, read in main()).
    // Also on the start screen, unlike the preview's settings.
    viewMenu->addSeparator();
    QMenu *themeMenu = viewMenu->addMenu(tr("&Theme"));
    themeMenu->setObjectName(QStringLiteral("themeMenu"));
    auto *themeGroup = new QActionGroup(this);
    for (const theme::Theme &t : theme::themes()) {
        QAction *a = themeMenu->addAction(t.name);
        a->setObjectName(QStringLiteral("theme_%1_Action").arg(t.id));
        a->setData(t.id);
        a->setCheckable(true);
        a->setChecked(t.id == theme::current().id);
        themeGroup->addAction(a);
    }
    connect(themeGroup, &QActionGroup::triggered, this, [](QAction *a) {
        const QString id = a->data().toString();
        if (id == theme::current().id)
            return;
        theme::apply(*qApp, theme::byId(id));
        appSettings().setValue(QStringLiteral("ui/theme"), id);
    });

    setupGraphicsCardMenu(viewMenu);
}

void MainWindow::setupGraphicsCardMenu(QMenu *viewMenu)
{
    // Per user, like the theme, and on the start screen too. Checked is what
    // the next start takes, which may not be what runs now.
    QMenu *menu = viewMenu->addMenu(tr("&Graphics card"));
    menu->setObjectName(QStringLiteral("graphicsCardMenu"));
    menu->setToolTipsVisible(true);
    const core::GpuChoice &choice = core::gpuChoice();
    const std::optional<core::GpuPreference> saved = gpusetting::saved();
    if (choice.overrideVariable) {
        QAction *note = menu->addAction(
            tr("This run: picked by %1").arg(QString::fromLatin1(choice.overrideVariable)));
        note->setEnabled(false);
        note->setToolTip(tr("The variable picks the graphics card while it's set; the choice "
                            "below applies when orbis-reframe starts without it."));
        menu->addSeparator();
    }
    auto *group = new QActionGroup(menu);
    const core::GpuInfo *automatic = gpusetting::nextStartGpu(nullptr);
    QAction *autoAction = menu->addAction(
        automatic ? tr("&Automatic (%1)").arg(QString::fromStdString(automatic->name))
                  : tr("&Automatic"));
    autoAction->setObjectName(QStringLiteral("gpuAutomaticAction"));
    autoAction->setToolTip(tr("The graphics card that decodes video, the dedicated one when "
                              "two can."));
    autoAction->setData(-1);
    autoAction->setCheckable(true);
    autoAction->setChecked(!saved);
    group->addAction(autoAction);
    menu->addSeparator();
    const int savedAt = saved ? core::findGpu(choice.gpus, *saved) : -1;
    for (int i = 0; i < static_cast<int>(choice.gpus.size()); ++i) {
        const core::GpuInfo &g = choice.gpus[i];
        // A processor standing in for a GPU (llvmpipe) is no choice to offer.
        if (g.kind == core::GpuKind::Processor && i != savedAt)
            continue;
        QAction *a = menu->addAction(QString::fromStdString(core::describeGpu(g)));
        a->setObjectName(QStringLiteral("gpuAction%1").arg(i));
        a->setData(i);
        a->setCheckable(true);
        a->setChecked(i == savedAt);
        group->addAction(a);
    }
    if (saved && savedAt < 0) {
        // Picked before and not here now (unplugged, or another driver):
        // kept until something else is picked.
        QAction *a = menu->addAction(tr("%1 (not found)").arg(QString::fromStdString(saved->name)));
        a->setCheckable(true);
        a->setChecked(true);
        a->setEnabled(false);
        group->addAction(a);
    }
    connect(group, &QActionGroup::triggered, this, &MainWindow::pickGraphicsCard);
}

void MainWindow::pickGraphicsCard(QAction *action)
{
    const core::GpuChoice &choice = core::gpuChoice();
    const int i = action->data().toInt();
    const core::GpuInfo *picked =
        i >= 0 && i < static_cast<int>(choice.gpus.size()) ? &choice.gpus[i] : nullptr;
    gpusetting::save(picked);
    // The menu's "not found" entry has done its job once something is picked.
    for (QAction *a : action->actionGroup()->actions())
        if (!a->isEnabled() && a->isCheckable())
            a->setVisible(false);

    const std::optional<core::GpuPreference> pref =
        picked ? std::optional(core::preferenceFor(*picked)) : std::nullopt;
    const core::GpuInfo *next = gpusetting::nextStartGpu(pref ? &*pref : nullptr);
    const core::GpuInfo *now = choice.best();
    if (!next || (now && next->uuid == now->uuid))
        return; // nothing changes at the next start
    QMessageBox box(QMessageBox::Question, tr("Graphics card"),
                    tr("orbis-reframe changes to %1 when it starts again.")
                        .arg(QString::fromStdString(next->name)),
                    QMessageBox::NoButton, this);
    QPushButton *restart = box.addButton(tr("&Restart now"), QMessageBox::AcceptRole);
    box.addButton(tr("&Later"), QMessageBox::RejectRole);
    box.setDefaultButton(restart);
    box.exec();
    if (box.clickedButton() != restart)
        return;
    // close() asks about unsaved changes; Cancel there keeps the window and
    // the restart waits for the next start.
    m_restartRequested = true;
    if (!close())
        m_restartRequested = false;
}

QStringList MainWindow::restartArguments() const
{
    // The project open in the editor, if it has a file; else the start screen.
    if (m_pages->currentWidget() == m_editorPage && !m_project->filePath().isEmpty())
        return {m_project->filePath()};
    return {};
}

void MainWindow::editProjectSettings()
{
    ProjectSettingsDialog dialog(m_project->output(),
                                 m_timeline->count() > 0 ? m_timeline->clipAt(0).fps : 0.0, this);
    if (dialog.exec() == QDialog::Accepted)
        m_project->setOutput(dialog.output()); // a no-op when nothing changed
}

void MainWindow::setupKeyboardShortcuts()
{
    // The player bar's buttons do what these keys do.
    const auto playPause = [this] {
        QMetaObject::invokeMethod(m_controller, "togglePlay", Qt::QueuedConnection);
    };
    // In a Media tab file previewed, they move in it (stepSource): a file
    // has no cuts, so those go to its start / end.
    const auto frameBack = [this] {
        if (!stepSource(SourceStep::Frame, -1))
            navigateTo(m_timeline->stepFrames(m_lastTimelineMs, -1), true);
    };
    const auto frameForward = [this] {
        if (!stepSource(SourceStep::Frame, 1))
            navigateTo(m_timeline->stepFrames(m_lastTimelineMs, 1), true);
    };
    const auto previousCut = [this] {
        if (!stepSource(SourceStep::Edge, -1))
            navigateTo(m_timeline->adjacentEditPoint(m_lastTimelineMs, -1), false);
    };
    const auto nextCut = [this] {
        if (!stepSource(SourceStep::Edge, 1))
            navigateTo(m_timeline->adjacentEditPoint(m_lastTimelineMs, 1), false);
    };
    const auto toStart = [this] {
        if (!stepSource(SourceStep::Edge, -1))
            navigateTo(0, false);
    };
    const auto toEnd = [this] {
        if (!stepSource(SourceStep::Edge, 1))
            navigateTo(m_timeline->totalDurationMs(), false);
    };
    connect(m_playerBar, &PlayerBar::frameBackClicked, this, frameBack);
    connect(m_playerBar, &PlayerBar::frameForwardClicked, this, frameForward);
    connect(m_playerBar, &PlayerBar::previousCutClicked, this, previousCut);
    connect(m_playerBar, &PlayerBar::nextCutClicked, this, nextCut);
    connect(m_playerBar, &PlayerBar::toStartClicked, this, toStart);
    connect(m_playerBar, &PlayerBar::toEndClicked, this, toEnd);

    const QString play = tr("Playback");
    addKey(play, tr("Play / pause"), {QKeySequence(Qt::Key_Space)}, playPause);
    addKey(play, tr("Previous / next frame (pauses)"), {QKeySequence(Qt::Key_Left)}, frameBack);
    addKey(play, QString(), {QKeySequence(Qt::Key_Right)}, frameForward);
    addKey(play, tr("Back / forward 1 second"), {QKeySequence(Qt::SHIFT | Qt::Key_Left)}, [this] {
        if (!stepSource(SourceStep::Second, -1))
            navigateTo(m_lastTimelineMs - 1000, false);
    });
    addKey(play, QString(), {QKeySequence(Qt::SHIFT | Qt::Key_Right)}, [this] {
        if (!stepSource(SourceStep::Second, 1))
            navigateTo(m_lastTimelineMs + 1000, false);
    });
    addKey(play, tr("Previous / next cut or clip edge"), {QKeySequence(Qt::Key_Up)}, previousCut);
    addKey(play, QString(), {QKeySequence(Qt::Key_Down)}, nextCut);
    // With an overlay clip selected, its keys (as K / Shift+K).
    const auto toKey = [this](int direction) {
        if (stepSource(SourceStep::Key, direction))
            return;
        const TrackClip *o = selectedOverlayClip();
        navigateTo(m_timeline->adjacentKey(m_lastTimelineMs, direction, o ? o->id : 0,
                                           m_viewport->ActivePane()),
                   false);
    };
    addKey(play, tr("Previous / next keyframe: the selected overlay's, else the reframe ones"),
           {QKeySequence(Qt::SHIFT | Qt::Key_Up)}, [toKey] { toKey(-1); });
    addKey(play, QString(), {QKeySequence(Qt::SHIFT | Qt::Key_Down)}, [toKey] { toKey(1); });
    const auto toMark = [this](int direction) {
        if (stepSource(SourceStep::Mark, direction)) // the file's camera marks
            return;
        navigateTo(m_timeline->adjacentMark(
                       m_lastTimelineMs, direction,
                       [this](const QString &path) { return m_clipFacts->highlights(path); }),
                   false);
    };
    addKey(play, tr("Previous / next highlight mark"), {QKeySequence(Qt::CTRL | Qt::Key_Up)},
           [toMark] { toMark(-1); });
    addKey(play, QString(), {QKeySequence(Qt::CTRL | Qt::Key_Down)}, [toMark] { toMark(1); });
    addKey(play, tr("Start / end of the timeline"), {QKeySequence(Qt::Key_Home)}, toStart);
    addKey(play, QString(), {QKeySequence(Qt::Key_End)}, toEnd);
    // J / L: the player bar's speed (K is "set keyframe", so Space stops).
    addKey(play, tr("Slower / faster playback (L also starts it); the sound plays at 1× only"),
           {QKeySequence(Qt::Key_J)}, [this] { m_playerBar->stepSpeed(-1); });
    addKey(play, QString(), {QKeySequence(Qt::Key_L)}, [this, playPause] {
        if (m_playing)
            m_playerBar->stepSpeed(1);
        else
            playPause();
    });
    addKey(play, tr("Type a time to jump to"), {QKeySequence(Qt::CTRL | Qt::Key_G)}, [this] {
        if (m_fullScreen)
            showPlayerBarForAWhile();
        m_playerBar->editTime();
    });
    addKey(play, tr("Full screen on / off (also a double-click on the picture; Esc leaves)"),
           {QKeySequence(Qt::Key_F11)}, [this] { setFullScreenView(!m_fullScreen); });
    // The Media list's own Space (MediaPoolList), in the list.
    m_keyHelp.append({play,
                      tr("In the Media tab: play the selected file in the viewport, not on the "
                         "timeline (again: pause; Esc goes back to the timeline)"),
                      {QKeySequence(Qt::Key_Space)},
                      QString()});
    // The window-level screenshot action (no menu holds it) in the list.
    m_keyHelp.append({play, tr("Save a screenshot of the frame at the playhead"),
                      m_screenshotAction->shortcuts(), QString()});

    const QString edit = tr("Editing");
    addKey(edit, tr("Set the trim in / out point at the playhead"),
           {QKeySequence(Qt::Key_BracketLeft)}, [this] { trimAtPlayhead(true); });
    addKey(edit, QString(), {QKeySequence(Qt::Key_BracketRight)},
           [this] { trimAtPlayhead(false); });
    addKey(edit,
           tr("The same on the timeline; in a 360° video previewed from the Media tab: start a "
              "clip at the playhead / end the selected clip there"),
           {QKeySequence(Qt::Key_I)}, [this] { inOutAtPlayhead(true); });
    addKey(edit, QString(), {QKeySequence(Qt::Key_O)}, [this] { inOutAtPlayhead(false); });
    addKey(edit,
           tr("Restore: give the selected audio / overlay clip, else the video clip, its "
              "full length"),
           {QKeySequence(Qt::Key_R)}, [this] { clearTrim(); });
    addKey(edit,
           tr("Split the selected audio / overlay clip, else the video clip, at the playhead"),
           {QKeySequence(Qt::Key_S)}, [this] { splitAtPlayhead(); });
    addKey(edit,
           tr("Delete the keyframes selected on the timeline, else the selected clip or "
              "transition, else the reframe keyframe at the playhead"),
           {QKeySequence(Qt::Key_Delete), QKeySequence(Qt::Key_Backspace)},
           [this] { deleteAtPlayhead(); });
    addKey(edit, tr("Move the selected clips' files to the trash, after asking"),
           {QKeySequence(Qt::SHIFT | Qt::Key_Delete)},
           [this] { removeSelectedTimelineMedia(true); });
    addKey(edit, tr("Delete the selected clips' files permanently, after asking"),
           {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Delete)},
           [this] { removeSelectedTimelineMedia(false); });
    // The timeline's own key, listed here: it works only with the timeline's
    // focus, so it is no window shortcut.
    m_keyHelp.append({edit,
                      tr("In the timeline: select every clip on the video, overlay and audio "
                         "tracks"),
                      {QKeySequence(Qt::CTRL | Qt::Key_A)},
                      QString()});
    addKey(edit,
           tr("Clear the selection (or stop picking an export range, cancel drawing a Track "
              "subject / Blur a plate box, "
              "leave full screen, or go back from a clip to its video, and from a Media tab "
              "file to the timeline)"),
           {QKeySequence(Qt::Key_Escape)}, [this] {
               if (m_timelineWidget->rangeSelectMode()) { // picking an export range
                   m_timelineWidget->setRangeSelectMode(false);
                   return;
               }
               if (m_trackSelecting) {
                   setTrackSelecting(false);
                   return;
               }
               if (m_plateSelecting) {
                   setPlateSelecting(false);
                   return;
               }
               if (m_fullScreen) {
                   setFullScreenView(false);
                   return;
               }
               if (m_clipModeWidget->keySelection().any()) {
                   m_clipModeWidget->clearKeySelection();
                   return;
               }
               if (clipSelected()) { // the video again
                   selectMediaClip(0);
                   return;
               }
               if (previewing()) {
                   leaveSource();
                   return;
               }
               m_timelineWidget->clearKeySelection();
               selectTrackClip(-1);
               selectVideoClip(0);
               selectTransition(0);
           });

    // The Edit menu's (setupMenus), in the list.
    m_keyHelp.append({edit, tr("Add a highlight mark at the playhead"),
                      m_addMarkAction->shortcuts(), QString()});
    m_keyHelp.append({edit,
                      tr("Delete the highlight mark at the playhead (one set while recording is "
                         "hidden)"),
                      m_deleteMarkAction->shortcuts(), QString()});

    const QString reframe = tr("Reframe");
    addKey(reframe, tr("Arm / disarm reframe authoring (drags and zooms set keyframes)"),
           {QKeySequence(Qt::Key_A)}, [this] { m_editToolbar->toggleReframeArmed(); });
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    addKey(reframe, tr("Track subject: draw a box around it (again to cancel)"),
           {QKeySequence(Qt::Key_T)}, [this] { setTrackSelecting(!m_trackSelecting); });
#endif
    // With an overlay clip selected, K / Shift+K act on its keys instead (the
    // Overlay panel's Set key / Delete). With a keyframe group (or one of its
    // offset keys) selected, K sets the group's offset keyframe at the
    // playhead from the current view, the group's offset that the viewport
    // shows (a drag or view field change previewed there).
    addKey(reframe,
           tr("Set a keyframe at the playhead: the selected overlay's look, else a "
              "selected keyframe group's offset, else the current view"),
           {QKeySequence(Qt::Key_K)}, [this] {
               if (refuseKeysInPreview())
                   return;
               if (selectedOverlayClip()) {
                   setOverlayKeyAtPlayhead();
                   return;
               }
               if (playheadClipId() && keyGroupOffsetFromView(m_viewport->Pose()))
                   return;
               if (playheadClipId()) {
                   editTimeline()->upsertClipReframeKey(playheadClipId(), playheadSourceMs(),
                                                        m_viewport->Pose(), playingPane());
               } else {
                   m_editToolbar->showNotice(tr("A keyframe goes on a clip: put one on the "
                                                "timeline first"));
               }
           });
    addKey(reframe,
           tr("Delete the keyframe at the playhead: the selected overlay's, else the "
              "reframe one"),
           {QKeySequence(Qt::SHIFT | Qt::Key_K)}, [this] {
               if (refuseKeysInPreview())
                   return;
               if (selectedOverlayClip())
                   deleteOverlayKeyAtPlayhead();
               else if (playheadClipId())
                   editTimeline()->removeClipReframeKeyNear(playheadClipId(), playheadSourceMs(),
                                                            playingPane());
           });
    addKey(reframe,
           tr("Delete all keyframes: the selected overlay's, else the video clip's reframe ones"),
           {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K)}, [this] {
               if (refuseKeysInPreview())
                   return;
               if (selectedOverlayClip())
                   clearOverlayKeys();
               else if (playheadClipId())
                   editTimeline()->clearClipReframe(playheadClipId(), playingPane());
           });
    addKey(reframe, tr("Group the keyframes selected in a clip's keyframe lane"),
           {QKeySequence(Qt::Key_G)}, [this] { groupSelectedKeyframes(); });
    addKey(reframe, tr("Ungroup the selected keyframes' group"),
           {QKeySequence(Qt::SHIFT | Qt::Key_G)}, [this] { ungroupSelectedKeyframes(); });

#ifdef ORBIS_REFRAME_HAVE_PLATE_SCAN
    addKey(tr("Privacy"), tr("Blur a plate: draw a box around it (again to cancel or stop)"),
           {QKeySequence(Qt::Key_B)}, [this] { togglePlateBlur(); });
#endif

    // Timeline zoom (also Ctrl+wheel over the timeline).
    const QString view = tr("Timeline view");
    addKey(view, tr("Zoom in"),
           {QKeySequence(Qt::CTRL | Qt::Key_Equal), QKeySequence(Qt::CTRL | Qt::Key_Plus)},
           [this] { zoomTimeline(1); });
    addKey(view, tr("Zoom out"), {QKeySequence(Qt::CTRL | Qt::Key_Minus)},
           [this] { zoomTimeline(-1); });
    addKey(view, tr("Zoom to fit"), {QKeySequence(Qt::CTRL | Qt::Key_0)},
           [this] { zoomTimeline(0); });

    const QString sidebars = tr("Sidebars");
    addKey(sidebars, tr("Open / close the left sidebar (Media)"),
           {QKeySequence(Qt::CTRL | Qt::Key_B)}, [this] { m_sourcesSidebar->toggle(); });
    addKey(sidebars, tr("Open / close the right sidebar (settings)"),
           {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B)}, [this] { m_sidebar->toggle(); });
    // The right sidebar's tabs, left to right; the one showing closes it.
    constexpr Qt::Key kDigits[] = {Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4, Qt::Key_5,
                                   Qt::Key_6, Qt::Key_7, Qt::Key_8, Qt::Key_9};
    const int tabs = std::min(m_sidebar->count(), 9);
    for (int i = 0; i < tabs; ++i)
        addKey(
            sidebars,
            i == 0 ? tr("Show a settings tab (Video, Colour & effects, Audio, PiP, Overlay, "
                        "Transition, Privacy, Media information); again to close the sidebar")
                   : QString(),
            {QKeySequence(Qt::ALT | kDigits[i])}, [this, i] { m_sidebar->toggleTab(i); },
            i == 0
                ? QKeySequence(Qt::ALT | Qt::Key_1).toString(QKeySequence::NativeText) +
                      QStringLiteral(" … ") +
                      QKeySequence(Qt::ALT | kDigits[tabs - 1]).toString(QKeySequence::NativeText)
                : QString());

    QMenu *helpMenu = menuBar()->addMenu(tr("&Help"));
    QAction *manualAction = helpMenu->addAction(tr("&User manual"), this, [] {
        QDesktopServices::openUrl(userManualUrl(QString::fromUtf8(core::version::string())));
    });
    manualAction->setObjectName(QStringLiteral("userManualAction"));
    QAction *keysAction = helpMenu->addAction(
        tr("&Keyboard shortcuts"), this, [this] { showShortcutHelp(this, m_keyHelp, menuBar()); });
    keysAction->setObjectName(QStringLiteral("shortcutHelpAction"));
    keysAction->setShortcut(QKeySequence(Qt::Key_F1));
    helpMenu->addSeparator();
    QAction *aboutAction = helpMenu->addAction(tr("&About orbis-reframe"), this, [this] {
        showAboutDialog(this, m_viewport,
                        QString::fromStdString(m_audioPlayer->outputDescription()));
    });
    aboutAction->setObjectName(QStringLiteral("aboutAction"));
}

void MainWindow::navigateTo(qint64 timelineMs, bool pause)
{
    if (m_timeline->isEmpty())
        return;
    timelineMs = std::clamp<qint64>(timelineMs, 0, m_timeline->totalDurationMs());
    if (pause && m_playing)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_controller, "seek", Qt::QueuedConnection,
                              Q_ARG(qint64, timelineMs));
    m_lastTimelineMs = timelineMs;
    showPlayhead(timelineMs);
    bindActiveClipAt(timelineMs);
}

void MainWindow::setFullScreenView(bool on)
{
    if (on == m_fullScreen || (on && m_pages->currentWidget() != m_editorPage))
        return;
    m_fullScreen = on;
    if (on)
        m_wasMaximized = isMaximized();
    // Everything but the viewport and the player bar.
    for (QWidget *w : {static_cast<QWidget *>(menuBar()), static_cast<QWidget *>(m_sourcesSidebar),
                       static_cast<QWidget *>(m_sidebar), static_cast<QWidget *>(m_timelinePane)})
        w->setVisible(!on);
    m_playerBar->setFullScreen(on);
    m_playerBar->setVisible(true);
    if (on) {
        showFullScreen();
        m_playerBarHide->start();
    } else {
        m_playerBarHide->stop();
        if (m_wasMaximized)
            showMaximized();
        else
            showNormal();
    }
}

void MainWindow::showPlayerBarForAWhile()
{
    if (!m_fullScreen)
        return;
    m_playerBar->setVisible(true);
    m_playerBarHide->start();
}

void MainWindow::updatePlayerBar()
{
    if (previewing()) { // a Media tab file's times (showSource)
        m_playerBar->setFrameRate(m_sourceFps);
        m_playerBar->setCuts({});
        return;
    }
    const double firstFps = m_timeline->count() > 0 ? m_timeline->clipAt(0).fps : 0.0;
    m_playerBar->setFrameRate(m_project->output().effectiveFps(firstFps));
    QList<qint64> cuts;
    qint64 t = 0;
    for (int i = 0; i + 1 < m_timeline->count(); ++i) {
        t += m_timeline->clipAt(i).timelineDurationMs();
        cuts.push_back(t);
    }
    m_playerBar->setCuts(cuts);
}

void MainWindow::applyPreviewVolume()
{
    // Squared: the slider's middle sounds about half as loud, not barely quieter.
    const double v = m_playerBar->volume() / 100.0;
    m_audioPlayer->setVolume(m_playerBar->isMuted() ? 0.0f : static_cast<float>(v * v));
}

void MainWindow::zoomTimeline(int step)
{
    if (inClipMode())
        m_clipModeWidget->zoom(step);
    else if (step == 0)
        m_timelineWidget->zoomToFit();
    else if (step > 0)
        m_timelineWidget->zoomIn();
    else
        m_timelineWidget->zoomOut();
}

void MainWindow::splitAtPlayhead()
{
    if (refuseInClipMode(tr("A video's clips aren't split: end one with O and start the next "
                            "with I")))
        return;
    if (const TrackClip *a = m_selectedTrackClipId > 0
                                 ? m_timeline->trackClipById(m_selectedTrackClipId)
                                 : nullptr) {
        if (m_lastTimelineMs <= a->startMs || m_lastTimelineMs >= a->endMs()) {
            m_editToolbar->showNotice(tr("Move the playhead into the selected clip to split it"),
                                      false);
            return;
        }
        if (const int right = m_timeline->splitTrackClip(a->id, m_lastTimelineMs))
            selectTrackClip(right);
        else
            m_editToolbar->showNotice(tr("Too close to the clip's edge to split"), false);
        return;
    }
    if (!m_clipId)
        return;
    if (editClipId() != m_clipId) {
        m_editToolbar->showNotice(tr("Move the playhead into the selected clip to split it"),
                                  false);
        return;
    }
    if (!m_timeline->splitClip(m_clipId, m_lastPositionMs))
        m_editToolbar->showNotice(tr("Too close to the clip's edge to split"), false);
}

void MainWindow::selectTimelineClips(const QVector<int> &mainClipIds,
                                     const QVector<int> &trackClipIds)
{
    // One clip can be the active one for the panels; a larger selection is
    // the widget's, and no clip in it owns the panels. The settings tab stays:
    // it is a set being picked, not a clip to set up.
    if (mainClipIds.size() == 1 && trackClipIds.isEmpty()) {
        selectVideoClip(mainClipIds.first(), false);
        return;
    }
    if (trackClipIds.size() == 1 && mainClipIds.isEmpty()) {
        selectTrackClip(trackClipIds.first(), false);
        return;
    }
    m_selectedClipId = 0;
    m_selectedTrackClipId = -1;
    if (m_selectedTransition)
        selectTransition(0);
    refreshClipPanels();
    refreshAudioPanel();
    refreshOverlayPanel();
    // No audio or overlay clip is the active one now, also when a Ctrl+click
    // took the last one out. The clip under the playhead stays the active
    // video clip; the widget draws only the selected set as selected.
    m_timelineWidget->setSelectedTrackClip(-1);
}

void MainWindow::deleteAtPlayhead()
{
    // Keys selected in a clip's key lane go first: never the clip itself.
    if (inClipMode()) {
        if (selectedKeys().clipId)
            deleteSelectedClipKeys();
        else
            m_project->mediaPool()->removeClip(m_mediaClipId); // the clip selected, if one is
        return;
    }
    if (m_timelineWidget->hasKeySelection()) {
        m_timelineWidget->deleteSelectedKeys();
        return;
    }
    if (m_selectedTransition) {
        m_timeline->removeTransition(m_selectedTransition);
        return;
    }
    // A rectangle selection removes every clip in it.
    const QVector<int> mainClipIds = m_timelineWidget->selectedMainClipIds();
    const QVector<int> trackClipIds = m_timelineWidget->selectedTrackClipIds();
    if (mainClipIds.size() + trackClipIds.size() > 1) {
        removeTimelineClips(mainClipIds, trackClipIds);
        return;
    }
    if (m_selectedTrackClipId > 0) {
        m_timeline->removeTrackClip(m_selectedTrackClipId);
        return;
    }
    if (m_selectedClipId > 0) {
        m_timeline->removeClip(m_selectedClipId);
        return;
    }
    if (!refuseKeysInPreview() && playheadClipId())
        editTimeline()->removeClipReframeKeyNear(playheadClipId(), playheadSourceMs(),
                                                 playingPane());
}

void MainWindow::removeTimelineClips(const QVector<int> &mainClipIds,
                                     const QVector<int> &trackClipIds)
{
    if (mainClipIds.contains(m_selectedClipId))
        selectVideoClip(0);
    if (trackClipIds.contains(m_selectedTrackClipId))
        selectTrackClip(-1);
    for (const int id : mainClipIds)
        m_timeline->removeClip(id);
    for (const int id : trackClipIds)
        m_timeline->removeTrackClip(id); // one linked to a removed clip is gone already
}

void MainWindow::clearTrim()
{
    if (const TrackClip *a = m_selectedTrackClipId > 0 && !inClipMode()
                                 ? m_timeline->trackClipById(m_selectedTrackClipId)
                                 : nullptr) {
        const int id = a->id;
        const qint64 full = a->sourceDurationMs;
        m_timeline->setTrackClipTrimIn(id, 0); // the start moves back with it
        m_timeline->setTrackClipTrimOut(id, full);
        return;
    }
    if (const int id = editClipId())
        editTimeline()->clearClipTrim(id);
    else
        refuseInClipMode(tr("Only a clip is trimmed: select one, or start one with I"));
}

void MainWindow::putOverlayAudioOnTrack(int clipId)
{
    if (const int id = addOverlayAudio(clipId))
        selectTrackClip(id);
}

int MainWindow::addOverlayAudio(int clipId)
{
    int trackId = 0;
    const TrackClip *o = m_timeline->trackClipById(clipId, &trackId);
    if (!o || m_timeline->trackById(trackId)->kind != Track::Kind::Video || o->isDrawn() ||
        audioStreamCount(o->sourcePath) < 1)
        return 0;
    return m_timeline->addOverlaySound(clipId);
}

const camera::MediaInfo *MainWindow::mediaInfoFor(const QString &path, QString *error)
{
    auto it = m_mediaInfo.constFind(path);
    if (it == m_mediaInfo.constEnd()) {
        camera::MediaInfo info;
        std::string err;
        if (!camera::ProbeMediaInfo(path.toStdString(), info, err)) {
            if (error)
                *error = QString::fromStdString(err);
            return nullptr;
        }
        it = m_mediaInfo.insert(path, info);
    }
    return &*it;
}

void MainWindow::syncMediaInfoPanel(const ClipItem &c)
{
    // A Media tab file previewed is the one on screen (MainWindowSource.cpp).
    if (previewing())
        showMediaInfo(m_sourcePath, true);
    else
        showMediaInfo(c.sourcePath, false);
}

void MainWindow::showMediaInfo(const QString &path, bool previewed)
{
    QString error;
    // A split recording's files as the project knows them: a part that's
    // gone since is still named.
    QList<RecordingPart> parts;
    if (const MediaItem *item = m_project->mediaPool()->item(path))
        for (const MediaItem::Part &p : item->parts)
            parts.append({p.path, p.startMs, p.durationMs, p.missing});
    if (const camera::MediaInfo *info = mediaInfoFor(path, &error))
        m_mediaInfoPanel->setInfo(*info, previewed, parts);
    else
        m_mediaInfoPanel->setError(path, error, previewed);
}

QList<PlaybackController::Segment> MainWindow::segmentsOf(const ClipItem &c)
{
    // A part of a split recording that's gone plays black; the rest plays.
    return PlaybackController::cutAtGaps(
        {c.sourcePath, c.trimInMs, c.trimOutMs, c.speed, c.id, c.flat, c.fps, c.sourceDurationMs,
         c.sourceStitch.lensGuard, c.sourceStitch.stitchMethod, c.mediaMissing,
         c.sourceStitch.lensCalibration, c.sourceStitch.seamColourBlend, c.sourceStitch.seamFlow},
        c.mediaMissing ? QList<SourceGap>() : c.sourceGaps);
}

void MainWindow::pushTimelineToController()
{
    pushBlur(); // the clips' trims / sources may have changed
    QList<PlaybackController::Segment> segments;
    segments.reserve(m_timeline->count());
    m_captureTimingOn.clear(); // ids don't survive a load / undo
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        segments += segmentsOf(c);
        m_captureTimingOn[c.id] = StabilizerCache::captureTimingOn(c);
    }
    pushInsetsToController(); // flat main clips are drawn as layers
    // Queued lambda (not a slot) so QList<Segment> needs no metatype.
    QMetaObject::invokeMethod(m_controller,
                              [ctrl = m_controller, segments] { ctrl->setTimeline(segments); });
    m_audioPlayer->setTimeline(segments); // GUI-thread resident -- no invokeMethod needed
    ensureStabilizers();                  // the stabilizers by the clips' (new) ids
}

void MainWindow::refreshTimelineWidget()
{
    updateMediaInUse();
    QVector<TimelineWidget::Clip> clips;
    clips.reserve(m_timeline->count());
    bool activeHasKeys = false;
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        TimelineWidget::Clip w;
        w.id = c.id;
        w.label = renderjobs::clipLabel(c);
        w.cutClip = m_project->mediaPool()->clip(c.mediaClipId);
        w.cutClipDiffers = w.cutClip && differsFromMediaClip(c);
        w.trimInMs = c.trimInMs;
        w.trimOutMs = c.trimOutMs;
        w.sourceDurationMs = c.sourceDurationMs;
        w.missing = c.mediaMissing;
        w.flat = c.flat;
        for (const SourceGap &g : c.sourceGaps)
            w.gaps.push_back({g.fromMs, g.toMs, g.file});
        w.speed = c.speed;
        w.effects = c.effects.render().any();
        // A split clip's diamonds are the active pane's keys.
        const ReframeTrack &keys = c.paneTrack(paneOf(c));
        for (const ReframeKey &k : keys.keys()) {
            w.keySourceMs.push_back(k.timeMs);
            w.keyGroup.push_back(k.group);
        }
        for (const int g : keys.groupIds())
            for (const OffsetKey &ok : keys.groupOffsetKeys(g)) {
                w.offsetKeyMs.push_back(ok.timeMs);
                w.offsetKeyGroup.push_back(g);
            }
        // The file's marks unless it's missing (not read then); the clip's
        // own either way.
        const QList<qint64> camera =
            c.flat || c.mediaMissing ? QList<qint64>() : m_clipFacts->highlights(c.sourcePath);
        for (const ClipItem::Mark &m : c.shownMarks(camera))
            w.marks.push_back({m.sourceMs, m.own});
        for (const qint64 t : c.hiddenMarks)
            w.hiddenMarks += camera.contains(t);
        clips.push_back(std::move(w));
        if (c.id == m_clipId && !keys.isEmpty())
            activeHasKeys = true;
    }
    m_timelineWidget->setClips(clips);
    m_timelineWidget->setActiveClip(editClipId());
    refreshTransitions(); // a trim or speed change moves what they play
    refreshTrackRows();
    if (inClipMode()) {
        refreshClipStrip();
    } else {
        m_editToolbar->setHasReframeKeys(activeHasKeys);
        m_reframePanel->setClipUnkeyed(m_timeline->clipById(m_clipId) && !activeHasKeys);
    }
    updatePlayerBar();
    updateExportEnabled();
    updateScreenshotEnabled();
}

void MainWindow::syncTimeline()
{
    pushTimelineToController();
    refreshTimelineWidget();
}

void MainWindow::remapPlayheadAfterEdit()
{
    // A trim / insert / remove / reorder changes the timeline<->source mapping.
    // Rebuild the controller's segments, then re-seek so the frame the user was
    // looking at (this clip's source time m_lastPositionMs) stays under the
    // playhead -- clamped into the clip's new [in, out] if the edit cut past it.
    if (m_rebindingModel) {
        m_timelineStale = true;
        return;
    }
    if (!m_clipId) {
        syncTimeline();
        return;
    }
    const int idx = m_timeline->indexOfId(m_clipId);
    if (idx < 0) { // the clip under the playhead is gone -- let the clamp settle it
        syncTimeline();
        return;
    }
    const ClipItem &c = m_timeline->clipAt(idx);
    const qint64 srcClamped = std::clamp(m_lastPositionMs, c.trimInMs, c.trimOutMs);
    const qint64 newTimelineMs = m_timeline->clipToTimeline(idx, c.localAtSourceMs(srcClamped));

    syncTimeline();

    m_lastPositionMs = srcClamped;
    QMetaObject::invokeMethod(m_controller, "seek", Qt::QueuedConnection,
                              Q_ARG(qint64, newTimelineMs));
    // Where the playhead is from here on, for what goes by it before the seek
    // is reported back: a clip just inserted before it, about to be selected.
    m_lastTimelineMs = newTimelineMs;
}

void MainWindow::undo()
{
    if (!m_project->canUndo())
        return;
    undoRedoKeepingSource([this] {
        rebuildModel([this] { m_project->undo(); });
        afterUndoRedo();
    });
}

void MainWindow::redo()
{
    if (!m_project->canRedo())
        return;
    undoRedoKeepingSource([this] {
        rebuildModel([this] { m_project->redo(); });
        afterUndoRedo();
    });
}

void MainWindow::showPlayhead(qint64 timelineMs)
{
    m_playerBar->setPosition(timelineMs);
    m_timelineWidget->setPlayhead(timelineMs);
}

void MainWindow::afterUndoRedo()
{
    // undo()/redo() replace the whole Timeline (Project::applyDocument), so
    // every ClipItem has a fresh id -- rebind by the timeline position the
    // playhead was already at rather than trying to find the "same" clip id.
    syncTimeline();
    bindActiveClipAt(m_lastTimelineMs);
    showPlayhead(m_lastTimelineMs);
    QMetaObject::invokeMethod(m_controller, "seek", Qt::QueuedConnection,
                              Q_ARG(qint64, m_lastTimelineMs));
}

// "*.insv *.mp4 ...": the files the main track takes, 360 clips and flat
// videos, for a file dialog's filter.
static QString clipFileGlobs()
{
    return media::fileGlobs(media::extensions(MediaItem::Kind::Clip360) +
                            media::extensions(MediaItem::Kind::Video));
}

void MainWindow::addClipToTimeline(int index)
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Add clip to timeline"),
        m_clipPath.isEmpty() ? QDir::homePath() : QFileInfo(m_clipPath).absolutePath(),
        tr("Videos (%1);;All files (*)").arg(clipFileGlobs()));
    if (!path.isEmpty())
        addClipFiles({path}, index);
}

void MainWindow::addClipFiles(const QStringList &paths, int index)
{
    if (index < 0 || index > m_timeline->count())
        index = m_timeline->count();
    QStringList failed;
    QStringList failedPaths; // the videos among them, which a clip report can describe
    QSet<QString> added;     // clips this drop added ...
    QSet<QString> takes;     // ... and those reached through another file of their take
    int lastAdded = 0;
    for (const QString &file : paths) {
        // A 360 clip through the clip probe, a flat video through FFmpeg.
        QString why;
        stitch::ClipProbe probe;
        probe.lens_guards = stitch::LensGuardProfiles::all(); // a flat video's
        const std::optional<MediaItem> m = probeMedia(file, &why, m_clipBackend.probe, &probe);
        if (!m || m->kind == MediaItem::Kind::Audio) {
            failed << tr("%1: %2").arg(QFileInfo(file).fileName(), m ? tr("not a video") : why);
            if (!m)
                failedPaths << file;
            continue;
        }
        // Another file of a take is its clip; dropped together with the
        // clip's own file or another of its files, the clip goes in once. (A
        // file dropped twice still goes in twice.)
        const QString path = m->path;
        if (path != file ? added.contains(path) : takes.contains(path))
            continue;
        added << path;
        if (path != file)
            takes << path;
        // Into the pool as probed (a take's other files with it); the
        // timeline would add it from the clip's facts alone.
        m_project->mediaPool()->add(*m);
        const bool flat = m->kind == MediaItem::Kind::Video;
        const bool wasEmpty = m_timeline->count() == 0;
        if (!flat)
            m_clipFacts->set(path, probe);
        const int id =
            m_timeline->insertClip(index++, path, m->durationMs, m->fps, m->width, m->height,
                                   audioStreamCount(path), flat, probe.lens_guards);
        lastAdded = id;
        // The marks set on the file in the Media tab's preview, and its own
        // stabilization and colour: a copy, the clip's own from now on.
        if (const MediaItem *item = m_project->mediaPool()->item(path)) {
            m_timeline->setClipMarks(id, item->marks, item->hiddenMarks);
            if (!flat && item->settings) {
                m_timeline->setClipStabilization(id, item->settings->stabilization);
                m_timeline->setClipColor(id, item->settings->color);
            }
        }
        if (wasEmpty) {
            m_clipPath = path;
            m_fps = m->fps;
        }
    }
    // The clip just added is selected, as an overlay or audio file is: its
    // settings show, and Delete right after takes it out again, not a clip
    // selected before.
    if (lastAdded > 0)
        selectVideoClip(lastAdded);
    if (failedPaths.size() == 1 && failed.size() == 1)
        warnClipRefused(tr("Could not add clip"), failed.first(), failedPaths.first());
    else if (!failed.isEmpty())
        QMessageBox::warning(this, tr("Could not add clip"), failed.join(QLatin1Char('\n')));
}

void MainWindow::addMediaToTimeline(const QStringList &paths)
{
    QStringList clips, videos, audio;
    for (const QString &path : paths) {
        const MediaItem *m = m_project->mediaPool()->item(path);
        if (!m || m->missing)
            continue;
        switch (m->kind) {
        case MediaItem::Kind::Clip360:
            clips << path;
            break;
        case MediaItem::Kind::Video:
            videos << path;
            break;
        case MediaItem::Kind::Audio:
            audio << path;
            break;
        }
    }
    // Clips first: overlays and audio need a video track to lie over. Flat
    // videos are overlays over a main clip; with none, they become the
    // main clips.
    if (m_timeline->count() == 0 && clips.isEmpty())
        std::swap(clips, videos);
    if (!clips.isEmpty())
        addClipFiles(clips, -1);
    if (!audio.isEmpty() && m_timeline->count() == 0) {
        QMessageBox::information(this, tr("Add to timeline"),
                                 tr("Audio goes under a video: add a clip to the timeline "
                                    "first."));
        return;
    }
    if (!videos.isEmpty())
        selectAdded(m_trackFiles->addVideo(videos, 0, m_lastTimelineMs));
    if (!audio.isEmpty())
        selectAdded(m_trackFiles->addAudio(audio, 0, m_lastTimelineMs));
    // The files went to the timeline, so the keys go there too: Space plays
    // the edit with them in it rather than preview the file just added again.
    // Clicking the timeline does the same.
    m_timelineWidget->setFocus(Qt::OtherFocusReason);
}

void MainWindow::locateMedia(const QString &path)
{
    const MediaImporter::Relinks relinks = m_mediaImport->locate(path);
    if (relinks.isEmpty())
        return;
    relinkMedia(relinks);
    m_mediaImport->showRelinked(relinks);
}

void MainWindow::relinkMedia(const QList<std::pair<QString, MediaItem>> &relinks)
{
    for (const auto &[from, to] : relinks) {
        QSet<QString> keys;
        for (int i = 0; i < m_timeline->count(); ++i)
            if (m_timeline->clipAt(i).sourcePath == from)
                keys.insert(m_timeline->clipAt(i).plateScan);
        for (const MediaClip &c : m_project->mediaPool()->clipsOf(from))
            keys.insert(c.clip.plateScan);
        for (const QString &key : keys)
            m_privacy.scans().carryOver(from, to.path, key);
        m_project->relinkMedia(from, to);
        if (m_clipPath == from)
            m_clipPath = to.path;
        if (m_plateJobSource == from) // a scan going on is the file's, there too
            m_plateJobSource = to.path;
    }
    refreshClipPanels();
    m_measurements->schedule(); // sync / seam for a clip that had no file until now
}

namespace {

// Every file the timeline plays: the main video track's clips, and the
// overlay and audio tracks' clips.
QSet<QString> timelineFiles(const Timeline &timeline)
{
    QSet<QString> used;
    for (int i = 0; i < timeline.count(); ++i)
        used.insert(timeline.clipAt(i).sourcePath);
    for (int i = 0; i < timeline.trackCount(); ++i)
        for (const TrackClip &c : timeline.trackAt(i).clips)
            used.insert(c.sourcePath);
    return used;
}

// What stays on the timeline when these clips leave it: a main clip takes its
// linked audio along, and a track clip its own linked audio. Used to keep the
// file actions from pulling a file out from under a clip that stays.
QSet<QString> timelineFilesWithout(const Timeline &timeline, const QSet<int> &mainClipIds,
                                   const QSet<int> &trackClipIds)
{
    QSet<QString> used;
    for (int i = 0; i < timeline.count(); ++i)
        if (!mainClipIds.contains(timeline.clipAt(i).id))
            used.insert(timeline.clipAt(i).sourcePath);
    for (int i = 0; i < timeline.trackCount(); ++i)
        for (const TrackClip &c : timeline.trackAt(i).clips) {
            if (trackClipIds.contains(c.id))
                continue;
            if (c.linkedClipId &&
                (mainClipIds.contains(c.linkedClipId) || trackClipIds.contains(c.linkedClipId)))
                continue;
            used.insert(c.sourcePath);
        }
    return used;
}

// The videos clips are cut from: they stay, as the timeline's files do.
QSet<QString> clipFiles(const MediaPool &pool)
{
    QSet<QString> used;
    for (const MediaClip &c : pool.clips())
        used.insert(c.clip.sourcePath);
    return used;
}

// Every file of the selected take: the item's own files, its split parts,
// the camera's proxies and the backup sound files. Once each.
QStringList collectTakeFiles(const MediaPool &pool, const QStringList &paths)
{
    QStringList files;
    for (const QString &path : paths) {
        const MediaItem *m = pool.item(path);
        if (!m)
            continue;
        // The camera reader is asked for every item but audio. It names the
        // proxies; a file it can't read has none.
        for (const QString &file : takefiles::takeFiles(*m, [](const QString &path) {
                 return camera::ReadClipMetadata(path.toStdString());
             }))
            if (!files.contains(file))
                files << file;
    }
    return files;
}

// Drop a backup sound file the timeline uses. False when another file is on
// the timeline, or nothing is left: the take stays. `blockedFiles` gets the
// files that keep it there.
bool keepRemovableFiles(QStringList &files, const QSet<QString> &used, QStringList *blockedFiles)
{
    QStringList removable;
    blockedFiles->clear();
    for (const QString &file : files) {
        if (!used.contains(file)) {
            removable << file;
            continue;
        }
        if (media::isBackupAudio(file))
            continue;
        blockedFiles->append(file);
    }
    files = removable;
    return blockedFiles->isEmpty() && !files.isEmpty();
}

// The dialog lists only files that are there now. The deletion list keeps
// the rest: a file that vanished since the selection counts as gone, so its
// item leaves the pool.
QStringList removalShownFiles(const QStringList &files)
{
    QStringList shown;
    for (const QString &file : files)
        if (QFileInfo::exists(file))
            shown << file;
    return shown;
}

QString removalMessage(const QStringList &shown, bool toTrash)
{
    const QString name = shown.size() == 1 ? QFileInfo(shown.first()).fileName() : QString();
    QString text;
    if (toTrash) {
        if (!name.isEmpty())
            text = MainWindow::tr("Move \u201c%1\u201d to the trash?").arg(name);
        else if (shown.isEmpty())
            text = MainWindow::tr("Move the selected files to the trash?");
        else
            text = MainWindow::tr("Move %n files to the trash?", nullptr, int(shown.size()));
    } else {
        if (!name.isEmpty())
            text = MainWindow::tr("Delete \u201c%1\u201d permanently? This can't be undone.")
                       .arg(name);
        else if (shown.isEmpty())
            text = MainWindow::tr("Delete the selected files permanently? This can't be undone.");
        else
            text = MainWindow::tr("Delete %n files permanently? This can't be undone.", nullptr,
                                  int(shown.size()));
    }
    return text;
}

// The custom confirmation dialog: a warning icon, the message, the file list
// and the buttons. The details toggle sits on the left of the button row.
class RemovalDialog : public QDialog {
public:
    RemovalDialog(QWidget *parent, const QString &message, const QStringList &shown, bool toTrash);

private:
    void addFileList(const QStringList &shown);
    void addButtons(bool toTrash);
    QVBoxLayout *m_layout = nullptr;
    QPushButton *m_showDetails = nullptr;
};

RemovalDialog::RemovalDialog(QWidget *parent, const QString &message, const QStringList &shown,
                             bool toTrash)
    : QDialog(parent)
{
    setWindowTitle(toTrash ? MainWindow::tr("Move to trash")
                           : MainWindow::tr("Delete permanently"));
    setSizeGripEnabled(true);
    m_layout = new QVBoxLayout(this);
    m_layout->setSizeConstraint(QLayout::SetDefaultConstraint);

    auto *head = new QHBoxLayout;
    auto *icon = new QLabel(this);
    icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxWarning).pixmap(32, 32));
    icon->setAlignment(Qt::AlignTop);
    head->addWidget(icon);
    auto *label = new QLabel(message, this);
    label->setObjectName(QStringLiteral("mediaRemovalText"));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    head->addWidget(label, 1);
    m_layout->addLayout(head);

    if (toTrash) {
        auto *info = new QLabel(MainWindow::tr("You can put the files back from the trash."), this);
        info->setWordWrap(true);
        m_layout->addWidget(info);
    }

    addFileList(shown);
    addButtons(toTrash);

    // The layout alone wraps the message into a narrow column; give it the
    // room the app's other dialogs have.
    setMinimumWidth(440);
}

void RemovalDialog::addFileList(const QStringList &shown)
{
    if (shown.isEmpty())
        return;
    auto *details = new QTextEdit(this);
    details->setObjectName(QStringLiteral("mediaRemovalDetails"));
    details->setReadOnly(true);
    details->setPlainText(shown.join(QLatin1Char('\n')));
    details->setLineWrapMode(QTextEdit::NoWrap);
    details->setMinimumHeight(120);
    details->setVisible(false);
    m_layout->addWidget(details);

    m_showDetails = new QPushButton(MainWindow::tr("&Show details\u2026"), this);
    m_showDetails->setObjectName(QStringLiteral("mediaRemovalDetailsButton"));
    m_showDetails->setCheckable(true);
    m_showDetails->setAutoDefault(false);
    QObject::connect(m_showDetails, &QPushButton::toggled, this,
                     [details, show = m_showDetails](bool open) {
                         details->setVisible(open);
                         show->setText(open ? MainWindow::tr("&Hide details\u2026")
                                            : MainWindow::tr("&Show details\u2026"));
                     });
}

void RemovalDialog::addButtons(bool toTrash)
{
    auto *buttons = new QDialogButtonBox(this);
    QPushButton *go = buttons->addButton(toTrash ? MainWindow::tr("Move to &trash")
                                                 : MainWindow::tr("&Delete permanently"),
                                         QDialogButtonBox::DestructiveRole);
    QPushButton *cancel = buttons->addButton(QDialogButtonBox::Cancel);
    cancel->setDefault(true);
    cancel->setAutoDefault(true);
    go->setAutoDefault(false);
    QObject::connect(go, &QPushButton::clicked, this, &QDialog::accept);
    QObject::connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    auto *buttonRow = new QHBoxLayout;
    if (m_showDetails)
        buttonRow->addWidget(m_showDetails);
    buttonRow->addStretch(1);
    buttonRow->addWidget(buttons);
    m_layout->addLayout(buttonRow);
}

bool confirmRemoveFiles(QWidget *parent, const QStringList &files, bool toTrash)
{
    const QStringList shown = removalShownFiles(files);
    RemovalDialog dialog(parent, removalMessage(shown, toTrash), shown, toTrash);
    return dialog.exec() == QDialog::Accepted;
}

struct RemovalResult {
    QSet<QString> gone;
    QStringList failed;
};

RemovalResult removeTakeFiles(const QStringList &files, bool toTrash)
{
    RemovalResult result;
    for (const QString &file : files) {
        if (!QFileInfo::exists(file)) {
            result.gone.insert(file); // removed since the panel checked it
            continue;
        }
        QFile f(file);
        if (toTrash ? f.moveToTrash() : f.remove())
            result.gone.insert(file);
        else
            result.failed << MainWindow::tr("%1: %2").arg(QFileInfo(file).fileName(),
                                                          f.errorString());
    }
    return result;
}

// An item whose files all went leaves the pool; one with a file that
// couldn't be removed stays. A backup sound file of its own is an item too.
void removeGonePoolItems(MediaPool &pool, const QStringList &paths, const QStringList &files,
                         const QSet<QString> &gone)
{
    QStringList candidates = paths;
    for (const QString &file : files)
        if (pool.contains(file) && !candidates.contains(file))
            candidates << file;
    QStringList removed;
    for (const QString &path : candidates) {
        const MediaItem *m = pool.item(path);
        if (!m)
            continue;
        const QStringList itemFiles = m->files() + m->partFiles();
        if (std::all_of(itemFiles.begin(), itemFiles.end(),
                        [&gone](const QString &file) { return gone.contains(file); }))
            removed << path;
    }
    if (!removed.isEmpty())
        pool.remove(removed);
}

void warnFailedRemovals(QWidget *parent, const QStringList &failed)
{
    if (failed.isEmpty())
        return;
    QMessageBox::warning(
        parent, MainWindow::tr("Some files were not removed"),
        MainWindow::tr("Could not remove these files:\n\n%1").arg(failed.join(QLatin1Char('\n'))));
}

// The panel keeps the actions disabled for a file on the timeline; a request
// that still names one says which file stays.
void tellFilesOnTimeline(QWidget *parent, const QStringList &files)
{
    QStringList names;
    for (const QString &file : files)
        names << QFileInfo(file).fileName();
    const QString text =
        (files.size() == 1
             ? MainWindow::tr("This file is used on the timeline, or clips are cut from it, and "
                              "was not removed:")
             : MainWindow::tr("These files are used on the timeline, or clips are cut from "
                              "them, and were not removed:")) +
        QStringLiteral("\n\n") + names.join(QLatin1Char('\n'));
    QMessageBox::information(parent, MainWindow::tr("Files in use"), text);
}

} // namespace

void MainWindow::moveMediaToTrash(const QStringList &paths) { removeMediaFromDisk(paths, true); }

void MainWindow::deleteMediaPermanently(const QStringList &paths)
{
    removeMediaFromDisk(paths, false);
}

void MainWindow::removeMediaFromDisk(const QStringList &paths, bool toTrash)
{
    MediaPool *pool = m_project->mediaPool();
    const QSet<QString> used = timelineFiles(*m_timeline) + clipFiles(*pool);
    QStringList files = collectTakeFiles(*pool, paths);
    QStringList blockedFiles;
    if (!keepRemovableFiles(files, used, &blockedFiles)) {
        if (!blockedFiles.isEmpty())
            tellFilesOnTimeline(this, blockedFiles);
        return;
    }
    if (!confirmRemoveFiles(this, files, toTrash))
        return;
    const RemovalResult result = removeTakeFiles(files, toTrash);
    removeGonePoolItems(*pool, paths, files, result.gone);
    if (!result.failed.isEmpty())
        recheckMissingMedia();
    warnFailedRemovals(this, result.failed);
}

void MainWindow::removeTimelineClipsFromDisk(const QVector<int> &mainClipIds,
                                             const QVector<int> &trackClipIds, bool toTrash)
{
    QStringList paths;
    for (const int id : mainClipIds)
        if (const ClipItem *c = m_timeline->clipById(id))
            paths << c->sourcePath;
    for (const int id : trackClipIds)
        if (const TrackClip *c = m_timeline->trackClipById(id); c && !c->isDrawn())
            paths << c->sourcePath;
    paths.removeDuplicates();

    auto noFile = [this] {
        m_editToolbar->showNotice(tr("The selected clips have no file to delete"), false);
    };
    if (paths.isEmpty()) {
        noFile();
        return;
    }
    QStringList missing;
    for (const QString &path : paths)
        if (!QFileInfo::exists(path))
            missing << QFileInfo(path).fileName();
    if (!missing.isEmpty()) {
        m_editToolbar->showNotice(tr("File not found: %1").arg(missing.join(QStringLiteral(", "))),
                                  false);
        return;
    }

    MediaPool *pool = m_project->mediaPool();
    QStringList files = collectTakeFiles(*pool, paths);
    QSet<int> mainSet;
    QSet<int> trackSet;
    for (const int id : mainClipIds)
        mainSet.insert(id);
    for (const int id : trackClipIds)
        trackSet.insert(id);
    const QSet<QString> used =
        timelineFilesWithout(*m_timeline, mainSet, trackSet) + clipFiles(*pool);
    QStringList blocked;
    if (!keepRemovableFiles(files, used, &blocked)) {
        if (!blocked.isEmpty())
            tellFilesOnTimeline(this, blocked);
        else
            noFile();
        return;
    }
    if (!confirmRemoveFiles(this, files, toTrash))
        return;

    removeTimelineClips(mainClipIds, trackClipIds);
    const RemovalResult result = removeTakeFiles(files, toTrash);
    removeGonePoolItems(*pool, paths, files, result.gone);
    if (!result.failed.isEmpty())
        recheckMissingMedia();
    warnFailedRemovals(this, result.failed);
}

void MainWindow::removeSelectedTimelineMedia(bool toTrash)
{
    if (refuseInClipMode(tr("Delete a file from the Media tab or the timeline")))
        return;
    const QVector<int> mainClipIds = m_timelineWidget->selectedMainClipIds();
    const QVector<int> trackClipIds = m_timelineWidget->selectedTrackClipIds();
    if (mainClipIds.isEmpty() && trackClipIds.isEmpty()) {
        m_editToolbar->showNotice(tr("Select a clip to delete its file"), false);
        return;
    }
    // As the clip menu: a title, a gauge or a missing file has nothing to
    // delete, and the shortcut must not take the clips around it either.
    for (const int id : mainClipIds)
        if (const ClipItem *c = m_timeline->clipById(id); c && c->mediaMissing) {
            m_editToolbar->showNotice(tr("The selected clips have no file to delete"), false);
            return;
        }
    for (const int id : trackClipIds)
        if (const TrackClip *c = m_timeline->trackClipById(id);
            c && (c->mediaMissing || c->isDrawn())) {
            m_editToolbar->showNotice(tr("The selected clips have no file to delete"), false);
            return;
        }
    removeTimelineClipsFromDisk(mainClipIds, trackClipIds, toTrash);
}

void MainWindow::recheckMissingMedia()
{
    const Project::MediaRecheck r = m_project->recheckMissingMedia();
    if (r.isEmpty())
        return;
    const QStringList &gone = r.gone, &back = r.back;
    bool mainTrack = false;
    for (int i = 0; i < m_timeline->count() && !mainTrack; ++i) {
        const QString &path = m_timeline->clipAt(i).sourcePath;
        mainTrack = gone.contains(path) || back.contains(path) || r.replaced.contains(path);
    }

    // A file that's back is opened afresh: the source cached for it may have
    // lost its file (a drive unplugged). So is one replaced in place: what
    // was read from it -- a source, the black stand-in for a file that
    // couldn't be read, a thumbnail, a failed measurement -- was of the old
    // file. One that's gone keeps playing from what's open as long as it can.
    const QStringList fresh = back + r.replaced;
    m_controller->reopenSources(fresh);
    m_mediaPanel->forgetFiles(fresh);
    m_waveforms->forget(fresh);
    m_clipFacts->forget(fresh);
    m_telemetry->forget(fresh);
    m_stabilizers.forget(fresh);
    m_measurements->forgetFailures(fresh);
    for (const QString &path : fresh)
        m_audioTrackCounts.remove(path); // a video copied over may have sound now
    for (const QString &path : fresh + gone)
        m_mediaInfo.remove(path); // a split recording's parts on the disk may differ now
    if (mainTrack)
        syncTimeline(); // the ⚠ marks; a clip that's back plays again
    if (!fresh.isEmpty())
        ensureStabilizers(); // the new files' tracks, read again
    onTracksChanged();       // the track rows, overlays and sound skip missing clips
    refreshClipPanels();
    if (!fresh.isEmpty())
        m_measurements->schedule(); // sync / seam for a clip that had no file until now

    const auto names = [](QStringList paths) {
        paths.sort();
        for (QString &p : paths)
            p = QFileInfo(p).fileName();
        return paths.join(QStringLiteral(", "));
    };
    // A take is gone when one of its files is: name that one.
    QStringList goneFiles;
    for (const QString &path : gone) {
        const MediaItem *item = m_project->mediaPool()->item(path);
        const QString f = item ? media::firstMissingFile(*item) : QString();
        goneFiles << (f.isEmpty() ? path : f);
    }
    QStringList notice;
    if (!gone.isEmpty())
        notice << tr("File not found: %1").arg(names(goneFiles));
    if (!back.isEmpty())
        notice << tr("Found again: %1").arg(names(back));
    // A replaced file just plays: nothing to tell (and a file being copied
    // over changes at every check).
    if (!notice.isEmpty())
        m_editToolbar->showNotice(notice.join(QStringLiteral(" · ")), false);
}

void MainWindow::updateMediaInUse() { m_mediaPanel->setInUse(timelineFiles(*m_timeline)); }
