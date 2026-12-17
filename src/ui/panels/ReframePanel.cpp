#include "ReframePanel.h"

#include "EaseCombo.h"

#include "../Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kDegToRad = kPi / 180.0;

QDoubleSpinBox *makeAngleBox(QWidget *parent, double lo, double hi, bool wrapping)
{
    auto *b = new QDoubleSpinBox(parent);
    b->setRange(lo, hi);
    b->setDecimals(1);
    b->setSingleStep(1.0);
    b->setSuffix(QStringLiteral("°"));
    b->setWrapping(wrapping);
    b->setKeyboardTracking(false); // emit once on commit, not per keystroke
    return b;
}

// A View button's shape: everything but the yaw, so the view keeps looking
// the same way. The values are the manual's recipes.
struct ViewPreset {
    const char *objectName;
    const char *icon;
    const char *name;
    const char *tip;
    double pitchDeg;
    double fovDeg; // corner to corner; 0: the default view's
    float distortion;
    float natural;
    float fisheye = 0.0f;
};
const ViewPreset kViewPresets[] = {
    {"reframePresetNormal", "view-normal", QT_TRANSLATE_NOOP("ReframePanel", "Normal"),
     QT_TRANSLATE_NOOP("ReframePanel", "the default view, level, 115° with Auto "
                                       "distortion."),
     0.0, 0.0, view::kAutoDistortion, 0.0f},
    {"reframePresetNatural", "view-natural", QT_TRANSLATE_NOOP("ReframePanel", "Natural"),
     QT_TRANSLATE_NOOP("ReframePanel", "a wide view with upright lines upright, "
                                       "level, 170° at 100 % distortion and full Natural."),
     0.0, 170.0, 1.0f, 1.0f},
    {"reframePresetFisheye", "view-fisheye", QT_TRANSLATE_NOOP("ReframePanel", "Fisheye"),
     QT_TRANSLATE_NOOP("ReframePanel", "a true fisheye, level, 180° at 100 % distortion "
                                       "and 100 % Fisheye."),
     0.0, 180.0, 1.0f, 0.0f, 1.0f},
    {"reframePresetMirrorBall", "view-mirror-ball",
     QT_TRANSLATE_NOOP("ReframePanel", "Mirror ball"),
     QT_TRANSLATE_NOOP("ReframePanel", "the whole world in a disc on black, level, 270° "
                                       "at 100 % distortion and 200 % Fisheye."),
     0.0, 270.0, 1.0f, 0.0f, 2.0f},
    {"reframePresetTinyPlanet", "view-tiny-planet",
     QT_TRANSLATE_NOOP("ReframePanel", "Tiny planet"),
     QT_TRANSLATE_NOOP("ReframePanel", "looking straight down, 300° at 100 % "
                                       "distortion."),
     -89.0, 300.0, 1.0f, 0.0f},
    {"reframePresetGlobe", "view-globe", QT_TRANSLATE_NOOP("ReframePanel", "Globe"),
     QT_TRANSLATE_NOOP("ReframePanel", "the world as a ball on black, looking straight "
                                       "down, 200° at 170 % distortion."),
     -89.0, 200.0, 1.7f, 0.0f},
    {"reframePresetTunnel", "view-tunnel", QT_TRANSLATE_NOOP("ReframePanel", "Tunnel"),
     QT_TRANSLATE_NOOP("ReframePanel", "the sky in the middle with the world round it, "
                                       "looking straight up, 300° at 100 % distortion."),
     89.0, 300.0, 1.0f, 0.0f},
    {"reframePresetCrystalBall", "view-crystal-ball",
     QT_TRANSLATE_NOOP("ReframePanel", "Crystal ball"),
     QT_TRANSLATE_NOOP("ReframePanel", "the sky in a ball on black, looking straight up, "
                                       "200° at 170 % distortion."),
     89.0, 200.0, 1.7f, 0.0f},
};
} // namespace

ReframePanel::ReframePanel(QWidget *parent)
    : SettingsPanel(tr("Reframe"), parent)
{
    // A split clip's pane, above the view fields: they steer the pane picked
    // here.
    m_pane = new QComboBox(this);
    m_pane->setObjectName(QStringLiteral("activePaneCombo"));
    m_pane->setToolTip(tr("The pane the view fields, a drag in the view and new keyframes "
                          "steer. Clicking a pane in the view picks it too."));
    form()->addRow(tr("Pane"), m_pane);
    connect(m_pane, &QComboBox::activated, this, [this](int i) { emit activePaneEdited(i); });

    // View: the whole view shape at once, above the fields it sets.
    m_presetRow = new QWidget(this);
    auto *presetLayout = new QHBoxLayout(m_presetRow);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    presetLayout->setSpacing(2);
    for (const ViewPreset &preset : kViewPresets) {
        auto *b = new QToolButton(m_presetRow);
        b->setObjectName(QLatin1String(preset.objectName));
        b->setIcon(theme::icon(QLatin1String(preset.icon)));
        b->setIconSize(QSize(18, 18));
        b->setToolTip(tr("%1: %2 The yaw stays.").arg(tr(preset.name), tr(preset.tip)));
        b->setAccessibleName(tr(preset.name));
        b->setAutoRaise(true);
        presetLayout->addWidget(b);
        connect(b, &QToolButton::clicked, this, [this, &preset] {
            edited([&preset](ReframePose &p) {
                p.pitch = static_cast<float>(preset.pitchDeg * kDegToRad);
                p.roll = 0.0f;
                p.fov = preset.fovDeg > 0.0 ? preset.fovDeg * kDegToRad : ReframePose{}.fov;
                p.distortion = preset.distortion;
                p.panini = preset.natural;
                p.fisheye = preset.fisheye;
            });
        });
    }
    presetLayout->addStretch(1);
    form()->addRow(tr("View"), m_presetRow);

    m_yaw = makeAngleBox(this, -180.0, 180.0, true);
    m_pitch = makeAngleBox(this, -180.0, 180.0, true); // past 90: over the top
    m_pitch->setObjectName(QStringLiteral("reframePitch"));
    m_roll = makeAngleBox(this, -180.0, 180.0, true);
    m_fov = makeAngleBox(this, view::kMinFov * kRadToDeg, view::maxFov(1.0) * kRadToDeg, false);
    m_fov->setObjectName(QStringLiteral("reframeFov"));
    m_fov->setToolTip(tr("How much the view takes in, corner to corner. Wider than about "
                         "90° the picture bends to keep the edges from stretching (see "
                         "Distortion); looking down at 250° or more makes a tiny planet."));

    m_distortionRow = new QWidget(this);
    auto *distortionLayout = new QHBoxLayout(m_distortionRow);
    distortionLayout->setContentsMargins(0, 0, 0, 0);
    m_distortionAuto = new QCheckBox(tr("Auto"), m_distortionRow);
    m_distortionAuto->setObjectName(QStringLiteral("reframeDistortionAuto"));
    m_distortionAuto->setToolTip(tr("Follow the field of view: none up to about 95°, rising "
                                    "to 100 % for a tiny planet at 300° and wider."));
    m_distortion = new QSlider(Qt::Horizontal, m_distortionRow);
    m_distortion->setObjectName(QStringLiteral("reframeDistortion"));
    // 0-100 % from straight lines to kept shapes, then on to 200 % the globe:
    // the tiny planet's 100 % is the middle.
    m_distortion->setRange(0, static_cast<int>(view::kMaxDistortion * 100.0f));
    m_distortion->setPageStep(10);
    m_distortion->setTracking(false); // one edit (and keyframe) per release
    m_distortion->setToolTip(tr("0 % keeps straight lines straight but stretches the edges "
                                "of a wide view; 100 % keeps shapes and bends lines away from "
                                "the centre, the fisheye and tiny-planet look. Past 100 % the "
                                "world becomes a globe on black, seen from further away up "
                                "to 200 %."));
    m_distortionValue = new QLabel(m_distortionRow);
    m_distortionValue->setMinimumWidth(
        m_distortionValue->fontMetrics().horizontalAdvance(QStringLiteral("200%")));
    distortionLayout->addWidget(m_distortionAuto);
    distortionLayout->addWidget(m_distortion, 1);
    distortionLayout->addWidget(m_distortionValue);

    form()->addRow(tr("Yaw"), m_yaw);
    form()->addRow(tr("Pitch"), m_pitch);
    form()->addRow(tr("Roll"), m_roll);
    form()->addRow(tr("Field of view"), m_fov);
    form()->addRow(tr("Distortion"), m_distortionRow);

    // Natural, the Panini amount: 0-100 %, under the distortion it works with.
    // Full is the usual choice (on: 100 %, off: none); the slider fine-tunes,
    // and Full shows whether it is at 100 %.
    m_naturalRow = new QWidget(this);
    auto *naturalLayout = new QHBoxLayout(m_naturalRow);
    naturalLayout->setContentsMargins(0, 0, 0, 0);
    m_naturalFull = new QCheckBox(tr("Full"), m_naturalRow);
    m_naturalFull->setObjectName(QStringLiteral("reframeNaturalFull"));
    m_naturalFull->setToolTip(tr("Upright lines upright: Natural at 100 %, or none when "
                                 "unticked. The slider sets an amount in between."));
    m_natural = new QSlider(Qt::Horizontal, m_naturalRow);
    m_natural->setObjectName(QStringLiteral("reframeNatural"));
    m_natural->setRange(0, 100);
    m_natural->setPageStep(10);
    m_natural->setTracking(false); // one edit (and keyframe) per release
    m_natural->setToolTip(tr("Bends the picture only sideways: upright lines stay upright and "
                             "lines through the centre stay straight, while the width keeps "
                             "the Distortion's look. 100 % at 100 % distortion is the Panini "
                             "view, good for wide shots of streets and rooms. Does nothing at "
                             "0 % distortion."));
    m_naturalValue = new QLabel(m_naturalRow);
    m_naturalValue->setMinimumWidth(
        m_naturalValue->fontMetrics().horizontalAdvance(QStringLiteral("100%")));
    naturalLayout->addWidget(m_naturalFull);
    naturalLayout->addWidget(m_natural, 1);
    naturalLayout->addWidget(m_naturalValue);
    form()->addRow(tr("Natural"), m_naturalRow);

    // Fisheye: 0-100 % from the view above to the equidistant fisheye, then
    // on to 200 % the mirror ball, like the distortion's globe.
    m_fisheyeRow = new QWidget(this);
    auto *fisheyeLayout = new QHBoxLayout(m_fisheyeRow);
    fisheyeLayout->setContentsMargins(0, 0, 0, 0);
    m_fisheye = new QSlider(Qt::Horizontal, m_fisheyeRow);
    m_fisheye->setObjectName(QStringLiteral("reframeFisheye"));
    m_fisheye->setRange(0, static_cast<int>(view::kMaxFisheye * 100.0f));
    m_fisheye->setPageStep(10);
    m_fisheye->setTracking(false); // one edit (and keyframe) per release
    m_fisheye->setToolTip(tr("Turns the view into a fisheye lens's picture: at 100 % a true "
                             "fisheye, which can take in the whole world, with what's behind "
                             "you round its rim. Past 100 % it becomes a mirror ball, the "
                             "whole world in a disc on black, at 200 %. From 100 % up, "
                             "Distortion and Natural only set the picture's size."));
    m_fisheyeValue = new QLabel(m_fisheyeRow);
    m_fisheyeValue->setMinimumWidth(
        m_fisheyeValue->fontMetrics().horizontalAdvance(QStringLiteral("200%")));
    fisheyeLayout->addWidget(m_fisheye, 1);
    fisheyeLayout->addWidget(m_fisheyeValue);
    form()->addRow(tr("Fisheye"), m_fisheyeRow);

    m_ease = easecombo::make(this);
    m_ease->setObjectName(QStringLiteral("reframeEaseCombo"));
    m_ease->setToolTip(tr("How the view moves from the key at the playhead (or the last one "
                          "before it) to the next key: at an even pace, starting fast and "
                          "slowing into the next key, or starting slowly and speeding up."));
    form()->addRow(tr("Easing"), m_ease);
    connect(m_ease, &QComboBox::activated, this,
            [this] { emit easeEdited(easecombo::ease(m_ease)); });

    // A whole keyframe group's offset and zoom: applied on top of the group's
    // keys as the track is sampled, so they take effect at once (like the
    // easing, no arming) and leave the keys as they were tracked.
    m_groupYaw = makeAngleBox(this, -180.0, 180.0, true);
    m_groupYaw->setObjectName(QStringLiteral("reframeGroupYaw"));
    m_groupYaw->setToolTip(tr("Turn the whole group this much about the view's own up "
                              "axis: the picture moves sideways, whichever way the camera "
                              "is pointed."));
    // Like the view's own pitch, a group's tilts as far as it likes: past 90
    // degrees the view carries on over the top.
    m_groupPitch = makeAngleBox(this, -180.0, 180.0, true);
    m_groupPitch->setObjectName(QStringLiteral("reframeGroupPitch"));
    m_groupPitch->setToolTip(tr("Tilt the whole group this much about the view's own "
                                "horizontal axis: the picture moves up or down."));
    m_groupRoll = makeAngleBox(this, -180.0, 180.0, true);
    m_groupRoll->setObjectName(QStringLiteral("reframeGroupRoll"));
    m_groupRoll->setToolTip(tr("Roll the whole group this much about the view's own line "
                               "of sight: the picture turns in the frame."));
    m_groupRow = new QWidget(this);
    auto *groupLayout = new QHBoxLayout(m_groupRow);
    groupLayout->setContentsMargins(0, 0, 0, 0);
    m_groupZoom = makeAngleBox(m_groupRow, 5.0, 2000.0, false);
    m_groupZoom->setObjectName(QStringLiteral("reframeGroupZoom"));
    m_groupZoom->setDecimals(0);
    m_groupZoom->setSingleStep(5.0);
    m_groupZoom->setSuffix(QStringLiteral("%"));
    m_groupZoom->setToolTip(tr("Zoom the whole group: the field of view of each of its "
                               "keys scaled by this. 100 % leaves them as keyed."));
    m_groupReset = new QPushButton(tr("Reset"), m_groupRow);
    m_groupReset->setObjectName(QStringLiteral("reframeGroupReset"));
    m_groupReset->setToolTip(tr("Zero the group's offset and zoom at the playhead."));
    groupLayout->addWidget(m_groupZoom, 1);
    groupLayout->addWidget(m_groupReset);
    form()->addRow(tr("Group yaw"), m_groupYaw);
    form()->addRow(tr("Group pitch"), m_groupPitch);
    form()->addRow(tr("Group roll"), m_groupRoll);
    form()->addRow(tr("Group zoom"), m_groupRow);

    // Copy / paste one keyframe -- the view and the easing -- at the playhead.
    m_keyRow = new QWidget(this);
    auto *keyLayout = new QHBoxLayout(m_keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    m_copyKey = new QPushButton(tr("Copy keyframe"), m_keyRow);
    m_copyKey->setObjectName(QStringLiteral("reframeKeyCopyButton"));
    m_copyKey->setToolTip(tr("Copy the keyframe at the playhead: its view and easing. "
                             "Paste it on this clip or another one."));
    m_pasteKey = new QPushButton(tr("Paste keyframe"), m_keyRow);
    m_pasteKey->setObjectName(QStringLiteral("reframeKeyPasteButton"));
    m_pasteKey->setToolTip(tr("Write the copy at the playhead: its view and easing. "
                              "A keyframe within 0.15 s is replaced."));
    keyLayout->addWidget(m_copyKey);
    keyLayout->addWidget(m_pasteKey);
    form()->addRow(tr("Keyframe"), m_keyRow);
    connect(m_copyKey, &QPushButton::clicked, this, &ReframePanel::copyKeyframeRequested);
    connect(m_pasteKey, &QPushButton::clicked, this, &ReframePanel::pasteKeyframeRequested);

    m_track = new QPushButton(tr("Track subject…"), this);
    m_track->setObjectName(QStringLiteral("trackSubjectButton"));
    m_track->setCheckable(true);
    m_track->setToolTip(tr("Track subject  ( T ): draw a box around a subject in the view: "
                           "the camera follows it from the playhead on, written as reframe "
                           "keyframes you can edit. Esc cancels."));
    connect(m_track, &QPushButton::clicked, this, [this](bool checked) {
        if (m_trackRunning) {
            m_track->setChecked(true); // stays down until the run has wound up
            emit trackStopRequested();
        } else {
            emit trackSubjectToggled(checked);
        }
    });
    form()->addRow(m_track);
    m_trackUnavailable = new QLabel(this);
    m_trackUnavailable->setWordWrap(true);
    m_trackUnavailable->hide();
    form()->addRow(m_trackUnavailable);
    m_trackStatus = new QLabel(this);
    m_trackStatus->setObjectName(QStringLiteral("trackStatus"));
    m_trackStatus->setWordWrap(true);
    m_trackStatus->hide();
    form()->addRow(m_trackStatus);

    m_unkeyed = new QLabel(tr("⚠ This clip has no keyframes: it exports looking straight "
                              "forward, whatever the view shows now."),
                           this);
    m_unkeyed->setWordWrap(true);
    m_unkeyed->hide();
    form()->addRow(m_unkeyed);

    m_fit = new QComboBox(this);
    m_fit->setObjectName(QStringLiteral("reframeFitCombo"));
    m_fit->addItem(tr("Whole picture, with bars"));
    m_fit->addItem(tr("Fill the frame, edges cropped"));
    m_fit->setToolTip(tr("How this flat video fills the output frame when its shape "
                         "differs from it, e.g. a portrait phone video in a 16:9 export."));
    form()->addRow(tr("Fit"), m_fit);
    form()->setRowVisible(m_fit, false);
    connect(m_fit, &QComboBox::activated, this, [this](int i) { emit fitEdited(i == 1); });

    setClip(false);
    setPose(ReframePose{});
    setPaneLayout(pane::Layout::Single);
    setKeyframeActions(false, 0);

    connect(m_yaw, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        edited([v](ReframePose &p) { p.yaw = static_cast<float>(v * kDegToRad); });
    });
    connect(m_pitch, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        edited([v](ReframePose &p) { p.pitch = static_cast<float>(v * kDegToRad); });
    });
    connect(m_roll, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        edited([v](ReframePose &p) { p.roll = static_cast<float>(v * kDegToRad); });
    });
    connect(m_fov, &QDoubleSpinBox::valueChanged, this,
            [this](double v) { edited([v](ReframePose &p) { p.fov = v * kDegToRad; }); });
    // Unticking Auto keeps the distortion it showed, ticking it follows the
    // field of view again.
    connect(m_distortionAuto, &QCheckBox::toggled, this, [this](bool on) {
        edited([on](ReframePose &p) {
            p.distortion =
                on ? view::kAutoDistortion
                   : static_cast<float>(std::round(view::distortionOf(p) * 100.0) / 100.0);
        });
    });
    connect(m_distortion, &QSlider::sliderMoved, this,
            [this](int v) { m_distortionValue->setText(tr("%1%").arg(v)); });
    connect(m_distortion, &QSlider::valueChanged, this, [this](int v) {
        edited([v](ReframePose &p) {
            p.distortion = static_cast<float>(v) / 100.0f;
            // Less distortion reaches less wide.
            p.fov = std::min(p.fov, view::maxFov(p));
        });
    });
    connect(m_natural, &QSlider::sliderMoved, this,
            [this](int v) { m_naturalValue->setText(tr("%1%").arg(v)); });
    connect(m_natural, &QSlider::valueChanged, this, [this](int v) {
        edited([v](ReframePose &p) { p.panini = static_cast<float>(v) / 100.0f; });
    });
    connect(m_naturalFull, &QCheckBox::toggled, this,
            [this](bool on) { edited([on](ReframePose &p) { p.panini = on ? 1.0f : 0.0f; }); });
    connect(m_fisheye, &QSlider::sliderMoved, this,
            [this](int v) { m_fisheyeValue->setText(tr("%1%").arg(v)); });
    connect(m_fisheye, &QSlider::valueChanged, this, [this](int v) {
        edited([v](ReframePose &p) { p.fisheye = static_cast<float>(v) / 100.0f; });
    });
    const auto groupEdited = [this] {
        if (m_updating || !m_groupAvailable)
            return;
        emit groupOffsetEdited(groupOffset());
    };
    for (QDoubleSpinBox *b : {m_groupYaw, m_groupPitch, m_groupRoll, m_groupZoom})
        connect(b, &QDoubleSpinBox::valueChanged, this, [groupEdited](double) { groupEdited(); });
    connect(m_groupReset, &QPushButton::clicked, this, [this, groupEdited] {
        if (m_updating || !m_groupAvailable)
            return;
        m_updating = true;
        m_groupYaw->setValue(0.0);
        m_groupPitch->setValue(0.0);
        m_groupRoll->setValue(0.0);
        m_groupZoom->setValue(100.0);
        m_updating = false;
        groupEdited();
    });
    setGroupOffset(false, GroupOffset{});
}

void ReframePanel::edited(const std::function<void(ReframePose &)> &change)
{
    if (m_updating)
        return;
    ReframePose p = m_pose;
    change(p);
    showPose(p);
    emit poseEdited(p);
}

void ReframePanel::setPose(const ReframePose &pose) { showPose(pose); }

void ReframePanel::showPose(const ReframePose &pose)
{
    // Wrap yaw/pitch/roll into (-180, 180] so the spinboxes show a canonical
    // value.
    const auto wrapDeg = [](double d) {
        d = std::fmod(d + 180.0, 360.0);
        if (d < 0.0)
            d += 360.0;
        return d - 180.0;
    };

    // While playing, the pose changes with every frame. A field the user is
    // busy with keeps what they are doing: a held slider would jump back
    // under the mouse (and its release, finding nothing moved, edit
    // nothing), a half-typed number would be thrown away. The edit, when it
    // comes, changes only its own field of the pose shown by then.
    const auto typing = [](const QDoubleSpinBox *b) {
        return b->hasFocus() && b->cleanText() != b->textFromValue(b->value());
    };
    const auto showPercent = [this](QSlider *slider, QLabel *value, int percent) {
        if (slider->isSliderDown())
            return;
        slider->setValue(percent);
        value->setText(tr("%1%").arg(percent));
    };

    m_pose = pose;
    m_updating = true;
    if (!typing(m_yaw))
        m_yaw->setValue(wrapDeg(pose.yaw * kRadToDeg));
    if (!typing(m_pitch))
        m_pitch->setValue(wrapDeg(pose.pitch * kRadToDeg));
    if (!typing(m_roll))
        m_roll->setValue(wrapDeg(pose.roll * kRadToDeg));
    if (!typing(m_fov)) {
        m_fov->setMaximum(view::maxFov(pose) * kRadToDeg);
        m_fov->setValue(pose.fov * kRadToDeg);
    }
    m_distortionAuto->setChecked(pose.distortionIsAuto());
    m_distortion->setEnabled(!pose.distortionIsAuto() && !m_trackRunning);
    showPercent(m_distortion, m_distortionValue,
                static_cast<int>(std::lround(view::distortionOf(pose) * 100.0)));
    const int natural = static_cast<int>(std::lround(pose.panini * 100.0f));
    showPercent(m_natural, m_naturalValue, natural);
    m_naturalFull->setChecked(natural >= 100);
    showPercent(m_fisheye, m_fisheyeValue, static_cast<int>(std::lround(pose.fisheye * 100.0f)));
    m_updating = false;
}

void ReframePanel::setPaneLayout(pane::Layout layout)
{
    m_paneLayout = layout;
    showPaneRow();
}

void ReframePanel::setActivePane(int pane)
{
    m_pane->setCurrentIndex(std::clamp(pane, 0, std::max(0, m_pane->count() - 1)));
}

void ReframePanel::setGroupOffset(bool available, const GroupOffset &offset)
{
    m_groupAvailable = available;
    const bool show = available && !m_flat;
    form()->setRowVisible(m_groupYaw, show);
    form()->setRowVisible(m_groupPitch, show);
    form()->setRowVisible(m_groupRoll, show);
    form()->setRowVisible(m_groupRow, show);
    m_updating = true;
    // A field the user is busy with keeps what they are typing, as showPose.
    const auto typing = [](const QDoubleSpinBox *b) {
        return b->hasFocus() && b->cleanText() != b->textFromValue(b->value());
    };
    if (!typing(m_groupYaw))
        m_groupYaw->setValue(offset.yaw * kRadToDeg);
    if (!typing(m_groupPitch))
        m_groupPitch->setValue(offset.pitch * kRadToDeg);
    if (!typing(m_groupRoll))
        m_groupRoll->setValue(offset.roll * kRadToDeg);
    if (!typing(m_groupZoom))
        m_groupZoom->setValue(offset.zoom * 100.0);
    m_updating = false;
}

GroupOffset ReframePanel::groupOffset() const
{
    GroupOffset o;
    o.yaw = static_cast<float>(m_groupYaw->value() * kDegToRad);
    o.pitch = static_cast<float>(m_groupPitch->value() * kDegToRad);
    o.roll = static_cast<float>(m_groupRoll->value() * kDegToRad);
    o.zoom = static_cast<float>(m_groupZoom->value() / 100.0);
    return o;
}

void ReframePanel::showPaneRow()
{
    const pane::Layout l = m_paneLayout;
    // The panes by where they are, in pane order (PaneLayout.h).
    QStringList names;
    switch (l) {
    case pane::Layout::Single:
        break;
    case pane::Layout::SideBySide:
        names = {tr("Left"), tr("Right")};
        break;
    case pane::Layout::Stacked:
        names = {tr("Top"), tr("Bottom")};
        break;
    case pane::Layout::Grid:
        names = {tr("Top left"), tr("Top right"), tr("Bottom left"), tr("Bottom right")};
        break;
    }
    const int current = m_pane->currentIndex();
    if (names.size() != m_pane->count() ||
        (m_pane->count() > 0 && m_pane->itemText(0) != names.value(0))) {
        m_pane->clear();
        m_pane->addItems(names);
        m_pane->setCurrentIndex(std::clamp(current, 0, std::max(0, int(names.size()) - 1)));
    }
    const bool split = l != pane::Layout::Single;
    form()->setRowVisible(m_pane, !m_flat && split);
}

void ReframePanel::setClipUnkeyed(bool unkeyed)
{
    m_unkeyed->setText(m_paneLayout == pane::Layout::Single
                           ? tr("⚠ This clip has no keyframes: it exports looking straight "
                                "forward, whatever the view shows now.")
                           : tr("⚠ This pane has no keyframes: it exports looking straight "
                                "forward, whatever the view shows now."));
    m_unkeyed->setVisible(unkeyed && !m_flat);
}

void ReframePanel::setClip(bool flat, bool fill)
{
    m_hasClip = true;
    updateBodyEnabled();
    m_flat = flat;
    for (QWidget *w : std::initializer_list<QWidget *>{m_presetRow, m_yaw, m_pitch, m_roll, m_fov,
                                                       m_distortionRow, m_naturalRow, m_fisheyeRow,
                                                       m_ease, m_keyRow, m_track})
        form()->setRowVisible(w, !flat);
    for (QWidget *w :
         std::initializer_list<QWidget *>{m_groupYaw, m_groupPitch, m_groupRoll, m_groupRow})
        form()->setRowVisible(w, !flat && m_groupAvailable);
    form()->setRowVisible(m_trackUnavailable, !flat && !m_trackUnavailableReason.isEmpty());
    form()->setRowVisible(m_trackStatus, !flat && m_trackRunning);
    if (flat)
        m_unkeyed->hide();
    form()->setRowVisible(m_fit, flat);
    m_fit->setCurrentIndex(fill ? 1 : 0);
    showPaneRow();
    setHint(flat ? tr("A flat video is shown as it is, not reframed.")
                 : tr("With Arm reframe authoring on in the edit toolbar, each value you enter "
                      "sets a keyframe at the playhead."));
    updateKeyframeActions();
}

void ReframePanel::setNoClip()
{
    setClip(false);
    setPaneLayout(pane::Layout::Single);
    m_hasClip = false;
    updateBodyEnabled();
    updateKeyframeActions();
}

void ReframePanel::updateBodyEnabled() { setBodyEnabled(m_hasClip || m_trackRunning); }

void ReframePanel::setEase(bool available, keytrack::Ease ease)
{
    m_easeAvailable = available;
    easecombo::show(m_ease, available && !m_trackRunning, ease);
}

void ReframePanel::setTrackUnavailable(const QString &reason)
{
    m_trackUnavailableReason = reason;
    m_trackUnavailable->setText(reason);
    // The row, not just the label: setClip may have hidden the row, and
    // a label shown in a hidden row isn't laid out (it lands top left).
    form()->setRowVisible(m_trackUnavailable, !reason.isEmpty() && !m_flat);
    if (!reason.isEmpty())
        m_track->setEnabled(false);
}

void ReframePanel::setTrackEnabled(bool enabled)
{
    m_track->setEnabled(enabled && m_trackUnavailableReason.isEmpty());
}

void ReframePanel::setTrackSelecting(bool selecting) { m_track->setChecked(selecting); }

void ReframePanel::setTrackRunning(bool running)
{
    m_trackRunning = running;
    updateBodyEnabled();
    m_track->setText(running ? tr("Stop tracking") : tr("Track subject…"));
    m_track->setChecked(running);
    m_track->setEnabled(true);
    form()->setRowVisible(m_trackStatus, running && !m_flat); // as setTrackUnavailable
    if (!running)
        m_trackStatus->clear();
    for (QWidget *w : std::initializer_list<QWidget *>{
             m_presetRow, m_yaw, m_pitch, m_roll, m_fov, m_distortionAuto, m_naturalFull, m_natural,
             m_fisheye, m_pane, m_groupYaw, m_groupPitch, m_groupRoll, m_groupZoom, m_groupReset})
        w->setEnabled(!running);
    m_distortion->setEnabled(!running && !m_pose.distortionIsAuto());
    m_ease->setEnabled(m_easeAvailable && !running);
    updateKeyframeActions();
}

void ReframePanel::setKeyframeActions(bool atKeyframe, int copiedCount)
{
    m_atKeyframe = atKeyframe;
    m_copiedKeyCount = copiedCount;
    updateKeyframeActions();
}

void ReframePanel::updateKeyframeActions()
{
    const bool live = m_hasClip && !m_flat && !m_trackRunning;
    m_copyKey->setEnabled(live && m_atKeyframe);
    m_pasteKey->setText(m_copiedKeyCount > 1 ? tr("Paste keyframes (%1)").arg(m_copiedKeyCount)
                                             : tr("Paste keyframe"));
    m_pasteKey->setEnabled(live && m_copiedKeyCount > 0);
}

void ReframePanel::setTrackStatus(const QString &status) { m_trackStatus->setText(status); }

QWidget *ReframePanel::trackStopButton() const { return m_track; }
