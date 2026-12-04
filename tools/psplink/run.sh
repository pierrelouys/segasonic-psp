#!/usr/bin/env bash
# Build SegaSonic as a PSPLINK-loadable PRX, stage it and its assets/ on host0:/,
# and launch it through PSPLINK.
#
#   tools/psplink/run.sh               build, stage, launch, follow the game's output
#   tools/psplink/run.sh --shell       build, stage, launch, then open an interactive pspsh
#   tools/psplink/run.sh --build-only  build and stage only
#   PSPDEV=/path/to/pspdev JOBS=4 PSPLINK_PORT=10000 USBHOSTFS_SUDO=auto SONIC_ROM=/path/to/rom
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"
MODE="${1:---push}"
PORT="${PSPLINK_PORT:-10000}"
JOBS="${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}"
# PROJECT_PSPLINK_YYYYMMDD at the repo root (build.sh passes the same name), 31 characters at most
_suffix="_PSPLINK_$(date +%Y%m%d)"
HOST_DIR="${PSPLINK_HOST_DIR:-$ROOT/${_PSPLINK_PROJECT:-SEGASONIC}${_suffix}}"
BUILD_DIR="${PSPLINK_BUILD_DIR:-$ROOT/build/psp}"
BIN_DIR="$ROOT/build/bin"          # SONIC_BIN_DIR: the ELF, the PRX and assets/ land here
APP_NAME="SegaSonic"
APP_PRX="$APP_NAME.prx"
APP_ELF="$APP_NAME.elf"
APP_LOG="$HOST_DIR/segasonic.log"  # written beside the module, i.e. on host0:/

say()  { printf '\033[1;34m[psplink]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[warn]\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

# WSL2 USB/IP helper. Keep attach-psp-wsl.ps1 alongside this script.
# shellcheck source=tools/psplink/wsl-usb.sh
source "$SCRIPT_DIR/wsl-usb.sh"

case "$MODE" in
  --run|--push|--shell|--build-only) ;;
  *) die "Usage: $0 [--run|--push|--shell|--build-only]" ;;
esac
[[ "$PORT" =~ ^[0-9]{1,5}$ ]] && (( PORT >= 1 && PORT <= 65535 )) || die "Invalid PSPLINK_PORT: $PORT"
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || die "Invalid JOBS: $JOBS"

# Resolve PSPDEV without requiring a shell profile edit.
if [[ -z "${PSPDEV:-}" ]]; then
  for candidate in "${HOME:-}/pspdev" "/home/${USER:-}/pspdev" "/usr/local/pspdev" "/opt/pspdev"; do
    if [[ -n "$candidate" && -x "$candidate/bin/psp-gcc" ]]; then
      PSPDEV="$candidate"
      break
    fi
  done
fi
if [[ -z "${PSPDEV:-}" ]]; then
  PSP_TOOL="$(command -v psp-gcc || command -v psp-config || true)"
  if [[ -n "$PSP_TOOL" ]]; then
    PSPDEV="$(cd -- "$(dirname -- "$PSP_TOOL")/.." && pwd -P)"
  fi
fi
if [[ -n "${PSPDEV:-}" && -d "$PSPDEV" ]]; then
  PSPDEV="$(cd -- "$PSPDEV" && pwd -P)"
  export PSPDEV
  export PATH="$PSPDEV/bin:$PATH"
else
  die "Could not find PSPDEV. Set PSPDEV or install it under ~/pspdev, /usr/local/pspdev, or /opt/pspdev."
fi

for tool in cmake make psp-gcc psp-config psp-prxgen psp-fixup-imports; do
  command -v "$tool" >/dev/null 2>&1 || die "$tool not found. Check PSPDEV=$PSPDEV and PATH."
done

say "Building $APP_NAME with the PSPSDK PRX linker settings (-j$JOBS)"
# psp.cmake calls create_pbp_file(... BUILD_PRX), so the SegaSonic target is linked as a PRX and
# psp-fixup-imports / psp-prxgen run as post-build steps: build/bin/SegaSonic (unstripped ELF),
# build/bin/SegaSonic.prx, EBOOT.PBP, and the four-file assets/ folder from your ROM set.
# -g only adds symbols to the ELF (for psp-addr2line / PSPLink); code generation is unchanged.
CMAKE_ARGS=(
  -S "$ROOT" -B "$BUILD_DIR"
  -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake"
  -DCMAKE_BUILD_TYPE=Release
  "-DCMAKE_C_FLAGS_RELEASE=-O2 -G0 -g"
  -DSONIC_BIN_DIR="$BIN_DIR"
)
[[ -n "${SONIC_ROM:-}" ]] && CMAKE_ARGS+=(-DSONIC_ROM="$SONIC_ROM")
cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD_DIR" --target "$APP_NAME" -j"$JOBS"

BUILT_ELF="$BIN_DIR/$APP_NAME"
BUILT_PRX="$BIN_DIR/$APP_PRX"
ASSETS_SRC="$BIN_DIR/assets"
[[ -s "$BUILT_ELF" ]] || die "ELF was not produced: $BUILT_ELF"
if [[ ! -s "$BUILT_PRX" ]]; then
  psp-prxgen "$BUILT_ELF" "$BUILT_PRX"
fi
[[ -s "$BUILT_PRX" ]] || die "PSPLINK PRX was not produced: $BUILT_PRX"
[[ -d "$ASSETS_SRC" ]] || die "assets/ was not produced: $ASSETS_SRC (check the ROM set in rom/ or SONIC_ROM)"

# host0:/ is the usbhostfs working directory. The game finds assets/ in the folder of its own
# argv[0], which under PSPLINK is host0:/, so assets/ goes directly beside the PRX.
mkdir -p "$HOST_DIR/assets"
cp -au "$ASSETS_SRC/." "$HOST_DIR/assets/"
cp "$BUILT_PRX" "$HOST_DIR/$APP_PRX"
cp "$BUILT_ELF" "$HOST_DIR/$APP_ELF" # unstripped ELF for PSPLink/GDB symbols

say "Staged host0:/ files in $HOST_DIR"
ls -lh "$HOST_DIR/$APP_PRX" "$HOST_DIR/$APP_ELF"
if [[ "$MODE" == "--build-only" ]]; then
  say "Build-only requested; staged output is $HOST_DIR"
  exit 0
fi

USBHOSTFS="$(command -v usbhostfs_pc || true)"
PSPSH="$(command -v pspsh || true)"
[[ -n "$USBHOSTFS" ]] || die "usbhostfs_pc not found in PSPDEV/bin or PATH."
[[ -n "$PSPSH" ]] || die "pspsh not found in PSPDEV/bin or PATH."
command -v timeout >/dev/null 2>&1 || die "timeout command not found."
command -v tail >/dev/null 2>&1 || die "tail command not found."

if is_wsl; then ensure_wsl_psp_attached; fi

# Resolve the PSP's USBFS node so sudo is requested only when the current
# user cannot open that exact device. This also works for usbipd's WSL device.
psp_usb_device_node() {
  local sysfs_root="${PSP_USB_SYSFS_ROOT:-/sys/bus/usb/devices}"
  local device_root="${PSP_USB_DEVICE_ROOT:-/dev/bus/usb}"
  local dev vendor product busnum devnum node
  [[ -d "$sysfs_root" ]] || return 1
  for dev in "$sysfs_root"/*; do
    [[ -r "$dev/idVendor" && -r "$dev/idProduct" ]] || continue
    vendor="$(tr '[:upper:]' '[:lower:]' < "$dev/idVendor" | tr -d '[:space:]')"
    product="$(tr '[:upper:]' '[:lower:]' < "$dev/idProduct" | tr -d '[:space:]')"
    [[ "$vendor:$product" == "054c:01c9" ]] || continue
    busnum="$(cat "$dev/busnum" 2>/dev/null || true)"
    devnum="$(cat "$dev/devnum" 2>/dev/null || true)"
    [[ "$busnum" =~ ^[0-9]+$ && "$devnum" =~ ^[0-9]+$ ]] || continue
    node="$(printf '%s/%03d/%03d' "$device_root" "$((10#$busnum))" "$((10#$devnum))")"
    [[ -e "$node" ]] && { printf '%s\n' "$node"; return 0; }
  done
  return 1
}

choose_usbhostfs_privilege() {
  local node=""
  USBHOSTFS_SUDO_ARGS=()

  if [[ "${EUID:-$(id -u)}" -eq 0 ]]; then
    say "Already running as root; usbhostfs_pc does not need sudo."
    return 0
  fi

  case "${USBHOSTFS_SUDO:-auto}" in
    auto)
      node="$(psp_usb_device_node || true)"
      [[ -n "$node" ]] || die "PSP USB device 054c:01c9 is not visible in Linux USBFS; cannot start usbhostfs_pc."
      if [[ -r "$node" && -w "$node" ]]; then
        say "PSP USB node $node is accessible; no sudo needed."
        return 0
      fi
      say "PSP USB node $node is not accessible to this user; requesting sudo for usbhostfs_pc."
      ;;
    1|yes|true)
      say "USBHOSTFS_SUDO forces sudo for usbhostfs_pc."
      ;;
    0|no|false)
      say "USBHOSTFS_SUDO disables sudo; using current USB permissions."
      return 0
      ;;
    *)
      die "USBHOSTFS_SUDO must be auto, 0, or 1."
      ;;
  esac

  command -v sudo >/dev/null 2>&1 || die "sudo is required for USB access. Install the udev rule with $SCRIPT_DIR/install-udev-rule.sh or run as root."
  sudo -v
  USBHOSTFS_SUDO_ARGS=(sudo)
}

psp_usb_device_node >/dev/null || die "PSP Type-B USB interface 054c:01c9 is not visible to Linux. On WSL, check usbipd attach; otherwise reconnect the PSP in PSPLINK USB mode."
choose_usbhostfs_privilege

HOSTFS_LOG="$HOST_DIR/usbhostfs.log"
touch "$APP_LOG"
: > "$APP_LOG"

say "Starting usbhostfs_pc on port $PORT (host0:/ = $HOST_DIR)"
( cd "$HOST_DIR" && exec "${USBHOSTFS_SUDO_ARGS[@]}" "$USBHOSTFS" -v -b "$PORT" ) >"$HOSTFS_LOG" 2>&1 &
HOSTFS_PID=$!
LOG_TAIL_PID=""
cleanup() {
  if [[ -n "$LOG_TAIL_PID" ]]; then
    kill "$LOG_TAIL_PID" 2>/dev/null || true
    wait "$LOG_TAIL_PID" 2>/dev/null || true
  fi
  kill "$HOSTFS_PID" 2>/dev/null || true
  wait "$HOSTFS_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

say "Waiting for PSPLINK; start PSPLINK on the PSP and connect USB."
CONNECTED=0
for _ in $(seq 1 60); do
  if ! kill -0 "$HOSTFS_PID" 2>/dev/null; then
    cat "$HOSTFS_LOG" >&2 || true
    die "usbhostfs_pc exited before PSPLINK connected."
  fi
  if timeout 3 "$PSPSH" -p "$PORT" -e "modlist" >/dev/null 2>&1; then
    CONNECTED=1
    break
  fi
  sleep 1
done
[[ "$CONNECTED" == 1 ]] || {
  cat "$HOSTFS_LOG" >&2 || true
  die "PSPLINK did not answer on port $PORT. Check USB passthrough and the PSPLINK app."
}

say "Loading $APP_NAME through PSPLINK: host0:/$APP_PRX"
LOAD_OUTPUT="$("$PSPSH" -p "$PORT" -e "ldstart host0:/$APP_PRX" 2>&1 || true)"
printf '%s\n' "$LOAD_OUTPUT"
if grep -qiE '(^|[^[:alpha:]])(error|fail(ed|ure)?)([^[:alpha:]]|$)' <<<"$LOAD_OUTPUT"; then
  "$PSPSH" -p "$PORT" -e "modlist" 2>&1 || true
  die "PSPLINK reported a module load failure. See the output above."
fi

say "$APP_NAME launch requested. Assets are host0:/assets/; the unstripped ELF is beside the PRX."
if [[ "$MODE" == "--shell" ]]; then
  # PSPLINK prints an exception (registers, PC, backtrace) to its shell, not to the game's output, so a
  # crash is only visible here. Resolve the PC with: psp-addr2line -f -e <PSPLink folder>/SegaSonic.elf <pc>
  tail -n +1 -F "$APP_LOG" &
  LOG_TAIL_PID=$!
  say "Opening pspsh (type 'exit' to quit; this also stops usbhostfs_pc). 'help' lists the commands."
  "$PSPSH" -p "$PORT" || true
  exit 0
fi
say "Following $APP_LOG. Keep this terminal open while the game uses host0:/"
tail -n +1 -F "$APP_LOG" &
LOG_TAIL_PID=$!
while kill -0 "$HOSTFS_PID" 2>/dev/null; do sleep 1; done
