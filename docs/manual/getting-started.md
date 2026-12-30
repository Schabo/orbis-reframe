# Getting started

This page covers what your computer needs, which packages to install, and how
to start orbis-reframe and open your first clip. On Windows, start with
[Windows](windows.md) instead.

orbis-reframe is a video editor for 360° camera footage. It opens the
camera's own files directly, from Insta360, Antigravity, DJI and GoPro: you
don't need the camera maker's software. Which cameras work, and what to
know about each one's files, is in [Supported cameras](cameras.md).

> **Early software.** orbis-reframe has been built and tested on one computer
> so far (Debian Testing, an NVIDIA RTX 5070, the Sway desktop; the Debian 13
> and Ubuntu 26.04 builds in containers of those systems on that computer,
> the AppImage in containers of Debian 13, Ubuntu 26.04, Fedora 44, Arch and
> openSUSE Tumbleweed).
> Setups users have confirmed are listed under
> [Confirmed working](../../README.md#confirmed-working) in the README.
> Others that meet the requirements below should work but haven't been
> tried.

## 1. Check your computer

| | Needed |
|---|---|
| **Operating system** | Linux, 64-bit (x86_64). On **Debian 13** ("trixie"), **Debian Testing** and **Ubuntu 26.04 LTS** there's a package for each, built on the library versions of its own release (Debian 13: Qt 6.8, FFmpeg 7.1; Testing: Qt 6.10, FFmpeg 9; Ubuntu 26.04: Qt 6.10, FFmpeg 8); download the one for your system. None of them starts on older releases, such as Ubuntu 24.04, whose versions differ (the AppImage does, below). To see which system you have: `grep -E '^(ID\|VERSION_ID)=' /etc/os-release` prints `ID=debian` and `VERSION_ID="13"` on Debian 13, `ID=debian` and no `VERSION_ID` on Testing, and `ID=ubuntu` and `VERSION_ID="26.04"` on Ubuntu 26.04. **Other distributions** (Fedora, Arch, openSUSE Tumbleweed, ...): the **AppImage**, which brings its own libraries and runs where the system's C library is version 2.39 or newer (`ldd --version` prints it on its first line); it's tested from version 2.41 on (step 3, option C). |
| **Desktop session** | **Wayland**: Sway, GNOME, KDE Plasma or another Wayland desktop. An X11 session doesn't work: orbis-reframe exits at startup instead of falling back to X11. |
| **Graphics card** | A card with **Vulkan**, and video decoding on the card: Vulkan video, or VA-API on AMD and Intel. Export uses the card's hardware encoder: NVENC on NVIDIA, VAAPI or Vulkan video on AMD and Intel. **NVIDIA** with the proprietary driver is what orbis-reframe is tested on (an RTX 5070, driver 595); other NVIDIA cards from the GTX 16 / RTX 20 series onwards should work. **AMD** and **Intel** use the open-source drivers that come with the system, and are supported best-effort: a contributor has tested playback and export on an AMD Radeon 8060S (Mesa 26.2); other AMD cards haven't been tried. Users with Intel's integrated graphics (Iris Xe, HD Graphics 620) report that orbis-reframe runs, but plays slower than real time even from the camera's preview files, pausing with *Buffering…*; exporting works on Iris Xe. Intel Arc cards haven't been tried. If something doesn't work on yours, please [report it](#if-it-doesnt-start). |
| **Graphics memory** | **6 GB** or more on the graphics card for projects of 8K clips (Insta360 X5); 8 GB or more is better. Each 8K clip that's open needs about 1 GB. orbis-reframe keeps as many of a project's clips ready as the card has room for, so that cuts between them play smoothly, and gives the memory back when it runs short: when other programs take more, or when you export. On 4 GB, projects of 8K clips still play and export, but a cut to another clip takes a moment (*Buffering…*) and the background measurements of new clips take longer. The desktop and other programs, such as a web browser, also use graphics memory. With too little, the viewport may not show the picture, or clips decode on the processor and play slowly; orbis-reframe says which (see [If it doesn't start](#if-it-doesnt-start)). |
| **Memory** | 16 GB RAM or more. 8K clips are large. |
| **Sound** | PipeWire (with `pipewire-pulse`) or PulseAudio. This is the default on current desktops. |

To check your session and graphics card, run these in a terminal:

```sh
echo $XDG_SESSION_TYPE          # should print: wayland
vulkaninfo --summary | grep deviceName   # should name your graphics card
vulkaninfo | grep video_decode_h265      # should print VK_KHR_video_decode_h265
vulkaninfo | grep -B4 HEAP_DEVICE_LOCAL | grep size   # each device's memory, in the order above
```

`vulkaninfo` comes from the `vulkan-tools` package. If the second command
names only `llvmpipe`, Vulkan runs on the processor: the driver for the
card is missing (step 2).

## 2. Install the graphics driver

If `vulkaninfo` above showed your card, the driver is installed. With an
NVIDIA card, check that the export encoder is installed too
(`libnvidia-encode1`, below), then go on to step 3. With AMD or Intel, see
[AMD and Intel](#amd-and-intel).

The commands below are for Debian and Ubuntu. On other distributions,
install the driver as your distribution's documentation says; orbis-reframe
needs the same parts: the Vulkan driver, and for export NVIDIA's encoder
library (NVENC) or Mesa's VA-API driver.

### NVIDIA

On Debian, the driver is in the `non-free` section. Enable `contrib`,
`non-free` and `non-free-firmware` in your apt sources (see the Debian wiki's
[NvidiaGraphicsDrivers](https://wiki.debian.org/NvidiaGraphicsDrivers) page),
then:

```sh
sudo apt update
sudo apt install nvidia-driver nvidia-vulkan-icd libnvidia-encode1
```

- `nvidia-driver` is the driver itself.
- `nvidia-vulkan-icd` lets Vulkan programs use the card. Without it,
  orbis-reframe can't show video.
- `libnvidia-encode1` is the hardware encoder (NVENC) used by
  **File ▸ Export flat video…**. Without it, export fails.

Restart the computer after installing the driver.

If you installed the driver from NVIDIA's website instead, its installer
already includes Vulkan and NVENC.

**Debian 13 and RTX 50-series cards:** Debian 13's driver packages are
version 550 (also in `trixie-backports`), which doesn't support RTX 50-series
cards (RTX 5060, 5070, 5080, 5090). For those, install a newer driver from
NVIDIA instead, either their installer or their apt repository for Debian.
Older cards work with Debian's 550 driver.

**Ubuntu 26.04:** open **Software & Updates ▸ Additional Drivers** and choose
the newest *NVIDIA driver metapackage* marked *proprietary*, or run:

```sh
sudo ubuntu-drivers install
```

Ubuntu's `nvidia-driver-<version>` packages already include Vulkan and the
hardware encoder (NVENC). Restart the computer afterwards.

### AMD and Intel

AMD and Intel cards use open-source drivers that come with the system, but
the video driver (VA-API) often isn't installed by default. Make sure the
Vulkan and video drivers are installed. On **AMD**:

```sh
sudo apt install mesa-vulkan-drivers mesa-va-drivers vainfo vulkan-tools
```

On **Intel**:

```sh
sudo apt install mesa-vulkan-drivers intel-media-va-driver vainfo vulkan-tools
```

- `mesa-vulkan-drivers` lets Vulkan programs use the card (RADV for AMD,
  ANV for Intel). Without it, orbis-reframe can't show video.
- `mesa-va-drivers` (AMD) and `intel-media-va-driver` (Intel, from the
  5th-generation Core processors on) are the card's hardware video decoder
  and encoder (VA-API): the encoder for **File ▸ Export flat video…**, the
  decoder when Vulkan video can't decode a clip. On Ubuntu 26.04
  `mesa-va-drivers` is part of `mesa-libgallium`, which apt picks for you.
  Mesa's VA-API driver doesn't drive Intel cards: on Intel, without
  `intel-media-va-driver` there is no VA-API at all.
- Debian and Ubuntu also have `intel-media-va-driver-non-free`: the same
  Intel driver with Intel's closed-source parts, which some older Intel
  graphics need for encoding. If `vainfo` lists no encoding lines (below)
  with `intel-media-va-driver`, install that one instead (on Debian it's in
  the `non-free` section, on Ubuntu in `multiverse`).

To check that the card can encode, run `vainfo`: it should list
`VAEntrypointEncSlice` or `VAEntrypointEncSliceLP` lines for
`VAProfileHEVCMain` or `VAProfileH264…`. If it doesn't, orbis-reframe tries
Vulkan video encoding instead, which newer Mesa versions have on some cards.

On **Intel**, the encoder can keep to the export's bitrate only when the
graphics card's *HuC* firmware is loaded. Without it, orbis-reframe exports
at constant quality instead: the picture is as good, but the file is as
large as the picture needs rather than the size the Export dialog
estimated, and the export's finished message says so (see
[Exporting the video](projects-and-export.md#exporting-the-video)). To check, run
`sudo dmesg | grep -i huc`: a loaded HuC is reported as *authenticated*. If
it's disabled, and the computer has an 11th-generation Intel Core processor
or older, add `i915.enable_guc=2` to the kernel's command line. On Ubuntu
and Debian, open `/etc/default/grub` as root, add it inside the quotes of
`GRUB_CMDLINE_LINUX_DEFAULT`, run `sudo update-grub` and restart.

Vulkan video decoding is fairly new in Mesa, and not every card has it
(Intel's integrated graphics before the Arc generation, for example), so
the newer the system's Mesa, the better: Debian 13 has Mesa 25.0, Ubuntu
26.04 Mesa 26.0, and Debian Testing the newest. Where Vulkan video can't
decode a clip, orbis-reframe decodes it with the card's VA-API driver
instead. That plays slower than Vulkan video, as each frame is copied
through the computer's memory, but takes the decoding off the processor.
`vainfo` shows what the driver decodes: `VAEntrypointVLD` lines for
`VAProfileHEVCMain` (and `VAProfileHEVCMain10` for 10-bit clips such as
I-Log) or `VAProfileH264High`. On Fedora, Mesa's VA-API driver decodes
H.265 only from `mesa-va-drivers-freeworld` (RPM Fusion). With neither,
orbis-reframe still runs, but decodes on the processor (see
[If it doesn't start](#if-it-doesnt-start)); **Help ▸ About orbis-reframe**
lists what the card decodes with Vulkan video, and with VA-API where Vulkan
video falls short.

### Laptops with two graphics cards

Many laptops have a graphics chip in the processor, which runs the desktop,
and a second, dedicated card (NVIDIA or AMD). Install the driver for the
dedicated card as above; Mesa's driver for the built-in chip is already
there. orbis-reframe picks the card itself: the one that can decode video,
and the dedicated one when both can. It runs on that card even when the
desktop runs on the other. **Help ▸ About** shows which one it uses
(*Decode and stitch on*) and lists the others.

To pick the card yourself, use **View ▸ Graphics card**
([The main window](main-window.md#menus)); it applies from the next start.
To pick it for one run, start orbis-reframe with the variable your system
uses for it, and orbis-reframe then takes the first card Vulkan lists:
`DRI_PRIME=1 orbis-reframe` (Mesa: the other card, `DRI_PRIME=0` the
built-in one), or for an NVIDIA card
`__NV_PRIME_RENDER_OFFLOAD=1 __VK_LAYER_NV_optimus=NVIDIA_only orbis-reframe`.
Desktops that offer *Launch using Dedicated Graphics Card* in the
application menu set these for you.

## 3. Install orbis-reframe

Download orbis-reframe from the [releases
page](https://github.com/Schabo/orbis-reframe/releases). There's a build for
Debian 13, one for Debian Testing and one for Ubuntu 26.04 (step 1), and each
comes in two forms.
Both forms contain the same program and use the system's own Qt, FFmpeg,
Vulkan and OpenCV libraries. For other distributions there's the AppImage
([option C](#option-c-the-appimage)), one file for all of them.

| | Debian 13 | Debian Testing | Ubuntu 26.04 |
|---|---|---|---|
| Debian package | `orbis-reframe_<version>.deb13_amd64.deb` | `orbis-reframe_<version>_amd64.deb` | `orbis-reframe_<version>.ubuntu26.04_amd64.deb` |
| Archive | `orbis-reframe-<version>-debian-13-x86_64.tar.xz` | `orbis-reframe-<version>-debian-testing-x86_64.tar.xz` | `orbis-reframe-<version>-ubuntu-26.04-x86_64.tar.xz` |

- The **`.deb`** is a Debian package. apt installs the libraries it needs,
  it adds orbis-reframe to your desktop's application menu, and your file
  manager then opens `.orp` and `.insv` files with it. Use this
  one unless you can't install packages.
- The **archive** (tarball) unpacks anywhere, without root. You install the
  libraries yourself.

In the commands below, `<target>` is `debian-13`, `debian-testing` or `ubuntu-26.04`, and
`<version>` the version you downloaded.

The release's `SHA256SUMS` file lists a checksum for each file. To check
that the download is complete, download `SHA256SUMS` into the folder with
your file and run `sha256sum -c --ignore-missing SHA256SUMS` there. It
should print your file's name and `OK`.

For releases after 0.1.0, GitHub also signs each release, so you can check
that a file really comes from it. With the
[GitHub CLI](https://cli.github.com/) installed, run
`gh release verify-asset -R Schabo/orbis-reframe v<version> <file>`.
From 0.2.0 on, the packages and archives were built by GitHub from the
release's source code, and
`gh attestation verify <file> -R Schabo/orbis-reframe` shows which commit
and which build.

### Option A: the `.deb` package

```sh
sudo apt install ./orbis-reframe_<version>.deb13_amd64.deb    # Debian 13
sudo apt install ./orbis-reframe_<version>_amd64.deb          # Debian Testing
sudo apt install ./orbis-reframe_<version>.ubuntu26.04_amd64.deb   # Ubuntu 26.04
```

Keep the `./`: it tells apt to install the file instead of looking for a
package by that name. apt also installs every library orbis-reframe needs.
It doesn't install the graphics driver (step 2): an NVIDIA driver installed
from NVIDIA's website would conflict with Debian's driver packages.

To remove it again: `sudo apt remove orbis-reframe`.

### Option B: the tarball

First install the libraries.

On Debian 13, use this command:

```sh
sudo apt install \
    libqt6core6t64 libqt6gui6 libqt6widgets6 qt6-wayland qt6-svg-plugins \
    libpulse0 \
    libvulkan1 libva2 \
    libavcodec61 libavformat61 libavutil59 libavfilter10 libswscale8 libswresample5 \
    libopencv-core410 libopencv-imgproc410 libopencv-video410 \
    libopencv-calib3d410 libopencv-contrib410 \
    libonnxruntime1.21 libgomp1
```

On Debian Testing, use this command:

```sh
sudo apt install \
    libqt6core6t64 libqt6gui6 libqt6widgets6 qt6-wayland qt6-svg-plugins \
    libpulse0 \
    libvulkan1 libva2 \
    libavcodec63 libavformat63 libavutil61 libavfilter12 libswscale10 libswresample7 \
    libopencv-core410 libopencv-imgproc410 libopencv-video410 \
    libopencv-calib3d410 libopencv-contrib410 \
    libonnxruntime1.32 libgomp1
```

On Ubuntu 26.04, use this command:

```sh
sudo apt install \
    libqt6core6t64 libqt6gui6 libqt6widgets6 qt6-wayland qt6-svg-plugins \
    libpulse0 \
    libvulkan1 libva2 \
    libavcodec62 libavformat62 libavutil60 libavfilter11 libswscale9 libswresample6 \
    libopencv-core410 libopencv-imgproc410 libopencv-video410 \
    libopencv-calib3d410 libopencv-contrib410 \
    libonnxruntime1.23 libgomp1
```

What each group is for:

| Packages | Used for |
|---|---|
| `libqt6core6t64`, `libqt6gui6`, `libqt6widgets6` | The user interface (Qt 6). |
| `qt6-wayland` | Lets Qt open a window on a Wayland desktop. Without it orbis-reframe exits at startup with *"Could not load the Qt platform plugin "wayland""*. |
| `qt6-svg-plugins` | Draws the toolbar and sidebar icons. Without it the buttons show no icons. |
| `libpulse0` | Sound during playback, through PipeWire (`pipewire-pulse`) or PulseAudio. Usually installed already. Without it orbis-reframe plays without sound. |
| `libvulkan1` | Talks to the graphics card. |
| `libva2` | Asks the card's VA-API driver what it decodes, for clips its Vulkan video can't. Installed with FFmpeg already. |
| `libavcodec61` … `libswresample5` (Debian 13), `libavcodec63` … `libswresample7` (Testing), `libavcodec62` … `libswresample6` (Ubuntu 26.04) | FFmpeg: reading the video files, audio, and encoding the export. |
| `libopencv-*` | **Track subject** (Reframe section) and the privacy blur. |
| `libonnxruntime1.21` (Debian 13), `libonnxruntime1.32` (Testing), `libonnxruntime1.23` (Ubuntu 26.04) | The **Voice only** and **Voice + ambience** noise reduction modes (Audio tab). The app starts without it, but those two modes say they can't load ONNX Runtime. |
| `libgomp1` | Used by the privacy blur's plate scan. Usually installed already. |

If apt can't find a package name, your distribution has a different version
of that library: check that you downloaded the build for your system
(step 1). On other distributions orbis-reframe won't run (see step 1).

Then unpack the archive into a folder of your choice, for example
`~/Applications`:

```sh
mkdir -p ~/Applications
tar -xf orbis-reframe-<version>-<target>-x86_64.tar.xz -C ~/Applications
```

This creates a folder `orbis-reframe-<version>-<target>-x86_64`. Keep
everything in it together. Besides the program (in `bin/`) it contains a
library it needs (in `lib/`) and the AI models that subject tracking, the
privacy blur and voice noise reduction use (in `share/`).

To check that no library is missing, run:

```sh
cd ~/Applications/orbis-reframe-<version>-<target>-x86_64
ldd bin/orbis-reframe | grep "not found"
```

No output means every library was found. Each line it does print is a
missing library. Find the package for it with
`apt-file search <library name>` (from the `apt-file` package) and install
it.

To remove the tarball version, delete its folder.

### Option C: the AppImage

Each release also has `orbis-reframe-<version>-x86_64.AppImage`: one file
that runs on any 64-bit distribution whose C library (glibc) is version 2.39
or newer. It's tested on those with 2.41 or newer: Debian 13, Ubuntu 26.04,
Fedora 42 and newer, Arch and openSUSE Tumbleweed. Older ones that have 2.39
or 2.40, such as Ubuntu 24.04 LTS, Fedora 40 and 41 or Red Hat Enterprise
Linux 10, meet what it needs, but nobody tests it there. It works on Debian
13 and Ubuntu 26.04 too, but there the `.deb` fits in better.

The AppImage carries the libraries that differ between distributions: Qt,
FFmpeg, OpenCV, ONNX Runtime and what they need. It takes from your system
only the C and C++ libraries, the graphics driver (step 2), the Vulkan
loader, the OpenGL / EGL libraries, fonts (fontconfig, freetype, harfbuzz),
`libX11`, `libwayland-client` and the sound server's client library (for
sound). Every desktop installation has these.

Make the file executable and start it:

```sh
chmod +x orbis-reframe-<version>-x86_64.AppImage
./orbis-reframe-<version>-x86_64.AppImage
```

(or set *Allow executing file as program* in the file's properties in your
file manager, then double-click it). Keep it wherever you like, for example
in `~/Applications`.

The AppImage mounts itself with FUSE, which needs the `fusermount3` program
from the `fuse3` package. Desktop installations usually have it. If it's
missing, the AppImage says *"No suitable fusermount binary found"*: install
`fuse3` (`sudo apt install fuse3`, `sudo dnf install fuse3`, `sudo pacman
-S fuse3`, `sudo zypper install fuse3`), or start it with
`--appimage-extract-and-run`, which unpacks it into a temporary folder
each time instead.

On its own the AppImage doesn't appear in the application menu and doesn't
register itself with the file manager. A tool such as
[Gear Lever](https://flathub.org/apps/it.mijorus.gearlever) (GNOME) or
[AppImageLauncher](https://github.com/TheAssassin/AppImageLauncher) adds it
to the menu, and can check for a new version and download it (the AppImage
tells them where its releases are; orbis-reframe itself never goes online to
check). Without one, download the new version from the
releases page as before.

To remove the AppImage, delete the file (and its menu entry, if a tool
added one).

The licences of everything the AppImage contains, and where the source code
of each part is, are inside it: `./orbis-reframe-<version>-x86_64.AppImage
--appimage-extract` unpacks it into `squashfs-root/`, and
`squashfs-root/usr/share/doc/orbis-reframe/` has them (`THIRD_PARTY.md`,
`licenses/`). To run it with a changed version of one of its LGPL
libraries, put that library in place of the one in `squashfs-root/usr/lib/`
and start `squashfs-root/AppRun`.

## 4. Start orbis-reframe

- **`.deb`:** choose **orbis-reframe** in your desktop's application menu,
  or type `orbis-reframe` in a terminal.
- **Tarball:** run the `orbis-reframe` script at the top of the unpacked
  folder:

  ```sh
  ~/Applications/orbis-reframe-<version>-<target>-x86_64/orbis-reframe
  ```

- **AppImage:** run the file, or choose it in the menu if a tool added it
  there (option C). In the commands below, use the AppImage's path in place
  of `orbis-reframe`.

It opens on the **project library**, the list of your projects (empty the
first time). You can also give it a clip or a project file to open straight
away:

```sh
orbis-reframe ~/Videos/VID_20260815_143012_00_012.insv
orbis-reframe ~/Videos/orbis-reframe/my-ride/my-ride.orp
```

With the `.deb` installed, you can also open a project (`.orp`) or a clip
(`.insv`) from your file manager: double-click it, or right-click it and
choose **Open With** > **orbis-reframe**. A clip opens in a new, unsaved
project, as from the command line. If double-clicking an `.insv` file starts a
video player instead (some file managers keep the default you chose for
all videos), choose orbis-reframe as the default for *Insta360 360° video*
in the file manager's *Open With* dialog. The tarball and the AppImage don't
register themselves with the file manager.

`orbis-reframe --version` prints the version without opening a window.

## 5. Open your first clip

1. Copy the `.insv` files from the camera's memory card to your computer.
   Keep the original file names. orbis-reframe only needs the `.insv` files;
   copy the `.lrv` files (low-resolution previews) too if your computer
   plays 8K slowly, to play from them (**View ▸ Play from preview files**).
   (Or have orbis-reframe copy them into the project, once you've made it in
   step 2: see [Copying media into the project](projects-and-export.md#copying-media-into-the-project).)
2. In the project library, click **New project…** (`Ctrl+N`). Give the
   project a name and click **Create**. orbis-reframe makes a folder for it
   in `~/Videos/orbis-reframe`.
3. Choose **Media ▸ Add clip to timeline…** (`Ctrl+Shift+A`) and pick an
   `.insv` file. (Or import a whole folder of clips with **Media ▸ Import
   folder…** and drag them from the **Media** tab on the left onto the
   timeline.)
4. The player bar under the viewport shows *Buffering…* for a moment, and
   the viewport the first frame. Press **Space** (or the play button in the
   player bar) to play. Drag in the viewport to look around.
5. Save your work with **File ▸ Save project** (`Ctrl+S`). The project
   stores your edits and refers to the original clips, so don't move or
   rename the clips after adding them, unless they were copied into the
   project. Next time, open it from the project library.

**Help ▸ Keyboard shortcuts** (`F1`) lists every shortcut, and so does
[Keyboard shortcuts](keyboard-shortcuts.md), with the mouse actions too.
For a tour of the window, go on to [The main window](main-window.md).

## Files orbis-reframe writes

orbis-reframe never changes your original clips. Besides the projects and
exports you save yourself, it only writes:

- Each project's `cache/` folder: audio waveforms, privacy-blur scan
  results and the Media tab's thumbnails, so they don't have to be computed
  again. You can delete it at any time. The waveforms and thumbnails are
  rebuilt by themselves; clips with the privacy blur on have to be scanned
  again.
- Each project's `luts/` and `looks/` folders, with copies of the LUTs its
  clips use, and its `media/` folder, with the video and audio files you had
  [copied into the project](projects-and-export.md#copying-media-into-the-project).
  The project needs these: don't delete them.
- `~/.cache/orbis-reframe/`: what's in `cache/`, for untitled projects and for project
  files from before project folders.
- `<name>.orp.autosave` next to a project file, while it has unsaved
  changes: the autosave recovery file
  ([Autosave](projects-and-export.md#one-folder-per-project)). It's deleted
  when you save or discard the changes.
- `<name>.orp.lock` next to a project file, while the project is open: it
  keeps a second window from opening it
  ([One window per project](projects-and-export.md#one-folder-per-project)).
- `~/.local/share/orbis-reframe/projects.json`: the project library's list
  and the projects folder. Deleting it empties the list (projects in the
  projects folder still show up); no project is deleted.
- `~/.config/orbis-reframe/orbis-reframe.conf`: your settings, such as the
  theme, the window's size and layout, and which startup warnings,
  untested-camera and untested-mode notices you've chosen not to see again.
  Delete it to go back to the defaults.

## If it doesn't start

Start orbis-reframe from a terminal so you can see its messages.

| Message or symptom | Cause and fix |
|---|---|
| `error while loading shared libraries: libXYZ.so…` | A library is missing (tarball only: the `.deb` installs them). Use the `ldd` check from step 3, option B, to find which ones. With the AppImage, it's one of the few libraries it takes from the system (step 3, option C): install the package that has it, e.g. `libharfbuzz.so.0` is in `harfbuzz` or `libharfbuzz0b`. |
| AppImage: *"No suitable fusermount binary found"* or *"Cannot mount AppImage"* | FUSE is missing: install `fuse3`, or start it with `--appimage-extract-and-run` (step 3, option C). |
| AppImage: ``version `GLIBC_2.38' not found`` (or another `GLIBC_2.3x`, `GLIBCXX_3.4.3x` or `CXXABI_1.3.1x`) | The system is older than the AppImage supports (glibc 2.39, step 1). |
| `Could not load the Qt platform plugin "wayland"` | Install `qt6-wayland`. If it's installed, you are probably in an X11 session: log out and choose a Wayland session on the login screen. |
| *"Vulkan couldn't be started"* or *"Vulkan found no graphics card"* | Vulkan isn't working. Check that `vulkaninfo --summary` lists your card. If it doesn't, install the card's Vulkan driver (step 2: `nvidia-vulkan-icd` for NVIDIA, `mesa-vulkan-drivers` for AMD and Intel) and restart. |
| At startup: *"Your graphics card or driver can't decode video on the GPU"* | The card or driver decodes H.265 neither with Vulkan video nor with VA-API. orbis-reframe still works, but decodes on the processor, so 5.7K and 8K clips play slowly. On NVIDIA, update the driver; cards older than the GTX 16 / RTX 20 series can't decode on the GPU. Or play from the camera's preview files (**View ▸ Play from preview files** ▸ **Always**): they're small enough for the processor. On AMD and Intel, install the VA-API driver (step 2, [AMD and Intel](#amd-and-intel)) and check with `vainfo` that it lists `VAEntrypointVLD` for `VAProfileHEVCMain`; a newer Mesa may also decode with Vulkan video (`vulkaninfo \| grep video_decode`). |
| In the terminal: `[viewport] the chosen GPU can't show this window` | On a laptop with two graphics cards (step 2), the desktop can't show a picture drawn on the card that decodes the video. orbis-reframe draws on the other card instead, so playback is slower: each frame is copied over. Update both drivers; or pick one card for everything under **View ▸ Graphics card** or with `DRI_PRIME` ([Laptops with two graphics cards](#laptops-with-two-graphics-cards)). |
| At startup: *"The graphics card picked under View ▸ Graphics card, … isn't there"* | The card chosen there is missing (an external card unplugged, or a driver that no longer lists it). orbis-reframe runs on the card it picks itself. Plug the card back in and restart, or pick another card or **Automatic** under **View ▸ Graphics card**. |
| At startup or on export: *"Exporting needs a hardware video encoder (NVIDIA NVENC, Vulkan video or VAAPI)"* | On NVIDIA, install `libnvidia-encode1` (step 2). On AMD and Intel, install the VA-API driver (step 2, [AMD and Intel](#amd-and-intel)) and check with `vainfo` that it lists encoding (`VAEntrypointEncSlice` or `VAEntrypointEncSliceLP`). |
| **Help ▸ About** lists `hevc_vaapi: /dev/dri/renderD128: no VAAPI device: Input/output error` (or another `renderD` number) under *Video encoder* | The VA-API driver didn't start: usually none is installed for the card. It isn't a permissions problem, so adding yourself to the `render` group doesn't help. Install the VA-API driver (step 2, [AMD and Intel](#amd-and-intel): on Intel `intel-media-va-driver`) and check that `vainfo` runs without an error. |
| **Track subject** or **Scan clip** is greyed out, with *"… model, which is missing"* under it | A file from the download is missing or damaged. Install or unpack orbis-reframe again. |
| Choosing **Voice only** says *"The voice modes can't run on this computer"* | Install `libonnxruntime1.21` (Debian 13), `libonnxruntime1.32` (Testing) or `libonnxruntime1.23` (Ubuntu 26.04), as the message says (step 3, option B). If the message mentions the model, unpack or install orbis-reframe again. |
| *"Clip 2 plays slowly: the graphics card couldn't decode it (its memory may be full)"* in the edit toolbar, or after an export: *"The graphics card couldn't decode or stitch these clips…"* | The graphics card ran out of memory (or failed for another reason) when the clip was opened, or during an export, so orbis-reframe decodes or stitches it on the processor instead. The picture is the same, but 5.7K and 8K clips play slowly and export takes much longer. Close other programs that use the graphics card (another orbis-reframe, games, a browser with many tabs): once there's room, the clip goes back onto the graphics card by itself the next time you play it. *Graphics memory* in step 1 says how much a project needs. On a card with little memory, playing from the camera's preview files (**View ▸ Play from preview files** ▸ **Always**) needs a small part of it. |
| *"Clip 2 plays slowly: the graphics card can't decode H.264 video"* in the edit toolbar, or after an export: *"The graphics card can't decode these clips' video format…"* | The graphics card decodes video, but not in the format this clip was recorded in (the Insta360 X5 and X6 record H.265; the X3 and the ONE X2 record H.264, the ONE R either), so orbis-reframe decodes it on the processor instead. The picture is the same, but the clip plays slowly and export takes longer. Nothing to close or restart: it's what the card or its driver can do. Playing from the camera's preview files (**View ▸ Play from preview files** ▸ **Always**) keeps playback smooth; the export still uses the full files. On AMD and Intel, the VA-API driver may decode it where Vulkan video can't: install it (step 2, [AMD and Intel](#amd-and-intel)); `vainfo` lists what it decodes, `vulkaninfo \| grep video_decode` what Vulkan video does. A newer Mesa may add the format. |
| *"Clip 2: the graphics card failed while decoding it (its memory may be full), so the processor took over…"* in the edit toolbar | The graphics card was decoding the clip and then couldn't decode a frame, most often because its memory ran out. orbis-reframe goes on from that frame on the processor, tries the graphics card again after about 2 seconds, and less and less often if that fails again. The picture is the same; until then 5.7K and 8K clips may stutter. If it keeps happening, close other programs that use the graphics card. The reason the driver gave is in the terminal, if orbis-reframe was started from one. |
| *"The graphics card stopped responding and was reset. Playback goes on."* in the edit toolbar | The graphics card hung and its driver restarted it. orbis-reframe takes it up again by itself, after a short stall, and measures again what it was measuring (the gyro sync, the seam). The message stays until the next one. An export or a scan that was running may stop with an error that says so: start it again. If the card was decoding video with Vulkan video, orbis-reframe decodes with VA-API from then on, until it restarts. If it happens again with the same clip, it's most likely a fault in the graphics driver: update it, or start orbis-reframe with `ORBIS_DECODER=vaapi` (AMD and Intel) to leave Vulkan video out from the start. On Intel, Mesa's Vulkan video decoding is off unless `ANV_DEBUG=video-decode` is set; leave it off if your clips hang the card. |
| *"Clip 2 plays slowly: the graphics card was reset while decoding…"* in the edit toolbar, or after an export: *"The graphics card was reset while decoding, so these clips were decoded on the processor…"* | The graphics card hung while decoding video, more than once, and VA-API can't decode the clip instead, so orbis-reframe decodes on the processor until it restarts. The picture is the same, only slower. See the row above. |
| *"Clip 2 plays slowly: …"* in a bar under the viewport, with **Play from preview files** | The same reasons as the rows above, or the computer decodes the clip slower than it plays (a slow processor or disk, a card without video decoding). The clip has the camera's low-resolution preview files beside it, so orbis-reframe offers to play from them: they're much lighter to play. The export still uses the full files. **Not now** asks again after a restart, **Don't ask again** never; **View ▸ Play from preview files** switches either way. |
| *"The viewport can't show the picture: the graphics card's memory is probably full"* where the picture goes | The graphics card had no memory left for the viewport, when it started or when it changed size. Playback and export go on, but the viewport stays off until orbis-reframe restarts. Save the project, close other programs that use the graphics card, and start orbis-reframe again. |
| Export failed: *"The graphics card's video encoder couldn't start"* or *"… stopped at frame 1200 of 3600"* | The graphics card's encoder had no memory left (or no free encoding session). Close other programs that use the graphics card, including another orbis-reframe, and export again. **Show Details…** has the encoder's own error for a problem report. |
| The window stays black, or the clip never leaves *Buffering…* | Start with `ORBIS_VERBOSE=1 orbis-reframe` and look at the messages, and check **Help ▸ About** (below). |
| Playback shows *Buffering…* every few seconds, even from the camera's preview files | The computer decodes and stitches the clip slower than it plays: playback pauses until a few frames are ready, plays them, and runs out again. A larger buffer wouldn't help, only make the pauses rarer and longer. It's typical of integrated graphics (Intel HD / UHD / Iris Xe), whose graphics part is far slower than a separate card's. Exporting isn't affected, it only takes longer. If it happens on a separate graphics card, please [report it](https://github.com/Schabo/orbis-reframe/issues) with the diagnostics from **Help ▸ About**. |
| No sound, or *"No sound output found — playing without sound"* when you press play | Check that the system's sound works in other programs, that `libpulse0` is installed, and on PipeWire that `pipewire-pulse` is running. **Help ▸ About** shows the sound output orbis-reframe uses, or why it found none. To send orbis-reframe's sound to another output, use your desktop's sound settings or `pavucontrol`. |

If none of these help, please [report the
problem](https://github.com/Schabo/orbis-reframe/issues) with the terminal
output and the diagnostics from **Help ▸ About orbis-reframe**. Click **Copy
diagnostics** and paste them into the report. They list the version, your
Linux distribution, graphics card and driver, which card decodes video
(and the other cards found), whether video decoding and the AI features can
run on your computer, which video encoder export uses
(with why the others can't be used), and the sound output. If the window
doesn't open at all, include the output of `orbis-reframe --version`, your
distribution, and your graphics card and driver (`vulkaninfo --summary`)
instead.

If the problem is with a clip, for example one that won't open or a camera
orbis-reframe doesn't know yet, attach a [clip
report](media-information.md#clip-reports) too: it describes the clip's files
without their pictures.
