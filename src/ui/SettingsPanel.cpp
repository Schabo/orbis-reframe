#include "SettingsPanel.h"

#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPixmap>
#include <QScreen>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

#include "Theme.h"

namespace {

// The info icon on a header. It has no tooltip, and keeps the pointer from
// bringing up the header's.
class InfoButton : public QToolButton {
public:
    using QToolButton::QToolButton;

protected:
    bool event(QEvent *e) override
    {
        if (e->type() == QEvent::ToolTip)
            return true;
        return QToolButton::event(e);
    }
};

// What the icon shows: open until a click outside it, or Esc.
class InfoPopup : public QFrame {
public:
    explicit InfoPopup(QWidget *icon)
        : QFrame(icon, Qt::Popup)
        , m_icon(icon)
    {
        setObjectName(QStringLiteral("settingsInfoPopup"));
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

SettingsPanel::SettingsPanel(const QString &title, QWidget *parent)
    : QWidget(parent)
    , m_title(title)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // The header: the whole row is the button; the scope label sits on it.
    m_header = new QToolButton(this);
    m_header->setProperty("settingsPart", "header");
    m_header->setText(title);
    m_header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_header->setIconSize(QSize(14, 14));
    m_header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_header->setFocusPolicy(Qt::NoFocus); // the editor's keys stay with the editor
    m_header->setAccessibleName(title);
    connect(m_header, &QToolButton::clicked, this, [this] {
        if (!m_collapsible)
            return;
        setExpanded(!m_expanded);
        emit expandedToggled(m_expanded);
    });
    m_scope = new QLabel(m_header);
    m_scope->setObjectName(QStringLiteral("settingsPanelScope"));
    m_scope->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_scope->hide();
    auto *headerLayout = new QHBoxLayout(m_header);
    headerLayout->setContentsMargins(0, 0, 8, 0);
    headerLayout->setSpacing(4);
    headerLayout->addStretch(1);
    headerLayout->addWidget(m_scope, 0, Qt::AlignVCenter);
    m_info = new InfoButton(m_header);
    m_info->setProperty("settingsPart", "info");
    m_info->setIcon(theme::icon(QStringLiteral("info")));
    m_info->setIconSize(QSize(14, 14));
    m_info->setFocusPolicy(Qt::NoFocus);
    m_info->setCursor(Qt::PointingHandCursor);
    m_info->setAccessibleName(tr("About %1").arg(title));
    // Its room stays when a section has none: the scopes line up.
    QSizePolicy keepsRoom = m_info->sizePolicy();
    keepsRoom.setRetainSizeWhenHidden(true);
    m_info->setSizePolicy(keepsRoom);
    m_info->hide();
    connect(m_info, &QToolButton::clicked, this, &SettingsPanel::showInfo);
    headerLayout->addWidget(m_info, 0, Qt::AlignVCenter);
    outer->addWidget(m_header);

    m_body = new QWidget(this);
    m_body->setObjectName(QStringLiteral("settingsPanelBody"));
    auto *bodyLayout = new QVBoxLayout(m_body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);

    m_hintLabel = new QLabel(m_body);
    m_hintLabel->setObjectName(QStringLiteral("settingsPanelHint"));
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setVisible(false);
    bodyLayout->addWidget(m_hintLabel);
    m_notApplicable = new QLabel(m_body);
    m_notApplicable->setObjectName(QStringLiteral("settingsPanelHint")); // styled as the hint
    m_notApplicable->setWordWrap(true);
    m_notApplicable->setVisible(false);
    bodyLayout->addWidget(m_notApplicable);

    auto *formWidget = new QWidget(m_body);
    m_formWidget = formWidget;
    m_form = new QFormLayout(formWidget);
    m_form->setContentsMargins(14, 4, 14, 14);
    m_form->setSpacing(8);
    m_form->setLabelAlignment(Qt::AlignLeft);
    m_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    bodyLayout->addWidget(formWidget);
    outer->addWidget(m_body);

    updateHeader();
}

void SettingsPanel::setScope(const QString &scope)
{
    m_scope->setText(scope);
    m_scope->setVisible(!scope.isEmpty());
    updateHeader();
}

QString SettingsPanel::scope() const { return m_scope->text(); }

void SettingsPanel::setTitle(const QString &title)
{
    m_title = title;
    m_header->setText(title);
    m_header->setAccessibleName(title);
    m_info->setAccessibleName(tr("About %1").arg(title));
}

void SettingsPanel::setCollapsible(bool collapsible)
{
    m_collapsible = collapsible;
    if (!collapsible)
        setExpanded(true);
    updateHeader();
}

void SettingsPanel::setExpanded(bool expanded)
{
    m_expanded = expanded;
    m_body->setVisible(expanded);
    updateHeader();
}

void SettingsPanel::nameParts()
{
    m_header->setObjectName(objectName() + QStringLiteral("Header"));
    m_info->setObjectName(objectName() + QStringLiteral("Info"));
}

void SettingsPanel::setInfo(const QString &text)
{
    m_infoText = text;
    m_info->setVisible(!text.isEmpty());
}

void SettingsPanel::showInfo()
{
    auto *popup = new InfoPopup(m_info);
    auto *text = new QLabel(m_infoText, popup);
    text->setObjectName(QStringLiteral("settingsInfoText"));
    text->setWordWrap(true);
    auto *layout = new QVBoxLayout(popup);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->addWidget(text);
    // Under the icon, its right edge at the section's, no wider than the
    // section; above the icon where the screen ends.
    const int width = std::min(this->width() - 16, fontMetrics().height() * 20);
    popup->setFixedWidth(width);
    popup->ensurePolished(); // the stylesheet's font and border count
    text->ensurePolished();
    popup->setFixedHeight(popup->heightForWidth(width));
    QPoint at = m_info->mapToGlobal(QPoint(m_info->width() - width, m_info->height() + 4));
    if (const QScreen *s = screen()) {
        const QRect room = s->availableGeometry();
        if (at.y() + popup->height() > room.bottom())
            at.setY(m_info->mapToGlobal(QPoint()).y() - popup->height() - 4);
        at.setX(std::max(at.x(), room.left()));
    }
    popup->move(at);
    popup->show();
}

void SettingsPanel::setHint(const QString &text)
{
    m_hintLabel->setText(text);
    m_hintLabel->setVisible(!text.isEmpty() && !m_notApplicable->isVisibleTo(m_body));
}

void SettingsPanel::setBodyEnabled(bool enabled) { m_body->setEnabled(enabled); }

void SettingsPanel::setNotApplicable(const QString &reason)
{
    const bool applies = reason.isEmpty();
    m_notApplicable->setText(reason);
    m_notApplicable->setVisible(!applies);
    m_formWidget->setVisible(applies);
    m_hintLabel->setVisible(applies && !m_hintLabel->text().isEmpty());
}

void SettingsPanel::updateHeader()
{
    if (m_collapsible) {
        m_header->setIcon(theme::icon(m_expanded ? QStringLiteral("chevron-down")
                                                 : QStringLiteral("chevron-right")));
    } else {
        // A blank icon: the title stays where the other sections' titles are
        // (a tool button with no icon centres its text).
        QPixmap blank(m_header->iconSize());
        blank.fill(Qt::transparent);
        m_header->setIcon(QIcon(blank));
    }
    m_header->setCursor(m_collapsible ? Qt::PointingHandCursor : Qt::ArrowCursor);
    m_header->setProperty("collapsible", m_collapsible);
    QString tip = m_collapsible ? (m_expanded ? tr("Click to close this section")
                                              : tr("Click to open this section"))
                                : QString();
    if (!m_scope->text().isEmpty())
        tip = tr("Applies to: %1").arg(m_scope->text()) +
              (tip.isEmpty() ? QString() : QStringLiteral("\n") + tip);
    m_header->setToolTip(tip);
}

QScrollArea *makeSettingsPage(const QString &objectName, const QList<SettingsPanel *> &sections,
                              QWidget *parent)
{
    auto *content = new QWidget;
    content->setObjectName(QStringLiteral("settingsPageContent"));
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    for (SettingsPanel *s : sections) {
        s->nameParts();
        s->setProperty("settingsPart", "section");
        layout->addWidget(s);
    }
    layout->addStretch(1);
    if (sections.size() == 1)
        sections.front()->setCollapsible(false);

    auto *page = new QScrollArea(parent);
    page->setObjectName(objectName);
    page->setWidgetResizable(true);
    page->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    page->setFrameShape(QFrame::NoFrame);
    page->setWidget(content);
    return page;
}
