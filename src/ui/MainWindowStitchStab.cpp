// MainWindow's Stitching and Stabilization tabs: panel wiring, per-clip
// stabilizer cache publish, seam / sync status, and the View menu's preview
// stitch quality/size checkmarks. Declarations stay in MainWindow.h.

#include "AppSettings.h"
#include "MainWindow.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QSet>
#include <QSettings>
#include <QActionGroup>
#include <QMetaObject>

#include <cmath>

#include <ClipMetadata.h>  // camera::ReadClipMetadata (the clip's camera)
#include <IStitchSource.h> // stitch::PreviewStitchConfig

#include "ClipMeasurements.h"
#ifdef ORBIS_REFRAME_HAVE_LENS_CALIBRATION
#include "LensCalibrationDialog.h"
#endif
#include "EditToolbar.h"
#include "ClipFactsCache.h"
#include "TelemetryCache.h"
#include "PlaybackController.h"
#include "PlayerBar.h"
#include "ProxyOfferBar.h"
#include "TimelineWidget.h"
#include "panels/StabilizationPanel.h"
#include "panels/StitchingPanel.h"
#include "../core/ClipItem.h"
#include "../core/LensCalibrationStore.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

void MainWindow::connectStitchAndStabilization()
{
    // Stitching settings: a panel edit goes onto the file it shows (its own
    // settings, MediaItem::stitch, which the project puts on every clip cut
    // from it), "Apply to all" onto every 360 file in the project;
    // clipStitchChanged below re-opens the timeline's stitch with them, and
    // the pool's stitchChanged the preview's.
    connect(m_stitchingPanel, &StitchingPanel::stitchEdited, this,
            [this](StitchingPanel::LensGuard guard, StitchingPanel::Method method) {
                editFileStitch([&](const QString &path, SourceStitch &s) {
                    s.lensCalibration = lensCalibrationForGuard(path, s.lensCalibration, guard);
                    s.lensGuard = guard;
                    s.stitchMethod = method;
                });
            });
    connect(m_stitchingPanel, &StitchingPanel::seamColourBlendEdited, this, [this](bool on) {
        editFileStitch([on](const QString &, SourceStitch &s) { s.seamColourBlend = on; });
    });
    connect(m_stitchingPanel, &StitchingPanel::seamFlowEdited, this, [this](bool on) {
        editFileStitch([on](const QString &, SourceStitch &s) { s.seamFlow = on; });
    });
    connect(m_stitchingPanel, &StitchingPanel::calibrationChosen, this, [this](int index) {
        if (index < 0 || index >= int(m_calibrationChoices.size()))
            return;
        const auto calibration = m_calibrationChoices[index];
        editFileStitch([&](const QString &, SourceStitch &s) {
            s.lensCalibration = calibration;
            if (calibration) // its guard, whatever an older project had stored
                s.lensGuard = static_cast<StitchingPanel::LensGuard>(calibration->lensGuard);
        });
    });
    connect(m_stitchingPanel, &StitchingPanel::calibrateRequested, this,
            &MainWindow::openLensCalibration);
#ifdef ORBIS_REFRAME_HAVE_LENS_CALIBRATION
    m_stitchingPanel->setCalibrateAvailable(true);
#else
    m_stitchingPanel->setCalibrateAvailable(
        false, tr("This build of orbis-reframe can't calibrate lenses (it was built without "
                  "OpenCV's objdetect module)."));
#endif
    // A file that has no stitch settings of its own yet stitches with its
    // camera's: the lens guard its file offers, and the lens calibration
    // kept for the camera if there is one (Calibrate lenses).
    m_project->setStitchDefaults([this](const QString &path) {
        SourceStitch s;
        s.lensGuard =
            lensGuardChoices(path, m_clipFacts->factsNow(path).lensGuards).forNewClip(s.lensGuard);
        s.lensCalibration = storedLensCalibration(path, s.lensGuard);
        return s;
    });
    connect(m_project->mediaPool(), &MediaPool::stitchChanged, this, [this](const QString &path) {
        if (m_rebindingModel)
            return; // a load / undo: the rebind after it covers this
        if (previewing() && path == m_sourcePath)
            reshowSource();
        if (path == stitchingPath())
            syncStitchingPanel();
        // Under the new settings a failed measurement may work, and one
        // made under others doesn't hold: measured again if it's in use.
        m_measurements->forgetSeamFailure(path);
        m_measurements->schedule();
    });
    // A value measured for the file previewed: its picture and stabilizer
    // take it, as a timeline clip's do (clipSyncChanged / clipSeamChanged).
    connect(m_project, &Project::sourceMeasured, this, [this](const QString &path) {
        if (!inClipMode() || path != m_sourcePath)
            return;
        if (clipSelected())
            putMediaClip(*m_clipTimeline, m_mediaClipId);
        else
            m_sourceClip->measured = m_project->fileMeasured(path);
        pushSeamCorrection();
        const bool coming = ensureStabilizers(); // re-stitches when it's in
        applyStabilization(m_sourcePositionMs);
        updateSeamStatus();
        updateSyncStatus();
        if (!m_playing && !coming) // the frame on screen, stitched again
            seekSource(m_sourcePositionMs, false);
    });
    connect(m_stitchingPanel, &StitchingPanel::applyToAllRequested, this, [this] {
        const QString path = stitchingPath();
        if (path.isEmpty())
            return;
        // The guard goes only where it means something
        // (LensGuardChoices::takes): a ONE X2 clip's None doesn't strip an
        // X5 clip's guards, and an X5 clip's Premium doesn't land on a file
        // that would stitch bare anyway.
        const SourceStitch from = m_project->fileStitch(path);
        const LensGuardChoices fromChoices =
            lensGuardChoices(path, m_clipFacts->profiles(path), from.lensCalibration);
        const StitchingPanel::LensGuard guard = fromChoices.stitchedFor(from);
        QStringList files; // the pool changes as each is set
        for (const MediaItem &m : m_project->mediaPool()->items())
            if (m.kind == MediaItem::Kind::Clip360)
                files << m.path;
        for (const QString &file : std::as_const(files)) {
            SourceStitch s = m_project->fileStitch(file);
            const LensGuardChoices to =
                lensGuardChoices(file, m_clipFacts->profiles(file), s.lensCalibration);
            const auto g = to.takes(guard, fromChoices) ? guard : s.lensGuard;
            s.lensCalibration = lensCalibrationForGuard(file, s.lensCalibration, g);
            s.lensGuard = g;
            s.stitchMethod = from.stitchMethod;
            s.seamColourBlend = from.seamColourBlend;
            s.seamFlow = from.seamFlow;
            m_project->mediaPool()->setStitch(file, s);
        }
    });
    // Project settings (File ▸ Project settings…): output aspect / size /
    // fps. The viewport is pinned to the output aspect; export reads the size
    // and rate from the Project when it starts.
    connect(m_project, &Project::outputChanged, this, [this](const OutputSettings &out) {
        m_viewport->SetOutputAspect(static_cast<float>(out.aspectRatio()));
        m_viewport->SetOutputSize(out.width, out.height); // where the panes go
        pushInsetsToController(); // flat main clips are fitted to the output's shape
    });
    m_viewport->SetOutputAspect(static_cast<float>(m_project->output().aspectRatio()));
    m_viewport->SetOutputSize(m_project->output().width, m_project->output().height);
    // Stabilization panel -> the clip it shows (the selected one, else the
    // one under the playhead), like the Colour panel. All modes drive the
    // native reprojection-time path; the panel hands back the right
    // orbiscore::StabConfig for the mode (LeanFollow window from its Strength
    // slider, Custom from the knobs, Off otherwise).
    connect(m_stabilizationPanel, &StabilizationPanel::modeChanged, this,
            [this](StabilizationPanel::Mode, const orbiscore::StabConfig &nativeCfg) {
                const ClipItem *c = settingsClip();
                if (!c)
                    return;
                orbiscore::StabConfig cfg = nativeCfg;
                // Switching into Direction lock, or ticking Custom's Lock
                // direction, holds the way the camera faces under the
                // playhead.
                if (cfg.lockDirection && !c->stabilization.lockDirection)
                    cfg.directionSec = directionSecAtPlayhead(*c);
                setPanelStabilization(*c, cfg);
            });
    connect(m_stabilizationPanel, &StabilizationPanel::lockDirectionRequested, this, [this] {
        const ClipItem *c = settingsClip();
        if (!c || !c->stabilization.lockDirection)
            return;
        orbiscore::StabConfig cfg = c->stabilization;
        cfg.directionSec = directionSecAtPlayhead(*c);
        setPanelStabilization(*c, cfg);
    });
    // Copy / paste a clip's stabilization, as the colour grade.
    const auto copyStab = [this](int clipId) {
        const ClipItem *c = editTimeline()->clipById(clipId);
        if (!c)
            return;
        m_copiedStab = c->stabilization;
        m_copiedStabSource = c->sourcePath;
        m_stabilizationPanel->setCanPaste(true);
        m_timelineWidget->setCanPasteStabilization(true);
    };
    const auto pasteStab = [this](int clipId) {
        const ClipItem *c = editTimeline()->clipById(clipId);
        if (m_copiedStab && c)
            editTimeline()->setClipStabilization(
                clipId, pastedStabilization(*m_copiedStab, m_copiedStabSource, *c));
    };
    // The panel's buttons act on what it shows: a file previewed, too.
    connect(m_stabilizationPanel, &StabilizationPanel::copyRequested, this, [this, copyStab] {
        if (!editingSourceSettings())
            return copyStab(editClipId());
        m_copiedStab = m_sourceClip->stabilization;
        m_copiedStabSource = m_sourceClip->sourcePath;
        m_stabilizationPanel->setCanPaste(true);
        m_timelineWidget->setCanPasteStabilization(true);
    });
    connect(m_stabilizationPanel, &StabilizationPanel::pasteRequested, this, [this, pasteStab] {
        if (!editingSourceSettings())
            return pasteStab(editClipId());
        if (m_copiedStab)
            setSourceStabilization(
                pastedStabilization(*m_copiedStab, m_copiedStabSource, *m_sourceClip));
    });
    connect(m_timelineWidget, &TimelineWidget::stabilizationCopyRequested, this, copyStab);
    connect(m_timelineWidget, &TimelineWidget::stabilizationPasteRequested, this, pasteStab);
    connect(m_timelineWidget, &TimelineWidget::stabilizationPasteAllRequested, this, [this] {
        if (!m_copiedStab)
            return;
        for (int i = 0; i < m_timeline->count(); ++i) {
            const ClipItem &c = m_timeline->clipAt(i);
            m_timeline->setClipStabilization(
                c.id, pastedStabilization(*m_copiedStab, m_copiedStabSource, c));
        }
    });
    // The preview's size (View menu): the controller re-opens
    // its sources with them.
    connect(m_project, &Project::previewStitchChanged, this,
            [this](const stitch::PreviewStitchConfig &cfg) {
                updatePreviewMenu(cfg);
                pushPreviewConfig(cfg);
            });
    // A file's stitch settings: its segments carry them to the controller,
    // which re-opens its stitch. A seam fine-tune is only valid for the guards
    // it was measured with, so the file may need measuring again.
    connect(m_timeline, &Timeline::clipStitchChanged, this, [this](int id) {
        if (m_rebindingModel)
            return; // a load / undo: the rebind after it covers this
        const ClipItem *c = m_timeline->clipById(id);
        if (!c)
            return;
        pushTimelineToController();
        pushSeamCorrection();
        m_measurements->forgetSeamFailure(c->sourcePath);
        m_measurements->schedule();
        updateSeamStatus();
        if (id == editClipId())
            syncStitchingPanel();
    });
    for (Timeline *t : {m_timeline, m_clipTimeline})
        connect(
            t, &Timeline::clipStabilizationChanged, this,
            [this, t](int id, const orbiscore::StabConfig &) {
                if (m_rebindingModel)
                    return; // a load / undo: the rebind after it covers this
                if (id == editClipId())
                    syncStabilizationPanel();
                // The stab matrix is applied at present time, but the per-lens
                // capture-time correction is baked into stitched frames, so
                // re-decode in place when it toggles with stabilization.
                const ClipItem *c = t->clipById(id);
                const bool rsOn = c && StabilizerCache::captureTimingOn(*c);
                const bool rsToggled = m_captureTimingOn.value(id, false) != rsOn;
                m_captureTimingOn[id] = rsOn;
                // A stabilizer still to come re-stitches the frame when it's in.
                const bool coming = ensureStabilizers();
                if (id == playheadClipId()) {
                    applyStabilization(playheadSourceMs());
                    updateSyncStatus();
                }
                if (rsToggled) {
                    if (!coming)
                        QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                                  Qt::QueuedConnection);
                    // The privacy blur was found in one of the two stitches.
                    syncPrivacyPanel();
                    qint64 from = 0, to = 0;
                    if (c && t->shownSourceRange(c->id, from, to) &&
                        !m_privacy.staleness(*c, from, to, false).isEmpty())
                        m_editToolbar->showNotice(
                            tr("The privacy blur was found with the stabilization %1; it may sit "
                               "off the plates now. See the Privacy panel.")
                                .arg(rsOn ? tr("off") : tr("on")),
                            true);
                }
            });
}

void MainWindow::connectMeasurements()
{
    // A measured sync fine-tune for the clip under the playhead: rebuild the
    // stabilizer, and re-stitch in place since the capture-time correction is
    // baked into stitched frames. While playing, both wait for the pause: the
    // re-stitch is a seek, which would stall playback for a few hundred ms.
    connect(m_timeline, &Timeline::clipSyncChanged, this, [this](int id, double) {
        if (m_playing) {
            m_measuredWhilePlaying = true;
            return;
        }
        const ClipItem *c = m_timeline->clipById(id);
        const ClipItem *cur = m_timeline->clipById(m_clipId);
        if (!c || !cur || c->sourcePath != cur->sourcePath)
            return;
        const bool coming = ensureStabilizers(); // re-stitches when it's in
        applyStabilization(m_lastPositionMs);
        updateSyncStatus();
        if (!coming)
            QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                      Qt::QueuedConnection);
    });
    // A measured seam fine-tune or lens colour: hand it to the stitch and
    // re-stitch the frame on screen if it's this clip's source.
    connect(m_timeline, &Timeline::clipSeamChanged, this, [this](int id) {
        updateSeamStatus();
        if (m_playing) {
            m_measuredWhilePlaying = true;
            return;
        }
        pushSeamCorrection();
        const ClipItem *c = m_timeline->clipById(id);
        const ClipItem *cur = m_timeline->clipById(m_clipId);
        if (c && cur && c->sourcePath == cur->sourcePath)
            QMetaObject::invokeMethod(m_controller, &PlaybackController::seekInPlace,
                                      Qt::QueuedConnection);
    });
}

bool MainWindow::ensureStabilizers()
{
    // The current clip's first: used last, so the next one's can't evict it.
    const int idx = m_timeline->indexOfId(m_clipId);
    auto ensure = [this](const ClipItem &c) {
        return m_stabilizers.ensure(c, m_project->fileMeasured(c.sourcePath).syncAdjustMs);
    };
    bool coming = false;
    if (idx >= 0)
        coming = ensure(m_timeline->clipAt(idx));
    if (idx >= 0 && idx + 1 < m_timeline->count())
        ensure(m_timeline->clipAt(idx + 1)); // ready for the cut
    // A Media tab file previewed is what's on screen: last, so it's kept.
    // (Started before its first frame: showSource calls this first.)
    if (previewing())
        coming = shownClip() && ensure(*shownClip());
    // The clip on screen's motion data before any other file's.
    m_telemetry->readFirst(shownFilePath());
    updateReadProgress();
    publishStabilizer();
    return coming;
}

void MainWindow::seamCorrectionFor(const QString &clipPath, orbiscore::SeamCorrection &seam,
                                   orbiscore::LensColour &colour) const
{
    m_project->fileSeamCorrection(clipPath, seam);
    m_project->fileLensColour(clipPath, colour);
}

void MainWindow::pushSeamCorrection()
{
    QStringList paths;
    for (int i = 0; i < m_timeline->count(); ++i)
        paths << m_timeline->clipAt(i).sourcePath;
    if (inClipMode())
        paths << m_sourcePath; // measured in its preview, maybe not on the timeline
    paths.removeDuplicates();
    for (const QString &path : std::as_const(paths)) {
        orbiscore::SeamCorrection seam;
        orbiscore::LensColour colour;
        seamCorrectionFor(path, seam, colour);
        m_controller->setSeamCorrection(path, seam, colour);
    }
}

void MainWindow::updateSeamStatus()
{
    QString details;
    const QString text = m_measurements->stitchStatus(shownClip(), &details);
    m_stitchingPanel->setSeamStatus(text, details);
}

void MainWindow::updateSyncStatus()
{
    m_stabilizationPanel->setSyncStatus(m_measurements->syncStatus(shownClip()));
}

void MainWindow::publishStabilizer()
{
    QList<ClipItem> others = clipsBesideTimeline();
    if (editingSourceSettings())
        others << *m_sourceClip;
    m_controller->setCaptureTimings(m_stabilizers.publish(*m_timeline, others));
}

bool MainWindow::applyStabilization(qint64 sourceMs)
{
    // A Media tab file previewed: a 360 one (or a clip of it) with its
    // stabilization, at the frame on screen; anything else as recorded.
    const ClipItem *c = shownClip();
    if (previewing()) {
        if (!c)
            return false;
        sourceMs = m_sourcePositionMs;
    }
    float m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    if (c) {
        // At the frame on screen's own time, as playback took it; the
        // playhead's time only before that clip has shown a frame.
        qint64 sourceUs = sourceMs * 1000;
        m_controller->shownSourceUs(c->id, sourceUs);
        if (!m_stabilizers.correctionFor(*c, c->measured.syncAdjustMs, sourceUs, m))
            return false; // the current matrix until it's built
    }
    m_viewport->SetStabilization(&m[0][0]);
    return true;
}

void MainWindow::syncStabilizationPanel()
{
    const ClipItem *c = settingsClip();
    QString why;
    if (c && c->flat) {
        why = tr("A flat video has no motion data to stabilize with.");
    } else if (c) {
        // Read once per file and cached.
        const auto clip = camera::ReadClipMetadata(c->sourcePath.toStdString());
        if (clip && !clip->hasMotion)
            why = tr("This clip has no motion data to stabilize with.");
        m_stabilizationPanel->setNoHeading(
            clip && clip->hasMotion && !clip->heading
                ? tr("The photos record only which way is up, not which way the camera "
                     "turned: they're levelled, and the view turns with the camera.")
                : QString());
    }
    m_stabilizationPanel->setNotApplicable(why);
    if (!c || !why.isEmpty()) {
        m_stabilizationPanel->setNoClip();
        return;
    }
    using M = StabilizationPanel::Mode;
    const orbiscore::StabConfig &s = c->stabilization;
    M mode = M::Off;
    if (s.mode == orbiscore::StabMode::LeanFollow)
        mode = M::LeanFollow;
    else if (s.mode == orbiscore::StabMode::HorizonLock)
        mode = M::HorizonLock;
    else if (s.mode == orbiscore::StabMode::Custom)
        mode = M::Custom;
    else if (s.mode == orbiscore::StabMode::DirectionLock)
        mode = M::DirectionLock;
    m_stabilizationPanel->setState(
        mode, mode != M::Off ? s : orbiscore::StabConfig::preset(orbiscore::StabMode::LeanFollow));

    // Where the held direction is: its time on the timeline, or in the file
    // when the clip's trim leaves it out.
    QString where;
    if (s.lockDirection) {
        const qint64 sourceMs = std::llround(double(s.directionSec) * 1000.0);
        const int index = editTimeline()->indexOfId(c->id);
        if (editingSourceSettings()) // the file previewed: its own time
            where = tr("Holds the direction the camera faced at %1.")
                        .arg(PlayerBar::formatTime(sourceMs, m_sourceFps));
        else if (sourceMs >= c->trimInMs && sourceMs <= c->trimOutMs && index >= 0)
            where = tr("Holds the direction the camera faced at %1.")
                        .arg(PlayerBar::formatTime(
                            editTimeline()->clipToTimeline(index, c->localAtSourceMs(sourceMs)),
                            m_playerBar->frameRate()));
        else
            where = (clipSelected()
                         ? tr("Holds the direction the camera faced %1 into the video, outside "
                              "the clip.")
                         : tr("Holds the direction the camera faced %1 into the clip's file, "
                              "outside the part on the timeline."))
                        .arg(PlayerBar::formatTime(sourceMs, 0.0));
    }
    m_stabilizationPanel->setDirectionStatus(where);
}

float MainWindow::directionSecAtPlayhead(const ClipItem &c) const
{
    if (editingSourceSettings() && &c == &*m_sourceClip)
        return float(m_sourcePositionMs) / 1000.0f;
    const Timeline::Point p = editTimeline()->timelineToClip(playheadMs());
    if (p.clipIndex >= 0 && editTimeline()->clipAt(p.clipIndex).id == c.id)
        return float(c.sourceAtLocalMs(p.clipLocalMs)) / 1000.0f;
    return float(c.trimInMs) / 1000.0f;
}

void MainWindow::setPanelStabilization(const ClipItem &c, const orbiscore::StabConfig &cfg)
{
    if (editingSourceSettings() && &c == &*m_sourceClip)
        setSourceStabilization(cfg);
    else
        editTimeline()->setClipStabilization(c.id, cfg);
}

orbiscore::StabConfig MainWindow::pastedStabilization(orbiscore::StabConfig cfg,
                                                      const QString &fromSource,
                                                      const ClipItem &target) const
{
    if (cfg.lockDirection && target.sourcePath != fromSource)
        cfg.directionSec = float(target.trimInMs) / 1000.0f;
    return cfg;
}

QString MainWindow::stitchingPath() const
{
    if (previewing())
        return inClipMode() ? m_sourcePath : QString();
    const ClipItem *c = editClip();
    return c && !c->flat ? c->sourcePath : QString();
}

void MainWindow::editFileStitch(const std::function<void(const QString &, SourceStitch &)> &edit)
{
    const QString path = stitchingPath();
    if (path.isEmpty())
        return;
    SourceStitch s = m_project->fileStitch(path);
    edit(path, s);
    m_project->mediaPool()->setStitch(path, s);
}

void MainWindow::syncStitchingPanel()
{
    const QString path = stitchingPath();
    bool flat = false;
    if (previewing()) {
        const MediaItem *m = m_project->mediaPool()->item(m_sourcePath);
        flat = m && m->kind == MediaItem::Kind::Video;
    } else if (const ClipItem *c = editClip()) {
        flat = c->flat;
    }
    m_stitchingPanel->setNotApplicable(
        flat ? tr("A flat video isn't stitched: it has one picture, not two.") : QString());
    if (path.isEmpty()) {
        m_stitchingPanel->setNoClip();
        m_calibrationChoices = {std::nullopt};
        m_stitchingPanel->setCalibrations({tr("From the camera file")}, {}, 0);
        m_stitchingPanel->setCameraStitched(false);
        return;
    }
    const SourceStitch s = m_project->fileStitch(path);
    const LensGuardChoices guards =
        lensGuardChoices(path, m_clipFacts->profiles(path), s.lensCalibration);
    const stitch::PreviewStitchConfig::LensGuard guard = guards.stitchedFor(s);
    m_stitchingPanel->setState(guard, s.stitchMethod, guards.offered());
    m_stitchingPanel->setSeamColourBlend(s.seamColourBlend);
    m_stitchingPanel->setSeamFlow(s.seamFlow);

    // The calibrations: the camera file's (unless it has no model for these
    // guards), the clip's own, and the one kept for its camera and guard if
    // that's another (a newer one).
    const QLocale loc;
    auto label = [&loc](const stitch::LensCalibration &cal) {
        const QDateTime made =
            QDateTime::fromString(QString::fromStdString(cal.created), Qt::ISODate);
        return loc.toString(made.toLocalTime().date(), QLocale::ShortFormat);
    };
    auto tip = [&loc](const stitch::LensCalibration &cal) {
        return tr("Made with Calibrate lenses for camera %1: the chart's corners fit to %2 and "
                  "%3 pixels, out to %4° and %5° from the lenses' centres.")
            .arg(QString::fromStdString(cal.serial), loc.toString(cal.rmsPx[0], 'f', 2),
                 loc.toString(cal.rmsPx[1], 'f', 2), loc.toString(cal.coverageDeg[0], 'f', 0),
                 loc.toString(cal.coverageDeg[1], 'f', 0));
    };
    m_calibrationChoices.clear();
    QStringList labels, tips;
    int current = 0;
    if (guards.file.has(guard)) {
        m_calibrationChoices.push_back(std::nullopt);
        labels << tr("From the camera file");
        tips << QString();
    }
    if (s.lensCalibration) {
        current = int(m_calibrationChoices.size());
        m_calibrationChoices.push_back(s.lensCalibration);
        labels << tr("Calibrated %1").arg(label(*s.lensCalibration));
        tips << tip(*s.lensCalibration);
    }
    const auto kept = storedLensCalibration(path, guard);
    if (kept && kept != s.lensCalibration) {
        m_calibrationChoices.push_back(kept);
        labels << (s.lensCalibration ? tr("Calibrated %1 (the camera's latest)")
                                     : tr("Calibrated %1"))
                      .arg(label(*kept));
        tips << tip(*kept);
    }
    m_stitchingPanel->setCalibrations(labels, tips, current);
    // Last: it greys out what the calls above set up.
    m_stitchingPanel->setCameraStitched(m_clipFacts->facts(path).cameraStitched);
}

std::optional<stitch::LensCalibration>
MainWindow::storedLensCalibration(const QString &sourcePath,
                                  stitch::PreviewStitchConfig::LensGuard guard) const
{
    const auto meta = camera::ReadClipMetadata(sourcePath.toStdString());
    if (!meta || !meta->calibrated || meta->lenses.size() != 2 || meta->serial.empty())
        return std::nullopt;
    return lenscal::ForClip(meta->serial, static_cast<int>(guard), meta->lenses[0].calibration,
                            meta->lenses[1].calibration);
}

std::optional<stitch::LensCalibration>
MainWindow::lensCalibrationForGuard(const QString &sourcePath,
                                    const std::optional<stitch::LensCalibration> &current,
                                    stitch::PreviewStitchConfig::LensGuard guard) const
{
    if (current ? current->lensGuard == static_cast<int>(guard)
                : m_clipFacts->factsNow(sourcePath).lensGuards.has(guard))
        return current;
    // Made under other guards, or none and the file doesn't know these: the
    // camera's for them, else the file's.
    return storedLensCalibration(sourcePath, guard);
}

LensGuardChoices
MainWindow::lensGuardChoices(const QString &sourcePath, const stitch::LensGuardProfiles &profiles,
                             const std::optional<stitch::LensCalibration> &own) const
{
    using LensGuard = stitch::PreviewStitchConfig::LensGuard;
    // Looked for only where the file has no profile: elsewhere the guard is
    // offered anyway.
    const auto calibrated = [&](LensGuard g) {
        return !profiles.has(g) && ((own && own->lensGuard == static_cast<int>(g)) ||
                                    storedLensCalibration(sourcePath, g));
    };
    return {profiles, calibrated(LensGuard::Standard), calibrated(LensGuard::Premium)};
}

void MainWindow::openLensCalibration()
{
#ifdef ORBIS_REFRAME_HAVE_LENS_CALIBRATION
    const QString path = stitchingPath();
    const QString dir = !path.isEmpty()        ? QFileInfo(path).absolutePath()
                        : m_clipPath.isEmpty() ? QDir::homePath()
                                               : QFileInfo(m_clipPath).absolutePath();
    auto *dlg =
        new LensCalibrationDialog(dir,
                                  !path.isEmpty() ? m_project->fileStitch(path).lensGuard
                                                  : stitch::PreviewStitchConfig::LensGuard::Premium,
                                  this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &LensCalibrationDialog::gpuJobStarting, this, &MainWindow::makeGpuRoomForJob);
    connect(
        dlg, &LensCalibrationDialog::calibrationSaved, this,
        [this](const stitch::LensCalibration &cal, bool useInProject) {
            if (useInProject) {
                // Every file of that camera with those guards, whose
                // calibration it was made against. One without settings
                // of its own takes the camera's latest anyway.
                QList<std::pair<QString, SourceStitch>> files;
                for (const MediaItem &m : m_project->mediaPool()->items())
                    if (m.kind == MediaItem::Kind::Clip360 && m.stitch &&
                        static_cast<int>(lensGuardChoices(m.path, m_clipFacts->profiles(m.path),
                                                          m.stitch->lensCalibration)
                                             .stitchedFor(*m.stitch)) == cal.lensGuard)
                        files.push_back({m.path, *m.stitch});
                for (auto &[file, s] : files) {
                    const auto meta = camera::ReadClipMetadata(file.toStdString());
                    if (!meta || meta->serial != cal.serial || meta->lenses.size() != 2 ||
                        !cal.matchesFile(meta->lenses[0].calibration, meta->lenses[1].calibration))
                        continue;
                    s.lensCalibration = cal;
                    m_project->mediaPool()->setStitch(file, s);
                }
            }
            syncStitchingPanel();
        });
    dlg->show();
#endif
}

void MainWindow::pushPreviewConfig(const stitch::PreviewStitchConfig &cfg)
{
    stitch::PreviewStitchConfig playback = cfg;
    playback.proxy = m_playFromProxies;
    QMetaObject::invokeMethod(
        m_controller, [ctrl = m_controller, playback] { ctrl->setPreviewConfig(playback); });
}

void MainWindow::setPlayFromProxies(bool always)
{
    appSettings().setValue(QStringLiteral("player/proxies"),
                           always ? QStringLiteral("always") : QStringLiteral("never"));
    for (QAction *a : m_proxyGroup->actions())
        if (a->data().toBool() == always)
            a->setChecked(true);
    if (always)
        m_proxyOfferBar->hide(); // answered, from the menu
    if (always == m_playFromProxies)
        return;
    m_playFromProxies = always;
    pushPreviewConfig(m_project->previewStitch());
}

bool MainWindow::offerProxies(const QString &reason)
{
    if (m_playFromProxies || m_proxyOfferAnswered ||
        !appSettings().value(QStringLiteral("player/offerProxies"), true).toBool())
        return false;
    if (!m_proxyOfferBar->isVisible()) // the first reason stays until answered
        m_proxyOfferBar->offer(reason);
    return true;
}

void MainWindow::updatePreviewMenu(const stitch::PreviewStitchConfig &cfg)
{
    if (!m_previewSize)
        return; // a project change before the menu is built
    // A width that isn't a preset (a hand-edited .orp): the nearest one.
    QAction *best = nullptr;
    for (QAction *a : m_previewSize->actions())
        if (!best ||
            std::abs(a->data().toInt() - cfg.width) < std::abs(best->data().toInt() - cfg.width))
            best = a;
    if (best)
        best->setChecked(true);
}
