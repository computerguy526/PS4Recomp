#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Start a built game with the settings of its title profile.
#
# Usage: scripts/play.sh <TITLE_ID> <build-dir> [--dry-run]
#   <build-dir> is the -o folder of `ps4-recomp build` (it holds ps4_app).
#   profiles/<TITLE_ID>.env is read; a variable already set in your shell wins.
#   --dry-run prints the settings and starts nothing.
set -euo pipefail

if [ $# -lt 2 ]; then
    sed -n '4,9p' "$0"
    exit 2
fi
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TITLE="$1"
BUILD="$2"
DRY="${3:-}"
PROFILE="$ROOT/profiles/$TITLE.env"
[ -f "$PROFILE" ] || { echo "no profile for $TITLE (profiles/$TITLE.env)" >&2; exit 1; }

SETTINGS=()
while IFS= read -r line; do
    case "$line" in '' | '#'*) continue ;; esac
    name="${line%%=*}"
    value="${line#*=}"
    if [ -z "${!name+x}" ]; then
        export "$name=$value"
        SETTINGS+=("$name=$value")
    else
        SETTINGS+=("$name=${!name} (yours)")
    fi
done <"$PROFILE"

if [ "$DRY" = "--dry-run" ]; then
    printf '%s\n' "${SETTINGS[@]}"
    exit 0
fi
BIN="$BUILD/ps4_app"
[ -x "$BIN" ] || { echo "no $BIN: build the game first (see README)" >&2; exit 1; }
cd "$BUILD"
exec "$BIN"
