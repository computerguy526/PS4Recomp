#!/bin/bash
# Host test of the end-of-pipe GPU clock label rates, PS4_GNM_GPU_CLOCKS / PS4_GNM_GPU_CORE_HZ (tests/gnmdriver/gpu_clock_unit.cpp
# against pkg/runtime/modules/libSceGnmDriver/ps4_gnm_gpu_clock.h). No GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$ROOT/pkg/runtime/modules/libSceGnmDriver" \
  "$ROOT/tests/gnmdriver/gpu_clock_unit.cpp" -o "$T/gpu_clock_unit"
"$T/gpu_clock_unit"
