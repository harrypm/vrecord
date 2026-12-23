#!/bin/bash
# Local Linux build of the Qt6 frontend, the same steps as CI's Linux job
# (.github/workflows/build-linux.yml), on this machine only:
#   0. the runtime tools from pinned sources, cached (Release/build-linux-deps.sh:
#      ffmpeg-ma, gtkdialog, deckcontrol, dvrescue, ...) - no Homebrew
#   1. configure + build qt6/ (VrecordQt6, vsignal) into qt6/build
#   2. run the GUI self-test (offscreen, no capture hardware needed)
#   3. package the self-contained AppImage and .deb (Release/build-qt6-linux.sh)
#   4. self-test both packages from a clean environment
#
# Usage: Release/build-linux-local.sh
# Options (environment):
#   QT_ROOT_DIR=<prefix>  a Qt install to build against and bundle (e.g.
#                         ~/Qt/6.8.3/gcc_64 from aqt, as CI uses); default:
#                         the system Qt 6 (qmake6 on PATH)
#   NO_PACKAGE=1          stop after the build and self-test
#   NO_APPIMAGE=1 / NO_DEB=1  skip one of the packages
#
# Needs: cmake, ninja, a C++ compiler, Qt 6 (>= 6.2) development files,
# patchelf, curl and the build packages listed in Release/build-linux-deps.sh
# (no tool comes from apt or Homebrew). VRECORD_BUILD (default ~/vrecord-build) holds
# the tool cache and downloads. The packages' glibc floor is this machine's:
# build on the oldest distribution you support.
set -euo pipefail
[ "$(uname -s)" = "Linux" ] || { echo "ERROR: this script builds the Linux packages and runs on Linux only" >&2; exit 1; }
cd "$(dirname "$0")/.."
REPO="$(pwd)"
BREW=/home/linuxbrew/.linuxbrew

# nothing of Homebrew: not for the build (its libraries need brew's glibc, and
# CMake searches <PATH entry>/../lib), not for the bundled tools
CLEAN_PATH="$(echo "$PATH" | tr ':' '\n' | grep -v linuxbrew | paste -sd: -)"

# --- 0. the runtime tools, built once from pinned sources and cached ---
DEPS="${VRECORD_BUILD:-$HOME/vrecord-build}/linux-deps"
PATH="$CLEAN_PATH" bash Release/build-linux-deps.sh "$DEPS"
TOOLS_PATH="$DEPS/bin:$CLEAN_PATH"

# --- Qt ---
if [ -n "${QT_ROOT_DIR:-}" ]; then
    QMAKE="$QT_ROOT_DIR/bin/qmake"
    PREFIX_ARGS=(-DCMAKE_PREFIX_PATH="$QT_ROOT_DIR")
else
    QMAKE="$(PATH="$CLEAN_PATH" command -v qmake6 || PATH="$CLEAN_PATH" command -v qmake || true)"
    PREFIX_ARGS=()
fi
[ -x "$QMAKE" ] || { echo "ERROR: no Qt 6 qmake found (install qt6-base-dev, or set QT_ROOT_DIR)" >&2; exit 1; }
echo "Qt: $("$QMAKE" -query QT_VERSION) ($QMAKE)"

# --- DeckLink SDK headers: the pinned copy build-linux-deps.sh unpacked ---
SDK="$DEPS/include/decklink"
# --- libajantv2 (AJA's SDK) for vrecord-aja: build-linux-deps.sh's aja/ ---
AJA_CMAKE="$DEPS/aja/lib/cmake/ajantv2"

# --- 1. build ---
PATH="$CLEAN_PATH" cmake -S qt6 -B qt6/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    "${PREFIX_ARGS[@]}" -DCMAKE_IGNORE_PREFIX_PATH="$BREW" -DDECKLINK_INCLUDE_DIR="$SDK" -Dajantv2_DIR="$AJA_CMAKE"
PATH="$CLEAN_PATH" cmake --build qt6/build
[ -x qt6/build/vrecord-aja ] || { echo "ERROR: vrecord-aja was not built (libajantv2 in $AJA_CMAKE?)" >&2; exit 1; }

# --- 2. self-test against this checkout ---
LOG="$HOME/.local/share/vrecord/vrecord-qt6/VrecordQt6-selftest.log"
selftest() {   # selftest <label> <command...>
    local label="$1"; shift
    if "$@" > /dev/null 2>&1; then
        echo "$label self-test: $(grep -c '^PASS' "$LOG") passed, $(grep -c '^SKIP' "$LOG") skipped"
    else
        echo "ERROR: $label self-test failed:" >&2; grep -E '^(SELF|FAIL)' "$LOG" >&2 || true; exit 1
    fi
}
selftest "build" env PATH="$TOOLS_PATH" QT_QPA_PLATFORM=offscreen VRECORD_SELFTEST_ALLOW_NO_HARDWARE=1 \
    VRECORD_PACKAGE_ROOT="$REPO" qt6/build/VrecordQt6 --self-test
[ -n "${NO_PACKAGE:-}" ] && { echo "Built: qt6/build (run: VRECORD_PACKAGE_ROOT=$REPO qt6/build/VrecordQt6)"; exit 0; }

# --- 3. package ---
PATH="$TOOLS_PATH" QT6_BUILD="$REPO/qt6/build" QMAKE="$QMAKE" Release/build-qt6-linux.sh

# --- 4. the packages, from a clean environment (nothing of brew or the build) ---
VERSION="$(head -n 1 qt6/VERSION | tr -d '[:space:]')"
CLEAN_ENV=(env -i HOME="$HOME" PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen VRECORD_SELFTEST_ALLOW_NO_HARDWARE=1)
APPIMAGE="Release/artifacts/vrecord-qt6_${VERSION}_linux_x86_64.AppImage"
DEB="Release/artifacts/vrecord-qt6_${VERSION}_linux_$(dpkg --print-architecture).deb"
if [ -z "${NO_APPIMAGE:-}" ]; then
    selftest "AppImage" "${CLEAN_ENV[@]}" APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" --self-test
fi
if [ -z "${NO_APPIMAGE:-}" ]; then
    # end to end through the command line (qt6/CLI.md): the packaged backend
    # records the test signal; every file is probed and decoded
    if "${CLEAN_ENV[@]}" APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" --cli --test-signal --clean --set ID=local-e2e \
        --set MP4_CHOICE=true --set FRAMEMD5_CHOICE=true record 3 \; passthrough 2 \; audio-check 2 \; parity > /dev/null 2>&1; then
        echo "AppImage end-to-end (command line): passed"
    else
        echo "ERROR: AppImage end-to-end (command line) failed - rerun: $APPIMAGE --cli --test-signal --verbose record 3" >&2
        exit 1
    fi
    # an AJA card: vrecord-aja's simulated one into the preview and the backend
    if "${CLEAN_ENV[@]}" APPIMAGE_EXTRACT_AND_RUN=1 VRECORD_AJA_SIMULATE=1 "$APPIMAGE" --cli --scratch --clean --set ID=local-aja \
        --set DEVICE_INPUT_CHOICE=4 --set AJA_DEVICE_CHOICE=sim --set MP4_CHOICE=true --set FRAMEMD5_CHOICE=true \
        aja-devices \; preview 3 \; record 3 \; passthrough 2 > /dev/null 2>&1; then
        echo "AppImage AJA (simulated card, command line): passed"
    else
        echo "ERROR: AppImage AJA (simulated card) failed - rerun: VRECORD_AJA_SIMULATE=1 $APPIMAGE --cli --scratch --verbose --set DEVICE_INPUT_CHOICE=4 --set AJA_DEVICE_CHOICE=sim record 3" >&2
        exit 1
    fi
fi
if [ -z "${NO_DEB:-}" ]; then
    # unpacked, not installed (no root needed): the same tree /opt/vrecord-qt6 gets
    UNPACK="$(mktemp -d)"
    trap 'rm -rf "$UNPACK"' EXIT
    dpkg-deb -x "$DEB" "$UNPACK"
    selftest ".deb" "${CLEAN_ENV[@]}" "$UNPACK/opt/vrecord-qt6/AppRun" VrecordQt6 --self-test
fi
echo
ls -la Release/artifacts/
