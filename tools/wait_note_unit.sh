#!/bin/bash
# Host test of the wait notes + stall watchdog rules (tests/core/wait_note_unit.c, ps4_wait_note.h). Pure host, no GPU.
# HDR=<dir>: test another copy of ps4_wait_note.h (mutation / failing-first check).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
H="${HDR:-$ROOT/pkg/runtime/kernel/threading}"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -I"$H" "$ROOT/tests/core/wait_note_unit.c" -o "$T/u" -lpthread
"$T/u"
