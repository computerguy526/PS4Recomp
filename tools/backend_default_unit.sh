#!/bin/bash
# Host test of the GNM renderer's choice of Metal backend (tests/gnmdriver/backend_default_unit.mm against
# pkg/runtime/modules/libSceGnmDriver/ps4_gnm_backend.mm). No Metal device, no GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
I="$ROOT/pkg/runtime/modules/libSceGnmDriver"
clang++ -std=c++17 -fobjc-arc -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$I" "$ROOT/tests/gnmdriver/backend_default_unit.mm" \
  "$I/ps4_gnm_backend.mm" -framework Metal -framework Foundation -o "$T/backend_default_unit"
"$T/backend_default_unit"
