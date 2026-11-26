param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[0-9]+-[0-9]+$')]
    [string]$BusId,

    # Internal mode used by the non-elevated parent process. Only usbipd bind
    # runs elevated; usbipd attach is deliberately performed by the caller.
    [switch]$BindOnly
)

$ErrorActionPreference = 'Stop'

function Resolve-Usbipd {
    $cmd = Get-Command usbipd.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        (Join-Path $env:ProgramFiles 'usbipd-win\usbipd.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'usbipd-win\usbipd.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\usbipd-win\usbipd.exe')
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) { return $candidate }
    }
    throw 'usbipd.exe was not found. Install usbipd-win, close and reopen PowerShell, then retry.'
}

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

$usbipd = Resolve-Usbipd
Write-Host "Using usbipd at $usbipd"

$rows = & $usbipd list
if ($LASTEXITCODE -ne 0) {
    throw "usbipd list failed with exit code $LASTEXITCODE"
}
$row = $rows | Where-Object { $_ -match "^\s*$([regex]::Escape($BusId))\s" } | Select-Object -First 1
if (-not $row) {
    throw "USB BUSID $BusId disappeared from usbipd list."
}

if ($row -match '\bNot shared\b') {
    if ($BindOnly) {
        if (-not (Test-Administrator)) {
            throw 'The internal bind-only mode must run elevated.'
        }
        Write-Host "Sharing PSP USB device $BusId (one-time administrator operation)..."
        & $usbipd bind --busid $BusId
        if ($LASTEXITCODE -ne 0) {
            throw "usbipd bind failed with exit code $LASTEXITCODE"
        }
        exit 0
    }

    if (Test-Administrator) {
        Write-Host "Sharing PSP USB device $BusId..."
        & $usbipd bind --busid $BusId
        if ($LASTEXITCODE -ne 0) {
            throw "usbipd bind failed with exit code $LASTEXITCODE"
        }
    }
    else {
        Write-Host "First-time USB sharing requires one UAC approval. Future attaches will not require elevation."
        $argLine = '-NoProfile -ExecutionPolicy Bypass -File "{0}" -BusId "{1}" -BindOnly' -f $PSCommandPath, $BusId
        $process = Start-Process -FilePath 'powershell.exe' -ArgumentList $argLine -Verb RunAs -Wait -PassThru
        if ($process.ExitCode -ne 0) {
            throw "Elevated usbipd bind failed with exit code $($process.ExitCode)"
        }
    }

    # Binding is persistent. The normal (non-elevated) usbipd attach below is
    # sufficient on usbipd-win 5.x and does not trigger UAC.
    $rows = & $usbipd list
    if ($LASTEXITCODE -ne 0) {
        throw "usbipd list failed after binding (exit code $LASTEXITCODE)"
    }
    $row = $rows | Where-Object { $_ -match "^\s*$([regex]::Escape($BusId))\s" } | Select-Object -First 1
    if (-not $row -or $row -match '\bNot shared\b') {
        throw "USB BUSID $BusId is still not shared after binding."
    }
}

if ($BindOnly) {
    exit 0
}

if ($row -match '\bAttached\b') {
    Write-Host "PSP USB device $BusId is already attached."
    exit 0
}

Write-Host "Attaching PSP USB device $BusId to WSL (no administrator rights required)..."
& $usbipd attach --wsl --busid $BusId
if ($LASTEXITCODE -ne 0) {
    throw "usbipd attach failed with exit code $LASTEXITCODE"
}
Write-Host 'PSP USB device attached to WSL.'
exit 0
