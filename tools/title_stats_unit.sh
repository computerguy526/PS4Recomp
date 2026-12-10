#!/bin/bash
# Host test of the fps/frame-time text of the PS4 window title (tests/videoout/title_stats_unit.c against
# pkg/runtime/modules/libSceVideoOut/ps4_title_stats.h). Pure arithmetic: no window, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang -O1 -g -Wall -Wextra -Werror -I"$ROOT/pkg/runtime/modules/libSceVideoOut" "$ROOT/tests/videoout/title_stats_unit.c" \
  -o "$T/title_stats_unit"
"$T/title_stats_unit"
