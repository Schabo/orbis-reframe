#pragma once

#include <array>
#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "PlaybackController.h" // PlaybackController::ViewProvider

#include "../core/ClipItem.h"
#include "../core/ReframeTrack.h"

class Timeline;

// Each main-track clip's reframe paths, split and colour grade, copied for
// the playback thread: provider() gives a presented frame the view of its
// own clip at its own source time -- a split clip's every pane -- and that
// clip's grade, so they change with the picture at a cut
// (EquirectViewportWindow::FrameView). MainWindow
// refreshes the copy whenever a clip's path or grade, or the clips, change.
class FrameViewCache {
public:
    FrameViewCache();

    // GUI thread: copy every main-track clip's path and grade, and the grade
    // of `source`, the 360 file previewed from the Media tab (its id
    // PlaybackController::kSourceClipId), if any: only its grade -- its view
    // is the user's, in one pane. `clips`, played beside the timeline (clip
    // mode's), are copied like its own; their ids are none of its.
    void update(const Timeline &timeline, const ClipItem *source = nullptr,
                const QList<ClipItem> &clips = {});
    // The next frame of clip `clipId` isn't the first after another clip's:
    // without keys, it keeps the view it's shown with (see provider()).
    void keepView(int clipId);
    // How many updates the copy has had: a presented frame's grade carries
    // the count it was read at (FrameView::gradeVersion), and so does a
    // grade MainWindow sets on the viewport directly
    // (EquirectViewportWindow::SetColorGrade), so that a frame read before
    // the last change can't put the old grade back.
    uint64_t version() const;
    // While the user drags the view, frames leave it alone (a clip with
    // keys would otherwise pull it back every frame).
    void setDragging(bool dragging);
    // The pane a split clip's frames give the viewport's own pose (the one
    // the user steers, EquirectViewportWindow::SetActivePane).
    void setActivePane(int pane);

    // For PlaybackController::setViewProvider. A clip without keys keeps
    // the view as it is (free look), except that its first frame after
    // another clip's starts at the forward view it exports with -- a view
    // carried over from the clip before would show it as it never exports.
    // One not in the copy keeps both. Of a split clip, the active pane's
    // view is the viewport's own pose (free look when that pane has no
    // keys); the other panes show what they export.
    PlaybackController::ViewProvider provider() const;

private:
    struct Clip {
        ReframeTrack reframe;
        color::Grade grade;
        pane::Split split;
        std::array<ReframeTrack, pane::kMaxPanes - 1> panes; // ClipItem::panes
    };
    struct Shared {
        std::mutex mx;
        std::map<int, Clip> clips; // by ClipItem::id
        int lastClipId = 0;        // the clip of the frame asked for last
        uint64_t version = 0;      // update()s so far, under mx
        std::atomic<bool> dragging{false};
        std::atomic<int> activePane{0};
    };
    std::shared_ptr<Shared> m_shared;
};
