# Changelog (this fork)

Releases of this fork are tagged `mac-X.Y.Z`. Upstream's own tags (`0.2.x`, `nightly-*`) are unchanged.

## mac-1.1.7 (2026-12-27)

- **Frame generation (experimental, off by default): `PS4_FRAMEGEN=1`.** For Macs that cannot hold a title's 30 fps cap (an
  8 GB M1/M2 in 8 GB mode), the presenter shows a generated picture for a display period the next real frame would miss, so
  the screen gets a steady 30 pictures a second (`PS4_FRAMEGEN_TARGET`, default 30; 0 = a generated picture in every slow
  frame). The motion is estimated from the shown pictures (a PS4 title gives the presenter no motion vectors or depth) and
  MetalFX frame interpolation makes the picture halfway between two real frames. The game itself is unchanged: it renders,
  flips and keeps its game time exactly as before. Needs macOS 26 or later; `PS4_FRAMEGEN_LINES=540` is the cheaper setting
  for M1/M2 (about 4 ms of GPU time per real frame on an M2, 33 MiB). Costs up to one display period of latency while
  generation is on; moving HUD parts can smear. 8 GB M2, 8 GB mode, `CUSA02299`: 22.2 real/s shown as 29.9/s, present
  interval p50 and p95 33.3 ms (off: p50 50 ms, p95 66.7 ms), real play fps 20.9 vs 22.2 off (one run each: it smooths
  what is shown, the game itself runs slightly slower; off by default for that reason); `CUSA08034` (free mode): 34-35 shown/s
  from 17-17.4 real (off 18.2). Details, settings and tests: docs/frame-generation.md.

## mac-1.1.6 (2026-12-26)

- **8 GB Macs: no more kernel panics from the GPU driver's wired limit.** On an 8 GB M2, 3 of 230 test runs ended in a kernel
  panic; all 3 were among the 59 runs that reached the macOS GPU driver's wired limit with out-of-memory command buffers. The
  renderer now stays clear of what triggered it (details: docs/running-on-apple-silicon.md, "8 GB Macs and the GPU driver's wired
  limit"):
  - residency sets changed in the order the driver expects, on every Mac (`PS4_GNM_RES_SAFE`, `PS4_GNM_RES_FRAME_COMMIT`);
  - on quit and after a crash no more GPU work is committed and the work in flight is waited for (`PS4_GNM_EXIT_QUIESCE`);
  - in low-memory mode: a hard cap under the driver's limit (`PS4_GNM_HARD_CAP_MB`), the out-of-memory guard on with a
    back-off (`PS4_GNM_OOM_GUARD`, `PS4_GNM_OOM_BACKOFF_MS`), guest windows kept instead of re-made every second
    (`PS4_GNM_WINDOW_REUSE`), and 512 KiB windows for small ranges in both 8 GB profiles (`PS4_GNM_WINDOW_KB=512`).
  8 GB M2, 8 GB mode, 24 runs on this line: 0 out-of-memory command buffers, 0 panics.
- **8 GB mode, `CUSA02299`: the driver's slow state is gone.** On the 8 GB M2 the driver's reclaim loop started below the cap in
  4 of 6 runs of the first 1.1.6 build (3 of 3 on the stock settings of the follow-up test). The 8 GB profile now sets
  `PS4_GNM_RES_TRIM=60` (textures idle for 60 frames leave the residency sets, put back when used again; the removal follows
  the same safe commit order). Same build, same machine: 6 of 6 runs in the fast state (21.3-22.3 play fps), final build
  4 of 4 (21.1-24.1). `CUSA08034` is unchanged by it (no trim in its profile): 3 of 3 fast, 23.6-24.1 play fps (1.1.5: 23.5-23.7).

## mac-1.1.5 (2026-12-25)

- **8 GB mode (`PS4_8GB=1`, still off by default), `CUSA02299`:**
  - **1280x720 dynamic-resolution floor, colours correct now** (`PS4_GUEST_PATCH=drs720`, on in the 8 GB profile). The
    game's reduced level is 1280x720 instead of 1664x936. A 7th site lowers the game's own width threshold for temporal
    upsampling (1600 to 1024), so the 720 level takes the same path as the stock level; without it, red and blue were
    swapped (the reason it was off in mac-1.1.4). 8 GB M2, one run each: GPU 37.2 vs 38.9 ms a frame while the reduced
    level is on, play 21.3 vs 20.7 fps. Small gain; the picture check passed (frames at 105 and 155 s).
  - **Compute pipelines built for 512 threads per threadgroup on M1/M2** (`PS4_GNM_CS_THREADS=512`; acts only on GPUs
    without Dynamic Caching, M3 and later build as before). Same code, same results. 8 GB M2, fight scene, one run each:
    deferred-lighting kernel 13.0-13.5 to 10.6-10.9 ms, 17.0-17.3 to 18.1-18.5 fps.
  - **Real per-lane loops in split wave64 kernels** (`PS4_GNM_WAVE_LOOPS=1`): barriers only where a branch touches
    shared memory. 8 GB M2: lighting kernel 10.7-10.9 to 8.3-8.6 ms, GPU time inside encoders about 3 ms a frame lower;
    13 dispatches checked on a real frame's own inputs, 0 texels differ. M4 Pro (word set by hand, default
    mode): GPU 17.4 to 16.1 ms a frame, 30 fps cap held either way.
- **8 GB mode, both titles: faster draw setup** (`PS4_GNM_FAST_FIT=1 PS4_GNM_FLAT_FAST=2`): the permutation lookup of a
  draw first asks whether the program's last permutation still fits, and simple flattened user-data tables are read
  directly. Every quick answer was checked against the full lookup over a run (CUSA02299 6.4 M fits, CUSA08034 20.4 M),
  0 different. 8 GB M2: command processor 16.4 to 14.4 ms a frame (CUSA02299), 30.2 to 26.5 ms (CUSA08034).
- **Fixes:**
  - Mesh tessellation on M1/M2 failed with "Insufficient Memory" (and fell back to the compute tessellator, or reset
    the GPU): the object stage wrote its per-patch scratch behind the mesh threadgroup entries of the payload. It now
    writes it in front on GPU family Apple7 without Apple9 (`PS4_GNM_MESH_PAYLOAD`, default `auto`; `back` = old layout,
    `front` = new layout everywhere). M3 and later are unchanged. 8 GB M2, `CUSA02299`: 0 failed command buffers in two
    runs; outputs bit-identical to the old layout (unit test).
  - The depth guest-write tracker forgot released depth textures only at release: a texture the cache had already
    dropped could still be copied into. It now forgets them when the cache drops them.
- **Stall watchdog, on by default** (`PS4_STALL_WATCHDOG`, 10000 ms; 0 = off): when no frame comes for 10 s, one log
  line names the waits the stuck threads are in, plus every host thread's stack. Laptop runs with it on and off:
  same frame times.
- **Game version warning:** `play.sh` and `build-game.sh` warn when the game is not the tested version (`APP_VER` from
  `param.sfo`, tested versions in `profiles/<TITLE_ID>.tested`); crash reports name the title id and `APP_VER`.
- **`scripts/play.sh --prepare-state | --prepare-only`:** says whether the first-start shader step is due, or does it
  and starts nothing.
- **Shipped shader list `CUSA02299`** extended with what 8 GB M2 runs met (2,220 shaders, 4,282 pipelines). A changed
  list or profile makes an existing cache prepare the new entries once (both titles this time).
- **New words, off by default:** `PS4_GNM_HAZARD_POOL` (+ `_CHECK`), `PS4_GNM_WATCH` (diagnosis), `PS4_GNM_MESH_PAYLOAD` (above).
- **Release checks** (empty cache, player path, this build, M4 Pro): both titles, default and 8 GB
  mode: the preparation before play reaches 100 %, and the play session after it has 0 live compiles, 0 skipped
  draws, 0 pipelines made in a frame and 0 failed command buffers. On the 8 GB M2 (8 GB mode): `CUSA02299` first
  start prepares to 100 % with 0 live compiles (mac-1.1.4: 4), two route runs with 0 live compiles, 0 failed command
  buffers and 0 GPU faults; `CUSA08034` two route runs the same, 18.1-18.3 fps in the shrine.
- **Speed vs mac-1.1.4** (M4 Pro, same route, 30 fps cap, judged by GPU / command-processor time and present gaps):
  one run per build and mode:
  - `CUSA02299`: GPU 16.7 to 16.0 ms a frame, command processor 9.3 to 8.1 ms; 8 GB mode GPU 17.8 to 16.6 ms,
    command processor 10.6 to 8.6 ms.
  - `CUSA08034`: unchanged (GPU 22.1 vs 22.3 ms, command processor 18.5 vs 18.6 ms); 8 GB mode command processor
    21.5 to 18.3 ms, GPU 18.1 to 17.9 ms, 28.2 to 28.8 fps.
- **Known limits:** 8 GB M2 runs can still fall into a slow state (about 11-13 fps) that comes from the macOS GPU
  driver's wired-memory collector; not fixed in this release.
  Both `CUSA02299` route runs on the 8 GB M2 of the release check were in that state (19.8 and 20.7 fps).

## mac-1.1.4 (2026-12-24)

- **`CUSA08034`: 30 fps cap in the default profile** (`PS4_FLIP_RATE_MIN=1`).
- **8 GB mode (`PS4_8GB=1`, still off by default) gets profile settings for both titles.** Measured on an 8 GB M2,
  one or two runs per setting:
  - `CUSA08034`: `PS4_GNM_NOCOPY_DEDUP=1 PS4_GNM_ARENA_CAP=1 PS4_MUTEX_POLL_US=200`, the 30 fps cap and the new
    `PS4_GAME_RES=720` (below). Without the first two the GPU ran out of memory after Continue on this Mac; with them,
    0 failed command buffers in two runs of about 5.5 minutes past Continue. `PS4_MUTEX_POLL_US=200` makes the game's
    idle job threads wait for a release instead of spinning (process CPU 461 % to 141 %, game speed 1.00).
  - `CUSA08034`: **1280x720 render** (`PS4_GAME_RES=720`): the game's own 900p set is made at 1280x720 (checked: the
    code and its size table must match exactly, else nothing is written). HUD and UI stay at 1080p; the game's last draw
    scales the scene. In the shrine: 15.1-15.4 to 17.5-17.7 fps, GPU 55 to 46 ms a frame (one run each).
  - `CUSA02299`: `PS4_GNM_TESS=auto PS4_GNM_TESS_BATCH_KERNELS=1 PS4_GNM_TESS_FIT=1`. The mesh-shader tessellator runs
    out of memory on this Mac and dropped the Times Square fire and smoke; `auto` switches to the compute tessellator at
    the first such failure (that one or two command buffers fail is expected), and the effects are drawn.
  - **Out-of-memory fix for low-memory mode:** idle times now follow an activity clock, so a long frame (a scene load,
    a live compile) no longer makes every no-copy window look idle at once (`PS4_GNM_IDLE_STALL_MS`, 250 ms in
    low-memory mode, 0 = old behaviour elsewhere). This is what made `CUSA08034` fail out of memory in 8 GB mode.
- **`PS4_GNM_TESS_MULTI`** (compute tessellator only): the count / offsets / emit kernels of a batch run as 3 dispatches
  instead of 3 per draw. Outputs byte-identical (unit test + one real frame). 8 GB M2: encoder CPU 5 to 8 ms a frame
  lower; frame rate unchanged where the GPU is the limit.
  On in the title profile (it acts only when the compute tessellator runs, so in 8 GB mode after the switch):
  three 8 GB M2 runs of this build ran 528,000-579,000 tessellated draws through it each, with no GPU fault.
- **Fixes:**
  - GPU page faults on 8 GB Macs: a Metal 4 argument-table slot could keep the id of a texture that had been freed;
    each slot now keeps its texture alive until the slot is rebound.
  - A recorded tessellation pipeline is now used by every draw that needs it; before, a second draw built its own
    copy during a frame (the stutter the release check saw in 8 GB mode).
  - A render target's alias copy now gets one view per texture swizzle (it reused the first one's).
- **Shipped shader lists extended.** `CUSA02299`: shaders and pipelines met by later runs on the laptop and the 8 GB
  M2 (now 2,216 shaders, 4,275 pipelines). `CUSA08034`: the shader and pipeline of the 8 GB mode's smaller path. A
  changed list makes an existing cache prepare the new entries once.
- **New words, off by default:** `PS4_GAME_RES=720` (above); gated patches (`ps4-recomp build --gated-patches`,
  `PS4_GUEST_PATCH=<name>`): an instruction replacement chosen at start, listed as guest address + hash of the original
  instruction + new value (no game bytes); `PS4_GNM_SCENE_SIZE=1`, `PS4_GNM_TESS_DUMP`, `PS4_GNM_TESS_CHECK=1`,
  `PS4_GNM_OOM_PROBE=1`, `PS4_GNM_OOM_GUARD=1`, `PS4_GNM_EVICT_LOG=1` (diagnostics).
- **Exit after a crash** now ends after the renderer's exit handlers, without running static destructors.
- **Release checks** (empty cache, player path, this build): both titles, default and 8 GB mode: the
  preparation before play reaches 100 %, and the play session after it has 0 live compiles, 0 skipped draws, 0
  pipelines made in a frame and 0 failed command buffers. On the 8 GB M2 (three `CUSA02299` runs in 8 GB mode): 0 GPU
  faults; the only failed command buffers were the one or two expected at `auto`'s switch to the compute tessellator.
- **Known limits:** `CUSA02299` 8 GB mode: a 1280x720 dynamic-resolution floor exists (`PS4_GUEST_PATCH=drs720`) but is
  **not** turned on: with it, some reds render blue.
  `CUSA02299` 8 GB mode on an 8 GB M2: routes that go further than our test route can still meet a few shaders that
  are not in the shipped list yet (the first-start run of this check compiled 4 while playing and skipped 2 draws meanwhile; they are cached after that).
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
