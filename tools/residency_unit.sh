#!/bin/bash
# Host test of GnmResidency (tests/gnmdriver/residency_unit.mm): real residency sets, synthetic textures. Needs a GPU.
# --no-track: the removed-allocation bookkeeping off, which must fail (mutation check).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
clang++ -std=c++20 -fobjc-arc -O1 -g -Wall -Wextra -Werror -I"$D" "$ROOT/tests/gnmdriver/residency_unit.mm" "$D/ps4_gnm_residency.mm" \
    -framework Metal -framework Foundation -o "$T/u"
"$T/u" "$@"
