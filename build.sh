#!/usr/bin/env bash
# Build script for the SegaSonic PSP port. CMake does the building (ports/psp/psp.cmake); this drives it.
#
#   bash build.sh            build one target: SegaSonic, the debug build (logging on) and its PSPLink PRX
#   bash build.sh all        build every target (debug and release), package the release, then run PSPLink
#   bash build.sh release    build the release target only (logging off), package it, no PSPLink
#   bash build.sh clean      remove build/ and both folders
#
# One CMake configuration and one build/psp tree serve every target: the libraries are compiled once, and
# only the two frontend files that log (ports/sdl2/main.c, ports/psp/audio.c) are compiled again for the release,
# with S32_LOGGING=0. What differs after that is the link: a PRX for PSPLink, a plain stripped ELF for the release.
#
# The release folder sits at the repo root: PROJECT_YYYYMMDD, never more than 31 characters, flat, with its own
# README, LICENSE and THIRD_PARTY_NOTICES.md. The PRX is for PSPLink only and is never in it.
# The PSPLink folder, PROJECT_PSPLINK_YYYYMMDD at the repo root, is host0:/ (PRX, ELF, assets/); "all" fills it and runs it.
# Needs the PSPDEV toolchain, cmake, xxd, python3, a native C compiler and the ROM set in rom/ (or SONIC_ROM=/path).
# assets/ is made from your own ROM set on your own computer and copied into both folders.
set -Eeuo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
cd "$ROOT"
WHAT="${1:-psp}"
PROJECT="SEGASONIC"
# (single platform here; a multiplatform project would use ${PROJECT}_PSP)
STAMP="$(date +%Y%m%d)"
NAME_MAX=31
BUILD_DIR="$ROOT/build/psp"
BIN_DIR="$ROOT/build/bin"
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
    cmake --build "$BUILD_DIR" --target "$@" -j"$JOBS"
}

# PROJECT_YYYYMMDD, and PROJECT_PSPLINK_YYYYMMDD for the PSPLink folder ("PSPLINK" stays on a single-platform
# project: it tells the two folders apart). The project part is cut so that neither goes over NAME_MAX characters.
folder_name() {
    local suffix="$1_$STAMP"
    [ -n "$1" ] && suffix="_$suffix" || suffix="_$STAMP"
    echo "${PROJECT:0:$((NAME_MAX - ${#suffix}))}$suffix"
}
release_name() { folder_name ""; }
psplink_name() { folder_name "PSPLINK"; }

# The game's assets/ (made from the ROM set by the build) go beside the EBOOT / PRX in both folders.
copy_assets() {
    [ -d "$BIN_DIR/assets" ] || die "assets/ was not produced: $BIN_DIR/assets (check the ROM set in rom/ or SONIC_ROM)"
    rm -rf "$1/assets"
    mkdir -p "$1/assets"
    cp -a "$BIN_DIR/assets/." "$1/assets/"
}

# Release folder: flat, with the assets/ the game needs and without the PRX (that is for PSPLink only).
package_release() {
    local eboot="$BIN_DIR/release/EBOOT.PBP" name release
    [ -s "$eboot" ] || die "release EBOOT.PBP was not produced"
    name="$(release_name)"
    release="$ROOT/$name"
    rm -rf "$release"
    mkdir -p "$release"
    cp -f "$eboot" "$release/"
    cp -f tools/release/README.md LICENSE THIRD_PARTY_NOTICES.md "$release/"
    copy_assets "$release"
    echo "Release: $release"
}

case "$WHAT" in
    psp)     build_psp SegaSonic ;;
    release) build_psp SegaSonicRelease; package_release ;;
    all)     build_psp SegaSonic SegaSonicRelease; package_release
             PSPLINK_HOST_DIR="$ROOT/$(psplink_name)" "$ROOT/tools/psplink/run.sh" ;;
    clean)   rm -rf "$ROOT/build" "$ROOT/dist" "$ROOT/${PROJECT}"_[0-9]* "$ROOT/${PROJECT}"_PSPLINK_[0-9]* ;;
    *)       echo "usage: bash $0 [all|release|clean]" >&2; exit 2 ;;
esac
