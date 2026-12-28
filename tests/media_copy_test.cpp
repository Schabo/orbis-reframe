// Media copied into a project folder (src/core/MediaCopy): where each file
// of a take goes, when a file there is the same one, and what a copy that is
// stopped or fails leaves behind.

#include "MediaCopy.h"
#include "support/ModelTest.h"

namespace {

using mediacopy::Result;

const QDateTime kFilmed(QDate(2026, 5, 1), QTime(12, 0));

// A file made with its folder, `data` in it, filmed at `when`.
QString made(const QString &path, const QByteArray &data, const QDateTime &when = kFilmed)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    writeFile(path, data);
    QFile f(path);
    CHECK(f.open(QIODevice::ReadWrite) && f.setFileTime(when, QFileDevice::FileModificationTime));
    return path;
}

QByteArray contents(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(no file)");
}

mediacopy::Take take(const QStringList &files, MediaItem::Kind kind = MediaItem::Kind::Clip360)
{
    mediacopy::Take t;
    t.item.path = files.first();
    t.item.kind = kind;
    t.files = files;
    return t;
}

// Where the plan puts each file, relative to `dir`; "=" before one that is
// there already.
QStringList places(const mediacopy::TakePlan &p, const QString &dir)
{
    QStringList out;
    for (const mediacopy::File &f : p.files)
        out << (f.there ? QStringLiteral("=") : QString()) + QDir(dir).relativeFilePath(f.to);
    return out;
}

void testInside()
{
    const QString orp = QStringLiteral("/v/Trip/Trip.orp");
    // (With a drive in front on Windows.)
    CHECK(projectfolder::mediaDir(orp) ==
          QFileInfo(QStringLiteral("/v/Trip/media")).absoluteFilePath());
    CHECK(projectfolder::mediaDir(QStringLiteral("/v/Trip.orp")).isEmpty()); // a loose file
    CHECK(projectfolder::mediaDir(QString()).isEmpty());
    CHECK(projectfolder::contains(orp, QStringLiteral("/v/Trip/media/a.insv")));
    CHECK(projectfolder::contains(orp, QStringLiteral("/v/Trip/a.insv")));
    CHECK(!projectfolder::contains(orp, QStringLiteral("/v/a.insv")));
    CHECK(!projectfolder::contains(orp, QStringLiteral("/v/Trip 2/a.insv")));
    CHECK(!projectfolder::contains(QStringLiteral("/v/Trip.orp"), QStringLiteral("/v/a.insv")));
}

void testSameFile()
{
    QTemporaryDir tmp;
    const QString a = made(tmp.filePath("a"), "12345");
    CHECK(mediacopy::sameFile(a, a));
    // The time a card's file system rounded; another time but the same
    // bytes; one size and other bytes; another size.
    CHECK(mediacopy::sameFile(a, made(tmp.filePath("b"), "12345", kFilmed.addMSecs(1500))));
    CHECK(mediacopy::sameFile(a, made(tmp.filePath("c"), "12345", kFilmed.addSecs(3600))));
    CHECK(!mediacopy::sameFile(a, made(tmp.filePath("d"), "12344", kFilmed.addSecs(3600))));
    CHECK(!mediacopy::sameFile(a, made(tmp.filePath("e"), "123456")));
    CHECK(!mediacopy::sameFile(a, tmp.filePath("none")));
}

void testPlan()
{
    QTemporaryDir tmp;
    const QString dir = tmp.filePath("media");
    const auto card = [&](const char *path, const QByteArray &data) {
        return made(tmp.filePath(QLatin1String(path)), data,
                    kFilmed.addSecs(60 * data.size())); // no two alike by time
    };

    // A take in two files and a song: beside each other, under their names.
    const QStringList ride = {card("A/VID_1_00_001.insv", "lens0"),
                              card("A/VID_1_10_001.insv", "lens1")};
    const QString song = card("music/song.mp3", "la");
    auto p = mediacopy::plan({take({song}, MediaItem::Kind::Audio), take(ride)}, dir);
    CHECK(p && p->takes.size() == 2);
    if (!p || p->takes.size() != 2)
        return;
    CHECK(p->files == 3 && p->bytes == 12);
    CHECK((places(p->takes[0], dir) == QStringList{"VID_1_00_001.insv", "VID_1_10_001.insv"}));
    CHECK(places(p->takes[1], dir) == QStringList{"song.mp3"});
    CHECK(!QFileInfo::exists(dir)); // a plan writes nothing

    for (const auto &t : p->takes)
        CHECK(mediacopy::copyTake(t) == Result::Done);
    CHECK(contents(dir + "/VID_1_10_001.insv") == "lens1");

    // Again: all there.
    p = mediacopy::plan({take(ride)}, dir);
    CHECK(p && p->files == 0 && p->bytes == 0);
    CHECK(p &&
          (places(p->takes[0], dir) == QStringList{"=VID_1_00_001.insv", "=VID_1_10_001.insv"}));

    // Another camera's take with one file name the same: all of it into a
    // folder of its own, names kept. A third one: the next folder -- and
    // two in one go don't get the same place either.
    const QStringList second = {card("B/VID_1_00_001.insv", "other lens0"),
                                card("B/VID_1_10_001.insv", "other lens1"),
                                card("B/LRV_1_11_001.lrv", "small")};
    const QStringList third = {card("C/VID_1_00_001.insv", "a third lens")};
    p = mediacopy::plan({take(second), take(third)}, dir);
    CHECK(p && p->takes.size() == 2 && p->files == 4);
    if (!p || p->takes.size() != 2)
        return;
    CHECK((places(p->takes[0], dir) == QStringList{"VID_1_00_001 2/VID_1_00_001.insv",
                                                   "VID_1_00_001 2/VID_1_10_001.insv",
                                                   "VID_1_00_001 2/LRV_1_11_001.lrv"}));
    CHECK(places(p->takes[1], dir) == QStringList{"VID_1_00_001 3/VID_1_00_001.insv"});
    CHECK(p->takes[1].clip == dir + "/VID_1_00_001 3/VID_1_00_001.insv");
    CHECK(mediacopy::copyTake(p->takes[0]) == Result::Done);
    CHECK(contents(dir + "/VID_1_00_001.insv") == "lens0"); // the first one's untouched

    // The second again: found in its folder.
    p = mediacopy::plan({take(second)}, dir);
    CHECK(p && p->files == 0 && p->takes[0].clip == dir + "/VID_1_00_001 2/VID_1_00_001.insv");

    // A backup sound file that is an item of its own too: with its video,
    // once, whichever comes first.
    const QStringList x6 = {card("D/VID_1_00_001.insv", "the X6's video"),
                            card("D/VID_1_00_001_backup.wav", "its sound")};
    p = mediacopy::plan({take({x6[1]}, MediaItem::Kind::Audio), take(x6)}, dir);
    CHECK(p && p->takes.size() == 2 && p->files == 2);
    if (p && p->takes.size() == 2) {
        CHECK((places(p->takes[0], dir) == QStringList{"VID_1_00_001 3/VID_1_00_001.insv",
                                                       "VID_1_00_001 3/VID_1_00_001_backup.wav"}));
        CHECK(places(p->takes[1], dir) == QStringList{"=VID_1_00_001 3/VID_1_00_001_backup.wav"});
    }

    CHECK(!mediacopy::plan({take(ride)}, dir, [] { return false; }));
}

void testCopy()
{
    QTemporaryDir tmp;
    const QString dir = tmp.filePath("media");
    // More than one piece, so a copy can be stopped halfway.
    const QByteArray big(9 << 20, 'v');
    const QStringList files = {made(tmp.filePath("card/a.insv"), "first"),
                               made(tmp.filePath("card/b.insv"), big),
                               made(tmp.filePath("card/empty.lrv"), "")};
    const auto p = mediacopy::plan({take(files)}, dir);
    CHECK(p && p->bytes == big.size() + 5);
    if (!p)
        return;

    // Stopped in the second file: the first goes too, and the folder.
    QString error;
    CHECK(mediacopy::copyTake(
              p->takes[0], [&](qint64 bytes) { return bytes < 6 << 20; }, &error) ==
          Result::Stopped);
    CHECK(error.isEmpty());
    CHECK(!QFileInfo::exists(dir));

    // The whole of it: bytes, times, and the count going up to the total.
    qint64 last = 0;
    CHECK(mediacopy::copyTake(p->takes[0], [&](qint64 bytes) {
              CHECK(bytes >= last);
              last = bytes;
              return true;
          }) == Result::Done);
    CHECK(last == p->bytes);
    CHECK(contents(dir + "/b.insv") == big);
    CHECK(QFileInfo(dir + "/empty.lrv").size() == 0);
    CHECK(QDir(dir).entryList(QDir::Files | QDir::Hidden).size() == 3); // nothing half-written
    for (const char *name : {"/a.insv", "/b.insv", "/empty.lrv"})
        CHECK(QFileInfo(dir + QLatin1String(name)).lastModified() == kFilmed);
    for (const QString &f : files)
        CHECK(QFileInfo::exists(f) && QFileInfo(f).lastModified() == kFilmed);

    // A file gone since the plan: said which, what was there stays.
    const QStringList gone = {made(tmp.filePath("card/c.insv"), "third"),
                              made(tmp.filePath("card/d.insv"), "fourth")};
    const auto q = mediacopy::plan({take(gone)}, dir);
    QFile::remove(gone[1]);
    CHECK(q && mediacopy::copyTake(q->takes[0], {}, &error) == Result::ReadFailed);
    CHECK(error.contains("d.insv"));
    CHECK(!QFileInfo::exists(dir + "/c.insv") && QFileInfo::exists(dir + "/a.insv"));

    // Something put in the place since the plan isn't written over.
    const auto r = mediacopy::plan({take({gone[0]})}, dir);
    made(dir + "/c.insv", "someone else's");
    CHECK(r && mediacopy::copyTake(r->takes[0], {}, &error) != Result::Done);
    CHECK(contents(dir + "/c.insv") == "someone else's");

    // Nowhere to write.
    const auto s = mediacopy::plan({take({gone[0]})}, made(tmp.filePath("file"), "x") + "/media");
    CHECK(s && mediacopy::copyTake(s->takes[0], {}, &error) == Result::WriteFailed);
    CHECK(!error.isEmpty());

    // Taken back: only what was copied.
    auto t = p->takes[0];
    t.files[0].there = true;
    mediacopy::removeCopies(t);
    CHECK(QFileInfo::exists(dir + "/a.insv") && !QFileInfo::exists(dir + "/b.insv"));
}

} // namespace

int main()
{
    testInside();
    testSameFile();
    testPlan();
    testCopy();
    return modeltest::finish("media_copy_test");
}
