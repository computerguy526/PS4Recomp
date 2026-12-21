#!/bin/bash
# Host test of PS4_GNM_FILL_CLEAR's fill bookkeeping (tests/gnmdriver/fill_clear_unit.cpp against
# pkg/runtime/modules/libSceGnmDriver/ps4_gnm_fill_clear.h). Pure logic: no Metal, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -I"$ROOT/pkg/runtime/modules/libSceGnmDriver" \
  "$ROOT/tests/gnmdriver/fill_clear_unit.cpp" -o "$T/fill_clear_unit"
"$T/fill_clear_unit"
