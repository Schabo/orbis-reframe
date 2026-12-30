#include "MediaPool.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <utility>

namespace media {

const QStringList &extensions(MediaItem::Kind kind)
{
    // 360 clips: the master, not the .lrv / .LRF proxy; Insta360's photos,
    // of which an Interval series plays as a clip; and the GoPro MAX's .360.
    static const QStringList clip360 = {QStringLiteral("insv"), QStringLiteral("osv"),
                                        QStringLiteral("insp"), QStringLiteral("360")};
    static const QStringList video = {QStringLiteral("mp4"),  QStringLiteral("mov"),
                                      QStringLiteral("mkv"),  QStringLiteral("m4v"),
                                      QStringLiteral("webm"), QStringLiteral("avi")};
    static const QStringList audio = {
        QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"), QStringLiteral("aac"),
        QStringLiteral("m4a"), QStringLiteral("ogg"), QStringLiteral("opus")};
    switch (kind) {
    case MediaItem::Kind::Clip360:
        return clip360;
    case MediaItem::Kind::Video:
        return video;
    case MediaItem::Kind::Audio:
        break;
    }
    return audio;
}

QString fileGlobs(const QStringList &exts)
{
    QStringList globs;
    for (const QString &ext : exts)
        globs << QStringLiteral("*.") + ext << QStringLiteral("*.") + ext.toUpper();
    return globs.join(QLatin1Char(' '));
}

std::optional<MediaItem::Kind> kindForPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const auto kind :
         {MediaItem::Kind::Clip360, MediaItem::Kind::Video, MediaItem::Kind::Audio})
        if (extensions(kind).contains(suffix))
            return kind;
    return std::nullopt;
}

QStringList filesInFolder(const QString &folder)
{
    QStringList out;
    const QDir dir(folder);
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name))
        if (kindForPath(fi.fileName()))
            out << fi.absoluteFilePath();
    return out;
}

bool isBackupAudio(const QString &path)
{
    const QFileInfo fi(path);
    QString stem = fi.completeBaseName();
    if (fi.suffix().compare(QStringLiteral("wav"), Qt::CaseInsensitive) != 0 ||
        !stem.endsWith(QStringLiteral("_backup"), Qt::CaseInsensitive))
        return false;
    stem.chop(QStringLiteral("_backup").size());
    const QDir dir = fi.absoluteDir();
    for (const auto kind : {MediaItem::Kind::Clip360, MediaItem::Kind::Video})
        for (const QString &ext : extensions(kind))
            if (dir.exists(stem + QLatin1Char('.') + ext))
                return true;
    return false;
}

QString firstMissingFile(const MediaItem &item)
{
    for (const QString &f : item.files())
        if (!QFileInfo::exists(f))
            return f;
    return QString();
}

void checkParts(MediaItem &item)
{
    for (MediaItem::Part &p : item.parts)
        p.missing = p.path != item.path && !QFileInfo::exists(p.path);
}

} // namespace media

QStringList MediaItem::partFiles() const
{
    QStringList out;
    for (const Part &p : parts)
        if (p.path != path)
            out << p.path;
    return out;
}

QList<highlight::Mark> MediaItem::shownMarks(const QList<qint64> &cameraMarks) const
{
    return highlight::shown(marks, hiddenMarks,
                            kind == Kind::Clip360 ? cameraMarks : QList<qint64>());
}

QList<SourceGap> MediaItem::gaps() const
{
    QList<SourceGap> out;
    qint64 end = 0; // where the part before ends
    for (const Part &p : parts) {
        if (p.startMs > end)
            out.append({end, p.startMs, QString()});
        if (p.missing)
            out.append({p.startMs, p.startMs + p.durationMs, p.path});
        end = std::max(end, p.startMs + p.durationMs);
    }
    return out;
}

MediaPool::MediaPool(QObject *parent)
    : QObject(parent)
{
}

int MediaPool::indexOf(const QString &path) const
{
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items[i].path == path)
            return i;
    return -1;
}

const MediaItem *MediaPool::item(const QString &path) const
{
    const int i = indexOf(path);
    return i >= 0 ? &m_items[i] : nullptr;
}

bool MediaPool::add(MediaItem item)
{
    if (item.path.isEmpty() || contains(item.path))
        return false;
    item.missing = !media::firstMissingFile(item).isEmpty();
    media::checkParts(item);
    m_items.append(std::move(item));
    emit changed();
    return true;
}

void MediaPool::remove(const QStringList &paths)
{
    const auto removed = m_items.removeIf(
        [&](const MediaItem &m) { return paths.contains(m.path) && !hasClips(m.path); });
    if (removed > 0)
        emit changed();
}

bool MediaPool::relink(const QString &from, MediaItem item)
{
    const int i = indexOf(from);
    if (i < 0 || item.path.isEmpty())
        return false;
    const QString toPath = item.path; // `item` is moved into the list below
    if (item.path == from || contains(item.path)) {
        if (item.path != from) {
            MediaItem &to = m_items[indexOf(item.path)];
            to.marks = highlight::merged(to.marks, m_items[i].marks);
            to.hiddenMarks = highlight::merged(to.hiddenMarks, m_items[i].hiddenMarks);
            if (!to.stitch)
                to.stitch = m_items[i].stitch;
            if (!to.settings)
                to.settings = m_items[i].settings;
            m_items.removeAt(i);
        } else { // the same clip file; its take's other files may have moved
            m_items[i].companions = item.companions;
            m_items[i].parts = item.parts;
            m_items[i].missing = !media::firstMissingFile(m_items[i]).isEmpty();
            media::checkParts(m_items[i]);
        }
    } else {
        item.missing = !media::firstMissingFile(item).isEmpty();
        media::checkParts(item);
        item.marks = m_items[i].marks;
        item.hiddenMarks = m_items[i].hiddenMarks;
        item.stitch = m_items[i].stitch;
        item.settings = m_items[i].settings;
        m_items[i] = std::move(item);
    }
    for (MediaClip &c : m_clips)
        if (c.clip.sourcePath == from) {
            c.clip.sourcePath = toPath;
            strip(c);
        }
    if (toPath != from)
        emit stitchChanged(toPath);
    emit changed();
    return true;
}

void MediaPool::setStitch(const QString &path, const SourceStitch &stitch)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind != MediaItem::Kind::Clip360 || m_items[i].stitch == stitch)
        return;
    m_items[i].stitch = stitch;
    emit stitchChanged(path);
    emit changed();
}

void MediaPool::setSettings(const QString &path, const MediaItem::Settings &settings)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind != MediaItem::Kind::Clip360)
        return;
    MediaItem::Settings s = settings;
    s.color.clamp();
    if (m_items[i].settings == s)
        return;
    m_items[i].settings = s;
    emit changed();
}

namespace {

// A frame of the file: how near another a new mark may not be. A file
// whose rate isn't known takes 30 fps, as its preview plays it.
qint64 frameMs(const MediaItem &m)
{
    return std::max<qint64>(1, std::llround(1000.0 / (m.fps > 0.0 ? m.fps : 30.0)));
}

QList<qint64> cameraMarksOf(const MediaItem &m, const QList<qint64> &cameraMarks)
{
    return m.kind == MediaItem::Kind::Clip360 ? cameraMarks : QList<qint64>();
}

} // namespace

void MediaPool::addMark(const QString &path, qint64 sourceMs, const QList<qint64> &cameraMarks)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind == MediaItem::Kind::Audio)
        return;
    MediaItem &m = m_items[i];
    if (highlight::add(m.marks, m.hiddenMarks, sourceMs, m.durationMs, frameMs(m),
                       cameraMarksOf(m, cameraMarks)))
        emit changed();
}

void MediaPool::removeMarkNear(const QString &path, qint64 sourceMs,
                               const QList<qint64> &cameraMarks)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind == MediaItem::Kind::Audio)
        return;
    MediaItem &m = m_items[i];
    if (highlight::removeNear(m.marks, m.hiddenMarks, sourceMs, 0, m.durationMs,
                              cameraMarksOf(m, cameraMarks)))
        emit changed();
}

void MediaPool::removeMark(const QString &path, qint64 sourceMs)
{
    const int i = indexOf(path);
    if (i >= 0 && m_items[i].marks.removeOne(sourceMs))
        emit changed();
}

void MediaPool::setMarkHidden(const QString &path, qint64 sourceMs, bool hidden)
{
    const int i = indexOf(path);
    if (i >= 0 && m_items[i].kind == MediaItem::Kind::Clip360 &&
        highlight::setHidden(m_items[i].hiddenMarks, sourceMs, hidden))
        emit changed();
}

void MediaPool::showHiddenMarks(const QString &path)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].hiddenMarks.isEmpty())
        return;
    m_items[i].hiddenMarks.clear();
    emit changed();
}

QStringList MediaPool::setMissing(const QHash<QString, bool> &missing)
{
    QStringList changed;
    for (MediaItem &m : m_items) {
        const auto it = missing.constFind(m.path);
        if (it != missing.cend() && m.missing != *it) {
            m.missing = *it;
            changed << m.path;
        }
        for (MediaItem::Part &p : m.parts) {
            const auto pit = missing.constFind(p.path);
            if (p.path != m.path && pit != missing.cend() && p.missing != *pit) {
                p.missing = *pit;
                if (!changed.contains(m.path))
                    changed << m.path;
            }
        }
    }
    if (!changed.isEmpty())
        emit missingChanged();
    return changed;
}

void MediaPool::strip(MediaClip &c)
{
    c.clip.id = 0;
    c.clip.name.clear();
    c.clip.mediaClipId = 0;
    c.clip.sourceStitch = {};
    c.clip.measured = {};
    c.clip.mediaMissing = false;
    c.clip.sourceGaps.clear();
    for (TrackClip &a : c.sound) {
        a.id = 0;
        a.linkedClipId = 0;
        a.startMs = 0;
        a.mediaMissing = false;
        a.sourcePath = c.clip.sourcePath;
    }
}

QList<MediaClip> MediaPool::clipsOf(const QString &path) const
{
    QList<MediaClip> out;
    for (const MediaClip &c : m_clips)
        if (c.clip.sourcePath == path)
            out.append(c);
    std::stable_sort(out.begin(), out.end(), [](const MediaClip &a, const MediaClip &b) {
        return std::pair(a.clip.trimInMs, a.clip.trimOutMs) <
               std::pair(b.clip.trimInMs, b.clip.trimOutMs);
    });
    return out;
}

bool MediaPool::hasClips(const QString &path) const
{
    return std::any_of(m_clips.begin(), m_clips.end(),
                       [&](const MediaClip &c) { return c.clip.sourcePath == path; });
}

const MediaClip *MediaPool::clip(int id) const
{
    const auto it = std::find_if(m_clips.begin(), m_clips.end(),
                                 [id](const MediaClip &c) { return c.id == id; });
    return it != m_clips.end() ? &*it : nullptr;
}

int MediaPool::addClip(const ClipItem &clip, const QList<TrackClip> &sound, const QString &name)
{
    const MediaItem *m = item(clip.sourcePath);
    if (!m || m->kind != MediaItem::Kind::Clip360 || clip.flat)
        return 0;
    MediaClip c{m_nextClipId++, name.trimmed(), clip, sound};
    if (c.name.isEmpty()) {
        // Past the highest one there: the name of a clip deleted isn't
        // given again beside those made after it.
        int highest = 0;
        static const QRegularExpression numbered(QStringLiteral("^video (\\d+)$"));
        for (const MediaClip &o : std::as_const(m_clips))
            if (const auto match = numbered.match(o.name); match.hasMatch())
                highest = std::max(highest, match.captured(1).toInt());
        c.name = QStringLiteral("video %1").arg(highest + 1);
    }
    strip(c);
    m_clips.append(c);
    emit changed();
    return c.id;
}

void MediaPool::setClip(int id, const ClipItem &clip, const QList<TrackClip> &sound)
{
    for (MediaClip &c : m_clips) {
        if (c.id != id)
            continue;
        MediaClip now{id, c.name, clip, sound};
        now.clip.sourcePath = c.clip.sourcePath;
        strip(now);
        if (now == c)
            return;
        c = std::move(now);
        emit clipEdited(id);
        return;
    }
}

void MediaPool::renameClip(int id, const QString &name)
{
    const QString to = name.trimmed();
    for (MediaClip &c : m_clips)
        if (c.id == id && !to.isEmpty() && c.name != to) {
            c.name = to;
            emit clipRenamed(id, to);
            emit changed();
            return;
        }
}

int MediaPool::duplicateClip(int id)
{
    const MediaClip *from = clip(id);
    if (!from)
        return 0;
    MediaClip copy = *from;
    copy.id = m_nextClipId++;
    const auto taken = [this](const QString &name) {
        return std::any_of(m_clips.begin(), m_clips.end(),
                           [&](const MediaClip &c) { return c.name == name; });
    };
    copy.name = QStringLiteral("%1 copy").arg(from->name);
    for (int n = 2; taken(copy.name); ++n)
        copy.name = QStringLiteral("%1 copy %2").arg(from->name).arg(n);
    m_clips.append(copy);
    emit changed();
    return copy.id;
}

void MediaPool::removeClip(int id)
{
    if (m_clips.removeIf([id](const MediaClip &c) { return c.id == id; }) > 0)
        emit changed();
}

void MediaPool::setItems(const QList<MediaItem> &items, const QList<MediaClip> &clips)
{
    QList<MediaClip> kept;
    for (MediaClip c : clips) {
        const auto video = std::find_if(items.begin(), items.end(), [&](const MediaItem &m) {
            return m.path == c.clip.sourcePath && m.kind == MediaItem::Kind::Clip360;
        });
        if (video == items.end())
            continue;
        strip(c);
        m_nextClipId = std::max(m_nextClipId, c.id + 1);
        kept.append(std::move(c));
    }
    if (items == m_items && kept == m_clips)
        return;
    m_items = items;
    m_clips = std::move(kept);
    emit changed();
}
