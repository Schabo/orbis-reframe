// Project and its files: the .orp JSON round trip (clips, tracks, overlays),
// converting older projects, undo / redo, the export bitrate, autosave and
// recovery, measurements written in place, project folders, the library,
// project summaries and the media pool.
// Standalone (no event loop: same-thread signals fire inside emit); the
// exit code is the failure count.

#include "support/ModelTest.h"

#include "Sharpen.h"
#include "TitleClock.h"
#include "LensCalibrationStore.h"
#include "ProjectLock.h"

#include <QCoreApplication>
#include <atomic>
#include <thread>
#include <QProcess>
#include <QSysInfo>
#include <QStandardPaths>

namespace {

void testProjectJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString projDir = tmp.path();
    QDir().mkpath(projDir + "/media");
    const QString insideSrc = QDir::cleanPath(projDir + "/media/clip_a.insv");
    writeFile(insideSrc);

    QTemporaryDir tmp2; // a source that lives outside the project dir
    CHECK(tmp2.isValid());
    const QString outsideSrc = QDir::cleanPath(tmp2.path() + "/clip_b.insv");
    writeFile(outsideSrc);

    const QString projFile = projDir + "/show.orp";

    // build + save
    {
        Project p;
        CHECK(!p.modified());
        const int a = p.timeline()->appendClip(insideSrc, 10000, 30.0, 1920, 960, 2);
        p.timeline()->appendClip(outsideSrc, 6000, 25.0, 0, 0, 1);
        CHECK(p.modified()); // an edit dirtied it
        p.timeline()->setClipTrimIn(a, 1000);
        p.timeline()->setClipTrimOut(a, 8000);
        p.timeline()->upsertClipReframeKey(a, 2000, {0.5f, -0.25f, 0.1f, 1.1f});
        p.timeline()->upsertClipReframeKey(a, 5000, {1.5f, 0.0f, 0.0f, 0.9f});
        p.timeline()->setClipReframeEase(a, 3000, keytrack::Ease::Out); // 2000's segment
        { // Audio panel: the camera mic's clip (stream 1 of 2)
            const Track *cam =
                p.timeline()->trackById(p.timeline()->streamTrackId(Track::Role::CameraMic));
            CHECK(cam && cam->clips.size() == 2);
            if (cam && !cam->clips.isEmpty()) {
                const int mic = cam->clips.first().id;
                p.timeline()->setAudioClipLevel(mic, -4.5, true);
                p.timeline()->setAudioClipNoise(mic, {orbiscore::NoiseMode::MotorcycleWind, 0.5f});
            }
        }
        ColorGrade grade;
        grade.exposureEv = -1.5f;
        grade.contrast = 25.0f;
        grade.saturation = -30.0f;
        grade.temperature = 15.0f;
        p.timeline()->setClipColor(a, grade);              // Colour panel
        p.timeline()->setClipBlurPlates(a, true);          // Privacy panel
        p.timeline()->setClipPlateScan(a, "3f9c0a7d21be"); // its scan
        {
            privacy::BlurRemoval rm; // a blur track removed by hand
            rm.fromMs = 3000;
            rm.toMs = 3100;
            rm.wholeTrack = false;
            rm.path = {{3000, {0.0f, -0.6f, 0.8f}}, {3100, {0.1f, -0.6f, 0.79f}}};
            p.timeline()->setClipBlurRemovals(a, {rm});
            privacy::BlurAddition add; // a plate blurred by hand
            privacy::BlurAddition::Frame f;
            f.tMs = 4000;
            f.kind = 2;
            for (int k = 0; k < 4; ++k)
                for (int i = 0; i < 3; ++i)
                    f.corner[k][i] = 0.1f * k + 0.01f * i;
            add.frames = {f};
            f.tMs = 4033;
            add.frames.push_back(f);
            add.timing = privacy::StitchTiming::Uncorrected; // followed with the stabilization off
            p.timeline()->setClipBlurAdditions(a, {add});
        }
        p.timeline()->setClipSpeed(a, 0.5);
        p.timeline()->setSourceSyncAdjust(insideSrc, -3.1); // sync fine-tune
        p.timeline()->setSourceSeamCorrection(insideSrc,
                                              {{-0.55, 0.05, -0.05}, {0.0012, -0.0004}, 0.9992},
                                              2); // seam fine-tune
        CHECK(p.modified());

        stitch::PreviewStitchConfig sc;
        sc.width = 2560;
        sc.height = 1280;
        p.setPreviewStitch(sc); // the preview's part; lens guards are per clip

        CHECK(p.previewStitch().width == 2560);
        CHECK(p.previewStitch() == sc);

        orbiscore::StabConfig stab = orbiscore::StabConfig::preset(orbiscore::StabMode::Custom);
        stab.windowYawSec = 0.7f;
        stab.windowRollSec = 1.3f;
        stab.horizonLockAmount = 0.25f;
        stab.horizonGain = 0.6f;
        stab.rollOffsetRad = 0.05f;
        stab.accelLowPassHz = 1.5f;
        stab.autoLevel = false;
        p.timeline()->setClipStabilization(a, stab); // Stabilization panel
        CHECK(p.timeline()->clipById(a)->stabilization == stab);
        CHECK(p.timeline()->clipAt(1).stabilization == orbiscore::StabConfig{}); // per clip

        OutputSettings out; // Project Settings panel
        out.aspect = OutputSettings::Aspect::Portrait9x16;
        out.width = 1080;
        out.height = 1920;
        out.fps = 25.0;
        out.tenBit = true;
        p.setOutput(out);
        CHECK(p.output() == out);
        p.timeline()->setTrackAudio(p.timeline()->streamTrackId(Track::Role::ExternalMic), 0.0,
                                    true); // the external mic track's "M"

        QString err;
        CHECK(p.save(projFile, &err));
        CHECK(err.isEmpty());
        CHECK(!p.modified()); // save clears the flag
        CHECK(p.filePath() == projFile);
    }

    // in-dir source stored relative, out-of-dir source stored absolute
    {
        QFile f(projFile);
        CHECK(f.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(f.readAll());
        CHECK(text.contains(QStringLiteral("\"media/clip_a.insv\"")));
        CHECK(text.contains(QStringLiteral("\"%1\"").arg(outsideSrc)));
    }

    // load into a fresh project and compare
    {
        Project p;
        QString err;
        CHECK(p.load(projFile, &err));
        CHECK(err.isEmpty());
        CHECK(!p.modified());
        CHECK(p.filePath() == projFile);

        Timeline *tl = p.timeline();
        CHECK(tl->count() == 2);

        const ClipItem &a = tl->clipAt(0);
        CHECK(a.sourcePath == insideSrc); // relative -> resolved back to abs
        CHECK(!a.mediaMissing);
        CHECK(a.sourceDurationMs == 10000);
        CHECK(a.trimInMs == 1000 && a.trimOutMs == 8000);
        CHECK(a.sourceWidth == 1920 && a.sourceHeight == 960);
        CHECK(a.reframe.count() == 2);
        CHECK(a.reframe.keys()[0].timeMs == 2000);
        CHECK(a.reframe.keys()[0].pose.yaw > 0.49f && a.reframe.keys()[0].pose.yaw < 0.51f);
        CHECK(a.reframe.keys()[0].pose.roll > 0.09f && a.reframe.keys()[0].pose.roll < 0.11f);
        CHECK(a.reframe.keys()[1].pose.roll == 0.0f); // key 2 authored with roll 0
        CHECK(a.reframe.keys()[1].pose.fov == 0.9f);  // exactly: saved as a double
        CHECK(a.reframe.keys()[1].pose.distortionIsAuto());
        CHECK(a.reframe.keys()[0].ease == keytrack::Ease::Out);
        CHECK(a.reframe.keys()[1].ease == keytrack::kNewKeyEase); // the last key's too
        // The stream tracks round-trip: roles, order, mute, the clips' links
        // and the Audio panel's level / noise.
        const int camId = tl->streamTrackId(Track::Role::CameraMic);
        const int airId = tl->streamTrackId(Track::Role::ExternalMic);
        CHECK(camId && airId && tl->trackIndexOfId(camId) == 0 && tl->trackIndexOfId(airId) == 1);
        if (camId && airId) {
            const Track &cam = *tl->trackById(camId);
            const Track &air = *tl->trackById(airId);
            CHECK(cam.name == QLatin1String("Camera mic") && !cam.muted);
            CHECK(air.name == QLatin1String("External mic") && air.muted && air.clips.size() == 1);
            CHECK(cam.clips.size() == 2);
            if (cam.clips.size() == 2) {
                const TrackClip &m = cam.clips[0];
                CHECK(m.linkedClipId == a.id && m.stream == 1);
                CHECK(m.gainDb == -4.5 && m.muted);
                CHECK(m.noise.mode == orbiscore::NoiseMode::MotorcycleWind &&
                      m.noise.strength == 0.5f);
                CHECK(cam.clips[1].linkedClipId == tl->clipAt(1).id && cam.clips[1].stream == 0);
                CHECK(cam.clips[1].noise == orbiscore::NoiseReduction{} && !cam.clips[1].muted);
            }
        }
        CHECK(a.speed == 0.5);
        CHECK(a.color.exposureEv == -1.5f && a.color.contrast == 25.0f); // Colour panel
        CHECK(a.color.saturation == -30.0f && a.color.temperature == 15.0f);

        const ClipItem &b = tl->clipAt(1);
        CHECK(b.sourcePath == outsideSrc);
        CHECK(b.trimOutMs == 6000);
        CHECK(b.color == ColorGrade{});       // never touched -- defaults
        CHECK(a.blurPlates && !b.blurPlates); // privacy blur
        CHECK(a.plateScan == "3f9c0a7d21be" && b.plateScan.isEmpty());
        CHECK(a.blurRemovals.size() == 1 && b.blurRemovals.empty());
        CHECK(a.blurAdditions.size() == 1 && b.blurAdditions.empty());
        if (a.blurAdditions.size() == 1) {
            const auto &fr = a.blurAdditions[0].frames;
            CHECK(fr.size() == 2 && fr[0].tMs == 4000 && fr[1].tMs == 4033 && fr[0].kind == 2);
            CHECK(fr.size() == 2 && std::abs(fr[1].corner[3][2] - (0.1f * 3 + 0.01f * 2)) < 1e-6f);
            CHECK(a.blurAdditions[0].timing == privacy::StitchTiming::Uncorrected);
        }
        if (a.blurRemovals.size() == 1) {
            const privacy::BlurRemoval &rm = a.blurRemovals[0];
            CHECK(rm.fromMs == 3000 && rm.toMs == 3100 && !rm.wholeTrack && rm.path.size() == 2);
            CHECK(rm.path.size() == 2 && rm.path[1].tMs == 3100 && rm.path[1].dir[0] == 0.1f &&
                  rm.path[1].dir[2] == 0.79f);
        }
        CHECK(a.measured.syncAdjustMs > -3.11 && a.measured.syncAdjustMs < -3.09); // round-trips
        CHECK(std::isnan(b.measured.syncAdjustMs));                                // never measured
        // A new clip cut from a measured source inherits its fine-tune. The
        // append can move the timeline's clips, so `a` and `b` aren't read
        // after it.
        const double aSyncAdjustMs = a.measured.syncAdjustMs;
        const int a2 = tl->appendClip(insideSrc, 10000, 29.97, 1920, 960);
        CHECK(tl->clipById(a2)->measured.syncAdjustMs == aSyncAdjustMs);
        CHECK(tl->clipById(a2)->measured.seamAdjustGuard == 2);
        CHECK(tl->clipById(a2)->measured.seamCorrection.lens1RotDeg[0] == -0.55);
        CHECK(tl->clipById(a2)->measured.seamCorrection.lens1Centre[0] == 0.0012 &&
              tl->clipById(a2)->measured.seamCorrection.lens1Centre[1] == -0.0004);
        CHECK(tl->clipById(a2)->measured.seamCorrection.radialScale == 0.9992);

        const stitch::PreviewStitchConfig &sc = p.previewStitch();
        CHECK(sc.width == 2560 && sc.height == 1280);

        CHECK(tl->clipAt(1).stabilization == orbiscore::StabConfig{}); // never touched
        const orbiscore::StabConfig &st = tl->clipAt(0).stabilization; // round-trips
        CHECK(st.mode == orbiscore::StabMode::Custom);
        CHECK(st.windowYawSec > 0.69f && st.windowYawSec < 0.71f);
        CHECK(st.windowRollSec > 1.29f && st.windowRollSec < 1.31f);
        CHECK(st.horizonLockAmount > 0.24f && st.horizonLockAmount < 0.26f);
        CHECK(st.horizonGain > 0.59f && st.horizonGain < 0.61f); // round-trips
        CHECK(st.rollOffsetRad > 0.04f && st.rollOffsetRad < 0.06f);
        CHECK(st.accelLowPassHz > 1.49f && st.accelLowPassHz < 1.51f);
        CHECK(!st.autoLevel);

        const OutputSettings &out = p.output(); // Project Settings round-trips
        CHECK(out.aspect == OutputSettings::Aspect::Portrait9x16);
        CHECK(out.width == 1080 && out.height == 1920);
        CHECK(out.fps == 25.0);
        CHECK(out.effectiveFps(29.97) == 25.0);
        CHECK(out.tenBit);
    }

    // missing blocks load with defaults
    {
        const QString bare = projDir + "/bare.orp";
        writeFile(bare,
                  QByteArrayLiteral(
                      R"({"format":"orbis-reframe-project","version":8,"timeline":{"clips":[]}})"));
        Project p;
        QString err;
        CHECK(p.load(bare, &err));
        stitch::PreviewStitchConfig older; // a file that doesn't say: the old stitcher
        older.method = Project::kOlderFileStitchMethod;
        CHECK(p.previewStitch() == older);
        CHECK(p.output() == OutputSettings{});
        CHECK(p.output().fps == 0.0 && p.output().effectiveFps(29.97) == 29.97);
        CHECK(!p.output().tenBit); // no bitDepth: 8-bit, as before it existed
    }

    // a hand-broken "output" block falls back to the aspect's default size
    {
        const QString badSize = projDir + "/badsize.orp";
        writeFile(
            badSize,
            QByteArrayLiteral(
                R"({"format":"orbis-reframe-project","version":8,"output":{"aspect":"1:1","width":0,"height":-5,"fps":-3},"timeline":{"clips":[]}})"));
        Project p;
        QString err;
        CHECK(p.load(badSize, &err));
        CHECK(p.output().aspect == OutputSettings::Aspect::Square1x1);
        CHECK(p.output().width == 1080 && p.output().height == 1080);
        CHECK(p.output().fps == 0.0);
    }

    // missing media: still loads, flags just that clip
    {
        QFile::remove(insideSrc);
        Project p;
        QString err;
        CHECK(p.load(projFile, &err)); // non-fatal
        CHECK(p.timeline()->clipAt(0).mediaMissing);
        CHECK(!p.timeline()->clipAt(1).mediaMissing);
    }

    // resetWithClip clears the file path and the modified flag
    {
        Project p;
        QString err;
        CHECK(p.load(projFile, &err));
        p.timeline()->setClipTrimIn(p.timeline()->clipAt(1).id, 500);
        CHECK(p.modified());
        const int id = p.resetWithClip({outsideSrc, MediaItem::Kind::Clip360, 4000, 0, 0, 30.0});
        CHECK(p.timeline()->count() == 1);
        CHECK(p.timeline()->clipById(id) != nullptr);
        CHECK(p.filePath().isEmpty());
        CHECK(!p.modified());
    }

    // a malformed / foreign / older / newer file is rejected, model left untouched
    {
        Project p;
        p.timeline()->appendClip("keepme.insv", 1000, 30.0);
        const int before = p.timeline()->count();
        const QString junk = projDir + "/bad.orp";
        QString err;

        writeFile(junk, QByteArrayLiteral("{ not json ]"));
        CHECK(!p.load(junk, &err));
        CHECK(!err.isEmpty());
        CHECK(p.timeline()->count() == before);

        writeFile(junk, QByteArrayLiteral(R"({"format":"something-else","version":1})"));
        CHECK(!p.load(junk, &err));

        writeFile(junk,
                  QByteArrayLiteral(
                      R"({"format":"insta-editor-project","version":8,"timeline":{"clips":[]}})"));
        CHECK(!p.load(junk, &err));

        writeFile(junk,
                  QByteArrayLiteral(
                      R"({"format":"orbis-reframe-project","version":7,"timeline":{"clips":[]}})"));
        CHECK(!p.load(junk, &err));
        CHECK(err.contains("version 7"));

        writeFile(
            junk,
            QByteArrayLiteral(
                R"({"format":"orbis-reframe-project","version":999,"timeline":{"clips":[]}})"));
        CHECK(!p.load(junk, &err));

        CHECK(p.timeline()->count() == before);

        // a clip without a frame rate
        writeFile(
            junk,
            QByteArrayLiteral(
                R"({"format":"orbis-reframe-project","version":8,"timeline":{"clips":[{"source":"a.insv","sourceDurationMs":1000}]}})"));
        CHECK(!p.load(junk, &err));
        CHECK(err.contains("frame rate"));
        CHECK(p.timeline()->count() == before);
    }
}

// A damaged file is refused, with what's wrong in it, by opening and by
// recovering; the project that's open stays as it was, its undo steps too.
void testDamagedProjectRefused()
{
    QTemporaryDir tmp;
    const QString projDir = tmp.path();
    const QString file = projDir + "/damaged.orp";
    Project p;
    p.timeline()->appendClip("keepme.insv", 1000, 30.0);
    CHECK(p.save(projDir + "/open.orp"));
    p.undo();
    p.redo(); // settled: there is something to undo
    const QString open = p.filePath();
    p.timeline()->setClipSpeed(p.timeline()->clipAt(0).id, 2.0);
    CHECK(p.modified());
    const auto refused = [&](const QByteArray &rest, const char *says) {
        writeFile(file, R"({"format":"orbis-reframe-project",)" + rest + "}");
        for (const bool recover : {false, true}) {
            QString err;
            const bool ok = recover ? p.recover(file, open, &err) : p.load(file, &err);
            const bool kept = p.timeline()->count() == 1 && p.timeline()->clipAt(0).speed == 2.0 &&
                              p.filePath() == open && p.modified() && p.canUndo();
            if (ok || !kept || !err.contains(says))
                std::printf("  %s: %s\n", rest.constData(), qPrintable(err));
            CHECK(!ok && kept && err.contains(says));
        }
    };
    const auto clip = [](const QByteArray &fields) {
        return R"("version":26,"timeline":{"clips":[{"source":"a.insv","sourceDurationMs":1000,"fps":30,)" +
               fields + "}]}";
    };

    refused(R"("version":26,"timeline":null)", "");
    refused(R"("version":26,"timeline":{})", "clips");
    refused(R"("version":26,"timeline":{"clips":null})", "\"clips\" is not a list");
    refused(R"("version":26,"timeline":{"clips":{}})", "\"clips\" is not a list");
    refused(R"("version":26,"timeline":{"clips":[],"tracks":{}})", "\"tracks\"");
    refused(R"("version":26,"timeline":{"clips":[],"tracks":[{"kind":"audio","clips":{}}]})",
            "\"clips\"");
    refused(R"("version":26,"timeline":{"clips":[],"transitions":1})", "\"transitions\"");
    refused(R"("version":26,"timeline":{"clips":[]},"media":{})", "\"media\"");

    // The version as it's written, not what it would be as an int.
    for (const char *v :
         {"7", "23.5", "999", "4294967320", "18446744073709551615", "\"26\"", "null"})
        refused(QByteArray("\"version\":") + v + R"(,"timeline":{"clips":[]})",
                qPrintable(QStringLiteral("version %1").arg(v)));

    // A plate blurred by hand is never left out.
    refused(clip(R"("privacy":[])"), "privacy");
    refused(clip(R"("privacy":{"added":{}})"), "\"added\"");
    refused(clip(R"("privacy":{"added":[{}]})"), "\"added\"");
    refused(clip(R"("privacy":{"added":[{"frames":[[0,1,"x",0,0,0,0,0,0,0,0,0,0,0]]}]})"),
            "\"added\"");
    refused(clip(R"("privacy":{"added":[{"frames":[[0,1,0]]}]})"), "\"added\"");

    // A stream no file has: a version 8 or 9 project's sound is made from it.
    for (const char *version : {"8", "9"})
        for (const char *stream : {"2147483647", "256", "4294967296", "-2", "0.5"}) {
            const QByteArray v = QByteArray("\"version\":") + version;
            refused(
                v + R"(,"timeline":{"clips":[{"source":"a.insv","sourceDurationMs":1000,"fps":30,)" +
                    R"("audioTrack":)" + stream + "}]}",
                "\"audioTrack\"");
            refused(v + R"(,"timeline":{"clips":[],"tracks":[{"kind":"audio","clips":[{"source":)" +
                        R"("a.wav","stream":)" + stream + "}]}]}",
                    "\"stream\"");
        }

    // A clip cut from a video is never left out: neither one that can't be
    // read nor one whose video isn't there.
    const auto cut = [](const QByteArray &media, const QByteArray &clips) {
        return R"("version":27,"timeline":{"clips":[]},"media":[)" + media + R"(],"clips":)" +
               clips;
    };
    const QByteArray video = R"({"source":"a.insv","kind":"360","durationMs":1000,"fps":30})";
    const auto cutClip = [](const QByteArray &fields) {
        return R"({"source":"a.insv","sourceDurationMs":1000,)" + fields + "}";
    };
    const QByteArray good = cutClip(R"("fps":30,"id":1,"name":"video 1")");
    refused(cut(video, "{}"), "\"clips\" is not a list");
    refused(cut(video, "[" + cutClip(R"("id":1,"name":"video 1")") + "]"), "no frame rate");
    refused(cut(video, "[" + cutClip(R"("fps":30,"name":"video 1")") + "]"), "id");
    refused(cut(video, "[" + cutClip(R"("fps":30,"id":0.5,"name":"video 1")") + "]"), "\"clips\"");
    refused(cut(video, "[" + good + "," + good + "]"), "\"clips\"");
    refused(cut(video, "[" + cutClip(R"("fps":30,"id":1,"name":"video 1","flat":true)") + "]"),
            "\"clips\"");
    refused(cut(video, "[" + cutClip(R"("fps":30,"id":1,"name":"video 1","sound":{})") + "]"),
            "\"sound\"");
    refused(cut("", "[" + good + "]"), "\"media\"");

    // A project with no clips opens.
    writeFile(file, R"({"format":"orbis-reframe-project","version":26,"timeline":{"clips":[]}})");
    CHECK(p.load(file));
    CHECK(p.timeline()->count() == 0);
}

// A track of a kind this build doesn't know is left out; sound that belongs
// to an overlay after it stays with that overlay.
void testUnknownTrackKeepsLinks()
{
    Project p;
    QTemporaryDir tmp;
    const QString file = tmp.path() + "/unknown_track.orp";
    const auto load = [&](const QByteArray &owner) {
        const QByteArray overlay =
            R"({"kind":"video","name":"%","clips":[{"source":"%.mp4","sourceDurationMs":1000,)"
            R"("trimOutMs":1000}]},)";
        writeFile(file, R"({"format":"orbis-reframe-project","version":26,"timeline":{"clips":[],)"
                        R"("tracks":[{"kind":"hologram"},)" +
                            QByteArray(overlay).replace('%', 'A') +
                            QByteArray(overlay).replace('%', 'B') +
                            R"({"kind":"audio","role":"overlayAudio","owner":)" + owner +
                            R"(,"clips":[{"source":"A.mp4","stream":0,"sourceDurationMs":1000,)"
                            R"("trimOutMs":1000,"linkedOverlay":[)" +
                            owner + ",0]}]}]}}");
        QString err;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->trackCount() == 3);
    };
    const auto named = [&](const char *name) -> const Track * {
        for (int i = 0; i < p.timeline()->trackCount(); ++i)
            if (p.timeline()->trackAt(i).name == name)
                return &p.timeline()->trackAt(i);
        return nullptr;
    };
    const auto sound = [&]() -> const Track * {
        for (int i = 0; i < p.timeline()->trackCount(); ++i)
            if (p.timeline()->trackAt(i).kind == Track::Kind::Audio)
                return &p.timeline()->trackAt(i);
        return nullptr;
    };
    for (const char *name : {"A", "B"}) {
        load(name[0] == 'A' ? "1" : "2");
        const Track *overlay = named(name), *audio = sound();
        CHECK(overlay && audio && overlay->clips.size() == 1 && audio->clips.size() == 1);
        if (!overlay || !audio || overlay->clips.isEmpty() || audio->clips.isEmpty())
            return;
        CHECK(audio->role == Track::Role::OverlayAudio && audio->ownerTrackId == overlay->id);
        CHECK(audio->clips[0].linkedClipId == overlay->clips[0].id);
    }
    load("0"); // the unknown track's own sound: on a track of its own
    CHECK(sound() && sound()->role == Track::Role::Free);
}

void testProjectUndoRedo()
{
    // No QCoreApplication in this binary, so Project's coalescing QTimer
    // never actually fires (there's no event loop to pump). undo()/redo()
    // flush any pending edit themselves (Project::commitPendingUndoPoint()),
    // so this exercises exactly the documented behaviour (Project.h): edits
    // made back-to-back with no undo()/redo() in between coalesce into one
    // step; calling undo()/redo() settles whatever came before it, so the
    // next edit starts its own, separate step.
    Project p;
    CHECK(!p.canUndo() && !p.canRedo());

    // Two edits back-to-back (no undo()/redo() between them) coalesce into
    // one step: appendClip immediately followed by a trim.
    const int a = p.timeline()->appendClip("a.insv", 10000, 30.0);
    p.timeline()->setClipTrimIn(a, 2000);
    CHECK(p.timeline()->count() == 1 && p.timeline()->clipAt(0).trimInMs == 2000);
    CHECK(p.canUndo() && !p.canRedo());

    p.undo(); // one step back past *both* edits -- they were never settled apart
    CHECK(p.timeline()->count() == 0);
    CHECK(!p.canUndo() && p.canRedo());

    p.redo(); // brings back the clip *and* the trim together
    CHECK(p.timeline()->count() == 1);
    CHECK(p.timeline()->clipAt(0).sourcePath == "a.insv");
    CHECK(p.timeline()->clipAt(0).trimInMs == 2000);
    CHECK(p.canUndo() && !p.canRedo());

    // A later edit is a genuinely separate step: undo() only reverts it,
    // leaving the earlier (already-settled) append+trim in place.
    const int idAfterRedo = p.timeline()->clipAt(0).id; // undo()/redo() rebuild -> fresh id
    ColorGrade warm;
    warm.exposureEv = 1.0f;
    p.timeline()->setClipColor(idAfterRedo, warm);
    p.undo();
    CHECK(p.timeline()->clipAt(0).color == ColorGrade{}); // just the colour edit undone
    CHECK(p.timeline()->clipAt(0).trimInMs == 2000);      // the earlier step survives
    CHECK(p.canUndo() && p.canRedo()); // one more step (append+trim) still behind us

    p.undo(); // back past the append+trim step too
    CHECK(p.timeline()->count() == 0);
    CHECK(!p.canUndo() && p.canRedo());

    // A fresh edit after undo() drops the redo history immediately.
    p.timeline()->appendClip("b.insv", 5000, 30.0);
    CHECK(!p.canRedo());
    CHECK(p.canUndo());

    // An output-settings change is its own undo step (Project Settings).
    p.undo(); // settle: back to the empty timeline
    OutputSettings sq;
    sq.aspect = OutputSettings::Aspect::Square1x1;
    sq.width = sq.height = 1080;
    p.setOutput(sq);
    CHECK(p.canUndo());
    p.undo();
    CHECK(p.output() == OutputSettings{});
    p.redo();
    CHECK(p.output() == sq);

    // newProject() drops all undo history.
    p.newProject();
    CHECK(!p.canUndo() && !p.canRedo());
    CHECK(p.output() == OutputSettings{});
}

void testExportBitrate()
{
    using Q = OutputSettings::Quality;
    // Standard: 40 Mbit/s at 1080p30 H.264, whole Mbit/s.
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 30.0, false) == 40000);
    // H.265 needs less; a higher frame rate more, though not twice as much.
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 30.0, true) == 28000);
    const int64_t at60 = OutputSettings::bitrateKbpsFor(1920, 1080, 60.0, false);
    CHECK(at60 > 40000 && at60 < 80000);
    // fps 0 (unknown) counts as 30.
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 0.0, false) == 40000);
    // The levels around Standard; Custom falls back to it.
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 30.0, false, Q::Smaller) == 20000);
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 30.0, false, Q::High) == 80000);
    CHECK(OutputSettings::bitrateKbpsFor(1920, 1080, 30.0, false, Q::Custom) == 40000);
    // Clamped to what the encoder accepts.
    CHECK(OutputSettings::bitrateKbpsFor(3840, 2160, 60.0, false, Q::High) ==
          OutputSettings::kMaxBitrateKbps);
    CHECK(OutputSettings::bitrateKbpsFor(16, 16, 1.0, true, Q::Smaller) ==
          OutputSettings::kMinBitrateKbps);
}

// A project from before version 10: each clip played one stream itself; on
// load every stream goes on its stream track, the picked one with the clip's
// level / mute / noise (and the main "M"), the others muted; a mic put on a
// track by hand moves to its stream track.
void testProjectConvertSound()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString clip = tmp.path() + "/two.insv";
    writeFile(clip);
    const QString orp = tmp.path() + "/old.orp";
    writeFile(orp, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 9,
        "timeline": {"mainMuted": true, "clips": [
          {"source": "two.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "audioGainDb": -4, "audioMuted": false, "audioTrack": 1,
           "noise": {"mode": "wind", "strength": 0.5}},
          {"source": "gone.insv", "trimInMs": 0, "trimOutMs": 3000, "sourceDurationMs": 3000,
           "fps": 30, "audioTrack": 0}],
         "tracks": [{"kind": "audio", "name": "Mics", "gainDb": 0, "muted": false, "clips": [
           {"source": "two.insv", "stream": 0, "sourceDurationMs": 5000, "startMs": 0,
            "trimInMs": 0, "trimOutMs": 5000, "speed": 1, "gainDb": -2, "muted": false,
            "fadeInMs": 0, "fadeOutMs": 0, "linkedClip": 0}]}]}})")
                       .toUtf8());

    Project p;
    p.setAudioStreamCounter([&](const QString &path) { return path == clip ? 2 : 0; });
    QString err;
    CHECK(p.load(orp, &err));
    Timeline *tl = p.timeline();
    const int camId = tl->streamTrackId(Track::Role::CameraMic);
    const int extId = tl->streamTrackId(Track::Role::ExternalMic);
    CHECK(camId && extId);
    if (!camId || !extId)
        return;
    // Camera mic, External mic, then the free tracks; "Mics" is gone (its
    // one clip moved).
    CHECK(tl->trackIndexOfId(camId) == 0 && tl->trackIndexOfId(extId) == 1);
    CHECK(tl->trackCount() == 2);
    const Track &cam = *tl->trackById(camId);
    const Track &ext = *tl->trackById(extId);
    CHECK(cam.name == QLatin1String("Camera mic") && !cam.muted);
    CHECK(ext.name == QLatin1String("External mic") && !ext.muted);
    CHECK(cam.clips.size() == 2);
    if (cam.clips.size() == 2) {
        const TrackClip &m = cam.clips[0]; // the picked stream: the camera's own mic
        CHECK(m.stream == 1 && m.linkedClipId == tl->clipAt(0).id);
        // Its level and noise, muted by the video track's old "M".
        CHECK(m.gainDb == -4.0 && m.muted && m.noise.mode == orbiscore::NoiseMode::MotorcycleWind);
        // The missing file: as many streams as its picked one needs.
        CHECK(cam.clips[1].stream == 0 && cam.clips[1].linkedClipId == tl->clipAt(1).id);
    }
    // The external mic put on "Mics" by hand moved here, its level kept.
    CHECK(ext.clips.size() == 1);
    if (ext.clips.size() == 1) {
        CHECK(ext.clips.first().stream == 0 && ext.clips.first().gainDb == -2.0);
        CHECK(!ext.clips.first().muted && ext.clips.first().linkedClipId == tl->clipAt(0).id);
    }
    CHECK(!p.modified()); // a load, not an edit

    // Saved again, it's a version-10 file with the roles.
    CHECK(p.save(orp, &err));
    QFile f(orp);
    CHECK(f.open(QIODevice::ReadOnly));
    const QByteArray text = f.readAll();
    CHECK(text.contains("\"version\":10") && text.contains("\"role\":\"cameraMic\"") &&
          text.contains("\"role\":\"externalMic\""));
    CHECK(!text.contains("audioTrack") && !text.contains("mainMuted"));
}

void testProjectTracksJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString projDir = tmp.path();
    const QString video = projDir + "/clip.insv";
    const QString music = projDir + "/music/song.mp3";
    QDir().mkpath(projDir + "/music");
    writeFile(video);
    writeFile(music);
    const QString projFile = projDir + "/tracks.orp";

    {
        Project p;
        p.timeline()->appendClip(video, 10000, 30.0);
        const int t = p.timeline()->addTrack(Track::Kind::Audio, "Music");
        p.timeline()->setTrackAudio(t, -3.0, false);
        const int m = p.timeline()->addAudioClip(t, music, 180000, 1500);
        p.timeline()->setTrackClipTrimIn(m, 500); // start moves to 2000
        p.timeline()->setTrackClipTrimOut(m, 9500);
        p.timeline()->setAudioClipLevel(m, -6.0, false);
        p.timeline()->setTrackClipFades(m, 1000, 2500);
        const int t2 = p.timeline()->addTrack(Track::Kind::Audio);
        TrackClip mic; // a detached camera stream
        mic.sourcePath = video;
        mic.sourceDurationMs = 10000;
        mic.stream = 1;
        mic.trimInMs = 1000;
        mic.trimOutMs = 5000;
        mic.speed = 0.5;
        mic.noise = {orbiscore::NoiseMode::Wind, 0.4f}; // "windGeneral"
        p.timeline()->insertTrackClip(t2, mic);
        TrackClip quiet = mic; // later on the same track, "hiss"
        quiet.startMs = 9000;
        quiet.speed = 1.0;
        quiet.noise = {orbiscore::NoiseMode::Hiss, 0.8f};
        p.timeline()->insertTrackClip(t2, quiet);
        TrackClip talk = quiet; // "voice", "voiceAmbience"
        talk.startMs = 14000;
        talk.noise = {orbiscore::NoiseMode::Voice, 1.0f};
        p.timeline()->insertTrackClip(t2, talk);
        talk.startMs = 19000;
        talk.noise = {orbiscore::NoiseMode::VoiceAmbience, 0.5f};
        p.timeline()->insertTrackClip(t2, talk);
        p.timeline()->setTrackAudio(t2, 0.0, true);
        useOldStitcher(p);
        QString err;
        CHECK(p.save(projFile, &err));
    }

    // The music path is stored relative to the project directory.
    {
        QFile f(projFile);
        CHECK(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        CHECK(text.contains("\"music/song.mp3\""));
        CHECK(text.contains("\"version\":10"));
    }

    {
        Project q;
        QString err;
        CHECK(q.load(projFile, &err));
        const Timeline *tl = q.timeline();
        CHECK(tl->count() == 1 && tl->trackCount() == 2);
        const Track &t = tl->trackAt(0);
        CHECK(t.name == "Music" && t.gainDb == -3.0 && !t.muted && t.clips.size() == 1);
        const TrackClip &m = t.clips[0];
        CHECK(m.sourcePath == QDir::cleanPath(music) && !m.mediaMissing);
        CHECK(m.startMs == 2000 && m.trimInMs == 500 && m.trimOutMs == 9500);
        CHECK(m.gainDb == -6.0 && m.fadeInMs == 1000 && m.fadeOutMs == 2500);
        CHECK(m.stream == -1 && m.speed == 1.0);
        CHECK(m.noise.mode == orbiscore::NoiseMode::Off);
        const Track &t2 = tl->trackAt(1);
        CHECK(t2.name == "Audio 1" && t2.muted && t2.clips.size() == 4);
        CHECK(t2.clips[0].stream == 1 && t2.clips[0].speed == 0.5);
        CHECK(t2.clips[0].noise.mode == orbiscore::NoiseMode::Wind &&
              t2.clips[0].noise.strength == 0.4f);
        CHECK(t2.clips[0].timelineDurationMs() == 8000);
        CHECK(t2.clips[1].startMs == 9000);
        CHECK(t2.clips[1].noise.mode == orbiscore::NoiseMode::Hiss &&
              t2.clips[1].noise.strength == 0.8f);
        CHECK(t2.clips[2].noise.mode == orbiscore::NoiseMode::Voice &&
              t2.clips[2].noise.strength == 1.0f);
        CHECK(t2.clips[3].noise.mode == orbiscore::NoiseMode::VoiceAmbience &&
              t2.clips[3].noise.strength == 0.5f);
    }

    // A file without "tracks" loads with no extra tracks but the clip's
    // sound (an old file: its one stream on the camera mic track).
    {
        const QString noTracks = projDir + "/notracks.orp";
        writeFile(noTracks,
                  QByteArrayLiteral(
                      R"({"format":"orbis-reframe-project","version":8,)"
                      R"("timeline":{"clips":[{"source":"clip.insv","sourceDurationMs":10000,)"
                      R"("fps":30.0}]}})"));
        Project q;
        QString err;
        CHECK(q.load(noTracks, &err));
        CHECK(q.timeline()->count() == 1 && q.timeline()->trackCount() == 1);
        CHECK(q.timeline()->streamTrackId(Track::Role::CameraMic) != 0);
    }

    // A missing music file is flagged, not fatal.
    QFile::remove(music);
    {
        Project q;
        CHECK(q.load(projFile));
        CHECK(q.timeline()->trackAt(0).clips[0].mediaMissing);
    }

    // A link survives save / load and undo (ids change; indices don't).
    {
        const QString linked = projDir + "/linked.orp";
        Project p;
        p.timeline()->appendClip(video, 10000, 30.0);
        const int v2 = p.timeline()->appendClip(video, 10000, 30.0);
        const int t = p.timeline()->addTrack(Track::Kind::Audio, "Mics");
        const int m = addLinkedMic(*p.timeline(), t, v2);
        p.timeline()->linkAudioClip(m, 0); // re-sync by 25 ms
        p.timeline()->moveTrackClip(m, t, 10025);
        p.timeline()->linkAudioClip(m, v2);
        CHECK(p.save(linked));
        Project q;
        CHECK(q.load(linked));
        const TrackClip &a = q.timeline()->trackAt(0).clips[0];
        CHECK(a.linkedClipId == q.timeline()->clipAt(1).id && a.syncOffsetMs == 25);
        CHECK(a.startMs == 10025);
        q.timeline()->moveClip(q.timeline()->clipAt(1).id, 0);
        CHECK(q.timeline()->trackAt(0).clips[0].startMs == 25);
        q.undo();
        const TrackClip &u = q.timeline()->trackAt(0).clips[0];
        CHECK(u.linkedClipId == q.timeline()->clipAt(1).id && u.startMs == 10025);
    }

    // Track edits are undoable.
    {
        Project p;
        p.timeline()->appendClip(video, 10000, 30.0);
        p.undo(); // settle
        p.redo();
        const int t = p.timeline()->addTrack(Track::Kind::Audio);
        p.timeline()->addAudioClip(t, music, 5000, 0);
        CHECK(p.canUndo());
        p.undo();
        CHECK(p.timeline()->trackCount() == 0 && p.timeline()->count() == 1);
        p.redo();
        CHECK(p.timeline()->trackCount() == 1 && p.timeline()->trackAt(0).clips.size() == 1);
    }

    // Undo / redo keep the tracks' ids (what the view keys by them, a folded
    // overlay track, survives); a new track gets an id none had; the saved
    // file has no ids.
    {
        Project p;
        p.timeline()->appendClip(video, 10000, 30.0);
        const int o = p.timeline()->addTrack(Track::Kind::Video);
        const int a = p.timeline()->addTrack(Track::Kind::Audio);
        p.undo(); // settle
        p.redo();
        CHECK(p.timeline()->trackById(o) && p.timeline()->trackById(a));
        const int b = p.timeline()->addTrack(Track::Kind::Audio);
        p.undo();
        CHECK(p.timeline()->trackCount() == 2 && !p.timeline()->trackById(b));
        CHECK(p.timeline()->trackById(o) && p.timeline()->trackById(a));
        const int c = p.timeline()->addTrack(Track::Kind::Audio);
        CHECK(c != o && c != a && c != b);
        CHECK(p.save(projFile));
        QFile f(projFile);
        CHECK(f.open(QIODevice::ReadOnly));
        const QJsonArray tracks = QJsonDocument::fromJson(f.readAll())
                                      .object()["timeline"]
                                      .toObject()["tracks"]
                                      .toArray();
        CHECK(tracks.size() == 3);
        for (const QJsonValue &jt : tracks)
            CHECK(!jt.toObject().contains("id"));
    }
}

void testProjectVideoTracksJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString dir = tmp.path();
    const QString video = dir + "/clip.insv";
    const QString pip = dir + "/pip/cam.mp4";
    QDir().mkpath(dir + "/pip");
    writeFile(video);
    writeFile(pip);
    const QString projFile = dir + "/video.orp";
    {
        Project p;
        p.timeline()->appendClip(video, 10000, 30.0);
        p.timeline()->addTrack(Track::Kind::Audio, "Music");
        const int t = p.timeline()->addTrack(Track::Kind::Video, "Cam");
        const int c = p.timeline()->addVideoClip(t, pip, 6000, 1000, 1280, 720);
        p.timeline()->setTrackClipTrimIn(c, 500);
        p.timeline()->setTrackClipFades(c, 300, 400);
        inset::Look l;
        l.centerX = 0.3f;
        l.width = 0.4f;
        inset::Frame f;
        f.cornerRadius = 0.2f;
        f.borderWidth = 0.004f;
        f.borderRgb = 0x00ff80;
        p.timeline()->setTrackClipInset(c, l, f);
        l.opacity = 0.25f;
        p.timeline()->upsertTrackClipInsetKey(c, 2000, l);
        l.centerX = 0.6f;
        p.timeline()->upsertTrackClipInsetKey(c, 4000, l);
        p.timeline()->setTrackClipInsetEase(c, 2000, keytrack::Ease::In);
        p.timeline()->setTrackAudio(t, 0.0, true); // hidden
        CHECK(p.save(projFile));
    }
    {
        QFile f(projFile);
        CHECK(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        CHECK(text.contains("\"kind\":\"video\"") && text.contains("\"pip/cam.mp4\""));
        CHECK(text.contains("\"borderColor\":\"#00ff80\""));
        CHECK(text.count("\"ease\"") == 2 && text.contains("\"ease\":\"easeIn\"") &&
              text.contains("\"ease\":\"smooth\""));
    }
    Project q;
    QString err;
    CHECK(q.load(projFile, &err));
    const Timeline *tl = q.timeline();
    CHECK(tl->trackCount() == 2);
    const Track &t = tl->trackAt(1);
    CHECK(t.kind == Track::Kind::Video && t.name == "Cam" && t.muted && t.clips.size() == 1);
    const TrackClip &c = t.clips[0];
    CHECK(c.sourcePath == QDir::cleanPath(pip) && c.sourceWidth == 1280 && c.sourceHeight == 720);
    CHECK(c.startMs == 1500 && c.trimInMs == 500 && c.fadeInMs == 300 && c.fadeOutMs == 400);
    CHECK(c.look.centerX == 0.3f && c.look.width == 0.4f);
    CHECK(c.frame.cornerRadius == 0.2f && c.frame.borderWidth == 0.004f);
    CHECK(c.frame.borderRgb == 0x00ff80);
    CHECK(c.insetKeys.count() == 2 && c.insetKeys.keys()[0].timeMs == 2000);
    CHECK(c.insetKeys.keys()[0].look.opacity == 0.25f);
    CHECK(c.insetKeys.keys()[0].ease == keytrack::Ease::In);
    CHECK(c.insetKeys.keys()[1].ease == keytrack::kNewKeyEase);
    CHECK(tl->trackAt(0).kind == Track::Kind::Audio && tl->trackAt(0).name == "Music");

    // An overlay's linked sound survives save / load and undo.
    const QString linked = dir + "/sound.orp";
    {
        Project p;
        CHECK(p.load(projFile));
        Timeline *pt = p.timeline();
        const int o = pt->trackAt(1).clips[0].id;
        const int a = pt->trackAt(0).id;
        const int snd = addOverlayAudio(*pt, a, o); // onto Cam's audio track
        pt->linkAudioClip(snd, 0);
        pt->moveTrackClip(snd, pt->audioTrackId(pt->trackAt(1).id),
                          pt->trackClipById(snd)->startMs + 30); // a 30 ms nudge
        pt->linkAudioClip(snd, o);
        pt->setTrackAudio(pt->audioTrackId(pt->trackAt(1).id), -3.0, false);
        CHECK(p.save(linked));
    }
    Project r;
    CHECK(r.load(linked));
    const Timeline *rt = r.timeline();
    // Music, Cam, Cam's sound.
    CHECK(rt->trackCount() == 3 && rt->trackAt(2).role == Track::Role::OverlayAudio);
    CHECK(rt->trackAt(2).ownerTrackId == rt->trackAt(1).id && rt->trackAt(2).name == "Cam audio");
    CHECK(rt->trackAt(2).gainDb == -3.0 && rt->trackAt(0).clips.isEmpty());
    const TrackClip &ov = rt->trackAt(1).clips[0];
    CHECK(rt->trackAt(2).clips.size() == 1);
    const TrackClip &rs = rt->trackAt(2).clips[0];
    CHECK(rs.linkedClipId == ov.id && rs.syncOffsetMs == 30 && rs.startMs == ov.startMs + 30);
    r.timeline()->moveTrackClip(ov.id, rt->trackAt(1).id, 3000);
    CHECK(rt->trackAt(2).clips[0].startMs == 3030);
    r.undo();
    CHECK(rt->trackAt(2).clips[0].linkedClipId == rt->trackAt(1).clips[0].id);
    CHECK(rt->trackAt(2).clips[0].startMs == 1530);

    // From before overlay audio tracks: the sound on a free track moves to
    // its overlay's audio track, and the free track it leaves empty goes.
    {
        QFile f(linked);
        CHECK(f.open(QIODevice::ReadOnly));
        QJsonDocument d = QJsonDocument::fromJson(f.readAll());
        QJsonObject doc = d.object(), tlj = doc["timeline"].toObject();
        QJsonArray tracks = tlj["tracks"].toArray();
        QJsonObject music = tracks[0].toObject(), sound = tracks[2].toObject();
        music["clips"] = sound["clips"];
        tracks = QJsonArray{music, tracks[1]};
        tlj["tracks"] = tracks;
        doc["timeline"] = tlj;
        f.close();
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(doc).toJson());
    }
    Project old;
    CHECK(old.load(linked));
    const Timeline *ot = old.timeline();
    CHECK(ot->trackCount() == 2 && ot->trackAt(0).kind == Track::Kind::Video);
    CHECK(ot->trackAt(1).role == Track::Role::OverlayAudio && ot->trackAt(1).clips.size() == 1);
    CHECK(ot->trackAt(1).clips[0].linkedClipId == ot->trackAt(0).clips[0].id);
}

void testMediaPool()
{
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const auto touch = [](const QString &path) {
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write("x");
    };
    QDir().mkpath(dir + "/media");
    const QString clip = dir + "/media/VID_1.insv";
    const QString song = dir + "/media/song.mp3";
    const QString phone = dir + "/media/phone.mp4";
    const QString unused = dir + "/media/VID_2.insv";
    for (const QString &f : {clip, song, phone, unused})
        touch(f);

    // Whatever goes on the timeline goes into the pool, once.
    Project p;
    MediaPool *pool = p.mediaPool();
    CHECK(pool->count() == 0);
    p.timeline()->appendClip(clip, 20000, 29.97, 3840, 3840);
    p.timeline()->appendClip(clip, 20000, 29.97, 3840, 3840);
    CHECK(pool->count() == 1);
    CHECK(pool->item(clip) && pool->item(clip)->kind == MediaItem::Kind::Clip360 &&
          pool->item(clip)->durationMs == 20000 && pool->item(clip)->width == 3840 &&
          pool->item(clip)->fps == 29.97);
    const int at = p.timeline()->addTrack(Track::Kind::Audio);
    p.timeline()->addAudioClip(at, song, 60000, 0);
    const int vt = p.timeline()->addTrack(Track::Kind::Video);
    p.timeline()->addVideoClip(vt, phone, 5000, 0, 1080, 1920);
    CHECK(pool->count() == 3);
    CHECK(pool->item(song) && pool->item(song)->kind == MediaItem::Kind::Audio);
    CHECK(pool->item(phone) && pool->item(phone)->kind == MediaItem::Kind::Video &&
          pool->item(phone)->height == 1920);
    // Imported, not on the timeline.
    CHECK(pool->add({unused, MediaItem::Kind::Clip360, 7000, 2880, 2880, 59.94}));
    CHECK(pool->count() == 4);

    // Saved with the project, relative to its folder; read back as it was.
    const QString file = dir + "/p.orp";
    CHECK(p.save(file));
    {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        CHECK(text.contains("\"media\""));
        CHECK(text.contains("\"media/VID_2.insv\""));
    }
    Project q;
    CHECK(q.load(file));
    CHECK(q.mediaPool()->items() == pool->items());
    CHECK(!q.modified());

    // A missing file is flagged on load.
    QFile::remove(unused);
    Project r;
    CHECK(r.load(file));
    CHECK(r.mediaPool()->item(unused) && r.mediaPool()->item(unused)->missing);
    CHECK(r.mediaPool()->item(clip) && !r.mediaPool()->item(clip)->missing);

    // A project without "media" (an older one) lists its timeline's sources.
    {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        QByteArray text = f.readAll();
        f.close();
        const int start = text.indexOf("\"media\":");
        const int end = text.indexOf(']', start);
        CHECK(start > 0 && end > start);
        text.remove(start, end - start + 2); // the array and its comma
        const QString old = dir + "/old.orp";
        QFile o(old);
        CHECK(o.open(QIODevice::WriteOnly));
        o.write(text);
        o.close();
        Project s;
        CHECK(s.load(old));
        CHECK(s.mediaPool()->count() == 3);
        CHECK(!s.mediaPool()->contains(unused));
        CHECK(!s.modified() && !s.canUndo()); // filling the pool isn't an edit
        CHECK(s.mediaPool()->contains(song) && s.mediaPool()->contains(phone));
    }

    // Pool edits mark the project modified and are undone like any edit.
    Project u;
    CHECK(u.mediaPool()->add({song, MediaItem::Kind::Audio, 60000}));
    CHECK(u.modified() && u.canUndo());
    u.undo();
    CHECK(u.mediaPool()->count() == 0);
    u.redo();
    CHECK(u.mediaPool()->contains(song));
    u.mediaPool()->remove({song});
    CHECK(u.mediaPool()->count() == 0);
    u.newProject();
    CHECK(u.mediaPool()->count() == 0 && !u.modified());

    // Relink: a missing file found somewhere else.
    {
        const QString moved = dir + "/moved";
        QDir().mkpath(moved);
        const QString oldClip = dir + "/media/gone.insv"; // never existed
        const QString newClip = moved + "/gone.insv";
        touch(newClip);
        Project v;
        const int a = v.timeline()->appendClip(oldClip, 20000, 29.97, 3840, 3840);
        v.timeline()->setClipMediaMissing(a, true);
        const int b = v.timeline()->appendClip(clip, 20000, 29.97, 3840, 3840);
        const int t = v.timeline()->addTrack(Track::Kind::Audio);
        v.timeline()->addAudioClip(t, oldClip, 20000, 0); // its sound, detached
        CHECK(v.mediaPool()->item(oldClip) && v.mediaPool()->item(oldClip)->missing);
        v.undo();
        v.redo(); // settle the adds into their own step
        const int before = v.mediaPool()->indexOf(oldClip);

        CHECK(v.relinkMedia(oldClip,
                            {newClip, MediaItem::Kind::Clip360, 20000, 3840, 3840, 29.97}) == 2);
        CHECK(!v.mediaPool()->contains(oldClip));
        CHECK(v.mediaPool()->indexOf(newClip) == before); // in its place
        CHECK(!v.mediaPool()->item(newClip)->missing);
        CHECK(v.timeline()->clipAt(0).sourcePath == newClip);
        CHECK(!v.timeline()->clipAt(0).mediaMissing);
        CHECK(v.timeline()->clipAt(1).sourcePath == clip);
        CHECK(v.timeline()->trackAt(0).clips.front().sourcePath == newClip);
        CHECK(!v.timeline()->trackAt(0).clips.front().mediaMissing);
        CHECK(v.mediaPool()->count() == 2);
        Q_UNUSED(b);

        // One undo step back.
        v.undo();
        CHECK(v.timeline()->clipAt(0).sourcePath == oldClip);
        CHECK(v.mediaPool()->contains(oldClip) && !v.mediaPool()->contains(newClip));
        v.redo();
        CHECK(v.timeline()->clipAt(0).sourcePath == newClip);

        // Relinked to a file the pool has already: the old entry just goes.
        Project w;
        w.mediaPool()->add({oldClip, MediaItem::Kind::Clip360, 20000});
        w.mediaPool()->add({newClip, MediaItem::Kind::Clip360, 20000});
        CHECK(w.relinkMedia(oldClip, {newClip, MediaItem::Kind::Clip360, 20000}) == 0);
        CHECK(w.mediaPool()->count() == 1 && w.mediaPool()->contains(newClip));
        // Not in the pool: nothing happens.
        CHECK(!w.mediaPool()->relink(dir + "/nothing.insv", {newClip}));
    }

    // Files going and coming back while the project is open: the flags
    // follow the disk, and it isn't an edit.
    {
        const QString usb = dir + "/usb";
        QDir().mkpath(usb);
        const QString vid = usb + "/VID_9.insv";
        const QString mic = usb + "/mic.wav";
        const QString pip = usb + "/pip.mp4";
        for (const QString &f : {vid, mic, pip})
            touch(f);
        Project x;
        x.timeline()->appendClip(vid, 20000, 29.97, 3840, 3840);
        const int at = x.timeline()->addTrack(Track::Kind::Audio);
        x.timeline()->addAudioClip(at, mic, 10000, 0);
        const int vt = x.timeline()->addTrack(Track::Kind::Video);
        x.timeline()->addVideoClip(vt, pip, 5000, 0, 1920, 1080);
        CHECK(x.mediaPool()->add({unused, MediaItem::Kind::Clip360, 7000})); // gone already
        CHECK(x.mediaPool()->item(unused)->missing);
        CHECK(x.save(dir + "/x.orp")); // not modified from here
        const bool couldUndo = x.canUndo();
        CHECK(x.recheckMissingMedia().isEmpty());

        int poolSignals = 0, timelineSignals = 0;
        QObject::connect(x.mediaPool(), &MediaPool::missingChanged, [&] { ++poolSignals; });
        QObject::connect(x.timeline(), &Timeline::mediaMissingChanged, [&] { ++timelineSignals; });
        const QString away = dir + "/away";
        QDir().rename(usb, away); // the drive unplugged
        Project::MediaRecheck changed = x.recheckMissingMedia();
        CHECK(changed.gone.size() == 3 && changed.gone.contains(vid) &&
              changed.gone.contains(mic) && changed.gone.contains(pip));
        CHECK(changed.back.isEmpty() && changed.replaced.isEmpty());
        CHECK(poolSignals == 1 && timelineSignals == 1);
        CHECK(x.mediaPool()->item(vid)->missing && x.mediaPool()->item(pip)->missing);
        CHECK(x.timeline()->clipAt(0).mediaMissing);
        const Track *audio = x.timeline()->trackById(at);
        const Track *video = x.timeline()->trackById(vt);
        CHECK(audio && audio->clips.front().mediaMissing);
        CHECK(video && video->clips.front().mediaMissing);
        CHECK(!x.modified() && x.canUndo() == couldUndo);
        CHECK(x.recheckMissingMedia().isEmpty()); // nothing new: no signals
        CHECK(poolSignals == 1 && timelineSignals == 1);

        QDir().rename(away, usb); // and plugged back in
        touch(unused);            // a file that was never there turns up
        changed = x.recheckMissingMedia();
        CHECK(changed.back.size() == 4 && changed.back.contains(vid) &&
              changed.back.contains(unused));
        CHECK(changed.gone.isEmpty() && changed.replaced.isEmpty());
        CHECK(!x.mediaPool()->item(vid)->missing && !x.mediaPool()->item(unused)->missing);
        CHECK(!x.timeline()->clipAt(0).mediaMissing);
        CHECK(!x.timeline()->trackById(at)->clips.front().mediaMissing);
        CHECK(!x.modified() && x.canUndo() == couldUndo);

        // A broken copy repaired in place: never missing, but not the file
        // that was read before. Reported once, and not as an edit.
        poolSignals = timelineSignals = 0;
        {
            QFile f(vid);
            CHECK(f.open(QIODevice::WriteOnly));
            f.write("the whole recording");
        }
        changed = x.recheckMissingMedia();
        CHECK(changed.replaced == QStringList{vid});
        CHECK(changed.gone.isEmpty() && changed.back.isEmpty());
        CHECK(poolSignals == 0 && timelineSignals == 0);
        CHECK(!x.modified() && x.canUndo() == couldUndo);
        CHECK(x.recheckMissingMedia().isEmpty());
    }
}

// A clip in two files (a ONE X2 take): the other file is saved with the
// media item, relative like its source, and comes along in a copy; the clip
// is missing, back or replaced when that file is.
void testTakeFiles()
{
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const auto write = [](const QString &path, const char *text) {
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(text);
    };
    QDir().mkpath(dir + "/card");
    const QString lead = dir + "/card/VID_20250816_103807_00_001.insv";
    const QString second = dir + "/card/VID_20250816_103807_10_001.insv";
    write(lead, "lens 0");
    write(second, "lens 1");

    Project p;
    MediaItem take{lead, MediaItem::Kind::Clip360, 20000, 2880, 2880, 25.0};
    take.companions = {second};
    CHECK(p.mediaPool()->add(take));
    p.timeline()->appendClip(lead, 20000, 25.0, 2880, 2880);
    CHECK(p.mediaPool()->count() == 1 &&
          p.mediaPool()->item(lead)->companions == QStringList{second});
    const QString orp = dir + "/ride.orp";
    CHECK(p.save(orp));
    {
        QFile f(orp);
        CHECK(f.open(QIODevice::ReadOnly));
        CHECK(f.readAll().contains("\"files\":[\"card/VID_20250816_103807_10_001.insv\"]"));
    }

    // Loaded: the other file is back, absolute; with it gone, the clip is
    // missing from the start.
    Project q;
    CHECK(q.load(orp));
    CHECK(q.mediaPool()->item(lead) &&
          q.mediaPool()->item(lead)->companions == QStringList{second});
    CHECK(!q.mediaPool()->item(lead)->missing && !q.timeline()->clipAt(0).mediaMissing);
    CHECK(QFile::rename(second, second + ".away"));
    Project r;
    CHECK(r.load(orp));
    CHECK(r.mediaPool()->item(lead)->missing && r.timeline()->clipAt(0).mediaMissing);
    CHECK(media::firstMissingFile(*r.mediaPool()->item(lead)) == second);

    // Open meanwhile: the check reports the take by its clip file.
    CHECK(q.recheckMissingMedia().gone == QStringList{lead});
    CHECK(q.mediaPool()->item(lead)->missing && q.timeline()->clipAt(0).mediaMissing);
    CHECK(QFile::rename(second + ".away", second));
    Project::MediaRecheck back = q.recheckMissingMedia();
    CHECK(back.back == QStringList{lead} && back.gone.isEmpty());
    CHECK(!q.timeline()->clipAt(0).mediaMissing);
    write(second, "lens 1, copied again");
    Project::MediaRecheck replaced = q.recheckMissingMedia();
    CHECK(replaced.replaced == QStringList{lead} && replaced.gone.isEmpty());

    // A copy of the project elsewhere keeps finding both files.
    QDir().mkpath(dir + "/elsewhere");
    const QString copy = dir + "/elsewhere/ride.orp";
    CHECK(Project::copyFile(orp, copy));
    Project c;
    CHECK(c.load(copy));
    CHECK(c.mediaPool()->item(lead) &&
          c.mediaPool()->item(lead)->companions == QStringList{second});

    // Relinked to the same clip file: its other files are taken afresh.
    MediaItem moved = take;
    moved.companions = {dir + "/card/other.insv"};
    CHECK(q.mediaPool()->relink(lead, moved));
    CHECK(q.mediaPool()->item(lead)->companions == moved.companions);
    CHECK(q.mediaPool()->item(lead)->missing); // that one isn't there
}

// A bare clip opened with a range (--in / --out on the command line) starts
// trimmed to it: not an edit to undo or a change to save, but saved with the
// project once it is, and its edges still drag out to the whole clip.
void testResetWithClipTrimmed()
{
    QTemporaryDir tmp;
    const QString lead = tmp.path() + "/VID_20250816_103807_00_001.insv";
    MediaItem item{lead, MediaItem::Kind::Clip360, 30000, 2880, 2880, 25.0};
    Project p;
    const int id = p.resetWithClip(item, 0, stitch::LensGuardProfiles::all(),
                                   std::make_pair(qint64(4000), qint64(12000)));
    const ClipItem *c = p.timeline()->clipById(id);
    CHECK(c && c->trimInMs == 4000 && c->trimOutMs == 12000);
    CHECK(!p.modified() && !p.canUndo());
    const QString orp = tmp.path() + "/ride.orp";
    CHECK(p.save(orp));
    Project q;
    CHECK(q.load(orp) && q.timeline()->count() == 1 && q.timeline()->clipAt(0).trimInMs == 4000 &&
          q.timeline()->clipAt(0).trimOutMs == 12000);
    p.timeline()->setClipTrimIn(id, 0);
    p.timeline()->setClipTrimOut(id, 30000);
    c = p.timeline()->clipById(id);
    CHECK(c && c->trimInMs == 0 && c->trimOutMs == 30000);
    // Without a range, the whole clip.
    const int whole = p.resetWithClip(item, 0);
    c = p.timeline()->clipById(whole);
    CHECK(c && c->trimInMs == 0 && c->trimOutMs == 30000);
}

// A bare clip opened (resetWithClip, a file from the command line) keeps
// the files it was probed with, as an import does: a take's other file and
// a split recording's parts are in the pool, saved, and checked.
void testResetWithClipKeepsFiles()
{
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const auto write = [](const QString &path) {
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write("x");
    };
    const QString lead = dir + "/VID_20250816_103807_00_001.insv";
    const QString second = dir + "/VID_20250816_103807_10_001.insv";
    const QString part2 = dir + "/VID_20250816_103807_00_002.insv";
    for (const QString &f : {lead, second, part2})
        write(f);
    MediaItem item{lead, MediaItem::Kind::Clip360, 30000, 2880, 2880, 25.0};
    item.companions = {second};
    item.parts = {{lead, 0, 20000}, {part2, 20000, 10000}};

    Project p;
    p.timeline()->appendClip(dir + "/other.insv", 1000, 25.0);
    const int id = p.resetWithClip(item, 0);
    CHECK(p.timeline()->count() == 1 && p.timeline()->clipById(id) &&
          p.timeline()->clipById(id)->sourcePath == lead);
    CHECK(p.mediaPool()->count() == 1 && p.mediaPool()->item(lead) &&
          p.mediaPool()->item(lead)->companions == QStringList{second} &&
          p.mediaPool()->item(lead)->parts == item.parts);
    CHECK(!p.modified() && !p.canUndo());
    const QString orp = dir + "/ride.orp";
    CHECK(p.save(orp));
    Project q;
    CHECK(q.load(orp));
    CHECK(q.mediaPool()->item(lead) &&
          q.mediaPool()->item(lead)->companions == QStringList{second} &&
          q.mediaPool()->item(lead)->parts == item.parts);
    // Gone: the take by its clip file, the part by its own.
    CHECK(QFile::remove(part2));
    Project::MediaRecheck check = p.recheckMissingMedia();
    CHECK(check.gone == QStringList{part2});
    const SourceGap gone{20000, 30000, part2};
    CHECK(p.timeline()->clipAt(0).sourceGaps == QList<SourceGap>{gone});
    CHECK(QFile::remove(second));
    check = p.recheckMissingMedia();
    CHECK(check.gone == QStringList{lead} && p.timeline()->clipAt(0).mediaMissing);
}

// A recording the camera split over files: its parts are saved with the
// media item (version 22), relative like its source. A part that's gone
// leaves the clip playing the rest, with a gap where it was -- at load, and
// when the files are checked -- and is reported by its own file.
void testRecordingParts()
{
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const auto write = [](const QString &path, const char *text) {
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(text);
    };
    QDir().mkpath(dir + "/card");
    const QString p1 = dir + "/card/VID_20250927_144221_00_019.insv";
    const QString p2 = dir + "/card/VID_20250927_144221_00_020.insv";
    write(p1, "part 1");
    write(p2, "part 2");

    Project p;
    MediaItem rec{p1, MediaItem::Kind::Clip360, 2245000, 3840, 3840, 29.97};
    rec.parts = {{p1, 0, 1799798}, {p2, 1799798, 445500}};
    CHECK(p.mediaPool()->add(rec));
    p.timeline()->appendClip(p1, 2245000, 29.97, 3840, 3840);
    CHECK(p.timeline()->clipAt(0).sourceGaps.isEmpty());
    const QString orp = dir + "/ride.orp";
    CHECK(p.save(orp));
    {
        QFile f(orp);
        CHECK(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        CHECK(text.contains("\"version\":22"));
        CHECK(text.contains(
            "{\"durationMs\":445500,\"source\":\"card/VID_20250927_144221_00_020.insv\","
            "\"startMs\":1799798}"));
    }

    Project q;
    CHECK(q.load(orp));
    CHECK(q.mediaPool()->item(p1) && q.mediaPool()->item(p1)->parts == rec.parts);
    CHECK(q.timeline()->clipAt(0).sourceGaps.isEmpty());

    // Part 2 gone at load: the clip isn't missing, part 2's span is a gap.
    CHECK(QFile::rename(p2, p2 + ".away"));
    Project r;
    CHECK(r.load(orp));
    const SourceGap gone{1799798, 2245298, p2};
    CHECK(!r.mediaPool()->item(p1)->missing && !r.timeline()->clipAt(0).mediaMissing);
    CHECK(r.timeline()->clipAt(0).sourceGaps == QList<SourceGap>{gone});

    // Open meanwhile: reported by the part's own file; the clip, read with
    // the parts of then, is stale.
    Project::MediaRecheck check = q.recheckMissingMedia();
    CHECK(check.gone == QStringList{p2} && check.replaced == QStringList{p1});
    CHECK(!q.timeline()->clipAt(0).mediaMissing &&
          q.timeline()->clipAt(0).sourceGaps == QList<SourceGap>{gone});
    CHECK(QFile::rename(p2 + ".away", p2));
    check = q.recheckMissingMedia();
    CHECK(check.back == QStringList{p2} && check.gone.isEmpty() &&
          check.replaced == QStringList{p1});
    CHECK(q.timeline()->clipAt(0).sourceGaps.isEmpty());

    // A part that wasn't there when the clip went in: a gap known by no file.
    const QString p3 = dir + "/card/VID_20250927_144221_00_021.insv";
    write(p3, "part 3");
    MediaItem gap{p3, MediaItem::Kind::Clip360, 0, 3840, 3840, 29.97};
    gap.path = dir + "/card/VID_20250927_144221_00_019b.insv";
    write(gap.path, "part 1 of another");
    gap.parts = {{gap.path, 0, 1000}, {p3, 3000, 500}};
    CHECK(q.mediaPool()->add(gap));
    q.timeline()->appendClip(gap.path, 3500, 29.97, 3840, 3840);
    CHECK(q.timeline()->clipAt(1).sourceGaps == (QList<SourceGap>{{1000, 3000, QString()}}));

    // An older project's item: no parts, and none read from a single entry.
    Project s;
    MediaItem one{p1, MediaItem::Kind::Clip360, 1799798, 3840, 3840, 29.97};
    one.parts = {{p1, 0, 1799798}};
    CHECK(s.mediaPool()->add(one));
    s.timeline()->appendClip(p1, 1799798, 29.97, 3840, 3840);
    const QString single = dir + "/single.orp";
    CHECK(s.save(single));
    {
        QFile f(single);
        CHECK(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        CHECK(!text.contains("\"parts\"") && !text.contains("\"version\":22"));
    }
}

void testProjectFolder()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString parent = tmp.path();

    CHECK(!projectfolder::nameProblem(QString()).isEmpty());
    CHECK(!projectfolder::nameProblem("  ").isEmpty());
    CHECK(!projectfolder::nameProblem(" trip").isEmpty());
    CHECK(!projectfolder::nameProblem("a/b").isEmpty());
    CHECK(!projectfolder::nameProblem(".hidden").isEmpty());
    CHECK(!projectfolder::nameProblem(QString(201, QLatin1Char('x'))).isEmpty());
    CHECK(projectfolder::nameProblem("Summer trip 2026").isEmpty());

    QString error;
    const QString file = projectfolder::create(parent, "Summer trip", &error);
    CHECK(error.isEmpty());
    CHECK(file == parent + "/Summer trip/Summer trip.orp");
    CHECK(!QFileInfo::exists(file)); // created by the first save, not here
    for (const char *sub : {"cache", "exports", "screenshots"})
        CHECK(QFileInfo(parent + "/Summer trip/" + sub).isDir());
    CHECK(projectfolder::isProjectFolder(file));
    CHECK(projectfolder::cacheDir(file) == parent + "/Summer trip/cache");
    CHECK(projectfolder::exportsDir(file) == parent + "/Summer trip/exports");
    CHECK(projectfolder::screenshotsDir(file) == parent + "/Summer trip/screenshots");

    // Taken: refused, nothing changed.
    CHECK(projectfolder::create(parent, "Summer trip", &error).isEmpty());
    CHECK(!error.isEmpty());
    CHECK(projectfolder::create(parent, "a/b", &error).isEmpty());

    // A loose project file has no folders of its own.
    const QString loose = parent + "/old.orp";
    CHECK(!projectfolder::isProjectFolder(loose));
    CHECK(projectfolder::cacheDir(loose).isEmpty());
    CHECK(projectfolder::exportsDir(QString()).isEmpty());

    // ensure() remakes a folder deleted by hand.
    QDir(parent + "/Summer trip/exports").removeRecursively();
    CHECK(projectfolder::ensure(projectfolder::exportsDir(file)) ==
          parent + "/Summer trip/exports");
    CHECK(QFileInfo(parent + "/Summer trip/exports").isDir());
    CHECK(projectfolder::ensure(QString()).isEmpty());

    // removeUnused() takes back a folder create() made, only while it holds
    // no file; never anything but a project folder.
    const QString fresh = projectfolder::create(parent, "Unused", &error);
    CHECK(projectfolder::removeUnused(fresh));
    CHECK(!QFileInfo::exists(parent + "/Unused"));
    QFile cached(projectfolder::cacheDir(file) + "/kept.bin");
    CHECK(cached.open(QIODevice::WriteOnly));
    cached.close();
    CHECK(!projectfolder::removeUnused(file));
    CHECK(QFileInfo::exists(cached.fileName()));
    CHECK(!projectfolder::removeUnused(loose));
    CHECK(QFileInfo(parent).isDir());
}

// Renaming takes the recovery file along, and changes nothing when that or
// any other step can't be done.
void testRenameWithRecovery()
{
    QTemporaryDir tmp;
    const auto put = [](const QString &path, const QByteArray &text) {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(text) == text.size());
    };
    const auto text = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(none)");
    };
    int n = 0;
    for (const bool loose : {false, true}) {
        const QString parent = tmp.path() + QStringLiteral("/%1").arg(++n);
        CHECK(QDir().mkpath(parent));
        const auto at = [&](const char *name) {
            return loose ? parent + '/' + name + ".orp"
                         : projectfolder::projectFilePath(parent, name);
        };
        const QString file = loose ? at("Trip") : projectfolder::create(parent, "Trip");
        const QString dir = QFileInfo(file).absolutePath();
        put(file, "the project");
        put(Autosave::pathFor(file), "its changes");
        // Another project's changes under the name it would get.
        const QString other = Autosave::pathFor(dir + "/Ride.orp");
        put(other, "someone else's");
        QString error;
        CHECK(projectfolder::rename(file, "Ride", &error).isEmpty());
        CHECK(error.contains("Ride.orp"));
        CHECK(text(file) == "the project" && text(Autosave::pathFor(file)) == "its changes");
        CHECK(text(other) == "someone else's");
        // Also when the project has none of its own to take along.
        CHECK(QFile::rename(Autosave::pathFor(file), dir + "/aside"));
        CHECK(projectfolder::rename(file, "Ride", &error).isEmpty());
        CHECK(text(file) == "the project" && text(other) == "someone else's");
        CHECK(QFile::rename(dir + "/aside", Autosave::pathFor(file)));
        QFile::remove(other);

        // The last step fails: the folder's move, in a parent that can't be
        // written; the files inside have their names back.
        if (!loose) {
            CHECK(QFile::setPermissions(parent, QFile::ReadOwner | QFile::ExeOwner));
            if (!QFileInfo(parent).isWritable()) { // (root's always is)
                CHECK(projectfolder::rename(file, "Ride", &error).isEmpty());
                CHECK(text(file) == "the project");
                CHECK(text(Autosave::pathFor(file)) == "its changes");
            }
            CHECK(QFile::setPermissions(parent,
                                        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        }

        CHECK(projectfolder::rename(file, "Ride", &error) == at("Ride"));
        CHECK(text(at("Ride")) == "the project");
        CHECK(text(Autosave::pathFor(at("Ride"))) == "its changes");
        CHECK(!QFileInfo::exists(file) && !QFileInfo::exists(Autosave::pathFor(file)));
    }
}

// Two windows duplicating a project to one name at once: one gets it, whole;
// the other is refused and takes nothing of it away.
void testDuplicateAtOnce()
{
    QTemporaryDir tmp;
    const QString folder = projectfolder::create(tmp.path(), "Trip");
    const QString loose = tmp.path() + "/Loose.orp";
    {
        Project p;
        CHECK(p.save(folder));
        CHECK(p.save(loose));
    }
    CHECK(QDir().mkpath(projectfolder::cacheDir(folder) + "/plates"));
    constexpr int kScans = 20;
    for (int i = 0; i < kScans; ++i)
        writeFile(projectfolder::cacheDir(folder) + QStringLiteral("/plates/%1.scan").arg(i));
    int wrong = 0;
    for (int round = 0; round < 100; ++round)
        for (const QString &from : {folder, loose}) {
            const QString name = QStringLiteral("Copy %1").arg(round);
            std::atomic<int> ready{0};
            QString made[2];
            std::thread window[2];
            for (int w = 0; w < 2; ++w)
                window[w] = std::thread([&, w] {
                    ++ready;
                    while (ready < 2) { }
                    made[w] = projectfolder::duplicate(from, name);
                });
            for (std::thread &t : window)
                t.join();
            const QString copy = made[0].isEmpty() ? made[1] : made[0];
            Project p;
            bool ok = made[0].isEmpty() != made[1].isEmpty() && p.load(copy);
            if (from == folder)
                ok =
                    ok &&
                    QDir(projectfolder::cacheDir(copy) + "/plates").entryList(QDir::Files).size() ==
                        kScans;
            wrong += !ok;
        }
    if (wrong)
        std::printf("  %d of 200 pairs of duplicates went wrong\n", wrong);
    CHECK(wrong == 0);
}

// changeCount(): every change to the document counts, whether it was
// already modified or not; saving and loading don't.
void testChangeCount()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    Project p;
    CHECK(p.changeCount() == 0);
    p.timeline()->appendClip("a.insv", 10000, 30.0);
    const quint64 one = p.changeCount();
    CHECK(one > 0);
    CHECK(p.modified());
    MediaItem item;
    item.path = tmp.path() + "/b.mp4";
    item.kind = MediaItem::Kind::Video;
    p.mediaPool()->add(item); // already modified: still a change
    const quint64 two = p.changeCount();
    CHECK(two > one);
    const QString file = tmp.path() + "/p.orp";
    CHECK(p.save(file));
    CHECK(p.changeCount() == two);
    p.undo();
    CHECK(p.changeCount() > two);
    const quint64 three = p.changeCount();
    CHECK(p.load(file));
    CHECK(p.changeCount() == three);
}

// Autosave's recovery file: written while there are unsaved changes, gone
// once they're saved or discarded, recovered as a modified project, carried
// along by a rename; an older one than the project file is stale.
void testAutosave()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    auto setTime = [](const QString &path, const QDateTime &t) {
        QFile f(path);
        if (f.open(QIODevice::ReadWrite))
            f.setFileTime(t, QFileDevice::FileModificationTime);
    };
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString recovery = Autosave::pathFor(file);
    CHECK(recovery == file + ".autosave");

    Project p;
    p.timeline()->appendClip(tmp.path() + "/a.insv", 10000, 30.0);
    CHECK(p.save(file));
    setTime(file, QDateTime::currentDateTime().addSecs(-60));
    Autosave autosave(&p, 3600 * 1000);
    autosave.tick();
    CHECK(!QFileInfo::exists(recovery)); // nothing unsaved

    p.timeline()->appendClip(tmp.path() + "/b.insv", 10000, 30.0);
    CHECK(p.modified());
    autosave.tick();
    CHECK(QFileInfo::exists(recovery));
    CHECK(Autosave::hasRecovery(file));
    {
        Project saved;
        CHECK(saved.load(file) && saved.timeline()->count() == 1); // the file is untouched
        Project q;
        CHECK(q.recover(recovery, file));
        CHECK(q.filePath() == file && q.modified());
        CHECK(q.timeline()->count() == 2);
        if (q.timeline()->count() == 2)
            CHECK(q.timeline()->clipAt(1).sourcePath == tmp.path() + "/b.insv");
    }

    // Saved: gone.
    CHECK(p.save(file));
    CHECK(!QFileInfo::exists(recovery) && !Autosave::hasRecovery(file));

    // Discarded: gone.
    p.timeline()->appendClip(tmp.path() + "/c.insv", 10000, 30.0);
    autosave.tick();
    CHECK(QFileInfo::exists(recovery));
    autosave.discard();
    CHECK(!QFileInfo::exists(recovery));

    // Another project: the old one's goes.
    autosave.tick();
    CHECK(QFileInfo::exists(recovery));
    const QString other = projectfolder::create(tmp.path(), "Other");
    CHECK(p.save(other));
    CHECK(!QFileInfo::exists(recovery));

    // Stale: older than the project file.
    {
        QFile f(recovery);
        CHECK(f.open(QIODevice::WriteOnly));
    }
    setTime(recovery, QDateTime::currentDateTime().addSecs(-3600));
    CHECK(!Autosave::hasRecovery(file));

    // A rename takes it along, folder and loose.
    setTime(recovery, QDateTime::currentDateTime().addSecs(3600));
    const QString renamed = projectfolder::rename(file, "Trip");
    CHECK(!renamed.isEmpty() && QFileInfo::exists(Autosave::pathFor(renamed)));
    CHECK(Autosave::hasRecovery(renamed));
    const QString loose = tmp.path() + "/Loose.orp";
    CHECK(p.save(loose));
    {
        QFile f(Autosave::pathFor(loose));
        CHECK(f.open(QIODevice::WriteOnly));
    }
    const QString free = projectfolder::rename(loose, "Free");
    CHECK(QFileInfo::exists(Autosave::pathFor(free)) &&
          !QFileInfo::exists(Autosave::pathFor(loose)));
}

// A measured sync / seam fine-tune isn't an unsaved change: it goes straight
// into the project file, leaving the file's other contents (and unsaved
// edits) alone, and keeps a recovery file newer than the project file.
void testMeasurementsWritten()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString a = tmp.path() + "/a.insv", b = tmp.path() + "/b.insv";
    auto savedClip = [&](int i) {
        Project q;
        CHECK(q.load(file));
        return i < q.timeline()->count() ? q.timeline()->clipAt(i) : ClipItem{};
    };

    Project p;
    p.timeline()->appendClip(a, 10000, 30.0);
    p.timeline()->appendClip(b, 10000, 30.0);
    p.timeline()->appendClip(a, 10000, 30.0);
    p.timeline()->setSourceSyncAdjust(a, -1.5); // untitled: waits for the save
    CHECK(p.save(file));
    CHECK(savedClip(0).measured.syncAdjustMs == -1.5);

    p.timeline()->setSourceSyncAdjust(a, -3.1);
    p.timeline()->setSourceSeamCorrection(b, {{-0.5, 0.25, 0.1}}, 2);
    CHECK(!p.modified()); // not an edit
    orbiscore::SeamCorrection seam{{1.0, 1.0, 1.0}};
    CHECK(p.timeline()->sourceSyncAdjust(a) == -3.1);
    CHECK(std::isnan(p.timeline()->sourceSyncAdjust(b)));
    CHECK(std::isnan(p.timeline()->sourceSyncAdjust(tmp.path() + "/c.insv")));
    CHECK(p.timeline()->sourceSeamCorrection(b, 2, seam) && seam.lens1RotDeg[1] == 0.25);
    CHECK(!p.timeline()->sourceSeamCorrection(b, 1, seam) &&
          seam.lens1RotDeg[1] == 0.0); // another guard
    CHECK(!p.timeline()->sourceSeamCorrection(a, 2, seam));
    CHECK(savedClip(0).measured.syncAdjustMs == -3.1 && savedClip(2).measured.syncAdjustMs == -3.1);
    CHECK(std::isnan(savedClip(1).measured.syncAdjustMs));
    CHECK(savedClip(1).measured.seamAdjustGuard == 2 &&
          savedClip(1).measured.seamCorrection.lens1RotDeg[1] == 0.25);

    // A fine-tune under the older key was measured against the older timing:
    // left out on load (measured again), and taken out when the new one is
    // written.
    auto fileText = [&] {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        return f.readAll();
    };
    {
        QByteArray text = fileText();
        CHECK(text.contains("\"syncFineTuneMs\"") && !text.contains("\"syncAdjustMs\""));
        text.replace("\"syncFineTuneMs\"", "\"syncAdjustMs\"");
        QFile f(file);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(text);
    }
    CHECK(std::isnan(savedClip(0).measured.syncAdjustMs) &&
          std::isnan(savedClip(2).measured.syncAdjustMs));
    p.timeline()->setSourceSyncAdjust(a, 0.4);
    CHECK(savedClip(0).measured.syncAdjustMs == 0.4 && !fileText().contains("\"syncAdjustMs\""));

    // The lens colour likewise: per source and lens guard, straight into the file.
    orbiscore::LensColour colour;
    colour.logRatio[2] = -0.06;
    colour.slope[0] = 0.004;
    colour.spread = 0.2;
    p.timeline()->setSourceLensColour(b, colour, 2);
    CHECK(!p.modified());
    orbiscore::LensColour got;
    CHECK(p.timeline()->sourceLensColour(b, 2, got) && got == colour);
    CHECK(!p.timeline()->sourceLensColour(b, 1, got) && got == orbiscore::LensColour{});
    CHECK(!p.timeline()->sourceLensColour(a, 2, got));
    CHECK(savedClip(1).measured.lensColourGuard == 2 && savedClip(1).measured.lensColour == colour);
    CHECK(savedClip(0).measured.lensColourGuard == -1);

    // With unsaved edits: only the measurement reaches the file.
    p.timeline()->appendClip(b, 10000, 30.0);
    CHECK(p.modified());
    Autosave autosave(&p, 3600 * 1000);
    autosave.tick();
    {
        QFile f(Autosave::pathFor(file)); // make it older than the file will be
        if (f.open(QIODevice::ReadWrite))
            f.setFileTime(QDateTime::currentDateTime().addSecs(-60),
                          QFileDevice::FileModificationTime);
    }
    p.timeline()->setSourceSyncAdjust(b, 2.0);
    CHECK(p.modified());
    {
        Project q;
        CHECK(q.load(file) && q.timeline()->count() == 3);
        if (q.timeline()->count() == 3)
            CHECK(q.timeline()->clipAt(1).measured.syncAdjustMs == 2.0);
    }
    CHECK(Autosave::hasRecovery(file)); // rewritten after the file
}

// A camera calibration with lenses the reader takes, for tests that need one.
stitch::LensCalibration sampleCalibration()
{
    stitch::LensCalibration cal;
    cal.serial = "IAHEA25088AYDQ";
    cal.lensGuard = 2;
    cal.created = "2026-11-02T10:00:00Z";
    cal.squareMm = 41.96;
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt e;
        e.xi = 2, e.fx = 4294.03 - 16 * i, e.fy = 4293.86, e.cx = 2703.31 + 5370 * i;
        e.cy = 2684.03, e.w = 10752, e.h = 5376, e.focalRefW = 5312;
        cal.fileLenses[i] = e;
        e.fx -= 23.7;
        cal.lenses[i] = e;
    }
    return cal;
}

// A measured value isn't an edit, so undo and redo keep it: undoing an edit
// made before the measurement or while it landed, and saving, still has it.
// A seam fine-tune holds for the calibration it was measured through:
// undoing a calibration change brings back the one measured through the old
// calibration, redoing it the one measured through the new one, and the file
// gets only the one for its own.
void testMeasurementsSurviveUndo()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using M = stitch::PreviewStitchConfig::Method;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString a = tmp.path() + "/a.insv";
    auto savedClip = [&] {
        Project q;
        CHECK(q.load(file));
        return q.timeline()->count() > 0 ? q.timeline()->clipAt(0) : ClipItem{};
    };

    Project p;
    Timeline *tl = p.timeline();
    tl->appendClip(a, 10000, 30.0);
    setFileStitch(p, a, G::Premium, M::DepthSeam, std::nullopt);
    CHECK(p.save(file) && p.load(file)); // an undo history that starts here

    // Measured, then an edit, undone: the speed goes back, the value stays,
    // and the save after it keeps it.
    tl->setSourceSyncAdjust(a, 7.0);
    tl->setClipSpeed(tl->clipAt(0).id, 2.0);
    p.undo();
    CHECK(tl->clipAt(0).speed == 1.0 && tl->clipAt(0).measured.syncAdjustMs == 7.0);
    CHECK(p.save(file));
    CHECK(savedClip().speed == 1.0 && savedClip().measured.syncAdjustMs == 7.0);
    p.redo();
    CHECK(tl->clipAt(0).speed == 2.0 && tl->clipAt(0).measured.syncAdjustMs == 7.0);

    // Measured while an edit hasn't settled yet: the same.
    tl->setClipSpeed(tl->clipAt(0).id, 3.0);
    tl->setSourceSyncAdjust(a, 9.0);
    p.undo();
    CHECK(tl->clipAt(0).speed == 2.0 && tl->clipAt(0).measured.syncAdjustMs == 9.0);
    p.redo();
    CHECK(tl->clipAt(0).speed == 3.0 && tl->clipAt(0).measured.syncAdjustMs == 9.0);

    // Per calibration.
    const stitch::LensCalibration cal = sampleCalibration();
    tl->setSourceSeamCorrection(a, {{-0.5, 0.25, 0.1}}, int(G::Premium));
    setFileStitch(p, a, G::Premium, M::DepthSeam, cal); // drops it
    CHECK(tl->clipAt(0).measured.seamAdjustGuard == -1);
    tl->setSourceSeamCorrection(a, {{0.3, -0.1, 0.0}}, int(G::Premium));
    p.undo();
    CHECK(!tl->clipAt(0).sourceStitch.lensCalibration &&
          tl->clipAt(0).measured.seamAdjustGuard == int(G::Premium) &&
          tl->clipAt(0).measured.seamCorrection.lens1RotDeg[1] == 0.25);
    p.redo();
    CHECK(tl->clipAt(0).sourceStitch.lensCalibration == cal &&
          tl->clipAt(0).measured.seamAdjustGuard == int(G::Premium) &&
          tl->clipAt(0).measured.seamCorrection.lens1RotDeg[0] == 0.3);
    // The file was saved without the calibration: it has the first one.
    CHECK(!savedClip().sourceStitch.lensCalibration &&
          savedClip().measured.seamCorrection.lens1RotDeg[1] == 0.25);
    CHECK(savedClip().measured.syncAdjustMs == 9.0);
}

// A recovery file knows which save it was made from. A measurement written
// into the project file doesn't make it stale, also when the app stopped
// before the recovery file got the measurement too (recovering then takes the
// measurement from the file); a save after it does, whatever the times say.
void testRecoveryOfSave()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString recovery = Autosave::pathFor(file);
    const QString a = tmp.path() + "/a.insv";
    auto read = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    auto write = [](const QString &path, const QByteArray &bytes, int secondsFromNow) {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size());
        f.flush(); // or closing it sets the time again
        f.setFileTime(QDateTime::currentDateTime().addSecs(secondsFromNow),
                      QFileDevice::FileModificationTime);
    };

    Project p;
    p.timeline()->appendClip(a, 10000, 30.0);
    CHECK(p.save(file));
    Autosave autosave(&p, 3600 * 1000);
    p.timeline()->setClipTrimOut(p.timeline()->clipAt(0).id, 6000);
    autosave.tick();
    CHECK(Autosave::hasRecovery(file));
    CHECK(!Project::recoveryBase(read(recovery)).isEmpty());

    // Measured, and the app stops before the recovery file is written again.
    const QByteArray autosaved = read(recovery);
    p.timeline()->setSourceSyncAdjust(a, 5.0);
    write(recovery, autosaved, -60); // older than the project file
    CHECK(Autosave::hasRecovery(file));
    {
        Project q;
        CHECK(q.recover(recovery, file));
        CHECK(q.modified() && q.timeline()->count() == 1);
        if (q.timeline()->count() == 1)
            CHECK(q.timeline()->clipAt(0).trimOutMs == 6000 &&
                  q.timeline()->clipAt(0).measured.syncAdjustMs == 5.0);
    }

    // Saved after it: stale, though newer than the project file.
    CHECK(p.save(file));
    CHECK(!QFileInfo::exists(recovery));
    write(recovery, autosaved, 60);
    CHECK(!Autosave::hasRecovery(file));
}

// One editor per project: a second lock on a project file fails while the
// first is held and names its process; the lock file goes with the lock; one
// left by a process that's gone is taken over; a folder without room for a
// lock file opens unguarded; Rename waits until the other editor closes it.
void testProjectLock()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    Project p;
    CHECK(p.save(file));
    CHECK(ProjectLock::pathFor(file) == file + ".lock");
    {
        ProjectLock first(file);
        CHECK(first.state() == ProjectLock::State::Locked);
        CHECK(QFileInfo::exists(ProjectLock::pathFor(file)));
        ProjectLock second(file);
        CHECK(second.state() == ProjectLock::State::HeldElsewhere);
        CHECK(second.holderPid() == QCoreApplication::applicationPid() &&
              second.holderHost().isEmpty());
        QString error;
        CHECK(projectfolder::rename(file, "Trip", &error).isEmpty() && !error.isEmpty());
        CHECK(QFileInfo::exists(file));
    }
    CHECK(!QFileInfo::exists(ProjectLock::pathFor(file)));
    CHECK(ProjectLock(file).state() == ProjectLock::State::Locked);

    // Left by a crash: its process is gone.
    QProcess gone;
#ifdef _WIN32
    gone.start("cmd", {"/c", "exit"});
#else
    gone.start("true", {});
#endif
    CHECK(gone.waitForStarted());
    const qint64 pid = gone.processId();
    CHECK(gone.waitForFinished());
    {
        QFile f(ProjectLock::pathFor(file));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(QByteArray::number(pid) + "\n" + QCoreApplication::applicationName().toUtf8() +
                "\n" + ProjectLock::thisMachine().toUtf8() + "\n");
    }
    CHECK(ProjectLock(file).state() == ProjectLock::State::Locked);

    // Renamed once nobody holds it, without leaving a lock file behind.
    const QString renamed = projectfolder::rename(file, "Trip");
    CHECK(!renamed.isEmpty() && !QFileInfo::exists(ProjectLock::pathFor(renamed)));

    // A folder that can't take a lock file (not checked as root, who can).
    const QString readOnly = tmp.path() + "/ro";
    CHECK(QDir().mkpath(readOnly));
    CHECK(p.save(readOnly + "/Ride.orp"));
    QFile::setPermissions(readOnly, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    if (!QFileInfo(readOnly).isWritable())
        CHECK(ProjectLock(readOnly + "/Ride.orp").state() == ProjectLock::State::Unavailable);
    QFile::setPermissions(readOnly,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

// A seam fine-tune measured by an older estimator (lens-1 rotation only, no
// "method"; or on the X5's lens model before the exchange, method 2) isn't
// read back: the clip is measured again.
void testOldSeamMeasurement()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString a = tmp.path() + "/a.insv";
    {
        Project p;
        p.timeline()->appendClip(a, 10000, 30.0);
        p.timeline()->setSourceSeamCorrection(a, {{-0.5, 0.25, 0.1}, {0.001, 0.0}, 1.001}, 2);
        CHECK(p.save(file));
    }
    {
        Project q;
        CHECK(q.load(file) && q.timeline()->count() == 1);
        orbiscore::SeamCorrection seam;
        CHECK(q.timeline()->sourceSeamCorrection(a, 2, seam) && seam.radialScale == 1.001);
    }
    // Rewritten as the older estimator saved it.
    QFile f(file);
    CHECK(f.open(QIODevice::ReadOnly));
    QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    QJsonObject timeline = doc["timeline"].toObject();
    QJsonArray clips = timeline["clips"].toArray();
    QJsonObject clip = clips[0].toObject();
    clip["seamAdjust"] = QJsonObject{{"deg", QJsonArray{-0.5, 0.25, 0.1}}, {"lensGuard", 2}};
    clips[0] = clip;
    timeline["clips"] = clips;
    doc["timeline"] = timeline;
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(doc).toJson());
    f.close();
    Project q;
    CHECK(q.load(file) && q.timeline()->count() == 1);
    orbiscore::SeamCorrection seam;
    CHECK(!q.timeline()->sourceSeamCorrection(a, 2, seam) && seam == orbiscore::SeamCorrection{});
    CHECK(q.timeline()->clipAt(0).measured.seamAdjustGuard == -1);

    // Measured on the X5's lens model before its radial models were
    // exchanged ("method" 2): measured again too.
    clip["seamAdjust"] = QJsonObject{{"deg", QJsonArray{-0.5, 0.25, 0.1}},
                                     {"centre", QJsonArray{0.001, 0.0}},
                                     {"scale", 1.001},
                                     {"lensGuard", 2},
                                     {"method", 2}};
    clips[0] = clip;
    timeline["clips"] = clips;
    doc["timeline"] = timeline;
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(doc).toJson());
    f.close();
    Project r;
    CHECK(r.load(file) && r.timeline()->count() == 1);
    CHECK(!r.timeline()->sourceSeamCorrection(a, 2, seam));
    CHECK(r.timeline()->clipAt(0).measured.seamAdjustGuard == -1);
}

// A lens colour from another estimator (a "method" this build doesn't know)
// isn't read back: the clip is measured again. One from this one is.
void testLensColourMethod()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Ride");
    const QString a = tmp.path() + "/a.insv";
    orbiscore::LensColour colour;
    colour.logRatio[0] = 0.03;
    colour.slope[1] = -0.002;
    {
        Project p;
        p.timeline()->appendClip(a, 10000, 30.0);
        p.timeline()->setSourceLensColour(a, colour, 2);
        CHECK(p.save(file));
    }
    {
        Project q;
        CHECK(q.load(file) && q.timeline()->count() == 1);
        orbiscore::LensColour got;
        CHECK(q.timeline()->sourceLensColour(a, 2, got) && got == colour);
    }
    QFile f(file);
    CHECK(f.open(QIODevice::ReadOnly));
    QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    QJsonObject timeline = doc["timeline"].toObject();
    QJsonArray clips = timeline["clips"].toArray();
    QJsonObject clip = clips[0].toObject();
    QJsonObject lc = clip["lensColour"].toObject();
    CHECK(lc["method"].toInt() == orbiscore::kLensColourMethod);
    lc["method"] = orbiscore::kLensColourMethod + 1;
    clip["lensColour"] = lc;
    clips[0] = clip;
    timeline["clips"] = clips;
    doc["timeline"] = timeline;
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(doc).toJson());
    f.close();
    Project q;
    CHECK(q.load(file) && q.timeline()->count() == 1);
    CHECK(q.timeline()->clipAt(0).measured.lensColourGuard == -1);
}

void testProjectLibrary()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString listFile = tmp.path() + "/data/projects.json";
    const QString folder = tmp.path() + "/Projects";

    // Two project folders in the projects folder, one loose file elsewhere,
    // and a folder that isn't a project.
    const QString a = projectfolder::create(folder, "Alpha");
    const QString b = projectfolder::create(folder, "Beta");
    writeFile(a);
    writeFile(b);
    QDir().mkpath(folder + "/not a project");
    const QString loose = tmp.path() + "/loose.orp";
    writeFile(loose);

    const QDateTime t0 = QDateTime::fromString("2026-10-01T10:00:00.000", Qt::ISODateWithMs);
    {
        ProjectLibrary lib(listFile);
        lib.load(); // no file yet
        CHECK(lib.projectsFolder() == ProjectLibrary::standardProjectsFolder());
        CHECK(lib.setProjectsFolder(folder));
        auto e = lib.entries();
        CHECK(e.size() == 2); // found by the scan
        for (const auto &x : e)
            CHECK(!x.lastOpened.isValid());

        CHECK(lib.noteOpened(loose, t0));
        CHECK(lib.noteOpened(b, t0.addSecs(60)));
        e = lib.entries();
        CHECK(e.size() == 3);
        if (e.size() == 3) {
            // Newest first; found-only projects sort by their file time (now).
            CHECK(e[0].path == a && !e[0].lastOpened.isValid());
            CHECK(e[1].path == b && e[1].lastOpened == t0.addSecs(60));
            CHECK(e[2].path == loose);
        }
    }
    {
        // Persisted: a fresh library reads the same list and folder.
        ProjectLibrary lib(listFile);
        lib.load();
        CHECK(lib.projectsFolder() == folder);
        CHECK(lib.entries().size() == 3);

        // Remove from list: a listed loose file is gone; a found project is
        // hidden (its files stay) until it's opened again.
        CHECK(lib.remove(loose));
        CHECK(lib.remove(a));
        auto e = lib.entries();
        CHECK(e.size() == 1 && e[0].path == b);
        CHECK(QFileInfo::exists(a) && QFileInfo::exists(loose));
        CHECK(lib.noteOpened(a, t0.addSecs(120)));
        e = lib.entries();
        CHECK(e.size() == 2 && e[0].path == a);

        // A listed project whose file is gone stays listed (the card says so).
        QFile::remove(b);
        CHECK(lib.entries().size() == 2);
    }
    {
        ProjectLibrary lib(listFile);
        lib.load();
        CHECK(lib.entries().size() == 2);
        CHECK(lib.setProjectsFolder(QString())); // back to the standard one
        CHECK(lib.projectsFolder() == ProjectLibrary::standardProjectsFolder());
    }
    {
        // A change without load() first (a project opened from the command
        // line) keeps what's in the file.
        ProjectLibrary first(listFile);
        CHECK(first.setProjectsFolder(folder));
        ProjectLibrary lib(listFile);
        CHECK(lib.noteOpened(loose, t0.addSecs(300)));
        lib.load();
        CHECK(lib.projectsFolder() == folder);
        CHECK(lib.entries().size() == 3);
        CHECK(lib.entries().constFirst().path == loose);
    }
    {
        // A file that isn't a library is ignored, not fatal.
        QFile f(listFile);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("{\"format\": \"something else\"}");
        f.close();
        ProjectLibrary lib(listFile);
        lib.load();
        CHECK(lib.projectsFolder() == ProjectLibrary::standardProjectsFolder());
    }
    // A list that can't be understood is left as it is by every change.
    for (const QByteArray &bytes :
         {QByteArray("{\"format\": \"something else\"}"), QByteArray("{\"format\": \"orbis-re"),
          QByteArray(R"({"format":"orbis-reframe-library","version":2,"projects":[],"new":1})")}) {
        const auto put = [&](const QByteArray &b) {
            QFile f(listFile);
            CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(b) == b.size());
        };
        const auto bytesNow = [&] {
            QFile f(listFile);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        put(bytes);
        ProjectLibrary lib(listFile);
        QString error;
        CHECK(!lib.load(&error) && error.contains("projects.json"));
        CHECK(error.contains("newer") == bytes.contains("version"));
        for (int change = 0; change < 5; ++change) {
            error.clear();
            CHECK(!(change == 0   ? lib.noteOpened(loose, t0, &error)
                    : change == 1 ? lib.setProjectsFolder(folder, &error)
                    : change == 2 ? lib.remove(loose, &error)
                    : change == 3 ? lib.renamed(loose, a, &error)
                                  : lib.add(loose, &error)));
            CHECK(!error.isEmpty() && bytesNow() == bytes);
        }
        put(QByteArray()); // nothing in it to lose
        CHECK(lib.noteOpened(loose, t0) && lib.load());
    }
}

void testProjectSummary()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString file = projectfolder::create(tmp.path(), "Trip");
    const QString clipA = tmp.path() + "/a.insv";
    const QString clipB = tmp.path() + "/b.insv";
    const QString song = tmp.path() + "/song.wav";
    writeFile(clipA);
    writeFile(clipB);
    writeFile(song);
    {
        Project p;
        const int a = p.timeline()->appendClip(clipA, 10000, 30.0);
        p.timeline()->appendClip(clipB, 6000, 30.0);
        p.timeline()->setClipTrimOut(a, 4000);
        const int track = p.timeline()->addTrack(Track::Kind::Audio, "Music");
        p.timeline()->addAudioClip(track, song, 20000, 0);
        CHECK(p.save(file));
    }
    ProjectSummary s = ProjectSummary::read(file);
    CHECK(s.name == "Trip");
    CHECK(!s.fileMissing && s.error.isEmpty());
    CHECK(s.clipCount == 2);
    CHECK(s.durationMs == 10000);
    CHECK(s.missingMedia == 0);
    CHECK(s.firstClip == clipA);

    QFile::remove(clipB);
    QFile::remove(song);
    s = ProjectSummary::read(file);
    CHECK(s.missingMedia == 2);

    // A recording's later file and one that's only in the pool count too, a
    // file cut in two once.
    {
        const QString part = tmp.path() + "/part2.insv", unused = tmp.path() + "/unused.mp4";
        writeFile(part);
        writeFile(unused);
        MediaItem take{clipA, MediaItem::Kind::Clip360, 10000, 3840, 3840, 30.0};
        take.parts = {{clipA, 0, 5000}, {part, 5000, 5000}};
        Project p;
        p.mediaPool()->add(take);
        p.mediaPool()->add({unused, MediaItem::Kind::Video, 1000, 1920, 1080, 30.0});
        const int id = p.timeline()->appendClip(clipA, 10000, 30.0);
        p.timeline()->duplicateClip(id);
        CHECK(p.save(file));
        CHECK(ProjectSummary::read(file).missingMedia == 0);
        QFile::remove(part);
        QFile::remove(unused);
        CHECK(ProjectSummary::read(file).missingMedia == 2);
    }

    QFile f(file);
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("not json");
    f.close();
    s = ProjectSummary::read(file);
    CHECK(!s.error.isEmpty());

    s = ProjectSummary::read(tmp.path() + "/gone/gone.orp");
    CHECK(s.fileMissing && s.name == "gone");
}

} // namespace

// A flat video on the main track (ClipItem::flat): its fit and edits round
// trip, the 360 fields aren't written, and the file is version 11 only while
// it has one -- a project without stays readable by the builds before.
// The app's kept calibrations: one per camera and guard, found again for a
// clip whose file carries the calibration it was made against, and only then.
void testLensCalibrationStore()
{
    QStandardPaths::setTestModeEnabled(true); // not the user's data folder
    stitch::LensCalibration cal;
    cal.serial = "IAHEA25088AYDQ";
    cal.lensGuard = 0;
    cal.created = "2026-11-02T10:00:00Z";
    cal.squareMm = 41.96;
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt e;
        e.xi = 2, e.fx = 4294.03 - 16 * i, e.fy = 4293.86, e.cx = 2703.31 + 5370 * i;
        e.cy = 2684.03, e.w = 10752, e.h = 5376, e.focalRefW = 5312;
        cal.fileLenses[i] = e;
        e.fx -= 23.7;
        cal.lenses[i] = e;
    }
    QString err;
    CHECK(lenscal::Save(cal, &err));
    CHECK(QFile::exists(lenscal::StoreDir() + "/IAHEA25088AYDQ-none.json"));
    CHECK(lenscal::Load("IAHEA25088AYDQ", 0) == cal);
    CHECK(!lenscal::Load("IAHEA25088AYDQ", 2)); // another guard
    CHECK(!lenscal::Load("OTHER", 0));
    CHECK(lenscal::ForClip("IAHEA25088AYDQ", 0, cal.fileLenses[0], cal.fileLenses[1]) == cal);
    orbiscore::LensCalibExt other = cal.fileLenses[1];
    other.fx += 1; // a file with another calibration: not for it
    CHECK(!lenscal::ForClip("IAHEA25088AYDQ", 0, cal.fileLenses[0], other));
    // Measured against the X5's strings as the reader read them before --
    // the blocks in order, idx 16-21 as p1 p2 s1..s4, the radial models
    // exchanged or not -- it still matches the file as read now: the
    // blocks reversed (field 80) and the terms read as Gyroflow does.
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt &e = cal.fileLenses[i];
        e.k[0] = 0.23 + 0.02 * i, e.yaw = 0.241 - 0.33 * i, e.pitch = 0.068 - 0.2 * i;
        e.roll = 89.993 - 1.4 * i, e.tz = -0.0318 * i;
        e.p[0] = -0.0014 - i * 0.001, e.p[1] = 0.0004, e.s[0] = -0.004 + i * 0.001;
        e.s[1] = -0.0033, e.s[2] = 0.002, e.s[3] = 0.0004 + i * 0.002;
    }
    const auto readNow = [](orbiscore::LensCalibExt raw0, orbiscore::LensCalibExt raw1) {
        for (orbiscore::LensCalibExt *e : {&raw0, &raw1}) {
            // Idx 16-21 as the old reading had them, Gyroflow's way.
            const orbiscore::LensCalibExt t = *e;
            e->p[0] = t.p[1], e->p[1] = t.p[0], e->pr[0] = t.s[1], e->pr[1] = t.s[0];
            e->s[0] = t.s[2], e->s[2] = t.s[3], e->s[1] = e->s[3] = 0;
        }
        orbiscore::ReverseInsvCalibrationBlocks(raw0, raw1);
        return std::array<orbiscore::LensCalibExt, 2>{raw0, raw1};
    };
    using Match = stitch::LensCalibration::FileMatch;
    // As read before the exchange.
    CHECK(lenscal::Save(cal, &err));
    auto now = readNow(cal.fileLenses[0], cal.fileLenses[1]);
    CHECK(lenscal::ForClip("IAHEA25088AYDQ", 0, now[0], now[1]) == cal);
    CHECK(cal.matchFile(now[0], now[1]) == Match::Earlier);
    // As read with the radial models exchanged.
    {
        orbiscore::LensCalibExt raw0 = cal.fileLenses[0], raw1 = cal.fileLenses[1];
        orbiscore::ExchangeRadialModels(cal.fileLenses[0], cal.fileLenses[1]);
        CHECK(lenscal::Save(cal, &err));
        now = readNow(raw0, raw1);
        CHECK(lenscal::ForClip("IAHEA25088AYDQ", 0, now[0], now[1]) == cal);
        CHECK(cal.matchFile(now[0], now[1]) == Match::Earlier);
        now[1].fx += 1;
        CHECK(!lenscal::ForClip("IAHEA25088AYDQ", 0, now[0], now[1]));
        now[1].fx -= 1;
        // Applied lens for lens, without the growing tangential terms it
        // was fitted without.
        orbiscore::LensCalibExt a = now[0], b = now[1];
        CHECK(a.pr[0] != 0 && b.pr[1] != 0);
        stitch::ApplyLensCalibration(cal, a, b);
        CHECK(a.fx == cal.lenses[0].fx && b.fx == cal.lenses[1].fx && a.pr[0] == 0 && b.pr[1] == 0);
        now = readNow(raw0, raw1);
    }
    // Measured as read now: lens for lens, the file's growing terms kept;
    // on the same camera's photo (blocks in order, no field 80) each lens
    // is the other one.
    cal.fileLenses = now;
    CHECK(lenscal::Save(cal, &err));
    CHECK(cal.matchFile(now[0], now[1]) == Match::Current);
    {
        orbiscore::LensCalibExt a = now[0], b = now[1];
        stitch::ApplyLensCalibration(cal, a, b);
        CHECK(a.fx == cal.lenses[0].fx && a.pr[0] == now[0].pr[0] && b.pr[1] == now[1].pr[1]);
        orbiscore::LensCalibExt p0 = now[0], p1 = now[1];
        orbiscore::ReverseInsvCalibrationBlocks(p0, p1); // the photo's reading
        CHECK(cal.matchFile(p0, p1) == Match::Reversed);
        CHECK(lenscal::ForClip("IAHEA25088AYDQ", 0, p0, p1) == cal);
        stitch::ApplyLensCalibration(cal, p0, p1);
        CHECK(p0.fx == cal.lenses[1].fx && p1.fx == cal.lenses[0].fx &&
              p0.yaw == -cal.lenses[1].yaw && p0.roll == cal.lenses[1].roll &&
              std::abs(p0.cx - (cal.lenses[1].cx - 0.5 * cal.lenses[1].w)) < 1e-9);
    }
    QDir(lenscal::StoreDir()).removeRecursively();
    QStandardPaths::setTestModeEnabled(false);
}

// A clip's own lens calibration: kept on every clip of its file, saved per
// clip in full (the project stitches the same without the app's copy),
// undoable; setting it drops the seam measured through the old one; the
// version goes up only while a clip has one.
void testLensCalibrationJson()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    QTemporaryDir tmp;
    const QString a = tmp.path() + "/a.insv";
    writeFile(a);
    const QString file = tmp.path() + "/cal.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    stitch::LensCalibration cal;
    cal.serial = "IAHEA25088AYDQ";
    cal.lensGuard = 2;
    cal.created = "2026-11-02T10:00:00Z";
    cal.squareMm = 41.96;
    cal.rmsPx[0] = 0.22, cal.rmsPx[1] = 0.21;
    cal.transferDeg = 0.019;
    cal.coverageDeg[0] = 100, cal.coverageDeg[1] = 95;
    for (int i = 0; i < 2; ++i) {
        orbiscore::LensCalibExt e;
        e.xi = 2, e.fx = 4294.03 + i, e.fy = 4293.86, e.cx = 2703.31 + 5370 * i, e.cy = 2684.03;
        e.yaw = 0.241 / 3, e.pitch = 0.068, e.roll = 89.993, e.tz = -0.031796 * i;
        e.k[0] = 0.22969893, e.k[3] = -3.16975212, e.p[1] = 0.00040147, e.s[2] = 0.00195414;
        e.w = 10752, e.h = 5376, e.focalRefW = 5312, e.type = 113;
        cal.fileLenses[i] = e;
        e.fx *= 0.9947, e.yaw += 0.1234567890123;
        cal.lenses[i] = e;
    }

    QString err;
    {
        Project p;
        Timeline *tl = p.timeline();
        const int a1 = tl->appendClip(a, 10000, 30.0, 7680, 3840, 2);
        tl->setSourceSeamCorrection(a, {{-0.5, 0.25, 0.1}}, 2);
        CHECK(!tl->clipById(a1)->sourceStitch.lensCalibration);
        setFileStitch(p, a, G::Premium, stitch::PreviewStitchConfig::Method::DepthSeam, cal);
        const int a2 = tl->appendClip(a, 10000, 30.0, 7680, 3840, 2); // the same file
        CHECK(tl->clipById(a1)->sourceStitch.lensCalibration == cal &&
              tl->clipById(a2)->sourceStitch.lensCalibration == cal);
        // Measured through the file's calibration: gone.
        orbiscore::SeamCorrection seam;
        CHECK(!tl->sourceSeamCorrection(a, seam) &&
              tl->clipById(a1)->measured.seamAdjustGuard == -1);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kStitchFormatVersion);
        const QJsonObject st = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("stitch")
                                   .toObject();
        CHECK(st.value("calibration").toObject().value("serial").toString() == "IAHEA25088AYDQ");
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        CHECK(tl->count() == 2);
        // Read back to the last bit: it stitches the same.
        CHECK(tl->clipAt(0).sourceStitch.lensCalibration == cal &&
              tl->clipAt(1).sourceStitch.lensCalibration == cal);
        setFileStitch(p, a, G::Premium, stitch::PreviewStitchConfig::Method::DepthSeam,
                      std::nullopt);
        CHECK(!tl->clipAt(0).sourceStitch.lensCalibration &&
              !tl->clipAt(1).sourceStitch.lensCalibration);
        p.undo();
        CHECK(tl->clipAt(0).sourceStitch.lensCalibration == cal);
        setFileStitch(p, a, G::Premium, stitch::PreviewStitchConfig::Method::DepthSeam,
                      std::nullopt);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() < Project::kStitchFormatVersion);
    }
}

// Stitch settings are per source file: kept on every clip of it, saved per
// clip, and an older project's one setting becomes every clip's.
// Highlight marks: the user's own and the camera's hidden ones, per clip,
// written only when a clip has one -- as version 21, which the builds
// before refuse rather than drop them on save; a flat clip's own ones too.
void testMarksJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString v = tmp.path() + "/phone.mp4";
    writeFile(a);
    writeFile(v);
    const QString file = tmp.path() + "/marks.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };

    QString err;
    {
        Project p;
        Timeline *tl = p.timeline();
        const int c = tl->appendClip(a, 10000, 30.0, 7680, 3840, 2);
        const int f = tl->appendClip(v, 5000, 30.0, 1920, 1080, 0, true);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() < Project::kMarkFormatVersion);
        QJsonObject jc =
            document().value("timeline").toObject().value("clips").toArray().at(0).toObject();
        CHECK(!jc.contains("marks") && !jc.contains("hiddenMarks"));

        tl->addClipMark(c, 6000);
        tl->addClipMark(c, 2000);
        tl->setClipMarkHidden(c, 4000, true); // a camera mark
        tl->addClipMark(f, 1500);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kMarkFormatVersion);
        const QJsonArray clips = document().value("timeline").toObject().value("clips").toArray();
        jc = clips.at(0).toObject();
        CHECK(jc.value("marks").toArray() == QJsonArray({2000, 6000}));
        CHECK(jc.value("hiddenMarks").toArray() == QJsonArray({4000}));
        CHECK(clips.at(1).toObject().value("marks").toArray() == QJsonArray({1500}));
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        CHECK(tl->clipAt(0).marks == (QList<qint64>{2000, 6000}));
        CHECK(tl->clipAt(0).hiddenMarks == QList<qint64>{4000});
        CHECK(tl->clipAt(1).marks == QList<qint64>{1500});
        CHECK(!p.modified());

        // An edit, and undo puts it back.
        tl->removeClipMark(tl->clipAt(0).id, 2000);
        CHECK(p.canUndo() && p.modified());
        p.undo();
        CHECK(tl->clipAt(0).marks == (QList<qint64>{2000, 6000}));
        p.redo();
        CHECK(tl->clipAt(0).marks == QList<qint64>{6000});

        // None left: the version before again.
        tl->removeClipMark(tl->clipAt(0).id, 6000);
        tl->showClipHiddenMarks(tl->clipAt(0).id);
        tl->removeClipMark(tl->clipAt(1).id, 1500);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() < Project::kMarkFormatVersion);
    }
    {
        // A version 20 file: no marks; one with a version past this
        // build's is refused.
        writeFile(
            file,
            QByteArrayLiteral(
                R"({"format":"orbis-reframe-project","version":20,"timeline":{"clips":[{"source":"a.insv","sourceDurationMs":10000,"fps":30}]}})"));
        Project p;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->count() == 1 && p.timeline()->clipAt(0).marks.isEmpty() &&
              p.timeline()->clipAt(0).hiddenMarks.isEmpty());
        writeFile(file,
                  QStringLiteral(
                      R"({"format":"orbis-reframe-project","version":%1,"timeline":{"clips":[]}})")
                      .arg(Project::kFormatVersion + 1)
                      .toUtf8());
        CHECK(!p.load(file, &err));
    }
}

// A media pool file's highlight marks (set in the Media tab's preview):
// edited as a clip's are, over the whole file; saved in the project as
// version 22, undone without touching the timeline, carried by a relink.
void testMediaMarks()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString moved = tmp.path() + "/moved.insv";
    const QString v = tmp.path() + "/phone.mp4";
    const QString w = tmp.path() + "/song.wav";
    for (const QString &f : {a, moved, v, w})
        writeFile(f);
    const QString file = tmp.path() + "/pool.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    const QList<qint64> camera{4000, 8000};

    Project p;
    MediaPool *pool = p.mediaPool();
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({v, MediaItem::Kind::Video, 5000, 1920, 1080, 30.0}));
    CHECK(pool->add({w, MediaItem::Kind::Audio, 5000}));
    const auto item = [&](const QString &path) { return *pool->item(path); };

    pool->addMark(a, 2000, camera);
    pool->addMark(a, 2010, camera);        // within a frame of it
    pool->addMark(a, 20000, camera);       // clamped to the end
    pool->removeMarkNear(a, 4100, camera); // the camera's: hidden
    CHECK(item(a).marks == (QList<qint64>{2000, 10000}));
    CHECK(item(a).hiddenMarks == QList<qint64>{4000});
    CHECK(item(a).shownMarks(camera) ==
          (QList<highlight::Mark>{{2000, true}, {8000, false}, {10000, true}}));
    pool->addMark(a, 4000, camera); // shows the hidden one again
    CHECK(item(a).hiddenMarks.isEmpty() && item(a).marks.size() == 2);
    pool->setMarkHidden(a, 8000, true);
    pool->addMark(v, 1500, camera); // a flat video: its own only
    pool->setMarkHidden(v, 4000, true);
    CHECK(item(v).marks == QList<qint64>{1500} && item(v).hiddenMarks.isEmpty());
    CHECK(item(v).shownMarks(camera).size() == 1);
    pool->addMark(w, 1000, {}); // an audio file: none
    CHECK(item(w).marks.isEmpty());

    QString err;
    CHECK(p.save(file, &err));
    CHECK(document().value("version").toInt() == Project::kPartsFormatVersion);
    const QJsonArray media = document().value("media").toArray();
    CHECK(media.at(0).toObject().value("marks").toArray() == QJsonArray({2000, 10000}));
    CHECK(media.at(0).toObject().value("hiddenMarks").toArray() == QJsonArray({8000}));
    CHECK(media.at(1).toObject().value("marks").toArray() == QJsonArray({1500}));
    CHECK(!media.at(2).toObject().contains("marks"));

    Project q;
    CHECK(q.load(file, &err));
    MediaPool *qpool = q.mediaPool();
    CHECK(qpool->item(a)->marks == (QList<qint64>{2000, 10000}));
    CHECK(qpool->item(a)->hiddenMarks == QList<qint64>{8000});
    CHECK(qpool->item(v)->marks == QList<qint64>{1500});
    CHECK(!q.modified());

    // An edit to the pool is one undo step, and the timeline isn't in it.
    q.timeline()->appendClip(a, 10000, 30.0, 3840, 1920);
    q.undo();
    CHECK(!q.lastStepOnlyMedia() && q.timeline()->count() == 0);
    q.redo();
    qpool->removeMark(a, 2000);
    qpool->showHiddenMarks(a);
    CHECK(q.canUndo());
    q.undo();
    CHECK(q.lastStepOnlyMedia());
    CHECK(qpool->item(a)->marks == (QList<qint64>{2000, 10000}));
    CHECK(qpool->item(a)->hiddenMarks == QList<qint64>{8000});
    CHECK(q.timeline()->count() == 1);

    // A relink carries them; into an item already there, with its own.
    MediaItem to{moved, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
    CHECK(q.relinkMedia(a, to) >= 0);
    CHECK(qpool->item(moved) && qpool->item(moved)->marks == (QList<qint64>{2000, 10000}));
    CHECK(qpool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    qpool->addMark(a, 3000, {});
    CHECK(q.relinkMedia(a, to) >= 0);
    CHECK(!qpool->contains(a));
    CHECK(qpool->item(moved)->marks == (QList<qint64>{2000, 3000, 10000}));

    // No marks left: the version before (no parts either).
    q.timeline()->removeClip(q.timeline()->clipAt(0).id);
    qpool->setItems({});
    CHECK(q.save(file, &err));
    CHECK(document().value("version").toInt() < Project::kPartsFormatVersion);
}

// A 360 file's stitch settings are its media item's (MediaItem::stitch): its
// camera's defaults until it's used or edited, then its own; its clips carry
// a copy, kept in step by the project. Saved on its clips while it has some
// on the timeline -- a project whose files are all there is written as
// before -- else in its media entry, with no newer version.
void testFileStitch()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using M = stitch::PreviewStitchConfig::Method;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString b = tmp.path() + "/b.insv";
    const QString moved = tmp.path() + "/moved.insv";
    for (const QString &f : {a, b, moved})
        writeFile(f);
    const QString file = tmp.path() + "/stitch.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto mediaEntry = [&](const QString &path) {
        for (const QJsonValue v : document().value("media").toArray())
            if (QDir(tmp.path()).absoluteFilePath(v.toObject().value("source").toString()) == path)
                return v.toObject();
        return QJsonObject();
    };
    SourceStitch defaults; // the camera's, as MainWindow gives them
    defaults.lensGuard = G::Standard;
    defaults.stitchMethod = M::FixedSeam;
    QString err;

    Project p;
    p.setStitchDefaults([&](const QString &) { return defaults; });
    MediaPool *pool = p.mediaPool();
    Timeline *tl = p.timeline();
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({b, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    // Not used yet: the defaults, not kept.
    CHECK(!pool->item(a)->stitch && p.fileStitch(a) == defaults);

    // The first clip of a file takes its defaults, which become its own --
    // not its neighbour's.
    SourceStitch other;
    other.lensGuard = G::None;
    other.seamFlow = false;
    pool->setStitch(b, other);
    const int b1 = tl->appendClip(b, 10000, 30.0, 3840, 1920);
    CHECK(tl->clipById(b1)->sourceStitch == other); // b's own
    const int a1 = tl->appendClip(a, 10000, 30.0, 3840, 1920);
    CHECK(tl->clipById(a1)->sourceStitch == defaults);
    CHECK(pool->item(a)->stitch == defaults);
    p.undo(); // settle the above into a step of its own
    p.redo();

    // A change to the file's goes onto its clips, and onto one put on
    // after; one undo step for the file and its clips.
    SourceStitch edited = defaults;
    edited.lensGuard = G::Premium;
    edited.lensCalibration = sampleCalibration();
    pool->setStitch(a, edited);
    CHECK(tl->clipAt(1).sourceStitch == edited);
    p.undo();
    CHECK(pool->item(a)->stitch == defaults && tl->clipAt(1).sourceStitch == defaults);
    p.redo();
    CHECK(pool->item(a)->stitch == edited && tl->clipAt(1).sourceStitch == edited);
    const int a2 = tl->appendClip(a, 10000, 30.0, 3840, 1920);
    CHECK(tl->clipById(a2)->sourceStitch == edited);
    tl->removeClip(a2);

    // On the timeline: saved on the clips only, at the version as before.
    CHECK(p.save(file, &err));
    const int versionBefore = document().value("version").toInt();
    CHECK(!mediaEntry(a).contains("stitch") && !mediaEntry(b).contains("stitch"));
    {
        Project q;
        CHECK(q.load(file, &err));
        CHECK(q.mediaPool()->item(a)->stitch == edited); // from its clips
        CHECK(q.mediaPool()->item(b)->stitch == other);
    }

    // Off the timeline, the file keeps them, in its media entry, at the
    // same version; read back, a clip put on again takes them.
    tl->removeClip(tl->clipAt(1).id);
    CHECK(p.save(file, &err));
    CHECK(document().value("version").toInt() == versionBefore);
    CHECK(mediaEntry(a).value("stitch").toObject().value("lensGuard").toString() == "premium");
    CHECK(mediaEntry(a).value("stitch").toObject().contains("calibration"));
    CHECK(!mediaEntry(b).contains("stitch")); // still on the timeline
    {
        Project q;
        q.setStitchDefaults([](const QString &) { return SourceStitch{}; });
        CHECK(q.load(file, &err));
        CHECK(q.mediaPool()->item(a)->stitch == edited && q.fileStitch(a) == edited);
        CHECK(!q.modified());
        const int again = q.timeline()->appendClip(a, 10000, 30.0, 3840, 1920);
        CHECK(q.timeline()->clipById(again)->sourceStitch == edited);
    }

    // Edited in its preview, off the timeline: the media pool only, so an
    // undo keeps the preview (MainWindow::undoRedoKeepingSource).
    p.undo(); // settle the removal
    p.redo();
    SourceStitch flowOff = edited;
    flowOff.seamFlow = false;
    pool->setStitch(a, flowOff);
    p.undo();
    CHECK(p.lastStepOnlyMedia() && pool->item(a)->stitch == edited);

    // A flat video has none.
    const QString v = tmp.path() + "/phone.mp4";
    writeFile(v);
    CHECK(pool->add({v, MediaItem::Kind::Video, 5000, 1920, 1080, 30.0}));
    pool->setStitch(v, edited);
    CHECK(!pool->item(v)->stitch);

    // A relink carries them; into an item already there that has none, and
    // the clips of both files then stitch alike.
    MediaItem to{moved, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
    CHECK(p.relinkMedia(a, to) >= 0);
    CHECK(pool->item(moved) && pool->item(moved)->stitch == edited);
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    const int a3 = tl->appendClip(a, 10000, 30.0, 3840, 1920);
    CHECK(tl->clipById(a3)->sourceStitch == defaults);
    const int m1 = tl->appendClip(moved, 10000, 30.0, 3840, 1920);
    CHECK(tl->clipById(m1)->sourceStitch == edited);
    CHECK(p.relinkMedia(a, to) >= 0);
    CHECK(!pool->contains(a) && pool->item(moved)->stitch == edited);
    CHECK(tl->clipById(a3)->sourceStitch == edited && tl->clipById(m1)->sourceStitch == edited);
}

// A 360 file's own stabilization and colour (MediaItem::settings): set in
// the pool, the grade clamped, refused on a flat video; one undo step of the
// pool only; saved in its media entry at format 24, a project without them
// at the version before; read back; carried by a relink.
void testFileSettings()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString b = tmp.path() + "/b.insv";
    const QString moved = tmp.path() + "/moved.insv";
    const QString v = tmp.path() + "/phone.mp4";
    for (const QString &f : {a, b, moved, v})
        writeFile(f);
    const QString file = tmp.path() + "/settings.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto mediaEntry = [&](const QString &path) {
        for (const QJsonValue jv : document().value("media").toArray())
            if (QDir(tmp.path()).absoluteFilePath(jv.toObject().value("source").toString()) == path)
                return jv.toObject();
        return QJsonObject();
    };
    QString err;

    Project p;
    MediaPool *pool = p.mediaPool();
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({b, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({v, MediaItem::Kind::Video, 5000, 1920, 1080, 30.0}));
    CHECK(!pool->item(a)->settings);

    // None: written as before, at the version before.
    CHECK(p.save(file, &err));
    CHECK(document().value("version").toInt() < Project::kMediaSettingsFormatVersion);
    CHECK(!mediaEntry(a).contains("stabilization") && !mediaEntry(a).contains("color"));
    p.undo(); // settle the above into a step of its own
    p.redo();

    MediaItem::Settings s;
    s.stabilization = orbiscore::StabConfig::preset(orbiscore::StabMode::HorizonLock);
    s.color.exposureEv = 1.5f;
    s.color.saturation = 1000.0f; // out of range: clamped as a clip's
    pool->setSettings(a, s);
    CHECK(pool->item(a)->settings);
    ColorGrade clamped = s.color;
    clamped.clamp();
    CHECK(pool->item(a)->settings->color == clamped);
    CHECK(pool->item(a)->settings->stabilization == s.stabilization);
    CHECK(!pool->item(b)->settings); // only that file's
    pool->setSettings(v, s);         // a flat video has none
    CHECK(!pool->item(v)->settings);

    // One undo step, of the pool only (the preview stays).
    p.undo();
    CHECK(p.lastStepOnlyMedia() && !pool->item(a)->settings);
    p.redo();
    CHECK(pool->item(a)->settings && pool->item(a)->settings->color == clamped);

    // Saved in its media entry, at format 24, and read back.
    CHECK(p.save(file, &err));
    CHECK(document().value("version").toInt() == Project::kMediaSettingsFormatVersion);
    CHECK(mediaEntry(a).contains("stabilization") && mediaEntry(a).contains("color"));
    CHECK(!mediaEntry(b).contains("stabilization") && !mediaEntry(v).contains("stabilization"));
    {
        Project q;
        CHECK(q.load(file, &err));
        const MediaItem *qa = q.mediaPool()->item(a);
        CHECK(qa && qa->settings && *qa->settings == *pool->item(a)->settings);
        CHECK(!q.mediaPool()->item(b)->settings);
        CHECK(!q.modified());
    }

    // A relink carries them; into an item already there, only if it has
    // none of its own.
    MediaItem to{moved, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
    CHECK(p.relinkMedia(a, to) >= 0);
    CHECK(pool->item(moved) && pool->item(moved)->settings &&
          pool->item(moved)->settings->color == clamped);
    MediaItem::Settings own;
    own.color.contrast = 20.0f;
    pool->setSettings(b, own);
    MediaItem ontoB{b, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
    CHECK(p.relinkMedia(moved, ontoB) >= 0);
    CHECK(!pool->contains(moved) && pool->item(b)->settings == own);
}

// The clips cut from a 360 video outside the timeline (MediaClip): each one
// whole, with its sound, id and name; what belongs to its file isn't kept
// with it but comes from the file (Project::mediaClip). Every change is one
// undo step of the pool alone. Saved at format 27, written as a timeline
// clip is, and only when there are some.
void testMediaClips()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString moved = tmp.path() + "/moved.insv";
    const QString v = tmp.path() + "/phone.mp4";
    for (const QString &f : {a, moved, v})
        writeFile(f);
    const QString file = tmp.path() + "/clips.orp";
    const auto document = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    QString err;

    Project p;
    MediaPool *pool = p.mediaPool();
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({v, MediaItem::Kind::Video, 5000, 1920, 1080, 30.0}));
    CHECK(p.save(file, &err));
    CHECK(!document(file).contains("clips"));
    CHECK(document(file).value("version").toInt() == Project::kPlainFormatVersion);
    p.commitPendingUndoPoint();

    // A clip with some of everything, made on a timeline of its own.
    Timeline own;
    const int o = own.appendClip(a, 10000, 30.0, 3840, 1920, 2);
    own.setClipTrims(o, 1005, 4007); // not on frames
    own.upsertClipReframeKey(o, 1500, {0.5f, 0.1f, 0.0f, 1.0f});
    own.upsertClipReframeKey(o, 3000, {1.0f, 0.0f, 0.0f, 0.9f});
    own.setClipReframeEase(o, 1500, keytrack::Ease::Out);
    CHECK(own.addClipReframeGroup(o, {1500, 3000}) > 0);
    own.upsertClipReframeKey(o, 2000, {0.2f, 0.0f, 0.0f, 1.1f}, 1);
    pane::Split inset;
    inset.layout = pane::Layout::Inset;
    inset.insetSize = 0.4f;
    own.setClipSplit(o, inset);
    ColorGrade grade;
    grade.exposureEv = 0.5f;
    own.setClipColor(o, grade);
    own.setClipStabilization(o, orbiscore::StabConfig::preset(orbiscore::StabMode::HorizonLock));
    own.addClipMark(o, 2500);
    own.setClipBlurPlates(o, true);
    own.setClipPlateScan(o, "scan1");
    own.setClipSpeed(o, 2.0);
    own.setSourceSyncAdjust(a, 99.0); // the file's to say, not the clip's
    QList<TrackClip> sound = own.soundOf(o);
    CHECK(sound.size() == 2);
    own.setAudioClipLevel(own.trackAt(0).clips[0].id, -6.0, true);
    own.setAudioClipNoise(own.trackAt(0).clips[0].id, {orbiscore::NoiseMode::MotorcycleWind, 0.5f});
    sound = own.soundOf(o);
    const ClipItem clip = *own.clipById(o);

    int changes = 0, edits = 0;
    QObject::connect(pool, &MediaPool::changed, [&] { ++changes; });
    QObject::connect(pool, &MediaPool::clipEdited, [&](int) { ++edits; });
    ClipItem elsewhere = clip;
    elsewhere.sourcePath = v;
    CHECK(pool->addClip(elsewhere) == 0); // a flat video has no clips
    elsewhere.sourcePath = tmp.path() + "/none.insv";
    CHECK(pool->addClip(elsewhere) == 0 && changes == 0);
    const int one = pool->addClip(clip, sound);
    CHECK(one > 0 && changes == 1 && p.modified());
    CHECK(pool->clip(one)->name == "video 1");
    CHECK(pool->clip(one)->clip.reframe == clip.reframe && pool->clip(one)->sound == sound);
    CHECK(std::isnan(pool->clip(one)->clip.measured.syncAdjustMs));
    p.commitPendingUndoPoint();

    // The same again is no edit; another trim is one, without changed().
    p.save(file, &err);
    pool->setClip(one, clip, sound);
    CHECK(edits == 0 && !p.modified());
    ClipItem longer = clip;
    longer.setTrims(1005, 6000);
    pool->setClip(one, longer, sound);
    CHECK(edits == 1 && changes == 1 && p.modified());
    p.undo();
    CHECK(p.lastStepOnlyMedia());
    CHECK(pool->clip(one) && pool->clip(one)->clip.trimOutMs == 4007);
    CHECK(pool->clip(one)->clip.reframe == clip.reframe && pool->clip(one)->sound == sound);
    p.redo();
    CHECK(pool->clip(one)->clip.trimOutMs == 6000);
    p.undo();

    // Names, a copy, by where they start; an id isn't used twice, not after
    // an undo either.
    ClipItem early = clip;
    early.setTrims(0, 500);
    const int two = pool->addClip(early);
    CHECK(pool->clip(two)->name == "video 2" && pool->clip(two)->sound.isEmpty());
    CHECK(pool->clipsOf(a).size() == 2 && pool->clipsOf(a)[0].id == two);
    pool->renameClip(one, "  ride ");
    pool->renameClip(two, " ");
    CHECK(pool->clip(one)->name == "ride" && pool->clip(two)->name == "video 2");
    const int copy = pool->duplicateClip(one), copy2 = pool->duplicateClip(one);
    CHECK(pool->clip(copy)->name == "ride copy" && pool->clip(copy2)->name == "ride copy 2");
    CHECK(pool->clip(copy)->clip == pool->clip(one)->clip);
    pool->removeClip(copy);
    pool->removeClip(copy2);
    CHECK(!pool->clip(copy) && pool->clips().size() == 2);
    p.commitPendingUndoPoint();
    const int gone = pool->addClip(early);
    CHECK(pool->clip(gone)->name == "video 3");
    p.undo();
    CHECK(!pool->clip(gone) && pool->clips().size() == 2);
    CHECK(pool->addClip(early) > gone);
    p.undo();

    // Its video stays in the project.
    pool->remove({a, v});
    CHECK(pool->contains(a) && !pool->contains(v));

    // What belongs to the file is the file's, as it is now.
    SourceStitch s = p.fileStitch(a);
    s.seamFlow = false;
    pool->setStitch(a, s);
    p.setMeasuredSync(a, 12.5);
    std::optional<MediaClip> now = p.mediaClip(one);
    CHECK(now && now->clip.sourceStitch == s && now->clip.measured.syncAdjustMs == 12.5);
    CHECK(!now->clip.mediaMissing && !p.mediaClip(gone));
    CHECK(QFile::rename(a, a + ".away"));
    p.recheckMissingMedia();
    now = p.mediaClip(one);
    CHECK(now->clip.mediaMissing && now->sound[0].mediaMissing);
    CHECK(QFile::rename(a + ".away", a));
    p.recheckMissingMedia();
    CHECK(!p.mediaClip(one)->clip.mediaMissing);

    // Written as the same clip on the timeline is, but for the file's.
    now = p.mediaClip(one);
    const int onTimeline = p.timeline()->insertClipItem(0, now->clip, 2, now->sound);
    CHECK(p.timeline()->soundOf(onTimeline) == sound);
    CHECK(p.save(file, &err));
    const QJsonObject doc = document(file);
    CHECK(doc.value("version").toInt() == Project::kClipsFormatVersion);
    QJsonObject written = doc.value("clips").toArray()[0].toObject();
    CHECK(written.value("id").toInt() == one && written.value("name").toString() == "ride");
    CHECK(written.value("sound").toArray().size() == 2);
    for (const char *k : {"id", "name", "sound"})
        written.remove(k);
    QJsonObject timelines = doc.value("timeline").toObject().value("clips").toArray()[0].toObject();
    CHECK(timelines.value("syncFineTuneMs").toDouble() == 12.5);
    CHECK(timelines.value("name").toString() == "ride");
    CHECK(timelines.value("cutFrom").toInt() == one);
    for (const char *k : {"stitch", "syncFineTuneMs", "name", "cutFrom"})
        timelines.remove(k);
    CHECK(written == timelines);

    // Read back whole, the timeline's clip gone or not.
    for (const bool alone : {false, true}) {
        if (alone)
            p.timeline()->removeClip(onTimeline);
        CHECK(p.save(file, &err));
        Project q;
        CHECK(q.load(file, &err) && !q.modified());
        CHECK(q.mediaPool()->clips() == pool->clips());
        CHECK(q.mediaClip(one)->clip == p.mediaClip(one)->clip);
        CHECK(q.save(tmp.path() + "/again.orp", &err));
        CHECK(document(tmp.path() + "/again.orp") == document(file));
        CHECK(q.mediaPool()->addClip(early) > two);
    }

    // A file found again elsewhere, and the scans and LUTs a copy of the
    // project needs, now and in an undo step.
    p.commitPendingUndoPoint();
    CHECK(p.plateScansInUse() == QSet<QString>{"scan1"});
    MediaItem to{moved, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
    p.relinkMedia(a, to);
    CHECK(pool->hasClips(moved) && !pool->hasClips(a));
    now = p.mediaClip(one);
    CHECK(now->clip.sourcePath == moved && now->sound[1].sourcePath == moved);
    CHECK(now->clip.sourceStitch == s && now->clip.measured.syncAdjustMs == 12.5);
    ClipItem graded = pool->clip(one)->clip;
    graded.color.lut = tmp.path() + "/x.cube";
    pool->setClip(one, graded, sound);
    CHECK(p.assetsInUse().luts == QSet<QString>{graded.color.lut});
    const QString lutCopy = tmp.path() + "/luts/x.cube";
    CHECK(p.saveAs(tmp.path() + "/other.orp", {{graded.color.lut, lutCopy}}, {}, &err));
    CHECK(pool->clip(one)->clip.color.lut == lutCopy && !p.modified());
    CHECK(p.assetsInUse().luts == QSet<QString>{lutCopy});
    pool->removeClip(one);
    CHECK(p.plateScansInUse() == QSet<QString>{"scan1"}); // an undo away

    p.newProject();
    CHECK(pool->clips().isEmpty());
}

// A timeline clip made from a clip cut from a video has its name and says
// which it is: in the project file, through an undo, a rename and the
// original's deletion -- and a split. Its settings taken over again are the
// original's, but not its place, its id or its file's.
void testClipMadeFromMediaClip()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    writeFile(a);
    const QString file = tmp.path() + "/made.orp";
    const auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    QString err;
    Project p;
    MediaPool *pool = p.mediaPool();
    Timeline *t = p.timeline();
    pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0});
    ClipItem cut = t->newClip(0, a, 10000, 30.0, 3840, 1920);
    cut.setTrims(1000, 5000);
    const int one = pool->addClip(cut);
    CHECK(pool->clip(one)->clip.name.isEmpty() && pool->clip(one)->clip.mediaClipId == 0);
    t->appendClip(a, 10000, 30.0, 3840, 1920, 1);
    t->insertClipItem(1, p.mediaClip(one)->clip, 1, p.mediaClip(one)->sound);
    const auto clip = [&](int i) { return t->clipAt(i); };
    CHECK(clip(0).name.isEmpty() && clip(0).mediaClipId == 0);
    CHECK(clip(1).name == "video 1" && clip(1).mediaClipId == one);
    CHECK(pool->clip(one)->clip.mediaClipId == 0);
    p.commitPendingUndoPoint();

    // Renamed with the original; for an undo that's an edit in the pool.
    pool->renameClip(one, "bridge");
    CHECK(clip(1).name == "bridge" && clip(0).name.isEmpty());
    p.commitPendingUndoPoint();
    p.undo();
    CHECK(p.lastStepOnlyMedia() && clip(1).name == "video 1" && clip(1).mediaClipId == one);
    p.redo();
    CHECK(clip(1).name == "bridge");

    // Edited on both sides, then taken over: a transition at its cut stays.
    const auto from = [&] { return *p.mediaClip(one); };
    const int id = clip(1).id;
    CHECK(!t->differsFrom(id, from().clip, from().sound));
    t->setTransition(clip(0).id, Transition::Type::DipToBlack, 500);
    CHECK(t->transitionAfter(clip(0).id));
    t->upsertClipReframeKey(id, 3000, {0.5f, 0.0f, 0.0f, 1.0});
    t->setClipSpeed(id, 2.0);
    CHECK(t->differsFrom(id, from().clip, from().sound));
    cut.setTrims(2000, 8000);
    cut.upsertReframeKey(7000, {1.0f, 0.0f, 0.0f, 1.0});
    cut.color.exposureEv = 1.0f;
    pool->setClip(one, cut, {});
    int trims = 0, colours = 0, keys = 0, marks = 0;
    QObject::connect(t, &Timeline::clipTrimChanged, t, [&] { ++trims; });
    QObject::connect(t, &Timeline::clipColorChanged, t, [&] { ++colours; });
    QObject::connect(t, &Timeline::clipReframeChanged, t, [&] { ++keys; });
    QObject::connect(t, &Timeline::clipMarksChanged, t, [&] { ++marks; });
    p.commitPendingUndoPoint();
    const ClipItem edited = clip(1);
    t->setClipFrom(id, from().clip, from().sound);
    CHECK(clip(1).id == id && clip(1).trimInMs == 2000 && clip(1).trimOutMs == 8000);
    CHECK(clip(1).reframe == cut.reframe && clip(1).speed == 1.0 && clip(1).color == cut.color);
    CHECK(trims == 1 && colours == 1 && keys == 1 && marks == 0);
    CHECK(t->transitionAfter(clip(0).id) && !t->differsFrom(id, from().clip, from().sound));
    const QList<TrackClip> sound = t->soundOf(id);
    CHECK(sound.size() == 1 && sound[0].trimInMs == 2000 && sound[0].speed == 1.0);
    p.commitPendingUndoPoint();
    p.undo(); // one step
    CHECK(!p.lastStepOnlyMedia() && clip(1).trimInMs == 1000 && clip(1).speed == 2.0);
    CHECK(clip(1).reframe == edited.reframe && clip(1).mediaClipId == one);
    p.redo();

    // Its sound: the levels are the original's, one unlinked or removed here
    // stays so.
    std::optional<MediaClip> loud = p.mediaClip(one);
    const auto linked = [&] {
        QList<int> ids;
        for (int i = 0; i < t->trackCount(); ++i)
            for (const TrackClip &s : t->trackAt(i).clips)
                if (s.linkedClipId == clip(1).id)
                    ids << s.id;
        return ids;
    };
    for (const int s : linked())
        t->setAudioClipLevel(s, -6.0, false);
    CHECK(t->differsFrom(clip(1).id, loud->clip, loud->sound));
    t->setClipFrom(clip(1).id, loud->clip, loud->sound);
    CHECK(t->soundOf(clip(1).id).size() == 1 && t->soundOf(clip(1).id)[0].gainDb == 0.0);
    for (const int s : linked())
        t->removeTrackClip(s);
    CHECK(!t->differsFrom(clip(1).id, loud->clip, loud->sound));
    // Not from another file's clip.
    ClipItem other = loud->clip;
    other.sourcePath = tmp.path() + "/b.insv";
    other.setSpeed(4.0);
    t->setClipFrom(clip(1).id, other, {});
    CHECK(clip(1).speed == 1.0);

    // Read back; both halves of a split keep the name alone.
    CHECK(p.save(file, &err));
    {
        Project q;
        CHECK(q.load(file, &err));
        CHECK(q.timeline()->clipAt(1) == [&] {
            ClipItem c = clip(1);
            c.id = q.timeline()->clipAt(1).id;
            return c;
        }());
    }
    CHECK(t->splitClip(clip(1).id, 4000) > 0);
    for (const int half : {1, 2})
        CHECK(clip(half).name == "bridge" && clip(half).mediaClipId == 0);
    p.undo();
    CHECK(t->count() == 2 && clip(1).mediaClipId == one);

    // The original deleted: the name stays, and the next clip isn't taken for
    // it. The file is still one an older build refuses, which would lose the
    // name.
    pool->removeClip(one);
    CHECK(p.save(file, &err));
    CHECK(document().value("version").toInt() == Project::kClipsFormatVersion);
    Project q;
    CHECK(q.load(file, &err));
    CHECK(q.timeline()->clipAt(1).name == "bridge" && q.timeline()->clipAt(1).mediaClipId == 0);
    CHECK(q.mediaPool()->addClip(cut) == one);
}

// What's measured from a 360 file without timeline clips (previewed) is kept
// for the file: not an edit, written into the project file at once, in its
// media entry with no newer version, read back, kept by an undo; under the
// lens calibration it was measured through; onto its first clip on the
// timeline, back into its media entry when that goes.
void testFileMeasured()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString b = tmp.path() + "/b.insv";
    const QString moved = tmp.path() + "/moved.insv";
    for (const QString &f : {a, b, moved})
        writeFile(f);
    const QString file = tmp.path() + "/measured.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto mediaEntry = [&](const QString &path) {
        for (const QJsonValue v : document().value("media").toArray())
            if (QDir(tmp.path()).absoluteFilePath(v.toObject().value("source").toString()) == path)
                return v.toObject();
        return QJsonObject();
    };
    orbiscore::SeamCorrection seam;
    seam.lens1RotDeg[1] = 0.25;
    orbiscore::LensColour colour;
    colour.logRatio[0] = 0.02;
    QString err;

    Project p;
    MediaPool *pool = p.mediaPool();
    CHECK(pool->add({a, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(pool->add({b, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    CHECK(p.save(file, &err));
    const int version = document().value("version").toInt();
    QStringList said;
    QObject::connect(&p, &Project::sourceMeasured, [&](const QString &path) { said << path; });

    p.setMeasuredSync(a, 1.5);
    p.setMeasuredSeam(a, seam, int(G::Premium));
    p.setMeasuredLensColour(a, colour, int(G::Premium));
    CHECK(said == (QStringList{a, a, a}));
    CHECK(!p.modified()); // not an edit
    CHECK(p.fileMeasured(a).syncAdjustMs == 1.5);
    orbiscore::SeamCorrection s;
    orbiscore::LensColour k;
    CHECK(p.fileSeamCorrection(a, s) && s == seam);
    CHECK(p.fileLensColour(a, k) && k == colour);
    CHECK(!p.fileSeamCorrection(b, s) && std::isnan(p.fileMeasured(b).syncAdjustMs));
    // In the file on disk already, in its media entry; the version as it was.
    const QJsonObject measured = mediaEntry(a).value("measured").toObject();
    CHECK(measured.value("syncFineTuneMs").toDouble() == 1.5);
    CHECK(measured.value("seamAdjust").toArray().size() == 1);
    CHECK(measured.value("lensColour").toArray().size() == 1);
    CHECK(!mediaEntry(b).contains("measured"));
    CHECK(document().value("version").toInt() == version);

    // An undo keeps them.
    const QString c = tmp.path() + "/c.insv";
    writeFile(c);
    CHECK(pool->add({c, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0}));
    p.undo();
    CHECK(!pool->contains(c) && p.fileMeasured(a).syncAdjustMs == 1.5);
    CHECK(p.fileSeamCorrection(a, s) && s == seam);

    {
        Project q;
        CHECK(q.load(file, &err));
        CHECK(!q.modified());
        CHECK(q.fileMeasured(a).syncAdjustMs == 1.5);
        CHECK(q.fileSeamCorrection(a, s) && s == seam);
        CHECK(q.fileLensColour(a, k) && k == colour);

        // Under another calibration: not measured, the sync still holds;
        // back on the file's, there again.
        SourceStitch calibrated = q.fileStitch(a);
        calibrated.lensCalibration = sampleCalibration();
        q.mediaPool()->setStitch(a, calibrated);
        CHECK(!q.fileSeamCorrection(a, s) && q.fileMeasured(a).syncAdjustMs == 1.5);
        q.setMeasuredSeam(a, orbiscore::SeamCorrection{}, int(G::Premium));
        CHECK(q.fileSeamCorrection(a, s) && s == orbiscore::SeamCorrection{});
        q.undo();
        CHECK(q.fileSeamCorrection(a, s) && s == seam);

        // Its first clip on the timeline takes them; off it again, the
        // media entry has them -- not while it's on.
        const int clip = q.timeline()->appendClip(a, 10000, 30.0, 3840, 1920);
        const SourceMeasured on = q.timeline()->clipById(clip)->measured;
        CHECK(on.syncAdjustMs == 1.5 && on.seamAdjustGuard == int(G::Premium) &&
              on.seamCorrection == seam && on.lensColour == colour);
        CHECK(q.save(file, &err));
        CHECK(!mediaEntry(a).contains("measured"));
        CHECK(document()
                  .value("timeline")
                  .toObject()
                  .value("clips")
                  .toArray()
                  .at(0)
                  .toObject()
                  .value("syncFineTuneMs")
                  .toDouble() == 1.5);
        q.timeline()->removeClip(clip);
        CHECK(q.save(file, &err));
        CHECK(mediaEntry(a).value("measured").toObject().value("syncFineTuneMs").toDouble() == 1.5);
        // Measured both ways now: under the file's calibration and another.
        CHECK(mediaEntry(a).value("measured").toObject().value("seamAdjust").toArray().size() == 2);

        // A relink carries them.
        MediaItem to{moved, MediaItem::Kind::Clip360, 10000, 3840, 1920, 30.0};
        CHECK(q.relinkMedia(a, to) >= 0);
        CHECK(q.fileMeasured(moved).syncAdjustMs == 1.5 && q.fileSeamCorrection(moved, s));
    }
}

void testClipStitchJson()
{
    using G = stitch::PreviewStitchConfig::LensGuard;
    using M = stitch::PreviewStitchConfig::Method;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString a = tmp.path() + "/a.insv";
    const QString b = tmp.path() + "/b.insv";
    writeFile(a);
    writeFile(b);
    const QString file = tmp.path() + "/stitch.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };

    QString err;
    {
        Project p;
        Timeline *tl = p.timeline();
        const int a1 = tl->appendClip(a, 10000, 30.0, 7680, 3840, 2);
        // A clip of a project with no 360 clip yet: the new stitcher.
        CHECK(tl->clipById(a1)->sourceStitch.lensGuard == G::Premium &&
              tl->clipById(a1)->sourceStitch.stitchMethod == M::New);
        setFileStitch(p, a, G::None, M::FixedSeam, std::nullopt);
        const int a2 = tl->appendClip(a, 10000, 30.0, 7680, 3840, 2); // the same file
        CHECK(tl->clipById(a2)->sourceStitch.lensGuard == G::None &&
              tl->clipById(a2)->sourceStitch.stitchMethod == M::FixedSeam);
        // Another file: its own defaults, not the neighbour's.
        const int b1 = tl->appendClip(b, 8000, 30.0, 7680, 3840, 2);
        CHECK(tl->clipById(b1)->sourceStitch.lensGuard == G::Premium &&
              tl->clipById(b1)->sourceStitch.stitchMethod == M::New);
        setFileStitch(p, b, G::Standard, M::DepthSeam, std::nullopt);
        CHECK(tl->clipById(a1)->sourceStitch.lensGuard == G::None &&
              tl->clipById(b1)->sourceStitch.lensGuard == G::Standard);
        CHECK(p.save(file, &err));
        // Mixed: the builds before, which read one setting for all, refuse it.
        CHECK(document().value("version").toInt() == Project::kFlatClipFormatVersion);
        const QJsonArray clips = document().value("timeline").toObject().value("clips").toArray();
        CHECK(clips.at(0).toObject().value("stitch").toObject().value("lensGuard").toString() ==
              "none");
        CHECK(clips.at(2).toObject().value("stitch").toObject().value("lensGuard").toString() ==
              "standard");
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const Timeline *tl = p.timeline();
        CHECK(tl->count() == 3);
        CHECK(tl->clipAt(0).sourceStitch.lensGuard == G::None &&
              tl->clipAt(0).sourceStitch.stitchMethod == M::FixedSeam);
        CHECK(tl->clipAt(1).sourceStitch.lensGuard == G::None);
        CHECK(tl->clipAt(2).sourceStitch.lensGuard == G::Standard &&
              tl->clipAt(2).sourceStitch.stitchMethod == M::DepthSeam);

        // An edit, and undo puts it back.
        setFileStitch(p, b, G::Premium, M::FixedSeam, std::nullopt);
        CHECK(p.canUndo() && p.modified());
        p.undo();
        CHECK(tl->clipAt(2).sourceStitch.lensGuard == G::Standard &&
              tl->clipAt(2).sourceStitch.stitchMethod == M::DepthSeam);

        // All the same: still the plain version, the project-wide value theirs.
        setFileStitch(p, b, G::None, M::FixedSeam, std::nullopt);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kPlainFormatVersion);
        const QJsonObject ps = document().value("previewStitch").toObject();
        CHECK(ps.value("lensGuard").toString() == "none" && !ps.value("depthSeam").toBool(true));
    }
    {
        // The new stitcher: written as "method": "new" with its seam colour
        // blend and seam flow (on by default).
        Project p;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              p.timeline()->clipAt(2).sourceStitch.seamFlow);
        setFileStitch(p, b, G::None, M::New, std::nullopt);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kStitchFormatVersion);
        QJsonArray clips = document().value("timeline").toObject().value("clips").toArray();
        QJsonObject st = clips.at(2).toObject().value("stitch").toObject();
        CHECK(st.value("method").toString() == "new" && !st.value("depthSeam").toBool(true));
        CHECK(st.value("seamColourBlend").toBool(false) && st.value("seamFlow").toBool(false));
        CHECK(!clips.at(0).toObject().value("stitch").toObject().contains("method"));
        CHECK(!clips.at(0).toObject().value("stitch").toObject().contains("seamColourBlend"));
        CHECK(!clips.at(0).toObject().value("stitch").toObject().contains("seamFlow"));
        setFileSeamColourBlend(p, b, false);
        setFileSeamFlow(p, b, false);
        CHECK(p.save(file, &err));
        clips = document().value("timeline").toObject().value("clips").toArray();
        st = clips.at(2).toObject().value("stitch").toObject();
        CHECK(st.contains("seamColourBlend") && !st.value("seamColourBlend").toBool(true));
        CHECK(st.contains("seamFlow") && !st.value("seamFlow").toBool(true));
        Project q;
        CHECK(q.load(file, &err));
        CHECK(q.timeline()->clipAt(2).sourceStitch.stitchMethod == M::New);
        CHECK(!q.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              !q.timeline()->clipAt(2).sourceStitch.seamFlow);
        setFileSeamFlow(q, b, true);
        CHECK(q.canUndo() && q.modified() && q.timeline()->clipAt(2).sourceStitch.seamFlow);
        q.undo();
        CHECK(!q.timeline()->clipAt(2).sourceStitch.seamFlow);
        CHECK(q.timeline()->clipAt(0).sourceStitch.stitchMethod == M::FixedSeam);
        setFileSeamColourBlend(q, b, true);
        CHECK(q.canUndo() && q.modified() && q.timeline()->clipAt(2).sourceStitch.seamColourBlend);
        q.undo();
        CHECK(!q.timeline()->clipAt(2).sourceStitch.seamColourBlend);
        setFileSeamColourBlend(q, b, true);
        CHECK(q.save(file, &err));
        Project r;
        CHECK(r.load(file, &err));
        CHECK(r.timeline()->clipAt(2).sourceStitch.seamColourBlend);

        // Another method picked with seam flow off: the choice is kept in
        // the file, and switching back after a reopen finds it off, as in
        // the session that switched.
        setFileSeamColourBlend(q, b, false);
        setFileStitch(q, b, G::None, M::FixedSeam, std::nullopt);
        CHECK(q.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kStitchFormatVersion);
        clips = document().value("timeline").toObject().value("clips").toArray();
        st = clips.at(2).toObject().value("stitch").toObject();
        CHECK(!st.contains("method"));
        CHECK(st.contains("seamColourBlend") && !st.value("seamColourBlend").toBool(true));
        CHECK(st.contains("seamFlow") && !st.value("seamFlow").toBool(true));
        Project s;
        CHECK(s.load(file, &err));
        CHECK(s.timeline()->clipAt(2).sourceStitch.stitchMethod == M::FixedSeam);
        CHECK(!s.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              !s.timeline()->clipAt(2).sourceStitch.seamFlow);
        setFileStitch(s, b, G::None, M::New, std::nullopt);
        CHECK(!s.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              !s.timeline()->clipAt(2).sourceStitch.seamFlow);
        // Through undo / redo of the switch.
        s.undo();
        CHECK(s.timeline()->clipAt(2).sourceStitch.stitchMethod == M::FixedSeam);
        CHECK(!s.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              !s.timeline()->clipAt(2).sourceStitch.seamFlow);
        s.redo();
        CHECK(s.timeline()->clipAt(2).sourceStitch.stitchMethod == M::New);
        CHECK(!s.timeline()->clipAt(2).sourceStitch.seamColourBlend &&
              !s.timeline()->clipAt(2).sourceStitch.seamFlow);

        // Both on again (the default) with another method: nothing to keep,
        // the plain version.
        setFileSeamColourBlend(q, b, true);
        setFileSeamFlow(q, b, true);
        CHECK(q.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kPlainFormatVersion);
        clips = document().value("timeline").toObject().value("clips").toArray();
        CHECK(!clips.at(2).toObject().value("stitch").toObject().contains("seamFlow"));
    }
    {
        // An older project: one setting, no "stitch" on the clips.
        QJsonObject doc = document();
        QJsonObject ps = doc.value("previewStitch").toObject();
        ps["lensGuard"] = "standard";
        ps["depthSeam"] = true;
        doc["previewStitch"] = ps;
        QJsonObject timeline = doc.value("timeline").toObject();
        QJsonArray clips = timeline.value("clips").toArray();
        for (int i = 0; i < clips.size(); ++i) {
            QJsonObject c = clips.at(i).toObject();
            c.remove("stitch");
            clips[i] = c;
        }
        timeline["clips"] = clips;
        doc["timeline"] = timeline;
        QFile f(file);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(doc).toJson());
        f.close();
        Project p;
        CHECK(p.load(file, &err));
        for (int i = 0; i < p.timeline()->count(); ++i)
            CHECK(p.timeline()->clipAt(i).sourceStitch.lensGuard == G::Standard &&
                  p.timeline()->clipAt(i).sourceStitch.stitchMethod == M::DepthSeam);

        // A file that doesn't name a stitcher at all is from before the new
        // stitcher became the default: the old one, as it was saved with.
        ps.remove("depthSeam");
        doc["previewStitch"] = ps;
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(doc).toJson());
        f.close();
        Project q;
        CHECK(q.load(file, &err));
        for (int i = 0; i < q.timeline()->count(); ++i)
            CHECK(q.timeline()->clipAt(i).sourceStitch.stitchMethod == M::DepthSeam);
        doc.remove("previewStitch");
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(doc).toJson());
        f.close();
        Project r;
        CHECK(r.load(file, &err));
        for (int i = 0; i < r.timeline()->count(); ++i)
            CHECK(r.timeline()->clipAt(i).sourceStitch.stitchMethod == M::DepthSeam);
        for (int i = 0; i < clips.size(); ++i) { // a clip's own "stitch" without one
            QJsonObject c = clips.at(i).toObject();
            c["stitch"] = QJsonObject{{"lensGuard", "premium"}};
            clips[i] = c;
        }
        timeline["clips"] = clips;
        doc["timeline"] = timeline;
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(doc).toJson());
        f.close();
        Project s;
        CHECK(s.load(file, &err));
        for (int i = 0; i < s.timeline()->count(); ++i)
            CHECK(s.timeline()->clipAt(i).sourceStitch.lensGuard == G::Premium &&
                  s.timeline()->clipAt(i).sourceStitch.stitchMethod == M::DepthSeam);
    }
    {
        // A new project's clip: the new stitcher, saved as such and read back.
        Project p;
        p.timeline()->appendClip(a, 10000, 30.0, 7680, 3840, 2);
        CHECK(p.save(file, &err));
        const QJsonObject st = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("stitch")
                                   .toObject();
        CHECK(st.value("method").toString() == "new");
        Project q;
        CHECK(q.load(file, &err));
        CHECK(q.timeline()->clipAt(0).sourceStitch.stitchMethod == M::New &&
              q.timeline()->clipAt(0).sourceStitch.seamColourBlend &&
              q.timeline()->clipAt(0).sourceStitch.seamFlow);
    }
}

void testFlatClipJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString insv = tmp.path() + "/ride.insv";
    const QString phone = tmp.path() + "/phone.mp4";
    writeFile(insv);
    writeFile(phone);
    const QString file = tmp.path() + "/mixed.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto versionOf = [&document] { return document().value("version").toInt(); };
    auto clipJson = [&document](int i) {
        return document().value("timeline").toObject().value("clips").toArray().at(i).toObject();
    };

    QString err;
    {
        Project p;
        const int a = p.timeline()->appendClip(insv, 10000, 30.0, 7680, 3840, 2);
        p.timeline()->setClipStabilization(
            a, orbiscore::StabConfig::preset(orbiscore::StabMode::LeanFollow));
        const int b = p.timeline()->appendClip(phone, 8000, 60.0, 1080, 1920, 1, true);
        const ClipItem *flat = p.timeline()->clipById(b);
        CHECK(flat && flat->flat && flat->fit == ClipItem::Fit::Bars);
        // a flat clip doesn't take its neighbour's stabilization
        CHECK(flat && flat->stabilization.mode == orbiscore::StabMode::Off);
        p.timeline()->setClipFit(b, ClipItem::Fit::Fill);
        p.timeline()->setClipTrimIn(b, 1000);
        p.timeline()->setClipSpeed(b, 2.0);
        ColorGrade g;
        g.saturation = 40.0f;
        p.timeline()->setClipColor(b, g);
        // the 360-only edits don't take on a flat clip
        p.timeline()->upsertClipReframeKey(b, 2000, {0.5f, 0.0f, 0.0f, 1.0f});
        p.timeline()->setClipBlurPlates(b, true);
        p.timeline()->setClipStabilization(
            b, orbiscore::StabConfig::preset(orbiscore::StabMode::LeanFollow));
        CHECK(flat->reframe.isEmpty() && !flat->blurPlates &&
              flat->stabilization.mode == orbiscore::StabMode::Off);
        p.timeline()->setClipFit(a, ClipItem::Fit::Fill); // no-op on a 360 clip
        CHECK(p.timeline()->clipById(a)->fit == ClipItem::Fit::Bars);
        // a 360 clip after a flat one takes the 360 clip's stabilization
        const int c = p.timeline()->appendClip(insv, 10000, 30.0, 7680, 3840, 0);
        CHECK(p.timeline()->clipById(c)->stabilization.mode == orbiscore::StabMode::LeanFollow);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(versionOf() == 11);
        const QJsonObject jb = clipJson(1);
        CHECK(jb.value("flat").toBool() && jb.value("fit").toString() == "fill");
        CHECK(!jb.contains("reframe") && !jb.contains("stabilization"));
        // the pool lists it as a video, not a 360 clip
        const MediaItem *m = p.mediaPool()->item(phone);
        CHECK(m && m->kind == MediaItem::Kind::Video);
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->count() == 3);
        const ClipItem &a = p.timeline()->clipAt(0);
        const ClipItem &b = p.timeline()->clipAt(1);
        CHECK(!a.flat && b.flat && b.fit == ClipItem::Fit::Fill);
        CHECK(b.trimInMs == 1000 && b.speed == 2.0 && b.color.saturation == 40.0f);
        CHECK(b.sourceWidth == 1080 && b.sourceHeight == 1920 && b.fps == 60.0);
        // its sound is still linked to it, on the camera mic's track
        const Track *cam =
            p.timeline()->trackById(p.timeline()->streamTrackId(Track::Role::CameraMic));
        bool linked = false;
        for (const TrackClip &tc : cam ? cam->clips : QList<TrackClip>())
            linked = linked || tc.linkedClipId == b.id;
        CHECK(linked);
        // without the flat clip it's version 10 again
        p.timeline()->removeClip(b.id);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(versionOf() == 10);
    }
}

// The plate scans a project's cache must keep: the clips' now, and those
// an undo or redo would bring back.
void testPlateScansInUse()
{
    Project p;
    const int a = p.timeline()->appendClip("a.insv", 10000, 30.0);
    p.timeline()->setClipPlateScan(a, "old");
    p.undo();
    p.redo(); // settled
    const int id = p.timeline()->clipAt(0).id;
    p.timeline()->setClipPlateScan(id, "new"); // rescanned
    p.timeline()->duplicateClip(id);
    CHECK(p.plateScansInUse() == (QSet<QString>{"old", "new"}));
    p.undo(); // the rescan and duplicate undone: "new" is a redo away
    CHECK(p.timeline()->clipAt(0).plateScan == "old");
    CHECK(p.plateScansInUse() == (QSet<QString>{"old", "new"}));
    p.timeline()->setClipBlurPlates(p.timeline()->clipAt(0).id, true); // drops the redo
    CHECK(p.plateScansInUse() == QSet<QString>{"old"});
}

// A title round trips with its style, keys and timing; it has no source and
// isn't in the media pool; the file is version 12 only while it has one.
void testTitleJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    writeFile(video);
    const QString file = tmp.path() + "/titles.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    QString err;
    {
        Project p;
        Timeline *tl = p.timeline();
        tl->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        const int v = tl->addTrack(Track::Kind::Video, "Text");
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kPlainFormatVersion);
        title::Style style;
        style.text = "Day 1\nAlps";
        style.font = "DejaVu Serif";
        style.bold = false;
        style.italic = true;
        style.rgb = 0x10ff80;
        const int id = tl->addTitleClip(v, 1500, style, 3000);
        tl->setTrackClipFades(id, 250, 500);
        inset::Look l = tl->trackClipById(id)->look;
        l.width = 0.12f;
        tl->upsertTrackClipInsetKey(id, tl->trackClipById(id)->trimInMs, l);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kTitleFormatVersion);
        const QJsonObject jc = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("tracks")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject();
        CHECK(!jc.contains("source") && !jc.contains("sourceWidth"));
        CHECK(jc.value("title").toObject().value("color").toString() == "#10ff80");
        CHECK(p.mediaPool()->count() == 1); // the 360 clip only
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const Timeline *tl = p.timeline();
        CHECK(tl->trackCount() == 1 && tl->trackAt(0).clips.size() == 1);
        const TrackClip &c = tl->trackAt(0).clips.at(0);
        CHECK(c.isTitle() && c.sourcePath.isEmpty() && !c.mediaMissing);
        CHECK(c.title->text == "Day 1\nAlps" && c.title->font == "DejaVu Serif");
        CHECK(!c.title->bold && c.title->italic && c.title->rgb == 0x10ff80);
        CHECK(c.startMs == 1500 && c.timelineDurationMs() == 3000);
        CHECK(c.fadeInMs == 250 && c.fadeOutMs == 500);
        CHECK(c.insetKeys.count() == 1 && c.insetKeys.keys().at(0).look.width == 0.12f);
        CHECK(p.mediaPool()->count() == 1);
        CHECK(c.title->align == title::Align::Centre && !c.title->outline.on &&
              !c.title->shadow.on && !c.title->box.on); // a plain title's look
    }
    // Its look: written only as far as it isn't plain, with the version that
    // added it, and read back.
    title::Style look;
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        look = *tl->trackAt(0).clips.at(0).title;
        look.align = title::Align::Right;
        look.lineSpacing = 1.25f;
        look.letterSpacing = -0.05f;
        look.outline = {true, 0.08f, 0x202020};
        look.shadow = {true, 0x000040, 0.5f, 0.1f, 0.2f};
        look.box = {true, 0xffcc00, 0.75f, 0.4f, 0.25f};
        tl->setTrackClipTitle(tl->trackAt(0).clips.at(0).id, look);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kTitleLookFormatVersion);
        const QJsonObject jt = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("tracks")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("title")
                                   .toObject();
        CHECK(jt.value("align").toString() == "right");
        CHECK(jt.value("box").toObject().value("color").toString() == "#ffcc00");
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        CHECK(*tl->trackAt(0).clips.at(0).title == look);
        // Drawn plain again: the file goes back to the version a plain title
        // needs, and keeps the parts switched off for switching on again.
        title::Style plain = look;
        plain.align = title::Align::Centre;
        plain.lineSpacing = 1.0f;
        plain.letterSpacing = 0.0f;
        plain.outline.on = plain.shadow.on = plain.box.on = false;
        tl->setTrackClipTitle(tl->trackAt(0).clips.at(0).id, plain);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kTitleFormatVersion);
        const QJsonObject jt = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("tracks")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("title")
                                   .toObject();
        for (const char *key : {"align", "lineSpacing", "letterSpacing"})
            CHECK(!jt.contains(QLatin1String(key)));
        CHECK(!jt.value("box").toObject().value("on").toBool(true));
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const title::Style &t = *p.timeline()->trackAt(0).clips.at(0).title;
        CHECK(!t.box.on && t.box.rgb == 0xffcc00 && !t.outline.on && t.outline.width == 0.08f);
    }
    // Its motion: written only when it has one, with the version that added
    // it, and read back; none again, and the file goes back.
    inset::Motion motion;
    motion.in = {inset::Motion::Kind::Slide, inset::Motion::Side::Bottom, 750};
    motion.out = {inset::Motion::Kind::Pop, inset::Motion::Side::Left, 300};
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        tl->setTrackClipMotion(tl->trackAt(0).clips.at(0).id, motion);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kMotionFormatVersion);
        const QJsonObject jm = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("tracks")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("motion")
                                   .toObject();
        CHECK(jm.value("in").toObject().value("side").toString() == "bottom");
        CHECK(jm.value("out").toObject().value("kind").toString() == "pop" &&
              !jm.value("out").toObject().contains("side"));
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        CHECK(tl->trackAt(0).clips.at(0).motion == motion);
        // Typing on and off.
        inset::Motion typed;
        typed.in = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 1200};
        typed.out = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 400};
        tl->setTrackClipMotion(tl->trackAt(0).clips.at(0).id, typed);
        CHECK(p.save(file, &err));
        const QJsonObject jm = document()
                                   .value("timeline")
                                   .toObject()
                                   .value("tracks")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("clips")
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value("motion")
                                   .toObject();
        CHECK(jm.value("in").toObject().value("kind").toString() == "type" &&
              !jm.value("in").toObject().contains("side"));
        Project back;
        CHECK(back.load(file, &err));
        CHECK(back.timeline()->trackAt(0).clips.at(0).motion == typed);
        tl->setTrackClipMotion(tl->trackAt(0).clips.at(0).id, {});
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kTitleFormatVersion);
        CHECK(!document()
                   .value("timeline")
                   .toObject()
                   .value("tracks")
                   .toArray()
                   .at(0)
                   .toObject()
                   .value("clips")
                   .toArray()
                   .at(0)
                   .toObject()
                   .contains("motion"));
    }
    // A clock field (a brace in the text): written with the version that
    // added fields, read back as it was.
    {
        Project p;
        CHECK(p.load(file, &err));
        Timeline *tl = p.timeline();
        title::Style clock = *tl->trackAt(0).clips.at(0).title;
        clock.text = "{time:ss} {{ok}";
        clock.hours = title::Hours::H24;
        tl->setTrackClipTitle(tl->trackAt(0).clips.at(0).id, clock);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kClockFormatVersion);
        Project back;
        CHECK(back.load(file, &err));
        CHECK(back.timeline()->trackAt(0).clips.at(0).title->text == "{time:ss} {{ok}");
        CHECK(back.timeline()->trackAt(0).clips.at(0).title->hours == title::Hours::H24);
        // Metric units aren't written; others are, and read back.
        CHECK(!document()
                   .value("timeline")
                   .toObject()
                   .value("tracks")
                   .toArray()
                   .at(0)
                   .toObject()
                   .value("clips")
                   .toArray()
                   .at(0)
                   .toObject()
                   .value("title")
                   .toObject()
                   .contains("speedUnit"));
        clock.text = "{speed} {altitude}";
        clock.units = {title::SpeedUnit::Mph, title::AltitudeUnit::Feet};
        tl->setTrackClipTitle(tl->trackAt(0).clips.at(0).id, clock);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kClockFormatVersion);
        Project gps;
        CHECK(gps.load(file, &err));
        const title::Style &g = *gps.timeline()->trackAt(0).clips.at(0).title;
        CHECK(g.text == "{speed} {altitude}" && g.units == clock.units);
        // A unit change is an undo step like any edit.
        title::Style metric = g;
        metric.units = {};
        gps.timeline()->setTrackClipTitle(gps.timeline()->trackAt(0).clips.at(0).id, metric);
        CHECK(gps.canUndo());
        gps.undo();
        CHECK(gps.timeline()->trackAt(0).clips.at(0).title->units == clock.units);
    }
    // A brace in an older file's title is a brace: escaped, so it shows as
    // it did.
    {
        QJsonObject doc = document();
        doc["version"] = Project::kTitleLookFormatVersion;
        QJsonObject tlj = doc.value("timeline").toObject();
        QJsonArray tracks = tlj.value("tracks").toArray();
        QJsonObject track = tracks.at(0).toObject();
        QJsonArray clips = track.value("clips").toArray();
        QJsonObject clip = clips.at(0).toObject();
        QJsonObject jt = clip.value("title").toObject();
        jt["text"] = "Price {time} {{";
        clip["title"] = jt;
        clips[0] = clip;
        track["clips"] = clips;
        tracks[0] = track;
        tlj["tracks"] = tracks;
        doc["timeline"] = tlj;
        writeFile(file, QJsonDocument(doc).toJson());
        Project p;
        CHECK(p.load(file, &err));
        const QString text = p.timeline()->trackAt(0).clips.at(0).title->text;
        CHECK(text == "Price {{time} {{{{");
        CHECK(title::withFields(text, QDateTime()) == "Price {time} {{");
    }
}

// A gauge: written with its style in place of a source, with the version
// that added gauges, read back as it was; not a media pool item.
void testGaugeJson()
{
    QTemporaryDir tmp;
    const QString file = tmp.filePath("g.orp");
    QString err;
    gauge::Style g;
    g.kind = gauge::Kind::Tape;
    g.reads = gauge::Reads::Altitude;
    g.units = {title::SpeedUnit::Mph, title::AltitudeUnit::Feet};
    g.min = -100.0;
    g.max = 4000.0;
    g.accent = 0x12ab34;
    g.face = 0x202020;
    g.faceOpacity = 0.25f;
    g.text = 0xfafafa;
    g.font = "DejaVu Sans";
    {
        Project p;
        p.timeline()->appendClip("a.insv", 60000, 30.0);
        useOldStitcher(p);
        const int v = p.timeline()->addTrack(Track::Kind::Video);
        inset::Look look = gauge::defaultLook();
        look.centerX = 0.3f;
        CHECK(p.timeline()->addGaugeClip(v, 1500, g, 8000, look));
        CHECK(p.save(file, &err));
    }
    QFile f(file);
    CHECK(f.open(QIODevice::ReadOnly));
    const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
    f.close(); // the file is saved over below: Windows won't replace an open one
    CHECK(doc.value("version").toInt() == Project::kGaugeFormatVersion);
    const QJsonObject clip = doc.value("timeline")
                                 .toObject()
                                 .value("tracks")
                                 .toArray()
                                 .at(0)
                                 .toObject()
                                 .value("clips")
                                 .toArray()
                                 .at(0)
                                 .toObject();
    CHECK(clip.contains("gauge") && !clip.contains("source"));
    CHECK(clip.value("gauge").toObject().value("kind").toString() == "tape");
    Project back;
    CHECK(back.load(file, &err));
    const TrackClip &c = back.timeline()->trackAt(0).clips.at(0);
    CHECK(c.isGauge() && *c.gauge == g && c.startMs == 1500 && c.timelineDurationMs() == 8000);
    CHECK(c.look.centerX == 0.3f && c.sourcePath.isEmpty() && !c.mediaMissing);
    CHECK(back.mediaPool()->items().size() == 1); // the main clip only

    // The lean dial, the G circle and the route need version 20, as do the
    // lean and G fields; their scales read back the same either side of 0.
    for (const gauge::Kind kind : {gauge::Kind::Lean, gauge::Kind::GForce, gauge::Kind::Route}) {
        gauge::Style m;
        m.kind = kind;
        if (kind == gauge::Kind::Route) { // written only for a route
            m.routeView = gauge::RouteView::Trip;
            m.aheadS = 120.0;
        }
        const gauge::Range r = gauge::defaultRange(kind, m.reads, m.units);
        m.min = r.min;
        m.max = r.max;
        m = m.clamped();
        Project p;
        p.timeline()->appendClip("a.insv", 60000, 30.0);
        useOldStitcher(p);
        const int v = p.timeline()->addTrack(Track::Kind::Video);
        CHECK(p.timeline()->addGaugeClip(v, 0, m, 5000));
        CHECK(p.save(file, &err));
        QFile mf(file);
        CHECK(mf.open(QIODevice::ReadOnly));
        CHECK(QJsonDocument::fromJson(mf.readAll()).object().value("version").toInt() ==
              Project::kMotionOverlayFormatVersion);
        Project mb;
        CHECK(mb.load(file, &err));
        CHECK(*mb.timeline()->trackAt(0).clips.at(0).gauge == m);
    }
    for (const QString &text :
         {QStringLiteral("{lean}"), QStringLiteral("{g}"), QStringLiteral("{{lean} {speed}")}) {
        Project p;
        p.timeline()->appendClip("a.insv", 60000, 30.0);
        useOldStitcher(p);
        const int v = p.timeline()->addTrack(Track::Kind::Video);
        title::Style t;
        t.text = text;
        CHECK(p.timeline()->addTitleClip(v, 0, t, 5000));
        CHECK(p.save(file, &err));
        QFile tf(file);
        CHECK(tf.open(QIODevice::ReadOnly));
        CHECK(QJsonDocument::fromJson(tf.readAll()).object().value("version").toInt() ==
              (text.startsWith("{{") ? Project::kClockFormatVersion
                                     : Project::kMotionOverlayFormatVersion));
    }
}

// Transitions: saved at their cut (the index of the clip before it), with
// the version that added them; loaded back; an undo step like any edit.
void testTransitionJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    writeFile(video);
    const QString file = tmp.path() + "/transitions.orp";
    auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    QString err;
    {
        Project p;
        Timeline *tl = p.timeline();
        tl->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        const int b = tl->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        tl->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kPlainFormatVersion);
        CHECK(!document().value("timeline").toObject().contains("transitions"));
        tl->setTransition(b, Transition::Type::Crossfade, 1500);
        CHECK(p.modified());
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kTransitionFormatVersion);
        const QJsonArray jt =
            document().value("timeline").toObject().value("transitions").toArray();
        CHECK(jt.size() == 1);
        CHECK(jt.at(0).toObject().value("cut").toInt() == 1);
        CHECK(jt.at(0).toObject().value("type").toString() == "crossfade");
        CHECK(jt.at(0).toObject().value("durationMs").toInt() == 1500);
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const Timeline *tl = p.timeline();
        CHECK(tl->transitions().size() == 1);
        const Transition *t = tl->transitionAfter(tl->clipAt(1).id);
        CHECK(t && t->rightClipId == tl->clipAt(2).id && t->durationMs == 1500);
        CHECK(!p.modified());
        // Removing it is undone like any edit.
        p.timeline()->removeTransition(tl->clipAt(1).id);
        CHECK(tl->transitions().isEmpty() && p.canUndo());
        p.undo();
        CHECK(p.timeline()->transitions().size() == 1);
        // A dip to black by its name.
        p.timeline()->setTransition(p.timeline()->clipAt(1).id, Transition::Type::DipToBlack, 800);
        CHECK(p.save(file, &err));
        const QJsonArray jt =
            document().value("timeline").toObject().value("transitions").toArray();
        CHECK(jt.size() == 1 && jt.at(0).toObject().value("type").toString() == "dipToBlack");
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const Transition *t = p.timeline()->transitionAfter(p.timeline()->clipAt(1).id);
        CHECK(t && t->type == Transition::Type::DipToBlack && t->durationMs == 800);
    }
}

// A clip's LUT: copied into the project folder's luts/ (the same file
// reused, a different one with the same name numbered), stored relative to
// the project, a version-14 file only when a clip has one, and brought along
// when the project is duplicated.
void testLutJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    writeFile(video);
    const QString downloads = tmp.path() + "/Downloads";
    QDir().mkpath(downloads);
    auto writeLut = [](const QString &path, const char *text) {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(text);
    };
    writeLut(downloads + "/X5 Log.cube", "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
                                         "0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
    QString err;
    const QString file = projectfolder::create(tmp.path(), "Ride", &err);
    CHECK(!file.isEmpty());
    CHECK(projectfolder::lutsDir(file) == tmp.path() + "/Ride/luts");

    const QString copy = projectfolder::importLut(file, downloads + "/X5 Log.cube", &err);
    CHECK(copy == tmp.path() + "/Ride/luts/X5 Log.cube" && QFileInfo::exists(copy));
    CHECK(projectfolder::importLut(file, downloads + "/X5 Log.cube") == copy); // same file
    CHECK(projectfolder::importLut(file, copy) == copy);                       // already there
    QDir().mkpath(downloads + "/other");
    writeLut(downloads + "/other/X5 Log.cube", "LUT_3D_SIZE 2\n");
    CHECK(projectfolder::importLut(file, downloads + "/other/X5 Log.cube") ==
          tmp.path() + "/Ride/luts/X5 Log 2.cube");
    // A loose or untitled project keeps the file where it is.
    CHECK(projectfolder::importLut(tmp.path() + "/loose.orp", downloads + "/X5 Log.cube") ==
          downloads + "/X5 Log.cube");
    CHECK(projectfolder::importLut(QString(), downloads + "/X5 Log.cube") ==
          downloads + "/X5 Log.cube");

    auto document = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto firstColor = [&](const QString &path) {
        return document(path)
            .value("timeline")
            .toObject()
            .value("clips")
            .toArray()
            .at(0)
            .toObject()
            .value("color")
            .toObject();
    };
    {
        Project p;
        const int id = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kPlainFormatVersion);
        CHECK(!firstColor(file).contains("lut"));
        ColorGrade g;
        g.lut = copy;
        g.lutStrength = 75.0f;
        g.contrast = 10.0f;
        p.timeline()->setClipColor(id, g);
        CHECK(p.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kLutFormatVersion);
        CHECK(firstColor(file).value("lut").toString() == "luts/X5 Log.cube");
        CHECK(firstColor(file).value("lutStrength").toDouble() == 75.0);
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const ColorGrade &g = p.timeline()->clipAt(0).color;
        CHECK(g.lut == copy && g.lutStrength == 75.0f && g.contrast == 10.0f);
    }
    // Duplicated: the copy has its own luts/, and its clip points there.
    const QString dup = projectfolder::duplicate(file, "Ride copy", &err);
    CHECK(!dup.isEmpty());
    CHECK(QFileInfo::exists(tmp.path() + "/Ride copy/luts/X5 Log.cube"));
    {
        Project p;
        CHECK(p.load(dup, &err));
        CHECK(p.timeline()->clipAt(0).color.lut == tmp.path() + "/Ride copy/luts/X5 Log.cube");
    }
}

// A clip's colour look: a built-in one stored by id, a file copied into the
// project's own looks/ (apart from the clip LUTs' luts/) and stored relative
// to it, a later version's look kept as it is, the file brought along by a
// duplicate.
void testLookJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    writeFile(video);
    const QString downloads = tmp.path() + "/Downloads";
    QDir().mkpath(downloads);
    {
        QFile f(downloads + "/Film.cube");
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
    }
    QString err;
    const QString file = projectfolder::create(tmp.path(), "Look", &err);
    CHECK(!file.isEmpty());
    using projectfolder::LutUse;
    CHECK(projectfolder::lutsDir(file, LutUse::Look) == tmp.path() + "/Look/looks");
    const QString copy =
        projectfolder::importLut(file, downloads + "/Film.cube", &err, LutUse::Look);
    CHECK(copy == tmp.path() + "/Look/looks/Film.cube" && QFileInfo::exists(copy));
    CHECK(!QFileInfo::exists(tmp.path() + "/Look/luts/Film.cube"));
    CHECK(projectfolder::unpackedLutsDir(LutUse::Look).endsWith("/looks"));

    auto effectsJson = [](const QString &path, int i) {
        QFile f(path);
        CHECK(f.open(QIODevice::ReadOnly));
        return QJsonDocument::fromJson(f.readAll())
            .object()
            .value("timeline")
            .toObject()
            .value("clips")
            .toArray()
            .at(i)
            .toObject()
            .value("effects")
            .toObject();
    };
    {
        Project p;
        const int a = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        const int b = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        const int c = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        fx::ClipEffects e;
        e.look = fx::Look{};
        e.look->strength = 60.0f;
        p.timeline()->setClipEffects(a, e);
        e.look->preset.clear();
        e.look->lut = copy.toStdString();
        e.look->on = false;
        p.timeline()->setClipEffects(b, e);
        e.look = fx::Look{};
        e.look->preset = "from-a-later-version";
        p.timeline()->setClipEffects(c, e);
        CHECK(p.save(file, &err));
    }
    const QJsonObject a = effectsJson(file, 0).value("look").toObject();
    CHECK(a.value("on").toBool() && a.value("preset").toString() == "bw" &&
          a.value("strength").toDouble() == 60.0 && !a.contains("lut"));
    const QJsonObject b = effectsJson(file, 1).value("look").toObject();
    CHECK(!b.value("on").toBool() && b.value("lut").toString() == "looks/Film.cube" &&
          !b.contains("preset"));
    {
        Project p;
        CHECK(p.load(file, &err));
        const fx::Look *la =
            p.timeline()->clipAt(0).effects.look ? &*p.timeline()->clipAt(0).effects.look : nullptr;
        CHECK(la && la->on && la->preset == "bw" && la->lut.empty() && la->strength == 60.0f);
        const auto &lb = p.timeline()->clipAt(1).effects.look;
        CHECK(lb && !lb->on && lb->lut == copy.toStdString() && lb->preset.empty());
        const auto &lc = p.timeline()->clipAt(2).effects.look;
        CHECK(lc && lc->preset == "from-a-later-version");
        CHECK(p.save(file, &err)); // kept as it is
    }
    CHECK(effectsJson(file, 2).value("look").toObject().value("preset").toString() ==
          "from-a-later-version");

    // Duplicated: the copy has its own looks/, and the clip points there.
    const QString dup = projectfolder::duplicate(file, "Look copy", &err);
    CHECK(!dup.isEmpty() && QFileInfo::exists(tmp.path() + "/Look copy/looks/Film.cube"));
    {
        Project p;
        CHECK(p.load(dup, &err));
        CHECK(p.timeline()->clipAt(1).effects.look->lut ==
              (tmp.path() + "/Look copy/looks/Film.cube").toStdString());
    }
}

void testSplitJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString video = tmp.path() + "/clip.insv";
    writeFile(video);
    const QString file = tmp.path() + "/split.orp";
    QString err;
    auto document = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    auto firstClip = [&](const QString &path) {
        return document(path)
            .value("timeline")
            .toObject()
            .value("clips")
            .toArray()
            .at(0)
            .toObject();
    };
    {
        Project p;
        const int id = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kPlainFormatVersion);
        CHECK(!firstClip(file).contains("split"));

        pane::Split grid;
        grid.layout = pane::Layout::Grid;
        grid.gap = 0.01f;
        grid.gapRgb = 0x204060;
        const std::vector<Timeline::PanePose> poses{{0, {0.1f, 0.0f, 0.0f, 1.0f}},
                                                    {1, {0.2f, 0.1f, 0.0f, 1.1f}},
                                                    {2, {0.3f, 0.0f, 0.2f, 1.2f}},
                                                    {3, {0.4f, -0.1f, 0.0f, 1.3f}}};
        p.timeline()->setClipSplit(id, grid, 2000, &poses);
        p.timeline()->upsertClipReframeKey(id, 5000, {1.0f, 0.0f, 0.0f, 0.9f}, 2);
        p.timeline()->setClipReframeEase(id, 2000, keytrack::Ease::Out, 2);
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.split == grid && c.paneCount() == 4);
        CHECK(c.reframe.count() == 1 && c.reframe.keys()[0].pose.yaw == 0.1f);
        CHECK(c.panes[1].count() == 2 && c.panes[2].count() == 1);
        CHECK(p.save(file, &err));
        // Split, with keys holding the diagonal field of view.
        CHECK(document(file).value("version").toInt() == Project::kWideViewFormatVersion);
        const QJsonObject js = firstClip(file).value("split").toObject();
        CHECK(js.value("layout").toString() == "grid");
        CHECK(js.value("gapColor").toString() == "#204060");
        CHECK(js.value("panes").toArray().size() == 3);
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.split.layout == pane::Layout::Grid && c.split.gap == 0.01f &&
              c.split.gapRgb == 0x204060);
        CHECK(c.reframe.count() == 1 && c.reframe.keys()[0].pose.yaw == 0.1f);
        CHECK(c.panes[0].count() == 1 && c.panes[0].keys()[0].pose.fov == 1.1f);
        CHECK(c.panes[1].count() == 2 && c.panes[1].keys()[0].ease == keytrack::Ease::Out);
        CHECK(c.panes[1].keys()[1].pose.yaw == 1.0f);
        CHECK(c.panes[2].keys()[0].pose.pitch == -0.1f);

        // Back to one picture: the pane cameras stay (in the file too).
        p.timeline()->setClipSplit(c.id, pane::Split{});
        CHECK(p.timeline()->clipAt(0).paneCount() == 1);
        CHECK(p.timeline()->clipAt(0).panes[1].count() == 2);
        CHECK(p.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kWideViewFormatVersion);
        CHECK(firstClip(file).value("split").toObject().value("layout").toString() == "single");

        // Undo brings the grid back.
        p.undo();
        CHECK(p.timeline()->clipAt(0).split.layout == pane::Layout::Grid);
    }
    {
        // An unknown layout (a newer build's) reads as no split.
        Project p;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->clipAt(0).panes[1].count() == 2);
        pane::Split side;
        side.layout = pane::Layout::SideBySide;
        p.timeline()->setClipSplit(p.timeline()->clipAt(0).id, side);
        CHECK(p.save(file, &err));
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        QByteArray text = f.readAll();
        f.close();
        text.replace("\"sideBySide\"", "\"hexagon\"");
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(text);
        f.close();
        Project q;
        CHECK(q.load(file, &err));
        CHECK(q.timeline()->clipAt(0).split.layout == pane::Layout::Single);
    }
    {
        // Large + small: its size and corner, in a version of its own.
        Project p;
        const int id = p.timeline()->appendClip(video, 10000, 30.0, 7680, 3840, 0);
        useOldStitcher(p);
        pane::Split inset;
        inset.layout = pane::Layout::Inset;
        const std::vector<Timeline::PanePose> poses{{0, {0.1f, 0.0f, 0.0f, 1.0f}},
                                                    {1, {0.2f, 0.1f, 0.0f, 1.1f}}};
        p.timeline()->setClipSplit(id, inset, 2000, &poses);
        inset.insetSize = 0.25f;
        inset.insetCorner = pane::Corner::TopLeft;
        p.timeline()->setClipSplit(id, inset);
        CHECK(p.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kInsetPaneFormatVersion);
        const QJsonObject js = firstClip(file).value("split").toObject();
        CHECK(js.value("layout").toString() == "inset");
        CHECK(js.value("insetCorner").toString() == "topLeft");
        Project q;
        CHECK(q.load(file, &err));
        const ClipItem &c = q.timeline()->clipAt(0);
        CHECK(c.split == inset && c.paneCount() == 2);
        CHECK(c.panes[0].count() == 1 && c.panes[0].keys()[0].pose.yaw == 0.2f);

        // Another layout keeps them for later, and the older version.
        pane::Split side = inset;
        side.layout = pane::Layout::SideBySide;
        q.timeline()->setClipSplit(c.id, side);
        CHECK(q.save(file, &err));
        CHECK(document(file).value("version").toInt() == Project::kWideViewFormatVersion);
        Project r;
        CHECK(r.load(file, &err));
        CHECK(r.timeline()->clipAt(0).split == side);
        q.undo();
        CHECK(q.timeline()->clipAt(0).split == inset);
    }
}

// Version 28: the smooth ease, of a view key, a group's offset key and a
// picture in picture's, written as that version only where such a key has a
// next one to move to. A key with no ease in the file is linear, as every
// key was that an earlier version saved.
void testSmoothEaseJson()
{
    using keytrack::Ease;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    writeFile(tmp.path() + "/pip.mp4");
    const QString file = tmp.path() + "/s.orp";
    QString err;
    Project p;
    Timeline *tl = p.timeline();
    const int id = tl->appendClip(tmp.path() + "/clip.insv", 10000, 30.0, 1920, 960, 0);
    const auto version = [&] {
        CHECK(p.save(file, &err));
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        return QJsonDocument::fromJson(f.readAll()).object().value("version").toInt();
    };
    tl->upsertClipReframeKey(id, 1000, {0.1f, 0.0f, 0.0f, 1.0});
    CHECK(tl->clipById(id)->reframe.keys()[0].ease == Ease::Smooth);
    const int plain = version(); // one key: a still view
    CHECK(plain < Project::kSmoothFormatVersion);
    tl->upsertClipReframeKey(id, 2000, {0.4f, 0.0f, 0.0f, 1.0});
    tl->upsertClipReframeKey(id, 4000, {0.6f, 0.0f, 0.0f, 1.0});
    CHECK(version() == Project::kSmoothFormatVersion);

    Project q;
    CHECK(q.load(file, &err));
    const ReframeTrack &saved = tl->clipById(id)->reframe;
    CHECK(q.timeline()->clipAt(0).reframe == saved);
    CHECK(q.timeline()->clipAt(0).reframe.sample(1700) == saved.sample(1700));

    // The same keys, linear: as an earlier version wrote them.
    tl->setClipReframeEases(id, {1000, 2000, 4000}, Ease::Linear);
    CHECK(version() == plain);
    {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        CHECK(!f.readAll().contains("\"ease\""));
    }
    CHECK(q.load(file, &err));
    for (const ReframeKey &k : q.timeline()->clipAt(0).reframe.keys())
        CHECK(k.ease == Ease::Linear);

    // A group's offset that moves, and a pane's camera.
    const int g = tl->addClipReframeGroup(id, {1000, 2000});
    CHECK(version() == Project::kKeyGroupsFormatVersion); // one offset key
    tl->setClipReframeGroupOffset(id, g, 2000, {0.2f, 0.0f, 0.0f, 1.0f});
    CHECK(version() == Project::kSmoothFormatVersion);
    tl->ungroupClipReframeGroup(id, g);
    CHECK(version() == plain);
    tl->upsertClipReframeKey(id, 1000, {}, 1);
    tl->upsertClipReframeKey(id, 2000, {1.0f, 0.0f, 0.0f, 1.0}, 1);
    CHECK(version() == Project::kSmoothFormatVersion);
    tl->clearClipReframe(id, 1);

    // A picture in picture's keys, several at once.
    const int track = tl->addTrack(Track::Kind::Video);
    const int pip = tl->addVideoClip(track, tmp.path() + "/pip.mp4", 5000, 0, 1280, 720);
    CHECK(pip > 0);
    inset::Look look;
    for (const qint64 ms : {1000, 2000, 3000}) {
        look.centerX = float(ms) / 5000.0f;
        tl->upsertTrackClipInsetKey(pip, ms, look);
    }
    CHECK(version() == Project::kSmoothFormatVersion);
    CHECK(q.load(file, &err));
    CHECK(q.timeline()->trackAt(q.timeline()->trackCount() - 1).clips.size() == 1);
    tl->setTrackClipInsetEases(pip, {1000, 2000}, Ease::Linear);
    CHECK(version() < Project::kSmoothFormatVersion);
}

// Version 17: keys hold the diagonal field of view and the distortion. An
// older file's vertical angle becomes the diagonal that frames the same
// corners at the output's aspect (or its pane's), with Auto.
// Keyframe groups round-trip: the keys' group ids, the track's group offsets
// (yaw, pitch, roll, zoom) and the sampled pose they give; a project with
// keys but no group writes neither and keeps its version.
void testKeyGroupJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    const QString file = tmp.path() + "/g.orp";
    {
        Project p;
        const int id =
            p.timeline()->appendClip(tmp.path() + "/clip.insv", 10000, 30.0, 1920, 960, 0);
        p.timeline()->upsertClipReframeKey(id, 1000, {0.1f, 0.0f, 0.0f, 1.0});
        p.timeline()->upsertClipReframeKey(id, 2000, {0.2f, 0.0f, 0.0f, 1.0});
        p.timeline()->upsertClipReframeKey(id, 3000, {0.3f, 0.0f, 0.0f, 1.0});
        const int g = p.timeline()->addClipReframeGroup(id, {1000, 2000});
        CHECK(g > 0);
        CHECK(p.timeline()->addClipReframeGroup(id, {2500}) == 0); // no key there
        p.timeline()->setClipReframeEases(id, {1000, 2000, 3000}, keytrack::Ease::Linear);
        // A group's offset keys: a slow zoom over it, with an eased move.
        GroupOffset o;
        o.yaw = 0.25f;
        o.roll = -0.1f;
        o.zoom = 1.5f;
        p.timeline()->setClipReframeGroupOffset(id, g, 1000, o);
        p.timeline()->setClipReframeGroupOffset(id, g, 2000, {0.0f, 0.0f, 0.0f, 2.0f});
        p.timeline()->setClipReframeGroupOffsetEase(id, g, 1000, keytrack::Ease::Out);
        QString err;
        CHECK(p.save(file, &err));
    }
    {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
        CHECK(doc.value("version").toInt() == Project::kKeyGroupsFormatVersion);
        const QJsonObject reframe = doc.value("timeline")
                                        .toObject()
                                        .value("clips")
                                        .toArray()
                                        .at(0)
                                        .toObject()
                                        .value("reframe")
                                        .toObject();
        const QJsonArray keys = reframe.value("keys").toArray();
        CHECK(keys.size() == 3);
        if (keys.size() == 3) {
            CHECK(keys[0].toObject().value("group").toInt() > 0);
            CHECK(keys[1].toObject().value("group").toInt() ==
                  keys[0].toObject().value("group").toInt());
            CHECK(!keys[2].toObject().contains("group"));
        }
        const QJsonArray groups = reframe.value("groups").toArray();
        CHECK(groups.size() == 1);
        if (groups.size() == 1) {
            const QJsonArray offsets = groups[0].toObject().value("keys").toArray();
            CHECK(offsets.size() == 2);
            if (offsets.size() == 2) {
                const QJsonObject j0 = offsets[0].toObject(), j1 = offsets[1].toObject();
                CHECK(j0.value("tMs").toInt() == 1000 && j1.value("tMs").toInt() == 2000);
                CHECK(std::abs(j0.value("yaw").toDouble() - 0.25) < 1e-6);
                CHECK(std::abs(j0.value("roll").toDouble() + 0.1) < 1e-6);
                CHECK(std::abs(j0.value("zoom").toDouble() - 1.5) < 1e-6);
                CHECK(j0.value("ease").toString() == "easeOut");
                CHECK(std::abs(j1.value("zoom").toDouble() - 2.0) < 1e-6);
                CHECK(j1.value("ease").toString() == "smooth"); // moves nothing: the last
            }
        }
    }
    {
        Project p;
        QString err;
        CHECK(p.load(file, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 3);
        const int g = c.reframe.keys()[0].group;
        CHECK(g > 0 && c.reframe.keys()[1].group == g);
        CHECK(c.reframe.keys()[2].group == 0);
        const QList<OffsetKey> &offsets = c.reframe.groupOffsetKeys(g);
        CHECK(offsets.size() == 2);
        if (offsets.size() == 2) {
            CHECK(offsets[0].timeMs == 1000 && offsets[1].timeMs == 2000);
            CHECK(offsets[0].ease == keytrack::Ease::Out);
        }
        const GroupOffset o = c.reframe.groupOffsetAt(g, 1000);
        CHECK(std::abs(o.yaw - 0.25f) < 1e-6f && std::abs(o.roll + 0.1f) < 1e-6f);
        CHECK(std::abs(o.zoom - 1.5f) < 1e-6f);
        // The offset shows when sampled: the keys hold their own poses.
        CHECK(std::abs(c.reframe.sample(1000).yaw - 0.35f) < 1e-5f);
        CHECK(std::abs(c.reframe.sample(1000).fov - 1.5) < 1e-6);
        CHECK(std::abs(c.reframe.keys()[0].pose.yaw - 0.1f) < 1e-6f);
        // The zoom is animated between the two offset keys.
        CHECK(c.reframe.sample(1500).fov > 1.5 && c.reframe.sample(1500).fov < 2.0);
    }
    // A group with no offset keys of its own is still a group after a load.
    {
        Project p;
        const int id =
            p.timeline()->appendClip(tmp.path() + "/clip.insv", 10000, 30.0, 1920, 960, 0);
        p.timeline()->upsertClipReframeKey(id, 1000, {0.1f, 0.0f, 0.0f, 1.0});
        p.timeline()->upsertClipReframeKey(id, 2000, {0.2f, 0.0f, 0.0f, 1.0});
        const int g = p.timeline()->addClipReframeGroup(id, {1000, 2000});
        CHECK(g > 0);
        const QString bare = tmp.path() + "/bare.orp";
        QString err;
        CHECK(p.save(bare, &err));
        Project q;
        CHECK(q.load(bare, &err));
        const ClipItem &c = q.timeline()->clipAt(0);
        const int qg = c.reframe.keys()[0].group;
        CHECK(qg > 0 && c.reframe.keys()[1].group == qg);
        // Its transform starts as one identity offset key at the group's first key.
        CHECK(c.reframe.groupOffsetKeys(qg).size() == 1);
        if (c.reframe.groupOffsetKeys(qg).size() == 1) {
            CHECK(c.reframe.groupOffsetKeys(qg)[0].timeMs == 1000);
            CHECK(c.reframe.groupOffsetKeys(qg)[0].offset.isIdentity());
        }
    }
    // Keys but no group: no "groups" written, and the older version kept.
    {
        Project p;
        const int id =
            p.timeline()->appendClip(tmp.path() + "/clip.insv", 10000, 30.0, 1920, 960, 0);
        p.timeline()->upsertClipReframeKey(id, 1000, {0.1f, 0.0f, 0.0f, 1.0});
        const QString plain = tmp.path() + "/plain.orp";
        QString err;
        CHECK(p.save(plain, &err));
        QFile f(plain);
        CHECK(f.open(QIODevice::ReadOnly));
        const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
        CHECK(doc.value("version").toInt() < Project::kKeyGroupsFormatVersion);
        const QJsonObject reframe = doc.value("timeline")
                                        .toObject()
                                        .value("clips")
                                        .toArray()
                                        .at(0)
                                        .toObject()
                                        .value("reframe")
                                        .toObject();
        CHECK(!reframe.contains("groups"));
        CHECK(!reframe.value("keys").toArray().at(0).toObject().contains("group"));
    }
}

void testWideViewJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    const QString old = tmp.path() + "/old.orp";
    writeFile(old, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 16,
        "output": {"aspect": "9:16", "width": 1080, "height": 1920, "fps": 0},
        "timeline": {"clips": [
          {"source": "clip.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "reframe": {"keys": [{"tMs": 1000, "yaw": 0.5, "pitch": 0, "roll": 0,
                                            "fovY": 1.309}]},
           "split": {"layout": "stacked", "gap": 0, "gapColor": "#000000", "panes": [
             {"keys": [{"tMs": 0, "yaw": 3.0, "pitch": 0, "roll": 0, "fovY": 1.0}]},
             {"keys": []}, {"keys": []}]}}]}})")
                       .toUtf8());
    QString err;
    const QString file = tmp.path() + "/new.orp";
    {
        Project p;
        CHECK(p.load(old, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 1 && c.panes[0].count() == 1);
        if (c.reframe.count() != 1 || c.panes[0].count() != 1)
            return;
        const ReframePose &k = c.reframe.keys()[0].pose;
        CHECK(k.fov == view::fovFor<double>(1.309f, 0.0, 1080.0 / 1920.0) && k.distortionIsAuto());
        // At d = 0 it is the same picture, to the bit.
        view::Pose rect = k;
        rect.distortion = 0.0f;
        CHECK(view::lens(rect, 1080.0 / 1920.0).fovY == 1.309f);
        // The bottom pane's key at its own aspect.
        pane::Split stacked;
        stacked.layout = pane::Layout::Stacked;
        stacked.gap = 0.0f;
        const double paneAspect = pane::rects(stacked, 1080, 1920)[1].aspect();
        const ReframePose &pk = c.panes[0].keys()[0].pose;
        CHECK(pk.fov == view::fovFor<double>(1.0f, 0.0, paneAspect));
        CHECK(paneAspect > 1080.0 / 1920.0);

        ReframePose fixed = k;
        fixed.distortion = 0.35f;
        p.timeline()->upsertClipReframeKey(c.id, 3000, fixed);
        CHECK(p.save(file, &err));
    }
    {
        QFile f(file);
        CHECK(f.open(QIODevice::ReadOnly));
        const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
        CHECK(doc.value("version").toInt() == Project::kWideViewFormatVersion);
        const QJsonArray keys = doc.value("timeline")
                                    .toObject()
                                    .value("clips")
                                    .toArray()
                                    .at(0)
                                    .toObject()
                                    .value("reframe")
                                    .toObject()
                                    .value("keys")
                                    .toArray();
        CHECK(keys.size() == 2);
        const QJsonObject k0 = keys.at(0).toObject(), k1 = keys.at(1).toObject();
        CHECK(k0.contains("diag") && !k0.contains("fovY") && !k0.contains("distortion"));
        CHECK(std::abs(k1.value("distortion").toDouble() - 0.35) < 1e-6);
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 2);
        if (c.reframe.count() != 2)
            return;
        // The diagonal round trips exactly (a double in the file).
        CHECK(c.reframe.keys()[0].pose.fov == view::fovFor<double>(1.309f, 0.0, 1080.0 / 1920.0));
        CHECK(c.reframe.keys()[0].pose.distortionIsAuto());
        CHECK(c.reframe.keys()[1].pose.distortion == 0.35f);
        CHECK(c.panes[0].keys()[0].pose.fov ==
              view::fovFor<double>(1.0f, 0.0, pane::rects(c.split, 1080, 1920)[1].aspect()));
    }
}

// Version 23: a key's distortion past 1, the globe, up to 2. Written only
// when a key (a pane's too) has one; a larger amount is held at 2 on load.
void testGlobeJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    const QString in = tmp.path() + "/in.orp";
    writeFile(in, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 23,
        "output": {"aspect": "16:9", "width": 1920, "height": 1080, "fps": 0},
        "timeline": {"clips": [
          {"source": "clip.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "reframe": {"keys": [
             {"tMs": 0, "yaw": 0, "pitch": 0, "roll": 0, "diag": 3.5, "distortion": 1.6},
             {"tMs": 1000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 3.5, "distortion": 3.0}]}}]}})")
                      .toUtf8());
    const auto version = [](const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            return -1;
        return QJsonDocument::fromJson(f.readAll()).object().value("version").toInt();
    };
    QString err;
    const QString globe = tmp.path() + "/globe.orp", plain = tmp.path() + "/plain.orp",
                  pane = tmp.path() + "/pane.orp";
    {
        Project p;
        CHECK(p.load(in, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 2);
        if (c.reframe.count() != 2)
            return;
        CHECK(c.reframe.keys()[0].pose.distortion == 1.6f);
        CHECK(c.reframe.keys()[1].pose.distortion == view::kMaxDistortion);
        CHECK(p.save(globe, &err));
        CHECK(version(globe) == Project::kViewShapeFormatVersion);

        // No globe left: the version an older build reads.
        const int id = c.id;
        ReframePose k = c.reframe.keys()[0].pose;
        k.distortion = 1.0f;
        p.timeline()->upsertClipReframeKey(id, 0, k);
        p.timeline()->upsertClipReframeKey(id, 1000, k);
        CHECK(p.save(plain, &err));
        CHECK(version(plain) < Project::kViewShapeFormatVersion);

        // A pane's globe counts too.
        k.distortion = 1.25f;
        p.timeline()->upsertClipReframeKey(id, 0, k, 1);
        CHECK(p.save(pane, &err));
        CHECK(version(pane) == Project::kViewShapeFormatVersion);
    }
    {
        Project p;
        CHECK(p.load(globe, &err));
        CHECK(p.timeline()->clipAt(0).reframe.keys()[0].pose.distortion == 1.6f);
        CHECK(p.load(pane, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.panes[0].count() == 1 && c.panes[0].keys()[0].pose.distortion == 1.25f);
    }
}

// Natural: a key's "panini", round trip, clamped on load, absent = 0;
// version 23 only while a key has it.
void testNaturalJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    const QString in = tmp.path() + "/in.orp";
    writeFile(in, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 23,
        "output": {"aspect": "16:9", "width": 1920, "height": 1080, "fps": 0},
        "timeline": {"clips": [
          {"source": "clip.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "reframe": {"keys": [
             {"tMs": 0, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8, "distortion": 1.0,
              "panini": 0.75},
             {"tMs": 1000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8, "panini": 4.0},
             {"tMs": 2000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8}]}}]}})")
                      .toUtf8());
    const auto version = [](const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            return -1;
        return QJsonDocument::fromJson(f.readAll()).object().value("version").toInt();
    };
    QString err;
    const QString natural = tmp.path() + "/natural.orp", plain = tmp.path() + "/plain.orp";
    {
        Project p;
        CHECK(p.load(in, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 3);
        if (c.reframe.count() != 3)
            return;
        CHECK(c.reframe.keys()[0].pose.panini == 0.75f);
        CHECK(c.reframe.keys()[1].pose.panini == 1.0f);
        CHECK(c.reframe.keys()[2].pose.panini == 0.0f);
        // Blended between keys.
        const float mid = c.reframe.sample(500).panini;
        CHECK(mid > 0.75f && mid < 1.0f);
        CHECK(p.save(natural, &err));
        CHECK(version(natural) == Project::kViewShapeFormatVersion);

        const int id = c.id;
        for (qint64 t : {0, 1000}) {
            ReframePose k = p.timeline()->clipAt(0).reframe.sample(t);
            k.panini = 0.0f;
            p.timeline()->upsertClipReframeKey(id, t, k);
        }
        CHECK(p.save(plain, &err));
        CHECK(version(plain) < Project::kViewShapeFormatVersion);
    }
    {
        Project p;
        CHECK(p.load(natural, &err));
        CHECK(p.timeline()->clipAt(0).reframe.keys()[0].pose.panini == 0.75f);
    }
}

// Fisheye: a key's "fisheye", round trip, clamped on load, absent = 0,
// blended between keys; version 23 only while a key has it.
void testFisheyeJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    writeFile(tmp.path() + "/clip.insv");
    const QString in = tmp.path() + "/in.orp";
    writeFile(in, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 23,
        "output": {"aspect": "16:9", "width": 1920, "height": 1080, "fps": 0},
        "timeline": {"clips": [
          {"source": "clip.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "reframe": {"keys": [
             {"tMs": 0, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8, "fisheye": 1.25},
             {"tMs": 1000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8, "fisheye": 9.0},
             {"tMs": 2000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8, "fisheye": -1.0},
             {"tMs": 3000, "yaw": 0, "pitch": 0, "roll": 0, "diag": 2.8}]}}]}})")
                      .toUtf8());
    const auto version = [](const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            return -1;
        return QJsonDocument::fromJson(f.readAll()).object().value("version").toInt();
    };
    QString err;
    const QString fish = tmp.path() + "/fish.orp", plain = tmp.path() + "/plain.orp";
    {
        Project p;
        CHECK(p.load(in, &err));
        const ClipItem &c = p.timeline()->clipAt(0);
        CHECK(c.reframe.count() == 4);
        if (c.reframe.count() != 4)
            return;
        CHECK(c.reframe.keys()[0].pose.fisheye == 1.25f);
        CHECK(c.reframe.keys()[1].pose.fisheye == view::kMaxFisheye);
        CHECK(c.reframe.keys()[2].pose.fisheye == 0.0f);
        CHECK(c.reframe.keys()[3].pose.fisheye == 0.0f);
        const float mid = c.reframe.sample(500).fisheye;
        CHECK(mid > 1.25f && mid < view::kMaxFisheye);
        CHECK(p.save(fish, &err));
        CHECK(version(fish) == Project::kViewShapeFormatVersion);

        const int id = c.id;
        for (qint64 t : {0, 1000}) {
            ReframePose k = p.timeline()->clipAt(0).reframe.sample(t);
            k.fisheye = 0.0f;
            p.timeline()->upsertClipReframeKey(id, t, k);
        }
        CHECK(p.save(plain, &err));
        CHECK(version(plain) < Project::kViewShapeFormatVersion);
    }
    {
        Project p;
        CHECK(p.load(fish, &err));
        CHECK(p.timeline()->clipAt(0).reframe.keys()[0].pose.fisheye == 1.25f);
    }
}

// A clip's video effects: saved only when there's one (format 23, clamped
// on load, an unknown effect left out), kept by a split and a duplicate,
// undone like any edit -- on a 360 clip and a flat one.
void testEffectsJson()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString insv = tmp.path() + "/ride.insv";
    const QString phone = tmp.path() + "/phone.mp4";
    writeFile(insv);
    writeFile(phone);
    const QString file = tmp.path() + "/fx.orp";
    const auto document = [&file] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                           : QJsonObject();
    };
    const auto clipJson = [&document](int i) {
        return document().value("timeline").toObject().value("clips").toArray().at(i).toObject();
    };
    QString err;
    {
        Project p;
        const int a = p.timeline()->appendClip(insv, 10000, 30.0, 7680, 3840, 0);
        const int b = p.timeline()->appendClip(phone, 8000, 30.0, 1920, 1080, 0, true);
        useOldStitcher(p);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() < Project::kEffectsFormatVersion);
        CHECK(!clipJson(0).contains("effects"));

        fx::ClipEffects e;
        e.vignette = fx::Vignette{true, -250.0f, 40.0f, 130.0f}; // clamped
        e.grain = fx::Grain{true, 40.0f, 20.0f, 150.0f};
        e.sharpen = fx::Sharpen{true, 80.0f, 400.0f, 30.0f};
        p.timeline()->setClipEffects(a, e);
        const ClipItem *ca = p.timeline()->clipById(a);
        CHECK(ca->effects.vignette && ca->effects.vignette->amount == fx::Vignette::kMinAmount &&
              ca->effects.vignette->softness == 100.0f);
        CHECK(ca->effects.grain && ca->effects.grain->size == fx::Grain::kMinSize &&
              ca->effects.grain->colour == 100.0f && ca->effects.grain->amount == 40.0f);
        CHECK(ca->effects.sharpen && ca->effects.sharpen->amount == 80.0f &&
              ca->effects.sharpen->radius == fx::Sharpen::kMaxRadius &&
              ca->effects.sharpen->threshold == fx::Sharpen::kMaxThreshold);
        e.grain.reset();
        e.sharpen.reset();
        e.vignette = fx::Vignette{false, 20.0f, 60.0f, 10.0f};
        p.timeline()->setClipEffects(b, e); // flat clips take them too
        CHECK(p.timeline()->clipById(b)->effects == e);
        // a split's halves and a duplicate keep them
        const int half = p.timeline()->splitClip(a, 5000);
        CHECK(half > 0 &&
              p.timeline()->clipById(half)->effects == p.timeline()->clipById(a)->effects);
        const int copy = p.timeline()->duplicateClip(b);
        CHECK(copy > 0 && p.timeline()->clipById(copy)->effects == e);
        CHECK(p.save(file, &err));
        CHECK(document().value("version").toInt() == Project::kEffectsFormatVersion);
        const QJsonObject v = clipJson(0).value("effects").toObject().value("vignette").toObject();
        CHECK(v.value("on").toBool() && v.value("amount").toDouble() == -100.0 &&
              v.value("size").toDouble() == 40.0 && v.value("softness").toDouble() == 100.0);
        const QJsonObject g = clipJson(0).value("effects").toObject().value("grain").toObject();
        CHECK(g.value("on").toBool() && g.value("amount").toDouble() == 40.0 &&
              g.value("size").toDouble() == 50.0 && g.value("colour").toDouble() == 100.0);
        CHECK(!clipJson(2).value("effects").toObject().contains("grain"));
        const QJsonObject s = clipJson(0).value("effects").toObject().value("sharpen").toObject();
        CHECK(s.value("on").toBool() && s.value("amount").toDouble() == 80.0 &&
              s.value("radius").toDouble() == 300.0 && s.value("threshold").toDouble() == 20.0);
        CHECK(!clipJson(2).value("effects").toObject().contains("sharpen"));
    }
    {
        Project p;
        CHECK(p.load(file, &err));
        CHECK(p.timeline()->count() == 4);
        const ClipItem &a = p.timeline()->clipAt(0);
        CHECK(a.effects.vignette && a.effects.vignette->on && a.effects.vignette->size == 40.0f);
        CHECK(a.effects.grain && a.effects.grain->amount == 40.0f &&
              a.effects.grain->colour == 100.0f);
        CHECK(a.effects.sharpen && a.effects.sharpen->on && a.effects.sharpen->amount == 80.0f &&
              a.effects.sharpen->radius == 300.0f && a.effects.sharpen->threshold == 20.0f);
        const ClipItem &b = p.timeline()->clipAt(2);
        CHECK(b.flat && b.effects.vignette && !b.effects.vignette->on &&
              b.effects.vignette->amount == 20.0f);
        // undo takes an edit back
        const int id = a.id;
        p.timeline()->setClipEffects(id, fx::ClipEffects{});
        CHECK(p.timeline()->clipAt(0).effects.isEmpty());
        p.undo();
        CHECK(p.timeline()->clipAt(0).effects.vignette.has_value());
    }
    // From a file: out-of-range values clamped, missing ones the defaults,
    // an effect this build doesn't know left out.
    const QString in = tmp.path() + "/in.orp";
    writeFile(in, QStringLiteral(R"({"format": "orbis-reframe-project", "version": 23,
        "output": {"aspect": "16:9", "width": 1920, "height": 1080, "fps": 0},
        "timeline": {"clips": [
          {"source": "ride.insv", "trimInMs": 0, "trimOutMs": 5000, "sourceDurationMs": 5000,
           "fps": 30, "effects": {"vignette": {"amount": 300, "size": -5},
                                  "grain": {"size": 900, "on": false},
                                  "sharpen": {"amount": 500, "radius": 10},
                                  "sparkle": {"amount": 1}}}]}})")
                      .toUtf8());
    {
        Project p;
        CHECK(p.load(in, &err));
        const fx::ClipEffects &e = p.timeline()->clipAt(0).effects;
        CHECK(e.vignette && e.vignette->on && e.vignette->amount == fx::Vignette::kMaxAmount &&
              e.vignette->size == 0.0f && e.vignette->softness == fx::Vignette{}.softness);
        CHECK(e.grain && !e.grain->on && e.grain->size == fx::Grain::kMaxSize &&
              e.grain->amount == fx::Grain{}.amount);
        CHECK(e.sharpen && e.sharpen->on && e.sharpen->amount == fx::Sharpen::kMaxAmount &&
              e.sharpen->radius == fx::Sharpen::kMinRadius &&
              e.sharpen->threshold == fx::Sharpen{}.threshold);
    }
}

// What the renderers get: nothing without an active vignette, and the
// falloff -- none inside `size`, the amount in full past the outer edge.
void testEffectsRender()
{
    fx::ClipEffects e;
    CHECK(!e.render().any());
    e.vignette = fx::Vignette{};
    e.vignette->amount = 0.0f;
    CHECK(!e.render().any());
    e.vignette->amount = -50.0f;
    e.vignette->on = false;
    CHECK(!e.render().any());
    e.vignette->on = true;
    e.vignette->size = 50.0f;
    e.vignette->softness = 0.0f;
    const fx::Render r = e.render();
    CHECK(r.any() && r.vignette[0] == -0.5f && r.vignette[1] == 0.5f);
    float mid[3] = {200.0f, 100.0f, 50.0f};
    fx::applyEffects(mid, 960.0f, 540.0f, 1920.0f, 1080.0f, r, 255.0f);
    CHECK(mid[0] == 200.0f && mid[1] == 100.0f && mid[2] == 50.0f);
    float corner[3] = {200.0f, 100.0f, 50.0f};
    fx::applyEffects(corner, 0.5f, 0.5f, 1920.0f, 1080.0f, r, 255.0f);
    CHECK(std::fabs(corner[0] - 100.0f) < 0.01f && std::fabs(corner[2] - 25.0f) < 0.01f);
    e.vignette->amount = 100.0f; // lightens toward white
    float light[3] = {0.2f, 0.4f, 1.0f};
    fx::applyEffects(light, 0.5f, 0.5f, 1920.0f, 1080.0f, e.render(), 1.0f);
    CHECK(std::fabs(light[0] - 1.0f) < 1e-3f && std::fabs(light[2] - 1.0f) < 1e-6f);
}

// Film grain: off at amount 0 or turned off; deterministic; zero mean and the
// spread Amount asks for in the midtones, none at black or white; new on
// every frame; the same grains at every export size (against the frame's
// height); grey unless Colour.
void testGrainRender()
{
    fx::ClipEffects e;
    e.grain = fx::Grain{true, 0.0f, 100.0f, 0.0f};
    CHECK(!e.render().any());
    e.grain->amount = 50.0f;
    e.grain->on = false;
    CHECK(!e.render().any());
    e.grain->on = true;
    fx::Render r = e.render();
    CHECK(r.any() && r.grain[0] == 0.075f && r.grain[1] == 1080.0f);
    CHECK(fx::frameAt(1000, 30.0) == 30 && fx::frameAt(1017, 30.0) == 31 &&
          fx::frameAt(-5, 30.0) == 0);

    const auto at = [](const fx::Render &fxr, float x, float y, float w, float h, float v) {
        float c[3] = {v, v, v};
        fx::applyEffects(c, x, y, w, h, fxr, 255.0f);
        return std::array<float, 3>{c[0], c[1], c[2]};
    };
    // a frame's spread in the midtones (grey 127.5: the full weight)
    r.setFrame(7);
    double sum = 0.0, sq = 0.0;
    int n = 0;
    bool grey = true;
    for (int y = 0; y < 270; ++y)
        for (int x = 0; x < 480; ++x) {
            const auto c = at(r, x + 0.5f, y + 0.5f, 1920.0f, 1080.0f, 127.5f);
            grey = grey && c[0] == c[1] && c[1] == c[2];
            sum += c[0] - 127.5;
            sq += (c[0] - 127.5) * (c[0] - 127.5);
            ++n;
        }
    const double mean = sum / n, sd = std::sqrt(sq / n - mean * mean);
    CHECK(grey && std::fabs(mean) < 0.2 && std::fabs(sd - 0.075 * 255.0) < 0.6);
    CHECK(at(r, 100.5f, 50.5f, 1920.0f, 1080.0f, 127.5f) ==
          at(r, 100.5f, 50.5f, 1920.0f, 1080.0f, 127.5f));
    // black and white untouched
    CHECK(at(r, 10.5f, 10.5f, 1920.0f, 1080.0f, 0.0f)[0] == 0.0f &&
          at(r, 10.5f, 10.5f, 1920.0f, 1080.0f, 255.0f)[0] == 255.0f);
    // another frame, other grain
    fx::Render next = r;
    next.setFrame(8);
    int same = 0;
    for (int x = 0; x < 100; ++x)
        same += at(r, x + 0.5f, 3.5f, 1920.0f, 1080.0f, 127.5f) ==
                at(next, x + 0.5f, 3.5f, 1920.0f, 1080.0f, 127.5f);
    CHECK(same < 5);
    // the same place in a 4K frame is on the same grain
    for (int x = 0; x < 50; ++x)
        CHECK(at(r, x + 0.5f, 20.5f, 1920.0f, 1080.0f, 127.5f) ==
              at(r, 2.0f * x + 1.0f, 41.0f, 3840.0f, 2160.0f, 127.5f));
    // Colour: each channel its own
    e.grain->colour = 100.0f;
    fx::Render col = e.render();
    col.setFrame(7);
    int differ = 0;
    for (int x = 0; x < 100; ++x) {
        const auto c = at(col, x + 0.5f, 3.5f, 1920.0f, 1080.0f, 127.5f);
        differ += c[0] != c[1] && c[1] != c[2];
    }
    CHECK(differ > 90);
}

// Sharpen: off at amount 0 or turned off; a flat picture unchanged; an
// edge overshoots on both sides by the amount, the colours kept; the
// threshold leaves small differences alone; the radius against the frame's
// height; taps on another label (no picture, another pane) left out.
void testSharpenRender()
{
    fx::ClipEffects e;
    e.sharpen = fx::Sharpen{true, 0.0f, 100.0f, 0.0f};
    CHECK(!e.render().any());
    e.sharpen->amount = 100.0f;
    e.sharpen->on = false;
    CHECK(!e.render().any());
    e.sharpen->on = true;
    const fx::Render r = e.render();
    CHECK(r.any() && r.sharpens() && !r.perPixel() && r.sharpen[0] == 1.0f);
    CHECK(fx::sharpenKernel(r, 1080.0f).sigma == 1.0f && fx::sharpenKernel(r, 1080.0f).taps == 3);
    CHECK(fx::sharpenKernel(r, 2160.0f).taps == 6);
    e.sharpen->radius = fx::Sharpen::kMaxRadius;
    CHECK(fx::sharpenKernel(e.render(), 4320.0f).taps == 36);
    e.sharpen->radius = 100.0f;

    const int w = 32, h = 8;
    const auto picture = [w, h](float left, float right) {
        std::vector<float> px(size_t(w) * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float *p = &px[(size_t(y) * w + x) * 3];
                const float v = x < w / 2 ? left : right;
                p[0] = v + 20.0f;
                p[1] = v;
                p[2] = v - 10.0f;
            }
        return px;
    };
    const auto row = [w](const std::vector<float> &px, int x, int k = 1) {
        return px[(size_t(3) * w + x) * 3 + k];
    };
    // flat: unchanged (but for float rounding)
    std::vector<float> flat = picture(100.0f, 100.0f);
    const std::vector<float> flatBefore = flat;
    fx::sharpen(flat.data(), 3, nullptr, w, h, 1080.0f, r, 255.0f);
    bool same = true;
    for (size_t i = 0; i < flat.size(); ++i)
        same = same && std::fabs(flat[i] - flatBefore[i]) < 1e-3f;
    CHECK(same);
    // an edge from 80 to 160: darker before it, lighter after, far away as
    // it was; red, green and blue moved alike
    std::vector<float> edge = picture(80.0f, 160.0f);
    fx::sharpen(edge.data(), 3, nullptr, w, h, 1080.0f, r, 255.0f);
    CHECK(row(edge, 15) < 70.0f && row(edge, 16) > 170.0f);
    CHECK(std::fabs(row(edge, 2) - 80.0f) < 1e-3f && std::fabs(row(edge, 29) - 160.0f) < 1e-3f);
    CHECK(std::fabs(row(edge, 15, 0) - row(edge, 15, 1) - 20.0f) < 1e-3f &&
          std::fabs(row(edge, 15, 1) - row(edge, 15, 2) - 10.0f) < 1e-3f);
    // amount 200 %: twice the overshoot
    e.sharpen->amount = 200.0f;
    std::vector<float> twice = picture(80.0f, 160.0f);
    fx::sharpen(twice.data(), 3, nullptr, w, h, 1080.0f, e.render(), 255.0f);
    CHECK(std::fabs((80.0f - row(twice, 15)) - 2.0f * (80.0f - row(edge, 15))) < 1e-2f);
    e.sharpen->amount = 100.0f;
    // the threshold: a step of 4 under a threshold of 2 % of white (5.1) is
    // left alone, one of 80 is sharpened
    e.sharpen->threshold = 2.0f;
    std::vector<float> small = picture(100.0f, 104.0f);
    const std::vector<float> smallBefore = small;
    fx::sharpen(small.data(), 3, nullptr, w, h, 1080.0f, e.render(), 255.0f);
    CHECK(small == smallBefore);
    std::vector<float> big = picture(80.0f, 160.0f);
    fx::sharpen(big.data(), 3, nullptr, w, h, 1080.0f, e.render(), 255.0f);
    CHECK(row(big, 15) < 80.0f && row(big, 15) > row(edge, 15));
    // the same edge in a frame twice as high: a blur twice as wide, so the
    // overshoot reaches twice as far
    std::vector<float> high = picture(80.0f, 160.0f);
    fx::sharpen(high.data(), 3, nullptr, w, h, 2160.0f, r, 255.0f);
    CHECK(std::fabs(row(edge, 12) - 80.0f) < 0.5f && row(high, 12) < 79.0f);
    // the edge between two labels (two panes, or picture and bars): no
    // overshoot, and a label-0 pixel stays as it was
    std::vector<uint8_t> labels(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            labels[size_t(y) * w + x] = x < w / 2 ? 1 : (x == w - 1 ? 0 : 2);
    std::vector<float> panes = picture(80.0f, 160.0f);
    const float bar = 7.0f;
    for (int y = 0; y < h; ++y)
        panes[(size_t(y) * w + w - 1) * 3 + 1] = bar;
    fx::sharpen(panes.data(), 3, labels.data(), w, h, 1080.0f, r, 255.0f);
    CHECK(std::fabs(row(panes, 15) - 80.0f) < 1e-3f && std::fabs(row(panes, 16) - 160.0f) < 1e-3f);
    CHECK(std::fabs(row(panes, w - 2) - 160.0f) < 1e-3f && row(panes, w - 1) == bar);
    // white stays in range
    std::vector<float> bright = picture(80.0f, 230.0f);
    fx::sharpen(bright.data(), 3, nullptr, w, h, 1080.0f, r, 255.0f);
    CHECK(row(bright, 16, 0) == 255.0f && row(bright, 15, 2) >= 0.0f);
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv); // Project's timers want one (never run here)
    testProjectJson();
    testDamagedProjectRefused();
    testUnknownTrackKeepsLinks();
    testProjectUndoRedo();
    testExportBitrate();
    testProjectConvertSound();
    testProjectTracksJson();
    testProjectVideoTracksJson();
    testMediaPool();
    testTakeFiles();
    testResetWithClipKeepsFiles();
    testResetWithClipTrimmed();
    testRecordingParts();
    testProjectFolder();
    testRenameWithRecovery();
    testDuplicateAtOnce();
    testChangeCount();
    testAutosave();
    testMeasurementsWritten();
    testMeasurementsSurviveUndo();
    testRecoveryOfSave();
    testProjectLock();
    testOldSeamMeasurement();
    testLensColourMethod();
    testProjectLibrary();
    testProjectSummary();
    testFlatClipJson();
    testClipStitchJson();
    testMarksJson();
    testMediaMarks();
    testFileStitch();
    testFileSettings();
    testMediaClips();
    testClipMadeFromMediaClip();
    testFileMeasured();
    testLensCalibrationJson();
    testLensCalibrationStore();
    testPlateScansInUse();
    testTitleJson();
    testGaugeJson();
    testTransitionJson();
    testLutJson();
    testLookJson();
    testSplitJson();
    testWideViewJson();
    testKeyGroupJson();
    testSmoothEaseJson();
    testGlobeJson();
    testNaturalJson();
    testFisheyeJson();
    testEffectsJson();
    testEffectsRender();
    testGrainRender();
    testSharpenRender();
    return modeltest::finish("project_test");
}
