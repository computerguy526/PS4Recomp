#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build a PS4 game from an extracted base folder and an optional extracted update folder.
# Usage: scripts/build-game.sh <base-folder> <update-folder|-> <work-dir> [ps4-recomp build args...]
#   Writes <work-dir>/app0 (merged view, APFS clones: no extra disk) and <work-dir>/build.
#   The folders must be extracted already; no package file is opened here.
#   Start it afterwards with: scripts/play.sh <TITLE_ID> <work-dir>/build
set -euo pipefail
[ $# -ge 3 ] || { sed -n '4,9p' "$0"; exit 2; }
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BASE="$1" PATCH="$2" WORK="$3"; shift 3
mkdir -p "$ROOT/bin" "$WORK"
go build -o "$ROOT/bin/ps4-merge-app0" "$ROOT/cmd/ps4-merge-app0"
[ -x "$ROOT/bin/ps4-recomp" ] || "$ROOT/scripts/build.sh"
ARGS=()
[ "$PATCH" = "-" ] || ARGS=(-patch "$PATCH")
rm -rf "$WORK/app0"
"$ROOT/bin/ps4-merge-app0" ${ARGS[@]+"${ARGS[@]}"} "$BASE" "$WORK/app0"
go build -o "$ROOT/bin/ps4-appver" "$ROOT/cmd/ps4-appver"
"$ROOT/scripts/check-version.sh" "$WORK/app0"
exec "$ROOT/bin/ps4-recomp" build "$WORK/app0" -o "$WORK/build" "$@"
