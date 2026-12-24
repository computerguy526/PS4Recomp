#!/bin/bash
# Host test of PS4_GNM_TESS_CHECK's bounds check of compute tessellation outputs (tests/gnmdriver/tess_check_unit.cpp
# against pkg/runtime/modules/libSceGnmDriver/ps4_gnm_tess_check.h). No GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$ROOT/pkg/runtime/modules/libSceGnmDriver" \
  "$ROOT/tests/gnmdriver/tess_check_unit.cpp" -o "$T/tess_check_unit"
"$T/tess_check_unit"
