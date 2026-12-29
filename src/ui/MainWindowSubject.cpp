// MainWindow's Track subject (Reframe panel): arming the viewport box,
// running the tracker, and writing the resulting reframe keys. Declarations
// stay in MainWindow.h.

#include "MainWindow.h"

#include <QMessageBox>
#include <QMetaObject>

#include <numbers>

#include "../core/Log.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"
#include "EditToolbar.h"
#include "ExportRunner.h"
#include "PlaybackController.h"
#include "ReframeExportController.h"
#include "panels/ReframePanel.h"
#include "panels/SplitScreenPanel.h"
#ifdef ORBIS_REFRAME_HAVE_TRACKING
#include "SubjectTrackController.h" // + track::seedFromViewBox, reduceToKeys
#endif

bool MainWindow::trackingRunning() const
{
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    return m_tracker && m_tracker->running();
#else
    return false;
#endif
}

void MainWindow::setTrackSelecting(bool on)
{
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    if (on && !clipSelected()) {
        if (refuseInClipMode(tr("A subject is tracked on a clip: select one, or start one with I")))
            return;
        leaveSource(); // the box goes on the timeline's picture
    }
    if (on && m_plateSelecting)
        setPlateSelecting(false);
    const ClipItem *playing = playheadClip();
    if (on && (!playing || playing->flat || trackingRunning() || m_exports->exporting()))
        on = false; // a flat clip isn't reframed: nothing to track with
    m_trackSelecting = on;
    m_reframePanel->setTrackSelecting(on);
    m_viewport->SetBoxSelectMode(on);
    if (on) {
        // A still frame to draw on.
        QMetaObject::invokeMethod(m_controller, &PlaybackController::pause);
        m_viewport->ClearMarker();
        m_viewport->requestActivate(); // so Esc reaches it
        m_editToolbar->showNotice(tr("Drag a box around the subject to track (Esc cancels)."),
                                  true);
    } else {
        if (!trackingRunning())
            m_viewport->ClearMarker();
        m_editToolbar->showNotice(QString());
    }
#else
    Q_UNUSED(on);
#endif
}

void MainWindow::startSubjectTracking(const QRectF &box)
{
#ifdef ORBIS_REFRAME_HAVE_TRACKING
    m_trackSelecting = false;
    m_reframePanel->setTrackSelecting(false);
    const ClipItem *c = playheadClip();
    if (!c || trackingRunning() || m_exports->exporting()) {
        m_viewport->ClearMarker();
        return;
    }
    const qint64 from = playheadSourceMs(), to = c->trimOutMs;
    if (to - from < 500) {
        m_viewport->ClearMarker();
        m_editToolbar->showNotice(tr("Too close to the end of the clip to track."));
        return;
    }

    // The box -> the subject's direction and angular size, in the stabilized
    // frame the reframe keys live in (the viewport's pose is applied before
    // the stab matrix, so the pose alone maps the box).
    // The active pane's: the box is drawn in it, its view is what the
    // tracker steers.
    const float aspect = m_viewport->ViewAspect();
    const view::Pose shown = m_viewport->Pose();
    const ReframePose look = shown;
    SubjectTrackController::Run run;
    subjecttrack::Request &req = run.req;
    const view::Lens lens = view::lens(shown, aspect);
    req.seed = track::seedFromViewBox(box.x(), box.y(), box.width(), box.height(), shown.yaw,
                                      shown.pitch, shown.roll, lens.fovY, lens.distortion, aspect,
                                      lens.panini, lens.fisheye);
    ReframeExportController::ClipJob job = exportJobFor(*c); // the stab, as exported
    req.clipPath = c->sourcePath.toStdString();
    req.fromMs = from;
    req.toMs = to;
    req.fps = c->fps;
    run.buildStab = [job](const std::function<bool(double)> &progress) mutable {
        job.buildStab(progress); // on the run's thread: the motion data may still be read
        return job.stab;
    };
    req.seamCorrection = job.seamCorrection;
    req.lensColour = job.lensColour;
    req.blur = job.blur;
    req.lensGuard = job.lensGuard;
    req.lensCalibration = job.lensCalibration;
    run.clipId = c->id;
    run.pane = paneOf(*c);
    run.look = look;
    run.aspect = aspect;

    // It plays what it tracks in the viewport instead: pause playback, which
    // would push frames too (and its own NativeStitchSource would contend).
    QMetaObject::invokeMethod(m_controller, &PlaybackController::pause);
    // ... and give it room on the graphics card for that stitch.
    makeGpuRoomForJob();
    m_tracker->start(run);
    m_reframePanel->setTrackRunning(true);
    m_splitScreenPanel->setEditable(false);
    m_reframePanel->setTrackStatus(tr("Starting…"));
    m_editToolbar->showNotice(tr("Tracking. Space, Esc or Stop tracking ends it."), true);
    updateScreenshotEnabled();
#else
    Q_UNUSED(box);
#endif
}

#ifdef ORBIS_REFRAME_HAVE_TRACKING
void MainWindow::finishSubjectTracking(const subjecttrack::Result &r)
{
    const SubjectTrackController::Run &run = m_tracker->run();
    const int clipId = run.clipId;
    const qint64 from = run.req.fromMs;
    const ReframePose look = run.look;
    m_reframePanel->setTrackRunning(false);
    m_splitScreenPanel->setEditable(true);
    updateScreenshotEnabled();
    core::log::Info("[track] %zu frames, tracker %.1f fps%s%s\n", r.samples.size(), r.fpsAchieved,
                    r.endedLost ? ", ended lost" : "", r.stopped ? ", stopped" : "");

    // Back to normal playback at the last frame tracked -- where to
    // track on from.
    auto settle = [this, clipId](qint64 sourceMs) { goToClip(clipId, sourceMs); };
    if (!r.error.empty()) {
        m_editToolbar->showNotice(QString());
        settle(from);
        QMessageBox::warning(this, tr("Track subject"),
                             tr("Tracking failed: %1").arg(QString::fromStdString(r.error)));
        return;
    }
    if (r.samples.size() < 2) {
        settle(from);
        m_editToolbar->showNotice(
            tr("Lost the subject straight away. Try again with a box that fits it closely."));
        return;
    }
    const std::vector<track::PathKey> keys = track::reduceToKeys(r.samples, run.req.fps);
    // A run that starts inside a group writes into that group, whose offset
    // keys stay: the framing the user set survives a re-track. The tracker
    // steers by world directions, so the keys go into the un-offset path (the
    // look's offset taken off) and the group's offset goes back on top when
    // the track is sampled.
    const std::optional<ClipItem> clip = clipAnywhere(clipId);
    const int keep = clip ? clip->paneTrack(run.pane).groupAt(from) : 0;
    const ReframePose baseLook =
        keep > 0 ? withoutGroupOffset(look, clip->paneTrack(run.pane).groupOffsetAt(keep, from))
                 : look;
    // The tracker's yaw and pitch are a direction's, within the poles. A view
    // drawn over the top keeps its own form, turned back over (see
    // view::withinPoles), or the move from the key before would flip it.
    const bool over = view::overTheTop(baseLook.pitch);
    constexpr float kPi = std::numbers::pi_v<float>;
    QList<ReframeKey> list;
    for (const track::PathKey &k : keys) {
        ReframePose p = baseLook;
        p.yaw = over ? float(k.yaw) + kPi : float(k.yaw);
        p.pitch = over ? kPi - float(k.pitch) : float(k.pitch);
        list.append(
            ReframeKey{k.tMs, p, keytrack::Ease::Smooth}); // what reduceToKeys chose them for
    }
    const qint64 until = r.samples.back().tMs;
    editClipAnywhere(clipId, [&](Timeline &t) { // one undo step
        t.replaceClipReframeSpan(clipId, from, until, list, run.pane,
                                 keep > 0 ? keep : ReframeTrack::kNewGroup);
    });
    settle(until);
    const QString secs = QString::number((until - from) / 1000.0, 'f', 1);
    if (r.endedLost)
        m_editToolbar->showNotice(
            tr("Tracked %1 s (%2 keyframes), up to where the subject was last seen -- "
               "the playhead is there to track on from.")
                .arg(secs)
                .arg(list.size()),
            true);
    else
        m_editToolbar->showNotice(tr("Tracked %1 s (%2 keyframes).").arg(secs).arg(list.size()));
}
#endif
