#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

#include "MediaPool.h"

// Copying media into a project folder's media/ (projectfolder::mediaDir):
// where each file goes, and the copying itself. The originals are only read.
// Files, no dialogs; everything here may take long and is for a worker
// thread.
namespace mediacopy {

// One clip to copy: its media pool item, read where it is now, and every
// file that goes with it (takefiles::takeFiles).
struct Take {
    MediaItem item;
    QStringList files;
};

struct File {
    QString from;
    QString to;
    qint64 size = 0;
    bool there = false; // `to` is this file already: nothing to copy
};

// A take and where it goes: all its files into one folder, under the names
// they have. A camera's files find each other by name, so a file renamed to
// make room for it would drop out of its take.
struct TakePlan {
    MediaItem item; // as Take::item
    QString clip;   // where item.path goes
    QList<File> files;
};

struct Plan {
    QList<TakePlan> takes;
    int files = 0;    // to copy: those not there yet
    qint64 bytes = 0; // of them
};

// Asked now and then during something long; false stops it.
using KeepGoing = std::function<bool()>;

// Whether `a` and `b` hold the same thing: of one size, and either of one
// modification time (which copyTake() keeps, to the 2 s a memory card's file
// system rounds to) or the same byte for byte. False when stopped.
bool sameFile(const QString &a, const QString &b, const KeepGoing &keepGoing = {});

// Where the files of `takes` go in `dir`: into `dir` itself, or into
// "<clip> 2", "<clip> 3", ... in it for a take with a file whose name
// something else has. A file that is there already isn't copied again, and
// one that two takes name (a backup sound file imported on its own as well)
// goes once. Nothing when stopped.
std::optional<Plan> plan(const QList<Take> &takes, const QString &dir,
                         const KeepGoing &keepGoing = {});

enum class Result {
    Done,
    Stopped,
    ReadFailed,
    WriteFailed, // no room, no permission: the next take won't fare better
};

// Told after each piece how many of the take's bytes are copied; false
// stops the copying.
using Progress = std::function<bool(qint64 bytes)>;

// Copy a take's files. Each is written under another name, put on the disk
// and only then given its own, with the original's modification time, so a
// file in media/ is always a whole one. Unless it's Done nothing of the take
// is left behind but what was there before, and *error says why.
Result copyTake(const TakePlan &take, const Progress &progress = {}, QString *error = nullptr);

// Take back what copyTake() copied: a copy that turned out not to be read as
// the clip it is of.
void removeCopies(const TakePlan &take);

} // namespace mediacopy
