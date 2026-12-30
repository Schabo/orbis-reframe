# Dev Environment

Pinned versions for the reference dev machine (Debian Testing, NVIDIA, Sway).
Update this file if the toolchain moves.

- **OS**: Debian Testing, x86_64
- **Compositor**: Sway (wlroots), Wayland-only session. GNOME/Mutter available as a secondary test target. No X11/XWayland.
- **NVIDIA driver**: 620.85.02
- **GPU**: NVIDIA GeForce RTX 5070
- **CMake**: 4.3.4
- **Compiler**: g++ 16.2.0 (Debian 16.2.0-5)
- **Qt**: 6.11.2 (apt: `qt6-base-dev`, `qt6-base-dev-tools`, `qt6-wayland`; `qt6-svg-plugins` draws the icons at run time, and `theme_test` needs it)
- **Vulkan**: loader/instance 1.4.363 (apt: `libvulkan-dev`, `vulkan-tools`)
- **Shader compiler**: `glslangValidator` (apt: `glslang-tools`)
- **clang-format** 23.1.6 (apt: `clang-format-23`; not needed to build): the C++ layout, `.clang-format`. CI pins PyPI's 23.1.5 (`pipx install clang-format==23.1.5`, with `git-clang-format`), which lays this tree out the same; another major version can lay the same code out differently, so use 23. The commit hook (`.githooks/pre-commit`) checks the staged lines with it, `.github/workflows/format.yml` the whole tree.
- **Other libs**: `nlohmann-json3-dev`, `zlib1g-dev` (unpacking the zips LUTs come in)
- **FFmpeg dev** 9.1, 7.1 at least (demux/decode/encode for the stitch layer, export and tools): `libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libavfilter-dev` (libavfilter for `atempo`, the audio time-stretch for clips at speed ≠ 1).
- **libva dev** 2.24 (`libva-dev`): VA-API decoding, for GPUs without Vulkan video decode for a clip's codec, runs through FFmpeg; the app calls libva itself only to ask the driver which codecs it decodes (`src/core/VaapiDecode`), which FFmpeg doesn't report, and to wait for the pictures a seek skips on `nvidia-vaapi-driver`, which can otherwise show one of them in place of the next (`DropUnread` in `LensDemuxer`). FFmpeg loads libva anyway, so it adds no library at run time. Linux only: the Windows build has no VA-API and reports none. CMake requires libavutil 59.34.100 (FFmpeg 7.1), where `AVVulkanDeviceContext` got the queue-family array the Vulkan decoder reads; with an older FFmpeg it skips the app with a `STATUS` message.
- **OpenCV** 4.10 (*optional* — the new stitcher's seam flow on the CPU stitch fallback (DIS optical flow, the `video` module; the GPU stitch has its own), the per-clip gyro sync fine-tune, the plate scan, lens calibration (the `objdetect` module's ChArUco detector; `tools/lens_calib`), `tools/residual_stab`, `tools/stitch_bench` and its test; subject tracking also needs the contrib `tracking` + `dnn` modules, `libopencv-contrib-dev`): `libopencv-dev`. CMake skips what needs it with a `STATUS` message when absent; the app still builds (CI checks it, on Debian 13 without any optional dependency). OpenCV 5 builds too (CI's Arch job builds against Arch's current one): it moved `goodFeaturesToTrack` into the `features` module and `findHomography` / `estimateAffinePartial2D` from `calib3d` into `geometry`, and `CMakeLists.txt` links those by version; the sources include them through `lib/orbis-core/orbis-core/opencv/` (`Features.h`, `Geometry.h`), never through OpenCV 5's compatibility headers (`features2d.hpp`). An OpenCV 5 built without `features` still gives the CPU seam flow and `tools/stitch_bench` (core, imgproc and video are enough); the sync fine-tune, the plate scan and `tools/residual_stab` need feature tracking and are skipped.
- **ncnn** 20261020 (*optional* — the privacy blur's plate scan, "Scan clip" in the Privacy tab, and `tools/plate_scan`): an installed ncnn is linked and not shipped; a fetched or `NCNN_ROOT` copy is bundled in `lib/orbis-reframe/`. Search order: explicit `NCNN_ROOT`, then an installed ncnn, then the fetched copy — if the machine already has ncnn, that copy is used and a leftover `third_party/ncnn/` tree is ignored. `scripts/fetch_ncnn.sh` downloads the pinned `ncnn-20261020-ubuntu-2404-shared.zip` (<https://github.com/Tencent/ncnn/releases>; Vulkan built in, "simplevk", no `libvulkan` link; needs only `libgomp1` besides libc/libstdc++), checks its SHA-256 and unpacks it into `third_party/ncnn/` (gitignored) for builds with no installed ncnn; `-DNCNN_ROOT=<folder>` (`NCNN_ROOT=<folder> scripts/build.sh`) forces that tree (and bundles it). Only a fetched / `NCNN_ROOT` copy is installed into `lib/orbis-reframe/` with `INSTALL_RPATH` `$ORIGIN/../lib/orbis-reframe`. Without ncnn CMake prints a `STATUS` line; the app can't scan then, but still applies scans it has. After switching copies, clear the cached one: `cmake -U ncnn_DIR -U NCNN_ROOT build`.
- **ONNX Runtime** 1.32 (*optional* — the "Voice only" / "Voice + ambience" noise modes, DeepFilterNet 3): `libonnxruntime-dev`. Only its headers are needed to build; `orbiscore::VoiceIsolator` `dlopen()`s `libonnxruntime.so.1.<ORT_API_VERSION>` (the headers' API version is the 1.x minor version: `.so.1.32` here, `.so.1.23` on Ubuntu 26.04, `.so.1.21` on Debian 13) on first use; CMake turns the same number into the `.deb`'s `libonnxruntime1.32` and the "install it" hint. CMake hides the voice modes with a `STATUS` message when the headers are absent. Without root, `apt-get download libonnxruntime-dev libonnxruntime1.32` + `dpkg -x` into a folder and configure with `-DONNXRUNTIME_ROOT=<folder>/usr`.
- **miniaudio** 0.11.25 (sound output, `src/ui/AudioOutput`): in the repository, `external/miniaudio/miniaudio.h` + its `LICENSE` (Unlicense OR MIT-0), copied unchanged from the release tarball `miniaudio-0.11.25.tar.gz` (<https://github.com/mackron/miniaudio/releases/tag/0.11.25>, SHA-256 `b900edcffe979816e2560a0580b9b1216d674b4f17fbadeca8f777a7f8ab0274`; `miniaudio.h` itself `ac7af4de748b7e26b777f37e01cee313a308a7296a3eb080e2906b320cc55c89`). In the tree rather than fetched so package and offline builds need nothing extra. No dev package: miniaudio `dlopen()`s libpulse (PipeWire's `pipewire-pulse` or PulseAudio), ALSA or JACK at run time. `AudioOutput` reads PulseAudio's timing info from miniaudio's stream (`ma_device::pulse.pStreamPlayback`), an internal member: a new miniaudio version means checking that still holds and measuring A/V sync again (`audio_output_test`, and by ear).

The full list of build packages is written out again in
`.github/workflows/ci.yml` (Debian's names, Arch's for the Arch job, and
the Windows build's for the `windows` job),
`.github/workflows/release.yml`, `scripts/package.sh` and
`tests/release/dev_test.sh`: a new build dependency goes into all of them,
or CI and the release builds fail.

## Dependency management decision

Use **Debian Testing's own apt packages**,
not vcpkg or Conan. The project already targets Debian Testing as the pinned
platform, so there's no cross-platform reproducibility need vcpkg/Conan would
buy — and building Qt6 from source via vcpkg would cost hours for no benefit.
Revisit only if a dependency isn't reasonably packaged in Debian.

## First-time setup

Everything, including the optional features (what a release build needs;
`scripts/release_test.sh`'s dev test installs exactly this list in a bare
Debian Testing container and builds there):

```sh
sudo apt install g++ cmake ninja-build pkgconf \
    qt6-base-dev qt6-base-dev-tools qt6-wayland qt6-svg-plugins \
    libvulkan-dev glslang-tools nlohmann-json3-dev zlib1g-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libavfilter-dev libva-dev \
    libopencv-dev libopencv-contrib-dev libonnxruntime-dev \
    curl unzip
scripts/fetch_ncnn.sh
```

(`curl unzip` are for `fetch_ncnn.sh`. `vulkan-tools` gives `vulkaninfo`,
handy but not needed to build.)

## Commits, versions and releases

Commit messages follow Conventional Commits (`CONTRIBUTING.md`, "Commit
messages").
Turn on the checks once per clone -- `cz check` (commitizen, `sudo apt
install commitizen`) on every commit message, and clang-format 23 on the
staged C++ lines (only a check: it prints the diff and `git clang-format`
fixes it; without clang-format 23 it lets the commit through and CI checks):

```sh
git config core.hooksPath .githooks
```

The version lives in `.cz.toml` and in `project(orbis-reframe VERSION ...)`;
don't edit either by hand. A build shows `0.1.0` on a release tag and e.g.
`0.1.0+12.gabc1234[.dirty]` after it (`orbis-reframe --version`, Help ▸ About;
`cmake/GitVersion.cmake`, regenerated on every build). To release:

```sh
cz bump                 # next version from the feat/fix commits since the last tag:
                        # updates .cz.toml, CMakeLists.txt, CHANGELOG.md, commits, tags vX.Y.Z
git push --follow-tags  # (once the GitHub repository exists)
```

The first release is `cz bump --increment MINOR` (0.0.0 -> 0.1.0); while the
major version is 0, a breaking change bumps the minor (`major_version_zero`).
Tags are annotated (`annotated_tag`), so `--follow-tags` pushes them. The
whole release, from bump to publishing, is in `docs/RELEASE.md`.

## Installed layout

`cmake --install build --prefix <dir>` gives the
layout packages use: `bin/orbis-reframe`, `lib/orbis-reframe/libncnn.so.1`
when the build bundled ncnn (fetched / `NCNN_ROOT`; omitted when linking an
installed ncnn), `share/orbis-reframe/models/`, `share/doc/orbis-reframe/`
(licenses, the manual), `share/applications/orbis-reframe.desktop`,
`share/mime/packages/orbis-reframe.xml` (the `.orp` and `.insv` file types,
from `packaging/orbis-reframe-mime.xml`) and
`share/icons/hicolor/scalable/apps/orbis-reframe.svg` (`packaging/`). Shaders are compiled into the binary
(`render_shaders`); models are found from the binary's own location
(`src/core/DataPaths`), falling back to the source tree in dev builds
(`-DORBIS_SOURCE_TREE_FALLBACK=OFF` for packaged builds). The `ORBIS_DFN_MODEL_DIR`,
`ORBIS_TRACK_MODEL_DIR` and `ORBIS_PLATE_MODEL` environment variables
override.

## Release packages

`scripts/package.sh` builds what a release ships for one target
(`scripts/targets.sh`: `debian-testing`, `debian-13`, `ubuntu-26.04`), into `dist/<target>/`:

```sh
./scripts/package.sh                       # this machine's target; needs a clean tree (--allow-dirty to test)
./scripts/package.sh --target debian-13    # Debian 13, built in a debian:trixie podman container
./scripts/package.sh --target ubuntu-26.04 # Ubuntu 26.04 LTS, in an ubuntu:26.04 container
```

On a system that is none of the targets (Fedora, Arch, another Debian or
Ubuntu release), name one with `--target`. A target other than this
machine's is built in a podman container of that
release (`target_image` in `scripts/targets.sh`), which installs the build
dependencies below plus `git dpkg-dev file desktop-file-utils shared-mime-info` and runs
`package.sh` again inside, with the source tree mounted at the same path
(downloaded `.deb`s are kept in `tmp/package-apt-cache/<target>/`). The same
source builds on all three: Debian 13 has Qt 6.8, FFmpeg 7.1, ONNX Runtime 1.21
and the same OpenCV 4.10; Ubuntu 26.04 has Qt 6.10.2, FFmpeg 8.0, ONNX
Runtime 1.23 and OpenCV 4.10, so it's Testing with an older FFmpeg. Two
version guards: `AVVulkanDeviceContext::queue_flags` is read only from
libavutil 60.32.100 (FFmpeg 9; older FFmpeg creates its queues without
flags), and OpenCV 5's module names (above). ncnn's
Ubuntu 24.04 build (glibc 2.39) runs on all three. Ubuntu 24.04 is too old
to build (Qt 6.4, FFmpeg 6.1 with the old `AVVulkanDeviceContext` queue
fields, OpenCV 4.6 without `TrackerVit`, Vulkan headers without AV1 decode,
no ONNX Runtime package). Two Qt 6.8 quirks the app works around, both found by the
release test's GUI run (the dev test passes without them):

- Qt 6.8's Wayland plugin loads the Vulkan loader as `libvulkan.so`, which
  only `libvulkan-dev` installs, so an end-user system "has no Vulkan";
  `main.cpp` sets `QT_VULKAN_LIB=libvulkan.so.1` unless it's set already.
- Closing a window hides it before `QVulkanWindow` releases its swapchain,
  and the NVIDIA driver crashes in `vkDestroySwapchainKHR` on quit;
  `MainWindow::closeEvent` sends the viewport `SurfaceAboutToBeDestroyed`
  first, while it's still shown.

- first the tree: no uncommitted changes, and nothing in `resources/` or
  `docs/manual/` that git doesn't have, ignored files included -- the install
  takes those folders whole (`--allow-dirty` packages both). A second run for
  the same target while one is going stops; other targets can run beside it;
- a clean Release build in `build-package/<target>/` with every feature
  (`-DORBIS_REQUIRE_ALL_FEATURES=ON` fails the configure if a dependency is
  missing -- run `scripts/fetch_ncnn.sh` first: the packages carry that
  ncnn, or `NCNN_ROOT`'s, also where one is installed),
  `-DORBIS_SOURCE_TREE_FALLBACK=OFF` and `-ffile-prefix-map`, then `ctest`;
- CPack (`cmake/Packaging.cmake`): `orbis-reframe-<version>-<target>-x86_64.tar.xz`
  (with a top-level `orbis-reframe` launcher, `packaging/tarball/`) and
  `orbis-reframe_<version>_amd64.deb` -- for Debian 13 the package version is
  `<version>~deb13`, a backport-style version that sorts below Testing's (and
  `~ubuntu26.04` for Ubuntu); `scripts/package.sh` names the file
  `orbis-reframe_<version>.deb13_amd64.deb`, since GitHub turns `~` into `.`
  (`Depends` from `dpkg-shlibdeps` plus `qt6-wayland`, `qt6-svg-plugins` and
  the ONNX Runtime built against, `libonnxruntime1.32` / `1.23` / `1.21`; `Suggests`: Mesa's
  Vulkan and VA-API drivers for AMD / Intel, and Debian's NVIDIA driver packages
  except on Ubuntu, whose names carry the driver version);
- `orbis-reframe-<version>-source.tar.xz` (`git archive` of HEAD) and
  `SHA256SUMS` with the checksum of each file;
- checks on the unpacked tarball: launcher, `--version`, `ldd`, bundled
  ncnn, no source-tree / `$HOME` strings, models, `desktop-file-validate`.

`scripts/release_test.sh [--target T]` then tests `dist/<target>/` in podman
containers of that release on this machine's GPU (always with this
machine's NVIDIA driver, not the release's own packages -- Debian 13's 550
driver isn't tested and doesn't support RTX 50-series cards): clean installs, a GUI test per package,
a build of the source archive with ctest and the GPU tools
(`docs/RELEASE.md` step 6). Setup, once: `sudo apt install podman`, the
NVIDIA Container Toolkit from NVIDIA's apt repository
(<https://docs.nvidia.com/datacenter/cloud-native/container-toolkit/latest/install-guide.html>),
then `sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml` (again
after each driver update). A container sees the GPU with
`podman run --device nvidia.com/gpu=all -e NVIDIA_DRIVER_CAPABILITIES=graphics,video,compute,utility`;
a bare image also needs `libegl1` and `libxext6`, which NVIDIA's Vulkan
driver loads (the app's packages pull them in through Qt). The GUI test's
image is `tests/release/Containerfile`; it runs the smoke test below on the
installed package.

`tests/release/scripts_test.sh` (ctest's `release_scripts_test`) tests what
these scripts decide -- the target, what isn't packaged, one run at a time, the install guide's
package list, a download or an
unpacking cut short, a moved FFmpeg build -- on scratch copies, with stand-ins for the tools that
build and download.

The GPU workflow (`.github/workflows/gpu.yml`) and the release test's GUI
test run a smoke test of the whole app: `tests/release/gpu_smoke.sh build
OUT_DIR` starts the dev build on a private headless Sway (needs `sway` and
`ffmpeg`), drives it through `tests/release/gpu_smoke.steps` -- play, Track
subject, Scan clip, export, to the project library and back, to another
workspace and back -- and checks the viewport's picture, the frames, the
tracked path, the scan, the exported file and that the viewport draws again
after it was hidden; about a minute and a half, also locally. `--sound` adds
PipeWire with a null sink and checks the sound and the voice model (the
release test uses it). The GPU runner's jobs can't open the GPU's render
node, so there the viewport doesn't draw and its checks and steps, the
library and the workspace included, are left out. A step that fails fails
the run, even one that measures nothing of its own. `tests/release/gpu_smoke_judge_test.sh OUT_DIR` then
tests the judge on that run's output (the GPU workflow runs it): changed
copies of its results and export -- a failed step, a viewport that stays
black, no sound, a stream cut short, a value written to run as a command --
must fail, and no value may run.

For a release, the release workflow (`.github/workflows/release.yml`) runs
`package.sh` per target on GitHub's runners when the tag is pushed and makes
a draft release; `scripts/fetch_release.sh vX.Y.Z` downloads the draft's
files into `dist/<target>/` (and `dist/appimage/`, `dist/windows/`) for
`release_test.sh`; what was there stays until every file is here and matches
the release's `SHA256SUMS`.
The AppImage job runs on the runner itself, not in a `container:`:
`package.sh --target appimage` needs podman and `/dev/fuse` for the
runtime, then builds the rest in its own `debian:trixie` container. Its
FFmpeg and runtime are cached (`actions/cache`, keyed on their two
scripts). `.github/workflows/appimage-updates.yml` checks the latest
release's AppImage weekly (`docs/RELEASE.md`), and
`.github/workflows/announce.yml` posts a published release to Discord
(step 8 there). Workflows are linted with
`actionlint` (`.github/actionlint.yaml` names the GPU runner's label).

`<version>` is the binary's (`cmake/GitVersion.cmake`). The `.deb`'s
Maintainer is `CPACK_PACKAGE_CONTACT` in `cmake/Packaging.cmake`
(`ORBIS_MAINTAINER="Name <email>"` overrides it for one run).
Don't use Qt's private-ABI classes (`QVulkanDeviceFunctions` and friends,
`objdump -T ... | grep Qt_6_PRIVATE_API`): the `.deb` then depends on
`qt6-base-private-abi (= <exact Qt version>)`.

### The AppImage

`./scripts/package.sh --target appimage` builds
`dist/appimage/orbis-reframe-<version>-x86_64.AppImage` (+ `.zsync`): one
file for every distribution with glibc 2.39 or newer, built on Debian 13.
Debian 13 has glibc 2.41, but nothing in the AppImage needs symbols newer
than `GLIBC_2.39`, `GLIBCXX_3.4.32` and `CXXABI_1.3.15` (GCC 13.2's
libstdc++), so it starts on Ubuntu 24.04, Fedora 40 and RHEL 10 too. The
release test covers only glibc 2.41 and newer. One run on Ubuntu 24.04
(0.8.0, 2026-11-11) passed every functional check, but its export wasn't
bit-identical to the others: the subject tracker set 18 keys instead of
20, so the camera path and then the picture drift. A likely cause is
glibc 2.41's correctly rounded single-precision maths functions (`tanhf`,
`erff`, `expm1f`, ...), which OpenCV's DNN and ONNX Runtime call from the
system's libm; on older glibc they round differently. Not proven.
Next to it go `orbis-reframe-<version>-appimage-sources.tar`, the sources
the release hosts in one folder (the list `appimage-sources.txt` and the
source archives it names, `ffmpeg-<version>.tar.xz` + `.asc` and
`type2-runtime-<commit>-source.tar.xz`), and `SHA256SUMS` for the AppImage
and that archive (not for the `.zsync`). It builds the runtime (below) on the host, then runs
`scripts/package_appimage.sh` in a `debian:trixie` container (`.deb`s cached
in `tmp/package-apt-cache/appimage/`), which, on any Debian 13 system with
the packages `package.sh` installs, can also run directly:

- our FFmpeg (below), then the same clean Release build with every feature as
  for the other targets, against it, and ctest. No distribution FFmpeg is
  installed in the container, so nothing else can be linked.
  `-DORBIS_ORT_BUILD_PATH=OFF`: ONNX Runtime is loaded by its soname only,
  so the bundled copy is found and not the build machine's path;
- `cmake --install` into `build-package/appimage/AppDir/usr/`, the Qt
  plugins in `packaging/appimage/qt-plugins.txt` (Wayland and its
  decorations, the xdg-desktop-portal theme, SVG; picked by hand --
  `linuxdeploy-plugin-qt` would add xcb, Qt Quick and more) and
  `packaging/appimage/qt.conf`;
- `linuxdeploy` copies what the program, the plugins and ONNX Runtime need
  into `usr/lib/` and sets the RUNPATHs, leaving out what its exclude list
  takes from the system (glibc, `libstdc++`, GL / EGL, fontconfig,
  freetype, X11 / xcb, `libwayland-client`); the Vulkan loader is removed
  too. ncnn ends up in `usr/lib/` with the rest;
- `packaging/appimage/AppRun` starts the program. It sets
  `LIBVA_DRIVERS_PATH` to the system's VA-API driver folders when unset (the
  bundled libva only looks where Debian keeps them) and, for each of glvnd's
  `libOpenGL.so.0`, `libGLX.so.0`, `libGLdispatch.so.0` the system lacks,
  adds the bundled copy in `usr/lib/glvnd-fallback/<soname>/` to
  `LD_LIBRARY_PATH`. Nothing else: the bundled libraries come through
  RUNPATH, so programs the app starts (`xdg-open`) don't inherit them;
- every file in `usr/lib/` and `usr/plugins/` is mapped to the package it
  came from (`dpkg -S`; our FFmpeg and ncnn by their folders) and listed with
  its binary package, source package, source version and binary version in
  `usr/share/doc/orbis-reframe/bundled.txt`. The build stops on a file it
  can't place, on anything else in the AppDir that isn't in CMake's
  `install_manifest.txt`, and when the list and the licence review
  (`packaging/appimage/licenses.tsv`) differ: a source package without a
  row, another upstream version than the one reviewed, a binary package not
  in the row's `ships`, or a row nothing needs any more (a header-only
  library built into a bundled one has a row "built into" that binary
  package, needed while it is). A new library or version is reviewed by
  hand into that file first;
- each source package's licence texts go into
  `usr/share/doc/orbis-reframe/licenses/<package>/` (Debian's `copyright`
  file, and in `upstream/` the component's own licence and notice files
  the review's `notices` column names; FFmpeg's texts, configure line and
  `NOTICES.txt`; ncnn's and glslang's; the runtime's and those of what it
  links), and the sources list into `licenses/appimage-sources.txt`:
  the copyleft packages (`snapshot` in the review) linked by exact version
  on snapshot.debian.org, each link checked, and the archives the release
  hosts. A Debian security update just out may not be on snapshot.debian.org
  for a few hours, which stops the build ("has no <package> <version>");
  when snapshot.debian.org is overloaded (503 / 504, often for minutes),
  each request is retried for about two minutes, then the build stops
  saying it couldn't reach it -- run it again later;
- `appimagetool` packs it behind our runtime with the update information
  `gh-releases-zsync|Schabo|orbis-reframe|latest|orbis-reframe-*-x86_64.AppImage.zsync`
  (AppImageUpdate, Gear Lever and AppImageLauncher read it; the app never
  looks for updates) and `zsyncmake` writes the `.zsync`;
- checks on the unpacked AppImage: `AppRun`, `--version`, the update
  information, every bundled ELF file's libraries found (`ldd` with no
  `LD_LIBRARY_PATH`), no file needing a newer glibc / libstdc++ symbol
  version than `MAX_SYMBOL_VERSIONS` in `scripts/package_appimage.sh` (the
  floor above: raise it only together with the manual's), FFmpeg (ours, by
  its configure line), ncnn and ONNX
  Runtime from `usr/lib/`, no Vulkan loader, the Qt plugins, the glvnd
  fallback, every bundled file in `bundled.txt` with licence texts for its
  package, the sources list and archives next to the AppImage,
  `THIRD_PARTY.md`'s AppImage table (below), and the tarball's checks (`scripts/package_checks.sh`: no
  source-tree / `$HOME` strings, models, licence files, desktop entry, file
  types).

linuxdeploy and appimagetool are pinned by SHA-256 to tagged releases in
`packaging/appimage/tools.sha256` and downloaded into
`third_party/appimage-tools/`; both are AppImages and run with
`APPIMAGE_EXTRACT_AND_RUN=1`, as a container has no FUSE.

The upstream notice files are kept in the repository, in
`packaging/appimage/notices/<package>/` (and `packaging/windows/notices/`
for the zip), with where each came from and its SHA-256 in
`SOURCES.tsv` there: `scripts/upstream_notices.py --update appimage
[PACKAGE...]` fetches the reviewed version's source (Debian's from
deb.debian.org or snapshot.debian.org, MSYS2's through
`windows_sysroot.py --source`) and copies the files the review names;
review the diff like the licence review itself. `--check` (no network;
`package.sh` runs it before each build) fails while a row's notices are
missing, of another version, or changed. It needs Python and
`dpkg-source` (dpkg-dev).

`THIRD_PARTY.md`'s "Bundled in the AppImage" table is made from
`packaging/appimage/licenses.tsv` (and its Windows table from
`packaging/windows/licenses.tsv`): after changing a review, run
`scripts/third_party_tables.sh --update` (`--check` is what the builds
run).

`scripts/archive_appimage_sources.sh SOURCES_TAR DIR` keeps a copy of the
Debian sources a release links: it reads the list in that release's
`orbis-reframe-<version>-appimage-sources.tar` (or `-windows-sources.tar`)
and downloads each linked
version from snapshot.debian.org into `DIR/<package>/<version>/`, checked
against snapshot's SHA-1s; versions already there are kept, so after an
"unreachable" stop (snapshot.debian.org overloaded) running it again carries
on. Needs `jq`. Both scripts download through `scripts/snapshot_debian.sh`.

### Our own FFmpeg

The `.deb`s and tarballs link the system's FFmpeg. The AppImage
bundles our own build instead, the same everywhere:
`scripts/build_ffmpeg.sh` builds the pinned release (9.1) into
`third_party/ffmpeg/<version>-<os>/usr/` (gitignored; `<os>` is
`/etc/os-release`'s `ID-VERSION_CODENAME`, e.g. `debian-trixie`) and reuses
a finished build. `--print-dir` prints that folder, `--print-version` the
version. Point CMake at it with
`PKG_CONFIG_PATH=<folder>/usr/lib/pkgconfig`; the libraries have no RUNPATH,
so running against them needs `LD_LIBRARY_PATH=<folder>/usr/lib`.
`--windows` builds it for the Windows build instead (*The Windows build*),
into `<version>-windows-x86_64/`.

- **Checked**: the tarball against its pinned SHA-256 and the signature
  against FFmpeg's release key, kept in `scripts/ffmpeg-release-key.asc`
  (fingerprint `FCF9 86EA 15E6 E293 A564 4F10 B432 2F04 D676 58D8`, as on
  <https://ffmpeg.org/download.html>). The verified tarball stays in
  `third_party/ffmpeg/`: it's the source hosted next to a release that
  bundles the build.
- **Configured** LGPL only (no `--enable-gpl`, never `--enable-nonfree`;
  the script stops unless configure reports "LGPL version 2.1 or later"),
  shared, `--disable-autodetect` with only Vulkan, VAAPI + libdrm, NVENC,
  zlib, iconv and pthreads enabled; no network protocols
  (`--disable-network`: the app only touches local files) and no
  libavdevice. `--prefix=/usr` keeps build-machine
  paths out of the configure line the libraries embed; the `.pc` files are
  rewritten to name the folder they're in, so the build also works from a
  checkout that was moved or copied. The licence texts and the configure line
  are in `usr/share/doc/ffmpeg/`.
- **Needs**: `gcc make nasm pkgconf curl gpg xz-utils libvulkan-dev
  libva-dev libdrm-dev libffmpeg-nvenc-dev zlib1g-dev`. The AppImage's
  build runs it in `debian:trixie`, so the libraries need no newer glibc
  than Debian 13's. A new FFmpeg release means a new version and SHA-256
  at the top of the script, checked against the signature.

### The AppImage runtime

The runtime at the front of the AppImage (AppImage/type2-runtime, the part
that mounts the image) links libfuse (LGPL-2.1-only) statically, so its
source is hosted next to the AppImage. `scripts/build_appimage_runtime.sh`
takes upstream's release binary for a pinned commit (`RUNTIME_COMMIT`, now
`fedfad5`), checked by its SHA-256 (`RUNTIME_SHA256`): from upstream's
`continuous` release while that is still this commit, after that from the
front of the first AppImage of ours that shipped it (`RUNTIME_SHIPPED_IN`,
with the two sections appimagetool fills in blanked again). It doesn't
build the runtime itself: upstream builds in an Alpine container, Alpine
keeps updating the packages linked in (zlib, zstd, musl, mimalloc) and keeps
no older ones, so the same commit built later is a different file.

`--verify` builds it the way upstream's release workflow does, with
upstream's Alpine container in podman, and fails unless the result is
byte-identical to upstream's binary; that build's Alpine package list is
then written to `packaging/appimage/type2-runtime-<commit>-packages.txt`,
which goes into the source archive, so the source hosted is what's in the
file. Output in `third_party/appimage-runtime/<commit>/`: `runtime-x86_64`,
`type2-runtime-<commit>-source.tar.xz` (the runtime's tree, the libfuse and
squashfuse tarballs its build downloads, that package list, and how to
rebuild) and `licenses/` (the runtime's licence and those of what it links:
libfuse and squashfuse from their tarballs; zstd, zlib, mimalloc and musl
from upstream at the versions the package list has, as Alpine ships no
licence texts for them). Reused when done; a few seconds otherwise.

- **Needs**: network access and `readelf` (binutils). `--verify` also
  needs podman and `/dev/fuse` on the host (libfuse's install step would
  `mknod` it, which a rootless build can't), and runs on the host, not
  inside the AppImage's `debian:trixie` build container.
- **A new runtime**: set `RUNTIME_COMMIT` and `RUNTIME_SHA256` (that
  release's `runtime-x86_64`), empty `RUNTIME_SHIPPED_IN`, review its row in
  `packaging/appimage/licenses.tsv`, and run `--verify` soon after
  upstream's release, while Alpine still has the packages it was built with
  (if it fails, the error lists the build's versions: wait for upstream's
  next release). Commit the package list it writes, and once a release has
  shipped it, set `RUNTIME_SHIPPED_IN` to that release's AppImage.

## Build & run

```sh
./scripts/build.sh          # configure + build + test
./scripts/build.sh -r       # build, test and run
./scripts/build.sh -c -r    # clean build dir, rebuild, test, run
./scripts/build.sh -s       # build + test with AddressSanitizer + UBSan, in build-sanitize/
```

Running forces the Wayland QPA plugin (`QT_QPA_PLATFORM=wayland` set in
`main.cpp`) — no X11/XWayland fallback. `build.sh` runs `ctest` after the
build, the tests in parallel (`-j$(nproc)`, as CI does), so a failing test
stops it before `-r` starts the app.

`-s` builds Debug with AddressSanitizer and UBSan in its own folder,
`build-sanitize/`, and runs the tests there: a memory error or undefined
behaviour stops the program with its stack. Worth a run after a change to
object lifetimes, threads or buffers. Leaks aren't checked (the driver's
and the libraries' own), and the shadow gap is left unprotected so CUDA,
and with it NVENC, still starts (`ASAN_OPTIONS`; set your own to override).
It links with `--as-needed`, which Debian's GCC leaves out under
`-fsanitize`: without it every OpenCV module is loaded, `highgui` with Qt 5,
and the tests crash inside Qt.

The build compiles our code with `-Wall -Wextra` (`CMakeLists.txt`; only
`-Wmissing-field-initializers` is off) and should show no warnings. CI's
Debian 13 job builds with `-DCMAKE_COMPILE_WARNING_AS_ERROR=ON`, so a new
warning fails there, on the oldest GCC we ship with. Its GCC 14 in a
Release build warns about things a newer GCC in Debug doesn't (a range-for
that copies, maybe-uninitialized); to check before pushing, build Release
with that flag in a `debian:trixie` container with `ci.yml`'s packages.

`scripts/build.sh` wraps the plain `cmake -B build && cmake --build build`
invocation — keep it in sync whenever the build gains new flags, targets, or
steps (e.g. running tests, packaging).

## The Windows build

Windows x64 programs, cross-compiled on Linux: no Windows machine or
Windows CI runner builds them. CI's `windows` job (`ci.yml`) runs
`scripts/build.sh --windows` on every push, in a `debian:testing`
container (its MinGW GCC has MSYS2's major version), with the libraries
below cached; no GPU there, so the GPU and encoder tests skip. Still NVIDIA
first; a real Windows PC is where they're checked by hand before a release.

```sh
sudo apt install g++-mingw-w64-ucrt64 nasm wine fonts-liberation zip gpgv
./scripts/build.sh --windows               # build-windows/, tests under Wine
./scripts/package.sh --target windows      # the zip, into dist/windows/
```

`scripts/package_windows.sh` (what `--target windows` runs) builds clean
with every feature, runs the tests, installs into one folder and adds the
DLLs the program loads, found by walking their import tables
(`objdump -p`) from the program, Qt's plugins and ONNX Runtime, with each
MSYS2 package's licence files and `licenses/BUNDLED.txt`. It then checks the
unpacked zip: `--version` under Wine with nothing but the zip's folder, no
build-machine paths, the data and licence files. The app's window doesn't
open under Wine (Qt's Windows plugin asks for the screen's colour profile,
which Wine doesn't implement): that, and starting `-r`, is for a Windows PC.

What `--windows` puts together, each fetched or built once into
`third_party/` (gitignored) and reused:

- **Compiler**: Debian's `g++-mingw-w64-ucrt64` (GCC 16, the UCRT C
  runtime, POSIX threads), through `cmake/mingw-w64-ucrt64.cmake`.
- **Libraries**: MSYS2's UCRT64 packages — Qt 6, Qt SVG, the Vulkan
  headers and loader, nlohmann-json, zlib, the ffnvcodec headers, OpenCV,
  ONNX Runtime and what they depend on — unpacked into
  `third_party/windows/sysroot/` by `scripts/windows_sysroot.py`.
  `packaging/windows/msys2-packages.txt` names them;
  `packaging/windows/msys2-packages.lock` pins every package file with its
  SHA-256, and a fetch takes exactly those. `scripts/windows_sysroot.py
  --update` reads MSYS2's database for the current versions and rewrites
  the lock: review the diff as any dependency update, and run the tests.
  The checksums come from the database only once its signature checks out
  with `gpgv` against `packaging/windows/msys2-keyring.asc` (MSYS2's master
  keys and the keys they certify, none revoked; an older package file the
  database doesn't list is checked by its own signature).
  `scripts/windows_sysroot.py --update-keyring` makes that keyring anew
  from MSYS2's newest `msys2-keyring` package, checked with the old one
  first: compare its master keys' fingerprints with
  <https://www.msys2.org/dev/keyring/> before committing it.
  MSYS2 is a rolling repository: a package not yet rebuilt against a
  library's new version needs the older one beside it, pinned in the list
  as `name=version` (the DLL names carry the version, so both fit). MSYS2's
  own GCC, C runtime and winpthreads are left out: the cross compiler
  brings its own, and MSYS2 builds with the same GCC version (the lock's
  header says which; keep them on the same major version).
- **Qt's host tools** (moc, rcc, uic): `scripts/build_qt_host_tools.sh`
  builds them from qtbase's source (pinned SHA-256) for exactly the
  sysroot's Qt version, as Qt requires of a cross build, into
  `third_party/windows/qt-host-<version>/`. When a lock update moves Qt, move
  the script's version and checksum with it; it refuses to run otherwise.
- **FFmpeg**: our own, `scripts/build_ffmpeg.sh --windows` (*Our own
  FFmpeg*), the same release, source check and licence as the AppImage's;
  Vulkan and NVENC, no VAAPI / libdrm, Windows threads.
- **ncnn**: `scripts/fetch_ncnn.sh --windows` builds the pinned release's
  full source (ncnn's own Windows downloads are MSVC builds, which MinGW
  code can't link): shared, Vulkan, OpenMP, as its Linux build.
- **ONNX Runtime**: MSYS2's. Only its C API is used, loaded at run time
  as on Linux (`onnxruntime.dll`).

Every program carries `packaging/windows/orbis-reframe.manifest`: UTF-8
as the process's code page (file names travel through the code as UTF-8
`std::string`s, and the C and C++ runtimes read narrow paths as UTF-8 only
then), Windows 10 and newer. The app is a GUI program (no console window);
started from a terminal, it writes there.

Tests run under Wine (`CMAKE_CROSSCOMPILING_EMULATOR`,
`scripts/wine_run.sh`, its own Wine prefix in `third_party/windows/`).
Wine passes Vulkan through to the host's driver, so the GPU tests run on
the real card, H.264 Vulkan decode included (not H.265: Wine's Vulkan
lacks it, and H.265 clips decode on the CPU there). NVENC isn't in Wine, so
the export tests skip -- unless the prefix has
[nvidia-libs](https://github.com/SveSop/nvidia-libs), which pass Windows'
`nvcuda.dll` and `nvEncodeAPI64.dll` through to the Linux driver (a test
aid only, never shipped; LGPL-2.1):

```sh
cd third_party/windows
gh release download v1.0.5 -R SveSop/nvidia-libs -p 'nvidia-libs-v1.0.5.tar.xz'
echo "17d4fdfc59bdad4e8425fbd75df1f2828b8e7d6f1ef6434881be47447f78f8de  nvidia-libs-v1.0.5.tar.xz" | sha256sum -c -
tar -xJf nvidia-libs-v1.0.5.tar.xz      # keep the folder: the prefix links to it
WINEPREFIX=$PWD/wineprefix nvidia-libs-v1.0.5/setup_nvlibs.sh install
```

With them the export tests run, and `reframe_export` of an H.264 clip
under Wine takes the all-GPU path and writes the same bytes as the Linux
build's. Wine has no Recycle Bin, so moving to the trash isn't checked. `wine_run.sh` gives the prefix Liberation Sans as Arial
(`fonts-liberation`): Wine has almost no fonts, and titles would draw no
text. What Wine can't show — NVENC, the window, sound and A/V sync, a real
driver — is checked on a Windows PC.

## The project site

The project site (<https://schabo.github.io/orbis-reframe/>) is the project
page in `site/` plus the user manual and the camera format documents,
rendered from their Markdown into one page each by
`scripts/build_site.sh` (`scripts/site/`: the pandoc template, a Lua filter
that rewrites the links for the site and gives the headings their links
and the page its contents list, the build and a link check). It
needs pandoc (`apt install pandoc`) and python3; nothing else in the
project does.

```sh
scripts/build_site.sh            # the working tree's manual, into tmp/site
scripts/build_site.sh v0.9.1     # a release's manual
scripts/build_site.sh --newest v0.9.1  # ... named the newest release, as published
python3 -m http.server -d tmp/site
```

The published site has the newest release's manual and `main`'s formats;
`.github/workflows/pages.yml` builds it on every push to `main` that touches
`site/`, `docs/manual/`, `docs/formats/` or the build, and when a release is
published. Pull requests that touch them get the build and the link check
only. A link between Markdown files (`timeline.md#highlight-marks`) becomes
a link between site pages; one to anything else in the repository (code,
other docs) goes to GitHub at the version the page was taken from.
Every heading below a page's title links to itself (a `#` after it), with
pandoc's id, the same as GitHub's for the Markdown file, so renaming a
heading breaks the links people have shared to it; a page with four or
more `##` / `###` headings lists them under its title.

## Environment switches

The app reads a few environment variables, for diagnosing problems and for
comparing code paths. None is needed for normal use. A switch is on when
set to anything except empty or `0`, unless the table says otherwise.

| Variable | Effect |
|---|---|
| `ORBIS_VERBOSE=1` | Progress messages on stderr: which decode / stitch path a clip got, sync and seam measurements and their results, and FFmpeg's own log (the app keeps it quiet otherwise; its errors print without the variable, prefixed `[ffmpeg]`). The app's warnings and fallbacks print without it. The first thing to ask for in a bug report. |
| `ORBIS_FRAME_STATS=1` | About once a second, the viewport and the playback presenter each print a one-line timing summary to stderr. For checking smooth playback. |
| `ORBIS_DECODER=<decoder>` | Decode the clips with one decoder only: `vulkan` (Vulkan video; a clip it can't decode goes to the CPU), `vaapi` (the GPU's VA-API driver, frames copied to memory; likewise) or `cpu` (FFmpeg on the processor), instead of trying them in that order. Any other value is reported and ignored. Vulkan video that hung the graphics card twice isn't used again until a restart, `vulkan` or not. `vaapi` runs the VA-API path on an NVIDIA card too, with `nvidia-vaapi-driver` installed. |
| `ORBIS_NO_GPU_STITCH` | Stitch on the CPU too (implies CPU decode). Slow; the reference path. Set to any value. |
| `ORBIS_PLAYBACK_EQUIRECT` | Playback renders the view from a stitched equirect instead of straight from the lenses. Set to any value. |
| `ORBIS_FLAT_VIA_EQUIRECT` | Export reprojects through an equirect instead of the direct fisheye -> view pass. For comparisons. Set to any value. |
| `ORBIS_ENCODER=<backend>` | Export with one encoder backend only: `nvenc`, `vaapi` or `vulkan`, instead of trying them in that order. Any other value is reported and ignored. |
| `ORBIS_VK_VALIDATE` | Turn on the Vulkan validation layer (`VK_LAYER_KHRONOS_validation`, package `vulkan-validationlayers`) for the stitcher. Set to any value. |
| `ORBIS_DFN_MODEL_DIR=<dir>` | Load the DeepFilterNet voice model from `<dir>` instead of the installed one. |
| `ORBIS_PLATE_MODEL=<file.param>` | Use another ncnn plate model (`.param`, with its `.bin` next to it). |
| `ORBIS_TRACK_MODEL_DIR=<dir>` | Load the subject-tracking model (`vittrack.onnx`) from `<dir>`. |
| `ORBIS_SMOKE_TEST=<steps file>` | Run the smoke test's steps against the app and print what it measured as `[smoke]` lines on stdout (`src/ui/SmokeTest.h`; `tests/release/gpu_smoke.sh` sets it). Not for normal use: the app drives itself and quits. |

`plate_scan` has a few switches of its own (`FOLLOW_*`, `BACK_CHUNK`); its
`--help` lists them.
