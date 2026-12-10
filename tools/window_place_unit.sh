#!/bin/bash
# Host test of the PS4 presenter window's placement helpers (tests/videoout/window_place_unit.c against
# pkg/runtime/modules/libSceVideoOut/ps4_window_place.h). Pure arithmetic: no window, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang -O1 -g -Wall -Wextra -Werror -I"$ROOT/pkg/runtime/modules/libSceVideoOut" "$ROOT/tests/videoout/window_place_unit.c" \
  -o "$T/window_place_unit"
"$T/window_place_unit"
