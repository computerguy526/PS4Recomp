#!/bin/bash
# Metal fact behind the NaN-coordinate guard: NaN sample coordinate -> last slice on Apple GPUs, slice 0 with the guard.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -fobjc-arc -Wall -Werror "$ROOT/tests/gnmdriver/nan_coord_metal_probe.mm" -framework Metal -framework Foundation -o "$T/p"
"$T/p"
