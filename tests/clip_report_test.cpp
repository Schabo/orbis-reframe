// camera::MakeClipReport on files written here: an X5 recording split over
// two files (stand-in video, a trailer built record by record with a serial,
// a start fix and GPS records), a later part coded unlike the first, a video
// no camera reader knows and a file that isn't a video. Checks each
// section's facts, that the report names no folder and holds neither the
// serial nor a position, and the parts a camera's metadata decides against
// a golden file (tests/clip_report_golden.json; ORBIS_UPDATE_GOLDEN=1
// rewrites it). Exit code is the failure count.
#include "ClipReport.h"
#include "ReportUtil.h"
#ifdef ORBIS_REPORT_EXTRAS
#include "ClipReportMeasure.h"
#endif

#include "support/TestMedia.h"
#include "support/TestTrailer.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

using testtrailer::Bytes;
using ojson = nlohmann::ordered_json;

constexpr int kFps = 25;
const std::string kSerial = "IAHEA2512345678";
// A start fix and GPS records: neither may reach the report.
constexpr double kLat = 59.3293235, kLon = 18.0685808;

// An X5 part's trailer: the metadata (serial, model, firmware, the start
// fix as field 11's packed doubles, field 24 the first frame, field 26 the
// file group), an IMU from `imuFrom` to `imuTo`, an exposure record per
// frame from before the first frame on past `frames`, GPS records and a
// record nobody has named.
std::vector<uint8_t> partTrailer(uint64_t firstFrame, uint64_t index, uint64_t imuFrom,
                                 uint64_t imuTo, int frames)
{
    Bytes meta;
    meta.pbString(1, kSerial).pbString(2, "Insta360 X5").pbString(3, "v1.5.6_build1");
    meta.pbVarint(7, 20250927144221);
    meta.pbBytes(11, Bytes().f64(kLat).f64(kLon).f64(31.5).b);
    meta.pbVarint(24, firstFrame);
    Bytes group;
    group.pbVarint(1, 20).pbVarint(2, index).pbString(
        3, "/DCIM/Camera01/VID_20250927_144221_00_019.insv");
    group.pbVarint(4, 0);
    meta.pbBytes(26, group.b);
    meta.pbDouble(48, 0.6).pbDouble(49, 56.8); // the default view: settings, not a position
    Bytes imu;
    for (uint64_t t = imuFrom; t < imuTo; t += 1000) {
        imu.u64(t);
        for (double v : {0.0, 1.0, 0.0, 0.1, 0.0, 0.0})
            imu.f64(v);
    }
    Bytes exposure;
    const uint64_t frameUs = 1000000 / kFps;
    for (int i = -3; i < frames + 10; ++i)
        exposure.u64(firstFrame + static_cast<uint64_t>(i) * frameUs).f64(1.0 / 1000);
    Bytes gps;
    for (int i = 0; i < 20; ++i)
        gps.raw(testtrailer::gpsRecord(1758976941000ull + uint64_t(i) * 100, 'A', kLat, 'N', kLon,
                                       'E', 3.0, 90.0, 31.5));
    return testtrailer::insvTrailer({{0x101, meta.b},
                                     {0x300, imu.b},
                                     {0x400, exposure.b},
                                     {0x700, gps.b},
                                     {0x1d00, std::vector<uint8_t>(18, 0x5a)}},
                                    true);
}

bool writePart(const std::string &path, int frames, bool h264 = false)
{
    testmedia::VideoSpec spec;
    spec.width = spec.height = 64;
    spec.fps = kFps;
    spec.frames = frames;
    spec.streams = 2;
    spec.h264 = h264;
    if (!testmedia::writeVideo(path + ".mp4", spec))
        return false;
    std::filesystem::rename(path + ".mp4", path);
    return true;
}

void appendTo(const std::string &path, const std::vector<uint8_t> &bytes)
{
    std::ofstream f(path, std::ios::binary | std::ios::app);
    f.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

// Every number in the report, and every number written in its text, that
// is within 0.001 of the fix: a position that got through.
bool holdsPosition(const ojson &j)
{
    const auto near = [](double v) {
        return std::fabs(v - kLat) < 1e-3 || std::fabs(v - kLon) < 1e-3;
    };
    if (j.is_number_float())
        return near(j.get<double>());
    if (j.is_string()) {
        static const std::regex number(R"(-?\d+\.\d+)");
        const std::string s = j.get<std::string>();
        for (auto it = std::sregex_iterator(s.begin(), s.end(), number);
             it != std::sregex_iterator(); ++it)
            if (near(std::stod(it->str())))
                return true;
        return false;
    }
    if (j.is_array() || j.is_object())
        for (const auto &x : j)
            if (holdsPosition(x))
                return true;
    return false;
}

// The serial as text or as the hex of its bytes, or a folder of `dir`.
bool holdsPrivate(const std::string &text, const std::string &dir)
{
    const std::string hex = camera::report::Hex(reinterpret_cast<const uint8_t *>(kSerial.data()),
                                                kSerial.size(), kSerial.size());
    return text.find(kSerial) != std::string::npos || text.find(hex) != std::string::npos ||
           text.find(dir) != std::string::npos ||
           text.find("orbis_clip_report") != std::string::npos;
}

const ojson *field(const ojson &fields, int number)
{
    for (const auto &f : fields)
        if (f.value("field", 0) == number)
            return &f;
    return nullptr;
}

// The sections the camera's metadata decides, which no FFmpeg version
// changes: compared with the golden file.
void compareGolden(const ojson &report)
{
    ojson stable = {{"maker_metadata", report["maker_metadata"]},
                    {"reading", report["reading"]},
                    {"split_take", report["split_take"]}};
    // The joins' and records' layout is the trailer's; the IMU's own
    // statistics are covered above.
    const std::string text = stable.dump(2) + "\n";
    const std::string golden = std::string(ORBIS_SOURCE_DIR) + "/tests/clip_report_golden.json";
    if (const char *u = std::getenv("ORBIS_UPDATE_GOLDEN"); u && *u == '1') {
        std::ofstream(golden) << text;
        std::printf("  golden file rewritten\n");
        return;
    }
    std::ifstream f(golden);
    std::stringstream want;
    want << f.rdbuf();
    CHECK(want.str() == text);
    if (want.str() != text) {
        const std::string got =
            std::filesystem::temp_directory_path() / "clip_report_golden.got.json";
        std::ofstream(got) << text;
        std::printf("  differs from the golden file; this run's in %s\n", got.c_str());
    }
}

void testSplitTake(const std::filesystem::path &dir)
{
    std::printf("an X5 take in two files: sections, joins, privacy, golden\n");
    const std::string p1 = (dir / "VID_20250927_144221_00_019.insv").string();
    const std::string p2 = (dir / "VID_20250927_144221_00_020.insv").string();
    constexpr uint64_t kFirst1 = 10000000, kFirst2 = kFirst1 + 2000000;
    CHECK(writePart(p1, 50));
    appendTo(p1, partTrailer(kFirst1, 0, kFirst1 - 500000, kFirst1 + 2500000, 50));
    CHECK(writePart(p2, 30));
    appendTo(p2, partTrailer(kFirst2, 2, kFirst2 - 1000000, kFirst2 + 1500000, 30));

    const camera::ClipReport r = camera::MakeClipReport({p1}, {"orbis-reframe test"});
    const ojson &j = r.json;
    const std::string text = r.text();
    CHECK(j["format"] == camera::kClipReportFormat && j["privacy"].size() == 3);
    CHECK(j["app"]["diagnostics"][0] == "orbis-reframe test");

    // The take's files, by name alone.
    CHECK(j["files"].size() == 2 && j["files"][0]["name"] == "VID_20250927_144221_00_019.insv" &&
          j["files"][1]["role"] == "part 2");
    CHECK(j["container"].size() == 2 && j["container"][0]["streams"].size() == 2);
    // The trailer sits after the boxes in an MP4 written here.
    CHECK(j["container"][0].contains("after_the_boxes") &&
          !j["container"][0]["after_the_boxes"].contains("first_bytes"));

    // The camera's metadata: the records, the serial hashed, the fix masked.
    const ojson &m = j["maker_metadata"];
    CHECK(m["family"] == "Insta360");
    const ojson &f0 = m["metadata"]["files"][0];
    bool gpsRecord = false, unnamed = false;
    for (const auto &rec : f0["records"]) {
        if (rec["id"] == "0x0700")
            gpsRecord = !rec.contains("first_bytes");
        {
            std::string want;
            for (int i = 0; i < 18; ++i)
                want += "5a";
            unnamed = unnamed || (rec["id"] == "0x1d00" && rec["first_bytes"] == want);
        }
    }
    CHECK(gpsRecord && unnamed);
    const ojson *serial = field(f0["metadata"], 1);
    CHECK(serial && (*serial)["serial"]["length"] == kSerial.size() &&
          (*serial)["serial"]["sha256"] == camera::report::Sha256Hex(kSerial).substr(0, 16));
    const ojson *fix = field(f0["metadata"], 11);
    CHECK(fix && fix->contains("masked"));
    const ojson *view = field(f0["metadata"], 49);
    CHECK(view && (*view)["double"] == 56.8);
    CHECK(f0["telemetry"]["exposure"]["records"] == 63);

    // What the reader made of it, and the split.
    CHECK(j["reading"]["reader"] == "Insta360" && j["reading"]["result"] == "read");
    CHECK(j["reading"]["clip"]["parts"].size() == 2);
    CHECK(j["telemetry"]["imu"]["samples"].get<int>() > 0);
    const ojson &split = j["split_take"]["parts"];
    CHECK(split.size() == 2 && split[1]["lenses"][0]["coded_unlike_the_first_part"].empty());
    const ojson &join = m["metadata"]["joins"][0];
    CHECK(join["exposures_between_first_frames"] == 50 && join["frames_in_earlier_part"] == 50);
    CHECK(join["imu_overlap_samples"]["same_time_same_reading"].get<int>() > 0);

    // Nothing private.
    CHECK(!holdsPrivate(text, dir.string()));
    CHECK(!holdsPosition(j));
    compareGolden(j);

#ifdef ORBIS_REPORT_EXTRAS
    // What the owner can add: pictures of both lenses at three times (this
    // stand-in has no preview of its own), JPEGs named in the report; and
    // the measurements, each with a result or why it has none.
    {
        camera::ClipReport more = camera::MakeClipReport({p1}, {});
        CHECK(more.clipPath == p1);
        reportx::AddPictures(more);
        int lensPictures = 0;
        for (const auto &pic : more.pictures) {
            CHECK(pic.jpeg.size() > 100 && pic.jpeg[0] == 0xff && pic.jpeg[1] == 0xd8);
            lensPictures += pic.name.rfind("lenses-", 0) == 0;
        }
        CHECK(lensPictures == 3);
        CHECK(more.json["pictures"].size() == more.pictures.size());
        reportx::AddMeasurements(more);
        const ojson &ms = more.json["measurements"];
        CHECK(ms.contains("seam") && ms.contains("lens_colour") && ms.contains("sync") &&
              ms.contains("imu_axes"));
        CHECK(ms["seam"]["ok"] == true || !ms["seam"]["why"].get<std::string>().empty());
        CHECK(!holdsPrivate(more.text(), dir.string()));
        // A file no reader read gets neither.
        camera::ClipReport none = camera::MakeClipReport({(dir / "nothing.mp4").string()}, {});
        reportx::AddPictures(none);
        reportx::AddMeasurements(none);
        CHECK(none.pictures.empty() && !none.json.contains("measurements"));
    }
#endif

    // Asked about through part 2: the whole take, from its first file, as
    // the app opens it; a file of no take is listed as such.
    const std::string other = (dir / "stray.mp4").string();
    testmedia::VideoSpec spec;
    CHECK(testmedia::writeVideo(other, spec));
    const camera::ClipReport r2 = camera::MakeClipReport({p2, other}, {});
    CHECK(r2.json["files"][0]["name"] == "VID_20250927_144221_00_019.insv" &&
          r2.json["files"][1]["role"] == "part 2");
    CHECK(r2.json["files"].back()["role"] == "asked for, not of this take");
    std::filesystem::remove(other);
}

void testPartCodedUnlike(const std::filesystem::path &dir)
{
    std::printf("a later part coded unlike the first: the split section names it\n");
    const std::string p1 = (dir / "VID_20250927_150000_00_019.insv").string();
    const std::string p2 = (dir / "VID_20250927_150000_00_020.insv").string();
    constexpr uint64_t kFirst1 = 10000000, kFirst2 = kFirst1 + 2000000;
    if (!writePart(p2, 30, true)) {
        std::printf("  (no H.264 encoder: skipped)\n");
        return;
    }
    CHECK(writePart(p1, 50));
    appendTo(p1, partTrailer(kFirst1, 0, kFirst1 - 500000, kFirst1 + 2500000, 50));
    appendTo(p2, partTrailer(kFirst2, 2, kFirst2 - 1000000, kFirst2 + 1500000, 30));
    const camera::ClipReport r = camera::MakeClipReport({p1}, {});
    const ojson &parts = r.json["split_take"]["parts"];
    CHECK(parts.size() == 2);
    if (parts.size() == 2) {
        const ojson &diffs = parts[1]["lenses"][0]["coded_unlike_the_first_part"];
        CHECK(diffs.size() >= 2 && diffs[0]["field"] == "codec" &&
              diffs[0]["first_part"] == "mpeg4" && diffs[0]["this_part"] == "h264");
    }
}

void testUnknownFiles(const std::filesystem::path &dir)
{
    std::printf("a video no reader knows, and a file that isn't one\n");
    const std::string video = (dir / "phone.mp4").string();
    testmedia::VideoSpec spec;
    CHECK(testmedia::writeVideo(video, spec));
    appendTo(video, std::vector<uint8_t>(100, 0x42)); // something after the boxes
    const camera::ClipReport r = camera::MakeClipReport({video}, {});
    const ojson &j = r.json;
    CHECK(j["reading"]["result"] == "no reader knows the file" && j["reading"]["reader"].is_null());
    CHECK(j["maker_metadata"]["family"].is_null());
    std::string b42;
    for (int i = 0; i < 64; ++i)
        b42 += "42";
    const ojson &after = j["container"][0]["after_the_boxes"];
    CHECK(after["size"] == 100 && after["first_bytes"] == b42 && after["last_bytes"] == b42);
    CHECK(!j.contains("telemetry") && !j.contains("split_take"));
    CHECK(!holdsPrivate(r.text(), dir.string()));

    const std::string notes = (dir / "notes.txt").string();
    std::ofstream(notes) << "not a video\n";
    const camera::ClipReport t = camera::MakeClipReport({notes}, {});
    CHECK(t.json["reading"]["result"] == "unreadable");
    CHECK(t.json["container"][0]["boxes"] == "not an MP4 (ISO-BMFF) file");
}

void testFolders()
{
    std::printf("folders out of text, with spaces and without\n");
    using camera::report::WithoutFolders;
    CHECK(WithoutFolders("[camera] /home/a/My Clips/VID_1.insv: no field 27",
                         {"/home/a/My Clips"}) == "[camera] VID_1.insv: no field 27");
    CHECK(WithoutFolders("can't read /media/card/DCIM/x.mp4 (gone)") == "can't read x.mp4 (gone)");
    CHECK(WithoutFolders("ratio 3/4 stays") == "ratio 3/4 stays");
}

} // namespace

int main()
{
    const auto dir = std::filesystem::temp_directory_path() / "orbis_clip_report_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    testFolders();
    testSplitTake(dir);
    std::filesystem::create_directories(dir / "unlike");
    testPartCodedUnlike(dir / "unlike");
    testUnknownFiles(dir);
    if (!g_failures)
        std::filesystem::remove_all(dir);
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures;
}
