#!/bin/bash
# Builds a vrecord .deb package.
# Packages the vrecord scripts + Resources + brew-installed runtime
# dependencies (ffmpeg-ma, gtkdialog, mediaconch, etc.) into a .deb
# that installs to /usr/local/{bin,lib/vrecord,share/vrecord}.

set -ex
cd "$(dirname "$0")"
RELEASE_DIR="$(pwd)"
ARTIFACTS="$RELEASE_DIR/artifacts"
rm -rf "$ARTIFACTS"
mkdir -p "$ARTIFACTS"

VERSION="$(sed -nE 's/^VERSION="([0-9.-]+)"/\1/p' ../vrecord)"
BREW_PREFIX="$(brew --prefix)"
PKGROOT="$RELEASE_DIR/deb-pkg"
rm -rf "$PKGROOT"

PREFIX="$PKGROOT/usr/local"
mkdir -p "$PREFIX/bin" "$PREFIX/lib/vrecord/bin" "$PREFIX/lib/vrecord/lib" \
         "$PREFIX/share/vrecord/Resources" "$PREFIX/share/applications" \
         "$PREFIX/share/icons/hicolor/scalable/apps" \
         "$PKGROOT/DEBIAN"

# --- vrecord scripts and resources ---
cp ../vrecord "$PREFIX/bin/"
cp ../vtest "$PREFIX/bin/" 2>/dev/null || true
cp ../vplay "$PREFIX/bin/" 2>/dev/null || true
cp -r ../Resources/* "$PREFIX/share/vrecord/Resources/"
mkdir -p "$PREFIX/share/man/man1"
cp ../vrecord.1 "$PREFIX/share/man/man1/"
cp ../vtest.1 "$PREFIX/share/man/man1/"

# --- runtime tools + their libraries, relocated so they run without brew
#     (system loader, $ORIGIN search paths; see linux-bundle-tools.sh) ---
bash "$RELEASE_DIR/linux-bundle-tools.sh" "$PREFIX"

# --- desktop entry ---
cp ../Resources/vrecord-icon.svg "$PREFIX/share/icons/hicolor/scalable/apps/vrecord.svg"
cat > "$PREFIX/share/applications/vrecord.desktop" << 'DESKTOP'
[Desktop Entry]
Type=Application
Name=vrecord
GenericName=Video Capture
Comment=Capture video signals to digital files
Exec=vrecord
Icon=vrecord
Terminal=true
Categories=AudioVideo;Video;Recorder;
StartupWMClass=Gtkdialog
DESKTOP

# --- postinst: the tools on PATH via profile.d ---
# (no LD_LIBRARY_PATH: the bundled tools find their libraries through their
# own RPATH, and a global LD_LIBRARY_PATH fed the bundled libraries to every
# other program of the session; the file is rewritten so an upgrade drops
# the old line)
cat > "$PKGROOT/DEBIAN/postinst" << 'POSTINST'
#!/bin/bash
cat > /etc/profile.d/vrecord.sh << 'PROFILE'
export PATH="/usr/local/lib/vrecord/bin:$PATH"
PROFILE
echo "vrecord installed. Relogin or run: source /etc/profile.d/vrecord.sh"
POSTINST
chmod 755 "$PKGROOT/DEBIAN/postinst"

# --- control file (note: no comments allowed inside, dpkg rejects them) ---
ARCH="$(dpkg --print-architecture)"
INSTALLED_SIZE="$(du -sk "$PKGROOT" | awk '{print $1}')"
DEPENDS="$(bash "$RELEASE_DIR/linux-deb-depends.sh" "$PKGROOT")"
# epoch 1: semantic versions (1.0.0) follow the date versions (2026-11-25),
# which dpkg would otherwise rank higher (an upgrade would look like a
# downgrade); a date version keeps no epoch
DEB_VERSION="${VERSION}"
[[ "${VERSION%%[.-]*}" -lt 1000 ]] && DEB_VERSION="1:${VERSION}"
cat > "$PKGROOT/DEBIAN/control" << EOF
Package: vrecord
Version: ${DEB_VERSION}
Section: video
Priority: optional
Architecture: ${ARCH}
Depends: ${DEPENDS}
Maintainer: harrypm <harry@harrymunday.com>
Installed-Size: ${INSTALLED_SIZE}
Description: Open-source video capture tool for archivists
 Vrecord captures analog and digital video signals through Blackmagic
 Design capture cards (DeckLink) via FFmpeg, producing FFV1/Matroska
 preservation files with QCTools reports, frame MD5s, and MediaConch
 validation. Also supports DV capture via DVRescue.
 .
 Includes bundled ffmpeg-ma (MediaArea FFmpeg with DeckLink support)
 and gtkdialog for the settings GUI.
Homepage: https://github.com/amiaopensource/vrecord
EOF

# --- build ---
chmod 755 "$PREFIX/bin/"*
dpkg-deb --build "$PKGROOT" "$ARTIFACTS/vrecord-gtk_${VERSION}_linux_${ARCH}.deb"
rm -rf "$PKGROOT"
echo "Built: $ARTIFACTS/vrecord-gtk_${VERSION}_linux_${ARCH}.deb"

# --- the Qt6 frontend: Release/build-qt6-linux.sh (its own self-contained
#     .deb and .AppImage, no longer a package on top of this one) ---
