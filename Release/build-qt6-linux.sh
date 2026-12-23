#!/bin/bash
# Builds the self-contained Linux packages of the Qt6 frontend:
#   artifacts/vrecord-qt6_<ver>_linux_x86_64.AppImage   portable, runs anywhere
#   artifacts/vrecord-qt6_<ver>_linux_amd64.deb         installs to /opt/vrecord-qt6
# Both carry the same tree: VrecordQt6 + vsignal + vrecord-aja (AJA capture),
# the vrecord bash backend
# and Resources, the runtime tools (ffmpeg-ma, gtkdialog, mediaconch, ...)
# with their libraries, and Qt itself with its plugins. Nothing comes from
# Homebrew, the distribution's Qt or the GTK vrecord package at run time:
# the floor is the build machine's glibc (build on the oldest supported
# distribution: Ubuntu 22.04 -> glibc 2.35 -> Ubuntu 22.04+, Mint 21+,
# Debian 12+).
#
# Needs: QT6_BUILD = the CMake build folder of qt6/ (VrecordQt6, vsignal,
#                    vrecord-aja),
#        QMAKE     = the qmake of the Qt it was built with (default: qmake6 /
#                    qmake on PATH), patchelf, curl, and ALL the runtime tools
#                    first on PATH: Release/build-linux-deps.sh's bin/ (a missing
#                    tool fails the build: the packages are complete).
# Options: NO_APPIMAGE=1 / NO_DEB=1 to skip one of them.
set -euo pipefail
cd "$(dirname "$0")"
RELEASE_DIR="$(pwd)"
REPO_DIR="$(cd .. && pwd)"
ARTIFACTS="$RELEASE_DIR/artifacts"
mkdir -p "$ARTIFACTS"

QT6_BUILD="${QT6_BUILD:?set QT6_BUILD to the CMake build folder of qt6/}"
[ -x "$QT6_BUILD/VrecordQt6" ] || { echo "ERROR: $QT6_BUILD has no VrecordQt6 - build qt6/ first" >&2; exit 1; }
QMAKE="${QMAKE:-$(command -v qmake6 || command -v qmake || true)}"
[ -x "$QMAKE" ] || { echo "ERROR: no qmake for Qt6 (set QMAKE)" >&2; exit 1; }
export QMAKE

VERSION="$(head -n 1 "$REPO_DIR/qt6/VERSION" | tr -d '[:space:]')"
ARCH="$(uname -m)"                       # x86_64 (AppImage naming)
DEB_ARCH="$(dpkg --print-architecture)"  # amd64  (Debian naming)
TOOLS="$RELEASE_DIR/.linuxdeploy-tools"
APPDIR="$RELEASE_DIR/AppDir-qt6"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/share/vrecord/Resources" "$APPDIR/usr/share/man/man1" \
         "$APPDIR/usr/share/applications" "$APPDIR/usr/share/icons/hicolor/256x256/apps" "$TOOLS"

# --- packaging tools (pinned) ---
fetch() {   # fetch <url> <dest>
    [ -x "$2" ] || { curl -fL --retry 3 -o "$2" "$1"; chmod +x "$2"; }
}
fetch "https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-${ARCH}.AppImage" "$TOOLS/linuxdeploy"
fetch "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-${ARCH}.AppImage" "$TOOLS/linuxdeploy-plugin-qt"
fetch "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-${ARCH}.AppImage" "$TOOLS/appimagetool"
export PATH="$TOOLS:$PATH"
# CI runners (and containers) have no FUSE: unpack the tools instead of mounting
export APPIMAGE_EXTRACT_AND_RUN=1

# --- the frontend ---
cp "$QT6_BUILD/VrecordQt6" "$APPDIR/usr/bin/"
[ -x "$QT6_BUILD/vsignal" ] && cp "$QT6_BUILD/vsignal" "$APPDIR/usr/bin/"
# the AJA capture helper (libajantv2 linked in): the packages are complete
[ -x "$QT6_BUILD/vrecord-aja" ] || { echo "ERROR: $QT6_BUILD has no vrecord-aja - configure qt6/ with -Dajantv2_DIR (build-linux-deps.sh's aja/)" >&2; exit 1; }
cp "$QT6_BUILD/vrecord-aja" "$APPDIR/usr/bin/"

# --- icon + desktop entry ---
# a 256 px PNG when rsvg-convert is there (librsvg2-bin), else the SVG itself
if command -v rsvg-convert > /dev/null; then
    ICON_SUBDIR=256x256
    ICON="$APPDIR/usr/share/icons/hicolor/256x256/apps/vrecord-qt6.png"
    rsvg-convert -w 256 -h 256 -o "$ICON" "$REPO_DIR/Resources/vrecord-icon.svg"
else
    ICON_SUBDIR=scalable
    ICON="$APPDIR/usr/share/icons/hicolor/scalable/apps/vrecord-qt6.svg"
    mkdir -p "$(dirname "$ICON")"
    cp "$REPO_DIR/Resources/vrecord-icon.svg" "$ICON"
fi
DESKTOP="$APPDIR/usr/share/applications/vrecord-qt6.desktop"
cat > "$DESKTOP" << 'EOF'
[Desktop Entry]
Type=Application
Name=Vrecord
GenericName=Video Capture
Comment=Capture video signals to digital files - Qt6 frontend
Exec=VrecordQt6
Icon=vrecord-qt6
Terminal=false
Categories=AudioVideo;Video;Recorder;
StartupWMClass=VrecordQt6
EOF

# --- Qt: libraries, plugins (platforms, imageformats, tls, ...) and qt.conf ---
DEPLOY_ARGS=(--appdir "$APPDIR" -e "$APPDIR/usr/bin/VrecordQt6" -d "$DESKTOP" -i "$ICON" --plugin qt)
[ -x "$APPDIR/usr/bin/vsignal" ] && DEPLOY_ARGS+=(-e "$APPDIR/usr/bin/vsignal")
DEPLOY_ARGS+=(-e "$APPDIR/usr/bin/vrecord-aja")
# beside xcb: Wayland sessions, when this Qt has the plugin (else Qt uses
# xcb / XWayland), and offscreen (headless runs: --self-test, --screenshots)
QT_PLUGINS_DIR="$("$QMAKE" -query QT_INSTALL_PLUGINS)"
EXTRA=libqoffscreen.so
if [ -f "$QT_PLUGINS_DIR/platforms/libqwayland-generic.so" ]; then
    EXTRA="$EXTRA;libqwayland-generic.so"
fi
export EXTRA_PLATFORM_PLUGINS="$EXTRA"
linuxdeploy "${DEPLOY_ARGS[@]}"

# --- the backend: placed AFTER linuxdeploy, which would otherwise rewrite the
#     tools' search paths and pull the system libraries they use ---
for S in vrecord vtest vplay; do
    [ -f "$REPO_DIR/$S" ] && install -m755 "$REPO_DIR/$S" "$APPDIR/usr/bin/$S"
done
cp -r "$REPO_DIR/Resources/." "$APPDIR/usr/share/vrecord/Resources/"
cp "$REPO_DIR/vrecord.1" "$REPO_DIR/vtest.1" "$APPDIR/usr/share/man/man1/" 2> /dev/null || true
# the vendored tools only (Release/build-linux-deps.sh), every one of them
VENDORED_TOOLS="${VENDORED_TOOLS:-${VRECORD_BUILD:-$HOME/vrecord-build}/linux-deps/bin}"
[ -x "$VENDORED_TOOLS/ffmpeg-ma" ] || { echo "ERROR: no vendored tools in $VENDORED_TOOLS: run Release/build-linux-deps.sh" >&2; exit 1; }
PATH="$VENDORED_TOOLS:$PATH" REQUIRE_ALL_TOOLS=1 VENDORED_TOOLS="$VENDORED_TOOLS" \
    bash "$RELEASE_DIR/linux-bundle-tools.sh" "$APPDIR/usr"

# --- AppRun: the entry point of the AppImage, and of /opt/vrecord-qt6 ---
rm -f "$APPDIR/AppRun"
cat > "$APPDIR/AppRun" << 'EOF'
#!/bin/bash
# Vrecord (Qt6) launcher.
#   AppRun [args]              the Qt6 window
#   AppRun vrecord|vsignal|vtest|vplay [args]
#                              one of the bundled commands
# (also picked by the name of a symlink to the AppImage)
HERE="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
export PATH="$HERE/usr/lib/vrecord/bin:$HERE/usr/bin:$PATH"
export VRECORD_RESOURCES="$HERE/usr/share/vrecord/Resources"
[ -d "$HERE/usr/lib/vrecord/share/cows" ] && export COWPATH="$HERE/usr/lib/vrecord/share/cows"
# the bundled (brew-built) fontconfig looks for its config under brew's
# prefix: point it at the system's
if [ -z "${FONTCONFIG_FILE:-}" ] && [ -f /etc/fonts/fonts.conf ]; then
    export FONTCONFIG_FILE=/etc/fonts/fonts.conf
fi
for HOOK in "$HERE"/apprun-hooks/*.sh; do
    [ -f "$HOOK" ] && . "$HOOK"
done
CMD=VrecordQt6
case "$(basename "${ARGV0:-$0}")" in
    vrecord|vsignal|vtest|vplay) CMD="$(basename "${ARGV0:-$0}")" ;;
esac
case "${1:-}" in
    vrecord|vsignal|vtest|vplay|VrecordQt6) CMD="$1"; shift ;;
esac
exec "$HERE/usr/bin/$CMD" "$@"
EOF
chmod 755 "$APPDIR/AppRun"

# --- the .AppImage ---
if [ -z "${NO_APPIMAGE:-}" ]; then
    OUT="$ARTIFACTS/vrecord-qt6_${VERSION}_linux_${ARCH}.AppImage"
    rm -f "$OUT"
    ARCH="$ARCH" appimagetool --no-appstream "$APPDIR" "$OUT"
    echo "Built: $OUT"
fi

# --- the .deb: the same tree in /opt/vrecord-qt6 ---
if [ -z "${NO_DEB:-}" ]; then
    PKG="$RELEASE_DIR/deb-qt6-pkg"
    rm -rf "$PKG"
    mkdir -p "$PKG/DEBIAN" "$PKG/opt" "$PKG/usr/bin" "$PKG/usr/share/applications" \
             "$PKG/usr/share/icons/hicolor/$ICON_SUBDIR/apps"
    cp -a "$APPDIR" "$PKG/opt/vrecord-qt6"
    rm -f "$PKG/opt/vrecord-qt6/.DirIcon" "$PKG/opt/vrecord-qt6"/*.desktop "$PKG/opt/vrecord-qt6"/*.png "$PKG/opt/vrecord-qt6"/*.svg
    for C in VrecordQt6 vsignal; do
        printf '#!/bin/sh\nexec /opt/vrecord-qt6/AppRun %s "$@"\n' "$C" > "$PKG/usr/bin/$C"
        chmod 755 "$PKG/usr/bin/$C"
    done
    cp "$DESKTOP" "$PKG/usr/share/applications/"
    cp "$ICON" "$PKG/usr/share/icons/hicolor/$ICON_SUBDIR/apps/"

    DEPENDS="$(bash "$RELEASE_DIR/linux-deb-depends.sh" "$PKG/opt/vrecord-qt6")"
    echo "Depends: $DEPENDS"

    cat > "$PKG/DEBIAN/control" << EOF
Package: vrecord-qt6
Version: ${VERSION}
Section: video
Priority: optional
Architecture: ${DEB_ARCH}
Depends: ${DEPENDS}
Maintainer: harrypm <harry@harrymunday.com>
Installed-Size: $(du -sk "$PKG" | awk '{print $1}')
Description: Qt6 frontend for vrecord (self-contained)
 The VrecordQt6 window: live input preview, output device feed with file
 playout and test signals, level meters and RS-422 deck control.
 .
 Self-contained in /opt/vrecord-qt6: the vrecord backend, ffmpeg-ma
 (with DeckLink support), vrecord-aja (for AJA cards), gtkdialog,
 mediaconch, dvrescue and the other tools, and Qt. Capturing from a
 DeckLink card needs Blackmagic Desktop Video (the driver); capturing
 from an AJA card needs AJA's ajantv2 driver.
Homepage: https://github.com/harrypm/vrecord
EOF
    OUT="$ARTIFACTS/vrecord-qt6_${VERSION}_linux_${DEB_ARCH}.deb"
    dpkg-deb --root-owner-group --build "$PKG" "$OUT"
    rm -rf "$PKG"
    echo "Built: $OUT"
fi
