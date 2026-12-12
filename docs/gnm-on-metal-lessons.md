# GNM on Metal: lessons from a title bring-up

This page collects what we learned making the GNM driver (`pkg/runtime/modules/libSceGnmDriver`) run a large PS4
title correctly on Metal. It is written as general lessons: the same problems will show up in other titles.

Machines: "laptop" is an Apple M4 Pro MacBook Pro, 24 GB, macOS 27. "M6" is an Apple M6 test Mac used for GPU unit
tests. "n" is the number of runs or samples. Most switches named here are off by default; a title profile in
`profiles/` turns on the ones that title needs.

## 1. How the driver is organised (as of this version)

- **Command processor (CP).** There is no CP thread of its own. The PM4 packets are parsed on whichever guest thread
  calls `sceGnmSubmitCommandBuffers`, usually the title's job workers. So CP time is on the title's critical path.
- **Encoder thread.** The CP queues draw and dispatch jobs. One encoder thread turns them into Metal commands.
- **Replay thread** (`PS4_GNM_REPLAY=1`, `ps4_gnm_backend_replay.h`). The Metal 4 calls themselves run on a third thread.
  The encoder keeps every decision (hazards, pending writes, upload arena, texture cache); each backend call becomes a
  command in a ring and the replay thread makes the calls in the same order. Laptop, n=1 in-run A/B: encoder CPU 24.3
  to 19.2 ms a frame, 26.9 to 29.7 fps (30 fps cap), 135,346 commits compared with the direct path, 0 differ.
- **Labels, end-of-pipe (EOP) interrupts and flips** complete only after the GPU has finished the work before them (`AfterGpu`). A
  title never sees "done" too early through these paths.

## 2. Pacing and video out

### A pacer that holds frames can lock a title into a slow loop

`PS4_PRESENT_PACE=ticks:<address>[:<step>]` shows each frame for as many display steps as the title's own step
counter advanced. The first version could hold a frame for up to 67 ms. A title with two display buffers that waits
for its flips then sees a long frame, puts more logic steps into the next one, which asks for the same hold again.

| Same scene, laptop | With the old hold | Without pacer |
|---|---|---|
| Menu | 25 to 50 fps | 55 to 60 fps |
| A light scene | 27 to 40 fps | 60 fps |

Fix (now in upstream): the hold is at most 22 ms, or 3/5 of the frame's steps where that is longer, so it is always
shorter than the steps and the loop dies out. In a host model the title is back at full rate 0.6 to 1.0 s after a
scene change; before the fix it never came back. `PS4_PRESENT_PACE_HOLD=67` restores the old behaviour.

### Keep the title's flip rate

A step-paced presenter that ignores `sceVideoOutSetFlipRate` lets a title asking for 30 fps run faster. Many engines
step physics once per frame at a fixed 1/30 s. At 60 fps the physics then run twice as fast: objects fall and fly
away. In our logs this was limited to about 10 % too fast in play, but it grows as the renderer gets faster. Step-paced
frames now keep the flip rate. Lesson: if you unlock a frame rate, check how the title steps its physics first.

## 3. Compute ordering on Metal

Metal runs the dispatches of one concurrent compute encoder at the same time unless a barrier stands between them. GCN
runs them in order unless the title says otherwise. This difference caused most of our "one frame is wrong" faults.

| Approach | Result (laptop) |
|---|---|
| No extra barriers | Fog pass flashed in 47 of 391 checked frames. |
| `PS4_GNM_COMPUTE_HAZARDS=1`: a barrier before a dispatch that reads what an earlier one wrote (by guest address) | 0 of 406 flashes; an opening scene +1 ms, heavy scene about +2 ms. |
| `PS4_GNM_SERIAL_COMPUTE=1`: a barrier after every dispatch | Correct, about 9 % fps cost in a heavy scene. |
| `PS4_GNM_COMPUTE_HAZARDS=all`: also orders two dispatches that both only write the same buffer | Needed once the CPU table fill was on; about 6 ms GPU in a heavy scene (25.8 against 19.1 ms). |

The "data" rule leaves two writers of one buffer unordered. That is right for pools written in disjoint parts and
wrong when a title clears a buffer in one dispatch and fills it in the next. Our first counter did not count that
case, so it looked clean. Count every case your rule leaves out, not only the ones it handles.

Dispatches that read through guest memory pointers cannot be judged by range. Treat them as touching everything, or
keep them serial.

### Overwritten compute waits

A flicker that survived every barrier change was a wait that was lost: `sceGnmComputeWaitOnAddress` returned an error
(14) and the queue's wait was overwritten. Once fixed, the flicker was gone and a 7 minute session used 8.2 GB instead
of 13 GB. Lesson: check every return value of the compute-queue functions in your logs before you suspect ordering.

## 4. CPU-read data and the encoder

The driver reads some guest memory on the CPU at encode time, after the CP saw the command: indices of
triangle-expanded draws, resource tables re-read after a GPU write, control buffers of copy dispatches.

- **CPU-read indices.** A draw whose indices the CPU reads while GPU work that writes them is pending must wait for that
  work. That wait must happen before the draw picks its render pass. In the old order the wait could end the pass after
  the draw had chosen it, and the next pass opened with the wrong formats: a lost draw. Found by code review; fixed in the next update, with a
  test that checks the order in the source.
- **Submit-side fences.** Dropping the CP-to-encoder wait at every submission is not safe: the title can rewrite
  per-frame tables in memory the encoder still reads. `PS4_GNM_ASYNC_NO_FENCE=frame` keeps one wait per frame. It costs
  nothing while the encoder is the slower stage.
- **Indirect draws.** `PS4_GNM_INDIRECT_CPU_FINAL=1` reads indirect arguments on the CP when no queued GPU work writes
  that range, instead of asking the encoder each time. The CP and the renderer must parse the switch the same way (a bug
  we found: "0" meant off for one and on for the other; fixed in the next update).

## 5. Resource tables, fills and the recompiler

- **Flattened tables.** Every vertex buffer address of the title's vertex shaders came from the flattened resource
  table (0 of 342 cached vertex shaders had fetch-shader attributes). A stale table copy for one draw is exactly "one
  mesh drawn with another mesh's buffers" for one frame.
- **Hazard checks must scan all reads.** One check stopped at the first read that overlapped a write. If that writer
  had finished, a second read whose writer was still in flight was not waited for. Take the largest pending sequence
  over all reads, then decide.
- **The CPU table fill** (`PS4_GNM_FILL_HLE=1`). The title refills small tables with a compute "replicate fill" every
  frame; doing it on the CPU removes drains (points where the encoder waits until the GPU is idle). Its first version had no effect at all: the recompiler reads guest memory
  directly, past the driver's own read path, so the CPU values never reached a draw. Once fixed (1,647,396 draws
  compared, 0 wrong), a heavy scene went from 27.5 to 30.0 fps (the cap) and encoder time from 34.0 to 20.2 ms
  (laptop, n=1). It needs `COMPUTE_HAZARDS=all`.
- **Weak stand-ins hide missing code.** The quick per-draw checks (`gcn_fit.cpp`) were declared weak in the driver.
  The linker took the stand-in that returns "not available", so the switches were silently off and every earlier A/B of
  them measured nothing. The next update links the real checks. Use plain declarations, and log which implementation is
  linked.

## 6. Translator faults found through the picture

| Symptom | Cause | Fix |
|---|---|---|
| Fog far too bright in straight streaks | Wave64 predication: a lane outside the current EXEC took bit 0 of a mask that was saved in an outer scope. It chose the wrong shadow cascade. | A lane keeps its bit of a saved mask ([custom patches](gcn-recompiler-custom-patches.md) 6.37). Changes every title's translation. |
| Moving objects lit only near a light probe | A workgroup of fewer than 64 threads read lanes it leaves out; GCN gives a defined value, Metal 0. | `PS4_GNM_LANE_PAST_END=1` (6.34). |
| Particle curves and reflection volumes wrong | A scalar load at a VGPR-computed address read user data word 0. | `PS4_GNM_POINTER_READS=1` (6.35). |
| Black reflection cubes | A texture table with no bound on its index was refused. | `PS4_GNM_IMAGE_TABLE_CAP=<n>` (6.36). |
| Lamps missing, warm light gone | A fast clear of one slice of a depth array (one lamp's shadow map) was only recognised at the array's base, so other slices stayed NaN and every depth test failed. | `PS4_GNM_META_SLICES=3`. Brightness against console footage went from 0.80 to 1.05 and from 0.82 to 0.98 at two test spots (laptop, n=1 each). |
| Moving objects black in one spot | `v_readlane` of lane 32 in a 32-thread group reads 0 on Metal, +inf on PS4. | Not fixed yet. |

The auto-exposure kernels looked suspect (stores and reads with no barrier between steps). A GPU test with made-up
input gave 0 wrong of 300 and 0 of 256 cases on both the M4 Pro and the M6, with and without added barriers. We left
them alone. Prove a translation fault in isolation before you change the pass: a translator change re-makes every
stored shader.

## 7. Render passes

- About 47 render passes a frame in a heavy scene; 10 end because the next draw reads a target of the pass. Most are
  real (a post chain reads what the last pass drew). Treating "only tested" depth as not written saves little.
- On the M6, a pass that samples its own loaded attachment gave 0 wrong pixels (D32F, D32F_S8, RGBA8, RGBA16F, up to
  6.3 M triangles), but Metal does not promise this. Not checked on the M4 Pro.
- Barrier packets never end a render pass in this driver: they act only in compute encoders.

## 8. Triangle expansion

GNM pixel shaders that read the three corner values of a primitive are emulated with a capture draw plus an expansion
draw. In one title 442 of 550 cached pixel shaders did this, about 2,250 draws a frame.

- The two draws share a render encoder, ordered by one in-pass barrier over a recycled capture buffer. If that barrier
  ever fails, one mesh shows another mesh's vertices for one frame. Keep this in mind when you see shards.
- Batching expansions (`PS4_GNM_TRI_BATCH=32`) keeps pixel, depth and occlusion order and saves encoder time.
- Metal's `vertex_value<T>` with `[[barycentric_coord]]` can replace the whole scheme with an ordinary draw (only the
  pixel shader text changes). All 574 candidate shaders compiled, and the picture matched on the M6 (worst difference
  2e-6). The M4 Pro (Apple9) compiles it but Apple lists the feature from Apple10, so the fork does not use it yet.

## 9. Texture streaming and memory

- Textures sampled by shaders were the largest memory item in a long session. `PS4_GNM_TEX_CACHE_MB=2560`
  saved about 2.75 GB with no visible change.
- A title that streams mip levels reserves a texture's whole range and maps part of it. Host guest memory is one
  read-write mapping, so reading unmapped addresses (for example a full-size upload) makes real pages: about 3.2 GB in
  one run.
- The GNM texture-detail request packet (type 0x8E) was ignored, so streamed textures stayed at their coarsest loaded
  level. Answering it made textures sharper, but its first version turned some surfaces black, because the
  texture cache missed the newly loaded level, and it raised peak memory. The answer is in the driver behind `PS4_GNM_LOD_STATS=<texels>`, off by
  default and not set by any profile.

## 10. Audio (libSceNgs2)

About 70 % of one title's sounds (3,569 of 5,083 in its banks) were silent: they used HE-VAG, an extension of VAG with
more predictors. A plain VAG decoder plays a third to three quarters of such frames wrong. The decoder, the delay
module and the submixer effects are now in upstream. Limit the decoder's history samples, not only its output: bad
input can otherwise grow the history until it is not a number.

## 11. Quit and saves

A memory guard that sends SIGTERM must end the process the same way as the close button, after a save in progress is
finished. Before that fix SIGTERM ended the process at once, and a save written with plain `fopen("wb")` could be cut
short. Now in upstream.
