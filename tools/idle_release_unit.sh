#!/bin/bash
# Host test of the sm8gb4 idle-release decisions (PS4_GNM_TEMPLATE_LAZY, PS4_GNM_PSO_IDLE_S) and the preparation's
# per-file grouping of closed-archive pipelines: tests/gnmdriver/idle_release_unit.mm. Pure logic, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
clang++ -std=c++17 -fobjc-arc -O1 -g -Wall -Wextra -Werror -I"$D" "$ROOT/tests/gnmdriver/idle_release_unit.mm" \
  -framework Metal -framework Foundation -o "$T/idle_release_unit"
"$T/idle_release_unit"
