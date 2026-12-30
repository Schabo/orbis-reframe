# Release process

How to make a release of orbis-reframe, from a clean `main` to the published
files on GitHub (`github.com/Schabo/orbis-reframe`). You bump the version and
push the tag; the release workflow (`.github/workflows/release.yml`) builds
the packages on GitHub's runners and makes a **draft** release; you test the
draft's packages on the GPU machine and publish it.

A release has three targets (`scripts/targets.sh`), each its own build:
`debian-testing`, `debian-13` and `ubuntu-26.04`, each built in a clean
container of that release with `scripts/package.sh` -- the same script you
can run by hand (step 4). Next to them, the AppImage for every distribution
(`scripts/package.sh --target appimage`, built in a `debian:trixie`
container; `docs/dev-environment.md`, "The AppImage").

And the Windows zip (`scripts/package.sh --target windows`,
cross-compiled with MinGW-w64 in a `debian:testing` container, its tests
under Wine; `docs/dev-environment.md`, "The Windows build"), tested by hand
on a Windows PC (step 6).

A release is:

| File | What |
|---|---|
| `orbis-reframe-<version>-debian-testing-x86_64.tar.xz` | Unpack-anywhere build for Debian Testing x86_64, with a top-level `orbis-reframe` launcher |
| `orbis-reframe_<version>_amd64.deb` | The same build as a Debian package (`/usr`) |
| `orbis-reframe-<version>-debian-13-x86_64.tar.xz` | The same for Debian 13 |
| `orbis-reframe_<version>.deb13_amd64.deb` | Debian 13's `.deb` (its package version is a backport-style `<version>~deb13`, below Testing's; GitHub doesn't allow `~` in file names) |
| `orbis-reframe-<version>-ubuntu-26.04-x86_64.tar.xz` | The same for Ubuntu 26.04 |
| `orbis-reframe_<version>.ubuntu26.04_amd64.deb` | Ubuntu 26.04's `.deb` (version `<version>~ubuntu26.04`) |
| `orbis-reframe-<version>-source.tar.xz` | `git archive` of the release tag (GPL-3.0: the source goes with every binary) |
| `orbis-reframe-<version>-x86_64.AppImage` | One file for every distribution with glibc 2.39 or newer (tested from 2.41), the libraries bundled |
| `orbis-reframe-<version>-x86_64.AppImage.zsync` | What AppImageUpdate and its kind download a new version with (the AppImage's update information points at the latest release's) |
| `orbis-reframe-<version>-appimage-sources.tar` | The sources the release hosts for the AppImage, in one folder: `appimage-sources.txt`, where the source of each copyleft library in it is (Debian's on snapshot.debian.org, by exact version, the rest here); `ffmpeg-<version>.tar.xz` + `.asc`, the FFmpeg release its FFmpeg is built from, with FFmpeg's signature; `type2-runtime-<commit>-source.tar.xz`, the source of its runtime and of the libfuse that links |
| `orbis-reframe-<version>-windows-x86_64.zip` | The Windows build: a folder with the program, its DLLs and data, to unpack anywhere |
| `orbis-reframe-<version>-windows-sources.tar` | The same for the zip: `windows-sources.txt` (Debian's MinGW-w64 runtime on snapshot.debian.org, the rest here), FFmpeg's tarball as above, and `mingw-w64-<package>-<version>.src.tar.zst`, MSYS2's source package (PKGBUILD, patches, upstream tarballs) of each copyleft package the zip bundles, as its licence review (`packaging/windows/licenses.tsv`) lists them, signature-checked when fetched |
| `SHA256SUMS` | The SHA-256 of every file above but the `.zsync` (only update tools read it, and they check the AppImage against the hash in it) |
| Release notes | The version's section of `CHANGELOG.md` |

## 1. One-time setup

- commitizen (`sudo apt install commitizen`) and the commit-msg hook:
  `git config core.hooksPath .githooks`.
- An NVIDIA machine with a Wayland desktop to test on (step 6).
- For `scripts/release_test.sh` (step 6): `podman`, the NVIDIA Container
  Toolkit (NVIDIA's apt repository) and its device list (CDI spec). Since
  toolkit 1.18 its `nvidia-cdi-refresh` service writes the spec to
  `/var/run/cdi/nvidia.yaml` at boot and after driver updates; that file
  takes precedence over one in `/etc/cdi/`. At boot it can run before the
  driver has made the GPU's render node, and then the containers get no
  `/dev/dri` (`release_test.sh` stops, saying so). Make it wait for the
  node with a drop-in, `sudo systemctl edit nvidia-cdi-refresh.service`:

  ```ini
  [Service]
  ExecStartPre=/bin/sh -c 'for i in $(seq 30); do ls /sys/bus/pci/drivers/nvidia/*/drm/renderD* > /dev/null 2>&1 && exit 0; sleep 1; done'
  ```

  then `sudo systemctl start nvidia-cdi-refresh.service` to regenerate it
  now. With an older toolkit, without that service:
  `sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml` -- again
  after every driver update. `ffmpeg` (for `ffprobe`) and the test clip in
  `sample_footage/` (named in `tests/release/smoke.orp`; `--footage DIR`
  for another folder).
- Push access to `github.com/Schabo/orbis-reframe` and the GitHub CLI,
  `gh auth login` (the draft is only visible to maintainers).
- `jq`, and a folder outside the repository for the copy of the Debian
  sources the AppImage links (step 9), kept for as long as any release's
  AppImage is offered.
- Only for building packages yourself (step 4, optional): the build
  dependencies from `docs/dev-environment.md`, **all of them** -- a release
  has every feature, and `scripts/package.sh` refuses to configure if one is
  missing (`ORBIS_REQUIRE_ALL_FEATURES`) -- plus `ninja-build`, `dpkg-dev`
  (`dpkg-shlibdeps`), `desktop-file-utils` (`desktop-file-validate`), `shared-mime-info`
  (`update-mime-database`) and `xz-utils`.

## 2. Get `main` ready

1. Everything for the release is committed on `main`, the tree is clean
   (`git status`), and the last commits follow Conventional Commits: only
   `feat` / `fix` / `perf` / `refactor` / `BREAKING CHANGE` commits appear
   in the changelog.
2. The issue list: no open **high**-severity issue that the release would
   ship with, unless you decide it can go out (then say so in the release
   notes).
3. The user manual (`docs/manual/`) matches the app: new menus, panels,
   shortcuts and dependencies are described.
4. The CI and GPU workflows are green on `main`'s last commit
   (`gh run list --branch main`).
5. If the `apt` dependencies changed since the last release (a new library,
   a new major version of Qt / FFmpeg / OpenCV / ONNX Runtime), check the
   package list in `docs/manual/getting-started.md` (step 3, option B)
   against the `.deb`'s `Depends`, and fix the guide first. `package.sh`
   fails when the two differ, so step 4's dry run finds it before the tag:
   Debian Testing also renames a library's package when nothing changed
   here.
6. If a third-party component was added, removed or updated (a library,
   a bundled one like ncnn, a model, icons), update `THIRD_PARTY.md` and
   its license text (`packaging/licenses/`, or the model's folder);
   `scripts/package.sh` checks that the listed license files are packaged.
   For the AppImage, a library it bundles that is new, or at a new upstream
   version, needs its row in `packaging/appimage/licenses.tsv` reviewed
   first (the file's header says how), its upstream notices fetched
   (`scripts/upstream_notices.py --update appimage <package>`, then read
   the diff), then `scripts/third_party_tables.sh --update` for
   `THIRD_PARTY.md`'s table.
   `package.sh --target appimage` stops until both are done, so try it
   before tagging (step 4) when Debian 13 or the bundle changed. The same
   for the Windows zip, with `packaging/windows/licenses.tsv` (and
   `upstream_notices.py --update windows` for a row with notices): a DLL from
   a new MSYS2 package or upstream version (after `windows_sysroot.py
   --update`), or a new MinGW-w64 runtime in Debian testing, and
   `package.sh --target windows` stops.

## 3. Bump the version and tag

Preview the version and changelog section first. It changes nothing:

```sh
cz bump --dry-run
```

The version comes from the commits since the last tag. While the major
version is 0 (`major_version_zero` in `.cz.toml`), a `feat` raises the
minor version (0.1.0 → 0.2.0), a `fix` / `perf` the patch version
(0.1.0 → 0.1.1), and a `BREAKING CHANGE` the minor version too.

If the preview looks right, bump for real:

```sh
cz bump
```

This sets the version in `.cz.toml` and in `project(orbis-reframe VERSION …)`
in `CMakeLists.txt`, writes `CHANGELOG.md`, makes a commit
`bump: version X → Y` and tags it `vY` (an annotated tag, `annotated_tag` in
`.cz.toml`, so `git push --follow-tags` takes it along). Don't edit any of
these by hand. Nothing is pushed yet, so it can still be undone (step 7).

## 4. Optional: try the packages before pushing the tag

Once the tag is pushed it stays (step 7), so when the release changes the
packaging or the dependencies, try the packages first, while the bump can
still be undone. Either of:

- **The workflow's dry run**, on `main` before the bump (no tag needed):
  `gh workflow run release.yml`, then `gh run watch`. It builds and checks
  all three targets' packages like a real run and keeps them as workflow
  artifacts (Actions ▸ the run ▸ Artifacts), but makes no release. The
  version is a dev one (`Y+N.gabc1234`). Run on a tag (`--ref vX.Y.Z`) it
  checks the tag's version too, and still makes no release: only the tag's
  push drafts one.
- **By hand on this machine**, on the bump commit, with the GPU test:

  ```sh
  ./scripts/package.sh                         # dist/debian-testing/
  ./scripts/package.sh --target debian-13      # in a debian:trixie container
  ./scripts/package.sh --target ubuntu-26.04   # in an ubuntu:26.04 container
  ./scripts/package.sh --target appimage       # in a debian:trixie container
  ./scripts/package.sh --target windows        # cross-compiled on this machine
  scripts/release_test.sh --target debian-testing   # and the other two, then appimage
  ```

  `package.sh` builds from scratch in `build-package/<target>/` (Release,
  all features, no source-tree fallback, `-ffile-prefix-map`), runs
  `ctest`, makes the packages with CPack, adds the source archive and
  `SHA256SUMS` in `dist/<target>/` (replaced each run), and checks the
  unpacked tarball: the launcher, `--version`, that every library is found
  and ncnn comes from the package, that no source-tree or `$HOME` path is
  left, the models, the shipped LUT, the license files, the desktop entry and the file types (`.orp`,
  `.insv`). It ends with
  `== done`, or with `FAIL` lines and a non-zero exit. It refuses
  uncommitted changes unless given `--allow-dirty` (for testing only).

## 5. Push: the workflow makes the draft

```sh
git push origin main --follow-tags
gh run watch        # pick the "Release" run for vY
```

The tag starts the release workflow. Per target, in a clean container of
that release: it checks that the tag is the version in `.cz.toml` and
`CMakeLists.txt`, runs `scripts/package.sh` (all of step 4's checks), then
installs the `.deb` in a fresh container (apt finds every dependency, every
library resolves, `--version` is right). The AppImage is built on the
runner itself, as by hand (`package.sh` needs podman there for the runtime
and starts its own `debian:trixie` container), with our FFmpeg and the
runtime cached between runs, then checked in bare `debian:trixie` and
`ubuntu:26.04` containers with only the libraries it takes from the system.
The Windows zip is built in a `debian:testing` container with the CI's
cached Windows libraries (fetched and built anew, ~20 minutes more, when
the cache has none for them), its tests and the packed zip's checks under
Wine, next to it the archive of the sources it hosts (fetched from MSYS2
and checked against its signatures). Then it makes a draft release `vY`
with the 13 files, one `SHA256SUMS` made of the targets' own (each checked
first), their build provenance (`gh attestation verify <file> --repo
Schabo/orbis-reframe`) and the version's section of `CHANGELOG.md` as
notes. About 20 minutes.

If a job fails for a passing reason (a mirror or download hiccup), re-run
the failed jobs: `gh run rerun <run id> --failed`. If the draft was already
made, delete it first (`gh release delete vY`; the tag stays).

In the run's log, check the "Build the packages" step of each target (and
"Build the AppImage", "Build the zip"): the
first line says `== orbis-reframe Y (<target>)`, **exactly the new
version**, and the printed `Depends:` has nothing unexpected -- in
particular no `qt6-base-private-abi` (from Qt's private-ABI classes; it
would make the `.deb` uninstallable after a Qt update, see
`docs/dev-environment.md`). The Debian 13 `Version:` ends in `~deb13`,
Ubuntu 26.04's in `~ubuntu26.04`.

## 6. Test the draft's packages on the GPU machine

GitHub's runners have no GPU and start nothing, so the GUI and the GPU are
tested here, on the files that will be published:

```sh
scripts/fetch_release.sh vY                  # the draft's files -> dist/<target>/
scripts/release_test.sh                      # tests dist/debian-testing/; ~5 minutes
scripts/release_test.sh --target debian-13   # tests dist/debian-13/
scripts/release_test.sh --target ubuntu-26.04   # tests dist/ubuntu-26.04/
```

`release_test.sh` runs in clean containers of the target's release
(`debian:testing`, `debian:trixie`, `ubuntu:26.04`) that use this machine's
NVIDIA GPU and driver (podman + the NVIDIA Container Toolkit,
`docs/dev-environment.md`).

A distribution built on a target, such as Linux Mint on Ubuntu, has no
build of its own. `--image` runs a target's test in that distribution's
image instead, e.g. `--target ubuntu-26.04 --image
docker.io/linuxmintd/mint23-amd64` once Linux Mint 23 is out (its
development image's repository is gone). Results then go to
`tmp/release-test/<version>/<target>-on-<image>/`.

- **Clean install**, per package: the `.deb` with apt, the tarball with the
  target's `apt` line from the install guide (option B) -- every library found,
  `--version` right. This is also the check that the guide's package list
  is complete.
- **GUI test**, per package: the smoke test (`tests/release/gpu_smoke.sh
  --sound`, the same one the GPU workflow runs on the dev build) on the
  installed app, on a headless Sway with PipeWire: opens 10 s of a clip from
  `sample_footage/` (`tests/release/smoke.orp`), plays it with "Voice only"
  (frames arrive and are drawn, the viewport shows a picture, ONNX Runtime
  loads, sound reaches the output), Track subject, Scan clip, File ▸ Export
  flat video (HEVC, 1920x1080, with audio, both streams as long as the
  timeline, a picture in its middle frame), saves, goes to the project
  library and back and to another workspace and back (the viewport must draw
  again after each), quits. The app is driven by
  `tests/release/gpu_smoke.steps`, by key, action and button names -- no
  screen positions -- and every step has to work, also one that measures
  nothing of its own (a key, a click).
- **Dev test**: the source archive builds with Debian's `-dev` packages,
  `ctest` passes, the headless GPU tools run (`tests/release/gpu_tools.sh`).

It prints one line per check, with the measured values, and ends with "all
checks passed", or exits non-zero naming the failures. Logs, the saved
project, the export and the viewport's grabs are in
`tmp/release-test/<version>/<target>/` (per package: `app.log`,
`results.txt`); a step that failed is named in the `quit` check and left a
`fail-<line>.png` of the window or the dialog that was up, `<line>` being
its line in `steps.txt` there.

Then the AppImage, after the Debian Testing run (its export is compared
with that one's):

```sh
scripts/release_test.sh --target appimage    # tests dist/appimage/; ~25 minutes
```

It runs in Debian 13, Ubuntu 26.04, Fedora, Arch and openSUSE Tumbleweed
(the latter three from their current images), results in
`tmp/release-test/<version>/appimage/<distro>/`:

- **Bare images** of Fedora, Arch and Tumbleweed with only the libraries
  the AppImage takes from the system (`tests/release/appimage_bare.sh`;
  the release workflow did Debian 13 and Ubuntu 26.04): every bundled
  library found, `--version` right. On Fedora, glvnd's `libOpenGL` and
  `libGLX` come from the AppImage's fallback (the line says which).
- **GUI test** in each: the same smoke test as for the packages, with the
  AppImage started as it is (extracted, as a container has no FUSE).
- **The export** of each against the Debian Testing `.deb`'s, our FFmpeg
  against Debian's: the same video stream (the same NVENC encode). The audio
  is FFmpeg's own AAC encode: the same stream when the AppImage bundles the
  FFmpeg version Debian Testing has; with another version (our pin ahead of
  or behind Debian's, e.g. after a security release) the same codec, rate,
  channels and packets and a signal-to-distortion ratio of 40 dB at least
  -- the line names both versions and the ratio. And the exports of all
  five distributions are the same.

Also check `Maintainer:` in `dpkg-deb --field dist/*/*.deb`
(`CPACK_PACKAGE_CONTACT` in `cmake/Packaging.cmake`).

Not covered: Debian 13's own NVIDIA driver (550; the containers use this
machine's), which doesn't support RTX 50-series cards anyway. Also not
covered, so check by hand on the real desktop, with the Debian Testing packages from
`dist/debian-testing/`, never with the dev build -- briefly, unless the release changed
something there:

- [ ] `.deb`: `sudo apt install ./dist/debian-testing/orbis-reframe_*_amd64.deb`; the menu
      entry shows the name and icon, and starting from the menu works;
      `sudo apt remove orbis-reframe` afterwards.
- [ ] **Help ▸ About**: the version, and the diagnostics list GPU video
      decode, NVENC and all models as found.
- [ ] Playback sounds right on the real speakers; dragging looks around.
- [ ] GNOME or KDE (the reference desktop is Sway), drag and drop of a clip
      from the file manager.
- [ ] **The AppImage**, on Sway and on **GNOME** (KDE if at hand):
      `chmod +x` and start `dist/appimage/orbis-reframe-*-x86_64.AppImage`
      from the file manager or a terminal (it mounts through FUSE here,
      unlike in the containers); open a clip, play it with sound, export.
      On GNOME, Qt draws the window's title bar itself, with the decoration
      plugin from inside the AppImage: it shows, it moves and resizes the
      window, its buttons work. The file dialog (through the portal) opens.

**The Windows zip**, `dist/windows/orbis-reframe-Y-windows-x86_64.zip`
from `fetch_release.sh`, by hand on a Windows PC with an NVIDIA card
(nothing tests it there automatically: the workflow ran its tests and
`--version` under Wine, without a window or a GPU). Unpack it into a new
folder, with no settings from a test build in
`%APPDATA%\orbis-reframe\` (rename the folder for the test):

- [ ] It starts (SmartScreen's *More info ▸ Run anyway* the first time:
      it isn't signed), **Help ▸ About** shows the version, Vulkan video
      decode, NVENC and all models as found.
- [ ] Open an X5 clip by drag and drop from Explorer: it plays smoothly
      with sound; dragging looks around.
- [ ] Track subject, Scan clip, and an export (HEVC, 1920x1080, with
      audio) that plays in the Windows player.
- [ ] Save the project in a folder with non-ASCII letters, close, open it
      again.

## 7. If something is wrong

**Before the tag is pushed**, the bump can be undone and redone. These
two commands throw away the bump commit and its tag; make sure HEAD is
the bump commit (`git log -1` shows `bump: version …`) first:

```sh
git tag -d vY
git reset --hard HEAD~1
```

Then fix the problem (normal commits), and go back to step 3.

**After the tag is pushed**, never move or delete it: others may have
fetched it. Delete the draft (`gh release delete vY`), fix the problem and
make a new patch release (Y+0.0.1) with the steps above; vY stays an
unreleased tag. Releases are immutable (a repository setting): once
published, a release's files and tag can't be changed or deleted. If a
published file is broken, make the patch release and add a warning to the
old release's notes pointing to it.

## 8. Publish

Check the draft on GitHub (Releases ▸ vY): all 13 files, the notes.
Add anything the notes are missing (known issues, changed dependencies),
then publish it there or with `gh release edit vY --draft=false`.
Publishing locks its files and tag for good.

Above the CHANGELOG section (its first `### ` heading), write the
**highlights**: a few sentences on what the release brings for users. They
are the release's announcement: publishing starts
`.github/workflows/announce.yml`, which posts them to the Discord server's
announcement channel with links to the AppImage and the `.deb`s and how
many features and fixes the full notes list. Without highlights the post
is only those links and counts. The webhook is the repository secret
`DISCORD_RELEASE_WEBHOOK` (`gh secret set DISCORD_RELEASE_WEBHOOK`, the URL
as Discord gives it); the variable `DISCORD_RELEASE_ROLE`, a role id, makes
the post mention that role. Check that the post arrived
(`gh run list --workflow announce.yml`); if it failed, fix the cause and
`gh run rerun <run id>`.

At the end of the notes, below the CHANGELOG section, add `### Known issues`
when the release ships with any, then `### Contributors`: everyone outside
the maintainer whose work is in the release, tagged by GitHub login
(`@name`), with what they did and links to their pull requests and to the
issues they reported that the release acts on. Find them with
`git log vX..vY --format='%an <%ae>'` (and the `Co-authored-by` trailers),
the pull requests merged since the last release (`gh pr list --state merged
--search "merged:>DATE"`), and the issues closed since then. Credit people
only, not AI tools named in trailers. These headings come after the
highlights, so the announcement leaves them out and doesn't count them as
features or fixes.

## 9. Afterwards

- Close the issues and milestones the release finished, and note what was
  tested and anything that came up.
- README / project page (`site/`): if they mention the latest version or
  "not published yet", update them. The page describes the released
  version only: add what the release brought to its *What it does* cards
  where it's worth a mention (the README lists features as they land on
  `main`). A camera that is on `main` before its release shows in the
  page's and the README's *Supported cameras* tables as *Next release*:
  give it its status (`Experimental` or `Supported`) and drop "from the
  next release" from its notes. A new manual chapter the page should link
  to (such as *Supported cameras*, under the page's camera table) is linked
  only now: the page is published with the release's manual, and a link to
  a chapter that manual doesn't have fails the site's link check. A push
  to `main` that changes `site/`
  publishes the page to <https://schabo.github.io/orbis-reframe/>
  (`.github/workflows/pages.yml`).
- The manual on the site: publishing the release starts
  `.github/workflows/pages.yml`, which publishes the site again with vY's
  manual (`gh run list --workflow pages.yml`: a run for the release, then
  one on `main`). Check that
  <https://schabo.github.io/orbis-reframe/manual/> says vY at the top.
- From the next commit on, builds call themselves `Y+1.gabc1234`, so a
  dev build is never mistaken for the release.
- Keep a copy of the Debian sources the AppImage links, in case
  snapshot.debian.org loses them while the release is offered:

  ```sh
  scripts/archive_appimage_sources.sh dist/appimage/orbis-reframe-Y-appimage-sources.tar <archive folder>
  scripts/archive_appimage_sources.sh dist/windows/orbis-reframe-Y-windows-sources.tar <archive folder>
  ```

  (the second: the Windows zip's MinGW-w64 runtime and the GCC it's built
  from);

  It downloads each linked source package version into
  `<archive folder>/<package>/<version>/`, checked against snapshot's
  hashes; versions an earlier release already stored are kept, so a release
  usually adds little. FFmpeg's, the runtime's and MSYS2's source packages
  are on the release itself, in those two archives. If snapshot.debian.org ever goes away, host the sources the
  published AppImages link from this copy, on a release of their own, and
  point the old releases' notes to it: published releases can't take new
  files, nor lose their AppImage.

## Between releases: the AppImage's libraries

The AppImage carries its own libraries, so their security fixes reach users
only through a new release. Every Monday the workflow
`.github/workflows/appimage-updates.yml` (also by hand: `gh workflow run
appimage-updates.yml`) reads the latest release's
`usr/share/doc/orbis-reframe/bundled.txt` and runs
`scripts/check_appimage_updates.sh` on it in `debian:trixie`. It fails when
Debian 13's security archive has a newer version of a bundled package or
FFmpeg has a newer point release of the bundled series, and lists newer
versions that aren't security fixes without failing. GitHub mails the
failure. Then make a patch release with the steps above (a `fix(build)`
commit, e.g. FFmpeg's new version in `scripts/build_ffmpeg.sh`, or an empty
one naming the Debian update); don't rebuild the old version.
