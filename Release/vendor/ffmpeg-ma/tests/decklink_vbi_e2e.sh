#!/usr/bin/env bash
# End-to-end test of vrecord patch 0104 (the DeckLink input's vbi_frame
# option) on Linux, without a card: ffmpeg-ma reads fake_decklink.cpp's
# device through LD_LIBRARY_PATH, and check_vbi_frame.py checks every row.
#
#   decklink_vbi_e2e.sh FFMPEG DECKLINK_SDK_INCLUDE [WORKDIR]
#
# FFMPEG: an ffmpeg(-ma) built with the patch and --enable-decklink.
set -uo pipefail

FF="${1:?ffmpeg binary}"
SDK="${2:?DeckLink SDK include directory}"
WORK="${3:-$(mktemp -d)}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FFPROBE="$(dirname "$FF")/$(basename "$FF" | sed 's/ffmpeg/ffprobe/')"
mkdir -p "$WORK/lib"
FAIL=0
PASS=0

c++ -std=c++17 -O1 -Wall -Wextra -Wno-unused-parameter -shared -fPIC -I "$SDK" \
    "$HERE/fake_decklink.cpp" -o "$WORK/lib/libDeckLinkAPI.so" -lpthread || { echo "FAIL: fake library build"; exit 1; }
export LD_LIBRARY_PATH="$WORK/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

ok()   { PASS=$((PASS + 1)); echo "PASS $*"; }
bad()  { FAIL=$((FAIL + 1)); echo "FAIL $*"; }

# capture NAME FORMAT(uyvy422|yuv422p10) CODE(pal|ntsc|Hi50) [extra input options...]
# (FRAMES=N: N frames, default 3)
capture() {
    local name="$1" fmt="$2" code="$3"; shift 3
    rm -f "$WORK/$name.raw" "$WORK/$name.log" "$WORK/$name.check"   # no result of an earlier run
    timeout 60 "$FF" -hide_banner -nostdin -loglevel info -f decklink -format_code "$code" \
        -raw_format "$fmt" "$@" -i "Fake DeckLink" -map 0:v -frames:v "${FRAMES:-3}" -c:v copy -f rawvideo \
        -y "$WORK/$name.raw" > "$WORK/$name.log" 2>&1
}

# check NAME CASE-DESCRIPTION CHECKER-ARGS... ; LOG-PATTERN (grep -F)
check() {
    local name="$1" desc="$2" pattern="$3"; shift 3
    if [[ ! -s "$WORK/$name.raw" ]] ; then
        bad "$desc: no frames ($(grep -v '^$' "$WORK/$name.log" | tail -2 | tr '\n' ' '))"
        return
    fi
    if ! python3 "$HERE/check_vbi_frame.py" "$WORK/$name.raw" "$@" > "$WORK/$name.check" 2>&1 ; then
        bad "$desc: $(head -3 "$WORK/$name.check" | tr '\n' ' ')"
        return
    fi
    if [[ -n "$pattern" ]] && ! grep -qF -- "$pattern" "$WORK/$name.log" ; then
        bad "$desc: log has no \"$pattern\""
        return
    fi
    ok "$desc ($(cat "$WORK/$name.check"))"
}

# every line, both standards, both pixel formats
FAKE_DECKLINK_SIGNAL=pal  capture pal_uyvy  uyvy422   pal  -vbi_frame 1
check pal_uyvy  "PAL 8-bit, all lines"   "the card gives all 32 VBI lines (7-22, 320-335)" uyvy 625 3 --vbi
FAKE_DECKLINK_SIGNAL=pal  capture pal_v210  yuv422p10 pal  -vbi_frame 1
check pal_v210  "PAL 10-bit, all lines"  "the card gives all 32 VBI lines (7-22, 320-335)" v210 625 3 --vbi
FAKE_DECKLINK_SIGNAL=ntsc capture ntsc_uyvy uyvy422   ntsc -vbi_frame 1
check ntsc_uyvy "NTSC 8-bit, all lines"  "the card gives all 26 VBI lines (8-20, 270-282)" uyvy 525 3 --vbi
FAKE_DECKLINK_SIGNAL=ntsc capture ntsc_v210 yuv422p10 ntsc -vbi_frame 1
check ntsc_v210 "NTSC 10-bit, all lines" "the card gives all 26 VBI lines (8-20, 270-282)" v210 525 3 --vbi

# lines the card refuses are black, and named
FAKE_DECKLINK_VANC=gaps capture pal_gaps yuv422p10 pal -vbi_frame 1
check pal_gaps "PAL, lines 9 and 330 refused" "the card gives 30 of the 32 VBI lines (7-8, 10-22, 320-329, 331-335); black: 9, 330" v210 625 3 --vbi --black 9,330
FAKE_DECKLINK_SIGNAL=ntsc FAKE_DECKLINK_VANC=gaps capture ntsc_gaps uyvy422 ntsc -vbi_frame 1
check ntsc_gaps "NTSC, lines 9 and 275 refused" "the card gives 24 of the 26 VBI lines (8, 10-20, 270-274, 276-282); black: 9, 275" uyvy 525 3 --vbi --black 9,275

# no lines at all: black rows, and the SDK's SDI note
FAKE_DECKLINK_VANC=none  capture pal_none  uyvy422 pal -vbi_frame 1
check pal_none  "no ancillary buffer"      "the card gives none of the 32 VBI lines" uyvy 625 3 --vbi --black all
FAKE_DECKLINK_VANC=empty capture pal_empty uyvy422 pal -vbi_frame 1
check pal_empty "an empty ancillary buffer" "the card gives none of the 32 VBI lines" uyvy 625 3 --vbi --black all
FAKE_DECKLINK_VANC=mismatch capture pal_mismatch yuv422p10 pal -vbi_frame 1
check pal_mismatch "VBI lines in another pixel format" "not in the picture's pixel format" v210 625 3 --vbi --black all

# a card that gives VANC only with 10-bit capture
FAKE_DECKLINK_VANC_10BIT_ONLY=1 capture pal_10only_8 uyvy422 pal -vbi_frame 1
check pal_10only_8 "10-bit-only card at 8 bits" "only with 10-bit capture" uyvy 625 3 --vbi --black all
FAKE_DECKLINK_VANC_10BIT_ONLY=1 capture pal_10only_10 yuv422p10 pal -vbi_frame 1
check pal_10only_10 "10-bit-only card at 10 bits" "the card gives all 32 VBI lines" v210 625 3 --vbi

# no signal (the input carries NTSC, PAL asked for): black VBI rows, no report
FAKE_DECKLINK_SIGNAL=ntsc capture pal_nosignal uyvy422 pal -vbi_frame 1 -signal_loss_action none
if python3 "$HERE/check_vbi_frame.py" "$WORK/pal_nosignal.raw" uyvy 625 3 --vbi --black all --black-picture > "$WORK/pal_nosignal.check" 2>&1 \
   && grep -qF "No input signal detected" "$WORK/pal_nosignal.log" && ! grep -qF "the card gives" "$WORK/pal_nosignal.log" ; then
    ok "no signal: black VBI rows, no line report"
else
    bad "no signal: $(head -2 "$WORK/pal_nosignal.check" | tr '\n' ' ')"
fi

# the signal goes after 2 frames, signal_loss_action repeat: the last frame
# with the signal repeats, its VBI rows with its picture (a frame without the
# signal is black, so any frame not repeated fails the check)
FRAMES=6 FAKE_DECKLINK_SIGNAL_FRAMES=2 capture pal_repeat uyvy422 pal -vbi_frame 1 -signal_loss_action repeat
if python3 "$HERE/check_vbi_frame.py" "$WORK/pal_repeat.raw" uyvy 625 6 --vbi > "$WORK/pal_repeat.check" 2>&1 \
   && grep -qF "No input signal detected" "$WORK/pal_repeat.log" \
   && [[ "$(grep -cF "the card gives" "$WORK/pal_repeat.log")" == 1 ]] ; then
    ok "signal lost, repeat: the VBI rows repeat with the picture ($(cat "$WORK/pal_repeat.check"))"
else
    bad "signal lost, repeat: $(head -2 "$WORK/pal_repeat.check" | tr '\n' ' ')"
fi

# off (the default): the picture only, as before
capture pal_plain uyvy422 pal
if python3 "$HERE/check_vbi_frame.py" "$WORK/pal_plain.raw" uyvy 625 3 > "$WORK/pal_plain.check" 2>&1 && ! grep -qF "VBI frame" "$WORK/pal_plain.log" ; then
    ok "vbi_frame off: the picture only ($(cat "$WORK/pal_plain.check"))"
else
    bad "vbi_frame off: $(head -2 "$WORK/pal_plain.check" | tr '\n' ' ')"
fi

# refused: not SD, not YUV
capture hd_refused uyvy422 Hi50 -vbi_frame 1
if ! [[ -s "$WORK/hd_refused.raw" ]] && grep -qF "Cannot capture the VBI frame: it needs the SD interlaced mode pal or ntsc" "$WORK/hd_refused.log" ; then
    ok "1080i50 refused"
else
    bad "1080i50 not refused: $(tail -2 "$WORK/hd_refused.log" | tr '\n' ' ')"
fi
capture bgra_refused bgra pal -vbi_frame 1
if ! [[ -s "$WORK/bgra_refused.raw" ]] && grep -qF "Cannot capture the VBI frame: it needs raw_format uyvy422 or yuv422p10" "$WORK/bgra_refused.log" ; then
    ok "BGRA refused"
else
    bad "BGRA not refused: $(tail -2 "$WORK/bgra_refused.log" | tr '\n' ' ')"
fi

# what a recording gets: the VBI frame's size, with the field order of the
# plain capture (whatever the ffmpeg CLI makes of it, the VBI rows change
# nothing there)
for case in "pal 576 608" "ntsc 486 512" ; do
    read -r code plain height <<< "$case"
    for vbi in 0 1 ; do
        rm -f "$WORK/$code-$vbi.mkv"
        FAKE_DECKLINK_SIGNAL="$code" timeout 60 "$FF" -hide_banner -nostdin -loglevel error -f decklink -format_code "$code" \
            -raw_format yuv422p10 -vbi_frame "$vbi" -i "Fake DeckLink" -map 0:v -frames:v 5 -c:v ffv1 -level 3 \
            -y "$WORK/$code-$vbi.mkv" > "$WORK/$code-$vbi.mkv.log" 2>&1
    done
    probe0="$("$FFPROBE" -v error -select_streams v:0 -show_entries stream=width,height,field_order -of csv=p=0 "$WORK/$code-0.mkv" 2>&1)"
    probe1="$("$FFPROBE" -v error -select_streams v:0 -show_entries stream=width,height,field_order -of csv=p=0 "$WORK/$code-1.mkv" 2>&1)"
    if [[ "$probe0" = "720,$plain,"* && "$probe1" = "720,$height,${probe0##*,}" ]] ; then
        ok "$code FFV1 recording: $probe1 (plain: $probe0)"
    else
        bad "$code FFV1 recording: \"$probe1\" (plain: \"$probe0\"), want 720,$height and the plain field order"
    fi
done

echo "decklink_vbi_e2e: $PASS passed, $FAIL failed (work: $WORK)"
[[ "$FAIL" = 0 ]]
