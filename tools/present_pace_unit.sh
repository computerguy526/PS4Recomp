#!/bin/bash
# Host test of the presenter's pacing (tests/videoout/present_pace_unit.c against
# pkg/runtime/modules/libSceVideoOut/ps4_present_queue.c). A fake clock: no window, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
V="$ROOT/pkg/runtime/modules/libSceVideoOut"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$V" "$ROOT/tests/videoout/present_pace_unit.c" \
  "$V/ps4_present_queue.c" -o "$T/present_pace_unit"
"$T/present_pace_unit"
