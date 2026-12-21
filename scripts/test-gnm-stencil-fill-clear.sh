#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the stencil fill clear coverage against the real runtime objects of an existing native game build.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${1:?usage: test-gnm-stencil-fill-clear.sh NATIVE_BUILD_DIR}" && pwd)"
cd "$build"
test -f build.ninja
if ! grep -q '^build ps4_app: link_bin main.o ' build.ninja; then
    echo "Unsupported native build.ninja: expected ps4_app linked with main.o" >&2
    exit 1
fi
perl -pe 's/^build ps4_app: link_bin main.o /build stencil_fill_clear_test: link_bin stencil_fill_clear_test.o /; s/^default ps4_app/default stencil_fill_clear_test/;' \
    build.ninja > stencil-fill-clear-test.ninja
# Escape the repository path for Ninja, including spaces and literal dollar signs.
source_path="$(printf '%s' "$root/tests/gnm_metal_test/stencil_fill_clear.mm" | sed 's/\$/$$/g; s/ /$ /g; s/:/$:/g')"
printf '\nbuild stencil_fill_clear_test.o: compile_mm %s\n' "$source_path" >> stencil-fill-clear-test.ninja
ninja -f stencil-fill-clear-test.ninja stencil_fill_clear_test
./stencil_fill_clear_test
