#!/bin/bash
# Copies vrecord's runtime tools and the shared libraries they need into
#   <prefix>/lib/vrecord/bin   the tools (ffmpeg-ma, gtkdialog, mediaconch, ...)
#   <prefix>/lib/vrecord/lib   their non-system libraries
# and makes them run on a machine WITHOUT Homebrew:
#   - brew links every binary to its own loader
#     (/home/linuxbrew/.linuxbrew/lib/ld.so) and to absolute
#     /home/linuxbrew/... RPATHs, so a copied ffmpeg-ma failed to start
#     ("No such file or directory") anywhere brew was not installed.
#     patchelf points them at the system loader and at $ORIGIN instead.
#   - the copied libraries find each other through $ORIGIN.
# Used by build-deb.sh / build-appimage.sh (GTK) and build-qt6-linux.sh (Qt6).
#
# usage: linux-bundle-tools.sh <prefix>
set -euo pipefail

PREFIX="${1:?usage: $0 <prefix>}"
BIN_DIR="$PREFIX/lib/vrecord/bin"
LIB_DIR="$PREFIX/lib/vrecord/lib"
mkdir -p "$BIN_DIR" "$LIB_DIR"
command -v patchelf > /dev/null || { echo "ERROR: patchelf is needed (apt install patchelf)" >&2; exit 1; }

SYSTEM_LOADER=/lib64/ld-linux-x86-64.so.2
case "$(uname -m)" in
    aarch64) SYSTEM_LOADER=/lib/ld-linux-aarch64.so.1 ;;
esac

is_elf() { [ "$(head -c 4 "$1" 2> /dev/null | od -An -c | tr -d ' ')" = '177ELF' ]; }

# --- the tools ---
for BIN in ffmpeg-ma ffplay-ma ffprobe-ma gtkdialog mpv mediaconch mediainfo \
           mkvextract mkvinfo mkvmerge mkvpropedit xmlstarlet cowsay gnuplot \
           dvrescue dvpackager deckcontrol timecodexml2webvtt; do
    BINPATH="$(command -v "$BIN" 2> /dev/null || true)"
    if [ -n "$BINPATH" ]; then
        # -L: brew's bin/ holds symlinks into the Cellar
        cp -L "$BINPATH" "$BIN_DIR/$BIN"
        chmod 755 "$BIN_DIR/$BIN"
    else
        echo "note: $BIN not found, not bundled"
    fi
done

# cowsay is a perl script that reads its cows from brew's share/
if [ -f "$BIN_DIR/cowsay" ] && command -v brew > /dev/null; then
    COWS="$(brew --prefix cowsay 2> /dev/null)/share/cowsay/cows"
    if [ -d "$COWS" ]; then
        mkdir -p "$PREFIX/lib/vrecord/share/cows"
        cp -r "$COWS/." "$PREFIX/lib/vrecord/share/cows/"
    fi
fi

# --- their libraries, resolved transitively (ldd the executables AND every
#     collected .so until no new ones appear, otherwise deps-of-deps like
#     libx264 under libavcodec go missing):
#       - brew's: always (they exist only on the build machine; brew's
#         libstdc++ is newer than the oldest target's)
#       - the system's: all but the base libraries every desktop has and
#         that must match its drivers / glibc (glibc, libGL, X11/xcb,
#         fontconfig, ...: the AppImage excludelist, vendored). Several
#         tools come from apt (mpv, mediaconch, mkvtoolnix, ...): without
#         their libraries they only ran on a machine with the same ones. ---
EXCLUDELIST="$(dirname "$0")/vendor/appimage-excludelist"
[ -f "$EXCLUDELIST" ] || { echo "ERROR: $EXCLUDELIST missing" >&2; exit 1; }
EXCLUDED=" $(grep -v '^#' "$EXCLUDELIST" | awk 'NF { printf "%s ", $1 }')"
CHANGED=1
while [ "$CHANGED" = 1 ]; do
    CHANGED=0
    for F in "$BIN_DIR/"* "$LIB_DIR/"*; do
        [ -f "$F" ] && is_elf "$F" || continue
        for LIB in $(ldd "$F" 2> /dev/null | awk '/=> \// { print $3 }'); do
            NAME="$(basename "$LIB")"
            case "$LIB" in
                "$LIB_DIR"/*) continue ;;
                *linuxbrew*|*opt/homebrew*) ;;
                *) [[ "$EXCLUDED" == *" $NAME "* ]] && continue ;;
            esac
            if [ ! -f "$LIB_DIR/$NAME" ]; then
                cp -L "$LIB" "$LIB_DIR/$NAME"
                chmod 644 "$LIB_DIR/$NAME"
                CHANGED=1
            fi
        done
    done
done

# brew's glibc stays out: the system's is used (the build machine's glibc is
# the floor, see the package's libc6 dependency)
rm -f "$LIB_DIR"/libc.so.* "$LIB_DIR"/libm.so.* "$LIB_DIR"/libpthread.so.* \
      "$LIB_DIR"/libdl.so.* "$LIB_DIR"/librt.so.* "$LIB_DIR"/ld-linux*.so.*

# --- relocate: system loader, $ORIGIN-relative search paths ---
for F in "$BIN_DIR/"*; do
    is_elf "$F" || continue
    if patchelf --print-interpreter "$F" > /dev/null 2>&1; then
        patchelf --set-interpreter "$SYSTEM_LOADER" "$F"
    fi
    # --force-rpath: DT_RPATH (not RUNPATH) also covers the libraries'
    # own dependencies, as brew's RPATHs did
    patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$F"
done
for F in "$LIB_DIR/"*; do
    is_elf "$F" || continue
    patchelf --force-rpath --set-rpath '$ORIGIN' "$F"
done

# --- check: nothing may still point into the build machine's brew ---
FAIL=0
for F in "$BIN_DIR/"* "$LIB_DIR/"*; do
    is_elf "$F" || continue
    if readelf -l "$F" 2> /dev/null | grep -q 'linuxbrew'; then
        echo "ERROR: $F still uses brew's loader" >&2; FAIL=1
    fi
    if readelf -d "$F" 2> /dev/null | grep -E 'R(UN)?PATH' | grep -q 'linuxbrew'; then
        echo "ERROR: $F still has a brew RPATH" >&2; FAIL=1
    fi
done
[ "$FAIL" = 0 ]
echo "bundled $(ls "$BIN_DIR" | wc -l) tools, $(ls "$LIB_DIR" | wc -l) libraries into $PREFIX/lib/vrecord"
