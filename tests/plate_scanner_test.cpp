// src/privacy/PlateScanner: a detector that fails -- an ncnn error on a head,
// at warm-up or on a scanned frame -- fails the init or the scan instead of
// reading as a frame without plates. A blank picture is the control: it has
// no plates and no error. A model whose file is empty counts as missing, so
// the scan shows as unavailable instead of failing at its start.

#include "PlateScanner.h"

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

} // namespace

int main()
{
    testControl();
    testWarmUpFault();
    testScanFault();
    testFollowFault();
    testMissingHead();
    testEmptyModel();
    if (g_failures == 0)
        std::printf("plate_scanner_test: all checks passed\n");
    else
        std::printf("plate_scanner_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
