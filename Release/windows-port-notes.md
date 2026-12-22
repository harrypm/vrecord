# vrecord Windows Port Notes

Status (2026-11-08): **GUI verified working in autotest** (no freezes across idle + scripted clicks), dark theme, native dropdowns, all optional tools embedded.

## Root causes fixed this session (all verified with instrumented builds)
1. **Constant freeze**: gtkdialog timers with disabled="true" only make the widget insensitive - their actions STILL fire. preview_status_timer spawned bash every 300ms, each a g_spawn_sync blocking the GTK main loop 40-185ms. Fix: delete timer blocks entirely on Windows (awk in the GUI hardening block).
2. **Broken option lists**: items containing raw & (e.g. "1 Stereo Track (From Channels 1 & 2)") broke the gtkdialog XML parser mid-dialog; every list after the audio-mapping list rendered empty. Fix: XML-escape & at emit time in _expand_list2items.
3. **"Column 0" headers**: gtkdialog's list widget defaults the column label to "Column 0". Windows now uses <comboboxtext> native dropdowns instead of tree lists (also fixes selection unreliability in the Win32 build).
4. **Window opened 1446x1381**: gtkdialog --geometry used gtk_widget_set_size_request (minimum only, content natural size wins). Patched widget_window.c to use gtk_window_set_default_size + demote CENTER_ALWAYS to CENTER_ONCE (CENTER_ALWAYS fights user resizing on Win32).
5. **Launcher**: record.cmd had cmd.exe quoting fragility ("or was unexpected at this time"). Replaced with a native record.exe launcher (C, CreateProcess -> MSYS2 bash, no cmd.exe).

## Embedded optional tools (all verified running from portable bin)
- mpv v0.42.0 (shinchiro build)
- mediaconch 25.04 (MediaArea CLI)
- dvrescue 24.07 + dvpackager script (MIPoPS/MediaArea)
- gnuplot 6.0.3 (MSYS2 UCRT64 build) + share/gnuplot
- mkvpropedit/mkvmerge 103.0 (mkvtoolnix)
- deckcontrol: **built from source** (bavc/deckcontrol) against the DeckLink SDK Windows headers with a COM shim (DeckLinkAPIDispatch_win.cpp = CoCreateInstance replacement for the Linux dlopen dispatch)

## Build trees / new files
- Release/vrecord-launcher.c - native launcher
- gtkdialog patches in record-build/patch_gtkdialog_*.py (bash spawn, popen, instrument, window size)
- Package: Release/artifacts/vrecord_windows_2026-11-05/ + record_2026-11-08_windows_portable.zip (132.6 MB)

## Known gaps
- Deck Control UI works via deckcontrol.exe but the status/timecode auto-refresh timer is removed on Windows (manual Refresh); RS422 needs a serial deck anyway.
- Preview page is stubbed on Windows (use Passthrough for live view).
- mpv download was vendored from shinchiro 20261108 after GitHub CDN 504s; re-pin version when scripting builds.
- Window width clamps to ~1383px (long non-wrapping text labels set the GTK minimum); fits 1440p, tight on 1080p.
- NSIS installer still needs makensis.

---

# Qt6 frontend (qt6/) - status 2026-11-10

Commits on `windows-port`: c14ab10 (feeds, shell-backed record, card-clocked playout, v210 relay) and dd3600f (standard follows input, output standard, native preview framing). Verified on a Blackmagic Intensity Pro 4K (Desktop Video 16.0, SDK headers 16.0) with a 1080p50 HDMI camera on the input and an HDMI monitor on the output.

## Architecture
- **Live feeds** (`FrameFeed` + `VideoView`): one ffmpeg process per feed writes raw BGRA frames to a pipe (`-f rawvideo -flush_packets 1 pipe:1`). Each frame repaints its pane, so there is no timer, no fps filter and no JPEG polling. The same process drives the card, so the output pane shows exactly the frames on the wire, held back by the 0.5 s DeckLink preroll. Launches and outcomes are logged to `VrecordQt6-feeds.log` in the package root.
- **Record / passthrough / audio check** run the real `vrecord -r|-p|-a` shell backend through MSYS2 bash, with the same environment the GTK launcher uses. ffmpeg encodes and ffplay opens as the monitor. The GUI releases the card first. Stop posts WM_CLOSE to the `mode:*` player window so the tee muxer writes the trailer; `taskkill /FI "WINDOWTITLE eq mode:*"` never matched.
- **Config**: values the shell reads must use its exact option spellings (`VrecordOptions.h` mirrors the `*_OPTIONS` arrays; anything else aborts with exit 2 in `_review_option`). Legacy values are migrated on load. Settings autosave about 0.7 s after a change. `QT6_CONFIG_REV` gates one-time migrations. Only the GTK frontend's `_writesettings` rewrites the file and drops unknown keys.
- **Standard follows the input**: the mode the driver detects is applied to `STANDARD_CHOICE`, with `HD_CHOICE` derived when saving. This happens while the preview runs (on first frame, then a 2 s poll) and before a shell session starts. A mismatched standard captures blank "No input signal" frames: luma 64 in 10-bit, an empty recording and a black ffplay monitor.
- **Output standard** (`OUTPUT_STANDARD_CHOICE`, separate from the capture Standard) applies to file playout and the test signal:
  - **"Auto (match file)"** plays the file's mode if the card lists it (`IDeckLinkOutput::GetDisplayModeIterator`). Otherwise it keeps the file's frame rate on the tallest raster that isn't an upscale. Example: 4K50 HEVC becomes Hp50 on this card, which only outputs UHD up to 30p.
  - **Composite/S-Video** outputs are SD only: PAL for 25/50 fps, NTSC otherwise.
  - **Relay on**: the output follows the input and the combo is disabled.
  - Auto also drives the shell's `FILEPLAY_AUTO_CHOICE`.
- **Preview and output together** (full-duplex cards): the input preview keeps running during file playout and the test signal. If the preview is relaying, it relaunches without the relay before playout claims the output, and gets the relay back when the user stops the output. Half-duplex cards still stop the preview. While relaying, the output pane mirrors the input frames.
- **Feed panes** (`VideoView`) take the feed's aspect (height-for-width, re-evaluated when the raster changes) and paint only the picture area black. Leftover layout space stays window-coloured instead of showing black borders. Frames still queued from a stopped feed are dropped so a cleared pane stays cleared. The Activity log and playout notes live on the Logs tab.
- **Frame-exact transport**: positions are frame indices at the playout rate.
  - **Pause** replaces the playout with a *hold* process (`trim=end_frame=1,loop=-1:size=1,setpts`, silent audio, `-r` at the playout rate) that repeats exactly the frame on the wire. Suspending ffmpeg instead let the card play out its queued frames and stop past the frame on screen.
  - **Step** while paused moves the hold (card and pane); **resume** continues from the next frame.
  - **Seeking** to frame N uses `-ss (N-0.5)/fps`, so ffmpeg's accurate seek starts exactly on N. This was verified bit-exact against `select=eq(n,N)` on several frames.
  - **Relay re-enabled** while a file is loaded halts the file on its exact frame and gives the relay the output; Play resumes the file from that frame.
- **Pane delay = muxer queue depth**: ffmpeg's decklink muxer schedules up to 2 x preroll frames ("frames buffer size") and blocks when that is full, so a frame reaches the wire 2 x preroll after ffmpeg emits it. Delaying the pane by only 1 x preroll made the pane and counter run ahead of the wire. Playout now passes `-preroll 0.25` (lower latency; 4K50 HEVC still holds a steady 50 fps) and delays the pane by 2 x preroll.
- **Transport counter**: fixed-format monospace `HH:MM:SS:FF / HH:MM:SS:FF   frame N`, with the state (PLAYING / PAUSED / CUED / HALTED - RELAY ON OUTPUT / STOPPED) in a separate fixed-width tag, so nothing shifts on play/pause.
- **Video Preview is the single output page** (the Output tab is gone): output and relay devices side by side, the *Test signal output* tick beside the relay tick, a one-row *Signal / audio generator* (compact standard, pattern, audio), the output picture with its meter, the transport and the counter. Activity, preview/playout and test-signal notes are on the Logs tab. The input meter is two bars wide (pair-only mode: it shows the selected monitor pair, labelled e.g. 3/4); the output meter carries the played/relayed pair.
- **Counter**: an editable monospace timecode (`HH:MM:SS:FF` + Enter jumps) and an editable frame number. Playing keeps playing from there, paused stays paused on that frame, and cued/halted moves the cue.
- **Audio meters** (`LevelMeter`): vertical, beside the input and output pictures, laid out in stereo pairs (1/2 ... 15/16).
  - Levels come from ffmpeg itself: `asetnsamples=2400,astats=...,ametadata=mode=print:direct=1:file='pipe\:2'` on stderr. `direct=1` is essential, because without it the blocks arrive seconds late in one burst. FrameFeed parses them out of stderr.
  - Input levels come from the preview capture (it now also captures audio, same input and channel count as a recording). Output levels come from the playout / hold / test-signal process.
  - **Monitor pair** (`MONITOR_PAIR_CHOICE`, default 1/2): highlighted on the meters and sent to the relay output (`pan=stereo|c0=cN|c1=cN+1`, previously a downmix of every channel).
- **Decklink page audio**: Monitor Audio (moved from Config), capture channels 8/16 (`DECKLINK_AUDIO_CHANNELS_CHOICE`, passed to the shell's `-channels`), and a readout of the fixed 48 kHz DeckLink capture rate.
- **ffplay monitor checkbox** (`FFPLAY_MONITOR_CHOICE`): ticked runs Record/Passthrough with the ffplay window and the selected View/scopes, as GTK does. Unticked shows the session in the Video Preview pane instead:
  - The shell's player becomes an ffmpeg that writes BGRA frames to a named pipe the GUI serves (`PipeFeed`, `VRECORD_MONITOR_PIPE` = `//./pipe/vrecord-monitor-<pid>`, `VRECORD_MONITOR_SIZE`).
  - Levels go to a small file the GUI tails (`VRECORD_MONITOR_LEVELS`). `ametadata` cannot open a pipe path, hence the file.
  - Stop closes the GUI's pipe end, which ends the capture exactly like closing ffplay; the file is finalised. Verified with `vsignal monitortest` (timed and stopped).
- **Test signal**: the card mode comes from the modes the card lists. A locked HD/UHD pattern keeps its raster at the highest same-family rate the card has (PQ 2160p at 50 Hz → 4k25 on an Intensity Pro 4K, where it used to exit with "nothing was written"). There is no `-re`, a single scale feeds both card and pane, and the real ffmpeg error is shown.
- **CI: real Windows build, build-and-test core check, single release** (the vhs-decode model): `build-and-test.yml` runs on every push / PR / tag. Script tests come first (bash -n, LF endings, the dvpackager bc stand-in unit test, vendored-input inventory), then all three platform builds. Builds passing is the core check. `build-windows.yml` is now a real build: MSYS2 UCRT64 -> `Release/ci/windows-build-deps.sh` recreates `vrecord-build` from pinned sources (every download sha256-checked):
  - FFmpeg 9.0.1 + MediaArea ffmpeg-ma-patch @ eea3be9 (`Release/vendor/ffmpeg-ma/series`) + `0100-vrecord-windows-decklink.patch` (IID_IUnknown) + `0101-dshow-close-deadlock.patch` (dshow close hung for ever on a device that is the graph clock - Blackmagic WDM Capture) + `0102-dshow-allow-format-change.patch` (dshow option `allow_format_change`: follows a capture filter's frame size change while running - the GV-USB2 switching PAL/NTSC; VrecordQt6's UVC preview uses it, so it runs on instead of restarting) + `0103-hwcontext_vulkan-Vulkan-Headers-1.4.370.patch` (backport of FFmpeg master 8538c65284: Vulkan-Headers 1.4.370 dropped `VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME`, and MSYS2/Homebrew picked it up in 2026-12);
  - DeckLink headers from MartinPulec/desktopvideo_sdk-api v16.0 `deck-win-api.zip` + the `DeckLinkAPI_v14_2_1.h` shim;
  - bavc/deckcontrol v0.6 + `DeckLinkAPIDispatch_win.cpp`;
  - gtkdialog 0.8.5e + `Release/vendor/gtkdialog/0001-vrecord-windows.patch` (the local Windows edits, diffed against the pristine tarball);
  - xmlstarlet 1.6.1 + `Release/patches/xmlstarlet`, MediaInfo 26.05, MediaConch 25.04, DVRescue 24.07, MKVToolNix 103.0, DejaVu 2.37, cowsay 3.8.4, and mpv from MSYS2.
  Then `build-windows-portable.sh` (which now also ships `platforms/qoffscreen.dll`) and `Release/ci/windows-package-tests.sh`: ffmpeg-ma decklink + drawtext, every tool running with only the package + System32 on PATH, dvpackager on synthetic PAL DV to MKV and MOV (125 frames each), and `QT_QPA_PLATFORM=offscreen VrecordQt6.exe --self-test` with `VRECORD_SELFTEST_ALLOW_NO_HARDWARE=1` (card-dependent checks SKIP when no device is present). The deps cache is keyed per ISO week + recipe hash. `build-and-release.yml`: on a `v*` tag, or a manual run with create_release + tag_name, it validates the tag, builds all three from it, renames the assets `vrecord_<tag>_<platform>...`, adds SHA256SUMS.txt, and uploads to one draft release (`gh release create --draft --generate-notes`). The Linux/macOS workflows lost their own tag-release steps.
- **dvpackager vendored**: `Release/vendor/dvpackager/` holds the DVRescue project's script (BSD 3-Clause, `LICENSE.txt`), the upstream original and a patched copy that the package ships in `bin/` (changes in `PATCHES.md`). The patches add a `bc` stand-in using awk (MSYS2 has no bc), native `cygpath -m` temp paths for dvrescue/ffmpeg, and `-r <segment rate>` on MOV output. Without that rate, ffmpeg 9.0.1's raw DV demuxer reports 60000/1 and the MOV tmcd track breaks the file (`fps 60000 is too large`). vrecord's `_dvpackager` passes `-F/-M/-D/-X`, so dvpackager uses ffmpeg-ma, MediaInfo, DVRescue and xmlstarlet instead of looking for a plain `ffmpeg`. The DV tab's dvpackager options are enabled by the component check. Tested with a 5 s PAL DV file to MKV, and to MOV with `-s -d -t`: 125/125 frames, valid streams, and a tmcd track in the MOV.
- **Deck control, timecode scan, installed-components lights (GTK parity)**: *RS422 deck control and timecode* on the Decklink page drives the packaged `deckcontrol` (`DeckControl`: commands as background processes; while *Deck Control* is ticked, `getcurrentstate` + `gettimecode` are polled every 500 ms, one poll at a time). It has Rewind / Step Back / Play / Stop / Step Fwd / FF / Eject. *Scan timecode types* runs ffmpeg once per `-timecode_format` (all, rp188vitc/vitc2/ltc/any, vitc, vitc2, serial) and lists the `timecode :` it finds; the preview pauses during the scan. The Intensity Pro 4K has no RS-422 port, so deckcontrol reports "Could not open serial port", shown as *No deck*. Config -> *Installed components* (`ComponentStatus`, checked on a worker thread at start-up and on *Re-check*) shows a light per part: green = present, amber = present but missing a feature (ffmpeg-ma without decklink/drawtext, driver without a card), red = required and missing, grey = optional and not installed. Each tooltip gives the use, path and version. Required parts: ffmpeg-ma / ffplay-ma / ffprobe-ma, the Desktop Video driver (`DeckLinkDiscovery::driverVersion()`, via IDeckLinkAPIInformation), bash, the backend script, MediaInfo and xmlstarlet. Optional: deckcontrol, mkvpropedit, mediaconch, mpv, dvrescue, gnuplot, dvpackager. *FFmpeg Status* is filled from the same check. The package now ships deckcontrol.exe, MediaConch.exe (+ LIBCURL.DLL), DVRescue.exe and mpv (`build-windows-portable.sh`); gnuplot's download in the build folder is an HTML page, so gnuplot comes from the system if installed. `VrecordQt6.exe --tab <title>` opens on a tab (used for window captures).
- **ffmpeg-ma rebuilt with drawtext; filter paths; 30 s record stall**: ffmpeg-ma 9.0.1 is now built with `--enable-libfreetype --enable-libharfbuzz --enable-libfontconfig --enable-libfribidi` (recipe: `Release/build-ffmpeg-windows.sh`; run in MSYS2 UCRT64 with `TMPDIR=/tmp`, because Git Bash's Windows TMPDIR fails configure). The views' timecode, labels and *Visual + Numerical* readouts now render. Windows paths inside filters were never escaped correctly: bash 5.2's `patsub_replacement` drops the backslash in `${X//:/\\:}` (the escape is now held in `COLON_ESC`), and an unquoted `C\:` does not survive the graph level anyway. Paths used unquoted (`fontfile=`, `textfile=`) go through `_filter_path` -> `'C\:/...'`, and quoted `file='...'` uses get a real `\:`. `VRECORD_INPUT_TMP_ESC` / `CAP_DISPLAY_TMP_ESC` were never defined (now they are). The font path is converted where it is chosen, because views are built before the later DIR conversion and passthrough exits before it. *Visual + Numerical* sizes its range panel and log strip to the view shape (`NUMERICAL_PANEL_W`, xstack `fill=black`). The drawtext check reads the whole `-filters` list once (`_check_drawtext`); piping it to `grep -q` can block ffplay. **Record start stall**: `df -Ph "$DIR"` (only used for macOS diskutil) sometimes took 30 s+ under MSYS2, since it walks every mount. It now runs only on macOS, and capture starts about 2 s after Record every time. The PC model name now comes from `/proc/registry` instead of a PowerShell query.
- **ffplay monitor: start-up, shape, view switching**: passthrough took 5-7 s to open. About 30 `_maketemp` calls each started mktemp + basename + uname + cygpath (about 0.15 s per process in MSYS2); they now create files in pure bash (noclobber) with the native /tmp path resolved once. The DeckLink grab skips the default probe (`-probesize 32 -analyzeduration 0`), and the GUI's once-per-session orphan sweep runs detached, sparing its own children. The ffplay window now appears about 2 s after pressing Passthrough. View shape: *View shape (monitor)* on the Decklink page is 16:9, 21:9 (43:18 for 3440x1440) or 5:4 (`FFPLAY_VIEW_ASPECT_CHOICE` -> `VRECORD_VIEW_ASPECT`). The Visual view widens its range panel so the composite is exactly that shape, and other views are padded at true geometry (`_fit_view`), so fullscreen fills the monitor. The window opens at 2/3 of the smallest monitor's height (`VRECORD_FFPLAY_HEIGHT`, DPI-corrected). Views: every video view is passed as its own `-vf` (selected first), so **w** in the window cycles them live. Stock ffplay has no 1-9 view keys (9/0 are volume), which would need a patched build. Starting a session unticks *Test signal output* (the session took the card).
- **ffplay monitor (record / passthrough)**: the bundled `ffplay-ma` / `ffmpeg-ma` have no `drawtext` (no freetype). The passthrough *Visual* view burns the timecode in with drawtext, so ffplay rejected the whole graph ("Filter not found") and passthrough ended within about 5 s. `_setup_vrecord_process` now swaps every `drawtext=...` for `null` when the player lacks it, so the scopes still show without text labels. On Windows the window opens 720 px high (`VRECORD_FFPLAY_HEIGHT`) with only `-y` set: ffplay derives the width from the view's aspect, so the window fits the picture exactly (`-x` and `-y` together force a box and letterbox it). `bc` is not in MSYS2, so the duration arithmetic uses awk. `vsignal monitortest <dir> [stop] [ffplay] [pass]` covers all four session variants.
- **Test signal start no longer freezes the GUI**: the GUI path used to run on the UI thread, with 400 ms + 1.5 s `msleep`s (doubled by the teardown-race retry) plus a PowerShell orphan sweep on every stop, for 2 to 7 s of frozen window. It now returns at once: settle -> connector + launch -> verify (and one retry) run off `QTimer::singleShot` steps, and the outcome arrives as `testSignalResult(ok, message)` (failure unticks the box and shows the error). A generation counter bumped by every stop cancels pending steps. The orphan sweep runs once per GUI session (the GUI's feeds are its children); the CLI keeps it on every stop. `vsignal signaltest` now reports `ui-block` (about 0.1 s) and fails over 1 s.
- **Drag and drop**: a folder (or a file, whose folder is used) onto the recording / auxiliary folder boxes; a file onto the playout-file box or the output picture. Anywhere else in the window: a folder sets the recording directory, a file the playout file. A drop a specific box cannot take (a folder on the playout box) is refused there with the no-drop cursor - Qt propagates unaccepted drag events to parents, so the filter accepts with `Qt::IgnoreAction` to stop it reaching the window fallback. Covered by the self-test (19 checks) with synthetic QDragEnter/QDrop events.
- **Output connector persistence**: rebuilding the connector list from the hardware used to drop the saved choice back to Auto. It now restores it, like the input connector.
- **Drag and drop**: folders onto the recording / auxiliary folder boxes (a dropped file uses its folder); media files onto the playout box or straight onto the output picture.
- **fps readout**: counts frames over the last second instead of averaging 1/dt, which overstated bursty feeds (70 "fps" on a 50p input).
- **Icon**: `qt6/resources/vrecord.ico` (the GTK launcher's icon) is embedded as the exe icon (`vrecord.rc`, also for vsignal) and set as the window icon (`vrecord.qrc`).
- **Native preview framing**: the input pane is sized from the detected mode (960x540 for 1080, 648x486 for NTSC 4:3, using the Display Aspect choice for SD). It relaunches when the live mode differs from the one it was sized for.

## Findings
- **No `-re` on DeckLink playout.** The muxer blocks once the card's buffer is full, so the card clock paces it. With `-re` as a second clock, 4K50 HEVC reached only about 34 fps on the wire; without it, a steady 50. (Offline, decode + scale + v210 runs at more than 3x real time, so the pipeline was never the limit.) The playout graph converts to `yuv422p10le` once, then splits for the card (v210) and the pane.
- **Relay must re-pack, not copy**: capture with `-raw_format yuv422p10` (v210 on the wire) and encode `-c:v v210`. With `-c:v copy` the stream keeps the capture's 1/1000000 time base and the muxer fails with "Unsupported video size, framerate or field order". Re-packing stays 10-bit 4:2:2 and holds a steady 50 fps.
- **Intensity Pro 4K quirks**:
  - `bmdDeckLinkStatusVideoInputSignalLocked` reads NO even mid-capture, while `DetectedVideoInputMode` is live. Detection therefore uses the mode without the lock flag (`allowStale`). Idle, the driver keeps the last detected mode.
  - `HDMIOutputActualMode` and `ReceivedEDID` return E_NOTIMPL, so the software cannot see whether the HDMI sink is connected.
  - The output connection is fixed at 0x32 (HDMI + Composite + S-Video); SetInt is accepted but ignored.
  - The card reports full duplex (`dxfu`), so capture and relay to the same card work.
- **"No output on hardware" was the HDMI link, not software.** The driver reported normal playout (busy=2, correct mode, `012v` pixel format) while the monitor showed "no signal". Direct SDK output (`vsignal sdktest`) and Resolve were dark too. A cable replug restored the handshake, after which ffmpeg, SDK, relay and file playout all displayed. If the output goes dark again, replug the cable before debugging.
- ffmpeg 9.0.1 `decklink_enc` uses the SDK 14.2.1 compat ABI (`IDeckLinkOutput_v14_2_1`, its own frame class). It works with driver 16.0.
- Startup bug (fixed): textChanged handlers synced the whole UI into the config while `populateFromConfig()` was still filling widgets, and the self-test ran on every launch. Together they wiped `DIR`/`ID` and leaked `selftest-play.mkv`. Syncs are now suppressed while populating, the self-test runs only with `--self-test`, and it checks that every setting survives.
- Shell fixes: `Hp50`/`Hp59`/`Hp60` were missing from the aspect tables ("the standard wasn't set to an expected..."), and `_frames_to_hhmmss` printed `invalid number` for times under 1 s because bc prints `.033`.

## Build and test
- Build and package: `Release/build-windows-portable.sh` (MSYS2 UCRT64), as CI does (`.github/workflows/build-windows.yml`); see BUILD.md.
- `Vrecord.exe --self-test` runs the GUI's checks on a throwaway config and writes `VrecordQt6-selftest.log`.
- `Vrecord.exe --cli ...` drives the GUI by name and records end to end without hardware (`--test-signal`); see `qt6/CLI.md`.
- `vsignal probe`: driver state (connections, pass-through mode, detected input, output mode, pixel format, busy).
- `vsignal sdktest [MODE] [SECONDS]`: colour bars straight through SDK 16 with driver-allocated frames, to tell card or cabling problems from ffmpeg ones.
- `vsignal setout <mask>`: write and read back the output connection.
- `vsignal signaltest`: the GUI's test signal across SD/HD/UHD patterns; reports the mode the card actually outputs.
- `vsignal monitortest <OUT_DIR> [stop]`: records 8 s (or until Stop with `stop`) with the ffplay window off, and checks that frames and levels reach the GUI and the recording completes.
- `vsignal transporttest [FILE]`: on the card, with the GUI's backend code and a throwaway config, checks relay → playout alongside preview → pause holds the on-wire frame → step +1 → resume → relay halts the file → Play resumes from the halted frame. Close the GUI first, since it holds the card.

## Known gaps
- FFV1 10-bit at 1080p50 encodes slower than real time on the test PC. A 10 s capture queued about 5 GB of frames in RAM before draining, so long HD FFV1 captures need a faster CPU or a lighter codec.
- The shell's `_review_option` and STANDARD_OPTIONS still only accept HD standards with `HD_CHOICE=true`; the Qt frontend sets it on save.

## Installer, portable package and updates (2026-11-13)
- **Two Windows packages** per release: `vrecord_<tag>_windows_x86_64_setup.exe` (NSIS, `Release/windows-installer.nsi`, built by `Release/build-windows-installer.sh`) and `vrecord_<tag>_windows_x86_64_portable.zip`. The portable package carries `portable.txt`; the installer drops it, along with run logs and local settings from a developer's package folder.
- **Installer**: per user, no admin rights, into `%LOCALAPPDATA%\Programs\vrecord`. It adds Start Menu shortcuts (Qt6, legacy GTK, uninstall), an optional desktop shortcut and an Apps & features entry, and warns when Desktop Video (DeckLink COM class) or a bash is missing. Silent mode: `setup.exe /S /D=<folder>` (`/D=` last, unquoted). The install folder always ends in `vrecord`, so the uninstaller's recursive delete can never hit a shared folder. The uninstaller removes a desktop shortcut only if the installer made it.
- **Updater** (`qt6/src/UpdateManager.*`, Config > Updates): modes Off / notify (default) / download automatically and install on close, plus "Check for updates" and "Install and restart".
  - It reads the latest *published* GitHub release of `VRECORD_UPDATE_REPO` (CMake cache variable; CI sets it to the building repository). It compares the release tag with `VERSION` from the `vrecord` script, which CMake stamps into the app, and checks at most once a day, 5 s after start.
  - It picks the asset for this copy and refuses it unless `SHA256SUMS.txt` lists a matching hash.
  - Portable copies unpack the zip with Windows' `tar.exe` into a staging folder.
  - `apply-update.ps1` waits for vrecord to exit. It then runs the setup silently, or robocopies the staging folder over the package (user files stay), and restarts vrecord only for "Install and restart". It runs robocopy by full path through `Start-Process`: started from MSYS, PATH/PATHEXT can be missing, and then `& robocopy` is "a document".
  - The updater never prompts during a recording and refuses to install while one runs.
- **Release check**: `build-and-release.yml` fails when the tag's numbers don't match `VERSION`, since the updater would otherwise offer the release forever or never.
- **Tests**: `VrecordQt6.exe --update-test <release JSON url> [--expect-fail] [--apply]` runs the updater headless (`VRECORD_UPDATE_API`). `Release/ci/windows-update-tests.sh <pkg> <zip> <setup>` (CI, and run locally) builds a fake v9999.1.1 release from file:// URLs and checks:
  - the portable update, and that a wrong SHA256 is refused;
  - the portable apply (files replaced, user files kept);
  - silent install (files, no portable.txt, no logs, uninstall entry, Start Menu);
  - the installed copy updating itself through the silent setup;
  - silent uninstall (all removed, desktop untouched).
- Gotcha: to MSYS `cp`, `vrecord` and `Vrecord.exe` are the same name, so cp skips the backend script. Copy package trees with robocopy (or tar).

## Build and Release workflow (2026-11-14)

`release.yml` became `build-and-release.yml` ("Build and Release"). Push `v<VERSION>` (e.g. `v2026.03.03`) for a full release, created as a draft to publish by hand. Push `v<VERSION>-<suffix>` (e.g. `v2026.03.03-test1`) for a pre-release, published straight away; the Windows updater never offers those. A manual run with create_release can also create the tag. Each platform's packages are separate CI artifacts: Linux .deb, Linux AppImage (portable), Windows setup.exe, Windows portable zip, and macOS per architecture.

## Input following, aspect detection, capture channels, Opus, 16-bit audio (2026-11-14)

- **Standard** has an **Auto** entry (the default; saved as `STANDARD_ENFORCE_CHOICE=false`, with the standard last followed in `STANDARD_CHOICE` for the shell). Auto follows the mode the card locks on the input (the preview relaunches at the new raster) and is held from the start of a session to its end. A standard picked from the list (`STANDARD_ENFORCE_CHOICE=true`) turns that off: the preview captures the chosen standard with `-format_code` (no autodetect, no relaunch), and an input in another mode is reported once in the activity log. The line under the box says which of the three applies.
- **Video Input**, **Video Output**, **Audio Input** and the **Standard** list offer only what the selected card reports (`BMDDeckLinkVideoInputConnections`, `...VideoOutputConnections`, `...AudioInputConnections`, and the input display modes). A saved choice the card does not have is replaced by one it has. Audio inputs gained the backend names `Analog (XLR)`, `Analog (RCA)` and `Microphone` for the cards that report them.
- **Display Aspect Ratio** follows the input unless its own **Enforce manual selection** box (`ASPECT_ENFORCE_CHOICE`) is ticked:
  - HD, 2K and UHD standards are always 16/9.
  - PAL: the preview pipe carries the input's first two lines (line 23 / 336) at full width under the picture. `Wss.h` decodes the widescreen signalling there (run-in and start-code correlation, biphase bits, odd parity), and a reading has to be stable for about 1.5 s before it counts. Code `1110` (16:9 anamorphic) sets 16/9 and every other WSS group sets 4/3. A line without WSS leaves the choice alone. NTSC has no in-picture signal, so it stays manual.
- **Capture channels**: 2 / 4 / 8 / 16. The card captures 2, 8 or 16; "4" captures 8 and meters 1-4. With 2, the mappings that read channels 3 & 4 are disabled, and the shell refuses them too.
- **Audio codec**:
  - Opus is added (`-b:a 192k`, 48 kHz). It uses libopus when ffmpeg has it, and otherwise ffmpeg's experimental native encoder.
  - Opus muxes only into MKV and MP4: the GUI disables it for other containers and the shell refuses it.
  - The Windows ffmpeg-ma is built with libopus (`opus:p` in CI). For a local build, install `mingw-w64-ucrt-x86_64-opus`.
- **Audio bit depth**: 24-bit / 16-bit (`AUDIO_BIT_DEPTH_CHOICE`) for PCM and FLAC. It is disabled for AAC and Opus. The GUI labels the codecs "PCM" and "FLAC"; the shell keeps the old "24-bit PCM" and "24-bit FLAC" values so existing configs still load.

## Package names and the GTK output page (2026-11-14)

- **One naming scheme everywhere**: the build scripts now write the release asset names directly, as `vrecord_<version>_<platform>_<arch>[_kind].<ext>`. CI no longer renames anything.
  - `build-deb.sh` → `vrecord_<v>_linux_amd64.deb`
  - `build-appimage.sh` → `vrecord_<v>_linux_x86_64.AppImage`
  - `build-windows-portable.sh` → `vrecord_<v>_windows_x86_64_portable.zip`
  - `build-windows-installer.sh` → `vrecord_<v>_windows_x86_64_setup.exe`
  - `Release_Mac.sh` / `build-mac-app.sh` → `vrecord_<v>_macos_<arch>.dmg` / `.app.zip`. The universal build is named `_macos_universal` now; before, it had no arch suffix.
  - The macOS CI artifact no longer carries the raw `vrecord.app` folder: the `.app.zip` keeps its permissions and symlinks.
  - The unpacked Windows package folder stays `Release/artifacts/vrecord_windows_<v>/`, because `agent-build.cmd` and the tests use that path.
- **GTK GUI: the Output tab is gone**, matching Qt6. The test signal controls now sit on the Video Preview tab's output side, in this order:
  1. the relay output device;
  2. the *Relay live feed* and *Test signal output* ticks, side by side;
  3. a *Signal and audio generator* frame with the pattern and audio lists;
  4. the output picture and status;
  5. a *Playout controls* frame with file auto-detect, transport and scrub.
  The settings tabs are now Decklink, DV, Audio, Config and Video Preview. The config variables are unchanged.
