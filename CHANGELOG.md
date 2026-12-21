# Changelog (this fork)

Releases of this fork are tagged `mac-X.Y.Z`. Upstream's own tags (`0.2.x`, `nightly-*`) are unchanged.

## mac-1.1.0 (2026-12-21)

Second title: `CUSA02299` (base 1.00 + update 1.18) is **Playable**. Shadow of the Colossus (`CUSA08034`) is re-tested and unchanged.

- Tessellation on Metal: off-chip tessellation sets, tessellation set job keys.
- Compressed (packed) shader reflection arrays.
- GPU clock: `s_memtime` and GPU timer labels.
- NaN sample coordinates read as 0, as on the console (`PS4_GNM_NAN_COORDS=1`, off by default; on in the `CUSA02299` profile). Fixes a camera-locked light/dark line on roads.
- Shader cache: GCN cache marker, audit and flush on quit, so a warm cache stays complete.
- CPU tables, update-over-base folder merge (`scripts/build-game.sh`).
- Profile `profiles/CUSA02299.env`: 30 fps lock, MetalFX upscale 1920x1080 -> 3840x2160.
- Docs: [docs/open-world-title-lessons.md](docs/open-world-title-lessons.md), README benchmarks for both titles.

Upgrade notes:

- The shader cache format changes (version 23): every title prepares its shaders once more on the first start after the update.
- `CUSA02299` has no first-start shader reader yet: the first session compiles shaders while you play (short hitches, once per shader).
- Background controller input stays opt-in (`PS4_PAD_BACKGROUND=1`).

## mac-1.0.0 (2026-12-12)

First fork release: Shadow of the Colossus (`CUSA08034`, US 1.00) plays at the game's 30 fps mode, with the first-start shader extractor on by default.
