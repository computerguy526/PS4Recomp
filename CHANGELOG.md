# Changelog (this fork)

Releases of this fork are tagged `mac-X.Y.Z`. Upstream's own tags (`0.2.x`, `nightly-*`) are unchanged.

## mac-1.1.2 (2026-12-22)

- Tessellated effects (fire, smoke) drew almost nothing on warm starts: a draw that took a pipeline prepared before play
  ran its hull and domain stages with the bindings of the stand-in stages the pipeline was built from. The draw's own
  stages now get their buffer slots before the prepared pipeline is used; if their translation is not ready, the draw
  builds its own pipeline as on a first start (gate field `prebuilt_other_unbound`). Fresh homes were not affected.
- A tessellation pre-pass that stops early (hull stage could not be bound) now closes its dispatch batch.

## mac-1.1.1 (2026-12-21)

- Shipped shader lists (`shaderlists/<title>.guest.list`, no game code: shader keys, pipeline state, resource
  descriptors, vertex input layouts and where each program lies in the game files). A vertex input layout is plain
  fields per attribute (buffer table entry, components, offset, instance step, formats, destination register); the
  fetch shader itself is written again from it on your machine. List format version 2; older lists are refused. On the first start
  the shader reader finds every listed program in your own game files and the game prepares all of them before
  it draws. `CUSA02299` now prepares on the first start (game files 10 s, prepare 53-57 s on an M4 Pro; later starts about 5 s;
  a few rare pipelines may still be built while playing). Lists are made by the same reader from recorded sessions; every listed shader is
  translated from the record and from the game files and kept only when both come out the same.
- The shader reader reads asset archives made of a zlib table of contents and LZ4 spans.
- `scripts/play.sh`: the first-start stamp includes the shader list; a new list prepares again once.
- `CUSA02299` profile: cached shader translations of a new area are rebuilt on read-ahead threads (`PS4_GNM_GCN_AHEAD=1`, as for `CUSA08034`): the first frame of a scene change is ~15 % shorter.
- `CUSA02299` profile: the controller is read while the window is not the active app (`PS4_PAD_BACKGROUND=1`; set `PS4_PAD_BACKGROUND=0` to have it follow the focus).
- `PS4_PAD_LOG=1`: one log line per change of the buttons the game reads, timed on the same clock as the long-frame (`hitch:`) lines and the frame timeline.
- `PS4_KEY_PUMP_STRICT=1` (off by default): keyboard events pumped every 2 ms on time instead of every 8 ms (about 3 ms less key latency).

- The warm-up also creates the pipeline objects (render, compute and tessellation sets: LS, HS, mesh/render) from the
  list before play, so they are not created during play (`PS4_GNM_NO_PREBUILT=1` turns this off). `[gnm-gate]` counts
  in-frame creations (`inframe_*`) and prebuilt use (`prebuilt*`).
- `PS4_GNM_UNJITTER=<vs:count,...>` with `PS4_GNM_UNJITTER_SRC`: listed draws are drawn without the temporal-AA jitter
  (removes flicker on thin geometry); `CUSA02299` profile rows added.
- `PS4_GNM_DECAL_BIAS=<vs>:<count>[:<units>[:<slope>]]`: a depth bias toward the camera for listed decal draws (removes
  decal z-fighting); `CUSA02299` profile row added.
- `CUSA08034` uses the same runtime changes (pipeline warm-up, list format 2) but is not re-tested in this release.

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
- `CUSA02299` had no first-start shader reader in this release (fixed after it: shipped shader lists, see Unreleased).
- Background controller input stays opt-in (`PS4_PAD_BACKGROUND=1`).

## mac-1.0.0 (2026-12-12)

First fork release: Shadow of the Colossus (`CUSA08034`, US 1.00) plays at the game's 30 fps mode, with the first-start shader extractor on by default.
