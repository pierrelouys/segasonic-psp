#!/usr/bin/env bash
# WSL2 USB/IP bridge for the PSP Type-B interface (054c:01c9).
# Sourced by run.sh; expects die/say/warn and SCRIPT_DIR to be defined.

is_wsl() {
    [[ -r /proc/sys/kernel/osrelease ]] && grep -qiE 'microsoft|wsl' /proc/sys/kernel/osrelease
}

psp_usb_visible_in_linux() {
    local root="${PSP_USB_SYSFS_ROOT:-/sys/bus/usb/devices}" dev vendor product
    [[ -d "$root" ]] || return 1
    for dev in "$root"/*; do
        [[ -r "$dev/idVendor" && -r "$dev/idProduct" ]] || continue
        vendor="$(tr '[:upper:]' '[:lower:]' < "$dev/idVendor" | tr -d '[:space:]')"
        product="$(tr '[:upper:]' '[:lower:]' < "$dev/idProduct" | tr -d '[:space:]')"
        if [[ "$vendor:$product" == "054c:01c9" ]]; then
            return 0
        fi
    done
    return 1
}

ensure_wsl_psp_attached() {
    local powershell output row busid state win_script attempt

    is_wsl || return 0
    if psp_usb_visible_in_linux; then
        say "PSP Type-B USB device is already visible inside WSL (054c:01c9)."
        return 0
    fi

    powershell="${POWERSHELL_BIN:-powershell.exe}"
    command -v "$powershell" >/dev/null 2>&1 || die "WSL cannot see the PSP USB device, and $powershell is unavailable. Install usbipd-win on Windows, then retry."

    say "WSL detected: checking Windows USB passthrough (usbipd-win)."
    if ! output="$("$powershell" -NoProfile -ExecutionPolicy Bypass -Command '
$ErrorActionPreference = "Stop"
function Find-Usbipd {
    $cmd = Get-Command usbipd.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        (Join-Path $env:ProgramFiles "usbipd-win\usbipd.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "usbipd-win\usbipd.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\usbipd-win\usbipd.exe")
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) { return $candidate }
    }
    return $null
}
$usbipd = Find-Usbipd
if (-not $usbipd) {
    $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $winget) {
        Write-Error "usbipd-win is not installed and winget is unavailable. Install it from https://github.com/dorssel/usbipd-win/releases, then rerun this script."
        exit 127
    }
    Write-Host "[setup] usbipd-win is missing. Installing the official package with winget; approve the installer if prompted..."
    & $winget.Source install --interactive --exact dorssel.usbipd-win
    if ($LASTEXITCODE -ne 0) {
        Write-Error "winget could not install usbipd-win (exit $LASTEXITCODE). Install it manually from https://github.com/dorssel/usbipd-win/releases."
        exit $LASTEXITCODE
    }
    $usbipd = Find-Usbipd
}
if (-not $usbipd) {
    Write-Error "usbipd-win installation finished, but usbipd.exe is still unavailable. Close/reopen Windows terminals and retry."
    exit 127
}
& $usbipd list
exit $LASTEXITCODE
' 2>&1)"; then
        printf '%s\n' "$output" >&2
        die "Could not query usbipd. Install/repair usbipd-win and verify its Windows service is running."
    fi
    output="$(printf '%s\n' "$output" | tr -d '\r')"
    row="$(printf '%s\n' "$output" | awk 'tolower($0) ~ /054c:01c9|psp type b|sony psp/ { print; exit }')"
    if [[ -z "$row" ]]; then
        printf '%s\n' "$output" >&2
        die "Windows usbipd does not list a PSP Type-B device (054c:01c9). Launch PSPLINK on the PSP, reconnect USB, and verify the PSP Type-B driver."
    fi

    busid="$(awk '{ for (i=1; i<=NF; i++) if ($i ~ /^[0-9]+-[0-9]+$/) { print $i; exit } }' <<< "$row")"
    [[ -n "$busid" ]] || { printf '%s\n' "$row" >&2; die "Found the PSP in usbipd output but could not parse its BUSID."; }

    if grep -qiE '\bAttached\b' <<< "$row"; then
        state="Attached"
    elif grep -qiE '\bNot shared\b' <<< "$row"; then
        state="Not shared"
    elif grep -qiE '\bShared\b' <<< "$row"; then
        state="Shared"
    else
        state="Unknown"
    fi
    say "Windows reports PSP BUSID $busid ($state)."

    command -v wslpath >/dev/null 2>&1 || die "wslpath is required to invoke the Windows USB attach helper."
    win_script="$(wslpath -w "$SCRIPT_DIR/attach-psp-wsl.ps1")"
    # The PowerShell helper requests UAC only when a persistent usbipd bind is
    # missing. Normal attach operations are performed unelevated.
    if ! "$powershell" -NoProfile -ExecutionPolicy Bypass -File "$win_script" -BusId "$busid"; then
        die "usbipd could not attach PSP BUSID $busid. Check the Windows error above."
    fi

    for ((attempt = 1; attempt <= 20; attempt++)); do
        if psp_usb_visible_in_linux; then
            say "PSP USB passthrough is visible inside WSL."
            return 0
        fi
        sleep 1
    done

    printf '%s\n' "$output" >&2
    die "usbipd attach completed, but WSL still cannot see 054c:01c9. Verify usbipd reports Attached and update WSL with 'wsl --update' if needed."
}
