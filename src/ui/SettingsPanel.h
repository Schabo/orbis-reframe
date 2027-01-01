#pragma once

#include <QList>
#include <QString>
#include <QWidget>

class InfoButton;
class QFormLayout;
class QLabel;
class QScrollArea;
class QToolButton;
class QVBoxLayout;

// One section of a settings tab in the right sidebar (SettingsSidebar): a
// header row -- the title, and on its right what the section applies to
// ("This clip", "Keys at the playhead") and an info icon that shows what the
// section is for when clicked, and what there is to know about it right now --
// over a body with a form. Clicking the header collapses the body to the
// header row and back. Subclasses add rows via form().
//
// Object names: the section's own (given by the subclass) and
// <name>Header for the header button, <name>Info for the info icon
// (InfoButton).
class SettingsPanel : public QWidget {
    Q_OBJECT

public:
    explicit SettingsPanel(const QString &title, QWidget *parent = nullptr);

    QString title() const { return m_title; }
    void setTitle(const QString &title);

    // What the section's settings apply to, shown at the header's right.
    void setScope(const QString &scope);
    QString scope() const;

    // A section that can't collapse (the only one on its tab) shows no
    // chevron and ignores clicks on its header.
    void setCollapsible(bool collapsible);
    bool isCollapsible() const { return m_collapsible; }
    void setExpanded(bool expanded);
    bool isExpanded() const { return m_expanded; }

    // Gives the header the section's object name + "Header"; call after
    // setObjectName.
    void nameParts();
    // The section doesn't apply to what it shows (e.g. stabilization on a
    // flat video): its controls go, and `reason` is behind the info icon in
    // the place of its hint. Empty = it applies again.
    void setNotApplicable(const QString &reason);
    bool isApplicable() const { return m_formWidget->isVisibleTo(m_body); }

    // Everything the info icon shows.
    QString info() const;

signals:
    // The user opened or closed the section (not emitted by setExpanded).
    void expandedToggled(bool expanded);

protected:
    // Add controls here: form()->addRow(tr("Quality"), combo);
    QFormLayout *form() const { return m_form; }

    // What the section is for, behind the info icon in its header (folded or
    // not).
    void setInfo(const QString &text);

    // What to know about it as it is now (e.g. "Select a title on the
    // timeline."): behind the info icon too, above what it is for. A warning,
    // or the state of something running, is a row in the form instead: it
    // has to be seen without a click.
    void setHint(const QString &text);

    // Greys out the body (no clip to show); the header stays live, so the
    // section can still be opened or closed.
    void setBodyEnabled(bool enabled);

private:
    void updateHeader();
    void updateInfo();

    QString m_title;
    QString m_about;  // setInfo
    QString m_hint;   // setHint
    QString m_reason; // setNotApplicable
    QToolButton *m_header = nullptr;
    QLabel *m_scope = nullptr;
    InfoButton *m_info = nullptr;
    QWidget *m_body = nullptr;
    QWidget *m_formWidget = nullptr;
    QFormLayout *m_form = nullptr;
    bool m_collapsible = true;
    bool m_expanded = true;
};

// A settings tab's page: `sections` top to bottom in a vertical scroll area
// (the tab scrolls when they don't fit), named `objectName`.
QScrollArea *makeSettingsPage(const QString &objectName, const QList<SettingsPanel *> &sections,
                              QWidget *parent = nullptr);
