#!/bin/bash
# Test of scripts/play.sh --prepare-state / --prepare-only (fake tree: a gnm-extract and a ps4_app that only leave marks).
# Why: a timed test run started right after a build re-did the first-start shader preparation inside its time
# limit (box8 12-25: ~155 s of gnm-extract left the game ~30 s, killed mid save load, read as a "load freeze").
# The harness asks --prepare-state and runs --prepare-only before the timed run.
# PLAY=<file>: test another play.sh (failing-first / mutation check).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PLAY="${PLAY:-$ROOT/scripts/play.sh}"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
mkdir -p "$T/rt/scripts" "$T/rt/profiles" "$T/rt/bin" "$T/rt/shaderlists" "$T/build" "$T/game" "$T/home"
cp "$PLAY" "$T/rt/scripts/play.sh"
printf 'PS4_TEST_WORD=1\n# --- the game'"'"'s own 60 fps mode\nPS4_GAME_FPS=30\n' > "$T/rt/profiles/CUSA00001.env"
cat > "$T/rt/bin/gnm-extract" <<'X'
#!/bin/bash
# fake: <game> <out> --app <bin> ...: one record, counted
echo x >> "$MARKS/extract"
printf 'rec' > "$2/guest.rec"
X
cat > "$T/build/ps4_app" <<'X'
#!/bin/bash
echo x >> "$MARKS/game"
X
chmod +x "$T/rt/bin/gnm-extract" "$T/build/ps4_app"
export MARKS="$T/marks"; mkdir -p "$MARKS"
fails=0
check() { if eval "$1"; then :; else echo "FAIL: $1 ($2)"; fails=$((fails + 1)); fi; }
n() { [ -f "$MARKS/$1" ] && wc -l < "$MARKS/$1" | tr -d ' ' || echo 0; }
play() { env -i PATH="$PATH" HOME="$T/home" MARKS="$MARKS" PS4_APP_DIR="$T/game" PS4_8GB=0 TMPDIR="$T" ${EXTRA:-} \
           bash "$T/rt/scripts/play.sh" CUSA00001 "$T/build" "$@"; }

s=$(play --prepare-state 2>/dev/null); check '[ "$s" = needed ]' "fresh home: state $s"
check '[ "$(n extract)" = 0 ] && [ "$(n game)" = 0 ]' "the state starts nothing"
play --prepare-only >/dev/null 2>&1
check '[ "$(n extract)" = 1 ]' "prepare-only extracts once: $(n extract)"
check '[ "$(n game)" = 0 ]' "prepare-only does not start the game: $(n game)"
s=$(play --prepare-state 2>/dev/null); check '[ "$s" = current ]' "after it: state $s"
play --prepare-only >/dev/null 2>&1
check '[ "$(n extract)" = 1 ] && [ "$(n game)" = 0 ]' "nothing due: nothing done ($(n extract)/$(n game))"
# a new tool (a build): changed, done again by prepare-only, then the play start does no extraction
echo "# v2" >> "$T/rt/bin/gnm-extract"
s=$(play --prepare-state 2>/dev/null); check '[ "$s" = changed ]' "new gnm-extract: state $s"
play --prepare-only >/dev/null 2>&1
check '[ "$(n extract)" = 2 ] && [ "$(n game)" = 0 ]' "changed: extracted again, no game ($(n extract)/$(n game))"
play >/dev/null 2>&1
check '[ "$(n extract)" = 2 ] && [ "$(n game)" = 1 ]' "the timed start only starts the game ($(n extract)/$(n game))"
# the profile's last section does not count; its first does
echo "PS4_GAME_FPS_STEP=real" >> "$T/rt/profiles/CUSA00001.env"
s=$(play --prepare-state 2>/dev/null); check '[ "$s" = current ]' "last profile section edited: state $s"
sed -i '' 's/PS4_TEST_WORD=1/PS4_TEST_WORD=2/' "$T/rt/profiles/CUSA00001.env"
s=$(play --prepare-state 2>/dev/null); check '[ "$s" = changed ]' "first profile section edited: state $s"
s=$(EXTRA=PS4_NO_FIRST_RUN_EXTRACT=1 play --prepare-state 2>/dev/null); check '[ "$s" = off ]' "skipped by the user: state $s"
# dry run unchanged: settings only
s=$(play --dry-run 2>/dev/null | head -1); check '[ "$s" = "PS4_TEST_WORD=2" ]' "dry run prints settings: $s"
check '[ "$(n game)" = 1 ]' "no game from the queries ($(n game))"
[ "$fails" = 0 ] && echo "play_prepare_unit: PASS" || { echo "play_prepare_unit: $fails FAILED"; exit 1; }
