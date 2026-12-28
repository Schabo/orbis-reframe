#include "AudioPanel.h"
#include "../AppSettings.h"

#include "../../core/AudioLimits.h"
#include "../Theme.h"

#include <orbis-core/audio/NoiseFilter.h> // orbiscore::voiceModesReady

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>

QString noiseModeName(orbiscore::NoiseMode mode)
{
    switch (mode) {
    case orbiscore::NoiseMode::Off:
        return AudioClipSection::tr("Off");
    case orbiscore::NoiseMode::Wind:
        return AudioClipSection::tr("Wind reduction");
    case orbiscore::NoiseMode::MotorcycleWind:
        return AudioClipSection::tr("MC: Wind reduction");
    case orbiscore::NoiseMode::Hiss:
        return AudioClipSection::tr("Hiss / hum");
    case orbiscore::NoiseMode::Voice:
        return AudioClipSection::tr("Voice only");
    case orbiscore::NoiseMode::VoiceAmbience:
        return AudioClipSection::tr("Voice + ambience");
    }
    return {};
}

namespace {

// An entry setNoise added for a mode this build doesn't list.
constexpr int kUnavailableRole = Qt::UserRole + 1;

// Debian's ONNX Runtime package for the version built against (CMakeLists.txt).
#ifdef ORBISCORE_ORT_PACKAGE
const char *const kOrtPackage = ORBISCORE_ORT_PACKAGE;
#else
const char *const kOrtPackage = "libonnxruntime";
#endif

// A dB slider with its value label, in one row widget.
QWidget *gainRow(QWidget *parent, double minDb, double maxDb, const QString &tip, QSlider **slider,
                 QLabel **value)
{
    auto *row = new QWidget(parent);
    auto *gl = new QHBoxLayout(row);
    gl->setContentsMargins(0, 0, 0, 0);
    *slider = new QSlider(Qt::Horizontal, row);
    (*slider)->setRange(int(minDb), int(maxDb));
    (*slider)->setSingleStep(1);
    (*slider)->setPageStep(3);
    (*slider)->setTickPosition(QSlider::TicksBelow);
    (*slider)->setTickInterval(6);
    (*slider)->setToolTip(tip);
    *value = new QLabel(row);
    (*value)->setMinimumWidth(row->fontMetrics().horizontalAdvance(QStringLiteral("-24 dB")));
    gl->addWidget(*slider, 1);
    gl->addWidget(*value);
    return row;
}

QDoubleSpinBox *secondsBox(QWidget *parent, int decimals, double step)
{
    auto *b = new QDoubleSpinBox(parent);
    b->setDecimals(decimals);
    b->setSingleStep(step);
    b->setSuffix(QStringLiteral(" s"));
    b->setKeyboardTracking(false); // commit on Enter / focus-out / arrows, not per keystroke
    return b;
}

} // namespace

AudioClipSection::AudioClipSection(QWidget *parent)
    : SettingsPanel(tr("Audio"), parent)
{
    m_clipName = new QLabel(this);
    m_clipName->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // A long file name mustn't widen the sidebar: it may be cut short (the
    // tooltip has it whole).
    m_clipName->setMinimumWidth(1);
    form()->addRow(tr("Clip"), m_clipName);

    // Noise reduction.
    m_noiseMode = new QComboBox(this);
    for (const auto mode : {orbiscore::NoiseMode::Off, orbiscore::NoiseMode::Wind,
                            orbiscore::NoiseMode::MotorcycleWind, orbiscore::NoiseMode::Hiss})
        m_noiseMode->addItem(noiseModeName(mode), int(mode));
#ifdef ORBISCORE_HAVE_VOICE
    // Listed even when ONNX Runtime or the model is missing: picking one then
    // says why it can't run (below) instead of the modes just not being there.
    for (const auto mode : {orbiscore::NoiseMode::Voice, orbiscore::NoiseMode::VoiceAmbience})
        m_noiseMode->addItem(noiseModeName(mode), int(mode));
#endif
    m_noiseMode->setToolTip(
        tr("Noise reduction for this clip, in playback and export.\n"
           "Wind reduction: takes out the wind's low rumble and turns down gusts. Keeps voices "
           "and steady sounds, but the lowest bass goes too.\n"
           "MC: Wind reduction: for motorcycles. Keeps the engine's sound and turns down the "
           "rumble around it, wind most of all. Works best on a mic that's sheltered from the "
           "wind.\n"
           "Hiss / hum: for quiet scenes. Turns down steady background noise and mains hum. "
           "Not for riding: a steady engine counts as background too.\n"
           "Voice only: keeps speech and removes everything else.\n"
           "Voice + ambience: keeps speech and turns everything else down evenly.\n"
           "The voice modes make jumping to another point take a moment longer."));
    form()->addRow(tr("Noise"), m_noiseMode);
    // A clip's voice mode that can't run here (no ONNX Runtime, no model):
    // kept, and said, since its sound plays and exports unfiltered.
    m_noiseWarning = new QLabel(this);
    m_noiseWarning->setWordWrap(true);
    m_noiseWarning->setTextFormat(Qt::RichText);
    form()->addRow(QString(), m_noiseWarning);
    form()->setRowVisible(m_noiseWarning, false);
    auto *strengthRow = new QWidget(this);
    auto *sl = new QHBoxLayout(strengthRow);
    sl->setContentsMargins(0, 0, 0, 0);
    m_noiseStrength = new QSlider(Qt::Horizontal, strengthRow);
    m_noiseStrength->setRange(0, 100);
    m_noiseStrength->setSingleStep(5);
    m_noiseStrength->setPageStep(10);
    m_noiseStrength->setTickPosition(QSlider::TicksBelow);
    m_noiseStrength->setTickInterval(10);
    m_noiseStrength->setToolTip(tr("How much of the noise to take out. Choosing a mode sets "
                                   "its usual value: 70 % for the wind modes, 50 % for \"Hiss "
                                   "/ hum\" and \"Voice + ambience\", 100 % for \"Voice only\"."));
    m_noiseStrengthValue = new QLabel(strengthRow);
    m_noiseStrengthValue->setMinimumWidth(
        strengthRow->fontMetrics().horizontalAdvance(QStringLiteral("100 %")));
    sl->addWidget(m_noiseStrength, 1);
    sl->addWidget(m_noiseStrengthValue);
    form()->addRow(tr("Strength"), strengthRow);

    // Level: the track's (it holds the clip), then the clip's own.
    auto separator = [this] {
        auto *line = new QFrame(this);
        line->setFrameShape(QFrame::HLine);
        line->setFrameShadow(QFrame::Sunken);
        form()->addRow(line);
    };
    separator();
    form()->addRow(tr("Track level"),
                   gainRow(this, audiolimits::kMinGainDb, audiolimits::kMaxGainDb,
                           tr("The whole track's level, on top of each clip's own."), &m_trackGain,
                           &m_trackGainValue));
    m_trackMute = new QCheckBox(tr("Mute track"), this);
    form()->addRow(QString(), m_trackMute);
    form()->addRow(tr("Level"), gainRow(this, audiolimits::kMinGainDb, audiolimits::kMaxGainDb,
                                        tr("This clip's audio level. 0 dB = unchanged."), &m_gain,
                                        &m_gainValue));
    m_mute = new QCheckBox(tr("Mute"), this);
    form()->addRow(QString(), m_mute);

    // Fades, and where the clip starts.
    separator();
    m_fadeIn = secondsBox(this, 1, 0.5);
    m_fadeIn->setToolTip(tr("Fade in from silence over this long at the clip's start."));
    form()->addRow(tr("Fade in"), m_fadeIn);
    m_fadeOut = secondsBox(this, 1, 0.5);
    m_fadeOut->setToolTip(tr("Fade out to silence over this long at the clip's end."));
    form()->addRow(tr("Fade out"), m_fadeOut);
    m_start = secondsBox(this, 3, 0.01);
    m_start->setRange(0.0, 24 * 3600.0);
    form()->addRow(tr("Start"), m_start);

    connect(m_gain, &QSlider::valueChanged, this, [this](int v) {
        m_gainValue->setText(tr("%1 dB").arg(v));
        emitIfEdited();
    });
    connect(m_mute, &QCheckBox::toggled, this, [this](bool) { emitIfEdited(); });
    connect(m_noiseMode, &QComboBox::currentIndexChanged, this, [this](int index) {
        const auto mode = static_cast<orbiscore::NoiseMode>(m_noiseMode->currentData().toInt());
        if (!m_updating &&
            (mode == orbiscore::NoiseMode::Voice || mode == orbiscore::NoiseMode::VoiceAmbience)) {
            // Loads ONNX Runtime and the model if needed (~0.5 s, once).
            QApplication::setOverrideCursor(Qt::WaitCursor);
            std::string why;
            const bool ready = orbiscore::voiceModesReady(&why);
            QApplication::restoreOverrideCursor();
            if (!ready) {
                {
                    const QSignalBlocker block(m_noiseMode);
                    m_noiseMode->setCurrentIndex(m_lastNoiseIndex);
                }
#ifdef _WIN32
                // The Windows download carries ONNX Runtime itself.
                QMessageBox::warning(
                    this, tr("Noise reduction"),
                    tr("The voice modes can't run on this computer: %1\n\nThey need ONNX Runtime "
                       "and the DeepFilterNet model, which both come with orbis-reframe "
                       "(unpack the download again if they're missing).")
                        .arg(QString::fromStdString(why)));
#else
                QMessageBox::warning(
                    this, tr("Noise reduction"),
                    tr("The voice modes can't run on this computer: %1\n\nThey need ONNX Runtime "
                       "(on Debian: sudo apt install %2) and the DeepFilterNet "
                       "model that comes with orbis-reframe (reinstall orbis-reframe if it's "
                       "missing).")
                        .arg(QString::fromStdString(why), QString::fromLatin1(kOrtPackage)));
#endif
                return;
            }
        }
        m_lastNoiseIndex = index;
        showNoiseWarning();
        m_noiseStrength->parentWidget()->setEnabled(mode != orbiscore::NoiseMode::Off);
        if (!m_updating && mode != orbiscore::NoiseMode::Off) {
            // A newly picked mode starts at its own default strength.
            const QSignalBlocker block(m_noiseStrength);
            const int pct =
                int(std::lround(orbiscore::NoiseReduction::defaultStrength(mode) * 100.0f));
            m_noiseStrength->setValue(pct);
            m_noiseStrengthValue->setText(tr("%1 %").arg(pct));
        }
        emitNoiseIfEdited();
    });
    connect(m_noiseStrength, &QSlider::valueChanged, this, [this](int v) {
        m_noiseStrengthValue->setText(tr("%1 %").arg(v));
        emitNoiseIfEdited();
    });
    connect(m_fadeIn, &QDoubleSpinBox::valueChanged, this, [this](double) { emitIfEdited(); });
    connect(m_fadeOut, &QDoubleSpinBox::valueChanged, this, [this](double) { emitIfEdited(); });
    connect(m_start, &QDoubleSpinBox::valueChanged, this, [this](double) { emitIfEdited(); });
    connect(m_trackGain, &QSlider::valueChanged, this, [this](int v) {
        m_trackGainValue->setText(tr("%1 dB").arg(v));
        emitTrackIfEdited();
    });
    connect(m_trackMute, &QCheckBox::toggled, this, [this](bool) { emitTrackIfEdited(); });
}

void AudioClipSection::setState(const AudioClipState &s)
{
    m_updating = true;
    m_state = s;
    setTitle(s.trackName);
    m_clipName->setText(s.label);
    m_clipName->setToolTip(s.label);
    setNoise(s.noise);
    const int tv = std::clamp(int(std::lround(s.trackGainDb)), int(audiolimits::kMinGainDb),
                              int(audiolimits::kMaxGainDb));
    m_trackGain->setValue(tv);
    m_trackGainValue->setText(tr("%1 dB").arg(tv));
    m_trackMute->setChecked(s.trackMuted);
    const int v = std::clamp(int(std::lround(s.gainDb)), int(audiolimits::kMinGainDb),
                             int(audiolimits::kMaxGainDb));
    m_gain->setValue(v);
    m_gainValue->setText(tr("%1 dB").arg(v));
    m_mute->setChecked(s.muted);
    m_fadeIn->setRange(0.0, s.spanMs / 1000.0);
    m_fadeOut->setRange(0.0, s.spanMs / 1000.0);
    m_fadeIn->setValue(s.fadeInMs / 1000.0);
    m_fadeOut->setValue(s.fadeOutMs / 1000.0);
    m_start->setValue(s.startMs / 1000.0);
    m_start->setEnabled(!s.linked);
    m_start->setToolTip(
        s.linked ? tr("Linked to its video clip, so it moves with it and can't be moved on its "
                      "own. To re-sync it: right-click it, Unlink, move it, then Link again.")
                 : tr("Where the clip starts on the timeline. The arrows nudge it by 10 ms, "
                      "for example to line a separate mic up with the picture."));
    m_updating = false;
}

// Called with m_updating set: reflects `n`, doesn't emit.
void AudioClipSection::setNoise(const orbiscore::NoiseReduction &n)
{
    // A mode this build doesn't list (a voice mode, built without ONNX
    // Runtime) is kept, as an entry that can't be picked again: shown as Off,
    // a strength edit would save Off over it.
    for (int i = m_noiseMode->count() - 1; i >= 0; --i)
        if (m_noiseMode->itemData(i, kUnavailableRole).toBool())
            m_noiseMode->removeItem(i);
    if (m_noiseMode->findData(int(n.mode)) < 0) {
        m_noiseMode->addItem(tr("%1 (unavailable)").arg(noiseModeName(n.mode)), int(n.mode));
        const int i = m_noiseMode->count() - 1;
        m_noiseMode->setItemData(i, true, kUnavailableRole);
        if (auto *model = qobject_cast<QStandardItemModel *>(m_noiseMode->model()))
            model->item(i)->setEnabled(false);
    }
    m_noiseMode->setCurrentIndex(std::max(0, m_noiseMode->findData(int(n.mode))));
    m_lastNoiseIndex = m_noiseMode->currentIndex();
    showNoiseWarning();
    const int pct = int(std::lround(std::clamp(n.strength, 0.0f, 1.0f) * 100.0f));
    m_noiseStrength->setValue(pct);
    m_noiseStrengthValue->setText(tr("%1 %").arg(pct));
    m_noiseStrength->parentWidget()->setEnabled(n.mode != orbiscore::NoiseMode::Off);
}

void AudioClipSection::showNoiseWarning()
{
    const auto mode = static_cast<orbiscore::NoiseMode>(m_noiseMode->currentData().toInt());
    std::string why;
    const bool cantRun =
        (mode == orbiscore::NoiseMode::Voice || mode == orbiscore::NoiseMode::VoiceAmbience) &&
        !orbiscore::voiceModesReady(&why);
    if (cantRun)
        m_noiseWarning->setText(
            QStringLiteral("<span style='color:%1'>&#9888; %2</span>")
                .arg(theme::colors().warning.name(),
                     tr("“%1” can't run on this computer: %2. Playback and export keep the "
                        "background sound.")
                         .arg(noiseModeName(mode), QString::fromStdString(why))
                         .toHtmlEscaped()));
    form()->setRowVisible(m_noiseWarning, cantRun);
}

void AudioClipSection::emitNoiseIfEdited()
{
    if (m_updating)
        return;
    orbiscore::NoiseReduction n;
    n.mode = static_cast<orbiscore::NoiseMode>(m_noiseMode->currentData().toInt());
    n.strength = m_noiseStrength->value() / 100.0f;
    emit noiseEdited(m_state.clipId, n);
}

void AudioClipSection::emitIfEdited()
{
    if (m_updating)
        return;
    emit clipEdited(m_state.clipId, m_gain->value(), m_mute->isChecked(),
                    std::llround(m_fadeIn->value() * 1000.0),
                    std::llround(m_fadeOut->value() * 1000.0),
                    std::llround(m_start->value() * 1000.0));
}

void AudioClipSection::emitTrackIfEdited()
{
    if (!m_updating)
        emit trackLevelEdited(m_state.trackId, m_trackGain->value(), m_trackMute->isChecked());
}

// ---------------------------------------------------------------------------

namespace {

// A section's open / closed state, remembered per user like the sidebar's
// fixed sections (MainWindow) under the same key.
void rememberExpanded(SettingsPanel *section)
{
    const QString key = QStringLiteral("sidebars/sections/") + section->objectName();
    section->setExpanded(appSettings().value(key, true).toBool());
    QObject::connect(section, &SettingsPanel::expandedToggled, section,
                     [key](bool expanded) { appSettings().setValue(key, expanded); });
}

// With no clip, what to select; with a clip that has no sound (`scope` says
// which, "This clip"), that it has none.
class Placeholder : public SettingsPanel {
public:
    explicit Placeholder(const QString &scope = {})
        : SettingsPanel(QObject::tr("Audio"))
    {
        setObjectName(QStringLiteral("audioPanel"));
        if (scope.isEmpty()) {
            setHint(QObject::tr("Select an audio clip on the timeline, or a video or PiP clip "
                                "to see its sound."));
        } else {
            setScope(scope);
            setHint(QObject::tr("No sound: the clip's file records none, or its sound was "
                                "deleted from the timeline."));
        }
        setCollapsible(false);
    }
};

} // namespace

AudioPanel::AudioPanel(QObject *parent)
    : QObject(parent)
{
}

void AudioPanel::attach(QScrollArea *page)
{
    m_layout = qobject_cast<QVBoxLayout *>(page->widget()->layout());
    setNoClip();
}

void AudioPanel::clearSections()
{
    for (AudioClipSection *s : m_sections)
        s->deleteLater();
    m_sections.clear();
    if (m_placeholder) {
        m_placeholder->deleteLater();
        m_placeholder = nullptr;
    }
}

void AudioPanel::setNoClip() { showPlaceholder({}); }

void AudioPanel::showPlaceholder(const QString &scope)
{
    m_scope.clear();
    if (m_placeholder && m_sections.isEmpty() && m_placeholderScope == scope)
        return;
    clearSections();
    m_placeholder = new Placeholder(scope);
    m_placeholderScope = scope;
    m_placeholder->nameParts();
    m_placeholder->setProperty("settingsPart", "section");
    if (m_layout)
        m_layout->insertWidget(0, m_placeholder);
}

void AudioPanel::setClips(const QList<AudioClipState> &clips, const QString &scope)
{
    if (clips.isEmpty()) {
        showPlaceholder(scope);
        return;
    }
    m_scope = scope;
    bool same = clips.size() == m_sections.size();
    for (int i = 0; same && i < clips.size(); ++i)
        same = m_sections[i]->clipId() == clips[i].clipId;
    if (!same) {
        clearSections();
        for (int i = 0; i < clips.size(); ++i) {
            auto *s = new AudioClipSection;
            const QString kind = clips[i].kind;
            s->setObjectName(QStringLiteral("audio") + kind.left(1).toUpper() + kind.mid(1) +
                             QStringLiteral("Panel"));
            s->nameParts();
            s->setProperty("settingsPart", "section");
            rememberExpanded(s);
            connect(s, &AudioClipSection::clipEdited, this, &AudioPanel::audioClipEdited);
            connect(s, &AudioClipSection::noiseEdited, this, &AudioPanel::noiseEdited);
            connect(s, &AudioClipSection::trackLevelEdited, this, &AudioPanel::trackLevelEdited);
            if (m_layout)
                m_layout->insertWidget(i, s);
            m_sections.append(s);
        }
    }
    for (int i = 0; i < clips.size(); ++i) {
        m_sections[i]->setState(clips[i]);
        m_sections[i]->setScope(m_scope);
    }
}

QList<SettingsPanel *> AudioPanel::sections() const
{
    if (m_sections.isEmpty())
        return m_placeholder ? QList<SettingsPanel *>{m_placeholder} : QList<SettingsPanel *>{};
    return QList<SettingsPanel *>(m_sections.begin(), m_sections.end());
}

QString AudioPanel::scope() const { return m_scope; }
