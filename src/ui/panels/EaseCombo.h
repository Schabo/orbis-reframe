#pragma once

#include "../../core/KeyTrack.h" // keytrack::Ease

#include <QComboBox>
#include <QCoreApplication>
#include <QSignalBlocker>

#include <optional>

// The Easing field the Reframe and Overlay panels share: how a keyframed value
// moves from the key at (or before) the playhead -- or from each selected
// key -- to the next one. Each item's data is its Ease; the first is what new
// keys get.
namespace easecombo {

inline QComboBox *make(QWidget *parent)
{
    auto *c = new QComboBox(parent);
    const auto add = [c](const char *name, keytrack::Ease e) {
        c->addItem(QCoreApplication::translate("EaseCombo", name), static_cast<int>(e));
    };
    add(QT_TRANSLATE_NOOP("EaseCombo", "Smooth"), keytrack::Ease::Smooth);
    add(QT_TRANSLATE_NOOP("EaseCombo", "Linear"), keytrack::Ease::Linear);
    add(QT_TRANSLATE_NOOP("EaseCombo", "Fast to slow"), keytrack::Ease::Out);
    add(QT_TRANSLATE_NOOP("EaseCombo", "Slow to fast"), keytrack::Ease::In);
    c->setPlaceholderText(QCoreApplication::translate("EaseCombo", "Mixed"));
    return c;
}

inline QString toolTip()
{
    return QCoreApplication::translate(
        "EaseCombo", "How it moves from the keyframe at the playhead (or the last one before it) "
                     "to the next: Smooth follows one curve through the keyframes without "
                     "stopping, Linear keeps an even pace, Fast to slow comes to rest at the "
                     "next keyframe, Slow to fast starts from rest. With several keyframes "
                     "selected, it sets all of them.");
}

inline keytrack::Ease ease(const QComboBox *c)
{
    return static_cast<keytrack::Ease>(c->currentData().toInt());
}

// Show the ease, or "Mixed" for selected keys that differ (no `e`); greyed
// out when there's no move to set (`available` false). Doesn't emit.
inline void show(QComboBox *c, bool available, std::optional<keytrack::Ease> e)
{
    const QSignalBlocker block(c);
    c->setCurrentIndex(!available ? 0 : e ? c->findData(static_cast<int>(*e)) : -1);
    c->setEnabled(available);
}

} // namespace easecombo
