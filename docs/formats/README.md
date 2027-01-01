# Camera file formats

What this project knows about each camera's recorded files: one document per
camera, or per family where the cameras barely differ. The X5 document is the
full reference, built from our own footage; the others are written as
differences from it, or, for another vendor, from scratch.

| Camera | Kind | Document | Status in the app |
|---|---|---|---|
| Insta360 X5 | 360, one `.insv` with both lenses | [`insta360-x5.md`](insta360-x5.md) | supported; every fact checked on our clips |
| Insta360 X4 | 360, one `.insv` with both lenses | [`insta360-x4.md`](insta360-x4.md) | experimental: every 360 mode opens, stitches, plays from the proxy and stabilizes (a contributor's clips, one camera): its calibration frame read as the centred square the video shows, the calibration blocks reversed as its field 80 says (the seam 0.13-0.20°), the IMU axes and capture timing the X5's; open: lens guards (the file doesn't record them, no profiles: stitched bare), a second camera |
| Insta360 X4 Air | 360, one `.insv` with both lenses | [`insta360-x4.md`](insta360-x4.md) (with the X4) | experimental: opens, stitches, plays from the proxy, stabilizes and exports, its IMU axes and capture timing the X5's (a contributor's three clips, 8K, 6K, 4K 50, one camera); the calibration blocks reversed as its field 80 says, with Gyroflow's 13-term reading (the seam 0.07-0.15°); open: a split recording's second part refused (one owner's log), a second camera |
| Insta360 X6 | 360, one `.insv`, 10-bit modes | [`insta360-x6.md`](insta360-x6.md) | experimental: opens, stitches, stabilizes and exports, 10-bit, I-Log and HLG through LUTs; the IMU axes and Dolby Vision export confirmed (contributors' clips; not yet run by the maintainer); open: lens guards, the HLG LUT's highlight roll-off, 8K 50 real time |
| Insta360 ONE X2 | 360, one `.insv` per lens at 5.7K | [`insta360-one-x2.md`](insta360-one-x2.md) | experimental: 5.7K clips open from any of the take's files, stitch, stabilize and export (the maintainer's clips); open: a check against Insta360 Studio's stitch, a turning clip to confirm the IMU axes, the 4K / 3K one-file modes |
| Insta360 X3 | 360, one `.insv` per lens at 5.7K, one with both side by side at 4K and 3K | [`insta360-x3.md`](insta360-x3.md) | experimental: every 360 video mode opens, stitches (the seam 0.05-0.18° with the file's calibration; 3K has a correction of its own), plays from the proxy, stabilizes and exports, LOG, Active HDR, Timelapse and TimeShift too, Bullet Time doesn't open (a contributor's sixteen clips, one camera); open: 3K takes with one lens a frame behind, a check against Insta360 Studio's stitch, a turning clip to confirm the IMU axes, lens guards |
| Insta360 ONE R | modular: 360 mods (one `.insv` per lens at 5.7K), flat 4K and 1-inch mods (`.mp4`) | [`insta360-one-r.md`](insta360-one-r.md) | experimental: the Dual-Lens 360 Mod's 5.7K clips open from any of the take's files, stitch (the file's short calibration read as an equidistant lens), stabilize and export, on firmware v1 and v2 (a contributor's clips, two cameras); open: a check against Insta360 Studio's stitch, a turning clip to confirm the IMU axes, the 4K / 3K modes and the flat mods |
| Antigravity A1 | 360 drone, one `.insv` with both lenses | [`antigravity-a1.md`](antigravity-a1.md) | supported: 8K, 5.2K and 4K 100 clips, H.265 or H.264, open, stitch, play, stabilize (leveled by the drone's own attitude) and export (a contributor's clips); GPS lined up with the video by the drone's own speed, Direction lock held by its attitude; a renamed clip found again by the name it holds; open: photos |
| Insta360 Luna (Pro / Ultra) | flat gimbal camera, `.mp4` | [`insta360-luna.md`](insta360-luna.md) | not yet; desk research, no clips |
| DJI Avata 360, Osmo 360 II | 360, `.osv` | [`dji-360.md`](dji-360.md) | Avata 360 experimental: opens, stitches (DJI's own lens model), plays and exports, GPS for titles and gauges, D-Log M through DJI's LUT, stabilization from the camera's fused attitude (a contributor's clips); open: other modes. Osmo 360 II experimental: 8K and 6K clips open, stitch, play from the proxy, stabilize from the camera's fused attitude and export (a contributor's 16 clips, one camera, all of near things); open: the seam on far detail, D-Log M, slow motion, lens guards |
| DJI Osmo 360 | 360, `.osv` | [`dji-360.md`](dji-360.md) | experimental: 8K, 6K and 4K clips open, stitch, play from the proxy, stabilize from the camera's fused attitude and export (a contributor's six clips, one camera); open: the seam on far detail, D-Log M, slow motion, lens guards |
| GoPro MAX, MAX2 | 360 stitched in the camera, `.360` (an equi-angular cubemap) | [`gopro-max.md`](gopro-max.md) | MAX experimental: 5.6K clips open (a take in chapters as one clip), play (the cube on the GPU, the faces where the file's `PMOD` puts them), stabilize (the gyro, its axes and lag measured from the picture) and export (a contributor's clips); other modes and the MAX2 open untested; open: the seam's parallax, 3K, the MAX2 |

## When a camera is supported

A camera is **supported** once all of these hold. Until then it is
**experimental**: its clips open and work, but some of these checks are
still open; its document's *Before it's supported* section says which.

1. **The maintainer has run it**: real clips from the camera, played,
   stabilized and exported by the maintainer on NVIDIA, not only reported
   working by a contributor.
2. **The stitch is measured**: the seam within a fraction of a degree, and
   checked against the camera maker's own stitch or the camera's thumbnail.
3. **The motion axes are confirmed** on a clip turned deliberately about
   each axis, so stabilization and Horizon lock hold.
4. **The modes work**: the camera's 360 modes and colour profiles
   (standard, log, HDR) open, play in real time and export, log and HDR
   through their LUTs. A mode we have no clip of is listed as such in the
   camera's document.
5. **Lens guards** stitch right with each guard the camera maker sells, or
   the camera has none.

The README, the user manual's *Getting started*, the project page and the
table above change together when a camera moves from experimental to
supported.

## Sample clips wanted

A camera's document lists every mode the camera has and which of them we
have clips of: so far the
[X5](insta360-x5.md#34-every-mode-and-our-clips-of-it),
[X6](insta360-x6.md#modes-and-sample-clips),
[X4 and X4 Air](insta360-x4.md#modes-and-sample-clips),
[ONE X2](insta360-one-x2.md#33-every-mode-and-our-clips-of-it),
[X3](insta360-x3.md#modes-and-sample-clips),
[ONE R](insta360-one-r.md#modes-and-sample-clips),
[Antigravity A1](antigravity-a1.md#modes-and-sample-clips),
[DJI Avata 360 and Osmo 360 II](dji-360.md#modes-and-sample-clips) and
[GoPro MAX](gopro-max.md#modes-and-sample-clips). The others get
the list when their first clips arrive.
Most of the documents above are desk research: **we need short clips from
every camera above that isn't supported yet** (except the ONE X2: the
maintainer has one; for the X3 and the ONE R, their other modes) to find out what the
files really hold. If you own one, please
[offer some clips](https://github.com/Schabo/orbis-reframe/issues/new?template=sample_clips.yml).

**A clip report first.** orbis-reframe can describe a clip without sending
it: **File ▸ Clip report…** (or `orbis-reframe --clip-report FILE -o
report.json`) saves the file's structure, the camera's metadata decoded as
far as it goes, what the app makes of it and statistics of its motion and
GPS data, without pictures, folder names, positions or the serial number
(in versions after 0.11.0; the user manual's *Media information* chapter
has a section on it). Attach one per
mode to the issue: it tells us most of what a first round of clips would,
and which clips to ask for next. Clips are still needed for what only the
picture shows (the seam, colour, lens guards).

- **Straight from the card**, untouched: not exported, trimmed or re-saved
  by Insta360 Studio, DJI Studio, GoPro Quik or any other app (they rewrite
  the metadata we need to read). Copy the whole set of files the camera
  wrote for each take: both `_00_` and `_10_` files on two-file cameras, and
  the `.lrv` / `.LRF` proxies.
- **Short**: 10–30 s per clip is plenty. Hold the camera still for the
  first few seconds, then move and turn it: the movement is what the
  stabilization data is checked against.
- **One clip per recording mode** if you can (resolution and frame rate),
  and one in each colour profile the camera has (standard, log, HDR / Dolby
  Vision). With and without a lens guard, if you have one.
- **Say** which camera, its firmware version, and the mode and settings of
  each clip.
- **Privacy**: clips can hold GPS positions, faces, licence plates and the
  camera's serial number. Film somewhere you're happy to share. The clips
  are only used to develop and test orbis-reframe: they're never put in the
  repository or published. An issue and the links in it are public; if the
  footage shouldn't be, open the issue without the link and say so.

Wanted most: the **Insta360 X4**, **X4 Air** and **X6**, the **DJI Osmo 360
II** outdoors and in D-Log M, the **Osmo 360** and **Osmo 360 Air**, the
**GoPro MAX2** and the MAX's 3K mode, then the rest of the table.

## Confidence markers

Every document marks its facts the same way:
- ✅ **verified**: parsed by our code and cross-checked (ExifTool byte-for-byte,
  ffprobe, several clips agreeing, and/or an independent implementation)
- 📖 **documented externally**: stated by an independent source and
  consistent with our files (or, without files, not contradicted by
  anything), but not exercised by our code
- ⚠️ **inferred**: strong evidence, but not validated end to end
- ❓ **unknown**

A desk-research document has no ✅: nothing in it has met a real file yet.

## Where the knowledge may come from

- Files the cameras recorded, public documentation (manuals, spec sheets,
  ExifTool, Gyroflow's telemetry-parser), forums and patents.
- Clip reports owners made of their files (above): what the files hold, read
  by our own code. Cite the report (its issue) as you would a clip.
- **Never** from disassembling or decompiling a vendor's software or SDK
  ourselves.
- Some open-source projects state facts they found by reverse-engineering a
  vendor's software. **File-format facts** from them -- schemas, field
  numbers, units, which track holds which lens, the lens model's formula,
  IMU axes and timing -- may be used: cite the source and check each against
  our own files before the code relies on it. **The vendor's own tuning and
  algorithm choices** -- blend and seam widths, which of several
  calibrations the vendor's app picks, constants read out of a running app --
  aren't needed to read a file: we measure those ourselves on our footage.
- Every fact says where it came from.
