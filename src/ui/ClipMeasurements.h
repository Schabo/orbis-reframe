#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include <ClipSeam.h> // stitch::MeasureClipSeam
#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
#include <ClipSync.h> // stitch::MeasureClipSync
#endif

class QThread;
class QTimer;
class Project;
struct ClipItem;

// The per-source measurements run in the background: the gyro sync
// fine-tune (stitch::MeasureClipSync, only with ORBIS_REFRAME_HAVE_CLIP_SYNC),
// the seam alignment (stitch::MeasureClipSeam) and, once that is done, the
// lens colour (stitch::MeasureClipLensColour, which needs the lenses lined
// up), then the seam analysis of the clips' stretches of the source
// (stitch::AnalyseClipSeam, for the depth-aware seam: it depends on both),
// one of each kind at a time, for the files in use: the file previewed from
// the Media tab first (setPreviewPath), then the timeline's sources in
// order, the playhead's first, then the files with clips cut from them
// (MediaClip). A sync / seam / colour result goes to the
// project for the file (Project::setMeasuredSync and the rest), whose
// sourceMeasured -- and the Timeline's clipSyncChanged / clipSeamChanged
// for a file on it -- say what to rebuild; the seam analysis lands in its
// cache (stitch::SeamAnalysisFor), where every stitch of the source finds
// it, and seamAnalysed() says so. A file only previewed has no seam
// analysis: it covers clips' stretches only.
//
// They run when a clip is added or a project opened, never while playing:
// a measurement competes with playback for the GPU and shows as a hitch.
// One running when play starts is cancelled (it would stall playback its
// whole run) and starts over on the pause; the seam analysis goes on from
// where it stopped. The sync and the seam analysis stitch on the graphics
// card, so they start only while it has room for them (roomForAnother):
// beside an export, or on a card with little memory, they wait.
class ClipMeasurements : public QObject {
    Q_OBJECT

public:
    // `enabled` false (tests): nothing is ever measured.
    ClipMeasurements(Project *project, bool enabled, QObject *parent = nullptr);
    // Cancels a running measurement and waits for it.
    ~ClipMeasurements() override;

    // Another project is open, or none (the window's project switches in
    // place, the same Project): the measurements running are for the one
    // before. They're cancelled, and a result that still comes is dropped
    // -- it would land on the new project's clips of the same file, and be
    // written into its file. The new project's are measured on schedule().
    void newSession();

    // The seam alignment measurement: stitch::MeasureClipSeam, unless a
    // test puts a stand-in here to decide what it gives.
    using SeamMeasure = std::function<stitch::ClipSeamResult(
        const std::string &clipPath, int64_t trimInMs, int64_t trimOutMs,
        stitch::PreviewStitchConfig::LensGuard lensGuard,
        const stitch::LensCalibration *calibration, const std::atomic<bool> *cancel)>;
    void setSeamMeasure(SeamMeasure measure) { m_measureSeam = std::move(measure); }

#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
    // The sync measurement likewise: stitch::MeasureClipSync.
    using SyncMeasure = std::function<stitch::ClipSyncResult(
        const std::string &clipPath, int64_t trimInMs, int64_t trimOutMs,
        const std::atomic<bool> *cancel, stitch::PreviewStitchConfig::LensGuard lensGuard,
        const stitch::LensCalibration *calibration, const stitch::ImuWait &imu)>;
    void setSyncMeasure(SyncMeasure measure) { m_measureSync = std::move(measure); }
#endif
    // How often a measurement that failed because the graphics card was
    // reset is tried again, per file: not without end, in case it is what
    // hangs the card.
    static constexpr int kResetRetries = 2;

    // Where the sync measurement gets a file's IMU track: the window's one
    // background read of each file (TelemetryCache::trackWait). Unset: it
    // reads the file itself.
    using Tracks = std::function<stitch::ImuWait(const QString &clipPath)>;
    void setTracks(Tracks tracks) { m_tracks = std::move(tracks); }

    // Start whichever measurement is due next. Runs after the current event
    // (a load or add finishes first); not while playing.
    void schedule();
    // Playing: cancel the running ones. Paused: schedule() again.
    void setPlaying(bool playing);
    // Scrubbing (PlaybackController::scrubbingChanged) likewise: the GPU is
    // the scrub's.
    void setScrubbing(bool scrubbing);
    // A job needs the graphics memory (an export, ...): the measurements on
    // the GPU running now stop (the seam analysis keeps what it has done)
    // and none starts while the job runs (core::GpuJobScope).
    void yieldGpu();
    // The source under the playhead: measured first.
    void setPriorityPath(const QString &clipPath);
    // The 360 file previewed from the Media tab (empty: none): measured
    // before any other, once it has been shown for kPreviewDelayMs, so
    // clicking through the Media tab starts nothing. Another file, or none,
    // in its place cancels what runs for the one before if nothing else
    // needs it (it isn't on the timeline and has no clips); what's needed
    // goes on.
    void setPreviewPath(const QString &clipPath);
    static constexpr int kPreviewDelayMs = 3000;
    // A source's lens-guard setting changed: its seam and colour
    // measurements, if they failed, may work under the new one.
    void forgetSeamFailure(const QString &clipPath)
    {
        m_seamFailed.remove(clipPath);
        m_colourFailed.remove(clipPath);
        m_analysisFailed.remove(clipPath);
        m_analysisResets.remove(clipPath);
    }
    // These files were replaced in place or are back after they were gone:
    // a measurement that failed on what was there may work now.
    void forgetFailures(const QStringList &clipPaths)
    {
        for (const QString &p : clipPaths) {
            m_syncFailed.remove(p);
            m_seamFailed.remove(p);
            m_colourFailed.remove(p);
            m_analysisFailed.remove(p);
            m_syncResets.remove(p);
            m_analysisResets.remove(p);
        }
    }

    // The Stabilization / Stitching panels' status lines for clip `c` (null =
    // none): measured, measuring, failed, or empty.
    QString syncStatus(const ClipItem *c) const;
    // The Stitching panel's one line for the seam alignment and the lens
    // colour together; `details` (optional) gets the measured figures, for
    // its tooltip.
    QString stitchStatus(const ClipItem *c, QString *details = nullptr) const;

signals:
    // A measurement started or finished: the status lines changed.
    void statusChanged();
    // More of `clipPath`'s seam analysis is done (a pass finished or stopped).
    void seamAnalysed(const QString &clipPath);
    // A measurement on the GPU is waiting for graphics memory: playback may
    // give back what its idle clips hold (PlaybackController::makeGpuRoom).
    void gpuRoomWanted();

private:
    void maybeMeasureSync(const QString &clipPath);
    void maybeMeasureSeam(const QString &clipPath);
    void maybeMeasureColour(const QString &clipPath);
    void maybeAnalyseSeam(const QString &clipPath);
    // A measurement on the GPU (the sync, the seam analysis) may start: no
    // job on the GPU runs (core::gpuJobRunning), and the graphics card has room for one more clip
    // (core::clipGpuBytes) beside its margin -- without a budget from the
    // driver, when neither runs. Else asks for room (gpuRoomWanted, not
    // during a job) and schedules again shortly.
    bool roomForAnother();
    bool m_roomRetry = false; // roomForAnother's schedule() pending
    Tracks m_tracks;
    // What `clipPath` is measured as: its first main-track clip, if its file
    // is there; else, for the file previewed once it's due, the whole file
    // with its own stitch settings and measured values. None for a flat
    // video or a file that isn't there.
    std::optional<ClipItem> measurableClip(const QString &clipPath) const;
    // Stop what runs for `clipPath` (it gives no result, and no failure).
    void cancelFor(const QString &clipPath);
    static bool usesOldStitcher(const ClipItem &c);
    // Why a measurement failed, in plain words for the status lines; the
    // technical text goes to the log. `seam`: the seam's, else the sync's.
    static QString failureText(stitch::MeasureFailure why, bool seam);

    Project *m_project;
    bool m_enabled;
    bool m_playing = false;
    bool m_scrubbing = false;
    bool m_queued = false; // schedule() already pending
    // newSession()'s count: a job's result is taken only in the session it
    // started in.
    int m_session = 0;
    // A job's thread, started; a child of this, so one still there when
    // this goes is deleted with it (after the destructor has waited for it).
    QThread *startJob(QThread *thread);
    // A measurement of `clipPath` failed because the graphics card was
    // reset: whether it's to run again (the schedule() after it starts it)
    // rather than be kept as failed. Counts in `resets`.
    static bool againAfterReset(const QString &clipPath, QHash<QString, int> &resets);

#ifdef ORBIS_REFRAME_HAVE_CLIP_SYNC
    SyncMeasure m_measureSync = stitch::MeasureClipSync;
#endif
    QThread *m_syncThread = nullptr;
    QString m_syncMeasuringPath;
    std::atomic<bool> m_syncCancel{false};
    // Sources that gave no result this session, with why, for the panel:
    // each its own, two clips can fail differently.
    QHash<QString, stitch::MeasureFailure> m_syncFailed;
    QHash<QString, int> m_syncResets; // againAfterReset

    SeamMeasure m_measureSeam = stitch::MeasureClipSeam;
    QThread *m_seamThread = nullptr;
    QString m_seamMeasuringPath;
    std::atomic<bool> m_seamCancel{false};
    QHash<QString, stitch::MeasureFailure> m_seamFailed; // as m_syncFailed

    QThread *m_colourThread = nullptr;
    QString m_colourMeasuringPath;
    std::atomic<bool> m_colourCancel{false};
    QHash<QString, stitch::MeasureFailure> m_colourFailed; // as m_syncFailed

    QThread *m_analysisThread = nullptr;
    QString m_analysisPath;
    std::atomic<bool> m_analysisCancel{false};
    std::atomic<int> m_analysisPermille{0};   // its progress
    QHash<QString, QString> m_analysisFailed; // the technical reason, for the log
    QHash<QString, int> m_analysisResets;     // againAfterReset
    QString m_priorityPath;
    QString m_previewPath;
    bool m_previewDue = false; // shown for kPreviewDelayMs
    QTimer *m_previewDelay = nullptr;
};
