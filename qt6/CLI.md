# Vrecord Qt6 command line

`VrecordQt6 --cli` runs the Qt6 frontend without a visible window and drives it by name. It builds the same window the GUI shows, offscreen:

- **Settings** are applied by operating their control (combo box, check box, text box, input radio). The GUI's rules apply: a codec the container cannot hold is refused with the GUI's reason, and a disabled control cannot be set.
- **Actions** call the slot their button calls. Record runs the same backend command, with the same validation and error handling.

The GUI and the command line therefore cannot drift apart. The self-test checks this: every control in the window must have a setting name or an action name (`VrecordQt6 --cli parity` lists any that do not).

## Usage

```
VrecordQt6 --cli [options] COMMAND [ARGS] [; COMMAND [ARGS] ...]
```

From a checkout, point it at the checkout and the vendored tools:

```
VRECORD_PACKAGE_ROOT=$PWD PATH=$HOME/vrecord-build/linux-deps/bin:$PATH qt6/build/VrecordQt6 --cli help
```

From a package, run the packaged binary the same way (the AppImage takes the same arguments).

### Options

| Option | Effect |
|---|---|
| `--config FILE` | Settings file. Default: the GUI's `~/.vrecord.conf`. |
| `--scratch` | Work on a copy of the settings. Nothing is saved back, and recordings go to a new folder under the state directory (`cli-output/`) unless `--set DIR=...` names one. |
| `--set KEY=VALUE` | A setting, applied through its control before the commands run. Repeatable. |
| `--test-signal` | Sessions record the backend's built-in test signal (bars and tone on 8 channels) instead of a capture device. Needs no hardware. Implies `--scratch`. |
| `--monitor` | Show the session monitor. By default there is none, and a session ends on its recording time or when the command line stops it. |
| `--show` | Show the window while the commands run. |
| `--report FILE` | Write a JSON report of every step, its checks and the files it produced. |
| `--clean` | Delete a scratch run's recording folder when every step passed. A failing run keeps its files. |
| `--verbose` | Print the activity log as it happens. |

`run` and `matrix` also imply `--scratch`, so automated runs never change the user's settings or write into their recording folder. Scratch runs write their session log to `VrecordQt6-backend-cli.log` (the self-test to `VrecordQt6-backend-selftest.log`), so the log of the user's last session stays as it was.

The exit code is 0 when every step passed and 1 otherwise. Options are parsed before the first command; `;` (quoted or escaped in the shell) separates commands that run in the same window, in order.

### Commands

| Command | GUI equivalent | Notes |
|---|---|---|
| `settings [KEY...]` | every control | Value of each setting, and the values the GUI offers right now (unavailable ones marked). |
| `get KEY` | | One value. |
| `set KEY=VALUE...` | the controls | Refused exactly where the GUI refuses. |
| `save` | Save Settings | |
| `summary` | Summary and Validation panels | Fails when validation reports an error. |
| `devices` | Refresh Devices | DeckLink devices, with what each card has: video inputs and outputs, audio inputs, the modes it can capture, and the card's own input status (signal locked, detected mode, what is using it). The GUI offers exactly these inputs and modes. |
| `uvc-devices` | UVC tab refresh | Devices and the chosen device's modes. |
| `aja-devices` | AJA tab refresh | The AJA cards vrecord-aja sees, with each card's serial number, driver, video inputs, audio inputs and channel count, then what the chosen card's video input carries now (a standard, `none` or `unsupported`). With `VRECORD_AJA_SIMULATE=1` the helper's simulated card (`sim`) is listed too. |
| `audio-devices` | Audio tab refresh | The audio-only input's devices (DirectShow, AVFoundation or ALSA), plus `Blackmagic`, the DeckLink card's own audio. |
| `uvc-controls [NAME=VALUE...]` | UVC device controls | List, or set by name (`brightness=140`, `input=Composite`, `standard=NTSC-M`). The GV-USB2 direct (macOS, `gvusb2:video`): `input=S-Video`, the picture controls and the signal line; its standard follows the UVC size and rate. |
| `uvc-reset` | Defaults | |
| `record [SECONDS]` | Record | Records for SECONDS (or the configured recording time), then checks the result. With Input Mode Audio it checks a WAV / FLAC with no video, the codec and bit depth, sample rate and channels. |
| `passthrough SECONDS` | Passthrough | Stopped after SECONDS, as closing its window does. |
| `audio-check SECONDS` | Audio Check | Same. |
| `preview SECONDS` | Start Preview | Fails when no frame arrives, or when the card (DeckLink or AJA) reports no signal on its input (the GUI shows NO INPUT SIGNAL over the pane). With no frames it prints the preview's last status (why it did not start). |
| `scopes SECONDS` | Scopes tab | The preview with the scopes' feed (Scopes on) for SECONDS: fails when no scope frame arrives. Prints the last frame's raster, line standard and Y / Cb / Cr ranges (10-bit codes), and saves one image of each scope (`scope-waveform.png`, `scope-vectorscope.png`, `scope-parade.png`) and of the picture the scopes read (`scope-video.png`, at the display aspect) in the recording folder. |
| `scope-settings [NAME=VALUE...]` | Scopes tab, its pop-outs, the group window | List, or set by name: `enabled=on`, `group=open`, `group.layout=quad`, and per panel (`mini`, `group1`-`group4`) `PANEL.type` (`waveform`, `vectorscope`, `parade`, or `video`: the picture itself, with `PANEL.videoField=all / 1 / 2`), `PANEL.popped=on` and each scope's settings (`mini.wfmUnits=mv`, `group2.vecGraticule=both`, `group3.paradeChannel=g` ...). The group window's four places start as the waveform monitor, the vectorscope, the RGB parade and the video. |
| `play-file [FILE] [SECONDS]` | Play File to Output | |
| `pause` | play / pause | |
| `step FRAMES` | step buttons | `-100`, `-1`, `1`, `100`, or any count. |
| `seek TIMECODE` | timecode box | |
| `stop-output` | Stop Output | |
| `test-signal on\|off` | Test signal output | |
| `apply-connector` | Video Output connector | Prints the connectors the card has on. Auto follows the output standard: NTSC / PAL on Composite and S-Video, HD on Component (HDMI / SDI stay on). |
| `deck VERB [PARAM]` | RS-422 deck buttons | `play`, `stop`, `rewind`, `fastforward`, `stepforward`, `stepback`, `eject`, `gototimecode TC`. |
| `timecode-scan` | Scan timecode types | |
| `components` | Config tab indicator lights | Fails when a required tool is missing. |
| `update-check` / `update-install` | Check for updates / Install and restart | |
| `wait SECONDS` | | For plans. |
| `run PLAN.json` | | A plan of steps, repeated for load tests. |
| `matrix [SECONDS]` | | Records every video codec, container and audio codec combination the GUI offers. |
| `parity` | | GUI controls without a command-line name. |

Settings outside the backend's config file have their own names: `UVC_FOLLOW_SIGNAL`, `DECK_CONTROL`, `UPDATE_MODE`. `DURATION` takes `H:M:S` or seconds.

`DEVICE_INPUT_CHOICE=4` is Input Mode AJA. `AJA_DEVICE_CHOICE` takes a card from `aja-devices` (its serial number, or `sim`), and the AJA tab's other choices are `AJA_VIDEO_INPUT_CHOICE`, `AJA_AUDIO_INPUT_CHOICE`, `AJA_NTSC_SETUP_CHOICE` and `AJA_COMPONENT_LEVELS_CHOICE`. A video input or audio source the chosen card does not have is refused, as the GUI greys it out.

`STANDARD_CHOICE` takes `Auto` or a standard. With `Auto` the Standard follows the mode the card locks on its input, and is held from the moment a session starts until it ends. A standard given by name is captured as it is. `summary` shows the standard in use.

`VIDEO_INPUT_CHOICE`, `AUDIO_INPUT_CHOICE`, `VIDEO_OUTPUT_CONNECTION_CHOICE` and the standards offer only what the selected card has. A saved choice the card does not have is replaced by one it has, and the activity log says so. Without a card, every choice the backend knows is offered.

## What a recording is checked for

After `record`, the step passes only when all of these hold:

- the backend exited with status 0;
- the file exists, in the container chosen, with the chosen video codec (v210 or 8-bit uncompressed by bit depth) and audio codec (24- or 16-bit PCM by bit depth);
- an FFV1, HuffYUV or uncompressed recording from a card, a UVC device or the test signal is 4:2:2 at the chosen bit depth (the test signal records 10-bit FFV1 at either depth);
- its duration is within one second of the recording time;
- the whole file decodes without an error;
- the side files that were chosen exist: the access MP4 (which also has to decode), the framemd5 and the QCTools report;
- the capture card did not report a missing input signal during the recording (the GUI shows the same warning when the session ends).

The report lists every check, the probe results and every file the session wrote.

## Examples

Record ten seconds of the test signal as ProRes in QuickTime, and keep the report:

```
VrecordQt6 --cli --test-signal --report report.json \
  --set ID=check --set CONTAINER_CHOICE=QuickTime --set VIDEO_CODEC_CHOICE=ProRes record 10
```

Every codec and container combination, two seconds each:

```
VrecordQt6 --cli --test-signal --report matrix.json matrix 2
```

A load test (`qt6/tests/e2e-load.json`: five rounds of recordings, passthrough and audio check):

```
VrecordQt6 --cli --test-signal --report load.json run qt6/tests/e2e-load.json
```

A real capture from the DeckLink card, with the user's settings:

```
VrecordQt6 --cli --set ID=tape042 record 3600
```

A capture that stops with MISRC GUI's level autostop (tape end) on the same computer, and on nothing else MISRC GUI does; the recording time is only a ceiling:

```
VrecordQt6 --cli --set ID=tape042 --set MISRC_STOP_LINK_CHOICE=true \
  --set MISRC_STOP_ON_LEVEL=true --set MISRC_STOP_ON_DROPOUT=false --set MISRC_STOP_ON_TIMER=false \
  --set MISRC_STOP_ON_MANUAL=false --set MISRC_STOP_ON_OTHER=false record 14400
```

The step then reports the duration check as failed (the recording ended before its time); the activity log (`--verbose`) shows `MISRC GUI link: misrc-gui stopped (level) - stopping the recording`.

## Testing without hardware

- `--test-signal` records the backend's built-in test signal in place of a capture device.
- `VRECORD_AJA_SIMULATE=1` adds vrecord-aja's simulated AJA card (`sim`): colour bars with a moving block, a 440 / 880 Hz tone and a running timecode, in the Standard asked for. `VRECORD_AJA_SIM_STANDARD` sets what its input carries (a code such as `pal` or `Hi59`, or `none` for no signal). `VRECORD_AJA_SIM_STANDARD_FILE` names a file it reads again every second, so a test can change the input while it runs. Preview, Record, Passthrough and Audio Check run as for a real card:

```
VRECORD_AJA_SIMULATE=1 VrecordQt6 --cli --scratch --set DEVICE_INPUT_CHOICE=4 --set AJA_DEVICE_CHOICE=sim aja-devices \; preview 3 \; record 5
```

That is the Linux and macOS form: the variable goes before the program. On macOS the program is `"vrecord Qt6.app/Contents/MacOS/VrecordQt6"`. On Windows, set the variable in the console first, then run `VrecordQt6.exe` from the package folder:

- Command Prompt: `set VRECORD_AJA_SIMULATE=1`, then the same arguments with a bare `;` between the commands.
- PowerShell: `$env:VRECORD_AJA_SIMULATE = "1"`, then the same arguments with `';'` between the commands.

## MISRC GUI stop link

Config > MISRC GUI (settings `MISRC_STOP_LINK_CHOICE` and `MISRC_STOP_ON_LEVEL` / `_DROPOUT` / `_TIMER` / `_MANUAL` / `_OTHER`) links vrecord with MISRC GUI on the same computer (TCP 127.0.0.1:28092; Windows, macOS and Linux). MISRC GUI sends every recording stop with its reason, and vrecord stops its own recording for the reasons ticked. vrecord sends its stops the same way (`manual`, `timer`, `error`, `external`, `exit`); MISRC GUI follows them when Follow external stop is on in its Record Control window. `MISRC_STOP_CALLOUT_PORT` (environment) changes the port, `0` turns the link off. The protocol: MISRC GUI's `docs/STOP_CALLOUT.md`.

## VBI lines

Three ways to keep the vertical blanking interval (teletext, closed captions, VITC, WSS, test lines) in the recording:

- **UVC, VBI pin mode.** A device that delivers the VBI lines with the picture lists `720x608` (PAL) or `720x512` (NTSC) as a size: the picture with the 32 VBI rows above it, as in D-10 / IMX. Choose it with `UVC_SIZE_CHOICE=720x608` or `720x512`. The GV-USB2 lists these sizes with a GV-USB2-Universal driver that has the VBI frame mode: the kernel driver on Linux, the DirectShow filter on Windows, and on macOS the GV-USB2 direct capture, which runs `gvusb2-capture --vbi`. The recording keeps every row and flags the pixel aspect (the PAL / NTSC SAR choices), not a display aspect, so the picture keeps its shape. `UVC_VBI_PREVIEW` (default `true`) shows the whole frame in the preview; `false` shows the picture only. `UVC_VBI_ACCESS_CROP` (default `true`) leaves the VBI rows out of the access MP4 (720x576 / 720x480); `false` keeps the whole frame there too. The scopes read what the preview shows: with the VBI rows shown they take the whole frame (their status line reads `720x608 (32 VBI rows + 576), 625 lines (PAL)`), the waveform monitor plots the VBI lines with the picture, and the vectorscope's and the RGB parade's Active area leave them out (Full takes them); with `UVC_VBI_PREVIEW=false` they take the picture only. The ingest log notes the VBI rows and what the access MP4 holds.
- **DeckLink, every VBI line above the picture.** `DECKLINK_VBI_FRAME=true` (default `false`) records NTSC and PAL from the card at the VBI pin mode sizes, with each VBI line the card gives as a row above the picture: PAL `720x608`, 32 rows (lines 7-22 and 320-335) above the 576-line picture; NTSC `720x512`, 26 rows (lines 8-20 and 270-282) above the whole 486-line picture. The rows alternate between the fields in the picture's field order (PAL: row 0 is line 7, row 1 line 320; NTSC, lower field first: row 0 is line 270, row 1 line 8), so the frame stays one interlaced picture. The card hands the lines over as ancillary data (the DeckLink SDK's `GetBufferForVerticalBlankingLine`). Blackmagic documents this for SDI inputs and says the lines a card gives depend on its model; a line the card does not give is black. The capture log and the session's ingest log (`vbi_frame_card`) say which lines the card gave, and `vbi_frame` notes the rows and what the access MP4 holds. HD and the test signal are recorded as before. As with every NTSC and PAL recording from the card, the recording flags the pixel aspect (the PAL / NTSC SAR choices), so the picture keeps its shape. `DECKLINK_VBI_PREVIEW` (default `true`) shows the VBI rows in the preview; `false` shows the picture only. The preview captures at 10 bits while the VBI frame is on, because some cards give the VBI lines only with 10-bit frames; an 8-bit recording from such a card logs a warning. `DECKLINK_VBI_ACCESS_CROP` (default `true`) leaves the VBI rows out of the access MP4 (720x576 / 720x480); `false` keeps the whole frame there too. The relay always takes the picture only. The scopes read what the preview shows, as with UVC: the whole frame with the VBI rows shown (NTSC: 26 VBI rows + 486), the picture only with `DECKLINK_VBI_PREVIEW=false`. It needs the `vbi_frame` option of ffmpeg-ma's decklink input (vrecord's ffmpeg-ma patch 0104), which the packages have on Windows, macOS and Linux. With an ffmpeg-ma without it, `--set` refuses `DECKLINK_VBI_FRAME=true`, and an NTSC or PAL recording with the setting already on stops with a message.
- **DeckLink, up to three VBI lines into the picture.** `DECKLINK_VBI_LINE_1`, `_2` and `_3` take `Off` or a line number from 1 to 30: up to three VBI lines the card carries into the captured picture, through the DeckLink SDK's VANC source line mapping (for example 21 for NTSC closed captions, 22 or 23 for PAL WSS or teletext). Which inputs a card does this on depends on its model. On a card without the mapping, the choices are greyed out and `--set` refuses them. The lines are set when a preview or recording starts and handed back when the card is idle; the session's ingest log records the lines the card took.

## Plans

A plan is JSON. Each step is a command line, written as a string, an array, or `{"cmd": ..., "args": [...]}`:

```json
{
  "repeat": 3,
  "stopOnFailure": false,
  "set": {"ID": "soak", "MP4_CHOICE": "true"},
  "steps": [
    "set CONTAINER_CHOICE=Matroska VIDEO_CODEC_CHOICE=\"FFV1 version 3\"",
    "record 30",
    "passthrough 5",
    ["wait", "2"]
  ]
}
```

Each `record` step in a plan gets a name of its own (`ID_r001_s002`), because the backend never overwrites a recording.
