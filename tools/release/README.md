# SegaSonic The Hedgehog, PSP

A PSP port of the System 32 arcade game, built to see how fast a PSP-1000 can run it. It runs on real hardware, but still slows
below 20 fps when the screen scrolls.

## Install

1. Copy this folder to `ms0:/PSP/GAME/SegaSonic/` on the memory stick.
2. The `assets/` folder beside `EBOOT.PBP` was made on the builder's computer from their own ROM set; it must stay there.
3. Start **SegaSonic The Hedgehog** from the Game menu.

The game writes `kcall.prx` into its folder. It starts in widescreen; SELECT+L toggles WIDE.

See `LICENSE` and `THIRD_PARTY_NOTICES.md` in this folder.
