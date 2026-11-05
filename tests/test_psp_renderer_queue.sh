#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/segasonic-psp-renderer.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
out=$tmp/renderer-queue-test
cc=${CC:-cc}
"$cc" -std=c99 -Wall -Wextra -Werror -pedantic \
  -I"$root/ports/psp" \
  "$root/ports/psp/renderer_queue.c" "$root/tools/psp_renderer_queue_test.c" -o "$out"
"$out"
