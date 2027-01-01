// The right sidebar (settings) and File ▸ Project settings…, driven with
// QTest on the offscreen platform and found by objectName: the tabs and
// their sections in order, opening / closing sections (with a greyed-out
// body too), what each section says it applies to, the tab keys' toggle,
// the Stitching section keeping the View menu's part of the stitch config,
// the Picture in picture tab's layer row, the Easing field of the Reframe
// and Overlay sections, the Colour section's LUT picker, and the Project settings
// dialog. No GPU, no media.
// Exit code is the failure count. ORBIS_SETTINGS_SHOT=<path> saves a
// picture of the sidebar.

#include "ProjectSettingsDialog.h"
#include "AppSettings.h"
#include "SettingsPanel.h"
#include "SettingsSidebar.h"
#include "Theme.h"
#include "panels/AudioPanel.h"
#include "panels/ColourPanel.h"
#include "panels/MediaInfoPanel.h"

#include <MediaInfo.h>
#include "panels/OverlayPanel.h"
#include "panels/GaugePanel.h"
#include "panels/AnimationPanel.h"
#include "panels/TitleLookPanel.h"
#include "panels/TitleTextPanel.h"
#include "panels/TransitionPanel.h"
#include "panels/PrivacyPanel.h"
#include "panels/ReframePanel.h"
#include "panels/SplitScreenPanel.h"
#include "panels/StabilizationPanel.h"
#include "panels/StitchingPanel.h"

#include <orbis-core/audio/NoiseFilter.h> // orbiscore::voiceModesReady
#include <QAction>
#include <QApplication>
#include <QStandardItemModel>
#include <QDateTime>
#include <QLocale>
#include <QTimeZone>
#include <QFontDatabase>
#include <QTemporaryDir>
#include <QSlider>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QListView>
#include <QPushButton>
#include <QScrollArea>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTest>
#include <QTextCursor>
#include <QToolButton>

#include <cmath>
#include <iterator>
#include <numbers>

#include <cstdio>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

template <typename T> T *find(QObject *root, const char *name)
{
    T *w = root->findChild<T *>(QLatin1String(name));
    if (!w)
        std::printf("FAIL  no %s named \"%s\"\n", T::staticMetaObject.className(), name);
    return w;
}

// The sections on a page, top to bottom, by object name.
QStringList sectionNames(QScrollArea *page)
{
    QStringList out;
    QList<SettingsPanel *> sections =
        page->widget()->findChildren<SettingsPanel *>(Qt::FindDirectChildrenOnly);
    std::sort(sections.begin(), sections.end(),
              [](SettingsPanel *a, SettingsPanel *b) { return a->y() < b->y(); });
    for (SettingsPanel *s : sections)
        if (s->isVisibleTo(page->widget())) // the Overlay tab swaps some
            out << s->objectName();
    return out;
}

void testLayout(SettingsSidebar &bar)
{
    CHECK(bar.objectName() == QLatin1String("settingsSidebar"));
    CHECK(bar.count() == 8);
    const char *pages[] = {"videoSettings",   "colourSettings",   "audioSettings",
                           "overlaySettings", "titleSettings",    "transitionSettings",
                           "privacySettings", "mediaInfoSettings"};
    for (int i = 0; i < int(std::size(pages)); ++i) { // in the order of the tabs
        const char *name = pages[i];
        bar.setCurrentIndex(i);
        CHECK(bar.currentPage() == QLatin1String(name));
        find<QScrollArea>(&bar, name);
        find<QToolButton>(&bar, (QByteArray(name) + "Tab").constData());
    }
    bar.setCurrentIndex(0);
    // Icon tabs: no text, the tooltip names them.
    if (auto *tab = find<QToolButton>(&bar, "videoSettingsTab")) {
        CHECK(tab->text().isEmpty() || tab->toolButtonStyle() == Qt::ToolButtonIconOnly);
        CHECK(tab->toolTip() == QLatin1String("Video"));
    }
    if (auto *video = find<QScrollArea>(&bar, "videoSettings"))
        CHECK(sectionNames(video) == QStringList({"stitchingPanel", "stabilizationPanel",
                                                  "reframePanel", "splitScreenPanel"}));
    if (auto *colour = find<QScrollArea>(&bar, "colourSettings"))
        CHECK(sectionNames(colour) == QStringList({"colourPanel", "clipEffectsPanel"}));
    if (auto *info = find<QScrollArea>(&bar, "mediaInfoSettings"))
        CHECK(sectionNames(info) == QStringList({"mediaInfoPanel"}));
    if (auto *overlay = find<QScrollArea>(&bar, "overlaySettings"))
        CHECK(sectionNames(overlay) == QStringList({"overlayPanel", "overlayAnimationPanel"}));
    if (auto *title = find<QScrollArea>(&bar, "titleSettings"))
        CHECK(sectionNames(title) == QStringList({"titleTextPanel", "titleLookPanel",
                                                  "titleAnimationPanel", "titlePlacementPanel"}));
    // A gauge: its section in the place of Text and Look, and back.
    if (auto *title = find<QScrollArea>(&bar, "titleSettings")) {
        bar.showGaugeSections(true);
        title->widget()->layout()->activate();
        CHECK(sectionNames(title) ==
              QStringList({"gaugePanel", "titleAnimationPanel", "titlePlacementPanel"}));
        bar.showGaugeSections(false);
        title->widget()->layout()->activate();
        CHECK(sectionNames(title).size() == 4 && !bar.gauge()->isVisibleTo(title->widget()));
    }
    if (auto *audio = find<QScrollArea>(&bar, "audioSettings")) // nothing to show yet
        CHECK(sectionNames(audio) == QStringList({"audioPanel"}));

    // Rarely touched sections start closed; the only section on a tab can't
    // close.
    CHECK(!bar.stitching()->isExpanded());
    CHECK(bar.mediaInfo()->isExpanded() && !bar.mediaInfo()->isCollapsible());
    CHECK(bar.stabilization()->isExpanded() && bar.stabilization()->isCollapsible());
    CHECK(bar.colour()->isExpanded());
    CHECK(bar.overlay()->isCollapsible() && bar.overlay()->isExpanded());
    CHECK(!bar.privacy()->isCollapsible());
    CHECK(!bar.transition()->isCollapsible());
    CHECK(bar.sections().size() == 16); // the Audio tab's come and go (testAudioSections)

    // Wide enough for every section: the pages don't scroll sideways.
    for (const char *name : pages)
        if (auto *page = find<QScrollArea>(&bar, name))
            CHECK(page->widget()->minimumSizeHint().width() <= bar.pageWidth());
}

// What a section is for: behind the info icon in its header, opened by a click
// (folded or not, without folding it) and closed by Esc or a click outside.
// What to select stays in the panel.
void testSectionInfo(SettingsSidebar &bar)
{
    const QStringList without = {"splitScreenPanel", "overlayAnimationPanel", "titleLookPanel",
                                 "titleAnimationPanel", "transitionPanel"}; // no transition yet
    for (SettingsPanel *s : bar.sections()) {
        auto *icon = find<QToolButton>(&bar, (s->objectName() + QStringLiteral("Info")).toLatin1());
        CHECK(icon && icon->isHidden() == without.contains(s->objectName()));
        CHECK(icon && icon->toolTip().isEmpty());
    }
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    SettingsPanel *stab = bar.stabilization();
    auto *icon = find<QToolButton>(&bar, "stabilizationPanelInfo");
    if (!icon)
        return;
    for (bool expanded : {true, false}) {
        stab->setExpanded(expanded);
        QTest::mouseClick(icon, Qt::LeftButton);
        QWidget *popup = QApplication::activePopupWidget();
        CHECK(popup && popup->objectName() == QLatin1String("settingsInfoPopup"));
        CHECK(stab->isExpanded() == expanded);
        if (!popup)
            return;
        auto *text = popup->findChild<QLabel *>(QStringLiteral("settingsInfoText"));
        CHECK(text && text->text().startsWith(QLatin1String("Steadies this clip")));
        CHECK(text && text->height() >= text->heightForWidth(text->width())); // all of it shows
        if (expanded)
            QTest::keyClick(popup, Qt::Key_Escape);
        else // on the icon: closes, and isn't sent on to open it again
            QTest::mouseClick(popup, Qt::LeftButton, {},
                              popup->mapFromGlobal(icon->mapToGlobal(icon->rect().center())));
        CHECK(!QApplication::activePopupWidget());
    }
    stab->setExpanded(true);
    // Not in the panel any more; what to select is.
    const auto hint = [](SettingsPanel *s) {
        auto *l = s->findChild<QLabel *>(QStringLiteral("settingsPanelHint"));
        return l && !l->isHidden() ? l->text() : QString();
    };
    CHECK(hint(stab).isEmpty() && hint(bar.stitching()).isEmpty() && hint(bar.colour()).isEmpty());
    bar.titleText()->setNoTitle(QString());
    CHECK(hint(bar.titleText()).startsWith(QLatin1String("Select a title")));
}

void testSections(SettingsSidebar &bar)
{
    SettingsPanel *colour = bar.colour();
    auto *header = find<QToolButton>(&bar, "colourPanelHeader");
    auto *body = colour->findChild<QWidget *>(QStringLiteral("settingsPanelBody"));
    if (!header || !body)
        return;
    QSignalSpy toggled(colour, &SettingsPanel::expandedToggled);
    QTest::mouseClick(header, Qt::LeftButton);
    CHECK(!colour->isExpanded() && body->isHidden());
    CHECK(toggled.size() == 1 && !toggled.first().first().toBool());
    QTest::mouseClick(header, Qt::LeftButton);
    CHECK(colour->isExpanded() && !body->isHidden());
    CHECK(toggled.size() == 2);
    colour->setExpanded(false); // restoring a remembered state isn't the user's toggle
    CHECK(toggled.size() == 2);
    colour->setExpanded(true);

    // No clip: the body greys out, the header still opens and closes it.
    bar.colour()->setNoClip();
    CHECK(!body->isEnabled() && header->isEnabled());
    QTest::mouseClick(header, Qt::LeftButton);
    CHECK(!colour->isExpanded());
    QTest::mouseClick(header, Qt::LeftButton);

    // A section that can't collapse ignores its header.
    if (auto *privacyHeader = find<QToolButton>(&bar, "privacyPanelHeader")) {
        QTest::mouseClick(privacyHeader, Qt::LeftButton);
        CHECK(bar.privacy()->isExpanded());
    }
}

void testScopes(SettingsSidebar &bar)
{
    CHECK(bar.stitching()->scope() == QLatin1String("This clip"));
    CHECK(bar.stabilization()->scope() == QLatin1String("This clip"));
    CHECK(bar.colour()->scope() == QLatin1String("This clip"));
    CHECK(bar.reframe()->scope() == QLatin1String("Keys at the playhead"));
    CHECK(bar.splitScreen()->scope() == QLatin1String("This clip"));
    CHECK(bar.overlay()->scope() == QLatin1String("Selected PiP clip"));
    CHECK(bar.overlayAnimation()->scope() == QLatin1String("Selected PiP clip"));
    CHECK(bar.privacy()->scope() == QLatin1String("This clip"));
    if (auto *label = bar.colour()->findChild<QLabel *>(QStringLiteral("settingsPanelScope")))
        CHECK(label->text() == QLatin1String("This clip") && !label->isHidden());
}

// The Audio tab: a section per audio clip, titled by its track.
void testAudioSections(SettingsSidebar &bar)
{
    auto *page = find<QScrollArea>(&bar, "audioSettings");
    if (!page)
        return;
    bar.setOpen(true);
    bar.setCurrentIndex(1);
    const auto settle = [] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    };
    AudioPanel *audio = bar.audio();
    CHECK(audio->scope().isEmpty()); // the placeholder

    // A video clip with two mics: both, in track order, "This clip".
    AudioClipState cam, ext;
    cam.clipId = 10;
    cam.trackId = 1;
    cam.kind = QStringLiteral("cameraMic");
    cam.trackName = QStringLiteral("Camera mic");
    cam.label = QStringLiteral("clip.insv");
    cam.spanMs = 10000;
    cam.linked = true;
    ext = cam;
    ext.clipId = 11;
    ext.trackId = 2;
    ext.kind = QStringLiteral("externalMic");
    ext.trackName = QStringLiteral("External mic");
    audio->setClips({cam, ext}, QStringLiteral("This clip"));
    settle();
    CHECK(sectionNames(page) == QStringList({"audioCameraMicPanel", "audioExternalMicPanel"}));
    CHECK(audio->scope() == QLatin1String("This clip"));
    const QList<SettingsPanel *> two = audio->sections();
    CHECK(two.size() == 2 && two[0]->title() == QLatin1String("Camera mic") &&
          two[1]->title() == QLatin1String("External mic") && two[1]->isCollapsible());
    if (two.size() != 2)
        return;

    // An edit says which clip / track; the same clips again update in place.
    QSignalSpy clipEdits(audio, &AudioPanel::audioClipEdited);
    QSignalSpy trackEdits(audio, &AudioPanel::trackLevelEdited);
    const QList<QSlider *> sliders = two[1]->findChildren<QSlider *>();
    // In the order made: noise strength, track level, level.
    CHECK(sliders.size() == 3);
    if (sliders.size() == 3) {
        sliders[2]->setValue(-6);
        CHECK(clipEdits.size() == 1 && clipEdits.last().at(0).toInt() == 11 &&
              clipEdits.last().at(1).toDouble() == -6.0);
        sliders[1]->setValue(-3);
        CHECK(trackEdits.size() == 1 && trackEdits.last().at(0).toInt() == 2);
    }
    ext.gainDb = -6.0;
    audio->setClips({cam, ext}, QStringLiteral("This clip"));
    settle();
    CHECK(audio->sections() == two); // not rebuilt
    CHECK(clipEdits.size() == 1);    // and setting doesn't emit

    // One selected audio clip: just it.
    AudioClipState music;
    music.clipId = 20;
    music.trackId = 3;
    music.trackName = QStringLiteral("Music");
    music.label = QStringLiteral("song.mp3");
    music.spanMs = 5000;
    audio->setClips({music}, QStringLiteral("Selected audio clip"));
    settle();
    CHECK(sectionNames(page) == QStringList({"audioClipPanel"}));
    CHECK(audio->scope() == QLatin1String("Selected audio clip"));

    audio->setNoClip();
    settle();
    CHECK(sectionNames(page) == QStringList({"audioPanel"}));
    // The placeholder's hint: its label that isn't the header's scope.
    const auto hint = [&] {
        const auto *p = audio->sections().value(0);
        if (!p)
            return QString();
        for (const QLabel *l : p->findChildren<QLabel *>())
            if (l->text().size() > 20)
                return l->text();
        return QString();
    };
    const QString selectHint = hint();

    // A clip with no sound (a camera that records none): the placeholder,
    // saying so for that clip, and back.
    audio->setClips({}, QStringLiteral("This clip"));
    settle();
    CHECK(sectionNames(page) == QStringList({"audioPanel"}));
    CHECK(audio->sections().value(0) &&
          audio->sections().value(0)->scope() == QLatin1String("This clip"));
    CHECK(hint().startsWith(QLatin1String("No sound")));
    CHECK(audio->scope().isEmpty());
    audio->setNoClip();
    settle();
    CHECK(hint() == selectHint && selectHint.startsWith(QLatin1String("Select")));
    bar.setCurrentIndex(0);
}

// A clip saved with a voice mode, on a computer where the voice modes can't
// run (here: no model directory set): the mode stays -- a strength edit
// saves it, not Off -- and a warning under it says its sound plays and
// exports unfiltered. Built without the voice modes, its entry is there to
// show it, but can't be picked.
void testVoiceModeUnavailable(SettingsSidebar &bar)
{
    std::string why;
    if (orbiscore::voiceModesReady(&why)) {
        std::printf("  (the voice modes run here: the unavailable case skipped)\n");
        return;
    }
    bar.setOpen(true);
    bar.setCurrentIndex(1);
    AudioPanel *audio = bar.audio();
    AudioClipState talk;
    talk.clipId = 30;
    talk.trackId = 4;
    talk.trackName = QStringLiteral("Voice");
    talk.label = QStringLiteral("talk.wav");
    talk.spanMs = 5000;
    talk.noise.mode = orbiscore::NoiseMode::Voice;
    talk.noise.strength = 1.0f;
    audio->setClips({talk}, QStringLiteral("Selected audio clip"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    SettingsPanel *section = audio->sections().value(0);
    auto *mode = section ? section->findChild<QComboBox *>() : nullptr;
    CHECK(mode);
    if (!mode)
        return;
    CHECK(mode->currentData().toInt() == int(orbiscore::NoiseMode::Voice));
    const auto warning = [&]() -> const QLabel * {
        for (const QLabel *l : section->findChildren<QLabel *>())
            if (l->text().contains(QLatin1String("can't run on this computer")))
                return l;
        return nullptr;
    };
    CHECK(warning() && warning()->isVisibleTo(section) &&
          warning()->text().contains(QLatin1String("Voice only")) &&
          warning()->text().contains(QString::fromStdString(why).toHtmlEscaped()));
#ifndef ORBISCORE_HAVE_VOICE
    CHECK(mode->currentText().contains(QLatin1String("unavailable")));
    if (auto *model = qobject_cast<QStandardItemModel *>(mode->model()))
        CHECK(!model->item(mode->currentIndex())->isEnabled());
#endif

    QSignalSpy noise(audio, &AudioPanel::noiseEdited);
    const QList<QSlider *> sliders = section->findChildren<QSlider *>();
    CHECK(!sliders.isEmpty());
    if (!sliders.isEmpty())
        sliders[0]->setValue(60); // the noise strength
    CHECK(noise.size() == 1 && noise.last().at(0).toInt() == 30 &&
          noise.last().at(1).value<orbiscore::NoiseReduction>().mode ==
              orbiscore::NoiseMode::Voice);

    // Another mode picked: no warning.
    mode->setCurrentIndex(mode->findData(int(orbiscore::NoiseMode::Wind)));
    CHECK(!warning() || !warning()->isVisibleTo(section));
    audio->setNoClip();
    bar.setCurrentIndex(0);
}

void testTabKeys(SettingsSidebar &bar)
{
    bar.setOpen(true);
    bar.setCurrentIndex(0);
    QSignalSpy current(&bar, &TabSidebar::currentChanged);
    bar.toggleTab(1); // Alt+2: Colour & effects
    CHECK(bar.currentIndex() == 1 && bar.isOpen());
    CHECK(current.size() == 1 && current.first().first().toInt() == 1);
    bar.toggleTab(1); // again: closes
    CHECK(!bar.isOpen() && bar.currentIndex() == 1);
    bar.toggleTab(2); // another tab: opens on it
    CHECK(bar.isOpen() && bar.currentIndex() == 2);
    bar.toggleTab(8); // no such tab
    CHECK(bar.isOpen() && bar.currentIndex() == 2);
    // By its page's name, as it is saved; an unknown one changes nothing.
    bar.setCurrentPage(QStringLiteral("privacySettings"));
    CHECK(bar.currentIndex() == SettingsSidebar::PrivacyTab);
    bar.setCurrentPage(QStringLiteral("gone"));
    CHECK(bar.currentPage() == QLatin1String("privacySettings"));
    bar.setCurrentIndex(0);
}

// Selecting something shows the tab with its settings, unless the one showing
// has some for it too; a video clip brings back the clip tab the user had.
void testShowFor(SettingsSidebar &bar)
{
    using S = SettingsSidebar;
    using Sel = S::Selection;
    bar.setOpen(true);
    const auto from = [&](int tab, Sel selection) {
        bar.setCurrentIndex(S::TransitionTab); // so that going to `tab` is a change
        bar.setCurrentIndex(tab);
        bar.showFor(selection);
        return bar.currentIndex();
    };
    for (int tab : {S::VideoTab, S::ColourTab, S::AudioTab, S::PrivacyTab, S::MediaInfoTab}) {
        CHECK(from(tab, Sel::VideoClip) == tab);
        for (Sel other : {Sel::Overlay, Sel::Transition}) { // away and back
            CHECK(from(tab, other) == (other == Sel::Overlay ? S::TitleTab : S::TransitionTab));
            bar.showFor(Sel::VideoClip);
            CHECK(bar.currentIndex() == tab);
        }
        CHECK(from(tab, Sel::PipClip) == (tab == S::AudioTab ? S::AudioTab : S::OverlayTab));
        CHECK(from(tab, Sel::AudioClip) == S::AudioTab);
    }
    CHECK(from(S::TitleTab, Sel::PipClip) == S::OverlayTab);
    CHECK(from(S::OverlayTab, Sel::Overlay) == S::TitleTab);
    // The Audio tab an audio clip brought up isn't one the user chose.
    bar.setCurrentIndex(S::ColourTab);
    bar.showFor(Sel::AudioClip);
    bar.showFor(Sel::Overlay);
    bar.showFor(Sel::VideoClip);
    CHECK(bar.currentIndex() == S::ColourTab);
    // A closed sidebar stays closed.
    bar.setOpen(false);
    bar.showFor(Sel::Overlay);
    CHECK(!bar.isOpen() && bar.currentIndex() == S::TitleTab);
    bar.setOpen(true);
    bar.setCurrentIndex(0);
}

void testStitchingPanel(SettingsSidebar &bar)
{
    using G = StitchingPanel::LensGuard;
    using M = StitchingPanel::Method;
    StitchingPanel *stitching = bar.stitching();
    CHECK(stitching->scope() == QLatin1String("This clip"));
    QSignalSpy edited(stitching, &StitchingPanel::stitchEdited);
    QSignalSpy all(stitching, &StitchingPanel::applyToAllRequested);
    stitching->setState(G::Standard, M::FixedSeam); // shows a clip: no signal
    CHECK(edited.isEmpty());
    stitching->setExpanded(true);
    auto *guard = stitching->findChild<QComboBox *>(QStringLiteral("stitchLensGuard"));
    auto *method = stitching->findChild<QComboBox *>(QStringLiteral("stitchMethod"));
    auto *apply = stitching->findChild<QPushButton *>(QStringLiteral("stitchApplyToAll"));
    if (!guard || !method || !apply) {
        CHECK(guard && method && apply);
        return;
    }
    CHECK(guard->currentIndex() == int(G::Standard) && method->currentIndex() == int(M::FixedSeam));
    CHECK(method->count() == 3);
    guard->setCurrentIndex(0); // None
    CHECK(edited.size() == 1);
    if (!edited.isEmpty()) {
        CHECK(edited.first().at(0).value<G>() == G::None);
        CHECK(edited.first().at(1).value<M>() == M::FixedSeam);
    }
    // The seam colour blend: the new stitcher's only.
    QSignalSpy blendEdited(stitching, &StitchingPanel::seamColourBlendEdited);
    auto *blend = stitching->findChild<QCheckBox *>(QStringLiteral("stitchSeamColourBlend"));
    if (!blend) {
        CHECK(blend);
        return;
    }
    CHECK(!blend->isEnabled());
    method->setCurrentIndex(int(M::New));
    CHECK(edited.size() == 2 && edited.last().at(1).value<M>() == M::New);
    CHECK(blend->isEnabled());
    stitching->setSeamColourBlend(true); // shows the clip's: no signal
    CHECK(blend->isChecked() && blendEdited.isEmpty());
    blend->setChecked(false);
    CHECK(blendEdited.size() == 1 && !blendEdited.first().at(0).toBool());
    // The seam flow likewise.
    QSignalSpy flowEdited(stitching, &StitchingPanel::seamFlowEdited);
    auto *flow = stitching->findChild<QCheckBox *>(QStringLiteral("stitchSeamFlow"));
    CHECK(flow && flow->isEnabled());
    if (flow) {
        stitching->setSeamFlow(true);
        CHECK(flow->isChecked() && flowEdited.isEmpty());
        flow->setChecked(false);
        CHECK(flowEdited.size() == 1 && !flowEdited.first().at(0).toBool());
    }
    method->setCurrentIndex(int(M::DepthSeam));
    CHECK(edited.size() == 3 && edited.last().at(1).value<M>() == M::DepthSeam);
    CHECK(!blend->isEnabled() && (!flow || !flow->isEnabled()));
    apply->click();
    CHECK(all.size() == 1);

    // Lens calibration: the camera file's only (greyed out), or a choice.
    QSignalSpy chosen(stitching, &StitchingPanel::calibrationChosen);
    QSignalSpy calibrate(stitching, &StitchingPanel::calibrateRequested);
    auto *cal = stitching->findChild<QComboBox *>(QStringLiteral("stitchCalibration"));
    auto *calButton = stitching->findChild<QPushButton *>(QStringLiteral("stitchCalibrate"));
    if (!cal || !calButton) {
        CHECK(cal && calButton);
        return;
    }
    CHECK(cal->count() == 1 && !cal->isEnabled());
    stitching->setCalibrations({"From the camera file", "Calibrated 2026-11-02"}, {}, 1);
    CHECK(cal->count() == 2 && cal->isEnabled() && cal->currentIndex() == 1);
    CHECK(chosen.isEmpty()); // shown, not picked
    cal->setCurrentIndex(0);
    emit cal->activated(0); // as a pick by the user does
    CHECK(chosen.size() == 1 && chosen.first().at(0).toInt() == 0);
    stitching->setCalibrateAvailable(true);
    calButton->click();
    CHECK(calibrate.size() == 1);
    stitching->setCalibrateAvailable(false, "no OpenCV");
    CHECK(!calButton->isEnabled() && calButton->toolTip() == "no OpenCV");
    // No clip: its settings greyed out, but a camera can be calibrated.
    stitching->setCalibrateAvailable(true);
    stitching->setNoClip();
    CHECK(!guard->isEnabled() && !method->isEnabled() && !apply->isEnabled());
    CHECK(!blend->isEnabled());
    CHECK(calButton->isEnabled());
    stitching->setState(G::Premium, M::DepthSeam);
    CHECK(guard->isEnabled() && method->isEnabled() && apply->isEnabled());

    // A clip the camera stitched: everything greyed out, Calibrate lenses
    // too, with the line saying why; the next clip gets them all back.
    auto *byCamera = stitching->findChild<QLabel *>(QStringLiteral("stitchByCamera"));
    CHECK(byCamera && byCamera->isHidden());
    method->setCurrentIndex(int(M::New));
    stitching->setCalibrations({"From the camera file", "Calibrated 2026-11-02"}, {}, 0);
    stitching->setCameraStitched(true);
    CHECK(byCamera && !byCamera->isHidden());
    CHECK(!guard->isEnabled() && !method->isEnabled() && !apply->isEnabled());
    CHECK(!blend->isEnabled() && (!flow || !flow->isEnabled()) && !cal->isEnabled());
    CHECK(!calButton->isEnabled());
    stitching->setCalibrateAvailable(true); // the build can: still not for this clip
    CHECK(!calButton->isEnabled());
    stitching->setState(G::Premium, M::New);
    stitching->setCameraStitched(false);
    CHECK(byCamera && byCamera->isHidden());
    CHECK(guard->isEnabled() && method->isEnabled() && apply->isEnabled() && blend->isEnabled());
    CHECK(calButton->isEnabled() && calButton->toolTip() != QString());
    stitching->setCalibrateAvailable(false, "no OpenCV");
    stitching->setCameraStitched(true);
    stitching->setCameraStitched(false);
    CHECK(!calButton->isEnabled() && calButton->toolTip() == "no OpenCV");
}

void testProjectSettingsDialog()
{
    OutputSettings out;
    out.aspect = OutputSettings::Aspect::Square1x1;
    out.width = out.height = 1080;
    out.fps = 30.0;
    ProjectSettingsDialog dialog(out, 59.94);
    CHECK(dialog.objectName() == QLatin1String("projectSettingsDialog"));
    CHECK(dialog.output() == out);
    auto *aspect = find<QComboBox>(&dialog, "outputAspect");
    auto *fps = find<QComboBox>(&dialog, "outputFps");
    if (!aspect || !fps)
        return;
    CHECK(aspect->currentIndex() == 2);
    CHECK(fps->itemText(0).contains(QLatin1String("59.94")));
    aspect->setCurrentIndex(0); // 16:9, same size class
    const OutputSettings edited = dialog.output();
    CHECK(edited.aspect == OutputSettings::Aspect::Landscape16x9);
    CHECK(edited.width == 1920 && edited.height == 1080 && edited.fps == 30.0);
}

} // namespace

// The Picture in picture tab's layer row: which layer the selected clip's
// track is, and Bring forward / Send backward only where there's a layer to pass.
void testOverlayLayer(SettingsSidebar &bar)
{
    OverlayPanel *panel = bar.overlay();
    auto *label = find<QLabel>(panel, "overlayLayerLabel");
    auto *forward = find<QPushButton>(panel, "overlayBringForward");
    auto *backward = find<QPushButton>(panel, "overlaySendBackward");
    if (!label || !forward || !backward)
        return;
    QSignalSpy fwd(panel, &OverlayPanel::bringForwardRequested);
    QSignalSpy back(panel, &OverlayPanel::sendBackwardRequested);

    OverlayPanel::State st;
    st.trackName = "Cam";
    st.layer = 1;
    st.layerCount = 2;
    st.inFrontOf = "Overlay 2";
    st.spanMs = 5000;
    panel->setState(st);
    CHECK(label->text() == QLatin1String("1 of 2 (front)"));
    CHECK(label->toolTip().contains(QString::fromUtf8("In front of “Overlay 2”")));
    CHECK(!forward->isEnabled() && backward->isEnabled());
    QTest::mouseClick(backward, Qt::LeftButton);
    CHECK(back.count() == 1 && fwd.count() == 0);

    st.layer = 2;
    st.inFrontOf.clear();
    st.behind = "Overlay 2";
    panel->setState(st);
    CHECK(label->text() == QLatin1String("2 of 2 (back)"));
    CHECK(forward->isEnabled() && !backward->isEnabled());
    QTest::mouseClick(forward, Qt::LeftButton);
    CHECK(fwd.count() == 1);

    st.layer = st.layerCount = 1;
    st.behind.clear();
    panel->setState(st);
    CHECK(label->text() == QLatin1String("1 of 1"));
    CHECK(!forward->isEnabled() && !backward->isEnabled());

    panel->setNoClip();
    CHECK(label->text().isEmpty() && !forward->isEnabled());
}

// The Easing field: greyed out unless the playhead is between two keys, shows
// that segment's ease without emitting, and a pick emits it; the Reframe
// one hides on a flat clip and greys out while tracking.
void testEasing(SettingsSidebar &bar)
{
    OverlayPanel *overlay = bar.overlay();
    auto *oEase = find<QComboBox>(overlay, "overlayEaseCombo");
    ReframePanel *reframe = bar.reframe();
    auto *rEase = find<QComboBox>(reframe, "reframeEaseCombo");
    if (!oEase || !rEase)
        return;
    CHECK(oEase->count() == 4 && oEase->itemText(0) == QLatin1String("Smooth") &&
          oEase->itemText(1) == QLatin1String("Linear") &&
          oEase->itemText(2) == QLatin1String("Fast to slow") &&
          oEase->itemText(3) == QLatin1String("Slow to fast"));

    QSignalSpy oSpy(overlay, &OverlayPanel::easeEdited);
    OverlayPanel::State st;
    st.spanMs = 5000;
    st.keyCount = 2;
    st.playheadInClip = true;
    overlay->setState(st);
    CHECK(!oEase->isEnabled());
    st.easeAvailable = true;
    st.ease = keytrack::Ease::Out;
    overlay->setState(st);
    CHECK(oEase->isEnabled() && oEase->currentIndex() == 2 && oSpy.isEmpty());
    oEase->setFocus();
    QTest::keyClick(oEase, Qt::Key_Down);
    CHECK(oSpy.count() == 1 && oSpy.at(0).at(0).value<keytrack::Ease>() == keytrack::Ease::In);
    overlay->setNoClip();
    CHECK(!oEase->isEnabled());

    QSignalSpy rSpy(reframe, &ReframePanel::easeEdited);
    reframe->setEase(true, keytrack::Ease::In);
    CHECK(rEase->isEnabled() && rEase->currentIndex() == 3 && rSpy.isEmpty());
    rEase->setFocus();
    QTest::keyClick(rEase, Qt::Key_Up);
    CHECK(rSpy.count() == 1 && rSpy.at(0).at(0).value<keytrack::Ease>() == keytrack::Ease::Out);
    // Selected keys with different eases: none shown, and one can be picked.
    reframe->setEase(true, std::nullopt);
    CHECK(rEase->isEnabled() && rEase->currentIndex() == -1);
    CHECK(rEase->placeholderText() == QLatin1String("Mixed") && rSpy.count() == 1);
    reframe->setEase(true, keytrack::Ease::Smooth);
    CHECK(rEase->currentIndex() == 0);
    reframe->setTrackRunning(true);
    CHECK(!rEase->isEnabled());
    reframe->setTrackRunning(false);
    CHECK(rEase->isEnabled());
    reframe->setEase(false, keytrack::Ease::Linear);
    CHECK(!rEase->isEnabled() && rEase->currentIndex() == 0);
    reframe->setClip(true);
    CHECK(!rEase->isVisibleTo(reframe));
    reframe->setClip(false);
    CHECK(rEase->isVisibleTo(reframe));

    // No clip: the fields grey out, except Stop tracking while a run is on.
    QWidget *stop = reframe->trackStopButton();
    reframe->setNoClip();
    CHECK(!find<QDoubleSpinBox>(reframe, "reframeFov")->isEnabled());
    reframe->setTrackRunning(true);
    CHECK(stop->isEnabled());
    reframe->setTrackRunning(false);
    CHECK(!stop->isEnabled());
    reframe->setClip(false);
    CHECK(find<QDoubleSpinBox>(reframe, "reframeFov")->isEnabled() && stop->isEnabled());
}

// The Overlay tab's Look section: reflects a title without emitting, greys out
// what is off, reports edits as the whole style.
void testTitleLook(SettingsSidebar &bar)
{
    TitleLookPanel *look = bar.titleLook();
    CHECK(look->title() == "Look");
    auto *outline = find<QCheckBox>(look, "titleOutline");
    auto *width = find<QDoubleSpinBox>(look, "titleOutlineWidth");
    auto *shadow = find<QCheckBox>(look, "titleShadow");
    auto *blur = find<QDoubleSpinBox>(look, "titleShadowBlur");
    auto *box = find<QCheckBox>(look, "titleBox");
    auto *corners = find<QSlider>(look, "titleBoxCorners");
    auto *lines = find<QDoubleSpinBox>(look, "titleLineSpacing");
    if (!outline || !width || !shadow || !blur || !box || !corners || !lines)
        return;
    CHECK(!outline->isEnabled()); // no title
    QSignalSpy spy(look, &TitleLookPanel::titleEdited);
    title::Style s;
    s.text = "Pass";
    s.align = title::Align::Right;
    s.shadow.on = true;
    s.shadow.blur = 0.1f;
    look->setTitle(s);
    CHECK(spy.isEmpty() && outline->isEnabled() && !outline->isChecked() && !width->isEnabled());
    CHECK(shadow->isChecked() && blur->isEnabled() && std::abs(blur->value() - 10.0) < 1e-9);
    CHECK(!box->isChecked() && !corners->isEnabled() && std::abs(lines->value() - 100.0) < 1e-9);
    outline->click();
    CHECK(spy.count() == 1 && width->isEnabled());
    title::Style got = spy.last().at(0).value<title::Style>();
    CHECK(got.outline.on && got.text == "Pass" && got.align == title::Align::Right &&
          got.shadow == s.shadow);
    lines->setValue(150.0);
    CHECK(spy.count() == 2 &&
          std::abs(spy.last().at(0).value<title::Style>().lineSpacing - 1.5f) < 1e-6f);
    box->click();
    corners->setValue(20);
    got = spy.last().at(0).value<title::Style>();
    CHECK(got.box.on && std::abs(got.box.cornerRadius - 0.2f) < 1e-6f && got.outline.on);
    look->setNoTitle(QString());
    CHECK(!outline->isEnabled() && !corners->isEnabled());
}

// The Overlay tab's Animation section: reflects a title's motion without
// emitting, greys out a length with nothing to time, reports edits.
// The Gauge section: its fields from the style, each edit the whole style;
// another value sets a scale to suit it, another unit converts the scale;
// a tape has no scale.
void testGaugePanel(SettingsSidebar &bar)
{
    GaugePanel *panel = bar.gauge();
    CHECK(panel->title() == "Gauge");
    auto *kind = find<QComboBox>(panel, "gaugeKind");
    auto *reads = find<QComboBox>(panel, "gaugeReads");
    auto *unit = find<QComboBox>(panel, "gaugeUnit");
    auto *min = find<QDoubleSpinBox>(panel, "gaugeMin");
    auto *max = find<QDoubleSpinBox>(panel, "gaugeMax");
    auto *opacity = find<QSlider>(panel, "gaugeFaceOpacity");
    auto *note = find<QLabel>(panel, "gaugeNote");
    auto *form = panel->findChild<QFormLayout *>();
    if (!kind || !reads || !unit || !min || !max || !opacity || !note || !form)
        return;
    QSignalSpy spy(panel, &GaugePanel::gaugeEdited);
    gauge::Style g;
    g.max = 180.0;
    g.faceOpacity = 0.3f;
    panel->setGauge(g, "Clip 2 has no GPS.");
    CHECK(spy.isEmpty() && kind->currentIndex() == 0 && reads->currentIndex() == 0);
    CHECK(unit->currentText() == "km/h" && max->value() == 180.0 && opacity->value() == 30);
    CHECK(!note->isHidden() && note->text() == "Clip 2 has no GPS.");
    const auto last = [&] { return spy.last().at(0).value<gauge::Style>(); };
    // km/h -> mph: 180 km/h is 112 mph.
    unit->setCurrentIndex(1);
    emit unit->activated(1);
    CHECK(last().units.speed == title::SpeedUnit::Mph && last().max == 112.0 &&
          max->value() == 112.0);
    max->setValue(150.0);
    CHECK(last().max == 150.0 && last().units.speed == title::SpeedUnit::Mph);
    // Altitude: its own units, a scale that suits it.
    reads->setCurrentIndex(1);
    emit reads->activated(1);
    CHECK(last().reads == gauge::Reads::Altitude && unit->currentText() == "metres");
    CHECK(last().min == 0.0 && last().max == 1000.0);
    // A tape: no scale or value to pick.
    CHECK(form->isRowVisible(min) && form->isRowVisible(reads));
    kind->setCurrentIndex(2);
    emit kind->activated(2);
    CHECK(last().kind == gauge::Kind::Tape && !form->isRowVisible(min) &&
          !form->isRowVisible(reads) && !form->isRowVisible(unit));
    opacity->setValue(80);
    CHECK(std::abs(last().faceOpacity - 0.8f) < 1e-6f && last().kind == gauge::Kind::Tape);
    panel->setGauge(g);
    CHECK(note->isHidden() && form->isRowVisible(min));

    // Its animation can't type: that's for text.
    AnimationPanel *anim = bar.titleAnimation();
    auto *in = find<QComboBox>(anim, "titleMotionIn");
    if (in) {
        anim->setMotion({}, false);
        CHECK(static_cast<QListView *>(in->view())->isRowHidden(in->count() - 1));
        anim->setMotion({});
        CHECK(!static_cast<QListView *>(in->view())->isRowHidden(in->count() - 1));
    }
}

void testTitleAnimation(SettingsSidebar &bar)
{
    AnimationPanel *anim = bar.titleAnimation();
    CHECK(anim->title() == "Animation");
    auto *in = find<QComboBox>(anim, "titleMotionIn");
    auto *inLength = find<QDoubleSpinBox>(anim, "titleMotionInLength");
    auto *out = find<QComboBox>(anim, "titleMotionOut");
    auto *outLength = find<QDoubleSpinBox>(anim, "titleMotionOutLength");
    if (!in || !inLength || !out || !outLength)
        return;
    CHECK(!in->isEnabled() && !outLength->isEnabled()); // no title
    QSignalSpy spy(anim, &AnimationPanel::motionEdited);
    inset::Motion m;
    m.in = {inset::Motion::Kind::Slide, inset::Motion::Side::Bottom, 1500};
    anim->setMotion(m);
    CHECK(spy.isEmpty() && in->isEnabled() && in->currentText().contains("bottom"));
    CHECK(inLength->isEnabled() && std::abs(inLength->value() - 1.5) < 1e-9);
    CHECK(out->currentIndex() == 0 && !outLength->isEnabled());
    out->setCurrentIndex(out->count() - 2); // shrink away
    CHECK(spy.count() == 1 && outLength->isEnabled());
    const inset::Motion got = spy.last().at(0).value<inset::Motion>();
    CHECK(got.in == m.in && got.out.kind == inset::Motion::Kind::Pop);
    inLength->setValue(0.3);
    CHECK(spy.count() == 2 && spy.last().at(0).value<inset::Motion>().in.ms == 300);
    // Typing on and off: last in each list.
    out->setCurrentIndex(out->count() - 1);
    CHECK(out->currentText() == "Type off" &&
          spy.last().at(0).value<inset::Motion>().out.kind == inset::Motion::Kind::Type);
    m.in.kind = inset::Motion::Kind::Type;
    anim->setMotion(m);
    CHECK(in->currentText() == "Type on" && in->currentIndex() == in->count() - 1);
    anim->setNoClip();
    CHECK(!in->isEnabled() && !inLength->isEnabled());
}

// The Picture in picture tab's Animation: a PiP's slides and pop, no typing.
void testOverlayAnimation(SettingsSidebar &bar)
{
    AnimationPanel *anim = bar.overlayAnimation();
    CHECK(anim->title() == "Animation" && anim->kind() == AnimationPanel::Kind::Video);
    auto *in = find<QComboBox>(anim, "overlayMotionIn");
    auto *out = find<QComboBox>(anim, "overlayMotionOut");
    auto *outLength = find<QDoubleSpinBox>(anim, "overlayMotionOutLength");
    if (!in || !out || !outLength)
        return;
    CHECK(!in->isEnabled()); // no PiP
    CHECK(in->itemText(in->count() - 1) == "Pop up" &&
          out->itemText(out->count() - 1) == "Shrink away");
    QSignalSpy spy(anim, &AnimationPanel::motionEdited);
    inset::Motion m;
    m.out = {inset::Motion::Kind::Pop, inset::Motion::Side::Left, 800};
    anim->setMotion(m);
    CHECK(spy.isEmpty() && out->currentText() == "Shrink away" &&
          std::abs(outLength->value() - 0.8) < 1e-9);
    in->setCurrentIndex(2); // from the right
    CHECK(spy.count() == 1);
    if (!spy.isEmpty()) {
        const inset::Motion got = spy.last().at(0).value<inset::Motion>();
        CHECK(got.in.kind == inset::Motion::Kind::Slide &&
              got.in.side == inset::Motion::Side::Right && got.out == m.out);
    }
    // A title's typing has no place here: it shows as none.
    m.in.kind = inset::Motion::Kind::Type;
    anim->setMotion(m);
    CHECK(in->currentIndex() == 0);
    anim->setNoClip(QStringLiteral("elsewhere"));
    CHECK(!in->isEnabled() && !outLength->isEnabled());
}

// The Overlay tab: the Text section reflects a title without emitting and
// reports edits; Position and timing is the overlay panel without a frame,
// its size the text's.
void testTitleTab(SettingsSidebar &bar)
{
    TitleTextPanel *text = bar.titleText();
    OverlayPanel *place = bar.titlePlacement();
    CHECK(place->kind() == OverlayPanel::Kind::Title && place->title() == "Position and timing");
    auto *edit = find<QPlainTextEdit>(text, "titleText");
    auto *bold = find<QPushButton>(text, "titleBold");
    if (!edit || !bold)
        return;
    QSignalSpy spy(text, &TitleTextPanel::titleEdited);
    title::Style s;
    s.text = "Day 1";
    s.bold = false;
    text->setTitle(s);
    CHECK(spy.isEmpty() && edit->toPlainText() == "Day 1" && !bold->isChecked());
    bold->click();
    CHECK(spy.count() == 1 && spy.last().at(0).value<title::Style>().bold &&
          spy.last().at(0).value<title::Style>().text == "Day 1");

    // The font: a list to pick from, not a field; a pick is reported and goes
    // to the top; a font that isn't installed is kept, not replaced.
    auto *font = find<QComboBox>(text, "titleFont");
    QStringList families;
    for (const QString &f : QFontDatabase::families())
        if (!QFontDatabase::isPrivateFamily(f))
            families << f;
    if (font && families.size() >= 2) {
        CHECK(!font->isEditable());
        s.font = families.at(0);
        text->setTitle(s);
        CHECK(font->currentData().toString() == families.at(0) && spy.count() == 1);
        const int other = font->findData(families.at(1));
        CHECK(other >= 0);
        font->setCurrentIndex(other);
        emit font->activated(other);
        CHECK(spy.count() == 2 && spy.last().at(0).value<title::Style>().font == families.at(1));
        CHECK(font->itemData(0).toString() == families.at(1)); // recent, on top
        CHECK(font->currentData().toString() == families.at(1));
        s.font = "No Such Font 12";
        text->setTitle(s);
        CHECK(spy.count() == 2 && font->currentIndex() == 0 &&
              font->currentText().contains("not installed"));
        bold->click();
        CHECK(spy.count() == 3 && spy.last().at(0).value<title::Style>().font == "No Such Font 12");
        bold->click();
    } else {
        CHECK(font);
    }
    // Alignment: one of three, reported as the style's.
    auto *left = find<QPushButton>(text, "titleAlignLeft");
    auto *centre = find<QPushButton>(text, "titleAlignCentre");
    if (left && centre) {
        CHECK(centre->isChecked() && !left->isChecked());
        const qsizetype before = spy.count();
        left->click();
        CHECK(spy.count() == before + 1 && !centre->isChecked() &&
              spy.last().at(0).value<title::Style>().align == title::Align::Left);
    }
    // Insert: a clock field where the cursor is, reported as an edit; the
    // note on a missing recording time shows only when given.
    auto *insertDate = text->findChild<QAction *>("titleInsertDate");
    auto *note = find<QLabel>(text, "titleClockNote");
    if (insertDate && note) {
        s.text = "Day 1";
        text->setTitle(s);
        CHECK(note->isHidden());
        QTextCursor cur = edit->textCursor();
        cur.setPosition(4);
        edit->setTextCursor(cur);
        insertDate->trigger();
        CHECK(spy.last().at(0).value<title::Style>().text == "Day {date}1");
        // The hours: only while the text shows a time; a pick is reported.
        auto *hours = find<QComboBox>(text, "titleHours");
        auto *form = text->findChild<QFormLayout *>();
        if (hours && form) {
            CHECK(!form->isRowVisible(hours)); // a date only
            text->setTitle(s);
            edit->setPlainText("At {time}");
            CHECK(form->isRowVisible(hours));
            hours->setCurrentIndex(1);
            emit hours->activated(1);
            CHECK(spy.last().at(0).value<title::Style>().hours == title::Hours::H24);
            s.text = "Day 1";
        } else {
            CHECK(hours && form);
        }
        // GPS fields from the menu; each unit's row only while the text
        // has a field in it, a pick reported.
        auto *insertSpeed = text->findChild<QAction *>("titleInsertSpeed");
        auto *speedUnit = find<QComboBox>(text, "titleSpeedUnit");
        auto *altitudeUnit = find<QComboBox>(text, "titleAltitudeUnit");
        if (insertSpeed && speedUnit && altitudeUnit && form) {
            CHECK(text->findChild<QAction *>("titleInsertAltitude") &&
                  text->findChild<QAction *>("titleInsertHeading") &&
                  text->findChild<QAction *>("titleInsertCompass"));
            text->setTitle(s);
            CHECK(!form->isRowVisible(speedUnit) && !form->isRowVisible(altitudeUnit));
            edit->moveCursor(QTextCursor::End);
            insertSpeed->trigger();
            CHECK(spy.last().at(0).value<title::Style>().text == "Day 1{speed}");
            CHECK(form->isRowVisible(speedUnit) && !form->isRowVisible(altitudeUnit));
            speedUnit->setCurrentIndex(1);
            emit speedUnit->activated(1);
            CHECK(spy.last().at(0).value<title::Style>().units.speed == title::SpeedUnit::Mph);
            s.text = "{altitude}";
            s.units.altitude = title::AltitudeUnit::Feet;
            text->setTitle(s);
            CHECK(form->isRowVisible(altitudeUnit) && altitudeUnit->currentIndex() == 1);
            s.text = "Day 1";
            s.units = {};
        } else {
            CHECK(insertSpeed && speedUnit && altitudeUnit && form);
        }
        text->setTitle(s, "Clip 2 doesn't say when it was recorded.");
        CHECK(!note->isHidden() && note->text().startsWith("Clip 2"));
        text->setTitle(s);
        CHECK(note->isHidden());
    } else {
        CHECK(insertDate && note);
    }
    // Each section reports the whole style, keeping what the other set.
    s.box.on = true;
    s.box.padding = 0.4f;
    text->setTitle(s);
    bold->click();
    CHECK(spy.last().at(0).value<title::Style>().box == s.box);
    text->setNoTitle(QString());
    CHECK(!edit->isEnabled() && !left->isEnabled());

    testTitleLook(bar);
    testTitleAnimation(bar);
    testOverlayAnimation(bar);
    testGaugePanel(bar);

    OverlayPanel::State st;
    st.layer = st.layerCount = 1;
    st.spanMs = st.maxSpanMs = 5000;
    place->setState(st);
    bar.setCurrentIndex(SettingsSidebar::TitleTab);
    QApplication::processEvents();
    auto *size = find<QDoubleSpinBox>(place, "titleDuration");
    CHECK(size && size->isVisibleTo(&bar));
    bool border = false, textSize = false;
    for (QLabel *l : place->findChildren<QLabel *>()) {
        border |= l->text() == "Border" && l->isVisibleTo(&bar);
        textSize |= l->text() == "Text size" && l->isVisibleTo(&bar);
    }
    CHECK(!border && textSize);
    place->setNoClip();
}

// The tracking status shows under the Track subject button, also after a
// clip has been shown (setClip hides the status row while no run is on).
void testTrackStatus(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    QWidget *button = reframe->trackStopButton();
    auto *status = find<QLabel>(reframe, "trackStatus");
    if (!status)
        return;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    reframe->setTrackRunning(true);
    reframe->setTrackStatus(QStringLiteral("1.0 s tracked."));
    QApplication::processEvents();
    CHECK(status->isVisible());
    CHECK(status->mapTo(reframe, QPoint()).y() > button->mapTo(reframe, QPoint()).y());
    reframe->setTrackRunning(false);
    QApplication::processEvents();
    CHECK(!status->isVisible());
}

// Natural: shows the pose's amount without emitting, an edit sets it in
// percent, hidden for a flat clip and greyed out while tracking runs.
void testReframeNatural(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    auto *natural = find<QSlider>(reframe, "reframeNatural");
    auto *full = find<QCheckBox>(reframe, "reframeNaturalFull");
    if (!natural || !full)
        return;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    QSignalSpy edited(reframe, &ReframePanel::poseEdited);
    ReframePose pose;
    pose.distortion = 1.0f;
    pose.panini = 0.4f;
    reframe->setPose(pose);
    CHECK(natural->value() == 40 && !full->isChecked() && edited.isEmpty());
    natural->setValue(100);
    CHECK(edited.count() == 1 && full->isChecked());
    if (edited.count() == 1) {
        const ReframePose p = edited.at(0).at(0).value<ReframePose>();
        CHECK(p.panini == 1.0f && p.distortion == 1.0f);
    }
    // Full off: none; on: 100 %. Fine-tuning on the slider unticks it.
    full->setChecked(false);
    CHECK(edited.count() == 2 && edited.at(1).at(0).value<ReframePose>().panini == 0.0f);
    CHECK(natural->value() == 0);
    full->setChecked(true);
    CHECK(edited.count() == 3 && edited.at(2).at(0).value<ReframePose>().panini == 1.0f);
    CHECK(natural->value() == 100);
    natural->setValue(70);
    CHECK(edited.count() == 4 && !full->isChecked());
    CHECK(edited.at(3).at(0).value<ReframePose>().panini == 0.7f);
    reframe->setTrackRunning(true);
    CHECK(!natural->isEnabled() && !full->isEnabled());
    reframe->setTrackRunning(false);
    CHECK(natural->isEnabled() && full->isEnabled());
    reframe->setClip(true);
    CHECK(!natural->isVisibleTo(reframe));
    reframe->setClip(false);
    CHECK(natural->isVisibleTo(reframe));
}

// Fisheye: shows the pose's amount without emitting, an edit sets it in
// percent up to 200 %, hidden for a flat clip and greyed out while tracking
// runs; a View button sets it back to none.
void testReframeFisheye(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    auto *fisheye = find<QSlider>(reframe, "reframeFisheye");
    auto *normal = find<QToolButton>(reframe, "reframePresetNormal");
    if (!fisheye || !normal)
        return;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    QSignalSpy edited(reframe, &ReframePanel::poseEdited);
    ReframePose pose;
    pose.fisheye = 1.3f;
    reframe->setPose(pose);
    CHECK(fisheye->value() == 130 && fisheye->maximum() == 200 && edited.isEmpty());
    fisheye->setValue(200);
    CHECK(edited.count() == 1);
    if (edited.count() == 1)
        CHECK(edited.at(0).at(0).value<ReframePose>().fisheye == 2.0f);
    normal->click();
    CHECK(edited.count() == 2 && edited.at(1).at(0).value<ReframePose>().fisheye == 0.0f);
    CHECK(fisheye->value() == 0);
    reframe->setTrackRunning(true);
    CHECK(!fisheye->isEnabled());
    reframe->setTrackRunning(false);
    CHECK(fisheye->isEnabled());
    reframe->setClip(true);
    CHECK(!fisheye->isVisibleTo(reframe));
    reframe->setClip(false);
    CHECK(fisheye->isVisibleTo(reframe));
    reframe->setPose(ReframePose{});
}

// Pitch goes round like yaw and roll: past 90 the view is over the top. A
// pose's pitch shows within (-180, 180], the box wraps, and an edit sets it.
void testReframePitch(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    auto *pitch = find<QDoubleSpinBox>(reframe, "reframePitch");
    if (!pitch)
        return;
    constexpr double kDeg = std::numbers::pi / 180.0;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    QSignalSpy edited(reframe, &ReframePanel::poseEdited);
    ReframePose pose;
    pose.pitch = float(120.0 * kDeg);
    reframe->setPose(pose);
    CHECK(std::abs(pitch->value() - 120.0) < 0.05 && edited.isEmpty());
    pose.pitch = float(200.0 * kDeg); // a key carried 20 degrees past the back
    reframe->setPose(pose);
    CHECK(std::abs(pitch->value() + 160.0) < 0.05 && edited.isEmpty());
    CHECK(pitch->wrapping() && pitch->minimum() == -180.0 && pitch->maximum() == 180.0);
    pitch->setValue(135.0);
    CHECK(edited.count() == 1);
    if (edited.count() == 1)
        CHECK(std::abs(edited.at(0).at(0).value<ReframePose>().pitch - 135.0 * kDeg) < 1e-6);
    reframe->setPose(ReframePose{});
}

// Playback moves the pose under the panel every frame: a slider held down
// and a half-typed field keep what the user is doing, the others follow, and
// the edit when it comes changes only its own field of the latest pose.
void testReframeWhilePlaying(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    auto *fisheye = find<QSlider>(reframe, "reframeFisheye");
    auto *fov = find<QDoubleSpinBox>(reframe, "reframeFov");
    if (!fisheye || !fov)
        return;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    reframe->setPose(ReframePose{});
    QSignalSpy edited(reframe, &ReframePanel::poseEdited);

    fisheye->setSliderDown(true);
    fisheye->setSliderPosition(60);
    ReframePose playing;
    playing.yaw = 0.5f;
    playing.fisheye = 0.2f;
    reframe->setPose(playing);
    CHECK(fisheye->sliderPosition() == 60 && edited.isEmpty());
    fisheye->setSliderDown(false);
    CHECK(edited.count() == 1);
    if (edited.count() == 1) {
        const ReframePose p = edited.at(0).at(0).value<ReframePose>();
        CHECK(p.fisheye == 0.6f && p.yaw == 0.5f);
    }
    reframe->setPose(playing); // a frame later
    CHECK(fisheye->value() == 20);

    bar.activateWindow();
    fov->setFocus();
    QApplication::processEvents();
    if (fov->hasFocus()) {
        fov->selectAll();
        QTest::keyClicks(fov, QStringLiteral("80"));
        playing.yaw = 0.7f;
        reframe->setPose(playing);
        CHECK(fov->cleanText() == QStringLiteral("80"));
        QTest::keyClick(fov, Qt::Key_Return);
        CHECK(edited.count() == 2);
        if (edited.count() == 2) {
            const ReframePose p = edited.at(1).at(0).value<ReframePose>();
            CHECK(std::abs(p.fov - 80.0 * std::numbers::pi / 180.0) < 1e-6 && p.yaw == 0.7f);
        }
        // Focused but not typing: it follows the pose again.
        playing.fov = ReframePose{}.fov;
        reframe->setPose(playing);
        CHECK(std::abs(fov->value() * std::numbers::pi / 180.0 - playing.fov) < 1e-3);
        fov->clearFocus();
    } else {
        std::fprintf(stderr, "note: no keyboard focus here, typing check skipped\n");
    }
    reframe->setPose(ReframePose{});
}

// The View buttons: each sets the whole view shape in one edit and keeps the
// yaw; the values fit the field of view's range (none clamped); the buttons
// are greyed out while tracking runs and hidden for a flat clip.
void testReframeViewPresets(SettingsSidebar &bar)
{
    ReframePanel *reframe = bar.reframe();
    auto *normal = find<QToolButton>(reframe, "reframePresetNormal");
    auto *natural = find<QToolButton>(reframe, "reframePresetNatural");
    auto *planet = find<QToolButton>(reframe, "reframePresetTinyPlanet");
    auto *globe = find<QToolButton>(reframe, "reframePresetGlobe");
    auto *tunnel = find<QToolButton>(reframe, "reframePresetTunnel");
    auto *crystal = find<QToolButton>(reframe, "reframePresetCrystalBall");
    auto *fish = find<QToolButton>(reframe, "reframePresetFisheye");
    auto *mirror = find<QToolButton>(reframe, "reframePresetMirrorBall");
    auto *fov = find<QDoubleSpinBox>(reframe, "reframeFov");
    if (!normal || !natural || !planet || !globe || !tunnel || !crystal || !fish || !mirror || !fov)
        return;
    bar.setCurrentIndex(SettingsSidebar::VideoTab);
    reframe->setExpanded(true);
    reframe->setClip(false);
    QSignalSpy edited(reframe, &ReframePanel::poseEdited);
    ReframePose start;
    start.yaw = 0.5f;
    start.roll = 0.2f;
    start.fov = 1.0;
    start.distortion = 0.3f;
    start.panini = 0.4f;
    start.fisheye = 0.6f;
    struct Want {
        QToolButton *button;
        double pitchDeg, fovDeg;
        float distortion, natural, fisheye;
    };
    const Want wants[] = {{normal, 0.0, ReframePose{}.fov * 180.0 / std::numbers::pi,
                           view::kAutoDistortion, 0.0f, 0.0f},
                          {natural, 0.0, 170.0, 1.0f, 1.0f, 0.0f},
                          {fish, 0.0, 180.0, 1.0f, 0.0f, 1.0f},
                          {mirror, 0.0, 270.0, 1.0f, 0.0f, 2.0f},
                          {planet, -89.0, 300.0, 1.0f, 0.0f, 0.0f},
                          {globe, -89.0, 200.0, 1.7f, 0.0f, 0.0f},
                          {tunnel, 89.0, 300.0, 1.0f, 0.0f, 0.0f},
                          {crystal, 89.0, 200.0, 1.7f, 0.0f, 0.0f}};
    for (const Want &w : wants) {
        reframe->setPose(start);
        edited.clear();
        CHECK(!w.button->accessibleName().isEmpty() &&
              w.button->toolTip().startsWith(w.button->accessibleName()));
        w.button->click();
        CHECK(edited.count() == 1);
        if (edited.count() != 1)
            continue;
        const ReframePose p = edited.at(0).at(0).value<ReframePose>();
        CHECK(p.yaw == start.yaw && p.roll == 0.0f);
        CHECK(std::abs(p.pitch * 180.0 / std::numbers::pi - w.pitchDeg) < 1e-4);
        CHECK(std::abs(p.fov * 180.0 / std::numbers::pi - w.fovDeg) < 1e-4);
        CHECK(p.distortion == w.distortion && p.panini == w.natural && p.fisheye == w.fisheye);
        CHECK(p.fov <= view::maxFov(p) && p.fov >= view::kMinFov);
        CHECK(std::abs(fov->value() - w.fovDeg) < 0.05);
    }
    reframe->setTrackRunning(true);
    CHECK(!planet->isEnabled());
    reframe->setTrackRunning(false);
    CHECK(planet->isEnabled());
    reframe->setClip(true);
    CHECK(!planet->isVisibleTo(reframe));
    reframe->setClip(false);
    CHECK(planet->isVisibleTo(reframe));
    reframe->setPose(ReframePose{});
}

// The Transition tab: the selected transition's length, why it plays
// shorter, and removing it; greyed out with none selected.
void testTransitionTab(SettingsSidebar &bar)
{
    bar.setCurrentIndex(SettingsSidebar::TransitionTab);
    QApplication::processEvents();
    TransitionPanel *panel = bar.transition();
    auto *duration = find<QDoubleSpinBox>(&bar, "transitionDuration");
    auto *note = find<QLabel>(&bar, "transitionNote");
    auto *remove = find<QPushButton>(&bar, "transitionRemove");
    auto *cut = find<QLabel>(&bar, "transitionCut");
    if (!duration || !note || !remove || !cut)
        return;
    CHECK(!duration->isEnabled() && !remove->isEnabled() && note->isHidden());

    QSignalSpy edited(panel, &TransitionPanel::durationEdited);
    QSignalSpy removed(panel, &TransitionPanel::removeRequested);
    Transition t;
    t.durationMs = 1500;
    panel->setTransition(t, QStringLiteral("“a” and “b”"), QString());
    CHECK(duration->isEnabled() && remove->isEnabled() && note->isHidden());
    CHECK(duration->value() == 1.5 && cut->text().contains(QStringLiteral("“b”")));
    CHECK(edited.isEmpty()); // showing it isn't an edit
    panel->setTransition(t, QString(), QStringLiteral("Plays 0.6 s: …"));
    CHECK(note->isVisibleTo(panel) && note->text().startsWith(QStringLiteral("Plays")));

    duration->setValue(2.0);
    CHECK(edited.size() == 1 && edited.first().first().toLongLong() == 2000);
    QTest::mouseClick(remove, Qt::LeftButton);
    CHECK(removed.size() == 1);
    // The type: shown, and picked.
    auto *type = find<QComboBox>(&bar, "transitionType");
    QSignalSpy typed(panel, &TransitionPanel::typeEdited);
    t.type = Transition::Type::DipToBlack;
    panel->setTransition(t, QString(), QString());
    CHECK(type && type->isEnabled() && type->currentText() == QStringLiteral("Dip to black"));
    CHECK(typed.isEmpty());
    if (type) {
        type->setCurrentIndex(type->findData(int(Transition::Type::Crossfade)));
        emit type->activated(type->currentIndex()); // as a pick from the list
    }
    CHECK(typed.size() == 1 &&
          typed.first().first().value<Transition::Type>() == Transition::Type::Crossfade);
    panel->setNoTransition(QString());
    CHECK(!duration->isEnabled() && !remove->isEnabled() && note->isHidden());
    CHECK(type && !type->isEnabled());
}

// The Colour section's LUT: the picker lists None, the LUTs it's given and
// Load LUT...; picking one edits the grade, Load LUT... asks for a file and
// keeps the clip's; Strength only with a LUT; Reset drops it.
void testColourLut(SettingsSidebar &bar)
{
    ColourPanel *colour = bar.colour();
    auto *lut = find<QComboBox>(colour, "colourLut");
    auto *strength = find<QSlider>(colour, "colourLutStrength");
    auto *problem = find<QLabel>(colour, "colourLutProblem");
    if (!lut || !strength || !problem)
        return;
    colour->setLuts({"/p/luts/X5 Log.cube", "/p/luts/Teal.cube"});
    colour->setState(ColorGrade{});
    CHECK(lut->count() == 5); // None, two, separator, Load LUT...
    CHECK(lut->currentIndex() == 0 && !strength->isEnabled());
    CHECK(lut->itemText(1) == "X5 Log");

    QSignalSpy edited(colour, &ColourPanel::gradeEdited);
    QSignalSpy load(colour, &ColourPanel::loadLutRequested);
    lut->setCurrentIndex(1);
    emit lut->activated(1);
    CHECK(!edited.isEmpty());
    CHECK(edited.last().at(0).value<ColorGrade>().lut == "/p/luts/X5 Log.cube");
    CHECK(strength->isEnabled());

    // A clip's LUT not in the list is shown anyway; Load LUT... keeps it.
    ColorGrade g;
    g.lut = "/elsewhere/Film.cube";
    g.lutStrength = 60.0f;
    colour->setState(g);
    CHECK(lut->currentText() == "Film" && strength->value() == 60);
    edited.clear();
    lut->setCurrentIndex(lut->count() - 1);
    emit lut->activated(lut->count() - 1);
    CHECK(load.size() == 1 && edited.isEmpty());
    CHECK(lut->currentData().toString() == "/elsewhere/Film.cube");

    colour->setLutProblem("Film.cube isn't applied: the file is missing.");
    CHECK(!problem->isHidden());
    colour->setLutProblem({});
    CHECK(problem->isHidden());

    // A log clip without a LUT: a red frame on the picker, and why.
    auto *wanted = find<QLabel>(colour, "colourLutWanted");
    CHECK(wanted && wanted->isHidden() && !lut->property("attention").toBool());
    colour->setLutWanted("This clip was filmed in I-Log, a log profile.");
    CHECK(wanted && !wanted->isHidden() && lut->property("attention").toBool());
    colour->setLutWanted({});
    CHECK(wanted && wanted->isHidden() && !lut->property("attention").toBool());

    auto *reset = find<QPushButton>(colour, "colourReset");
    CHECK(reset && reset->isEnabled());
    edited.clear();
    if (reset)
        reset->click();
    CHECK(!edited.isEmpty() && edited.last().at(0).value<ColorGrade>().lut.isEmpty());
    colour->setState(ColorGrade{});
}

// Media information: the colour profile the trailer names, I-Log by its
// own name, an HDR mode with the format its stream is tagged with.
void testMediaInfoProfile(SettingsSidebar &bar)
{
    MediaInfoPanel *panel = bar.mediaInfo();
    auto shows = [panel](const QString &text) {
        for (const QLabel *l : panel->findChildren<QLabel *>())
            if (l->text() == text)
                return true;
        return false;
    };
    camera::MediaInfo m;
    m.path = "/c/VID_20261018_185907_00_006.insv";
    camera::MediaVideoStream v;
    v.width = v.height = 2880;
    v.fps = 29.97;
    m.video = {v, v};
    m.cameraModel = "Insta360 X5";
    m.colorProfile = "I_Log";
    m.logProfile = "I-Log";
    panel->setInfo(m);
    CHECK(shows("Colour profile") && shows("I-Log"));
    m.colorProfile = "standard";
    m.logProfile.clear();
    panel->setInfo(m);
    CHECK(shows("Colour profile") && shows("Standard"));
    m.colorProfile = "Dolby_Vision"; // HDR: the camera's name, the stream's format
    m.hdrFormat = "HLG";
    m.video[0].colorSpace = m.video[1].colorSpace = "bt2020nc";
    panel->setInfo(m);
    CHECK(shows("Dolby Vision (HLG)") && shows("BT.2020, HLG, limited range"));
    m.colorProfile.clear(); // an HDR file without a camera's name for it
    panel->setInfo(m);
    CHECK(shows("Colour profile") && shows("HLG"));
    m.hdrFormat.clear();
    m.video[0].colorSpace = m.video[1].colorSpace = "";

    // Recorded: by the camera's clock, not the container's (UTC) time; a
    // camera's file that doesn't say has no row.
    const QLocale locale;
    m.creationTime = "2026-10-18T16:59:07.000000Z";
    m.recordedLocal = "2026-10-18T18:59:07";
    panel->setInfo(m);
    CHECK(shows("Recorded") &&
          shows(locale.toString(QDateTime(QDate(2026, 10, 18), QTime(18, 59, 7)),
                                QLocale::ShortFormat)));
    m.recordedLocal.clear();
    panel->setInfo(m);
    CHECK(!shows("Recorded"));

    m.cameraModel.clear();
    panel->setInfo(m); // a phone video: nothing to say, the container's time
    CHECK(!shows("Colour profile"));
    CHECK(shows(locale.toString(
        QDateTime(QDate(2026, 10, 18), QTime(16, 59, 7), QTimeZone::UTC).toLocalTime(),
        QLocale::ShortFormat)));
    panel->setNoClip();
}

// Media information on a split recording: the files with their spans,
// one that's gone or never found, the first file and a next one guessed.
void testMediaInfoParts(SettingsSidebar &bar)
{
    MediaInfoPanel *panel = bar.mediaInfo();
    auto shows = [panel](const QString &text) {
        for (const QLabel *l : panel->findChildren<QLabel *>())
            if (l->text() == text)
                return true;
        return false;
    };
    camera::MediaInfo m;
    m.path = "/c/VID_20250927_144221_00_019.insv";
    panel->setInfo(m);
    CHECK(!shows("Recording")); // one file

    // As the disk has it: two files, the second 1 s after the first ends.
    m.parts = {{m.path, 0, 1799798}, {"/c/VID_20250927_144221_00_021.insv", 1800798, 445512}};
    panel->setInfo(m);
    CHECK(shows("Recording") && shows("Files") && shows("Length") && shows("37:26.310"));
    CHECK(shows("VID_20250927_144221_00_019.insv\n0:00.000 – 29:59.798"));
    CHECK(shows("⚠ A file that isn't here\n29:59.798 – 30:00.798"));

    // As the project knows it: the second file gone since it was added.
    const QList<RecordingPart> known = {
        {QString::fromStdString(m.path), 0, 1799798, false},
        {"/c/VID_20250927_144221_00_020.insv", 1799798, 445512, true}};
    m.mayContinueIn = "VID_20250927_144221_00_020.insv"; // the probe's guess: it's known
    panel->setInfo(m, false, known);
    CHECK(shows("VID_20250927_144221_00_020.insv\n⚠ 29:59.798 – 37:25.310, not here"));
    CHECK(!shows("May go on in") && !shows("⚠ A file that isn't here\n29:59.798 – 30:00.798"));

    // Opened from a later file without the first; and one that may go on.
    m.parts.clear();
    m.missingFirst = "VID_20250927_144221_00_019.insv";
    m.mayContinueIn = "VID_20250927_144221_00_021.insv";
    panel->setInfo(m);
    CHECK(shows("Starts in") && shows("VID_20250927_144221_00_019.insv\n⚠ Not here"));
    CHECK(shows("May go on in") && shows("VID_20250927_144221_00_021.insv\nNot here"));
    CHECK(!shows("Files") && !shows("Length"));
    // Re-written by Insta360 software with cuts: said, not hidden.
    CHECK(!shows("Re-written"));
    m.unevenTimeMap = true;
    panel->setInfo(m);
    CHECK(shows("Re-written") && shows("⚠ With cuts or a speed change"));
    // A camera with no measured values of its own: said under the model.
    m.cameraModel = "Insta360 X4";
    panel->setInfo(m);
    CHECK(shows("Insta360 X4") && !shows("Insta360 X4\n⚠ Untested"));
    m.untestedModel = true;
    panel->setInfo(m);
    CHECK(shows("Insta360 X4\n⚠ Untested"));
    // A measured camera filmed in a mode it wasn't measured in: said under
    // the mode, not the model.
    camera::MediaVideoStream v;
    v.width = v.height = 3200;
    m.video = {v, v};
    m.untestedModel = false;
    m.untestedMode = "3200 px a lens";
    panel->setInfo(m);
    CHECK(shows("3200 px a lens\n⚠ Untested") && shows("2 × 3200×3200 fisheye") &&
          !shows("Insta360 X4\n⚠ Untested"));
    panel->setNoClip();
}

// Media information on a clip the camera stitched into a cubemap (a GoPro
// MAX's): two strips of three faces, not two fisheyes, and the sphere four
// faces around, not twice a stream's width.
void testMediaInfoCubemap(SettingsSidebar &bar)
{
    MediaInfoPanel *panel = bar.mediaInfo();
    auto shows = [panel](const QString &text) {
        for (const QLabel *l : panel->findChildren<QLabel *>())
            if (l->text() == text)
                return true;
        return false;
    };
    camera::MediaInfo m;
    m.path = "/c/GS012267.360";
    m.durationMs = 64000;
    camera::MediaVideoStream v;
    v.width = 4096;
    v.height = 1344;
    v.fps = 25;
    v.codec = "hevc";
    m.video = {v, v};
    m.cameraModel = "GoPro Max";
    m.cameraClip = true;
    m.captureMode = "5.6K";
    m.cubeFace = 1344;
    panel->setInfo(m);
    CHECK(shows("5.6K 360°") && shows("2 × 4096×1344, three faces each") && shows("5376×2688"));
    CHECK(!shows("2 × 4096×1344 fisheye") && !shows("8192×4096"));
    // In a mode nobody measured: said under the mode, and still strips.
    m.captureMode.clear();
    m.untestedMode = "4096×1344 px a strip";
    panel->setInfo(m);
    CHECK(shows("4096×1344 px a strip\n⚠ Untested") && shows("2 × 4096×1344, three faces each"));
    CHECK(!shows("2 × 4096×1344 fisheye"));
    panel->setNoClip();
}

// Media information on an Interval series of photos: summed up, not a row
// per photo; the series' mode, lenses, rate and the time between photos;
// photos gone since it was added counted; its first photo not there.
void testMediaInfoPhotoSeries(SettingsSidebar &bar)
{
    MediaInfoPanel *panel = bar.mediaInfo();
    auto shows = [panel](const QString &text) {
        for (const QLabel *l : panel->findChildren<QLabel *>())
            if (l->text() == text)
                return true;
        return false;
    };
    camera::MediaInfo m;
    m.path = "/c/IMG_20260815_081108_00_003.insp";
    m.durationMs = 100;
    camera::MediaVideoStream v;
    v.width = 11904;
    v.height = 5952;
    v.fps = 30;
    v.codec = "mjpeg";
    v.frameCount = 1;
    m.video = {v};
    m.cameraModel = "Insta360 X5";
    m.cameraClip = true;
    m.photoCount = 3;
    m.timelapseIntervalSec = 10.37;
    m.parts = {{m.path, 0, 33},
               {"/c/IMG_20260815_081118_00_004.insp", 33, 33},
               {"/c/IMG_20260815_081129_00_005.insp", 66, 34}};
    panel->setInfo(m);
    CHECK(shows("Photos") && shows("3 photos\nIMG_20260815_081108_00_003.insp – "
                                   "IMG_20260815_081129_00_005.insp"));
    CHECK(!shows("Recording") && !shows("Files") && !shows("Frames"));
    CHECK(shows("Interval photos") && shows("2 × 5952×5952 fisheye") && shows("11904×5952"));
    CHECK(shows("30 fps") && shows("A photo every 10.4 s") && shows("JPEG"));
    CHECK(shows("Not recorded"));
    m.orientationPerFrame = true; // its gravity, no heading
    m.heading = false;
    panel->setInfo(m);
    CHECK(shows("Level per photo"));
    // As the project knows it: one photo gone.
    const QList<RecordingPart> known = {{QString::fromStdString(m.path), 0, 33, false},
                                        {"/c/IMG_20260815_081118_00_004.insp", 33, 33, true},
                                        {"/c/IMG_20260815_081129_00_005.insp", 66, 34, false}};
    panel->setInfo(m, false, known);
    CHECK(shows("3 photos\nIMG_20260815_081108_00_003.insp – "
                "IMG_20260815_081129_00_005.insp\n⚠ 1 not here"));
    // Added from a later photo, the first not in the folder.
    m.missingFirst = "IMG_20260815_081045_00_001.insp";
    panel->setInfo(m);
    CHECK(shows("Starts in") && shows("IMG_20260815_081045_00_001.insp\n⚠ Not here"));
    panel->setNoClip();
}

// A clip without a heading (a series of photos): Direction lock and
// Custom's Lock direction greyed out, with the reason; offered again for
// the next clip.
void testStabilizationNoHeading(SettingsSidebar &bar)
{
    StabilizationPanel *panel = bar.stabilization();
    auto *mode = panel->findChild<QComboBox *>(QStringLiteral("stabilizationMode"));
    auto *lock = panel->findChild<QCheckBox *>(QStringLiteral("stabilizationCustomLockDirection"));
    CHECK(mode && lock);
    if (!mode || !lock)
        return;
    auto *model = qobject_cast<QStandardItemModel *>(mode->model());
    const int dir = mode->findData(int(StabilizationPanel::Mode::DirectionLock));
    const QString ownTip = lock->toolTip();
    QSignalSpy changed(panel, &StabilizationPanel::modeChanged);
    panel->setNoHeading(QStringLiteral("no heading"));
    CHECK(model && !model->item(dir)->isEnabled() && model->item(dir)->toolTip() == "no heading");
    CHECK(!lock->isEnabled() && lock->toolTip() == "no heading");
    panel->setNoHeading(QString());
    CHECK(model && model->item(dir)->isEnabled() && model->item(dir)->toolTip().isEmpty());
    CHECK(lock->isEnabled() && lock->toolTip() == ownTip);
    CHECK(changed.isEmpty());
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // The Audio tab's sections read their open / closed state from QSettings:
    // not the user's.
    QTemporaryDir config;
    appSettingsFolder(config.path());
    QApplication app(argc, argv);
    theme::apply(app, theme::themes().first());
    qRegisterMetaType<stitch::PreviewStitchConfig>();

    SettingsSidebar bar;
    bar.resize(bar.sizeHint().width(), 900);
    bar.show();
    QApplication::processEvents();

    testLayout(bar);
    testSectionInfo(bar);
    testSections(bar);
    testScopes(bar);
    testAudioSections(bar);
    testVoiceModeUnavailable(bar);
    testTabKeys(bar);
    testShowFor(bar);
    testStitchingPanel(bar);
    testOverlayLayer(bar);
    testEasing(bar);
    testTitleTab(bar);
    testTrackStatus(bar);
    testReframeNatural(bar);
    testReframeViewPresets(bar);
    testReframeFisheye(bar);
    testReframePitch(bar);
    testReframeWhilePlaying(bar);
    testTransitionTab(bar);
    testColourLut(bar);
    testMediaInfoProfile(bar);
    testMediaInfoParts(bar);
    testMediaInfoPhotoSeries(bar);
    testMediaInfoCubemap(bar);
    testStabilizationNoHeading(bar);
    testProjectSettingsDialog();

    if (const QByteArray shot = qgetenv("ORBIS_SETTINGS_SHOT"); !shot.isEmpty()) {
        bar.setOpen(true);
        bar.setCurrentIndex(0);
        bar.stitching()->setExpanded(true);
        QApplication::processEvents();
        bar.grab().save(QString::fromLocal8Bit(shot));
    }

    if (g_failures == 0)
        std::printf("settings_sidebar_test: all checks passed\n");
    else
        std::printf("settings_sidebar_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
