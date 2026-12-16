#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>

class QWidget;

// The notice for clips from a camera orbis-reframe opens but hasn't been
// tested with (camera::ClipMetadata::untestedModel), or from a camera it
// has measured filmed in a mode it hasn't (untestedMode): they open on the
// values measured for them so far, or on the values of the camera's other
// modes, so a seam or horizon that's off is the missing measurements, not
// the app at its best -- and sample clips fix it. Shown when such a clip is
// added, once per camera or mode while the app runs, with "Don't show this
// again" (per camera or mode, stored in
// ~/.config/orbis-reframe/orbis-reframe.conf).

namespace untestedcamera {

// A camera, or one of its modes, that clips open untested from
// (stitch::ClipProbe::untested_model / untested_mode).
struct Untested {
    QString model; // as the file names it, "Insta360 X4"; empty: nothing untested
    QString mode;  // the mode ("3200 px a lens"); empty when the camera itself is untested
    // What the notice is told and hidden by: the model, or the model at the
    // mode -- so hiding one mode doesn't hide another, or the camera.
    QString key() const;
    bool operator==(const Untested &) const = default;
};

// Where the notice asks for sample clips: the format docs' list on main,
// which says what's wanted now, whatever version is running. The app makes
// no network request itself; the browser does.
QUrl sampleClipsUrl();

// Of `untested`, the ones to tell about, each once and in order: not in
// `hidden` (Don't show this again) and not in `told` (this run's), which
// this adds their keys to.
QList<Untested> toTell(const QList<Untested> &untested, const QStringList &hidden,
                       QSet<QString> &told);

// The notice's text, rich text with the sample-clips link, for `untested`
// (one or more).
QString noticeText(const QList<Untested> &untested);

// Tells the user about the ones of `untested` that toTell() picks, in one
// dialog over `parent`; nothing when none.
void tell(QWidget *parent, const QList<Untested> &untested);

} // namespace untestedcamera
