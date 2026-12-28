#include "MediaCopy.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cstdlib>

namespace {

constexpr qint64 kChunk = 4 << 20;

// A name as file systems that ignore case tell names apart, so that a plan
// made here also holds on an exFAT disk.
QString nameKey(const QString &path) { return path.toLower(); }

bool sameBytes(const QString &a, const QString &b, const mediacopy::KeepGoing &keepGoing)
{
    QFile fa(a), fb(b);
    if (!fa.open(QIODevice::ReadOnly) || !fb.open(QIODevice::ReadOnly))
        return false;
    for (;;) {
        if (keepGoing && !keepGoing())
            return false;
        const QByteArray ca = fa.read(kChunk), cb = fb.read(kChunk);
        if (ca != cb || fa.error() != QFile::NoError || fb.error() != QFile::NoError)
            return false;
        if (ca.isEmpty())
            return true;
    }
}

mediacopy::Result copyFile(const QString &from, const QString &to,
                           const mediacopy::Progress &progress, QString *error)
{
    using mediacopy::Result;
    const auto fail = [&](Result result, const QString &path, const QString &why) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(path), why);
        return result;
    };
    QFile in(from);
    if (!in.open(QIODevice::ReadOnly))
        return fail(Result::ReadFailed, from, in.errorString());
    const qint64 size = in.size();
    const QDateTime modified = in.fileTime(QFileDevice::FileModificationTime);

    QSaveFile out(to);
    if (!out.open(QIODevice::WriteOnly))
        return fail(Result::WriteFailed, to, out.errorString());
    qint64 done = 0;
    while (done < size) {
        const QByteArray chunk = in.read(kChunk);
        if (chunk.isEmpty()) // a card pulled out can also just end early
            return fail(Result::ReadFailed, from,
                        in.error() != QFile::NoError
                            ? in.errorString()
                            : QCoreApplication::translate("MediaCopy", "it breaks off partway"));
        // A full disk takes a part of it first; only the next write says why.
        for (qint64 at = 0; at < chunk.size();) {
            const qint64 n = out.write(chunk.constData() + at, chunk.size() - at);
            if (n <= 0)
                return fail(Result::WriteFailed, to, out.errorString());
            at += n;
        }
        done += chunk.size();
        if (progress && !progress(done))
            return Result::Stopped;
    }
    // The time after the last write, which would change it again.
    if (!out.flush())
        return fail(Result::WriteFailed, to, out.errorString());
    out.setFileTime(modified, QFileDevice::FileModificationTime);
    if (!out.commit())
        return fail(Result::WriteFailed, to, out.errorString());
    return Result::Done;
}

} // namespace

namespace mediacopy {

bool sameFile(const QString &a, const QString &b, const KeepGoing &keepGoing)
{
    const QFileInfo fa(a), fb(b);
    if (!fa.isFile() || !fb.isFile() || fa.size() != fb.size())
        return false;
    if (std::llabs(fa.lastModified().toMSecsSinceEpoch() - fb.lastModified().toMSecsSinceEpoch()) <=
        2000)
        return true;
    return sameBytes(a, b, keepGoing);
}

std::optional<Plan> plan(const QList<Take> &takes, const QString &dir, const KeepGoing &keepGoing)
{
    // Videos first: a backup sound file goes where its video went.
    QList<Take> ordered = takes;
    std::stable_partition(ordered.begin(), ordered.end(),
                          [](const Take &t) { return t.item.kind != MediaItem::Kind::Audio; });

    Plan out;
    QHash<QString, QString> placed; // each file placed so far: where
    QSet<QString> taken;            // those places, by nameKey()
    for (const Take &take : ordered) {
        // One of a name: they are beside each other, or not found by name.
        QStringList files;
        QSet<QString> names;
        for (const QString &file : QStringList{take.item.path} + take.files) {
            const QString key = nameKey(QFileInfo(file).fileName());
            if (!names.contains(key)) {
                names.insert(key);
                files << file;
            }
        }

        // The whole take into `folder`; nothing when a name there is taken.
        const auto placeIn = [&](const QString &folder) -> std::optional<TakePlan> {
            TakePlan p;
            p.item = take.item;
            for (const QString &from : std::as_const(files)) {
                const QFileInfo fi(from);
                const QString to = QDir(folder).filePath(fi.fileName());
                bool there = placed.value(from) == to;
                if (!there) {
                    if (taken.contains(nameKey(to)))
                        return std::nullopt;
                    if (QFileInfo::exists(to)) {
                        if (!sameFile(from, to, keepGoing))
                            return std::nullopt;
                        there = true;
                    }
                }
                p.files.append({from, to, fi.size(), there});
            }
            p.clip = p.files.constFirst().to;
            return p;
        };

        std::optional<TakePlan> p;
        for (const QString &file : std::as_const(files))
            if (const auto it = placed.constFind(file); it != placed.cend() && !p)
                p = placeIn(QFileInfo(*it).absolutePath());
        const QString clip = QFileInfo(take.item.path).completeBaseName();
        for (int n = 1; !p; ++n) {
            if (keepGoing && !keepGoing())
                return std::nullopt;
            p = placeIn(n == 1 ? dir
                               : QDir(dir).filePath(QStringLiteral("%1 %2").arg(clip).arg(n)));
        }
        for (const File &f : std::as_const(p->files)) {
            placed.insert(f.from, f.to);
            taken.insert(nameKey(f.to));
            if (!f.there) {
                ++out.files;
                out.bytes += f.size;
            }
        }
        out.takes.append(*std::move(p));
    }
    if (keepGoing && !keepGoing())
        return std::nullopt;
    return out;
}

Result copyTake(const TakePlan &take, const Progress &progress, QString *error)
{
    const auto fail = [&](Result result, const QString &message) {
        if (error)
            *error = message;
        return result;
    };
    const QString folder = QFileInfo(take.clip).absolutePath();
    if (!QDir().mkpath(folder))
        return fail(Result::WriteFailed,
                    QCoreApplication::translate("MediaCopy", "Can't create the folder %1.")
                        .arg(QDir::toNativeSeparators(folder)));
    TakePlan copied{take.item, take.clip, {}};
    qint64 before = 0;
    for (const File &f : take.files) {
        Result result = Result::Done;
        if (QFileInfo::exists(f.to)) {
            if (f.there)
                continue;
            result = fail(Result::ReadFailed,
                          QCoreApplication::translate("MediaCopy", "%1 is there already.")
                              .arg(QDir::toNativeSeparators(f.to)));
        } else { // also one that was to be there: its other take failed
            result = copyFile(
                f.from, f.to, [&](qint64 bytes) { return !progress || progress(before + bytes); },
                error);
        }
        if (result != Result::Done) {
            removeCopies(copied);
            return result;
        }
        copied.files.append({f.from, f.to, f.size, false});
        if (!f.there)
            before += f.size;
    }
    return Result::Done;
}

void removeCopies(const TakePlan &take)
{
    for (const File &f : take.files)
        if (!f.there)
            QFile::remove(f.to);
    // Its own folder, when nothing else is in it.
    QDir().rmdir(QFileInfo(take.clip).absolutePath());
}

} // namespace mediacopy
