#pragma once

// What the edit-model tests (clip_item_test, timeline_test, ...) share: the
// src/core headers, CHECK, which counts failures, and a few helpers that
// build clips. Each test's main() ends with `return modeltest::finish(name)`:
// the exit code is the failure count.

#include "Autosave.h"
#include "ClipItem.h"
#include "MediaPool.h"
#include "Project.h"
#include "ProjectFolder.h"
#include "ProjectLibrary.h"
#include "Timeline.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>

namespace modeltest {

inline int g_failures = 0;

inline int finish(const char *name)
{
    if (g_failures == 0)
        std::printf("%s: all checks passed\n", name);
    else
        std::printf("%s: %d check(s) failed\n", name, g_failures);
    return g_failures;
}

} // namespace modeltest

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++modeltest::g_failures;                                                               \
        }                                                                                          \
    } while (0)

inline void writeFile(const QString &path, const QByteArray &data = QByteArrayLiteral("x"))
{
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write(data);
    f.close();
}

// A second mic stream linked to its video clip, as the clip's own sound is.
inline int addLinkedMic(Timeline &tl, int trackId, int videoId)
{
    const ClipItem *v = tl.clipById(videoId);
    TrackClip a;
    a.sourcePath = v->sourcePath;
    a.sourceDurationMs = v->sourceDurationMs;
    a.stream = 1;
    a.trimInMs = v->trimInMs;
    a.trimOutMs = v->trimOutMs;
    a.speed = v->speed;
    a.linkedClipId = videoId;
    return tl.insertTrackClip(trackId, a);
}

// v8: video tracks round-trip through the .orp.
// An overlay's sound on audio track `trackId`, linked to it (as
// Timeline::addOverlaySound does on the overlay's own audio track).
inline int addOverlayAudio(Timeline &tl, int trackId, int overlayId)
{
    const TrackClip *o = tl.trackClipById(overlayId);
    TrackClip a;
    a.sourcePath = o->sourcePath;
    a.sourceDurationMs = o->sourceDurationMs;
    a.startMs = o->startMs;
    a.trimInMs = o->trimInMs;
    a.trimOutMs = o->trimOutMs;
    a.linkedClipId = overlayId;
    return tl.insertTrackClip(trackId, a);
}

// The stitch settings of the 360 file at `path` changed as the Stitching
// panel changes them: on the file (MediaItem::stitch), which the project
// puts on its clips. What isn't named stays.
inline void setFileStitch(Project &p, const QString &path,
                          stitch::PreviewStitchConfig::LensGuard guard,
                          stitch::PreviewStitchConfig::Method method,
                          const std::optional<stitch::LensCalibration> &calibration)
{
    SourceStitch s = p.fileStitch(path);
    s.lensGuard = guard;
    s.stitchMethod = method;
    s.lensCalibration = calibration;
    p.mediaPool()->setStitch(path, s);
}
inline void setFileSeamColourBlend(Project &p, const QString &path, bool on)
{
    SourceStitch s = p.fileStitch(path);
    s.seamColourBlend = on;
    p.mediaPool()->setStitch(path, s);
}
inline void setFileSeamFlow(Project &p, const QString &path, bool on)
{
    SourceStitch s = p.fileStitch(path);
    s.seamFlow = on;
    p.mediaPool()->setStitch(path, s);
}

// The same on a bare timeline's clips of `path` (Timeline::setSourceStitch),
// for a test of the timeline alone.
inline void setClipsStitch(Timeline &tl, const QString &path,
                           stitch::PreviewStitchConfig::LensGuard guard,
                           stitch::PreviewStitchConfig::Method method,
                           const std::optional<stitch::LensCalibration> &calibration)
{
    SourceStitch s;
    for (int i = 0; i < tl.count(); ++i)
        if (tl.clipAt(i).sourcePath == path) {
            s = tl.clipAt(i).sourceStitch;
            break;
        }
    s.lensGuard = guard;
    s.stitchMethod = method;
    s.lensCalibration = calibration;
    tl.setSourceStitch(path, s);
}

// Every 360 file on the old stitcher, for a test of another feature's
// format version: a new clip's new stitcher saves as kStitchFormatVersion.
// Set on the files (MediaItem::stitch), as the Stitching panel sets them.
inline void useOldStitcher(Project &p)
{
    for (int i = 0; i < p.timeline()->count(); ++i) {
        const ClipItem &c = p.timeline()->clipAt(i);
        if (c.flat || c.sourceStitch.stitchMethod != stitch::PreviewStitchConfig::Method::New)
            continue;
        SourceStitch s = c.sourceStitch;
        s.stitchMethod = stitch::PreviewStitchConfig::Method::DepthSeam;
        p.mediaPool()->setStitch(c.sourcePath, s);
    }
}
