#include "InfoButton.h"

#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>

#include "Theme.h"

namespace {

class InfoPopup : public QFrame {
public:
    explicit InfoPopup(QWidget *icon)
        : QFrame(icon, Qt::Popup)
        , m_icon(icon)
    {
        setObjectName(QStringLiteral("infoPopup"));
        setAttribute(Qt::WA_DeleteOnClose);
    }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        // The press that closes a popup is sent on to what is under it: on
        // the icon it would open the popup again.
        const QPoint at = m_icon->mapFromGlobal(e->globalPosition().toPoint());
        setAttribute(Qt::WA_NoMouseReplay, m_icon->rect().contains(at));
        QFrame::mousePressEvent(e);
    }

private:
    QWidget *m_icon;
};

} // namespace

InfoButton::InfoButton(QWidget *within, QWidget *parent)
    : QToolButton(parent)
    , m_within(within)
{
    setProperty("infoButton", true);
    setIcon(theme::icon(QStringLiteral("info")));
    setIconSize(QSize(14, 14));
    setFocusPolicy(Qt::NoFocus); // the editor's keys stay with the editor
    setCursor(Qt::PointingHandCursor);
    hide();
    connect(this, &QToolButton::clicked, this, &InfoButton::showInfo);
}

void InfoButton::setInfo(const QString &text)
{
    m_text = text;
    setVisible(!text.isEmpty());
}

bool InfoButton::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip)
        return true; // not passed on to the widget it sits on
    return QToolButton::event(e);
}

void InfoButton::showInfo()
{
    auto *popup = new InfoPopup(this);
    auto *text = new QLabel(m_text, popup);
    text->setObjectName(QStringLiteral("infoText"));
    text->setWordWrap(true);
    auto *layout = new QVBoxLayout(popup);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->addWidget(text);
    // Under the icon, its right edge at the icon's, no wider than the panel;
    // above the icon where the screen ends.
    const int width = std::min(m_within->width() - 16, fontMetrics().height() * 20);
    popup->setFixedWidth(width);
    popup->ensurePolished(); // the stylesheet's font and border count
    text->ensurePolished();
    popup->setFixedHeight(popup->heightForWidth(width));
    QPoint at = mapToGlobal(QPoint(this->width() - width, height() + 4));
    if (const QScreen *s = screen()) {
        const QRect room = s->availableGeometry();
        if (at.y() + popup->height() > room.bottom())
            at.setY(mapToGlobal(QPoint()).y() - popup->height() - 4);
        at.setX(std::max(at.x(), room.left()));
    }
    popup->move(at);
    popup->show();
}

QHBoxLayout *infoHeading(QLabel *heading, const QString &name, const QString &text, QWidget *panel)
{
    auto *info = new InfoButton(panel, panel);
    info->setObjectName(name);
    info->setAccessibleName(InfoButton::tr("About %1").arg(heading->text()));
    info->setInfo(text);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 8, 0);
    row->setSpacing(4);
    row->addWidget(heading, 1);
    row->addWidget(info, 0, Qt::AlignVCenter);
    return row;
}
