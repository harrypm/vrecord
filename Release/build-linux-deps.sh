#!/usr/bin/env bash
# Build vrecord's Linux runtime tools from pinned sources, without Homebrew.
#
# The tools the packages took from Homebrew are built here against the
# system's libraries (Ubuntu 22.04 in CI: the glibc floor of the packages),
# so they run with the system loader and linux-bundle-tools.sh copies their
# libraries like those of the apt tools - no Homebrew glibc to carry along.
#
#   ffmpeg-ma, ffplay-ma, ffprobe-ma  FFmpeg 9.0.1 + MediaArea's ffmpeg-ma patch
#                       set (pinned, the same as Windows / macOS:
#                       Release/vendor/ffmpeg-ma) + vrecord's DeckLink patch;
#                       DeckLink (pinned MediaArea headers), drawtext, SDL2
#                       (ffplay), x264 / openh264 / opus / OpenJPEG, VAAPI /
#                       VDPAU / NVDEC (vendored nv-codec-headers) for GPU decode,
#                       ALSA / PulseAudio / V4L2 capture. libav* static.
#   gtkdialog           0.8.5e (as the amiaos formula, GTK2)
#   cowsay              3.8.4
#   timecodexml2webvtt  MediaArea timecodexml 0.2
#   deckcontrol         bavc 0.6 (against the same DeckLink headers)
#   libajantv2          AJA's NTV2 SDK 18.0.0 (MIT), static, into aja/: the
#                       library vrecord-aja (qt6/aja, the AJA capture helper)
#                       is built with - the same release as Windows / macOS
#   dvrescue, dvpackager  MediaArea dvrescue 24.07 (FromSource)
#   mediainfo           MediaArea MediaInfo CLI 26.05 (FromSource)
#   mediaconch          MediaArea MediaConch CLI 25.04 (FromSource: its own
#                       static libxml2 / libxslt / sqlite / libevent / jansson)
#   xmlstarlet          1.6.1
#   gnuplot             6.0.3 (no X / Qt / Cairo: the gd terminals vrecord
#                       draws its QCTools graphs with: jpeg, png)
#   mpv                 0.42.0 against this ffmpeg-ma's libav* (static) and
#                       libplacebo 7.387.0 (static, OpenGL), Lua for the OSC;
#                       built with Meson 1.12.1 (pinned: 22.04's is too old)
#   mkvmerge, mkvinfo, mkvextract, mkvpropedit
#                       MKVToolNix 103.0, MKVToolNix's own AppImage (a pinned
#                       upstream binary: building it needs newer libebml /
#                       libmatroska / Boost than 22.04 has), unpacked into
#                       opt/mkvtoolnix with the libraries it ships, run by
#                       wrappers in bin/ (its old GLib / ICU must not mix with
#                       the other tools' libraries)
#
#   bash Release/build-linux-deps.sh [OUT_DIR]
#     OUT_DIR (default $VRECORD_BUILD/linux-deps, VRECORD_BUILD default
#     $HOME/vrecord-build): bin/ opt/ share/cowsay/ include/decklink/ aja/
#     BUILDINFO ffmpeg-ma.recipe
#
# Each tool is skipped when OUT_DIR already has it (CI caches OUT_DIR, keyed
# on this script and Release/vendor/**), but ffmpeg-ma and mpv are rebuilt
# when ffmpeg-ma's recipe changed; every download is pinned by sha256
# and kept in $VRECORD_BUILD/downloads. The build trees in
# $VRECORD_BUILD/linux-deps-work are removed once everything is checked
# (KEEP_WORK=1 keeps them).
#
# Build packages (Ubuntu / Debian; CI installs them):
#   build-essential nasm pkg-config autoconf automake libtool bison flex
#   libsdl2-dev libx264-dev libopenh264-dev libopus-dev libopenjp2-7-dev libfreetype-dev
#   libharfbuzz-dev libfribidi-dev libass-dev libva-dev libvdpau-dev
#   libasound2-dev libpulse-dev libgtk2.0-dev libavc1394-dev libiec61883-dev
#   libraw1394-dev zlib1g-dev squashfs-tools libxml2-dev libxslt1-dev
#   libgd-dev liblua5.2-dev python3-jinja2 libx11-dev libxext-dev libxv-dev
#   libxkbcommon-dev libxrandr-dev libxinerama-dev libxss-dev libxpresent-dev
#   libegl-dev libwayland-dev wayland-protocols libdrm-dev libuchardet-dev
#   libvulkan-dev (headers only: libplacebo compiles its Vulkan stubs even
#   with Vulkan disabled; nothing links libvulkan) cmake libudev-dev
#   (libajantv2: its CMake package names udev among its link libraries)
set -euo pipefail
[[ "$(uname -s)" == Linux ]] || { echo "ERROR: Linux only" >&2 ; exit 1 ; }
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
B="${VRECORD_BUILD:-$HOME/vrecord-build}"
OUT="${1:-$B/linux-deps}"
WORK="$B/linux-deps-work"
DL="$B/downloads"
mkdir -p "$DL" "$WORK" "$OUT/bin"
JOBS="$(nproc)"
# never Homebrew: its pkg-config / libraries need its own glibc
PATH="$(echo "$PATH" | tr ':' '\n' | grep -v linuxbrew | paste -sd: -)"
export PATH

fetch() {   # fetch <url> <file> <sha256>
    local url="$1" file="$DL/$2" sum="$3"
    if [[ ! -f "$file" ]] || ! echo "$sum  $file" | sha256sum -c --status ; then
        curl -fL --retry 5 --retry-delay 10 --retry-all-errors "$url" -o "$file.part"
        mv -f "$file.part" "$file"
    fi
    if ! echo "$sum  $file" | sha256sum -c --status ; then
        echo "::error::checksum mismatch for $2 ($(sha256sum "$file" | cut -c1-64))"
        exit 1
    fi
}
step() { echo "=== $* ===" ; }
# a build step with its output in a log: shown (its end) only when it fails
# (meson / ninja report compile errors on stdout)
logged() {   # logged <log name> <command...>
    local log="$WORK/$1.log" ; shift
    "$@" > "$log" 2>&1 || { echo "::error::failed: $*" ; tail -60 "$log" ; exit 1 ; }
}
unpack() {   # unpack <archive in DL> -> fresh tree under WORK
    tar -xf "$DL/$1" -C "$WORK"
}

# ---------------------------------------------------------------- DeckLink headers
# MediaArea/decklink-sdk-headers, the same pinned commit as the macOS build
DLSDK_COMMIT=27a47e3872c58a25418701aadab448b9e6bedcd3
SDK="$OUT/include/decklink"
if [[ ! -f "$SDK/DeckLinkAPI.h" ]] ; then
    step "DeckLink SDK headers ${DLSDK_COMMIT:0:12}"
    fetch "https://github.com/MediaArea/decklink-sdk-headers/archive/${DLSDK_COMMIT}.tar.gz" \
          "decklink-sdk-headers-${DLSDK_COMMIT}.tar.gz" aafdf6592ae3f12fbcb368a8c95e0ae801c8866bca9ac43093680730603bbbc4
    rm -rf "$WORK/decklink-sdk-headers-${DLSDK_COMMIT}" "$SDK"
    unpack "decklink-sdk-headers-${DLSDK_COMMIT}.tar.gz"
    mkdir -p "$(dirname "$SDK")"
    cp -a "$WORK/decklink-sdk-headers-${DLSDK_COMMIT}/DeckLinkSDK/Linux/include" "$SDK"
fi
[[ -f "$SDK/DeckLinkAPI.h" ]] || { echo "::error::no DeckLinkAPI.h in $SDK" ; exit 1 ; }

# ---------------------------------------------------------------- libajantv2
# AJA's NTV2 SDK (MIT), the pinned release on every platform: the static
# library, its headers and CMake package in aja/, for vrecord-aja (the qt6
# build: -Dajantv2_DIR=$OUT/aja/lib/cmake/ajantv2). No demos, tools, tests
# or kernel driver (the AJA driver comes from AJA / the same source tree:
# see BUILD.md), no plugin loading (that would need mbedtls). Its configure
# writes ntv2version.h into the source tree: unpacked fresh for each build.
# vrecord's patches (Release/vendor/libajantv2) are applied on every
# platform: here neither changes the build (0001 is for MinGW, 0002 for the
# macOS SDK setup), so all three build the same source.
AJA_TAG=ntv2_18_0_0
if [[ ! -f "$OUT/aja/lib/cmake/ajantv2/ajantv2Config.cmake" ]] ; then
    step "libajantv2 18.0.0"
    fetch "https://github.com/aja-video/libajantv2/archive/refs/tags/${AJA_TAG}.tar.gz" "libajantv2-${AJA_TAG}.tar.gz" \
          46ea35f131ac795107d953d86de63fe3a490594b8abb109ad2d1efcb2eeaf1fa
    rm -rf "$WORK/libajantv2-${AJA_TAG}" "$WORK/libajantv2-build" "$OUT/aja"
    unpack "libajantv2-${AJA_TAG}.tar.gz"
    for p in "$ROOT"/Release/vendor/libajantv2/*.patch ; do
        (cd "$WORK/libajantv2-${AJA_TAG}" && patch -p1 -N -s -i "$p")
    done
    logged libajantv2-configure cmake -S "$WORK/libajantv2-${AJA_TAG}" -B "$WORK/libajantv2-build" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$OUT/aja" -DCMAKE_INSTALL_LIBDIR=lib \
        -DAJANTV2_DISABLE_DEMOS=ON -DAJANTV2_DISABLE_DRIVER=ON -DAJANTV2_DISABLE_TESTS=ON \
        -DAJANTV2_DISABLE_TOOLS=ON -DAJANTV2_DISABLE_PLUGIN_LOAD=ON
    logged libajantv2-build cmake --build "$WORK/libajantv2-build" -j "$JOBS"
    logged libajantv2-install cmake --install "$WORK/libajantv2-build"
fi

# ---------------------------------------------------------------- ffmpeg-ma
FFLIBS="$WORK/ffmpeg-install"
# ffmpeg-ma's recipe: this section (the FFmpeg release, the configure flags)
# and Release/vendor/ffmpeg-ma (MediaArea's patch commit and series, vrecord's
# patches). CI's cache key changes with them; a folder kept between local
# builds is checked against the recipe its ffmpeg-ma was built from
# (OUT_DIR/ffmpeg-ma.recipe), so it cannot keep one from an older patch set.
# Rebuilt: ffmpeg-ma and mpv, which links its libav*.
FFMA_RECIPE="$( { awk '/^# ----------/ { p = ($NF == "ffmpeg-ma") } p' "$ROOT/Release/build-linux-deps.sh"
                  cat "$ROOT"/Release/vendor/ffmpeg-ma/{PATCH_COMMIT,series} "$ROOT"/Release/vendor/ffmpeg-ma/01[0-9][0-9]-*.patch
                } | sha256sum | cut -c1-64)"
if [[ -x "$OUT/bin/ffmpeg-ma" && "$(cat "$OUT/ffmpeg-ma.recipe" 2> /dev/null)" != "$FFMA_RECIPE" ]] ; then
    echo "note: $OUT/bin/ffmpeg-ma was built from another recipe (Release/vendor/ffmpeg-ma or this script changed): rebuilding it and mpv"
    rm -f "$OUT"/bin/{ffmpeg,ffplay,ffprobe}-ma "$OUT/bin/mpv"
fi
if [[ ! -x "$OUT/bin/ffmpeg-ma" ]] || [[ ! -x "$OUT/bin/mpv" && ! -f "$FFLIBS/lib/libavcodec.a" ]] ; then
    # nv-codec-headers (header only): NVDEC / NVENC without the CUDA toolkit
    NVH=n12.2.72.0
    step "nv-codec-headers $NVH"
    fetch "https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/${NVH}.tar.gz" \
          "nv-codec-headers-${NVH}.tar.gz" dbeaec433d93b850714760282f1d0992b1254fc3b5a6cb7d76fc1340a1e47563
    rm -rf "$WORK/nv-codec-headers-${NVH}" "$WORK/deps"
    unpack "nv-codec-headers-${NVH}.tar.gz"
    make -C "$WORK/nv-codec-headers-${NVH}" PREFIX="$WORK/deps" install > /dev/null

    step "FFmpeg 9.0.1 + ffmpeg-ma patches"
    fetch "https://ffmpeg.org/releases/ffmpeg-9.0.1.tar.xz" ffmpeg-9.0.1.tar.xz \
          cf38e0e28c7e5605942c4a77755349b0145804a397af37eb1fb4c77cb237f635
    rm -rf "$WORK/ffmpeg-9.0.1" "$WORK/ffmpeg-install"
    unpack ffmpeg-9.0.1.tar.xz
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
    export PKG_CONFIG_PATH="$WORK/deps/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    OPTIONAL=()
    for lib in x264:libx264 openh264:libopenh264 opus:libopus libopenjp2:libopenjpeg libass:libass ; do
        if pkg-config --exists "${lib%%:*}" ; then
            OPTIONAL+=("--enable-${lib##*:}")
        else
            echo "note: ${lib%%:*} not found (pkg-config) - building without ${lib##*:}"
        fi
    done
    (
        cd "$WORK/ffmpeg-9.0.1"
        ./configure \
            --prefix="$WORK/ffmpeg-install" \
            --enable-gpl \
            --disable-debug \
            --disable-doc \
            --enable-static \
            --disable-shared \
            --enable-decklink \
            --extra-cflags="-I$SDK" \
            --extra-cxxflags="-I$SDK" \
            --enable-sdl2 \
            --enable-libfreetype \
            --enable-libharfbuzz \
            --enable-libfribidi \
            --enable-alsa \
            --enable-libpulse \
            --enable-vaapi \
            --enable-vdpau \
            --enable-ffnvcodec \
            --enable-nvdec \
            "${OPTIONAL[@]}" \
            || { tail -40 ffbuild/config.log ; exit 1 ; }
        step "make"
        make -j"$JOBS"
        make install > /dev/null
    )
    for prog in ffmpeg ffplay ffprobe ; do
        install -m755 "$WORK/ffmpeg-install/bin/$prog" "$OUT/bin/${prog}-ma"
    done
    echo "$FFMA_RECIPE" > "$OUT/ffmpeg-ma.recipe"
fi

# ---------------------------------------------------------------- gtkdialog
if [[ ! -x "$OUT/bin/gtkdialog" ]] ; then
    step "gtkdialog 0.8.5e"
    fetch "https://github.com/puppylinux-woof-CE/gtkdialog/archive/refs/tags/0.8.5e.tar.gz" gtkdialog-0.8.5e.tar.gz \
          93561ed4042c113b85aa5550f51ae4e6980a5de6e083db5c358d6fc2fb2feb0a
    rm -rf "$WORK/gtkdialog-0.8.5e"
    unpack gtkdialog-0.8.5e.tar.gz
    (
        cd "$WORK/gtkdialog-0.8.5e"
        # the amiaos formula's patch: the parser's prototype (modern compilers
        # reject the implicit declaration)
        sed -i '1i int gtkdialog_parse(void);' src/gtkdialog.c
        ./autogen.sh > /dev/null
        make -j"$JOBS" > /dev/null
        install -m755 src/gtkdialog "$OUT/bin/gtkdialog"
    )
fi

# ---------------------------------------------------------------- cowsay
if [[ ! -x "$OUT/bin/cowsay" ]] ; then
    step "cowsay 3.8.4"
    fetch "https://github.com/cowsay-org/cowsay/archive/refs/tags/v3.8.4.tar.gz" cowsay-3.8.4.tar.gz \
          c15bc10712835d3a9bcda780dc9453362567bf48d1185905dc7ef2334d79aadd
    rm -rf "$WORK/cowsay-3.8.4" "$WORK/cowsay-install"
    unpack cowsay-3.8.4.tar.gz
    make -C "$WORK/cowsay-3.8.4" install prefix="$WORK/cowsay-install" > /dev/null
    # relocatable: the cows are found next to the script (share/cowsay/cows)
    mkdir -p "$OUT/share"
    rm -rf "$OUT/share/cowsay"
    cp -a "$WORK/cowsay-install/share/cowsay" "$OUT/share/cowsay"
    install -m755 "$WORK/cowsay-install/bin/cowsay" "$OUT/bin/cowsay"
    ln -sf cowsay "$OUT/bin/cowthink"
fi

# ---------------------------------------------------------------- timecodexml2webvtt
if [[ ! -x "$OUT/bin/timecodexml2webvtt" ]] ; then
    step "timecodexml 0.2"
    fetch "https://github.com/MediaArea/timecodexml/archive/refs/tags/v0.2.tar.gz" timecodexml-0.2.tar.gz \
          5041dba96511d033df2069450115a58f9f171fb2590372dd35ed6895bc38977b
    rm -rf "$WORK/timecodexml-0.2"
    unpack timecodexml-0.2.tar.gz
    make -C "$WORK/timecodexml-0.2" > /dev/null
    install -m755 "$WORK/timecodexml-0.2/timecodexml2webvtt" "$OUT/bin/timecodexml2webvtt"
fi

# ---------------------------------------------------------------- deckcontrol
if [[ ! -x "$OUT/bin/deckcontrol" ]] ; then
    step "deckcontrol 0.6"
    fetch "https://github.com/bavc/deckcontrol/archive/refs/tags/v0.6.tar.gz" deckcontrol-0.6.tar.gz \
          e4a184ff6ec64aef8cccd15712797e7507d2de1ce873396703d575047ae1463e
    rm -rf "$WORK/deckcontrol-0.6"
    unpack deckcontrol-0.6.tar.gz
    # g++ with the libraries last (Ubuntu's --as-needed drops them otherwise)
    (cd "$WORK/deckcontrol-0.6" && g++ -O2 -I"$SDK" deckcontrol.cpp "$SDK/DeckLinkAPIDispatch.cpp" -o deckcontrol -lpthread -ldl)
    install -m755 "$WORK/deckcontrol-0.6/deckcontrol" "$OUT/bin/deckcontrol"
fi

# ---------------------------------------------------------------- dvrescue + dvpackager
if [[ ! -x "$OUT/bin/dvrescue" ]] ; then
    step "dvrescue 24.07"
    fetch "https://mediaarea.net/download/binary/dvrescue/24.07/dvrescue_CLI_24.07_GNU_FromSource.tar.xz" \
          dvrescue_CLI_24.07_GNU_FromSource.tar.xz c3ff012d0cf6c0bd5c82771f4cb19d2b57a97dfc71e7cef30d04fc65ec071038
    rm -rf "$WORK/dvrescue_CLI_GNU_FromSource"
    unpack dvrescue_CLI_24.07_GNU_FromSource.tar.xz
    # CLI_Compile.sh exits 0 even when a stage fails: check the binary
    (cd "$WORK/dvrescue_CLI_GNU_FromSource" && ./CLI_Compile.sh > "$WORK/dvrescue-build.log" 2>&1) || true
    DVR="$WORK/dvrescue_CLI_GNU_FromSource/dvrescue/Project/GNU/CLI/dvrescue"
    [[ -x "$DVR" ]] || { echo "::error::dvrescue did not build" ; tail -30 "$WORK/dvrescue-build.log" ; exit 1 ; }
    install -m755 "$DVR" "$OUT/bin/dvrescue"
fi
# dvpackager: vrecord's vendored, patched copy (Release/vendor/dvpackager)
install -m755 "$ROOT/Release/vendor/dvpackager/dvpackager" "$OUT/bin/dvpackager"

# ---------------------------------------------------------------- mediainfo
if [[ ! -x "$OUT/bin/mediainfo" ]] ; then
    step "MediaInfo CLI 26.05"
    fetch "https://mediaarea.net/download/binary/mediainfo/26.05/MediaInfo_CLI_26.05_GNU_FromSource.tar.xz" \
          MediaInfo_CLI_26.05_GNU_FromSource.tar.xz 220e54edc92a559cf8c2b4e332eba0116f9f758b2588ea02d432d1894a569c6a
    rm -rf "$WORK/MediaInfo_CLI_GNU_FromSource"
    unpack MediaInfo_CLI_26.05_GNU_FromSource.tar.xz
    # CLI_Compile.sh exits 0 even when a stage fails: check the binary
    (cd "$WORK/MediaInfo_CLI_GNU_FromSource" && ./CLI_Compile.sh > "$WORK/mediainfo-build.log" 2>&1) || true
    MI="$WORK/MediaInfo_CLI_GNU_FromSource/MediaInfo/Project/GNU/CLI/mediainfo"
    [[ -x "$MI" ]] || { echo "::error::mediainfo did not build" ; tail -30 "$WORK/mediainfo-build.log" ; exit 1 ; }
    install -m755 "$MI" "$OUT/bin/mediainfo"
fi

# ---------------------------------------------------------------- mediaconch
if [[ ! -x "$OUT/bin/mediaconch" ]] ; then
    step "MediaConch CLI 25.04"
    fetch "https://mediaarea.net/download/binary/mediaconch/25.04/MediaConch_CLI_25.04_GNU_FromSource.tar.xz" \
          MediaConch_CLI_25.04_GNU_FromSource.tar.xz 2f1b85b893a1cfac29a8b9edca79f9e65faa2199c8e77aa9420af11b3059b2c6
    rm -rf "$WORK/MediaConch_CLI_GNU_FromSource"
    unpack MediaConch_CLI_25.04_GNU_FromSource.tar.xz
    (cd "$WORK/MediaConch_CLI_GNU_FromSource" && ./CLI_Compile.sh > "$WORK/mediaconch-build.log" 2>&1) || true
    MC="$WORK/MediaConch_CLI_GNU_FromSource/MediaConch/Project/GNU/CLI/mediaconch"
    [[ -x "$MC" ]] || { echo "::error::mediaconch did not build" ; tail -30 "$WORK/mediaconch-build.log" ; exit 1 ; }
    install -m755 "$MC" "$OUT/bin/mediaconch"
fi

# ---------------------------------------------------------------- xmlstarlet
if [[ ! -x "$OUT/bin/xmlstarlet" ]] ; then
    step "xmlstarlet 1.6.1"
    fetch "https://downloads.sourceforge.net/project/xmlstar/xmlstarlet/1.6.1/xmlstarlet-1.6.1.tar.gz" xmlstarlet-1.6.1.tar.gz \
          15d838c4f3375332fd95554619179b69e4ec91418a3a5296e7c631b7ed19e7ca
    rm -rf "$WORK/xmlstarlet-1.6.1"
    unpack xmlstarlet-1.6.1.tar.gz
    (
        cd "$WORK/xmlstarlet-1.6.1"
        # the prefixes spelled out: with /bin before /usr/bin on PATH (merged
        # /usr), configure takes / as the prefix and finds no headers
        ./configure --prefix="$WORK/xmlstarlet-install" --with-libxml-prefix=/usr --with-libxslt-prefix=/usr > /dev/null
        make -j"$JOBS" > /dev/null
    )
    install -m755 "$WORK/xmlstarlet-1.6.1/xml" "$OUT/bin/xmlstarlet"
fi

# ---------------------------------------------------------------- gnuplot
if [[ ! -x "$OUT/bin/gnuplot" ]] ; then
    step "gnuplot 6.0.3"
    fetch "https://downloads.sourceforge.net/project/gnuplot/gnuplot/6.0.3/gnuplot-6.0.3.tar.gz" gnuplot-6.0.3.tar.gz \
          ec52e3af8c4083d4538152b3f13db47f6d29929a3f6ecec5365c834e77f251ab
    rm -rf "$WORK/gnuplot-6.0.3"
    unpack gnuplot-6.0.3.tar.gz
    (
        cd "$WORK/gnuplot-6.0.3"
        ./configure --prefix=/usr --with-gd --without-x --without-qt --without-cairo \
            --without-lua --without-latex --disable-wxwidgets \
            --without-libcerf --without-caca --without-readline > /dev/null
        make -j"$JOBS" -C src > /dev/null
    )
    install -m755 "$WORK/gnuplot-6.0.3/src/gnuplot" "$OUT/bin/gnuplot"
fi

# ---------------------------------------------------------------- mpv
if [[ ! -x "$OUT/bin/mpv" ]] ; then
    MESON_V=1.12.1
    step "Meson $MESON_V (build tool)"
    fetch "https://github.com/mesonbuild/meson/releases/download/${MESON_V}/meson-${MESON_V}.tar.gz" \
          "meson-${MESON_V}.tar.gz" ab0a6ca09f8ef70c564c8241fb5a23957886a0b53fb58412b5e07eaf07dba743
    rm -rf "$WORK/meson-${MESON_V}"
    unpack "meson-${MESON_V}.tar.gz"
    # the Python that runs Meson also generates libplacebo's GL loader (glad),
    # which needs Jinja2: the system's Python has it (python3-jinja2). The
    # first python3 on PATH may be another one without it (CI: the Qt
    # install action's own Python comes first).
    PYTHON=""
    for candidate in /usr/bin/python3 "$(command -v python3 || true)" ; do
        if [[ -n "$candidate" ]] && "$candidate" -c 'import jinja2' 2> /dev/null ; then
            PYTHON="$candidate"
            break
        fi
    done
    [[ -n "$PYTHON" ]] || { echo "::error::no python3 with Jinja2 found (install python3-jinja2)" ; exit 1 ; }
    MESON=("$PYTHON" "$WORK/meson-${MESON_V}/meson.py")
    # the static libav* / libplacebo need their private libraries too (only
    # those: --static for the system's shared libraries would ask for their
    # private ones, e.g. libarchive's nettle / acl / lz4, which need not exist)
    mkdir -p "$WORK/tools"
    cat > "$WORK/tools/pkg-config-static" << 'PKGCONFIG'
#!/bin/sh
case " $* " in
    *" libav"*|*" libsw"*|*" libplacebo"*|*" libpostproc"*) exec pkg-config --static "$@" ;;
esac
exec pkg-config "$@"
PKGCONFIG
    chmod 755 "$WORK/tools/pkg-config-static"

    PL=7.387.0
    step "libplacebo $PL (static)"
    # its Vulkan stubs include <vulkan/vulkan.h> although Vulkan is disabled
    pkg-config --exists vulkan || { echo "::error::Vulkan headers not found (install libvulkan-dev)" ; exit 1 ; }
    fetch "https://github.com/haasn/libplacebo/archive/refs/tags/v${PL}.tar.gz" "libplacebo-${PL}.tar.gz" \
          f9e62d3774a9c4cfd198ec3abaa88294aaade2e31c04d5ab02bcf4abc98b1df5
    # its git submodules, at the commits v7.387.0 pins (Jinja2: the system's)
    GLAD=73db193f853e2ee079bf3ca8a64aa2eaf6459043
    FASTFLOAT=97b54ca9e75f5303507699d27c6b4f4efe4641a1
    fetch "https://github.com/Dav1dde/glad/archive/${GLAD}.tar.gz" \
          glad-73db193f.tar.gz 33dbeae44d8315ece57e14eba4b1b4a02ac5406d1c4f49cd20048c91522a6b9a
    fetch "https://github.com/fastfloat/fast_float/archive/${FASTFLOAT}.tar.gz" \
          fast_float-97b54ca9.tar.gz 2b132274539286e41f37857cac22aa8441d21bd86d55de825a3342b149f66801
    rm -rf "$WORK/libplacebo-${PL}" "$WORK/glad-${GLAD}" "$WORK/fast_float-${FASTFLOAT}" "$WORK/mpv-deps"
    unpack "libplacebo-${PL}.tar.gz"
    unpack glad-73db193f.tar.gz
    unpack fast_float-97b54ca9.tar.gz
    rm -rf "$WORK/libplacebo-${PL}/3rdparty/glad" "$WORK/libplacebo-${PL}/3rdparty/fast_float"
    mv "$WORK/glad-${GLAD}" "$WORK/libplacebo-${PL}/3rdparty/glad"
    mv "$WORK/fast_float-${FASTFLOAT}" "$WORK/libplacebo-${PL}/3rdparty/fast_float"
    (
        cd "$WORK/libplacebo-${PL}"
        "${MESON[@]}" setup build --prefix="$WORK/mpv-deps" --libdir=lib --buildtype=release \
            --default-library=static -Dopengl=enabled -Dvulkan=disabled -Dd3d11=disabled \
            -Dglslang=disabled -Dshaderc=disabled -Dlcms=disabled -Dlibdovi=disabled \
            -Ddemos=false -Dtests=false -Dxxhash=disabled -Dunwind=disabled \
            > "$WORK/libplacebo-setup.log" 2>&1 || { tail -40 "$WORK/libplacebo-setup.log" ; exit 1 ; }
        logged libplacebo-compile "${MESON[@]}" compile -C build
        logged libplacebo-install "${MESON[@]}" install -C build
    )

    MPV=0.42.0
    step "mpv $MPV"
    fetch "https://github.com/mpv-player/mpv/archive/refs/tags/v${MPV}.tar.gz" "mpv-${MPV}.tar.gz" \
          bcfebbfa2b65a6d88dc97ea18117831072373e38b5785a2afb874ed4df5070dd
    rm -rf "$WORK/mpv-${MPV}"
    unpack "mpv-${MPV}.tar.gz"
    (
        cd "$WORK/mpv-${MPV}"
        PKG_CONFIG="$WORK/tools/pkg-config-static" \
        PKG_CONFIG_PATH="$WORK/mpv-deps/lib/pkgconfig:$FFLIBS/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" \
        "${MESON[@]}" setup build --prefix="$WORK/mpv-install" --buildtype=release \
            -Dcplayer=true -Dlibmpv=false -Dlua=enabled -Djavascript=disabled \
            -Dvulkan=disabled -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled \
            -Dgl=enabled -Degl=enabled -Dx11=enabled -Dalsa=enabled -Dpulse=enabled \
            > "$WORK/mpv-setup.log" 2>&1 || { tail -40 "$WORK/mpv-setup.log" ; exit 1 ; }
        logged mpv-compile "${MESON[@]}" compile -C build
    )
    install -m755 "$WORK/mpv-${MPV}/build/mpv" "$OUT/bin/mpv"
fi

# ---------------------------------------------------------------- mkvtoolnix
MKVTOOLS=(mkvmerge mkvinfo mkvextract mkvpropedit)
if [[ ! -x "$OUT/opt/mkvtoolnix/bin/mkvmerge" ]] ; then
    step "MKVToolNix 103.0 (upstream AppImage)"
    fetch "https://mkvtoolnix.download/appimage/MKVToolNix_GUI-103.0-x86_64.AppImage" \
          MKVToolNix_GUI-103.0-x86_64.AppImage fefc571382f090d65b1038ba36383222167d248ff9c9a54f6678aa21182a03ee
    # its squashfs starts where the ELF runtime ends (the download is never run)
    APPIMG="$DL/MKVToolNix_GUI-103.0-x86_64.AppImage"
    SQ_OFFSET="$(python3 -I -c '
import struct, sys
h = open(sys.argv[1], "rb").read(64)
print(struct.unpack_from("<Q", h, 0x28)[0] + struct.unpack_from("<H", h, 0x3A)[0] * struct.unpack_from("<H", h, 0x3C)[0])
' "$APPIMG")"
    rm -rf "$WORK/mkvtoolnix" "$OUT/opt/mkvtoolnix"
    unsquashfs -q -n -o "$SQ_OFFSET" -d "$WORK/mkvtoolnix" "$APPIMG" \
        "${MKVTOOLS[@]/#/usr/bin/}" usr/lib > /dev/null
    mkdir -p "$OUT/opt/mkvtoolnix/bin"
    cp -a "$WORK/mkvtoolnix/usr/lib" "$OUT/opt/mkvtoolnix/lib"
    for t in "${MKVTOOLS[@]}" ; do
        install -m755 "$WORK/mkvtoolnix/usr/bin/$t" "$OUT/opt/mkvtoolnix/bin/$t"
        # its build machine's Qt path out, its own lib/ in
        patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$OUT/opt/mkvtoolnix/bin/$t"
    done
fi
# only the libraries the four tools load stay: the AppImage's lib/ is the
# GUI's (Qt GUI, GStreamer, Kerberos, OpenSSL 1.1, ... from its CentOS 8
# build machine), and every library left there is one the .deb's Depends
# scan (linux-deb-depends.sh) reads - its OpenSSL 1.1 made vrecord-qt6 1.2.0
# depend on libssl1.1, which no current Ubuntu / Debian / Mint has. Outside
# the block above so a cached OUT_DIR is trimmed too.
MKVLIB="$OUT/opt/mkvtoolnix/lib"
MKVKEEP="$(
    for t in "${MKVTOOLS[@]}" ; do
        ldd "$OUT/opt/mkvtoolnix/bin/$t" | awk '$2 == "=>" { print $3 }'
    done | while read -r L ; do
        [[ "$(readlink -f "$L")" == "$(readlink -f "$MKVLIB")"/* ]] || continue
        basename "$L" ; basename "$(readlink -f "$L")"
    done | sort -u
)"
[[ -n "$MKVKEEP" ]] || { echo "ERROR: mkvtoolnix: ldd found none of its libraries" >&2 ; exit 1 ; }
find "$MKVLIB" -mindepth 1 -maxdepth 1 -printf '%f\n' | while read -r L ; do
    grep -qxF "$L" <<< "$MKVKEEP" || rm -rf "${MKVLIB:?}/$L"
done
for t in "${MKVTOOLS[@]}" ; do
    printf '#!/bin/sh\n# MKVToolNix 103.0 with the libraries it ships (../opt/mkvtoolnix)\nexec "$(dirname "$(readlink -f "$0")")/../opt/mkvtoolnix/bin/%s" "$@"\n' "$t" > "$OUT/bin/$t"
    chmod 755 "$OUT/bin/$t"
done

# ---------------------------------------------------------------- checks
step "checks"
FAILS=0
fail() { echo "::error::$*" ; FAILS=$((FAILS + 1)) ; }
for f in "$OUT"/bin/* ; do
    [[ -f "$f" && ! -L "$f" ]] || continue
    if head -c 4 "$f" | grep -q ELF ; then
        if ldd "$f" 2>&1 | grep -q -e linuxbrew -e 'not found' ; then
            fail "$(basename "$f"): $(ldd "$f" | grep -e linuxbrew -e 'not found' | head -3 | tr '\n' ' ')"
        fi
    fi
done
for t in "${MKVTOOLS[@]}" ; do
    f="$OUT/opt/mkvtoolnix/bin/$t"
    if ldd "$f" 2>&1 | grep -q 'not found' ; then
        fail "$t: $(ldd "$f" | grep 'not found' | head -3 | tr '\n' ' ')"
    fi
done
DEVICES="$("$OUT/bin/ffmpeg-ma" -hide_banner -devices 2>&1)"
FILTERS="$("$OUT/bin/ffplay-ma" -hide_banner -filters 2>&1)"
HWACCELS="$("$OUT/bin/ffmpeg-ma" -hide_banner -hwaccels 2>&1)"
for need in decklink v4l2 alsa pulse ; do
    [[ "$DEVICES" =~ [[:space:],]${need}[[:space:]] ]] && echo "ok  device $need" || fail "no $need device"
done
# vrecord 0104, the DeckLink input's vbi_frame option: ffmpeg-ma against a
# stand-in libDeckLinkAPI.so, every row of the frames checked
rm -rf "$WORK/decklink-vbi-e2e"
if bash "$ROOT/Release/vendor/ffmpeg-ma/tests/decklink_vbi_e2e.sh" "$OUT/bin/ffmpeg-ma" "$SDK" "$WORK/decklink-vbi-e2e" \
        > "$WORK/decklink-vbi-e2e.log" 2>&1 ; then
    echo "ok  decklink vbi_frame ($(tail -1 "$WORK/decklink-vbi-e2e.log" | sed 's/ (work: .*//'))"
else
    grep -e '^FAIL' "$WORK/decklink-vbi-e2e.log" | head -5 || true
    fail "decklink vbi_frame end-to-end test (log: $WORK/decklink-vbi-e2e.log)"
fi
[[ "$FILTERS" == *" drawtext "* ]] && echo "ok  drawtext" || fail "no drawtext"
# every encoder vrecord records with (VrecordOptions: video / audio codecs,
# the MP4 access copy, the QCTools thumbnails)
ENCODERS="$("$OUT/bin/ffmpeg-ma" -hide_banner -encoders 2>&1)"
for enc in v210 rawvideo ffv1 libopenjpeg prores_ks libopenh264 libx264 ffvhuff mjpeg \
           pcm_s24le pcm_s16le flac aac libopus ; do
    [[ "$ENCODERS" =~ [[:space:]]${enc}[[:space:]] ]] && echo "ok  encoder $enc" || fail "no $enc encoder"
done
for hw in vaapi vdpau cuda ; do
    [[ "$HWACCELS" == *"$hw"* ]] && echo "ok  hwaccel $hw" || fail "no $hw hwaccel"
done
"$OUT/bin/gtkdialog" --version > /dev/null 2>&1 && echo "ok  gtkdialog" || fail "gtkdialog does not start"
"$OUT/bin/cowsay" ok > /dev/null 2>&1 && echo "ok  cowsay" || fail "cowsay does not run"
# whole outputs read first: grep -q exiting early would SIGPIPE the tool (pipefail)
DECKCONTROL="$("$OUT/bin/deckcontrol" 2>&1 || true)"
[[ "$DECKCONTROL" == *getcurrentstate* ]] && echo "ok  deckcontrol" || fail "deckcontrol does not start"
"$OUT/bin/dvrescue" --version > /dev/null 2>&1 && echo "ok  dvrescue" || fail "dvrescue does not start"
"$OUT/bin/mediainfo" --Version > /dev/null 2>&1 && echo "ok  mediainfo" || fail "mediainfo does not start"
"$OUT/bin/mediaconch" --version > /dev/null 2>&1 && echo "ok  mediaconch" || fail "mediaconch does not start"
"$OUT/bin/xmlstarlet" --version > /dev/null 2>&1 && echo "ok  xmlstarlet" || fail "xmlstarlet does not start"
# the jpeg terminal vrecord draws its QCTools graphs with
"$OUT/bin/gnuplot" -e 'set terminal jpeg' > /dev/null 2>&1 && echo "ok  gnuplot (jpeg)" || fail "gnuplot has no jpeg terminal"
MPVV="$("$OUT/bin/mpv" --version 2>&1 || true)"
[[ "$MPVV" == "mpv "* ]] && echo "ok  mpv" || fail "mpv does not start"
MPVVO="$("$OUT/bin/mpv" --vo=help 2>&1 || true)"
[[ "$MPVVO" == *gpu-next* ]] && echo "ok  mpv gpu-next" || fail "mpv has no gpu-next output"
for t in "${MKVTOOLS[@]}" ; do
    "$OUT/bin/$t" --version > /dev/null 2>&1 && echo "ok  $t" || fail "$t does not start"
done
# libajantv2: the static library, the CMake package vrecord-aja is built
# with, and the pinned release (vrecord-aja itself is checked by the Qt6
# self-test: it starts and its simulated card streams)
AJAVER="$(grep -h '^#define AJA_NTV2_SDK_VERSION_\(MAJOR\|MINOR\|POINT\)' "$OUT"/aja/include/libajantv2/ajantv2/includes/ntv2version.h 2> /dev/null | awk '{print $3}' | paste -sd.)"
if [[ -f "$OUT/aja/lib/libajantv2.a" && -f "$OUT/aja/lib/cmake/ajantv2/ajantv2Config.cmake" && "$AJAVER" == 18.0.0 ]] ; then
    echo "ok  libajantv2 $AJAVER"
else
    fail "libajantv2 18.0.0 is not in $OUT/aja (found '${AJAVER}')"
fi
{
    echo "vrecord Linux tools, $(uname -m), built $(date -u +%Y-%m-%dT%H:%M:%SZ) on $(. /etc/os-release && echo "$PRETTY_NAME") (glibc $(ldd --version | head -1 | awk '{print $NF}'))"
    echo "FFmpeg 9.0.1 + ffmpeg-ma-patch $(cat "$ROOT/Release/vendor/ffmpeg-ma/PATCH_COMMIT") + vrecord 0100-0104; DeckLink headers ${DLSDK_COMMIT}"
    echo "gtkdialog 0.8.5e; cowsay 3.8.4; timecodexml 0.2; deckcontrol 0.6; dvrescue 24.07"
    echo "MediaInfo 26.05; MediaConch 25.04; xmlstarlet 1.6.1; gnuplot 6.0.3; mpv 0.42.0 + libplacebo 7.387.0; MKVToolNix 103.0"
    echo "libajantv2 ${AJA_TAG} (aja/, for vrecord-aja)"
    "$OUT/bin/ffmpeg-ma" -hide_banner -buildconf 2>&1 | grep -- --enable
} > "$OUT/BUILDINFO"
du -sh "$OUT"
[[ "$FAILS" -eq 0 ]] || exit 1
# everything is installed and checked: the source and build trees (about
# 1.5 GB) are not read again. Kept: ffmpeg-install (the static libav* a later
# mpv rebuild links) and deps (the headers ffmpeg-ma was configured with).
# KEEP_WORK=1 keeps them all, to look into a build.
if [[ -z "${KEEP_WORK:-}" ]] ; then
    find "$WORK" -mindepth 1 -maxdepth 1 ! -name ffmpeg-install ! -name deps -exec rm -rf {} +
fi
exit 0
