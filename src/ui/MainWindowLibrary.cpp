// MainWindow's project library and open/close flow: the start screen, new
// and open project, binding an empty timeline, and the window title / cache
// dirs that follow the current project file. Declarations stay in MainWindow.h.

#include "MainWindow.h"

#include "AboutDialog.h"
#include "AudioPlayer.h"
#include "ClipReportDialog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPlatformSurfaceEvent>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTimer>

#include <ClipSeamAnalysis.h> // stitch::SetSeamAnalysisDir

#include "EditToolbar.h"
#include "ClipFactsCache.h"
#include "ClipMeasurements.h"
#include "MediaImporter.h"
#include "MediaProbe.h"
#include "ProjectFiles.h"
#include "ProjectLibraryPage.h"
#include "RenderJobs.h"
#include "TimelineWidget.h"
#include "ThumbnailCache.h"
#include "UntestedCameraNotice.h"
#include "WaveformCache.h"
#include "panels/AudioPanel.h"
#include "panels/ColourPanel.h"
#include "panels/MediaInfoPanel.h"
#include "panels/PrivacyPanel.h"
#include "panels/ReframePanel.h"
#include "panels/StabilizationPanel.h"
#include "panels/StitchingPanel.h"
#include "../core/Autosave.h"
#include "../core/ClipItem.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"
#include "../core/ProjectLock.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

void MainWindow::openPath(const QString &path, const openrange::Asked &range)
{
    if (projectfolder::isProjectFile(path))
        openProject(path);
    else
        openClip(path, range);
}

void MainWindow::openClip(const QString &clipPath, const openrange::Asked &range)
{
    // The clip is known by its absolute path everywhere (the pool, saved
    // measurements, caches); a command-line argument may be relative.
    const QString file = QFileInfo(clipPath).absoluteFilePath();
    stitch::ClipProbe probe;
    std::string probeErr;
    if (!m_clipBackend.probe(file.toStdString(), probe, probeErr)) {
        warnClipRefused(tr("Could not open clip"),
                        probeErr.empty() ? tr("Unrecognised file: %1").arg(clipPath)
                                         : QString::fromStdString(probeErr),
                        file);
        return;
    }
    // Into the pool as import would put it: another file of a take opens
    // the take's clip, its other files and parts with it.
    const MediaItem item = clipMediaItem(file, probe);
    const QString path = item.path;
    m_clipPath = path;
    m_fps = probe.fps;
    m_rebindingModel = true;
    m_clipFacts->set(path, probe);
    // The range counts from the named file's first frame, which may be a
    // later part of the recording opened.
    const openrange::Placed placed =
        openrange::place(range, probe.file_start_ms, item.durationMs);
    std::optional<std::pair<qint64, qint64>> trim;
    if (range.any() && !placed.whole)
        trim = std::make_pair(placed.inMs, placed.outMs);
    m_clipId = m_project->resetWithClip(item, audioStreamCount(path), probe.lens_guards, trim);
    m_rebindingModel = false;
    if (const ClipItem *c = m_timeline->clipById(m_clipId))
        applyColorGrade(*c);
    refreshClipPanels();
    showEditor();
    syncTimeline(); // opens paused on the first frame
    // Queued: a clip from the command line opens before the window shows,
    // and the notice belongs over it.
    QTimer::singleShot(0, this,
                       [this, untested = untestedcamera::Untested{
                                  QString::fromStdString(probe.untested_model),
                                  QString::fromStdString(probe.untested_mode)}] {
                           untestedcamera::tell(this, {untested});
                       });
    QString moved;
    if (range.any() && placed.reversed)
        moved = tr("The out point given isn't after the in point, so the whole clip is open.");
    else if (range.any() && placed.whole)
        moved = tr("The range given is outside the clip, so the whole clip is open.");
    else if (placed.inMoved && placed.outMoved)
        moved = tr("The in and out points given are outside the clip, so it runs from its first "
                   "frame to its last.");
    else if (placed.inMoved)
        moved = tr("The in point given is before the clip's start, so it starts at its first frame.");
    else if (placed.outMoved)
        moved = tr("The out point given is past the clip's end, so it runs to its last frame.");
    if (!moved.isEmpty())
        QTimer::singleShot(0, this, [this, moved] { m_editToolbar->showNotice(moved); });
}

void MainWindow::bindEmptyTimeline()
{
    // The part picked to export was the old project's.
    forgetExportPart();
    m_clipId = 0;
    m_clipPath.clear();
    m_fps = 0.0;
    m_audioPanel->setNoClip();
    m_colourPanel->setNoClip();
    m_stabilizationPanel->setNoClip();
    m_stitchingPanel->setNoClip();
    m_privacyPanel->setNoClip();
    m_mediaInfoPanel->setNoClip();
    m_reframePanel->setNoClip();
    // Nothing of the last project carries over: the view looks straight
    // ahead again, from the first pane, and reframe authoring starts
    // disarmed.
    setActivePane(0);
    m_viewport->SetPose(ReframePose{});
    m_reframePanel->setClipUnkeyed(false);
    m_editToolbar->setReframeArmed(false);
    m_editToolbar->setHasReframeKeys(false);
    syncTimeline(); // empty -> controller goes idle, widget clears
    syncReframePanel();
    updateSeamStatus();
    updateSyncStatus();
}

void MainWindow::openProject(const QString &projectPath)
{
    // Not opened: the window stays as it was -- on the library at startup
    // (a project given on the command line), which then lists the projects.
    const auto notOpened = [this] {
        if (m_pages->currentWidget() == m_libraryPage)
            showLibrary();
    };
    // First: another window that has it open has its recovery file too.
    std::unique_ptr<ProjectLock> lock = m_files->claimLock(projectPath);
    if (!lock) {
        notOpened();
        return;
    }
    QString error;
    const bool recover = m_files->askRecover(projectPath);
    const QString recovery = Autosave::pathFor(projectPath);
    // Before the load: rebuilding the timeline already asks for waveforms.
    updateCacheDirs(projectPath);
    m_rebindingModel = true;
    const bool loaded = recover ? m_project->recover(recovery, projectPath, &error)
                                : m_project->load(projectPath, &error);
    if (loaded && recover)
        m_autosave->tick(); // the recovery file is this session's now
    m_rebindingModel = false;
    m_files->settleLock(std::move(lock));
    if (!loaded) {
        updateCacheDirs(m_project->filePath());
        QMessageBox::warning(this, tr("Could not open project"), error);
        notOpened();
        return;
    }
    m_files->noteOpened();
    showEditor();
    forgetExportPart(); // the part picked to export was the old project's
    if (m_timeline->count() == 0) {
        bindEmptyTimeline();
        return;
    }

    const ClipItem &first = m_timeline->clipAt(0);
    m_clipId = first.id;
    m_clipPath = first.sourcePath;
    m_fps = first.fps;
    applyColorGrade(first);
    refreshClipPanels(); // the first clip's: a load clears the selection

    // All of them, labelled with their place on the timeline (hidden and
    // muted tracks too: unhiding one later doesn't warn again). The model
    // stays on screen; playback shows a missing clip black.
    if (const QStringList missing =
            renderjobs::missingSourceLines(*m_timeline, renderjobs::MissingFor::Timeline,
                                            m_project->mediaPool());
        !missing.isEmpty())
        renderjobs::showMissingMedia(
            this, tr("Missing media"),
            tr("Source files are not where the project expects them:"), missing,
            renderjobs::missingMediaAdvice(*m_timeline, renderjobs::MissingFor::Timeline));
    syncTimeline(); // opens paused on the first frame
}

void MainWindow::forgetExportPart()
{
    m_timelineWidget->setRangeSelectMode(false);
    m_timelineWidget->clearExportRange();
}

void MainWindow::openProjectFile()
{
    if (!m_files->confirmDiscard())
        return;
    const QString path = m_files->pickProjectFile();
    // An import may have landed while the picker was open.
    if (!path.isEmpty() && m_files->confirmDiscardAgain())
        openProject(path);
}

void MainWindow::newProject()
{
    if (!m_files->confirmDiscard())
        return;
    const std::optional<ProjectFiles::NewProject> made = m_files->askNewProject();
    if (!made)
        return;
    // An import may have landed while the dialog was open. Kept: the new
    // project's folder goes again, still empty.
    if (!m_files->confirmDiscardAgain()) {
        projectfolder::removeUnused(made->file);
        return;
    }
    m_rebindingModel = true;
    m_project->newProject();
    m_project->setOutput(made->output);
    m_rebindingModel = false;
    // Saved straight away, so the project is on disk and in the library
    // from the start. (The folder is new: no other window has it.)
    QString error;
    std::unique_ptr<ProjectLock> lock = m_files->claimLock(made->file);
    if (lock && !m_project->save(made->file, &error))
        QMessageBox::warning(this, tr("Could not save project"), error);
    else if (lock)
        m_files->noteOpened();
    m_files->settleLock(std::move(lock));
    showEditor();
    bindEmptyTimeline();
}

void MainWindow::closeToLibrary()
{
    if (!m_files->confirmDiscard())
        return;
    stopPlateJob(); // its scan is about clips that are going away
    m_rebindingModel = true;
    m_project->newProject();
    m_rebindingModel = false;
    bindEmptyTimeline();
    showLibrary();
}

void MainWindow::showLibrary()
{
    m_mediaImport->newSession();
    m_measurements->newSession();
    setEditorActive(false);
    if (m_pages->currentWidget() != m_libraryPage) {
        // Let the viewport release its swapchain while it's still shown (as
        // closeEvent does): hiding it first crashes some NVIDIA drivers. It
        // starts again on its own when the editor is shown.
        QPlatformSurfaceEvent aboutToGo(QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed);
        QCoreApplication::sendEvent(m_viewport, &aboutToGo);
        m_pages->setCurrentWidget(m_libraryPage);
    }
    m_libraryPage->refresh();
    m_libraryPage->setFocus();
    updateWindowTitle();
}

void MainWindow::showEditor()
{
    m_mediaImport->newSession();
    m_measurements->newSession();
    m_pages->setCurrentWidget(m_editorPage);
    setEditorActive(true);
    updateWindowTitle();
    // Once the page has its height (the window may still be laying out).
    QTimer::singleShot(0, this, &MainWindow::fitTimelineHeight);
}

void MainWindow::setEditorActive(bool active)
{
    if (!active) {
        setFullScreenView(false);
        leaveSource();
    }
    for (QAction *a : std::as_const(m_editorActions))
        a->setEnabled(active);
    for (QShortcut *sc : std::as_const(m_editorShortcuts))
        sc->setEnabled(active);
}

void MainWindow::updateCacheDirs(const QString &projectFile)
{
    // A project folder's own cache/; the user cache for an untitled or loose
    // project (and if the folder can't be made).
    const QString dir = projectfolder::ensure(projectfolder::cacheDir(projectFile));
    m_privacy.scans().setDirectory(dir);
    m_waveforms->setDirectory(dir);
    if (m_thumbnailCache)
        m_thumbnailCache->setDirectory(dir);
    // The seam analyses: in the project's cache/seam/, else the user cache's.
    const QString base = dir.isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                             : dir;
    stitch::SetSeamAnalysisDir(base.isEmpty() ? std::string()
                                              : QDir(base).filePath(QStringLiteral("seam")).toStdString());
}

QString MainWindow::askSaveFileName(const QString &caption, const QString &path,
                                    const QString &filter)
{
    QFileDialog dlg(this, caption, path, filter);
    dlg.setAcceptMode(QFileDialog::AcceptSave);
    dlg.setLabelText(QFileDialog::Accept, tr("&Save"));
    if (dlg.exec() != QDialog::Accepted || dlg.selectedFiles().isEmpty())
        return {};
    return dlg.selectedFiles().constFirst();
}

QString MainWindow::askOutputPath(const QString &caption, const QString &path,
                                  const QString &filter, const QString &suffix)
{
    for (;;) {
        QString chosen = askSaveFileName(caption, path, filter);
        if (chosen.isEmpty())
            return {};
        if (QFileInfo(chosen).suffix().isEmpty())
            chosen += QLatin1Char('.') + suffix;
        const QString own =
            renderjobs::projectFileAt(chosen, *m_project->mediaPool(), m_project->filePath());
        if (own.isEmpty())
            return chosen;
        QMessageBox::warning(this, caption,
                             tr("That is %1, one of this project's own files: saving over it "
                                "would destroy it. Choose another name.")
                                 .arg(QFileInfo(own).fileName()));
    }
}

void MainWindow::updateWindowTitle()
{
    if (m_pages && m_pages->currentWidget() == m_libraryPage) {
        setWindowTitle(QStringLiteral("orbis-reframe"));
        return;
    }
    QString name = m_project && !m_project->filePath().isEmpty()
                       ? QFileInfo(m_project->filePath()).fileName()
                       : tr("untitled");
    const QString star =
        (m_project && m_project->modified()) ? QStringLiteral(" *") : QString();
    setWindowTitle(QStringLiteral("orbis-reframe — %1%2").arg(name, star));
}

void MainWindow::warnClipRefused(const QString &title, const QString &why, const QString &path)
{
    QMessageBox box(QMessageBox::Warning, title, why, QMessageBox::Close, this);
    box.setInformativeText(tr("A clip report describes the file without its pictures; attached "
                              "to an issue it helps find out why it doesn't open."));
    QPushButton *report = box.addButton(tr("Make a clip &report…"), QMessageBox::ActionRole);
    report->setObjectName(QStringLiteral("clipRefusedReportButton"));
    box.exec();
    if (box.clickedButton() == report)
        showClipReport({path});
}

void MainWindow::chooseClipReportFiles()
{
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, tr("Clip report: choose the recording's files"), QString(),
        tr("All files (*)"));
    if (!paths.isEmpty())
        showClipReport(paths);
}

void MainWindow::showClipReport(const QStringList &paths)
{
    showClipReportDialog(this, paths,
                         aboutDiagnostics(m_viewport,
                                          QString::fromStdString(m_audioPlayer->outputDescription())));
}
