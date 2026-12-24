#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Warn when a game is not the version its title is tested with (profiles/<TITLE_ID>.tested).
# Usage: scripts/check-version.sh <game-folder> [TITLE_ID]
# It only prints: the exit status is always 0, nothing is blocked. PS4_APPVER_TOOL=<file> is another bin/ps4-appver.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
GAME="${1:-}"
TITLE="${2:-}"
TOOL="${PS4_APPVER_TOOL:-$ROOT/bin/ps4-appver}"
[ -x "$TOOL" ] || { echo "game version not checked: no $TOOL (scripts/build.sh builds it)" >&2; exit 0; }
INFO="$("$TOOL" "$GAME" 2>/dev/null)" || INFO=""
VER="${INFO##* }"
[ -n "$TITLE" ] || TITLE="${INFO%% *}"
# the title id names a file: nothing but letters and digits
case "$TITLE" in *[!A-Za-z0-9]*) TITLE="" ;; esac
TESTED="$ROOT/profiles/$TITLE.tested"
if [ -z "$TITLE" ] || [ ! -f "$TESTED" ]; then
    [ -n "$INFO" ] || echo "game version not checked: no readable sce_sys/param.sfo in '$GAME'" >&2
    exit 0
fi
WANT="$(sed -n 's/^APP_VER=//p' "$TESTED")"
BUILD="$(sed -n 's/^BUILD=//p' "$TESTED")"
if [ -z "$INFO" ]; then
    echo "WARNING: the game version could not be read (sce_sys/param.sfo in '$GAME'); PS4Recomp is tested with $WANT ($BUILD). Other versions may crash. See README." >&2
elif [ "$VER" != "$WANT" ]; then
    echo "WARNING: This game is version $VER; PS4Recomp is tested with $WANT ($BUILD). Other versions may crash. See README." >&2
fi
exit 0
