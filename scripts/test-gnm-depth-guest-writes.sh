#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the depth/stencil guest-write tracking (PS4_GNM_DEPTH_GUEST_WRITES) against the real runtime objects of an existing native game build.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${1:?usage: test-gnm-depth-guest-writes.sh NATIVE_BUILD_DIR}" && pwd)"
cd "$build"
test -f build.ninja
if ! grep -q '^build ps4_app: link_bin main.o ' build.ninja; then
    echo "Unsupported native build.ninja: expected ps4_app linked with main.o" >&2
    exit 1
fi
perl -pe 's/^build ps4_app: link_bin main.o /build depth_guest_writes_test: link_bin depth_guest_writes_test.o /; s/^default ps4_app/default depth_guest_writes_test/;' \
    build.ninja > depth-guest-writes-test.ninja
# Escape the repository path for Ninja, including spaces and literal dollar signs.
source_path="$(printf '%s' "$root/tests/gnm_metal_test/depth_guest_writes.mm" | sed 's/\$/$$/g; s/ /$ /g; s/:/$:/g')"
printf '\nbuild depth_guest_writes_test.o: compile_mm %s\n' "$source_path" >> depth-guest-writes-test.ninja
ninja -f depth-guest-writes-test.ninja depth_guest_writes_test
./depth_guest_writes_test
