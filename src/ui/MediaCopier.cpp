#include "MediaCopier.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QSet>
#include <QStorageInfo>
#include <QThread>

#include <utility>

#include <ClipMetadata.h> // camera::ReadClipMetadata

#include "MediaPoolPanel.h"
#include "TabSidebar.h"
#include "TakeFiles.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"

// One use of it, handed from step to step; the thread's while one runs.
struct MediaCopier::Job {
    QString projectFile;
    QStringList sources; // what to read
    bool all = false;    // copyAll(): the pool's files
    QStringList missing; // of those, the ones that aren't there

    // The sources each clip was read from, by its item's path.
    QHash<QString, QStringList> readFrom;
    QList<mediacopy::Take> takes;
    QList<MediaItem> inPlace; // inside the project folder: not copied
    mediacopy::Plan plan;
    Relinks copied;       // (the original's path, the copy as read)
    QStringList failures; // "name: why"
    int notTried = 0;     // clips left when writing failed
    QList<untestedcamera::Untested> untested;
};

namespace {

QString sizeText(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat);
}

// The free space for files in `dir`, which may not exist yet; -1 when it
// can't be told.
qint64 freeSpace(QString dir)
{
    while (!QFileInfo::exists(dir)) {
        const QString up = QFileInfo(dir).absolutePath();
        if (up == dir)
            return -1;
        dir = up;
    }
    const QStorageInfo disk(dir);
    return disk.isValid() ? disk.bytesAvailable() : -1;
}

// Whether the copy is read as the clip it is of, with all its files.
bool readsAs(const MediaItem &copy, const mediacopy::TakePlan &take)
{
    const MediaItem &was = take.item;
    return copy.path == take.clip && copy.kind == was.kind && copy.durationMs == was.durationMs &&
           copy.width == was.width && copy.height == was.height &&
           copy.companions.size() == was.companions.size() && copy.parts.size() == was.parts.size();
}

} // namespace

MediaCopier::MediaCopier(Project *project, MediaPoolPanel *panel, TabSidebar *sidebar,
                         ClipProbeFn probe, std::function<bool()> saveAs,
                         std::function<void(const Relinks &)> relink, QWidget *window)
    : QObject(window)
    , m_project(project)
    , m_panel(panel)
    , m_sidebar(sidebar)
    , m_probe(std::move(probe))
    , m_saveAs(std::move(saveAs))
    , m_relink(std::move(relink))
    , m_window(window)
{
}

MediaCopier::~MediaCopier()
{
    m_stop = true;
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
    }
}

bool MediaCopier::haveFolder()
{
    if (!projectfolder::mediaDir(m_project->filePath()).isEmpty())
        return true;
    QMessageBox box(QMessageBox::Question, tr("Copy into project"),
                    m_project->filePath().isEmpty()
                        ? tr("The project hasn't been saved yet, so it has no folder to copy "
                             "files into.")
                        : tr("The project is a single file without a folder of its own to copy "
                             "files into."),
                    QMessageBox::Cancel, m_window);
    box.setInformativeText(tr("Save it in a new project folder first?"));
    QPushButton *save = box.addButton(tr("Save project as…"), QMessageBox::AcceptRole);
    box.setDefaultButton(save);
    box.exec();
    return box.clickedButton() == save && m_saveAs() &&
           !projectfolder::mediaDir(m_project->filePath()).isEmpty();
}

void MediaCopier::copyFiles()
{
    if (m_busy || !haveFolder())
        return;
    QStringList exts;
    for (const auto kind :
         {MediaItem::Kind::Clip360, MediaItem::Kind::Video, MediaItem::Kind::Audio})
        exts << media::extensions(kind);
    const QStringList paths = QFileDialog::getOpenFileNames(
        m_window, tr("Copy files into project"), m_lastDir.isEmpty() ? QDir::homePath() : m_lastDir,
        tr("Video and audio files (%1);;All files (*)").arg(media::fileGlobs(exts)));
    if (paths.isEmpty())
        return;
    m_lastDir = QFileInfo(paths.first()).absolutePath();
    copyIn(paths);
}

void MediaCopier::copyFolder()
{
    if (m_busy || !haveFolder())
        return;
    const QString dir =
        QFileDialog::getExistingDirectory(m_window, tr("Copy folder into project"),
                                          m_lastDir.isEmpty() ? QDir::homePath() : m_lastDir);
    if (dir.isEmpty())
        return;
    m_lastDir = dir;
    copyIn({dir});
}

void MediaCopier::copyIn(const QStringList &paths)
{
    if (m_busy || !haveFolder())
        return;
    auto job = std::make_shared<Job>();
    job->projectFile = m_project->filePath();
    QStringList present, emptyFolders;
    for (const QString &path : paths) {
        const QFileInfo fi(path);
        const QStringList found = fi.isDir() ? media::filesInFolder(path) : QStringList{path};
        if (fi.isDir() && found.isEmpty())
            emptyFolders << QDir::toNativeSeparators(fi.absoluteFilePath());
        for (const QString &f : found) {
            const QString abs = QFileInfo(f).absoluteFilePath();
            const bool own = projectfolder::contains(job->projectFile, abs) &&
                             m_project->mediaPool()->contains(abs);
            QStringList &list = own ? present : job->sources;
            if (!list.contains(abs))
                list << abs;
        }
    }
    if (!emptyFolders.isEmpty())
        QMessageBox::information(
            m_window, tr("Copy into project"),
            tr("No video or audio files in:\n%1").arg(emptyFolders.join(QLatin1Char('\n'))));
    if (job->sources.isEmpty()) {
        m_panel->selectPaths(present);
        return;
    }
    m_busy = true;
    read(job);
}

void MediaCopier::copyAll()
{
    if (m_busy || !haveFolder())
        return;
    auto job = std::make_shared<Job>();
    job->projectFile = m_project->filePath();
    job->all = true;
    m_stop = false;
    for (const MediaItem &item : m_project->mediaPool()->items()) {
        if (projectfolder::contains(job->projectFile, item.path))
            continue;
        // A clip with a file gone isn't copied in part: the copy would take
        // the place of the clip that is whole again once the file is back.
        QString gone = media::firstMissingFile(item);
        for (const QString &part : item.partFiles())
            if (gone.isEmpty() && !QFileInfo::exists(part))
                gone = part;
        if (gone.isEmpty())
            job->sources << item.path;
        else
            job->missing << QDir::toNativeSeparators(gone);
    }
    if (job->sources.isEmpty()) {
        finish(job);
        return;
    }
    m_busy = true;
    read(job);
}

void MediaCopier::run(std::function<void()> work, std::function<void()> done)
{
    m_stop = false;
    auto *dialog = new QProgressDialog(tr("Reading the files…"), tr("Cancel"), 0, 0, m_window);
    m_dialog = dialog;
    dialog->setObjectName(QStringLiteral("mediaCopyProgress"));
    dialog->setWindowTitle(tr("Copy into project"));
    dialog->setWindowModality(Qt::ApplicationModal);
    dialog->setMinimumDuration(0);
    dialog->setAutoClose(false);
    dialog->setAutoReset(false);
    dialog->setMinimumWidth(420);
    dialog->setValue(0);
    // Up until the thread has stopped: it may be taking back a half copy.
    connect(dialog, &QProgressDialog::canceled, dialog, [this, dialog] {
        m_stop = true;
        dialog->setLabelText(tr("Cancelling…"));
        dialog->show();
    });
    m_then = std::move(done);
    m_thread = QThread::create(std::move(work));
    connect(m_thread, &QThread::finished, this, [this] {
        m_thread->wait();
        m_thread->deleteLater();
        m_thread = nullptr;
        if (m_reporting == 0)
            endRun();
    });
    m_thread->start();
}

void MediaCopier::report(const QString &label, int permille)
{
    QMetaObject::invokeMethod(
        this,
        [this, label, permille] {
            if (!m_dialog || m_dialog->wasCanceled())
                return;
            m_dialog->setLabelText(label);
            m_dialog->setMaximum(permille < 0 ? 0 : 1000);
            // A modal progress dialog runs the event loop in here: the thread
            // can end meanwhile, and what follows mustn't, inside it.
            ++m_reporting;
            m_dialog->setValue(qMax(0, permille));
            if (--m_reporting == 0 && !m_thread)
                endRun();
        },
        Qt::QueuedConnection);
}

void MediaCopier::endRun()
{
    if (!m_then)
        return;
    if (m_dialog) {
        m_dialog->hide();
        m_dialog->deleteLater();
        m_dialog = nullptr;
    }
    std::exchange(m_then, {})();
}

void MediaCopier::read(const std::shared_ptr<Job> &job)
{
    run(
        [this, job] {
            QSet<QString> seen; // a take is picked by any of its files
            for (qsizetype i = 0; i < job->sources.size() && !m_stop; ++i) {
                const QString &file = job->sources[i];
                report(tr("Reading %1 (%2 of %3)…")
                           .arg(QFileInfo(file).fileName())
                           .arg(i + 1)
                           .arg(job->sources.size()),
                       int(i * 1000 / job->sources.size()));
                QString error;
                stitch::ClipProbe probe;
                const std::optional<MediaItem> item = probeMedia(file, &error, m_probe, &probe);
                if (!item) {
                    job->failures << QFileInfo(file).fileName() + QStringLiteral(": ") + error;
                    continue;
                }
                job->readFrom[item->path] << file;
                if (seen.contains(item->path))
                    continue;
                seen.insert(item->path);
                const untestedcamera::Untested untested{
                    QString::fromStdString(probe.untested_model),
                    QString::fromStdString(probe.untested_mode)};
                if (!untested.model.isEmpty() && !job->untested.contains(untested))
                    job->untested << untested;
                if (projectfolder::contains(job->projectFile, item->path))
                    job->inPlace << *item;
                else
                    job->takes.append({*item, takefiles::takeFiles(*item, [](const QString &path) {
                                           return camera::ReadClipMetadata(path.toStdString());
                                       })});
            }
            if (m_stop)
                return;
            // Quick, unless a file that is there already has to be compared
            // byte by byte.
            report(tr("Comparing with the files in the project…"), -1);
            if (auto plan = mediacopy::plan(job->takes, projectfolder::mediaDir(job->projectFile),
                                            [this] { return !m_stop; }))
                job->plan = *std::move(plan);
        },
        [this, job] {
            if (m_stop)
                m_busy = false;
            else
                confirm(job);
        });
}

void MediaCopier::confirm(const std::shared_ptr<Job> &job)
{
    if (job->plan.takes.isEmpty()) { // none to copy, or none could be read
        m_busy = false;
        finish(job);
        return;
    }
    if (job->plan.files == 0) { // all there already: only to be read
        copy(job);
        return;
    }
    const QString dir = projectfolder::mediaDir(job->projectFile);
    const qint64 room = freeSpace(dir);
    if (room >= 0 && job->plan.bytes > room) {
        m_busy = false;
        QMessageBox::warning(m_window, tr("Copy into project"),
                             tr("There isn't enough room on the project's disk: the files take "
                                "%1, and %2 is free.")
                                 .arg(sizeText(job->plan.bytes), sizeText(room)));
        return;
    }
    QMessageBox box(
        QMessageBox::Question, tr("Copy into project"),
        job->plan.files == 1
            ? tr("Copy 1 file (%1) into the project's folder?").arg(sizeText(job->plan.bytes))
            : tr("Copy %1 files (%2) into the project's folder?")
                  .arg(job->plan.files)
                  .arg(sizeText(job->plan.bytes)),
        QMessageBox::Cancel, m_window);
    box.setInformativeText(
        (job->all ? tr("They go into %1, and the project uses the copies from then on. The "
                       "originals stay where they are.")
                  : tr("They go into %1. The originals stay where they are."))
            .arg(QDir::toNativeSeparators(dir)));
    QStringList lines;
    for (const mediacopy::TakePlan &take : std::as_const(job->plan.takes))
        for (const mediacopy::File &f : take.files)
            if (!f.there)
                lines << QDir::toNativeSeparators(f.from);
    box.setDetailedText(lines.join(QLatin1Char('\n')));
    QPushButton *go = box.addButton(tr("Copy"), QMessageBox::AcceptRole);
    box.setDefaultButton(go);
    box.exec();
    if (box.clickedButton() == go)
        copy(job);
    else
        m_busy = false;
}

void MediaCopier::copy(const std::shared_ptr<Job> &job)
{
    run(
        [this, job] {
            qint64 before = 0;
            const mediacopy::Plan &plan = job->plan;
            for (qsizetype i = 0; i < plan.takes.size() && !m_stop; ++i) {
                const mediacopy::TakePlan &take = plan.takes[i];
                const QString name = QFileInfo(take.item.path).fileName();
                qint64 bytes = 0;
                for (const mediacopy::File &f : take.files)
                    if (!f.there)
                        bytes += f.size;
                int shown = -1;
                const auto progress = [&](qint64 done) {
                    const int permille =
                        plan.bytes > 0 ? int((before + done) * 1000 / plan.bytes) : 1000;
                    if (permille != shown) {
                        shown = permille;
                        report(tr("Copying %1…\n%2 of %3")
                                   .arg(name, sizeText(before + done), sizeText(plan.bytes)),
                               permille);
                    }
                    return !m_stop;
                };
                progress(0);
                QString error;
                const mediacopy::Result result = mediacopy::copyTake(take, progress, &error);
                before += bytes;
                if (result == mediacopy::Result::Stopped)
                    break;
                if (result == mediacopy::Result::Done) {
                    const std::optional<MediaItem> copy = probeMedia(take.clip, &error, m_probe);
                    if (copy && readsAs(*copy, take)) {
                        job->copied.append({take.item.path, *copy});
                        continue;
                    }
                    mediacopy::removeCopies(take);
                    if (copy)
                        error = tr("the copy isn't read as the same clip");
                }
                job->failures << name + QStringLiteral(": ") + error;
                if (result == mediacopy::Result::WriteFailed) {
                    job->notTried = int(plan.takes.size() - i - 1);
                    break;
                }
            }
        },
        [this, job] {
            m_busy = false;
            finish(job);
        });
}

void MediaCopier::finish(const std::shared_ptr<Job> &job)
{
    // One step to undo, apart from what was edited right before.
    m_project->commitPendingUndoPoint();
    QStringList shown;
    for (const MediaItem &item : std::as_const(job->inPlace)) {
        m_project->mediaPool()->add(item);
        shown << item.path;
    }
    Relinks relinks;
    for (const auto &[original, copy] : std::as_const(job->copied)) {
        QStringList from = job->readFrom.value(original);
        if (!from.contains(original))
            from << original;
        bool used = false;
        for (const QString &path : std::as_const(from))
            if (m_project->mediaPool()->contains(path)) {
                relinks.append({path, copy});
                used = true;
            }
        if (!used)
            m_project->mediaPool()->add(copy);
        shown << copy.path;
    }
    if (!relinks.isEmpty())
        m_relink(relinks);
    m_project->commitPendingUndoPoint();
    if (!shown.isEmpty()) {
        m_sidebar->setOpen(true);
        m_panel->selectPaths(shown);
    }
    if (!job->failures.isEmpty()) {
        QString text =
            tr("These files weren't copied:\n%1").arg(job->failures.join(QLatin1Char('\n')));
        if (job->notTried > 0)
            text += QStringLiteral("\n\n") +
                    (job->notTried == 1 ? tr("1 more clip wasn't tried.")
                                        : tr("%1 more clips weren't tried.").arg(job->notTried));
        QMessageBox::warning(m_window, tr("Copy into project"), text);
    }
    if (!job->missing.isEmpty())
        QMessageBox::warning(
            m_window, tr("Copy into project"),
            tr("These files aren't on the disk, so their clips weren't copied:\n%1\n\nPut them "
               "back, or find them with Locate file… in the Media tab, and copy again.")
                .arg(job->missing.join(QLatin1Char('\n'))));
    else if (job->all && shown.isEmpty() && job->failures.isEmpty() && !m_stop)
        QMessageBox::information(m_window, tr("Copy into project"),
                                 tr("All of the project's media is in its folder already."));
    // (Told when they were added, for those the project had.)
    if (!shown.isEmpty() && !job->all)
        untestedcamera::tell(m_window, job->untested);
}
