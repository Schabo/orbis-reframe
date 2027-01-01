#include "SettingsSidebar.h"

#include <QScrollArea>
#include <QScrollBar>

#include <algorithm>

#include "SettingsPanel.h"
#include "panels/AudioPanel.h"
#include "panels/GaugePanel.h"
#include "panels/AnimationPanel.h"
#include "panels/ClipEffectsPanel.h"
#include "panels/ColourPanel.h"
#include "panels/MediaInfoPanel.h"
#include "panels/OverlayPanel.h"
#include "panels/PrivacyPanel.h"
#include "panels/ReframePanel.h"
#include "panels/SplitScreenPanel.h"
#include "panels/StabilizationPanel.h"
#include "panels/StitchingPanel.h"
#include "panels/TitleLookPanel.h"
#include "panels/TitleTextPanel.h"
#include "panels/TransitionPanel.h"

namespace {

template <typename T> T *section(const char *name, const QString &scope)
{
    auto *s = new T;
    s->setObjectName(QLatin1String(name));
    s->setScope(scope);
    return s;
}

// The tabs about a video clip: the one selected, or under the playhead.
bool isClipTab(int tab)
{
    switch (tab) {
    case SettingsSidebar::VideoTab:
    case SettingsSidebar::ColourTab:
    case SettingsSidebar::AudioTab:
    case SettingsSidebar::PrivacyTab:
    case SettingsSidebar::MediaInfoTab:
        return true;
    default:
        return false;
    }
}

} // namespace

SettingsSidebar::SettingsSidebar(QWidget *parent)
    : TabSidebar(Side::Right, QStringLiteral("settingsSidebar"), parent)
{
    const QString thisClip = tr("This clip");
    m_stitching = section<StitchingPanel>("stitchingPanel", thisClip);
    m_stabilization = section<StabilizationPanel>("stabilizationPanel", thisClip);
    m_reframe = section<ReframePanel>("reframePanel", tr("Keys at the playhead"));
    m_splitScreen = section<SplitScreenPanel>("splitScreenPanel", thisClip);
    m_colour = section<ColourPanel>("colourPanel", thisClip);
    m_effects = section<ClipEffectsPanel>("clipEffectsPanel", thisClip);
    m_mediaInfo = section<MediaInfoPanel>("mediaInfoPanel", thisClip);
    m_audio = new AudioPanel(this); // a section per clip, made as needed
    const QString selectedPip = tr("Selected PiP clip");
    m_overlay = section<OverlayPanel>("overlayPanel", selectedPip);
    m_overlayAnimation = new AnimationPanel(AnimationPanel::Kind::Video);
    m_overlayAnimation->setObjectName(QStringLiteral("overlayAnimationPanel"));
    m_overlayAnimation->setScope(selectedPip);
    const QString selectedTitle = tr("Selected title");
    m_titleText = section<TitleTextPanel>("titleTextPanel", selectedTitle);
    m_titleLook = section<TitleLookPanel>("titleLookPanel", selectedTitle);
    m_gauge = section<GaugePanel>("gaugePanel", tr("Selected gauge"));
    m_gauge->setVisible(false); // in the place of Text and Look, for a gauge
    m_titleAnimation = section<AnimationPanel>("titleAnimationPanel", selectedTitle);
    m_titlePlacement = new OverlayPanel(OverlayPanel::Kind::Title);
    m_titlePlacement->setObjectName(QStringLiteral("titlePlacementPanel"));
    m_titlePlacement->setScope(selectedTitle);
    m_transition = section<TransitionPanel>("transitionPanel", tr("Selected transition"));
    m_privacy = section<PrivacyPanel>("privacyPanel", thisClip);
    // Rarely touched: closed until the user opens it.
    m_stitching->setExpanded(false);

    const QList<SettingsPanel *> video = {m_stitching, m_stabilization, m_reframe, m_splitScreen};
    const QList<SettingsPanel *> colour = {m_colour, m_effects};
    m_sections = video + colour;
    m_sections << m_overlay << m_overlayAnimation << m_titleText << m_titleLook << m_gauge
               << m_titleAnimation << m_titlePlacement << m_transition << m_privacy << m_mediaInfo;

    // In the order of Tab.
    const QList<QScrollArea *> pages = {
        makeSettingsPage(QStringLiteral("videoSettings"), video),
        makeSettingsPage(QStringLiteral("colourSettings"), colour),
        makeSettingsPage(QStringLiteral("audioSettings"), {}),
        makeSettingsPage(QStringLiteral("overlaySettings"), {m_overlay, m_overlayAnimation}),
        makeSettingsPage(QStringLiteral("titleSettings"),
                         {m_titleText, m_titleLook, m_gauge, m_titleAnimation, m_titlePlacement}),
        makeSettingsPage(QStringLiteral("transitionSettings"), {m_transition}),
        makeSettingsPage(QStringLiteral("privacySettings"), {m_privacy}),
        makeSettingsPage(QStringLiteral("mediaInfoSettings"), {m_mediaInfo}),
    };
    m_audio->attach(pages[AudioTab]);
    addTab(pages[VideoTab], QStringLiteral("video"), tr("Video"));
    addTab(pages[ColourTab], QStringLiteral("palette"), tr("Colour & effects"));
    addTab(pages[AudioTab], QStringLiteral("volume-2"), tr("Audio"));
    addTab(pages[OverlayTab], QStringLiteral("picture-in-picture-2"), tr("Picture in picture"));
    addTab(pages[TitleTab], QStringLiteral("shapes"), tr("Overlay"));
    addTab(pages[TransitionTab], QStringLiteral("blend"), tr("Transition"));
    addTab(pages[PrivacyTab], QStringLiteral("eye-off"), tr("Privacy"));
    addTab(pages[MediaInfoTab], QStringLiteral("info"), tr("Media information"));

    connect(this, &TabSidebar::currentChanged, this, [this](int tab) {
        if (!m_showingFor && isClipTab(tab))
            m_lastClipTab = tab;
    });

    // Resizable like the left sidebar, but never narrower than the widest
    // section needs (the pages don't scroll sideways). Scaled with the font.
    int needed = 0;
    for (QScrollArea *page : pages)
        needed = std::max(needed, page->widget()->minimumSizeHint().width() +
                                      page->verticalScrollBar()->sizeHint().width());
    { // the Audio tab's sections come and go: measure one
        AudioClipSection probe;
        needed = std::max(needed, probe.minimumSizeHint().width() +
                                      pages[AudioTab]->verticalScrollBar()->sizeHint().width());
    }
    const int standard = std::max({340, fontMetrics().height() * 20, needed,
                                   m_gauge->minimumSizeHint().width() +
                                       pages[TitleTab]->verticalScrollBar()->sizeHint().width()});
    setPageWidthRange(std::max(280, needed), standard, 900);
    setPageWidth(standard);
}

void SettingsSidebar::showFor(Selection selection)
{
    const int now = currentIndex();
    int tab = now;
    switch (selection) {
    case Selection::VideoClip:
        if (!isClipTab(now))
            tab = m_lastClipTab;
        break;
    case Selection::PipClip:
        if (now != AudioTab) // which shows its sound
            tab = OverlayTab;
        break;
    case Selection::Overlay:
        tab = TitleTab;
        break;
    case Selection::AudioClip:
        tab = AudioTab;
        break;
    case Selection::Transition:
        tab = TransitionTab;
        break;
    }
    m_showingFor = true;
    setCurrentIndex(tab);
    m_showingFor = false;
}

void SettingsSidebar::showGaugeSections(bool gauge)
{
    m_titleText->setVisible(!gauge);
    m_titleLook->setVisible(!gauge);
    m_gauge->setVisible(gauge);
}
