# GoPro MAX / MAX2 — `.360`

**Measured on a contributor's MAX clips (2026-11); the app opens them,
experimentally** (`camera::GoproReader`, orbis-core's `gopro/`,
`orbiscore::EacCubeStitcher`, the stitch shader's `cubeSample`). Markers as
in [`README.md`](README.md): ✅ is read by that code and checked on our clips
(*Modes and sample clips*), all from one MAX on firmware `H19.03.02.02.00`;
nothing about the MAX2 has met a real file yet. Every fact says where it came from; *Sources* lists them.

The short version: **the camera stitches.** A `.360` isn't two fisheye
pictures like the other cameras here: the MAX turns each lens's picture into
three faces of an **equi-angular cubemap** (EAC) and writes the six faces
into two HEVC streams. What the app adds is the cube→sphere map, the blend
across the one lens boundary, and the IMU work.

## 1. Files and streams

- ✅ A take is a `.360` with a `.LRV` proxy and a `.THM` preview beside it,
  one name (`GS012267.360`): `GS`, two digits for the chapter, four for the
  take (ffprobe; the files on the card).
- ✅ The container is MP4 (`ftyp` `mp41`), written `mdat` first and `moov`
  at the end, so the track table is the file's last ~1 MB (its top-level
  boxes, on every `.360` here). The maker note at the start of `mdat` names
  the camera (`GoPro Max`), its serial and firmware (ffprobe; the bytes).
- ✅ Seven streams (ffprobe on all six files and the four of `GS0n2270`):

  | index | what |
  |---|---|
  | 0 | HEVC Main, **4096×1344**, 8-bit full range: lens A's three faces |
  | 1 | AAC, stereo, 48 kHz |
  | 2 | `tmcd` timecode |
  | 3 | `gpmd`: the sensor telemetry, one GPMF sample a packet (§3) |
  | 4 | `fdsc`: per-frame records, not decoded |
  | 5 | HEVC Main, **4096×1344**: lens B's three faces |
  | 6 | PCM float, 4 channels, 48 kHz (the four microphones) |

  The two video streams **aren't adjacent**: "the first two video streams"
  is right, "streams 0 and 1" isn't.
- ✅ The two video streams have the same frame count on every file (ffprobe);
  the reader pairs them frame by frame. ❓ Nothing in the container promises
  it.
- ✅ The `.LRV` holds the **two raw fisheye circles** side by side, H.264
  1408×704: radius 352 px, centres (352, 352) and (1056, 352), touching,
  no padding (measured on its frames). Not the cube, so playback doesn't
  use it (the picture must be the same sphere the same way).
- ✅ The `.THM` is a 704×352 JPEG of the same two fisheye circles as the
  `.LRV`, side by side (looked at on every `.THM` here); the media pool
  shows it as it is.
- 📖 The MAX has GPS (retail spec listings). ✅ With GPS on, the telemetry
  carries a GPS stream: `GPS5` (latitude, longitude, altitude, 2D and 3D
  speed, ~18.2 rows a second), `GPSF` (fix), `GPSU` (UTC time), `GPSP`
  (DOP × 100) and `GPSA` (`MSLV`), once a packet (`GS0n2270`). That take
  never had a fix: `GPSF` 0 and `GPSP` 9999 throughout, every `GPS5` row
  `0, 0, −17 m, 0, 0`. 📖 `GPSF` 0 is no lock (GoPro's GPMF documentation).
  ✅ Its `GPSU` still ran, 2026-11-29 11:01:41 UTC at the start and 25 min
  22 s later at the end, while the container's `creation_time` (the camera's
  own clock, which the reader shows as the recording time) says 2016-05-13
  20:59:01: the camera's clock wasn't set. The other takes have no GPS
  stream, so GPS was off for them. Neither state shows in the global
  settings (§6). The reader doesn't use the MAX's GPS.
- ✅ **The MAX2 writes `GPS9`**, GoPro's newer nine-value row, instead of
  `GPS5` (our parse of `GS010038.360`: 4885 rows, 4452 fixes at 9.92 Hz);
  the reader reads it. Measured on `GS010051.360` (249.5 s, a fix
  throughout): 2494 rows at 10 Hz (`fix` 3 in every row, DOP 1.2-3.3),
  speeds to ~80 km/h agreeing with the positions a second apart to
  ~0.3 m/s. Each row is latitude, longitude, altitude, the 2D and 3D
  speeds, days, seconds of the day, DOP and fix, scaled by its own `SCAL`
  (1e7, 1e7, 1000, 1000, 100, 1, 1000, 100, 1): days counts from
  2000-01-01 and seconds is milliseconds of the UTC day (the first row's,
  44279.000 s, is the container's `creation_time` second). Fixes are timed
  in video time from their packet's time by their stamps' distance from
  the packet's first row, as the IMU's rows in the same packet are; the
  heading the row doesn't carry comes from the movement between fixes.

## 2. Geometry

✅ Each stream is one strip of three cube faces, `SIDE | CENTRE | SIDE`,
4096 = 1376 + 1344 + 1376. With x right, y forward (lens A), z up:

```
stream 0:  LEFT  | FRONT | RIGHT     (FRONT upright; the strip runs on left to right)
stream 1:  DOWN  | BACK  | TOP       (turned: BACK's right edge meets TOP, its left DOWN)
```

In a face's (u, v) ∈ [−1, 1], u along the strip and v down it, with
e = atan(component / dominant) · 4/π:
FRONT (e_x, −e_z), RIGHT (−e_y, −e_z), LEFT (e_y, −e_z), BACK (e_z, −e_x),
TOP (e_y, −e_x), DOWN (−e_y, −e_x).

- ✅ **The centre face** is 1344 px for 90°, square.
- ✅ **A side face** is 1312 px for 90°, cut in half where the two lenses
  meet (the plane y = 0), with a **64 px overlap** between the halves: the
  half nearer the centre face at 0–656 of its 1376 px region, the outer half
  at 720–1376. The overlap is both lenses' view of the same 64 px: each
  half runs on **32 px** past the boundary, half the overlap, and there the
  strip switches to the other lens. The stitch cross-fades the halves over
  those ±32 px. Measured on seven frames (`GS012267.360` at 5, 20, 40 and
  60 s, the three `GS012266` chapters at 100 s), both streams, both side
  regions: in all 28 regions the strongest column-to-column step between
  columns 600 and 780 is at 687 | 688, the boundary (656) plus 32.
- ✅ **Equi-angular**: a pixel's direction is linear in angle across the
  face (the e above), not in its tangent. A rectilinear reading gives a
  curved horizon and a bad seam.
- ✅ **The cube is exactly 90°**: the faces' directions are the six axes.

*How it was measured*: on `GS012267.360` at 5 s, FFmpeg 9.1's own stitch of
the same frame (`v360_vulkan`, `input=gopromax`) as the reference, used as
a black box — its output, not its code. For each face of our equirect,
every strip region of both streams, all eight symmetries of a square and the
face's offset and scale in the region were tried, and the one whose picture
correlates best with FFmpeg's kept: FRONT at NCC 0.998, BACK 0.999, each
half of each side face ≥ 0.9994, the runner-up of every face ≤ 0.62. The
side faces' 1312 px span and 64 px overlap are where each half fits. With
the cross-fade over the overlap, our render of the seven frames above
matches FFmpeg's at 44.68 dB over the whole frame and 48.91 dB within 32 px
of the lens boundary. A fade twice as wide, which reads the other lens's
pixels 32–64 px past the boundary, gave 38.02 and 29.10 dB. An earlier
layout, max2sphere's (square 1376 px side faces, a 32 px band), put face
edges through the scene; it is not used.

- ✅ **The file states the layout**: the global settings' `PMOD` is
  `[32, 1408, 1376]` on all six files (§6). ⚠️ Read as half the overlap
  (32) and a side region (1376), the centre being what the side regions
  leave of the strip: that is the measured layout, and it's how the reader
  takes the layout from the file. ❓ `1408` is the centre face plus the
  overlap, a side region plus half of it, and the `.LRV`'s width alike; one
  mode can't tell which. The reader doesn't use it.
- ✅ **The seam.** The cross-fade over the overlap keeps the far field's
  detail across the boundary as FFmpeg's does: on the seven frames above,
  the mean luminance gradient within 4 px of the boundary over that 3–10°
  away from it is within 0.08 of FFmpeg's on every frame. The hard cut's
  face edges measure **0.46** on the seam metric
  (`EacCubeStitcher::SeamRatio`: the median jump across a face boundary
  over the median of the busiest gradients inside the faces; the wrong
  layout measured 12–14). Near objects still disagree across the
  boundary: the lenses are ~22.75 mm apart sideways and ~36.4 mm along the
  axis (`SHFX` / `SHFZ`, §6), parallax no blend can hide.

## 3. Telemetry

- 📖 GPMF is a big-endian KLV tree: a FourCC, a type character, a one-byte
  structure size and a two-byte repeat count, then size × repeat payload
  bytes padded to 4. Type 0 (null) is a nest: its payload is more KLV
  (GoPro's GPMF documentation). ✅ Walked by those sizes, the telemetry
  track and the settings block of all six files read to their exact ends
  (`orbiscore::WalkGpmf`, `orbis-core/gopro/Gpmf.h`).
- ✅ Each sample is one `DEVC`, and its streams are sibling `STRM`s in it.
  The MAX writes one type that isn't in the documentation's list, `#`, on
  `DISP`; the walk steps over it by its size.
- ✅ One GPMF sample a `gpmd` packet, ~1.04 s each (63 for `GS012267.360`),
  each with fifteen streams by `STNM`: Accelerometer, Gyroscope,
  Magnetometer, CameraOrientation, ImageOrientation, Gravity Vector,
  DisparityMatrix, Sensor ISO, Exposure time, White Balance RGB gains and
  temperature, Image uniformity, AGC audio level, Microphone Wet, Wind
  Processing (our parse of all six files), and the GPS stream when GPS is
  on (§1).
- ✅ The motion streams, measured on every file:

  | stream | rate | `SCAL` | unit |
  |---|---|---|---|
  | Gyroscope (`GYRO`) | 801.6 Hz (median, §3.1) | 939 | rad/s = raw / 939 |
  | Accelerometer (`ACCL`) | ~200 Hz | 417 | m/s² = raw / 417 |

  A resting camera reads 9.94 m/s², so the unit is m/s² and the reader
  divides by g. 📖 `SCAL` is the divisor, `SIUN` the unit, `STNM` the name
  (GoPro's GPMF documentation). ✅ Gyro in rad/s against the camera's own
  `CORI` attitude: median ratio 0.995.
- ✅ Both carry `MTRX = [0,−1,0, 1,0,0, 0,0,1]`, the sensor's axes in the
  camera body, and `ORIN` / `ORIO` say the same in letters; the reader
  applies `MTRX`. ❓ GoPro's documentation doesn't list `MTRX`, `ORIN` or
  `ORIO`; their reading here is that applying `MTRX` makes the gyro agree
  with the picture (§4).
- 📖 `CORI` is the camera's orientation since the start, `IORI` the image's
  relative to the camera body, both quaternions a frame; `GRAV` gravity;
  `DISP` a 1-D depth map of what both lenses see (GoPro's documentation,
  for the MAX). ✅ `IORI` is the identity on every frame of every file (0.000°
  at most) while `CORI` turns up to 180°: see §7.

### 3.1 Timing

- ✅ Each stream carries `STMP`, the camera clock's time of its first row
  (µs), and `TSMP`, its rows so far. 📖 `TSMP` is the count since recording
  started (GoPro's documentation; it lists `STMP` for the Fusion only).
  ✅ A row's time runs forward from `STMP`: t(row n) = STMP + n / rate.
  Read backwards (`STMP − (TSMP − n) / rate`) every join of a clip is out of
  order; read forwards each chunk's rows end ~1 ms before the next `STMP`.
- ✅ The rate is the **median** of the chunks' ΔTSMP / ΔSTMP: the camera
  stops mid-sample at a clip's end (the last gyro chunk of `GS012267.360`
  has 128 rows against a full ~1.04 s span), which drags a first-to-last fit
  to 790.6 Hz where the median gives 801.6.
- ✅ The camera clock and the video clock are one clock. `STMP` against the
  same sample's packet time, a straight-line fit:

  | clip | slope | video 0 at | gyro residual | accel residual |
  |---|---|---|---|---|
  | GS012267 (64 s) | 1.000000 | +171.5 ms | max 0.61, rms 0.36 ms | max 2.58, rms 1.45 ms |
  | GS012268 (58 s) | 0.999999 | +171.7 ms | max 0.62, rms 0.36 ms | max 2.60, rms 1.45 ms |
  | GS022266 (482 s) | 1.000000 | +171.4 ms | max 0.63, rms 0.36 ms | max 2.58, rms 1.44 ms |
  | GS062269 (chapter 6) | 1.000000 | +2412.97 s | max 0.62, rms 0.36 ms | max 2.46, rms 1.44 ms |

  The reader therefore gives `ImuTrack` one `frameTimes` pair a sample (the
  packet's time, that sample's gyro `STMP`), exact by construction, and
  `captureScale` 1. `camera_test` checks slope and residuals on
  `GS012267.360`.

## 4. Gyro axes and picture lag

- ✅ **Axes**: body → the stitch's world is `-y,x,z`
  (`orbiscore::ImuTrack::axisMap`; sphere x right, y forward, z up ← body
  −y, −z, x). Not in the file. *Measured*: FFmpeg's equirect of frames k
  and k + 1 (oriented as ours, §2); frame k turned by the gyro's turn over
  the frame under each of the 24 proper signed permutations; each scored by
  how much of the photometric change to frame k + 1 it explains. One map
  wins on both clips tried: 30.5 % explained on `GS012267.360` (runner-up
  3.4 %), 32.5 % on `GS012268.360` (runner-up 9.7 %); the X5's `z,-x,-y`
  explains none. In the editor's stabilizer (`tools/residual_stab`,
  `GS012267.360` 0–15 s, forward view): Direction lock leaves 0.54°/frame
  against 1.09 unstabilized (`z,-x,-y`: 1.12, worse than nothing); Horizon
  lock's up stays within 1.6° roll / 0.7° pitch of gravity.
- ✅ **Lag**: the picture's motion lines up with the gyro **10 ms** after
  the frame times. *Measured* the same two ways: the frame-to-frame fit
  scores best at +10 ms (10.40 / 9.89 / 10.43 at 0 / +10 / +20 ms on
  `GS012267.360`), and Direction lock leaves 0.618 / 0.554 / **0.537** /
  0.571 / 0.627°/frame at 0 / +5 / +10 / +15 / +20 ms there, 0.587 → 0.562
  at 0 → +10 ms on `GS012268.360`. ⚠️ Most likely the sensor's middle row
  read that long after the frame's time (a rolling shutter).
- Both are in the GoPro table's row for the MAX's 5.6K
  (`orbiscore::GoproMode`).
  A model or mode without a row opens with them, marked untested.

## 5. Chapters

- ✅ A long take is split into chapters, `GS01nnnn.360`, `GS02nnnn.360`, …
  (the take's four digits the same). The container doesn't link them: no
  edit list, no chapter list, nothing naming the next file.
- ✅ The camera clock runs on across a take: on chapter 6 of a take,
  `STMP` at video 0 is +2412.97 s, and five 482.56 s chapters before it
  account for 2412.80 s, leaving +0.17 s, the same offset every first
  chapter has (§3.1). So a chapter's place in its take is in its own
  telemetry.
- ✅ On a complete three-chapter take (`GS012266`–`GS032266`, 482.56 +
  482.56 + 352.60 s) the first `CameraOrientation` `STMP` of each chapter is
  the one before's plus that one's video length, to the microsecond (a gap
  of 0.0000 s, twice). The same on the four-chapter take `GS012270`–
  `GS042270` (482.56 + 481.52 + 482.56 + 77.80 s), three times.
- ✅ A full chapter at 5.6K is 482.56 s, 12064 frames at 25 fps: both full
  chapters of `GS012266` (4 008 822 602 and 4 008 589 075 bytes),
  `GS012270` and `GS032270`, and the five before `GS062269` by its clock
  (above). That is 464 telemetry packets of 26 frames, and the camera ends a
  chapter on a packet: `GS022270` stopped one packet early, at 12038
  frames, 481.52 s (4 000 596 104 bytes), though its bit rate is the same
  as its neighbours' (66.5 Mb/s) and the take goes on in `GS032270` with
  no gap. ❓ Why that chapter is short. ⚠️ Seen on one camera in one mode;
  the table's 5.6K row holds the full length (`GoproMode::chapterSec`) and
  counts a chapter within 2 s of it as full.
- The reader opens a take from its earliest chapter beside it as one clip
  of parts (`findChapters`): the later chapters by name, each checked to be
  the same camera (serial) with the same streams, and placed by that
  `STMP`. A chapter number that isn't there doesn't end the take: the next
  one that is starts where the clock puts it, on the frame grid, leaving a
  gap; one that starts earlier than the one before ends ends the clip
  there. A later chapter's `.360` names the earliest chapter beside it that
  takes it in (`clipFileFor`), so each chapter is in one clip. When the
  take's first chapter isn't beside it, the clip starts at the earliest
  that is and names the first (`missingFirst`, `GS01` and the take's
  number); when the last chapter is a full one, the clip names the next
  (`mayContinueIn`), a guess, since nothing in the file says the take goes
  on. The motion is each chapter's own track joined (`JoinImuTracks`).
  ✅ `camera_test` on `GS012270`: 1524.440 s in four chapters; with only
  `GS01` and `GS02` beside each other, 964.080 s, which may go on in
  `GS032270.360` (the short chapter counts as full).
  ✅ `camera_test` on `GS012266`: 1317.720 s, the IMU over 1317.799 s,
  strictly ordered; the picture reads on across the first chapter's end
  (482 520 → 482 560 ms). With one chapter missing (the others symlinked
  into a folder of their own): without `GS02`, `GS03` starts at 965.120 s
  and the clip is still 1317.720 s, the IMU empty in the gap; without
  `GS01`, the clip is `GS02` + `GS03`, 835.160 s, naming `GS012266.360`,
  and `GS03` belongs to it; without `GS03`, 965.120 s, which may go on in
  `GS032266.360`. With the take broken after `GS01` (another take's first
  chapter in `GS02`'s place, its clock starting before `GS01` ends), `GS01`
  is a clip alone and `GS03` belongs to `GS02`'s clip, not to `GS01` or to
  one of its own.

## 6. Global settings

The global settings are one GPMF block in `moov/udta/GPMF` ✅ (our parse;
the reader reads `PMOD` from it). On all six files and the four of
`GS0n2270`, the same but for nothing that matters here (`GS0n2270`'s
differs from `GS012266`'s in one key only, `PVUL`: `"R"` there, `"F"` on
`GS012266`; ❓ not in GoPro's documentation):

- ✅ `PMOD = [32, 1408, 1376]` (§2). ❓ Not in GoPro's documentation.
- ✅ `PRJT = "EACO"` in the `.360`, `"FSFB"` in the `.LRV`: the cube and
  the two fisheyes. 📖 GoPro's documentation: "Lens Projection", "GPRO" or
  "EACO" for 360 modes (it doesn't list `FSFB`).
- ✅ `EISE = "N"`, `EISA = "N/A"`. 📖 `EISE` is electronic stabilization,
  N off, Y on; `EISA` which kind was applied (GoPro's documentation).
- ✅ `SROT = 20.74`. 📖 The sensor's read-out time in ms (GoPro's
  documentation). ❓ Not used yet: the camera made the cube from the
  rolling-shutter picture, so there's no per-row correction left to apply.
- ✅ `ZFOV = 0`, `RATE = "2_1SEC"`. ❓ What they mean on the MAX.
- ✅ The lens calibration, the same on every file: `KLNS` (5 terms a
  lens), `CTRX` / `CTRY`, `MFOV = 100`, `SFTR`, the lens pose `SHFX =
  22.75`, `SHFY = −0.13`, `SHFZ = −36.43`, `ANGX = 0.05`, `ANGY = 180.19`,
  `ANGZ = −0.97`, `CALW` / `CALH = 4056 × 3040`. ⚠️ Millimetres and degrees,
  and the lenses before the camera made the cube (the `.LRV`'s picture);
  the `.360` needs none of it. ❓ None of these is in GoPro's documentation.

## 7. Stabilization in the camera

✅ **The camera doesn't stabilize the 360 picture on our clips.** `EISE` is
`N` on every file (§6), and `IORI` — the image's orientation relative to
the camera body — is the identity on every frame (0.000° at most), while
`CORI`, the camera's own, turns by up to 180°. The picture moves with the
camera, and the gyro explains its motion (§4). 📖 GoPro sells the MAX with
"Max HyperSmooth" and Horizon Leveling (its product pages): for its
single-lens HERO mode and the reframed export, as far as these files show.
❓ A clip filmed with HyperSmooth on in a 360 mode, if the camera offers it,
would say whether `EISE` / `IORI` change.

## Modes and sample clips

📖 360 video at 5.6K30 and 3K60 (GoPro's MAX comparison chart). ✅ Our
clips are 5.6K at 25 fps; ⚠️ the camera's 50 Hz setting, as GoPros offer.
**Enough** means examined here and what the reader keeps per mode (the
layout, the IMU axes, the lag) checked on it.

| Mode | Our clips | Status |
|---|---|---|
| 360 5.6K, 25 fps | `GS012267` (65 s), `GS012268` (58 s), `GS012266` (three chapters, 1317.7 s, opened as one clip), `GS062269` (chapter 6 alone); fw `H19.03.02.02.00`, GPS off. `GS012270` (four chapters, 1524.4 s, its second a packet short; GPS on, no fix) | enough |
| 360 5.6K, 30 fps | — | wanted: the same layout and lag? |
| 360 3K, 60 fps | — | **wanted**: its stream size, `PMOD`, the lag |
| MAX2, any | — | **wanted**: model name, stream size, `PMOD`, axes |

## Open questions

- ❓ `PMOD[1]` (§2), and whether `PMOD` changes with the mode (a 3K clip
  would say).
- ❓ `fdsc`, the per-frame record track: not decoded.
- ❓ `SROT`'s use, `ZFOV`, `RATE`, `PVUL`, and what `CORI`'s convention is.
- ❓ Why the camera ended `GS022270` a telemetry packet early (§5).
- ❓ A take with a GPS fix on the MAX: whether `GPS5` keeps its rate and
  what `GPSF` and `GPSP` read then (§1). The MAX2's `GPS9` is read (§1);
  a MAX take with a fix is still wanted for `GPS5`.
- ❓ The MAX2: nothing here has met one of its files.
- ❓ Whether the two video streams are guaranteed frame-locked.

## Before it's supported

How far the MAX is from the checks in [*When a camera is supported*](README.md#when-a-camera-is-supported):
it stays experimental until all five hold.

| Check | Where it stands |
|---|---|
| Run by the maintainer | ✅ |
| Stitch measured | ✅ not ours to measure: the camera stitches the picture itself (§2) |
| Motion axes | **open**: `-y,x,z` is measured from the picture on two clips, well ahead of the other maps (§4); a clip turned deliberately about each axis wanted to confirm it |
| Modes | ✅ 5.6K at 25; 5.6K 30 and 3K 60 have no clip yet (*Modes and sample clips*) |
| Lens guards | ✅ not ours to handle: the picture comes stitched from the camera |

## Sources

- Our MAX clips (*Modes and sample clips*): streams and frame counts by
  `ffprobe`; the maker note and boxes by their bytes; the telemetry and
  global settings parsed as GPMF; the layout fitted against FFmpeg's
  stitch, the axes and lag against the picture's own turn, as §2 and §4
  describe.
- GoPro, GPMF documentation (the framing, `TSMP`, `SCAL`, `SIUN`, `STNM`,
  `CORI`, `IORI`, `GRAV`, `DISP`, `EISE`, `EISA`, `PRJT`, `SROT`, `GPS5`,
  `GPSF`, `GPSP`, `GPSU`):
  <https://github.com/gopro/gpmf-parser/blob/main/README.md>
- GoPro, MAX / HERO13 Black / MAX camera comparison (360 modes 5.6K30,
  3K60):
  <https://fotoforma.pl/userdata/public/assets/Kamil/GoPro/GoPro%20MAX%20360/MAX_H13Black_MAX_CameraComparison_en-US_REVA.pdf>
- GoPro, MAX product page (Max HyperSmooth, Horizon Leveling):
  <https://gopro.com/en/gp/shop/cameras/buy/max/CHDHZ-203-master.html>
- Retail spec listings saying the MAX has GPS:
  <https://www.currys.co.uk/products/gopro-max-360-5.6k-action-camera-10280301.html>,
  <https://m.cdw.com/product/gopro-max-action-camera/5861939>
- FFmpeg 9.1, `v360_vulkan` with `input=gopromax`, used as a black-box
  reference picture for §2: <https://ffmpeg.org/ffmpeg-filters.html#v360>
- trek-view's max2sphere, whose layout was tried first and doesn't match
  (§2): <https://github.com/trek-view/max2sphere>
