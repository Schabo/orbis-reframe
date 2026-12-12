#include "TelemetryCache.h"

#include <QElapsedTimer>
#include <QMetaObject>

#include <algorithm>
#include <chrono>

struct TelemetryCache::Job {
    QString path;
    quint64 id = 0;
    std::shared_ptr<std::promise<Readings>> promise;
    std::shared_ptr<std::promise<Track>> imuPromise;
    std::shared_ptr<std::atomic<double>> progress;

    // Nothing read: whoever waits gets nothing (the cache going).
    void callOff(const Readings &r = {}) const
    {
        imuPromise->set_value(r.imu);
        promise->set_value(r);
    }
};

struct TelemetryCache::Core {
    ReadFn read;
    mutable std::mutex mx;
    std::condition_variable wake; // a job queued, or stopping
    QHash<QString, Entry> entries;
    std::deque<Job> queue;
    QStringList tracks; // whose IMU track is kept, least recently used first
    quint64 nextId = 0;
    std::atomic<bool> stopping{false};

    template <typename T> static bool done(const std::shared_future<T> &f)
    {
        return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    template <typename T> static std::shared_future<T> readyWith(T value)
    {
        std::promise<T> p;
        p.set_value(std::move(value));
        return p.get_future().share();
    }

    // The entry for `path`, its read queued if there was none -- or, with
    // `wantTrack`, if its track was dropped. `mx` held.
    Entry &entry(const QString &path, bool wantTrack)
    {
        const auto it = entries.find(path);
        if (it != entries.end() && !(wantTrack && it->trackDropped))
            return *it;
        Entry e;
        if (it != entries.end())
            e.before = it->result.get(); // dropped, so read
        Job job;
        job.path = path;
        job.id = e.id = ++nextId;
        job.promise = std::make_shared<std::promise<Readings>>();
        job.imuPromise = std::make_shared<std::promise<Track>>();
        job.progress = e.progress = std::make_shared<std::atomic<double>>(0.0);
        e.result = job.promise->get_future().share();
        e.imu = job.imuPromise->get_future().share();
        if (stopping)
            job.callOff(e.before);
        else
            queue.push_back(std::move(job));
        wake.notify_one();
        return *entries.insert(path, std::move(e));
    }

    // `path` waits ahead of the others. `mx` held.
    void first(const QString &path)
    {
        const auto it =
            std::find_if(queue.begin(), queue.end(), [&](const Job &j) { return j.path == path; });
        if (it != queue.end() && it != queue.begin()) {
            Job j = std::move(*it);
            queue.erase(it);
            queue.push_front(std::move(j));
        }
    }

    // The entry's track let go: its GPS and motion kept, the track read
    // again when asked for. Only once all of it is in. `mx` held.
    static void dropTrack(Entry &e)
    {
        if (!done(e.result))
            return;
        Readings r = e.result.get();
        r.imu.reset();
        e.result = readyWith(std::move(r));
        e.imu = readyWith(Track());
        e.trackDropped = true;
        e.trackWanted = false;
    }

    // `path`'s track was used: kept longest. Past kTracks the least recently
    // used one is dropped. `mx` held.
    void used(const QString &path)
    {
        tracks.removeAll(path);
        tracks.append(path);
        while (tracks.size() > kTracks) {
            const auto it = entries.find(tracks.takeFirst());
            if (it != entries.end())
                dropTrack(*it);
        }
    }
};

TelemetryCache::TelemetryCache(ReadFn read, QObject *parent)
    : QObject(parent)
    , m_core(std::make_shared<Core>())
{
    m_core->read = read ? std::move(read)
                        : ReadFn([](const std::string &path, const camera::ReadProgress &progress,
                                    const camera::ImuRead &imuRead) {
                              return camera::ReadClipTelemetry(path, progress, imuRead);
                          });
    m_thread = std::thread([this] { work(); });
}

TelemetryCache::~TelemetryCache()
{
    {
        std::lock_guard lk(m_core->mx);
        m_core->stopping = true; // a running read's progress asks it to stop
        for (const Job &j : m_core->queue)
            j.callOff();
        m_core->queue.clear();
    }
    m_core->wake.notify_all();
    m_thread.join();
}

void TelemetryCache::work()
{
    Core &core = *m_core;
    for (;;) {
        Job job;
        {
            std::unique_lock lk(core.mx);
            core.wake.wait(lk, [&] { return core.stopping || !core.queue.empty(); });
            if (core.stopping)
                return;
            job = std::move(core.queue.front());
            core.queue.pop_front();
        }
        // Progress at most every 100 ms: each is a hop to the GUI thread.
        QElapsedTimer since;
        since.start();
        const camera::ReadProgress progress = [&](double f) {
            job.progress->store(f);
            if (since.elapsed() >= 100) {
                since.restart();
                QMetaObject::invokeMethod(
                    this, [this, path = job.path, f] { emit this->progress(path, f); },
                    Qt::QueuedConnection);
            }
            return !core.stopping;
        };
        // Announced on the GUI thread unless the file was forgotten
        // meanwhile.
        const auto announce = [this, &job](void (TelemetryCache::*signal)(const QString &)) {
            QMetaObject::invokeMethod(
                this,
                [this, signal, path = job.path, id = job.id] {
                    {
                        std::lock_guard lk(m_core->mx);
                        const auto it = m_core->entries.constFind(path);
                        if (it == m_core->entries.constEnd() || it->id != id)
                            return; // forgotten meanwhile
                    }
                    emit(this->*signal)(path);
                },
                Qt::QueuedConnection);
        };
        // The track to whoever waits for it as soon as it's read; the
        // motion is worked out from it after.
        bool handedOver = false;
        const camera::ImuRead imuRead = [&](const Track &imu) {
            if (handedOver)
                return;
            handedOver = true;
            job.progress->store(1.0);
            {
                std::lock_guard lk(core.mx);
                job.imuPromise->set_value(imu);
                const auto it = core.entries.find(job.path);
                if (imu && it != core.entries.end() && it->id == job.id && it->trackWanted)
                    core.used(job.path);
            }
            announce(&TelemetryCache::trackReady);
        };
        camera::ClipTelemetry t = core.read(job.path.toStdString(), progress, imuRead);
        imuRead(t.imu); // a reader that didn't hand it over
        Readings r;
        if (t.gps) {
            auto gps = std::make_shared<const Telemetry>(*t.gps);
            if (!gps->isEmpty())
                r.gps = std::move(gps);
        }
        if (!t.motion.empty())
            r.motion = std::make_shared<const MotionTelemetry>(std::move(t.motion));
        r.imu = std::move(t.imu);
        {
            std::lock_guard lk(core.mx);
            job.promise->set_value(r);
            const auto it = core.entries.find(job.path);
            if (it != core.entries.end() && it->id == job.id) {
                it->before = {};
                // Nobody asked for the track: not kept.
                if (r.imu && !it->trackWanted)
                    Core::dropTrack(*it);
            }
        }
        announce(&TelemetryCache::ready);
    }
}

TelemetryCache::Readings TelemetryCache::readings(const QString &path)
{
    if (path.isEmpty())
        return {};
    std::lock_guard lk(m_core->mx);
    const Entry &e = m_core->entry(path, false);
    return Core::done(e.result) ? e.result.get() : e.before;
}

TelemetryCache::Readings TelemetryCache::await(const QString &path)
{
    if (path.isEmpty())
        return {};
    std::shared_future<Readings> f;
    {
        std::lock_guard lk(m_core->mx);
        f = m_core->entry(path, false).result;
        m_core->first(path);
    }
    return f.get();
}

std::shared_ptr<const orbiscore::ImuTrack> TelemetryCache::track(const QString &path)
{
    if (path.isEmpty())
        return nullptr;
    std::lock_guard lk(m_core->mx);
    Entry &e = m_core->entry(path, true);
    e.trackWanted = true;
    if (!Core::done(e.imu))
        return nullptr;
    Track imu = e.imu.get();
    if (imu)
        m_core->used(path);
    return imu;
}

TelemetryCache::TrackWait TelemetryCache::trackWait(const QString &path) const
{
    return [weak = std::weak_ptr<Core>(m_core), path](
               const camera::ReadProgress &progress) -> std::shared_ptr<const orbiscore::ImuTrack> {
        const std::shared_ptr<Core> core = weak.lock();
        if (!core || path.isEmpty())
            return nullptr;
        std::shared_future<Track> f;
        std::shared_ptr<std::atomic<double>> done;
        {
            std::lock_guard lk(core->mx);
            if (core->stopping)
                return nullptr;
            Entry &e = core->entry(path, true);
            e.trackWanted = true;
            f = e.imu;
            done = e.progress;
            core->first(path); // someone's waiting for it
        }
        while (f.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
            if (progress && !progress(done->load()))
                return nullptr;
        Track imu = f.get();
        if (imu) {
            std::lock_guard lk(core->mx);
            core->used(path);
        }
        return imu;
    };
}

void TelemetryCache::readFirst(const QString &path)
{
    std::lock_guard lk(m_core->mx);
    m_core->first(path);
}

bool TelemetryCache::pending(const QString &path) const
{
    std::lock_guard lk(m_core->mx);
    const auto it = m_core->entries.constFind(path);
    return it != m_core->entries.constEnd() && !Core::done(it->result);
}

bool TelemetryCache::trackPending(const QString &path) const
{
    std::lock_guard lk(m_core->mx);
    const auto it = m_core->entries.constFind(path);
    return it != m_core->entries.constEnd() && !Core::done(it->imu);
}

double TelemetryCache::progressOf(const QString &path) const
{
    std::lock_guard lk(m_core->mx);
    const auto it = m_core->entries.constFind(path);
    if (it == m_core->entries.constEnd())
        return 0.0;
    return Core::done(it->imu) ? 1.0 : it->progress->load();
}

void TelemetryCache::forget(const QStringList &paths)
{
    std::lock_guard lk(m_core->mx);
    for (const QString &p : paths) {
        m_core->tracks.removeAll(p);
        // A read still waiting its turn hasn't opened the file yet, so it
        // reads it as it is now: kept, and whoever waits for it (an export
        // about to stabilize the clip) gets that read. Only what it gave
        // before, of the old file, goes. One under way finishes, and isn't
        // kept.
        const bool queued = std::any_of(m_core->queue.begin(), m_core->queue.end(),
                                        [&](const Job &j) { return j.path == p; });
        const auto it = m_core->entries.find(p);
        if (queued && it != m_core->entries.end())
            it->before = {};
        else
            m_core->entries.remove(p);
    }
}
