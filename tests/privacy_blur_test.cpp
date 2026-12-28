// src/ui/PrivacyBlur: a clip's privacy blur resolved against its source's
// plate scan -- the Privacy panel's status line, what blocks or warns about
// an export, the blur handed to the export, and what a right click on the
// picture finds and edits; and the scans going along with Save as. A
// synthetic scan in a temporary cache, no GPU.

#include "PrivacyBlur.h"

#include "PlaybackController.h"
#include "ProjectFiles.h"
#include "../core/ClipItem.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"
#include "../core/Timeline.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QTemporaryDir>

#include <climits>
#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

// A small quad around the direction (x, 0, 0), x = +1 or -1.
orbiscore::BlurQuad quadAround(float x)
{
    const float a = 0.05f;
    const float corners[4][3] = {{x, -a, a}, {x, a, a}, {x, a, -a}, {x, -a, -a}};
    orbiscore::BlurQuad q;
    for (int k = 0; k < 4; ++k) {
        const float n = std::sqrt(corners[k][0] * corners[k][0] + corners[k][1] * corners[k][1] +
                                  corners[k][2] * corners[k][2]);
        for (int i = 0; i < 3; ++i)
            q.corner[k][i] = corners[k][i] / n;
    }
    return q;
}

privacy::PlateScan makeScan(int64_t fromMs, int64_t toMs);

// Whether the frame before an in-point between two frames was looked at for
// plates: only then may the export show it.
void testBlurredFrom(const QString &dir)
{
    const QString source = dir + "/from.insv";
    {
        QFile f(source);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("not a real clip") > 0);
    }
    PrivacyBlur pb;
    pb.scans().setDirectory(dir);
    ClipItem c;
    c.sourcePath = source;
    c.trimInMs = 1010; // frames at 1000 and 1033
    c.trimOutMs = 2000;
    c.fps = 30.0;
    c.blurPlates = true;
    CHECK(pb.blurredFromMs(c) == 1010); // no scan
    c.plateScan = "from1";
    CHECK(pb.scans().store(source, c.plateScan, makeScan(1033, 2000))); // from the in-point
    CHECK(pb.blurredFromMs(c) == 1010);
    c.plateScan = "from2";
    CHECK(pb.scans().store(source, c.plateScan, makeScan(1000, 2000))); // a frame earlier
    CHECK(pb.blurredFromMs(c) <= 1000 && pb.blurredFromMs(c) > 967);
    // A scan starts there itself now.
    CHECK(PrivacyBlur::lookFromMs(c, c.trimInMs) == pb.blurredFromMs(c));
    CHECK(PrivacyBlur::lookFromMs(c, 10) == 0);

    // By hand: a plate followed back to the clip's first frame, not past it.
    privacy::BlurAddition a;
    for (const int64_t t : {1033, 1067}) {
        privacy::BlurAddition::Frame f;
        f.tMs = t;
        a.frames.push_back(f);
    }
    c.blurAdditions = {a};
    CHECK(pb.blurredFromMs(c) == 1010);
    privacy::BlurAddition::Frame before;
    before.tMs = 1000;
    c.blurAdditions[0].frames.insert(c.blurAdditions[0].frames.begin(), before);
    CHECK(pb.blurredFromMs(c) < 1010);
    c.blurAdditions[0].frames.erase(c.blurAdditions[0].frames.begin(),
                                    c.blurAdditions[0].frames.begin() + 2);
    c.blurAdditions[0].frames[0].tMs = 1500; // first seen later in the clip
    CHECK(pb.blurredFromMs(c) < 1010);
}

// A scan of [fromMs, toMs] at 30 fps with one plate (track 1) at +x.
privacy::PlateScan makeScan(int64_t fromMs, int64_t toMs)
{
    privacy::PlateScan s;
    s.fps = 30.0;
    s.plates = 1;
    for (double t = fromMs; t <= toMs + 0.5; t += 1000.0 / 30.0) {
        privacy::ScanFrame f;
        f.tMs = std::llround(t);
        privacy::BlurRegion r;
        r.quad = quadAround(1.0f);
        r.kind = privacy::RegionKind::Detected;
        r.track = 1;
        f.regions.push_back(r);
        s.frames.push_back(f);
    }
    s.spans.push_back({s.frames.front().tMs, s.frames.back().tMs});
    return s;
}

size_t quadsAt(const stitch::BlurQuadsFn &fn, int64_t ms)
{
    std::vector<orbiscore::BlurQuad> out;
    if (fn)
        fn(ms, out);
    return out.size();
}

const float kAtPlate[3] = {1.0f, 0.0f, 0.0f};
const float kAway[3] = {-1.0f, 0.0f, 0.0f};

void testScanAndRemovals(const QString &dir)
{
    const QString source = dir + "/a.insv";
    {
        QFile f(source);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("not a real clip") > 0);
    }
    PrivacyBlur pb;
    pb.scans().setDirectory(dir);

    ClipItem c;
    c.sourcePath = source;
    c.trimInMs = 1000;
    c.trimOutMs = 2000;
    c.fps = 30.0;
    c.blurPlates = true;
    c.plateScan = "k1";

    // Nothing scanned: the blur is on but the export is refused.
    CHECK(pb.status(c) == "Not scanned yet. Exports with the blur on are refused until it is.");
    CHECK(pb.blocker(c, c.trimInMs, c.trimOutMs).contains("hasn't been scanned"));
    CHECK(!pb.blurFor(c));
    CHECK(pb.hitAt(c, 1500, kAtPlate, true).added < 0 && !pb.hitAt(c, 1500, kAtPlate, true).region);

    // Part of the clip scanned.
    CHECK(pb.scans().store(source, c.plateScan, makeScan(1000, 1500)));
    CHECK(pb.status(c).startsWith("Partly scanned."));
    CHECK(pb.blocker(c, c.trimInMs, c.trimOutMs).contains("only part"));
    CHECK(pb.blocker(c, 1000, 1400).isEmpty()); // a screenshot in the scanned part

    // All of it.
    CHECK(pb.scans().store(source, c.plateScan, makeScan(1500, 2000)));
    CHECK(pb.status(c) == "Scanned: plates on 30 of 30 frames.");
    CHECK(pb.blocker(c, c.trimInMs, c.trimOutMs).isEmpty());
    CHECK(quadsAt(pb.blurFor(c), 1500) == 1);
    c.blurPlates = false;
    CHECK(!pb.blurFor(c)); // the scan is only applied with the blur on
    CHECK(pb.blocker(c, c.trimInMs, c.trimOutMs).isEmpty());
    CHECK(!pb.hitAt(c, 1500, kAtPlate, false).region); // nothing shown to point at
    c.blurPlates = true;

    // The right click finds the plate's track, not the empty sky.
    PrivacyBlur::Hit hit = pb.hitAt(c, 1500, kAtPlate, false);
    CHECK(hit.added < 0 && hit.region && !hit.removed); // its track: merge() renumbers
    CHECK(!pb.hitAt(c, 1500, kAway, false).region);

    // Remove the track: gone from the blur, found again only with the
    // outlines on, and restored.
    const auto removed = pb.withRemoved(c, hit.track, INT64_MIN);
    CHECK(removed && removed->size() == 1);
    CHECK(!pb.withRemoved(c, 7, INT64_MIN)); // no such track
    if (removed)
        c.blurRemovals = *removed;
    CHECK(quadsAt(pb.blurFor(c), 1500) == 0);
    CHECK(!pb.hitAt(c, 1500, kAtPlate, false).region);
    hit = pb.hitAt(c, 1500, kAtPlate, true);
    CHECK(hit.region && hit.removed);
    const auto restored = pb.withRestored(c, hit.track, 1500);
    CHECK(restored && restored->empty());

    // Stale: the scan was made in the corrected stitch (stabilization on),
    // and the clip's stabilization is off.
    c.blurRemovals.clear();
    CHECK(pb.staleness(c, c.trimInMs, c.trimOutMs, false)
              .startsWith("The plate scan was made with the stabilization on"));
    CHECK(pb.staleness(c, c.trimInMs, c.trimOutMs, true).startsWith("“a.insv”: "));
    c.stabilization.mode = orbiscore::StabMode::HorizonLock;
    CHECK(pb.staleness(c, c.trimInMs, c.trimOutMs, false).isEmpty());

    // No scan for another source.
    ClipItem other = c;
    other.sourcePath = dir + "/missing.insv";
    CHECK(!pb.withRemoved(other, 1, INT64_MIN) && !pb.withRestored(other, 1, 1500));
}

void testHandBlurs(const QString &dir)
{
    PrivacyBlur pb; // no scan for this source
    pb.scans().setDirectory(dir);
    ClipItem c;
    c.sourcePath = "/nonexistent/b.insv";
    c.trimInMs = 0;
    c.trimOutMs = 1000;
    c.fps = 30.0;
    privacy::BlurAddition a;
    for (int64_t t = 0; t <= 300; t += 33) {
        privacy::BlurAddition::Frame f;
        f.tMs = t;
        const orbiscore::BlurQuad q = quadAround(1.0f);
        std::copy(&q.corner[0][0], &q.corner[0][0] + 12, &f.corner[0][0]);
        a.frames.push_back(f);
    }
    c.blurAdditions = {a};

    // Applied with the scan's blur off too.
    CHECK(quadsAt(pb.blurFor(c), 99) == 1);
    CHECK(quadsAt(pb.blurFor(c), 600) == 0);
    CHECK(pb.status(c) == "Not scanned yet. 1 plate blurred by hand.");
    c.blurAdditions.push_back(a);
    CHECK(pb.status(c) == "Not scanned yet. 2 plates blurred by hand.");
    c.blurAdditions.pop_back();

    const PrivacyBlur::Hit hit = pb.hitAt(c, 99, kAtPlate, false);
    CHECK(hit.added == 0 && !hit.region);
    CHECK(pb.hitAt(c, 99, kAway, false).added < 0);

    // "Remove this blur from here on" keeps the frames before; "Remove this
    // blur" drops it.
    const auto cut = PrivacyBlur::cutAddition(c, 0, 99 - 1); // the playhead on the frame at 99
    CHECK(cut.size() == 1 && cut[0].frames.size() == 3 && cut[0].frames.back().tMs == 66);
    CHECK(PrivacyBlur::cutAddition(c, 0, INT64_MIN).empty());
    CHECK(PrivacyBlur::cutAddition(c, 5, 0) == c.blurAdditions); // out of range: unchanged

    // Followed in the corrected stitch; the clip's stabilization is off.
    CHECK(pb.staleness(c, 0, 1000, false)
              .startsWith("1 plate blurred by hand was followed with the stabilization on"));
    CHECK(pb.staleness(c, 500, 1000, false).isEmpty()); // not in that range
}

// Each clip has its own scan: a duplicate of an unscanned clip isn't
// scanned along with it, nor rescanned when it is, and its blur in playback
// is its own, as in the export. A duplicate of a scanned clip shares the
// scan until one of them is scanned again.
void testPerClip(const QString &dir)
{
    const QString source = dir + "/d.insv";
    {
        QFile f(source);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("not a real clip, still") > 0);
    }
    PrivacyBlur pb;
    pb.scans().setDirectory(dir);

    Timeline t;
    const int first = t.appendClip(source, 1000, 30.0);
    const int copy = t.duplicateClip(first);
    CHECK(first && copy && first != copy);

    // The first scanned with the stabilization off, the copy with it on.
    privacy::PlateScan off = makeScan(0, 1000);
    off.spans[0].timing = privacy::StitchTiming::Uncorrected;
    const QString offKey = PlateScanCache::newKey();
    CHECK(pb.scans().store(source, offKey, off));
    t.setClipPlateScan(first, offKey);
    CHECK(pb.scanOf(*t.clipById(first)) && !pb.scanOf(*t.clipById(copy)));
    CHECK(pb.status(*t.clipById(copy)) == "Not scanned yet.");
    t.setClipBlurPlates(first, true);
    t.setClipBlurPlates(copy, true);
    const QString onKey = PlateScanCache::newKey();
    CHECK(onKey != offKey);
    CHECK(pb.scans().store(source, onKey, makeScan(0, 1000)));
    t.setClipPlateScan(copy, onKey);
    CHECK(pb.staleness(*t.clipById(first), 0, 1000, false).isEmpty()); // still its own
    t.setClipStabilization(copy, [] {
        orbiscore::StabConfig s;
        s.mode = orbiscore::StabMode::HorizonLock;
        return s;
    }());
    CHECK(pb.staleness(*t.clipById(copy), 0, 1000, false).isEmpty());

    // Playback: only the clip with the blur on is blurred.
    t.setClipBlurPlates(copy, false);
    PlaybackController controller;
    pb.pushTo(controller, t, {}, false);
    CHECK(quadsAt(controller.blurQuads(first), 500) == 1);
    CHECK(!controller.blurQuads(copy));

    // A duplicate of the scanned clip has its scan.
    const int again = t.duplicateClip(first);
    CHECK(t.clipById(again)->plateScan == offKey && pb.scanOf(*t.clipById(again)));
}

// Save as into a new project folder takes the clips' plate scans along
// (they take minutes to redo), leaving one the new folder has alone.
void testScansFollowSaveAs(const QString &dir)
{
    const QString source = dir + "/c.insv";
    {
        QFile f(source);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("not a real clip either") > 0);
    }
    const QString oldFile = projectfolder::create(dir, "Old");
    const QString newFile = projectfolder::create(dir, "New");
    CHECK(!oldFile.isEmpty() && !newFile.isEmpty());
    PlateScanCache old;
    old.setDirectory(projectfolder::cacheDir(oldFile));
    CHECK(old.store(source, "k1", makeScan(0, 1000)));

    for (const char *key : {"undone", "redone"})
        CHECK(old.store(source, key, makeScan(0, 1000)));
    // One the disk had no room for: a folder stands where it would go.
    const QString blocked =
        PlateScanCache::diskPathIn(projectfolder::cacheDir(oldFile), source, "unwritten") + ".part";
    CHECK(QDir().mkpath(blocked));
    CHECK(!old.store(source, "unwritten", makeScan(0, 1000)));

    Project p;
    Timeline *t = p.timeline();
    const auto step = [&p] { p.commitPendingUndoPoint(); };
    const int gone = t->appendClip(source, 10000, 30.0);
    t->setClipPlateScan(gone, "undone");
    step();
    t->removeClip(gone);
    t->setClipPlateScan(t->appendClip(source, 10000, 30.0), "k1");
    t->setClipPlateScan(t->appendClip(source, 10000, 30.0), "unwritten");
    step();
    t->setClipPlateScan(t->appendClip(source, 10000, 30.0), "redone");
    step();
    p.undo();
    CHECK(p.canUndo() && p.canRedo() && p.modified());
    CHECK(p.save(oldFile));
    t->setClipSpeed(t->clipAt(0).id, 2.0);
    step(); // (drops the redo step: made again below)
    t->setClipPlateScan(t->appendClip(source, 10000, 30.0), "redone");
    step();
    p.undo();
    const auto keys = [&] {
        QStringList k;
        for (int i = 0; i < t->count(); ++i)
            k << t->clipAt(i).plateScan;
        return k;
    };
    const QStringList now = keys();

    // No room for a scan there: refused, the project where it was.
    QString error;
    const QString plates = projectfolder::cacheDir(newFile) + "/plates";
    {
        QFile f(plates);
        CHECK(f.open(QIODevice::WriteOnly));
    }
    CHECK(!ProjectFiles::saveInto(p, old, newFile, &error));
    CHECK(error.contains("c.insv"));
    CHECK(!QFile::exists(newFile) && p.filePath() == oldFile && p.modified());
    CHECK(keys() == now && p.canUndo() && p.canRedo());
    CHECK(QFile::remove(plates));

    CHECK(ProjectFiles::saveInto(p, old, newFile, &error));
    CHECK(p.filePath() == newFile && !p.modified() && keys() == now);
    PlateScanCache copied;
    copied.setDirectory(projectfolder::cacheDir(newFile));
    for (const char *key : {"k1", "unwritten", "undone", "redone"})
        CHECK(copied.get(source, key) && copied.get(source, key)->covers(0, 1000));
    CHECK(!copied.get(source, "k2"));
}

// A scan goes along to a file moved, and to a copy whose time isn't the
// original's (a disk that keeps it to the two seconds).
void testScanCarriedOver(const QString &dir)
{
    const auto at = [&](const char *name) { return dir + "/carry/" + name; };
    QDir().mkpath(dir + "/carry");
    {
        QFile f(at("a.insv"));
        CHECK(f.open(QIODevice::WriteOnly) && f.write("a clip") > 0);
    }
    PlateScanCache scans;
    scans.setDirectory(dir + "/carry/cache");
    CHECK(scans.store(at("a.insv"), "k", makeScan(0, 1000)));
    CHECK(QFile::copy(at("a.insv"), at("copy.insv")));
    {
        QFile f(at("copy.insv"));
        CHECK(f.open(QIODevice::ReadWrite) &&
              f.setFileTime(QFileInfo(at("a.insv")).lastModified().addSecs(-1),
                            QFileDevice::FileModificationTime));
    }
    CHECK(scans.carryOver(at("a.insv"), at("copy.insv"), "k"));
    CHECK(scans.get(at("copy.insv"), "k") && scans.get(at("a.insv"), "k"));
    CHECK(QFile::rename(at("a.insv"), at("moved.insv")));
    CHECK(scans.carryOver(at("a.insv"), at("moved.insv"), "k"));
    CHECK(scans.get(at("moved.insv"), "k"));
}

// Saved as another project, or duplicated, while the media is away (a drive
// not plugged in): the scans go along and are found once it's back, without
// opening the project again -- also of media inside the first project's own
// folder, whose scans go by the path in there.
void testScansOfMediaAway(const QString &dir)
{
    const QString oldFile = projectfolder::create(dir, "Home");
    const QString outside = dir + "/drive/o.insv";
    const QString inside = QFileInfo(oldFile).absolutePath() + "/media/i.insv";
    for (const QString &path : {outside, inside}) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(path.toUtf8()) > 0);
    }
    PlateScanCache old;
    old.setDirectory(projectfolder::cacheDir(oldFile));
    Project p;
    Timeline *t = p.timeline();
    // The last without a key, as before scans were per clip.
    const QStringList keys{"scan", "unwritten", ""};
    for (const QString &source : {outside, inside})
        for (const QString &key : keys) {
            const QString k = key.isEmpty() ? key : key + (source == inside ? "-i" : "-o");
            const bool blocked = key == "unwritten";
            if (blocked)
                CHECK(QDir().mkpath(old.diskPath(source, k) + ".part"));
            CHECK(old.store(source, k, makeScan(0, 1000)) == !blocked);
            t->setClipPlateScan(t->appendClip(source, 10000, 30.0), k);
        }
    CHECK(p.save(oldFile));

    const auto found = [&](const PlateScanCache::Scan &scan) {
        return scan && scan->covers(0, 1000);
    };
    const auto away = [&](bool gone) {
        for (const QString &path : {outside, inside})
            CHECK(gone ? QFile::rename(path, path + ".away") : QFile::rename(path + ".away", path));
    };
    away(true);
    QString error;
    const QString savedAs = projectfolder::create(dir, "Home as");
    CHECK(ProjectFiles::saveInto(p, old, savedAs, &error));
    const QString duplicate = projectfolder::duplicate(oldFile, "Home copy", &error);
    CHECK(!duplicate.isEmpty());
    for (const QString &file : {savedAs, duplicate}) {
        PlateScanCache c;
        c.setDirectory(projectfolder::cacheDir(file));
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < t->count(); ++i) {
                const ClipItem &clip = t->clipAt(i);
                const PlateScanCache::Scan scan = c.get(clip.sourcePath, clip.plateScan);
                // (A duplicate is made from the disk.)
                const bool has = file == savedAs || !clip.plateScan.startsWith("unwritten");
                if (found(scan) != (pass == 1 && has))
                    std::printf("  %s, %s: scan \"%s\" %s\n", qPrintable(file),
                                qPrintable(clip.sourcePath), qPrintable(clip.plateScan),
                                scan ? "found" : "not found");
                CHECK(found(scan) == (pass == 1 && has));
            }
            away(pass == 1); // back after the first look, away again for the next project
        }
    }
    away(false);

    // Duplicated with the media there all along.
    const QString another = projectfolder::duplicate(oldFile, "Home again", &error);
    PlateScanCache present;
    present.setDirectory(projectfolder::cacheDir(another));
    CHECK(found(present.get(outside, "scan-o")) && found(present.get(inside, "scan-i")));

    // Another file in its place isn't what was scanned.
    CHECK(QFile::remove(outside));
    {
        QFile f(outside);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("a different clip") > 0);
    }
    PlateScanCache c;
    c.setDirectory(projectfolder::cacheDir(savedAs));
    CHECK(!c.get(outside, "scan-o"));
}

// The scans of media inside a project folder stay its own when the folder is
// renamed in the library or moved elsewhere; a source outside keeps its scan
// by its absolute path. A scan named by the absolute path, as the builds
// before named every one, is still found (and renamed) where it was made.
void testScansFollowRename(const QString &dir)
{
    const QString file = projectfolder::create(dir, "Ride");
    CHECK(!file.isEmpty() && Project().save(file));
    const QString folder = QFileInfo(file).absolutePath();
    auto write = [](const QString &path, const QByteArray &bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) > 0);
    };
    write(folder + "/media/inside.insv", "a clip kept in the project folder");
    write(folder + "/media/legacy.insv", "one scanned by an older build");
    const QString outside = dir + "/outside.insv";
    write(outside, "a clip kept elsewhere");

    {
        PlateScanCache c;
        c.setDirectory(projectfolder::cacheDir(file));
        CHECK(c.store(folder + "/media/inside.insv", "in", makeScan(0, 1000)));
        CHECK(c.store(outside, "out", makeScan(0, 1000)));
        // The older name: the hash of the absolute path, size and mtime.
        const QString legacySource = folder + "/media/legacy.insv";
        CHECK(c.store(legacySource, "old", makeScan(0, 1000)));
        const QFileInfo fi(legacySource);
        const QByteArray id = (fi.absoluteFilePath() + '|' + QString::number(fi.size()) + '|' +
                               QString::number(fi.lastModified().toMSecsSinceEpoch()))
                                  .toUtf8();
        const QString legacy =
            projectfolder::cacheDir(file) + "/plates/" +
            QString::fromLatin1(QCryptographicHash::hash(id, QCryptographicHash::Sha1).toHex()) +
            "-old.scan";
        CHECK(legacy != c.diskPath(legacySource, "old"));
        CHECK(QFile::rename(c.diskPath(legacySource, "old"), legacy));
        PlateScanCache fresh;
        fresh.setDirectory(projectfolder::cacheDir(file));
        CHECK(fresh.get(legacySource, "old") && fresh.get(legacySource, "old")->covers(0, 1000));
        CHECK(!QFile::exists(legacy) && QFile::exists(fresh.diskPath(legacySource, "old")));
    }

    // Renamed in the library.
    QString err;
    const QString renamed = projectfolder::rename(file, "Trip", &err);
    CHECK(!renamed.isEmpty());
    QString moved = QFileInfo(renamed).absolutePath();
    for (int pass = 0; pass < 2; ++pass) {
        PlateScanCache c;
        c.setDirectory(projectfolder::cacheDir(moved + "/Trip.orp"));
        const QString inside = moved + "/media/inside.insv";
        CHECK(c.get(inside, "in") && c.get(inside, "in")->covers(0, 1000));
        CHECK(c.get(moved + "/media/legacy.insv", "old"));
        CHECK(c.get(outside, "out") && c.get(outside, "out")->covers(0, 1000));
        // Then moved out of the library, the way a file manager would.
        if (pass == 0) {
            QDir().mkpath(dir + "/elsewhere");
            CHECK(QDir().rename(moved, dir + "/elsewhere/Trip"));
            moved = dir + "/elsewhere/Trip";
        }
    }
}

// Saving prunes the scans no clip names; the key-less ones from before
// per-clip scans stay, and an empty folder (the shared user cache) is left.
void testPrune(const QString &dir)
{
    const QString source = dir + "/e.insv";
    {
        QFile f(source);
        CHECK(f.open(QIODevice::WriteOnly) && f.write("nor this") > 0);
    }
    const QString cache = dir + "/prune";
    PlateScanCache c;
    c.setDirectory(cache);
    for (const QString key : {"kept", "gone", ""})
        CHECK(c.store(source, key, makeScan(0, 500)));
    CHECK(PlateScanCache::prune(QString(), {}) == 0);
    CHECK(PlateScanCache::prune(cache, {"kept"}) == 1);
    CHECK(QFile::exists(c.diskPath(source, "kept")) && QFile::exists(c.diskPath(source, "")));
    CHECK(!QFile::exists(c.diskPath(source, "gone")));
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    testScanAndRemovals(tmp.path());
    testBlurredFrom(tmp.path());
    testHandBlurs(tmp.path());
    testScansFollowSaveAs(tmp.path());
    testScansOfMediaAway(tmp.path());
    testScanCarriedOver(tmp.path());
    testScansFollowRename(tmp.path());
    testPerClip(tmp.path());
    testPrune(tmp.path());
    if (g_failures == 0)
        std::printf("privacy_blur_test: all checks passed\n");
    else
        std::printf("privacy_blur_test: %d check(s) failed\n", g_failures);
    return g_failures;
}
