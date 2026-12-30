#include "ClipModeWidget.h"

#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "DurationText.h"
#include "Theme.h"
#include "../core/ClipItem.h"

namespace {

constexpr int kHeaderH = 28;
constexpr int kRulerH = 20;
constexpr int kVideoH = 30;
constexpr int kLaneH = 24;
constexpr int kKeyLaneH = 18;
constexpr int kGap = 4;
constexpr int kSide = 10;    // left and right margin
constexpr int kEdgeGrab = 5; // pixels either side of a clip's edge that grab it
constexpr double kMinMsPerPx = 0.5;

// A ruler step of at least `minMs`: 1, 2, 5, 10, 15, 30 s, 1, 2, 5, 10 min ...
qint64 rulerStep(double minMs)
{
    static const qint64 steps[] = {100,   200,   500,    1000,   2000,   5000,   10000,   15000,
                                   30000, 60000, 120000, 300000, 600000, 900000, 1800000, 3600000};
    for (const qint64 s : steps)
        if (s >= minMs)
            return s;
    return 3600000;
}

QString rulerLabel(qint64 ms)
{
    const qint64 s = ms / 1000;
    if (ms % 1000)
        return QStringLiteral("%1:%2.%3")
            .arg(s / 60)
            .arg(s % 60, 2, 10, QLatin1Char('0'))
            .arg((ms % 1000) / 100);
    if (s >= 3600)
        return QStringLiteral("%1:%2:%3")
            .arg(s / 3600)
            .arg((s / 60) % 60, 2, 10, QLatin1Char('0'))
            .arg(s % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

ClipModeWidget::ClipModeWidget(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("clipModeWidget"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setMinimumHeight(kHeaderH + kRulerH + kVideoH + kLaneH + kKeyLaneH + 4 * kGap);
}

void ClipModeWidget::setVideo(const QString &name, qint64 durationMs, double fps)
{
    m_name = name;
    m_durationMs = std::max<qint64>(durationMs, 1);
    m_fps = fps;
    m_fitted = true;
    m_viewStartMs = 0;
    clampView();
    update();
}

void ClipModeWidget::setClips(const QList<Clip> &clips)
{
    m_clips = clips;
    layoutLanes();
    updateGeometry();
    update();
}

void ClipModeWidget::setSelected(int clipId)
{
    if (clipId == m_selected)
        return;
    m_selected = clipId;
    update();
}

void ClipModeWidget::setPosition(qint64 ms)
{
    if (ms == m_positionMs)
        return;
    m_positionMs = ms;
    if (m_drag == Drag::None)
        keepVisible(ms);
    update();
}

void ClipModeWidget::setKeys(const QList<qint64> &keyMs)
{
    m_keys = keyMs;
    update();
}

qint64 ClipModeWidget::msAt(int x) const
{
    const qint64 ms = m_viewStartMs + std::llround((x - kSide) * m_msPerPx);
    return std::clamp<qint64>(ms, 0, m_durationMs);
}

int ClipModeWidget::xAt(qint64 ms) const
{
    return kSide + int(std::lround((ms - m_viewStartMs) / m_msPerPx));
}

QRect ClipModeWidget::rulerRect() const { return {0, kHeaderH, width(), kRulerH}; }

QRect ClipModeWidget::videoRect() const
{
    const int top = kHeaderH + kRulerH + kGap;
    return {xAt(0), top, xAt(m_durationMs) - xAt(0), kVideoH};
}

int ClipModeWidget::lanesTop() const { return kHeaderH + kRulerH + kGap + kVideoH + kGap; }

int ClipModeWidget::laneCount() const
{
    int n = 1;
    for (const int l : m_lane)
        n = std::max(n, l + 1);
    return n;
}

int ClipModeWidget::keyLaneTop() const { return lanesTop() + laneCount() * kLaneH + kGap; }

QRect ClipModeWidget::clipRect(int clipId) const
{
    const bool dragged =
        (m_drag == Drag::TrimIn || m_drag == Drag::TrimOut) && clipId == m_dragClip;
    for (int i = 0; i < m_clips.size(); ++i)
        if (m_clips[i].id == clipId) {
            const int x0 = xAt(dragged ? m_dragIn : m_clips[i].inMs);
            const int x1 = xAt(dragged ? m_dragOut : m_clips[i].outMs);
            return {x0, lanesTop() + m_lane[i] * kLaneH + 1, std::max(2, x1 - x0), kLaneH - 2};
        }
    return {};
}

void ClipModeWidget::layoutLanes()
{
    // Greedy: each clip, by its in, into the first lane free by then.
    QList<int> order(m_clips.size());
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [this](int a, int b) { return m_clips[a].inMs < m_clips[b].inMs; });
    m_lane = QList<int>(m_clips.size(), 0);
    QList<qint64> laneEnd;
    for (const int i : order) {
        int lane = 0;
        while (lane < laneEnd.size() && laneEnd[lane] > m_clips[i].inMs)
            ++lane;
        if (lane == laneEnd.size())
            laneEnd << 0;
        laneEnd[lane] = m_clips[i].outMs;
        m_lane[i] = lane;
    }
    setMinimumHeight(keyLaneTop() + kKeyLaneH + kGap);
}

void ClipModeWidget::clampView()
{
    const double span = std::max(1, width() - 2 * kSide);
    const double fit = double(m_durationMs) / span;
    if (m_fitted)
        m_msPerPx = fit;
    m_msPerPx = std::clamp(m_msPerPx, kMinMsPerPx, std::max(kMinMsPerPx, fit));
    if (m_msPerPx >= fit)
        m_fitted = true;
    const qint64 visible = std::llround(span * m_msPerPx);
    m_viewStartMs =
        std::clamp<qint64>(m_viewStartMs, 0, std::max<qint64>(0, m_durationMs - visible));
}

void ClipModeWidget::keepVisible(qint64 ms)
{
    if (m_fitted)
        return;
    const qint64 visible = std::llround((width() - 2 * kSide) * m_msPerPx);
    if (ms < m_viewStartMs || ms > m_viewStartMs + visible) {
        m_viewStartMs = ms - visible / 4;
        clampView();
    }
}

qint64 ClipModeWidget::snapped(qint64 ms) const
{
    if (!(m_fps > 0.0))
        return ms;
    const double period = 1000.0 / m_fps;
    return std::clamp<qint64>(std::llround(std::round(ms / period) * period), 0, m_durationMs);
}

int ClipModeWidget::edgeAt(const QPoint &pos, bool *in) const
{
    // The selected clip's edges first: they're the ones being worked on.
    int best = 0, bestD = kEdgeGrab + 1;
    for (int pass = 0; pass < 2 && !best; ++pass)
        for (const Clip &c : m_clips) {
            if ((pass == 0) != (c.id == m_selected))
                continue;
            const QRect r = clipRect(c.id);
            if (pos.y() < r.top() || pos.y() > r.bottom())
                continue;
            for (const bool isIn : {true, false}) {
                const int d = std::abs(pos.x() - (isIn ? r.left() : r.right() + 1));
                if (d < bestD) {
                    bestD = d;
                    best = c.id;
                    if (in)
                        *in = isIn;
                }
            }
        }
    return best;
}

int ClipModeWidget::clipAt(const QPoint &pos) const
{
    for (const Clip &c : m_clips)
        if (clipRect(c.id).contains(pos))
            return c.id;
    return 0;
}

void ClipModeWidget::resizeEvent(QResizeEvent *) { clampView(); }

void ClipModeWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    const QPoint pos = e->position().toPoint();
    const qint64 ms = msAt(pos.x());
    if (rulerRect().contains(pos)) {
        m_drag = Drag::Seek;
        emit seekRequested(ms);
        return;
    }
    bool in = false;
    if (const int edge = edgeAt(pos, &in)) {
        if (edge != m_selected)
            emit selectRequested(edge);
        for (const Clip &c : m_clips)
            if (c.id == edge) {
                m_pressIn = m_dragIn = c.inMs;
                m_pressOut = m_dragOut = c.outMs;
            }
        m_drag = in ? Drag::TrimIn : Drag::TrimOut;
        m_dragClip = edge;
        return;
    }
    if (const int id = clipAt(pos)) {
        if (id != m_selected) {
            emit selectRequested(id);
            return;
        }
        m_drag = Drag::Seek;
        emit seekRequested(ms);
        return;
    }
    if (videoRect().contains(pos)) {
        if (m_selected != 0) {
            emit selectRequested(0);
            return;
        }
        m_drag = Drag::Seek;
        emit seekRequested(ms);
        return;
    }
    // The key lane: to the key under the pointer.
    if (pos.y() >= keyLaneTop() && pos.y() < keyLaneTop() + kKeyLaneH) {
        for (const qint64 k : std::as_const(m_keys))
            if (std::abs(xAt(k) - pos.x()) <= 6) {
                emit seekRequested(k);
                return;
            }
    }
}

void ClipModeWidget::mouseMoveEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    if (m_drag == Drag::None) {
        bool in = false;
        setCursor(edgeAt(pos, &in) ? Qt::SizeHorCursor : Qt::ArrowCursor);
        return;
    }
    const qint64 ms = snapped(msAt(pos.x()));
    switch (m_drag) {
    case Drag::Seek:
        emit scrubRequested(ms);
        break;
    case Drag::TrimIn:
        m_dragIn = std::clamp<qint64>(ms, 0, m_pressOut - ClipItem::kMinTrimMs);
        emit edgeDragged(m_dragClip, m_dragIn);
        update();
        break;
    case Drag::TrimOut:
        m_dragOut = std::clamp<qint64>(ms, m_pressIn + ClipItem::kMinTrimMs, m_durationMs);
        emit edgeDragged(m_dragClip, m_dragOut);
        update();
        break;
    case Drag::None:
        break;
    }
}

void ClipModeWidget::mouseReleaseEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton || m_drag == Drag::None)
        return;
    const Drag drag = m_drag;
    m_drag = Drag::None;
    if (drag == Drag::Seek) {
        emit seekRequested(snapped(msAt(e->position().toPoint().x())));
        return;
    }
    update();
    const bool in = drag == Drag::TrimIn;
    emit edgeReleased(m_dragClip, in, in ? m_dragIn : m_dragOut);
}

void ClipModeWidget::contextMenuEvent(QContextMenuEvent *e)
{
    if (const int id = clipAt(e->pos())) {
        emit menuRequested(id, e->globalPos());
        e->accept();
    }
}

void ClipModeWidget::zoomAround(int x, double factor)
{
    const qint64 at = msAt(x);
    m_fitted = false;
    m_msPerPx *= factor;
    clampView();
    m_viewStartMs = at - std::llround((x - kSide) * m_msPerPx);
    clampView();
}

void ClipModeWidget::zoom(int step)
{
    if (step == 0) {
        m_fitted = true;
        clampView();
    } else {
        const int x = xAt(m_positionMs);
        zoomAround(x >= 0 && x <= width() ? x : width() / 2, step > 0 ? 0.7 : 1.0 / 0.7);
    }
    update();
}

void ClipModeWidget::wheelEvent(QWheelEvent *e)
{
    const int d = e->angleDelta().y() ? e->angleDelta().y() : e->angleDelta().x();
    if (d == 0)
        return;
    if (e->modifiers() & Qt::ControlModifier) {
        zoomAround(int(e->position().x()), std::pow(0.8, d / 120.0));
    } else {
        m_viewStartMs -= std::llround(d / 120.0 * 60 * m_msPerPx);
        clampView();
    }
    update();
    e->accept();
}

void ClipModeWidget::paintEvent(QPaintEvent *)
{
    const theme::Colors &tc = theme::colors();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), tc.window);
    const QFontMetrics fm = fontMetrics();

    // The header: what's shown, and how to cut.
    p.setPen(tc.text);
    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    p.setFont(bold);
    const QString title = tr("Clips of %1").arg(m_name);
    const int titleW = QFontMetrics(bold).horizontalAdvance(title);
    p.drawText(QRect(kSide, 0, titleW, kHeaderH), Qt::AlignVCenter, title);
    p.setFont(font());
    p.setPen(tc.textDim);
    const QString hint =
        m_clips.isEmpty()
            ? tr("I starts a clip at the playhead, O ends it there")
            : tr("Click a clip to select it, again to move the playhead · I starts a clip, O "
                 "ends it · Esc: the video");
    const int hintLeft = kSide + titleW + 16;
    p.drawText(QRect(hintLeft, 0, width() - hintLeft - kSide, kHeaderH), Qt::AlignVCenter,
               fm.elidedText(hint, Qt::ElideRight, width() - hintLeft - kSide));

    // The ruler.
    const QRect ruler = rulerRect();
    p.fillRect(ruler, tc.menuBar);
    const qint64 step = rulerStep(80 * m_msPerPx);
    p.setPen(tc.textDim);
    const qint64 first = (m_viewStartMs / step) * step;
    for (qint64 t = first; t <= m_durationMs; t += step) {
        const int x = xAt(t);
        if (x > width())
            break;
        if (x < 0)
            continue;
        p.drawLine(x, ruler.bottom() - 5, x, ruler.bottom());
        p.drawText(QRect(x + 3, ruler.top(), 80, ruler.height() - 4), Qt::AlignVCenter,
                   rulerLabel(t));
    }

    // The video's track; outside the selected clip shaded.
    const QRect video = videoRect();
    p.setPen(Qt::NoPen);
    p.setBrush(tc.clipVideo);
    p.drawRoundedRect(video, 3, 3);
    p.setPen(tc.text);
    p.drawText(video.adjusted(6, 0, -6, 0), Qt::AlignVCenter,
               fm.elidedText(tr("%1 · %2").arg(m_name, durationText(m_durationMs)), Qt::ElideRight,
                             std::max(0, video.width() - 12)));
    if (m_selected == 0) {
        p.setPen(QPen(tc.accent, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(video.adjusted(1, 1, -1, -1), 3, 3);
    }

    // The clips.
    for (const Clip &c : std::as_const(m_clips)) {
        const QRect r = clipRect(c.id);
        const bool sel = c.id == m_selected;
        p.setPen(Qt::NoPen);
        p.setBrush(tc.clipVideoAlt);
        p.drawRoundedRect(r, 3, 3);
        p.setPen(tc.text);
        QString label = c.keyless ? QStringLiteral("◇ ") + c.name : c.name;
        if (c.speed != 1.0)
            label += QStringLiteral("  %1×").arg(c.speed);
        p.drawText(r.adjusted(6, 0, -6, 0), Qt::AlignVCenter,
                   fm.elidedText(label, Qt::ElideRight, std::max(0, r.width() - 12)));
        if (sel) { // as the timeline's selected clip
            p.setPen(QPen(tc.accent, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 3, 3);
        }
    }
    if (m_clips.isEmpty()) {
        p.setPen(tc.textDim);
        p.drawText(QRect(kSide, lanesTop(), width() - 2 * kSide, kLaneH), Qt::AlignVCenter,
                   tr("No clips yet"));
    }

    // The selected clip's keyframes.
    const int keyTop = keyLaneTop();
    if (m_selected != 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(tc.waveform);
        for (const qint64 k : std::as_const(m_keys)) {
            const QPointF c(xAt(k), keyTop + kKeyLaneH / 2.0);
            QPainterPath d;
            d.moveTo(c + QPointF(0, -5));
            d.lineTo(c + QPointF(5, 0));
            d.lineTo(c + QPointF(0, 5));
            d.lineTo(c + QPointF(-5, 0));
            d.closeSubpath();
            p.drawPath(d);
        }
        if (m_keys.isEmpty()) {
            p.setPen(tc.textDim);
            p.drawText(QRect(kSide, keyTop, width() - 2 * kSide, kKeyLaneH), Qt::AlignVCenter,
                       tr("No keyframes: K sets one at the playhead"));
        }
    }

    // The playhead.
    const int px = xAt(m_positionMs);
    p.setPen(QPen(tc.playhead, 2));
    p.drawLine(px, ruler.top(), px, keyTop + kKeyLaneH);
}
