#include "EditToolbar.h"
#include "Theme.h"

#include <algorithm>

#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QTimer>
#include <QToolButton>

EditToolbar::EditToolbar(QWidget *parent)
    : QWidget(parent)
{
    const QSize kIconSize(18, 18);

    const auto makeButton = [this, kIconSize](const char *name, const QString &iconName,
                                              const QString &tip) {
        auto *b = new QToolButton(this);
        b->setObjectName(QLatin1String(name));
        b->setIcon(theme::icon(iconName));
        b->setIconSize(kIconSize);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        return b;
    };
    m_splitButton = makeButton("splitButton", QStringLiteral("scissors"),
                               tr("Split  ( S ): cut the clip in two at the playhead. Splits the "
                                  "selected audio or overlay clip, or else the video clip."));
    m_setInButton = makeButton("trimInButton", QStringLiteral("arrow-right-to-line"), QString());
    m_setOutButton = makeButton("trimOutButton", QStringLiteral("arrow-left-to-line"), QString());
    m_clearTrimButton = makeButton("trimRestoreButton", QStringLiteral("rotate-ccw"),
                                   tr("Restore  ( R ): give the clip back its full length. The "
                                      "selected audio clip, or else the video clip under the "
                                      "playhead."));
    connect(m_splitButton, &QToolButton::clicked, this, &EditToolbar::splitRequested);
    connect(m_setInButton, &QToolButton::clicked, this, &EditToolbar::trimInRequested);
    connect(m_setOutButton, &QToolButton::clicked, this, &EditToolbar::trimOutRequested);
    connect(m_clearTrimButton, &QToolButton::clicked, this, &EditToolbar::trimCleared);

    m_armReframeButton = makeButton(
        "reframeArmButton", QStringLiteral("move-3d"),
        tr("Arm reframe authoring  ( A ): while on, every drag or zoom in the viewport sets a "
           "keyframe at the playhead  ( K sets one without moving )"));
    m_armReframeButton->setCheckable(true);
    m_deleteKeyButton =
        makeButton("reframeDeleteKeyButton", QStringLiteral("trash-2"),
                   tr("Delete keyframe  ( Shift+K ): the reframe keyframe at the playhead"));
    m_deleteKeyButton->setEnabled(false);
    m_clearReframeButton = makeButton("reframeDeleteAllButton", QStringLiteral("x"),
                                      tr("Delete all keyframes  ( Ctrl+Shift+K ): every reframe "
                                         "keyframe of the clip under the playhead"));
    m_clearReframeButton->setEnabled(false);
    connect(m_armReframeButton, &QToolButton::toggled, this, &EditToolbar::reframeArmedChanged);
    connect(m_deleteKeyButton, &QToolButton::clicked, this, &EditToolbar::deleteKeyRequested);
    connect(m_clearReframeButton, &QToolButton::clicked, this, &EditToolbar::clearReframeRequested);

    m_rangeSelectButton = makeButton(
        "rangeSelectButton", QStringLiteral("brackets"),
        tr("Export range: pick the part of the timeline to export -- drag over the tracks, "
           "or click a clip. Its handles in the ruler adjust the ends (Shift: no snapping); "
           "Esc stops picking."));
    m_rangeSelectButton->setCheckable(true);
    connect(m_rangeSelectButton, &QToolButton::toggled, this, &EditToolbar::rangeSelectRequested);

    m_zoomOutButton = makeButton("zoomOutButton", QStringLiteral("zoom-out"),
                                 tr("Zoom out  ( Ctrl+- ): show more of the timeline"));
    m_zoomFitButton = makeButton("zoomFitButton", QStringLiteral("move-horizontal"),
                                 tr("Zoom to fit  ( Ctrl+0 ): the whole edit across the timeline"));
    m_zoomInButton = makeButton("zoomInButton", QStringLiteral("zoom-in"),
                                tr("Zoom in  ( Ctrl++ ): show less of the timeline, in more "
                                   "detail; Ctrl+wheel zooms around the pointer"));
    connect(m_zoomOutButton, &QToolButton::clicked, this, &EditToolbar::zoomOutRequested);
    connect(m_zoomFitButton, &QToolButton::clicked, this, &EditToolbar::zoomToFitRequested);
    connect(m_zoomInButton, &QToolButton::clicked, this, &EditToolbar::zoomInRequested);

    m_noticeLabel = new QLabel(this);
    m_noticeLabel->setObjectName(QStringLiteral("editNotice"));
    m_noticeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_noticeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // A long notice must not push the tools off centre: it's cut, and shown
    // whole in its tooltip.
    m_noticeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_noticeClear = new QTimer(this);
    m_noticeClear->setObjectName(QStringLiteral("editNoticeClear"));
    m_noticeClear->setSingleShot(true);
    m_noticeClear->setInterval(6000);
    connect(m_noticeClear, &QTimer::timeout, m_noticeLabel, &QLabel::clear);

    m_progressLabel = new QLabel(this);
    m_progressLabel->setObjectName(QStringLiteral("editProgressText"));
    m_progressLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_progressLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_progressBar = new QProgressBar(this);
    m_progressBar->setObjectName(QStringLiteral("editProgress"));
    m_progressBar->setRange(0, 1000);
    m_progressBar->setTextVisible(false);
    m_progressBar->setFixedWidth(120);
    m_progressBar->setMaximumHeight(8);
    m_progressLabel->hide();
    m_progressBar->hide();
    m_progressReveal = new QTimer(this);
    m_progressReveal->setSingleShot(true);
    m_progressReveal->setInterval(400);
    connect(m_progressReveal, &QTimer::timeout, this, [this] {
        m_noticeLabel->hide();
        m_progressLabel->show();
        m_progressBar->show();
    });

    setClipMode(false); // the in / out buttons' tooltips

    // Three columns: the two sides share what's left equally, so the tools
    // stay in the middle of the window whatever the notice says.
    auto *tools = new QHBoxLayout;
    tools->setSpacing(2);
    tools->addWidget(m_setInButton);
    tools->addWidget(m_splitButton);
    tools->addWidget(m_setOutButton);
    tools->addWidget(m_clearTrimButton);
    tools->addSpacing(14);
    tools->addWidget(m_armReframeButton);
    tools->addWidget(m_deleteKeyButton);
    tools->addWidget(m_clearReframeButton);
    tools->addSpacing(14);
    tools->addWidget(m_rangeSelectButton);
    auto *right = new QHBoxLayout;
    right->setSpacing(2);
    right->addSpacing(12);
    right->addWidget(m_noticeLabel, 1);
    right->addWidget(m_progressLabel, 1);
    right->addSpacing(6);
    right->addWidget(m_progressBar);
    right->addSpacing(12);
    right->addWidget(m_zoomOutButton);
    right->addWidget(m_zoomFitButton);
    right->addWidget(m_zoomInButton);
    auto *layout = new QGridLayout(this);
    layout->setContentsMargins(6, 2, 6, 2);
    layout->setSpacing(0);
    layout->addLayout(tools, 0, 1);
    layout->addLayout(right, 0, 2);
    layout->setColumnStretch(0, 1);
    layout->setColumnStretch(2, 1);
    // The empty left column as wide as the right one's least (the zoom
    // buttons), so equal stretch means equal widths.
    layout->setColumnMinimumWidth(0, right->minimumSize().width());
}

void EditToolbar::toggleReframeArmed() { m_armReframeButton->toggle(); }

void EditToolbar::setReframeArmed(bool armed) { m_armReframeButton->setChecked(armed); }

void EditToolbar::setHasReframeKeys(bool hasKeys)
{
    m_deleteKeyButton->setEnabled(hasKeys);
    m_clearReframeButton->setEnabled(hasKeys);
}

void EditToolbar::setClipMode(bool on)
{
    m_splitButton->setEnabled(!on);
    m_rangeSelectButton->setEnabled(!on);
    m_setInButton->setToolTip(
        on ? tr("Start a clip  ( I ): a new clip of the video, from the playhead on")
           : tr("Set trim in  ( I or [ ): cut the start of the clip off at the playhead. Trims the "
                "selected audio clip, or else the video clip."));
    m_setOutButton->setToolTip(
        on ? tr("End the clip  ( O ): the selected clip ends at the playhead. While playing, the "
                "video plays on.")
           : tr("Set trim out  ( O or ] ): cut the end of the clip off at the playhead. Trims the "
                "selected audio clip, or else the video clip."));
}

void EditToolbar::setRangeSelecting(bool on)
{
    const QSignalBlocker block(m_rangeSelectButton);
    m_rangeSelectButton->setChecked(on);
}

void EditToolbar::showNotice(const QString &text, bool sticky)
{
    m_noticeLabel->setText(text);
    m_noticeLabel->setToolTip(text);
    m_noticeWaiting = !sticky && m_noticeHeld;
    if (sticky || m_noticeHeld)
        m_noticeClear->stop();
    else
        m_noticeClear->start();
}

void EditToolbar::holdNotice(bool hold)
{
    if (hold == m_noticeHeld)
        return;
    m_noticeHeld = hold;
    if (hold) {
        // One already counting down starts again once the hold ends.
        m_noticeWaiting = m_noticeClear->isActive();
        m_noticeClear->stop();
    } else if (m_noticeWaiting) {
        m_noticeWaiting = false;
        m_noticeClear->start();
    }
}

void EditToolbar::showProgress(const QString &text, double fraction)
{
    m_progressLabel->setText(text);
    m_progressLabel->setToolTip(text);
    m_progressBar->setValue(static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 1000.0));
    if (!m_progressBar->isVisible() && !m_progressReveal->isActive())
        m_progressReveal->start();
}

void EditToolbar::hideProgress()
{
    m_progressReveal->stop();
    m_progressLabel->hide();
    m_progressBar->hide();
    m_noticeLabel->show();
}
