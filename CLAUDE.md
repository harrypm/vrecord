# Vrecord: project rules

## Packaging: every tool vendored and bundled

The Qt6 packages (Windows, macOS, Linux) are **complete and self-contained**.

- **Every runtime tool is bundled** in the package: ffmpeg-ma / ffplay-ma / ffprobe-ma, gtkdialog, mpv, mediainfo, mediaconch, mkvtoolnix, gnuplot, xmlstarlet, cowsay, timecodexml2webvtt, deckcontrol, dvrescue, dvpackager, and whatever a new feature needs. Nothing is expected to be installed on the user's machine except the OS base and the Blackmagic driver.
- **Every tool is vendored**: built from a pinned source (or a pinned upstream binary), with each download pinned by sha256 in the platform's deps script:
  - Linux: `Release/build-linux-deps.sh`
  - macOS: `Release/build-ffmpeg-macos.sh`
  - Windows: `Release/ci/windows-build-deps.sh`

  Patches live in `Release/vendor/` and `Release/patches/`.
- **No Homebrew and no distribution packages as a tool source** for the Qt6 packages. apt / brew provide only *build* dependencies (compilers, -dev libraries), never a shipped binary.
- **Cached, not rebuilt**: each deps script skips what its output folder already has. CI caches that folder keyed on the script and `Release/vendor/**`, so changing a pin or a patch rebuilds exactly that. A local folder rebuilds ffmpeg-ma (and mpv on Linux) when ffmpeg-ma's recipe changed, by a stamp in the folder (BUILD.md, "ffmpeg-ma in a kept tools folder").
- **Same versions on every platform** where the tool exists there (the ffmpeg-ma patch set, the DeckLink headers, the tool versions).
- A new tool or version bump goes into the deps script with its sha256, gets a check at the end of that script (it starts, it has the needed features), and is listed in BUILD.md.

## Building

- Linux, local: `Release/build-linux-local.sh` (Linux only). It builds the vendored tools (cached), then qt6/, then the AppImage and .deb, and self-tests all three.
- Details per platform: BUILD.md.

## GUI and command line in parity

The Qt6 frontend's command line (`VrecordQt6 --cli`, `qt6/CLI.md`) drives the same window as the GUI, so they cannot differ.

- **Every setting** the GUI writes has a command-line name: an entry in `MainWindow::cliSettings()` that binds the key to its control.
- **Every button** carries a `cliAction` property naming the command that does the same, and that command calls the same slot.
- **A new control** gets both, in the same change. The self-test fails ("Command line parity") on any control without one.
- **End-to-end tests** of a change run through the command line: `--test-signal` records without hardware, and `matrix` / `run` verify the files.

