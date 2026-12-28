#pragma once

#include <QList>
#include <QString>

// A project's own folder: everything that belongs to one project in one place,
// so deleting the folder removes it all. Media is referenced where it is,
// unless the user has it copied in (MediaCopy); colour LUTs and looks are
// always copied in (small, and easy to lose track of).
//
//   <name>/<name>.orp   the project file
//   <name>/cache/       plate scans, waveforms, thumbnails (rebuilt if deleted)
//   <name>/exports/     where exports are suggested
//   <name>/screenshots/ where screenshots are suggested
//   <name>/luts/        the clips' colour LUTs (.cube), made when one is picked
//   <name>/looks/       the clips' colour looks (.cube), made when one is picked
//   <name>/media/       the media copied in, made when some is
//
// A project file that isn't <name>/<name>.orp is a loose one (projects saved
// before project folders existed): it still opens and saves where it is, and
// uses the shared user cache.
namespace projectfolder {

// The project file of project `name` created under `parentDir`.
QString projectFilePath(const QString &parentDir, const QString &name);

// Why `name` can't name a project (it becomes a folder and a file name), or
// empty when it can.
QString nameProblem(const QString &name);

// Make <parentDir>/<name>/ with its sub-folders. Fails, with *error set, on a
// bad name or when <parentDir>/<name> already exists. Returns the path of the
// project file to save (not written here).
QString create(const QString &parentDir, const QString &name, QString *error = nullptr);
// Take back the folder create() made for `projectFile`, while nothing has
// been put in it: only when it holds no file. True when it is gone.
bool removeUnused(const QString &projectFile);

// True when `path` names a project file (*.orp), whatever its case: what a
// path given to open is read as.
bool isProjectFile(const QString &path);
// True when `projectFile` is <name>/<name>.orp, inside its own folder.
bool isProjectFolder(const QString &projectFile);

// The folders of the project whose file is `projectFile`; empty for a loose
// project file (or none). Not created here (see ensure()).
QString cacheDir(const QString &projectFile);
QString exportsDir(const QString &projectFile);
QString screenshotsDir(const QString &projectFile);
QString mediaDir(const QString &projectFile);

// Whether `path` is inside the project folder of `projectFile`, where the
// project file names it relative to itself and it moves along with the
// folder. False for a loose project file (or none).
bool contains(const QString &projectFile, const QString &path);

// What a .cube file is for: a clip's LUT in the Colour section (log or HDR
// to Rec.709) or a colour look among its effects. Each has its own folder,
// so the Colour section and the look offer their own files.
enum class LutUse {
    Clip,
    Look
};

// luts/ or looks/.
QString lutsDir(const QString &projectFile, LutUse use = LutUse::Clip);

// `lutFile` copied into the luts/ (or looks/) folder of the project whose
// file is `projectFile`, and the copy's path: the same name, or
// "<name> 2.cube", ... when a different file has it (the same file again is
// reused). A loose or untitled project has no folder: `lutFile` itself.
// Empty, with *error set, when the copy fails.
QString importLut(const QString &projectFile, const QString &lutFile, QString *error = nullptr,
                  LutUse use = LutUse::Clip);

// A .cube file in a zip: camera makers publish their LUTs as zip downloads.
struct ZippedLut {
    QString name;  // its file name, without the zip's folders
    QString entry; // its path in the zip
    qint64 size = 0;
};

// The .cube files in the zip at `zipFile`, in the zip's order, leaving out
// what macOS adds to zips it makes (__MACOSX/, "._" and other hidden files).
// *preferred is the one to offer first: the largest (the finest grid) of the
// Rec.709 ones, or of all when none says 709 -- makers ship one per target
// and size, and Rec.709 is what a normal export is in. Empty, with *error
// set, when the zip can't be read or has no .cube in it.
QList<ZippedLut> lutsInZip(const QString &zipFile, int *preferred = nullptr,
                           QString *error = nullptr);

// The .cube `entry` unpacked from the zip at `zipFile`, checked to be a LUT
// we can use, and put into the project's luts/ (or looks/) folder like
// importLut(). A loose or untitled project has no folder, and a zip leaves
// no file to point at, so it goes into unpackedLutsDir() then (saving the
// project as a folder copies it in from there). Empty, with *error set, when
// that fails.
QString importLutFromZip(const QString &projectFile, const QString &zipFile, const QString &entry,
                         QString *error = nullptr, LutUse use = LutUse::Clip);

// Where LUTs from zips go for projects without a folder: <app data>/luts
// (or /looks).
QString unpackedLutsDir(LutUse use = LutUse::Clip);

// Rename the project whose file is `projectFile` to `newName`: a project
// folder's folder and file (<parent>/<newName>/<newName>.orp), a loose
// project's file only, and an autosave recovery file with either. Fails, with
// *error set, on a bad name, when the new name (or its recovery file's) is
// taken, or while another orbis-reframe has the project open (ProjectLock);
// nothing changes then. Returns the new project file.
QString rename(const QString &projectFile, const QString &newName, QString *error = nullptr);

// Copy the project whose file is `projectFile` as a new project `newName`
// beside it: a project folder gets a new folder with the project file and
// its cache/ (plate scans are slow to redo), luts/ and looks/, not its exports or
// screenshots;
// a loose project a new file next to it. Media is referenced, not copied
// (Project::copyFile). Returns the new project file, empty with *error set.
QString duplicate(const QString &projectFile, const QString &newName, QString *error = nullptr);

// A free name for a copy of the project: "<name> copy", "<name> copy 2", ...
QString copyName(const QString &projectFile);

// `dir` made if missing (a folder deleted by hand); `dir` itself on success,
// empty when it can't be made or `dir` is empty.
QString ensure(const QString &dir);

} // namespace projectfolder
