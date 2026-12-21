#!/bin/bash
# Host tests of the frame timeline (PS4_FRAME_TIMELINE): the C writer/sampler
# (tests/core/frame_timeline_unit.c) and the attribution tool (tools/frame_timeline_unit.py).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
C="$ROOT/pkg/runtime/core"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$C" "$ROOT/tests/core/frame_timeline_unit.c" \
  "$C/ps4_frame_timeline.c" -o "$T/frame_timeline_unit"
"$T/frame_timeline_unit"
python3 -I "$ROOT/tools/frame_timeline_unit.py" | tail -1
