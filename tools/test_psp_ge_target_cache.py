#!/usr/bin/env python3
"""Source contract for conservative reuse of the persistent PSP GE composition target."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "ports/sdl2/main.c").read_text(encoding="utf-8")
key_builder = source.split("static void psp_gu_make_compose_key", 1)[1].split("static bool psp_gu_compose", 1)[0]
compose = source.split("static bool psp_gu_compose", 1)[1].split("#endif", 1)[0]
sprite_prepare = source.split("static bool psp_gu_prepare_sprite_groups", 1)[1].split("static bool psp_gu_blend_mask_supported", 1)[0]

for field in ("palette_epoch", "content_epoch", "palette_base", "sprite_blend", "offsets", "blend", "priority", "layers_precolored"):
    assert field in key_builder, f"compose key omits {field}"
assert "memset(key, 0, sizeof(*key))" in key_builder, "key padding must be deterministic for memcmp"
assert "memcmp(&current_key, &psp_gu_last_compose_key, sizeof(current_key))" in compose
assert "same_composed_key && psp_gu_sprite_rows_unchanged" in compose
assert compose.index("psp_gu_upload_layers(frame)") < compose.index("same_composed_key && psp_gu_sprite_rows_unchanged")
assert compose.index("same_composed_key && psp_gu_sprite_rows_unchanged") < compose.index("SDL_SetRenderTarget(renderer, psp_gu_target)")
assert "psp_gu_frame_ready = true" in compose
assert "psp_gu_last_compose_key_valid = false" in compose.split("fallback:", 1)[1]
assert "memcmp(psp_gu_sprite_snapshot[y]" in sprite_prepare
assert "psp_gu_sprite_rows_unchanged = false" in sprite_prepare
assert "psp_gu_sprite_rows_unchanged = true" in sprite_prepare
print("PASS: GE target reuse is gated by complete layer/palette state and exact unchanged sprite rows; fallback invalidates the cache")
