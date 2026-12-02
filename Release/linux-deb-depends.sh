#!/bin/bash
# Prints the Depends: value for a .deb whose files are under <root>: the
# build machine's glibc as the floor, plus the packages of the system
# libraries its ELF files still load (what linux-bundle-tools.sh and
# linuxdeploy leave to the system: libGL, X11/xcb, fontconfig, ...),
# found with ldd and dpkg -S. The t64 packages of Ubuntu 24.04 / Debian 13
# Provide these (pre-t64) names, so a build on Ubuntu 22.04 installs there.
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
        /usr/bin/ldd "$F" 2> /dev/null | awk '/=> \// { print $3 }' || true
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
GLIBC="$(getconf GNU_LIBC_VERSION | awk '{ print $2 }')"
echo "libc6 (>= ${GLIBC}), libgcc-s1, libstdc++6, bash (>= 4)${DEPS:+, $DEPS}"
