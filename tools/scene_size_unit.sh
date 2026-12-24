#!/bin/bash
# Host test of the GNM driver's scene render-size tally, PS4_GNM_SCENE_SIZE (tests/gnmdriver/scene_size_unit.cpp against
# pkg/runtime/modules/libSceGnmDriver/ps4_gnm_scene_size.h). No GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$ROOT/pkg/runtime/modules/libSceGnmDriver" \
  "$ROOT/tests/gnmdriver/scene_size_unit.cpp" -o "$T/scene_size_unit"
"$T/scene_size_unit"
