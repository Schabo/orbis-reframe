#include "FrameViewCache.h"

#include "../core/Timeline.h"

#include <algorithm>

FrameViewCache::FrameViewCache()
    : m_shared(std::make_shared<Shared>())
{
}

void FrameViewCache::update(const Timeline &timeline, const ClipItem *source,
                            const QList<ClipItem> &others)
{
    std::map<int, Clip> clips;
    const auto copy = [&clips](const ClipItem &c) {
        clips[c.id] = {c.reframe, c.renderGrade(), c.flat ? pane::Split{} : c.split, c.panes};
    };
    for (int i = 0; i < timeline.count(); ++i)
        copy(timeline.clipAt(i));
    for (const ClipItem &c : others)
        copy(c);
    if (source)
        clips[PlaybackController::kSourceClipId] = {
            ReframeTrack{}, source->renderGrade(), pane::Split{}, {}};
    std::lock_guard<std::mutex> lk(m_shared->mx);
    m_shared->clips = std::move(clips);
    ++m_shared->version;
}

uint64_t FrameViewCache::version() const
{
    std::lock_guard<std::mutex> lk(m_shared->mx);
    return m_shared->version;
}

void FrameViewCache::keepView(int clipId)
{
    std::lock_guard<std::mutex> lk(m_shared->mx);
    m_shared->lastClipId = clipId;
}

void FrameViewCache::setDragging(bool dragging) { m_shared->dragging = dragging; }

void FrameViewCache::setActivePane(int pane) { m_shared->activePane = pane; }

PlaybackController::ViewProvider FrameViewCache::provider() const
{
    return
        [shared = m_shared](int clipId, qint64 sourceMs, EquirectViewportWindow::FrameView &view) {
            std::lock_guard<std::mutex> lk(shared->mx);
            // Even for a clip not in the copy: its grade (neutral) is as
            // current as the copy.
            view.gradeVersion = shared->version;
            const auto it = shared->clips.find(clipId);
            if (it == shared->clips.end())
                return;
            const bool clipChanged = clipId != shared->lastClipId;
            // A file previewed leaves it: back on the timeline, its clip goes on
            // with the view it was left with (MainWindow::leaveSource).
            if (clipId != PlaybackController::kSourceClipId)
                shared->lastClipId = clipId;
            const Clip &c = it->second;
            view.hasGrade = true;
            view.grade = c.grade;
            const int count = c.split.count();
            const int active = shared->activePane < count ? shared->activePane.load() : 0;
            const auto track = [&c](int pane) -> const ReframeTrack & {
                return pane > 0 ? c.panes[size_t(pane - 1)] : c.reframe;
            };
            // Every pane's view as it exports (an unkeyed one looks forward).
            view.hasPanes = true;
            view.split = c.split;
            for (int i = 0; i < count; ++i) {
                view.panePoses[i] = track(i).isEmpty() ? ReframePose{} : track(i).sample(sourceMs);
            }
            if (shared->dragging || (track(active).isEmpty() && !clipChanged))
                return;
            view.hasPose = true;
            view.pose = view.panePoses[active];
        };
}
