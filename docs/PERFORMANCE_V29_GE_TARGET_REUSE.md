# V29 — conservative reuse of the persistent PSP GE composition target

The PSP compositor already submits its layer and sprite textures through SDL's PSP renderer, which uses the
GE for texture copies and alpha composition. The remaining repeated work on unchanged frames was that the
compositor cleared the persistent GE target and submitted the same layer/sprite copies again even when all
source content was identical.

This increment adds an exact-state reuse gate. The cached key includes target identity, frame geometry, palette
generation, blend/shadow settings, and every ordered surface's source pointer, content/palette epochs, palette
mapping, offsets and priority. The sprite path additionally compares the actual source rows against its retained
snapshot. Only when the full key matches and every sprite row is unchanged does the compositor keep the prior
GE target intact and return it for normal presentation. Any changed key, changed sprite row, texture upload
failure, unsupported blend mode or render failure follows the existing full-composition/software-fallback path.
A failed composition invalidates the retained target key.

This reduces redundant GE clear/copy/blend submissions on genuinely static frames. It does not move the System
32 tile rasterizer or sprite palette expansion onto the GE; those remain CPU work and are the next substantial
renderer migration. No FPS gain is claimed without PSP/PPSSPP profiling. The new counter
`cached-target reuses` reports how often the shortcut actually activates on the target device.

Validation: the source-contract test verifies the complete key, sprite-row equality gate, ordering after layer
uploads, and fallback invalidation. PSPDEV/SDL2 linking and a real PSP/PPSSPP black-screen and frame-time test
remain required because this workspace has no PSP toolchain.
