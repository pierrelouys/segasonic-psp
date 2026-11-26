#!/usr/bin/env bash
# Install a one-time udev permission rule so usbhostfs_pc can access PSPLINK
# without sudo on every run. This grants access only to Sony PSP Type-B USB
# devices (054c:01c9).
set -Eeuo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
SOURCE="$SCRIPT_DIR/50-psplink.rules"
DEST="/etc/udev/rules.d/50-psplink.rules"

[[ -f "$SOURCE" ]] || { echo "Missing udev rule: $SOURCE" >&2; exit 1; }
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    command -v sudo >/dev/null 2>&1 || { echo "sudo is required for this one-time setup." >&2; exit 1; }
    exec sudo "$0" "$@"
fi

install -m 0644 "$SOURCE" "$DEST"
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
    udevadm trigger --subsystem-match=usb --attr-match=idVendor=054c --attr-match=idProduct=01c9 || true
fi
echo "Installed $DEST."
echo "Reconnect the PSP USB cable (or detach/reattach it with usbipd), then run ./tools/psplink/run.sh as your normal user."
