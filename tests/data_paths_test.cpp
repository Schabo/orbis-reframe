// The data paths (src/core/DataPaths): which model files count as usable.
// A broken install can leave a model's file present but empty, which the
// model loaders only reject later; the check has to say no up front, so the
// feature shows as unavailable with the reinstall note.

#include "DataPaths.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unistd.h>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

namespace fs = std::filesystem;

void testModelFileUsable(const fs::path &dir)
{
    using core::paths::modelFileUsable;

    const fs::path model = dir / "model.onnx";
    std::ofstream(model, std::ios::binary) << "graph";
    CHECK(modelFileUsable(model.string()));

    const fs::path empty = dir / "empty.onnx";
    std::ofstream(empty, std::ios::binary).flush();
    CHECK(fs::exists(empty));
    CHECK(!modelFileUsable(empty.string()));

    CHECK(!modelFileUsable((dir / "absent.onnx").string()));

    const fs::path folder = dir / "folder.onnx";
    fs::create_directory(folder);
    CHECK(!modelFileUsable(folder.string()));

    // Through a symlink, as an install that links its data may have it.
    const fs::path link = dir / "link.onnx";
    fs::create_symlink(model, link);
    CHECK(modelFileUsable(link.string()));
    const fs::path dangling = dir / "dangling.onnx";
    fs::create_symlink(dir / "absent.onnx", dangling);
    CHECK(!modelFileUsable(dangling.string()));
}

} // namespace

int main()
{
    const fs::path dir =
        fs::temp_directory_path() / ("data_paths_test." + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    testModelFileUsable(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("data_paths_test: all checks passed\n");
    return 0;
}
