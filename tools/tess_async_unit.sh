#!/bin/bash
# GPU unit test of the background compile contract used by PS4_GNM_TESS_ASYNC (tests/gnmdriver/tess_async_unit.mm
# against ps4_gnm_kernel_compile.mm). Exit 77 = no Metal device.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -fobjc-arc -O1 -g -I"$D" "$ROOT/tests/gnmdriver/tess_async_unit.mm" "$D/ps4_gnm_kernel_compile.mm" \
  -framework Metal -framework Foundation -o "$T/tess_async_unit"
"$T/tess_async_unit"
