#!/bin/bash
# Builds bin/gnm-extract. Needs the static libraries scripts/build.sh makes (3rdparty/gcn-recompiler, 3rdparty/spirv-cross).
set -eu
cd "$(dirname "$0")/../.."
G=3rdparty/gcn-recompiler E=$G/externals
for l in $G/libgcn_recompiler.a 3rdparty/spirv-cross/libspirv-cross.a; do
  [ -f "$l" ] || { echo "$l is missing: run scripts/build.sh first" >&2; exit 1; }
done
mkdir -p bin
clang++ -std=c++23 -O2 -DNDEBUG -DFMT_USE_NONTYPE_TEMPLATE_ARGS=0 -DGCN_HAVE_MSL=1 -Wno-everything \
  -I$G/include -I$G/src -I$G -I$E/fmt/include -I$E/magic_enum/include -I$E/boost -I3rdparty/spirv-cross \
  -Ipkg/runtime/modules/libSceGnmDriver "$@" tools/gnm_extract/main.cpp pkg/runtime/modules/libSceGnmDriver/ps4_gnm_guest_record.cpp \
  $G/libgcn_recompiler.a 3rdparty/spirv-cross/libspirv-cross.a -lz -o "${OUT:-bin/gnm-extract}"
