#!/usr/bin/env bash
# Tests for the built Windows portable package (no capture hardware needed).
#   bash Release/ci/windows-package-tests.sh <package dir>
# Exits non-zero if any test fails; prints a PASS/FAIL line per test.
set -uo pipefail
PKG="$(cd "${1:?usage: windows-package-tests.sh <package dir>}" && pwd)"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="$(mktemp -d)"
export MSYS2_ARG_CONV_EXCL='*' MSYS_NO_PATHCONV=1
FAILS=0
pass() { echo "PASS  $*" ; }
fail() { echo "FAIL  $*" ; FAILS=$((FAILS + 1)) ; }
# run a packaged tool with only the package and Windows on PATH: proves it is
# self-contained (no MSYS2 DLLs leaking in from the build environment)
isolated() { /usr/bin/env -i PATH="$PKG/bin:$PKG:/c/Windows/System32:/c/Windows" SYSTEMROOT='C:\Windows' "$@" ; }

echo "=== package: $PKG"

# which package this is:
#   qt6       release Qt6 package: the Qt6 app is Vrecord.exe, no gtkdialog
#   gtk       release GTK package: Vrecord.exe is the GTK launcher, no Qt
#   combined  development folder: VrecordQt6.exe + the GTK launcher
if [[ -f "$PKG/VrecordQt6.exe" ]] ; then
    FLAVOUR=combined ; APP="$PKG/VrecordQt6.exe"
elif [[ -f "$PKG/Qt6Core.dll" ]] ; then
    FLAVOUR=qt6 ; APP="$PKG/Vrecord.exe"
else
    FLAVOUR=gtk ; APP=""
fi
echo "=== flavour: $FLAVOUR"
case "$FLAVOUR" in
    qt6)
        [[ -f "$PKG/Vrecord.exe" ]] && pass "Qt6 package: the app is Vrecord.exe" || fail "Qt6 package: Vrecord.exe missing"
        [[ ! -e "$PKG/bin/gtkdialog.exe" ]] && pass "Qt6 package carries no gtkdialog" || fail "Qt6 package carries gtkdialog"
        ;;
    gtk)
        [[ -f "$PKG/Vrecord.exe" ]] && pass "GTK package: the launcher is Vrecord.exe" || fail "GTK package: Vrecord.exe missing"
        qt_left="$(find "$PKG" -maxdepth 1 -iname 'Qt6*.dll' -o -maxdepth 1 -iname 'VrecordQt6.exe' | head -n 1)"
        [[ -z "$qt_left" ]] && pass "GTK package carries no Qt" || fail "GTK package carries Qt ($qt_left)"
        ;;
esac

# ---- scripts parse
for script in "$PKG/vrecord" "$PKG/bin/dvpackager" ; do
    if bash -n "$script" ; then pass "bash -n $(basename "$script")" ; else fail "bash -n $(basename "$script")" ; fi
done

# ---- ffmpeg-ma features vrecord depends on (read whole lists: no grep -q pipes)
DEVICES="$(isolated "$PKG/bin/ffmpeg-ma.exe" -hide_banner -devices 2>&1)"
FILTERS="$(isolated "$PKG/bin/ffplay-ma.exe" -hide_banner -filters 2>&1)"
[[ "$DEVICES" == *" decklink "* ]] && pass "ffmpeg-ma has decklink in/out" || fail "ffmpeg-ma has decklink in/out"
# vrecord patch 0104 (tested end to end by the Linux build, against a
# stand-in DeckLink library)
DLOPTS="$(isolated "$PKG/bin/ffmpeg-ma.exe" -hide_banner -h demuxer=decklink 2>&1)"
[[ "$DLOPTS" == *"-vbi_frame "* ]] && pass "ffmpeg-ma's decklink input has vbi_frame" || fail "ffmpeg-ma's decklink input has vbi_frame"
[[ "$FILTERS" == *" drawtext "* ]] && pass "ffplay-ma has drawtext" || fail "ffplay-ma has drawtext"
# Opus recording (vrecord falls back to the experimental native encoder, but
# the package is built with libopus)
ENCODERS="$(isolated "$PKG/bin/ffmpeg-ma.exe" -hide_banner -encoders 2>&1)"
[[ "$ENCODERS" == *" libopus "* ]] && pass "ffmpeg-ma has libopus" || fail "ffmpeg-ma has libopus"
# the audio encodes the GUI offers: 16/24-bit PCM + FLAC, Opus (MKV / MP4)
for enc in "mkv:-c:a pcm_s16le" "mkv:-c:a flac -sample_fmt s16" "mkv:-c:a flac -sample_fmt s32 -bits_per_raw_sample 24" \
           "mkv:-c:a libopus -b:a 192k" "mp4:-c:a libopus -b:a 192k" ; do
    ext="${enc%%:*}" ; opts="${enc#*:}"
    # shellcheck disable=SC2086
    if isolated /usr/bin/timeout -k 5 60 "$PKG/bin/ffmpeg-ma.exe" -hide_banner -loglevel error -y -f lavfi -i "sine=d=1:sample_rate=48000" \
         $opts "$(cygpath -w "$WORK/audio-test.$ext")" < /dev/null > "$WORK/enc.out" 2>&1 ; then
        pass "audio encode: $opts -> .$ext"
    else
        fail "audio encode: $opts -> .$ext ($(head -c 200 "$WORK/enc.out" | tr '\n' ' '))"
    fi
done

# ---- every bundled tool starts from the package alone
tool() {   # tool <label> <expected text> <command...>
    local label="$1" expect="$2" ; shift 2
    local out
    # output to a FILE, not a pipe: a launcher whose child keeps the pipe
    # open (mpv.com -> mpv.exe) would block $(...) past the timeout;
    # -k: hard kill if the program ignores the polite signal
    isolated /usr/bin/timeout -k 5 30 "$@" < /dev/null > "$WORK/tool.out" 2>&1
    out="$(head -20 "$WORK/tool.out")"
    if [[ "$out" == *"$expect"* ]] ; then pass "runs standalone: $label" ; else fail "runs standalone: $label -> $(echo "$out" | head -2 | tr '\n' ' ')" ; fi
}
tool ffmpeg-ma    "ffmpeg version"        "$PKG/bin/ffmpeg-ma.exe" -hide_banner -version
tool ffplay-ma    "ffplay version"        "$PKG/bin/ffplay-ma.exe" -hide_banner -version
tool ffprobe-ma   "ffprobe version"       "$PKG/bin/ffprobe-ma.exe" -hide_banner -version
tool MediaInfo    "MediaInfo"             "$PKG/bin/MediaInfo.exe" --Version
tool MediaConch   "MediaConch"            "$PKG/bin/MediaConch.exe" --version
tool DVRescue     "DVRescue"              "$PKG/bin/DVRescue.exe" --version
# mpv.com: the console front end of mpv.exe (GUI subsystem, prints nothing)
tool mpv          "mpv v"                 "$PKG/bin/mpv.com" --version
tool xmlstarlet   "1.6"                   "$PKG/bin/xml.exe" --version
tool deckcontrol  "getcurrentstate"       "$PKG/bin/deckcontrol.exe"
tool mkvpropedit  "mkvpropedit"           "$PKG/bin/mkvpropedit.exe" --version
# vrecord-aja: the AJA capture helper (Qt6 and combined packages). Its
# simulated card needs no card: the stream it writes reads back, and through
# a pipe (binary stdout, as the backend runs it) ffmpeg takes every frame
if [[ "$FLAVOUR" != gtk ]] ; then
    if [[ -f "$PKG/bin/vrecord-aja.exe" ]] ; then
        tool vrecord-aja "vrecord-aja 1."  "$PKG/bin/vrecord-aja.exe" --version
        AJA_OUT="$(cygpath -m "$WORK/aja-sim.mkv")"
        if isolated VRECORD_AJA_SIM_FAST=1 /usr/bin/timeout -k 5 60 "$PKG/bin/vrecord-aja.exe" --capture --device sim --standard ntsc \
                --frames 10 -o "$AJA_OUT" < /dev/null > "$WORK/aja.out" 2>&1 ; then
            read_back="$(isolated "$PKG/bin/ffprobe-ma.exe" -v error -count_frames -select_streams v:0 \
                         -show_entries stream=width,height,nb_read_frames -of csv=p=0 "$AJA_OUT" 2> /dev/null | tr -d '\r' | grep -m1 .)"
            [[ "$read_back" == "720,486,10" ]] && pass "vrecord-aja: the simulated card's stream reads back (10 NTSC frames)" \
                || fail "vrecord-aja: the simulated card's stream reads back (got '${read_back}')"
        else
            fail "vrecord-aja: simulated capture ($(head -c 300 "$WORK/aja.out" | tr '\n' ' '))"
        fi
        piped="$(isolated VRECORD_AJA_SIM_FAST=1 /usr/bin/timeout -k 5 60 "$PKG/bin/vrecord-aja.exe" --capture --device sim --standard pal \
                     --frames 25 -o - 2> "$WORK/aja-pipe.err" < /dev/null \
                 | isolated /usr/bin/timeout -k 5 60 "$PKG/bin/ffmpeg-ma.exe" -hide_banner -v error -r:v 25 -f matroska -i pipe:0 \
                     -map 0:v:0 -f framecrc - 2>&1 | tr -d '\r' | grep -c '^0,')"
        [[ "$piped" == "25" ]] && pass "vrecord-aja: its stream through a pipe into ffmpeg (25 PAL frames)" \
            || fail "vrecord-aja: its stream through a pipe into ffmpeg (${piped} frames; $(head -c 300 "$WORK/aja-pipe.err" | tr '\n' ' '))"
    else
        fail "vrecord-aja.exe packaged"
    fi
fi
# gtkdialog: the GTK interface (GTK and combined packages only)
if [[ "$FLAVOUR" != qt6 ]] ; then
    if [[ -f "$PKG/bin/gtkdialog.exe" ]] ; then
        tool gtkdialog "gtkdialog"        "$PKG/bin/gtkdialog.exe" --version
    else
        fail "gtkdialog.exe packaged"
    fi
fi

# ---- dvpackager end to end on a synthetic PAL DV file (MKV, and MOV with the
# split options vrecord passes): needs ffmpeg-ma, dvrescue, mediainfo, xmlstarlet
DVDIR="$WORK/dv"
mkdir -p "$DVDIR"
DV="$(cygpath -m "$DVDIR/dvtest.dv")"
if PATH="$PKG/bin:$PATH" ffmpeg-ma.exe -hide_banner -loglevel error -f lavfi -i testsrc=size=720x576:rate=25 \
        -f lavfi -i "sine=frequency=1000:sample_rate=48000" -t 5 -target pal-dv -y "$DV" ; then
    for case in "mkv:" "mov:-s -d -t" ; do
        ext="${case%%:*}" ; opts="${case#*:}"
        rm -f "$DVDIR"/dvtest_part*.* "$DVDIR"/dvtest.dv.dvrescue.xml
        # shellcheck disable=SC2086
        # /usr/bin/bash, NOT `bash`: with the package first on PATH that is
        # bin/bash.exe, the windowless GUI wrapper, which starts
        # C:\msys64's bash - on a runner a second MSYS2 runtime next to the
        # build's (D:\a\_temp\msys64), so sed/basename/dirname came back
        # empty and dvpackager wrote to "/.mkv"
        PATH="$PKG/bin:$PATH" /usr/bin/timeout -k 10 300 /usr/bin/bash "$PKG/bin/dvpackager" \
            -F "$PKG/bin/ffmpeg-ma.exe" -M "$PKG/bin/MediaInfo.exe" -D "$PKG/bin/DVRescue.exe" -X "$PKG/bin/xml.exe" \
            $opts -e "$ext" "$DV" > "$WORK/dvpackager-$ext.log" 2>&1
        out="$(ls "$DVDIR"/dvtest_part1."$ext" 2>/dev/null)"
        frames="$(PATH="$PKG/bin:$PATH" ffprobe-ma.exe -v error -count_frames -select_streams v:0 \
                  -show_entries stream=nb_read_frames -of csv=p=0 "$(cygpath -m "${out:-/nonexistent}")" 2>/dev/null | tr -d '\r' | grep -m1 .)"
        if [[ -n "$out" && "$frames" == "125" ]] ; then
            pass "dvpackager DV -> $ext ($frames frames${opts:+, $opts})"
        else
            fail "dvpackager DV -> $ext (frames='${frames}', output='${out}')"
            echo "  --- dvpackager-$ext log:" ; sed 's/^/  /' "$WORK/dvpackager-$ext.log" | head -60
            echo "  --- $DVDIR:" ; ls -la "$DVDIR" | sed 's/^/  /'
        fi
    done
else
    fail "make synthetic DV test file"
fi

# ---- Qt6 frontend self-test (offscreen; checks that need a card SKIP in CI)
if [[ "$FLAVOUR" = gtk ]] ; then
    : # no Qt6 frontend in the GTK package
elif [[ "${VRECORD_TEST_SKIP_SELFTEST:-0}" = 1 ]] ; then
    echo "SKIP  self-test (VRECORD_TEST_SKIP_SELFTEST=1: e.g. a running Vrecord has the card)"
elif [[ -n "$APP" && -f "$APP" ]] ; then
    ( cd "$PKG" && QT_QPA_PLATFORM=offscreen VRECORD_SELFTEST_ALLOW_NO_HARDWARE=1 \
        /usr/bin/timeout 300 "./$(basename "$APP")" --self-test > "$WORK/selftest-console.txt" 2>&1 )
    rc=$?
    echo "--- self-test log:"
    cat "$PKG/VrecordQt6-selftest.log" 2>/dev/null || echo "(no log)"
    if [[ $rc -ne 0 ]] ; then
        echo "--- self-test console (progress; the last line is where it stopped):"
        tail -40 "$WORK/selftest-console.txt"
        echo "--- startup log:"
        cat "$PKG/VrecordQt6-startup.log" 2>/dev/null
        echo "--- self-test trace (the last line is the last step that finished):"
        cat "$PKG/VrecordQt6-selftest-trace.log" 2>/dev/null || echo "(no trace)"
    fi
    if [[ $rc -eq 0 && -f "$PKG/VrecordQt6-selftest.log" ]] ; then pass "$(basename "$APP") --self-test" ; else fail "$(basename "$APP") --self-test (exit $rc)" ; fi
    # an AJA card - vrecord-aja's simulated one: its live stream into the
    # preview and through the packaged backend (bash, the pipe, ffmpeg), the
    # file probed and decoded as for a real card
    ( cd "$PKG" && VRECORD_AJA_SIMULATE=1 /usr/bin/timeout 600 "./$(basename "$APP")" --cli --scratch --clean \
        --report "$(cygpath -w "$WORK/aja-report.json")" --set ID=ci-aja --set DEVICE_INPUT_CHOICE=4 --set AJA_DEVICE_CHOICE=sim \
        aja-devices \; preview 3 \; record 3 \; passthrough 2 > "$WORK/aja-cli.txt" 2>&1 )
    rc=$?
    if [[ $rc -eq 0 ]] ; then
        pass "AJA (simulated card): preview, record and passthrough through the backend"
    else
        fail "AJA (simulated card): preview, record and passthrough through the backend (exit $rc)"
        tail -40 "$WORK/aja-cli.txt"
        echo "--- backend log:" ; cat "$PKG/VrecordQt6-backend-cli.log" 2> /dev/null | tail -40
    fi
else
    fail "Qt6 app packaged"
fi

echo "=== ${FAILS} failure(s)"
exit $(( FAILS > 0 ? 1 : 0 ))
