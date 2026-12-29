// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <orbis-core/metadata/Imu.h> // orbiscore::ImuSample
#include <orbis-core/Ycbcr.h>        // orbiscore::YcbcrCoding
#include <orbis-core/stitch/LensProfile.h>

namespace orbiscore {

// Insta360's own maker-notes fields from an .insv file's proprietary trailer.
// `parameters` is the short lens calibration ("number of lenses, 6-axis
// orientation of each lens, raw resolution" per the format's public
// documentation — see ReadInsvMakerNotes below). Kept raw for reference only:
// the stitch uses the extended MEI string (ReadInsvExtendedCalibrationString).
struct InsvMakerNotes {
    std::string serial_number;
    std::string model;
    std::string firmware;
    std::string parameters;
    std::vector<LensProfile> lens_profiles; // empty on files without field 145
    // Field 27 `window_crop_info` dst width: the sensor window the extended
    // MEI calibration's fx/fy are given in (5312 on the X5, 7680 on the X6;
    // docs/formats/insta360-x5.md §5.1). 0 when absent.
    double crop_dst_w = 0;
    // Field 19 `dimension`: the recording's picture size, a video stream's
    // of the clip's own file (2880x2880 a lens, 3840x1920 for both side by
    // side on the X3). A proxy carries its clip's here, not its own
    // (InsvHoldsBothLenses). 0 when absent.
    int picture_w = 0;
    int picture_h = 0;
    // Field 54 `offset_v3`: the 40-token MEI calibration
    // (ParseCalibrationV3String), what models without the 56-token string
    // carry (the ONE X2, docs/formats/insta360-one-x2.md §7). Empty when
    // absent.
    std::string offset_v3;
    // Field 68 (`offset_states`): the camera's lens-guard setting -- on the
    // X5 0 with bare lenses, 5 with a guard fitted (it recognises
    // Insta360's own guards; standard and premium both write 5,
    // docs/formats/insta360-x5.md §5.4); what each value means is the
    // model's (InsvModel::guardSettings). -1 when absent (the ONE X2 and
    // the A1 don't write it).
    int64_t lens_guard_setting = -1;
    // Field 104 (`guard_detected_type`): what the camera's guard detection
    // found (telemetry-parser's names: 1 A, 2 S, 3 Off, 4 AS); the X4
    // writes it only when it detects the guard itself
    // (InsvModel::guardDetections). -1 when absent.
    int64_t guard_detected = -1;
    // Field 80 (`pano_record_multi_track_order`): which lens each video
    // track holds against the calibration string's blocks, by
    // telemetry-parser's names 1 `TRACK0_STREAM10` (the blocks the other way
    // round from the tracks: the X5, X4, X4 Air) and 2 `TRACK0_STREAM00` (in
    // order: the A1); PlaceInsvCalibrationBlocks reads it. 0 when absent
    // (photos, the ONE X2, the ONE R).
    int64_t multi_track_order = 0;
    // Field 7 `creation_time`: when recording started, by the camera's clock
    // (local time, no zone), as the decimal number YYYYMMDDhhmmss
    // (20250904193105; docs/formats/insta360-x5.md §5.1). 0 when absent (the
    // ONE X2 doesn't write it).
    uint64_t creation_time = 0;
    // Field 24: the device-clock time of the first recorded frame, raw
    // ticks (InsvTelemetry::first_frame_timestamp has it in µs). A clip's
    // proxy carries the same value, which ties the two together however
    // they're named. 0 when absent.
    uint64_t first_frame_timestamp = 0;
    // Field 26 `file_group_info`: which files belong together. A recording
    // longer than the camera's file limit continues in further files
    // (docs/formats/insta360-x5.md §1); each of them, and each one's proxy,
    // has a non-zero `file_group_index` (rising: 2 on the second video file,
    // 1 and 3 on the proxies) and the recording's first file's card path
    // (`/DCIM/Camera01/VID_….insv`) as `file_group_identify`, which the first
    // file names too. 0 / empty when absent. A series of photos is a group
    // too (`file_group_type` kInsvGroupIntervalPhotos): every photo names the
    // series' first (`./DCIM/Camera01/IMG_….insp`,
    // docs/formats/insta360-x5.md §3.6).
    uint64_t file_group_index = 0;
    std::string file_group_identify;
    // Field 26.1, what kind of group: telemetry-parser's `SubMediaType`.
    uint64_t file_group_type = 0;
};

// Whether a file's one video stream, `width` x `height`, is a recording with
// both lenses side by side (the X3 at 4K and 3K, docs/formats/insta360-x3.md)
// rather than a proxy, which looks the same: the recording's stream is the
// size its metadata states (field 19), a proxy's smaller than that.
bool InsvHoldsBothLenses(const InsvMakerNotes &notes, int width, int height);

// Whether it is such a recording with the top and bottom of both lens
// pictures cut off: wider than two squares side by side, as in the X3's
// Bullet Time (3840x960, the middle half of each lens's height). The sphere
// it holds has gaps above and below.
bool InsvHoldsCutLenses(const InsvMakerNotes &notes, int width, int height);

// file_group_type of an Interval series of photos (telemetry-parser's
// PhotoIntervalshooting; docs/formats/insta360-x5.md §3.6).
constexpr uint64_t kInsvGroupIntervalPhotos = 5;

// The profile named `name` in `notes`, or nullptr.
const LensProfile *FindLensProfile(const InsvMakerNotes &notes, const std::string &name);

// The trailer's 0x300 record holds one orbiscore::ImuSample (Imu.h) per IMU
// reading; its raw timestamp is ExifTool's "Time Code" * 1000, ~1000 apart at
// the X5's ~1 kHz, so ~microseconds on the same clock as
// ExposureSample::timestamp and the video-frame timestamps.

// One exposure sample from the trailer's 0x400 record — the rolling-shutter
// exposure time in effect at `timestamp` (needed to model motion blur / CMOS
// readout skew when de-rotating with the gyro).
struct ExposureSample {
    uint64_t timestamp = 0;   // same clock as ImuSample::timestamp
    double exposure_time = 0; // seconds
};

// One sample of the flight controller's attitude from the trailer's 0x2500
// record (the Antigravity A1, docs/formats/antigravity-a1.md): 36 bytes, u64
// timestamp, the unit quaternion as x, y, z, w floats, then the velocity as
// three floats. ~50 Hz, a few ms behind the gyro.
struct AttitudeSample {
    uint64_t timestamp = 0; // same clock as ImuSample::timestamp
    // Body -> world, {w, x, y, z}: body x forward, y right, z down (the
    // airframe's, not the IMU's); world north, east, down.
    double q[4] = {1, 0, 0, 0};
    double velocity_ned[3] = {0, 0, 0}; // m/s north, east, down
};

// One entry of a timelapse's orientation record 0x1800 (the X5,
// docs/formats/insta360-x5.md §3.5): 40 bytes, the time as an f64 in seconds
// on the device clock, then the unit quaternion {w, x, y, z} as f64s. It
// turns a world vector (z up, x and y wherever the camera started) into the
// camera's axes; 11 entries a frame, evenly across its readout, the sixth at
// its centre row's mid-exposure.
struct TimelapseQuat {
    uint64_t timestamp = 0; // the record's seconds as µs, the clock of ImuSample
    double q[4] = {1, 0, 0, 0};
};

// Timed telemetry recovered from the trailer. `imu` comes from record 0x300,
// `exposure` from record 0x400, `attitude` from record 0x2500,
// `timelapse_quats` from record 0x1800. Each list can be empty if the file
// doesn't carry that record (older firmware, .insp stills, a remuxed chunk
// that only had the calibration trailer spliced on, every camera but a
// drone's, every clip but a timelapse).
struct InsvTelemetry {
    std::vector<ImuSample> imu;
    std::vector<ExposureSample> exposure;
    std::vector<AttitudeSample> attitude;
    std::vector<TimelapseQuat> timelapse_quats; // in the file's order
    // Field 69 of record 0x101: four floats, a unit quaternion {w, x, y, z}
    // whose rotation turns the attitude's body axes into the IMU's (on the
    // A1 an exact axis permutation; the camera's tilt in the airframe isn't
    // in it, InsvModel::attitudeTiltDeg). has_imu_mount false when absent.
    bool has_imu_mount = false;
    double imu_mount[4] = {1, 0, 0, 0};

    // Timing/IMU fields from the 0x101 metadata protobuf (docs/formats/insta360-x5.md
    // §5.1); 0 when the file doesn't carry them.
    // Field 24: device-clock timestamp of the first *recorded* video frame. The
    // IMU and the 0x400 exposure record start before recording (sensor
    // pre-roll), so this -- not exposure[0] -- is video t = 0 (§7.1).
    uint64_t first_frame_timestamp = 0;
    // Field 28: IMU latency, ms. Gyroflow's convention: an IMU sample's video
    // time is (ts - first_frame_timestamp)/1e6 - gyro_timestamp_ms/1e3.
    double gyro_timestamp_ms = 0;
    // Field 25: sensor rolling-shutter readout time, ms (varies per mode).
    double rolling_shutter_ms = 0;
    // Field 22: the colour profile the clip was filmed in -- "standard", or
    // "I_Log" for Insta360's log profile (§3.3; the stream itself is tagged
    // the same either way); the ONE R writes "linear", "log" or "vivid".
    // Empty when absent.
    std::string gamma_mode;
    // Record 128 (TimeMap), written by Insta360 software on trimmed exports:
    // the original recording time (ms) of this file's video at t = 0. Field
    // 24 still names the *original* first frame, so a trimmed file's video
    // starts this much later on the device clock (2002 ms on the sample
    // "-trim" clip). 0 when absent. Only pure trims are modelled -- a
    // re-timed (speed-ramped) or several-cut map is reduced to its median
    // offset (InsvTimeMap::plainTrim).
    double time_map_offset_ms = 0;
    // When the camera's clock doesn't run with the video (CaptureScale).
    // Fields 195 / 196: the rate the sensor captured at and the rate the
    // file stores, frames per second; they differ in slow motion (the A1's
    // 4K Slow Motion: 100 and 29.97). 0 when absent.
    double capture_fps = 0;
    double stored_fps = 0;
    // Fields 30 / 59: a timelapse's interval between frames, ms (field 59
    // says field 30 is in ms; docs/formats/insta360-x5.md §3.5). 0 when the
    // clip isn't a timelapse.
    double timelapse_interval_ms = 0;
    // Record 0x600: a timelapse's device-clock time of each frame, µs, an
    // interval apart (the X5 writes one more than it has frames). Empty on
    // other clips.
    std::vector<uint64_t> frame_timestamps;
    // Record 0x700 (GPS, docs/formats/insta360-x5.md §8), written only when a GPS
    // source was connected: counted here for the Media information panel,
    // decoded into positions by ReadInsvGps. All 0 when the file has no GPS
    // record.
    std::size_t gps_records = 0; // 10 per second of video
    std::size_t gps_fixes = 0;   // records with an acquired ('A') position
    double gps_rate_hz = 0;      // how often the position updates (1 Hz on the X5)
    double gps_track_s = 0;      // seconds of track, gaps left out
};

// Parses the proprietary trailer Insta360 appends after the MP4 `moov` box in
// .insv/.insp files, to recover lens calibration without a live camera
// connection. This file-based extraction is what feeds the native stitch
// pipeline (ReadInsvExtendedCalibrationString ->
// orbiscore::ParseExtendedCalibrationString -> orbiscore::FisheyeStitcher).
//
// The trailer format (magic-anchored footer, backward-walked TLV records, and
// — on newer cameras including the X5 — a record-locator directory table in
// record 0x0) was reverse-engineered and is documented by the open-source
// ExifTool project (Image::ExifTool::QuickTimeStream::ProcessInsta360; the
// "Parameters" field specifically at
// https://exiftool.org/forum/index.php?msg=78942). This is an independent
// reimplementation of just the record types we need — 0x101 (maker notes),
// 0x300 (IMU), 0x400 (exposure), 0x700 (GPS) — from that documentation, not
// a port of ExifTool's code. The various unknown records are skipped.
//
// Returns std::nullopt if the file has no recognizable trailer (magic number
// mismatch) or the maker-notes record isn't found.
std::optional<InsvMakerNotes> ReadInsvMakerNotes(const std::string &file_path);

// Recovers the *extended* fisheye calibration string (the Mei/MEI model Insta360
// Studio stitches with -- see orbiscore::LensCalibExt). Unlike the short "p2_" string
// in ReadInsvMakerNotes()->parameters, this one isn't in the 0x101 maker-notes
// record; it sits as plaintext ("2_<count>_<27 values/lens>_...") in a
// length-delimited protobuf field elsewhere in the trailer, past where the
// record walker dead-ends on the X5. This scans the raw trailer bytes for the
// richest such run (>= 55 numeric tokens). Returns std::nullopt if the file has
// no trailer or no extended string is present (older firmware / spliced
// calibration-only trailers) -- callers fall back to the short "p2_" form.
// Hand the result to orbiscore::ParseExtendedCalibrationString.
std::optional<std::string> ReadInsvExtendedCalibrationString(const std::string &file_path);

// The camera's own preview picture from the trailer's 0x200 record, in
// either of two layouts: the X5's (docs/formats/insta360-x5.md §4.3), an
// already stitched equirectangular frame, 1280x640, BT.601 limited range;
// the Antigravity A1's (docs/formats/antigravity-a1.md, *Trailer*), a flat
// view ahead of the drone, 256x192 in a clip and 768x768 in its proxy, full
// range. Both NV12 (a full-size Y plane, then interleaved U/V at half size).
// Cheap to read -- only that record is loaded, not the video or the IMU.
// Returns std::nullopt when the file has no trailer, no such record, or one
// in another layout (other models store a JPEG or H.264 frame there).
struct InsvThumbnail {
    int width = 0;
    int height = 0;
    bool flat = false; // a view, not the whole sphere as an equirect
    YcbcrCoding coding{YcbcrMatrix::Bt601, false};
    std::vector<uint8_t> nv12; // width * height * 3 / 2 bytes
};
std::optional<InsvThumbnail> ReadInsvThumbnail(const std::string &file_path);

// Every record of the trailer in the order the walk finds them (from the
// file's end; the locator table included), with the footer's trailer size
// and version:
// what a clip report lists. Reads no payload but the locator table's.
// nullopt when the file has no Insta360 trailer.
struct InsvRecordInfo {
    uint16_t id = 0;    // as ReadInsvRecord takes it: type << 8 | format
    uint32_t size = 0;  // payload bytes
    int64_t offset = 0; // of the payload, from the file's start
};
struct InsvTrailerInfo {
    uint32_t trailer_size = 0;
    uint32_t version = 0;
    std::vector<InsvRecordInfo> records;
};
std::optional<InsvTrailerInfo> ListInsvRecords(const std::string &file_path);

// The payload of the trailer's record `id` (e.g. 0x500, the ONE X2's lens-1
// first frame, docs/formats/insta360-one-x2.md §4), only that record read;
// std::nullopt when the file has no trailer or no such record.
std::optional<std::vector<uint8_t>> ReadInsvRecord(const std::string &file_path, uint16_t id);

// Record 128 (TimeMap), written by Insta360 software into a file it
// re-wrote: each frame's time in the original recording.
struct InsvTimeMap {
    // How far into the original (ms of video) the video is: the frames'
    // median (InsvTelemetry::time_map_offset_ms).
    double offsetMs = 0;
    // The stretches of the original it is made of: 1 for a plain trim.
    uint32_t cuts = 0;
    // How far the frames' offsets differ, ms: 0 for a plain trim, more for
    // a copy with stretches cut out or its speed changed.
    double offsetSpreadMs = 0;
    // The app models a plain trim only (one offset for the whole file):
    // stabilization, marks and GPS are off where the offset isn't that.
    bool plainTrim() const { return cuts <= 1 && offsetSpreadMs < 1.0; }
};
// The file's time map, only that record read; nothing for a file as the
// camera wrote it.
std::optional<InsvTimeMap> ReadInsvTimeMap(const std::string &file_path);

// Parses the trailer's timed-telemetry records (0x300 IMU, 0x400 exposure,
// 0x2500 attitude, 0x600 frame times, 0x1800 timelapse orientation; 0x700
// GPS is only counted here; ReadInsvGps decodes it). Returns std::nullopt
// only if the file has no recognizable trailer at all; a trailer that is
// present but carries none of them yields an InsvTelemetry with empty lists.
//
// `max_imu_samples` caps how many IMU samples are read (0 = all). A multi-hour
// clip's 0x300 record is tens to a couple hundred MB of doubles; the cap is an
// escape hatch for callers that only need a coarse orientation track. Exposure
// records are always read in full (one per frame — small).
//
// `tick_us` is the model's telemetry clock tick in microseconds
// (InsvModel::telemetryTickUs): the IMU, exposure, attitude, frame and
// field-24 timestamps are handed out in microseconds, the unit ImuSample
// promises (record 0x1800 gives seconds, so it needs no tick).
std::optional<InsvTelemetry> ReadInsvTelemetry(const std::string &file_path,
                                               std::size_t max_imu_samples = 0,
                                               double tick_us = 1.0);

// The telemetry clock tick of the file, in microseconds, told from its
// exposure record (0x400), which has an entry a frame: the median step
// between entries is the frame period of a video at `fps` in the clock's
// own unit. 1 when the step is the period in microseconds, 1000 when it is
// the period in milliseconds, each within 5 %. 0 when it is neither (slow
// motion and timelapse, whose entries don't follow the stored rate), or
// the file has fewer than two entries. For a model whose tick changes with
// its firmware (InsvModel::telemetryTickUs 0): the ONE R's stamps are
// milliseconds on firmware 1.x and microseconds from 2.0
// (docs/formats/insta360-one-r.md).
double ReadInsvTelemetryTickUs(const std::string &file_path, double fps);

// Seconds of the camera's clock per second of the clip's video: 1 for a
// normal clip; a timelapse's frame interval times the stored rate (60 for
// one frame every 2 s at 29.97), from its frame times where it has them,
// else from field 30; in slow motion the stored rate over the captured one
// (0.2997 for 100 fps stored at 29.97). `fps` is the video's rate, taken
// where the file has no field 196. The IMU, exposure, GPS and attitude
// records run on the camera's clock, so this turns video time into theirs
// (docs/formats/antigravity-a1.md, *Slow motion and timelapse*).
double CaptureScale(const InsvTelemetry &tele, double fps);

// The log profile a field 22 value is, by Insta360's name ("I-Log" for
// "I_Log", "LOG" for the ONE R's "log"); "" when it isn't one.
std::string InsvLogProfile(const std::string &gamma_mode);

// One GPS fix from the trailer's 0x700 record (docs/formats/insta360-x5.md §8).
struct InsvGpsFix {
    int64_t unix_ms = 0;    // when the fix was taken, Unix time (UTC)
    double latitude = 0;    // degrees, north positive
    double longitude = 0;   // degrees, east positive
    double speed_mps = 0;   // over ground
    double heading_deg = 0; // course over ground, clockwise from north; -1 standing still
    double altitude_m = 0;
};

// The GPS track from the trailer, with what lines it up with the video.
struct InsvGps {
    // Acquired ('A') fixes, one per position update, in time order. The X5
    // writes a record every 100 ms but the fix behind it only changes once a
    // second, and keeps repeating the last fix when the signal is lost: each
    // fix is kept once, from the first record that carries it.
    std::vector<InsvGpsFix> fixes;
    // Unix ms of the first recorded video frame: field 98.3, on the camera's
    // clock. Where the file has no field 98 but a flight controller's
    // velocity (record 0x2500, the Antigravity A1), from matching the fixes'
    // speeds against it (AlignGpsBySpeed, Gps.h); `aligned_by_speed` says so.
    // 0 when neither gives it (Insta360's own trimmed exports, a hover).
    // Unix time, so a fix's video time is (unix_ms - first_frame_unix_ms)
    // divided by the clip's CaptureScale.
    int64_t first_frame_unix_ms = 0;
    bool aligned_by_speed = false;
    // A timelapse's frames by their own times (record 0x600): seconds of the
    // camera's clock since the first, one per frame (the X5 writes one more).
    // They needn't be evenly spaced, so where they're given a fix's video
    // time is read off them rather than divided by the CaptureScale. Empty
    // on other clips.
    std::vector<double> frame_sec;
};

// Decodes the 0x700 payload `payload` into fixes (as InsvGps::fixes).
std::vector<InsvGpsFix> ParseInsvGps(const std::vector<uint8_t> &payload);

// The clip's GPS track; only records 0x101, 0x700, 0x600 and, to line it
// up without field 98, 0x2500 and 0x8000 are read. `tick_us` as for
// ReadInsvTelemetry; `capture_scale` the clip's CaptureScale (the match by
// speed is made on the camera's clock, a trimmed file's offset is video
// time).
// nullopt when the file has no trailer; empty fixes when it has no GPS
// record.
std::optional<InsvGps> ReadInsvGps(const std::string &file_path, double tick_us = 1.0,
                                   double capture_scale = 1.0);

// One list of the trailer's 0xa00 record, the camera's `anchors`
// (docs/formats/insta360-x5.md §4.3): its type and its device-clock
// timestamps, raw ticks as the file has them. Type 1 holds the highlight
// marks set while recording; what the other types (2, 3, 4, 16, 17, 18 on
// the X5) hold isn't known.
struct InsvAnchorList {
    uint8_t type = 0;
    std::vector<uint64_t> timestamps;
};
constexpr uint8_t kAnchorHighlights = 1;

// Decodes the 0xa00 payload: back-to-back {u8 type, u32 count, count x u64}
// lists. Stops at the first list that runs past the end, keeping those
// before it.
std::vector<InsvAnchorList> ParseInsvAnchors(const std::vector<uint8_t> &payload);

// The clip's highlight marks, with what lines them up with the video; only
// records 0x101, 0xa00, 0x600 and 0x8000 are read.
struct InsvHighlights {
    // Seconds of the camera's clock from the first recorded frame (field
    // 24) to each mark, in time order; `tick_us` as for ReadInsvTelemetry.
    std::vector<double> since_first_frame_sec;
    // As InsvTelemetry's: a trimmed file's video starts this much later.
    double time_map_offset_ms = 0;
    // As InsvGps::frame_sec: a timelapse's frames by their own times.
    std::vector<double> frame_sec;
};
// nullopt when the file has no trailer; no marks when it has no 0xa00
// record, no type-1 list or no field 24 to time them by.
std::optional<InsvHighlights> ReadInsvHighlights(const std::string &file_path,
                                                 double tick_us = 1.0);

// Returns the raw bytes of the trailer itself -- everything from the end of
// the file's `moov` box to EOF (confirmed empirically: in a real X5 file
// this is exactly the proprietary `inst` box, contiguous through EOF; this
// function doesn't check the box's name, just that it's whatever comes after
// `moov`, since that's a more robust definition to rely on than the exact
// vendor box name if that ever changes). A file with no `moov` (a 360
// photo: a JPEG, then the trailer) gives the trailer as long as its footer
// says. Returns an empty vector if nothing follows `moov`, or a file
// without one has no trailer.
//
// The trailer's own internal framing is anchored purely relative to EOF (see
// ReadInsvMakerNotes's implementation), so splicing these bytes onto the end of
// ANY file makes that file's calibration parseable exactly as if it were the
// original. ReadInsvExtendedCalibrationString scans it for the extended
// calibration string.
std::vector<uint8_t> ExtractRawTrailer(const std::string &file_path);

// The file's own name as the camera gave it, from the card path it writes
// into the MP4 header (`moov` / `udta` / `free`, `C:\DCIM\…\VID_….insv`;
// the X5, its `.lrv` and the Antigravity A1 write it, the ONE X2 doesn't;
// docs/formats/insta360-x5.md §1, docs/formats/antigravity-a1.md). Just the
// name, without the folders. It survives the file being renamed, so it gives
// a renamed clip its recording time and its proxy back. std::nullopt when
// the file holds none.
std::optional<std::string> ReadInsvHeldName(const std::string &file_path);

} // namespace orbiscore
