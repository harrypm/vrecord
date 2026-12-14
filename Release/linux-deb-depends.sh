#!/bin/bash
# Prints the Depends: value for a .deb whose files are under <root>: the
# build machine's glibc as the floor, plus the packages of the system
# libraries its ELF files still load (what linux-bundle-tools.sh and
# linuxdeploy leave to the system: libGL, X11/xcb, fontconfig, ...),
# found with ldd and dpkg -S. The t64 packages of Ubuntu 24.04 / Debian 13
# Provide these (pre-t64) names, so a build on Ubuntu 22.04 installs there.
#
# A bundled library is looked at with its own folder on the search path: it
# is loaded alongside its neighbours (by an executable whose RPATH names that
# folder), so a neighbour is never a system dependency. Every package found
# must be one an apt archive offers: a package that is only installed on the
# build machine (vrecord-qt6 1.2.0 asked for libssl1.1, which no current
# Ubuntu / Debian / Mint has) stops the build.
#
# usage: linux-deb-depends.sh <root>
set -euo pipefail
ROOT="$(cd "${1:?usage: $0 <root>}" && pwd)"

DEPS="$(
    find "$ROOT" -type f \( -perm -u+x -o -name '*.so*' \) -print0 |
    while IFS= read -r -d '' F; do
        [ "$(head -c 4 "$F" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
        # brew's tools run on the glibc bundled with them (see
        # linux-bundle-tools.sh): the system's ldd cannot list them
        case "$F" in */lib/vrecord/brew/*) continue ;; esac
        LD_LIBRARY_PATH="$(dirname "$F")" /usr/bin/ldd "$F" 2> /dev/null |
            awk '/=> \// { print $3 }' || true
    done | { grep -v "^$ROOT/" || true; } | sort -u |
    while read -r LIB; do
        dpkg -S "$LIB" 2> /dev/null || dpkg -S "$(readlink -f "$LIB")" 2> /dev/null ||
            dpkg -S "/usr$LIB" 2> /dev/null || echo "note: no package owns $LIB" >&2
    done | cut -d: -f1 | sort -u |
    { grep -v -x -E 'libc6|libgcc-s1|libstdc\+\+6' || true; } |
    # the JACK library is whichever the user's audio server provides
    sed 's/^libjack-jackd2-0$/libjack-jackd2-0 | libjack0/' |
    paste -sd, - | sed 's/,/, /g'
)"
# every package must come from an apt archive, not only the local dpkg
# status: madison lists archive versions only (nothing for a package that is
# merely installed). /usr/bin and no awk: CI puts brew's tools first on PATH.
BAD=""
for P in $(sed 's/ | [^,]*//g; s/,/ /g' <<< "$DEPS"); do
    [ -n "$(/usr/bin/apt-cache madison "$P" 2> /dev/null)" ] || BAD="$BAD $P"
done
if [ -n "$BAD" ]; then
    echo "ERROR: no apt archive offers:$BAD (installed on this machine only?)" >&2
    echo "       the bundled files that load them: run ldd on $ROOT" >&2
    set -- $BAD
    /usr/bin/apt-cache policy "$1" >&2 || true
    exit 1
fi
GLIBC="$(getconf GNU_LIBC_VERSION | awk '{ print $2 }')"
echo "libc6 (>= ${GLIBC}), libgcc-s1, libstdc++6, bash (>= 4)${DEPS:+, $DEPS}"
