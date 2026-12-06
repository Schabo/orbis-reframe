#include "ProjectFiles.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>

#include <cstdio>

#include "NewProjectDialog.h"
#include "PlateScanCache.h"
#include "../core/Autosave.h"
#include "../core/ClipItem.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"
#include "../core/ProjectLibrary.h"
#include "../core/ProjectLock.h"
#include "../core/Timeline.h"

ProjectFiles::ProjectFiles(Project *project, ProjectLibrary *library, Autosave *autosave,
                           QWidget *window)
    : m_project(project), m_library(library), m_autosave(autosave), m_window(window)
{
    // Another project opened, the project saved as another file, or closed:
    // the old file's lock goes.
    m_pathWatch = QObject::connect(project, &Project::filePathChanged, window,
                                   [this](const QString &path) {
                                       if (m_lock && m_lock->projectFile() != absolute(path))
                                           m_lock.reset();
                                   });
}

ProjectFiles::~ProjectFiles() { QObject::disconnect(m_pathWatch); }

QString ProjectFiles::absolute(const QString &projectFile)
{
    return projectFile.isEmpty() ? QString() : QFileInfo(projectFile).absoluteFilePath();
}

bool ProjectFiles::save()
{
    if (m_project->filePath().isEmpty())
        return saveAs(QString());
    QString error;
    if (!m_project->save(m_project->filePath(), &error)) {
        QMessageBox::warning(m_window, tr("Could not save project"), error);
        return false;
    }
    prunePlateScans();
    noteOpened();
    return true;
}

bool ProjectFiles::saveAs(const QString &untitledName)
{
    NewProjectDialog dlg(NewProjectDialog::Mode::SaveAs, m_library->projectsFolder(), m_window);
    // Suggest the project's name, or the first clip's for an untitled one.
    const QString from = !m_project->filePath().isEmpty() ? m_project->filePath() : untitledName;
    dlg.setName(QFileInfo(from).completeBaseName());
    if (dlg.exec() != QDialog::Accepted)
        return false;
    std::unique_ptr<ProjectLock> lock = claimLock(dlg.projectFile());
    if (!lock)
        return false;
    copyPlateScans(*m_project, m_project->filePath(), dlg.projectFile());
    copyLuts(*m_project, dlg.projectFile());
    QString error;
    const bool saved = m_project->save(dlg.projectFile(), &error);
    settleLock(std::move(lock));
    if (!saved) {
        QMessageBox::warning(m_window, tr("Could not save project"), error);
        return false;
    }
    prunePlateScans();
    noteOpened();
    return true;
}

void ProjectFiles::copyPlateScans(const Project &project, const QString &fromFile,
                                  const QString &toFile)
{
    const QString newCache = projectfolder::cacheDir(toFile);
    const QString oldCache = projectfolder::cacheDir(fromFile);
    if (newCache.isEmpty())
        return;
    const Timeline *timeline = project.timeline();
    for (int i = 0; i < timeline->count(); ++i) {
        const ClipItem &c = timeline->clipAt(i);
        const QString from = PlateScanCache::findIn(oldCache, c.sourcePath, c.plateScan);
        const QString to = PlateScanCache::diskPathIn(newCache, c.sourcePath, c.plateScan);
        if (QFileInfo::exists(from) && !QFileInfo::exists(to)) {
            QDir().mkpath(QFileInfo(to).absolutePath());
            QFile::copy(from, to);
        }
    }
}

void ProjectFiles::copyLuts(Project &project, const QString &toFile)
{
    if (projectfolder::lutsDir(toFile).isEmpty())
        return;
    Timeline *timeline = project.timeline();
    const auto copyOf = [&](const QString &lut, projectfolder::LutUse use) {
        if (lut.isEmpty() || !QFileInfo::exists(lut))
            return QString();
        QString error;
        const QString copy = projectfolder::importLut(toFile, lut, &error, use);
        if (copy.isEmpty())
            std::fprintf(stderr, "[lut] %s\n", qPrintable(error));
        return copy;
    };
    for (int i = 0; i < timeline->count(); ++i) {
        const ClipItem c = timeline->clipAt(i);
        if (const QString copy = copyOf(c.color.lut, projectfolder::LutUse::Clip);
            !copy.isEmpty()) {
            ColorGrade g = c.color;
            g.lut = copy;
            timeline->setClipColor(c.id, g);
        }
        if (!c.effects.look)
            continue;
        if (const QString copy = copyOf(QString::fromStdString(c.effects.look->lut),
                                        projectfolder::LutUse::Look);
            !copy.isEmpty()) {
            fx::ClipEffects e = c.effects;
            e.look->lut = copy.toStdString();
            timeline->setClipEffects(c.id, e);
        }
    }
    // A 360 video's own grade (MediaItem::settings), likewise.
    MediaPool *pool = project.mediaPool();
    for (const MediaItem &m : QList<MediaItem>(pool->items())) {
        if (!m.settings)
            continue;
        if (const QString copy = copyOf(m.settings->color.lut, projectfolder::LutUse::Clip);
            !copy.isEmpty()) {
            MediaItem::Settings s = *m.settings;
            s.color.lut = copy;
            pool->setSettings(m.path, s);
        }
    }
}

void ProjectFiles::prunePlateScans()
{
    const int n = PlateScanCache::prune(projectfolder::cacheDir(m_project->filePath()),
                                        m_project->plateScansInUse());
    if (n > 0)
        std::fprintf(stderr, "[plates] removed %d plate scan(s) no clip uses\n", n);
}

bool ProjectFiles::confirmDiscard()
{
    // The answer covers the project as it is now, not a change that lands
    // while the box is open.
    m_answeredAt = m_project->changeCount();
    if (!m_project->modified())
        return true;
    // Qt's Save / Discard labels have no mnemonic; with one, S / D (and
    // Alt+S / Alt+D) press them. Enter saves, Esc cancels.
    QMessageBox box(QMessageBox::Question, tr("Unsaved changes"),
                    tr("The project has unsaved changes. Save them?"),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, m_window);
    box.button(QMessageBox::Save)->setText(tr("&Save"));
    box.button(QMessageBox::Discard)->setText(tr("&Discard"));
    box.setDefaultButton(QMessageBox::Save);
    box.setEscapeButton(QMessageBox::Cancel);
    const auto choice = box.exec();
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Save) {
        save();
        return !m_project->modified(); // a cancelled Save-As leaves it modified
    }
    m_autosave->discard();
    return true; // Discard
}

bool ProjectFiles::confirmDiscardAgain()
{
    while (m_project->changeCount() != m_answeredAt)
        if (!confirmDiscard())
            return false;
    return true;
}

std::unique_ptr<ProjectLock> ProjectFiles::claimLock(const QString &projectFile)
{
    const QString file = absolute(projectFile);
    if (m_lock && m_lock->projectFile() == file)
        return std::move(m_lock); // the window's own project, opened again
    auto lock = std::make_unique<ProjectLock>(file);
    if (lock->state() != ProjectLock::State::HeldElsewhere)
        return lock;
    const QString name = QFileInfo(file).completeBaseName();
    const QString where =
        lock->holderPid() == 0 ? tr("%1 is already open in another orbis-reframe window.").arg(name)
        : lock->holderHost().isEmpty()
            ? tr("%1 is already open in another orbis-reframe window (process %2).")
                  .arg(name)
                  .arg(lock->holderPid())
            : tr("%1 is already open in orbis-reframe on %3 (process %2).")
                  .arg(name)
                  .arg(lock->holderPid())
                  .arg(lock->holderHost());
    QMessageBox::information(
        m_window, tr("Project already open"),
        where + QStringLiteral("\n\n") +
            tr("Two windows on one project would overwrite each other's changes. Close it "
               "there first."));
    return nullptr;
}

void ProjectFiles::settleLock(std::unique_ptr<ProjectLock> lock)
{
    if (lock && lock->projectFile() == absolute(m_project->filePath()))
        m_lock = std::move(lock);
}

bool ProjectFiles::askRecover(const QString &projectFile)
{
    // Changes autosaved but never saved (the app didn't close properly):
    // offer them. An older recovery file is stale -- a later save has it all.
    const QString recovery = Autosave::pathFor(projectFile);
    if (!Autosave::hasRecovery(projectFile)) {
        if (QFileInfo::exists(recovery))
            QFile::remove(recovery);
        return false;
    }
    QMessageBox box(QMessageBox::Question, tr("Recover unsaved changes?"),
                    tr("%1 has unsaved changes from %2 that were never saved, probably "
                       "because orbis-reframe didn't close properly.\n\nRecover them, or "
                       "open the project as it was last saved and throw them away?")
                        .arg(QFileInfo(projectFile).completeBaseName(),
                             QLocale().toString(QFileInfo(recovery).lastModified(),
                                                QLocale::ShortFormat)),
                    QMessageBox::NoButton, m_window);
    QPushButton *recoverButton = box.addButton(tr("&Recover"), QMessageBox::AcceptRole);
    box.addButton(tr("&Discard changes"), QMessageBox::DestructiveRole);
    box.setDefaultButton(recoverButton);
    box.exec();
    const bool recover = box.clickedButton() == recoverButton;
    if (!recover)
        QFile::remove(recovery);
    return recover;
}

QString ProjectFiles::pickProjectFile()
{
    const QString current = m_project->filePath();
    return QFileDialog::getOpenFileName(
        m_window, tr("Open project"),
        current.isEmpty() ? m_library->projectsFolder() : QFileInfo(current).absolutePath(),
        tr("orbis-reframe project (*.%1)").arg(Project::kFileExtension));
}

std::optional<ProjectFiles::NewProject> ProjectFiles::askNewProject()
{
    NewProjectDialog dlg(NewProjectDialog::Mode::NewProject, m_library->projectsFolder(), m_window);
    if (dlg.exec() != QDialog::Accepted)
        return std::nullopt;
    return NewProject{dlg.projectFile(), dlg.output()};
}

void ProjectFiles::noteOpened()
{
    QString error;
    if (!m_library->noteOpened(m_project->filePath(), QDateTime::currentDateTime(), &error))
        std::fprintf(stderr, "%s\n", error.toLocal8Bit().constData());
}
