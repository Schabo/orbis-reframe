# The main window

This page is a tour of orbis-reframe's window: what each part is called,
what it's for, and which chapter covers it in detail. The later chapters use
the names from here.

Without a project open, the window shows the **project library**, your
projects as cards; see [Projects and export](projects-and-export.md#the-project-library).
With one open, it looks like this:

![The orbis-reframe window with a project open](images/main-window.jpg)

1. The **viewport**: the picture.
2. The **player bar**, for watching: play, step, jump, the progress bar,
   speed, volume and full screen; see [The player bar](#the-player-bar).
3. The **media sidebar**, with the project's media and the titles; see
   [The media sidebar](#the-media-sidebar).
4. The **edit toolbar**: trim, split and keyframe buttons, and the
   timeline's zoom.
5. The **timeline**: your clips, overlays and audio, in time order.
6. The **settings sidebar**, here on its **Video** tab.
7. The settings sidebar's **tabs**.

The title bar shows the project's file name, or *untitled* for a project
that hasn't been saved yet. A `*` after the name means there are unsaved
changes.

## The viewport

The viewport shows the video as your export will look: a flat picture cut
out of the 360° sphere. Its shape follows the project's aspect ratio
(16:9, 9:16, 1:1 or 4:3, set in **File ▸ Project settings…**), so what you frame
here is what you get.

| To | Do |
|---|---|
| Look around | Drag with the left mouse button. |
| Zoom in or out (narrower or wider view) | Turn the mouse wheel. |
| Move an overlay (a picture in picture or a title) | Drag it. The pointer changes to a four-way arrow over one. |
| Remove a privacy blur | Right-click it. See [Privacy blur](privacy.md). |

Looking around only changes what you see right now. To make the export
follow a view, you set **reframe keyframes**, covered in
[Reframing](reframing.md).

## The media sidebar

The sidebar on the left of the viewport holds what you put on the
timeline, on four tabs: **Media** (<img src="images/icons/tab-media.png" width="24" alt="">),
the files you work with, **Overlays** (<img src="images/icons/tab-overlays.png" width="24" alt="">),
ready-made titles to put over the video (see [Titles](titles.md)), **Transitions**
(<img src="images/icons/tab-transitions.png" width="24" alt="">), to go
over from one clip to the next at a cut (see [Transitions](transitions.md)), and
**Effects** (<img src="images/icons/tab-effects.png" width="24" alt="">), to
change the look of a clip, such as a vignette (see [Effects](effects.md)). The icons along its
top pick the tab. The `<` button at its top-left closes the
sidebar and leaves a slim strip at the window's edge; the `>` button on the
strip opens it again. `Ctrl+B` does both. To make it wider or narrower,
for example to read long file names, drag its right edge (the pointer
becomes a two-way arrow there); double-click the edge to go back to the
default width. orbis-reframe remembers whether it was open and how wide.

**Media** lists the project's media: every file you've imported, and every
file used on the timeline. The files stay where they are on your disk, and
the project only remembers where they are, unless you have them
[copied into the project](projects-and-export.md#copying-media-into-the-project).
The list is grouped by the folder
each file is in, and sorted by name. Each file shows a small picture, its
name, its kind (*360°*, *Video* or *Audio*) and length, and its resolution
and frame rate. A 360° clip's resolution is the camera's recording mode
(*8K*, *5.7K*, ...), as in [Media information](media-information.md); a
clip whose mode the app doesn't know, or can't read because the file is
missing, shows the size of its lens pictures (*3840×3840*). An orange check mark in a circle, to the right of the name, means the file is used on the timeline. A file that can't be
found any more is shown in red with *File not found*; this follows the disk
while the app runs, so a file that's put back, or a drive that's plugged in
again, turns normal again by itself. So does the card of a file that
couldn't be read, once a good copy replaces it. Click a folder's name
to fold it away.

The last two buttons at the top of the tab switch between this list and a
**grid** of pictures: every file's picture with its name and kind under it,
all folders' files together (the folder is in a file's tooltip). The grid
works like the list: a click selects a file, a double-click or a drag puts
it on the timeline, and the table below applies to both. `Ctrl` +
mouse wheel makes the pictures bigger or smaller, in the list and in the
grid -- orbis-reframe remembers the view and each view's size.

The microphone button left of them shows or hides the cameras' **backup
audio**: an X6 writes an uncompressed `<clip>_backup.wav` copy of a clip's
sound, and those stay out of the way until you ask for them. A backup file
that's on the timeline always shows. This too is remembered.

| To | Do |
|---|---|
| Add files | **Media ▸ Import files…** (`Ctrl+I`), the first button at the top of the tab (<img src="images/icons/import-files.png" width="24" alt="">), or drag files from your file manager onto the list. |
| Add everything in a folder | **Media ▸ Import folder…**, the second button (<img src="images/icons/import-folder.png" width="24" alt="">), or drag the folder onto the list. Every video and audio file directly in it is added (not its subfolders). |
| Copy files from a memory card, or anywhere else, into the project | **Media ▸ Copy files into project…** or **Copy folder into project…**, also in the third button's menu (<img src="images/icons/copy-into-project.png" width="24" alt="">). The files are copied into the project's own folder and the copies added here; the originals stay as they are. See [Copying media into the project](projects-and-export.md#copying-media-into-the-project). |
| Make the project folder hold all its media | **Media ▸ Copy all media into project…**, also in the third button's menu: every file the project uses from somewhere else is copied into its folder, and the project uses the copies. See [Copying media into the project](projects-and-export.md#copying-media-into-the-project). |
| Watch a file before putting it on the timeline | Click the play button on its picture (it shows when the mouse is over the file), or select it and press `Space`. See [Previewing a file](#previewing-a-file). |
| Put a file on the timeline | Drag it onto the timeline, or double-click it. A 360° clip goes onto the video track, a video onto an overlay track as a picture in picture, an audio file onto an audio track; see [The timeline](timeline.md). You can select several files and drag them together. The keys then work on the timeline, with the clip added selected: `Space` plays the timeline, `Delete` takes the clip out again. |
| Cut clips from a 360° video | Right-click it and choose **Create clips…**. See [Cutting clips from a 360° video](#cutting-clips-from-a-360-video). |
| Remove a file from the project | Right-click it and choose **Remove from project**, or press `Delete`. The file itself isn't deleted. A file used on the timeline, or a video with clips, can't be removed. |
| Remove a file from the disk | Right-click it and choose **Move to trash** (`Shift+Delete`) to move it to the trash, where you can put it back, or **Delete permanently** (`Ctrl+Shift+Delete`) to delete it for good. Both ask first; **Show details…** (`Alt+S`) in the confirmation lists the files. A clip made of several files loses all of them, and the camera's preview and other files beside it go with it. A file used on the timeline, a video with clips, or a file that isn't on the disk can't be removed. |
| Find a file on disk | Right-click it and choose **Show in file manager**. |
| Describe a file for a problem report | Right-click it and choose **Save clip report…**. See [Clip reports](media-information.md#clip-reports). |
| Find a moved or renamed file | Double-click it (it's red, *File not found*), or right-click it and choose **Locate file…**, and pick where it is now. See [Projects and export](projects-and-export.md#where-the-clips-are). |

Importing is part of the project, so **Edit ▸ Undo** takes it back like any
other edit. The `.lrv` preview files the camera writes next to each `.insv`
aren't listed; **View ▸ Play from preview files** plays from them. The
`_backup.wav` files are imported but hidden (see above).

### Previewing a file

To see what's in a file before you put it on the timeline, click the play
button on its picture in the **Media** tab, or select it and press `Space`.
The viewport shows the file instead of the timeline and plays it with its
sound; a line over the player bar says *Previewing* and the file's name, and
the file's picture has an orange frame and keeps its button (a pause button
while it plays). The timeline stays as it was, its playhead where you left
it.

While a file plays this way:

- the player bar and its keys work in the file: play and pause (`Space`, or
  the button on the file's picture again), the progress bar, one frame or
  one second back and forward, its start and end (`Home` / `End`, and
  `↑` / `↓`: a file has no cuts), and its highlight marks (`Ctrl+↑` /
  `Ctrl+↓`);
- the file's highlight marks are yellow dots on the progress bar: a 360°
  clip's marks set while recording, and your own. `M` adds one at the
  playhead and `Shift+M` deletes the one there (one set while recording is
  hidden), as on the timeline; click a dot to go to it, right-click it to
  delete or hide it, and right-click the progress bar for **Show hidden
  marks**. They're the file's: putting it on the timeline gives the clip a
  copy of them, and a clip already on the timeline keeps its own. A video
  takes marks too, an audio file doesn't;
- drag in a 360° clip to look around, and turn the mouse wheel to zoom.
  That's only looking: it sets no keyframes, even with reframe authoring
  armed;
- a 360° clip is stitched with its file's own settings, which the
  **Stitching** section shows and changes while it's previewed (see
  [Stitching](stitching.md)): the same as its clips on the timeline, if it
  has some, which change with it. After a few seconds it's measured as the
  timeline's videos are (seam alignment, lens colour, gyro sync; see
  [Seam alignment](stitching.md#seam-alignment));
- a 360° clip has its own stabilization and colour, which the
  **Stabilization** and **Colour** sections show and change while it's
  previewed, not the timeline's clip. Until you change them it's
  stabilized as it would be if you put it on the timeline now (with the
  stabilization of the last 360° clip on the timeline; none if there isn't
  one), without colour. Putting it on the timeline, or cutting a clip from
  it, gives the clip a copy of them; changing them later leaves the clips
  already made as they are. Keyframes, a split screen, effects, privacy blur
  and sound are set on a clip: start one with `I`, see
  [Cutting clips from a 360° video](#cutting-clips-from-a-360-video);
- **Media information** in the settings sidebar shows the file previewed
  ([Media information](media-information.md));
- a video shows as it would as the only clip on the video track, fitted
  into the project's picture; an audio file plays with a black picture.

To go back to the timeline, click **Back to timeline** on the line over the
player bar, press `Esc`, or click the timeline. Anything you do to the
timeline -- putting the file on it with a double-click or a drag, a trim,
undo of a change to the timeline -- also goes back to it first or right
after, so you always see what you changed. Keyframes are the exception: a
file previewed takes none, so the view you looked at in the file isn't
thrown away. `K`, `Shift+K` and `Ctrl+Shift+K` do nothing but say so on the
[edit toolbar](#the-edit-toolbar), and with reframe authoring armed a drag
only moves the view. Start a clip first, or go back to the timeline, to set
keyframes. Changing the file's
stitching keeps it previewed, and so does undoing a mark you set in
the file, a change to its stabilization or colour, or a stitching change of
a file not on the timeline. The view, and the playhead, are where they were
before the preview. Of a preview, the file's marks, its stitch settings, its
stabilization and colour, and what was measured from it are saved in the
project.

### Cutting clips from a 360° video

If you only want parts of a recording, stitched and reframed, you don't need
the timeline: cut them straight from the video. While you preview a 360°
video, the timeline's place shows the video on a track of its own and the
clips cut from it below, above each other where they overlap.

![A 360° video with three clips cut from it, the first one selected](images/clip-mode.jpg)

1. Preview the video (or right-click it and choose **Create clips…**) and go
   to where the clip should start.
2. Press `I`, or click the first button of the
   [edit toolbar](#the-edit-toolbar). A clip starts there, running to the
   end of the video, and is selected; if the video was playing, it plays on.
3. Go to where it should end and press `O`, or click the toolbar's third
   button. If the video was playing, it plays on with no clip selected: press
   `I` again for the next clip, and so on through the recording. Paused, the
   clip stays selected and the playhead stays at its end.
4. Select a clip to set its keyframes, colour and the rest as on the
   timeline.

Clips may overlap: `I` also starts one inside another. To shorten a clip while
it plays and stay with it, press `]` instead of `O`.

The clips are named *video 1*, *video 2* and so on, and saved in the project.
A new one starts with the video's own stabilization, colour and highlight
marks, without keyframes (◇ before its name).

**With a clip selected** you see and hear that clip alone, as it will be
exported. The player bar's time is the clip's, from 0:00; playback stops at
its end, and `Home` / `End` go to its start and end. The settings sidebar
edits the clip, every section as for a clip on the timeline, and so do the
keys: `K` and the other keyframe keys, `[` and `]`, `R`, `M`, `T` and `B`.
The selected clip's keyframes are the diamonds in the lane under the clips.
It works as the [keyframe lane](reframing.md#changing-and-deleting-keyframes)
of a clip on the timeline: click a keyframe to go to it, drag along the lane
to select several, then delete, copy or
[group](reframing.md#grouping-keyframes) them (`Delete`, `G` / `Shift+G`, or
right-click the lane).

**With the video selected** (its track has the orange frame) you see the
whole recording, and the sidebar edits the video's own stitching,
stabilization and colour. The sections that need a clip say so.

| To | Do |
|---|---|
| Select a clip, or the video | Click it. The playhead stays where it is, or goes to the clip's start if it was outside it. `Esc` goes from a clip back to the video (with keyframes selected, it clears those first). |
| Move the playhead | Click what's selected once more, or drag along it. A click on the ruler does it at once. |
| Make a clip longer or shorter | Drag its left or right edge: the viewport shows the frame at the edge. Or press `[` / `]` at the playhead; `R` gives it the whole video. |
| Rename, duplicate or delete a clip | Right-click it. `Delete` also deletes the selected clip -- or, with keyframes selected in its lane, only those. |
| Change a clip's speed | Right-click it and choose a **Speed**: slow motion or fast forward, [as on the timeline](timeline.md#speed-slow-motion-and-fast-forward). The clip keeps its place in the video, with the speed after its name; the player bar shows how long it plays. |
| Save a picture of a frame | The camera button in the player bar, or `Ctrl+Shift+P`: of the selected clip as it exports, or of the video. See [Screenshots](projects-and-export.md#screenshots). |
| Export a clip | With it selected, choose **File ▸ Export selected clip…** (`Ctrl+E`), or right-click it and choose **Export…**. See [Exporting a clip](projects-and-export.md#exporting-a-clip). |
| Use a clip on the timeline | Right-click it and choose **Add to timeline**: a copy with the clip's name goes to the timeline's end, and you stay with the video. The two are separate from then on. |
| Give its copies on the timeline your changes | Right-click it and choose **Update on the timeline**. See [Clips cut from a previewed video](timeline.md#clips-cut-from-a-previewed-video). |
| Zoom | `Ctrl` + mouse wheel, or the zoom buttons and keys; the mouse wheel alone scrolls. |

**In the Media tab** the clips are listed under their video, each with its
length (as it plays, at its speed) and where it is in the video; in the grid
they come after it, with scissors on their pictures. The arrow on the video
folds them away.

| To | Do |
|---|---|
| Open a clip | Click it: its video is previewed with the clip selected. |
| Put it on the timeline | Drag it there, or double-click it: a copy goes on the video track. You can drag several. |
| Export, rename or duplicate it, change its speed, update its copies on the timeline, or delete it | Right-click it. `Delete` deletes the selected clips. |

The stitch settings and what's measured belong to the video, so all its clips
share them. Splitting, transitions, overlays, picture in picture and extra
audio tracks are only on the timeline. A video with clips can't be removed
from the project until its clips are deleted. `Esc` with the video selected,
or **Back to timeline**, goes back to the timeline.

## The timeline

Under the viewport and both sidebars, across the whole width of the window,
is the timeline: your edit, from left to right in time. To give it more or
less room, drag the line between it and the viewport up or down;
orbis-reframe remembers the height. Until you do, the timeline is as tall
as its tracks need. When the tracks don't fit, scroll them up and down with
the mouse wheel over the track names, `Shift` + the mouse wheel anywhere
on the timeline, or the scroll bar at its right edge; the ruler stays in
place.

From top to bottom it has:

- the **ruler**, with the time. Click or drag on it to move the **playhead**,
  the vertical line that marks the frame shown in the viewport;
- the **video track**: your `.insv` clips, one after another, with a hard
  cut between each pair;
- the video clips' sound, on the **Camera mic** track (and **External mic**,
  when an external microphone was connected);
- any other **audio tracks**: music, or sound from an external recorder;
- any **overlay tracks**: videos shown as picture in picture (PiP) over the
  360° video, and titles, each track with its sound on a track right under it.

A little space separates these three groups: the video and its sound, the
audio tracks, the overlays. A click on the **Video** track's header folds
its sound tracks away and brings them back; an overlay track has a
triangle for its audio track.

Clicking a clip selects it. If the playhead isn't in that clip, it goes to
the clip's first frame, so the clip you change is the one you see.
[The timeline](timeline.md) explains how to arrange, trim, split and
speed up clips.

## The player bar

The bar directly under the viewport is for watching. It has two rows.

**On top**, from left to right:

- **The time**: where the playhead is, and the length of the timeline, as
  hours:minutes:seconds:frames (`00:01:23:14` is 1 minute, 23 seconds and
  14 frames), counted at the project's frame rate. Click it (or press
  `Ctrl+G`) to type a time and press `Enter` to jump there: as shown, or
  shorter -- `1:23` is 1 minute 23 seconds, `83.5` is 83½ seconds. `Esc`
  gives up.
- **The progress bar**: the whole timeline from start to end, however far
  the timeline below is zoomed in. Click it to jump, or drag along it to
  scrub, just like the ruler. The small ticks are the cuts between clips.
  Hover over it to see the time under the pointer. While a file from the
  **Media** tab previews, it's that file's, with its highlight marks as
  yellow dots.
- **The speed**: `1×` normally. Click it to play slower or faster, from
  `0.25×` to `2×`, or press `J` (slower) and `L` (faster; `L` also starts
  playback). It's only for watching -- the export is never affected (to
  speed up a clip in the video, see [The timeline](timeline.md)). The sound
  plays at `1×` only; at any other speed the preview is silent. At `2×` a
  computer that only just plays the clip in real time may skip frames.

**Below**, in the middle, the playback buttons, each doing what its key
does:

| Button | What it does |
|---|---|
| <img src="images/icons/to-start.png" width="24" alt=""> <img src="images/icons/to-end.png" width="24" alt=""> To start / to end | To the start / end of the timeline (`Home` / `End`). |
| <img src="images/icons/previous-cut.png" width="24" alt=""> <img src="images/icons/next-cut.png" width="24" alt=""> Previous / next cut | To the previous / next cut or clip edge (`↑` / `↓`). |
| <img src="images/icons/frame-back.png" width="24" alt=""> <img src="images/icons/frame-forward.png" width="24" alt=""> One frame back / forward | Steps one frame and pauses (`←` / `→`). Hold the button to keep stepping. |
| <img src="images/icons/play.png" width="24" alt=""> Play / pause | Starts or stops playback (`Space`). |

On the left, *Buffering…* shows while the video loads, and a
*Preview file* badge while the picture plays from the camera's
low-resolution preview files (**View ▸ Play from preview files**, below).
On the right:

| Button | What it does |
|---|---|
| <img src="images/icons/screenshot.png" width="24" alt=""> Screenshot | Saves the frame the viewport shows (the frame at the playhead) as a PNG (`Ctrl+Shift+P`); see [Screenshots](projects-and-export.md#screenshots). |
| <img src="images/icons/volume.png" width="24" alt=""> Volume and mute | How loud the preview plays, and the speaker button to mute it. Only what you hear while editing: the export and the clips' own volume (the **Audio** tab) don't change. orbis-reframe remembers the volume for the next time. The sound plays on your desktop's default output; to move it to another, use the desktop's sound settings or `pavucontrol`. |
| <img src="images/icons/full-screen.png" width="24" alt=""> Full screen | Shows only the picture and the player bar, over the whole screen (`F11`, or double-click the picture). The player bar hides when the mouse rests and comes back when you move it. `Esc` or `F11` leaves full screen. |

Hover over a button to see its name and shortcut.

## The edit toolbar

The strip directly above the timeline holds the editing tools that act at
the playhead, in the middle of the window. From left to right:

| Button | What it does |
|---|---|
| <img src="images/icons/trim-in.png" width="24" alt=""> Set trim in | Cuts the start of a clip off at the playhead (`I` or `[`). While you [cut clips from a 360° video](#cutting-clips-from-a-360-video): starts a new clip at the playhead (`I`). |
| <img src="images/icons/split.png" width="24" alt=""> Split | Cuts the clip in two at the playhead (`S`): the selected audio or overlay clip, otherwise the video clip. |
| <img src="images/icons/trim-out.png" width="24" alt=""> Set trim out | Cuts the end of a clip off at the playhead (`O` or `]`). While you cut clips from a 360° video: ends the selected clip at the playhead (`O`), and the video plays on if it was playing. |
| <img src="images/icons/trim-restore.png" width="24" alt=""> Restore | Gives the clip back its full length (`R`). |
| <img src="images/icons/reframe-arm.png" width="24" alt=""> Arm reframe authoring | While on, every drag or zoom in the viewport sets a reframe keyframe at the playhead (`A`). |
| <img src="images/icons/reframe-delete-key.png" width="24" alt=""> Delete keyframe | Deletes the reframe keyframe at the playhead (`Shift+K`). |
| <img src="images/icons/reframe-delete-all.png" width="24" alt=""> Delete all keyframes | Deletes every reframe keyframe of the clip under the playhead (`Ctrl+Shift+K`). |
| <img src="images/icons/range-select.png" width="24" alt=""> Export range | Picks a part of the timeline to export: drag over the tracks, or click a clip (see [What goes into the export](projects-and-export.md#what-goes-into-the-export)). `Esc` stops picking. |

At its right end are the timeline's zoom buttons:

| Button | What it does |
|---|---|
| <img src="images/icons/zoom-out.png" width="24" alt=""> Zoom out | Shows more of the timeline (`Ctrl+-`). |
| <img src="images/icons/zoom-fit.png" width="24" alt=""> Zoom to fit | Shows the whole edit across the timeline (`Ctrl+0`). |
| <img src="images/icons/zoom-in.png" width="24" alt=""> Zoom in | Shows less of the timeline, in more detail (`Ctrl++`). |

Hover over a button to see its name and shortcut.

Left of the zoom buttons, short messages appear: what the program is
doing, or why something you tried didn't work (for example *"Move the
playhead into the selected clip to trim it"*). Hover over a message that
doesn't fit to read all of it.

## The settings sidebar

The sidebar on the right of the viewport holds the settings, sorted by
subject into eight tabs. The icons along its top pick the tab; hover over one
to see its name. `Alt+1` to `Alt+8` pick the tabs from left to right; the
key of the tab that's already showing closes the sidebar.

| Tab | What it sets |
|---|---|
| <img src="images/icons/tab-video.png" width="24" alt=""> **Video** | The view, in the order you'd usually work: **Stitching** (how the camera's two lenses are joined into one picture), **Stabilization** (smoothing out camera shake, keeping the horizon level), **Reframe** (the view: angles, field of view and distortion, keyframes and their easing, keyframe groups with their own offset keyframes, and **Track subject**, which follows a person or vehicle automatically) and **Split screen** (the clip in two or four panes, each looking its own way; see [Split screen](reframing.md#split-screen)). |
| <img src="images/icons/tab-colour.png" width="24" alt=""> **Colour & effects** | How the finished picture looks: **Colour** (exposure, contrast, saturation and other colour corrections, and a LUT; see [Colour](colour.md)) and **Effects** (the clip's effects, such as a vignette, and their settings; see [Effects](effects.md)). |
| <img src="images/icons/tab-audio.png" width="24" alt=""> **Audio** | A section per audio clip: the selected one, or all of a video or PiP clip's sound (*Camera mic*, *External mic*). Noise and wind reduction, its volume and its track's, fades. See [Audio and noise reduction](audio.md). |
| <img src="images/icons/tab-pip.png" width="24" alt=""> **Picture in picture** | Size, position and look of the selected PiP clip. |
| <img src="images/icons/tab-overlay.png" width="24" alt=""> **Overlay** | The selected title's text, font, colour and alignment, its look (outline, shadow, box, spacing), how it slides, pops or types in and out, and its position, size and timing; for a gauge, its kind, units and look in the place of the text and look. See [Titles](titles.md). |
| <img src="images/icons/tab-transition.png" width="24" alt=""> **Transition** | The selected transition's length. See [Transitions](transitions.md). |
| <img src="images/icons/tab-privacy.png" width="24" alt=""> **Privacy** | Blurring number plates. |
| <img src="images/icons/tab-media-info.png" width="24" alt=""> **Media information** | Details of the clip's file, read only. See [Media information](media-information.md). |

**Tabs that open by themselves.** When you select something on the timeline
or in the view, the sidebar shows the tab with its settings, unless the tab
that's open already has some for it:

| You select | It shows |
|---|---|
| A video clip | The tab that's open, if it's about a video clip (**Video**, **Colour & effects**, **Audio**, **Privacy** or **Media information**); otherwise the last of these you had open. |
| A picture in picture | **Picture in picture**, or **Audio** if that's open. |
| A title or gauge | **Overlay**. |
| An audio clip | **Audio**. |
| A transition | **Transition**. |

Putting an effect or a colour look on a clip shows **Colour & effects**.
Selecting several clips, or clicking an empty part of the timeline, leaves the
tab as it is. If you've closed the sidebar, selecting something doesn't open
it; adding a title, a transition or an effect does.

Each tab is made of **sections**, such as **Stabilization** or **Colour**.
Click a section's title to fold it away to just its title row, and again to
open it. **Stitching** starts folded, since you rarely need it. A tab with a
single section, such as **Privacy**, doesn't fold. orbis-reframe remembers which sections you've opened or
folded. When a tab's sections don't fit in the window, the tab scrolls.

Click the <img src="images/icons/section-info.png" width="24" alt="info"> at
the right end of a section's title to read what the section is for; click
anywhere else, or press `Esc`, to close it again. It also says what there is to
know right now: what to select when the section's fields are greyed out, why a
section has no settings for this clip, or that the overlay you've selected is
keyframed. Warnings, and how far a scan or a measurement has got, show in the
section itself. The media sidebar's **Overlays**, **Transitions** and
**Effects** tabs have an info icon too, with how to use their tiles.

Like the left sidebar, the `>` button at the top-right closes the settings
sidebar and leaves a slim strip at the window's edge, whose `<` button opens
it again; `Ctrl+Shift+B` does both. Drag its left edge to make it wider or
narrower; double-click the edge to go back to the default width.
orbis-reframe remembers whether it was open, how wide, and which tab was
showing.

**Which clip a section changes.** The right end of each section's title row
says what the section applies to:

| It says | Meaning |
|---|---|
| *This clip* | The selected video clip if you've clicked one, otherwise the clip under the playhead. Stitching (shared by every clip of the same file), Stabilization, Colour, Privacy, Audio (the clip's sound) and Media information. |
| *Selected audio clip* | The **Audio** tab's sections, when you've selected an audio clip on an audio track. |
| *Selected PiP clip* | The **Picture in picture** section, and the **Audio** tab's sections for its sound: the PiP you've selected. |
| *Keys at the playhead* | The **Reframe** section: the view at the playhead, and the keyframe there. |

The project's output format (aspect ratio, resolution, frame rate and bit
depth) isn't
in the sidebar: it's in **File ▸ Project settings…**, see
[Projects and export](projects-and-export.md#project-settings).

## Menus

| Menu | Contains |
|---|---|
| **File** | New project, open project, back to the project library; save, save as; **Project settings…** (the output format); export, quit. (Screenshots are in the player bar.) |
| **Edit** | **Undo** (`Ctrl+Z`) and **Redo** (`Ctrl+Shift+Z`). Undo steps back through your edits to the project; looking around in the viewport isn't an edit and isn't undone. **Add mark** (`M`) and **Delete mark** (`Shift+M`): a [highlight mark](timeline.md#highlight-marks) at the playhead. |
| **Media** | **Import files…** (`Ctrl+I`) and **Import folder…**, into the project's media ([above](#the-media-sidebar)); **Copy files into project…** and **Copy folder into project…**, the same with the files copied into the project's folder first, and **Copy all media into project…** for those it already uses ([Copying media into the project](projects-and-export.md#copying-media-into-the-project)); **Add clip to timeline…** (`Ctrl+Shift+A`), **Add audio file…** (`Ctrl+Shift+M`) and **Add picture in picture…** (`Ctrl+Shift+V`), straight onto the timeline; **Add audio track** and **Add overlay track**. **Calibrate camera lenses…** measures your camera's lenses with a chart on your monitor; it needs no project, so it's there in the project library too (see [Stitching](stitching.md#calibrating-your-camera)). |
| **View** | **Preview size**: how large the preview in the viewport is stitched when the graphics card can't draw it straight from the lenses. It changes only what you see while editing, never the export; see [Stitching](stitching.md#preview-size). **Play from preview files**: **Never** (the default) or **Always**. With **Always**, clips play from the low-resolution preview files the camera writes beside them (the X3's, X5's and X6's `.lrv`, the ONE X2's and ONE R's `LRV_…_11_….insv`, the Antigravity A1's `PRX_….prx`, the DJI Avata 360's and Osmo 360 II's `.LRF`), for a computer that can't play the full files smoothly: a graphics card without video decoding for the clips, with little graphics memory, or clips on a slow disk. The picture is softer, so sharpening, grain and noise removal look different from the export; a *Preview file* badge in the player bar says when it's on. Stabilization, marks and keyframes still follow the full file, and the export and screenshots always use the full files. A clip without a preview file (some modes write none) plays from the full file. orbis-reframe remembers the choice; it isn't part of the project. When a clip with preview files plays slowly from the full files -- the graphics card can't decode it, or ran out of memory, or the computer decodes it slower than it plays for several seconds -- a bar under the viewport says so and offers to play from the preview files: **Play from preview files** sets **Always**, **Not now** doesn't ask again until orbis-reframe restarts, and **Don't ask again** stops asking for good. While a clip decodes slower than it plays, it stops and starts: the picture and the sound pause together for a moment every second or so, so they stay in step. A 100 fps clip on a 60 Hz monitor shows only some of its frames, by design; that alone isn't playing slowly. **Viewport drag**: what a drag in the viewport does -- **Orbit the camera** (the default) turns the view like a camera on a tripod, yaw and pitch by the pixels dragged; **Grab the picture** pulls the picture around: the sphere point under the cursor when the drag starts stays under it. The horizon stays level, so a point near straight up or down can't be pulled far to the side of the picture; it follows as close as it can. An input style only -- keyframes, the picture and the export don't change. orbis-reframe remembers the choice on this computer; it isn't part of the project. **Theme**: the app's colours -- **Ember** (dark grey with an orange accent, the default), **Light**, or **Neutral dark** (dark grey with a blue accent). It changes at once and is remembered; the area around the picture stays dark in every theme, so the picture's brightness is judged the same way. **Graphics card**: which graphics card orbis-reframe runs on, for a computer with more than one (a laptop with a built-in graphics chip and a dedicated card, see [Getting started](getting-started.md#laptops-with-two-graphics-cards)). **Automatic** (the default) names the card it picks: the one that can decode video, the dedicated one when both can. Below it each card, with what it can decode. The choice applies when orbis-reframe starts: when it changes the card, a box offers **Restart now** (it asks about unsaved changes first, then opens the project again) or **Later**. It's remembered on this computer and isn't part of the project. If the chosen card isn't there at a start (an external card unplugged), orbis-reframe says so, runs on the card it picks itself and shows the chosen one as *not found* until you pick another. A card picked by hand with `DRI_PRIME` or NVIDIA's variables wins over this choice while the variable is set; the menu then says so at the top. **Composition guides**: thin lines drawn over the reframed picture to compose the shot against -- **Rule of thirds**, **Harmonious triangles**, **Golden sections**, **Golden spiral**, **Golden spiral sections** and **Golden triangles**. Tick as many as you like: they combine; with the clip split, each pane gets them. **Flip horizontally** and **Flip vertically** mirror them. **Colour…** sets their colour and opacity. They are only in the viewport, never in the export or a screenshot, and they aren't part of the project; orbis-reframe remembers them. See [Reframing](reframing.md#composition-guides). |
| **Help** | **User manual** opens this manual in your web browser, on GitHub: for a release, the copy that matches your version. **Keyboard shortcuts** (`F1`), and **About orbis-reframe**, with the version and the diagnostics to include in a problem report. |

When you close the window, start a new project, open another project or go
back to the project library with unsaved changes,
orbis-reframe asks whether to save them first: **Save** (`S` or `Enter`),
**Discard** (`D`) or **Cancel** (`Esc`).
