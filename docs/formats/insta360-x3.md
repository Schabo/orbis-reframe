# Insta360 X3 file format

**Examined on sixteen takes from one camera (2026-12-26 and 2026-12-29)**,
firmware `v1.1.6_build1`: every 360 video mode, LOG, Active HDR, Timelapse,
TimeShift and Bullet Time. The X3 is the ONE X2's successor, so this is
written as differences from the ONE X2
([`insta360-one-x2.md`](insta360-one-x2.md), "ONE X2 §n" below) and the X5
([`insta360-x5.md`](insta360-x5.md), "X5 §n"). Markers as in
[`README.md`](README.md). The facts come from `ffprobe`, `insv_trailer_dump`,
a trailer and protobuf walk over every take, and the app's clip report; field
names are telemetry-parser's (X5 §13). The app reads all but the Bullet Time
takes; what's still open is in §8.

Reference clips (a contributor's, not in the repository), the videos 22-46 s
each, hand-held outdoors with far detail all round and the camera turned,
bare lenses, in Vivid where nothing else is said:

| Take | Mode | Files |
|---|---|---|
| `_017`, `_018`, `_019` | 5.7K at 29.97, 25, 24 fps | `_00_` + `_10_` + LRV |
| `_022`, `_023`, `_024` | 4K at 29.97, 25, 24 fps | one `VID` + LRV |
| `_020`, `_021` | 4K at 60000/1001, 50 fps | one `VID` |
| `_025` | 3K at 100 fps | one `VID` |
| `_050` | 3K at 100 fps, Standard filter | one `VID` |
| `_051` | 5.7K at 29.97 fps, LOG | `_00_` + `_10_` (whether there was an LRV isn't known) |
| `_052` | 5.7K at 29.97 fps, Active HDR, Standard filter | the same |
| `_053` | Timelapse, 5.7K, 4 s interval, 25 frames | `_00_` + `_10_`, sent renamed |
| `_054` | TimeShift, 5.7K, 58 frames | `_00_` + `_10_`, sent renamed |
| two, renamed | Bullet Time, 12 and 26 s | one file each |

## 1. Files ✅

- **5.7K: the ONE X2's three files** (ONE X2 §1): `VID_…_00_NNN.insv` (lens
  0, with the trailer), `VID_…_10_NNN.insv` (lens 1, no trailer) and the
  proxy `LRV_…_11_NNN.lrv`. ⚠️ The proxy's extension is `.lrv`, where the ONE
  X2's is `.insv`.
- **4K and 3K: one file**, `VID_…_00_NNN.insv`, with **both lenses side by
  side in one video stream** (§2). Its proxy is `LRV_…_01_NNN.lrv`: lens
  token `_01_`, not `_11_`.
- **No proxy at 4K 50, 4K 60 and 3K 100**, as Insta360's file-format table
  says 📖. It also lists none for Bullet Time, TimeShift and Timelapse.
- **A one-file take and a proxy look alike**: one stream, both fisheyes side
  by side. Metadata field 19 (`dimension`) tells them apart: it states the
  recording's picture size, 3840×1920, 2944×1472 or 2880×2880, in the proxy
  too, whose own stream is 1024×512. The app takes a single side-by-side
  stream as a recording only when it is the size field 19 states
  (`orbiscore::InsvHoldsBothLenses`).
- **Bullet Time is one file too**, but not a whole sphere: each lens's
  picture without its top and bottom (§2).
- Field 26 (`file_group_info`) is `{type, index 0, identify ""}`, the
  proxy's index 1. The type is 0 on plain video, 6 on Active HDR, 2 on the
  timelapse, 9 on the TimeShift and 1 on Bullet Time. ❓ How a long
  recording is split.
- No field 7: the recording time comes from the file name.

## 2. Streams ✅

| Mode | Video | Rate | Bitrate | Audio |
|---|---|---|---|---|
| 5.7K, each file | 2880×2880 | 24, 25, 30000/1001 | 60 Mb/s | AAC-LC 48 kHz stereo, 128 kb/s |
| 4K | 3840×1920 (1920² a lens) | 24, 25, 30000/1001 | 50 Mb/s | the same |
| 4K | 3840×1920 | 50, 60000/1001 | 80 Mb/s | the same |
| 3K | 2944×1472 (1472² a lens) | 100 | 100 Mb/s | the same |
| Timelapse, TimeShift, each file | 2880×2880 | 30000/1001 | 41-53 Mb/s | none |
| Bullet Time | 3840×960 (1920×960 a lens) | 120000/1001 | 100 Mb/s | AAC-LC 48 kHz stereo, 128 kb/s |
| Proxy, `_11_` and `_01_` | 1024×512 (512² a lens) | the clip's | 4 Mb/s | the same |

- **H.264 Main**, level 5.2, `yuvj420p`: 8-bit, full range, tagged BT.709
  (the ONE X2's say BT.601).
- **Lens 0 is the left half** of every side-by-side picture, one-file takes
  and proxies alike, and the calibration says so: its centre lies in the left
  half of the string's frame (§4). The app takes a one-file take's halves
  from there. Both lenses' pictures are upright.
- LOG and Active HDR have the plain 5.7K streams: 8-bit BT.709 by their
  tags, nothing in them saying LOG or HDR. The camera merges the HDR itself.
- ✅ **Bullet Time keeps the middle half of each lens's height**: field 27 is
  src 5952², dst 5760×2880, with an offset of x −8 (field 27.5) and y 1440
  (27.6), against dst 5760² and no offset in the other modes. The sphere has
  gaps above and below the lenses' axes, so the app doesn't open it.
- ⚠️ **At 3K a take can have lens 1 one frame behind lens 0.** On `_050`
  lens 1's half of the picture is 10 ms (one frame) older than lens 0's all
  through, each lens timed by its own picture's motion against the gyro; on
  `_025` the two are in step, as on every 5.7K and 4K take timed that way.
  With lens 1 moved a frame, the sync fine-tune goes from −6.8 to +0.1 ms.
  Nothing found in the trailer says which kind a take is.
- **`_10_` is one frame shorter than `_00_`** on every 5.7K video, as long on
  the timelapse and the TimeShift; on the first three, frame n
  of one is frame n of the other: the frame-to-frame change of the two files
  correlates at 0.95-0.97 unshifted, at most 0.65 a frame off.
- **The proxy starts on the clip's first frame** on all six: its picture
  matches the clip's best unshifted.
- ✅ **The frame shows the lens's circle past the blend band** at every size:
  by the calibration to 98.6° off axis or more at 5.7K and 4K, 101.8° at 3K,
  so the stitch's 90 ± 7.5° isn't cut as on the ONE X2 and the ONE R.

## 3. The `inst` trailer ✅

Framed as on the ONE X2 (ONE X2 §4): footer version 3, no Offsets table.

| hdr id | X3 | the ONE X2's |
|---|---|---|
| `0x0101` | metadata, 1.8 kB (below) | the same |
| `0x0200` / `0x0500` | 5.7K: each lens's first frame, one H.264 keyframe each. **4K and 3K: `0x0200` alone, one keyframe of both lenses side by side** | one each |
| `0x0300` | IMU: 20-byte raw samples at 1 kHz (§5), **on the timelapse and the TimeShift too**, over the whole recording | 56-byte doubles, 500 Hz |
| `0x0400` | exposure, 16 B a frame (§6) | the same |
| `0x0600` | timelapse and TimeShift: each frame's time, `u64` µs, the first equal to field 24; one a frame, without the X5's extra one (X5 §3.5) | |
| `0x0900`, `0x0a00` | as the ONE X2's ❓ | |
| `0x0c00` | timelapse and TimeShift, empty | |
| `0x1000` | TimeShift: a list of `{u64 ms, u64 speed}` ⚠️ (below) | |

No GPS record on these takes (no remote or phone connected ❓).

**Timelapse** ✅ (`_053`): field 30 `timelapse_interval` is 4000 and field 59
true, so 4 s, and the frames' times are 4.000 s apart. The exposure record
has an entry every 2 s, one of them at each frame's time. There is no
orientation record (type `0x1800`), where the X5's timelapse has that and no
IMU.

**TimeShift** ✅ (`_054`): field 30 is 66, but the frames are 0.47 to 1.00 s
apart, changing along the clip, so only record `0x0600` times them. ⚠️
Record `0x1000` looks like the speed the camera chose, from a time on: 10,
21, 30, 21, 30, 21 on the one take, the first before the first frame. Where
it says 21 and 30 the frames are 21 and 30 sensor frames (33.4 ms) apart;
where it says 10 they are mostly 14.

Metadata where it differs from the ONE X2's (ONE X2 §6):

| # | name | X3 | notes |
|---|---|---|---|
| 2 / 3 | `camera_type`, `fw_version` | `Insta360 X3`, `v1.1.6_build1` | |
| 19 / 44 | `dimension` / `resolution_size` | the recording's picture size | §1 |
| 22 | `gamma_mode` | `vivid`, `standard`, **`log`** | the filter; Active HDR writes its filter's, `standard` here |
| 24 | `first_frame_timestamp` | **µs** | the ONE X2: ms |
| 25 | `rolling_shutter_time` | 15.73 ms at 5.7K and 4K whatever the rate, 4.58 at 3K, **31.47 in Active HDR**, 6.57 in Bullet Time, 97.63 on the timelapse | Active HDR's is real ⚠️: 24-42 ms, mean 29, from the picture's motion over its height against the gyro in six windows (13-19 the same way on the LOG take). The timelapse's isn't checked |
| 27 | `window_crop_info` | src 5952², dst 5760²; at 3K dst 5888²; Bullet Time §2 | the lens picture is dst scaled down 2, 3 or 4 times |
| 28 | `gyro_timestamp` | +1.6 ms, also at 3K and in the timelapse modes; **+10.0 at 4K 60** | the sync holds with both (§6) |
| 53-56 | `offset_v2`, `offset_v3` and their originals | present | §4 |
| 62 / 65 | `is_raw_gyro` / `gyro_cfg_info` | 1 / {32, 2000} | as the X5 |
| 68 / 104 | `offset_states` / `guard_detected_type` | 6 `ProtectAuto` / 3 `Off` | the camera looks for a guard itself and found none; as the X4's |

**Absent**: 7, 80 (track order), 98, 111 / 112 (the 56-token string), 145
(lens profiles).

## 4. Calibration ✅

The 40-token `offset_v3` (X5 §5.3), in an **11904 × 5952** side-by-side frame,
lens type **71**, the same string on every take:

| | xi | fx fy | cx cy | yaw pitch roll | tx ty tz | k1 k2 k3 | p1 p2 |
|---|---|---|---|---|---|---|---|
| lens 0 | 1.94817 | 4610.75 4609.74 | 2973.53 2998.14 | 0.770 0.015 **90.642** | 0 0 0 | 0.4112 1.1673 −3.7276 | −0.00159 −0.00101 |
| lens 1 | 1.94817 | 4624.32 4624.31 | 8933.51 2989.53 | −0.612 −0.084 **89.722** | 0.00004 −0.00003 **−0.0268** | 0.3940 1.3237 −4.0684 | 0.00046 0.00050 |

- Read as the ONE X2's: `cx / cy` scaled by the lens picture's width / 5952,
  `fx / fy` by its width / field 27's dst. The roll is ~90° on both lenses, as
  on the X5; lens 1 sits 27 mm behind lens 0.
- The blocks are in the lenses' order (no field 80 says otherwise).
- ✅ **The lenses line up with the file's calibration alone at 5.7K and 4K**
  (`stitch::MeasureClipSeam`, first 10 s): 0.06-0.09° apart at the seam on
  seven takes, 0.18° on `_017`, and 0.05-0.11° on LOG, Active HDR, the
  timelapse and the TimeShift. The per-clip fit takes them to 0.04-0.07° or
  finds nothing to gain (three takes), so the model has no lens correction.
- ✅ **At 3K they are 0.3° apart**: 0.29-0.32° on three stretches of `_025`,
  0.27-0.29° on three of `_050`, two days later, with its lens 1 moved a
  frame (§2). The fit finds the same thing on both: lens 1's centre −0.35 to
  −0.37 % of the width across (5.5 px) and its pitch +0.45 to +0.57°, against
  about 0 % and −0.3° in the other modes. Presumably the 5888 window sits
  elsewhere on the sensor in this mode ❓. So 3K has a lens correction of its
  own (`InsvModel::CaptureMode::lensCorrection`: pitch +0.51°, centre
  −0.36 %, scale +0.08 %), which leaves 0.02-0.11° on both takes. ⚠️ One
  camera.
- No lens profiles (field 145): the stitch takes every clip as bare lenses.
- 📖 The X3's lens guards are glued on, not twisted on as the X4's and X5's
  are (the contributor).

## 5. The IMU ✅

- **The X5's 20-byte raw samples** (X5 §6.1), scaled by field 65, at 1 kHz,
  µs timestamps, exactly 1 ms apart. `_017` has a hole of 837 ms in it 1.4 s
  after its start, before the first frame.
- The IMU starts 1.8-3.6 s before the first frame.
- ✅ **Axes `-z,-x,y`** (sphere X ← −raw z, Y ← −raw x, Z ← raw y): the X5's
  `z,-x,-y` turned 180° about sphere Y. The clip report's axis fit
  (`--clip-report --measure`) picks it on all twelve videos: 95-100 % of the
  picture's turns explained, 1.3-11.5° from the free fit, gyro scale
  0.98-1.01. With it Horizon lock is level (`residual_stab --diagnose`, on a
  take of each layout: under 0.7° from gravity in roll, 0.4° in pitch).
  ⚠️ No clip turned deliberately about each axis yet.

## 6. Exposure and sync ✅

- One exposure entry a frame, µs; 4.5-6 ms on these overcast takes. One or
  two entries at the IMU's start are followed by a gap of 1.4-2.4 s.
- **Field 24 equals an exposure timestamp exactly**, as on the X5 (the ONE X2:
  5 ms before one).
- ✅ **A frame's time is the X5's** (X5 §7.1): field 24 + field 28 − 0.5 ms −
  half the exposure. The per-clip sync fine-tune (`stitch::MeasureClipSync`)
  finds 0.0 to +0.2 ms on the first nine takes, 4K 60 with its +10 ms of
  field 28 included, 0.0 on LOG and +0.9 on Active HDR (exposures of 10 to
  20 ms); −6.8 on `_050`, whose lenses are a frame apart (§2). The
  timelapse and the TimeShift can't be measured so: too few frames.

## Modes and sample clips

All the X3's modes 📖 (Insta360's shooting specs, Sources), with our clips.
The status words are the X5's (X5 §3.4).

| Mode | Spec | Files | Our clips | Status |
|---|---|---|---|---|
| 360 Video 5.7K | 5760×2880, 30 / 25 / 24 | `_00_` + `_10_` + LRV | one at each rate | **one clip** each |
| 360 Video 4K | 3840×1920, 60 / 50 / 30 / 25 / 24 | one `VID` (+ LRV at 30 and below) | one at each rate | **one clip** each |
| 360 Video 3K | 2944×1472, 100 | one `VID`, no LRV | two | enough for the seam (§4); **more wanted, the camera turning**: how often lens 1 is a frame behind (§2) |
| Active HDR | 5.7K 30 seen; ❓ which others | `_00_` + `_10_` | one at 5.7K 30 | **one clip** |
| LOG filter | | | one at 5.7K 30 | **one clip**: field 22 `log`; Insta360 publishes a LUT for it (below) |
| Vivid filter | | | most | baked into the picture |
| Standard filter | | | two | baked into the picture |
| Timelapse, TimeShift | 5.7K seen | `_00_` + `_10_`, no LRV | one of each | **one clip** each, 1 and 2 s of video: opens, stitches, level with Horizon lock |
| Bullet Time | 3840×960, 120 | one `VID`, no LRV | two | refused: not a whole sphere (§2) |
| Loop Recording | | | none | wanted, low |
| Split recording | | ❓ | none | wanted, low: one take over the split length |
| Single-lens Video | 4K 3840×2160 30 / 25 / 24; 3.6K 3584×2016, 2.7K 2720×1530, 1080p 1920×1088 at 60…24 | `.mp4` | none | wanted, low |
| Me Mode | listed among the single-lens modes, but its own spec row says not supported ❓ | | none | low |
| 360 Photo (Interval, Starlapse, Burst, HDR) | 72 MP 11968×5984, 18 MP 5952×2976 | `.insp`; `.dng` with PureShot RAW | none | wanted, low |
| Single-lens Photo | 36 MP 5984², 9 MP 2976² | `.insp` | none | low |
| Audio: Wind Reduction, Stereo, 360 Direction Focus | | | ❓ which ours used | one clip of each, low |
| Lens guards | | | none fitted | a clip with, low: they are glued on and come off once |
| IMU axes | | | twelve takes with turns (§5) | **a clip with deliberate turns about each axis** |

- 📖 The LOG LUT (`Insta360 X3 LUT.zip`, `X3-LUT-V1.0.0.cube`, 65³) is
  byte-identical to the ONE X2's, so the two cameras' LOG is presumably the
  same curve. On `_051` it gives a natural picture, by eye.

## 7. What the app reads

Read (2026-12-26, the 3K correction 2026-12-29):
- **Both kinds of take**: the ONE X2's pair, and one file whose halves are the
  two lenses (`Insta360Reader`, §1); any of a take's files names the clip.
- **The proxy** by either name, `_11_` or `_01_`
  (`InsvModel::oneFileProxyToken`).
- **The calibration** from `offset_v3` (§4), bare lenses, with a correction
  at 3K.
- **Timelapse and TimeShift**, stabilized from the gyro by each frame's own
  time (§3).
- **LOG** by field 22.
- **The guard setting** 6 with nothing found, as bare lenses.
- **The preview** from the lens pictures, one each or both in one (§3).
- **The IMU axes and the X5's capture time** (§5, §6).

Not read:
- **Bullet Time** (§2), refused with a message that says why.
- **Lens 1 a frame behind at 3K** (§2), left as it is: such a clip opens, the
  lenses 0.7-1.0° apart at the seam in fast turns (88-144°/s), which the
  maintainer couldn't see playing `_050`; its stabilization is about 5 ms off
  for each lens.

## 8. Open questions

1. Why the lenses sit apart at 3K, and whether another camera shows the
   same (§4).
2. How often a 3K take has lens 1 a frame behind, whether other modes do it,
   and whether the file says so (§2).
3. What fields 68 and 104 say with a guard on, and how much a guard scales
   the picture.
4. How a long recording is split.
5. Whether a second camera agrees: every value here is from one.

## Before it's supported

How far the X3 is from the checks in [*When a camera is supported*](README.md#when-a-camera-is-supported):
it stays experimental until all five hold.

| Check | Where it stands |
|---|---|
| Run by the maintainer | ✅ a contributor's clips, played, stabilized and exported in the app on NVIDIA |
| Stitch measured | **open**: the seam measured in every mode, 3K corrected (§4) but for a take whose lens 1 is a frame behind (§2); a check against Insta360 Studio's stitch |
| Motion axes | **open**: `-z,-x,y` from twelve takes with turns (§5); a clip turned deliberately about each axis wanted |
| Modes | **open**: every 360 video mode opens, and LOG, Active HDR, Timelapse and TimeShift, one clip each; Bullet Time doesn't (*Modes and sample clips*) |
| Lens guards | **open**: no clip with one |

## Sources

- Our clips (above), 2026-12-26 and 2026-12-29: `ffprobe`, `insv_trailer_dump`, a trailer and
  protobuf walk following X5 §4–§5, the app's clip report, `residual_stab`.
- The clips' contributor, on the lens guards and which LRVs the camera wrote.
- Insta360 X-series shooting specs (X3 column: modes, resolutions, frame
  rates, codec, bitrate, filters, audio, photo sizes and formats):
  <https://onlinemanual.insta360.com/x5/en-us/specs/shooting-specs>
- Insta360 file formats (two files at 5.7K, when no LRV is written,
  photo formats):
  <https://onlinemanual.insta360.com/x5/en-us/operating-tutorials/storage/fileformat>
- Insta360 LUT downloads (the X3's LOG LUT):
  <https://www.insta360.com/download/i-log>
- Gyroflow telemetry-parser, `src/insta360/mod.rs` (field names, IMU
  orientation tables, no X3 entry): <https://github.com/AdrianEddy/telemetry-parser>
