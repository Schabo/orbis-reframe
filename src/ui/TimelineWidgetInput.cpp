#include "TimelineWidget.h"

#include "Theme.h"
#include "TimelineWidgetLayout.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QUrl>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <climits>
#include <cmath>

#include "../core/ClipEffects.h" // fx::kMimeType
#include "../core/MediaPool.h"   // media::extensions
#include "../core/Title.h"       // title::kMimeType
#include "../core/Transition.h"  // Transition::kMimeType

// The timeline's input: files dropped on it, the mouse (select, seek, trim,
// move, reorder, scrub, scroll near the edges), renaming a track, tooltips
// and the right-click menus.

using namespace timelinelayout;

QStringList TimelineWidget::droppableFiles(const QMimeData *mime, DropKind kind)
{
    // Flat video for an overlay or the main track (dropTo decides which);
    // 360 clips (the master, not the .lrv proxy) for the main track.
    const QStringList &ext =
        media::extensions(kind == DropKind::Clip      ? MediaItem::Kind::Clip360
                          : kind == DropKind::Overlay ? MediaItem::Kind::Video
                                                      : MediaItem::Kind::Audio);
    QStringList out;
    if (!mime || !mime->hasUrls())
        return out;
    for (const QUrl &u : mime->urls())
        if (u.isLocalFile() && ext.contains(QFileInfo(u.toLocalFile()).suffix().toLower()))
            out << u.toLocalFile();
    return out;
}

void TimelineWidget::dragEnterEvent(QDragEnterEvent *e)
{
    // Audio needs a video track to lie under (the main track sets the
    // length); clips and flat videos can start one.
    const bool audio = !droppableFiles(e->mimeData(), DropKind::Audio).isEmpty();
    const bool video = !droppableFiles(e->mimeData(), DropKind::Overlay).isEmpty();
    // Clips cut in clip mode (the Media tab's) go on the main track as clip files do.
    const bool clip = !droppableFiles(e->mimeData(), DropKind::Clip).isEmpty() ||
                      e->mimeData()->hasFormat(QString::fromLatin1(media::kClipMimeType));
    // A title, like an overlay video, but only over a timeline.
    const bool title = e->mimeData()->hasFormat(QString::fromLatin1(title::kMimeType));
    // A transition: onto a cut, so two clips at least.
    const bool transition = e->mimeData()->hasFormat(QString::fromLatin1(Transition::kMimeType));
    // An effect: onto a clip.
    const bool effect = e->mimeData()->hasFormat(QString::fromLatin1(fx::kMimeType));
    if (effect       ? m_rows.isEmpty()
        : transition ? m_rows.size() < 2
        : title      ? m_rows.isEmpty()
                     : !clip && !video && (m_rows.isEmpty() || !audio)) {
        e->ignore();
        return;
    }
    e->acceptProposedAction();
    m_dropActive = true;
    m_dropEffect = effect;
    m_dropTransition = transition && !effect;
    m_dropTitle = title && !transition && !effect;
    m_dropClip = clip && !title && !effect; // a mix goes by the clip rules, then the audio rules
    m_dropVideo = !effect && (title || (video && !audio));
    dragMoveEvent(e);
}

void TimelineWidget::dragMoveEvent(QDragMoveEvent *e)
{
    if (!m_dropActive)
        return;
    m_lastDragPos = e->position().toPoint();
    dropTo(m_lastDragPos);
    e->acceptProposedAction();
    if (!edgeScrollStep(m_lastDragPos).isNull() && !m_autoScroll->isActive())
        m_autoScroll->start();
}

void TimelineWidget::dropTo(QPoint pos)
{
    // Flat videos alone go on the main track over it, or when it's empty;
    // elsewhere onto an overlay track. With .insv clips they're overlays.
    m_dropMain = m_dropVideo && !m_dropClip && !m_dropTitle &&
                 (m_rows.isEmpty() || (pos.y() >= mainTop() - kRowGap / 2 &&
                                       pos.y() < mainTop() + kMainH + kRowGap / 2));
    if (m_dropEffect) {
        // The clip under the pointer.
        m_dropTrack = -1;
        m_dropIndex = -1;
        const qint64 ms = timelineMsAt(pos.x());
        for (int i = 0; i < m_rows.size(); ++i)
            if (ms >= m_rows[i].startMs && ms < m_rows[i].startMs + m_rows[i].durMs)
                m_dropIndex = i;
        m_dropMs = m_dropIndex >= 0 ? m_rows[m_dropIndex].startMs : 0;
    } else if (m_dropTransition) {
        // The cut nearest the pointer, between two clips.
        m_dropTrack = -1;
        m_dropIndex = std::clamp(insertIndexAt(timelineMsAt(pos.x())), 1,
                                 std::max(1, int(m_rows.size()) - 1));
        m_dropMs = m_dropIndex < m_rows.size() ? m_rows[m_dropIndex].startMs : m_totalMs;
    } else if (m_dropClip || m_dropMain) {
        // Between clips, at the cut nearest the pointer.
        m_dropTrack = -1;
        m_dropIndex = insertIndexAt(timelineMsAt(pos.x()));
        m_dropMs = m_dropIndex < m_rows.size() ? m_rows[m_dropIndex].startMs : m_totalMs;
    } else {
        m_dropTrack = trackAtY(pos.y());
        if (m_dropTrack >= 0 &&
            (m_dropVideo ? !m_tracks[m_dropTrack].video
                         : m_tracks[m_dropTrack].group != TrackView::Group::Audio))
            m_dropTrack = -1; // not a track for these files: a video's own sound, or the other kind
        m_dropMs = std::min(snapMs(timelineMsAt(pos.x()), -1), m_totalMs);
    }
    update();
}

void TimelineWidget::dragLeaveEvent(QDragLeaveEvent *)
{
    m_dropActive = false;
    m_autoScroll->stop();
    update();
}

void TimelineWidget::dropEvent(QDropEvent *e)
{
    const QStringList audio = droppableFiles(e->mimeData(), DropKind::Audio);
    const QStringList video = droppableFiles(e->mimeData(), DropKind::Overlay);
    const QStringList clips = droppableFiles(e->mimeData(), DropKind::Clip);
    const bool active = m_dropActive;
    m_dropActive = false;
    m_autoScroll->stop();
    update();
    if (active && m_dropEffect) {
        if (m_dropIndex < 0 || m_dropIndex >= m_rows.size())
            return;
        e->acceptProposedAction();
        emit effectDropped(m_rows[m_dropIndex].clip.id, QString::fromLatin1(e->mimeData()->data(
                                                            QString::fromLatin1(fx::kMimeType))));
        return;
    }
    if (active && m_dropTransition) {
        if (m_dropIndex < 1 || m_dropIndex >= m_rows.size())
            return;
        e->acceptProposedAction();
        emit transitionDropped(
            m_rows[m_dropIndex - 1].clip.id,
            QString::fromLatin1(e->mimeData()->data(QString::fromLatin1(Transition::kMimeType))));
        return;
    }
    if (active && m_dropTitle) {
        e->acceptProposedAction();
        const int trackId =
            m_dropTrack >= 0 && m_dropTrack < m_tracks.size() ? m_tracks[m_dropTrack].id : 0;
        emit titleDropped(
            trackId, m_dropMs,
            QString::fromLatin1(e->mimeData()->data(QString::fromLatin1(title::kMimeType))));
        return;
    }
    if (active && e->mimeData()->hasFormat(QString::fromLatin1(media::kClipMimeType))) {
        QList<int> ids;
        for (const QByteArray &id :
             e->mimeData()->data(QString::fromLatin1(media::kClipMimeType)).split(','))
            if (const int n = id.toInt(); n > 0)
                ids << n;
        if (ids.isEmpty())
            return;
        e->acceptProposedAction();
        emit mediaClipsDropped(ids, m_dropIndex);
        return;
    }
    if (!active || (audio.isEmpty() && video.isEmpty() && clips.isEmpty()))
        return;
    e->acceptProposedAction();
    // Files dropped here are on the timeline, so its keys are what's wanted
    // next: the drag's press left the focus in the Media tab, where Space
    // would preview the file instead of playing the edit.
    setFocus(Qt::OtherFocusReason);
    const int trackId =
        m_dropTrack >= 0 && m_dropTrack < m_tracks.size() ? m_tracks[m_dropTrack].id : 0;
    // Clips first: audio and overlays dropped with them start where they do.
    if (!clips.isEmpty())
        emit clipFilesDropped(clips, m_dropIndex);
    if (!video.isEmpty() && m_dropMain)
        emit clipFilesDropped(video, m_dropIndex);
    if (!audio.isEmpty())
        emit audioFilesDropped(audio, m_dropVideo ? 0 : trackId, m_dropMs);
    if (!video.isEmpty() && !m_dropMain)
        emit videoFilesDropped(video, m_dropVideo ? trackId : 0, m_dropMs);
}

void TimelineWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(e);
        return;
    }
    m_pressPos = m_lastDragPos = e->pos();
    m_pressMs = timelineMsAt(e->pos().x());
    const int pressContentY = e->pos().y() + m_viewTopPx;
    const auto startRange = [&] {
        QPoint start;
        if (selectionAnchorPoint(&start))
            startRubberBand(timelineMsAt(start.x()), start.y() + m_viewTopPx,
                            RubberBandMode::Range);
        else
            startRubberBand(m_pressMs, pressContentY, RubberBandMode::Range);
    };
    m_dragMoved = false;
    m_dragClipId = 0;
    m_dragRow = -1;
    m_reorderTarget = -1;
    m_drag = Drag::None;
    m_rubberClickMainId = 0;
    m_rubberClickTrackId = 0;

    // The export range's ends: their handles, or in select mode their lines.
    if (const int edge = rangeEdgeAt(e->pos())) {
        m_drag = edge == 1 ? Drag::RangeIn : Drag::RangeOut;
        // Held where it was grabbed: the end doesn't jump to the pointer.
        m_rangeGrabDx = xForTimelineMs(edge == 1 ? m_rangeFromMs : m_rangeToMs) - e->pos().x();
        m_rangePressPlayheadMs = m_playheadMs;
        return;
    }
    const Hit h = hitTest(e->pos());
    // Select mode: a sweep over the rows makes a new range (a click on a
    // clip takes its span, on release); the ruler still seeks, so the
    // playhead can be put where the range should snap to.
    if (m_rangeSelect && h.kind != Hit::Header && h.kind != Hit::None && h.kind != Hit::Ruler) {
        m_drag = Drag::RangeNew;
        m_rangePressPlayheadMs = m_playheadMs;
        m_rangeAnchorMs = std::min(snapMs(m_pressMs, -1), m_totalMs);
        return;
    }
    // Picking anything else drops a selection of keys; the ruler (seeking)
    // and the headers keep it, and a press in a clip's key lane decides
    // below.
    const bool keyPress = keyAt(e->pos()).index >= 0;
    if (h.kind != Hit::Ruler && h.kind != Hit::Header &&
        !(h.kind == Hit::MainClip && (inKeyLane(h.row, e->pos()) || keyPress)) &&
        !(h.kind == Hit::TrackClip && (inOverlayLane(h.track, h.clip, e->pos()) || keyPress)))
        clearKeySelection();
    const auto startEmptySelection = [&] {
        if (e->modifiers() & Qt::ControlModifier) {
            startRubberBand(m_pressMs, pressContentY, RubberBandMode::Flip);
            return;
        }
        if (e->modifiers() & Qt::ShiftModifier) {
            startRange();
            return;
        }
        m_selectedMainIds.clear();
        m_selectedTrackIds.clear();
        m_selectionAnchorMainId = m_selectionAnchorTrackId = 0;
        update();
        emit trackClipSelected(-1);
        emit clipSelected(0);
        startRubberBand(m_pressMs, pressContentY, RubberBandMode::Replace);
    };
    switch (h.kind) {
    case Hit::Header:
        if (h.track < 0) { // the main video track: folds its sound tracks away / back
            if (hasOwnSound(-1))
                toggleSound(-1);
            return;
        }
        if (hasOwnSound(h.track) && foldBox(h.track).contains(e->pos())) {
            toggleSound(h.track);
            return;
        }
        if (muteBox(trackTop(h.track), trackH(h.track)).contains(e->pos())) {
            emit trackMuteToggled(m_tracks[h.track].id, !m_tracks[h.track].muted);
            return;
        }
        if (m_tracks[h.track].overlayAudio)
            return;               // it moves with its overlay track
        m_drag = Drag::TrackMove; // a drag up / down reorders
        m_dragTrackIndex = h.track;
        m_trackGap = -1;
        return;
    case Hit::Transition:
        emit transitionSelected(m_transitions[h.row].leftClipId);
        return;
    case Hit::MainClip: {
        const int clipId = m_rows[h.row].clip.id;
        const KeyHit k = keyAt(e->pos());
        const bool keyOrMark = k.row >= 0;
        const bool keyLane = inKeyLane(h.row, e->pos());
        const QRect &rc = m_rows[h.row].rect;
        const bool onEdge = std::abs(e->pos().x() - rc.left()) <= kEdgeGrabPx ||
                            std::abs(e->pos().x() - rc.right()) <= kEdgeGrabPx;
        // The desktop convention: Ctrl+click toggles one clip, Shift+click
        // takes the range from the last clicked clip. With a drag the same
        // keys flip the clips a rectangle touches or take the range.
        if ((e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) && !keyOrMark &&
            !keyLane && !onEdge) {
            if (e->modifiers() & Qt::ControlModifier) {
                setSelectionAnchor(clipId, 0);
                m_rubberClickMainId = clipId;
                startRubberBand(m_pressMs, pressContentY, RubberBandMode::Flip);
            } else {
                m_rubberClickMainId = clipId;
                startRange();
            }
            return;
        }
        setSelectionAnchor(clipId, 0);
        m_dragRow = h.row;
        m_dragClipId = clipId;
        selectOnlyClip(clipId, 0);
        emit clipSelected(clipId);
        // A keyframe diamond or a mark's dot: jump the playhead to it, no
        // drag on the clip.
        if (k.row >= 0)
            emit seekRequested(std::min(keyTimelineMs(k), m_totalMs));
        if (k.mark)
            return;
        // A group's offset keyframe (the small diamond on the group's box):
        // pick it alone -- the Group fields and the Easing combo edit it, and
        // Delete removes it.
        if (k.row >= 0 && k.group > 0) {
            const Clip &c = m_rows[h.row].clip;
            m_keySel = KeySelection();
            m_keySel.clipId = clipId;
            m_keySel.clipKeys = c.keySourceMs;
            m_keySel.offsetGroup = k.group;
            m_keySel.keys = {c.offsetKeyMs.value(k.index)};
            m_drag = Drag::None;
            update();
            emit keySelectionChanged();
            return;
        }
        // A click on a grouped diamond picks its whole group -- the offset
        // then moves all of them together -- and a click on a key of the
        // group already picked narrows to that key alone. Ctrl keeps the
        // plain flip / sweep.
        if (k.row >= 0 && !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
            const Clip &c = m_rows[h.row].clip;
            const int group = c.keyGroup.value(k.index, 0);
            if (group > 0) {
                QVector<qint64> groupKeys;
                for (int j = 0; j < c.keySourceMs.size(); ++j)
                    if (c.keyGroup.value(j, 0) == group)
                        groupKeys.push_back(c.keySourceMs[j]);
                std::sort(groupKeys.begin(), groupKeys.end());
                const qint64 pressedMs = c.keySourceMs[k.index];
                const bool whole = m_keySel.clipId == clipId && !m_keySel.overlay &&
                                   groupKeys.size() > 1 && m_keySel.keys == groupKeys;
                m_keySel = KeySelection();
                m_keySel.clipId = clipId;
                m_keySel.clipKeys = c.keySourceMs;
                if (whole) {
                    m_keySel.keys = {pressedMs}; // just this key, on its own
                } else {
                    m_keySel.keys = groupKeys;
                    if (groupKeys.size() > 1)
                        m_keySel.spans.push_back({groupKeys.first(), groupKeys.last()});
                }
                m_keySelBase = m_keySel;
                m_keyPressOnDiamond = true;
                m_keyFlip = false;
                m_drag = Drag::KeySelect;
                update();
                emit keySelectionChanged();
                return;
            }
        }
        // A sweep along the key lane (or from a diamond, also one on the
        // clip's in or out point) selects the keys in it: from scratch, or
        // with Ctrl flipped in what's already selected in this clip -- the
        // desktop convention, as in the Media tab.
        if (keyOrMark || keyLane) {
            m_drag = Drag::KeySelect;
            m_keyPressOnDiamond = k.row >= 0;
            m_keyFlip = e->modifiers() & Qt::ControlModifier;
            const bool keep = m_keyFlip && keySelectionClipId() == m_rows[h.row].clip.id;
            m_keySelBase = keep ? m_keySel : KeySelection();
            return;
        }
        if (std::abs(e->pos().x() - rc.left()) <= kEdgeGrabPx) {
            m_drag = Drag::TrimIn;
            m_provTrimMs = m_rows[m_dragRow].clip.trimInMs;
            return;
        }
        if (std::abs(e->pos().x() - rc.right()) <= kEdgeGrabPx) {
            m_drag = Drag::TrimOut;
            m_provTrimMs = m_rows[m_dragRow].clip.trimOutMs;
            return;
        }
        m_drag = Drag::Reorder; // a click without a drag just selects (no seek)
        return;
    }
    case Hit::TrackClip: {
        const int clipId = m_tracks[h.track].clips[h.clip].id;
        const KeyHit k = keyAt(e->pos());
        const bool keyOrMark = k.index >= 0;
        const bool keyLane = inOverlayLane(h.track, h.clip, e->pos());
        const TrackClipView &c = m_tracks[h.track].clips[h.clip];
        const QRect rc = trackClipRect(h.track, c);
        const bool onEdge = std::abs(e->pos().x() - rc.left()) <= kEdgeGrabPx ||
                            std::abs(e->pos().x() - rc.right()) <= kEdgeGrabPx;
        // As on the main track: Ctrl clicks / drags flip, Shift takes a range.
        if ((e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) && !keyOrMark &&
            !keyLane && !onEdge) {
            if (e->modifiers() & Qt::ControlModifier) {
                setSelectionAnchor(0, clipId);
                m_rubberClickTrackId = clipId;
                startRubberBand(m_pressMs, pressContentY, RubberBandMode::Flip);
            } else {
                m_rubberClickTrackId = clipId;
                startRange();
            }
            return;
        }
        setSelectionAnchor(0, clipId);
        selectOnlyClip(0, clipId);
        emit trackClipSelected(clipId);
        // A look-key diamond: jump the playhead to it, no drag on the clip;
        // a drag from it or along the clip's key lane selects keys, as on
        // the main track.
        if (k.index >= 0)
            emit seekRequested(std::min(keyTimelineMs(k), m_totalMs));
        if (keyOrMark || keyLane) {
            m_drag = Drag::KeySelect;
            m_keyPressOnDiamond = k.index >= 0;
            m_keyFlip = e->modifiers() & Qt::ControlModifier;
            const bool keep = m_keyFlip && keySelectionTrackClipId() == clipId;
            m_keySelBase = keep ? m_keySel : KeySelection();
            m_keySelBase.overlay = true;
            m_keySelBase.clipId = clipId;
            return;
        }
        m_dragAudioOrig = m_dragAudio = c;
        m_dragAudioTrack = m_provTrack = h.track;
        m_provStartMs = c.startMs;
        if (std::abs(e->pos().x() - rc.left()) <= kEdgeGrabPx)
            m_drag = Drag::AudioTrimIn;
        else if (std::abs(e->pos().x() - rc.right()) <= kEdgeGrabPx)
            m_drag = Drag::AudioTrimOut;
        else
            m_drag = Drag::AudioMove;
        return;
    }
    case Hit::Ruler: // the only place that moves the playhead
        // The exact frame at once: a scrub would show a keyframe first.
        m_drag = Drag::Seek;
        emit seekRequested(std::min(timelineMsAt(e->pos().x()), m_totalMs));
        return;
    case Hit::MainEmpty:
    case Hit::TrackEmpty: // a click deselects; a drag selects a rectangle
        startEmptySelection();
        return;
    case Hit::None:
        // The empty room below the last track selects too -- but never in
        // Export range mode, where a drag that misses the rows makes no range
        // and must not start a clip selection instead.
        if (!m_rangeSelect && e->pos().y() > kRulerH && e->pos().y() < scrollBarTop() &&
            e->pos().x() >= kHeaderW)
            startEmptySelection();
        return;
    default:
        return;
    }
}

void TimelineWidget::mouseMoveEvent(QMouseEvent *e)
{
    if (m_drag == Drag::None) {
        // Hover cursor hint over an edge, a highlighted keyframe diamond.
        const Hit h = hitTest(e->pos());
        Qt::CursorShape shape = Qt::ArrowCursor;
        const KeyHit k = keyAt(e->pos());
        if (k != m_hoverKey) {
            m_hoverKey = k;
            update();
        }
        if (rangeEdgeAt(e->pos())) {
            setCursor(Qt::SizeHorCursor);
            return;
        }
        if (m_rangeSelect) {
            setCursor(h.kind == Hit::Header ? Qt::ArrowCursor : Qt::CrossCursor);
            return;
        }
        if (k.index >= 0) {
            setCursor(Qt::PointingHandCursor);
            return;
        }
        QRect rc;
        if (h.kind == Hit::MainClip)
            rc = m_rows[h.row].rect;
        else if (h.kind == Hit::TrackClip)
            rc = trackClipRect(h.track, m_tracks[h.track].clips[h.clip]);
        if (rc.isValid() && (std::abs(e->pos().x() - rc.left()) <= kEdgeGrabPx ||
                             std::abs(e->pos().x() - rc.right()) <= kEdgeGrabPx))
            shape = Qt::SizeHorCursor;
        else if (h.kind == Hit::Header &&
                 (h.track < 0 ? hasOwnSound(-1)
                              : hasOwnSound(h.track) && foldBox(h.track).contains(e->pos())))
            shape = Qt::PointingHandCursor; // fold its sound tracks
        else if (h.kind == Hit::Transition)
            shape = Qt::PointingHandCursor;
        else if (h.kind == Hit::Header && h.track >= 0 &&
                 !muteBox(trackTop(h.track), trackH(h.track)).contains(e->pos()))
            shape = Qt::OpenHandCursor; // drag to reorder, double-click to rename
        setCursor(shape);
        return;
    }

    if ((e->pos() - m_pressPos).manhattanLength() > kDragThresholdPx)
        m_dragMoved = true;
    m_lastDragPos = e->pos();
    dragTo(e->pos());

    // Dragging past an edge of the view: scroll while it's held there.
    if (!edgeScrollStep(e->pos()).isNull() && !m_autoScroll->isActive())
        m_autoScroll->start();
}

void TimelineWidget::leaveEvent(QEvent *)
{
    if (m_hoverKey.index >= 0) {
        m_hoverKey = KeyHit();
        update();
    }
}

QPoint TimelineWidget::edgeScrollStep(QPoint pos) const
{
    QPoint step;
    // Sideways when zoomed in, past the clips' left or right edge (a header
    // drag moves vertically only).
    const bool sideways = m_dropActive || (m_drag != Drag::None && m_drag != Drag::TrackMove);
    const int left = contentLeft(), right = contentLeft() + contentWidth();
    if (sideways && zoomed() && (pos.x() < left || pos.x() > right)) {
        // Faster the further past the edge, up to ~a fifth of the view a second.
        const int over = pos.x() < left ? pos.x() - left : pos.x() - right;
        const int px = std::clamp(std::abs(over), 4, 40) * (over < 0 ? -1 : 1);
        const qint64 end = std::max<qint64>(0, m_extentMs - visibleSpanMs());
        if ((px < 0 && m_viewStartMs > 0) || (px > 0 && m_viewStartMs < end))
            step.setX(px);
    }
    // Up / down through the rows when they don't all fit, near the top or
    // bottom of the rows (the pointer may not get past them: the ruler is
    // thin, the window may end there): for a moved clip that can change
    // track, a header drag, and a file drag that lands on a track. Not on a
    // press's jitter: a click near the bottom shouldn't scroll.
    const bool canChangeTrack = m_drag == Drag::AudioMove && !m_dragAudioOrig.moveTargets.isEmpty();
    const bool vertical = m_dropActive
                              ? !m_dropClip && !m_dropTransition
                              : m_dragMoved && (canChangeTrack || m_drag == Drag::TrackMove ||
                                                m_drag == Drag::RubberBand);
    const int top = kRulerH + kEdgeScrollBand, bottom = scrollBarTop() - kEdgeScrollBand;
    if (vertical && maxViewTop() > 0 && (pos.y() < top || pos.y() > bottom)) {
        // From a couple of pixels a tick at the band's inner edge to most of
        // a track a tick well past it.
        const int over = pos.y() < top ? pos.y() - top : pos.y() - bottom;
        const int py = std::clamp(std::abs(over) / 2, 2, 24) * (over < 0 ? -1 : 1);
        if ((py < 0 && m_viewTopPx > 0) || (py > 0 && m_viewTopPx < maxViewTop()))
            step.setY(py);
    }
    return step;
}

void TimelineWidget::autoScrollTick()
{
    const QPoint pos = m_lastDragPos;
    const QPoint step = (m_drag != Drag::None || m_dropActive) ? edgeScrollStep(pos) : QPoint();
    if (step.isNull()) {
        m_autoScroll->stop();
        return;
    }
    m_viewStartMs += std::llround(double(step.x()) * visibleSpanMs() / contentWidth());
    m_viewTopPx += step.y();
    rebuildLayout(); // clamps, moves the scrollbars
    update();
    if (m_dropActive)
        dropTo(pos);
    else
        dragTo(pos);
}

void TimelineWidget::dragTo(QPoint pos)
{
    switch (m_drag) {
    case Drag::RangeNew:
        if (m_dragMoved) { // a click takes a clip's span instead
            rangeDragTo(m_drag, timelineMsAt(pos.x()));
            if (hasExportRange()) // the moving end, in the viewport
                emit scrubRequested(rangePreviewMs(m_drag, timelineMsAt(pos.x())));
        }
        break;
    case Drag::RangeIn:
    case Drag::RangeOut: // any move: a handle is for the fine adjustment
        rangeDragTo(m_drag, timelineMsAt(pos.x() + m_rangeGrabDx));
        emit scrubRequested(rangePreviewMs(m_drag, 0));
        break;
    case Drag::Seek:
        if (m_dragMoved) // a click's jitter isn't a drag
            emit scrubRequested(std::min(timelineMsAt(pos.x()), m_totalMs));
        break;
    case Drag::TrimIn: {
        const Row &r = m_rows[m_dragRow];
        const qint64 newStart = timelineMsAt(pos.x());
        const qint64 deltaSrc = std::llround((newStart - r.startMs) * r.clip.speed);
        // A source no longer than the shortest trim plays whole
        // (ClipItem::setRange): its edges don't move.
        m_provTrimMs = r.clip.sourceDurationMs <= kMinTrimMs
                           ? r.clip.trimInMs
                           : std::clamp<qint64>(r.clip.trimInMs + deltaSrc, 0,
                                                std::max<qint64>(0, r.clip.trimOutMs - kMinTrimMs));
        update();
        break;
    }
    case Drag::TrimOut: {
        const Row &r = m_rows[m_dragRow];
        const qint64 newDur = std::max<qint64>(
            kMinTrimMs, std::llround((timelineMsAt(pos.x()) - r.startMs) * r.clip.speed));
        const qint64 lo = r.clip.trimInMs + kMinTrimMs;
        m_provTrimMs = r.clip.sourceDurationMs <= kMinTrimMs
                           ? r.clip.trimOutMs
                           : std::clamp<qint64>(r.clip.trimInMs + newDur, lo,
                                                std::max(lo, r.clip.sourceDurationMs));
        update();
        break;
    }
    case Drag::KeySelect:
        if (m_dragMoved) // a click's jitter isn't a sweep
            selectKeysTo(pos);
        break;
    case Drag::RubberBand:
        if (m_dragMoved)
            updateRubberBand(pos);
        break;
    case Drag::Reorder:
        if (m_dragMoved) {
            m_reorderTarget = dropIndexForX(pos.x());
            update();
        }
        break;
    case Drag::AudioMove: {
        if (!m_dragMoved)
            break;
        const TrackClipView &o = m_dragAudioOrig;
        const qint64 delta = o.linked ? 0 // locked in time to its video clip
                                      : timelineMsAt(pos.x()) - m_pressMs;
        qint64 start = std::max<qint64>(0, o.startMs + delta);
        // Snap whichever edge lands closer to something.
        const qint64 s0 = o.linked ? start : snapMs(start, o.id);
        const qint64 s1 = o.linked ? start : snapMs(start + o.spanMs(), o.id) - o.spanMs();
        if (s0 != start && (s1 == start || std::abs(s0 - start) <= std::abs(s1 - start)))
            start = s0;
        else if (s1 != start)
            start = std::max<qint64>(0, s1);
        m_provStartMs = start;
        m_dragAudio.startMs = start;
        const int t = trackAtY(pos.y());
        if (t >= 0 && (t == m_dragAudioTrack || o.moveTargets.contains(m_tracks[t].id)))
            m_provTrack = t; // only onto a track that may hold it
        update();
        break;
    }
    case Drag::AudioTrimIn: {
        const TrackClipView &o = m_dragAudioOrig;
        const qint64 newStart = snapMs(timelineMsAt(pos.x()), o.id);
        const qint64 lo = std::max<qint64>(0, o.trimInMs - std::llround(o.startMs * o.speed));
        const qint64 in =
            std::clamp<qint64>(o.trimInMs + std::llround((newStart - o.startMs) * o.speed), lo,
                               o.trimOutMs - kMinTrimMs);
        m_dragAudio.trimInMs = in;
        m_dragAudio.startMs = o.startMs + std::llround((in - o.trimInMs) / o.speed);
        update();
        break;
    }
    case Drag::AudioTrimOut: {
        const TrackClipView &o = m_dragAudioOrig;
        const qint64 newEnd = snapMs(timelineMsAt(pos.x()), o.id);
        const qint64 hi = o.sourceDurationMs > 0 ? o.sourceDurationMs : o.trimOutMs;
        m_dragAudio.trimOutMs =
            std::clamp<qint64>(o.trimInMs + std::llround((newEnd - o.startMs) * o.speed),
                               o.trimInMs + kMinTrimMs, std::max(hi, o.trimInMs + kMinTrimMs));
        update();
        break;
    }
    case Drag::TrackMove:
        if (m_dragMoved) {
            // Only within its group; an overlay track not between another
            // one and its sound.
            int first = 0, end = 0;
            groupSpan(m_dragTrackIndex, &first, &end);
            m_trackGap = std::clamp(trackGapAtY(pos.y()), first, end);
            while (m_trackGap < end && m_tracks[m_trackGap].overlayAudio)
                ++m_trackGap;
            setCursor(Qt::ClosedHandCursor);
            update();
        }
        break;
    default:
        break;
    }
}

void TimelineWidget::followDrag(const QVector<TrackView> *oldTracks)
{
    switch (m_drag) {
    case Drag::TrimIn:
    case Drag::TrimOut:
    case Drag::Reorder:
    case Drag::KeySelect: {
        if (m_drag == Drag::KeySelect && m_keySelBase.overlay)
            return; // an overlay clip's lane: selectKeysTo looks it up by id
        if (m_dragRow < 0 || m_dragRow >= m_rows.size()) {
            endDrag();
            return;
        }
        const Clip &was = m_rows[m_dragRow].clip; // m_rows: still the clips before
        const auto it = std::find_if(m_clips.begin(), m_clips.end(),
                                     [&](const Clip &c) { return c.id == m_dragClipId; });
        if (it == m_clips.end()) {
            endDrag();
            return;
        }
        // A reorder needs only the clip; a trim or a sweep works from its
        // span (and a sweep from its keys).
        const bool spanChanged = it->trimInMs != was.trimInMs || it->trimOutMs != was.trimOutMs ||
                                 it->speed != was.speed ||
                                 it->sourceDurationMs != was.sourceDurationMs;
        if (m_drag != Drag::Reorder &&
            (spanChanged || (m_drag == Drag::KeySelect && it->keySourceMs != was.keySourceMs))) {
            endDrag();
            return;
        }
        m_dragRow = int(it - m_clips.begin());
        return;
    }
    case Drag::AudioMove:
    case Drag::AudioTrimIn:
    case Drag::AudioTrimOut: {
        if (!oldTracks)
            return;
        const TrackClipView &was = m_dragAudioOrig;
        int track = -1;
        const TrackClipView *c = trackClipById(was.id, &track);
        const auto trackId = [](const QVector<TrackView> &tracks, int index) {
            return index >= 0 && index < tracks.size() ? tracks[index].id : 0;
        };
        if (!c || m_tracks[track].id != trackId(*oldTracks, m_dragAudioTrack) ||
            c->startMs != was.startMs || c->trimInMs != was.trimInMs ||
            c->trimOutMs != was.trimOutMs || c->speed != was.speed ||
            c->sourceDurationMs != was.sourceDurationMs || c->linked != was.linked ||
            c->moveTargets != was.moveTargets) {
            endDrag();
            return;
        }
        // The same clip on the same track, perhaps at another index: the
        // provisional track found again by id, the drawing (a waveform)
        // taken from the new copy, the provisional place kept.
        const int provId = trackId(*oldTracks, m_provTrack);
        m_provTrack = track;
        for (int i = 0; i < m_tracks.size(); ++i)
            if (m_tracks[i].id == provId)
                m_provTrack = i;
        m_dragAudioTrack = track;
        const TrackClipView prov = m_dragAudio;
        m_dragAudioOrig = m_dragAudio = *c;
        m_dragAudio.startMs = prov.startMs;
        m_dragAudio.trimInMs = prov.trimInMs;
        m_dragAudio.trimOutMs = prov.trimOutMs;
        return;
    }
    case Drag::TrackMove: {
        if (!oldTracks)
            return;
        // The drop gap is an index into the rows as they were: any change
        // to which tracks there are, or their order, ends the drag.
        bool same = oldTracks->size() == m_tracks.size();
        for (int i = 0; same && i < m_tracks.size(); ++i)
            same = (*oldTracks)[i].id == m_tracks[i].id;
        if (!same)
            endDrag();
        return;
    }
    default:
        return;
    }
}

void TimelineWidget::endDrag()
{
    if (m_drag == Drag::TrackMove)
        setCursor(Qt::ArrowCursor);
    m_drag = Drag::None;
    m_dragClipId = 0;
    m_dragRow = -1;
    m_reorderTarget = -1;
    m_trackGap = -1;
    m_autoScroll->stop();
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(e);
        return;
    }
    const Drag drag = m_drag;
    const int row = m_dragRow;
    m_drag = Drag::None;
    m_autoScroll->stop();

    switch (drag) {
    case Drag::RangeNew: {
        bool picked = false;
        if (m_dragMoved) {
            rangeDragTo(drag, timelineMsAt(e->pos().x()));
            picked = hasExportRange();
            if (picked) // the exact frame the sweep ended on
                emit seekRequested(rangePreviewMs(drag, timelineMsAt(e->pos().x())));
        } else if (const Hit h = hitTest(e->pos()); h.kind == Hit::MainClip) {
            const Row &r = m_rows[h.row];
            setExportRange(r.startMs, r.startMs + r.durMs);
            picked = hasExportRange();
        }
        if (picked)
            setRangeSelectMode(false); // the handles adjust it from here
        break;
    }
    case Drag::RangeIn:
    case Drag::RangeOut:
        if (e->pos() != m_pressPos) {
            rangeDragTo(drag, timelineMsAt(e->pos().x() + m_rangeGrabDx));
            emit seekRequested(rangePreviewMs(drag, 0));
        }
        break;
    case Drag::Seek:
        // A drag may have shown keyframes; land on the exact frame. A click
        // already sought on press.
        if (m_dragMoved)
            emit seekRequested(std::min(timelineMsAt(e->pos().x()), m_totalMs));
        break;
    case Drag::TrimIn:
        if (m_dragMoved && row >= 0)
            emit clipTrimInRequested(m_rows[row].clip.id, m_provTrimMs);
        break;
    case Drag::TrimOut:
        if (m_dragMoved && row >= 0)
            emit clipTrimOutRequested(m_rows[row].clip.id, m_provTrimMs);
        break;
    case Drag::KeySelect:
        if (m_dragMoved)
            selectKeysTo(e->pos());
        // A sweep that caught no key leaves nothing selected; so does a
        // click on the lane between keys (one on a diamond only seeks, and
        // Ctrl keeps what's there).
        if (m_dragMoved ? m_keySel.keys.isEmpty()
                        : !m_keyPressOnDiamond && !(e->modifiers() & Qt::ControlModifier)) {
            m_keySel = KeySelection();
            emit keySelectionChanged();
        }
        break;
    case Drag::Reorder:
        if (m_dragMoved && row >= 0) {
            const int gap = dropIndexForX(e->pos().x());
            int to = gap > row ? gap - 1 : gap;
            to = std::clamp(to, 0, int(m_rows.size()) - 1);
            if (to != row)
                emit clipMoved(m_rows[row].clip.id, to);
        }
        break;
    case Drag::AudioMove:
        if (m_dragMoved && m_provTrack >= 0 && m_provTrack < m_tracks.size() &&
            (m_provTrack != m_dragAudioTrack || m_provStartMs != m_dragAudioOrig.startMs))
            emit trackClipMoved(m_dragAudioOrig.id, m_tracks[m_provTrack].id, m_provStartMs);
        break;
    case Drag::AudioTrimIn:
        if (m_dragMoved && m_dragAudio.trimInMs != m_dragAudioOrig.trimInMs)
            emit trackClipTrimInRequested(m_dragAudioOrig.id, m_dragAudio.trimInMs);
        break;
    case Drag::AudioTrimOut:
        if (m_dragMoved && m_dragAudio.trimOutMs != m_dragAudioOrig.trimOutMs)
            emit trackClipTrimOutRequested(m_dragAudioOrig.id, m_dragAudio.trimOutMs);
        break;
    case Drag::TrackMove:
        setCursor(Qt::ArrowCursor);
        if (m_dragMoved && m_dragTrackIndex >= 0 && m_dragTrackIndex < m_tracks.size() &&
            m_trackGap >= 0) {
            const int to = m_trackGap > m_dragTrackIndex ? m_trackGap - 1 : m_trackGap;
            if (to != m_dragTrackIndex)
                emit trackMoved(m_tracks[m_dragTrackIndex].id, to);
        }
        break;
    case Drag::RubberBand:
        if (m_dragMoved) {
            updateRubberBand(e->pos());
        } else if (m_rubberMode == RubberBandMode::Flip) {
            m_selectedMainIds = m_rubberBaseMain;
            m_selectedTrackIds = m_rubberBaseTrack;
            toggleClipInSelection(m_rubberClickMainId, m_rubberClickTrackId);
        } else if (m_rubberMode == RubberBandMode::Range &&
                   (m_rubberClickMainId || m_rubberClickTrackId)) {
            QPoint start;
            if (selectionAnchorPoint(&start)) {
                updateRubberBand(e->pos());
                if (!hasClipSelection())
                    selectOnlyClip(m_rubberClickMainId, m_rubberClickTrackId);
            } else {
                selectOnlyClip(m_rubberClickMainId, m_rubberClickTrackId);
                setSelectionAnchor(m_rubberClickMainId, m_rubberClickTrackId);
            }
        }
        // A rectangle, a Ctrl+click or a Ctrl+drag is what the next Shift
        // range adds to; a Shift range itself leaves that alone.
        if (m_rubberMode != RubberBandMode::Range)
            keepShiftBase();
        emit clipSelectionChanged(selectedMainClipIds(), selectedTrackClipIds());
        break;
    default:
        break;
    }
    m_reorderTarget = -1;
    m_trackGap = -1;
    update();
}

void TimelineWidget::mouseDoubleClickEvent(QMouseEvent *e)
{
    const Hit h = hitTest(e->pos());
    if (e->button() == Qt::LeftButton && h.kind == Hit::Header && h.track >= 0 &&
        !muteBox(trackTop(h.track), trackH(h.track)).contains(e->pos()) &&
        !(hasOwnSound(h.track) && foldBox(h.track).contains(e->pos()))) {
        m_drag = Drag::None;
        startRename(h.track);
        return;
    }
    QWidget::mouseDoubleClickEvent(e);
}

void TimelineWidget::keyPressEvent(QKeyEvent *e)
{
    // Ctrl+A: every clip on the timeline, on the video, overlay and audio
    // tracks, folded or shown. The key selection goes, as a new clip
    // selection replaces what a Delete would act on.
    if (e->matches(QKeySequence::SelectAll)) {
        clearKeySelection();
        QVector<int> mainClipIds;
        mainClipIds.reserve(m_clips.size());
        for (const Clip &c : m_clips)
            mainClipIds.push_back(c.id);
        QVector<int> trackClipIds;
        for (const TrackView &t : m_tracks)
            for (const TrackClipView &c : t.clips)
                trackClipIds.push_back(c.id);
        setSelectedClips(mainClipIds, trackClipIds);
        emit clipSelectionChanged(selectedMainClipIds(), selectedTrackClipIds());
        e->accept();
        return;
    }
    QWidget::keyPressEvent(e);
}

void TimelineWidget::startRename(int trackIndex)
{
    if (trackIndex < 0 || trackIndex >= m_tracks.size())
        return;
    if (!m_renameEdit) {
        m_renameEdit = new QLineEdit(this);
        // Enter / Escape are this box's own (MainWindow's app-wide filter
        // otherwise turns them into "leave the field").
        m_renameEdit->setProperty("ownsReturnEscape", true);
        m_renameEdit->installEventFilter(this);
        connect(m_renameEdit, &QLineEdit::editingFinished, this, &TimelineWidget::finishRename);
    }
    m_renameTrackId = m_tracks[trackIndex].id;
    m_renameCancelled = false;
    m_renameEdit->setText(m_tracks[trackIndex].name);
    m_renameEdit->setGeometry(2, trackTop(trackIndex) + (trackH(trackIndex) - kTrackH) / 2 + 1,
                              std::max(kHeaderW + 80, 170), kTrackH - 2);
    m_renameEdit->show();
    m_renameEdit->raise();
    m_renameEdit->setFocus();
    m_renameEdit->selectAll();
}

void TimelineWidget::finishRename()
{
    const int id = m_renameTrackId;
    if (!id)
        return; // already finished (hiding the box loses focus: a second editingFinished)
    m_renameTrackId = 0;
    const QString name = m_renameEdit->text();
    m_renameEdit->hide();
    if (!m_renameCancelled)
        emit trackRenameRequested(id, name);
}

bool TimelineWidget::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        const auto *he = static_cast<QHelpEvent *>(e);
        const Hit h = hitTest(he->pos());
        const KeyHit k = keyAt(he->pos());
        if (k.index >= 0 && k.mark) {
            QToolTip::showText(he->globalPos(),
                               m_rows[k.row].clip.marks[k.index].own
                                   ? tr("Your mark. Click to go to it; Right-click to delete it.")
                                   : tr("Camera mark. Click to go to it; Right-click to hide it."),
                               this);
        } else if (k.index >= 0)
            QToolTip::showText(he->globalPos(), tr("Click to go to this keyframe."), this);
        else if (h.kind == Hit::Header &&
                 (h.track < 0 ? hasOwnSound(-1)
                              : hasOwnSound(h.track) && foldBox(h.track).contains(he->pos())))
            QToolTip::showText(he->globalPos(),
                               tr("Click to fold its sound tracks away or show them again. "
                                  "Folded tracks still play and export."),
                               this);
        else if (h.kind == Hit::Header && h.track >= 0 && m_tracks[h.track].video &&
                 !muteBox(trackTop(h.track), trackH(h.track)).contains(he->pos()))
            QToolTip::showText(he->globalPos(), layerToolTip(h.track), this);
        else if (h.kind == Hit::Transition)
            QToolTip::showText(he->globalPos(), m_transitions[h.row].toolTip, this);
        else if (const Clip::Gap *g = h.kind == Hit::MainClip && !m_rows[h.row].clip.missing
                                          ? m_rows[h.row].clip.gapAt(timelineMsAt(he->pos().x()) -
                                                                     m_rows[h.row].startMs)
                                          : nullptr)
            QToolTip::showText(he->globalPos(),
                               (g->file.isEmpty()
                                    ? tr("A file of this recording isn't there.")
                                    : tr("A file of this recording isn't there: %1. Put it "
                                         "back beside the others, under this name.")
                                          .arg(QFileInfo(g->file).fileName())) +
                                   QLatin1Char(' ') +
                                   tr("This part plays black and silent, and can't be "
                                      "exported."),
                               this);
        else if (h.kind == Hit::MainClip && !m_rows[h.row].clip.keySourceMs.isEmpty() &&
                 inKeyLane(h.row, he->pos()))
            QToolTip::showText(he->globalPos(),
                               tr("Drag along the keyframes to select them (Ctrl+drag adds or "
                                  "takes out more), then press Delete to remove them."),
                               this);
        else if (h.kind == Hit::TrackClip &&
                 !m_tracks[h.track].clips[h.clip].keySourceMs.isEmpty() &&
                 inOverlayLane(h.track, h.clip, he->pos()))
            QToolTip::showText(he->globalPos(),
                               tr("Drag along the keyframes to select them (Ctrl+drag adds or "
                                  "takes out more), then press Delete to remove them."),
                               this);
        else if (h.kind == Hit::MainClip && m_rows[h.row].clip.keySourceMs.isEmpty())
            QToolTip::showText(he->globalPos(),
                               tr("No reframe keyframes: this clip exports looking straight "
                                  "forward. Arm reframe authoring and set a key to frame it."),
                               this);
        else if (h.kind == Hit::MainClip && m_rows[h.row].clip.effects)
            QToolTip::showText(he->globalPos(),
                               tr("This clip has video effects: see Effects in the Video tab."),
                               this);
        else
            QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

bool TimelineWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_renameEdit && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        m_renameCancelled = true;
        finishRename();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void TimelineWidget::contextMenuEvent(QContextMenuEvent *e)
{
    const Hit h = hitTest(e->pos());
    QMenu menu(this);
    const qint64 atMs = timelineMsAt(e->pos().x());

    // Select mode: a right click calls it off.
    if (m_rangeSelect) {
        setRangeSelectMode(false);
        return;
    }
    // An export range's handle: clear the range.
    if (rangeEdgeAt(e->pos())) {
        QAction *clear = menu.addAction(tr("Clear export range"));
        clear->setObjectName(QStringLiteral("exportRangeClearAction"));
        if (menu.exec(e->globalPos()) == clear)
            clearExportRange();
        return;
    }

    if (h.kind == Hit::Transition) {
        const int leftClipId = m_transitions[h.row].leftClipId;
        emit transitionSelected(leftClipId);
        QAction *remove = menu.addAction(tr("Remove transition"));
        remove->setObjectName(QStringLiteral("transitionRemoveAction"));
        if (menu.exec(e->globalPos()) == remove)
            emit transitionRemoveRequested(leftClipId);
        return;
    }

    // A highlight mark's dot: its own menu.
    if (const KeyHit k = keyAt(e->pos()); k.index >= 0 && k.mark) {
        // Copies: selecting the clip may hand the widget new clips.
        const int clipId = m_rows[k.row].clip.id;
        const Clip::Mark m = m_rows[k.row].clip.marks[k.index];
        emit clipSelected(clipId);
        QAction *act = menu.addAction(m.own ? tr("Delete mark") : tr("Hide mark"));
        act->setObjectName(QStringLiteral("markRemoveAction"));
        if (menu.exec(e->globalPos()) == act) {
            if (m.own)
                emit markDeleteRequested(clipId, m.sourceMs);
            else
                emit markHideRequested(clipId, m.sourceMs);
        }
        return;
    }

    // A reframe keyframe's diamond opens the clip menu, with Copy keyframe
    // as an entry. An overlay clip's look keys have no reframe view to copy,
    // so their clip menu follows.
    if (h.kind == Hit::MainClip) {
        const int clipId = m_rows[h.row].clip.id;
        // A right-click on a clip outside the selection selects it alone; on
        // one inside it, the whole selection keeps its menu. Either way it is
        // the last clicked clip: a later Shift+click ranges from it.
        if (!m_selectedMainIds.contains(clipId))
            selectOnlyClip(clipId, 0);
        setSelectionAnchor(clipId, 0);
        emit clipSelected(clipId);
        const Row &r = m_rows[h.row];
        const QVector<int> selectedMain = selectedMainClipIds();
        const QVector<int> selectedTrack = selectedTrackClipIds();
        const int selectedCount = int(selectedMain.size() + selectedTrack.size());
        const bool multi = selectedCount > 1;
        const bool single = selectedCount == 1;
        const qint64 splitSrc = r.clip.trimInMs + std::llround((atMs - r.startMs) * r.clip.speed);
        const KeyHit keyHit = keyAt(e->pos());
        const bool onDiamond =
            keyHit.index >= 0 && keyHit.row == h.row && !keyHit.mark && keyHit.group == 0;
        const qint64 diamondSourceMs = onDiamond ? r.clip.keySourceMs[keyHit.index] : 0;
        // A right-click on a group's offset key picks that key: its menu
        // deletes it.
        if (keyHit.index >= 0 && keyHit.row == h.row && keyHit.group > 0) {
            m_keySel = KeySelection();
            m_keySel.clipId = r.clip.id;
            m_keySel.clipKeys = r.clip.keySourceMs;
            m_keySel.offsetGroup = keyHit.group;
            m_keySel.keys = {r.clip.offsetKeyMs.value(keyHit.index)};
            update();
            emit keySelectionChanged();
        }
        // The keys selected in its lane come first, unless the click is on a
        // diamond outside the selection: then Copy keyframe leads. Then a
        // copied block, which pastes at the playhead when it is inside this
        // clip.
        const bool selectionHere = keySelectionClipId() == r.clip.id;
        const bool keysHere = selectionHere && m_keySel.offsetGroup == 0;
        const bool diamondInSelection =
            onDiamond && keysHere && m_keySel.keys.contains(diamondSourceMs);
        const bool playheadInClip = m_playheadMs >= r.startMs && m_playheadMs < r.startMs + r.durMs;
        const qint64 playheadSrc =
            r.clip.trimInMs + std::llround((m_playheadMs - r.startMs) * r.clip.speed);
        QAction *copyKeyframe = nullptr;
        QAction *copyKeys = nullptr;
        QAction *pasteKeys = nullptr;
        QAction *deleteKeys = nullptr;
        QAction *groupKeys = nullptr;
        QAction *ungroupKeys = nullptr;
        if (onDiamond && !diamondInSelection) {
            copyKeyframe = menu.addAction(tr("Copy keyframe"));
            copyKeyframe->setObjectName(QStringLiteral("keyframeCopyAction"));
            copyKeyframe->setEnabled(!multi);
        }
        if (keysHere) {
            copyKeys = menu.addAction(tr("Copy keyframes (%1)").arg(m_keySel.keys.size()));
            copyKeys->setObjectName(QStringLiteral("keysCopyAction"));
            copyKeys->setEnabled(!multi);
        }
        if (m_copiedKeys > 0 && playheadInClip && !r.clip.flat) {
            pasteKeys = menu.addAction(tr("Paste keyframes (%1)").arg(m_copiedKeys));
            pasteKeys->setObjectName(QStringLiteral("keysPasteAction"));
            pasteKeys->setEnabled(!multi);
        }
        if (selectionHere && m_keySel.offsetGroup > 0) {
            deleteKeys = menu.addAction(tr("Delete offset keyframe"));
            deleteKeys->setObjectName(QStringLiteral("offsetKeyDeleteAction"));
            deleteKeys->setEnabled(!multi);
        } else if (keysHere) {
            deleteKeys = menu.addAction(tr("Delete keyframes (%1)").arg(m_keySel.keys.size()));
            deleteKeys->setObjectName(QStringLiteral("keysDeleteAction"));
            deleteKeys->setEnabled(!multi);
            const int group = selectedKeyGroup();
            if (group > 0) {
                ungroupKeys = menu.addAction(tr("Ungroup keyframes"));
                ungroupKeys->setObjectName(QStringLiteral("keysUngroupAction"));
                ungroupKeys->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_G));
                ungroupKeys->setToolTip(tr("Leave the keys as they look: the group's "
                                           "offset and zoom go into each of them"));
            } else {
                groupKeys = menu.addAction(tr("Group keyframes (%1)").arg(m_keySel.keys.size()));
                groupKeys->setObjectName(QStringLiteral("keysGroupAction"));
                groupKeys->setShortcut(QKeySequence(Qt::Key_G));
                groupKeys->setToolTip(tr("Offset and zoom these keys together, as one group"));
            }
        }
        if (onDiamond && diamondInSelection) {
            copyKeyframe = menu.addAction(tr("Copy keyframe"));
            copyKeyframe->setObjectName(QStringLiteral("keyframeCopyAction"));
            copyKeyframe->setEnabled(!multi);
        }
        if (copyKeyframe || copyKeys || pasteKeys || deleteKeys)
            menu.addSeparator();
        QAction *split = menu.addAction(tr("Split here"));
        split->setObjectName(QStringLiteral("clipSplitAction"));
        split->setEnabled(single && splitSrc > r.clip.trimInMs + kMinTrimMs &&
                          splitSrc < r.clip.trimOutMs - kMinTrimMs);

        // Playback speed. Slow motion: 4K 120 fps at 0.25x shows every
        // source frame at a 30 fps output. Fast forward up to 16x, for the
        // long stretches of a ride.
        QMenu *speedMenu = menu.addMenu(tr("Speed"));
        speedMenu->setObjectName(QStringLiteral("clipSpeedMenu"));
        speedMenu->setEnabled(single);
        QList<QAction *> speedActions;
        for (double sp : {0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 4.0, 8.0, 16.0}) {
            QAction *a =
                speedMenu->addAction(sp == 1.0 ? tr("1× (normal)") : QStringLiteral("%1×").arg(sp));
            a->setCheckable(true);
            a->setChecked(std::abs(r.clip.speed - sp) < 1e-6);
            a->setData(sp);
            speedActions << a;
        }

        QAction *duplicate = menu.addAction(tr("Duplicate"));
        duplicate->setObjectName(QStringLiteral("clipDuplicateAction"));
        duplicate->setToolTip(tr("A copy of the clip right after it, with all its settings"));
        duplicate->setEnabled(single);
        QAction *insertBefore = menu.addAction(tr("Insert clip before…"));
        insertBefore->setEnabled(single);
        QAction *insertAfter = menu.addAction(tr("Insert clip after…"));
        insertAfter->setEnabled(single);
        QAction *showMarks = nullptr;
        if (r.clip.hiddenMarks > 0) {
            showMarks = menu.addAction(tr("Show hidden marks (%1)").arg(r.clip.hiddenMarks));
            showMarks->setObjectName(QStringLiteral("showHiddenMarksAction"));
            showMarks->setEnabled(single);
        }

        menu.addSeparator();
        QAction *copyGrade = menu.addAction(tr("Copy colour grade"));
        copyGrade->setEnabled(single);
        QAction *pasteGrade = menu.addAction(tr("Paste colour grade"));
        QAction *pasteGradeAll = menu.addAction(tr("Paste colour grade to all clips"));
        // Pasting is a bulk edit too: every selected main-track clip gets it.
        pasteGrade->setEnabled(m_canPasteGrade && selectedTrack.isEmpty() &&
                               !selectedMain.isEmpty());
        pasteGradeAll->setEnabled(m_canPasteGrade);
        menu.addSeparator();
        QAction *copyStab = menu.addAction(tr("Copy stabilization"));
        copyStab->setEnabled(single);
        QAction *pasteStab = menu.addAction(tr("Paste stabilization"));
        QAction *pasteStabAll = menu.addAction(tr("Paste stabilization to all clips"));
        pasteStab->setEnabled(m_canPasteStab && selectedTrack.isEmpty() && !selectedMain.isEmpty());
        pasteStabAll->setEnabled(m_canPasteStab);
        menu.addSeparator();

        QAction *moveL = menu.addAction(tr("Move left"));
        moveL->setEnabled(single && h.row > 0);
        QAction *moveR = menu.addAction(tr("Move right"));
        moveR->setEnabled(single && h.row < m_rows.size() - 1);
        menu.addSeparator();
        QAction *remove = menu.addAction(multi ? tr("Remove selected clips (%1)").arg(selectedCount)
                                               : tr("Remove clip"));
        remove->setObjectName(QStringLiteral("clipRemoveAction"));
        menu.addSeparator();
        const bool files = selectionHasFiles();
        QAction *report = menu.addAction(tr("Save clip &report…"));
        report->setObjectName(QStringLiteral("clipReportAction"));
        report->setEnabled(single && files);
        report->setToolTip(tr("Describe the clip's files and metadata, without its pictures, "
                              "for a problem report"));
        QAction *trash = menu.addAction(tr("Move to &trash"));
        trash->setObjectName(QStringLiteral("clipMoveToTrashAction"));
        trash->setEnabled(files);
        trash->setToolTip(files ? tr("Remove the selected clips and move their files to the trash")
                                : tr("A title, a gauge or a missing file has nothing to move"));
        QAction *wipe = menu.addAction(tr("&Delete permanently"));
        wipe->setObjectName(QStringLiteral("clipDeletePermanentlyAction"));
        wipe->setEnabled(files);
        wipe->setToolTip(files ? tr("Remove the selected clips and delete their files for good")
                               : tr("A title, a gauge or a missing file has nothing to delete"));

        QAction *chosen = menu.exec(e->globalPos());
        if (!chosen)
            return;
        if (copyKeyframe && chosen == copyKeyframe)
            emit reframeKeyCopyRequested(r.clip.id, diamondSourceMs);
        else if (pasteKeys && chosen == pasteKeys)
            emit keysPasteRequested(r.clip.id, playheadSrc);
        else if (copyKeys && chosen == copyKeys)
            emit keysCopyRequested(r.clip.id, m_keySel.keys);
        else if (deleteKeys && chosen == deleteKeys)
            deleteSelectedKeys();
        else if (groupKeys && chosen == groupKeys)
            emit keysGroupRequested(r.clip.id, m_keySel.keys);
        else if (ungroupKeys && chosen == ungroupKeys)
            emit keysUngroupRequested(r.clip.id, selectedKeyGroup());
        else if (chosen == split)
            emit clipSplitRequested(r.clip.id, splitSrc);
        else if (chosen == duplicate)
            emit clipDuplicateRequested(r.clip.id);
        else if (showMarks && chosen == showMarks)
            emit hiddenMarksShowRequested(r.clip.id);
        else if (chosen == moveL)
            emit clipMoved(r.clip.id, h.row - 1);
        else if (chosen == moveR)
            emit clipMoved(r.clip.id, h.row + 1);
        else if (chosen == remove)
            emit clipsRemoveRequested(selectedMain, selectedTrack);
        else if (chosen == report)
            emit clipReportRequested(selectedMain, selectedTrack);
        else if (chosen == trash)
            emit clipsTrashRequested(selectedMain, selectedTrack);
        else if (chosen == wipe)
            emit clipsDeletePermanentlyRequested(selectedMain, selectedTrack);
        else if (chosen == insertBefore)
            emit addClipRequested(h.row);
        else if (chosen == insertAfter)
            emit addClipRequested(h.row + 1);
        else if (chosen == copyGrade)
            emit gradeCopyRequested(r.clip.id);
        else if (chosen == pasteGrade) {
            for (const int id : selectedMain)
                emit gradePasteRequested(id);
        } else if (chosen == pasteGradeAll)
            emit gradePasteAllRequested();
        else if (chosen == copyStab)
            emit stabilizationCopyRequested(r.clip.id);
        else if (chosen == pasteStab) {
            for (const int id : selectedMain)
                emit stabilizationPasteRequested(id);
        } else if (chosen == pasteStabAll)
            emit stabilizationPasteAllRequested();
        else if (speedActions.contains(chosen))
            emit clipSpeedRequested(r.clip.id, chosen->data().toDouble());
        return;
    }

    if (h.kind == Hit::TrackClip) {
        const int clickedId = m_tracks[h.track].clips[h.clip].id;
        // As on the main track: a right-click outside the selection selects
        // the clip alone; inside it, the whole selection keeps its menu. It
        // becomes the last clicked clip either way.
        if (!m_selectedTrackIds.contains(clickedId))
            selectOnlyClip(0, clickedId);
        setSelectionAnchor(0, clickedId);
        emit trackClipSelected(clickedId);
        const TrackClipView &c = m_tracks[h.track].clips[h.clip];
        const QVector<int> selectedMain = selectedMainClipIds();
        const QVector<int> selectedTrack = selectedTrackClipIds();
        const int selectedCount = int(selectedMain.size() + selectedTrack.size());
        const bool multi = selectedCount > 1;
        const bool single = selectedCount == 1;
        const qint64 atSrc = c.trimInMs + std::llround((atMs - c.startMs) * c.speed);
        QAction *deleteKeys = nullptr; // its selected look keys, as a video clip's
        if (keySelectionTrackClipId() == c.id) {
            deleteKeys = menu.addAction(tr("Delete keyframes (%1)").arg(m_keySel.keys.size()));
            deleteKeys->setObjectName(QStringLiteral("keysDeleteAction"));
            deleteKeys->setEnabled(!multi);
            menu.addSeparator();
        }
        QAction *split = menu.addAction(tr("Split here"));
        split->setObjectName(QStringLiteral("trackClipSplitAction"));
        split->setEnabled(single && atSrc > c.trimInMs + kMinTrimMs &&
                          atSrc < c.trimOutMs - kMinTrimMs);
        QAction *link = nullptr;
        if (c.linked)
            link = menu.addAction(tr("Unlink from video clip"));
        else if (c.linkable)
            link = menu.addAction(tr("Link to video clip"));
        if (link)
            link->setEnabled(single);
        QAction *sound = nullptr;
        if (c.hasSound) {
            sound = menu.addAction(tr("Put its sound on an audio track"));
            sound->setEnabled(single);
        }
        const bool wasLinked = c.linked;
        menu.addSeparator();
        QAction *remove = menu.addAction(multi ? tr("Remove selected clips (%1)").arg(selectedCount)
                                         : m_tracks[h.track].video ? tr("Remove overlay clip")
                                                                   : tr("Remove audio clip"));
        remove->setObjectName(QStringLiteral("clipRemoveAction"));
        menu.addSeparator();
        const bool files = selectionHasFiles();
        QAction *report = menu.addAction(tr("Save clip &report…"));
        report->setObjectName(QStringLiteral("clipReportAction"));
        report->setEnabled(single && files);
        report->setToolTip(tr("Describe the clip's files and metadata, without its pictures, "
                              "for a problem report"));
        QAction *trash = menu.addAction(tr("Move to &trash"));
        trash->setObjectName(QStringLiteral("clipMoveToTrashAction"));
        trash->setEnabled(files);
        trash->setToolTip(files ? tr("Remove the selected clips and move their files to the trash")
                                : tr("A title, a gauge or a missing file has nothing to move"));
        QAction *wipe = menu.addAction(tr("&Delete permanently"));
        wipe->setObjectName(QStringLiteral("clipDeletePermanentlyAction"));
        wipe->setEnabled(files);
        wipe->setToolTip(files ? tr("Remove the selected clips and delete their files for good")
                               : tr("A title, a gauge or a missing file has nothing to delete"));
        const int clipId = c.id; // `c` may not survive the menu's event loop
        QAction *chosen = menu.exec(e->globalPos());
        if (!chosen)
            return;
        if (deleteKeys && chosen == deleteKeys)
            deleteSelectedKeys();
        else if (chosen == split)
            emit trackClipSplitRequested(clipId, atMs);
        else if (chosen == link)
            emit audioClipLinkRequested(clipId, !wasLinked);
        else if (chosen == sound)
            emit overlayAudioRequested(clipId);
        else if (chosen == remove)
            emit clipsRemoveRequested(selectedMain, selectedTrack);
        else if (chosen == report)
            emit clipReportRequested(selectedMain, selectedTrack);
        else if (chosen == trash)
            emit clipsTrashRequested(selectedMain, selectedTrack);
        else if (chosen == wipe)
            emit clipsDeletePermanentlyRequested(selectedMain, selectedTrack);
        return;
    }

    // A video track with its own sound tracks: fold them away / back.
    QAction *fold = nullptr;
    const int foldTrack = h.track;
    if ((h.kind == Hit::Header || h.kind == Hit::TrackEmpty || h.kind == Hit::MainEmpty) &&
        hasOwnSound(foldTrack)) {
        fold = menu.addAction(isSoundCollapsed(videoTrackIdAt(foldTrack))
                                  ? tr("Show sound tracks")
                                  : tr("Fold sound tracks away"));
        menu.addSeparator();
    }

    // On an extra track: files of its kind; elsewhere, both.
    const int trackIndex = h.track;
    const bool onVideo = trackIndex >= 0 && m_tracks[trackIndex].video;
    const bool onAudio = trackIndex >= 0 && !onVideo;
    // Files are added onto the Audio group's tracks (or a new one), not a
    // video's own sound.
    const bool onAudioGroup = onAudio && m_tracks[trackIndex].group == TrackView::Group::Audio;
    QAction *addClip = nullptr, *addFile = nullptr, *addVideo = nullptr;
    if (trackIndex < 0)
        addClip = menu.addAction(tr("Add clip here…"));
    if (!onVideo) {
        addFile = menu.addAction(tr("Add audio file here…"));
        addFile->setEnabled(!m_rows.isEmpty());
    }
    if (!onAudio) {
        addVideo = menu.addAction(tr("Add PiP here…"));
        addVideo->setEnabled(!m_rows.isEmpty());
    }
    QAction *addTrack = menu.addAction(tr("Add audio track"));
    QAction *addVideoTrack = menu.addAction(tr("Add overlay track"));
    QAction *rename = nullptr, *up = nullptr, *down = nullptr, *removeTrack = nullptr;
    int downTo = -1;
    if (trackIndex >= 0) {
        // Tracks move within their group, an overlay track with its audio
        // track; that one only with it.
        int first = 0, end = 0;
        groupSpan(trackIndex, &first, &end);
        const bool overlayAudio = m_tracks[trackIndex].overlayAudio;
        downTo = m_tracks[trackIndex].video ? unitEnd(trackIndex) : trackIndex + 1;
        menu.addSeparator();
        rename = menu.addAction(tr("Rename track…"));
        // An overlay track's place is its layer: say which way it goes.
        const bool video = m_tracks[trackIndex].video;
        up = menu.addAction(video ? tr("Bring forward") : tr("Move track up"));
        up->setObjectName(QStringLiteral("trackUpAction"));
        up->setEnabled(!overlayAudio && trackIndex > first);
        down = menu.addAction(video ? tr("Send backward") : tr("Move track down"));
        down->setObjectName(QStringLiteral("trackDownAction"));
        down->setEnabled(!overlayAudio && downTo < end);
        removeTrack = menu.addAction(tr("Remove track “%1”").arg(m_tracks[trackIndex].name));
    }
    menu.addSeparator();
    QAction *zin = menu.addAction(tr("Zoom in"));
    QAction *zout = menu.addAction(tr("Zoom out"));
    zout->setEnabled(zoomed());
    QAction *zfit = menu.addAction(tr("Zoom to fit"));
    zfit->setEnabled(zoomed());
    const int trackId = trackIndex >= 0 ? m_tracks[trackIndex].id : 0;
    QAction *chosen = menu.exec(e->globalPos());
    if (!chosen)
        return;
    if (chosen == fold)
        toggleSound(foldTrack);
    else if (chosen == addClip)
        emit addClipRequested(insertIndexAt(atMs));
    else if (chosen == addFile)
        emit addAudioFileRequested(onAudioGroup ? trackId : 0, std::min(atMs, m_totalMs));
    else if (chosen == addVideo)
        emit addVideoFileRequested(onVideo ? trackId : 0, std::min(atMs, m_totalMs));
    else if (chosen == addTrack)
        emit addAudioTrackRequested();
    else if (chosen == addVideoTrack)
        emit addVideoTrackRequested();
    else if (chosen == rename)
        startRename(trackIndex);
    else if (chosen == up)
        emit trackMoved(trackId, trackIndex - 1);
    else if (chosen == down)
        emit trackMoved(trackId, downTo);
    else if (chosen == removeTrack)
        emit trackRemoveRequested(trackId);
    else if (chosen == zin)
        zoomBy(kWheelZoom,
               e->pos().x() >= contentLeft() ? e->pos().x() : contentLeft() + contentWidth() / 2);
    else if (chosen == zout)
        zoomBy(1.0 / kWheelZoom,
               e->pos().x() >= contentLeft() ? e->pos().x() : contentLeft() + contentWidth() / 2);
    else if (chosen == zfit)
        zoomToFit();
}
