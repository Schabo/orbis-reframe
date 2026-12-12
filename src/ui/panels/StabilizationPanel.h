#pragma once

#include "../SettingsPanel.h"

#include <orbis-core/stab/GyroStabilizer.h> // orbiscore::StabConfig

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QWidget;

// Stabilization mode picker + per-mode controls for one clip (the selected
// one, else the one under the playhead), like the Colour panel. All modes
// drive the native reprojection-time path (orbiscore::GyroStabilizer,
// ClipItem::stabilization):
//   Off;
//   Lean follow  -- smooth the shake, keep the bike's lean; one Strength slider
//                   retunes its shared smoothing window;
//   Horizon Lock -- accel-referenced level horizon (helmet / boat / handheld /
//                   bump tilt); one Amount slider (0 = off .. 1 = fully level);
//   Direction lock -- Horizon lock holding one heading in the world: Amount,
//                   and Lock to this direction (MainWindow takes the
//                   playhead's time in the clip);
//   Custom       -- the raw per-axis windows + level-horizon + mount offsets,
//                   and Lock direction (then Direction lock's row too).
// MainWindow writes the emitted orbiscore::StabConfig onto the clip
// (Timeline::setClipStabilization). Copy / Paste ask MainWindow, which holds
// the copied setting (shared with the timeline's right-click menu).
class StabilizationPanel : public SettingsPanel {
    Q_OBJECT

public:
    enum class Mode {
        Off,
        LeanFollow,
        HorizonLock,
        Custom,
        DirectionLock
    };

    explicit StabilizationPanel(QWidget *parent = nullptr);

    // Reflect a clip's setting. Does not emit.
    // `cfg` is the native gyro config for `mode`: for Lean follow the Strength
    // slider is derived from its shared window, for Custom it fills the raw
    // knobs, otherwise it is ignored.
    void setState(Mode mode, const orbiscore::StabConfig &cfg);

    // Direction lock: where the held direction is (the time it was taken at).
    void setDirectionStatus(const QString &text);
    // One line about the active clip's video<->gyro sync fine-tune (measured
    // in the background). Empty hides it.
    void setSyncStatus(const QString &text);
    // No clip to show (e.g. an empty timeline): a new clip's setting (Off),
    // greyed out. Does not emit.
    void setNoClip();
    // Whether a setting has been copied (enables Paste).
    void setCanPaste(bool canPaste);
    // The clip's motion data has no heading (a series of photos holds only
    // which way is up): Direction lock and Custom's Lock direction can't
    // hold one, so they're greyed out with `why` as their tooltip. Empty
    // offers them again. Does not emit.
    void setNoHeading(const QString &why);

signals:
    // mode is the picker choice; nativeConfig is the orbiscore::StabConfig for that
    // mode (LeanFollow window from the Strength slider, Custom from the raw
    // knobs, an Off config otherwise).
    void modeChanged(StabilizationPanel::Mode mode, const orbiscore::StabConfig &nativeConfig);
    // Direction lock's button: hold the direction under the playhead.
    void lockDirectionRequested();
    void copyRequested();
    void pasteRequested();

private:
    void emitIfEdited();
    orbiscore::StabConfig nativeConfigForMode() const;
    void updateModeVisibility();

    QComboBox *m_mode = nullptr;
    QWidget *m_leanRow = nullptr;      // shown only for Lean follow
    QSlider *m_leanStrength = nullptr; // 0..100 %, maps to the shared window
    QLabel *m_leanStrengthValue = nullptr;
    QWidget *m_horizonRow = nullptr;    // shown only for Horizon Lock
    QSlider *m_horizonAmount = nullptr; // 0..100 %, maps to horizonLockAmount
    QLabel *m_horizonAmountValue = nullptr;
    QWidget *m_horizonSmoothRow = nullptr; // shown only for Horizon Lock
    QSlider *m_horizonSmooth = nullptr;    // 0..100 %, maps to the heading window
    QLabel *m_horizonSmoothValue = nullptr;
    QDoubleSpinBox *m_winYaw = nullptr;
    QDoubleSpinBox *m_winPitch = nullptr;
    QDoubleSpinBox *m_winRoll = nullptr;
    QDoubleSpinBox *m_lockAmount = nullptr;
    QDoubleSpinBox *m_pitchOffset = nullptr;
    QDoubleSpinBox *m_rollOffset = nullptr;
    QCheckBox *m_autoLevel = nullptr;           // Custom: StabConfig::autoLevel
    QCheckBox *m_customLockDirection = nullptr; // Custom: StabConfig::lockDirection
    QString m_lockDirectionTip;        // its own tooltip, while setNoHeading's reason shows
    QWidget *m_directionRow = nullptr; // Direction lock, or Custom holding a direction
    QLabel *m_directionStatus = nullptr;
    float m_directionSec = 0.0f;     // the shown clip's StabConfig::directionSec, passed back
    QWidget *m_customRows = nullptr; // shown only for Custom
    QWidget *m_accelLpRow = nullptr; // accel low-pass; shown for Horizon lock / Custom
    QDoubleSpinBox *m_accelLowPass = nullptr; // accel fusion low-pass cutoff, Hz (0 = off)
    QLabel *m_syncStatus = nullptr;
    QPushButton *m_paste = nullptr;
    bool m_updating = false;
};
