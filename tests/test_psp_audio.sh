#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/segasonic-psp-audio.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
out=$tmp/audio-test
err=$tmp/audio-test.err
cc=${CC:-cc}

"$cc" -std=c99 -Wall -Wextra -Werror \
  -I"$root/tests/psp_audio_stub" -I"$root/ports/psp" \
  "$root/ports/psp/audio.c" "$root/tests/psp_audio_test.c" -o "$out"
if ! "$out" 2>"$err"; then
  cat "$err" >&2
  exit 1
fi

# Evaluate the real frontend's PSP preprocessor path without requiring SDL/PSPSDK headers.
sed '/^[[:space:]]*#include[[:space:]]/d' "$root/ports/sdl2/main.c" > "$tmp/main.c"
"$cc" -E -P -D__PSP__ -DSEGASONIC_CONSOLE -DSEGASONIC_HANDHELD \
  -DSEGASONIC_SYSTEM_EXIT -DS32_NO_SPRITE_ARRAY "$tmp/main.c" > "$tmp/main.i"
if grep -Eq 'SDL_(Audio|QueueAudio|PauseAudioDevice|ClearQueuedAudio|OpenAudioDevice|CloseAudioDevice|GetQueuedAudioSize|GetCurrentAudioDriver)|SDL_INIT_AUDIO|AUDIO_S16SYS' "$tmp/main.i"; then
  echo "SDL audio reference remains in the preprocessed PSP frontend" >&2
  exit 1
fi
for symbol in psp_audio_init psp_audio_submit psp_audio_pause psp_audio_resume psp_audio_shutdown; do
  if ! grep -q "$symbol" "$tmp/main.i"; then
    echo "native PSP audio hook missing from PSP frontend: $symbol" >&2
    exit 1
  fi
done
printf '%s\n' "PSP frontend: no SDL audio source references; native sceAudio hooks active: PASS"
