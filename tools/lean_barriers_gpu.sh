#!/bin/bash
# GPU test of PS4_GNM_LEAN_BARRIERS: a synthetic LDS-exchange kernel and its lean text write the same texels
# (tests/gnm_metal_test/lean_barriers.mm). A few milliseconds of GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++20 -fobjc-arc -O1 -Wall -I"$D" "$ROOT/tests/gnm_metal_test/lean_barriers.mm" \
  -framework Metal -framework Foundation -o "$T/unit"
"$T/unit"
