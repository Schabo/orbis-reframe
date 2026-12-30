// MainWindow's export and screenshot: the flat-video export dialog, per-clip
// export jobs, source-presence checks, and still capture through the same
// path the export uses. Declarations stay in MainWindow.h.

#include "MainWindow.h"

#include <QFileInfo>
#include <QMessageBox>
#include <QMetaObject>
#include <QPushButton>

#include <algorithm>
#include <array>
#include <cmath>

#include "EditToolbar.h"
#include "ExportOptionsDialog.h"
#include "ExportRunner.h"
#include "PlaybackController.h"
#include "PlayerBar.h"
#include "ReframeExportController.h"
#include "RenderJobs.h"
#include "SystemCheck.h"
#include "TimelineWidget.h"
#include "panels/AudioPanel.h" // noiseModeName
#include "panels/ReframePanel.h"
#include "../core/ClipItem.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"
#include <orbis-core/audio/NoiseFilter.h> // orbiscore::voiceModesReady

void MainWindow::exportFlatVideo()
{
    if (clipSelected()) // what's shown is what's exported
        exportMediaClip(m_mediaClipId);
    else
        exportVideo(*m_timeline, 0);
}

void MainWindow::exportMediaClip(int mediaClipId)
{
    // On a timeline of its own, whatever is shown or selected meanwhile.
    Timeline own;
    if (putMediaClip(own, mediaClipId))
        exportVideo(own, mediaClipId);
}

void MainWindow::exportVideo(Timeline &timeline, int mediaClipId)
{
    if (m_exports->exporting() || timeline.isEmpty())
        return;
    const MediaClip *kept = m_project->mediaPool()->clip(mediaClipId);
    const bool clip = kept != nullptr;
    const QString clipName = clip ? kept->name : QString();
    const QString title = clip ? tr("Export “%1”").arg(clipName) : tr("Export flat video");
    // What of it is exported: a clip whole, the timeline's part if one is
    // picked on it.
    const auto partNow = [&] {
        if (!clip)
            return currentExportPart();
        ExportPart whole = exportPart(timeline, 0, 0);
        whole.scope.label = tr("Clip “%1”").arg(clipName);
        whole.scope.keylessClips.clear(); // the summary says it
        return whole;
    };
    // Checked first: without a hardware encoder the export would only fail
    // once FFmpeg opens the encoder, with its own error text.
    if (!syscheck::hwEncoderAvailable()) {
        QMessageBox box(QMessageBox::Warning, title, syscheck::hwEncoderMissingText(),
                        QMessageBox::Ok, this);
        // What each encoder lacks, for a bug report.
        box.setDetailedText(syscheck::hwEncoderReport());
        box.exec();
        return;
    }
    // Every source looked for on the disk now (the marks follow), not as last
    // checked: a missing main clip would only fail partway through, a
    // missing overlay or sound clip would be left out without a word. Either
    // way the user sorts it out first.
    recheckMissingMedia();
    if (clip && !putMediaClip(timeline, mediaClipId))
        return;
    if (!checkSourcesPresent(timeline, title, clip))
        return;

    if (exportPart(timeline, 0, 0).scope.rangeMs < 100) {
        QMessageBox::warning(this, title,
                             clip ? tr("The clip is too short to export.")
                                  : tr("The timeline is too short to export."));
        return;
    }

    // What to export is the part selected on the timeline (none: the whole
    // timeline), picked there before; the dialog shows it, and its × and
    // From / To change it while it's open.
    ExportOptionsDialog opts(partNow().scope, exportFps(timeline), m_project->output(), this);
    if (clip) {
        opts.setWindowTitle(title);
        opts.setPartOffered(false);
    }
    connect(&opts, &ExportOptionsDialog::wholeTimelineRequested, m_timelineWidget,
            &TimelineWidget::clearExportRange);
    // From / To typed in: the part on the timeline, and the end changed
    // shown in the viewport (the end's last frame for To). The whole span
    // is the whole timeline; a part shorter than the least is ignored (the
    // fields go back to the part as it is).
    connect(&opts, &ExportOptionsDialog::rangeEdited, this, [this, &opts](qint64 from, qint64 to) {
        if (to - from < TimelineWidget::kMinRangeMs) {
            opts.setScope(currentExportPart().scope);
            return;
        }
        const ExportPart was = currentExportPart();
        if (from <= 0 && to >= was.scope.totalMs)
            m_timelineWidget->clearExportRange();
        else
            m_timelineWidget->setExportRange(from, to);
        const qint64 wasFrom = was.scope.whole ? 0 : was.fromMs;
        emit m_timelineWidget->seekRequested(from != wasFrom ? from : std::max(from, to - 1));
    });
    const QMetaObject::Connection follow =
        connect(m_timelineWidget, &TimelineWidget::exportRangeChanged, &opts,
                [this, &opts] { opts.setScope(currentExportPart().scope); });
    const int answer = opts.exec();
    disconnect(follow);
    if (answer != QDialog::Accepted)
        return;
    opts.rememberQuality();

    // The clip again as it is now: a measurement may have come in while the
    // dialog was open.
    if (clip && !putMediaClip(timeline, mediaClipId))
        return;
    const ExportPart part = partNow();
    if (part.first < 0)
        return;
    const int nclips = timeline.count();
    const double fps = exportFps(timeline);

    // A clip with the privacy blur on is only exported once all of it that
    // shows has been scanned for plates: its trimmed range, and the footage
    // past it that a transition plays. Asked: the clips the part takes
    // something of, and a clip beside it only for the footage a transition
    // reaching into the part plays of it (past its trim).
    struct Shown {
        const ClipItem *clip;
        qint64 fromMs, toMs;
    };
    QVector<Shown> shown;
    for (int i = part.first; i <= part.last; ++i) {
        const ClipItem &c = timeline.clipAt(i);
        qint64 from = c.trimInMs, to = c.trimOutMs;
        timeline.shownSourceRange(c.id, from, to);
        shown.push_back({&c, from, to});
    }
    if (!part.scope.whole) {
        // The transition at a cut, if it plays footage past the trims and
        // reaches into [fromMs, toMs).
        const auto reaching = [&](int leftIndex) -> const Transition * {
            const Transition *t = timeline.transitionAfter(timeline.clipAt(leftIndex).id);
            if (!t || !t->usesHandles())
                return nullptr;
            const Timeline::TransitionSpan sp = timeline.transitionSpan(*t);
            return sp.plays() && sp.endMs() > part.fromMs && sp.startMs() < part.toMs ? t : nullptr;
        };
        if (part.first > 0 && reaching(part.first - 1)) {
            const ClipItem &c = timeline.clipAt(part.first - 1);
            qint64 from = c.trimInMs, to = c.trimOutMs;
            timeline.shownSourceRange(c.id, from, to);
            shown.push_back({&c, c.trimOutMs, to}); // its tail, past the out-point
        }
        if (part.last + 1 < nclips && reaching(part.last)) {
            const ClipItem &c = timeline.clipAt(part.last + 1);
            qint64 from = c.trimInMs, to = c.trimOutMs;
            timeline.shownSourceRange(c.id, from, to);
            shown.push_back({&c, from, c.trimInMs}); // its head, before the in-point
        }
    }
    for (const Shown &sh : shown)
        if (const QString why = m_privacy.blocker(*sh.clip, sh.fromMs, sh.toMs); !why.isEmpty()) {
            QMessageBox::warning(this, title, why);
            return;
        }
    {
        QStringList stale;
        for (const Shown &sh : shown)
            if (const QString w = m_privacy.staleness(*sh.clip, sh.fromMs, sh.toMs, true);
                !w.isEmpty())
                stale << w;
        if (!confirmStalePrivacy(title, stale))
            return;
    }

    // A voice mode that can't run here: the clip's sound goes out with its
    // background noise. Asked for the clips whose sound the part plays; the
    // user may want it anyway.
    if (const auto voiced = renderjobs::voiceModeClips(timeline, part.fromMs, part.toMs);
        !voiced.empty()) {
        std::string why;
        if (!orbiscore::voiceModesReady(&why)) {
            const QString reason = QString::fromStdString(why);
            QString text;
            if (voiced.size() == 1) {
                text = tr("“%1” uses “%2”, which can't run on this computer (%3). Its audio will "
                          "be exported without it.")
                           .arg(voiced[0].first, noiseModeName(voiced[0].second), reason);
            } else {
                QStringList clips;
                for (const auto &[name, mode] : voiced)
                    clips << tr("“%1” (%2)").arg(name, noiseModeName(mode));
                clips.removeDuplicates();
                text = tr("These clips use a voice mode, which can't run on this computer (%1): "
                          "%2. Their audio will be exported without it.")
                           .arg(reason, clips.join(QStringLiteral(", ")));
            }
            QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Cancel, this);
            QPushButton *go = box.addButton(tr("Export anyway"), QMessageBox::AcceptRole);
            box.setDefaultButton(QMessageBox::Cancel);
            box.exec();
            if (box.clickedButton() != go)
                return;
        }
    }

    const QString path =
        askOutputPath(title, renderjobs::suggestedExportPath(m_project->filePath(), clipName),
                      tr("MP4 video (*.mp4)"), QStringLiteral("mp4"));
    if (path.isEmpty())
        return;

    ReframeExportController::Request req;
    req.outPath = path;
    req.fps = fps;
    req.outWidth = opts.outWidth();
    req.outHeight = opts.outHeight();
    req.h265 = opts.h265();
    req.tenBit = opts.tenBit();
    req.bitrateKbps = opts.bitrateKbps();
    req.fromMs = part.fromMs;
    req.toMs = part.toMs;

    // Per clip: the reframe track and the built stabilizer; the export samples
    // both per decoded frame at its own source time.
    for (int i = 0; i < nclips; ++i)
        req.clips.push_back(renderjobs::clipJob(timeline.clipAt(i), timeline, m_privacy, tracks()));
    req.mix = renderjobs::mixClips(timeline); // the audio tracks
    // The overlay tracks, over the flat main clips.
    // Their GPS and motion read on the export's thread (some may still be
    // being read: seconds for a long take on a card).
    const renderjobs::FieldSources fields = fieldSources(true);
    req.insets = renderjobs::insetJobs(timeline, req.outWidth, req.outHeight, m_privacy, fields);
    req.overlayReadings = fields.late;

    // The export opens its own NativeStitchSource (on the shared decode
    // device) -- pause playback so the two stitch pipelines don't contend
    // for the GPU.
    QMetaObject::invokeMethod(m_controller, &PlaybackController::pause);
    // ... and give it room on the graphics card for its own clip.
    makeGpuRoomForJob();

    m_exports->startExport(req);
}

double MainWindow::exportFps(const Timeline &timeline) const
{
    // One output frame rate for the whole timeline: the project's (Project
    // Settings), or clip 0's when it's "match first clip". Each clip is
    // conformed to it -- frames dropped or repeated by source time, at the
    // clip's speed (ReframeExportController).
    return m_project->output().effectiveFps(timeline.clipAt(0).fps);
}

MainWindow::ExportPart MainWindow::currentExportPart() const
{
    return m_timelineWidget->hasExportRange()
               ? exportPart(*m_timeline, m_timelineWidget->exportRangeFromMs(),
                            m_timelineWidget->exportRangeToMs())
               : exportPart(*m_timeline, 0, 0);
}

MainWindow::ExportPart MainWindow::exportPart(const Timeline &tl, qint64 fromMs, qint64 toMs)
{
    // The clips the part takes something of, and what they hold.
    ExportPart part;
    const bool whole = toMs <= fromMs;
    part.fromMs = whole ? 0 : fromMs;
    part.toMs = whole ? 0 : toMs;
    ExportOptionsDialog::Scope &sc = part.scope;
    sc.whole = whole;
    qint64 atMs = 0;
    for (int i = 0; i < tl.count(); ++i) {
        const ClipItem &c = tl.clipAt(i);
        const qint64 endMs = atMs + c.timelineDurationMs();
        if (whole || (endMs > fromMs && atMs < toMs)) {
            if (part.first < 0)
                part.first = i;
            part.last = i;
            ++sc.clipCount;
            sc.keyCount += c.reframe.count();
            if (c.reframe.isEmpty()) {
                const qint64 s = atMs / 1000;
                sc.keylessClips << tr("%1 · %2 (at %3:%4)")
                                       .arg(i + 1)
                                       .arg(QFileInfo(c.sourcePath).fileName().toHtmlEscaped())
                                       .arg(s / 60, 2, 10, QLatin1Char('0'))
                                       .arg(s % 60, 2, 10, QLatin1Char('0'));
            }
        }
        atMs = endMs;
    }
    sc.totalMs = atMs;
    sc.fromMs = part.fromMs;
    sc.toMs = part.toMs;
    if (whole) {
        sc.rangeMs = atMs;
        sc.label = tr("Whole timeline");
    } else {
        sc.rangeMs = toMs - fromMs;
        // mm:ss (h:mm:ss from an hour), as the timeline's ruler.
        const qint64 secs = (sc.rangeMs + 500) / 1000;
        const QString len = secs >= 3600 ? QStringLiteral("%1:%2:%3")
                                               .arg(secs / 3600)
                                               .arg(secs / 60 % 60, 2, 10, QLatin1Char('0'))
                                               .arg(secs % 60, 2, 10, QLatin1Char('0'))
                                         : QStringLiteral("%1:%2")
                                               .arg(secs / 60, 2, 10, QLatin1Char('0'))
                                               .arg(secs % 60, 2, 10, QLatin1Char('0'));
        sc.label = tr("Part of the timeline, %1").arg(len);
    }
    return part;
}

ReframeExportController::ClipJob MainWindow::exportJobFor(const ClipItem &c) const
{
    // (Clip mode's selected clip: on its own timeline.)
    const Timeline &t = m_clipTimeline->clipById(c.id) ? *m_clipTimeline : *m_timeline;
    return renderjobs::clipJob(c, t, m_privacy, tracks());
}

bool MainWindow::checkSourcesPresent(const Timeline &timeline, const QString &title, bool clip)
{
    using renderjobs::MissingFor;
    const QStringList missing =
        renderjobs::missingSourceLines(timeline, MissingFor::Export, m_project->mediaPool());
    if (missing.isEmpty())
        return true;
    // (The advice for an export is about the timeline's clips.)
    renderjobs::showMissingMedia(
        this, title,
        clip ? tr("The clip can't be exported: these source files are missing.")
             : tr("The timeline can't be exported: these source files are missing."),
        missing,
        renderjobs::missingMediaAdvice(timeline, clip ? MissingFor::Timeline : MissingFor::Export));
    return false;
}

void MainWindow::updateExportEnabled()
{
    const bool clip = clipSelected();
    m_exportAction->setEnabled(!m_exports->exporting() &&
                               (clip || (m_timeline->count() > 0 && m_fps > 0.0)));
    m_exportAction->setText(clip ? tr("&Export selected clip…") : tr("&Export flat video…"));
}

void MainWindow::updateScreenshotEnabled()
{
    // Of what the viewport shows: the timeline, or the file previewed (an
    // audio file has no picture) or the clip of it selected.
    const MediaItem *file = m_project->mediaPool()->item(m_sourcePath);
    const bool picture = previewing() ? file && file->kind != MediaItem::Kind::Audio
                                      : m_timeline->count() > 0 && m_fps > 0.0;
    const bool on = !m_exports->savingStill() && !m_exports->exporting() && picture;
    m_screenshotAction->setEnabled(on);
    m_playerBar->setScreenshotEnabled(on);
    // While tracking, the button is the Stop control.
    m_reframePanel->setTrackEnabled(
        trackingRunning() ||
        (!m_exports->exporting() && (clipSelected() || (m_timeline->count() > 0 && m_fps > 0.0))));
}

void MainWindow::takeScreenshot()
{
    if (m_exports->savingStill() || m_exports->exporting())
        return;
    // The timeline, at its playhead; or what's previewed as the only clip of
    // a timeline: without the overlays, named after the clip or the file.
    const Timeline *from = m_timeline;
    Timeline own;
    int clipId = m_clipId;
    qint64 sourceMs = m_lastPositionMs;
    qint64 fromMs = std::max<qint64>(0, m_lastTimelineMs);
    QString name;
    if (previewing()) {
        const MediaItem *file = m_project->mediaPool()->item(m_sourcePath);
        if (!file || file->kind == MediaItem::Kind::Audio)
            return;
        from = &own;
        name = QFileInfo(m_sourcePath).completeBaseName();
        if (const MediaClip *kept = m_project->mediaPool()->clip(m_mediaClipId)) {
            from = m_clipTimeline;
            name = kept->name;
            clipId = playheadClipId();
        } else if (m_sourceClip) {
            clipId = own.insertClipItem(0, *m_sourceClip);
        } else {
            clipId = own.appendClip(m_sourcePath, file->durationMs, file->fps, file->width,
                                    file->height, 0, true);
        }
        sourceMs = m_sourcePositionMs;
        fromMs = m_shownPositionMs;
    }
    const ClipItem *c = from->clipById(clipId);
    if (!c)
        return;
    const qint64 frameMs = c->fps > 0.0 ? std::llround(1000.0 / c->fps) : 0;
    // At a clip's end the viewport shows its last frame.
    sourceMs = std::max(c->trimInMs, std::min(sourceMs, c->trimOutMs - frameMs));
    if (const QString why = m_privacy.blocker(*c, sourceMs, sourceMs); !why.isEmpty()) {
        QMessageBox::warning(this, tr("Screenshot"), why);
        return;
    }
    // In a transition, the other clip shows too: past its trim.
    for (const renderjobs::TransitionLayer &l : renderjobs::transitionLayers(*from)) {
        if (l.clipIndex < 0)
            continue; // black
        const ClipItem &o = from->clipAt(l.clipIndex);
        const qint64 end = l.startMs + std::llround((l.trimOutMs - l.trimInMs) / o.speed);
        if (fromMs < l.startMs || fromMs >= end)
            continue;
        const qint64 at = l.trimInMs + std::llround((fromMs - l.startMs) * o.speed);
        if (const QString why = m_privacy.blocker(o, at, at); !why.isEmpty()) {
            QMessageBox::warning(this, tr("Screenshot"), why);
            return;
        }
    }
    // A frame either side: the playhead's time is not the shown frame's.
    if (const QString w = m_privacy.staleness(*c, sourceMs - frameMs, sourceMs + frameMs, true);
        !confirmStalePrivacy(tr("Screenshot"), w.isEmpty() ? QStringList() : QStringList{w}))
        return;

    // Captured before the save dialog, so a playing timeline doesn't move the
    // frame on: the export's view of the clip, looked at through whatever the
    // viewport shows now -- the sampled reframe path, or a free look / drag.
    // A split clip: every pane as the viewport shows it, the active one's
    // view being the viewport's own.
    ExportRunner::Still still;
    still.job = renderjobs::clipJob(*c, *from, m_privacy, tracks());
    std::array<view::Pose, pane::kMaxPanes> shown;
    m_viewport->PanePoses(shown.data());
    still.pose = shown[0];
    if (still.job.split.isSplit())
        still.job.panePoseAt = [shown](qint64, int pane, view::Pose &pose) {
            if (pane >= 0 && pane < pane::kMaxPanes)
                pose = shown[size_t(pane)];
        };
    still.sourceMs = sourceMs;
    still.timelineMs = fromMs;
    still.fps = exportFps(*from);
    still.width = m_project->output().width;
    still.height = m_project->output().height;

    const QString path =
        askOutputPath(tr("Save screenshot"),
                      renderjobs::suggestedScreenshotPath(m_project->filePath(), c->sourcePath,
                                                          still.timelineMs, name),
                      tr("PNG image (*.png)"), QStringLiteral("png"));
    if (path.isEmpty() || m_exports->savingStill() || m_exports->exporting())
        return;
    still.path = path;

    m_editToolbar->showNotice(tr("Saving screenshot…"), true);
    // The overlays showing at the playhead, composited like the export does.
    const renderjobs::FieldSources fields =
        from == m_timeline ? fieldSources(true) : renderjobs::FieldSources();
    still.insets = renderjobs::insetJobs(*from, still.width, still.height, m_privacy, fields);
    still.overlayReadings = fields.late; // read on its thread, as the export's
    // Room on the graphics card for the still's own stitch.
    makeGpuRoomForJob();
    m_exports->startStill(std::move(still));
}
