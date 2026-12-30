#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>

#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <IStitchSource.h> // stitch::PreviewStitchConfig (POD; no FFmpeg)

#include "MediaPool.h"
#include "OutputSettings.h"
#include "SourceStitch.h"

struct ClipItem;
class QDir;
class Timeline;

// The whole editing session: one Timeline, where it is saved, and whether it
// has unsaved changes. Owns the Timeline. Serialises to / from a JSON project
// file (*.orp).
//
// No FFmpeg dependency: load() trusts the source metadata persisted in
// the file (duration / fps / resolution) rather than re-probing, and marks a
// clip whose file is gone with ClipItem::mediaMissing instead of failing.
// (A re-probe-on-load pass to catch a replaced source can be layered on
// later, caller-side.)
class Project : public QObject {
    Q_OBJECT

public:
    // What recheckMissingMedia() found since the last look.
    struct MediaRecheck {
        QStringList gone; // went missing
        QStringList back; // came back
        // There both times but not the same file (its size or modification
        // time changed): a broken copy repaired or copied over in place.
        // Whatever was read from it before -- a decoder, a thumbnail, a
        // failed measurement -- is stale.
        QStringList replaced;
        bool isEmpty() const { return gone.isEmpty() && back.isEmpty() && replaced.isEmpty(); }
    };

    explicit Project(QObject *parent = nullptr);

    // The file format. kFormatVersion loads, and kOldestFormatVersion up to
    // it (an older file is converted on load, see applyDocument); others are
    // refused. A field may be added without a bump when absent => today's
    // behaviour; anything an older build would misread bumps the version.
    // Optional fields are written only when set.
    //   "format": kFormatTag, "version": kFormatVersion,
    //   "previewStitch": {width, height
    //     (0 = auto), lensGuard: "none" | "standard" | "premium", depthSeam}
    //     -- lensGuard / depthSeam: the first 360 clip's, for older builds;
    //     a clip without its own "stitch" takes them on load,
    //   "output": {aspect: "16:9" | "9:16" | "1:1" | "4:3", width, height,
    //     fps (0 = match the first clip); optional: bitDepth (10; absent =
    //     8)},
    //   "timeline": {clips: [...], tracks: [...]},
    //   "media": [{source, kind: "360" | "video" | "audio", durationMs, width,
    //     height, fps; optional: files, parts, marks, hiddenMarks}] -- the media
    //     pool (absent => only what the timeline uses). files: a take's other
    //     files, stored like source (a ONE X2 clip's lens-1 file; absent => the
    //     clip is one file). parts: see version 22 below. marks and
    //     hiddenMarks: the file's highlight marks set in the Media tab's preview
    //     (MediaItem::marks), as a clip's ([source ms, ...], sorted; a flat
    //     video has only marks, an audio file neither).
    // A main-track clip: source, trimInMs, trimOutMs, sourceDurationMs, fps,
    //   sourceWidth, sourceHeight, reframe {keys: [{tMs, yaw, pitch, roll,
    //   diag, distortion, panini, ease}]} (diag: the field of view, radians
    //   corner to corner; distortion: 0..2, past 1 the globe, absent =>
    //   automatic; panini: Natural, 0..1, absent => 0; ease: "smooth" |
    //   "easeOut" | "easeIn", the move to the next key; absent => linear), color {exposureEv,
    //   contrast, saturation, temperature; optional: lut (a .cube file, stored like source),
    //   lutStrength}, speed, stabilization {mode, windowYawSec, windowPitchSec, windowRollSec,
    //   horizonLockAmount, horizonGain, accelLowPassHz, pitchOffsetRad, rollOffsetRad, autoLevel
    //   (absent => true); optional: lockDirection, directionSec}, stitch {lensGuard, depthSeam,
    //   optional: calibration -- the camera's own lens calibration (LensCalibrationJson), absent =>
    //   the file's; method: "new" -- the new stitcher, absent => the old one, with or without the
    //   depth seam by depthSeam; seamColourBlend and seamFlow, the new stitcher's (absent => true;
    //   written with "new", and with another method when either is false)} (absent =>
    //   previewStitch's);
    //   a flat video (ClipItem::flat): flat: true, fit: "fill" (absent =>
    //   "bars"), and none of the 360 fields;
    //   optional: marks and hiddenMarks ([source ms, ...], sorted; a flat
    //   clip has only marks), syncFineTuneMs (an older "syncAdjustMs" is
    //   ignored) and
    //   seamAdjust {deg: [yaw,
    //   pitch, roll], lensGuard} once measured, and privacy:
    //     "plates": true -- the blur is on;
    //     "scan" -- the clip's plate scan (ClipItem::plateScan); absent =
    //       its file's, as before scans were per clip (and as builds from
    //       then read it);
    //     "removed" -- blur tracks removed by hand, [{fromMs, toMs,
    //       wholeTrack, path: [[tMs, x, y, z], ...]}] (privacy::BlurRemoval);
    //     "added" -- plates blurred by hand, [{frames: [[tMs, kind, 12 corner
    //       coordinates in millionths], ...], timing: "corrected" |
    //       "uncorrected" | "noGyro"}] (privacy::BlurAddition).
    // A track: {kind: "audio" | "video", name, gainDb, muted, clips}, in
    //   order (Track::Group); a stream track also has role: "cameraMic" |
    //   "externalMic" (Track::Role), an overlay's audio track role:
    //   "overlayAudio" and owner: its overlay track's index (an older build
    //   reads it as a free audio track; an overlay's sound on a free track
    //   moves to its overlay audio track on load).
    //   An audio clip: source, stream, sourceDurationMs, startMs, trimInMs,
    //   trimOutMs, speed, gainDb, muted, fadeInMs, fadeOutMs; optional: noise
    //   {mode: "wind" (motorcycle) | "windGeneral" | "hiss" | "voice" |
    //   "voiceAmbience", strength}, and when linked "linkedClip" (main-track index) or
    //   "linkedOverlay" [track index, clip index], + syncOffsetMs. A video (overlay) clip: the
    //   audio clip's timing fields + sourceWidth, sourceHeight, inset {centerX, centerY, width,
    //   opacity, cornerRadius, borderWidth, borderColor "#rrggbb"}, insetKeys [{tMs, centerX,
    //   centerY, width, opacity, ease}]; optional: motion {in, out}, each
    //   {kind: "slide" | "pop" | "type", ms, side: "left" | "right" | "top" |
    //   "bottom" (a slide's)} (inset::Motion; a part written only when it
    //   has a kind).
    //   A title (TrackClip::title): no source, sourceWidth or
    //   sourceHeight; title {text, font, bold, italic, color "#rrggbb";
    //   optional: align "left" | "right" (else centred), lineSpacing,
    //   letterSpacing, outline {on, width, color}, shadow {on, color,
    //   opacity, distance, blur}, box {on, color, opacity, padding,
    //   cornerRadius}} instead (title::Style; each written when it isn't the
    //   default), and its inset / key widths are the text size.
    // "transitions" in "timeline": [{cut: the index of the clip before it,
    //   type: "crossfade", durationMs}] (Transition), absent when none.
    // Version 8 (0.1.0) had one "stabilization" object at the top level for
    // the whole project instead of one per clip. Before version 10 a clip
    // played one of its audio streams itself (audioTrack, with audioGainDb,
    // audioMuted, noise, and "mainMuted" on the timeline); on load that
    // becomes linked clips on the stream tracks, the unpicked streams muted;
    // a stream that was put on a free track by hand moves there too.
    // Version 11 added flat clips on the main track, and stitch settings
    // that differ between clips; a project with neither is still written as
    // version 10, so the builds before keep opening it. Version 12 added
    // titles; a project without one is written as before. Version 13 added
    // transitions, the same way. Version 14 added a clip's LUT
    // (color.lut), likewise. Version 15 added Direction lock (stabilization
    // mode "directionLock", lockDirection, directionSec), likewise: an older
    // build would show such a clip unstabilized. Version 16 added split
    // screen ("split" on a clip: {layout, gap, gapColor "#rrggbb", panes:
    // [3 x {keys}], the cameras of panes 2-4}), written only when a clip is
    // split (a kept pane camera on an unsplit clip doesn't change what an
    // older build shows). Version 17 gave the reframe keys the diagonal
    // field of view and the distortion ({tMs, yaw, pitch, roll, diag,
    // distortion} instead of fovY), written whenever a clip has a key; a
    // key from an older file takes the diagonal that frames what its
    // rectilinear fovY framed, at the output's or its pane's aspect, and
    // the automatic distortion. Version 18 added a title's look (its
    // alignment, spacing, outline, shadow and box), written only when a
    // title shows one: an older build would draw it plain, and a left- or
    // right-aligned one in the wrong place. Version 19 added a clip's
    // motion (slides and pops at its edges), written only when a clip has
    // one: an older build would show it standing still. It also added the
    // clock fields in a title's text (title::withFields), written as a
    // title with a brace in its text: an older build would show the field,
    // and a brace read from an older file is escaped. The GPS fields came
    // with them, their units as a title's `speedUnit` / `altitudeUnit`,
    // written only when not km/h and metres, and the gauges: an overlay
    // clip with a `gauge` object instead of a source, which an older build
    // would take for a missing file. Version 20 added the lean dial, the G
    // circle and the route (a gauge's kind "lean", "g", "route", with its
    // "view" and "aheadS") and the
    // `{lean}` and `{g}` fields, written only when a project has one: an
    // older build would draw such a gauge as a speed dial, and show the
    // field's braces. It also added a clip's own lens calibration (its
    // "stitch" object's "calibration", LensCalibrationJson) and the new
    // stitcher (that object's "method": "new", with its "seamColourBlend"
    // and "seamFlow"),
    // written only when a clip has one: an older build would stitch it with
    // the file's calibration, or with the old stitcher. The two seam flags
    // also come with another method when either is off; an earlier
    // build reads them only with "new", so they need no newer version. Version 21 added
    // highlight marks on a main-track clip ("marks": the user's, source ms;
    // "hiddenMarks": the camera's the user hid, by their source ms), written
    // only when a clip has either: an older build would drop them on save.
    // Version 22 added a media item's parts ("parts": every file of a
    // recording the camera split, its "source", "startMs" and
    // "durationMs"), written only when an item has more than one: an older
    // build would drop them on save, and lose which part is gone. It also
    // added a media item's highlight marks ("marks", "hiddenMarks"),
    // written only when an item has either: an older build would drop them
    // on save. Version 23 added the globe, Natural and Fisheye: a key's
    // "distortion" past 1, up to 2, its "panini" (Natural, 0..1, absent = 0)
    // and its "fisheye" (0..2, absent = 0; ViewProjection.h), written only
    // when a key has one: an older build would clamp the globe to a tiny
    // planet and drop Natural and Fisheye. It also added a clip's video
    // effects ("effects": {"vignette": {"on", "amount", "size",
    // "softness"}}; ClipEffects.h), written only when a clip has one: an
    // older build would drop them. A clip's colour look ("look": {"on",
    // "preset" or "lut", "strength"}) came after 0.10.0 with no new version:
    // 0.10.0 reads 23 and leaves an effect it doesn't know out, with a
    // message. A 360 media item's stitch settings ("stitch", as a clip's;
    // MediaItem::stitch), written only for a file with none of its clips on
    // the main track -- whose clips carry them as before -- came after
    // 0.11.0 with no new version either: an older build has nothing to keep
    // them in for a file not on its timeline, and leaves them out. So did
    // what was measured from such a file ("measured": "syncFineTuneMs", and
    // every "seamAdjust" and "lensColour" kept for it, each with the
    // "calibration" it was measured through): an older build measures it
    // again.
    // 24: a 360 video's own stabilization and colour in its media entry
    // ("media": [{..., "stabilization": {...}, "color": {...}}], as a
    // clip's; MediaItem::settings), written only for a video that has them:
    // an older build would drop them. 25 added keyframe groups: a key's
    // "group" (its group id) and the track's "groups" ([{id, keys: [tMs,
    // yaw, pitch, roll, zoom, ease]}], the group's offset keyframes -- the
    // offset applied on top of its keys when the track is sampled), written
    // only when a clip has a group: an older build would drop the group and
    // show the keys un-offset. 26 added the split screen's "inset" layout, a
    // small pane over a full-frame one, with its "insetSize" (a share of the
    // frame's width) and "insetCorner" ("bottomRight", ...), written only
    // for a clip with that layout or, on another, when they aren't the
    // defaults; the version only when a clip is split so: an older build
    // would show the large pane alone. 27 added the clips cut from the 360
    // videos outside the timeline (MediaClip): "clips": [{"id", "name", and
    // what a main-track clip has but its file's "stitch" and measured
    // values, which the media entry or the file's timeline clips carry;
    // optional "sound": [an audio clip per stream, as on an audio track]}],
    // written only when there are some: an older build would drop them. A
    // main-track clip made from one has its "name", and its id as "cutFrom"
    // while it's there; a name is of this version too.
    // 28 added the "smooth" ease of a reframe, group offset or inset key; the
    // version only when such a key has a next one to move to: an older build
    // would play the move at an even pace.
    static constexpr int kFormatVersion = 28;
    static constexpr int kSmoothFormatVersion = 28;
    static constexpr int kClipsFormatVersion = 27;
    static constexpr int kInsetPaneFormatVersion = 26;
    static constexpr int kKeyGroupsFormatVersion = 25;
    static constexpr int kMediaSettingsFormatVersion = 24;
    static constexpr int kEffectsFormatVersion = 23;
    static constexpr int kViewShapeFormatVersion = 23;
    static constexpr int kPartsFormatVersion = 22;
    static constexpr int kMarkFormatVersion = 21;
    static constexpr int kStitchFormatVersion = 20;
    // The stitcher of a clip whose file doesn't name one: the old stitcher,
    // which was the only one, then the default, until the new stitcher became
    // the default for new clips. Fixed so a saved project keeps its picture.
    static constexpr stitch::PreviewStitchConfig::Method kOlderFileStitchMethod =
        stitch::PreviewStitchConfig::Method::DepthSeam;
    static constexpr int kMotionOverlayFormatVersion = 20;
    static constexpr int kClockFormatVersion = 19;
    static constexpr int kGaugeFormatVersion = 19;
    static constexpr int kMotionFormatVersion = 19;
    static constexpr int kTitleLookFormatVersion = 18;
    static constexpr int kWideViewFormatVersion = 17;
    static constexpr int kSplitFormatVersion = 16;
    static constexpr int kDirectionLockFormatVersion = 15;
    static constexpr int kLutFormatVersion = 14;
    static constexpr int kTransitionFormatVersion = 13;
    static constexpr int kTitleFormatVersion = 12;
    static constexpr int kFlatClipFormatVersion = 11;
    static constexpr int kPlainFormatVersion = 10;
    static constexpr int kOldestFormatVersion = 8;
    static constexpr const char *kFormatTag = "orbis-reframe-project";
    static constexpr const char *kFileExtension = "orp"; // no dot

    Timeline *timeline() const { return m_timeline; }
    // The project's media (the Media tab). Holds every source the timeline
    // uses as well: a clip added to the timeline is added here too.
    MediaPool *mediaPool() const { return m_mediaPool; }
    // Empty until the project is saved or loaded.
    QString filePath() const { return m_filePath; }
    bool modified() const { return m_modified; }
    // Counts every change to the document (an edit, an import, an undo or
    // redo), whether saved or not; loading, saving or starting a project
    // doesn't count. Two equal readings: nothing changed in between.
    quint64 changeCount() const { return m_changes; }

    // The preview's stitch size (View menu), handed to the live
    // playback path via PlaybackController::setPreviewConfig. Its lensGuard /
    // method are not used: each 360 clip has its own (SourceStitch::lensGuard
    // / stitchMethod); they're only what a project from before that gives its
    // clips on load.
    const stitch::PreviewStitchConfig &previewStitch() const { return m_previewStitch; }

    // Project-wide output format (Project Settings panel): the aspect the
    // viewport is pinned to, the default export size, and the export rate.
    const OutputSettings &output() const { return m_output; }

    // Undo/redo (whole-project snapshots -- see the .cpp's top-of-file
    // comment for why and how edits are coalesced into one step per
    // "settled" user action).
    bool canUndo() const { return m_pendingDirty || !m_undoStack.isEmpty(); }
    bool canRedo() const { return !m_redoStack.isEmpty(); }
    // Flush a pending burst into m_undoStack (a real undo point) if the live
    // state actually differs from m_lastSettledSnapshot. Called by the
    // coalescing timer and at the top of undo()/redo() so an in-flight edit
    // is never lost to an immediate Ctrl+Z; a caller that knows an action is
    // over can end its step now instead of waiting out kUndoCoalesceMs.
    void commitPendingUndoPoint();

    // The plate scans (ClipItem::plateScan) the clips name, now and in every
    // undo / redo step: the ones a project's cache must keep.
    QSet<QString> plateScansInUse() const;

    // The files beside its media that the project names, now and in every
    // undo / redo step: what a copy of it needs.
    struct Assets {
        QSet<std::pair<QString, QString>> plateScans; // a 360 clip's source and scan key ("": none)
        QSet<QString> luts;                           // the clips' and media files' .cube LUTs
        QSet<QString> looks;                          // the clips' colour looks' .cube files
    };
    Assets assetsInUse() const;
    // Save as `path`, the project's file from then on, with the LUTs and
    // looks named by the paths `luts` / `looks` give for them (their copies
    // in the new project's folder); one not in there stays as it is. The
    // undo steps name the copies too, and it isn't an edit. When the file
    // can't be written, nothing changes.
    bool saveAs(const QString &path, const QHash<QString, QString> &luts,
                const QHash<QString, QString> &looks, QString *error = nullptr);

    // How many audio streams a source file has (AudioDemux::
    // countAudioStreams; the model has no FFmpeg). Used to convert a project
    // from before version 10, whose clips' sound has to be put on the stream
    // tracks, and handed to the timeline (Timeline::setAudioStreamCounter).
    // Unset, or for a missing file: as many as the clip's picked stream
    // needs.
    void setAudioStreamCounter(std::function<int(const QString &)> counter);

    // A 360 video's stitch settings by default: what a file that has none of
    // its own yet (MediaItem::stitch) stitches with, and takes when its first
    // clip goes on the timeline -- its camera's (the lens guard its file
    // offers, the camera's kept lens calibration; the model reads neither).
    // Unset: what the timeline gives a file's first clip (Timeline::newClip).
    void setStitchDefaults(std::function<SourceStitch(const QString &)> defaults);
    // The stitch settings of the 360 video at `path`: its own, else its
    // defaults (setStitchDefaults).
    SourceStitch fileStitch(const QString &path) const;

    // What was measured from the 360 video at `path` (SourceMeasured): its
    // timeline clips' while it has some, else what was measured under its
    // stitch settings now (fileStitch) -- kept for the file, outside undo,
    // for one previewed from the Media tab. fileSeamCorrection and
    // fileLensColour: the seam fine-tune and lens colour measured under the
    // lens guard it's set to now (as Timeline::sourceSeamCorrection), false
    // and none without.
    SourceMeasured fileMeasured(const QString &path) const;
    // The clip `id` of the media pool as it plays and exports: with its
    // file's stitch settings (fileStitch) and measured values (fileMeasured),
    // whether the file is missing, and its gaps. Nothing without such a
    // clip. It's of now: after MediaPool::stitchChanged, sourceMeasured or a
    // missing file found, ask again.
    std::optional<MediaClip> mediaClip(int id) const;
    // Whether the file at `path` has a 360 clip on the main track, which
    // then carries its stitch settings and measured values.
    bool onTimeline(const QString &path) const;
    bool fileSeamCorrection(const QString &path, orbiscore::SeamCorrection &seam) const;
    bool fileLensColour(const QString &path, orbiscore::LensColour &colour) const;
    // A measurement of the file at `path` (ClipMeasurements), under its
    // stitch settings now: onto its timeline clips if it has some, else kept
    // for the file. Not an edit: written into the project file at once
    // (writeMeasured). Each emits sourceMeasured().
    void setMeasuredSync(const QString &path, double ms);
    void setMeasuredSeam(const QString &path, const orbiscore::SeamCorrection &seam, int lensGuard);
    void setMeasuredLensColour(const QString &path, const orbiscore::LensColour &colour,
                               int lensGuard);

public slots:
    // Empty timeline, no file, not modified.
    void newProject();

    // Replace the timeline with a single loose clip -- opening a bare .insv,
    // not a project file. `source` is its media pool item as probed (its
    // take's other files and a split recording's parts with it, so a file
    // gone later is found); the clip plays its path, which is absolute.
    // Clears the file path and the modified flag. Returns the new clip's id.
    // `audioStreams`, `lensGuards`: as Timeline::insertClip. `trim`, in the
    // clip's source ms, is the clip's trim from the start, as a project's saved
    // one is: not an edit to undo, and not a change to save.
    int resetWithClip(const MediaItem &source, int audioStreams = 0,
                      stitch::LensGuardProfiles lensGuards = stitch::LensGuardProfiles::all(),
                      std::optional<std::pair<qint64, qint64>> trim = std::nullopt);

    // Write the timeline to `path` as JSON. On success records `path` as the
    // current file and clears modified. Returns false with *error set on
    // failure.
    bool save(const QString &path, QString *error = nullptr);

    // Write the project file `from` as `to` without loading it: the same
    // document, except that media paths stored relative to `from`'s folder
    // (media inside it) are stored again for `to`'s folder -- relative if
    // still inside it, else absolute -- so they point at the same files.
    // Duplicating a project; any format version. False with *error set.
    static bool copyFile(const QString &from, const QString &to, QString *error = nullptr);

    // The document save(projectFile) would write, without writing it or
    // touching the file path / modified flag (autosave's recovery file).
    QByteArray fileContents(const QString &projectFile) const;

    // What autosave's recovery file holds: fileContents(filePath()) and which
    // saved edit it was made from (savedEditHash() of the file as last loaded
    // or saved here), so that opening the project can tell whether a later
    // save has these changes.
    QByteArray recoveryContents() const;
    // A hash of project file text without its measured values: it changes
    // with a save, not with a measurement written into the file
    // (writeMeasured()). Empty when the text isn't a project document.
    static QByteArray savedEditHash(const QByteArray &projectFileText);
    // The saved edit recovery file text `recoveryText` was made from
    // (recoveryContents()); empty from a version that didn't say.
    static QByteArray recoveryBase(const QByteArray &recoveryText);

    // Load the recovery file `autosaveFile` (written for `projectFile` by
    // recoveryContents()) as project `projectFile` with unsaved changes: like
    // load(projectFile), but from the recovery file's contents and modified.
    // A measured value in the project file that the recovery file doesn't
    // have yet (written just before the app stopped) is taken from the file.
    bool recover(const QString &autosaveFile, const QString &projectFile, QString *error = nullptr);

    // Parse `path` and rebuild the timeline from it. The existing timeline is
    // left untouched if the file is malformed. On success records `path` and
    // clears modified. Returns false with *error set on failure.
    bool load(const QString &path, QString *error = nullptr);

    // Replace the preview-stitch settings. Marks the project modified and
    // emits previewStitchChanged when the value actually changes.
    void setPreviewStitch(const stitch::PreviewStitchConfig &config);

    // A moved or renamed media file found again: `from` becomes `to` in the
    // media pool and in every clip cut from it. One undo step, like any edit.
    // Returns how many timeline clips changed.
    int relinkMedia(const QString &from, const MediaItem &to);
    // Look on the disk again for every file in the pool and on the timeline,
    // and set the pool's and the clips' missing flags from it: a drive
    // unplugged or plugged back in, a file moved away or back. Not an edit
    // (nothing to undo, not modified). A file seen for the first time is
    // only noted, not reported as replaced.
    MediaRecheck recheckMissingMedia();

    // Replace the output settings. Marks the project modified and emits
    // outputChanged when the value actually changes.
    void setOutput(const OutputSettings &output);

    // Step back/forward one settled edit. A no-op with canUndo()/canRedo()
    // false. Rebuilds the whole Timeline (like load()) -- every ClipItem gets
    // a fresh id -- so a caller tracking "the clip under the playhead" by id
    // must rebind after this returns; projectReset() fires for that. Always
    // leaves the project modified (this session's state no longer matches
    // whatever was last saved, even if the content happens to coincide).
    void undo();
    void redo();
    // Whether the last undo() / redo() changed only the media pool (a
    // file's marks set in the Media tab's preview, an import): the
    // timeline is as it was.
    bool lastStepOnlyMedia() const { return m_lastStepOnlyMedia; }

signals:
    void modifiedChanged(bool modified);
    void filePathChanged(const QString &path);
    void previewStitchChanged(const stitch::PreviewStitchConfig &config);
    void outputChanged(const OutputSettings &output);
    // Emitted after newProject() / resetWithClip() / load() -- and now
    // undo()/redo() -- have rebuilt the timeline, so a consumer can rebind in
    // one place (the granular Timeline signals fire during the rebuild too).
    void projectReset();
    // A measured sync or seam fine-tune was written into the project file
    // (see writeMeasured()): the file is newer than it was.
    void measurementsWritten();
    // A value was measured for the file at `path` (setMeasuredSync and the
    // rest, or onto its timeline clips): what it's stitched and stabilized
    // with changed.
    void sourceMeasured(const QString &path);
    void canUndoChanged(bool canUndo);
    void canRedoChanged(bool canRedo);

private:
    void onTimelineEdited();
    // A clip's sync or seam fine-tune was measured. Not an edit: the project
    // isn't marked modified (opening a project whose clips were never
    // measured would otherwise show unsaved changes nobody made). Instead
    // the value goes straight into the project file, by writeMeasured().
    void onMeasured(int clipId);
    // Keep `clip`'s measured values in m_measured.
    void noteMeasured(const ClipItem &clip);
    // `document` (a project file's or a snapshot's text; `projectDir` as for
    // applyDocument) with m_measured's values in the clips of their sources;
    // the same bytes when nothing changes or it doesn't parse.
    QByteArray withMeasured(const QByteArray &document, const QDir *projectDir) const;
    // Keep the measured values of project file text `document` in m_measured.
    void noteMeasuredIn(const QByteArray &document, const QDir &projectDir);
    // A project opened (load, recover): m_measured starts with what its file
    // `document` has, the undo baseline with it.
    void takeMeasuredFrom(const QByteArray &document, const QDir &projectDir);
    // Write the measured values into the project file on disk, changing
    // nothing else in it -- unsaved edits stay unsaved. Without a file
    // (untitled) the values wait for the first save; if writing fails,
    // they're saved with the next save or measured again next time. (Every
    // clip of a source emits its own signal; once the file has the value,
    // the writes after the first find nothing to change.)
    void writeMeasured();
    // Add every timeline source that isn't in the media pool yet. Skipped
    // while rebuilding, unless `rebuilt` (the rebuild's own call at its end).
    void addTimelineSourcesToPool(bool rebuilt = false);
    // A clip went on the timeline: it takes its file's stitch settings, or,
    // for a file without any yet, gives the file its defaults.
    void stitchNewClip(int index);
    // After a rebuild: every 360 file on the timeline keeps its clips'
    // stitch settings (what an older project, which has them only there,
    // brings); not an edit.
    void takeTimelineStitch();
    // What m_measured has for the file at `path` under its stitch settings
    // now (fileStitch), whatever its clips have.
    SourceMeasured keptMeasured(const QString &path) const;
    // A file's first clip on the timeline: its measured values, if it was
    // measured before (previewed), go onto it.
    void measuredOntoClips(const QString &path);
    // A value kept for a file without timeline clips: into the undo
    // baseline and the project file, and said (sourceMeasured).
    void measuredForFile(const QString &path);
    // The pool's split recordings' gaps (MediaItem::gaps) onto their clips.
    void applySourceGaps();
    void setModified(bool modified);
    void setFilePath(const QString &path);

    // Shared guts of save()/load() and the in-memory undo snapshot() /
    // restoreSnapshot(): serialise / parse the whole document (previewStitch
    // + output + every clip). `projectDir` non-null => clip source
    // paths are stored relative-when-inside-it / resolved against it (the
    // file-facing behaviour); null => paths are used as-is, absolute
    // (the in-memory snapshot behaviour). applyDocument rebuilds the
    // Timeline (m_rebuilding-guarded) and emits projectReset(); it does not
    // touch m_filePath/m_modified -- callers own that.
    QByteArray buildDocument(const QDir *projectDir) const;
    bool applyDocument(const QByteArray &text, const QDir *projectDir, QString *error);

    // --- undo/redo (see the .cpp's top-of-file comment) -------------------
    // Connected to every Timeline signal that's a real edit (the same set
    // onTimelineEdited() watches) plus previewStitchChanged/outputChanged. Starts/restarts the
    // coalescing timer; on the first edit of a new burst, snapshots canUndo/canRedo state (redo
    // history dies the moment a new edit happens).
    void onUndoableEdited();
    // Current live state, serialised the same way save() does but with
    // absolute paths (no project-directory-relative rewriting -- there may
    // be no saved file yet, and it's irrelevant for an in-memory snapshot).
    QByteArray snapshot() const;
    // Rebuild the Timeline from a snapshot() result. Marks modified; does not
    // touch m_filePath. Clears/reinstates m_rebuilding around the rebuild
    // like load() does.
    void restoreSnapshot(const QByteArray &bytes);
    // Drop all undo/redo history (and m_measured, which serves it) and cancel
    // any pending coalescing timer -- called by newProject()/resetWithClip()/
    // load(), which start a fresh editing session that undo shouldn't reach
    // past.
    void clearUndoHistory();

    Timeline *m_timeline = nullptr;
    MediaPool *m_mediaPool = nullptr;
    QString m_filePath;
    QByteArray m_savedEdit; // savedEditHash() of m_filePath as last loaded or saved
    stitch::PreviewStitchConfig m_previewStitch;
    OutputSettings m_output;
    bool m_modified = false;
    quint64 m_changes = 0;
    // True while load()/newProject()/resetWithClip()/undo()/redo() are
    // rebuilding, so the Timeline signals they cause don't set the modified
    // flag / don't recurse into the undo machinery.
    bool m_rebuilding = false;
    std::function<int(const QString &)> m_audioStreamCounter;
    std::function<SourceStitch(const QString &)> m_stitchDefaults;
    // Each media file's size and modification time at the last
    // recheckMissingMedia(), for telling a file replaced in place. Not saved.
    struct FileStamp {
        qint64 size = 0;
        qint64 modifiedMs = 0;
        bool operator==(const FileStamp &) const = default;
    };
    QHash<QString, FileStamp> m_mediaStamps;

    // The measured values, per source file: what the project brought when it
    // was opened, and what was measured since (onMeasured(), setMeasured*()).
    // The one place they're kept for a file without timeline clips (a media
    // item's "measured"). Not edits, so nothing undoes them: every copy of
    // the project gets them -- the file, the undo baseline when one lands, a
    // state undo / redo brings back (withMeasured()). A seam fine-tune or
    // lens colour holds only for the lens calibration and lens guard it was
    // measured through, so they are kept per both and go only into a clip
    // stitched that way: undoing a calibration change brings back the
    // values measured through the old one.
    struct Measured {
        double syncAdjustMs = std::numeric_limits<double>::quiet_NaN();
        std::map<std::string, std::string> seam;   // stitch key -> "seamAdjust" JSON
        std::map<std::string, std::string> colour; // stitch key -> "lensColour" JSON
    };
    QHash<QString, Measured> m_measured;

    static constexpr int kMaxUndoDepth = 100;
    // Coalescing window: rapid-fire edits (a slider drag, a spinbox held
    // down) within this long of each other collapse into one undo step.
    static constexpr int kUndoCoalesceMs = 600;
    QList<QByteArray> m_undoStack;
    QList<QByteArray> m_redoStack;
    QByteArray m_lastSettledSnapshot;
    bool m_lastStepOnlyMedia = false;
    bool m_pendingDirty = false;
    QTimer m_undoDebounce;
};
