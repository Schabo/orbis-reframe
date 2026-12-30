#include "SpeedMenu.h"

#include <QCoreApplication>

#include <cmath>

QMenu *addSpeedMenu(QMenu &menu, double current, const std::function<void(double)> &picked)
{
    const auto tr = [](const char *text) { return QCoreApplication::translate("SpeedMenu", text); };
    QMenu *speeds = menu.addMenu(tr("Speed"));
    speeds->setObjectName(QStringLiteral("clipSpeedMenu"));
    for (const double s : {0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 4.0, 8.0, 16.0}) {
        QAction *a = speeds->addAction(s == 1.0 ? tr("1× (normal)") : QStringLiteral("%1×").arg(s));
        a->setCheckable(true);
        a->setChecked(std::abs(current - s) < 1e-6);
        a->setData(s);
        QObject::connect(a, &QAction::triggered, speeds, [picked, s] { picked(s); });
    }
    return speeds;
}
