#include "PlateScanCache.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>

void PlateScanCache::setDirectory(const QString &dir)
{
    if (dir == m_dir)
        return;
    m_dir = dir;
    m_scans.clear();
    m_unwritten.clear();
}

QString PlateScanCache::newKey() { return QUuid::createUuid().toString(QUuid::Id128).left(12); }

QString PlateScanCache::diskPathIn(const QString &dir, const QString &source, const QString &key)
{
    const QFileInfo fi(source);
    return diskPathIn(dir, fi.absoluteFilePath(), fi.size(), fi.lastModified().toMSecsSinceEpoch(),
                      key);
}

QString PlateScanCache::identity(const QString &dir, const QString &absPath)
{
    if (dir.isEmpty())
        return absPath;
    // `dir` is a project folder's cache/: its parent is the folder, which the
    // project stores its media paths against (relative inside it).
    const QString rel = QDir(QFileInfo(dir).absolutePath()).relativeFilePath(absPath);
    if (rel.startsWith(QStringLiteral("../")) || QDir::isAbsolutePath(rel))
        return absPath;
    return rel;
}

QString PlateScanCache::scansIn(const QString &dir)
{
    return (dir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation) : dir) +
           QStringLiteral("/plates");
}

QString PlateScanCache::nameIn(const QString &dir, const QString &id, qint64 size, qint64 mtimeMs,
                               const QString &key)
{
    const QByteArray bytes = (id + QLatin1Char('|') + QString::number(size) + QLatin1Char('|') +
                              QString::number(mtimeMs))
                                 .toUtf8();
    const QString hash =
        QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
    const QString suffix = key.isEmpty() ? QString() : QLatin1Char('-') + key;
    return scansIn(dir) + QLatin1Char('/') + hash + suffix + QStringLiteral(".scan");
}

QString PlateScanCache::diskPathIn(const QString &dir, const QString &absPath, qint64 size,
                                   qint64 mtimeMs, const QString &key)
{
    return nameIn(dir, identity(dir, absPath), size, mtimeMs, key);
}

QString PlateScanCache::findIn(const QString &dir, const QString &source, const QString &key)
{
    const QFileInfo fi(source);
    return findIn(dir, fi.absoluteFilePath(), fi.size(), fi.lastModified().toMSecsSinceEpoch(),
                  key);
}

QString PlateScanCache::findIn(const QString &dir, const QString &absPath, qint64 size,
                               qint64 mtimeMs, const QString &key)
{
    const QString path = diskPathIn(dir, absPath, size, mtimeMs, key);
    if (QFileInfo::exists(path))
        return path;
    if (dir.isEmpty())
        return path; // named by the absolute path, always
    // Another name for it (see the header): the absolute path, then what is
    // left of it inside each folder above the file.
    for (QString id = absPath; !id.isEmpty(); id = id.section(QLatin1Char('/'), 1)) {
        const QString other = nameIn(dir, id, size, mtimeMs, key);
        if (other != path && QFileInfo::exists(other))
            return QFile::rename(other, path) ? path : other;
    }
    return path;
}

bool PlateScanCache::carryOver(const QString &from, const QString &to, const QString &key)
{
    const QString target = diskPath(to, key);
    if (!QFileInfo::exists(to) || QFileInfo::exists(target))
        return false;
    const QFileInfo fi(QFileInfo::exists(from) ? from : to);
    const QString old = findIn(m_dir, QFileInfo(from).absoluteFilePath(), fi.size(),
                               fi.lastModified().toMSecsSinceEpoch(), key);
    if (!QFileInfo::exists(old))
        return false;
    QDir().mkpath(QFileInfo(target).absolutePath());
    if (!QFile::copy(old, target))
        return false;
    m_scans.remove(memoryKey(to, key)); // a "none" looked up before
    m_unwritten.remove(memoryKey(to, key));
    return true;
}

PlateScanCache::Scan PlateScanCache::get(const QString &source, const QString &key)
{
    if (source.isEmpty())
        return nullptr;
    if (const auto it = m_scans.constFind(memoryKey(source, key)); it != m_scans.constEnd())
        return *it;
    Scan scan;
    auto s = std::make_shared<privacy::PlateScan>();
    std::string err;
    if (privacy::loadPlateScan(findIn(m_dir, source, key).toStdString(), *s, err))
        scan = std::move(s);
    // Without the file its scan can't be told: asked again once it's back.
    if (scan || QFileInfo::exists(source))
        m_scans.insert(memoryKey(source, key), scan);
    return scan;
}

int PlateScanCache::prune(const QString &dir, const QSet<QString> &keep)
{
    if (dir.isEmpty())
        return 0;
    // <40 hex digits of the file's hash>-<key>.scan
    static const QRegularExpression name(QStringLiteral("^[0-9a-f]{40}-(.+)\\.scan$"));
    QDir plates(scansIn(dir));
    int removed = 0;
    for (const QString &f : plates.entryList({QStringLiteral("*.scan")}, QDir::Files)) {
        const QRegularExpressionMatch m = name.match(f);
        if (m.hasMatch() && !keep.contains(m.captured(1)) && plates.remove(f))
            ++removed;
    }
    return removed;
}

bool PlateScanCache::store(const QString &source, const QString &key,
                           const privacy::PlateScan &scan, QString *error)
{
    auto merged = std::make_shared<privacy::PlateScan>();
    if (const Scan old = get(source, key))
        *merged = *old;
    merged->merge(scan);
    m_scans.insert(memoryKey(source, key), merged);

    const QString path = diskPath(source, key);
    QDir().mkpath(QFileInfo(path).absolutePath());
    std::string err;
    if (!privacy::savePlateScan(*merged, path.toStdString(), err)) {
        const QFileInfo fi(source);
        m_unwritten.insert(memoryKey(source, key),
                           {fi.size(), fi.lastModified().toMSecsSinceEpoch()});
        if (error)
            *error = QString::fromStdString(err);
        return false;
    }
    m_unwritten.remove(memoryKey(source, key));
    return true;
}

bool PlateScanCache::copyTo(const QString &dir, const QString &source, const QString &key,
                            QString *error) const
{
    const auto fail = [&](const QString &to) {
        if (error)
            *error = QCoreApplication::translate(
                         "PlateScanCache", "Can't copy the privacy blur's plate scan of %1 to %2.")
                         .arg(QFileInfo(source).fileName(), QDir::toNativeSeparators(to));
        return false;
    };
    const auto copy = [&](const QString &from, const QString &to) {
        if (QFileInfo::exists(to))
            return true;
        QDir().mkpath(QFileInfo(to).absolutePath());
        return QFile::copy(from, to) || fail(to);
    };
    const QString id = memoryKey(source, key);
    if (const auto it = m_unwritten.constFind(id); it != m_unwritten.cend()) {
        const QString to =
            diskPathIn(dir, QFileInfo(source).absoluteFilePath(), it->first, it->second, key);
        QDir().mkpath(QFileInfo(to).absolutePath());
        std::string err;
        return privacy::savePlateScan(*m_scans.value(id), to.toStdString(), err) || fail(to);
    }
    if (QFileInfo::exists(source)) {
        const QString from = findIn(m_dir, source, key);
        return !QFileInfo::exists(from) || copy(from, diskPathIn(dir, source, key));
    }
    // The file is away, and with it the size and time that name its scan.
    // The key does too: those with it go along under the name they have, and
    // findIn() knows them again when the file is back. Without a key it could
    // be any of them -- all of a project's own, but not the user cache's,
    // which are mostly other projects'.
    if (key.isEmpty() && m_dir.isEmpty())
        return true;
    static const QRegularExpression name(QStringLiteral("^[0-9a-f]{40}(?:-(.+))?\\.scan$"));
    const QDir scans(scansIn(m_dir));
    for (const QString &f : scans.entryList({QStringLiteral("*.scan")}, QDir::Files))
        if (const QRegularExpressionMatch m = name.match(f);
            m.hasMatch() && m.captured(1) == key &&
            !copy(scans.filePath(f), scansIn(dir) + QLatin1Char('/') + f))
            return false;
    return true;
}
