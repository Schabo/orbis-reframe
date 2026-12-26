# Media information

The **Media information** section, at the bottom of the settings sidebar's
**Video** tab, shows what's inside a clip's `.insv` file: how it was
recorded, by which camera, and in what format. It starts folded: click its
title to open it. It only shows information; nothing here can be changed.

It shows the file of the clip you selected on the video track, or of the
clip under the playhead if none is selected. With no clip, it's empty.
While a file from the **Media** tab is previewed
([Previewing a file](main-window.md#previewing-a-file)), it shows that file
instead, and says *Previewed file* at its top right.

<img src="images/media-information-panel.jpg" width="350" alt="The Media information section for an 8K clip">

*An 8K clip recorded on an X5. The camera's serial number is blurred here.*

Hover over a value to see more about it, where there is more: the file's
full path, or what a value means.

## File

| Row | What it shows |
|---|---|
| (file name) | The name of the `.insv` file (for an X3, ONE X2 or ONE R 5.7K clip, the front lens's `VID_…_00_…`; for a series of photos, its first photo). Hover over it for the full path. |
| **Size** | The file's size on disk. |
| **Duration** | How long the file is, in minutes, seconds and thousandths, before any trimming. For a recording in several files, the first file's; the whole recording's is under *Recording*. For a series of photos, the whole series'. |
| **Recorded** | When the recording started, by the camera's clock: the time the camera showed. For a video that isn't from a 360 camera, the time the file says, in your computer's time zone. |
| **Bitrate** | How much data the file holds per second of video, sound included. Higher means more detail, and larger files. |
| **Back lens file** | Only for a clip whose back lens is in a file of its own (the Insta360 X3's, ONE X2's and ONE R's 5.7K clips): that file's name. Hover over it for the full path. The clip needs it, in the same folder. |
| **Preview file** | Whether the camera's low-resolution preview file (`.lrv`, the ONE X2's and ONE R's `LRV_…_11_….insv`, the Antigravity A1's `PRX_….prx`, or the DJI Avata 360's and Osmo 360 II's `.LRF`) is next to the clip. orbis-reframe needs it only to play from it (**View ▸ Play from preview files**); otherwise *Not found* is fine. |
| **Re-written** | Only for a file Insta360's software re-wrote with stretches cut out of it or its speed changed: *⚠ With cuts or a speed change*. orbis-reframe lines such a file up with the camera's motion and GPS as if it were simply trimmed, so [stabilization](stabilization.md), highlight marks, and titles or gauges that use the GPS can be off in it. A file only trimmed at its start or end (`…-trim.insv`) is fine and shows no row. Use the camera's own file if you have it. |

## Recording

Only for a recording the camera split over several files (the X5 starts a
new file every 29 min 59 s, the GoPro MAX a new chapter every 8 min 2.56 s
at 5.6K; see [The timeline](timeline.md#adding-clips)), which is one clip.

| Row | What it shows |
|---|---|
| **Length** | How long the whole recording is, every file of it: the clip's length before trimming. |
| **Files** | Each file of the recording, in order, with where it plays in the clip, such as *29:59.798 – 37:25.376*. A file that's gone says *⚠ not here*: that stretch of the clip plays black and silent, and can't be exported (see [Where the clips are](projects-and-export.md#where-the-clips-are)). *A file that isn't here* is a gap between two files that are: a file of the recording that wasn't in the folder when you added it. Hover over a file for its full path. |
| **Starts in** | When the clip was added from a later file of the recording and the first file isn't in the folder: the first file's name, *⚠ Not here*. The clip starts where the file you added does. Added from the first file, the whole recording comes in as a clip of its own. |
| **May go on in** | When the last file is as long as the camera makes one, and the next file isn't in the folder: that file's name. The files don't say whether the recording went on, so this is a guess: if you have the file, put it beside the others before adding the clip. |

## Photos

Only for a series of Interval photos (see
[Supported cameras](cameras.md#interval-photos)), which is one clip.

| Row | What it shows |
|---|---|
| **Photos** | How many photos the series has, and its first and last photo's names. Photos that are gone since you added the series are counted, *⚠ 2 not here*: their frames play black, and the clip can't be exported over them. Hover over the row for the folder. |
| **Starts in** | When the series was added from a later photo and its first photo isn't in the folder: the first photo's name, *⚠ Not here*. The clip starts with the photo you added. |

## Video

| Row | What it shows |
|---|---|
| **Mode** | The recording mode: **8K**, **5.7K** or **4K** 360° on the X5 and the X4, **8K**, **6K** or **4K** on the X6 and the X4 Air, **5.7K**, **4K** or **3K** on the X3, **5.7K** on the ONE X2 and the ONE R, **8K**, **5.2K** or **4K** on the Antigravity A1, **8K**, **6K** or **4K** on the DJI Avata 360, **8K** or **6K** on the DJI Osmo 360 II, **5.6K** on the GoPro MAX. Read from the size of the lens pictures (on the MAX, of its cube strips). The X5's and the X4's 5.7K+ records pictures the same size as 5.7K, so it shows as 5.7K. **Interval photos** for a series of photos. A picture size orbis-reframe hasn't measured on that camera shows as its size, such as *3200 px a lens* (on the GoPro MAX, a strip's size), with *⚠ Untested* under it: the clip opens with the values measured in the camera's other modes, which may not hold (see [Getting started](getting-started.md)). |
| **Lenses** | The size of each of the two fisheye pictures, in pixels. In a photo they're side by side. |
| **Cube strips** | Instead of **Lenses**, for a clip the camera stitched itself (the GoPro MAX's): the size of each of its two video streams, each a strip of three faces of a cube. |
| **Sphere** | The size of the whole 360° picture once the two are stitched together, as a flat world-map image. For a clip in cube strips, four faces around: 5376×2688 for a GoPro MAX at 5.6K. |
| **Frame rate** | Frames per second, such as 29.97, 59.94 or 119.88. A series of photos plays a photo a frame at 30. |
| **Slow motion** | On a clip filmed in slow motion (the Antigravity A1's 4K Slow Motion): the rate the camera filmed at, such as *Filmed at 100 fps*. The file stores the frames at the frame rate above, so the clip plays that much slower than it happened; hover over the row for how much. |
| **Timelapse** | On a timelapse: how often the camera took a frame, such as *A frame every 2.0 s*; hover over the row for how long the recording took. On a series of photos, the usual time between two, such as *A photo every 10.4 s*. |
| **Frames** | How many frames the recording has. |
| **Codec** | How the video is compressed: **HEVC** (H.265) or **H.264**, with its profile; **JPEG** for photos. |
| **Format** | Bits per colour (8 or 10) and how the colour is stored (4:2:0). |
| **Colour** | The colour standard (BT.709, BT.2020), the HDR format if the video is HDR (HLG or PQ), and whether the levels use the full or the limited range. |
| **Colour profile** | The colour profile the camera filmed in: **Standard**; a log profile such as **I-Log** (Insta360's); or an HDR mode, with its HDR format, such as **Dolby Vision (HLG)** (the Insta360 X6's). A log or HDR clip looks flat until you give it a LUT: the one the camera maker publishes for a log profile, **HLG to Rec.709** for HLG (see [LUTs](colour.md#luts)). Shown when the camera writes it into the file, or when the video is HDR. |
| **Bitrate** | The video's data rate, for each of the two lens pictures. |

## Audio

One row for each sound recording in the file: **Track 1**, and **Track 2**
for a clip with an external microphone (on the timeline, the *External mic*
and *Camera mic* tracks; see [Audio and noise reduction](audio.md)). Each row shows the
format (usually AAC), the channels (mono or stereo), the sample rate and
the data rate.

## Camera

| Row | What it shows |
|---|---|
| **Model** | The camera that recorded the file, such as *Insta360 X5*. *⚠ Untested* under it: a camera orbis-reframe opens but hasn't been tested with, such as a DJI Osmo 360. Its clips open with general values for the camera's family, so the stitch seam, the horizon and stabilization may not look right (see [Supported cameras](cameras.md#other-cameras)). |
| **Serial** | The camera's serial number. Blur it out if you share a screenshot of this section. |
| **Firmware** | The camera's software version at the time of recording. |
| **Motion data** | How often the camera recorded its movement, which [stabilization](stabilization.md) works from: about 1000 times a second on the X5. *Orientation per frame* on an X5 timelapse, which records which way the camera pointed at each frame instead. *Level per photo* on a series of Interval photos, which records which way was up when each was taken, but not which way the camera turned. About 4000 on the DJI Avata 360 and 1000 on the Osmo 360 II, whose record of which way the camera pointed is used instead of a gyroscope's readings. *Not recorded* means stabilization can't work for this clip. |
| **GPS** | Whether a GPS source, such as Insta360's GPS remote, recorded where you were: how often the position was updated (about once a second), or *Not recorded*. A second line says when the track covers only part of the recording, for example because the signal was lost, or *no position fix* if the GPS never found its position. The positions themselves aren't shown, so a screenshot of the section doesn't give away where you rode. An Antigravity A1 records its GPS too, and so does a DJI Avata 360 (about ten times a second); titles and gauges use it once the drone has moved (see [Getting started](getting-started.md)). |
| **Highlight marks** | How many moments were marked while recording, or *None*. They show as yellow dots on the clip in the timeline (see [The timeline](timeline.md#highlight-marks)). |
| **Sensor readout** | How long the camera's sensor takes to read one picture from top to bottom (the rolling shutter). orbis-reframe uses it to straighten the picture during fast movement. |

## When it's useful

- **Checking a clip before editing:** the mode, frame rate and length, for
  example to find the 120 fps clips for slow motion.
- **Reporting a problem:** the mode, codec and firmware help pin down a bug.
  The diagnostics in **Help ▸ About orbis-reframe** describe your computer;
  this section describes the clip.
- **If a clip won't open:** the section shows **Error** with the reason, such
  as *file not found*.
- **A camera orbis-reframe doesn't know, or a clip that won't open:** make a
  [clip report](#clip-reports) and attach it to the issue.

## Clip reports

A clip report describes a recording without its pictures: its files, how
they are built inside, the camera's own metadata, what orbis-reframe makes of
it, and statistics of its motion and GPS data. Attached to an issue on
GitHub, it tells the developers most of what they would otherwise need your
clips for, so a camera orbis-reframe doesn't know yet, or a clip that won't
open, can be looked at without sending gigabytes of video. It's one `.json`
file, usually 50 to 400 KB.

To make one:

- **File ▸ Clip report…** and pick the recording's file. This works for any
  file, also one orbis-reframe refuses to open. For a recording the camera
  split over several files that orbis-reframe doesn't put together, pick all
  of them.
- Right-click a clip on the timeline or a file in the **Media** tab ▸ **Save
  clip report…**.
- When a clip won't open or can't be added, the message has a **Make a clip
  report…** button.
- Without the window, from a terminal:
  `orbis-reframe --clip-report VID_….insv -o report.json` (without `-o` it
  prints the report).

The report on another file of a recording (a later part, a lens's own file,
the camera's preview file) covers the whole recording.

<img src="images/clip-report-dialog.jpg" width="700" alt="The Clip report dialog">

The dialog reads the files, which takes a few seconds for a long recording,
and then shows what the report holds as sections you can open:

| Section | What it holds |
|---|---|
| **This computer and the app** | The diagnostics from **Help ▸ About orbis-reframe**: version, system, graphics card and driver. |
| **Files of the recording** | Each file's name and size, and what it is (a part, a lens, the preview file). |
| **File structure** | How each file is built: its boxes, its video, sound and data streams with their codec settings, and how often each has a keyframe. |
| **The camera's own metadata** | The camera's settings and calibration as the file stores them, also the values nobody has named yet. |
| **What orbis-reframe made of it** | The camera and mode it recognised, the lens calibration and other values it uses, the values it had to assume because the file didn't say, and why it refused the file, if it did. |
| **Motion and GPS (statistics only)** | How many motion samples, how often and how evenly, their ranges; how many GPS fixes and how they were lined up with the video. |
| **Split recording: how the parts compare** | For a recording in several files: whether every part is coded like the first, and whether frames and motion data carry on across each join. |

Two more things can go into the report, if you tick them:

- **Add measurements** adds what orbis-reframe measures on the clip itself,
  as numbers: how far apart the two lenses' pictures are at the stitch seam
  and the correction that brings them together, the colour difference
  between the lenses, how closely the motion sensor's timing matches the
  picture, and which way the motion sensor sits in the camera. It reads
  frames from across the clip and takes a minute or two on the graphics
  card. The motion sensor's axes can only be measured when the camera turns
  in the clip: for a camera orbis-reframe doesn't know yet, film 20 to 30
  seconds holding the camera still at first, then slowly turn it left and
  right, tilt it forward and back, and roll it to each side, outdoors or
  somewhere with plenty of detail, and make the report of that clip. On a
  ride with you in the picture, the measurement usually says it found no
  clear answer.
- **Add pictures** adds the camera's own preview picture and, at a quarter,
  half and three quarters of the clip, a small picture of both lenses as
  recorded and one of the stitched sphere. They are shown in the dialog
  before you save: they show what the camera saw, faces and number plates
  included, so look at them before you share them. They're saved as `.jpg`
  files beside the report, named after it.

**Save…** writes the report (and the pictures, if you added them) where you
choose; **Show in file manager** then opens that folder, so you can drag the
files into the issue. **Copy** puts the report on the clipboard. Nothing is
sent anywhere: you decide where the files go.

From a terminal, `--measure` and `--pictures` do the same:
`orbis-reframe --clip-report VID_….insv --measure --pictures -o report.json`.

**What a report leaves out.** No folder names (only the files' own names),
no GPS positions or altitudes (also no value in an unknown field that looks
like a position), and no pictures unless you add them. The camera's serial
number is replaced by its length and a short code made from it, which tells
two reports from the same camera apart from those of another camera without
the number itself; in a file from a camera orbis-reframe doesn't know, so is
anything that looks like a serial number.
Because serial numbers are short, someone with the code could still find the
number by trying them all. What stays: the file names and sizes, the camera
model and firmware, the date and time of the recording (the checks across a
split recording need them), and the camera's settings and calibration.
