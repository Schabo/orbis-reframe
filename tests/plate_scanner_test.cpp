// src/privacy/PlateScanner: a detector that fails -- an ncnn error on a head,
// at warm-up or on a scanned frame -- fails the init or the scan instead of
// reading as a frame without plates. A blank picture is the control: it has
// no plates and no error. A model whose file is empty counts as missing, so
// the scan shows as unavailable instead of failing at its start. And a plate
// that leaves the detector's tiles downwards stays covered whole.

#include "PlateScanner.h"
#include "PlateTracking.h"

#include <orbis-core/opencv/Geometry.h>

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

bool contains(const std::string &s, const std::string &part)
{
    return s.find(part) != std::string::npos;
}

// `count` grey frames, 1000/30 ms apart, level.
class BlankFrames : public privacy::FrameSource {
public:
    explicit BlankFrames(int count)
        : m_count(count)
    {
    }

    bool next(int64_t &tMs, float level[9], std::string &) override
    {
        if (m_frame >= m_count)
            return false;
        tMs = m_frame * 1000 / 30;
        ++m_frame;
        for (int i = 0; i < 9; ++i)
            level[i] = i % 4 == 0 ? 1.0f : 0.0f;
        return true;
    }
    bool render(int canvasW, int canvasH, const std::vector<privacy::ScanView> &,
                std::vector<uint8_t> &rgba, std::string &) override
    {
        rgba.assign(size_t(canvasW) * canvasH * 4, 114);
        return true;
    }

private:
    int m_count;
    int m_frame = 0;
};

// Small and on the CPU, so the test runs anywhere quickly.
privacy::ScanParams params()
{
    privacy::ScanParams p;
    p.modelParam = PLATE_MODEL_PARAM;
    p.gpu = false;
    p.tiles = 2;
    p.tilePx = 64;
    return p;
}

// The rear of a car, its plate in the middle, straight ahead and sinking by
// `kStep` deg a frame from `kFromLat`: across the bottom edge of params()'
// tiles, 30 deg down, and out below it.
class SinkingPlate : public privacy::FrameSource {
public:
    static constexpr int kFrames = 40;
    static constexpr double kFromLat = -26.0, kStep = 0.25;

    SinkingPlate()
        : m_car(480, 1120, CV_8UC4, cv::Scalar(70, 75, 85, 255))
    {
        cv::rectangle(m_car, cv::Rect(20, 60, 170, 130), cv::Scalar(170, 15, 20, 255), -1);
        cv::rectangle(m_car, cv::Rect(930, 60, 170, 130), cv::Scalar(170, 15, 20, 255), -1);
        cv::rectangle(m_car, cv::Rect(0, 400, 1120, 80), cv::Scalar(15, 15, 16, 255), -1);
        cv::rectangle(m_car, kPlate, cv::Scalar(235, 235, 235, 255), -1);
        cv::rectangle(m_car, kPlate, cv::Scalar(20, 20, 20, 255), 3);
        cv::putText(m_car, "ABC1234", cv::Point(kPlate.x + 12, kPlate.y + 97),
                    cv::FONT_HERSHEY_SIMPLEX, 1.75, cv::Scalar(15, 15, 20, 255), 8, cv::LINE_AA);
        cv::GaussianBlur(m_car, m_car, cv::Size(), 2);
    }

    // The car, or its plate.
    static privacy::plates::Quad quadAt(int frame, bool plate)
    {
        using privacy::plates::kDegToRad;
        privacy::plates::SphereBox b;
        b.lat = (kFromLat - kStep * frame) * kDegToRad;
        const double w = std::tan(9.0 * kDegToRad), h = w * 480 / 1120;
        b.w = 2 * std::atan(plate ? w * kPlate.width / 1120 : w);
        b.h = 2 * std::atan(plate ? h * kPlate.height / 480 : h);
        return privacy::plates::quadFromBox(b);
    }

    // What the detector finds: the part of the plate on the tile, while that
    // is at least a third of it.
    static std::vector<privacy::PlateScanner::TileBox> found(int frame,
                                                             const privacy::ScanParams &p)
    {
        const auto tile =
            privacy::plates::View::make(0, p.tilePitchDeg, p.tileFovDeg, p.tilePx, p.tilePx);
        std::vector<cv::Point2f> px;
        if (!privacy::plates::projectQuad(tile, quadAt(frame, true), px))
            return {};
        const cv::Rect2f whole = cv::boundingRect(px);
        const cv::Rect2f seen = whole & cv::Rect2f(0, 0, float(p.tilePx), float(p.tilePx));
        if (seen.height < whole.height / 3)
            return {};
        return {{1, seen.x, seen.y, seen.width, seen.height}}; // params(): tile 1 looks ahead
    }

    bool next(int64_t &tMs, float level[9], std::string &) override
    {
        if (++m_frame >= kFrames)
            return false;
        tMs = m_frame * 1000 / 30;
        for (int i = 0; i < 9; ++i)
            level[i] = i % 4 == 0 ? 1.0f : 0.0f;
        return true;
    }
    bool render(int canvasW, int canvasH, const std::vector<privacy::ScanView> &views,
                std::vector<uint8_t> &rgba, std::string &) override
    {
        rgba.assign(size_t(canvasW) * canvasH * 4, 114);
        cv::Mat canvas(canvasH, canvasW, CV_8UC4, rgba.data());
        const std::vector<cv::Point2f> corners{{0, 0}, {1120, 0}, {1120, 480}, {0, 480}};
        for (const privacy::ScanView &v : views) {
            const auto view = privacy::plates::View::make(v.lonDeg, v.latDeg, v.hfovDeg, v.w, v.h);
            cv::Mat out = canvas(cv::Rect(v.x, v.y, v.w, v.h));
            std::vector<cv::Point2f> px;
            if (privacy::plates::projectQuad(view, quadAt(m_frame, false), px))
                cv::warpPerspective(m_car, out, cv::getPerspectiveTransform(corners, px),
                                    out.size(), cv::INTER_AREA, cv::BORDER_TRANSPARENT);
        }
        return true;
    }

private:
    inline static const cv::Rect kPlate{430, 175, 260, 130};
    cv::Mat m_car;
    int m_frame = -1;
};

const char *kHeads[3] = {"out0", "out1", "out2"};

void testControl()
{
    privacy::PlateScanner s;
    std::string err;
    CHECK(s.init(params(), err));
    CHECK(err.empty());
    BlankFrames frames(4);
    CHECK(s.run(frames, nullptr, {}, err));
    CHECK(err.empty());
    const privacy::PlateScan scan = s.finish(30.0);
    CHECK(scan.spans.size() == 1 && scan.spans[0].fromMs == 0 && scan.spans[0].toMs == 100);
    CHECK(s.stats().detections == 0);
}

void testWarmUpFault()
{
    for (int k = 0; k < 3; ++k) {
        privacy::PlateScanner s;
        s.failHeadForTest(k, 0);
        std::string err;
        CHECK(!s.init(params(), err));
        CHECK(contains(err, kHeads[k]));
    }
}

void testScanFault()
{
    for (int k = 0; k < 3; ++k) {
        privacy::PlateScanner s;
        s.failHeadForTest(k, 2); // the warm-up and frame 0 work, frame 1 fails
        std::string err;
        CHECK(s.init(params(), err));
        BlankFrames frames(4);
        CHECK(!s.run(frames, nullptr, {}, err));
        CHECK(contains(err, kHeads[k]));
        CHECK(contains(err, " at 33 ms"));
        // Only the frame before the failure counts as scanned.
        const privacy::PlateScan scan = s.finish(30.0);
        CHECK(scan.spans.size() == 1 && scan.spans[0].fromMs == 0 && scan.spans[0].toMs == 0);
    }
}

void testFollowFault()
{
    privacy::PlateScanner s;
    s.failHeadForTest(1, 1); // the first followed frame
    std::string err;
    CHECK(s.init(params(), err));
    orbiscore::BlurQuad seed;
    const float corners[4][3] = {
        {-0.05f, 0.02f, -1}, {0.05f, 0.02f, -1}, {0.05f, -0.02f, -1}, {-0.05f, -0.02f, -1}};
    for (int c = 0; c < 4; ++c)
        for (int i = 0; i < 3; ++i)
            seed.corner[c][i] = corners[c][i];
    BlankFrames frames(3);
    privacy::FollowResult out;
    CHECK(!s.follow(frames, seed, privacy::FollowParams{}, nullptr, {}, out, err));
    CHECK(contains(err, "out1"));
}

// A real ncnn error, not the injected one: the model with its out2 head
// renamed, so extracting "out2" finds no such blob.
void testMissingHead()
{
    const std::filesystem::path dir = std::filesystem::current_path() / "plate_scanner_test.model";
    std::filesystem::create_directories(dir);
    std::ifstream in(PLATE_MODEL_PARAM);
    std::stringstream text;
    text << in.rdbuf();
    std::string param = text.str();
    const std::string from = " out2 ", to = " outX ";
    const size_t at = param.find(from);
    CHECK(at != std::string::npos);
    if (at == std::string::npos)
        return;
    param.replace(at, from.size(), to);
    const std::filesystem::path p = dir / "renamed.ncnn.param";
    std::ofstream(p) << param;
    std::string bin = PLATE_MODEL_PARAM;
    bin = bin.substr(0, bin.size() - 6) + ".bin";
    std::filesystem::copy_file(bin, dir / "renamed.ncnn.bin",
                               std::filesystem::copy_options::overwrite_existing);

    privacy::ScanParams sp = params();
    sp.modelParam = p.string();
    privacy::PlateScanner s;
    std::string err;
    CHECK(!s.init(sp, err));
    CHECK(contains(err, "out2"));
    std::filesystem::remove_all(dir);
}

void testEmptyModel()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::current_path() / "plate_scanner_test.empty";
    fs::create_directories(dir);
    const fs::path param = dir / "plates.ncnn.param", bin = dir / "plates.ncnn.bin";
    fs::copy_file(PLATE_MODEL_PARAM, param, fs::copy_options::overwrite_existing);
    std::string realBin = PLATE_MODEL_PARAM;
    realBin = realBin.substr(0, realBin.size() - 6) + ".bin";

    fs::copy_file(realBin, bin, fs::copy_options::overwrite_existing);
    CHECK(privacy::modelAvailable(param.string()));
    std::ofstream(bin, std::ios::binary | std::ios::trunc).flush();
    CHECK(!privacy::modelAvailable(param.string()));
    fs::remove(bin);
    CHECK(!privacy::modelAvailable(param.string()));
    fs::remove_all(dir);
}

// The detector sees only the upper part of a plate that crosses the edge, and
// then nothing: the regions still cover all of it. Followed from above the
// edge (from frame 0), and first seen when it is already cut (from the frame
// where a third of it is gone).
void testPlateCrossesTheEdge(int firstSeen)
{
    privacy::ScanParams sp = params();
    sp.tilePx = 320;
    privacy::PlateScanner s;
    std::string err;
    CHECK(s.init(sp, err));
    s.findForTest([&](int frame) {
        return frame < firstSeen ? std::vector<privacy::PlateScanner::TileBox>{}
                                 : SinkingPlate::found(frame, sp);
    });
    SinkingPlate frames;
    CHECK(s.run(frames, nullptr, {}, err));
    const privacy::PlateScan scan = s.finish(30.0);
    CHECK(scan.plates == 1);
    CHECK(scan.frames.size() == size_t(SinkingPlate::kFrames));
    int uncovered = 0;
    for (size_t f = size_t(firstSeen); f < scan.frames.size(); ++f) {
        const privacy::plates::Quad plate = SinkingPlate::quadAt(int(f), true);
        const auto &regions = scan.frames[f].regions;
        const bool whole = std::any_of(regions.begin(), regions.end(), [&](const auto &r) {
            return std::all_of(plate.begin(), plate.end(), [&](const cv::Vec3d &c) {
                const float dir[3] = {float(c[0]), float(c[1]), float(c[2])};
                return privacy::quadContains(r.quad, dir);
            });
        });
        uncovered += !whole;
    }
    if (uncovered)
        std::fprintf(stderr, "seen from frame %d: %d frames with the plate not covered\n",
                     firstSeen, uncovered);
    CHECK(uncovered == 0);
}

} // namespace

int main()
{
    testControl();
    testWarmUpFault();
    testScanFault();
    testFollowFault();
    testMissingHead();
    testEmptyModel();
    testPlateCrossesTheEdge(0);
    testPlateCrossesTheEdge(14);
    if (g_failures == 0)
        std::printf("plate_scanner_test: all checks passed\n");
    else
        std::printf("plate_scanner_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
