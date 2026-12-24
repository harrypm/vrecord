#!/usr/bin/env bash
# Recreate the Windows build inputs (VRECORD_BUILD) from pinned upstream
# sources + the vendored vrecord patches, for Release/build-windows-portable.sh.
# Run in an MSYS2 UCRT64 shell (CI: msys2/setup-msys2 with the packages listed
# in .github/workflows/build-windows.yml).
#
#   VRECORD_BUILD=/d/vrecord-build bash Release/ci/windows-build-deps.sh
#
# Every download is pinned by sha256. Each step is skipped when its output
# already exists (the CI cache keeps them between runs), but ffmpeg-ma is
# rebuilt when its recipe changed (ffmpeg-install/ffmpeg-ma.recipe).
set -euo pipefail
export TMPDIR=/tmp TMP=/tmp TEMP=/tmp
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
B="${VRECORD_BUILD:-$HOME/vrecord-build}"
DL="$B/downloads"
mkdir -p "$B" "$DL"
JOBS="$(nproc)"

fetch() {   # fetch <url> <file> <sha256> [mirror url]
    local url="$1" file="$DL/$2" sum="$3" mirror="${4:-}"
    if [[ ! -f "$file" ]] || ! echo "$sum  $file" | sha256sum -c --status ; then
        echo "::group::download $2"
        if ! curl -fL --retry 5 --retry-delay 10 --retry-all-errors "$url" -o "$file.part" ; then
            [[ -n "$mirror" ]] || exit 1
            echo "primary download failed; trying the mirror $mirror"
            curl -fL --retry 5 --retry-delay 10 --retry-all-errors "$mirror" -o "$file.part"
        fi
        mv -f "$file.part" "$file"
        echo "::endgroup::"
    fi
    if ! echo "$sum  $file" | sha256sum -c --status ; then
        echo "::error::checksum mismatch for $2 ($(sha256sum "$file" | cut -c1-64))"
        exit 1
    fi
}

step() { echo "=== $* ===" ; }

# ---------------------------------------------------------------- DeckLink headers
# MartinPulec/desktopvideo_sdk-api v16.0 (BSL-1.0): its CI builds the
# C-compatible Windows API with widl (deck-win-api.zip) + vrecord's shim for
# FFmpeg 9's DeckLinkAPI_v14_2_1.h include
if [[ ! -f "$B/decklink-include/DeckLinkAPI.h" ]] ; then
    step "DeckLink SDK headers"
    fetch "https://github.com/MartinPulec/desktopvideo_sdk-api/releases/download/v16.0/deck-win-api.zip" \
          deck-win-api.zip 01ed12bdbb8717b62bf9d6b6186a63cfc71d5e30249fcb8ba919dfe8364d6fd0
    rm -rf "$B/decklink-include" && mkdir -p "$B/decklink-include"
    unzip -o -q "$DL/deck-win-api.zip" -d "$B/decklink-include"
    cp -f "$ROOT/Release/vendor/decklink-win/DeckLinkAPI_v14_2_1.h" "$B/decklink-include/"
fi

# ---------------------------------------------------------------- ffmpeg-ma
# FFmpeg 9.0.1 + MediaArea's ffmpeg-ma patch set (pinned commit, as the
# mediaarea/homebrew-mediaarea formula) + vrecord's patches (0100 Windows
# DeckLink IID, 0101 dshow close deadlock, 0102 dshow allow_format_change,
# 0103 builds with Vulkan-Headers 1.4.370: FFmpeg master 8538c65284, 0104
# DeckLink vbi_frame: the VBI lines above the SD picture),
# built with decklink + drawtext (Release/build-ffmpeg-windows.sh flags).
# Its recipe: this section, Release/build-ffmpeg-windows.sh (the configure
# flags) and Release/vendor/ffmpeg-ma (MediaArea's patch commit and series,
# vrecord's patches). CI's cache key changes with them; a build folder kept
# between local builds is checked against the recipe its ffmpeg-install was
# built from (ffmpeg-install/ffmpeg-ma.recipe), so it cannot keep an
# ffmpeg-ma from an older patch set.
FFMA_RECIPE="$( { awk '/^# ----------/ { p = ($NF == "ffmpeg-ma") } p' "$ROOT/Release/ci/windows-build-deps.sh"
                  cat "$ROOT/Release/build-ffmpeg-windows.sh" "$ROOT"/Release/vendor/ffmpeg-ma/{PATCH_COMMIT,series} \
                      "$ROOT"/Release/vendor/ffmpeg-ma/01[0-9][0-9]-*.patch
                } | sha256sum | cut -c1-64)"
if [[ -x "$B/ffmpeg-install/bin/ffmpeg.exe" && "$(cat "$B/ffmpeg-install/ffmpeg-ma.recipe" 2> /dev/null)" != "$FFMA_RECIPE" ]] ; then
    echo "note: $B/ffmpeg-install was built from another recipe (Release/vendor/ffmpeg-ma or the build scripts changed): rebuilding it"
    rm -rf "$B/ffmpeg-install"
fi
if [[ ! -x "$B/ffmpeg-install/bin/ffmpeg.exe" ]] ; then
    step "ffmpeg-ma"
    fetch "https://ffmpeg.org/releases/ffmpeg-9.0.1.tar.xz" ffmpeg-9.0.1.tar.xz \
          cf38e0e28c7e5605942c4a77755349b0145804a397af37eb1fb4c77cb237f635
    rm -rf "$B/ffmpeg-9.0.1"
    tar -xJf "$DL/ffmpeg-9.0.1.tar.xz" -C "$B"
    PATCH_COMMIT="$(cat "$ROOT/Release/vendor/ffmpeg-ma/PATCH_COMMIT")"
    while read -r name sum ; do
        [[ -z "$name" || "$name" == \#* ]] && continue
        fetch "https://raw.githubusercontent.com/MediaArea/ffmpeg-ma-patch/${PATCH_COMMIT}/${name}" "$name" "$sum"
        (cd "$B/ffmpeg-9.0.1" && patch -p1 -N -s -i "$DL/$name")
    done < "$ROOT/Release/vendor/ffmpeg-ma/series"
    for p in "$ROOT"/Release/vendor/ffmpeg-ma/01[0-9][0-9]-*.patch ; do
        (cd "$B/ffmpeg-9.0.1" && patch -p1 -N -s -i "$p")
    done
    # vrecord 0104: the VBI frame layout (libavdevice/decklink_vbi.h), as C and C++
    for compiler in "gcc -std=c99" "g++ -x c++ -std=c++11" ; do
        $compiler -Wall -Wextra -Werror -I "$B/ffmpeg-9.0.1/libavdevice" \
            "$ROOT/Release/vendor/ffmpeg-ma/tests/decklink_vbi_test.c" -o "$B/decklink_vbi_test.exe"
        "$B/decklink_vbi_test.exe" > "$B/decklink_vbi_test.log" || { cat "$B/decklink_vbi_test.log" ; exit 1 ; }
    done
    echo "ok  decklink_vbi.h layout test (C and C++)"
    bash "$ROOT/Release/build-ffmpeg-windows.sh" "$B"
    echo "$FFMA_RECIPE" > "$B/ffmpeg-install/ffmpeg-ma.recipe"
fi

# ---------------------------------------------------------------- deckcontrol
# bavc/deckcontrol v0.6 (unmodified) + vrecord's COM dispatch for Windows
if [[ ! -x "$B/deckcontrol-src/deckcontrol.exe" ]] ; then
    step "deckcontrol"
    fetch "https://github.com/bavc/deckcontrol/archive/refs/tags/v0.6.tar.gz" deckcontrol-0.6.tar.gz \
          e4a184ff6ec64aef8cccd15712797e7507d2de1ce873396703d575047ae1463e
    rm -rf "$B/deckcontrol-src" "$B/deckcontrol-0.6"
    tar -xzf "$DL/deckcontrol-0.6.tar.gz" -C "$B"
    mv "$B/deckcontrol-0.6" "$B/deckcontrol-src"
    cp -f "$ROOT"/Release/vendor/decklink-win/DeckLinkAPIDispatch_win.* "$B/deckcontrol-src/"
    (cd "$B/deckcontrol-src" && g++ -O2 -I"$B/decklink-include" -include DeckLinkAPIDispatch_win.h \
        deckcontrol.cpp DeckLinkAPIDispatch_win.cpp -o deckcontrol.exe -pthread -lole32 -loleaut32)
fi

# ---------------------------------------------------------------- libajantv2
# AJA's NTV2 SDK 18.0.0 (MIT), the pinned release on every platform: the
# static library, its headers and CMake package in aja/, for vrecord-aja
# (build-windows-portable.sh: -Dajantv2_DIR=$B/aja/lib/cmake/ajantv2). AJA
# builds it with MSVC only: vrecord's MinGW-w64 patch (Release/vendor/
# libajantv2). No demos, tools, tests or driver (the Windows driver comes
# from AJA's installer), no plugin loading (that needs mbedtls). The patches
# are applied on every platform (0002, CMake 4 on macOS, changes nothing
# here). Its configure writes ntv2version.h into the source tree: unpacked
# fresh.
AJA_TAG=ntv2_18_0_0
if [[ ! -f "$B/aja/lib/cmake/ajantv2/ajantv2Config.cmake" ]] ; then
    step "libajantv2 18.0.0"
    fetch "https://github.com/aja-video/libajantv2/archive/refs/tags/${AJA_TAG}.tar.gz" "libajantv2-${AJA_TAG}.tar.gz" \
          46ea35f131ac795107d953d86de63fe3a490594b8abb109ad2d1efcb2eeaf1fa
    rm -rf "$B/libajantv2-${AJA_TAG}" "$B/libajantv2-build" "$B/aja"
    tar -xzf "$DL/libajantv2-${AJA_TAG}.tar.gz" -C "$B"
    for p in "$ROOT"/Release/vendor/libajantv2/*.patch ; do
        (cd "$B/libajantv2-${AJA_TAG}" && patch -p1 -N -s -i "$p")
    done
    cmake -S "$B/libajantv2-${AJA_TAG}" -B "$B/libajantv2-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$B/aja" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
        -DAJANTV2_DISABLE_DEMOS=ON -DAJANTV2_DISABLE_DRIVER=ON -DAJANTV2_DISABLE_TESTS=ON \
        -DAJANTV2_DISABLE_TOOLS=ON -DAJANTV2_DISABLE_PLUGIN_LOAD=ON
    cmake --build "$B/libajantv2-build" -j "$JOBS"
    cmake --install "$B/libajantv2-build"
    rm -rf "$B/libajantv2-${AJA_TAG}" "$B/libajantv2-build"
fi
# the pinned release, with its CMake package (vrecord-aja itself is checked
# by the package tests: it starts and its simulated card streams)
AJAVER="$(grep -h -E '^#define AJA_NTV2_SDK_VERSION_(MAJOR|MINOR|POINT)' "$B"/aja/include/libajantv2/ajantv2/includes/ntv2version.h 2> /dev/null | awk '{print $3}' | paste -sd.)"
if [[ -f "$B/aja/lib/libajantv2.a" && -f "$B/aja/lib/cmake/ajantv2/ajantv2Config.cmake" && "$AJAVER" == 18.0.0 ]] ; then
    echo "ok  libajantv2 $AJAVER"
else
    echo "::error::libajantv2 18.0.0 is not in $B/aja (found '${AJAVER}')" ; exit 1
fi

# ---------------------------------------------------------------- gtkdialog (legacy UI)
# puppylinux-woof-CE gtkdialog 0.8.5e (as the amiaos formula) + vrecord's
# Windows patch; GTK3 build
if [[ ! -x "$B/gtkdialog-install/bin/gtkdialog.exe" ]] ; then
    step "gtkdialog"
    fetch "https://github.com/puppylinux-woof-CE/gtkdialog/archive/refs/tags/0.8.5e.tar.gz" gtkdialog-0.8.5e.tar.gz \
          93561ed4042c113b85aa5550f51ae4e6980a5de6e083db5c358d6fc2fb2feb0a
    rm -rf "$B/gtkdialog-0.8.5e"
    tar -xzf "$DL/gtkdialog-0.8.5e.tar.gz" -C "$B"
    cd "$B/gtkdialog-0.8.5e"
    patch -p1 -N -s -i "$ROOT/Release/vendor/gtkdialog/0001-vrecord-windows.patch"
    ./autogen.sh > /dev/null
    ./configure --prefix="$B/gtkdialog-install" --enable-gtk3 > /dev/null
    # the program only: the texinfo manual needs a version.texi the release
    # tarball lacks (the package ships no gtkdialog docs anyway)
    make -C src -j"$JOBS" > /dev/null
    make -C src install > /dev/null
    cd "$ROOT"
fi

# ---------------------------------------------------------------- xmlstarlet
if [[ ! -x "$B/xmlstarlet-install/bin/xml.exe" && ! -x "$B/xmlstarlet-install/bin/xmlstarlet.exe" ]] ; then
    step "xmlstarlet"
    fetch "https://downloads.sourceforge.net/project/xmlstar/xmlstarlet/1.6.1/xmlstarlet-1.6.1.tar.gz" xmlstarlet-1.6.1.tar.gz \
          15d838c4f3375332fd95554619179b69e4ec91418a3a5296e7c631b7ed19e7ca
    rm -rf "$B/xmlstarlet-1.6.1"
    tar -xzf "$DL/xmlstarlet-1.6.1.tar.gz" -C "$B"
    cd "$B/xmlstarlet-1.6.1"
    for p in "$ROOT"/Release/patches/xmlstarlet/*.patch ; do
        patch -p1 -N -s -i "$p"
    done
    ./configure --prefix="$B/xmlstarlet-install" > /dev/null
    make -j"$JOBS" > /dev/null
    make install > /dev/null
    cd "$ROOT"
fi

# ---------------------------------------------------------------- prebuilt CLI tools
if [[ ! -f "$B/mediainfo-cli/MediaInfo.exe" ]] ; then
    step "MediaInfo CLI"
    fetch "https://mediaarea.net/download/binary/mediainfo/26.05/MediaInfo_CLI_26.05_Windows_x64.zip" mediainfo-cli.zip \
          f7f80620ce6d14f4995f0de6f98e3ef18ad29496db01899571152ee3311229f9
    rm -rf "$B/mediainfo-cli" && unzip -o -q "$DL/mediainfo-cli.zip" -d "$B/mediainfo-cli"
fi
if [[ ! -f "$B/mediaconch-x/MediaConch.exe" ]] ; then
    step "MediaConch CLI"
    fetch "https://mediaarea.net/download/binary/mediaconch/25.04/MediaConch_CLI_25.04_Windows_x64.zip" mediaconch-cli.zip \
          f5d7cb18829c3c6b5e6ec01c531cc7b2423ee3cd0795cf7113fce0aef67dc5b6
    rm -rf "$B/mediaconch-x" && unzip -o -q "$DL/mediaconch-cli.zip" -d "$B/mediaconch-x"
fi
if [[ ! -f "$B/dvrescue-x/DVRescue.exe" && ! -f "$B/dvrescue-x/dvrescue.exe" ]] ; then
    step "DVRescue CLI"
    fetch "https://mediaarea.net/download/binary/dvrescue/24.07/dvrescue_CLI_24.07_Windows_x64.zip" dvrescue-cli.zip \
          6ed5fa84d83732da3a167330b6f367e9f2231a46b8e14f68ff02a2415fb5bd77
    rm -rf "$B/dvrescue-x" && unzip -o -q "$DL/dvrescue-cli.zip" -d "$B/dvrescue-x"
    # the package expects DVRescue.exe (the name the shell resolves case-insensitively)
    [[ -f "$B/dvrescue-x/dvrescue.exe" && ! -f "$B/dvrescue-x/DVRescue.exe" ]] && mv "$B/dvrescue-x/dvrescue.exe" "$B/dvrescue-x/DVRescue.exe"
fi
if [[ ! -f "$B/mkvtoolnix/mkvtoolnix/mkvpropedit.exe" ]] ; then
    step "MKVToolNix"
    fetch "https://mkvtoolnix.download/windows/releases/103.0/mkvtoolnix-64-bit-103.0.7z" mkvtoolnix-64-bit-103.0.7z \
          01d76dbfdbd5615d9e02f69b0710d1429a902d47a98c8eee33bd884c4fcb3cbf
    rm -rf "$B/mkvtoolnix" && mkdir -p "$B/mkvtoolnix"
    7z x -y -o"$B/mkvtoolnix" "$DL/mkvtoolnix-64-bit-103.0.7z" > /dev/null
fi
if [[ ! -f "$B/dejavu-fonts/dejavu-fonts-ttf-2.37/ttf/DejaVuSans.ttf" ]] ; then
    step "DejaVu fonts"
    fetch "https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.zip" dejavu-fonts-ttf-2.37.zip \
          7576310b219e04159d35ff61dd4a4ec4cdba4f35c00e002a136f00e96a908b0a
    rm -rf "$B/dejavu-fonts" && unzip -o -q "$DL/dejavu-fonts-ttf-2.37.zip" -d "$B/dejavu-fonts"
fi
if [[ ! -f "$B/cowsay/bin/cowsay" ]] ; then
    step "cowsay"
    fetch "https://github.com/cowsay-org/cowsay/archive/refs/tags/v3.8.4.tar.gz" cowsay-3.8.4.tar.gz \
          c15bc10712835d3a9bcda780dc9453362567bf48d1185905dc7ef2334d79aadd
    rm -rf "$B/cowsay-3.8.4"
    tar -xzf "$DL/cowsay-3.8.4.tar.gz" -C "$B"
    make -C "$B/cowsay-3.8.4" install prefix="$B/cowsay" > /dev/null
fi
# mpv for the QC view: shinchiro's static build (the one the local package
# was tested with; no DLLs to collect). NOT MSYS2's mpv: run without a
# desktop it hangs even on --version (2026-11-11, CI and locally).
# shinchiro prunes GitHub releases after ~40 days: the SourceForge mirror
# keeps the identical file (same sha256)
MPV_7Z="mpv-x86_64-20261108-git-55d3feb45c.7z"
if [[ ! -f "$B/mpv-x/.shinchiro-20261108" ]] ; then
    step "mpv (shinchiro 20261108)"
    fetch "https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/20261108/${MPV_7Z}" "$MPV_7Z" \
          465faafbf90527421ccc304870f02e59f3f47d3361a6f526ef95f40f8f2c2459 \
          "https://downloads.sourceforge.net/project/mpv-player-windows/64bit/${MPV_7Z}"
    rm -rf "$B/mpv-x"
    7z x -y -o"$B/mpv-x" "$DL/$MPV_7Z" > /dev/null
    test -f "$B/mpv-x/mpv.exe" && test -f "$B/mpv-x/mpv.com"
    touch "$B/mpv-x/.shinchiro-20261108"
fi
step "build inputs ready in $B"
ls "$B"
