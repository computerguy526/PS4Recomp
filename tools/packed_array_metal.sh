#!/bin/bash
# Metal test of the packed BC array assembly copy sequence (synthetic blocks)
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++17 -fobjc-arc -Wall -Werror "$ROOT/tests/gnmdriver/packed_array_metal.mm" -framework Metal -framework Foundation -o "$T/p"
"$T/p"
