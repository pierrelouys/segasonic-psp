# SegaSonic The Hedgehog, PSP

A PSP port of the System 32 arcade game, built to see how fast a PSP-1000 can run it. It runs on real hardware, but still slows
below 20 fps when the screen scrolls.

## Install

1. Copy this folder to `ms0:/PSP/GAME/SegaSonic/` on the memory stick.
2. Put an `assets/` folder beside `EBOOT.PBP`. It is made from your own ROM set by the build and is not included: no game data is
   distributed. The source and build instructions are in the project repository.
3. Start **SegaSonic The Hedgehog** from the Game menu.

The game writes `segasonic.log` and `kcall.prx` into its folder. It starts in widescreen; SELECT+L toggles WIDE.

See `LICENSE` and `THIRD_PARTY_NOTICES.md` in this folder.
