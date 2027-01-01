# Roadmap

What's planned for orbis-reframe and how each piece is meant to work. This is
the intended direction, not a promise of dates. It is here so that work
toward one of these items builds the planned design instead of a different
one next to it.

**Before you start on anything here, open an issue** (or comment on the
existing one) with a short plan, so we can agree on the approach and make
sure nobody else is on it. Items marked *maintainer* are being done by the
maintainer; help is welcome on everything else, after that issue. (An AI
agent writes the plan for its person to post, and posts nothing itself;
see [`AGENTS.md`](../AGENTS.md).)

The rules every change keeps are in [`architecture.md`](architecture.md).

## Next, in order

Nothing is scheduled right now. The last item, the clip report, is built;
it and everything else planned are under *Planned, not scheduled* below.

## Other cameras -- ongoing

Not in the order above: each camera is taken up when there are sample clips
or file facts to build on, so this runs alongside the rest.

Each needs sample clips first ([Sample clips wanted](formats/README.md#sample-clips-wanted)),
and goes in as a reader behind the common camera model. What's known about
each is in its document in [`formats/`](formats/README.md).

- **Insta360 X6**: built, experimental, from a contributor's work on the
  common camera model: the X6's facts are its row in the Insta360 reader's
  table (`orbiscore::InsvModel`) and fields read from the file (the focal
  reference, field 27); 6K named, 10-bit clips decoded and stitched with
  the stream's own colour matrix and range, HLG (Dolby Vision mode) clips
  recognised with a shipped HLG -> Rec.709 LUT; a contributor's clip with
  deliberate turns confirmed the IMU axes as the X5's, and a Dolby Vision
  clip exported through the HLG LUT. Left: the same checks on clips of our
  own; the HLG LUT's highlight roll-off; real-time decode at 8K 50 (a
  contributor measured far less than the X5's 8K 30 reaches, not explained
  yet); and **lens guards** -- the X6 has Standard and Premium guards, but
  the clips we have carry no lens-guard profiles, so X6 clips are stitched
  as bare lenses until a clip filmed with each guard shows what the file
  records ([`formats/insta360-x6.md`](formats/insta360-x6.md)).
- **Insta360 X4**: built, experimental, from a contributor's clips in
  every 360 mode (one camera): its row in the Insta360 reader's table (the
  X5's IMU axes and capture timing, measured on a clip turned about every
  axis; the focal reference from field 27; the calibration blocks reversed,
  as its field 80 says), and the stitch reading a calibration frame that isn't
  square (the X4's 8000×6000 per lens) as the centred square the video
  shows, which leaves every other camera's output as it was; the seam
  0.13-0.20°; it plays from its `.lrv` proxy in every mode; its HDR video
  opens as 5.7K. Lens guards: its files carry no profiles, so the row has
  its own, measured on the seam and on a chart clip with each guard (the
  picture +1.4 % larger with the Standard guard, +1.6 % with the Premium),
  and a new clip starts with the guard the file names -- set by hand in
  the camera's menu, or found by the camera's own detection, which often
  misses one. Left: a second camera, for the guards and the reversed
  blocks; the chart calibration (*Calibrate lenses*), which doesn't pass
  on the chart clips we have, for reasons not found yet
  ([`formats/insta360-x4.md`](formats/insta360-x4.md)).
- **Insta360 X4 Air**: built, experimental, from one owner's log and
  a contributor's three clips (8K, 6K, 4K 50, one camera): its row in the
  Insta360 reader's table (the X5's IMU axes and capture timing, measured
  on clips turned about every axis; 6K lenses named as the X6's; the
  focal reference from field 27; none of the X5's own corrections; the
  lens blocks reversed as its field 80 says, the 13-term distortion as
  Gyroflow reads it, the seam 0.07-0.15°); the clips open,
  stitch, play from the proxy, stabilize and export. Left: whether every
  X4 Air writes its calibration so (a clip from a second camera); a split
  recording to try, now that the X4's join; how a lens swap shows in the file
  ([`formats/insta360-x4.md`](formats/insta360-x4.md), with the X4).
- **Insta360 ONE X2**: built, experimental (step 2 of the common camera
  model). Left: the stitch checked against Insta360 Studio's on the same
  frame, the IMU axis map confirmed on a clip with deliberate turns, and
  a clip with a lens guard and one without, to see whether the file tells
  them apart ([`formats/insta360-one-x2.md`](formats/insta360-one-x2.md)).
- **Insta360 ONE R**: built, experimental, from a contributor's 5.7K clips
  (the Dual-Lens 360 Mod, two cameras, firmware v1 and v2): the ONE X2's
  three files, its own row in the Insta360 reader's table, the only
  calibration it writes (field 5) read as an equidistant lens at a
  measured angle, and the telemetry clock's tick told per file, since it
  changed with the firmware. Left: the stitch checked against Insta360
  Studio's, a clip turned deliberately about each axis, the 4K and 3K
  modes, the flat mods
  ([`formats/insta360-one-r.md`](formats/insta360-one-r.md)).
- **Insta360 X3**: built, experimental, from a contributor's sixteen
  clips (every 360 video mode, LOG, Active HDR, Timelapse, TimeShift, one
  camera): the ONE X2's file per lens at
  5.7K, and one file with both lenses side by side in one stream at 4K and
  3K, told from a proxy by the picture size its metadata states; its own row
  in the Insta360 reader's table (IMU axes, the two proxy names, a lens
  correction for 3K alone). Left: the stitch checked against Insta360
  Studio's; a clip turned deliberately about each axis; Bullet Time, which
  records only part of the sphere and is refused
  ([`formats/insta360-x3.md`](formats/insta360-x3.md)).
- **Antigravity A1**: built and supported, from a contributor's 8K clips:
  the trailer's slotted layout read, its own row in the Insta360 reader's
  table (names, proxy, focal reference, how the camera holds its lenses --
  down and up -- so the picture is level and faces the drone's nose), and
  the seam measured (the lens extrinsics' order, the 71 mm baseline, ~200°
  lenses, no drone parts in the stitched picture), the IMU axis map, and
  Horizon lock in flight leveled by the drone's own attitude track (the
  accelerometer also reads the drone's acceleration; step 3's orientation
  track, see *Common camera model*), its own flat preview
  picture on the cards, clips with no audio track, and its GPS lined up
  with the video by matching the GPS speed against the attitude record's
  (the file has no first-frame Unix time), and Direction lock's heading
  held by the attitude's, without drift. A clip in each 5.2K and 4K 100
  mode, in H.264, works as 8K does, with the same calibration and seam
  correction, and 4K 100 plays at its rate; a renamed clip finds its
  recording time and preview file by the name it holds
  ([`formats/antigravity-a1.md`](formats/antigravity-a1.md)).
- **DJI Avata 360**: built, experimental, from a contributor's clips
  (1920² per lens at 100 fps, 3000² and 3840² at 24-60 fps, Normal and
  D-Log M;
  [`formats/dji-360.md`](formats/dji-360.md)): the lens pose is data the
  camera's reader fills in (`orbiscore::LensPose`) instead of Insta360's fixed
  sensor clock and lens yaws (X5 output unchanged); DJI's lens model, a
  θ-polynomial with a tangential pair, beside MEI on every path that
  projects a lens; `camera::DjiReader` -- the schema picked by product
  name, the master lens on track 0, the mount (the nose measured from the
  sun) and usable field of view per product (`orbiscore::DjiModel`), the
  cover picture as the preview, GPS from the metadata at 10 Hz, D-Log M
  named for DJI's own LUT
  in the Colour panel; where the drone's body shows in each lens, a mask
  per lens (`orbiscore::LensMask`) the stitch leaves out of the blend and its
  measurements. Chart calibration stays MEI-only and says so.
  Stabilization from the camera's fused attitude (the file has no raw
  gyro): DJI's 4 kHz quaternions as an orientation-only track, read from
  the `.OSV` (the `.LRF` keeps a quarter of them), the IMU's axes and the
  timing measured against the picture's own rotation on six clips.
  Left: the stitch checked against DJI's own; whether the IMU sits turned
  1-2° about the forward axis (a second drone would settle it).
  The Osmo 360 and Air follow when their clips can be measured.
- **DJI Osmo 360 II**: built, experimental, from a contributor's 16 clips
  (8K at 24-60 fps, 6K at 24 and 60, Normal colour, one camera;
  [`formats/dji-360.md`](formats/dji-360.md) §7): its own row beside the
  Avata 360's (`orbiscore::DjiModel`: the upright mount, the attitude's
  axes, measured against the picture on every clip), recognised by its
  metadata, since its files don't name DJI as the maker; each frame at its
  own time from the file, as the camera drops frames when a recording
  starts; and the proxy placed by both files' stamps, as it starts up to
  50 ms before the clip (`camera::Part::proxyLeadUs`). Left: the seam on far
  detail, and with it which of the file's three calibration pairs stitches
  best (everything in the clips is near); D-Log M, slow motion and
  SuperNight; lens guards; GPS from DJI's remote; where the lenses see the
  camera itself.
- **GoPro MAX / MAX2**: stitched in the camera into an equi-angular cubemap
  over two streams, so no lens model: the cube is data in the stitch
  (`StitchGpuParams`' cube layout, the shared shader's `cubeSample`,
  `orbiscore::EacCubeStitcher` on the CPU), and `NativeStitchSource` opens
  a MAX clip on every path a fisheye clip has. Every GPU path (decode, the
  fused view, the viewport's lens frames, export, the privacy blur) takes
  the picture through one shader function, so the cube is a branch of that
  function, not a source of its own that would have to copy it. What
  differs per model and mode is a row of the GoPro table
  (`orbiscore::GoproMode`): the cube layout (used when the file doesn't state it in `PMOD`), the IMU axes
  and the picture's lag behind the frame times; a clip without a row opens
  untested. Built for the MAX's 5.6K (formats/gopro-max.md, measured on a
  contributor's four takes), and a take in chapters opens as one clip, the
  chapters placed by the camera clock their telemetry carries
  (formats/gopro-max.md, *Chapters*).
  Next, each with the measurement that says it worked:
  - The seam's parallax: the lenses are ~23 mm apart sideways and ~36 mm
    along the axis, so near objects disagree across the lens boundary; the
    depth-aware seam's idea in the cube's overlap. Measured by the seam
    metric at the lens boundary and the face edges, reported apart (only the
    lens boundary is parallax-limited); the cross-fade's number to beat is
    the one FFmpeg's stitch leaves on the same frame.
  - The 3K mode and the MAX2: a row each, from clips (stream size, `PMOD`,
    the IMU axes and lag measured from the picture as for the 5.6K).
  - Horizon: `CORI` is the camera's own orientation a frame, a candidate
    to compare Horizon lock against.
  - GPS (`GPS5`): the MAX records it with GPS switched on; the clips at
    hand were filmed with it off. Needs a clip filmed with GPS on, and is
    measured as the other cameras' GPS is: lined up with the IMU's
    acceleration, shown in titles and gauges.
- **Insta360 Luna**: a flat camera, so the flat-video path; needs the
  10-bit / log handling there, through LUTs.
- Not planned: the ONE X / ONE RS.

## Planned, not scheduled

- **Clip report, follow-ups**: a file a camera's owner makes in the app
  and attaches to an issue, carrying what we otherwise learn from their
  clips, so support for a camera can start before any footage changes
  hands. Built ([the manual](manual/media-information.md#clip-reports)):
  - **File ▸ Clip report…** for any file, also one the app refuses;
    **Save clip report…** on a clip's menu in the timeline and the Media
    tab; a button in the message when a clip won't open or be added; and
    `orbis-reframe --clip-report FILE… [--measure] [--pictures] [-o
    report.json]`, answered before Qt starts. The dialog shows the report
    as sections before it is saved. Nothing is sent anywhere.
  - One pretty-printed JSON file (`camera::MakeClipReport`, format 2),
    50-400 KB on our clips: the app's diagnostics; the take's files; each
    file's container (box tree, streams, codec headers, index statistics);
    the camera family's own metadata decoded without its schema
    (`CameraReader::report`: Insta360's trailer records and metadata,
    DJI's djmd samples, GoPro's GPMF); what the reader made of the clip
    and every warning it gave while reading (defaults taken, parts left
    out, a refusal); IMU and GPS statistics; and for a split recording
    how each part is coded against the first and whether frames and
    motion data carry on across each join. A file no reader claims gets
    its container, the bytes after its boxes and its data streams' first
    packets.
  - Opt-in: our measurements as numbers -- the seam fit, the lens colour,
    the sync fine-tune and the IMU axis map measured from the picture
    (`orbiscore::FitImuAxisMap`: the camera's turn between frames tracked
    in low-res unstabilized frames, fitted against the integrated gyro
    for the lag, the nearest signed axis permutation and the gyro's
    scale) -- and pictures: the camera's preview, both lenses and the
    stitched sphere at three times, shown before saving and saved beside
    the report.
  - Privacy: no folder names, no GPS positions or altitudes (also doubles
    in unknown fields that look like a position), the serial replaced by
    its length and a SHA-256 prefix; the report says so at its top.
  - When the app refuses a split recording's later part, the message
    names what differs with both values (`orbiscore::CompareLensStreams`).
  - Left: the axis fit needs a clip with deliberate turns (a ride with
    the rider in view gives no clear answer); the spectra of
    `residual_stab --diagnose` stay in the tool; a camera family with no
    reader gets only the generic parts, and a family's own part comes
    with its reader; reports from real owners will show what the sections
    miss.
- **Clip mode**: cut clips out of a recording and export each one on its
  own, without the timeline -- for footage that is only stitched,
  reframed and stabilized here and edited further in another program.
  Built ([the manual](manual/main-window.md#cutting-clips-from-a-360-video));
  what's left is under *Order* below.
  - *A video's own settings.* Each 360° video in the **Media** tab has its
    own stabilization and colour, saved in the project and undoable; its
    preview uses them, and the **Stabilization** and **Colour** sections
    edit them while it's previewed. A clip cut from the video, and the
    video put on the timeline, start with a copy of them; changing them
    later doesn't change clips already made. Until they're first edited a
    video has none of its own: its preview takes the last 360° timeline
    clip's stabilization and no colour, and the video put on the timeline
    takes the stabilization of the clip before it, as any new clip does.
    In the project file they're in the video's media entry, written only
    for a video that has them; they raise the format version, since an
    older build would lose what the user set.
  - *A video's stitch settings and measurements* belong to the file, not
    to a clip on the timeline. Its stitch settings (lens guard, stitch
    method, seam colour blend, seam flow, lens calibration) are kept in
    its **Media** tab entry (`MediaItem`), the one place they're set; the
    **Stitching** section edits them, on the timeline and in a preview
    alike, and its **Apply to all** reaches every 360° file in the
    project. What is measured from the file (sync fine-tune, seam
    correction, lens colour) stays kept per file as now, outside undo.
    Every clip of the file -- on the timeline, in clip mode, being
    exported -- carries a copy of both, set whole whenever the file's
    change, so the viewport, the exports and the subject tracker go on
    reading them from the clip. A file added to the project starts with
    its camera's defaults: the lens guard its file offers, the new
    stitcher with seam colour blend and seam flow, and the camera's kept
    lens calibration if there is one -- not the nearest clip's, as
    before. They become its own when its first clip goes on the timeline
    or they're edited. Loading a project keeps the file's own.
    - *In the project file* a timeline clip keeps its `stitch` and
      measured values as now, where older builds read them. The media
      entry has them only for a file without a timeline clip (previewed,
      or with clips only), so a project whose files are all on the
      timeline is written as before. On load the media entry's values are
      taken, else the file's first timeline clip's. Neither raises the
      format version: an older build has nowhere to keep them for a file
      not on its timeline, leaves them out and measures again. Measured
      values keep the lens calibration they were measured through.
    - *Measuring* covers every file in use: on the timeline, with clips,
      or previewed. A previewed file is measured first, a few seconds
      after it opens, so clicking through the Media tab starts nothing.
      Opening another file cancels a running measurement only for a file
      nothing else needs (no clips, not on the timeline); one that is
      needed keeps its place in the queue. Nothing is measured while
      playing, as now. The seam analysis (depth-aware seam) covers the
      clips' stretches, never a whole previewed video.
  - *Clips.* A clip is a whole clip as the timeline has them (`ClipItem`:
    the source, its in and out, reframe keyframes and panes, stabilization,
    colour, effects, privacy blur), kept in the project beside the
    timeline, with a name (*video 1*, *video 2*, ..., renamable) and ids
    of its own. Any number from one video, overlapping or not. A clip is in
    the project from the moment it's started, and every edit to it is saved
    and undoable like any other; nothing waits for a "save clip". The
    project file gets the list of clips (older files load with none). The
    file's stitch settings and measurements (above) serve every clip of
    it. Reframe keys are in the video's own time already, so a
    clip copies onto the timeline as it is.
  - *A clip's copy on the timeline* is a clip of its own: an edit to one
    doesn't reach the other, so that one clip can be used twice in
    different ways. It keeps the clip's name and which one it was made
    from (`ClipItem::name`, `mediaClipId`), so its menu can go back to that
    one (**Edit in clip mode**) and take all its settings again (**Update
    from clip mode**; from the clip's own menu, **Update on the
    timeline**, for every copy). A split clip keeps only the name.
  - *In the Media tab* a video's clips are listed under it, folded or open;
    selecting one opens it in the preview. Right-click a clip: **Edit**,
    **Rename**, **Duplicate**, **Export...**, **Delete**, **Add to
    timeline**, **Update on the timeline**, **Speed**; dragging one onto
    the timeline puts a copy there. Right-click a video: **Create
    clips...**, which opens its preview. A video with clips can't be removed
    from the project; a missing video's clips are missing with it. The grid view shows a video's clips as tiles
    after it, the video's tile with a fold arrow and the number of clips.
  - *The preview is clip mode* -- not a mode beside it. Previewing a video
    shows, in the timeline's place, the video on one track, its clips
    under it (stacked where they overlap) and the selected clip's keyframe
    lane. **Back to timeline** leaves it, as does `Esc` with no clip
    selected; clicking that area no longer does.
    - *Nothing selected* is the video: `Space` plays all of it, dragging
      the view only looks around (no keys), and the settings sidebar edits
      the video's own settings: **Stitching** (the file's), **Stabilization**
      and **Colour**. Its clip sections (**Reframe**, **Split screen**,
      **Effects**, **Privacy**, **Audio**) are disabled, saying to select
      a clip or start one with `I`.
    - *A clip selected* is that clip, and the playhead stays inside it:
      `Space` plays to its out and stops there (and from its in again),
      `Home` / `End` go to its in and out, and the player bar's progress
      and time are the clip's, from 0:00, as in the exported file. The
      picture is the clip as it exports; the settings sidebar edits it,
      every section as on the timeline: the same panels, not a sidebar of
      its own. `Esc` goes back to the video.
    - *The timeline's things*: the sidebar's **Picture in picture**,
      **Overlay** and **Transition** tabs are disabled in clip mode, and
      the Overlays and Transitions libraries' drops are refused: a clip
      has none of them.
    - *Selecting*: a first click on a clip, or on the video's track,
      selects it; the playhead stays where it is, or goes to the clip's in
      if it was outside the clip. A second click on what's selected moves
      the playhead there, and so does dragging along it. The ruler above
      the tracks moves the playhead in one click (inside the selected
      clip). Changing the selection while playing pauses, but for `I` and
      `O` (below).
    - *Cutting*: `I` starts a clip at the playhead, running to the end of
      the video, and selects it; playback goes on. `O` ends the selected
      clip at the playhead. While playing, it also selects the video again
      and playback goes on, so clip after clip is cut in one pass; paused,
      the clip stays selected and the playhead where it is. `[` / `]` trim
      it as on the timeline, and it stays selected; dragging a clip's edge
      makes it longer or shorter, the viewport showing the frame at the
      edge. `K`, `M` and
      the other editing keys work on the selected clip as on the timeline.
      `I` sets no keyframe: the view stays where it was, and the clip shows
      as one without keyframes (◇, the **Reframe** section's warning) until
      `K` sets one.
  - *Export*: `Ctrl+E` (**File ▸ Export**) exports what is shown -- the
    selected clip in a preview, otherwise the timeline -- and the dialog's
    title says which. A clip renders as a one-clip timeline through the
    existing export, so it comes out frame for frame as the same clip on
    the timeline; the file is named after the clip, in the project's
    `exports/`. The output settings (shape, size, frame rate) stay the
    project's; a shape per clip (one vertical, one landscape) is planned
    for later.
  - *Not in a clip*: transitions, overlays, titles, gauges and extra audio
    tracks; they belong to the timeline. Looping playback is a feature of
    its own, not part of this.
  - *Order*: (1) the video's own settings; (2) its stitch settings and
    measurements in the media list; (3) clips, the Media tab's list and
    the preview's tracks and keys; (4) exporting a clip. Later: a
    **Clips only** filter in the Media tab, the output shape per clip, and
    exporting several clips at once (*Batch export*, below).
- **Video effects** (*maintainer*), more of them: a library of effects in the left
  sidebar's **Effects** tab, dragged onto a clip and adjusted in the
  right sidebar. Built: the library, a clip's effects (`fx::ClipEffects`
  in `src/core/ClipEffects.h`: at most one of each, in the pipeline's
  fixed order, saved per clip) and the first effects, a colour look (a
  creative LUT after the grade: one of the built-in looks (Black & White,
  Deep sky, Teal & orange, Faded film; each a formula sampled into a LUT,
  `src/core/LookPresets.*`), or a `.cube` of the user's,
  copied into the project's `looks/`), sharpen (an unsharp mask on the
  luma, its own pass, `sharpen.comp` and `src/core/Sharpen.h`, as it needs
  the neighbouring pixels), a vignette and film grain, on every
  render path (`clip_effects.glsl` and its C++ twin, right after the
  grade). Lens filters are video
  effects too: a **computed ND** filter -- the motion blur a longer
  shutter would give, with a strength in stops and ND16 / ND32 / ND64
  presets that multiply the exposure time the camera recorded per frame
  (up to one frame interval), blurred along the stabilized view's motion
  (from the gyro and the keyframes) and the scene's (optical flow, with
  the view's motion alone as the fallback); a **graduated ND** that
  darkens the sky against the horizon on the sphere, so it stays on the
  sky however the view is reframed; diffusion / mist and a star filter
  (streaks from bright points). More looks (sepia, retro, bleach bypass,
  cross-process, day-for-night), an HDR look (local contrast and tone
  compression, its own pass; not HDR export), colour pop and split
  toning, a motion trail (neighbouring frames, as the computed ND), speed
  zoom, tilt-shift, lens flare held on the sun's place on the sphere and
  light leaks, chromatic aberration, letterbox bars, stylised effects
  (VHS, glitch, scanlines) and handheld shake on the view. Also light
  trails, a frame delay (time slice) and an empty scene (passers-by
  removed on a tripod shot), all from neighbouring frames; later, with a
  model that cuts out people or the sky, echo trails and a new sky.
  The split screen layouts (side by side, stacked, grid, large + small)
  join the library
  as **Layouts** to drop on a clip: a drop sets the clip's split, as its
  **Split screen** section does. Split screen isn't an effect -- it is
  several views into the sphere, not a filter on the flat picture -- so
  it keeps its own section and its place in the clip. To settle when
  they're built: a few effects (graduated ND) run on the sphere before
  the reframe; room for the audio effects in the same tab; what preview
  costs (the viewport shows the same blur as the export).
- **The GPU stitch only** (*maintainer*): the CPU stitch fallback goes. It
  can't play 5.7K / 8K in real time, differs visibly from the GPU export,
  and doubles the work on every stitch and view feature. A graphics card
  with Vulkan is required; decoding on the processor still feeds the GPU
  stitch where the card can't decode a clip's codec. The first step is
  built: clips decoded on the processor or through VA-API go into the GPU
  stitch's lens images as they come from the decoder, so they play and
  export through the same GPU view pass as the rest (their exports are
  identical to a Vulkan-decoded clip's), and VA-API clips' seams are
  analysed ahead as the rest are. What's left: the CPU stitch and the
  conversion to RGB that feeds it go. The GPU tests
  run in CI on Mesa's software Vulkan (lavapipe). When the GPU stitch can't start
  on a clip (not enough graphics memory), it plays from the camera's
  preview file instead, if it has one, rather than showing no picture;
  an export stops with the clip named. Playing from the preview files is
  built (View ▸ Play from preview files, offered when a clip plays
  slowly); switching to them on its own comes with this.
- **`lib/orbis-core/` as its own repository**, once its API settles.
- **Highlight markers, follow-ups**: the camera's marks are built (X5,
  record type 10, [X5 format](formats/insta360-x5.md) §4.3): dots on the
  clip, read from the file and not saved in the project, `Ctrl+↑` / `↓`
  to jump; and so are your own (`M`, `Shift+M` or the dot's menu deletes
  one) and hiding a camera mark per clip, both saved in the project
  (format version 21) and undoable, and the same on a file previewed in
  the Media tab, copied into a clip made from it. Left: what the record's
  other six
  lists hold,
  whether marks made in the phone app reach the file, and other cameras'
  marks (the ONE X2 writes the same record; GoPro's HiLight tags) once
  clips with marks show them.
- **The new stitcher** (*maintainer*) -- built, the default for new clips,
  still marked experimental; follow-ups below. The old stitcher's
  depth-aware seam moves and bends the picture round the seam in playback:
  one stitch distance per stretch of the seam is too coarse, so it is
  ambiguous between frames, which needed the per-clip analysis to settle.
  The new one is built as layers on a template, each one worked out from the
  frame and the frames just before it (a seek measures those first), with no
  background analysis, chosen in the Stitching section's *Stitcher*:
  - **Template** (built): the lens model from the file or the clip's chart
    calibration, the guard profile, a fixed cross-fade; nothing measured from
    the video.
  - **Seam colour blend** (built): the two lenses' colour ratio per stretch
    of the seam, from what both see in the overlap near the seam over each
    frame and the quarter second before it; each lens moved half of it,
    fully near the seam and fading out by 30° from it, so neither lens's
    picture changes further away. With it, a low sun's haze in one lens
    (veiling light), measured per stretch as the old stitcher does, taken
    out of that lens round the seam before the colour is matched. A setting
    of its own.
  - **Seam flow** (built): per frame, optical flow both ways in the overlap,
    averaged over the frame and the four before it; each lens warped by a
    share of it growing to half at the seam, so near things crossing the
    seam join up while the rest keeps the template's geometry. Where the
    strips are bright and featureless (clipped sky, the sun's veil) both get
    the same fixed pattern first, so the flow there stays zero instead of
    arbitrary and doesn't drag the scene beside it round. A setting of its
    own. With it and the seam colour blend, the lenses meet in a narrow
    fade (±0.75°) on the seam instead of the template's cross-fade over
    the whole band, which mixes both lenses at their softest; per stretch
    of the seam the fade widens to the whole band where the lenses still
    differ near the seam after the flow and the colour match (the sun's
    haze and rays in one lens, a near thing the flow can't line up), from
    the frame and the four before it. The flow is Dense Inverse Search (DIS)
    in a compute shader, the same on every GPU (OpenCV's DIS on the CPU
    stitch fallback), each scale's flow smoothed as far as the pictures
    allow (variational refinement), which halves how much the warp bends the
    picture along the seam. NVIDIA's flow hardware (`VK_NV_optical_flow`) is left
    out for now: on strips this small the shader is fast enough, and the
    hardware would make an export depend on the GPU's vendor; worth trying
    only if it measures clearly better.
  - **Projects**: new clips get the new stitcher with its seam colour blend
    and seam flow on; a project that doesn't name a clip's stitcher is from
    before that and keeps the old one, and a clip added to a project takes
    its neighbour's. The old stitcher stays selectable until a decision to
    remove it, measured with `tools/stitch_bench` against Insta360 Studio's
    exports.
  - **Follow-ups**, each measured before anything changes: whether the seam
    flow should join near things (gloves, handlebars) more fully, against
    the sharpness it costs; the CPU stitch fallback's flow, which matches the
    GPU's less well on near things; lens 1's small turn against the
    file's lens data, which the camera's own thumbnail applies on the X5
    (0.2-0.3° since the reader puts each calibration block on the lens
    field 80 names and reads the 13 terms as Gyroflow does, which brought
    the X5 to within 0.05° of Studio at the seam); chart
    calibration of the A1 and ONE X2; and references for the cameras other
    than the X5, perhaps the stitched thumbnail each file carries.
- **Common camera model** -- built: the camera-specific code sits behind
  one description of a clip, so each new camera is a reader, or a row in
  its reader's table, not a set of branches through the pipeline. Three
  readers (Insta360's `.insv`, DJI's `.OSV`, GoPro's `.360`) cover eight
  models today (*Other cameras*); what is left is cameras, each from its
  clips.
  - Built, step 1 (a pure refactor on the X5; stitched frames, the
    stabilizer's output and an NVENC export byte-identical before and after
    on the X5 sample clips): `camera::ClipMetadata` behind one cached
    `camera::ReadClipMetadata(path)` in `src/camera/` -- model / firmware /
    serial, projection kind, the lenses with their calibration and which
    file and stream each comes from, colour and log profile, lens-guard
    profiles, capture-mode name, the proxy file, telemetry facts -- and on
    demand the IMU (`ReadClipImu`, an `orbiscore::ImuTrack`: samples, axis map,
    video <-> IMU timing, readout), the GPS track and the vehicle's lean and
    G-forces (`ReadClipTelemetry`: an `orbiscore::GpsTrack` and an
    `orbiscore::MotionTrack` in the clip's video time) and the preview picture
    (`ReadClipThumbnail`). One reader per camera family, asked in turn
    (`Insta360Reader`, `DjiReader`, `GoproReader`); each family's
    per-model differences are a table in `lib/orbis-core/`
    (`orbiscore::InsvModel`, `DjiModel`, `GoproMode`). Insta360's row holds
    what the file doesn't say and was measured per model: the IMU axes,
    the mount, the telemetry clock, the capture timing, file and proxy
    names, the capture-mode names, how the calibration string is read,
    a lens correction (for one capture mode alone where only that needs
    one), the lens-guard profiles where the files carry none
    and what the camera's guard setting means. The stitch, sync, seam, stabilizer, export, plate
    scan, thumbnails, the Media information panel and the media pool's mode
    names read clips only through it; `GyroStabilizer` no longer knows the
    `.insv` timing.
  - Built, step 2: the ONE X2 as the first real second camera -- two files
    per take, one per lens (experimental, see *Other cameras*). The picture
    sources open each lens from its own `LensSource`, and the Insta360
    reader pairs the take's files, reads the 40-token calibration and the
    ONE X2's ms telemetry; the take is one clip in the media pool and the
    project (either file names it, both are saved and checked for missing
    media); its media card shows a preview stitched from the lens pictures
    in the file; the IMU axis map and the sync are measured on its clips.
  - Built, step 3: the DJI reader (the Avata 360: a second lens model,
    lens masks, an orientation-only track) and the GoPro reader (the MAX:
    an in-camera cubemap as data in the stitch, `Projection` and
    `StitchGpuParams::eacCube`), both in *Other cameras*; the readout time
    read from each clip where the file has it (Insta360, DJI), and the
    GoPro's picture lag per mode in its table. The orientation track was
    built first, from the Antigravity A1:
    `orbiscore::ImuTrack::orientation`, world up and a fixed horizontal
    direction (the flight controller's north) over time in the IMU's axes.
    The stabilizer levels against its up instead of the accelerometer
    wherever the track has it (Horizon lock's anchor, the auto-level), and
    holds the heading to its north, so Direction lock doesn't drift. In
    video the 1 kHz gyro still carries all rotation; a 50 Hz orientation
    isn't smooth enough to stabilize with on its own, as the camera moves
    between its samples. A timelapse is different: each frame needs only
    the orientation across its own readout, and that is what the X5 stores
    there in place of the gyro. A track with an orientation and no gyro
    samples is stabilized from the orientation alone (built for the X5's
    timelapse, then the DJI Avata 360's 4 kHz fused attitude, and the X5's
    Interval photos, up only, one sample a photo; GoPro's
    `CORI` would plug in the same way), each frame placed by its own time
    (`orbiscore::ImuTrack::frameTimes`), since a timelapse's frames needn't be
    evenly spaced.

  New camera support keeps its differences in data -- the reader's
  per-model table, fields read from the file -- not in model checks spread
  through the code.

- **Audio effects**: audio effects in the same **Effects** library as the
  video effects (see *Video effects* above), after them: EQ, compressor, the existing
  noise filters as presets. Also for the sound: music that goes down
  under speech, a look-ahead limiter, loudness to a target in the export,
  and marks on the music's beats to snap cuts to.
- **Keyframes**: hold keys, choosing the easing new keys get (smooth now).
- **Move presets**: popular camera moves dropped on a clip as ordinary
  keyframes -- spin, tiny planet out and back, planet spin, tunnel dive,
  barrel roll, planet to globe, look back, drone pull-back, crash zoom,
  pan sweep, tilt reveal, slow push-in, fisheye pop. Full turns need keys
  that can turn more than half way round (intermediate keys first,
  unwrapped angles later).
- **Transitions**: more types -- dip to a colour, wipes (straight, clock,
  iris, barn door), a whip pan, push / slide, zoom blur, spin blur, luma
  fade, blur dissolve, flash and glitch; and 360 ones that move the view
  across the cut: sky swap, ground swap, planet swap, tunnel dive, globe
  roll, portal, spin through, and matching the direction of travel. A 360
  transition is an animated offset on top of each clip's keyframes, not
  keys of its own. Also: J and L cuts and an equal-power crossfade for
  the sound, dragging the edges to set the length, transitions on
  overlay tracks.
- **Track subject**: automatic zoom; finding a lost subject again; then a
  dolly zoom, the subject held at one size while the camera really moves
  towards or away from it.
- **Smaller project files**: privacy regions dominate the file; store fewer
  frames per region (those interpolation reproduces) and fewer numbers per
  frame, still JSON, with a reader for the old format.
- **Royalty-free music library**: an opt-in panel that searches a
  royalty-free catalogue and downloads tracks as ordinary local files -- the
  one allowed network feature.
- **Batch export** / render queue: several exports one after another --
  with *Clip mode* (above), the clips selected, one file each.
- **360 clip as an inset**: a second 360 clip's own view as picture in
  picture.
- **360 export**: the stitched sphere as a 360 video (equirect, with the
  metadata players need) for YouTube 360, headsets and other editors,
  beside the flat export, which stays the main one. To settle in a plan:
  colour, LUTs and effects on the sphere instead of the flat view, which
  way is front, and what happens to titles, insets and flat clips.
- **360 photos**: `.insp` photos as stills on the timeline, reframed with
  keyframes like a clip, and exported as a flat photo; later DNG and HDR
  brackets. Built first: an Interval series opens as a timelapse (one
  clip, a photo per part), plays, levels by the gravity the camera stores
  with each photo, and exports. Its GPS waits for a sample series whose
  fix changes: on ours every photo carries one stale fix
  ([`formats/insta360-x5.md`](formats/insta360-x5.md) §3.6).
- **Speed ramps**: speed keyframed inside a clip instead of one speed per
  clip. Every conversion between timeline and source time follows the
  curve: playback, export, keyframes, overlays, privacy regions,
  stabilization.
- **Time freeze**: time stops on one frame while the view keeps moving
  through the frozen sphere along its keyframes; likely the same time
  mapping as speed ramps (speed 0), so designed with them.
- **Reverse / boomerang**: a clip or part played backwards, or forwards
  then back; needs backward decoding of long-GOP footage.
- **Direction lock, less drift**: Direction lock holds its heading from the
  gyroscope alone, which drifts 8-16° a minute on an X5. The gyro's bias
  can be measured where the camera stands still (it is stable per camera),
  and the heading corrected from the GPS course where a clip has one.
- **ProRes export** (maybe DNxHR) for handing off to other editors, beside
  H.264 / H.265.
- **Shooting modes**: the camera's special modes recognised and processed
  as such -- TimeShift / hyperlapse, bullet time, Starlapse. Timelapse is
  built on the X5 and the A1 (the X6's needs a clip to measure its IMU
  axes). Sample clips wanted.
- **HDR export**: keep HLG / PQ through to a 10-bit HDR export, beside the
  SDR route. The 10-bit SDR export (HEVC Main 10) is the base it builds
  on; it still needs HDR levels kept through the pipeline, HDR tagging and
  metadata, and an HDR-aware Colour panel; HDR on screen depends on the
  compositor.
- **Video noise removal**: denoising low-light and evening footage; not
  researched yet -- talk first.
- **GUI tests**: `objectName`s on the remaining actions and widgets, and the
  offscreen main-window test grown panel by panel.

## Stretch goals

Bigger, not researched far yet -- talk first.

- **Face blur** (plates are done): next a backward pass in the plate scan,
  then faces, then an automatic mask for the camera's own vehicle.
- **Object blur**: blur anything the user draws a box on, followed like
  "Blur a plate…"; things fixed to the vehicle (speedometer, phone) stay put
  on the sphere with no tracking.
- **AI quick edit** (a first cut made automatically, as an ordinary
  editable timeline).
- **AMD and Intel**: best-effort today; testing on real cards is welcome.
- **Windows build**: cross-compiled with MinGW-w64, with the same bundled
  FFmpeg as the AppImage.


## Ruled out

Not wanted, unless something changes a lot:

- Live view, camera control and streaming: the app edits recorded files.
- Colour conversion built into the stitch or decode (it's the clip's LUT).
- Shipping or downloading camera makers' LUTs: they carry no licence. Users
  download the maker's zip and load it as it is.
- X11 / XWayland.
- Flatpak.
- Network access outside the opt-in music library.
- Translational stabilization by depth and view synthesis.
- Dolly zoom as a move preset for any clip: one viewpoint can't fake the
  camera moving forward (on a tracked subject it can work, see *Track
  subject*).
- Thumbnails along the video track, backward tracking in Track subject --
  unless users ask.
- Split screen panes that pick their own angles: each pane's keyframes
  and Track subject in a pane already do it.

## Good places to help

- **Sample clips** from cameras other than the X5 (see
  [Sample clips wanted](formats/README.md#sample-clips-wanted)).
- **Testing on AMD and Intel GPUs**, with the diagnostics from Help ▸ About.
- **Tests**: offscreen tests for panels that have none, `objectName`s where
  they're missing.
