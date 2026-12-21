# GNM on Metal: lessons from a second title (tessellation, reflections, GPU timing)

The second title brought up with this fork (`CUSA02299`, base 1.00 + update 1.18) is an open-world game with a
streamed city, hardware tessellation, dynamic resolution driven by GPU timer labels and an AO/GI chain on the
compute ring. This page collects what it needed beyond the first title. The [first lessons page](gnm-on-metal-lessons.md)
still applies. Each switch named here is off by default unless the text says otherwise; `profiles/CUSA02299.env`
turns on the ones the title needs and says why, with the measurement behind each row.

Machine: Apple M4 Pro MacBook Pro, 24 GB, macOS 27. "n" is the number of runs; most numbers are single runs on a
laptop that was not otherwise idle ("functional" runs), so treat them as indications, not benchmarks.

## 1. Building a title from a base game and an update

Many titles are only playable with their update. `scripts/build-game.sh <base> <update|-> <work-dir>` lays the
extracted update over the extracted base (`cmd/ps4-merge-app0`: APFS clones, so no extra disk; the update's files win;
the update's `param.sfo` is kept) and translates the result. Both inputs must be plain extracted folders: nothing
here opens a package file.

## 2. Tessellation (LS/HS/DS) on Metal

A GCN tessellated draw runs three stages the driver has to rebuild: the local shader (LS, a vertex shader writing to
LDS or off-chip memory), the hull shader (HS, patch constants and tess factors) and the domain shader (DS, a vertex
shader over the tessellated points). Without them the title skipped about 23 draws a frame (terrain, cloth, hero
details).

- **Translator** (`docs/gcn-recompiler-custom-patches.md`): off-chip tessellation (the HS writes its outputs to a
  ring in memory, not to LDS) and the HS control word; the three stages are translated as one set.
- **Two tessellators.** `PS4_GNM_TESS=compute` runs a compute pre-pass (LS, HS, a tessellator kernel with a parallel
  scan for the output offsets) and draws the DS as a vertex shader. On Metal 4 the default is `mesh`: the DS becomes a
  mesh function fed by an object stage that stitches the patch (long stitches shared across threads, 128 points per
  mesh threadgroup). The compute tessellator stays as the fallback while a mesh function compiles.
- **Compiles off the frame.** A new set costs five SPIR-V to MSL conversions plus Metal compiles: 0.5 to 1 s if done
  in the frame. `PS4_GNM_TESS_ASYNC=1` compiles new sets on the background queue and leaves their draws out until
  ready (in-frame tess compiles 51 to 0, frames over 100 ms 38 to 18, n=1 each); `PS4_GNM_TESS_ASYNC_MSL=1` moves
  the conversion off the encoder thread too.
- **Recorded and prepared.** Sets go into the title's shader record (LS/HS/DS records with their tess state) when play
  first meets them, and the start before play translates and compiles them (`PrepareTessSets`), so a second session
  does not compile them in the frame.
- **Batching** (`PS4_GNM_TESS_BATCH=1`): the pre-pass runs all LS dispatches, one barrier, then all HS dispatches,
  instead of a barrier per draw (about 550 per frame here). Raster order is unchanged. `PS4_GNM_TESS_BATCH=verify`
  runs both and compares the HS outputs: byte-identical on 26 sampled frames (24,540 outputs). Pre-pass 4.43 to
  2.90 ms per sample (3 A/B pairs).

## 3. Reflections: compressed arrays assembled from level targets

The title builds its reflection cube and array images (BC-compressed) by rendering each mip level as a separate
`RGBA32Uint` colour target over the same memory, one 16-byte block per pixel, and then samples the memory as a BC
array. On Metal the two are different textures, so the sampled image read stale or zero memory: windows and glass
went black a few seconds into play. `PS4_GNM_PACKED_ARRAYS=1` finds the level targets that cover such an image and
assembles the BC array on the GPU from them (block copies, no CPU readback) whenever one of them changed. Tested on
synthetic blocks by `tests/gnmdriver/packed_array_metal.mm`.

## 4. Async-read snapshots and same-frame producers

The first lessons page describes snapshots of surfaces an async compute job reads, so that the graphics queue may
overwrite them meanwhile. This title's AO/GI chain on the compute ring reads half-resolution depth, normals and
velocity that the graphics queue made in the same frame, just before. The snapshots served copies from before the
previous frame's overwrite: AO built from last frame's geometry, ghost edges at building bases while moving.
`PS4_GNM_NO_ASYNC_SNAPSHOT=1` reads the live surfaces, as the console does. Check on 40 moving frames each: the AO
output correlated better with the previous frame's depth edges than with the current one in 80 % of frames without
the switch, and with the current one in 100 % of frames with it.

## 5. GPU timer labels and dynamic resolution

The title times its GPU work with about 88 end-of-pipe performance-counter labels a frame and converts them with the
console's 800 MHz GPU core clock; it never asks the driver for the frequency. Labels in nanoseconds (the default)
read 1.25 times too long, which pushes its dynamic resolution down. `PS4_GNM_GPU_CLOCKS=hw` writes the labels at the
console's rates (in-run A/B of 13 block pairs: GPU time unchanged, frames shown over 50 ms -1.65 points).

## 6. Loops that wait for GPU time

Metal has no shader clock, so `s_memtime` reads a constant. A one-thread kernel that waits until the previous
frame's end-of-pipe timestamp plus 33.37 ms then never ends on the host and runs until the loop budget (65,536
iterations) stops it: 1.7 to 3 ms of GPU every frame. Two tools, both off by default:

- `PS4_GNM_LOOP_BUDGET_SHADERS=<hash>:<n>`: a smaller loop budget for named shaders (the profile gives this kernel
  64; its outputs were equal on 60 real-input replays except for its own loop-counter slots). -3 to -4 ms GPU a frame.
- `PS4_GNM_MEMTIME_TICKS=<n>`: an invocation's own clock that advances n per read.

## 7. Barriers, clears and depth

- `PS4_GNM_LEAN_BARRIERS=1`: LDS barriers that the recompiler emitted with device and texture memory flags need only
  threadgroup memory when the kernel writes only write-only stores after its last barrier. The 3,696-line deferred
  lighting kernel went from 2.14 to about 1.63 ms a frame (3 runs). An in-run twin check compared lean and full
  texts on 16 kernels: equal.
- `PS4_GNM_FILL_CLEAR=1`: render targets the title clears by zero-filling their memory with the toolkit fill kernel
  are cleared on the GPU instead of being detiled back from memory: texture upload 1.4 to 0.2 ms a frame. The guest
  bytes of 34,333 cleared surfaces were checked (`PS4_GNM_FILL_CLEAR_VERIFY`).
- `PS4_GNM_DEPTH_GUEST_WRITES` (on by default): guest writes to the depth and stencil planes of a depth target
  (here a compute fill that clears the HTILE and runs on over the stencil plane) reach the host texture before its
  next use. Without it the stencil kept an earlier frame's bits.

## 8. CPU side of an open world

- The city is renderer-bound on the CPU (about 4,500 draws a frame). `PS4_GNM_ASYNC_NO_FENCE=frame` (one encoder
  wait per frame, not per submission), `PS4_GNM_COMMIT_WORKS=300` and the quick lookups of the first title apply.
- Direct memory and virtual memory tables: the game maps and unmaps often and the main thread spent its time in
  linear walks. Sorted tables in blocks (`ps4_dmap_table.h`, `recomp_vm_index.h`) keep each insert or remove to one
  block. Same behaviour; host tests in `pkg/hosttest`.
- `PS4_SPIN_GRACE_US=50`: the guest's PAUSE stays a plain hint for the first 50 us of a spin before the sleep
  throttle (the main thread waits on its job threads with a short backoff). In-run A/B: late frames 8.8 to 3.3 %,
  p99 58.3 to 50.0 ms, about 9 % of a core more.
- `PS4_GUEST_WORKER_NAMES`: extra thread-name prefixes that get the job-worker QoS class, so the title's workers do
  not land on efficiency cores.

## 9. Frame rate and presentation

- The title is a locked-30 game but asks for 60 Hz flips and paces itself. `PS4_FLIP_RATE_MIN=1` floors its flip
  rate at 30 Hz while the vblanks it sees stay at 60 Hz. Running it faster risks game logic problems.
- `PS4_PRESENT_EVEN=1` holds each frame for the flip interval less half a refresh: on a 120 Hz panel the 33.3 ms
  ticks sit on a latch boundary and presents alternated 25 and 41.7 ms without it (late 11.4 to 4.9 %, p95 41.7 to
  33.3 ms). Vblank pacing only: with `PS4_PRESENT_PACE=ticks` it made another title worse.
- MetalFX spatial upscaling of the 1920x1080 output to 3840x2160 (`PS4_UPSCALE_DEFAULT=metalfx`,
  `PS4_UPSCALE_FACTOR=2`): the scaler costs about 0.8 ms of GPU a frame. A window smaller than the upscaled picture
  is downscaled by an area filter (`PS4_PRESENT_DOWNSCALE`).

## 10. Shader caches across sessions

- The GCN translation cache now has a marker per build: if a start finds it missing (a new build), every recorded
  program is translated again before play instead of live in the frame.
- The start before play also checks that every recorded program has an entry in the translation cache and
  translates the missing ones (`PS4_GNM_GCN_AUDIT=0` skips the check).
- The translation cache's writer queue is flushed at quit and before the marker is set; before, programs recorded in
  the last seconds of a session were lost and translated live by the next start.
- A recorded shader that does not translate back to its own identity (another draw's user data under it) is
  replaced when play meets it again, instead of being translated live in every session.

The first start prepares from a shipped shader list. Its shaders sit in its own asset containers (a zlib table of
contents and LZ4 spans), and predicting them from those files alone found only a quarter of what play uses: a program's
resource types and pipeline state are not in its file. So the fork ships what play met instead, without game bytes
(`guest_list.h` of the shader reader): every recorded shader and pipeline by its key, its resource descriptors, its fetch
shader as typed loads (the vertex layout the graphics library writes at run time), and for the rest of the memory its
translation read, where in the program's own file those bytes are. On the first start the shader reader finds
every listed program in the player's files by the renderer's code hash (the list says which spans hold them: 652 of
1.4 million, read in a second), writes the record a session would have written, and the game prepares it before the
first frame. The list's maker translates every listed shader both from the record and from the game files and keeps
only those that come out the same. A translation that read a fixed-size piece of the shader heap swept up neighbouring
programs: those bytes are zeros in the list, and the check shows the translation never needed them.

## 11. A light/dark band on the ground: NaN sample coordinates

While moving, a camera-locked line showed on roads and pavements, the ground nearer to the camera lighter than the
ground beyond it. A fog composite pass samples its froxel volume at a slice of the form `k * log2(a * depth + b)`,
which is NaN for pixels nearer than a few metres. GCN converts the float coordinate to fixed point and a NaN becomes 0
(slice 0, no fog); Metal clamps a NaN coordinate to the last slice, so near pixels got the far fog.
`gcn_profile::nan_coords_zero` (`PS4_GNM_NAN_COORDS=1`) wraps each float coordinate of a sampled image in
`isnan(c) ? 0 : c` (a bit test that survives fast math); other shaders translate to the same bytes. A Metal probe
(`tools/nan_coord_probe.sh`) checks the hardware rule. In a frozen frame at the band, the near-ground brightness ratio
went from 1.39 to 1.00 with the far fog unchanged.
