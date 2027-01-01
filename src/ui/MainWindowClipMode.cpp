// MainWindow's clip mode: a 360 video previewed from the Media tab, and the
// clips cut from it (MediaClip, in the media pool). The strip in the
// timeline's place shows them (ClipModeWidget). With none selected the
// preview is the video (MainWindowSource.cpp).
//
// The clip selected is put on a timeline of its own, m_clipTimeline, which
// plays in the main one's place and is what the sidebar and the editing keys
// edit (editTimeline()): every section works on it as on a timeline clip, and
// the picture is the clip as it exports. The pool's clip is the one that
// counts. Every edit goes back into it at once (keepShownClip), which makes
// it saved and undoable, and the timeline is made again from it when it
// changes some other way: an undo, its file's stitch settings, a measurement.

#include "MainWindow.h"

#include <QFileInfo>
#include <QInputDialog>
#include <QMenu>
#include <QScopedValueRollback>
#include <QSignalBlocker>

#include <algorithm>

#include "AudioPlayer.h"
#include "ClipFactsCache.h"
#include "ClipMeasurements.h"
#include "ClipModeWidget.h"
#include "EditToolbar.h"
#include "ExportRunner.h"
#include "MediaPoolPanel.h"
#include "PlayerBar.h"
#include "RenderJobs.h"
#include "SettingsSidebar.h"
#include "SpeedMenu.h"
#include "Theme.h"
#include "TimelineWidget.h"
#include "panels/ReframePanel.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

namespace {

// The ids on m_clipTimeline: a block per clip, far above any the project's
// timeline gives. What's looked up per clip while it plays (view,
// stabilization, blur) holds both timelines' clips together, so a frame still
// on its way when another is shown can't get that one's; and a job started on
// a clip finds it by its id later, shown or not.
constexpr int kFirstId = 1 << 30;
constexpr int kIdsPerClip = 16; // the clip and its sound

// What a clip's key lane shows of its camera's path.
keylane::Keys keysOf(const ReframeTrack &track)
{
    keylane::Keys out;
    for (const ReframeKey &k : track.keys()) {
        out.ms.push_back(k.timeMs);
        out.group.push_back(k.group);
    }
    for (const int g : track.groupIds())
        for (const OffsetKey &k : track.groupOffsetKeys(g)) {
            out.offsetMs.push_back(k.timeMs);
            out.offsetGroup.push_back(g);
        }
    return out;
}

int mediaClipIdOf(int clipId) { return clipId >= kFirstId ? (clipId - kFirstId) / kIdsPerClip : 0; }

} // namespace

int MainWindow::shownIdOf(int mediaClipId) { return kFirstId + mediaClipId * kIdsPerClip; }

void MainWindow::setupClipMode()
{
    m_clipTimeline = new Timeline(this);
    // First of all that listens: the others may read the pool's clip.
    const auto keep = [this] { keepShownClip(); };
    connect(m_clipTimeline, &Timeline::clipTrimChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipSpeedChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipReframeChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipColorChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipEffectsChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipStabilizationChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipPrivacyChanged, this, keep);
    connect(m_clipTimeline, &Timeline::clipMarksChanged, this, keep);
    connect(m_clipTimeline, &Timeline::tracksChanged, this, keep);
}

void MainWindow::connectClipMode()
{
    connect(m_clipModeWidget, &ClipModeWidget::selectRequested, this,
            [this](int id) { selectMediaClip(id); });
    connect(m_clipModeWidget, &ClipModeWidget::seekRequested, this,
            [this](qint64 ms) { seekSource(ms, false); });
    connect(m_clipModeWidget, &ClipModeWidget::scrubRequested, this, &MainWindow::scrubSource);
    // An edge dragged, maybe out of the clip as it is: the whole video plays
    // as the clip meanwhile, and the trim is one edit, once it's let go.
    connect(m_clipModeWidget, &ClipModeWidget::edgeDragged, this, [this](int id, qint64 ms) {
        if (!clipSelected() || id != m_mediaClipId)
            return;
        if (!m_edgeDrag) {
            m_edgeDrag = true;
            if (m_playing)
                QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
            pushShownClip(m_sourcePositionMs);
        }
        scrubSource(ms);
    });
    connect(m_clipModeWidget, &ClipModeWidget::edgeReleased, this,
            [this](int id, bool in, qint64 ms) {
                if (!clipSelected() || id != m_mediaClipId)
                    return;
                m_edgeDrag = false;
                m_sourcePositionMs = ms; // the frame at the edge stays
                const int clipId = playheadClipId();
                const ClipItem before = *editClip();
                if (in)
                    m_clipTimeline->setClipTrimIn(clipId, ms);
                else
                    m_clipTimeline->setClipTrimOut(clipId, ms);
                if (editClip()->trimInMs == before.trimInMs &&
                    editClip()->trimOutMs == before.trimOutMs)
                    pushShownClip(ms); // nothing trimmed: the clip as it was
            });
    connect(
        m_clipModeWidget, &ClipModeWidget::menuRequested, this,
        [this](int id, const QPoint &at, qint64 keyMs) { showMediaClipMenu(id, at, true, keyMs); });

    // The Media tab's clips.
    connect(m_mediaPanel, &MediaPoolPanel::clipOpenRequested, this, &MainWindow::openMediaClip);
    connect(m_mediaPanel, &MediaPoolPanel::createClipsRequested, this, [this](const QString &path) {
        if (path != m_sourcePath)
            showSource(path);
    });
    connect(m_mediaPanel, &MediaPoolPanel::clipMenuRequested, this,
            [this](int id, const QPoint &at) { showMediaClipMenu(id, at); });
    connect(m_mediaPanel, &MediaPoolPanel::clipsAddRequested, this,
            [this](const QList<int> &ids) { addMediaClipsToTimeline(ids, m_timeline->count()); });
    connect(m_timelineWidget, &TimelineWidget::mediaClipsDropped, this,
            &MainWindow::addMediaClipsToTimeline);

    // A timeline clip made from one: to that one, at the same frame, and its
    // settings taken again.
    connect(m_timelineWidget, &TimelineWidget::clipModeRequested, this,
            [this](int clipId, qint64 sourceMs) {
                const ClipItem *c = m_timeline->clipById(clipId);
                const int id = c ? c->mediaClipId : 0;
                openMediaClip(id);
                if (sourceMs >= 0 && clipSelected() && id == m_mediaClipId)
                    seekSource(sourceMs, true);
            });
    connect(m_timelineWidget, &TimelineWidget::clipUpdateRequested, this,
            [this](int clipId) { updateFromMediaClip({clipId}); });
    connect(m_timeline, &Timeline::clipNameChanged, this, &MainWindow::refreshTimelineWidget);

    // The clip shown, edited: where it plays, and what shows it. (Its
    // picture and panels follow as a timeline clip's do: the handlers of
    // those take both timelines.)
    const auto cut = [this] {
        pushShownClip(m_sourcePositionMs);
        refreshClipStrip();
        showSourceMarks();
        syncPrivacyPanel();
        m_measurements->schedule(); // the stretch whose seam is analysed
    };
    connect(m_clipTimeline, &Timeline::clipTrimChanged, this, cut);
    connect(m_clipTimeline, &Timeline::clipSpeedChanged, this, cut);
    connect(m_clipTimeline, &Timeline::clipMarksChanged, this, &MainWindow::showSourceMarks);
    connect(m_clipTimeline, &Timeline::tracksChanged, this, [this] {
        refreshAudioPanel();
        m_audioPlayer->setSourceMix(renderjobs::mixClips(*m_clipTimeline));
    });

    // The pool's clips changed otherwise: a clip made, renamed or gone, or
    // the one shown edited from elsewhere (a scan that finished).
    MediaPool *pool = m_project->mediaPool();
    connect(pool, &MediaPool::changed, this, [this, pool] {
        if (m_rebindingModel)
            return; // a load / undo: the rebind after it covers this
        if (clipSelected() && !pool->clip(m_mediaClipId))
            selectMediaClip(0);
        refreshClipStrip();
        if (!previewing())
            refreshTimelineWidget(); // what its clips' menus offer
    });
    connect(pool, &MediaPool::clipEdited, this, [this](int id) {
        if (!m_keepingClip && clipSelected() && id == m_mediaClipId)
            reshowClip();
        else if (!m_keepingClip)
            refreshClipStrip();
        if (!previewing())
            refreshTimelineWidget();
    });
}

bool MainWindow::inClipMode() const
{
    return previewing() && (clipSelected() || m_sourceClip.has_value());
}

const ClipItem *MainWindow::shownClip() const
{
    if (clipSelected())
        return m_clipTimeline->isEmpty() ? nullptr : &m_clipTimeline->clipAt(0);
    if (previewing())
        return m_sourceClip ? &*m_sourceClip : nullptr;
    return m_timeline->clipById(m_clipId);
}

QList<ClipItem> MainWindow::clipsBesideTimeline() const
{
    QList<ClipItem> out;
    if (clipSelected() && !m_clipTimeline->isEmpty())
        out << m_clipTimeline->clipAt(0);
    if (m_leavingClip && (out.isEmpty() || out.first().id != m_leavingClip->id))
        out << *m_leavingClip;
    return out;
}

bool MainWindow::putMediaClip(Timeline &timeline, int mediaClipId)
{
    const std::optional<MediaClip> c = m_project->mediaClip(mediaClipId);
    if (!c)
        return false;
    const QSignalBlocker quiet(timeline); // not an edit
    timeline.clear();
    timeline.startIdsAt(shownIdOf(mediaClipId));
    timeline.insertClipItem(0, c->clip, audioStreamCount(c->clip.sourcePath), c->sound);
    return true;
}

void MainWindow::keepShownClip()
{
    if (!clipSelected() || m_clipTimeline->isEmpty())
        return;
    const ClipItem &c = m_clipTimeline->clipAt(0);
    const QScopedValueRollback<bool> own(m_keepingClip, true);
    m_project->mediaPool()->setClip(m_mediaClipId, c, m_clipTimeline->soundOf(c.id));
}

void MainWindow::selectMediaClip(int mediaClipId, bool playOn)
{
    if (!inClipMode())
        return;
    const MediaClip *clip = m_project->mediaPool()->clip(mediaClipId);
    if (clip && clip->clip.sourcePath != m_sourcePath)
        clip = nullptr;
    const int to = clip ? clip->id : 0;
    if (to == m_mediaClipId)
        return;
    // A box being drawn was for the picture shown until now.
    if (m_trackSelecting)
        setTrackSelecting(false);
    if (m_plateSelecting)
        setPlateSelecting(false);
    if (m_playing && !playOn)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    if (clipSelected())
        m_leavingClip = *shownClip(); // its frames may still be on their way
    m_edgeDrag = false;
    m_mediaClipId = to;
    qint64 at = m_sourcePositionMs;
    if (to) {
        putMediaClip(*m_clipTimeline, to);
        m_sourceClip.reset();
        const ClipItem &c = *shownClip();
        if (at < c.trimInMs || at > c.trimOutMs)
            at = c.trimInMs;
    } else {
        m_sourceClip = videoAsClip(m_sourcePath);
    }
    showClipShown(at);
}

void MainWindow::openMediaClip(int mediaClipId)
{
    const MediaClip *c = m_project->mediaPool()->clip(mediaClipId);
    if (c && (c->clip.sourcePath == m_sourcePath || showSource(c->clip.sourcePath)))
        selectMediaClip(mediaClipId);
}

void MainWindow::reshowClip()
{
    if (!clipSelected() || !putMediaClip(*m_clipTimeline, m_mediaClipId))
        return;
    pushSeamCorrection(); // of its file, as it's measured or set now
    showClipShown(m_sourcePositionMs);
}

void MainWindow::showClipShown(qint64 sourceMs)
{
    // What its frames are looked up in, before the first one comes.
    pushBlur();
    updateFrameViews();
    ensureStabilizers();
    pushShownClip(sourceMs);
    refreshClipPanels();
    refreshClipStrip();
    showSourceMarks();
    syncReframePanel();
    updateSeamStatus();
    updateSyncStatus();
}

void MainWindow::pushShownClip(qint64 sourceMs)
{
    const ClipItem *c = inClipMode() ? shownClip() : nullptr;
    if (!c)
        return;
    m_shownAs = *c;
    if (m_edgeDrag) {
        m_shownAs->trimInMs = 0;
        m_shownAs->trimOutMs = c->sourceDurationMs;
    }
    m_sourcePositionMs = std::clamp(sourceMs, m_shownAs->trimInMs, m_shownAs->trimOutMs);
    m_shownPositionMs = m_shownAs->localAtSourceMs(m_sourcePositionMs);
    m_captureTimingOn[c->id] = StabilizerCache::captureTimingOn(*c);
    const QList<PlaybackController::Segment> segments = segmentsOf(*m_shownAs);
    QMetaObject::invokeMethod(m_controller,
                              [ctrl = m_controller, segments, at = m_shownPositionMs,
                               epoch = ++m_sourceEpoch] { ctrl->setSource(segments, at, epoch); });
    m_audioPlayer->showSource(segments,
                              clipSelected() ? renderjobs::mixClips(*m_clipTimeline) : m_sourceMix);
}

void MainWindow::refreshClipStrip()
{
    if (!inClipMode())
        return;
    QList<ClipModeWidget::Clip> clips;
    for (const MediaClip &c : m_project->mediaPool()->clipsOf(m_sourcePath))
        clips.append({c.id, c.name, c.clip.trimInMs, c.clip.trimOutMs, c.clip.reframe.isEmpty(),
                      c.clip.speed});
    m_clipModeWidget->setClips(clips);
    m_clipModeWidget->setSelected(m_mediaClipId);
    m_mediaPanel->setPreviewClip(m_mediaClipId);
    updateExportEnabled(); // a clip selected is what Export exports
    updateScreenshotEnabled();
    const ClipItem *c = clipSelected() ? shownClip() : nullptr;
    const keylane::Keys keys = c ? keysOf(c->paneTrack(paneOf(*c))) : keylane::Keys();
    m_clipModeWidget->setKeys(keys);
    m_clipModeWidget->setPosition(m_sourcePositionMs);
    m_editToolbar->setHasReframeKeys(!keys.ms.isEmpty());
    m_reframePanel->setClipUnkeyed(c && keys.ms.isEmpty());

    const QString file = QFileInfo(m_sourcePath).fileName();
    const MediaClip *kept = m_project->mediaPool()->clip(m_mediaClipId);
    m_playerBar->setSource(kept ? tr("%1 of %2").arg(kept->name, file) : file);
}

void MainWindow::showClipModeUi(bool on)
{
    m_clipModeWidget->setVisible(on);
    m_timelineWidget->setVisible(!on);
    m_editToolbar->setClipMode(on);
    if (on) // to the clip tab last open, off the ones about to be greyed out
        m_sidebar->showFor(SettingsSidebar::Selection::VideoClip);
    const QString why = tr("only on the timeline");
    for (const int tab :
         {SettingsSidebar::OverlayTab, SettingsSidebar::TitleTab, SettingsSidebar::TransitionTab})
        m_sidebar->setTabEnabled(tab, !on, why);
}

void MainWindow::inOutAtPlayhead(bool in)
{
    if (inClipMode())
        in ? startMediaClip() : endMediaClip();
    else if (previewing()) // the timeline's clip isn't the one shown
        m_editToolbar->showNotice(
            tr("Only a 360° video is cut into clips here: Esc goes back to the timeline"));
    else if (m_timeline->isEmpty())
        m_editToolbar->showNotice(
            tr("Nothing to trim: put a clip on the timeline, or preview a 360° video from the "
               "Media tab to cut clips from it"));
    else
        trimAtPlayhead(in);
}

void MainWindow::startMediaClip()
{
    const qint64 at = m_sourcePositionMs;
    if (m_sourceDurationMs - at < ClipItem::kMinTrimMs) {
        m_editToolbar->showNotice(tr("Too close to the end of the video to start a clip"));
        return;
    }
    // A step of its own to undo, however soon after an O.
    m_project->commitPendingUndoPoint();
    // From here to the video's end, with the video's own stabilization,
    // colour and marks: a copy, the clip's own from now on. No keyframe.
    ClipItem c = videoAsClip(m_sourcePath);
    if (const MediaItem *m = m_project->mediaPool()->item(m_sourcePath)) {
        c.marks = m->marks;
        c.hiddenMarks = m->hiddenMarks;
    }
    Timeline own;
    const int id = own.insertClipItem(0, c, audioStreamCount(m_sourcePath));
    own.setClipTrimIn(id, at); // on a frame, as every trim
    const int made = m_project->mediaPool()->addClip(own.clipAt(0), own.soundOf(id));
    if (!made)
        return;
    m_frameViews.keepView(shownIdOf(made));
    selectMediaClip(made, true); // playing goes on
}

void MainWindow::endMediaClip()
{
    if (!clipSelected()) {
        m_editToolbar->showNotice(tr("O ends the selected clip: click one, or start one with I"));
        return;
    }
    const qint64 at = m_sourcePositionMs;
    if (at - editClip()->trimInMs < ClipItem::kMinTrimMs) {
        m_editToolbar->showNotice(tr("Too close to the start of the clip to end it"));
        return;
    }
    m_project->commitPendingUndoPoint(); // as startMediaClip
    const int id = playheadClipId();
    // Playing, the video goes on, for the next clip. It's shown before the
    // clip is cut: the playhead would be at the cut clip's end, and playback
    // could stop there first.
    if (m_playing)
        selectMediaClip(0, true);
    editClipAnywhere(id, [&](Timeline &t) { t.setClipTrimOut(id, at); });
}

void MainWindow::showMediaClipMenu(int mediaClipId, const QPoint &globalPos, bool onStrip,
                                   qint64 keyMs)
{
    MediaPool *pool = m_project->mediaPool();
    const MediaClip *shown = pool->clip(mediaClipId);
    if (!shown)
        return;
    QMenu menu;
    menu.setObjectName(QStringLiteral("mediaClipMenu"));
    // The selected clip's keyframes first, as in a timeline clip's menu.
    keylane::Act keyAct = keylane::Act::None;
    if (onStrip && mediaClipId == m_mediaClipId) {
        keylane::MenuState keyMenu;
        keyMenu.selection = &m_clipModeWidget->keySelection();
        keyMenu.wholeGroup = m_clipModeWidget->selectedKeyGroup();
        keyMenu.keyMs = keyMs;
        keyMenu.pasteCount = int(m_copiedReframeKeys.size());
        keylane::addMenuActions(menu, keyMenu, &keyAct);
    }
    if (mediaClipId != m_mediaClipId) { // else it's being edited
        menu.addAction(tr("&Edit"), this, [this, mediaClipId] { openMediaClip(mediaClipId); });
    }
    menu.addAction(tr("&Rename…"), this, [this, pool, mediaClipId] {
        const MediaClip *c = pool->clip(mediaClipId);
        bool ok = false;
        const QString name = c ? QInputDialog::getText(this, tr("Rename clip"), tr("Name:"),
                                                       QLineEdit::Normal, c->name, &ok)
                               : QString();
        if (ok)
            pool->renameClip(mediaClipId, name);
    });
    menu.addAction(tr("D&uplicate"), this, [this, pool, mediaClipId] {
        if (const int copy = pool->duplicateClip(mediaClipId))
            selectMediaClip(copy); // (in clip mode, if it's of the video shown)
    });
    addSpeedMenu(menu, shown->clip.speed, [this, mediaClipId](double speed) {
        const int id = shownIdOf(mediaClipId);
        editClipAnywhere(id, [id, speed](Timeline &t) { t.setClipSpeed(id, speed); });
    });
    menu.addAction(tr("&Add to timeline"), this, [this, mediaClipId] {
        addMediaClipsToTimeline({mediaClipId}, m_timeline->count());
    });
    // Its copies there that are no longer the same.
    QList<int> made, differing;
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        if (c.mediaClipId != mediaClipId)
            continue;
        made << c.id;
        if (differsFromMediaClip(c))
            differing << c.id;
    }
    QAction *update = menu.addAction(differing.size() > 1
                                         ? tr("Update on the time&line (%1)").arg(differing.size())
                                         : tr("Update on the time&line"),
                                     this, [this, differing] { updateFromMediaClip(differing); });
    update->setObjectName(QStringLiteral("mediaClipUpdateAction"));
    update->setEnabled(!differing.isEmpty());
    update->setToolTip(made.isEmpty() ? tr("It isn't on the timeline")
                       : differing.isEmpty()
                           ? tr("It's the same on the timeline")
                           : tr("Give its copies on the timeline all its settings as they are now, "
                                "start and end too. Changes made to them there are replaced."));
    menu.setToolTipsVisible(true);
    QAction *save = menu.addAction(theme::icon(QStringLiteral("upload")), tr("E&xport…"), this,
                                   [this, mediaClipId] { exportMediaClip(mediaClipId); });
    save->setEnabled(!m_exports->exporting());
    menu.addSeparator();
    menu.addAction(tr("&Delete"), this, [pool, mediaClipId] { pool->removeClip(mediaClipId); });
    menu.exec(globalPos);

    if (keyAct == keylane::Act::None || mediaClipId != m_mediaClipId)
        return;
    const int clipId = playheadClipId();
    switch (keyAct) {
    case keylane::Act::None:
        break;
    case keylane::Act::CopyKey:
        copyReframeKey(clipId, keyMs);
        break;
    case keylane::Act::CopySelected:
        copyReframeKeys(clipId, selectedKeys().keys);
        break;
    case keylane::Act::Paste:
        pasteReframeKeys(clipId, playheadSourceMs());
        break;
    case keylane::Act::DeleteSelected:
        deleteSelectedClipKeys();
        break;
    case keylane::Act::Group:
        groupSelectedKeyframes();
        break;
    case keylane::Act::Ungroup:
        ungroupSelectedKeyframes();
        break;
    }
}

void MainWindow::addMediaClipsToTimeline(const QList<int> &mediaClipIds, int index)
{
    const bool cutting = inClipMode();
    const bool wasEmpty = m_timeline->isEmpty();
    int last = 0, added = 0;
    QString name;
    {
        // In clip mode the next clip is cut from the same video: it stays.
        const QScopedValueRollback<bool> stay(m_stayInSource, cutting);
        for (const int id : mediaClipIds) {
            const std::optional<MediaClip> c = m_project->mediaClip(id);
            if (!c || c->clip.mediaMissing)
                continue;
            last = m_timeline->insertClipItem(index++, c->clip,
                                              audioStreamCount(c->clip.sourcePath), c->sound);
            name = c->name;
            ++added;
        }
    }
    if (!last)
        return;
    if (wasEmpty) {
        m_clipPath = m_timeline->clipAt(0).sourcePath;
        m_fps = m_timeline->clipAt(0).fps;
        updateExportEnabled();
    }
    if (cutting) {
        m_editToolbar->showNotice(
            added == 1 ? tr("Added a copy of %1 to the end of the timeline").arg(name)
                       : tr("Added copies of %1 clips to the end of the timeline").arg(added));
    } else { // as a file added: selected, and the keys go to the timeline
        selectVideoClip(last);
        m_timelineWidget->setFocus(Qt::OtherFocusReason);
    }
}

bool MainWindow::differsFromMediaClip(const ClipItem &c) const
{
    const std::optional<MediaClip> from = m_project->mediaClip(c.mediaClipId);
    return from && m_timeline->differsFrom(c.id, from->clip, from->sound);
}

void MainWindow::updateFromMediaClip(const QList<int> &clipIds)
{
    m_project->commitPendingUndoPoint(); // a step of its own to undo
    int updated = 0;
    QString name;
    {
        const QScopedValueRollback<bool> stay(m_stayInSource, inClipMode());
        for (const int id : clipIds) {
            const ClipItem *c = m_timeline->clipById(id);
            const std::optional<MediaClip> from =
                c ? m_project->mediaClip(c->mediaClipId) : std::nullopt;
            if (!from || !m_timeline->differsFrom(id, from->clip, from->sound))
                continue;
            m_timeline->setClipFrom(id, from->clip, from->sound);
            name = from->name;
            ++updated;
        }
    }
    if (updated)
        m_editToolbar->showNotice(
            updated == 1 ? tr("Updated %1 on the timeline").arg(name)
                         : tr("Updated %1 copies of %2 on the timeline").arg(updated).arg(name));
}

bool MainWindow::refuseInClipMode(const QString &why)
{
    if (!inClipMode())
        return false;
    m_editToolbar->showNotice(why);
    return true;
}

std::optional<ClipItem> MainWindow::clipAnywhere(int clipId)
{
    if (const ClipItem *c = m_timeline->clipById(clipId))
        return *c;
    if (const std::optional<MediaClip> c = m_project->mediaClip(mediaClipIdOf(clipId))) {
        ClipItem clip = c->clip;
        clip.id = clipId;
        return clip;
    }
    return std::nullopt;
}

void MainWindow::editClipAnywhere(int clipId, const std::function<void(Timeline &)> &edit)
{
    const int kept = mediaClipIdOf(clipId);
    if (m_timeline->clipById(clipId)) {
        edit(*m_timeline);
    } else if (clipSelected() && kept == m_mediaClipId) {
        edit(*m_clipTimeline);
    } else if (Timeline own; putMediaClip(own, kept)) {
        edit(own);
        m_project->mediaPool()->setClip(kept, own.clipAt(0), own.soundOf(clipId));
    }
}

void MainWindow::goToClip(int clipId, qint64 sourceMs)
{
    if (const int i = m_timeline->indexOfId(clipId); i >= 0)
        navigateTo(m_timeline->clipToTimeline(i, m_timeline->clipAt(i).localAtSourceMs(sourceMs)),
                   true);
    else if (clipSelected() && clipId == playheadClipId())
        seekSource(sourceMs, true);
}

void MainWindow::showPlayheadInClip(int clipId, qint64 sourceMs)
{
    if (const int i = m_timeline->indexOfId(clipId); i >= 0) {
        showPlayhead(
            m_timeline->clipToTimeline(i, m_timeline->clipAt(i).localAtSourceMs(sourceMs)));
    } else if (clipSelected() && clipId == playheadClipId()) {
        m_playerBar->setPosition(editClip()->localAtSourceMs(sourceMs));
        m_clipModeWidget->setPosition(sourceMs);
    }
}
