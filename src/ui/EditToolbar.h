#pragma once

#include <QWidget>

class QAbstractButton;
class QLabel;
class QProgressBar;
class QTimer;

// The edit toolbar above the timeline: the tools that act on clips at the
// playhead -- split, trim in / out / restore and the reframe-authoring buttons --
// centred, then Export range (pick a part of the timeline, which the export
// dialog exports), with a transient notice line and the timeline's zoom
// buttons at its right end. Playback (and the screenshot) is the player bar's
// (PlayerBar), under the viewport.
//
// Pure view: it emits the user's intent and renders whatever state is pushed
// in through the setters.
class EditToolbar : public QWidget {
    Q_OBJECT

public:
    explicit EditToolbar(QWidget *parent = nullptr);

public slots:
    // Flips the arm toggle (the A key); emits reframeArmedChanged.
    void toggleReframeArmed();
    // Sets the arm toggle; emits reframeArmedChanged when it changes.
    void setReframeArmed(bool armed);
    // Enables/disables the Del Key / Clr Path buttons.
    void setHasReframeKeys(bool hasKeys);
    // The Export range toggle follows the timeline's select mode (it ends by
    // itself once a part is picked); no signal.
    void setRangeSelecting(bool on);
    // Clip mode: Split and Export range, which are the timeline's, are off,
    // and the in / out buttons say that they start and end a clip.
    void setClipMode(bool on);
    // A short status line beside the buttons ("Saved …"), cleared after a
    // few seconds; `sticky` keeps it until the next notice.
    void showNotice(const QString &text, bool sticky = false);
    // While held, a notice doesn't clear: its few seconds start when the
    // hold ends. For a notice about a clip that is opening, which is read
    // once its picture is up, however long that takes.
    void holdNotice(bool hold);
    // A slow read in the background ("Reading motion data…"): a bar with
    // `text` before it, `fraction` 0..1. It shows only once the read has
    // taken a moment, so a quick one doesn't flash. hideProgress() ends it.
    void showProgress(const QString &text, double fraction);
    void hideProgress();

signals:
    // "Set in/out point at the playhead": no payload -- MainWindow uses the
    // current clip's source time (the transport bar only knows timeline time).
    // In clip mode the in / out buttons start and end a clip of the video.
    void splitRequested();
    void trimInRequested();
    void trimOutRequested();
    void trimCleared();
    // Reframe authoring: the arm toggle flipped; delete the key at the playhead;
    // clear the whole track.
    void reframeArmedChanged(bool armed);
    void deleteKeyRequested(); // at the playhead -- see trimInRequested()
    void clearReframeRequested();
    // Export range toggled: the timeline picks a part (on), or stops (off).
    void rangeSelectRequested(bool on);
    // The timeline's zoom (TimelineWidget's zoomOut / zoomToFit / zoomIn).
    void zoomOutRequested();
    void zoomToFitRequested();
    void zoomInRequested();

private:
    QAbstractButton *m_splitButton = nullptr;
    QAbstractButton *m_setInButton = nullptr;
    QAbstractButton *m_setOutButton = nullptr;
    QAbstractButton *m_clearTrimButton = nullptr;
    QAbstractButton *m_armReframeButton = nullptr;
    QAbstractButton *m_deleteKeyButton = nullptr;
    QAbstractButton *m_clearReframeButton = nullptr;
    QAbstractButton *m_rangeSelectButton = nullptr;
    QAbstractButton *m_zoomOutButton = nullptr;
    QAbstractButton *m_zoomFitButton = nullptr;
    QAbstractButton *m_zoomInButton = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QTimer *m_noticeClear = nullptr;
    bool m_noticeHeld = false;    // holdNotice()
    bool m_noticeWaiting = false; // held: a notice to clear once the hold ends
    QLabel *m_progressLabel = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QTimer *m_progressReveal = nullptr;
};
