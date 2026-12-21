#!/bin/bash
# The recorded tessellation sets of a title translated again offline (tools/gnm_record/tess_sets.mm): every set
# translates, or fails only as a record without its tessellation state whose twin (same programs, with state)
# translates. A set that fails with complete state is a translator gap: exit 1. Reads a guest.rec (game data: a
# local check, the file stays where it is).
#   tools/tess_sets_unit.sh <guest.rec>      e.g. <home>/Library/Caches/PS4Recomp/CUSA02299/guest.rec
# Skips (exit 0) without the translator's library (scripts/build.sh) or the record.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
G=$ROOT/3rdparty/gcn-recompiler; D=$ROOT/pkg/runtime/modules/libSceGnmDriver
REC=${1:-}
[ -f "$G/libgcn_recompiler.a" ] || { echo "tess_sets_unit: SKIP (no translator library)"; exit 0; }
[ -n "$REC" ] && [ -f "$REC" ] || { echo "tess_sets_unit: SKIP (no guest.rec given)"; exit 0; }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
clang++ -std=c++20 -fobjc-arc -O1 -I"$G/include" -I"$D" "$ROOT/tools/gnm_record/tess_sets.mm" "$D/ps4_gnm_guest_record.cpp" \
  "$G/libgcn_recompiler.a" "$ROOT/3rdparty/spirv-cross/libspirv-cross.a" -framework Foundation -framework Metal \
  -o "$T/gnm-tess-sets" || { echo "tess_sets_unit: FAIL (did not build)"; exit 1; }
"$T/gnm-tess-sets" "$REC" > "$T/out.txt" 2> "$T/err.txt"; rc=$?
grep -E "^sets=|^  [0-9]+x" "$T/out.txt"
grep "with the twin's state too\|no twin" "$T/out.txt" | head -20
[ $rc = 0 ] && echo "tess_sets_unit: PASS" || echo "tess_sets_unit: FAIL"
exit $rc
