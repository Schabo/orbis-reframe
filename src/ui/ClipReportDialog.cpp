#include "ClipReportDialog.h"

#include "ClipReportMeasure.h"

#include "../camera/ClipReport.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <vector>

namespace {

using ojson = nlohmann::ordered_json;

// The report's sections by the names the dialog gives them; the others
// (the format, the privacy text) are shown above the tree or not at all.
QString sectionTitle(const std::string &key)
{
    if (key == "app")
        return QObject::tr("This computer and the app");
    if (key == "files")
        return QObject::tr("Files of the recording");
    if (key == "container")
        return QObject::tr("File structure");
    if (key == "maker_metadata")
        return QObject::tr("The camera's own metadata");
    if (key == "reading")
        return QObject::tr("What orbis-reframe made of it");
    if (key == "telemetry")
        return QObject::tr("Motion and GPS (statistics only)");
    if (key == "split_take")
        return QObject::tr("Split recording: how the parts compare");
    if (key == "measurements")
        return QObject::tr("Measurements by orbis-reframe");
    if (key == "pictures")
        return QObject::tr("Pictures");
    return {};
}

QString label(const std::string &key)
{
    QString s = QString::fromStdString(key);
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    return s;
}

QString valueText(const ojson &v)
{
    if (v.is_string())
        return QString::fromStdString(v.get<std::string>());
    if (v.is_boolean())
        return v.get<bool>() ? QObject::tr("yes") : QObject::tr("no");
    if (v.is_null())
        return QStringLiteral("—");
    if (v.is_number_float())
        return QString::number(v.get<double>(), 'g', 10);
    return QString::fromStdString(v.dump());
}

// An array element's label: what it is called inside, if anything -- a
// file by its name alone.
QString elementLabel(const ojson &v, size_t i)
{
    if (v.is_object())
        for (const char *k : {"file", "name"})
            if (auto it = v.find(k); it != v.end() && it->is_string())
                return valueText(*it);
    if (v.is_object())
        for (const char *k : {"type", "tag", "field", "id", "lens", "list"})
            if (auto it = v.find(k); it != v.end() && !it->is_object() && !it->is_array())
                return QStringLiteral("%1 %2").arg(QString::fromLatin1(k), valueText(*it));
    return QString::number(i + 1);
}

void addChildren(QTreeWidgetItem *parent, const ojson &v)
{
    if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) {
            auto *item = new QTreeWidgetItem(parent, {label(it.key())});
            if (it->is_object() || it->is_array())
                addChildren(item, *it);
            else
                item->setText(1, valueText(*it));
        }
    } else if (v.is_array()) {
        for (size_t i = 0; i < v.size(); ++i) {
            const ojson &e = v[i];
            auto *item = new QTreeWidgetItem(parent, {elementLabel(e, i)});
            if (e.is_object() || e.is_array())
                addChildren(item, e);
            else
                item->setText(1, valueText(e));
        }
    }
}

// The report being made off the GUI thread, and what came of it; shared so
// the thread can finish after the dialog has gone.
struct Job {
    std::atomic<bool> stop{false};
    std::atomic<int> permille{0};
    std::mutex mx;
    std::string stage; // what the running step does, under mx
    camera::ClipReport report;
    // What was added and taken out again, put back without redoing it.
    ojson measured;
    std::vector<camera::ClipReport::Picture> keptPictures;
    ojson keptPicturesJson;
};

} // namespace

void showClipReportDialog(QWidget *parent, const QStringList &paths, const QString &diagnostics)
{
    if (paths.isEmpty())
        return;
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("clipReportDialog"));
    dlg.setWindowTitle(QObject::tr("Clip report"));
    dlg.resize(760, 640);
    auto *layout = new QVBoxLayout(&dlg);

    auto *intro = new QLabel(&dlg);
    intro->setWordWrap(true);
    intro->setTextFormat(Qt::RichText);
    QString privacy;
    for (const char *const *p = camera::kClipReportPrivacy; *p; ++p)
        privacy += QStringLiteral("<li>%1</li>").arg(QString::fromUtf8(*p).toHtmlEscaped());
    intro->setText(
        QObject::tr("<p>A clip report describes <b>%1</b> without its pictures: its files, how "
                    "they are built, the camera's metadata and what orbis-reframe makes of it. "
                    "Attach it to an issue instead of sending the clip. Nothing is sent from "
                    "here: you save the file and decide where it goes.</p><ul>%2</ul>")
            .arg(QFileInfo(paths.first()).fileName().toHtmlEscaped(), privacy));
    layout->addWidget(intro);

    // What the report can add, each the owner's choice: both read the
    // clip's frames, and the pictures show what the camera saw.
    auto *measure = new QCheckBox(
        QObject::tr("Add &measurements: the seam, the sync with the motion sensor and the "
                    "sensor's axes, as numbers (a minute or two, uses the graphics card)"),
        &dlg);
    measure->setObjectName(QStringLiteral("clipReportMeasure"));
    auto *pictures = new QCheckBox(
        QObject::tr("Add &pictures: the camera's preview and three small frames, saved beside "
                    "the report. They show what the camera saw: look at them below before you "
                    "share them."),
        &dlg);
    pictures->setObjectName(QStringLiteral("clipReportPictures"));
    for (QCheckBox *box : {measure, pictures}) {
        box->setEnabled(false);
        layout->addWidget(box);
    }

    auto *progress = new QProgressBar(&dlg);
    progress->setRange(0, 0);
    progress->setFormat(QObject::tr("Reading the clip…"));
    progress->setTextVisible(true);
    layout->addWidget(progress);

    auto *tree = new QTreeWidget(&dlg);
    tree->setObjectName(QStringLiteral("clipReportTree"));
    tree->setColumnCount(2);
    tree->setHeaderLabels({QObject::tr("Section"), QObject::tr("Value")});
    tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    tree->header()->resizeSection(0, 380);
    tree->setUniformRowHeights(true);
    tree->hide();
    layout->addWidget(tree, 1);

    // The pictures, as they will be saved.
    auto *strip = new QWidget(&dlg);
    auto *stripLayout = new QHBoxLayout(strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    auto *stripScroll = new QScrollArea(&dlg);
    stripScroll->setObjectName(QStringLiteral("clipReportPictureStrip"));
    stripScroll->setWidget(strip);
    stripScroll->setWidgetResizable(true);
    stripScroll->setFixedHeight(150);
    stripScroll->hide();
    layout->addWidget(stripScroll);

    auto *status = new QLabel(&dlg);
    status->setObjectName(QStringLiteral("clipReportStatus"));
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    status->setOpenExternalLinks(true);
    layout->addWidget(status);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    QPushButton *save = buttons->addButton(QObject::tr("&Save…"), QDialogButtonBox::AcceptRole);
    save->setObjectName(QStringLiteral("clipReportSave"));
    save->setDefault(true);
    QPushButton *copy = buttons->addButton(QObject::tr("&Copy"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("clipReportCopy"));
    // Where the report went, once it's saved: to attach it from there.
    QPushButton *showFolder =
        buttons->addButton(QObject::tr("Show in &file manager"), QDialogButtonBox::ActionRole);
    showFolder->setObjectName(QStringLiteral("clipReportShowFolder"));
    showFolder->hide();
    QString savedTo;
    save->setEnabled(false);
    copy->setEnabled(false);
    layout->addWidget(buttons);
    QObject::connect(showFolder, &QPushButton::clicked, &dlg, [&savedTo] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(savedTo).absolutePath()));
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto job = std::make_shared<Job>();
    std::vector<std::string> files;
    for (const QString &p : paths)
        files.push_back(p.toStdString());
    std::vector<std::string> diag;
    for (const QString &line : diagnostics.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        diag.push_back(line.toStdString());

    const auto showReport = [&, job] {
        tree->clear();
        const ojson &j = job->report.json;
        for (auto it = j.begin(); it != j.end(); ++it) {
            const QString title = sectionTitle(it.key());
            if (title.isEmpty())
                continue;
            auto *top = new QTreeWidgetItem(tree, {title});
            QFont f = top->font(0);
            f.setBold(true);
            top->setFont(0, f);
            addChildren(top, *it);
            top->setExpanded(it.key() == "reading" || it.key() == "files" ||
                             it.key() == "measurements");
        }
        tree->show();
        while (QLayoutItem *item = stripLayout->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        qint64 bytes = static_cast<qint64>(job->report.text().size());
        for (const camera::ClipReport::Picture &pic : job->report.pictures) {
            QPixmap pm;
            pm.loadFromData(pic.jpeg.data(), static_cast<uint>(pic.jpeg.size()), "JPG");
            auto *l = new QLabel(strip);
            l->setPixmap(pm.scaledToHeight(130, Qt::SmoothTransformation));
            l->setToolTip(QString::fromStdString(pic.what));
            stripLayout->addWidget(l);
            bytes += static_cast<qint64>(pic.jpeg.size());
        }
        stripLayout->addStretch(1);
        stripScroll->setVisible(!job->report.pictures.empty());
        status->setText(job->report.pictures.empty()
                            ? QObject::tr("%1 KB, as JSON.").arg((bytes + 1023) / 1024)
                            : QObject::tr("%1 KB: the report and %2 pictures.")
                                  .arg((bytes + 1023) / 1024)
                                  .arg(job->report.pictures.size()));
    };
    // One step at a time on a thread of its own; the controls wait for it.
    const auto run = [&, job](std::function<void()> work, const QString &what) {
        for (QWidget *w : std::initializer_list<QWidget *>{measure, pictures, save, copy})
            w->setEnabled(false);
        progress->setRange(0, 0);
        progress->setFormat(what);
        progress->show();
        job->permille = 0;
        QThread *thread = QThread::create(std::move(work));
        QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        QObject::connect(thread, &QThread::finished, &dlg, [&, job] {
            progress->hide();
            showReport();
            const bool read = !job->report.clipPath.empty();
            measure->setEnabled(read);
            pictures->setEnabled(read);
            save->setEnabled(true);
            copy->setEnabled(true);
            if (!read)
                for (QCheckBox *box : {measure, pictures})
                    box->setToolTip(QObject::tr("Only for a clip orbis-reframe can read"));
        });
        thread->start();
    };
    // The read's progress (the motion data of a long recording takes a
    // while), and what a step is doing.
    auto *poll = new QTimer(&dlg);
    QObject::connect(poll, &QTimer::timeout, &dlg, [job, progress] {
        if (const int p = job->permille.load(); p > 0) {
            progress->setRange(0, 1000);
            progress->setValue(p);
        }
        std::lock_guard<std::mutex> lk(job->mx);
        if (!job->stage.empty())
            progress->setFormat(QString::fromStdString(job->stage));
    });
    poll->start(200);
    const auto stage = [job](const std::string &what) {
        std::lock_guard<std::mutex> lk(job->mx);
        job->stage = what;
    };

    QObject::connect(measure, &QCheckBox::toggled, &dlg, [&, job, stage](bool on) {
        if (!on) {
            job->report.json.erase("measurements");
            showReport();
            return;
        }
        if (!job->measured.is_null()) {
            job->report.json["measurements"] = job->measured;
            showReport();
            return;
        }
        run(
            [job, stage] {
                reportx::AddMeasurements(job->report, &job->stop, stage);
                if (job->report.json.contains("measurements"))
                    job->measured = job->report.json["measurements"];
            },
            QObject::tr("Measuring…"));
    });
    QObject::connect(pictures, &QCheckBox::toggled, &dlg, [&, job, stage](bool on) {
        if (!on) {
            job->keptPictures = std::move(job->report.pictures);
            job->report.pictures.clear();
            job->keptPicturesJson = job->report.json.value("pictures", ojson());
            job->report.json.erase("pictures");
            showReport();
            return;
        }
        if (!job->keptPictures.empty()) {
            job->report.pictures = std::move(job->keptPictures);
            job->report.json["pictures"] = job->keptPicturesJson;
            showReport();
            return;
        }
        run([job, stage] { reportx::AddPictures(job->report, &job->stop, stage); },
            QObject::tr("Taking pictures…"));
    });

    QObject::connect(copy, &QPushButton::clicked, &dlg, [job] {
        QApplication::clipboard()->setText(QString::fromStdString(job->report.text()));
    });
    QObject::connect(save, &QPushButton::clicked, &dlg, [&, job] {
        const QString name =
            QFileInfo(paths.first()).completeBaseName() + QStringLiteral("-clip-report.json");
        QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if (dir.isEmpty() || !QDir(dir).exists())
            dir = QDir::homePath();
        const QString path = QFileDialog::getSaveFileName(&dlg, QObject::tr("Save clip report"),
                                                          QDir(dir).filePath(name),
                                                          QObject::tr("Clip report (*.json)"));
        if (path.isEmpty())
            return;
        // The report, then its pictures beside it, named after it.
        const auto write = [](const QString &to, const char *data, qint64 size, QString &why) {
            QSaveFile out(to);
            if (out.open(QIODevice::WriteOnly) && out.write(data, size) == size && out.commit())
                return true;
            why = out.errorString();
            return false;
        };
        QString why;
        const std::string text = job->report.text();
        QStringList written{path};
        bool ok = write(path, text.data(), static_cast<qint64>(text.size()), why);
        QString stem = path;
        if (stem.endsWith(QLatin1String(".json"), Qt::CaseInsensitive))
            stem.chop(5);
        for (const camera::ClipReport::Picture &pic : job->report.pictures) {
            if (!ok)
                break;
            const QString to = stem + QLatin1Char('-') + QString::fromStdString(pic.name);
            ok = write(to, reinterpret_cast<const char *>(pic.jpeg.data()),
                       static_cast<qint64>(pic.jpeg.size()), why);
            written << to;
        }
        if (!ok) {
            status->setText(QObject::tr("Couldn't save %1: %2").arg(written.last(), why));
            return;
        }
        savedTo = path;
        showFolder->show();
        status->setText(
            job->report.pictures.empty()
                ? QObject::tr(
                      "Saved to %1. Attach it to an "
                      "<a href=\"https://github.com/Schabo/orbis-reframe/issues\">issue</a>.")
                      .arg(path.toHtmlEscaped())
                : QObject::tr(
                      "Saved to %1, with %2 pictures beside it. Attach them to an "
                      "<a href=\"https://github.com/Schabo/orbis-reframe/issues\">issue</a>.")
                      .arg(path.toHtmlEscaped())
                      .arg(job->report.pictures.size()));
    });

    run(
        [job, files, diag] {
            job->report = camera::MakeClipReport(files, diag, [job](double f) {
                job->permille = static_cast<int>(f * 1000.0);
                return !job->stop.load();
            });
        },
        QObject::tr("Reading the clip…"));
    dlg.exec();
    // Closed while a step still runs: ask it to stop; the thread finishes on
    // its own and deletes itself.
    job->stop = true;
}
