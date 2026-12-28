// MainWindow's preview of a file from the Media tab: the file plays in the
// viewport in the timeline's place, with its own sound, so takes can be
// watched and looked around in before they go on the timeline. Playback
// keeps the timeline meanwhile (PlaybackController / AudioPlayer
// showSource) and shows it again, where it was, when the preview ends.

#include "MainWindow.h"

#include <QApplication>
#include <QFileInfo>

#include <algorithm>
#include <cmath>

#include "AudioPlayer.h"
#include "ClipFactsCache.h"
#include "ClipMeasurements.h"
#include "ClipModeWidget.h"
#include "EditToolbar.h"
#include "InsetFeed.h"
#include "MediaPoolPanel.h"
#include "PlaybackController.h"
#include "PlayerBar.h"
#include "RenderJobs.h"
#include "TimelineWidget.h"
#include "panels/MediaInfoPanel.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

namespace {

// A flat video's or an audio file's stand-in picture rate when the file
// doesn't say (the length is what matters: the picture is a layer, or none).
constexpr double kDefaultSourceFps = 30.0;

} // namespace

void MainWindow::previewMedia(const QString &path)
{
    if (path.isEmpty())
        return;
    if (path == m_sourcePath) {
        QMetaObject::invokeMethod(m_controller, "togglePlay", Qt::QueuedConnection);
        return;
    }
    if (showSource(path))
        QMetaObject::invokeMethod(m_controller, "play", Qt::QueuedConnection);
}

ClipItem MainWindow::videoAsClip(const QString &path)
{
    const MediaItem *m = m_project->mediaPool()->item(path);
    if (!m)
        return {};
    // Stitched with the file's own settings (its camera's until it has
    // some), and stabilized and graded with its own; until it has them, as it
    // would be if it went on at the end of the timeline: the nearest 360
    // clip's stabilization (Off with none). The lens guard profiles are read
    // now if they aren't in yet, as the timeline reads them when a file goes
    // on.
    ClipItem c = m_timeline->newClip(m_timeline->count(), path, m->durationMs, m->fps, m->width,
                                     m->height, false, m_clipFacts->factsNow(path).lensGuards);
    c.sourceStitch = m_project->fileStitch(path);
    c.measured = m_project->fileMeasured(path); // measured in an earlier preview, say
    c.sourceGaps = m->gaps();
    c.id = PlaybackController::kSourceClipId;
    if (m->settings) {
        c.stabilization = m->settings->stabilization;
        c.color = m->settings->color;
    }
    return c;
}

bool MainWindow::showSource(const QString &path)
{
    const MediaItem *m = m_project->mediaPool()->item(path);
    if (!m || m->missing || m->durationMs <= 0)
        return false;
    // A box being drawn is for the timeline's picture.
    if (m_trackSelecting)
        setTrackSelecting(false);
    if (m_plateSelecting)
        setPlateSelecting(false);

    // The file as it would play on a timeline of its own: its sound (and a
    // flat video's picture, a full-frame layer) from that timeline, the way
    // the main timeline's are made.
    Timeline own;
    PlaybackController::Segment seg;
    seg.sourcePath = path;
    seg.outMs = m->durationMs;
    seg.sourceDurationMs = m->durationMs;
    seg.fps = m->fps > 0.0 ? m->fps : kDefaultSourceFps;
    seg.clipId = PlaybackController::kSourceClipId;
    QList<PlaybackController::Segment> segments;
    std::vector<InsetFeed::Clip> insets;
    QList<qint64> marks;
    std::optional<ClipItem> clip;
    switch (m->kind) {
    case MediaItem::Kind::Clip360:
        clip = videoAsClip(path);
        segments = segmentsOf(*clip);
        own.insertClipItem(0, *clip, audioStreamCount(path));
        marks = m_clipFacts->factsNow(path).highlightMs;
        break;
    case MediaItem::Kind::Video: {
        seg.flat = true;
        own.appendClip(path, m->durationMs, m->fps, m->width, m->height, audioStreamCount(path),
                       true);
        const OutputSettings &out = m_project->output();
        insets = renderjobs::insetFeed(own, out.width, out.height, m_privacy);
        break;
    }
    case MediaItem::Kind::Audio:
        seg.flat = true; // no picture
        own.addAudioClip(own.addTrack(Track::Kind::Audio), path, m->durationMs, 0);
        break;
    }
    if (segments.isEmpty())
        segments = {seg};

    if (!previewing())
        m_sourceSavedPose = m_viewport->Pose();
    m_sourcePath = path;
    m_sourceFps = seg.fps;
    m_sourceDurationMs = m->durationMs;
    m_sourceMarks = marks;
    m_sourcePositionMs = m_shownPositionMs = 0;
    if (clipSelected())
        m_leavingClip = *shownClip();
    m_mediaClipId = 0; // the file, not a clip of it
    m_edgeDrag = false;
    m_sourceClip = clip;
    m_shownAs = clip;
    m_sourceMix = renderjobs::mixClips(own);
    // A 360 file is measured while it's shown, after a moment (seam,
    // lens colour, sync), as the timeline's are.
    m_measurements->setPreviewPath(clip ? path : QString());
    pushSeamCorrection();
    ensureStabilizers(); // before its first frame is shown
    updateFrameViews();  // its grade, likewise
    QMetaObject::invokeMethod(m_controller,
                              [ctrl = m_controller, segments, insets, epoch = ++m_sourceEpoch] {
                                  ctrl->showSource(segments, insets, 0, epoch);
                              });
    m_audioPlayer->showSource(segments, m_sourceMix);
    m_playerBar->setSource(QFileInfo(path).fileName());
    m_playerBar->setFrameRate(seg.fps);
    m_playerBar->setCuts({});
    showSourceMarks();
    m_mediaPanel->setPreview(path, false);
    showMediaInfo(path, true);
    showClipModeUi(inClipMode());
    if (inClipMode())
        m_clipModeWidget->setVideo(QFileInfo(path).fileName(), m->durationMs, seg.fps);
    refreshClipPanels(); // the file's own settings, or the timeline clip's still
    refreshClipStrip();
    updateSeamStatus();
    updateSyncStatus();
    updateScreenshotEnabled();
    return true;
}

void MainWindow::reshowSource()
{
    if (clipSelected()) {
        reshowClip();
        return;
    }
    const QString path = m_sourcePath;
    const qint64 at = m_sourcePositionMs;
    const bool playing = m_playing;
    const view::Pose pose = m_viewport->Pose();
    if (!showSource(path))
        return;
    m_viewport->SetPose(pose);
    seekSource(at, false);
    if (playing)
        QMetaObject::invokeMethod(m_controller, "play", Qt::QueuedConnection);
}

void MainWindow::leaveSource()
{
    if (!previewing() || m_stayInSource)
        return;
    if (clipSelected())
        m_leavingClip = *shownClip(); // its frames may still be on their way
    m_mediaClipId = 0;
    m_edgeDrag = false;
    m_shownAs.reset();
    showClipModeUi(false);
    m_frameViews.keepView(m_clipId); // as it was left
    m_sourcePath.clear();
    m_sourceMarks.clear();
    m_sourceClip.reset();
    m_measurements->setPreviewPath(QString());
    updateFrameViews();
    publishStabilizer();
    updateReadProgress();
    QMetaObject::invokeMethod(m_controller, &PlaybackController::showTimeline);
    m_audioPlayer->showTimeline();
    // The view the timeline was left with; its frames bring their own
    // stabilization, grade and panes again.
    m_viewport->SetPose(m_sourceSavedPose);
    applyStabilization(m_lastPositionMs);
    m_playerBar->setSource(QString());
    m_playerBar->setMarks({}, 0);
    updatePlayerBar();
    m_mediaPanel->setPreview(QString(), false);
    m_mediaPanel->setPreviewClip(0);
    if (!editClip())
        m_mediaInfoPanel->setNoClip();
    refreshClipPanels(); // the timeline clip's again
    syncReframePanel();
    refreshTimelineWidget();
    updateSeamStatus();
    updateSyncStatus();
    updateScreenshotEnabled();
    // Space in the Media list previews its file: back on the timeline, it
    // plays the timeline.
    if (m_mediaPanel->isAncestorOf(QApplication::focusWidget()))
        m_timelineWidget->setFocus();
}

void MainWindow::seekSource(qint64 sourceMs, bool pause)
{
    seekShown(m_shownAs ? m_shownAs->localAtSourceMs(sourceMs) : sourceMs, pause);
}

void MainWindow::seekShown(qint64 shownMs, bool pause)
{
    shownMs = std::clamp<qint64>(shownMs, 0,
                                 m_shownAs ? m_shownAs->timelineDurationMs() : m_sourceDurationMs);
    if (pause && m_playing)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_controller, "seekSource", Qt::QueuedConnection,
                              Q_ARG(qint64, shownMs));
    shownMovedTo(shownMs);
}

void MainWindow::scrubSource(qint64 sourceMs)
{
    const qint64 to = m_shownAs ? m_shownAs->localAtSourceMs(sourceMs) : sourceMs;
    const qint64 end = m_shownAs ? m_shownAs->timelineDurationMs() : m_sourceDurationMs;
    QMetaObject::invokeMethod(m_controller, "scrubSource", Qt::QueuedConnection,
                              Q_ARG(qint64, std::clamp<qint64>(to, 0, end)));
}

void MainWindow::shownMovedTo(qint64 shownMs)
{
    m_shownPositionMs = shownMs;
    m_sourcePositionMs = m_shownAs ? m_shownAs->sourceAtLocalMs(shownMs) : shownMs;
    m_playerBar->setPosition(shownMs);
    if (!inClipMode())
        return;
    m_clipModeWidget->setPosition(m_sourcePositionMs);
    if (!clipSelected() || m_viewportDragging)
        return;
    if (!m_playing) // playing, each frame brings its own view
        applySampledPose(m_sourcePositionMs);
    syncReframePanel();
}

bool MainWindow::refuseKeysInPreview()
{
    if (!previewing() || clipSelected())
        return false;
    m_editToolbar->showNotice(
        inClipMode()
            ? tr("A file previewed takes no keyframes: select a clip of it, or start one with I.")
            : tr("A file previewed takes no keyframes: go back to the timeline (Esc) first."));
    return true;
}

bool MainWindow::stepSource(SourceStep step, int direction)
{
    if (!previewing())
        return false;
    if (clipSelected()) { // as on the timeline, in its own
        const Timeline &t = *m_clipTimeline;
        const qint64 from = m_shownPositionMs;
        switch (step) {
        case SourceStep::Frame:
            seekShown(t.stepFrames(from, direction), true);
            break;
        case SourceStep::Second:
            seekShown(from + direction * 1000, false);
            break;
        case SourceStep::Edge:
            seekShown(direction < 0 ? 0 : t.totalDurationMs(), false);
            break;
        case SourceStep::Mark:
            seekShown(
                t.adjacentMark(from, direction, [this](const QString &) { return m_sourceMarks; }),
                false);
            break;
        case SourceStep::Key:
            seekShown(t.adjacentKey(from, direction, 0, m_viewport->ActivePane()), false);
            break;
        }
        return true;
    }
    const qint64 at = m_sourcePositionMs;
    switch (step) {
    case SourceStep::Frame: {
        // As Timeline::stepFrames does in a clip: the frame shown at `at`
        // (the one starting last by then), and the start of the one wanted.
        const double period = 1000.0 / m_sourceFps;
        const qint64 k = qint64(std::ceil((at - 1) / period - 1e-6)) + direction;
        seekSource(qint64(std::ceil(double(k) * period - 1e-6)), true);
        break;
    }
    case SourceStep::Second:
        seekSource(at + direction * 1000, false);
        break;
    case SourceStep::Edge:
        seekSource(direction < 0 ? 0 : m_sourceDurationMs, false);
        break;
    case SourceStep::Mark: {
        // A mark within a frame of the playhead is the one it's on.
        const qint64 near = std::llround(1000.0 / m_sourceFps / 2);
        qint64 to = -1;
        const MediaItem *m = m_project->mediaPool()->item(m_sourcePath);
        for (const highlight::Mark &mark :
             m ? m->shownMarks(m_sourceMarks) : QList<highlight::Mark>()) {
            const qint64 t = mark.sourceMs;
            if (direction > 0 && t > at + near && (to < 0 || t < to))
                to = t;
            if (direction < 0 && t < at - near && (to < 0 || t > to))
                to = t;
        }
        if (to >= 0)
            seekSource(to, false);
        break;
    }
    case SourceStep::Key: // a file has none
        break;
    }
    return true;
}

void MainWindow::showSourceMarks()
{
    const MediaItem *m = previewing() ? m_project->mediaPool()->item(m_sourcePath) : nullptr;
    if (!m) {
        m_playerBar->setMarks({}, 0);
        return;
    }
    if (const ClipItem *c = clipSelected() ? shownClip() : nullptr) {
        // The clip's own, where they play in it.
        QList<highlight::Mark> marks;
        for (highlight::Mark mark : c->shownMarks(m_sourceMarks))
            if (mark.sourceMs >= c->trimInMs && mark.sourceMs <= c->trimOutMs) {
                mark.sourceMs = c->localAtSourceMs(mark.sourceMs);
                marks.append(mark);
            }
        const auto hiddenHere = [&](qint64 t) { return c->hiddenMarks.contains(t); };
        m_playerBar->setMarks(
            marks, int(std::count_if(m_sourceMarks.begin(), m_sourceMarks.end(), hiddenHere)));
        return;
    }
    int hidden = 0;
    for (const qint64 t : std::as_const(m_sourceMarks))
        hidden += m->hiddenMarks.contains(t);
    m_playerBar->setMarks(m->shownMarks(m_sourceMarks), hidden);
}

void MainWindow::undoRedoKeepingSource(const std::function<void()> &step)
{
    const QString path = m_sourcePath;
    const qint64 at = m_sourcePositionMs;
    const bool playing = m_playing;
    const view::Pose pose = m_viewport->Pose();
    const int selected = m_mediaClipId;
    step(); // rebuilds the project: the timeline is shown again
    if (path.isEmpty() || !m_project->lastStepOnlyMedia() || !showSource(path))
        return;
    m_viewport->SetPose(pose);
    if (const MediaClip *clip = m_project->mediaPool()->clip(selected)) {
        // The clip is shown from there, within its trim as it is now.
        m_sourcePositionMs = std::clamp(at, clip->clip.trimInMs, clip->clip.trimOutMs);
        m_frameViews.keepView(shownIdOf(selected));
        selectMediaClip(selected);
    } else {
        seekSource(at, false);
    }
    if (playing)
        QMetaObject::invokeMethod(m_controller, "play", Qt::QueuedConnection);
}

const ClipItem *MainWindow::settingsClip() const
{
    if (editingSourceSettings())
        return &*m_sourceClip;
    return editClip();
}

void MainWindow::setSourceStabilization(const orbiscore::StabConfig &stab)
{
    if (editingSourceSettings())
        m_project->mediaPool()->setSettings(m_sourcePath, {stab, m_sourceClip->color});
}

void MainWindow::setSourceGrade(const ColorGrade &grade)
{
    if (editingSourceSettings())
        m_project->mediaPool()->setSettings(m_sourcePath, {m_sourceClip->stabilization, grade});
}

void MainWindow::sourceSettingsChanged()
{
    if (!editingSourceSettings())
        return;
    const MediaItem *m = m_project->mediaPool()->item(m_sourcePath);
    if (!m || !m->settings)
        return; // none of its own yet: shown as a new clip would be
    if (m_sourceClip->stabilization == m->settings->stabilization &&
        m_sourceClip->color == m->settings->color)
        return;
    m_sourceClip->stabilization = m->settings->stabilization;
    m_sourceClip->color = m->settings->color;
    updateFrameViews();
    applyColorGrade(*m_sourceClip); // the frame on screen, now
    ensureStabilizers();
    applyStabilization(m_sourcePositionMs);
    syncColourPanel();
    syncStabilizationPanel();
}

void MainWindow::updateFrameViews()
{
    m_frameViews.update(*m_timeline, editingSourceSettings() ? &*m_sourceClip : nullptr,
                        clipsBesideTimeline());
}
