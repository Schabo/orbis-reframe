#include "TimelineWidget.h"

#include <QGuiApplication>

#include "Theme.h"
#include "TimelineWidgetLayout.h"

#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>

using namespace timelinelayout;

TimelineWidget::TimelineWidget(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    // A click here edits the timeline, so the keys follow it: a Media list
    // left with the focus would keep Delete and Space for its own files.
    setFocusPolicy(Qt::ClickFocus);
    setContextMenuPolicy(Qt::DefaultContextMenu);
    // Takes the height it's given (the window's splitter); rows that don't
    // fit scroll under the ruler.
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    m_vscroll = new QScrollBar(Qt::Vertical, this);
    m_vscroll->setObjectName(QStringLiteral("timelineVScroll"));
    m_vscroll->hide();
    connect(m_vscroll, &QScrollBar::valueChanged, this, [this](int v) {
        if (v == m_viewTopPx)
            return;
        m_viewTopPx = v;
        rebuildLayout();
        update();
    });
    m_hscroll = new QScrollBar(Qt::Horizontal, this);
    m_hscroll->setObjectName(QStringLiteral("timelineHScroll"));
    m_hscroll->setEnabled(false);
    connect(m_hscroll, &QScrollBar::valueChanged, this, [this](int v) {
        m_viewStartMs = v;
        rebuildLayout();
        update();
    });
    setAcceptDrops(true);
    m_autoScroll = new QTimer(this);
    m_autoScroll->setInterval(30);
    connect(m_autoScroll, &QTimer::timeout, this, &TimelineWidget::autoScrollTick);
    layoutRows();
}

int TimelineWidget::mainTop() const { return kRulerH - m_viewTopPx; }

void TimelineWidget::layoutRows()
{
    // Under the main track, a gap wherever a new group starts (the main
    // track's own sound is its group). Folded-away sound tracks take no
    // room; their rows sit at their video track's, out of sight.
    m_trackY.resize(m_tracks.size());
    m_shown.resize(m_tracks.size());
    int y = kMainH + kRowGap;
    auto prev = TrackView::Group::Main;
    int video = -1; // the overlay track the next audio track belongs to
    for (int i = 0; i < m_tracks.size(); ++i) {
        const TrackView &t = m_tracks[i];
        if (t.group != prev)
            y += kGroupGap;
        prev = t.group;
        if (t.video)
            video = i;
        const bool own = t.group == TrackView::Group::Main || (t.overlayAudio && video >= 0);
        const int owner = t.group == TrackView::Group::Main ? -1 : video;
        m_shown[i] = !(own && isSoundCollapsed(videoTrackIdAt(owner)));
        if (!m_shown[i]) {
            m_trackY[i] = owner < 0 ? 0 : m_trackY[owner];
            continue;
        }
        m_trackY[i] = y;
        y += trackH(i) + kRowGap;
    }
    m_rowsEndY = y;
}

bool TimelineWidget::hasOwnSound(int trackIndex) const
{
    if (trackIndex < 0)
        return !m_tracks.isEmpty() && m_tracks.first().group == TrackView::Group::Main;
    return m_tracks[trackIndex].video && unitEnd(trackIndex) > trackIndex + 1;
}

QRect TimelineWidget::foldBox(int trackIndex) const
{
    const int top = trackIndex < 0 ? mainTop() : trackTop(trackIndex);
    const int h = trackIndex < 0 ? kMainH : trackH(trackIndex);
    return QRect(2, top + (h - 14) / 2, kNameX - 4, 14);
}

int TimelineWidget::overlayLayer(int trackIndex, int *count) const
{
    int layer = 0, n = 0;
    for (int i = 0; i < m_tracks.size(); ++i)
        if (m_tracks[i].video) {
            ++n;
            if (i == trackIndex)
                layer = n;
        }
    if (count)
        *count = n;
    return layer;
}

QRect TimelineWidget::layerBox(int trackIndex) const
{
    const QRect mb = muteBox(trackTop(trackIndex), trackH(trackIndex));
    return QRect(mb.left() - 4 - kLayerBoxW, mb.top(), kLayerBoxW, mb.height());
}

QString TimelineWidget::layerToolTip(int trackIndex) const
{
    int count = 0;
    const int layer = overlayLayer(trackIndex, &count);
    if (count <= 1)
        return tr("Layer 1: the only overlay track, drawn over the main video.");
    if (layer == 1)
        return tr("Layer 1 of %1: drawn in front of the other overlays. Send it backward from "
                  "the right-click menu or by dragging this header down.")
            .arg(count);
    if (layer == count)
        return tr("Layer %1 of %1: drawn behind the other overlays. Bring it forward from the "
                  "right-click menu or by dragging this header up.")
            .arg(count);
    return tr("Layer %1 of %2: drawn behind the overlay tracks above it and in front of those "
              "below. Lower numbers are in front.")
        .arg(layer)
        .arg(count);
}

void TimelineWidget::setSoundCollapsed(int videoTrackId, bool collapsed)
{
    if (collapsed == isSoundCollapsed(videoTrackId))
        return;
    if (collapsed)
        m_collapsedSound.insert(videoTrackId);
    else
        m_collapsedSound.remove(videoTrackId);
    layoutRows();
    rebuildLayout();
    updateGeometry();
    update();
}

void TimelineWidget::toggleSound(int trackIndex)
{
    const int id = videoTrackIdAt(trackIndex);
    const bool collapsed = !isSoundCollapsed(id);
    setSoundCollapsed(id, collapsed);
    emit soundCollapsedToggled(id, collapsed);
}

int TimelineWidget::trackH(int index) const { return m_tracks[index].video ? kOverlayH : kTrackH; }

int TimelineWidget::trackTop(int trackIndex) const
{
    return mainTop() + (trackIndex < m_trackY.size() ? m_trackY[trackIndex] : m_rowsEndY);
}

void TimelineWidget::groupSpan(int index, int *first, int *end) const
{
    *first = *end = index;
    while (*first > 0 && m_tracks[*first - 1].group == m_tracks[index].group)
        --*first;
    while (*end < m_tracks.size() && m_tracks[*end].group == m_tracks[index].group)
        ++*end;
}

int TimelineWidget::unitEnd(int index) const
{
    ++index;
    while (index < m_tracks.size() && m_tracks[index].overlayAudio)
        ++index;
    return index;
}

int TimelineWidget::rowsHeight() const
{
    // All rows, unscrolled, plus a little air above the scrollbar.
    return trackTop(static_cast<int>(m_tracks.size())) + m_viewTopPx - kRulerH + 2;
}

int TimelineWidget::scrollBarTop() const { return std::max(kRulerH, height() - kScrollH); }

int TimelineWidget::maxViewTop() const
{
    return std::max(0, rowsHeight() - (scrollBarTop() - kRulerH));
}

QSize TimelineWidget::sizeHint() const { return QSize(480, kRulerH + rowsHeight() + kScrollH + 6); }

QSize TimelineWidget::minimumSizeHint() const
{
    // The ruler, the main track and the scrollbar; the rest scrolls.
    return QSize(200, kRulerH + kMainH + kRowGap + 2 + kScrollH);
}

void TimelineWidget::setClips(const QVector<Clip> &clips)
{
    m_clips = clips;
    // A selection or a selected keyframe block of a clip that is gone (an
    // undo, a delete) is dropped.
    QSet<int> alive;
    for (const Clip &c : clips)
        alive.insert(c.id);
    m_selectedMainIds.intersect(alive);
    m_shiftBaseMain.intersect(alive);
    dropGoneSelectionAnchor();
    if (m_activeClipId > 0 && !alive.contains(m_activeClipId))
        m_activeClipId = -1;
    if (m_keySel.clipId && !m_keySel.overlay) {
        const auto it = std::find_if(clips.begin(), clips.end(),
                                     [&](const Clip &c) { return c.id == m_keySel.clipId; });
        bool stale = it == clips.end() || it->keySourceMs != m_keySel.clipKeys;
        // A picked offset key goes when its key does (a delete, an undo).
        if (!stale && m_keySel.offsetGroup > 0) {
            const int ai = it->offsetKeyMs.indexOf(m_keySel.keys.value(0));
            stale = ai < 0 || it->offsetKeyGroup.value(ai, 0) != m_keySel.offsetGroup;
        }
        if (stale) {
            m_keySel = KeySelection();
            emit keySelectionChanged();
        }
    }
    followDrag(nullptr); // before rebuildLayout: m_rows still has the old clips
    rebuildLayout();
    // The export range: what's left of it on a shorter timeline.
    if (hasExportRange())
        setExportRange(m_rangeFromMs, m_rangeToMs);
    update();
}

void TimelineWidget::setExportRange(qint64 fromMs, qint64 toMs)
{
    fromMs = std::clamp<qint64>(fromMs, 0, m_totalMs);
    toMs = std::clamp<qint64>(toMs, 0, m_totalMs);
    if (toMs - fromMs < kMinRangeMs)
        fromMs = toMs = 0;
    if (fromMs == m_rangeFromMs && toMs == m_rangeToMs)
        return;
    m_rangeFromMs = fromMs;
    m_rangeToMs = toMs;
    update();
    emit exportRangeChanged(fromMs, toMs);
}

void TimelineWidget::setRangeSelectMode(bool on)
{
    if (on == m_rangeSelect)
        return;
    if (!on && m_drag == Drag::RangeNew)
        endDrag();
    m_rangeSelect = on;
    setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
    emit rangeSelectModeChanged(on);
}

QRect TimelineWidget::rangeHandle(bool end) const
{
    if (!hasExportRange())
        return {};
    // A tab hanging inward from the end's line, the ruler's height.
    constexpr int w = 9;
    const int x = xForTimelineMs(end ? m_rangeToMs : m_rangeFromMs);
    return end ? QRect(x - w, 0, w + 1, kRulerH) : QRect(x, 0, w + 1, kRulerH);
}

int TimelineWidget::rangeEdgeAt(QPoint pos) const
{
    if (!hasExportRange() || pos.x() < contentLeft())
        return 0;
    // Forgiven a few px; the nearer end when both are that close.
    const QRect in = rangeHandle(false).adjusted(-3, 0, 3, 3);
    const QRect out = rangeHandle(true).adjusted(-3, 0, 3, 3);
    const int dIn = std::abs(pos.x() - xForTimelineMs(m_rangeFromMs));
    const int dOut = std::abs(pos.x() - xForTimelineMs(m_rangeToMs));
    const bool onIn = in.contains(pos) || (m_rangeSelect && dIn <= kEdgeGrabPx);
    const bool onOut = out.contains(pos) || (m_rangeSelect && dOut <= kEdgeGrabPx);
    if (onIn && onOut)
        return dIn <= dOut ? 1 : 2;
    return onIn ? 1 : onOut ? 2 : 0;
}

void TimelineWidget::rangeDragTo(Drag drag, qint64 ms)
{
    // Shift held: no snapping, for an end just short of a cut.
    if (!(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier))
        ms = snapMs(ms, -1, m_rangePressPlayheadMs);
    ms = std::min(ms, m_totalMs);
    switch (drag) {
    case Drag::RangeNew:
        setExportRange(std::min(ms, m_rangeAnchorMs), std::max(ms, m_rangeAnchorMs));
        break;
    case Drag::RangeIn:
        setExportRange(std::min(ms, m_rangeToMs - kMinRangeMs), m_rangeToMs);
        break;
    case Drag::RangeOut:
        setExportRange(m_rangeFromMs, std::max(ms, m_rangeFromMs + kMinRangeMs));
        break;
    default:
        break;
    }
}

void TimelineWidget::setTransitions(const QVector<TransitionView> &transitions)
{
    m_transitions = transitions;
    update();
}

void TimelineWidget::setSelectedTransition(int leftClipId)
{
    if (leftClipId == m_selectedTransition)
        return;
    m_selectedTransition = leftClipId;
    update();
}

QRect TimelineWidget::transitionRect(int index) const
{
    const TransitionView &t = m_transitions[index];
    for (int i = 0; i + 1 < m_rows.size(); ++i) {
        if (m_rows[i].clip.id != t.leftClipId)
            continue;
        const qint64 cut = m_rows[i + 1].startMs;
        const int x0 = xForTimelineMs(cut - t.durationMs / 2);
        const int x1 = xForTimelineMs(cut + t.durationMs / 2);
        const int cx = xForTimelineMs(cut);
        // Never thinner than something to click; in the top half of the
        // row, clear of the trim edges' lower half and the key diamonds.
        const int half = std::max(kTransitionMinW / 2, (x1 - x0) / 2);
        return QRect(cx - half, mainTop() + 3, 2 * half, kTransitionH);
    }
    return {};
}

void TimelineWidget::setTracks(const QVector<TrackView> &tracks)
{
    const bool resized = tracks.size() != m_tracks.size();
    const QVector<TrackView> oldTracks = std::exchange(m_tracks, tracks);
    // A selected extra-track clip that is gone (an undo, a delete) is
    // dropped; so is the active one.
    QSet<int> alive;
    for (const TrackView &t : tracks)
        for (const TrackClipView &c : t.clips)
            alive.insert(c.id);
    m_selectedTrackIds.intersect(alive);
    m_shiftBaseTrack.intersect(alive);
    dropGoneSelectionAnchor();
    if (m_selectedAudioId > 0 && !alive.contains(m_selectedAudioId))
        m_selectedAudioId = -1;
    // An overlay clip's selected keys, as for a main clip's (setClips).
    if (m_keySel.clipId && m_keySel.overlay) {
        const TrackClipView *c = trackClipById(m_keySel.clipId);
        if (!c || c->keySourceMs != m_keySel.clipKeys)
            m_keySel = KeySelection();
    }
    layoutRows();
    followDrag(&oldTracks);
    rebuildLayout();
    if (resized)
        updateGeometry();
    update();
}

void TimelineWidget::setPlayhead(qint64 timelineMs)
{
    timelineMs = std::clamp<qint64>(timelineMs, 0, m_totalMs);
    if (timelineMs == m_playheadMs)
        return;
    m_playheadMs = timelineMs;
    // Zoomed in and the playhead ran off screen (playback): page to it. Not
    // mid-drag -- the edge auto-scroll owns the view then.
    const qint64 span = visibleSpanMs();
    if (zoomed() && m_drag == Drag::None &&
        (timelineMs < m_viewStartMs || timelineMs > m_viewStartMs + span))
        scrollToMs(timelineMs - span / 10);
    update();
}

void TimelineWidget::setCanPasteGrade(bool canPaste) { m_canPasteGrade = canPaste; }

void TimelineWidget::setCanPasteStabilization(bool canPaste) { m_canPasteStab = canPaste; }

void TimelineWidget::setReframeKeysCopied(int count) { m_copiedKeys = count; }

void TimelineWidget::setActiveClip(int clipId)
{
    if (clipId == m_activeClipId)
        return;
    m_activeClipId = clipId;
    rebuildLayout();
    update();
}

void TimelineWidget::setSelectedTrackClip(int clipId)
{
    if (clipId == m_selectedAudioId)
        return;
    m_selectedAudioId = clipId;
    update();
}

void TimelineWidget::setSelectedClips(const QVector<int> &mainClipIds,
                                      const QVector<int> &trackClipIds)
{
    QSet<int> mainIds;
    QSet<int> trackIds;
    for (const int id : mainClipIds)
        if (id > 0)
            mainIds.insert(id);
    for (const int id : trackClipIds)
        if (id > 0)
            trackIds.insert(id);
    if (mainIds == m_selectedMainIds && trackIds == m_selectedTrackIds)
        return;
    assignClipSelection(mainIds, trackIds);
    keepShiftBase();
}

void TimelineWidget::assignClipSelection(const QSet<int> &mainIds, const QSet<int> &trackIds)
{
    if (mainIds == m_selectedMainIds && trackIds == m_selectedTrackIds)
        return;
    m_selectedMainIds = mainIds;
    m_selectedTrackIds = trackIds;
    update();
}

void TimelineWidget::keepShiftBase()
{
    m_shiftBaseMain = m_selectedMainIds;
    m_shiftBaseTrack = m_selectedTrackIds;
}

QVector<int> TimelineWidget::selectedMainClipIds() const
{
    QVector<int> ids;
    for (const Row &r : m_rows)
        if (m_selectedMainIds.contains(r.clip.id))
            ids.push_back(r.clip.id);
    return ids;
}

QVector<int> TimelineWidget::selectedTrackClipIds() const
{
    QVector<int> ids;
    for (const TrackView &t : m_tracks)
        for (const TrackClipView &c : t.clips)
            if (m_selectedTrackIds.contains(c.id))
                ids.push_back(c.id);
    return ids;
}

bool TimelineWidget::hasClipSelection() const
{
    for (const Row &r : m_rows)
        if (m_selectedMainIds.contains(r.clip.id))
            return true;
    for (const TrackView &t : m_tracks)
        for (const TrackClipView &c : t.clips)
            if (m_selectedTrackIds.contains(c.id))
                return true;
    return false;
}

void TimelineWidget::selectOnlyClip(int mainClipId, int trackClipId)
{
    setSelectedClips(mainClipId > 0 ? QVector<int>{mainClipId} : QVector<int>(),
                     trackClipId > 0 ? QVector<int>{trackClipId} : QVector<int>());
    keepShiftBase(); // a plain click starts over, also when it was selected alone
}

bool TimelineWidget::selectionHasFiles() const
{
    bool any = false;
    for (const Row &r : m_rows)
        if (m_selectedMainIds.contains(r.clip.id)) {
            any = true;
            if (r.clip.missing)
                return false;
        }
    for (const TrackView &t : m_tracks)
        for (const TrackClipView &c : t.clips)
            if (m_selectedTrackIds.contains(c.id)) {
                any = true;
                if (c.missing || c.drawn)
                    return false;
            }
    return any;
}

void TimelineWidget::resizeEvent(QResizeEvent *) { rebuildLayout(); }

void TimelineWidget::rebuildLayout()
{
    m_rows.clear();
    m_totalMs = 0;
    for (const Clip &c : m_clips)
        m_totalMs += c.timelineSpanMs();
    m_extentMs = m_totalMs;
    for (const TrackView &t : m_tracks)
        for (const TrackClipView &c : t.clips)
            m_extentMs = std::max(m_extentMs, c.endMs());
    m_viewTopPx = std::clamp(m_viewTopPx, 0, maxViewTop());
    clampView();
    updateScrollBar();

    qint64 acc = 0;
    for (const Clip &c : m_clips) {
        Row r;
        r.clip = c;
        r.startMs = acc;
        r.durMs = c.timelineSpanMs();
        const int x0 = xForTimelineMs(acc);
        const int x1 = xForTimelineMs(acc + r.durMs);
        r.rect = QRect(x0, mainTop(), std::max(1, x1 - x0), kMainH);
        m_rows.push_back(r);
        acc += r.durMs;
    }
}

int TimelineWidget::contentLeft() const { return kHeaderW + kMarginX; }

int TimelineWidget::contentWidth() const
{
    const int vscrollW = maxViewTop() > 0 ? kScrollH : 0;
    return std::max(1, width() - contentLeft() - kMarginX - vscrollW);
}

qint64 TimelineWidget::visibleSpanMs() const
{
    const qint64 ext = std::max<qint64>(m_extentMs, 1);
    return m_visibleMs > 0 && m_visibleMs < ext ? m_visibleMs : ext;
}

int TimelineWidget::xForTimelineMs(qint64 ms) const
{
    if (m_extentMs <= 0)
        return contentLeft();
    const double x = contentLeft() + double(ms - m_viewStartMs) * contentWidth() / visibleSpanMs();
    return int(std::clamp(x, -1.0e6, 1.0e6)); // far off screen when zoomed in; keep it an int
}

qint64 TimelineWidget::timelineMsAt(int x) const
{
    const double ms = m_viewStartMs + double(x - contentLeft()) * visibleSpanMs() / contentWidth();
    return std::clamp<qint64>(std::llround(ms), 0, m_extentMs);
}

void TimelineWidget::clampView()
{
    const qint64 ext = std::max<qint64>(m_extentMs, 1);
    if (m_visibleMs >= ext)
        m_visibleMs = 0; // zoomed out to (or past) the whole: fit
    m_viewStartMs =
        std::clamp<qint64>(m_viewStartMs, 0, std::max<qint64>(0, ext - visibleSpanMs()));
    if (!zoomed())
        m_viewStartMs = 0;
}

void TimelineWidget::updateScrollBar()
{
    const QSignalBlocker block(m_hscroll);
    const qint64 span = visibleSpanMs();
    const qint64 max = std::max<qint64>(0, m_extentMs - span);
    m_hscroll->setRange(0, int(std::min<qint64>(max, INT_MAX)));
    m_hscroll->setPageStep(int(std::min<qint64>(span, INT_MAX)));
    m_hscroll->setSingleStep(int(std::max<qint64>(1, span / 20)));
    m_hscroll->setValue(int(std::min<qint64>(m_viewStartMs, INT_MAX)));
    m_hscroll->setEnabled(zoomed());
    m_hscroll->setGeometry(contentLeft(), scrollBarTop(), contentWidth(), kScrollH);

    const QSignalBlocker blockV(m_vscroll);
    const int rowsView = scrollBarTop() - kRulerH;
    m_vscroll->setRange(0, maxViewTop());
    m_vscroll->setPageStep(std::max(1, rowsView));
    m_vscroll->setSingleStep(kTrackH + kRowGap);
    m_vscroll->setValue(m_viewTopPx);
    m_vscroll->setGeometry(width() - kScrollH, kRulerH, kScrollH, rowsView);
    m_vscroll->setVisible(maxViewTop() > 0);
}

void TimelineWidget::scrollRowsBy(int dy)
{
    const int top = std::clamp(m_viewTopPx + dy, 0, maxViewTop());
    if (top == m_viewTopPx)
        return;
    m_viewTopPx = top;
    rebuildLayout();
    update();
}

void TimelineWidget::scrollToMs(qint64 viewStartMs)
{
    m_viewStartMs = viewStartMs;
    rebuildLayout(); // clamps, moves the scrollbar
    update();
}

void TimelineWidget::zoomBy(double factor, int anchorX)
{
    if (m_extentMs <= 0 || factor <= 0.0)
        return;
    const double anchorMs =
        m_viewStartMs + double(anchorX - contentLeft()) * visibleSpanMs() / contentWidth();
    const qint64 ext = std::max<qint64>(m_extentMs, 1);
    const qint64 span = std::clamp<qint64>(std::llround(visibleSpanMs() / factor),
                                           std::min(kMinVisibleMs, ext), ext);
    m_visibleMs = span >= ext ? 0 : span;
    m_viewStartMs =
        std::llround(anchorMs - double(anchorX - contentLeft()) * span / contentWidth());
    rebuildLayout();
    update();
}

void TimelineWidget::zoomIn()
{
    const int px = xForTimelineMs(m_playheadMs);
    const bool inView = px >= contentLeft() && px <= contentLeft() + contentWidth();
    zoomBy(kWheelZoom, inView ? px : contentLeft() + contentWidth() / 2);
}

void TimelineWidget::zoomOut()
{
    const int px = xForTimelineMs(m_playheadMs);
    const bool inView = px >= contentLeft() && px <= contentLeft() + contentWidth();
    zoomBy(1.0 / kWheelZoom, inView ? px : contentLeft() + contentWidth() / 2);
}

void TimelineWidget::zoomToFit()
{
    m_visibleMs = 0;
    m_viewStartMs = 0;
    rebuildLayout();
    update();
}

void TimelineWidget::wheelEvent(QWheelEvent *e)
{
    const QPoint d = e->angleDelta();
    const int x = int(e->position().x());
    if (e->modifiers() & Qt::ControlModifier) {
        if (d.y() != 0)
            zoomBy(std::pow(kWheelZoom, d.y() / 120.0), x);
    } else if (x < kHeaderW || (e->modifiers() & Qt::ShiftModifier)) {
        // Over the track headers, or with Shift: up / down through the
        // tracks, a track per notch.
        const int notch = d.y() != 0 ? d.y() : d.x();
        scrollRowsBy(-std::lround(notch / 120.0 * (kTrackH + kRowGap)));
    } else if (zoomed()) {
        // Either wheel axis pans; a notch moves a tenth of the view.
        const int notch = d.x() != 0 ? d.x() : d.y();
        scrollToMs(m_viewStartMs - std::llround(notch / 120.0 * visibleSpanMs() / 10.0));
    }
    e->accept();
}

QRect TimelineWidget::trackClipRect(int trackIndex, const TrackClipView &c) const
{
    const int x0 = xForTimelineMs(c.startMs);
    const int x1 = xForTimelineMs(c.endMs());
    return QRect(x0, trackTop(trackIndex), std::max(2, x1 - x0), trackH(trackIndex));
}

int TimelineWidget::trackAtY(int y) const
{
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (!trackShown(i))
            continue;
        const int top = trackTop(i);
        if (y >= top - kRowGap / 2 && y < top + trackH(i) + kRowGap)
            return i;
    }
    return -1;
}

QRect TimelineWidget::rubberBandRect() const
{
    const QPoint start(xForTimelineMs(m_rubberStartMs), m_rubberStartContentY - m_viewTopPx);
    const QPoint end(xForTimelineMs(m_rubberEndMs), m_rubberEndContentY - m_viewTopPx);
    return QRect(start, end).normalized();
}

void TimelineWidget::startRubberBand(qint64 startMs, int startContentY, RubberBandMode mode)
{
    m_drag = Drag::RubberBand;
    m_rubberMode = mode;
    m_rubberStartMs = m_rubberEndMs = startMs;
    m_rubberStartContentY = m_rubberEndContentY = startContentY;
    // A flip works from the selection at the press, so a clip the rectangle
    // leaves again goes back to how it was. A Shift range adds to the
    // selection from before the last Shift range, so a second Shift+click
    // replaces the first one's range and keeps the clips picked with Ctrl.
    switch (mode) {
    case RubberBandMode::Flip:
        m_rubberBaseMain = m_selectedMainIds;
        m_rubberBaseTrack = m_selectedTrackIds;
        break;
    case RubberBandMode::Range:
        m_rubberBaseMain = m_shiftBaseMain;
        m_rubberBaseTrack = m_shiftBaseTrack;
        break;
    case RubberBandMode::Replace:
        m_rubberBaseMain.clear();
        m_rubberBaseTrack.clear();
        break;
    }
    update();
}

void TimelineWidget::updateRubberBand(QPoint pos)
{
    m_rubberEndMs = timelineMsAt(pos.x());
    m_rubberEndContentY = pos.y() + m_viewTopPx;
    applyRubberBand();
    update(); // the rectangle follows the pointer even over empty space
}

void TimelineWidget::applyRubberBand()
{
    QSet<int> mainIds = m_rubberBaseMain;
    QSet<int> trackIds = m_rubberBaseTrack;
    const QRect band = rubberBandRect();
    for (const Row &r : m_rows)
        if (band.intersects(r.rect)) {
            if (m_rubberMode == RubberBandMode::Flip && mainIds.contains(r.clip.id))
                mainIds.remove(r.clip.id);
            else
                mainIds.insert(r.clip.id);
        }
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (!trackShown(i))
            continue;
        for (const TrackClipView &c : m_tracks[i].clips)
            if (band.intersects(trackClipRect(i, c))) {
                if (m_rubberMode == RubberBandMode::Flip && trackIds.contains(c.id))
                    trackIds.remove(c.id);
                else
                    trackIds.insert(c.id);
            }
    }
    assignClipSelection(mainIds, trackIds);
}

void TimelineWidget::setSelectionAnchor(int mainClipId, int trackClipId)
{
    m_selectionAnchorMainId = mainClipId > 0 ? mainClipId : 0;
    m_selectionAnchorTrackId = m_selectionAnchorMainId ? 0 : std::max(0, trackClipId);
}

void TimelineWidget::dropGoneSelectionAnchor()
{
    if (m_selectionAnchorMainId) {
        const auto it = std::find_if(m_clips.begin(), m_clips.end(), [&](const Clip &c) {
            return c.id == m_selectionAnchorMainId;
        });
        if (it == m_clips.end())
            m_selectionAnchorMainId = 0;
    }
    if (m_selectionAnchorTrackId) {
        if (!trackClipById(m_selectionAnchorTrackId))
            m_selectionAnchorTrackId = 0;
    }
}

bool TimelineWidget::selectionAnchorPoint(QPoint *pos) const
{
    QRect rc;
    if (m_selectionAnchorMainId) {
        for (const Row &r : m_rows)
            if (r.clip.id == m_selectionAnchorMainId)
                rc = r.rect;
    } else if (m_selectionAnchorTrackId) {
        for (int i = 0; i < m_tracks.size(); ++i) {
            if (!trackShown(i))
                continue;
            for (const TrackClipView &c : m_tracks[i].clips)
                if (c.id == m_selectionAnchorTrackId)
                    rc = trackClipRect(i, c);
        }
    }
    // The anchor can be gone after a selection made before it was set. One
    // selected clip stands in, so a Shift range still starts from the clip
    // the user picked.
    if (!rc.isValid() && m_selectedMainIds.size() == 1 && m_selectedTrackIds.isEmpty()) {
        for (const Row &r : m_rows)
            if (m_selectedMainIds.contains(r.clip.id))
                rc = r.rect;
    }
    if (!rc.isValid() && m_selectedTrackIds.size() == 1 && m_selectedMainIds.isEmpty()) {
        for (int i = 0; i < m_tracks.size(); ++i) {
            if (!trackShown(i))
                continue;
            for (const TrackClipView &c : m_tracks[i].clips)
                if (m_selectedTrackIds.contains(c.id))
                    rc = trackClipRect(i, c);
        }
    }
    if (!rc.isValid())
        return false;
    *pos = rc.center();
    return true;
}

void TimelineWidget::toggleClipInSelection(int mainClipId, int trackClipId)
{
    if (mainClipId > 0) {
        if (m_selectedMainIds.contains(mainClipId))
            m_selectedMainIds.remove(mainClipId);
        else
            m_selectedMainIds.insert(mainClipId);
    } else if (trackClipId > 0) {
        if (m_selectedTrackIds.contains(trackClipId))
            m_selectedTrackIds.remove(trackClipId);
        else
            m_selectedTrackIds.insert(trackClipId);
    }
    update();
}

TimelineWidget::Hit TimelineWidget::hitTest(QPoint pos) const
{
    Hit h;
    if (pos.y() < kRulerH) {
        h.kind = pos.x() < kHeaderW ? Hit::None : Hit::Ruler;
        return h;
    }
    if (pos.y() >= scrollBarTop()) // rows scrolled under the scrollbar
        return h;
    const bool inHeader = pos.x() < kHeaderW;
    if (pos.y() >= mainTop() - kRowGap / 2 && pos.y() < mainTop() + kMainH + kRowGap / 2) {
        if (inHeader) {
            h.kind = Hit::Header;
            return h;
        }
        for (int i = 0; i < m_transitions.size(); ++i) // over the clips
            if (transitionRect(i).contains(pos)) {
                h.kind = Hit::Transition;
                h.row = i;
                return h;
            }
        for (int i = 0; i < m_rows.size(); ++i)
            if (m_rows[i].rect.adjusted(0, 0, 1, 0).contains(pos)) {
                h.kind = Hit::MainClip;
                h.row = i;
                return h;
            }
        h.kind = Hit::MainEmpty;
        return h;
    }
    const int t = trackAtY(pos.y());
    if (t < 0)
        return h;
    h.track = t;
    if (inHeader) {
        h.kind = Hit::Header;
        return h;
    }
    // Topmost (last drawn) first.
    const QVector<TrackClipView> &clips = m_tracks[t].clips;
    for (int i = static_cast<int>(clips.size()) - 1; i >= 0; --i)
        if (trackClipRect(t, clips[i]).adjusted(-1, 0, 1, 0).contains(pos.x(), trackTop(t) + 1)) {
            h.kind = Hit::TrackClip;
            h.clip = i;
            return h;
        }
    h.kind = Hit::TrackEmpty;
    return h;
}

TimelineWidget::KeyHit TimelineWidget::keyAt(QPoint pos) const
{
    // Forgiving: the diamonds are 6 px wide, a click shouldn't need a pixel.
    constexpr int kKeyGrabPx = 6;
    KeyHit k;
    auto check = [&](int x, int cy, int index) {
        if (std::abs(pos.x() - x) <= kKeyGrabPx && std::abs(pos.y() - cy) <= kKeyGrabPx)
            k.index = index;
    };
    for (int i = 0; i < m_rows.size() && k.index < 0; ++i) {
        const Row &r = m_rows[i];
        if (pos.y() < r.rect.top() || pos.y() > r.rect.bottom())
            continue;
        const int my = r.rect.top() + kMarkInsetPx; // as drawn
        for (int j = 0; j < r.clip.marks.size(); ++j) {
            const qint64 ms = r.clip.marks[j].sourceMs;
            if (!r.clip.showsKeyAt(ms))
                continue;
            check(xForTimelineMs(r.startMs + r.clip.keyLocalMs(ms)), my, j);
            if (k.index >= 0) {
                k.row = i;
                k.mark = true;
                return k;
            }
        }
        const int cy = r.rect.bottom() - kKeyLaneH / 2; // as drawn
        // A keyframe group's offset keys come first: the small diamonds on its
        // box's top edge, just above the diamond row (a tighter grab).
        const int oy = cy - kOffsetKeyUpPx;
        for (int j = 0; j < r.clip.offsetKeyMs.size(); ++j) {
            const qint64 ks = r.clip.offsetKeyMs[j];
            if (!r.clip.showsKeyAt(ks))
                continue;
            const int x = xForTimelineMs(r.startMs + r.clip.keyLocalMs(ks));
            if (std::abs(pos.x() - x) <= kKeyGrabPx && std::abs(pos.y() - oy) <= 5) {
                k.row = i;
                k.index = j;
                k.group = r.clip.offsetKeyGroup.value(j, 0);
                return k;
            }
        }
        for (int j = 0; j < r.clip.keySourceMs.size(); ++j) {
            const qint64 ks = r.clip.keySourceMs[j];
            if (!r.clip.showsKeyAt(ks))
                continue;
            check(xForTimelineMs(r.startMs + r.clip.keyLocalMs(ks)), cy, j);
            if (k.index >= 0) {
                k.row = i;
                return k;
            }
        }
    }
    for (int t = 0; t < m_tracks.size() && k.index < 0; ++t) {
        if (!trackShown(t) || !m_tracks[t].video)
            continue;
        for (int c = 0; c < m_tracks[t].clips.size(); ++c) {
            const TrackClipView &tc = m_tracks[t].clips[c];
            if (tc.keySourceMs.isEmpty())
                continue;
            const QRect rc = trackClipRect(t, tc);
            if (pos.y() < rc.top() || pos.y() > rc.bottom())
                continue;
            const int cy = rc.bottom() - kOverlayLaneH / 2; // as drawn
            for (int j = 0; j < tc.keySourceMs.size(); ++j) {
                const qint64 ks = tc.keySourceMs[j];
                if (!tc.showsKeyAt(ks))
                    continue;
                check(xForTimelineMs(tc.keyTimelineMs(ks)), cy, j);
                if (k.index >= 0) {
                    k.track = t;
                    k.clip = c;
                    return k;
                }
            }
        }
    }
    return k;
}

QRect TimelineWidget::keyLaneRect(const QRect &rc, int laneH)
{
    return QRect(QPoint(rc.left() + kEdgeGrabPx + 1, rc.bottom() - laneH + 1),
                 QPoint(rc.right() - kEdgeGrabPx - 1, rc.bottom() - 1));
}

bool TimelineWidget::inKeyLane(int row, QPoint pos) const
{
    // Down to the clip's bottom edge: a press on its border is in the lane.
    return row >= 0 && row < m_rows.size() &&
           keyLaneRect(m_rows[row].rect, kKeyLaneH).adjusted(0, 0, 0, 1).contains(pos);
}

bool TimelineWidget::inOverlayLane(int track, int clip, QPoint pos) const
{
    return track >= 0 && track < m_tracks.size() && m_tracks[track].video && clip >= 0 &&
           clip < m_tracks[track].clips.size() &&
           keyLaneRect(trackClipRect(track, m_tracks[track].clips[clip]), kOverlayLaneH)
               .adjusted(0, 0, 0, 1)
               .contains(pos);
}

const TimelineWidget::TrackClipView *TimelineWidget::trackClipById(int id, int *trackIndex) const
{
    for (int t = 0; t < m_tracks.size(); ++t)
        for (const TrackClipView &c : m_tracks[t].clips)
            if (c.id == id) {
                if (trackIndex)
                    *trackIndex = t;
                return &c;
            }
    return nullptr;
}

// The stretches tinted in a key lane after a Ctrl sweep over `swept` flips
// the keys in it: what was tinted outside the sweep, and what of the sweep
// wasn't -- so the tint still covers exactly the selected keys.
static QVector<std::pair<qint64, qint64>> flipSpans(QVector<std::pair<qint64, qint64>> spans,
                                                    std::pair<qint64, qint64> swept)
{
    std::sort(spans.begin(), spans.end());
    QVector<std::pair<qint64, qint64>> merged; // the tint as disjoint stretches
    for (const auto &s : spans) {
        if (!merged.isEmpty() && s.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, s.second);
        else
            merged.push_back(s);
    }
    QVector<std::pair<qint64, qint64>> out;
    const auto add = [&out](qint64 from, qint64 to) {
        if (to > from)
            out.push_back({from, to});
    };
    qint64 uncovered = swept.first; // the sweep's start not yet tinted before
    for (const auto &[from, to] : merged) {
        add(from, std::min(to, swept.first));
        add(std::max(from, swept.second), to);
        if (to >= swept.first && from <= swept.second) {
            add(uncovered, std::min(from, swept.second));
            uncovered = std::max(uncovered, to);
        }
    }
    add(uncovered, swept.second);
    std::sort(out.begin(), out.end());
    return out;
}

void TimelineWidget::selectKeysTo(QPoint pos)
{
    // The clip swept: a main-track row (m_dragRow), or an overlay clip
    // (m_keySelBase's, looked up by id: the tracks may be handed in anew).
    int id = 0;
    qint64 start = 0, end = 0, trimIn = 0;
    double speed = 1.0;
    const QVector<qint64> *keys = nullptr;
    std::function<bool(qint64)> shows;
    std::function<qint64(qint64)> keyAtMs; // where a key's diamond is, timeline ms
    if (m_keySelBase.overlay) {
        const TrackClipView *c = trackClipById(m_keySelBase.clipId);
        if (!c)
            return;
        id = c->id;
        start = c->startMs;
        end = c->endMs();
        trimIn = c->trimInMs;
        speed = c->speed;
        keys = &c->keySourceMs;
        shows = [c](qint64 ks) { return c->showsKeyAt(ks); };
        keyAtMs = [c](qint64 ks) { return c->keyTimelineMs(ks); };
    } else {
        if (m_dragRow < 0 || m_dragRow >= m_rows.size())
            return;
        const Row &r = m_rows[m_dragRow];
        id = r.clip.id;
        start = r.startMs;
        end = r.startMs + r.durMs;
        trimIn = r.clip.trimInMs;
        speed = r.clip.speed;
        keys = &r.clip.keySourceMs;
        shows = [&r](qint64 ks) { return r.clip.showsKeyAt(ks); };
        keyAtMs = [&r](qint64 ks) { return r.startMs + r.clip.keyLocalMs(ks); };
    }
    // The sweep in timeline ms (the view may have scrolled since the
    // press), clamped to the clip: a key on its in or out point, outside
    // the lane, is still caught.
    const qint64 a = std::clamp(m_pressMs, start, end);
    const qint64 b = std::clamp(timelineMsAt(pos.x()), start, end);
    const qint64 lo = std::min(a, b), hi = std::max(a, b);
    const auto source = [&](qint64 ms) { return trimIn + std::llround((ms - start) * speed); };
    m_keySel = m_keySelBase;
    m_keySel.clipId = id;
    m_keySel.clipKeys = *keys;
    // Worked out from the press's selection on every move, so a key the
    // sweep leaves again is as it was.
    if (m_keyFlip)
        m_keySel.spans = flipSpans(m_keySel.spans, {source(lo), source(hi)});
    else
        m_keySel.spans.push_back({source(lo), source(hi)});
    for (const qint64 ks : *keys) {
        const qint64 t = keyAtMs(ks);
        if (!shows(ks) || t < lo || t > hi)
            continue;
        if (!m_keySel.keys.contains(ks))
            m_keySel.keys.push_back(ks);
        else if (m_keyFlip)
            m_keySel.keys.removeOne(ks);
    }
    std::sort(m_keySel.keys.begin(), m_keySel.keys.end());
    update();
    emit keySelectionChanged();
}

void TimelineWidget::clearKeySelection()
{
    if (!m_keySel.clipId)
        return;
    m_keySel = KeySelection();
    update();
    emit keySelectionChanged();
}

int TimelineWidget::selectedKeyGroup() const
{
    if (!hasKeySelection() || m_keySel.overlay || m_keySel.offsetGroup > 0)
        return 0;
    const auto it = std::find_if(m_clips.begin(), m_clips.end(),
                                 [this](const Clip &c) { return c.id == m_keySel.clipId; });
    if (it == m_clips.end() || m_keySel.keys.isEmpty())
        return 0;
    const int at = it->keySourceMs.indexOf(m_keySel.keys.first());
    const int group = at >= 0 ? it->keyGroup.value(at, 0) : 0;
    if (group <= 0)
        return 0;
    int inGroup = 0;
    for (int j = 0; j < it->keySourceMs.size(); ++j) {
        if (it->keyGroup.value(j, 0) != group)
            continue;
        ++inGroup;
        if (!m_keySel.keys.contains(it->keySourceMs[j]))
            return 0;
    }
    return inGroup == m_keySel.keys.size() ? group : 0;
}

void TimelineWidget::deleteSelectedKeys()
{
    if (!hasKeySelection())
        return;
    const KeySelection sel = m_keySel;
    clearKeySelection();
    if (sel.overlay)
        emit trackClipKeysDeleteRequested(sel.clipId, sel.keys);
    else if (sel.offsetGroup > 0)
        emit groupOffsetKeyDeleteRequested(sel.clipId, sel.offsetGroup, sel.keys.value(0));
    else
        emit keysDeleteRequested(sel.clipId, sel.keys);
}

qint64 TimelineWidget::keyTimelineMs(const KeyHit &k) const
{
    if (k.row >= 0) {
        const Row &r = m_rows[k.row];
        if (k.group > 0)
            return r.startMs + r.clip.keyLocalMs(r.clip.offsetKeyMs[k.index]);
        return r.startMs + r.clip.keyLocalMs(k.mark ? r.clip.marks[k.index].sourceMs
                                                    : r.clip.keySourceMs[k.index]);
    }
    const TrackClipView &c = m_tracks[k.track].clips[k.clip];
    return c.keyTimelineMs(c.keySourceMs[k.index]);
}

int TimelineWidget::insertIndexAt(qint64 ms) const
{
    int index = 0;
    while (index < m_rows.size() && m_rows[index].startMs + m_rows[index].durMs / 2 <= ms)
        ++index;
    return index;
}

int TimelineWidget::trackGapAtY(int y) const
{
    int gap = 0;
    for (int i = 0; i < m_tracks.size(); ++i)
        if (y > trackTop(i) + trackH(i) / 2)
            gap = i + 1;
    return gap;
}

int TimelineWidget::dropIndexForX(int x) const
{
    int gap = 0;
    for (const Row &r : m_rows) {
        if (x >= (r.rect.left() + r.rect.right()) / 2)
            ++gap;
        else
            break;
    }
    return gap;
}

qint64 TimelineWidget::rangePreviewMs(Drag drag, qint64 pointerMs) const
{
    const qint64 last = std::max(m_rangeFromMs, m_rangeToMs - 1);
    if (drag == Drag::RangeIn)
        return m_rangeFromMs;
    if (drag == Drag::RangeOut)
        return last;
    return pointerMs < m_rangeAnchorMs ? m_rangeFromMs : last; // a sweep: its moving end
}

qint64 TimelineWidget::snapMs(qint64 ms, int excludeClipId, qint64 playheadMs) const
{
    const int x = xForTimelineMs(ms);
    qint64 best = ms;
    int bestPx = kSnapPx + 1;
    auto consider = [&](qint64 t) {
        const int d = std::abs(xForTimelineMs(t) - x);
        if (d < bestPx) {
            bestPx = d;
            best = t;
        }
    };
    consider(0);
    consider(playheadMs >= 0 ? playheadMs : m_playheadMs);
    for (const Row &r : m_rows)
        consider(r.startMs + r.durMs);
    for (const TrackView &t : m_tracks)
        for (const TrackClipView &c : t.clips)
            if (c.id != excludeClipId) {
                consider(c.startMs);
                consider(c.endMs());
            }
    return best;
}

double TimelineWidget::msAtX(double x) const
{
    return m_viewStartMs + (x - contentLeft()) * double(visibleSpanMs()) / contentWidth();
}
