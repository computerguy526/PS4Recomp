#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Start a built game with the settings of its title profile.
#
# Usage: scripts/play.sh <TITLE_ID> <build-dir> [--dry-run]
#   <build-dir> is the -o folder of `ps4-recomp build` (it holds ps4_app).
#   profiles/<TITLE_ID>.env is read; a variable already set in your shell wins.
#   --dry-run prints the settings and starts nothing.
#
# First start of a title (on by default): bin/gnm-extract, built by scripts/build.sh, reads the title's shaders out of
# its own game files once (about 2 minutes) into ~/Library/Caches/PS4Recomp/<TITLE>/prepare.pack and msl/pipelines.rec.
# The game then compiles them before it draws, behind the progress card in its window. About 15 minutes on an
# M4 MacBook Pro in all; later starts are fast. Nothing of this leaves the machine, and no game data is shipped.
# gnm-extract translates with the profile's settings (exported above it), as the game does.
#   The game folder is PS4_APP_DIR, else the one the build was made from (read from <build-dir>/main.c).
#   PS4_NO_FIRST_RUN_EXTRACT=1  skip it     PS4_GNM_EXTRACT=<file>  another gnm-extract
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

EXTRACT="${PS4_GNM_EXTRACT:-$ROOT/bin/gnm-extract}"
CACHE="${HOME}/Library/Caches/PS4Recomp/$TITLE"
GAME="${PS4_APP_DIR:-}"
if [ -z "$GAME" ] && [ -f "$BUILD/main.c" ]; then
    GAME="$(sed -n 's/.*ps4_vfs_init("\([^"]*\)".*/\1/p' "$BUILD/main.c" | head -1)"
fi
if [ -x "$EXTRACT" ] && [ -d "$GAME" ] && [ "${PS4_NO_FIRST_RUN_EXTRACT:-}" != 1 ] && [ ! -e "$CACHE/prepare.pack" ]; then
    echo "First start: the game prepares its shaders from your own game files ($GAME)." >&2
    echo "It takes about 15 minutes on an M4 MacBook Pro; later starts are fast. (Skip it: PS4_NO_FIRST_RUN_EXTRACT=1)" >&2
    TMP="$(mktemp -d "${TMPDIR:-/tmp}/gnm-extract.XXXXXX")"
    RULES=()
    [ -f "$ROOT/shaderlists/$TITLE.rules.tsv" ] && RULES=(--rules "$ROOT/shaderlists/$TITLE.rules.tsv")
    if "$EXTRACT" "$GAME" "$TMP" --app "$BIN" ${RULES[@]+"${RULES[@]}"} >&2 && PACK="$(ls "$TMP"/*.pack 2>/dev/null | head -1)" && [ -n "$PACK" ]; then
        mkdir -p "$CACHE/msl"
        [ -f "$TMP/pipelines.rec" ] && [ ! -e "$CACHE/msl/pipelines.rec" ] && mv "$TMP/pipelines.rec" "$CACHE/msl/pipelines.rec"
        mv "$PACK" "$CACHE/prepare.pack"
    else
        echo "gnm-extract failed: starting without a shader list (shaders compile while you play)" >&2
    fi
    rm -rf "$TMP"
fi
cd "$BUILD"
exec "$BIN"
