#pragma once

#include <QList>
#include <QString>
#include <QWidget>

#include "KeyLane.h"

// Clip mode: what the timeline's place shows while a 360 video from the
// Media tab is previewed. The video on one track, the clips cut from it under
// it (stacked where they overlap), the selected clip's keyframes on a lane of
// their own, and a ruler over them, in the video's own time. A pure view:
// MainWindow feeds it (setVideo, setClips, setSelected, setPosition,
// setKeys) and acts on what it asks for.
//
// A first click on a clip, or on the video's track, selects it
// (selectRequested); a second one on what's selected moves the playhead there
// (seekRequested), and dragging along it scrubs. The ruler moves the
// playhead in one click. Dragging a clip's edge trims it: the strip shows the
// new edge and the viewport the frame there while it moves (edgeDragged), and
// the trim is asked for once, on release (edgeReleased) -- a trim is one
// edit, not one per mouse move.
// In the keyframe lane a click on a key goes to it, and keys are selected as
// in a timeline clip's lane (KeyLane.h): a sweep, Ctrl for more, a click on a
// grouped key for its group (keySelectionChanged).
// Right-click a clip, or the lane: menuRequested. The wheel scrolls, Ctrl + wheel zooms
// around the pointer.
class ClipModeWidget : public QWidget {
    Q_OBJECT

public:
    struct Clip {
        int id = 0;
        QString name;
        qint64 inMs = 0;
        qint64 outMs = 0;
        bool keyless = true; // no reframe keyframe yet: ◇
        double speed = 1.0;  // shown by its name; the strip stays in the video's time
    };

    explicit ClipModeWidget(QWidget *parent = nullptr);

    // The video shown: its name and length; zooms to fit all of it.
    void setVideo(const QString &name, qint64 durationMs, double fps);
    void setClips(const QList<Clip> &clips);
    // 0: the video itself.
    void setSelected(int clipId);
    int selected() const { return m_selected; }
    void setPosition(qint64 ms);
    qint64 position() const { return m_positionMs; }
    // The selected clip's reframe keyframes, in the video's time. The ones
    // selected stay so while it has the same keys.
    void setKeys(const keylane::Keys &keys);
    // The keys selected in the lane: none, or the selected clip's.
    const keylane::Selection &keySelection() const { return m_keySel; }
    int selectedKeyGroup() const { return m_keySel.wholeGroup(m_keys); }
    void clearKeySelection() { setKeySelection({}); }
    // In (1) or out (-1) around the playhead, or to all of the video (0).
    void zoom(int step);

    // The visible span and the lanes, for tests.
    qint64 msAt(int x) const;
    int xAt(qint64 ms) const;
    QRect videoRect() const;
    QRect clipRect(int clipId) const;
    QRect rulerRect() const;
    // The key lane along the selected clip; empty without one.
    QRect keyLaneRect() const;

signals:
    void selectRequested(int clipId);
    void seekRequested(qint64 ms);
    void scrubRequested(qint64 ms);
    // An edge of the selected clip is dragged to `ms`, and let go there (its
    // in, or its out). A click on an edge is let go where it was.
    void edgeDragged(int clipId, qint64 ms);
    void edgeReleased(int clipId, bool in, qint64 ms);
    // `keyMs`: the key right-clicked in the lane, -1 = none.
    void menuRequested(int clipId, const QPoint &globalPos, qint64 keyMs = -1);
    void keySelectionChanged();

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    enum class Drag {
        None,
        Seek,
        TrimIn,
        TrimOut,
        Keys // selecting them along the lane
    };

    int lanesTop() const;
    int keyLaneTop() const;
    int laneCount() const;
    // The clip whose edge is within a few pixels of `pos`: its id, and
    // whether it's the in (else the out).
    int edgeAt(const QPoint &pos, bool *in) const;
    int clipAt(const QPoint &pos) const;
    const Clip *selectedClip() const;
    bool inKeyLane(const QPoint &pos) const;
    keylane::Hit keyAt(const QPoint &pos) const;
    void pressKeyLane(const QMouseEvent &e);
    void selectKeysTo(int x);
    void setKeySelection(const keylane::Selection &selection);
    void layoutLanes();
    void clampView();
    void zoomAround(int x, double factor);
    void keepVisible(qint64 ms);
    qint64 snapped(qint64 ms) const; // to a frame of the video

    QString m_name;
    qint64 m_durationMs = 0;
    double m_fps = 0.0;
    QList<Clip> m_clips;
    QList<int> m_lane; // m_clips[i]'s lane
    int m_selected = 0;
    qint64 m_positionMs = 0;
    keylane::Keys m_keys;
    keylane::Selection m_keySel;
    keylane::Selection m_keySelBase; // a Keys drag's start: kept (Ctrl) or empty
    keylane::Hit m_hoverKey;
    int m_pressX = 0;             // a Keys drag's
    bool m_keyFlip = false;       // ... with Ctrl: flips the keys it sweeps
    bool m_keySwept = false;      // ... that moved
    bool m_keyPressOnKey = false; // ... from a key
    // The view: the time at the left edge and the scale.
    qint64 m_viewStartMs = 0;
    double m_msPerPx = 1.0;
    bool m_fitted = true; // follows the width until zoomed

    Drag m_drag = Drag::None;
    int m_dragClip = 0;
    qint64 m_pressIn = 0, m_pressOut = 0; // the dragged clip's at the press
    qint64 m_dragIn = 0, m_dragOut = 0;   // ... and as dragged so far
};
