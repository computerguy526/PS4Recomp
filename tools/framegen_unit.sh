#!/bin/bash
# Host tests of the frame generation (PS4_FRAMEGEN): the GPU part on synthetic frames (tests/videoout/framegen_gpu_unit.m:
# motion search + MetalFX frame interpolation; SKIP without MetalFX frame interpolation). The policy part runs in
# go test ./pkg/hosttest -run TestFrameGenPolicy.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
V="$ROOT/pkg/runtime/modules/libSceVideoOut"
clang -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fobjc-arc -I"$V" "$ROOT/tests/videoout/framegen_gpu_unit.m" \
  "$V/ps4_framegen_metal.m" -framework Metal -framework MetalFX -framework Foundation -o "$T/framegen_gpu_unit"
"$T/framegen_gpu_unit"
