# Changelog (this fork)

Releases of this fork are tagged `mac-X.Y.Z`. Upstream's own tags (`0.2.x`, `nightly-*`) are unchanged.

## mac-1.1.4 (2026-12-24)

- **Shipped shader lists extended.** `CUSA02299`: 57 shaders and 128 pipelines that later runs met are added, so the
  preparation before play covers them. `CUSA08034`: the shader and pipeline of the 8 GB mode's 1600x900 path are added
  (mac-1.1.3 compiled them during the first play session). A changed list makes an existing cache prepare the new
  entries once.
- **New opt-in words for 8 GB Macs. All are off by default and no profile sets them**, including the 8 GB mode
  profiles. To try one, put it in front of the launch command. Measured on an 8 GB M2 with `PS4_8GB=1`, one or two runs
  per setting:
  - `CUSA08034`: `PS4_GNM_NOCOPY_DEDUP=1 PS4_GNM_ARENA_CAP=1`. Without them the GPU runs out of memory after Continue
    on this Mac and the game does not get through. With them: no failed command buffers in two runs of about 5.5 minutes
    past Continue, at about 14.5 fps.
  - `CUSA08034`: `PS4_MUTEX_POLL_US=200` makes the game's idle job threads wait for a release instead of spinning.
    With the two words above: process CPU 461 % to 141 %, 13.6 to 14.7 frames a second, game speed 1.00.
  - `CUSA02299`: `PS4_GNM_TESS=auto PS4_GNM_TESS_BATCH_KERNELS=1 PS4_GNM_TESS_FIT=1`. On this Mac the mesh-shader
    tessellator fails out of memory and drops the Times Square fire and smoke; `auto` switches to the compute
    tessellator at the first failure. Failed command buffers 4,515 to 2 and the effects are drawn; median frame interval
    51-53 ms (53 ms before), 95th percentile 71-77 ms (67 ms before).
- **Diagnostics, off by default:** `PS4_GNM_OOM_PROBE=1` logs what a command buffer that failed out of memory held;
  `PS4_GNM_OOM_GUARD=1` reacts to such failures.
- **Exit after a crash** now ends after the renderer's exit handlers, without running static destructors
  (`PS4_GNM_EXIT_HOLD=0` turns off the wait for the encoder).
- **Known limit:** `CUSA02299`: in the empty-cache check for this release, the preparation compiled nothing while playing,
  but the next session compiled 2 render pipelines during play (1 draw skipped).
- No game content is included.

## mac-1.1.3 (2026-12-22)

- **Experimental 8 GB mode, off by default.** `PS4_8GB=1 ./scripts/play.sh <TITLE_ID> build` adds the settings of
  `profiles/8gb/<TITLE_ID>.env` (both titles have one) on top of the title profile; a variable you set yourself still
  wins, and `--dry-run` marks them `(8 GB mode)`. It trades some picture detail for memory: a smaller GPU budget and
  texture cache, large block-compressed textures without their top mip level, textures evicted from the cache kept as
  purgeable memory (macOS can take them back instead of swapping), the MetalFX output at the game's own resolution
  instead of 4K, and for `CUSA08034` the game's own 1600x900 mode. On a Mac with 8 GB or less `scripts/play.sh` prints a
  hint (`PS4_8GB=0` hides it); the mode is never turned on by itself.
- **How it was measured:** on a 24 GB M4 Pro with a memory-limited simulator (a helper process holds the rest of the
  memory locked, so about 4.5 GB is left for the game), **not on a real 8 GB Mac**. Single runs per setting. Under that
  limit, without the mode 7-10 % (`CUSA02299`) and 22 % (`CUSA08034`) of frames were late, with heavy swapping; with it
  1-3 % and 1-4 %, with peak footprints of about 6.6 GB (`CUSA02299`) and 6.4 GB (`CUSA08034`) and little or no
  swapping. A real 8 GB Mac also has a smaller GPU working-set limit and fewer GPU cores, which the simulator does not
  reproduce, so expect it to be slower than these numbers.
- **Known limit:** with the mode on, the first play session of `CUSA08034` after preparation compiles 2 shaders once
  (its 1600x900 path is not in the shipped list yet); later sessions compile nothing.
- New runtime words used by the mode (all off unless `PS4_LOW_MEMORY` or set by hand): `PS4_GNM_TEX_VOLATILE`,
  `PS4_GNM_STAGING_IDLE_S` (idle upload buffers given back; 10 s with `PS4_LOW_MEMORY`), `PS4_GNM_WINDOW_MB`,
  `PS4_GNM_PSO_BULK=2` (pipeline-archive files kept closed), `PS4_GNM_HEAP_RELIEF`; under `PS4_LOW_MEMORY` the GPU
  budget and texture cache words of a profile are capped by the preset, so a profile's larger texture cache no longer
  undoes the low-memory mode (`PS4_LOW_MEMORY_KEEP_WORDS=1`: old rule).
  Measured to give nothing on these titles and left off: `PS4_GNM_PSO_IDLE_S`, `PS4_GUEST_DISCARD`; `PS4_GNM_TEMPLATE_LAZY`
  is available but not part of the mode.
- Preparation with closed archive files: pipelines that only a closed archive file holds are made from that file
  (opened once per file) instead of being compiled and archived a second time at every start (one title took 49 s
  instead of 5 s to start, and its cache grew each time). Now a second start adds no duplicate archive files and makes
  its pipelines from the closed files in 0.4-2.4 s. Default mode does not keep files closed and is unchanged.
- First start of `CUSA08034`: the preparation before play replays the recorded shaders on a freshly started process,
  where the game's memory is not mapped yet, so one program with an open texture table was prepared for other table
  entries than the game uses and was translated again on the first route (3 compiles while playing, a 0.6 s hitch).
  `PS4_GNM_NO_ADDRESS_CHECK=1` (set in the `CUSA08034` profile only) reads such entries as they are, in the preparation
  and in play. The profile changed, so an existing `CUSA08034` cache prepares again once (a few minutes).
- Default mode (no `PS4_8GB`) on a 24 GB Mac: first start, preparation time, frame pacing, pictures and shader compiles
  while playing measured equal to mac-1.1.2 (apart from the `CUSA08034` first-start fix above).
- No game content is included.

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
