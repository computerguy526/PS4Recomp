#!/bin/bash
# Host test of PS4_GNM_OOM_GUARD (tests/gnmdriver/oomguard_unit.mm): the decisions in ps4_gnm_membudget.c and the
# upload arena's admit hook, driven with synthetic failures. No GPU.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
D="$ROOT/pkg/runtime/modules/libSceGnmDriver"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -I"$D" -c "$D/ps4_gnm_membudget.c" -o "$T/membudget.o"
clang++ -std=c++20 -fobjc-arc -O1 -g -Wall -Wextra -Werror -I"$D" "$ROOT/tests/gnmdriver/oomguard_unit.mm" "$T/membudget.o" \
  -framework Metal -framework Foundation -o "$T/u"
"$T/u"
