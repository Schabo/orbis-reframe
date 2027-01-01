#pragma once

#include <QToolButton>

class QHBoxLayout;
class QLabel;

// The info icon in a title row: a click shows what the section or page is for
// in a popup under it, open until a click elsewhere or Esc. Nothing shows on
// hover, not the tooltip of the widget it sits on either. Hidden while it has
// nothing to say.
//
// Object names: its own from whoever makes it; the popup is infoPopup, its
// label infoText.
class InfoButton : public QToolButton {
    Q_OBJECT

public:
    // `within`: the popup is no wider than this widget (the panel).
    InfoButton(QWidget *within, QWidget *parent);

    void setInfo(const QString &text);
    QString info() const { return m_text; }

protected:
    bool event(QEvent *e) override;

private:
    void showInfo();

    QWidget *m_within;
    QString m_text;
};

// A sidebar page's title row: `heading`, and at its right end an info icon
// named `name` that shows `text`.
QHBoxLayout *infoHeading(QLabel *heading, const QString &name, const QString &text, QWidget *panel);
