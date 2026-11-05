#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
TMP=${TMPDIR:-/tmp}/segasonic-psp-sprint2-test-$$
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir -p "$TMP"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/ports/psp" \
  "$ROOT/ports/psp/pacing.c" "$ROOT/tests/test_psp_pacing.c" \
  -o "$TMP/test_pacing"
"$TMP/test_pacing"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -D__PSP__ \
  -I"$ROOT/tests/psp_sdk_stubs" -I"$ROOT/ports/psp" \
  "$ROOT/ports/psp/video.c" "$ROOT/ports/psp/presentation.c" \
  "$ROOT/tests/test_psp_video_mock.c" -o "$TMP/test_video"
"$TMP/test_video"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/ports/psp" "$ROOT/ports/psp/presentation.c" \
  "$ROOT/tests/test_psp_presentation.c" -o "$TMP/test_presentation"
"$TMP/test_presentation"

# Verify that the PSP startup path initializes SDL services only, and owns GU video.
python3 - "$ROOT/ports/sdl2/main.c" <<'PY_CHECK'
import sys
source = open(sys.argv[1], encoding="utf-8").read()
start = source.index("#ifdef __PSP__\n\tif (SDL_Init(SDL_INIT_TIMER")
end = source.index("#else\n\tif (SDL_Init(SDL_INIT_VIDEO", start)
psp_init = source[start:end]
assert "SDL_INIT_VIDEO" not in psp_init
assert "SDL_INIT_AUDIO" not in psp_init
assert 's32_psp_video_init()' in source
assert 's32_psp_video_present_565(' in source
assert 's32_psp_video_shutdown()' in source
assert 's32_psp_video_wait_for_vblank_if_early();' in source
assert 'sceDisplayWaitVblankStart();' not in source
window_start = source.index('#elif defined(__PSP__)\n\twindow = NULL')
window_end = source.index('#else', window_start)
window_branch = source[window_start:window_end]
assert 'SDL_CreateWindow' not in window_branch
present_fn = source[source.index('static void present_pixels('):source.index('/* Smooth or sharp pixels (present) */')]
psp_present = present_fn[present_fn.index('#ifdef __PSP__'):present_fn.index('#else')]
assert 's32_psp_video_present_565(' in psp_present
assert 's32_psp_video_set_fps(' in psp_present
assert 'psp_fps_update();' in psp_present
assert 'SDL_RenderCopy' not in psp_present
assert 'SDL_RenderPresent' not in psp_present
assert 'SDL_CreateRenderer' in source  # remains available to non-PSP builds
assert 'SDL_RenderPresent(renderer)' in present_fn[present_fn.index('#else'):]
video = open(__import__('os').path.join(__import__('os').path.dirname(sys.argv[1]), '..', 'psp', 'video.c'), encoding='utf-8').read()
presentation = open(__import__('os').path.join(__import__('os').path.dirname(sys.argv[1]), '..', 'psp', 'presentation.c'), encoding='utf-8').read()
assert 'sceGuTexImage(' in video and 'sceGuDrawArray(' in video
assert 'sceGuDrawBufferList(' in video and 'sceDisplaySetFrameBuf(' in video
assert 'sceGuCopyImage(' not in video
# The CPU full-frame scaler is compiled only for host reference tests, never PSP.
assert '#ifndef __PSP__' in presentation and 's32_psp_scale_frame_565(' in presentation
assert 'sceGuDrawArray(' in video
print("PSP startup ownership and hardware-scaling checks: PASS")
PY_CHECK
