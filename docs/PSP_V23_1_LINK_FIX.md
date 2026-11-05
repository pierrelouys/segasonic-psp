# PSP V23.1 link fix

V23 used `__sync_fetch_and_add()` on two `volatile uint64_t` PSP sprite-row
profiling counters. The PSP MIPS32 GCC toolchain lowers that operation to an
out-of-line `__sync_fetch_and_add_8` helper, which is not provided by the PSP
runtime, causing the final executable link to fail.

V23.1 stores those two internal counters as `volatile uint32_t` and keeps the
same `__sync_fetch_and_add()` operation. MIPS32 has native 32-bit LL/SC
instructions, so the increment is emitted inline. The existing profiler API
still returns `uint64_t` snapshots, and the diagnostic labels/formatting do
not change. The counters are reset at each profiler read, so 32-bit storage is
sufficient for the sampling interval. No gameplay or rendering behavior is
changed by this linker fix.

The runtime already used this same 32-bit atomic increment for the tile-cell
decode counter. A MIPS32 code-generation probe confirmed that the 32-bit form
uses inline `ll`/`sc` and introduces no undefined atomic helper, while the
64-bit form reproduces the missing helper reference.

## Validation

- All 11 `tools/test_psp_*.py` regression scripts pass.
- Clean host Release builds of `s32runtime` and `sonic_game_console` pass.
- MIPS32 atomic probe object has no undefined symbols for the 32-bit counter.
- Patch applies to V23 and recreates this V23.1 source tree byte-for-byte.

A full PSP executable link still needs confirmation with the user's PSPDEV
installation; this environment does not contain `psp-gcc`.
