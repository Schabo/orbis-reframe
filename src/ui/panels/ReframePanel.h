#pragma once

#include "../SettingsPanel.h"

#include "../../core/PaneLayout.h"   // pane::Layout
#include "../../core/ReframeTrack.h" // ReframePose

#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QToolButton;

// Numeric yaw / pitch / roll / field-of-view / distortion fields for the
// view, an alternative to drag-authoring in the viewport. An edit sets the live
// viewport pose immediately; when reframe authoring is armed (the transport
// bar's Reframe toggle) it also writes a keyframe at the playhead, exactly
// like a viewport drag commit. The fields reflect the current pose as playback
// / scrubbing moves, all but one the user is busy with (a slider held, a
// number half typed).
//
// All angles are shown in degrees, the field of view corner to corner; the
// signal / setter use radians to match ReframePose. Distortion is Auto
// (following the field of view) or a fixed 0-200 %; Natural Full (100 %) or
// none, or an amount 0-100 % on its slider; Fisheye 0-200 % (100 % the
// fisheye, 200 % the mirror ball).
//
// The View buttons set a whole view shape at once -- Normal, Natural,
// Fisheye, Mirror ball, Tiny planet, Globe, Tunnel, Crystal ball -- as if
// their values were typed into the fields: one edit, yaw kept. They are a
// quicker way to the values, not a mode; the fields stay the view.
//
// A split clip (SplitScreenPanel sets the layout): which pane the fields and
// the viewport steer, the active pane.
//
// A whole keyframe group selected on the timeline (setGroupOffset): the
// Group fields -- offset yaw, pitch, roll and zoom, applied on top of the
// group's keys -- show. Like the view fields, a change keys the offset at
// the playhead only while reframe authoring is armed; otherwise it previews
// and K sets the offset keyframe.
class ReframePanel : public SettingsPanel {
    Q_OBJECT

public:
    explicit ReframePanel(QWidget *parent = nullptr);

    // Reflect the current pose (from the reframe path or a viewport drag).
    // Does not emit poseEdited.
    void setPose(const ReframePose &pose);

    // Show a warning that the clip under the playhead has no reframe keys
    // (so it exports a static forward view, whatever the viewport shows).
    void setClipUnkeyed(bool unkeyed);

    // "Track subject…": `reason` non-empty when it can't run here (no
    // tracking in this build, or its model is missing) -- the button stays
    // disabled and `reason` shows under it. `selecting` shows it checked
    // while a box is being drawn.
    void setTrackUnavailable(const QString &reason);
    void setTrackEnabled(bool enabled);
    void setTrackSelecting(bool selecting);
    // While tracking runs: the button reads "Stop tracking" (the one control
    // that stays live -- trackStopButton()) and `status` shows under it.
    void setTrackRunning(bool running);
    void setTrackStatus(const QString &status);
    QWidget *trackStopButton() const;

    // A clip is shown. A flat video (ClipItem::flat) isn't reframed: the
    // view fields and Track subject give way to how it fills the output
    // frame -- the whole picture with bars, or filling the frame (`fill`).
    void setClip(bool flat, bool fill = false);
    // No clip to reframe: the body greys out, as a 360 clip's with one pane.
    // While tracking runs it stays live, so Stop tracking can be clicked.
    void setNoClip();

    // Easing of the move from the key at (or before) the playhead to the next
    // one, or of the selected keys (none when they differ); `available` false
    // greys it out (no move there to ease). Does not emit easeEdited.
    void setEase(bool available, std::optional<keytrack::Ease> ease);

    // The Keyframe row: a key is at the playhead (Copy keyframe is live), and
    // how many keys were copied (Paste keyframe / Paste keyframes (N)). Does
    // not emit.
    void setKeyframeActions(bool atKeyframe, int copiedCount);

    // The clip's split layout, which names its panes, and the active pane
    // (0-based). Do not emit.
    void setPaneLayout(pane::Layout layout);
    void setActivePane(int pane);

    // A whole keyframe group is selected (`available`): show its offset and
    // zoom in the Group fields (does not emit).
    void setGroupOffset(bool available, const GroupOffset &offset);
signals:
    // Another pane picked to steer.
    void activePaneEdited(int pane);
    void poseEdited(const ReframePose &pose);
    void easeEdited(keytrack::Ease ease);
    // A Group field was edited: the selected group's offset and zoom.
    void groupOffsetEdited(const GroupOffset &offset);
    // Copy the keyframe at the playhead / write the copied one there.
    void copyKeyframeRequested();
    void pasteKeyframeRequested();
    // The Fit choice of a flat clip changed.
    void fitEdited(bool fill);
    // The button was clicked: start drawing a box around the subject (or,
    // while selecting, stop).
    void trackSubjectToggled(bool start);
    void trackStopRequested();

private:
    // Show `pose` in the fields; the field of view's range is its
    // distortion's.
    void showPose(const ReframePose &pose);
    // The Group fields' values as they stand.
    GroupOffset groupOffset() const;
    // One field edited: the pose shown with it changed, emitted.
    void edited(const std::function<void(ReframePose &)> &change);
    void showPaneRow();
    void updateBodyEnabled();
    void updateKeyframeActions();

    QWidget *m_presetRow = nullptr; // the View buttons
    QDoubleSpinBox *m_yaw = nullptr;
    QDoubleSpinBox *m_pitch = nullptr;
    QDoubleSpinBox *m_roll = nullptr;
    QDoubleSpinBox *m_fov = nullptr;
    QCheckBox *m_distortionAuto = nullptr;
    QSlider *m_distortion = nullptr; // percent
    QLabel *m_distortionValue = nullptr;
    QWidget *m_distortionRow = nullptr;
    QCheckBox *m_naturalFull = nullptr; // Natural at 100 % (ticked) or none
    QSlider *m_natural = nullptr;       // percent, the Panini amount
    QLabel *m_naturalValue = nullptr;
    QWidget *m_naturalRow = nullptr;
    QSlider *m_fisheye = nullptr; // percent: 100 the fisheye, 200 the mirror ball
    QLabel *m_fisheyeValue = nullptr;
    QWidget *m_fisheyeRow = nullptr;
    ReframePose m_pose; // the pose shown: an edit changes only its own field
    QComboBox *m_ease = nullptr;
    bool m_easeAvailable = false;
    QDoubleSpinBox *m_groupYaw = nullptr;
    QDoubleSpinBox *m_groupPitch = nullptr;
    QDoubleSpinBox *m_groupRoll = nullptr;
    QDoubleSpinBox *m_groupZoom = nullptr; // percent
    QWidget *m_groupRow = nullptr;         // zoom and Reset
    QPushButton *m_groupReset = nullptr;
    QWidget *m_keyRow = nullptr; // Copy keyframe / Paste keyframe or keyframes
    QPushButton *m_copyKey = nullptr;
    QPushButton *m_pasteKey = nullptr;
    bool m_atKeyframe = false; // a key is at the playhead
    int m_copiedKeyCount = 0;  // in the reframe keyframe block
    QPushButton *m_track = nullptr;
    QLabel *m_trackUnavailable = nullptr;
    QString m_trackUnavailableReason;
    QLabel *m_trackStatus = nullptr;
    QLabel *m_unkeyed = nullptr;
    QComboBox *m_fit = nullptr;
    QComboBox *m_pane = nullptr;
    pane::Layout m_paneLayout = pane::Layout::Single;
    bool m_flat = false;
    bool m_hasClip = true;
    bool m_trackRunning = false;
    bool m_updating = false;       // true while setPose() writes the widgets
    bool m_groupAvailable = false; // a whole keyframe group is selected
};
