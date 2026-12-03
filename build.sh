#!/usr/bin/env bash
# Build script for the SegaSonic PSP port. CMake does the building (ports/psp/psp.cmake); this drives it.
#
#   ./build.sh            build EBOOT.PBP and assets/ in build/bin/
#   ./build.sh all        build, package SEGASONIC/, then run the build through PSPLink
#   ./build.sh release    build and package SEGASONIC/, no PSPLink
#   ./build.sh clean      remove build/, SEGASONIC/ and dist/
#
# Needs the PSPDEV toolchain, cmake, xxd, python3, a native C compiler and the ROM set in rom/ (or SONIC_ROM=/path).
# The release never contains game data: assets/ is made from your own ROM set.
set -Eeuo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
cd "$ROOT"
WHAT="${1:-psp}"
BUILD_DIR="$ROOT/build/psp"
BIN_DIR="$ROOT/build/bin"
RELEASE="$ROOT/SEGASONIC"
JOBS="${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}"

die() { echo "build.sh: $*" >&2; exit 1; }

find_pspdev() {
    if [ -z "${PSPDEV:-}" ]; then
        for d in "$HOME/pspdev" /usr/local/pspdev /opt/pspdev; do
            if [ -x "$d/bin/psp-gcc" ]; then PSPDEV="$d"; break; fi
        done
    fi
    [ -n "${PSPDEV:-}" ] && [ -d "$PSPDEV" ] || die "PSPDEV not found; set PSPDEV or install it under ~/pspdev, /usr/local/pspdev or /opt/pspdev"
    export PSPDEV PATH="$PSPDEV/bin:$PATH"
}

# Same configuration as tools/psplink/run.sh, so switching between the two never rebuilds everything.
build_psp() {
    find_pspdev
    local args=(-S "$ROOT" -B "$BUILD_DIR"
        -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake"
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_C_FLAGS_RELEASE=-O2 -G0 -g"
        -DSONIC_BIN_DIR="$BIN_DIR")
    [ -n "${SONIC_ROM:-}" ] && args+=(-DSONIC_ROM="$SONIC_ROM")
    cmake "${args[@]}"
    cmake --build "$BUILD_DIR" --target SegaSonic -j"$JOBS"
}

# Release folder: the install tree itself, without game data and without the PRX (that is for PSPLink only).
package_release() {
    local eboot=""
    for f in "$BIN_DIR/EBOOT.PBP" "$BUILD_DIR/EBOOT.PBP"; do
        [ -s "$f" ] && { eboot="$f"; break; }
    done
    [ -n "$eboot" ] || die "EBOOT.PBP was not produced"
    rm -rf "$RELEASE"
    mkdir -p "$RELEASE"
    cp -f "$eboot" "$RELEASE/"
    cp -f tools/release/README.md LICENSE THIRD_PARTY_NOTICES.md "$RELEASE/"
    echo "Release: $RELEASE (add your own assets/ from $BIN_DIR/assets)"
}

case "$WHAT" in
    psp)     build_psp ;;
    release) build_psp; package_release ;;
    all)     build_psp; package_release; "$ROOT/tools/psplink/run.sh" ;;
    clean)   rm -rf "$ROOT/build" "$RELEASE" "$ROOT/dist" ;;
    *)       echo "usage: $0 [psp|all|release|clean]" >&2; exit 2 ;;
esac
