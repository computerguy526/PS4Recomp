#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Start a built game with the settings of its title profile.
#
# Usage: scripts/play.sh <TITLE_ID> <build-dir> [--dry-run | --prepare-state | --prepare-only]
#   <build-dir> is the -o folder of `ps4-recomp build` (it holds ps4_app).
#   profiles/<TITLE_ID>.env is read; a variable already set in your shell wins.
#   --dry-run prints the settings and starts nothing.
#   --prepare-state prints what the first-start step below would do now: needed (never done), changed (done
#   with another tool, profile, rules or list: done again), current (nothing) or off; starts nothing.
#   --prepare-only does that step if it is due and starts nothing (timed test runs: keep its minutes out of them).
#   PS4_8GB=1 adds the experimental 8 GB mode of the title (profiles/8gb/<TITLE_ID>.env), off by default.
#
# First start of a title (on by default): bin/gnm-extract, built by scripts/build.sh, reads the title's shaders out of
# its own game files once (a few minutes) into ~/Library/Caches/PS4Recomp/<TITLE>/: the shaders and pipelines of
# shaderlists/<TITLE>.guest.list (the list of what play met, without any game bytes) as guest.rec, and, with
# shaderlists/<TITLE>.rules.tsv, a prediction of the others as prepare.pack and msl/pipelines.rec. The game then compiles
# them before it draws, behind the progress card in its window. Later starts are fast. Nothing of this leaves the
# machine, and no game data is shipped.
# gnm-extract translates with the profile's settings (exported above it), as the game does.
#   The game folder is PS4_APP_DIR, else the one the build was made from (read from <build-dir>/main.c).
#   PS4_NO_FIRST_RUN_EXTRACT=1  skip it     PS4_GNM_EXTRACT=<file>  another gnm-extract
set -euo pipefail

if [ $# -lt 2 ]; then
    sed -n '4,10p' "$0"
    exit 2
fi
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TITLE="$1"
BUILD="$2"
# an absolute path: the game starts inside the build folder, so a relative one would be resolved twice
[ -d "$BUILD" ] && BUILD="$(cd "$BUILD" && pwd)"
DRY="${3:-}"
PROFILE="$ROOT/profiles/$TITLE.env"
[ -f "$PROFILE" ] || { echo "no profile for $TITLE (profiles/$TITLE.env)" >&2; exit 1; }

SETTINGS=()
# 8 GB mode (experimental, off by default): PS4_8GB=1 reads profiles/8gb/<TITLE_ID>.env before the profile, so its
# values replace the profile's (a variable you set yourself still wins). It trades some picture detail for memory.
# On a Mac with 8 GB or less a hint is printed; the mode is never turned on by itself.
LOWMEM_PROFILE="$ROOT/profiles/8gb/$TITLE.env"
LOWMEM_NAMES=" "
if [ "${PS4_8GB:-0}" = 1 ]; then
    if [ -f "$LOWMEM_PROFILE" ]; then
        echo "8 GB mode (experimental): settings of profiles/8gb/$TITLE.env" >&2
        while IFS= read -r line; do
            case "$line" in '' | '#'*) continue ;; esac
            name="${line%%=*}"
            value="${line#*=}"
            if [ -z "${!name+x}" ]; then
                export "$name=$value"
                LOWMEM_NAMES="$LOWMEM_NAMES$name "
                SETTINGS+=("$name=$value (8 GB mode)")
            fi
        done <"$LOWMEM_PROFILE"
    else
        echo "PS4_8GB=1: no 8 GB settings for $TITLE (profiles/8gb/$TITLE.env); starting with the usual settings" >&2
    fi
elif [ -f "$LOWMEM_PROFILE" ] && [ -z "${PS4_8GB+x}" ]; then
    MEM="${PS4_HOST_MEMSIZE:-$(sysctl -n hw.memsize 2>/dev/null || echo 0)}"
    case "$MEM" in '' | *[!0-9]*) MEM=0 ;; esac
    if [ "$MEM" -gt 0 ] && [ "$MEM" -le $((8 * 1024 * 1024 * 1024)) ]; then
        echo "This Mac has $((MEM / 1024 / 1024 / 1024)) GB of memory: if the game stutters or swaps, try the experimental 8 GB mode:" >&2
        echo "  PS4_8GB=1 scripts/play.sh $TITLE <build-dir>   (PS4_8GB=0 hides this hint)" >&2
    fi
fi
while IFS= read -r line; do
    case "$line" in '' | '#'*) continue ;; esac
    name="${line%%=*}"
    value="${line#*=}"
    if [ -z "${!name+x}" ]; then
        export "$name=$value"
        SETTINGS+=("$name=$value")
    else
        case "$LOWMEM_NAMES" in *" $name "*) ;; *) SETTINGS+=("$name=${!name} (yours)") ;; esac
    fi
done <"$PROFILE"

# PS4_GAME_FPS=auto (the profile's default): the game's own 60 fps mode on a Mac with enough GPU cores (PS4_GAME_FPS_AUTO_MIN_CORES,
# default 32: Max and Ultra chips), the 30 fps mode elsewhere. PS4_GAME_FPS=30 or 60 set by you is used as it is.
# PS4_GPU_CORES=<n> replaces the detection. The frame pacing word stays the profile's: it follows the flip rate the game asks for.
gpu_cores() {
    local n=""
    if [ -n "${PS4_GPU_CORES:-}" ]; then n="$PS4_GPU_CORES"
    elif command -v ioreg >/dev/null 2>&1; then
        n="$(ioreg -rc AGXAccelerator 2>/dev/null | sed -n 's/.*"gpu-core-count" = \([0-9][0-9]*\).*/\1/p' | head -1)"
    fi
    if [ -z "$n" ] && command -v system_profiler >/dev/null 2>&1; then
        n="$(system_profiler SPDisplaysDataType 2>/dev/null | sed -n 's/.*Total Number of Cores: \([0-9][0-9]*\).*/\1/p' | head -1)"
    fi
    case "$n" in '' | *[!0-9]*) n="" ;; esac
    echo "$n"
}
if [ "${PS4_GAME_FPS:-}" = auto ]; then
    MINC="${PS4_GAME_FPS_AUTO_MIN_CORES:-32}"
    case "$MINC" in '' | *[!0-9]*) MINC=32 ;; esac
    CORES="$(gpu_cores)"
    if [ -z "$CORES" ]; then
        export PS4_GAME_FPS=30
        AUTO_MSG="PS4_GAME_FPS=auto: GPU core count unknown, using the game's 30 fps mode"
    elif [ "$CORES" -ge "$MINC" ]; then
        export PS4_GAME_FPS=60
        AUTO_MSG="PS4_GAME_FPS=auto: $CORES GPU cores (>= $MINC), using the game's 60 fps mode"
    else
        export PS4_GAME_FPS=30
        AUTO_MSG="PS4_GAME_FPS=auto: $CORES GPU cores (< $MINC), using the game's 30 fps mode"
    fi
    echo "$AUTO_MSG" >&2
    for i in "${!SETTINGS[@]}"; do
        case "${SETTINGS[$i]}" in "PS4_GAME_FPS=auto") SETTINGS[$i]="PS4_GAME_FPS=$PS4_GAME_FPS (auto)" ;; esac
    done
fi
# the 60 fps mode keeps the game's physics at the speed of the frames really reached
if [ "${PS4_GAME_FPS:-}" = 60 ] && [ -z "${PS4_GAME_FPS_STEP+x}" ]; then
    export PS4_GAME_FPS_STEP=real
    SETTINGS+=("PS4_GAME_FPS_STEP=real")
fi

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
# warns, never blocks, when the game is not the version the title is tested with
[ -z "$GAME" ] || "$ROOT/scripts/check-version.sh" "$GAME" "$TITLE" || true
# What the pack was made with (the tool, the title's settings, its rules): a pack made by another one is made again, so
# that an update of the fork reaches the shaders prepared before play. The pipelines of the new list are added to the
# ones the game recorded (the game skips a pipeline listed twice).
RULES_FILE="$ROOT/shaderlists/$TITLE.rules.tsv"
LIST_FILE="$ROOT/shaderlists/$TITLE.guest.list"
STAMP=""
# the stamp leaves out the profile's last section (from "the game's own 60 fps mode" on): it does not change the shaders
PROFILE_PREP="$(mktemp "${TMPDIR:-/tmp}/play-profile.XXXXXX")"
sed "/^# --- the game's own 60 fps mode/,\$d" "$PROFILE" >"$PROFILE_PREP"
[ -x "$EXTRACT" ] && STAMP="$(cat "$EXTRACT" "$PROFILE_PREP" "$([ -f "$RULES_FILE" ] && echo "$RULES_FILE" || echo /dev/null)" \
    "$([ -f "$LIST_FILE" ] && echo "$LIST_FILE" || echo /dev/null)" | shasum -a 256 | cut -c1-16)"
# done once per stamp: prepare.stamp is written when the shaders of this tool, profile, rules and list are in the cache
STALE=0
{ [ -e "$CACHE/prepare.pack" ] || [ -e "$CACHE/prepare.stamp" ]; } && [ "$(cat "$CACHE/prepare.stamp" 2>/dev/null)" != "$STAMP" ] && STALE=1
DUE=0
[ -x "$EXTRACT" ] && [ -d "$GAME" ] && [ "${PS4_NO_FIRST_RUN_EXTRACT:-}" != 1 ] && { [ ! -e "$CACHE/prepare.stamp" ] || [ "$STALE" = 1 ]; } && DUE=1
if [ "$DRY" = "--prepare-state" ]; then
    rm -f "$PROFILE_PREP"
    if [ "$DUE" = 0 ]; then { [ -x "$EXTRACT" ] && [ -d "$GAME" ] && [ "${PS4_NO_FIRST_RUN_EXTRACT:-}" != 1 ]; } && echo current || echo off
    elif [ "$STALE" = 1 ]; then echo changed
    else echo needed; fi
    exit 0
fi
if [ "$DUE" = 1 ]; then
    if [ "$STALE" = 1 ]; then
        echo "The shader preparation changed since your last start: the game prepares its shaders again (a few minutes)." >&2
    else
        echo "First start: the game prepares its shaders from your own game files ($GAME)." >&2
        echo "It takes a few minutes, once; later starts are fast. (Skip it: PS4_NO_FIRST_RUN_EXTRACT=1)" >&2
    fi
    TMP="$(mktemp -d "${TMPDIR:-/tmp}/gnm-extract.XXXXXX")"
    RULES=()
    [ -f "$RULES_FILE" ] && RULES=(--rules "$RULES_FILE")
    [ -f "$LIST_FILE" ] && RULES+=(--guest-list "$LIST_FILE")
    if "$EXTRACT" "$GAME" "$TMP" --app "$BIN" ${RULES[@]+"${RULES[@]}"} >&2 && { [ -f "$TMP/guest.rec" ] || ls "$TMP"/*.pack >/dev/null 2>&1; }; then
        mkdir -p "$CACHE/msl"
        # the list's record joins the one play writes (records are appended; the game reads each shader once)
        [ -f "$TMP/guest.rec" ] && cat "$TMP/guest.rec" >> "$CACHE/guest.rec"
        PACK="$(ls "$TMP"/*.pack 2>/dev/null | head -1 || true)"
        if [ -n "$PACK" ]; then
            if [ -f "$TMP/pipelines.rec" ]; then
                if [ -e "$CACHE/msl/pipelines.rec" ]; then cat "$TMP/pipelines.rec" >> "$CACHE/msl/pipelines.rec"
                else mv "$TMP/pipelines.rec" "$CACHE/msl/pipelines.rec"; fi
            fi
            mv "$PACK" "$CACHE/prepare.pack"
        fi
        printf '%s' "$STAMP" > "$CACHE/prepare.stamp"
    else
        echo "gnm-extract failed: starting without a shader list (shaders compile while you play)" >&2
    fi
    rm -rf "$TMP"
fi
rm -f "$PROFILE_PREP"
[ "$DRY" = "--prepare-only" ] && exit 0
cd "$BUILD"
exec "$BIN"
