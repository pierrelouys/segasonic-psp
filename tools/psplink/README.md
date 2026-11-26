# SegaSonic PSPLink workflow

PSPLink/USB-host workflow for running the PSP build from a computer over USB. It keeps the Windows
PowerShell USB/IP helper (`attach-psp-wsl.ps1`) and the Linux/WSL scripts alongside the runner.

## Requirements

- A PSP running PSPLINK, connected by USB Type-B.
- PSPDEV/PSPSDK with `psp-gcc`, `psp-config`, `psp-prxgen`, `psp-fixup-imports`, `usbhostfs_pc`, `pspsh`
  and CMake.
- Your ROM set in `rom/` (or `SONIC_ROM=/path`), as for any PSP build: the build makes `assets/` from it.
- On WSL2, `usbipd-win` on Windows. The PowerShell helper performs the one-time privileged `usbipd bind`
  when necessary and attaches the PSP to WSL.
- On Linux/WSL, the runner checks access to the PSP USB device node. It runs `usbhostfs_pc` without sudo
  when the current user can read and write that node; otherwise it requests sudo. Install the one-time
  udev rule with `./tools/psplink/install-udev-rule.sh` to avoid sudo on later runs.
- On WSL2, Windows UAC is requested only for the first-time `usbipd bind` when Windows reports the PSP as
  `Not shared`.

## Run

From the repository root:

```sh
./tools/psplink/run.sh --build-only   # build and stage only
./tools/psplink/run.sh                # build, stage, launch
./tools/psplink/run.sh --shell        # build, stage, launch, then an interactive pspsh
```

The runner configures `build/psp` with pspdev's toolchain file, builds the `SegaSonic` target with
`nproc` jobs, and stages `SegaSonic.prx`, the unstripped `SegaSonic.elf` and the four-file `assets/` folder
under `dist/psplink/`. That folder is exposed as `host0:/`, and the module is started with
`ldstart host0:/SegaSonic.prx`. The game derives its assets folder from its own path, so `host0:/assets/` is
found without changes.

Use `--shell` when the game crashes or stalls (PSPLINK keeps the HOME button working after an exception, so a crash can look like a hang): PSPLINK's exception dump (registers, backtrace) appears in `pspsh`,
and addresses can be resolved against `dist/psplink/SegaSonic.elf` with `psp-addr2line -e`.

Useful overrides:

```sh
PSPDEV=/path/to/pspdev JOBS=4 PSPLINK_PORT=10000 USBHOSTFS_SUDO=auto SONIC_ROM=/path/to/rom \
  ./tools/psplink/run.sh
```

`attach-psp-wsl.ps1` is called automatically by `run.sh` on WSL2 when the PSP is not already attached
inside Linux.
