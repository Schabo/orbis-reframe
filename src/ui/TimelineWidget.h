#pragma once

#include <QSet>
#include <QVector>
#include <QWidget>

class QLineEdit;
class QKeyEvent;
class QMimeData;
class QPainter;
class QScrollBar;
class QTimer;

#include "KeyLane.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// The timeline: a ruler, the main video track (clip blocks sized by timeline
// span, butt-joined; picture only; a transition shows as a box over its
// cut, as long as it plays) and the extra tracks below it
// in three groups, a little apart: its own sound (the stream tracks), the
// Audio group, and the overlay (video) tracks, each followed by its sound
// track. Each row has a header on the left; a playhead runs over all of them.
// A video track's own sound tracks (the main track's stream tracks, an
// overlay track's audio track) can be folded away under it.
// Everything here is in *timeline time*.
//
// Pure view. MainWindow feeds it the clips, tracks and playhead and turns its
// signals into Timeline / PlaybackController calls; the widget never touches
// the model. Interactions:
//   * click on the ruler               -> seekRequested on press (exact frame)
//   * drag on the ruler                -> then scrubRequested while it moves,
//                                        and seekRequested on release. The
//                                        ruler is the only thing that moves
//                                        the playhead; clicks on the track
//                                        rows select, they don't seek.
//   Selection:
//   * drag on empty space              -> a selection rectangle
//   * Ctrl+click / Ctrl+drag           -> flip one clip / the touched clips
//   * Shift+click                      -> the range from the last clicked clip
//   Main track:
//   * drag a clip's left/right edge    -> clipTrimIn/OutRequested (source ms)
//   * click a clip                     -> clipSelected (no seek)
//   * drag a clip body                 -> clipMoved (reorder)
//   * right-click a clip               -> split / speed / move / remove,
//                                        insert a clip before / after it,
//                                        copy / paste its colour grade or
//                                        its stabilization (or paste
//                                        either to all clips)
//   * right-click elsewhere            -> "Add clip here…" at the nearest
//                                        cut (also on an empty timeline)
//   * click the main track's header    -> fold its sound tracks away / back
//                                        -> soundCollapsedToggled (they
//                                        still play and export)
//   Audio and overlay tracks:
//   * click a clip                     -> trackClipSelected (no seek)
//   * drag a clip body                 -> trackClipMoved (any track of its
//                                        kind; snaps to the playhead, cuts,
//                                        edges).
//                                        A linked clip keeps its time: it
//                                        only changes track.
//   * drag a clip's edge               -> trackClipTrimIn/OutRequested
//   * an overlay track's triangle      -> fold its audio track away / back
//                                        -> soundCollapsedToggled
//   * header "M" box                   -> trackMuteToggled ("H" on an
//                                        overlay track: hide it). The main
//                                        track has none: its sound is on
//                                        the stream tracks under it.
//   * drag a header up / down          -> trackMoved (reorder, within its
//                                        group; an overlay track takes its
//                                        audio track along, which can't be
//                                        dragged on its own)
//   * double-click a header            -> rename in place: Enter commits,
//                                        Escape cancels -> trackRenameRequested
//   * right-click                      -> split a clip here / remove it /
//                                        put an overlay's sound on an audio
//                                        track / add an audio file here / add,
//                                        rename, move or remove a track /
//                                        zoom
//   Files: audio / video files dragged in from a file manager drop at the
//   pointer: onto an Audio-group / overlay track, or anywhere else for the
//   first such track with room (or a new one) -> audioFilesDropped /
//   videoFilesDropped. .insv clips go onto the main track at the cut
//   nearest the pointer, also on an empty timeline -> clipFilesDropped.
//   Titles: dragged from the Overlays tab, onto an overlay track like a video
//   file -> titleDropped (not on an empty timeline).
//   Transitions: dragged from the Transitions tab onto the main track, at
//   the cut nearest the pointer -> transitionDropped (with two clips or
//   more). A transition's box: click -> transitionSelected; right-click ->
//   remove it; its tooltip says what it is.
//   Effects: dragged from the Effects tab onto a main-track clip, the one
//   under the pointer -> effectDropped. A clip with an effect on is labelled
//   with a ✦.
//   Waveforms: a clip given `peaks` draws its audio's level (dB scale), with
//   its gain and fades applied.
//   Reframe keys: a main-track clip's keys show as diamonds in a lane along
//   its bottom (an overlay clip's look keys the same in its own lane, which
//   makes overlay rows taller than audio ones); one highlights on hover,
//   and clicking it seeks the playhead to that frame -> seekRequested (and
//   selects the clip). A drag in the lane selects the keys in its span
//   instead of moving the clip (Ctrl+drag flips the keys it sweeps: adds
//   those not selected, takes out those that are; a click on the lane
//   between keys clears it); the selection stays in one clip
//   and is view state, dropped when that clip's keys change.
//   deleteSelectedKeys() or the clip menu's "Delete keyframes" ->
//   keysDeleteRequested / trackClipKeysDeleteRequested. The clip menu's
//   "Copy keyframes" -> keysCopyRequested; the selection stays. Its
//   "Paste keyframes" -> keysPasteRequested when a block was copied and the
//   playhead is in the clip. A right click on a diamond opens the clip menu
//   with Copy keyframe as one of its entries. A main clip without any keys is
//   labelled with a hollow diamond (and says why in its tooltip) -- it
//   exports a static forward view. The lane stops short of the clip's ends,
//   which stay trim handles.
//   Export range: a stretch of the timeline picked to export, drawn
//   tinted over the rows with a handle at each end in the ruler. In range
//   select mode (setRangeSelectMode; Export range on the edit toolbar) a
//   drag anywhere but the headers sweeps it out (snapping to the playhead
//   and cuts), a click on a main-track clip takes that clip's span; either
//   ends the mode -> rangeSelectModeChanged(false). Its handles drag its
//   ends at any time. While an end moves the viewport shows it
//   (scrubRequested, then seekRequested on release). Changes ->
//   exportRangeChanged. View state: it stays at its times on the timeline
//   when the clips change (as the playhead does), cut back when the timeline
//   gets shorter, gone when nothing of it is left; MainWindow drops it when
//   another project opens.
//   Zoom: Ctrl+wheel (around the pointer) or zoomIn / zoomOut / zoomToFit;
//   the wheel or the scrollbar under the tracks pans.
//   Height: whatever the window gives it; rows that don't fit scroll up and
//   down under the ruler (the wheel over the headers, Shift+wheel, or the
//   scrollbar at the right). While zoomed, the view
//   follows the playhead when it runs off screen, and a drag past either
//   edge scrolls.
class TimelineWidget : public QWidget {
    Q_OBJECT

public:
    explicit TimelineWidget(QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    // A clip's waveform: peak level per 1/kPeaksPerSec of source time (see
    // orbiscore::AudioPeaks). Null = none (yet).
    static constexpr int kPeaksPerSec = 100;
    // A highlight mark's dot: its centre this far below the clip's top edge.
    static constexpr int kMarkInsetPx = 5;
    using Peaks = std::shared_ptr<const std::vector<float>>;

    struct Clip {
        int id = 0;
        QString label;
        qint64 trimInMs = 0;
        qint64 trimOutMs = 0;
        qint64 sourceDurationMs = 0;
        bool missing = false;
        bool flat = false;           // a flat video: it cannot hold reframe keys
        QVector<qint64> keySourceMs; // reframe key times, in the clip's source time
        QVector<int> keyGroup;       // per key: its keyframe group id (0 = none)
        // Its keyframe groups' offset keys (OffsetKey): small diamonds on the
        // group's box in the lane, in the clip's source time.
        QVector<qint64> offsetKeyMs;
        QVector<int> offsetKeyGroup;
        // The highlight marks it shows, in the clip's source time: dots on
        // the clip's top edge, placed and clicked like keys. `own`: the
        // user's (deleted from its menu), else set while recording (hidden).
        struct Mark {
            qint64 sourceMs = 0;
            bool own = false;
        };
        QVector<Mark> marks;
        int hiddenMarks = 0; // camera marks hidden on it (the clip menu shows them again)
        // Source spans with no file to play them (ClipItem::sourceGaps): a
        // split recording's part that's gone, drawn like a missing clip.
        struct Gap {
            qint64 fromMs = 0;
            qint64 toMs = 0;
            QString file; // empty: a part never found
        };
        QVector<Gap> gaps;
        double speed = 1.0;   // ClipItem::speed
        bool effects = false; // an effect on (fx::Render::any): a ✦ by its name
        // Made from a clip cut in clip mode that is still there
        // (ClipItem::mediaClipId): its menu goes to that one, and takes its
        // settings from it again when they differ.
        bool cutClip = false;
        bool cutClipDiffers = false;
        // Span on the timeline, same rounding as ClipItem::timelineDurationMs.
        qint64 timelineSpanMs() const
        {
            return std::max<qint64>(0, std::llround((trimOutMs - trimInMs) / speed));
        }
        keylane::Keys keys() const { return {keySourceMs, keyGroup, offsetKeyMs, offsetKeyGroup}; }
        // A key at this source time gets a diamond: one inside the clip, or
        // on its trim-out (trimming can leave one there; it still steers the
        // view up to the last frame).
        bool showsKeyAt(qint64 sourceMs) const
        {
            return sourceMs >= trimInMs && sourceMs <= trimOutMs;
        }
        // Where that diamond sits, and where clicking it goes: the key's
        // offset from the clip's start on the timeline (same rounding as
        // ClipItem::localAtSourceMs), but 1 ms before the cut for a key on
        // the trim-out -- that time is the next clip's first frame. The clip's
        // last frame shows there, and K / Shift+K at it act on the key
        // (as Timeline::adjacentKey).
        qint64 keyLocalMs(qint64 sourceMs) const
        {
            return std::min(std::llround((sourceMs - trimInMs) / speed), timelineSpanMs() - 1);
        }
        // A source time's offset from the clip's start on the timeline,
        // clamped to the clip (ClipItem::localAtSourceMs).
        qint64 localMs(qint64 sourceMs) const
        {
            return std::clamp<qint64>(std::llround((sourceMs - trimInMs) / speed), 0,
                                      timelineSpanMs());
        }
        // The gap at timeline offset `local`, or null.
        const Gap *gapAt(qint64 local) const
        {
            for (const Gap &g : gaps)
                if (local >= localMs(g.fromMs) && local < localMs(g.toMs))
                    return &g;
            return nullptr;
        }
        bool showsGap() const
        {
            for (const Gap &g : gaps)
                if (localMs(g.toMs) > localMs(g.fromMs))
                    return true;
            return false;
        }
    };

    struct TrackClipView {
        int id = 0;
        QString label;
        qint64 startMs = 0;
        qint64 trimInMs = 0;
        qint64 trimOutMs = 0;
        qint64 sourceDurationMs = 0;
        double speed = 1.0;
        qint64 fadeInMs = 0;
        qint64 fadeOutMs = 0;
        bool muted = false;
        bool missing = false;
        bool drawn = false;    // a title or gauge: no file behind it
        bool linked = false;   // follows a video clip
        bool linkable = false; // could be linked: a video clip shows the same footage
        Peaks peaks;
        double gain = 1.0;           // the clip's level, linear (not the track's)
        QVector<qint64> keySourceMs; // an overlay's look keys, in its source time
        // An overlay whose file has sound: the context menu offers to put it
        // on an audio track.
        bool hasSound = false;
        // The other tracks it may be dragged onto (Timeline::canHoldClip).
        QVector<int> moveTargets;
        qint64 spanMs() const { return std::llround((trimOutMs - trimInMs) / speed); }
        qint64 endMs() const { return startMs + spanMs(); }
        // A look key at this source time gets a diamond: inside the clip, or
        // on its trim-out.
        bool showsKeyAt(qint64 sourceMs) const
        {
            return sourceMs >= trimInMs && sourceMs <= trimOutMs;
        }
        // Where that diamond sits on the timeline, and where clicking it
        // goes; one on the trim-out 1 ms before the clip's end, where the
        // playhead is still in the clip and the Overlay panel can edit it.
        qint64 keyTimelineMs(qint64 sourceMs) const
        {
            return startMs + std::min(std::llround((sourceMs - trimInMs) / speed), spanMs() - 1);
        }
    };
    struct TrackView {
        enum class Group {
            Main,
            Audio,
            Overlay
        }; // as Track::Group
        int id = 0;
        QString name;
        bool muted = false; // an overlay track: hidden
        bool video = false; // an overlay track
        Group group = Group::Audio;
        bool overlayAudio = false; // an overlay track's audio track, right under it
        // (Main: the video track's mics. Both have their names indented.)
        QVector<TrackClipView> clips;
    };

    // A transition at a cut (Transition.h).
    struct TransitionView {
        int leftClipId = 0;    // at the cut after this clip
        qint64 durationMs = 0; // what plays (Timeline::transitionSpan); 0 = it can't
        bool dip = false;      // a dip to black, else a crossfade
        QString toolTip;       // what it is, and why it's shorter than set
    };

    void setClips(const QVector<Clip> &clips);
    void setTransitions(const QVector<TransitionView> &transitions);
    void setSelectedTransition(int leftClipId); // 0 = none; does not emit
    // Top to bottom, group by group (TrackView::Group).
    void setTracks(const QVector<TrackView> &tracks);
    void setPlayhead(qint64 timelineMs);
    qint64 playhead() const { return m_playheadMs; }
    void setActiveClip(int clipId);        // -1 = none
    void setSelectedTrackClip(int clipId); // -1 = none; does not emit
    // The clips selected for a menu action: main-track ids and extra-track
    // ids. Does not emit; a user gesture emits clipSelectionChanged.
    void setSelectedClips(const QVector<int> &mainClipIds, const QVector<int> &trackClipIds);
    QVector<int> selectedMainClipIds() const;  // timeline order
    QVector<int> selectedTrackClipIds() const; // track order
    bool hasClipSelection() const;
    void setCanPasteGrade(bool canPaste);         // a colour grade has been copied
    void setCanPasteStabilization(bool canPaste); // a stabilization setting has been copied
    // A reframe keyframe block has been copied: the clip menu can paste it.
    void setReframeKeysCopied(int count);
    // A video track's own sound tracks folded away under it (view only;
    // doesn't emit). `videoTrackId` 0 = the main track; else an overlay
    // track's id.
    void setSoundCollapsed(int videoTrackId, bool collapsed);
    bool isSoundCollapsed(int videoTrackId) const
    {
        return m_collapsedSound.contains(videoTrackId);
    }
    // Keys selected in a clip's lane (view state; doesn't emit): a
    // main-track clip's, or an overlay clip's.
    bool hasKeySelection() const { return m_keySel.any(); }
    int keySelectionClipId() const
    {
        return hasKeySelection() && !m_keySel.overlay ? m_keySel.clipId : 0;
    }
    int keySelectionTrackClipId() const
    {
        return hasKeySelection() && m_keySel.overlay ? m_keySel.clipId : 0;
    }
    QVector<qint64> selectedKeys() const { return m_keySel.keys; } // source ms, sorted
    // The keyframe group the selection picks out: every key of one group of
    // the clip's camera, and nothing else. 0 when it isn't one group.
    int selectedKeyGroup() const;
    // The group whose offset key(s) are selected, or 0.
    int selectedOffsetGroup() const
    {
        return hasKeySelection() && !m_keySel.overlay ? m_keySel.offsetGroup : 0;
    }
    void clearKeySelection();
    // keysDeleteRequested for the selection, if there is one; clears it.
    void deleteSelectedKeys();

    // The export range, timeline ms [from, to); none when to <= from.
    bool hasExportRange() const { return m_rangeToMs > m_rangeFromMs; }
    qint64 exportRangeFromMs() const { return m_rangeFromMs; }
    qint64 exportRangeToMs() const { return m_rangeToMs; }
    // Set (clamped to the timeline) or cleared; emits exportRangeChanged
    // when it changes.
    void setExportRange(qint64 fromMs, qint64 toMs);
    void clearExportRange() { setExportRange(0, 0); }
    bool rangeSelectMode() const { return m_rangeSelect; }
    void setRangeSelectMode(bool on); // emits rangeSelectModeChanged when it changes
    // The least span an export range can have.
    static constexpr qint64 kMinRangeMs = 100;

public slots:
    void zoomIn(); // around the playhead if it's in view, else the centre
    void zoomOut();
    void zoomToFit();

signals:
    void seekRequested(qint64 timelineMs);               // exact: a press, a drag's release
    void exportRangeChanged(qint64 fromMs, qint64 toMs); // 0, 0 = none
    void rangeSelectModeChanged(bool on);
    // Remove the reframe keys at these source times from clip `clipId` (the
    // keys selected in its lane, as shown: its active pane's).
    void keysDeleteRequested(int clipId, const QVector<qint64> &sourceMs);
    // Copy the reframe keys at these source times (the selection in the lane).
    void keysCopyRequested(int clipId, const QVector<qint64> &sourceMs);
    // Write the copied reframe keyframes at sourceMs on clip `clipId` (the clip
    // menu's Paste keyframes).
    void keysPasteRequested(int clipId, qint64 sourceMs);
    // The same for an overlay clip's look keys.
    void trackClipKeysDeleteRequested(int clipId, const QVector<qint64> &sourceMs);
    // The keyframe selection changed (keys picked, narrowed, swept, cleared).
    void keySelectionChanged();
    // Put the clip's keys at these source times into a new keyframe group.
    void keysGroupRequested(int clipId, const QVector<qint64> &sourceMs);
    // Ungroup the clip's camera group `group` (its offset folded into its keys).
    void keysUngroupRequested(int clipId, int group);
    // Remove the selected offset key of the clip's camera group `group`.
    void groupOffsetKeyDeleteRequested(int clipId, int group, qint64 sourceMs);
    // Copy the reframe keyframe at `sourceMs` (its diamond's menu).
    void reframeKeyCopyRequested(int clipId, qint64 sourceMs);
    void scrubRequested(qint64 timelineMs); // while dragging: fast preview
    void clipTrimInRequested(int clipId, qint64 newTrimInMs);
    void clipTrimOutRequested(int clipId, qint64 newTrimOutMs);
    void clipMoved(int clipId, int toIndex);
    void clipRemoveRequested(int clipId);
    void clipSplitRequested(int clipId, qint64 atSourceMs);
    void clipDuplicateRequested(int clipId);
    void clipSpeedRequested(int clipId, double speed);
    // The clip it was made from: shown in clip mode, at `sourceMs` (the
    // playhead's in it, -1 = not in it); its settings taken again.
    void clipModeRequested(int clipId, qint64 sourceMs);
    void clipUpdateRequested(int clipId);
    // A mark's menu: delete the user's mark / hide the camera's, at its
    // source time; the clip menu: show its hidden marks again.
    void markDeleteRequested(int clipId, qint64 sourceMs);
    void markHideRequested(int clipId, qint64 sourceMs);
    void hiddenMarksShowRequested(int clipId);
    void gradeCopyRequested(int clipId);
    void gradePasteRequested(int clipId);
    void gradePasteAllRequested();
    void stabilizationCopyRequested(int clipId);
    void stabilizationPasteRequested(int clipId);
    void stabilizationPasteAllRequested();
    // "Add clip here…" / "Insert clip before/after…": a file picker, then the
    // clip inserted on the main track at position `index`.
    void addClipRequested(int index);
    // .insv files dropped from a file manager: inserted on the main track at
    // position `index`, in order.
    void clipFilesDropped(const QStringList &paths, int index);
    // Clips cut in clip mode (MediaClip ids, from the Media tab) dropped on
    // the main track at `index`.
    void mediaClipsDropped(const QList<int> &clipIds, int index);
    void clipSelected(int clipId); // a video clip clicked; 0 = a click on empty space
    // A rectangle selection: every main-track and extra-track clip it touched.
    // MainWindow keeps its active clip for the panels separate.
    void clipSelectionChanged(const QVector<int> &mainClipIds, const QVector<int> &trackClipIds);
    // The clip menu's bulk edits: every selected clip, main track and extra
    // tracks. `clipsRemoveRequested` takes them off the timeline;
    // `clipsTrashRequested` / `clipsDeletePermanentlyRequested` take their
    // source files off the disk too, after MainWindow asks.
    void clipsRemoveRequested(const QVector<int> &mainClipIds, const QVector<int> &trackClipIds);
    void clipsTrashRequested(const QVector<int> &mainClipIds, const QVector<int> &trackClipIds);
    void clipsDeletePermanentlyRequested(const QVector<int> &mainClipIds,
                                         const QVector<int> &trackClipIds);
    // Save clip report… on one clip with a file.
    void clipReportRequested(const QVector<int> &mainClipIds, const QVector<int> &trackClipIds);
    void transitionSelected(int leftClipId); // a transition's box clicked
    void transitionRemoveRequested(int leftClipId);
    // A transition dragged from the Transitions tab (Transition::kMimeType;
    // `type` its data) onto the cut after clip `leftClipId`.
    void transitionDropped(int leftClipId, const QString &type);
    // An effect (fx::kMimeType's name) dropped onto a main-track clip.
    void effectDropped(int clipId, const QString &name);

    void trackClipSelected(int clipId); // -1 = selection cleared
    void trackClipMoved(int clipId, int toTrackId, qint64 startMs);
    void trackClipTrimInRequested(int clipId, qint64 sourceMs);
    void trackClipTrimOutRequested(int clipId, qint64 sourceMs);
    void trackClipRemoveRequested(int clipId);
    void trackClipSplitRequested(int clipId, qint64 atTimelineMs);
    void audioClipLinkRequested(int clipId, bool link); // link to its video clip / unlink
    void overlayAudioRequested(int clipId);             // put an overlay's sound on an audio track
    void trackMuteToggled(int trackId, bool muted);
    void trackRemoveRequested(int trackId);
    void trackRenameRequested(int trackId, const QString &name);
    void trackMoved(int trackId, int toIndex);
    void soundCollapsedToggled(int videoTrackId, bool collapsed); // by the user; 0 = main track
    void addAudioTrackRequested();
    void addVideoTrackRequested();
    // "Add audio file here…": a file picker, then a clip at `atMs` on the
    // track (0 = a new track).
    void addAudioFileRequested(int trackId, qint64 atMs);
    // Files dropped from a file manager at `atMs`, onto track `trackId` (0 =
    // the first track with room there, else a new one).
    void audioFilesDropped(const QStringList &paths, int trackId, qint64 atMs);
    // The same for video files, onto an overlay track.
    void addVideoFileRequested(int trackId, qint64 atMs);
    void videoFilesDropped(const QStringList &paths, int trackId, qint64 atMs);
    // A title dragged from the Overlays tab (title::kMimeType, the data its
    // preset's id), onto overlay track `trackId` (0 = the first with room
    // there, else a new one).
    void titleDropped(int trackId, qint64 atMs, const QString &presetId);

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    bool event(QEvent *) override;                              // tooltips
    bool eventFilter(QObject *watched, QEvent *event) override; // the rename box's Escape

private:
    struct Row { // a main-track clip, laid out
        Clip clip;
        qint64 startMs = 0;
        qint64 durMs = 0;
        QRect rect;
    };
    struct Hit { // what's under a point
        enum Kind {
            None,
            Ruler,
            Header,
            MainClip,
            MainEmpty,
            TrackClip,
            TrackEmpty,
            Transition
        } kind = None;
        int row = -1;   // main: index into m_rows; a transition: into m_transitions
        int track = -1; // audio: index into m_tracks
        int clip = -1;  // audio: index into that track's clips
    };

    void rebuildLayout();
    // Each extra track's row (m_trackY, m_shown), after the tracks or a
    // folded state changed.
    void layoutRows();
    bool trackShown(int index) const { return m_shown[index]; }
    int trackH(int index) const; // its row's height: an overlay track's has a key lane
    // The main track (-1) or an overlay track has sound tracks to fold.
    bool hasOwnSound(int trackIndex) const;
    int videoTrackIdAt(int trackIndex) const
    {
        return trackIndex < 0 ? 0 : m_tracks[trackIndex].id;
    }
    // The triangle in a header (the main track's: trackIndex -1).
    QRect foldBox(int trackIndex) const;
    void toggleSound(int trackIndex); // by the user: emits
    // An overlay track's layer: 1 = in front, counting down the Overlay
    // group (the first overlay track draws on top); *count the overlay
    // tracks. 0 for any other track.
    int overlayLayer(int trackIndex, int *count = nullptr) const;
    // The layer number's badge in an overlay track's header.
    QRect layerBox(int trackIndex) const;
    QString layerToolTip(int trackIndex) const;
    Hit hitTest(QPoint pos) const;
    // A left drag selects the clips it touches. A plain drag replaces the
    // selection; Ctrl flips the clips in the selection from the press; Shift
    // adds the rectangle from the last clicked clip to the pointer to the
    // selection from before the Shift range (m_shiftBase*). The
    // start is a timeline time and a row position, so scrolling or zooming
    // doesn't move the corner under the pointer.
    enum class RubberBandMode {
        Replace,
        Flip,
        Range
    };
    void startRubberBand(qint64 startMs, int startContentY, RubberBandMode mode);
    // A Shift range's start: the anchor clip's current centre, so a reorder
    // or a folded track doesn't move it. One selected clip stands in when the
    // anchor is gone.
    bool selectionAnchorPoint(QPoint *pos) const;
    void updateRubberBand(QPoint pos);
    void applyRubberBand();
    QRect rubberBandRect() const;
    // The last clicked clip, a Shift range starts from it. Dropped when the
    // clip is gone.
    void setSelectionAnchor(int mainClipId, int trackClipId);
    void dropGoneSelectionAnchor();
    void toggleClipInSelection(int mainClipId, int trackClipId);
    // Sets the selection and repaints, leaving the Shift base alone: a Shift
    // range in progress replaces only its own clips.
    void assignClipSelection(const QSet<int> &mainIds, const QSet<int> &trackIds);
    // What a later Shift range adds to: the selection as it is now.
    void keepShiftBase();
    // The selection a click or a rectangle just made (no signal).
    void selectOnlyClip(int mainClipId, int trackClipId);
    // Every selected clip that has a file behind it: false when one is a
    // title, a gauge or a missing file, so the file actions stay off.
    bool selectionHasFiles() const;
    // A keyframe diamond under `pos` (small, so forgiven a few px), or a
    // highlight mark's dot (`mark`). Main: row set; an overlay clip's:
    // track + clip; index: into the keySourceMs, or a mark's marks.
    struct KeyHit {
        int row = -1;
        int track = -1;
        int clip = -1;
        int index = -1;
        bool mark = false;
        int group = 0; // > 0: a group offset key (index into offsetKeyMs)
        bool operator==(const KeyHit &o) const
        {
            return row == o.row && track == o.track && clip == o.clip && index == o.index &&
                   mark == o.mark && group == o.group;
        }
        bool operator!=(const KeyHit &o) const { return !(*this == o); }
    };
    KeyHit keyAt(QPoint pos) const;
    // The timeline ms a KeyHit seeks to (the key's frame on its clip).
    qint64 keyTimelineMs(const KeyHit &k) const;
    // A clip's key lane, `laneH` high inside its border, for the clip drawn
    // at `rc`: kEdgeGrabPx short of either end, which stay trim handles.
    static QRect keyLaneRect(const QRect &rc, int laneH);
    bool inKeyLane(int row, QPoint pos) const; // a main-track clip's
    bool inOverlayLane(int track, int clip, QPoint pos) const;
    // A KeySelect drag at pos: the keys between the press and pos, clamped
    // to the clip -- alone, or (with Ctrl) flipped in the press's selection.
    void selectKeysTo(QPoint pos);
    // An overlay clip by id, or null (with its track's index).
    const TrackClipView *trackClipById(int id, int *trackIndex = nullptr) const;
    // Main-track insert position for a clip added at `ms`: the cut nearest to it.
    int insertIndexAt(qint64 ms) const;
    // Transition `index`'s box over its cut; null if its clip isn't laid out.
    QRect transitionRect(int index) const;
    int trackTop(int trackIndex) const; // y of an extra track's row
    QRect trackClipRect(int trackIndex, const TrackClipView &c) const;
    int trackAtY(int y) const;           // index, or -1
    qint64 timelineMsAt(int x) const;    // clamped to [0, extent]
    int xForTimelineMs(qint64 ms) const; // may lie off screen when zoomed
    int contentLeft() const;
    int contentWidth() const;
    // Zoom: the span of timeline shown across the content width.
    qint64 visibleSpanMs() const;
    bool zoomed() const { return visibleSpanMs() < std::max<qint64>(m_extentMs, 1); }
    void zoomBy(double factor, int anchorX); // > 1 zooms in; anchorX keeps its time
    void scrollToMs(qint64 viewStartMs);
    void clampView();
    void updateScrollBar();
    // The drag in progress, to `pos` (also re-run by the edge auto-scroll).
    void dragTo(QPoint pos);
    // The gesture in progress after new clips or tracks were handed in
    // (`oldTracks`: the tracks before; null when only the clips changed):
    // it goes on with its clip or track found again by id, or ends when
    // that is gone or changed what the gesture works from -- a refresh that
    // only redraws (a waveform arriving) keeps it.
    void followDrag(const QVector<TrackView> *oldTracks);
    void endDrag(); // the gesture ends without an edit
    // A file drag over the timeline at `pos`: where it would land.
    void dropTo(QPoint pos);
    // How far one auto-scroll tick moves the view for a drag held at `pos`
    // (x in pixels of timeline, y in pixels of rows; negative = back / up);
    // null when it's not near an edge it can scroll past.
    QPoint edgeScrollStep(QPoint pos) const;
    void autoScrollTick();
    int trackGapAtY(int y) const; // insertion gap for a header drag, [0, tracks]
    // The span [first, end) of track `index`'s group in m_tracks.
    void groupSpan(int index, int *first, int *end) const;
    // An overlay track and its audio track(s): the index just past them.
    int unitEnd(int index) const;
    void startRename(int trackIndex);
    void finishRename();
    // Timeline ms at pixel x, unclamped and fractional (waveform columns).
    double msAtX(double x) const;
    // Draw a clip's waveform into `rc` (its full, possibly off-screen,
    // rect): `startMs` its timeline start, source time trimInMs + local *
    // speed; `gain` linear; fades in timeline ms.
    void drawWaveform(QPainter &p, const QRect &rc, const Peaks &peaks, qint64 startMs,
                      qint64 trimInMs, double speed, double gain, qint64 fadeInMs, qint64 fadeOutMs,
                      qint64 spanMs, const QColor &color) const;
    // The files of one kind among a drag's URLs.
    enum class DropKind {
        Audio,
        Overlay,
        Clip
    };
    static QStringList droppableFiles(const QMimeData *mime, DropKind kind);
    int dropIndexForX(int x) const; // gap index in [0, count]
    // `ms` snapped to the nearest playhead / cut / audio edge within a few px
    // (excluding the clip being dragged).
    // `playheadMs` >= 0: snap to that instead of the playhead (a drag that
    // moves the playhead itself snaps to where it was at the press).
    qint64 snapMs(qint64 ms, int excludeClipId, qint64 playheadMs = -1) const;
    int mainTop() const;
    int rowsHeight() const;   // every row, unscrolled
    int scrollBarTop() const; // the bottom of the rows' view
    int maxViewTop() const;   // how far the rows can scroll up
    void scrollRowsBy(int dy);

    QVector<Clip> m_clips;
    QVector<Row> m_rows;
    QVector<TransitionView> m_transitions;
    int m_selectedTransition = 0; // its leftClipId
    QVector<TrackView> m_tracks;
    QVector<int> m_trackY;      // each track's row, y under the main track's top
    QVector<bool> m_shown;      // ... not folded away
    int m_rowsEndY = 0;         // ... and the end of the last one
    QSet<int> m_collapsedSound; // video track ids, 0 = the main track
    qint64 m_totalMs = 0;       // the main track: the timeline's length
    qint64 m_extentMs = 0;      // what the view spans: the main track, or longer audio
    qint64 m_playheadMs = 0;
    int m_activeClipId = -1;
    // The clips a menu action or Delete works on. The active clip is always
    // in the sets after a click; a rectangle may hold several.
    QSet<int> m_selectedMainIds;
    QSet<int> m_selectedTrackIds;
    // The selection rectangle: its start is kept in timeline time and row
    // space, its end follows the pointer.
    qint64 m_rubberStartMs = 0;
    int m_rubberStartContentY = 0;
    qint64 m_rubberEndMs = 0;
    int m_rubberEndContentY = 0;
    RubberBandMode m_rubberMode = RubberBandMode::Replace;
    QSet<int> m_rubberBaseMain;
    QSet<int> m_rubberBaseTrack;
    int m_rubberClickMainId = 0; // a Ctrl click's clip, toggled on release
    int m_rubberClickTrackId = 0;
    // The last clicked clip, for Shift+click's range. Its current rectangle
    // is the start, so a reorder or a folded track doesn't move it.
    int m_selectionAnchorMainId = 0;
    int m_selectionAnchorTrackId = 0;
    // The selection from the last gesture that wasn't a Shift range. Each
    // Shift+click is this plus its range, so clips picked with Ctrl stay and
    // a second Shift+click replaces only the first one's range -- as the
    // Media tab's lists do.
    QSet<int> m_shiftBaseMain;
    QSet<int> m_shiftBaseTrack;
    bool m_canPasteGrade = false;
    bool m_canPasteStab = false;
    int m_copiedKeys = 0; // in the reframe keyframe block (for Paste keyframes)
    int m_selectedAudioId = -1;
    KeyHit m_hoverKey;                // the diamond under the pointer (drawn highlighted)
    keylane::Selection m_keySel;      // keys selected in a clip's lane
    keylane::Selection m_keySelBase;  // a KeySelect drag's start: kept (Ctrl) or empty
    bool m_keyFlip = false;           // a Ctrl KeySelect drag: flips the keys it sweeps
    bool m_keyPressOnDiamond = false; // the KeySelect press sought to a key

    enum class Drag {
        None,
        Seek,
        TrimIn,
        TrimOut,
        Reorder,
        KeySelect,
        AudioMove,
        AudioTrimIn,
        AudioTrimOut,
        TrackMove,
        RangeNew,
        RangeIn,
        RangeOut,
        RubberBand
    };
    Drag m_drag = Drag::None;
    // A gesture on a main-track clip: the clip, and its row in m_rows. The
    // rows are handed in anew on every model change (an undo, a delete, a
    // finished measurement) while the mouse is still down, so the gesture
    // holds the clip's id and setClips finds its row again; it ends when
    // the clip is gone or what the gesture works from changed
    // (followDrag).
    int m_dragClipId = 0;
    int m_dragRow = -1;
    QPoint m_pressPos;
    qint64 m_pressMs = 0; // timeline ms under the press (the view may scroll)
    QPoint m_lastDragPos; // also a file drag's, for the auto-scroll
    bool m_dragMoved = false;
    qint64 m_provTrimMs = 0; // provisional trim edge during a TrimIn/TrimOut drag
    int m_reorderTarget = -1;
    // Audio drags: the clip (a copy, as at the press) and its provisional
    // place.
    TrackClipView m_dragAudioOrig;
    TrackClipView m_dragAudio; // provisional: moved start / trims
    int m_dragAudioTrack = -1;
    qint64 m_provStartMs = 0;
    int m_provTrack = -1;
    // Header drag (track reorder): the track and the gap it would drop into.
    int m_dragTrackIndex = -1;
    int m_trackGap = -1;

    // Zoom / scroll.
    qint64 m_visibleMs = 0; // 0 = fit the whole extent
    qint64 m_viewStartMs = 0;
    QScrollBar *m_hscroll = nullptr;
    // Rows scrolled up under the ruler, in pixels, when they don't fit.
    int m_viewTopPx = 0;
    QScrollBar *m_vscroll = nullptr;
    QTimer *m_autoScroll = nullptr;

    // A file drag hovering over the timeline: where it would land.
    bool m_dropActive = false;
    int m_dropTrack = -1;          // track index, -1 = first with room / new
    bool m_dropVideo = false;      // the drag carries video files (else audio)
    bool m_dropClip = false;       // ... .insv clips, for the main track
    bool m_dropTitle = false;      // ... a title, for an overlay track
    bool m_dropTransition = false; // ... a transition, for a cut (m_dropIndex: the clip after it)
    bool m_dropEffect = false;     // ... an effect, for a clip (m_dropIndex: that clip, -1 = none)
    bool m_dropMain =
        false;           // the video files go on the main track (pointer over it, or no clips yet)
    int m_dropIndex = 0; // the main-track position they'd go in at
    qint64 m_dropMs = 0;

    // The export range (timeline ms; none when to <= from) and its select
    // mode. A RangeNew drag sweeps from m_rangeAnchorMs.
    qint64 m_rangeFromMs = 0;
    qint64 m_rangeToMs = 0;
    bool m_rangeSelect = false;
    qint64 m_rangeAnchorMs = 0;
    int m_rangeGrabDx = 0;             // a handle drag: its end's x less the pointer's
    qint64 m_rangePressPlayheadMs = 0; // a range drag: the playhead at the press
    // The timeline ms a range drag shows in the viewport: the end it moves
    // (the end's last frame for the range's end, which it doesn't include).
    qint64 rangePreviewMs(Drag drag, qint64 pointerMs) const;
    // The export range's handle at its start (`end` false) or end, in the
    // ruler; null without a range.
    QRect rangeHandle(bool end) const;
    // Which of the range's ends a press at `pos` grabs: 1 its start, 2 its
    // end, 0 neither (its handles, or in select mode its edge lines).
    int rangeEdgeAt(QPoint pos) const;
    // The range as a drag of kind `drag` (RangeNew / In / Out) at timeline
    // `ms` makes it, snapped to the playhead and cuts.
    void rangeDragTo(Drag drag, qint64 ms);

    // In-place rename of a track.
    QLineEdit *m_renameEdit = nullptr;
    int m_renameTrackId = 0;
    bool m_renameCancelled = false;
};
