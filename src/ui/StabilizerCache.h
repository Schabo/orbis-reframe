#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include <atomic>
#include <functional>

#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <orbis-core/metadata/Imu.h>        // orbiscore::ImuTrack
#include <orbis-core/stab/GyroStabilizer.h> // orbiscore::GyroStabilizer / StabConfig
#include <IStitchSource.h>                  // stitch::CaptureTiming

#include "PlaybackController.h" // PlaybackController::StabProvider

#include "../core/ClipItem.h"

class Timeline;

// Native gyro stabilization, per clip (ClipItem::stabilization), for the
// preview. Built stabilizers are kept per source file + setting + sync
// fine-tune, so clips cut from one file with the same setting share one;
// MainWindow builds the clip under the playhead and the next one ahead.
// A build runs on a thread of the cache's own -- a long take's track is
// hundreds of thousands of samples, a few hundred ms to smooth, which would
// stop the window -- and is handed over on the GUI thread (built()); until
// then the clip has none, and playback keeps the current matrix. A build no
// longer wanted (its file forgotten, its entry pushed out, the cache going)
// is stopped.
// Presented frames get their matrix through provider() (per frame, by the
// frame's clip, at its own source time, on the playback thread), the stitch
// its capture-time correction from publish()'s timings; the cache itself
// also serves the paused / settings-changed refresh (correctionFor()).
//
// The IMU tracks come from setTracks(): the window's background reads
// (TelemetryCache), since a GoPro take in chapters on a memory card takes
// seconds to read. Until a clip's track is in, the clip isn't built
// (playback keeps the current matrix) and the caller ensures again when it
// is.
class StabilizerCache : public QObject {
    Q_OBJECT

public:
    StabilizerCache();
    ~StabilizerCache() override; // stops the builds under way, and waits for them

    // A file's IMU track, or null with `reading` set while it's being read
    // (null alone: it has none).
    using TrackFn = std::function<std::shared_ptr<const orbiscore::ImuTrack>(const QString &path,
                                                                             bool &reading)>;
    // Until it's set, nothing is built.
    void setTracks(TrackFn tracks);
    // Build these files' stabilizers again when next ensured: replaced in
    // place, or relinked.
    void forget(const QStringList &paths);

    // Whether the stitch has the capture-time correction for `c` (its
    // stabilization on) -- as publish() hands it to playback and the export
    // builds it. A plate scan / followed plate is found in that stitch.
    static bool captureTimingOn(const ClipItem &c)
    {
        return c.stabilization.mode != orbiscore::StabMode::Off;
    }

    // For PlaybackController::setStabilizationProvider: a clip that publish()
    // hasn't seen built yet keeps the viewport's current matrix.
    PlaybackController::StabProvider provider() const;

    // Start building clip `c`'s stabilizer (its source's IMU track under its
    // own stabilization setting and the source's sync fine-tune `syncMs`, NaN
    // = none), unless one is there or under way already, or the clip's
    // stabilization is Off or its file missing. While its track is read
    // (setTracks), nothing: the caller ensures again when it's in. Returns
    // whether the stabilizer is still to come -- under way, or its track
    // being read; built() says when it's in, and the caller then publishes.
    bool ensure(const ClipItem &c, double syncMs);
    // Hand every timeline clip's built stabilizer to provider(); returns
    // their capture-time corrections for PlaybackController::setCaptureTimings.
    // `others` (by their own ids) too: what plays beside the timeline -- a
    // file previewed from the Media tab, as the clip it would be on the
    // timeline, or a clip of it. Call after the cache or the clips change.
    std::map<int, stitch::CaptureTiming> publish(const Timeline &timeline,
                                                 const QList<ClipItem> &others = {});
    // Clip `c`'s correction at `sourceUs` (its exact source time, us) into
    // `m`; identity when its stabilization is Off or its file has no IMU
    // track. False, `m` untouched, while its stabilizer isn't built.
    bool correctionFor(const ClipItem &c, double syncMs, qint64 sourceUs, float m[3][3]) const;

    // In a built() handler: whether the stabilizer built is clip `c`'s.
    bool announces(const ClipItem &c, double syncMs) const;

signals:
    // A stabilizer is built: publish() hands it to playback.
    void built();

private:
    struct Built {
        QString path;
        orbiscore::StabConfig config;
        double syncMs = 0.0;
        quint64 id = 0;     // which build, so one forgotten meanwhile isn't kept
        bool ready = false; // built; until then on the pool
        std::shared_ptr<std::atomic<bool>> stop;               // set: the build under way ends
        std::shared_ptr<const orbiscore::GyroStabilizer> stab; // null: no IMU track
    };
    static constexpr size_t kSize = 4;
    std::vector<Built> m_built; // least recently used first
    TrackFn m_tracks;
    quint64 m_nextId = 0;
    quint64 m_announcing = 0; // the build built() is about
    // As many threads as entries: the clip on screen's build never waits
    // behind another's.
    QThreadPool m_pool;
    // The entry for clip `c`, built or under way, or null (stabilization Off,
    // or not asked for).
    const Built *find(const ClipItem &c, double syncMs) const;
    // `b` let go: its build, if under way, is stopped.
    static void drop(const Built &b);
    // Build `id` is done, on the GUI thread.
    void landed(quint64 id, std::shared_ptr<const orbiscore::GyroStabilizer> stab);

    // What provider() reads on the playback thread: per clip id, its
    // stabilizer, or null for identity (Off, or no IMU track).
    struct Shared {
        std::mutex mx;
        std::unordered_map<int, std::shared_ptr<const orbiscore::GyroStabilizer>> clips;
    };
    std::shared_ptr<Shared> m_shared;
};
