#!/bin/bash
# Copies vrecord's runtime tools and the shared libraries they need under
# <prefix>/lib/vrecord and makes them run on a machine WITHOUT Homebrew:
#
#   lib/vrecord/bin     what PATH points at: the tools, or wrappers for them
#   lib/vrecord/lib     libraries of the tools that use the system's glibc
#                       (apt-built: mpv, mediaconch, mkvtoolnix, ...; and
#                       brew-built ones when brew used the system glibc)
#   lib/vrecord/brew/   brew-built tools when brew brought its OWN glibc
#     bin/              (Ubuntu 22.04: brew installs glibc 2.39 and every
#     lib/              bottle needs it), run through wrappers in bin/ by
#     glibc/            that bundled glibc's loader: the target's own glibc
#                       may be older (Mint 21 / Ubuntu 22.04: 2.35)
#
# brew links every binary to its loader (/home/linuxbrew/.linuxbrew/lib/ld.so)
# and to absolute /home/linuxbrew RPATHs, so a plain copy only started where
# brew was installed. Here RPATHs become $ORIGIN-relative, and the loader is
# the system's or the bundled glibc's.
# Used by build-deb.sh / build-appimage.sh (GTK) and build-qt6-linux.sh (Qt6).
#
# usage: [REQUIRE_ALL_TOOLS=1] [VENDORED_TOOLS=<bin dir>] linux-bundle-tools.sh <prefix>
set -euo pipefail

PREFIX="${1:?usage: $0 <prefix>}"
V="$PREFIX/lib/vrecord"
BIN_DIR="$V/bin"
LIB_DIR="$V/lib"
BREW_DIR="$V/brew"
mkdir -p "$BIN_DIR" "$LIB_DIR"
command -v patchelf > /dev/null || { echo "ERROR: patchelf is needed (apt install patchelf)" >&2; exit 1; }

SYSTEM_LOADER=/lib64/ld-linux-x86-64.so.2
LOADER_NAME=ld-linux-x86-64.so.2
case "$(uname -m)" in
    aarch64) SYSTEM_LOADER=/lib/ld-linux-aarch64.so.1; LOADER_NAME=ld-linux-aarch64.so.1 ;;
esac
MULTIARCH="$(uname -m)-linux-gnu"

is_elf() { [ "$(head -c 4 "$1" 2> /dev/null | od -An -c | tr -d ' ')" = '177ELF' ]; }
interp_of() { patchelf --print-interpreter "$1" 2> /dev/null || true; }

# brew's own glibc: brew's ld.so resolves into brew's Cellar instead of /lib
BREW_LD=""
OWN_GLIBC=0
for P in /home/linuxbrew/.linuxbrew "$HOME/.linuxbrew"; do
    if [ -e "$P/lib/ld.so" ]; then
        BREW_LD="$(readlink -f "$P/lib/ld.so")"
        case "$BREW_LD" in *linuxbrew*) OWN_GLIBC=1 ;; esac
        break
    fi
done
if [ "$OWN_GLIBC" = 1 ]; then
    GLIBC_LIB="$(dirname "$BREW_LD")"
    echo "brew has its own glibc ($GLIBC_LIB): brew tools get it bundled"
    mkdir -p "$BREW_DIR/bin" "$BREW_DIR/lib" "$BREW_DIR/glibc"
fi

# --- the tools ---
BREW_TOOLS=()
for BIN in ffmpeg-ma ffplay-ma ffprobe-ma gtkdialog mpv mediaconch mediainfo \
           mkvextract mkvinfo mkvmerge mkvpropedit xmlstarlet cowsay gnuplot \
           dvrescue dvpackager deckcontrol timecodexml2webvtt; do
    BINPATH="$(command -v "$BIN" 2> /dev/null || true)"
    if [ -z "$BINPATH" ]; then
        # REQUIRE_ALL_TOOLS (the Qt6 packages): every tool is bundled
        if [ -n "${REQUIRE_ALL_TOOLS:-}" ]; then
            echo "ERROR: $BIN not found: the package must bundle every tool (Release/build-linux-deps.sh)" >&2
            exit 1
        fi
        echo "note: $BIN not found, not bundled"
        continue
    fi
    # VENDORED_TOOLS=<dir> (the Qt6 packages): only build-linux-deps.sh's
    # tools, never a copy from apt / Homebrew that PATH happened to find
    if [ -n "${VENDORED_TOOLS:-}" ] && [ "$(dirname "$BINPATH")" != "$VENDORED_TOOLS" ]; then
        echo "ERROR: $BIN is $BINPATH, not the vendored one in $VENDORED_TOOLS" >&2
        exit 1
    fi
    # -L: brew's bin/ holds symlinks into the Cellar
    if [ "$OWN_GLIBC" = 1 ] && is_elf "$BINPATH" && [[ "$(interp_of "$(readlink -f "$BINPATH")")" == *linuxbrew* ]]; then
        cp -L --remove-destination "$BINPATH" "$BREW_DIR/bin/$BIN"
        chmod 755 "$BREW_DIR/bin/$BIN"
        BREW_TOOLS+=("$BIN")
    else
        cp -L --remove-destination "$BINPATH" "$BIN_DIR/$BIN"
        chmod 755 "$BIN_DIR/$BIN"
    fi
done

# self-contained tool trees (build-linux-deps.sh's opt/: MKVToolNix with the
# libraries it ships), which the wrappers copied above run from ../opt. They
# keep their own libraries apart from lib/ (an older GLib / ICU there would
# shadow the system's for the other tools)
for BIN in mkvmerge ffmpeg-ma; do
    BINPATH="$(command -v "$BIN" 2> /dev/null || true)"
    [ -n "$BINPATH" ] || continue
    OPT="$(dirname "$(readlink -f "$BINPATH")")/../opt"
    if [ -d "$OPT" ]; then
        mkdir -p "$V/opt"
        cp -a "$OPT/." "$V/opt/"
        break
    fi
done

# cowsay is a perl script that reads its cows from its share/: next to the
# bundled cowsay (build-linux-deps.sh's tree), else brew's
if [ -f "$BIN_DIR/cowsay" ]; then
    COWS="$(dirname "$(readlink -f "$(command -v cowsay)")")/../share/cowsay/cows"
    if [ ! -d "$COWS" ] && command -v brew > /dev/null; then
        COWS="$(brew --prefix cowsay 2> /dev/null)/share/cowsay/cows"
    fi
    if [ -d "$COWS" ]; then
        mkdir -p "$V/share/cows"
        cp -r "$COWS/." "$V/share/cows/"
    fi
fi

# --- libraries, resolved transitively (list the executables AND every
#     collected .so until no new ones appear, otherwise deps-of-deps like
#     libx264 under libavcodec go missing) ---
EXCLUDELIST="$(dirname "$0")/vendor/appimage-excludelist"
[ -f "$EXCLUDELIST" ] || { echo "ERROR: $EXCLUDELIST missing" >&2; exit 1; }
EXCLUDED=" $(grep -v '^#' "$EXCLUDELIST" | awk 'NF { printf "%s ", $1 }')"

# system-glibc set: brew's libraries always (they exist only on the build
# machine; brew's libstdc++ is newer than the oldest target's), the system's
# all but the base libraries every desktop has and that must match its
# drivers / glibc (glibc, libGL, X11/xcb, fontconfig, ...: the vendored
# AppImage excludelist). Several tools come from apt: without their
# libraries they only ran on a machine with the same ones.
CHANGED=1
while [ "$CHANGED" = 1 ]; do
    CHANGED=0
    for F in "$BIN_DIR/"* "$LIB_DIR/"*; do
        [ -f "$F" ] && is_elf "$F" || continue
        for LIB in $(/usr/bin/ldd "$F" 2> /dev/null | awk '/=> \// { print $3 }'); do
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
# brew's glibc stays out of this set: it runs on the system's
rm -f "$LIB_DIR"/libc.so.* "$LIB_DIR"/libm.so.* "$LIB_DIR"/libpthread.so.* \
      "$LIB_DIR"/libdl.so.* "$LIB_DIR"/librt.so.* "$LIB_DIR"/ld-linux*.so.*

# brew set (own glibc): every brew library, listed by brew's own loader
# (the system's ldd cannot resolve binaries built for a newer glibc), and
# brew's glibc itself into brew/glibc
if [ "$OWN_GLIBC" = 1 ] && [ "${#BREW_TOOLS[@]}" -gt 0 ]; then
    CHANGED=1
    while [ "$CHANGED" = 1 ]; do
        CHANGED=0
        for F in "$BREW_DIR/bin/"* "$BREW_DIR/lib/"*; do
            [ -f "$F" ] && is_elf "$F" || continue
            for LIB in $("$BREW_LD" --list "$F" 2> /dev/null | awk '/=> \// { print $3 }'); do
                NAME="$(basename "$LIB")"
                case "$(readlink -f "$LIB")" in
                    "$GLIBC_LIB"/*) continue ;;   # glibc: copied whole below
                esac
                case "$LIB" in
                    *linuxbrew*) ;;
                    *) continue ;;                # system libraries stay the system's
                esac
                if [ ! -f "$BREW_DIR/lib/$NAME" ]; then
                    cp -L "$LIB" "$BREW_DIR/lib/$NAME"
                    chmod 644 "$BREW_DIR/lib/$NAME"
                    CHANGED=1
                fi
            done
        done
    done
    # (brew's files are read-only: the copies are made writable for
    # patchelf / strip / dpkg-deb)
    for G in "$GLIBC_LIB"/*.so*; do
        [ -f "$G" ] && cp -L --remove-destination "$G" "$BREW_DIR/glibc/"
    done
    [ -f "$BREW_DIR/glibc/$LOADER_NAME" ] || cp -L "$BREW_LD" "$BREW_DIR/glibc/$LOADER_NAME"
    chmod -R u+w,go+r "$BREW_DIR/glibc"
    chmod 755 "$BREW_DIR/glibc/$LOADER_NAME"

    # the wrappers PATH finds: the tool under the bundled loader. Its
    # libraries come first, then the bundled glibc, then the system's for
    # anything brew did not provide. --library-path is not inherited, so
    # what a tool starts runs on the system's glibc as usual.
    for BIN in "${BREW_TOOLS[@]}"; do
        cat > "$BIN_DIR/$BIN" << EOF
#!/bin/sh
# $BIN, built by Homebrew for a newer glibc than the system may have: run by
# the glibc bundled with it (lib/vrecord/brew/glibc)
V="\$(dirname "\$(readlink -f "\$0")")/.."
exec "\$V/brew/glibc/$LOADER_NAME" --argv0 "\$0" \\
    --library-path "\$V/brew/lib:\$V/brew/glibc:/lib/$MULTIARCH:/usr/lib/$MULTIARCH" \\
    "\$V/brew/bin/$BIN" "\$@"
EOF
        chmod 755 "$BIN_DIR/$BIN"
    done
fi

# --- relocate: $ORIGIN-relative search paths (DT_RPATH via --force-rpath:
#     it also covers the libraries' own dependencies, as brew's did); the
#     system-glibc tools get the system loader ---
for F in "$BIN_DIR/"*; do
    is_elf "$F" || continue
    if [ -n "$(interp_of "$F")" ]; then
        patchelf --set-interpreter "$SYSTEM_LOADER" "$F"
    fi
    patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$F"
done
for F in "$LIB_DIR/"*; do
    is_elf "$F" || continue
    patchelf --force-rpath --set-rpath '$ORIGIN' "$F"
done
if [ -d "$BREW_DIR/bin" ]; then
    for F in "$BREW_DIR/bin/"*; do
        is_elf "$F" || continue
        patchelf --force-rpath --set-rpath '$ORIGIN/../lib:$ORIGIN/../glibc' "$F"
    done
    for F in "$BREW_DIR/lib/"*; do
        is_elf "$F" || continue
        patchelf --force-rpath --set-rpath '$ORIGIN:$ORIGIN/../glibc' "$F"
    done
fi

# --- check: nothing may still point into the build machine's brew ---
FAIL=0
while IFS= read -r -d '' F; do
    is_elf "$F" || continue
    case "$F" in "$BREW_DIR/glibc/"*) continue ;; esac
    if [[ "$F" != "$BREW_DIR/"* ]] && readelf -l "$F" 2> /dev/null | grep -q 'linuxbrew'; then
        echo "ERROR: $F still uses brew's loader" >&2; FAIL=1
    fi
    if readelf -d "$F" 2> /dev/null | grep -E 'R(UN)?PATH' | grep -q 'linuxbrew'; then
        echo "ERROR: $F still has a brew RPATH" >&2; FAIL=1
    fi
done < <(find "$V" -type f -print0)
[ "$FAIL" = 0 ]
echo "bundled $(ls "$BIN_DIR" | wc -l) tools ($(( ${#BREW_TOOLS[@]} )) on brew's glibc), $(find "$V" -name '*.so*' -type f | wc -l) libraries into $V"
