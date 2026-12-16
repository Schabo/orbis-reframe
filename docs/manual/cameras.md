# Supported cameras

This page lists the cameras whose clips orbis-reframe opens, how far each
one is supported, and what to know about each one's files. orbis-reframe
reads the camera's own files straight from the card: Insta360 and
Antigravity `.insv`, DJI `.OSV` and GoPro `.360`. You don't need the camera
maker's software.

A **supported** camera has passed every check in
[When a camera is supported](../formats/README.md#when-a-camera-is-supported):
its clips were tried in every mode we have clips of, its stitch and its
motion data were measured, and its lens guards are handled. An
**experimental** camera's clips open and work, but some of those checks are
still open; each camera's section below links to the list.

| Camera | Support | Modes tried |
|---|---|---|
| [Insta360 X6](#insta360-x6) | Experimental | 8K, 6K, 4K |
| [Insta360 X5](#insta360-x5) | Supported | 8K, 5.7K, 4K 120 |
| [Insta360 X4 Air](#insta360-x4-air) | Experimental | 8K, 6K, 4K |
| [Insta360 X4](#insta360-x4) | Experimental | 8K, 5.7K, 4K 100 |
| [Insta360 ONE X2](#insta360-one-x2) | Experimental | 5.7K |
| [Insta360 ONE R](#insta360-one-r) | Experimental | 5.7K |
| [Antigravity A1](#antigravity-a1) (drone) | Supported | 8K, 5.2K, 4K 100 |
| [DJI Avata 360](#dji-avata-360) (drone) | Experimental | 8K, 6K, 4K 100 |
| [GoPro MAX / MAX2](#gopro-max--max2) | Experimental | 5.6K |

Other cameras, such as the Insta360 X3 and the DJI Osmo 360, aren't
supported yet: see [Other cameras](#other-cameras).

## Insta360 X6

Experimental: its clips open, stitch, [stabilize](stabilization.md) and
export, including the 10-bit I-Log and Dolby Vision modes (with a LUT, see
[Colour](colour.md#luts)), but so far only contributors have tried it on
real X6 files. Whether 8K 50 plays in real time isn't known yet. Lens
guards aren't read from the file yet (clips without a guard are fine). If
something looks wrong on your X6 clips, please
[open an issue](https://github.com/Schabo/orbis-reframe/issues).
What's left before it's supported:
[its format notes](../formats/insta360-x6.md#before-its-supported).

## Insta360 X5

Supported: the camera orbis-reframe is built and tested on. Every capture
mode tried so far (8K, 5.7K and 5.7K+, 5.7K 60, 4K 120) opens, stitches,
[stabilizes](stabilization.md) and exports; I-Log goes through the camera
maker's LUT (see [Colour](colour.md#luts)); lens guards are read from the
file (see [Stitching](stitching.md#lens-guards)); and titles and gauges
show the GPS from a connected GPS remote.

### Interval photos

The X5's **Interval photos** open as a timelapse: add any photo of a
series (`IMG_….insp`), or the folder, and the whole series comes in as one
clip, a photo a frame at 30 frames a second, in the order they were taken.
The clip's speed (see [The timeline](timeline.md)) sets how fast the photos
go by. Each photo is a 72-megapixel picture decoded on the processor,
several at once, so the series plays at about ten photos a second rather
than its full 30; exporting it works at full quality. Each photo is
levelled by the up the camera stored with it
([stabilization](stabilization.md#interval-photos)); they don't record
which way the camera turned, so Direction lock isn't available for them.
Single photos and the other photo modes don't open yet.

## Insta360 X4 Air

Experimental, from a contributor's camera: its 8K, 6K and 4K clips open,
stitch, play from the camera's preview file (`LRV_…`),
[stabilize](stabilization.md) and export. Its lens calibration is read as
measured on that one camera; if the seam on your X4 Air clips looks
doubled, please
[open an issue](https://github.com/Schabo/orbis-reframe/issues) with a
short clip. A recording the camera split into two files may not play past
the first.
What's left before it's supported:
[its format notes](../formats/insta360-x4.md#before-theyre-supported).

## Insta360 X4

Experimental, from a contributor's camera: its 8K, 5.7K+, 5.7K and 4K
clips open, stitch, play from the camera's preview file (`LRV_…`),
[stabilize](stabilization.md) and export. Its standard and premium lens
guards have lens models measured on that camera (see
[Stitching](stitching.md#lens-guards)). When you set the guard in the
camera's menu, the file says which one was fitted and the clip comes in
with it. When the camera is left to detect the guard itself, it often
misses one, and the clip then comes in with **None**: set **Lens guards**
yourself if you filmed with guards. If the seam on your X4 clips looks
doubled, please
[open an issue](https://github.com/Schabo/orbis-reframe/issues) with a
short clip and the lens guards you filmed with.
What's left before it's supported:
[its format notes](../formats/insta360-x4.md#before-theyre-supported).

## Insta360 ONE X2

Experimental, in its 5.7K mode. Each clip is three files: one per lens
(`VID_…_00_…` and `VID_…_10_…`) and the camera's preview file
(`LRV_…_11_…`). Add any of them, or the whole folder, and the clip comes in
once; it opens, stitches, [stabilizes](stabilization.md) and exports. Keep
a clip's files together in one folder. The stitch hasn't been compared with
Insta360 Studio's yet. The ONE X2's 4K and 3K modes (one file for both
lenses) aren't supported yet.
What's left before it's supported:
[its format notes](../formats/insta360-one-x2.md#before-its-supported).

## Insta360 ONE R

Experimental, with the Dual-Lens 360 Mod in its 5.7K mode. Its clips are
the ONE X2's three files (`VID_…_00_…`, `VID_…_10_…` and `LRV_…_11_…`) and
come in the same way; they open, stitch, [stabilize](stabilization.md) and
export, in H.264 or H.265, on the camera's old and new firmware; LOG goes
through the camera maker's LUT (see [Colour](colour.md#luts)). The
camera writes a simpler lens calibration than the X-series, so the stitch
takes its lenses as ideal fisheye lenses, and it hasn't been compared
with Insta360 Studio's yet. **Calibrate lenses…** doesn't work on its
clips. The 4K and 3K modes, the flat 4K and 1-Inch mods and the ONE RS
aren't supported yet.
What's left before it's supported:
[its format notes](../formats/insta360-one-r.md#before-its-supported).

## Antigravity A1

A 360° drone. Supported, from one contributor's flights: its clips
(`VID_….insv`, with the `PRX_….prx` preview file beside them) open, stitch,
[stabilize](stabilization.md#on-the-antigravity-a1) and export, the picture
facing the drone's nose and level by its flight controller. Clips in the
8K, 5.2K and 4K 100 modes, in H.265 or H.264, work the same way, and 4K
100 plays at its full rate. It records no sound. Titles and gauges show
its GPS once the drone has moved: the clip doesn't say when its GPS track
starts, so orbis-reframe lines it up by matching the GPS speed against the
drone's own, which a hover or a clip shorter than about 8 seconds doesn't
allow. The A1's photos (`.insp`) don't open yet. A clip you renamed keeps
its recording time: the drone writes the clip's original name into the
file. Its preview file is found if you renamed it alike (`flight.insv` and
`flight.prx`) or left its name as it was.

## DJI Avata 360

A 360° drone. Experimental, from one contributor's drone (1920×1920 per
lens at 100 fps, 3000×3000 and 3840×3840 at 24, 30 and 60 fps, each in
Normal colour or D-Log M): its clips (`DJI_….OSV`) open, play, stitch and
export, the picture facing the drone's nose with the horizon where the two
lenses meet. The `.LRF` preview file and the `.SRT` file the drone writes
beside each clip aren't needed: everything is read from the `.OSV` itself,
and the Media tab shows the clip's cover picture. Titles and gauges show
the drone's GPS. Its clips are
[stabilized](stabilization.md#on-the-dji-avata-360) from the camera's own
record of where it pointed. D-Log M needs DJI's LUT (see
[Colour](colour.md#luts)). **Calibrate lenses…** doesn't work on its
clips, and it has no lens guards. A clip you renamed keeps its recording
time and finds its `.LRF`: the drone writes the clip's original name into
both files. Its photos (stitched `.JPG`, raw `.DNG` per lens) don't open
yet.
What's left before it's supported:
[its format notes](../formats/dji-360.md#before-the-avata-360-is-supported).

## GoPro MAX / MAX2

Experimental: a `.360` clip filmed at 5.6K opens, plays and exports. The
camera stitched it already, so the Stitching panel's settings don't apply.
Its clips are [stabilized](stabilization.md#on-the-gopro-max--max2) from the
camera's gyro and accelerometer. A take the camera split into several
files (`GS01…`, `GS02…`) opens as one clip, from any of them; keep them
together in one folder. If a file of the take is missing, a missing file
between two others leaves a gap where it was (black and silent), and
without the first file the clip starts at the first one that's there;
[Media information](media-information.md) shows the gap, or names the
first file when it's missing. The camera's preview file (`.LRV`) isn't
used for playback. Its GPS (`GPS5`) isn't read yet.

A **MAX2** clip opens too: the file names its model and serial in its own
metadata (there's no `GoPro …` maker note), its cube layout comes from the
file, and its gyro and accelerometer carry the order of their axes, which
the app applies; its own row turns them onto the sphere (measured on MAX2
footage by web360, not in the MAX's frame). It's marked untested, because
the picture's lag behind the frame times hasn't been measured yet: it uses
the MAX's, so very fast movement may stabilize very slightly less well.
The rest is read the MAX's way: chaptered takes, the preview and proxy
files when they're beside the clip, and its GPS, which titles and gauges
use for speed, altitude and heading.
What's left before it's supported:
[its format notes](../formats/gopro-max.md#before-its-supported).

## Other cameras

Other Insta360 models, such as the X3, aren't supported yet, and
orbis-reframe hasn't been tested with them. Their clips may open, with
general values for Insta360's cameras instead of ones measured on that
model, so the stitch seam, the horizon and stabilization may not look
right. Other DJI 360 cameras, such as the Osmo 360 family, are the same:
their clips open on the Avata 360's values if orbis-reframe can read them,
and untested. So is a supported camera filmed in a mode orbis-reframe
hasn't measured (a picture size it doesn't know): its clips open with the
values of the camera's other modes. When you add a clip like that, a
notice says so, once per camera or mode while orbis-reframe runs, with a
link to the sample clips wanted; tick **Don't show this again for this
camera** (or **for this mode**) to stop it for good. Media information
shows *⚠ Untested* under the model, or under the mode.

If you have one of these cameras, short clips from it help add it:
[sample clips wanted](../formats/README.md#sample-clips-wanted).
