#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>

#include "MediaProbe.h"           // ClipProbeFn
#include "UntestedCameraNotice.h" // untestedcamera::Untested
#include "../core/MediaCopy.h"

class MediaPoolPanel;
class Project;
class QProgressDialog;
class QThread;
class TabSidebar;
class QWidget;

// Copying media into the project's own folder (its media/), so the folder
// has all it needs: Copy files / folder into project…, from a memory card or
// anywhere else, which adds the copies to the media pool. The originals are
// only read, never moved or deleted. Reading the files, choosing their
// places and copying run on a thread behind a progress dialog that blocks
// the window, like an export: the project stays the one the copies are for.
class MediaCopier : public QObject {
    Q_OBJECT

public:
    // `saveAs` saves the project into a new project folder (asking where);
    // false when it didn't.
    MediaCopier(Project *project, MediaPoolPanel *panel, TabSidebar *sidebar, ClipProbeFn probe,
                std::function<bool()> saveAs, QWidget *window);
    ~MediaCopier() override;

    // Pick files / a folder, then copyIn().
    void copyFiles();
    void copyFolder();
    // Copy `paths` (a folder: the files in it) into the project and add the
    // copies to the pool, each with every file of its take. Asks first,
    // saying how much it is. Files inside the project folder are added where
    // they are; those in the pool already are selected instead.
    void copyIn(const QStringList &paths);

    // From reading the files to the last one copied (or asked about).
    bool busy() const { return m_busy; }

private:
    struct Job;
    // The project has a folder to copy into; if not, offers to save it as
    // one.
    bool haveFolder();
    // `work` on a thread behind the progress dialog, then `done` here.
    void run(std::function<void()> work, std::function<void()> done);
    // From the thread: what the dialog says and how far it is (0..1000; -1:
    // not known).
    void report(const QString &label, int permille);
    // The thread is done and nothing of the dialog's is running: it goes,
    // and what comes next runs.
    void endRun();
    // The files read and given their places; then copied, once confirmed;
    // then added to the project.
    void read(const std::shared_ptr<Job> &job);
    void confirm(const std::shared_ptr<Job> &job);
    void copy(const std::shared_ptr<Job> &job);
    void finish(const std::shared_ptr<Job> &job);

    Project *m_project;
    MediaPoolPanel *m_panel;
    TabSidebar *m_sidebar;
    ClipProbeFn m_probe;
    std::function<bool()> m_saveAs;
    QWidget *m_window;
    QString m_lastDir; // where files were last copied from
    bool m_busy = false;
    std::atomic<bool> m_stop{false};
    QThread *m_thread = nullptr;
    QPointer<QProgressDialog> m_dialog;
    int m_reporting = 0;          // report()s setting the dialog's value now
    std::function<void()> m_then; // run()'s `done`, until it has run
};
