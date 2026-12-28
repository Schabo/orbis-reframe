#include "StabilizerCache.h"

#include <algorithm>
#include <cmath>

#include <QMetaObject>

#include "ReframeExportController.h" // captureTimingFor
#include "../core/ClipItem.h"
#include "../core/Timeline.h"

namespace {

double orZero(double syncMs) { return std::isnan(syncMs) ? 0.0 : syncMs; }

} // namespace

StabilizerCache::StabilizerCache()
    : m_shared(std::make_shared<Shared>())
{
    m_pool.setMaxThreadCount(static_cast<int>(kSize));
}

StabilizerCache::~StabilizerCache()
{
    // A build hands its result to this object: none may be left running.
    for (const Built &b : m_built)
        drop(b);
    m_pool.clear();
    m_pool.waitForDone();
}

void StabilizerCache::drop(const Built &b)
{
    if (b.stop)
        b.stop->store(true, std::memory_order_relaxed);
}

void StabilizerCache::setTracks(TrackFn tracks) { m_tracks = std::move(tracks); }

void StabilizerCache::forget(const QStringList &paths)
{
    const auto gone = std::stable_partition(
        m_built.begin(), m_built.end(), [&](const Built &b) { return !paths.contains(b.path); });
    std::for_each(gone, m_built.end(), drop);
    m_built.erase(gone, m_built.end());
}

PlaybackController::StabProvider StabilizerCache::provider() const
{
    return [shared = m_shared](int clipId, qint64 sourceUs, float m[9]) {
        std::lock_guard<std::mutex> lk(shared->mx);
        const auto it = shared->clips.find(clipId);
        if (it == shared->clips.end())
            return false; // clip not built yet -- keep the current matrix
        if (!it->second) {
            const float ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            std::copy(ident, ident + 9, m);
            return true;
        }
        float r[3][3];
        it->second->correctionMatrix(sourceUs * 1e-6, r);
        std::copy(&r[0][0], &r[0][0] + 9, m);
        return true;
    };
}

const StabilizerCache::Built *StabilizerCache::find(const ClipItem &c, double syncMs) const
{
    if (c.stabilization.mode == orbiscore::StabMode::Off)
        return nullptr;
    syncMs = orZero(syncMs);
    for (const Built &b : m_built)
        if (b.path == c.sourcePath && b.config == c.stabilization && b.syncMs == syncMs)
            return &b;
    return nullptr;
}

bool StabilizerCache::ensure(const ClipItem &c, double syncMs)
{
    if (c.stabilization.mode == orbiscore::StabMode::Off || c.mediaMissing || !m_tracks)
        return false;
    if (const Built *b = find(c, syncMs)) { // most recently used goes last
        const bool ready = b->ready;
        std::rotate(m_built.begin() + (b - m_built.data()),
                    m_built.begin() + (b - m_built.data()) + 1, m_built.end());
        return !ready;
    }
    bool reading = false;
    std::shared_ptr<const orbiscore::ImuTrack> imu = m_tracks(c.sourcePath, reading);
    if (reading)
        return true; // built when it's in
    Built built;
    built.path = c.sourcePath;
    built.config = c.stabilization;
    built.syncMs = orZero(syncMs);
    built.id = ++m_nextId;
    built.stop = std::make_shared<std::atomic<bool>>(false);
    if (m_built.size() >= kSize) {
        drop(m_built.front());
        m_built.erase(m_built.begin());
    }
    m_built.push_back(built);
    // A file without a track is handed over the same way, so built() always
    // follows a true here. A stopped one hands over nothing that's kept: its
    // entry is gone.
    m_pool.start([this, id = built.id, imu = std::move(imu), config = built.config,
                  sync = built.syncMs, stop = built.stop] {
        auto stab =
            imu ? ReframeExportController::buildStabilizer(
                      *imu, config, sync, [&stop] { return stop->load(std::memory_order_relaxed); })
                : nullptr;
        if (stop->load(std::memory_order_relaxed))
            return; // no longer wanted
        QMetaObject::invokeMethod(
            this, [this, id, stab = std::move(stab)] { landed(id, stab); }, Qt::QueuedConnection);
    });
    return true;
}

void StabilizerCache::landed(quint64 id, std::shared_ptr<const orbiscore::GyroStabilizer> stab)
{
    const auto it =
        std::find_if(m_built.begin(), m_built.end(), [&](const Built &b) { return b.id == id; });
    if (it == m_built.end())
        return; // forgotten, or pushed out by newer ones, meanwhile
    it->stab = std::move(stab);
    it->ready = true;
    m_announcing = id;
    emit built();
    m_announcing = 0;
}

bool StabilizerCache::announces(const ClipItem &c, double syncMs) const
{
    const Built *b = find(c, syncMs);
    return b && b->id == m_announcing;
}

std::map<int, stitch::CaptureTiming> StabilizerCache::publish(const Timeline &timeline,
                                                              const QList<ClipItem> &others)
{
    std::unordered_map<int, std::shared_ptr<const orbiscore::GyroStabilizer>> clips;
    std::map<int, stitch::CaptureTiming> timings;
    for (int i = 0; i < timeline.count() + others.size(); ++i) {
        const ClipItem &c =
            i < timeline.count() ? timeline.clipAt(i) : others[i - timeline.count()];
        if (c.stabilization.mode == orbiscore::StabMode::Off) {
            clips.emplace(c.id, nullptr); // identity
            continue;
        }
        const Built *b = find(c, c.measured.syncAdjustMs);
        if (!b || !b->ready)
            continue; // not built yet
        clips.emplace(c.id, b->stab);
        // The capture-time correction follows the camera's own rotation, the
        // same under every stabilization setting -- so it's there whichever
        // of a file's stabilizers is built.
        if (b->stab)
            timings.emplace(c.id, ReframeExportController::captureTimingFor(b->stab));
    }
    std::lock_guard<std::mutex> lk(m_shared->mx);
    m_shared->clips = std::move(clips);
    return timings;
}

bool StabilizerCache::correctionFor(const ClipItem &c, double syncMs, qint64 sourceUs,
                                    float m[3][3]) const
{
    const Built *b = find(c, syncMs);
    if (c.stabilization.mode != orbiscore::StabMode::Off && !c.mediaMissing && (!b || !b->ready))
        return false;
    const float ident[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    std::copy(&ident[0][0], &ident[0][0] + 9, &m[0][0]);
    if (b && b->stab)
        b->stab->correctionMatrix(sourceUs * 1e-6, m);
    return true;
}
