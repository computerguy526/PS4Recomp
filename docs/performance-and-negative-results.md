# Performance results, and what did not work

This page gives the measured numbers of the bring-up and, just as important, the ideas that did not pay off. Use the
negative results to skip work that others already tried.

Unless a row says otherwise:

- Machine: Apple M4 Pro MacBook Pro, 24 GB, macOS 27 ("laptop"). "M6" is an Apple M6 test Mac (GPU unit tests only).
- 1080p, the title's own 30 fps mode, Metal 4 backend.
- n=1: one run, often an in-run A/B (the switch flips every few hundred frames inside one run, so both arms, the setting on and
  the setting off, see the same scene). Treat single runs as indicative, not as averages.
- "CP" is the command processor: the driver code that parses the title's GPU command buffers, on the title's own
  threads (see the [GNM lessons page](gnm-on-metal-lessons.md)).
- A "drain" is a point where the encoder waits until the GPU has finished all work queued so far.
- "Heavy scene" is a fixed indoor test spot with about 6,000 to 7,000 draws and dispatches a frame. "Works" means draws
  plus dispatches.

## 1. Where a frame goes

A heavy scene with the best settings of the time (24 fps, 41.5 ms a frame):

| Stage | ms per frame | Notes |
|---|---|---|
| Encoder thread | 41 | 29 ms CPU, 12 ms waiting for the GPU (8 drains a frame) |
| Command processor (on the title's threads) | 24 | |
| GPU busy | 20 | |

The frame is one chain that waits, not one thread that is full. Removing the waits was worth more than any parallel
work.

CP CPU time per frame in a heavy scene, from CPU samples (n=1,000 samples, about ±10 % per large row):

| Item | Share | ms |
|---|---|---|
| "Does this shader permutation fit?" (copied the whole shader description each time) | 22 % | 5.0 |
| Reading the draw's pointer chains one dword at a time | 21 % | 4.7 |
| Copies of registers and render state per draw | 17 % | 3.7 |
| Image sizes decoded again per draw | 7 % | 1.6 |
| Render state memo | 6 % | 1.4 |
| Rest | 27 % | 5.9 |

That is about 4.9 µs per draw and 1.1 µs per dispatch. A synthetic bench (M6) of the quicker checks: permutation fit
96 to 244 ns down to 23 to 128 ns, pointer chains 134 to 150 ns down to 42 to 52 ns, 0 wrong in 400,000 random cases.

## 2. Steps that paid off

| Step (switch) | Before | After | Notes |
|---|---|---|---|
| CPU-final indirect args, batched triangle expansion, one fence per frame, upload arena kept (`INDIRECT_CPU_FINAL`, `TRI_BATCH=32`, `ASYNC_NO_FENCE`, `ARENA_KEEP=96`) | | | heavy scene; a large gain, but we kept no clean before/after number for the four together |
| Metal calls on their own thread (`REPLAY=1`) | 26.9 fps, encoder CPU 24.3 ms | 29.7 fps, 19.2 ms | p95 frame gap 42.6 to 36.3 ms |
| CPU table fill (`FILL_HLE=1`, with `COMPUTE_HAZARDS=all`) | 27.5 fps, encoder 34.0 ms | 30.0 fps (cap), 20.2 ms | moving camera: 26.7 to 29.5 fps |
| Pacer hold limit | 25 to 50 fps in menus | 55 to 60 fps | see the [GNM lessons page](gnm-on-metal-lessons.md) |
| Texture cache 2,560 MB instead of 5,324 | | about 2.75 GB less memory | no visible change |
| Open only pipeline archives of real play | 3,427 MiB, 5.2 s | 81 MiB, 0.28 s | at start |
| Keep driver-made expansion shaders (`EXPANSIONS=1`) | scene-load frame 597 ms | 260 ms | |

Speed on the same scenes across three builds of one evening (frame rate from the runs' own logs, n=1 each, different
run lengths and a power-mode change in between):

| Scene (works per frame) | Build A | Build B | Build C |
|---|---|---|---|
| Opening scenes (240 to 560) | 27 to 60 fps | 58 to 61 | 54 to 61 |
| about 5,400 | 25 to 27 | 33 | 31 |
| about 6,700 | 18 to 21 | 25 to 26 | 24 to 26 |
| about 10,600 to 11,300 | 13.1 | 14.4 | 16.6 |

## 3. What limits it now

- **Volume.** In a long outdoor session (530 s, n=91 one-second windows) frame rate followed works per frame with
  r = -0.97, CP time r = -0.98, GPU time r = -0.93. Outdoor frames had about 9,800 works against 3,250 in places that hold 30 fps.
- **Frame time = CP time + about 12.5 ms** in those stretches (12.4 to 13.4 ms at 21.7 to 28.5 fps). The CP runs on the
  title's job threads, so it is on the critical path outdoors. GPU busy 32 ms at 1080p is the floor there.
- **Idle GPU.** In the heavy scene the GPU idled 7 to 8 ms a frame: the title waited 6.7 ms for compute work that sat
  behind the last frame's lighting on our single GPU queue. An async compute queue (`PS4_GNM_ASYNC_COMPUTE=1`, off) is
  the lever. It needs alias waits across queues and is untried.
- **Scene loads.** A load frame of 765 ms: 552 cached translations read and rebuilt (157 ms), 462 pipelines (37 ms),
  398 GPU texture copies. File reads were 0 in that frame: the freeze is the driver, not the title's loading.
  `PS4_GNM_GCN_AHEAD=1` reads cached translations ahead on other threads.
- **GPU work.** In a replay of the geometry half of a frame (n=1 replay, M4 Pro), culling compute kernels were 42 % of
  measured time (1,266 of 2,483 dispatches). Two-draw triangle expansion cost 3.50 ms per G-buffer pass against 1.24 ms
  for one ordinary draw on the M6 (-64 %).

## 4. What did not work (negative results)

| Idea | What happened | Verdict |
|---|---|---|
| Worker pool for encoder preparation (`PS4_GNM_PAR`) | 23.9 against 24.1 fps (heavy scene, about 25 windows per arm). CP went from 23.8 to 27.3 ms because each handed-off job woke a worker with a system call. 256,875 results compared, 0 differ. | Correct, no gain yet. The wake-up cost was later fixed in a bench (1,660 to 195 ns per handed-off job), not measured in the game. |
| Relaxed maths for shaders | G-buffer pixel shaders 19 to 27 % faster alone (M6, made-up input). A whole G-buffer pass: 3.50 to 3.49 ms. | The vertex side limits; no gain. |
| More ordering fixes (texture order, label order, store marks, quick binding) | Clean in the game, no fault fixed, no ms saved. | Off. |
| Shorter GPU drains (wait only for the last GPU work that wrote the data) | At most 1.1 to 1.3 ms of 33; the last writer is not provably the only one. | Not built. |
| Committing at pass boundaries after a drain | The large commits were one render pass each; nothing to split. | Not built. |
| Memoizing depth companions; write blocks | No measurable gain (in-run A/B). | Off. |
| De-duplicating flattened tables | No gain. | Dropped. |
| Turning off the title's GPU triangle culling with its own engine settings | Dispatches 2,658 to 1,395 a frame and CP -8.6 ms, but in one pair GPU time rose 19.6 to 24.2 ms and fps fell 25.7 to 23.3 (power mode differed). Uncapped, a later pair gave 30.2 to 31.2 fps. | Small and mixed. Apple GPUs bin every triangle, so more triangles cost. |
| Quick per-draw checks (`FAST_FIT`, `FLAT_FAST`) | -2.4 to -2.5 ms CP, no fps where the CP was not the limit. | Code review later found that the fork's normal link took a weak stand-in, so these switches were off in normal builds. Fixed in the next update; the numbers need a re-measure. |
| Answering texture-detail requests | Sharper textures, but some surfaces turned black in the first version, and peak memory rose. | Off (`PS4_GNM_LOD_STATS`). |
| Disabling the pacer (`PS4_PRESENT_PACE` unset) | The title switches between flip rates; without the pacer it is capped at 30 fps where it asks for that. | Not a way out; the pacer was fixed instead. |
| Malloc large-block cache off | Only 48 to 90 MB after 500 upload-like buffers. | Not worth it. |
| Avoiding pass breaks in lighting and post | A pass break and a depth copy each cost a few hundredths of a millisecond in a GPU micro test. Ours is estimated at 0.2 to 0.5 ms of about 9 ms (an estimate, not measured). | Nothing to win. |
| MetalFX | Spatial upscaling changes only the look; temporal was not pursued. | The title's own lower-resolution mode is the better lever (not measured). |
| Hashing new textures on other threads | 30 to 37 ms for 1.15 GB on the M6, too small to explain load freezes. | Not built. |

## 5. Corrections we had to make

These are listed because each one changed a conclusion:

- A "450 ms of texture work" in a load frame was a guess. Measurement showed half of it was the CP rebuilding
  driver-made expansion shaders.
- A GPU test suite run "with switches on" dropped the `PS4_GNM_*` variables of the caller, so it tested the defaults.
  Every earlier "suite passes with the switch" result had to be re-run.
- A scene average mixed in loading screens. Standing in the scene gave lower numbers (24.4 fps, not the average).
- The CPU table fill was first judged "wrong in 9 of 38 frames". The real problem was that its values never reached a
  draw (see the [GNM lessons page](gnm-on-metal-lessons.md)), plus a missing compute order rule.
