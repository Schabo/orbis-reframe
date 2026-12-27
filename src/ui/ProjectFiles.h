#pragma once

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>

#include <memory>
#include <optional>

#include "../core/OutputSettings.h"

class Autosave;
class PlateScanCache;
class Project;
class ProjectLock;
class ProjectLibrary;
class QWidget;

// The project as files, and asking the user about them: saving (into a new
// project folder for Save as, bringing the plate scans along), the "unsaved
// changes" and "recover?" questions, the Open project and New project
// dialogs, the library's list of recent projects, and the project's lock
// (ProjectLock: no other orbis-reframe opens it meanwhile). Loading a
// project into the window -- binding the panels and playback to it -- is
// MainWindow's.
class ProjectFiles {
    Q_DECLARE_TR_FUNCTIONS(ProjectFiles)

public:
    // `scans`: the project's plate scans. `window`: the dialogs' parent.
    ProjectFiles(Project *project, ProjectLibrary *library, Autosave *autosave,
                 const PlateScanCache *scans, QWidget *window);
    ~ProjectFiles();

    // Save in place; an untitled project goes to saveAs(). False when it
    // wasn't saved (cancelled, or the error was shown).
    bool save();
    // Into a new project folder named in a dialog (suggested: the project's
    // name, else `untitledName`'s).
    bool saveAs(const QString &untitledName);
    // When the project has unsaved changes: Save / Discard / Cancel. False
    // when the user cancelled (or a Save didn't happen): the caller stops.
    bool confirmDiscard();
    // Right before the project is replaced, after a dialog that ran since
    // confirmDiscard() (New project's, the file picker): an import can land
    // in the project while one is open. Asks again if the project changed
    // since that answer, until it hasn't.
    bool confirmDiscardAgain();

    // Before opening or writing `projectFile` as the window's project: its
    // lock. Null, after telling the user, when another orbis-reframe has it
    // open. The caller hands it to settleLock() once the open or save is
    // done, whether it worked or not.
    std::unique_ptr<ProjectLock> claimLock(const QString &projectFile);
    // Hold `lock` if the project is now at its file (the open or save
    // worked); else let it go. The lock held before goes when the project
    // leaves its file (another opened, saved as, closed).
    void settleLock(std::unique_ptr<ProjectLock> lock);

    // Before opening `projectFile`: if it has changes autosaved but never
    // saved, ask whether to recover them (else they're thrown away); an
    // older recovery file is removed. True = load the recovery file.
    bool askRecover(const QString &projectFile);
    // Open project…: a project file picked (empty = cancelled), starting in
    // the current project's folder or the projects folder.
    QString pickProjectFile();
    // New project…: where the new project's file goes and its output format;
    // nothing when cancelled.
    struct NewProject {
        QString file;
        OutputSettings output;
    };
    std::optional<NewProject> askNewProject();
    // Saved or opened: to the top of the library.
    void noteOpened();

    // Save `project` as `toFile`, in its new project folder, with what it
    // names beside its media: the clips' plate scans (they take minutes to
    // redo; waveforms are quick) and copies of their LUTs and looks, those
    // of the undo steps included. A file that is gone already is left out.
    // False with *error when any can't be copied or the project can't be
    // written; `project` is as it was then.
    static bool saveInto(Project &project, const PlateScanCache &scans, const QString &toFile,
                         QString *error);

private:
    // `projectFile` made absolute; empty stays empty.
    static QString absolute(const QString &projectFile);
    // Saved: drop the scans in the project's cache no clip or undo step
    // names (PlateScanCache::prune).
    void prunePlateScans();

    Project *m_project;
    ProjectLibrary *m_library;
    Autosave *m_autosave;
    const PlateScanCache *m_scans;
    std::unique_ptr<ProjectLock> m_lock; // the project file's, while it's open here
    QMetaObject::Connection m_pathWatch;
    quint64 m_answeredAt = 0; // the changeCount() confirmDiscard() last answered for
    QWidget *m_window;
};
