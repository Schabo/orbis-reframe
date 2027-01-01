#pragma once

#include <QList>

#include "TabSidebar.h"

class AnimationPanel;
class AudioPanel;
class ClipEffectsPanel;
class ColourPanel;
class GaugePanel;
class MediaInfoPanel;
class OverlayPanel;
class PrivacyPanel;
class ReframePanel;
class SettingsPanel;
class SplitScreenPanel;
class StabilizationPanel;
class StitchingPanel;
class TitleLookPanel;
class TitleTextPanel;
class TransitionPanel;

// The right sidebar: the settings, in icon tabs by subject, each a column of
// collapsible sections (SettingsPanel) that say what they apply to.
//   Video   -- stitching, stabilization, reframe, split screen (in workflow
//              order; stitching starts closed): the view;
//   Colour & effects -- what changes the finished picture after the view is
//              set, in the order it is rendered;
//   Audio   -- the selected audio clip, else every audio clip of the
//              video clip (AudioPanel: a section per clip);
//   Picture in picture -- the selected PiP video: where it sits and when,
//              how it comes and goes;
//   Title   -- the selected title: its text, then where it sits and when;
//   Transition -- the selected transition: its length;
//   Privacy -- the clip's number-plate blur;
//   Media information -- facts about the clip's file, nothing to set.
// Owns the sections; MainWindow wires them to the model.
//
// Object names: settingsSidebar (TabSidebar's parts follow from it), the
// pages videoSettings / colourSettings / audioSettings / overlaySettings /
// titleSettings / transitionSettings / privacySettings / mediaInfoSettings
// (their tab buttons <page>Tab), and the sections stitchingPanel, stabilizationPanel, reframePanel,
// splitScreenPanel, colourPanel, clipEffectsPanel, mediaInfoPanel, overlayPanel,
// overlayAnimationPanel, titleTextPanel, titleLookPanel, gaugePanel,
// titleAnimationPanel, titlePlacementPanel, transitionPanel, privacyPanel (headers
// <section>Header); the Audio tab's are AudioPanel's.
class SettingsSidebar : public TabSidebar {
    Q_OBJECT

public:
    explicit SettingsSidebar(QWidget *parent = nullptr);

    // The tabs, in order.
    enum Tab {
        VideoTab,
        ColourTab,
        AudioTab,
        OverlayTab,
        TitleTab,
        TransitionTab,
        PrivacyTab,
        MediaInfoTab
    };

    // What was just selected on the timeline or in the view: shows the tab with
    // its settings, unless the one showing has some for it too. For a video
    // clip that is the last tab about a video clip the user had open. A closed
    // sidebar stays closed.
    enum class Selection {
        VideoClip,
        PipClip,
        Overlay, // a title or a gauge
        AudioClip,
        Transition
    };
    void showFor(Selection selection);

    StitchingPanel *stitching() const { return m_stitching; }
    StabilizationPanel *stabilization() const { return m_stabilization; }
    ReframePanel *reframe() const { return m_reframe; }
    SplitScreenPanel *splitScreen() const { return m_splitScreen; }
    ColourPanel *colour() const { return m_colour; }
    ClipEffectsPanel *effects() const { return m_effects; }
    MediaInfoPanel *mediaInfo() const { return m_mediaInfo; }
    AudioPanel *audio() const { return m_audio; }
    OverlayPanel *overlay() const { return m_overlay; }
    TitleTextPanel *titleText() const { return m_titleText; }
    TitleLookPanel *titleLook() const { return m_titleLook; }
    GaugePanel *gauge() const { return m_gauge; }
    AnimationPanel *overlayAnimation() const { return m_overlayAnimation; } // kind Video
    AnimationPanel *titleAnimation() const { return m_titleAnimation; }
    OverlayPanel *titlePlacement() const { return m_titlePlacement; } // kind Title
    TransitionPanel *transition() const { return m_transition; }
    PrivacyPanel *privacy() const { return m_privacy; }

    // The Overlay tab for a gauge (its Gauge section in the place of Text and
    // Look) or for a title.
    void showGaugeSections(bool gauge);

    // Every fixed section, tab by tab, top to bottom (not the Audio tab's:
    // AudioPanel makes those per clip).
    QList<SettingsPanel *> sections() const { return m_sections; }

private:
    int m_lastClipTab = VideoTab; // what showFor(VideoClip) goes back to
    bool m_showingFor = false;    // in showFor: not the user's choice of tab
    StitchingPanel *m_stitching = nullptr;
    StabilizationPanel *m_stabilization = nullptr;
    ReframePanel *m_reframe = nullptr;
    SplitScreenPanel *m_splitScreen = nullptr;
    ColourPanel *m_colour = nullptr;
    ClipEffectsPanel *m_effects = nullptr;
    MediaInfoPanel *m_mediaInfo = nullptr;
    AudioPanel *m_audio = nullptr;
    OverlayPanel *m_overlay = nullptr;
    AnimationPanel *m_overlayAnimation = nullptr;
    TitleTextPanel *m_titleText = nullptr;
    GaugePanel *m_gauge = nullptr;
    TitleLookPanel *m_titleLook = nullptr;
    AnimationPanel *m_titleAnimation = nullptr;
    OverlayPanel *m_titlePlacement = nullptr;
    TransitionPanel *m_transition = nullptr;
    PrivacyPanel *m_privacy = nullptr;
    QList<SettingsPanel *> m_sections;
};
