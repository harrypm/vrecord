#!/usr/bin/env bash
# Build ffmpeg-ma for macOS, self-contained, for the vrecord packages.
#
# Source: FFmpeg 9.0.1 + MediaArea's ffmpeg-ma patch set (pinned, the same as
# the Windows build: Release/vendor/ffmpeg-ma) + vrecord's DeckLink patch
# (its Windows parts are #ifdef _WIN32).
#
# Unlike MediaArea's static macOS build (configured --disable-autodetect, so
# without AVFoundation), this one has the macOS capture frameworks:
# AVFoundation (UVC / USB capture devices), AudioToolbox, VideoToolbox - next
# to DeckLink, drawtext (FreeType + HarfBuzz + FriBidi), SDL2 for ffplay,
# libx264 / libopenh264, libopus and libopenjpeg (JPEG 2000).
#
# Self-contained: libav* are static; HarfBuzz (minimal: no GLib / ICU /
# Cairo) and OpenJPEG are built static; the Homebrew libraries it still links
# (FreeType, SDL2, x264, openh264, opus, fribidi, libpng, brotli ...) are
# copied into ffmpeg-lib/ and relinked to @loader_path/../ffmpeg-lib by
# dylibbundler, then ad-hoc signed. The result needs no Homebrew at runtime.
#
# Also libajantv2 (AJA's NTV2 SDK 18.0.0, MIT), static, into aja/: the library
# vrecord-aja (qt6/aja, the AJA capture helper) is built with - the same
# release as Linux / Windows.
#
#   bash Release/build-ffmpeg-macos.sh [OUT_DIR]
#     OUT_DIR (default $HOME/vrecord-build/ffmpeg-ma-macos):
#       bin/ffmpeg-ma bin/ffplay-ma bin/ffprobe-ma  ffmpeg-lib/*.dylib  aja/  BUILDINFO
#
# Build tools / libraries (CI installs them):
#   brew install pkg-config nasm meson ninja cmake sdl2 sdl3 freetype fribidi x264 openh264 opus dylibbundler
#
# Every download is pinned by sha256; VRECORD_BUILD/downloads keeps them.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
B="${VRECORD_BUILD:-$HOME/vrecord-build}"
OUT="${1:-$B/ffmpeg-ma-macos}"
WORK="$B/ffmpeg-macos-work"
DL="$B/downloads"
mkdir -p "$DL" "$WORK"
JOBS="$(sysctl -n hw.ncpu)"
BREW="$(brew --prefix)"

fetch() {   # fetch <url> <file> <sha256>
    local url="$1" file="$DL/$2" sum="$3"
    if [[ ! -f "$file" ]] || ! echo "$sum  $file" | shasum -a 256 -c --status ; then
        curl -fL --retry 5 --retry-delay 10 --retry-all-errors "$url" -o "$file.part"
        mv -f "$file.part" "$file"
    fi
    if ! echo "$sum  $file" | shasum -a 256 -c --status ; then
        echo "::error::checksum mismatch for $2 ($(shasum -a 256 "$file" | cut -c1-64))"
        exit 1
    fi
}
step() { echo "=== $* ===" ; }

# ---------------------------------------------------------------- DeckLink headers
# MediaArea/decklink-sdk-headers (the headers Release_Mac.sh clones), pinned
DLSDK_COMMIT=27a47e3872c58a25418701aadab448b9e6bedcd3
step "DeckLink SDK headers ${DLSDK_COMMIT:0:12}"
fetch "https://github.com/MediaArea/decklink-sdk-headers/archive/${DLSDK_COMMIT}.tar.gz" \
      "decklink-sdk-headers-${DLSDK_COMMIT}.tar.gz" aafdf6592ae3f12fbcb368a8c95e0ae801c8866bca9ac43093680730603bbbc4
rm -rf "$WORK/decklink-sdk-headers-${DLSDK_COMMIT}"
tar -xzf "$DL/decklink-sdk-headers-${DLSDK_COMMIT}.tar.gz" -C "$WORK"
SDK="$WORK/decklink-sdk-headers-${DLSDK_COMMIT}/DeckLinkSDK/Mac/include"
[[ -f "$SDK/DeckLinkAPI.h" ]] || { echo "::error::no DeckLinkAPI.h in $SDK" ; exit 1 ; }

# ---------------------------------------------------------------- HarfBuzz (static, minimal)
HB=11.2.1
step "HarfBuzz $HB (static)"
fetch "https://github.com/harfbuzz/harfbuzz/releases/download/${HB}/harfbuzz-${HB}.tar.xz" \
      "harfbuzz-${HB}.tar.xz" 093714c8548a285094685f0bdc999e202d666b59eeb3df2ff921ab68b8336a49
rm -rf "$WORK/harfbuzz-${HB}" "$WORK/deps"
tar -xJf "$DL/harfbuzz-${HB}.tar.xz" -C "$WORK"
(
    cd "$WORK/harfbuzz-${HB}"
    meson setup build --prefix="$WORK/deps" --libdir=lib --buildtype=release --default-library=static \
        -Dfreetype=enabled -Dglib=disabled -Dgobject=disabled -Dcairo=disabled -Dchafa=disabled \
        -Dicu=disabled -Dgraphite2=disabled -Dtests=disabled -Ddocs=disabled -Dintrospection=disabled \
        -Dutilities=disabled -Dbenchmark=disabled
    meson compile -C build
    meson install -C build
)

# ---------------------------------------------------------------- OpenJPEG (static)
# FFmpeg is configured with pkg-config --static, which defines OPJ_STATIC:
# that cannot link Homebrew's shared libopenjp2 ("target _opj_version does
# not have address"), so the library is built static here (library only: no
# codec programs, so no libpng / libtiff)
OPJ=2.5.4
step "OpenJPEG $OPJ (static)"
fetch "https://github.com/uclouvain/openjpeg/archive/refs/tags/v${OPJ}.tar.gz" \
      "openjpeg-${OPJ}.tar.gz" a695fbe19c0165f295a8531b1e4e855cd94d0875d2f88ec4b61080677e27188a
rm -rf "$WORK/openjpeg-${OPJ}"
tar -xzf "$DL/openjpeg-${OPJ}.tar.gz" -C "$WORK"
(
    cd "$WORK/openjpeg-${OPJ}"
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$WORK/deps" -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_SHARED_LIBS=OFF -DBUILD_CODEC=OFF -DBUILD_TESTING=OFF
    cmake --build build -j"$JOBS"
    cmake --install build
)
[[ -f "$WORK/deps/lib/pkgconfig/libopenjp2.pc" ]] || { echo "::error::OpenJPEG did not install its pkg-config file" ; exit 1 ; }

# ---------------------------------------------------------------- FFmpeg 9.0.1 + ffmpeg-ma patches
step "FFmpeg 9.0.1 + ffmpeg-ma patches"
fetch "https://ffmpeg.org/releases/ffmpeg-9.0.1.tar.xz" ffmpeg-9.0.1.tar.xz \
      cf38e0e28c7e5605942c4a77755349b0145804a397af37eb1fb4c77cb237f635
rm -rf "$WORK/ffmpeg-9.0.1"
tar -xJf "$DL/ffmpeg-9.0.1.tar.xz" -C "$WORK"
PATCH_COMMIT="$(cat "$ROOT/Release/vendor/ffmpeg-ma/PATCH_COMMIT")"
while read -r name sum ; do
    [[ -z "$name" || "$name" == \#* ]] && continue
    fetch "https://raw.githubusercontent.com/MediaArea/ffmpeg-ma-patch/${PATCH_COMMIT}/${name}" "$name" "$sum"
    (cd "$WORK/ffmpeg-9.0.1" && patch -p1 -N -s -i "$DL/$name")
done < "$ROOT/Release/vendor/ffmpeg-ma/series"
for p in "$ROOT"/Release/vendor/ffmpeg-ma/01[0-9][0-9]-*.patch ; do
    (cd "$WORK/ffmpeg-9.0.1" && patch -p1 -N -s -i "$p")
done
# vrecord 0104: the VBI frame layout (libavdevice/decklink_vbi.h), as C and C++
for compiler in "cc -std=c99" "c++ -x c++ -std=c++11" ; do
    $compiler -Wall -Wextra -Werror -I "$WORK/ffmpeg-9.0.1/libavdevice" \
        "$ROOT/Release/vendor/ffmpeg-ma/tests/decklink_vbi_test.c" -o "$WORK/decklink_vbi_test"
    "$WORK/decklink_vbi_test" > "$WORK/decklink_vbi_test.log" || { cat "$WORK/decklink_vbi_test.log" ; exit 1 ; }
done
echo "ok  decklink_vbi.h layout test (C and C++)"

step "configure"
cd "$WORK/ffmpeg-9.0.1"
export PKG_CONFIG_PATH="$WORK/deps/lib/pkgconfig:$BREW/lib/pkgconfig:$BREW/opt/libpng/lib/pkgconfig"
./configure \
    --prefix="$WORK/install" \
    --enable-gpl \
    --disable-debug \
    --disable-doc \
    --enable-static \
    --disable-shared \
    --pkg-config-flags=--static \
    --enable-decklink \
    --extra-cflags="-I$SDK" \
    --extra-cxxflags="-I$SDK" \
    --extra-ldflags="-Wl,-headerpad_max_install_names" \
    --enable-avfoundation \
    --enable-audiotoolbox \
    --enable-videotoolbox \
    --enable-sdl2 \
    --enable-libx264 \
    --enable-libopenh264 \
    --enable-libfreetype \
    --enable-libharfbuzz \
    --enable-libfribidi \
    --enable-libopus \
    --enable-libopenjpeg \
    || { tail -40 ffbuild/config.log ; exit 1 ; }
step "make"
# macOS file systems ignore case and FFmpeg compiles with -I. : the C++
# standard header <version> (pulled in by libc++'s <atomic> in the DeckLink
# sources) would resolve to FFmpeg's top-level VERSION file. Without it,
# ffbuild/version.sh takes the version from RELEASE (9.0.1).
[[ -f VERSION ]] && mv -f VERSION VERSION.txt
make -j"$JOBS"
make install

# ---------------------------------------------------------------- self-contained bundle
step "bundle into $OUT"
rm -rf "$OUT"
mkdir -p "$OUT/bin" "$OUT/ffmpeg-lib"
for prog in ffmpeg ffplay ffprobe ; do
    cp -f "$WORK/install/bin/$prog" "$OUT/bin/${prog}-ma"
done
# ffmpeg-lib/, not lib/: the packages' lib/ holds gtkdialog's x86_64 GTK
# libraries, and some share these names (libX11, libXau, libfreetype,
# libpng16, libfribidi ...): copied over these, an arm64 ffmpeg-ma would not
# load. A folder beside bin/ keeps @loader_path/../ffmpeg-lib/ right for the
# programs and for the libraries alike.
dylibbundler -of -b -cd \
    -x "$OUT/bin/ffmpeg-ma" -x "$OUT/bin/ffplay-ma" -x "$OUT/bin/ffprobe-ma" \
    -d "$OUT/ffmpeg-lib" -p "@loader_path/../ffmpeg-lib/"
# Homebrew's sdl2 is sdl2-compat: a libSDL2 that loads SDL3 at run time
# (dlopen, so dylibbundler never sees it) and, when SDL3 is not there, shows a
# modal "cannot load SDL3" dialog from a library constructor, before ffplay-ma's
# main(). The packages up to 1.2.0 shipped it without SDL3: ffplay-ma waited on
# that dialog on any Mac without Homebrew's sdl3 (seen as "ffplay-ma -version
# did not exit within 30 s" on the Forgejo Mac mini, 2026-12-22). sdl2-compat
# looks for @loader_path/libSDL3.dylib first, so SDL3 goes beside it.
SDL2LIB="$OUT/ffmpeg-lib/libSDL2-2.0.0.dylib"
if [[ -f "$SDL2LIB" ]] && grep -q 'libSDL3\.dylib' "$SDL2LIB" ; then
    SDL3SRC="$BREW/opt/sdl3/lib/libSDL3.0.dylib"
    [[ -f "$SDL3SRC" ]] || { echo "::error::libSDL2 is sdl2-compat but $SDL3SRC is missing (brew install sdl3)" ; exit 1 ; }
    cp -fL "$SDL3SRC" "$OUT/ffmpeg-lib/libSDL3.dylib"
    chmod u+w "$OUT/ffmpeg-lib/libSDL3.dylib"
    install_name_tool -id "@loader_path/libSDL3.dylib" "$OUT/ffmpeg-lib/libSDL3.dylib"
    echo "bundled SDL3 for sdl2-compat: $(basename "$(readlink "$SDL3SRC" || echo "$SDL3SRC")")"
fi
# relinked files lost their signatures: ad-hoc sign again (arm64 refuses unsigned code)
for f in "$OUT"/ffmpeg-lib/*.dylib "$OUT"/bin/* ; do
    [[ -f "$f" ]] && codesign --force -s - "$f"
done

# ---------------------------------------------------------------- libajantv2 (static)
# AJA's NTV2 SDK, the pinned release on every platform: the static library,
# its headers and CMake package in aja/ (the qt6 build: -Dajantv2_DIR=
# $OUT/aja/lib/cmake/ajantv2). No demos, tools, tests or driver (the macOS
# driver comes from AJA's installer), no plugin loading (that needs mbedtls).
# Its configure writes ntv2version.h into the source tree: unpacked fresh.
# vrecord's patches (Release/vendor/libajantv2, applied on every platform):
# 0002 lets its configure run with CMake 4, which leaves CMAKE_OSX_SYSROOT
# empty (AJA's own fix from after 18.0.0); 0001 changes only MinGW builds.
AJA_TAG=ntv2_18_0_0
step "libajantv2 18.0.0 (static)"
fetch "https://github.com/aja-video/libajantv2/archive/refs/tags/${AJA_TAG}.tar.gz" "libajantv2-${AJA_TAG}.tar.gz" \
      46ea35f131ac795107d953d86de63fe3a490594b8abb109ad2d1efcb2eeaf1fa
rm -rf "$WORK/libajantv2-${AJA_TAG}" "$WORK/libajantv2-build" "$OUT/aja"
tar -xzf "$DL/libajantv2-${AJA_TAG}.tar.gz" -C "$WORK"
for p in "$ROOT"/Release/vendor/libajantv2/*.patch ; do
    (cd "$WORK/libajantv2-${AJA_TAG}" && patch -p1 -N -s -i "$p")
done
# the configure's log is shown only when it fails: name the CMake and SDK here
echo "libajantv2 with $(cmake --version 2>&1 | sed -n 1p), SDK $(xcrun --sdk macosx --show-sdk-path 2> /dev/null) ($(xcrun --sdk macosx --show-sdk-version 2> /dev/null))"
AJA_LOG="$WORK/libajantv2.log"
{
    cmake -S "$WORK/libajantv2-${AJA_TAG}" -B "$WORK/libajantv2-build" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$OUT/aja" -DCMAKE_INSTALL_LIBDIR=lib \
        -DAJANTV2_DISABLE_DEMOS=ON -DAJANTV2_DISABLE_DRIVER=ON -DAJANTV2_DISABLE_TESTS=ON \
        -DAJANTV2_DISABLE_TOOLS=ON -DAJANTV2_DISABLE_PLUGIN_LOAD=ON \
    && cmake --build "$WORK/libajantv2-build" -j"$JOBS" \
    && cmake --install "$WORK/libajantv2-build"
} > "$AJA_LOG" 2>&1 || { echo "::error::libajantv2 did not build" ; tail -60 "$AJA_LOG" ; exit 1 ; }

# ---------------------------------------------------------------- checks
step "checks"
FAILS=0
# sdl2-compat without SDL3 beside it: see the bundle step
if [[ -f "$OUT/ffmpeg-lib/libSDL2-2.0.0.dylib" ]] && grep -q 'libSDL3\.dylib' "$OUT/ffmpeg-lib/libSDL2-2.0.0.dylib" \
        && [[ ! -f "$OUT/ffmpeg-lib/libSDL3.dylib" ]] ; then
    echo "::error::ffmpeg-lib/libSDL2-2.0.0.dylib is sdl2-compat and ffmpeg-lib/libSDL3.dylib is missing"
    FAILS=$((FAILS + 1))
fi
for f in "$OUT"/bin/* "$OUT"/ffmpeg-lib/*.dylib ; do
    [[ -f "$f" ]] || continue
    if otool -L "$f" | tail -n +2 | grep -E "^[[:space:]]*(/usr/local/|/opt/homebrew/)" > /dev/null ; then
        echo "::error::$(basename "$f") still loads a Homebrew library:" ; otool -L "$f" | grep -E "(/usr/local/|/opt/homebrew/)"
        FAILS=$((FAILS + 1))
    fi
done
# read whole lists (no early-exiting grep -q on a pipe). The filters are asked
# of ffmpeg-ma (the same static libavfilter as ffplay-ma): ffplay-ma has hung
# on a headless runner, for the job's whole 6 hours.
DEVICES="$("$OUT/bin/ffmpeg-ma" -hide_banner -devices 2>&1 < /dev/null)"
FILTERS="$("$OUT/bin/ffmpeg-ma" -hide_banner -filters 2>&1 < /dev/null)"
ENCODERS="$("$OUT/bin/ffmpeg-ma" -hide_banner -encoders 2>&1 < /dev/null)"
# ffplay-ma starts: with a time limit (macOS has no timeout command), and a
# hang is reported, never waited for
"$OUT/bin/ffplay-ma" -hide_banner -version > "$WORK/ffplay-version.txt" 2>&1 < /dev/null &
FFPLAY_PID=$!
for _ in $(seq 1 30) ; do
    kill -0 "$FFPLAY_PID" 2> /dev/null || break
    sleep 1
done
if kill -0 "$FFPLAY_PID" 2> /dev/null ; then
    kill -9 "$FFPLAY_PID" 2> /dev/null || true
    wait "$FFPLAY_PID" 2> /dev/null || true
    echo "::warning::ffplay-ma -version did not exit within 30 s on this runner (stopped)"
elif grep -q "^ffplay version" "$WORK/ffplay-version.txt" ; then
    echo "ok  ffplay-ma starts"
else
    echo "::error::ffplay-ma does not start:" ; head -5 "$WORK/ffplay-version.txt"
    FAILS=$((FAILS + 1))
fi
for need in avfoundation decklink ; do
    if [[ "$DEVICES" =~ [[:space:]]${need}[[:space:]] ]] ; then echo "ok  device $need" ; else echo "::error::no $need device" ; FAILS=$((FAILS + 1)) ; fi
done
# vrecord 0104: the DeckLink input's vbi_frame option (tested end to end by
# the Linux build, against a stand-in DeckLink library)
DLOPTS="$("$OUT/bin/ffmpeg-ma" -hide_banner -h demuxer=decklink 2>&1 < /dev/null)"
[[ "$DLOPTS" == *"-vbi_frame "* ]] && echo "ok  decklink vbi_frame" || { echo "::error::the decklink input has no vbi_frame option (vrecord 0104)" ; FAILS=$((FAILS + 1)) ; }
[[ "$FILTERS" == *" drawtext "* ]] && echo "ok  drawtext" || { echo "::error::no drawtext" ; FAILS=$((FAILS + 1)) ; }
for enc in libopus libopenh264 libx264 h264_videotoolbox ffv1 libopenjpeg ; do
    [[ "$ENCODERS" == *" $enc "* ]] && echo "ok  encoder $enc" || { echo "::error::no $enc encoder" ; FAILS=$((FAILS + 1)) ; }
done
# libajantv2: the static library, the CMake package vrecord-aja is built
# with, and the pinned release (vrecord-aja itself is checked by the Qt6
# self-test: it starts and its simulated card streams)
AJAVER="$(grep -h -E '^#define AJA_NTV2_SDK_VERSION_(MAJOR|MINOR|POINT)' "$OUT"/aja/include/libajantv2/ajantv2/includes/ntv2version.h 2> /dev/null | awk '{print $3}' | paste -sd. -)"
if [[ -f "$OUT/aja/lib/libajantv2.a" && -f "$OUT/aja/lib/cmake/ajantv2/ajantv2Config.cmake" && "$AJAVER" == 18.0.0 ]] ; then
    echo "ok  libajantv2 $AJAVER"
else
    echo "::error::libajantv2 18.0.0 is not in $OUT/aja (found '${AJAVER}')" ; FAILS=$((FAILS + 1))
fi
{
    echo "ffmpeg-ma for macOS $(uname -m), built $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "FFmpeg 9.0.1 + ffmpeg-ma-patch ${PATCH_COMMIT} + vrecord 0100 (DeckLink IID) / 0101 (dshow close) / 0102 (dshow format change) / 0103 (Vulkan-Headers 1.4.370) / 0104 (DeckLink vbi_frame); HarfBuzz ${HB} and OpenJPEG ${OPJ} (static); DeckLink headers ${DLSDK_COMMIT}"
    echo "libajantv2 ${AJA_TAG} (aja/, static, for vrecord-aja)"
    "$OUT/bin/ffmpeg-ma" -hide_banner -buildconf 2>&1 | head -40
} > "$OUT/BUILDINFO"
du -sh "$OUT"
exit $(( FAILS > 0 ? 1 : 0 ))
