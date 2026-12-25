#!/bin/bash
# Host test of PS4_GNM_RES_TRIM (tests/gnmdriver/restrim_unit.mm): real residency sets, synthetic buffers and
# textures. Needs a GPU. --no-gen: Trim ignores the queue generations, which must fail (mutation check).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
clang++ -std=c++20 -fobjc-arc -O1 -g -Wall -Wextra -Werror -I"$D" "$ROOT/tests/gnmdriver/restrim_unit.mm" "$D/ps4_gnm_residency.mm" \
    -framework Metal -framework Foundation -o "$T/u"
"$T/u" "$@"
