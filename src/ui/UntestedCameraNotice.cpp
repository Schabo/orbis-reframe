#include "UntestedCameraNotice.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QLocale>
#include <QMessageBox>
#include <QSettings>

#include <algorithm>

namespace untestedcamera {

namespace {

QString tr(const char *text) { return QCoreApplication::translate("UntestedCameraNotice", text); }

QSettings settings()
{
    // Not the default QSettings(): that needs an organization name, which
    // would also move the cache folder (~/.cache/orbis-reframe).
    return QSettings(QStringLiteral("orbis-reframe"), QStringLiteral("orbis-reframe"));
}

const QString kHiddenKey = QStringLiteral("untestedCameras/hidden");

} // namespace

QUrl sampleClipsUrl()
{
    return QUrl(
        QStringLiteral("https://github.com/Schabo/orbis-reframe/blob/main/docs/formats/README.md"
                       "#sample-clips-wanted"));
}

QString Untested::key() const
{
    return mode.isEmpty() ? model : model + QStringLiteral(" at ") + mode;
}

QList<Untested> toTell(const QList<Untested> &untested, const QStringList &hidden,
                       QSet<QString> &told)
{
    QList<Untested> out;
    for (const Untested &u : untested) {
        const QString key = u.key();
        if (u.model.isEmpty() || hidden.contains(key) || told.contains(key))
            continue;
        told.insert(key);
        out << u;
    }
    return out;
}

QString noticeText(const QList<Untested> &untested)
{
    QStringList names;
    bool modes = false;
    for (const Untested &u : untested) {
        const QString model = QStringLiteral("<b>%1</b>").arg(u.model.toHtmlEscaped());
        if (u.mode.isEmpty()) {
            names << model;
        } else {
            names << tr("%1 at %2")
                         .arg(model, QStringLiteral("<b>%1</b>").arg(u.mode.toHtmlEscaped()));
            modes = true;
        }
    }
    const QString list = QLocale().createSeparatedList(names);
    const QString link = QStringLiteral("<a href=\"%1\">%2</a>")
                             .arg(sampleClipsUrl().toString(), tr("sample clips wanted"));
    const auto text = [&](const char *first, const char *second, const char *third) {
        return QStringLiteral("<p>%1</p><p>%2</p><p>%3</p>")
            .arg(tr(first).arg(list), tr(second), tr(third).arg(link));
    };
    if (untested.size() == 1 && !modes)
        return text(QT_TR_NOOP("The %1 isn't supported yet: orbis-reframe hasn't been tested "
                               "with this camera."),
                    QT_TR_NOOP("Its clips open, but with general values instead of ones "
                               "measured on this camera, so they may not show correctly: the "
                               "stitch seam, the horizon and stabilization can be off."),
                    QT_TR_NOOP("Short sample clips from it help add it: %1."));
    if (untested.size() == 1)
        return text(QT_TR_NOOP("The %1 isn't supported yet: orbis-reframe hasn't been tested "
                               "with clips the camera filmed in this mode."),
                    QT_TR_NOOP("They open, but with the values measured in the camera's other "
                               "modes, so they may not show correctly: the stitch seam, the "
                               "horizon and stabilization can be off."),
                    QT_TR_NOOP("Short sample clips filmed in this mode help add it: %1."));
    if (!modes)
        return text(QT_TR_NOOP("The %1 aren't supported yet: orbis-reframe hasn't been tested "
                               "with these cameras."),
                    QT_TR_NOOP("Their clips open, but with general values instead of ones "
                               "measured on these cameras, so they may not show correctly: the "
                               "stitch seam, the horizon and stabilization can be off."),
                    QT_TR_NOOP("Short sample clips from them help add them: %1."));
    return text(QT_TR_NOOP("The %1 aren't supported yet: orbis-reframe hasn't been tested with "
                           "these cameras or modes."),
                QT_TR_NOOP("Their clips open, but with values not measured on them, so they may "
                           "not show correctly: the stitch seam, the horizon and stabilization "
                           "can be off."),
                QT_TR_NOOP("Short sample clips from them help add them: %1."));
}

void tell(QWidget *parent, const QList<Untested> &untested)
{
    static QSet<QString> told;
    const QStringList hidden = settings().value(kHiddenKey).toStringList();
    const QList<Untested> now = toTell(untested, hidden, told);
    if (now.isEmpty())
        return;
    const bool one = now.size() == 1;
    const bool modes =
        std::any_of(now.begin(), now.end(), [](const Untested &u) { return !u.mode.isEmpty(); });
    QMessageBox box(QMessageBox::Information,
                    modes ? (one ? tr("Untested camera mode") : tr("Untested cameras or modes"))
                          : tr("Untested camera"),
                    noticeText(now), QMessageBox::Ok, parent);
    box.setTextFormat(Qt::RichText);
    box.setTextInteractionFlags(Qt::TextBrowserInteraction); // the link opens the browser
    box.setCheckBox(new QCheckBox(modes ? (one ? tr("Don't show this again for this mode")
                                               : tr("Don't show this again for these"))
                                        : (one ? tr("Don't show this again for this camera")
                                               : tr("Don't show this again for these cameras"))));
    box.exec();
    if (box.checkBox()->isChecked()) {
        QStringList keep = hidden;
        for (const Untested &u : now)
            keep << u.key();
        settings().setValue(kHiddenKey, keep);
    }
}

} // namespace untestedcamera
