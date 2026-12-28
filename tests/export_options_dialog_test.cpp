// The export dialog's Export row: the whole timeline or the part picked on
// the timeline, the × beside a part, From / To (asking once editing one is
// finished), and the summary and file size following setScope. The app's settings go to a scratch
// config directory.

#include "ExportOptionsDialog.h"
#include "AppSettings.h"
#include "../core/OutputSettings.h"
#include <QApplication>
#include <QLabel>
#include <QLayout>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QTimeEdit>
#include <QToolButton>
#include <cstdio>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

ExportOptionsDialog::Scope whole()
{
    ExportOptionsDialog::Scope sc;
    sc.label = QStringLiteral("Whole timeline");
    sc.totalMs = 20000;
    sc.clipCount = 2;
    sc.rangeMs = 20000;
    sc.keyCount = 3;
    return sc;
}

ExportOptionsDialog::Scope part()
{
    ExportOptionsDialog::Scope sc;
    sc.label = QStringLiteral("Part of the timeline, 00:05");
    sc.whole = false;
    sc.fromMs = 12000;
    sc.toMs = 17000;
    sc.totalMs = 20000;
    sc.clipCount = 1;
    sc.rangeMs = 5000;
    sc.keyCount = 1;
    return sc;
}

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir config;
    appSettingsFolder(config.path());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    ExportOptionsDialog d(whole(), 25.0, OutputSettings{});
    d.show();
    auto *label = d.findChild<QLabel *>(QStringLiteral("exportScope"));
    auto *clear = d.findChild<QToolButton *>(QStringLiteral("exportWhole"));
    CHECK(label && clear);
    if (!label || !clear)
        return 1;
    CHECK(d.isModal());
    CHECK(label->text() == QStringLiteral("Whole timeline"));
    CHECK(!clear->isVisible()); // nothing to go back from

    // A clip is exported whole: no From / To.
    {
        ExportOptionsDialog clip(whole(), 25.0, OutputSettings{});
        clip.show();
        auto *from = clip.findChild<QTimeEdit *>(QStringLiteral("exportFrom"));
        auto *to = clip.findChild<QTimeEdit *>(QStringLiteral("exportTo"));
        CHECK(from && to && from->isVisible());
        clip.setPartOffered(false);
        clip.setScope(whole());
        CHECK(from && to && !from->isVisible() && !to->isVisible());
    }

    // The size estimate follows the span: a quarter of it, a quarter the size.
    const auto estimate = [&] {
        for (QLabel *l : d.findChildren<QLabel *>())
            if (l->text().startsWith(QStringLiteral("about ")))
                return l->text();
        return QString();
    };
    const QString wholeSize = estimate();
    // Making a part shows the button that goes back to the whole timeline;
    // the fields stay where they are, under the mouse that stepped them.
    auto *fromField = d.findChild<QTimeEdit *>(QStringLiteral("exportFrom"));
    CHECK(fromField);
    if (!fromField)
        return 1;
    d.layout()->activate();
    const QPoint fromAt = fromField->mapTo(&d, QPoint());
    d.setScope(part());
    d.layout()->activate();
    CHECK(fromField->mapTo(&d, QPoint()) == fromAt);
    CHECK(label->text() == part().label);
    CHECK(clear->isVisible());
    CHECK(estimate() != wholeSize && !estimate().isEmpty());

    // From / To show the part; typing one asks for that part.
    auto *from = d.findChild<QTimeEdit *>(QStringLiteral("exportFrom"));
    auto *to = d.findChild<QTimeEdit *>(QStringLiteral("exportTo"));
    CHECK(from && to);
    if (!from || !to)
        return 1;
    CHECK(from->time().msecsSinceStartOfDay() == 12000 &&
          to->time().msecsSinceStartOfDay() == 17000);
    // A time typed in asks nothing until Enter (or the field is left): the
    // part doesn't jump while it's half typed.
    QSignalSpy edited(&d, &ExportOptionsDialog::rangeEdited);
    to->setSelectedSection(QDateTimeEdit::SecondSection);
    QTest::keyClicks(to, QStringLiteral("18"));
    CHECK(edited.count() == 0);
    QTest::keyClick(to, Qt::Key_Return);
    CHECK(edited.count() == 1 && edited.last().at(0).toLongLong() == 12000 &&
          edited.last().at(1).toLongLong() == 18000);
    // The arrows (and Up / Down) step seconds, not the first part, minutes:
    // a minute is past the end of this timeline, where a step does nothing.
    // Each step asks for its part.
    CHECK(from->currentSection() == QDateTimeEdit::SecondSection);
    QTest::keyClick(from, Qt::Key_Up);
    CHECK(from->time().msecsSinceStartOfDay() == 13000);
    CHECK(edited.count() == 2 && edited.last().at(0).toLongLong() == 13000 &&
          edited.last().at(1).toLongLong() == 18000);
    // The scope coming back after a step leaves the part being stepped.
    from->setCurrentSection(QDateTimeEdit::MSecSection);
    d.setScope(part()); // setScope fills them in without asking again
    CHECK(edited.count() == 2 && to->time().msecsSinceStartOfDay() == 17000);
    CHECK(from->currentSection() == QDateTimeEdit::MSecSection);
    QTest::keyClick(from, Qt::Key_Up);
    CHECK(edited.count() == 3 && edited.last().at(0).toLongLong() == 12001);
    to->setTime(QTime::fromMSecsSinceStartOfDay(25000)); // past the end: held to it
    CHECK(to->time().msecsSinceStartOfDay() == 20000);

    QSignalSpy wholeReq(&d, &ExportOptionsDialog::wholeTimelineRequested);
    clear->click();
    CHECK(wholeReq.count() == 1);
    d.setScope(whole());
    CHECK(!clear->isVisible());
    CHECK(from->time().msecsSinceStartOfDay() == 0 && to->time().msecsSinceStartOfDay() == 20000);

    std::printf(g_failures ? "export_options_dialog_test: %d FAILED\n"
                           : "export_options_dialog_test: all passed\n",
                g_failures);
    return g_failures;
}
