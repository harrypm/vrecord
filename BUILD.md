# Building Vrecord

How the packages are built, tested and released. To install or use Vrecord instead, see the [README](README.md).

## What gets built

Vrecord has two release lines with their own versions:

- **GTK** follows upstream vrecord: its version is the date in the `VERSION="YYYY-MM-DD"` line of the `vrecord` script, shared with upstream.
- **Qt6** is semi-independent: the Qt6 GUI (Windows, macOS, Linux) has its own semantic version in `qt6/VERSION` (e.g. `1.0.0`). `qt6/CMakeLists.txt` reads it, and the updater compares against it.

| Release | Interface | Packages |
|---|---|---|
| `v<x.y.z>` (e.g. `v1.0.0`) | Qt6 GUI | `vrecord-qt6_<x.y.z>_windows_x86_64_setup.exe`, `vrecord-qt6_<x.y.z>_windows_x86_64_portable.zip`, `vrecord-qt6_<x.y.z>_macos_<x86_64\|arm64>.app.zip`, `vrecord-qt6_<x.y.z>_linux_amd64.deb` |
| `v<YYYY.MM.DD>-gtk` (e.g. `v2026.11.26-gtk`) | GTK interface | `vrecord-gtk_<date>_windows_x86_64_portable.zip`, `vrecord-gtk_<date>_linux_amd64.deb`, `vrecord-gtk_<date>_linux_x86_64.AppImage`, `vrecord-gtk_<date>_macos_<x86_64\|arm64\|universal>.dmg` / `.app.zip` |

Every release has its own `SHA256SUMS.txt`. In both packages the program is called **Vrecord**:
- In the Qt6 package, `Vrecord.exe` is the Qt6 GUI.
- In the GTK package, `Vrecord.exe` is the launcher for the GTK interface.

The Qt6 updater treats the date versions of Qt6 builds from before 1.0.0 (`2026-11-25`) as older than any semantic version.

## Windows (MSYS2 UCRT64)

All Windows building happens in an **MSYS2 UCRT64** shell.

### 1. Tools and libraries

```
pacman -S --needed git make autoconf automake libtool bison flex texinfo patch diffutils zip unzip p7zip perl
pacman -S --needed $(printf 'mingw-w64-ucrt-x86_64-%s ' toolchain cmake ninja pkgconf nasm \
    qt6-base qt6-svg qt6-tools SDL2 x264 openh264 freetype harfbuzz fontconfig fribidi \
    gtk3 libxml2 libxslt nsis opus openjpeg2)
```

`opus:p` is what gives ffmpeg-ma `libopus`. Without it, Opus recording falls back to ffmpeg's built-in encoder. `openjpeg2:p` gives it `libopenjpeg` in the same way: without it, JPEG 2000 recording falls back to ffmpeg's own (lossless) encoder.

### 2. Build inputs

```
VRECORD_BUILD=$HOME/vrecord-build bash Release/ci/windows-build-deps.sh
```

This builds everything the package bundles from pinned, checksummed sources: ffmpeg-ma with DeckLink, drawtext, libopus and libopenjpeg; gtkdialog with Vrecord's Windows patch; xmlstarlet; deckcontrol; MediaInfo; MediaConch; DVRescue; mpv; MKVToolNix; libajantv2 (AJA's SDK, for vrecord-aja); fonts and cowsay. Steps whose output already exists are skipped, but ffmpeg-ma is rebuilt when its recipe changed (see [ffmpeg-ma in a kept tools folder](#ffmpeg-ma-in-a-kept-tools-folder)). The DeckLink SDK headers are needed for ffmpeg-ma and deckcontrol.

### 3. Packages

```
bash Release/build-windows-portable.sh     # builds the Qt6 GUI and assembles the packages
bash Release/build-windows-installer.sh    # NSIS installer from the Qt6 package
```

Output in `Release/artifacts/`:

| Folder / file | What it is |
|---|---|
| `vrecord_windows_<version>/` | Combined **development** folder: both interfaces, the Qt6 app as `VrecordQt6.exe`. Not released. |
| `vrecord-qt6_windows_<version>/` + `vrecord-qt6_<version>_windows_x86_64_portable.zip` | The Qt6 package. |
| `vrecord-gtk_windows_<version>/` + `vrecord-gtk_<version>_windows_x86_64_portable.zip` | The GTK package. |
| `vrecord-qt6_<version>_windows_x86_64_setup.exe` | The Qt6 installer (per user, no administrator rights). |

Both packages are cut from the combined folder. A DLL leaves a package only when the removed programs needed it and nothing that stays does: checked with `ldd`, so a shared tool never loses a library.

Building only the Qt6 GUI (for example while developing) needs no packaging:

```
cmake -S qt6 -B <build dir> -G Ninja -DCMAKE_BUILD_TYPE=Release -DDECKLINK_INCLUDE_DIR=<decklink-include>
cmake --build <build dir>
```

Close any running Vrecord before replacing its exe: Windows locks a running program's file.

### 4. Tests (no capture hardware needed)

```
bash Release/ci/windows-package-tests.sh Release/artifacts/vrecord-qt6_windows_<version>
bash Release/ci/windows-package-tests.sh Release/artifacts/vrecord-gtk_windows_<version>
bash Release/ci/windows-update-tests.sh  Release/artifacts/vrecord-qt6_windows_<version> \
     Release/artifacts/vrecord-qt6_<version>_windows_x86_64_portable.zip \
     Release/artifacts/vrecord-qt6_<version>_windows_x86_64_setup.exe
```

- **Package tests**: every bundled tool starts with only the package on `PATH`; ffmpeg-ma's DeckLink, drawtext and audio encoders work; dvpackager runs end to end. In the Qt6 package they also run `Vrecord.exe --self-test`, offscreen. Set `VRECORD_TEST_SKIP_SELFTEST=1` when a running Vrecord has the card open.
- **Update tests**: the updater (check, download, SHA256 check, apply), the silent installer and the uninstaller, against a fake local release. On a computer where Vrecord is installed (uninstall entry, `InstallDir`, update settings, Start Menu folder or desktop shortcut), the installer, installed-update and uninstall steps are skipped and reported as `SKIP`: they share those names with the real install and would remove it. They run on computers without Vrecord, such as GitHub's runners and throwaway VMs.
- **Screenshots**: `QT_QPA_PLATFORM=offscreen Vrecord.exe --screenshots <folder>` (`VrecordQt6` on macOS and Linux) saves one PNG per tab, the scopes' group window, and the README's two pictures. They use default settings, the scopes' included, and any path under the home folder shows as `~`. The window is made as large as the Video Preview page needs, so nothing is cut off. The default test signal (SMPTE SD bars 75%, NTSC) is drawn once by the bundled ffmpeg, from the same filters the card gets, and shown running at its frame rate: in both preview panes (as if looped back to the input), the level meters and the scopes. The README's pictures show the Video Preview page with a DeckLink input, one in each standard: `vrecord-qt6-device-preview.png` (PAL, EBU bars into the card, nothing on its output) and `vrecord-qt6-relay.png` (NTSC, SMPTE bars, with *Relay live feed to the device output* on). To refresh them, copy those two files to `Resources/Documentation/images/`.

## Linux

Linux is built on Ubuntu 22.04 (glibc 2.35), so the packages run on Ubuntu 22.04+, Mint 21+ and Debian 12+. See `.github/workflows/build-linux.yml` for the full dependency steps:
- **apt**: GTK, DV and video tool packages, `cmake`, `ninja-build`, `patchelf`.
- **Homebrew**: `ffmpeg-ma`, `cowsay`, `timecodexml`, `decklinksdk`, `gtkdialog`.
- **Built from source**: deckcontrol and dvrescue, outside Homebrew.

### Qt6 (local build)

One script builds, self-tests and packages the Qt6 frontend on a Linux machine:

```
./Release/build-linux-local.sh
#   qt6/build/VrecordQt6, qt6/build/vsignal
#   Release/artifacts/vrecord-qt6_<x.y.z>_linux_x86_64.AppImage   portable
#   Release/artifacts/vrecord-qt6_<x.y.z>_linux_amd64.deb         installs to /opt/vrecord-qt6
```

It runs the same steps as CI. It builds against the system Qt 6 (`qt6-base-dev`), or against `QT_ROOT_DIR=<prefix>` (CI uses Qt 6.8.3 from aqt), keeping Homebrew off the build PATH. It runs the GUI self-test, packages the self-contained AppImage and `.deb` (`Release/build-qt6-linux.sh`: backend, tools and Qt bundled), and self-tests both packages from a clean environment. `NO_PACKAGE=1` stops after the build; `NO_APPIMAGE=1` / `NO_DEB=1` skip one package. The packages require this machine's glibc, so build on the oldest distribution you support. Run the build from the checkout with `VRECORD_PACKAGE_ROOT=$PWD qt6/build/VrecordQt6`.

The command line (`qt6/CLI.md`) runs everything the GUI can do, by name, and records end to end without hardware:

```
VRECORD_PACKAGE_ROOT=$PWD PATH=$HOME/vrecord-build/linux-deps/bin:$PATH \
  qt6/build/VrecordQt6 --cli --test-signal --report matrix.json matrix 2
```

Every tool in the Qt6 packages is vendored: `Release/build-linux-deps.sh` builds it from a sha256-pinned source, or unpacks a pinned upstream binary, into `~/vrecord-build/linux-deps`. Neither Homebrew nor apt supplies any shipped binary; apt provides only the build packages listed at the top of the script. Each tool is built once and then cached, and CI caches the folder keyed on the script and `Release/vendor/**`. ffmpeg-ma and mpv are rebuilt when ffmpeg-ma's recipe changed (see [ffmpeg-ma in a kept tools folder](#ffmpeg-ma-in-a-kept-tools-folder)).

| Tool | Version | Source |
|---|---|---|
| ffmpeg-ma, ffplay-ma, ffprobe-ma | FFmpeg 9.0.1 + ffmpeg-ma patch set + Vrecord's `Release/vendor/ffmpeg-ma/01xx` patches (Windows DeckLink IID; DirectShow close deadlock and format change; builds with Vulkan-Headers 1.4.370; DeckLink `vbi_frame`, the VBI lines above the SD picture) | built (DeckLink, drawtext, x264 / OpenH264 / Opus / OpenJPEG, VAAPI / VDPAU / NVDEC, ALSA / Pulse / V4L2) |
| DeckLink SDK headers | MediaArea/decklink-sdk-headers 27a47e38 | pinned archive |
| mpv | 0.42.0 + libplacebo 7.387.0 | built against the libav\* above (Meson 1.12.1) |
| gtkdialog | 0.8.5e | built (GTK2) |
| MediaInfo CLI | 26.05 | built (MediaArea FromSource) |
| MediaConch CLI | 25.04 | built (MediaArea FromSource) |
| dvrescue, dvpackager | 24.07, vendored script | built (MediaArea FromSource) |
| deckcontrol | 0.6 | built |
| xmlstarlet | 1.6.1 | built |
| gnuplot | 6.0.3 | built (gd terminals) |
| cowsay | 3.8.4 | built |
| timecodexml2webvtt | 0.2 | built |
| mkvmerge, mkvinfo, mkvextract, mkvpropedit | MKVToolNix 103.0 | upstream AppImage, unpacked with only the libraries the four tools load |
| libajantv2 (for vrecord-aja) | AJA NTV2 SDK 18.0.0 (`ntv2_18_0_0`, MIT) | built, static, into `aja/` (see [AJA cards](#aja-cards-vrecord-aja)) |

### GTK

```
./Release/build-deb.sh         # Release/artifacts/vrecord-gtk_<version>_linux_<arch>.deb
./Release/build-appimage.sh    # Release/artifacts/vrecord-gtk_<version>_linux_x86_64.AppImage
```

The `.deb` takes its version from the script's date `VERSION`.

## macOS

```
brew install bison flex texinfo libxml2 libxslt automake autoconf
ARCH=arm64 ./Release/Release_Mac.sh      # x86_64, arm64 or universal -> vrecord-gtk_<version>_macos_<arch>.dmg
ARCH=arm64 ./Release/build-mac-app.sh    # -> Release/artifacts/vrecord-gtk_<version>_macos_<arch>.app.zip
```

gtkdialog, MKVToolNix and dvrescue have no arm64 builds, so every macOS package uses their x86_64 versions, which run under Rosetta 2 on Apple silicon. Signing needs `MACOS_CODESIGN_IDENTITY` (CI builds are unsigned).

## DeckLink VBI lines (ffmpeg-ma patch 0104)

`Release/vendor/ffmpeg-ma/0104-decklink_dec-vbi-frame.patch` gives ffmpeg-ma's DeckLink input the option `vbi_frame`. With it, SD frames carry the card's vertical blanking lines above the picture: 720x608 for PAL, 720x512 for NTSC. The lines are read from the card's ancillary buffer through the DeckLink SDK. Its tests are in `Release/vendor/ffmpeg-ma/tests/` and need no card:

| Platform | Checked by | What |
|---|---|---|
| Windows | `Release/ci/windows-build-deps.sh`, `Release/ci/windows-package-tests.sh` | The layout unit test (`decklink_vbi_test.c`, as C and as C++) runs after patching. The package's ffmpeg-ma has the option. |
| macOS | `Release/build-ffmpeg-macos.sh` | The layout unit test runs after patching. The built ffmpeg-ma has the option. |
| Linux | `Release/build-linux-deps.sh` | The layout unit test runs after patching. Then `decklink_vbi_e2e.sh` runs the built ffmpeg-ma against `fake_decklink.cpp`, a stand-in `libDeckLinkAPI.so`, and `check_vbi_frame.py` checks every row of the frames. It covers PAL and NTSC, 8 and 10 bit, missing lines, no signal, refused modes and FFV1 recordings. |

To run the end-to-end test by hand (Linux): `bash Release/vendor/ffmpeg-ma/tests/decklink_vbi_e2e.sh <ffmpeg-ma> <DeckLink SDK include folder>`. The CI deps caches are keyed on `Release/vendor/`, so editing a test there rebuilds the deps on every platform.

### ffmpeg-ma in a kept tools folder

A tools folder kept between local builds gets a new ffmpeg-ma when ffmpeg-ma's recipe changes: the FFmpeg release and configure flags in the deps script, and `Release/vendor/ffmpeg-ma` (MediaArea's patch commit and series, Vrecord's patches). Without this, a folder built before a new patch, such as 0104, keeps an ffmpeg-ma without it.

| Platform | Script | What it does |
|---|---|---|
| Windows | `Release/ci/windows-build-deps.sh` | Compares the recipe with `ffmpeg-install/ffmpeg-ma.recipe` (its configure flags are in `Release/build-ffmpeg-windows.sh`) and rebuilds `ffmpeg-install` when they differ. |
| macOS | `Release/build-ffmpeg-macos.sh` | Builds ffmpeg-ma every time it runs. |
| Linux | `Release/build-linux-deps.sh` | Compares the recipe with `ffmpeg-ma.recipe` in its output folder and rebuilds ffmpeg-ma and mpv, which links ffmpeg-ma's libraries, when they differ. |

A folder made before these stamps has none, so its ffmpeg-ma is rebuilt once. Other tools are rebuilt only when they are missing: after changing another tool's pin or patch, delete that tool from the folder.

## AJA cards (vrecord-aja)

AJA cards (Input Mode AJA, the AJA tab) are captured through `vrecord-aja`, a helper in `qt6/aja/` built on AJA's open-source NTV2 SDK, [libajantv2](https://github.com/aja-video/libajantv2). It writes one live Matroska stream (picture, audio, start timecode) that ffmpeg-ma reads from a pipe, as the GV-USB2 helper does. The same SDK release is used on every platform:

| Platform | libajantv2 is built by | Notes |
|---|---|---|
| Windows | `Release/ci/windows-build-deps.sh`, into `$VRECORD_BUILD/aja/` | MinGW-w64 build fixes in `Release/vendor/libajantv2/0001-mingw-w64-build.patch`; static (`-DBUILD_SHARED_LIBS=OFF`), so `vrecord-aja.exe` loads only system DLLs. |
| macOS | `Release/build-ffmpeg-macos.sh`, into `aja/` of its output folder | configures with CMake 4 through `Release/vendor/libajantv2/0002-macos-cmake-4-sdk.patch` (AJA's own fix from after 18.0.0: CMake 4 leaves `CMAKE_OSX_SYSROOT` empty) |
| Linux | `Release/build-linux-deps.sh`, into `~/vrecord-build/linux-deps/aja/` | needs `libudev-dev` (the SDK lists udev among its link libraries) |

Each deps script pins the release tarball by sha256, applies every patch in `Release/vendor/libajantv2/` (so all three build the same source; each patch changes only the platform it is for) and checks the built version at the end. The SDK's demos, tools, tests and kernel driver are not built.

`vrecord-aja` is built with the Qt6 frontend: configure `qt6/` with `-Dajantv2_DIR=<aja>/lib/cmake/ajantv2` (the build scripts and CI do). A development build without the SDK simply has no `vrecord-aja` (CMake says so), and `-DVRECORD_AJA=OFF` leaves it out. The packages carry it beside the other tools: `bin\vrecord-aja.exe` (Windows), `Contents/MacOS/vrecord-aja` (macOS), `usr/bin/vrecord-aja` (Linux AppImage and `.deb`). The package scripts stop when it is missing. A development build finds it beside VrecordQt6 in `qt6/build` (on macOS beside `VrecordQt6.app`), for the AJA tab and the shell backend alike, so a checkout needs no PATH change for it.

The AJA driver is not bundled, as the Blackmagic driver is not: users install AJA's driver (see the [README](README.md)).

Testing needs no card: `VRECORD_AJA_SIMULATE=1` adds the helper's simulated card (`sim`). The self-test lists it, reads its input and captures from it on every platform, from a checkout as from a package. The Linux and Windows package tests also record from it through the command line (`qt6/CLI.md`, *Testing without hardware*).

## Continuous integration

| Workflow | Runs on | Does |
|---|---|---|
| `build-and-test.yml` | every branch push and pull request | Builds and tests all platforms and uploads the packages as run artifacts. |
| `build-and-release.yml` | `v*` tags, or a manual run | The same builds, then creates the Qt6 and GTK releases. |
| `build-windows.yml`, `build-linux.yml`, `build-macos.yml` | called by both of the above | One platform each. |

The Windows job caches the build inputs, keyed on the recipe and the week.

## Releasing

Each line is released on its own, from its own tag.

1. **Version**:
   - Qt6: set `qt6/VERSION` (e.g. `1.1.0`).
   - GTK: set `VERSION="YYYY-MM-DD"` in `vrecord`, following upstream.

   Commit the change.
2. **Notes**: add `Release/release-notes/<tag>.md`, e.g. `v1.1.0.md` or `v2026.12.01-gtk.md`. Notes support three placeholders:
   - `@TAG@` becomes the release tag;
   - `@DL@` becomes the release's download address, so `[Installer](@DL@/vrecord-qt6_x.y.z_windows_x86_64_setup.exe)` links the file;
   - a line holding only `@SCREENSHOTS@` becomes the screenshot gallery (Qt6).

   Order: **Downloads** first (the table, `SHA256SUMS.txt`, the install notes), then the `@SCREENSHOTS@` line, then **Highlights**, **Bug Fixes** and **What's Changed**.

   Without a notes file, GitHub's generated notes are used. A Qt6 release's screenshots are also pushed to the `release-assets` branch (`<tag>/`). The gallery loads them from there.
3. **Publish the release** (a full release, not a draft: a draft starts no release run): on GitHub, *Releases → Draft a new release*, with the tag `v1.1.0` (Qt6) or `v2026.12.01-gtk` (GTK) on the commit to release, then **Publish**. From the command line: `gh release create v1.1.0 --target <commit> --title "Vrecord v1.1.0" --notes "Building..."`.
   - Publishing starts *Build and Release*. It builds and tests Windows, Linux and macOS (including the Apple-silicon builds, which only release runs use), then uploads the files, `SHA256SUMS.txt`, the screenshots and the notes into that release.
   - The tag must match its line's version. Pushing a tag alone builds nothing.
   - A `-suffix` (`v1.1.0-rc1`, `v2026.12.01-rc1-gtk`) is treated as a pre-release.
   - **No GitHub runner.** GitHub's hosted Macs can run out of capacity. The job then ends with "The job was not acquired by Runner of type hosted even after multiple attempts", no step runs, *Create the release* is skipped, and the published release has no files. `Release/ci/release-fallback.py <tag>` finishes it from the machine that runs the local CI (decode-station: `gh` logged in, a Forgejo token):
     - it uploads the files the run did build, and takes each file it did not from the newest successful local CI run (Forgejo `vrecord-ci`) whose commit is an ancestor of the tag and differs from it only under `Release/release-notes/`: the validated version commit before the notes commit;
     - it writes `SHA256SUMS.txt`, the screenshots and the notes as *Create the release* does, with one line in the notes naming the files the local CI built;
     - it stops when any job failed in a build or test step: it only stands in for missing runners.

     `--dry-run` changes nothing on GitHub; `--notes-ref main` renders the notes as corrected on `main` after tagging. On decode-station the user timer `vrecord-release-fallback.timer` runs `--watch` every 20 minutes, so a release left without files is finished by itself.
4. **Updates**: installed Qt6 copies offer the newest published, non-pre-release Qt6 release (Config → Updates). GTK packages are updated by hand.

A manual run (*Actions → Build and Release → Run workflow*) with *create_release* and a tag name creates a missing tag on the chosen branch and releases it.

## More

- [Windows port notes](Release/windows-port-notes.md): the Qt6 GUI's design, hardware findings and test tools.
- [Contribution guide](CONTRIBUTING.md)
