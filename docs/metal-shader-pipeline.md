# Shader pipeline on Metal: read, translate, prepare

A PS4 title compiles no shaders at run time: its GCN programs are finished binaries. On a Mac every GCN program has
to become a Metal shader, and every draw state has to become a Metal pipeline. Done during play, this gives a hitch
for every new shader. This page describes how the fork moves that work before play, what it measured, and which
compiles remain.

Machines: "laptop" is an Apple M4 Pro MacBook Pro, 24 GB, macOS 27. "M6" is an Apple M6 test Mac used for
GPU unit tests. Numbers are single runs (n=1) unless stated.

## 1. The three caches and their keys

| Cache | Key | Can it be filled before play? |
|---|---|---|
| GCN translation | program code + register state, then the bound resources (type, format, stride) | Register state: from the program's GNM header. Resources: predicted. |
| Metal library store | hash of the Metal shader text only | Yes, when the text is predicted byte for byte. |
| Pipeline archive | both text hashes + colour formats, blend, write mask, depth format, samples, vertex layout (compute: text hash + threadgroup size) | Compute: yes. Render: only from recorded or predicted states. |

The library store is the safe place to fill. A wrong guess is an entry nobody asks for. It cannot change a picture,
because the key is the full text.

## 2. Reading the programs from the game files

Every shader program the title ships sits in its own game files. A PS4 shader binary ends with an `OrbShdr` footer and
starts with a recognisable first instruction, so programs can be found whatever the engine's file layout is. The fork's
reader looks for that footer inside the title's archives.

- Recall: the offline set held 2,031 of the 2,031 programs our runs had drawn with (100 %). Our runs had met only 12 %
  of the 16,765 programs.
- Many titles compress their archives with a library linked into the executable. The reader does not carry a
  decompressor of its own: it finds the decompression function inside the translated program and calls it in a
  separate, headless process with a throw-away home directory. Static constructors the function depends on are tried in
  forked copies only, so the game's own start-up code never runs in the reader. This is decoding of data the user
  already has in plain form; no protection is touched.
- Lesson: our first test host ran those constructors in-process with the user's real home directory. The game's
  settings window appeared and a settings file was written. Run guest code that you do not control only in a forked,
  sandboxed copy.

## 3. Translating without a draw

The recompiler reads resource descriptors (V#: buffer, T#: texture, S#: sampler) through a callback while it translates. Without a draw there is no
descriptor memory, so the reader translates twice:

1. With made-up memory in which every 8-byte slot points to its own region. The resource table then says where each
   descriptor comes from (its path from the resource table root).
2. With chosen descriptors at those paths.

The descriptor types per path come from a small per-title rule table (hashed keys, no game data) learned from
recorded play. Structured-buffer strides of compute programs are read from the code: the highest byte an indexed load
reaches.

| Test (laptop) | Pixel | Vertex | Compute |
|---|---|---|---|
| Held-out half of the programs: text byte-identical | 96-97 % | 95-97 % | 77-83 % |
| Learn until a time, score programs first drawn later | 92 % | 88 % | 85-87 % |
| Texts first compiled by later runs, after the pack was made (107) | 48 of 49 | 14 of 17 | 20 of 27 |

The last row is the honest number: 94 of 107 (88 %) of what new play compiled was already in the pack.

With the cached descriptor types of real play, the method reproduced 3,521 of 3,616 cached texts byte for byte
(97.4 %), 0 failures.

## 4. Why compute kernels missed: strides baked into the text

The first packs predicted pixel shaders well (96 %) but compute kernels badly (79 %). The cause was not keying. The
recompiler wrote each indexed buffer's V# stride into the kernel text as a constant. The reader guessed a record size
from the code, and the real records were a few dwords larger than the code reached. Of 99 kernels compiled live in one
session, 54 differed from a pack text only in those stride constants. The other 45 differed in resource types (integer
or float image, depth-compare sampling, image write swizzle, buffer element format).

A fix that reads the stride from the V# at run time (one text serves every stride) raised compute recall from 79 % to
92 % and all kinds from 90 % to 94 % (offline, 2,131 texts the game used in three laptop sessions). It also cut live
compiles in laptop runs from 246 to 184 (cold), 107 to 82 and 155 to 52 (two warm test paths through the game). It is in this
version; with it, a cold first start measured 181 live compiles over 20 minutes (one run, M4 Pro).

A second bug of the same kind: the reader translated without the title profile's translation switches, so every
kernel those switches change missed. The fix is one header that both the renderer and the reader use for those
settings.

Lesson: "compute depends only on the shader" is half true. It does not depend on render state, but it does depend on
the descriptors bound at dispatch.

## 5. Preparing before play

The game itself compiles the pack, before it draws, with a card in the window corner:

- `ps4_gnm_prepare.{h,mm}` compiles the pack's texts into the library store, then builds the listed pipeline states
  into the pipeline archive.
- Library store entries are marked unused until their first load, so the start does not load a whole game's
  libraries. Loading 12,616 entries took 1.0 s in the driver's warm-up and added 31 MB footprint.
- The renderer records every pipeline state it builds (`msl/pipelines.rec`). The next start builds what the record lists
  and the machine lacks.
- `[gnm-live] session: N live compiles` is the per-session counter. Our goal for a smoke run (a short test run of a finished build) is 0.

### Adaptive thread count

Metal compiles in parallel, but it has its own limit, and the best number of threads differs per machine and phase.
`ps4_gnm_prepare_threads.h`:

- Start count: max(0.8 x active CPUs, Metal's `maximumConcurrentCompilationTaskCount`), at most the CPU count, at least 2.
  On the laptop Metal reports 14.
- While a phase runs, 6 s windows measure items per second. A hill climb moves the count by one thread (up needs +3 %,
  down is tolerated to -3 %, it settles after two losses).
- The best count is remembered per machine (model, CPUs, Metal limit, OS major version, phase) in
  `prepare-threads.txt` in the cache directory.
- `PS4_GNM_PREPARE_THREADS=n` fixes the count. The warm-up at start uses half of the learned count
  (`PS4_GNM_WARM_THREADS=n` overrides). The half is a reasoned choice, not a measurement.
- Host test `tests/gnmdriver/prepare_threads_unit.cpp` drives it with synthetic curves (262 checks).
- `shouldMaximizeConcurrentCompilation` changed nothing on the laptop.

Measured throughput before this change (laptop, fixed threads): 8 to 14 texts/s at 2 jobs next to running games,
16 texts/s on a quiet machine. A whole-game pack of 11,633 texts took about 12 minutes on an idle laptop. We have no
timing of the adaptive count against the old fixed count yet.

## 6. Pitfalls we hit

| Pitfall | Effect | Fix |
|---|---|---|
| Pipeline archive file limit (128 files) | Over the limit the archive deleted the oldest files not "in use", and freshly prepared files were never "in use". Every start threw away thousands of prepared pipelines and rebuilt them. | Prepared pipelines in the record count as in use; a host test fails without the fix. |
| Opening all predicted archives at start | About 3.4 GB footprint for pipelines that were never used. | Open only archives of real play; predicted ones on demand. +81 MiB instead of 3,427 MiB, 0.28 s instead of 5.2 s. |
| Triangle-expansion shader pairs (driver-made) were never stored | Compiled again in every session. | Stored like any other library. |
| Driver-made expansion texts rebuilt on the command thread | About 1.2 ms per pair; half of a scene-load freeze. | `PS4_GNM_EXPANSIONS=1` keeps them. One scene-load frame went from 597 to 260 ms (laptop, n=1). |
| Quit lost new libraries | 127 compiled, 45 written: one low-priority writer at about 690 ms per entry. | Fixed in the store's save path. |
| Predicted pipelines with a colour format the pixel shader cannot write | Metal refused about 85 to 88 at every start. | Fixed: the state choice follows the pixel shader's outputs; 0 refused of this kind (one cold start, M4 Pro). |
| A pack made by an older reader or profile | Kept for ever, so updates never improve it. | Fixed: a stamp of reader, profile and rules beside the pack; the pack is made again once when one changes. |

## 7. What still compiles live, and why

Classified from 136 render pipelines that play built and the list lacked (laptop sessions):

| Class | Count | Fixable before play? |
|---|---|---|
| Colour-target set (formats, write mask, blend per target) that no listed pipeline has | 63 | Not from the files: the pass layout is run-time state. |
| Pixel text missing from the pack | 28 (+7 with the vertex text missing too) | Partly. |
| States the rules know but past the two kept per output signature | 20 | Yes, at about 30 ms per extra pipeline, and a list about 5 times larger. |
| Vertex text missing | 14 | Partly (vertex format choices). |
| Integer G-buffer targets paired with float formats | 3 | Yes (fixed in this version). |

57 of the 63 differ only in the colour part, for example a third 8-bit target with write mask 0 added to a two-target
pass. Making write-masked targets' blend canonical merges only 11 of 136 (tried offline, not kept).

The generic lever for the largest class is Metal 4 flexible render pipelines: one unspecialized pipeline per
vertex/pixel pair, specialized per colour formats, blend and write mask at a fraction of a full compile. That is
renderer work, not done yet.

Skipped draws scale with live compiles: a draw whose pipeline compiles in the background is skipped each frame until
it is ready. `PS4_GNM_PSO_WAIT_MS` (12 in the profile) waits that long first.

## 8. A build step for PS4 titles in general

1. Walk the title's files with a list of container readers; find programs by the GNM footer.
2. Translate with a per-title rule table (data only, learned from recorded play).
3. Compile the texts and build compute pipelines exactly from the headers; render pipelines from recorded states.
4. In play, compile what was missed, record it, and feed it into the next pack.
5. A new recompiler build changes texts, so the pack and store are rebuilt. The store is keyed by text, so nothing
   stale is ever used.
