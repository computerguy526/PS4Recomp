# Running a PS4 title natively on Apple silicon with this fork

This page is for people who want to build and play a title with this fork, and for developers who want to know
what happens on the first start. The fork was brought up with one title (`CUSA08034`, US 1.00). The steps are the
same for other titles that have a profile in `profiles/`.

All numbers on this page come from one machine: an Apple M4 Pro MacBook Pro, 24 GB, macOS 27. Each number is one
run (n=1) unless the text says otherwise.

## What you need

- A Mac with Apple silicon and Metal 4. Only the M4 Pro above was tested end to end.
- Memory: peak about 7.2 GB on the first start, 6.7 to 7.4 GB while playing (M4 Pro, 24 GB). 16 GB should be fine; 8 GB
  is untested and likely to stutter.
- The build tools from the Quick Start in the main `README.md` (Go, clang, CMake, Ninja).
- A dump of your own copy of the game: a folder with `eboot.bin`, `sce_sys/param.sfo` and the game files.
  This project ships no game data and has no tool for game packages. The README section
  "Getting your game folder" shows the folder layout, a one-line check of title ID and version, and the tested
  version (CUSA08034, US, 01.00, no update).
- About 3.5 GB of free disk (see "Disk" below).

## Build and start

```bash
git clone --recursive https://github.com/computerguy526/PS4Recomp.git
cd PS4Recomp
./scripts/build.sh
./bin/ps4-recomp build path/to/CUSA08034 -o build
./scripts/play.sh CUSA08034 build
```

- `./scripts/play.sh <TITLE_ID> <build-dir> --dry-run` prints the settings it would use and starts nothing.
- `--prepare-state` prints whether the first-start shader preparation is due (`needed`, `changed` after a new build or
  profile, `current`, `off`); `--prepare-only` does it if due and starts nothing. Timed test runs call it first, so the
  minutes of the preparation do not count against the run's time limit.
- If no frame comes for 10 s, the game prints one `[stall]` report: the waits each stuck thread is in (`waits over 1 s:
  <thread> in <wait> ...`) and every thread's stack. `PS4_STALL_WATCHDOG=<ms>` sets the time, `0` turns it off.
- `scripts/play.sh` reads `profiles/<TITLE_ID>.env`. A variable you set yourself wins over the file.
- Quit with the close button or Cmd+Q. The game then finishes a save that is being written, and the shader caches are
  written to disk. SIGTERM takes the same path.

### Build times

| Step | Warm caches | Clean machine |
|---|---|---|
| `./scripts/build.sh` | 24 s | about 25 min |
| `ps4-recomp build` of the game | 1 min 19 s | about 20 min at background priority |

"Warm" means the Go and clang caches already held most of the work. `scripts/build.sh` uses every CPU core.

## The first start (about 15 minutes)

The first start prepares the title's shaders before the game draws anything. It is on by default. A test run
that followed these steps from a fresh clone, as a new user would, measured:

| Phase | Time | What it does |
|---|---|---|
| Read the shader programs | about 2 min | `scripts/play.sh` runs the shader reader (built by `scripts/build.sh`) once. It reads the shader programs in your game folder, translates them and writes a pack of Metal shader texts plus a list of pipeline states. |
| Compile shader libraries | about 4.5 min | The game starts and compiles every text of the pack into its library store, behind a "PREPARING SHADERS ... ONE TIME ONLY" card in the window corner. |
| Build pipelines | about 8 min | The game builds the listed pipeline states into its pipeline archive. |
| In game | about 14 to 15 min after the start | |

Counts on an M4 Pro (one cold first start): 23,017 shader files read, 16,753 programs, 1 program the translator cannot
handle, 12,861 Metal texts and 17,659 pipeline states, so 30,520 items to make ready. About 12,200 libraries were stored
(the rest compiled to a library another text had already made) and about 16,600 pipelines were built.

The shader reader decodes the game's own compressed archives with the decompression code that is already in the
translated program. It works only on the plain files of your own dump, and nothing it reads leaves your machine.

`PS4_NO_FIRST_RUN_EXTRACT=1 ./scripts/play.sh <TITLE_ID> build` skips this step. The game then compiles every shader
the first time it is needed, which gives many hitches.

### What the terminal shows on the first start

- Progress lines while the shader programs are read (about 2 minutes).
- One line `[gcn C] spirv_emit_context.cpp:...: Assertion Failed!` near the end of the reading. This is the one program
  the translator cannot handle. It is skipped, and the reading ends normally.
- One line with the total, printed before any compile starts: `[gnm-prepare] before play: 30520 shaders and pipelines
  to make ready ...` (12,861 shaders and 17,659 pipelines on an M4 Pro, measured). The total does not grow during the start.
- Then about every 10 seconds `[gnm-prepare] N of 30520 shaders and pipelines ready (P %)`, for about 12 minutes. The
  progress card in the game window shows the same count. This is not a hang.
- `[gnm-gate] ... verdict=FAIL` at the end of a session. This is a strict internal check: any shader compile during play
  counts as a fail. It is not an error of the game.

### The first session and later sessions

The first-start pack does not predict everything. Measured in the same test run:

| Session | Live compiles (libraries / render pipelines / compute pipelines) | Draws skipped while a pipeline compiled |
|---|---|---|
| First session after the first start, 20 min cap | 104 (38 / 47 / 19) | 537 |
| Next start, 3 min cap | 110 (28 / 62 / 20) | 3,030 |

The second session met new areas, so it compiled again. Each session adds what it compiled to the caches, so the same
area is smooth the next time. The [shader page](metal-shader-pipeline.md) explains which compiles remain and why.

Other numbers from the warm start: present interval p50 33.3 ms (the title's 30 fps mode), p95 33.3 to 41.7 ms; GPU
frame p50 40 to 43 ms in a heavy spot; footprint 6,850 MiB at the end.

## Settings you may need

| Variable | Use |
|---|---|
| `PS4_LANG=en` | Skips the language and settings window on the first launch (needed for a start with nobody at the keyboard). |
| `PS4_NO_DIALOGS=1` | No dialog windows at all. |
| `PS4_APP_DIR=<path>` | The build records the absolute path of the game folder. Set this after you move the folder. |
| `PS4_TITLE_FPS=1` | Frame rate and frame time in the window title. Off by default. |
| `PS4_WINDOW_SCREEN=builtin` | Opens the window on the built-in display (`main`, or a display index, also work). |
| `PS4_PAD_LAYOUT=label` | Nintendo pads (Switch Pro, Joy-Con): face buttons by their letter instead of by position. The default is `position`. |
| `PS4_GNM_PREPARE_THREADS=n` | A fixed number of threads for the before-play shader work (see the [shader page](metal-shader-pipeline.md)). |

## Disk

| What | Size |
|---|---|
| Shader caches in `~/Library/Caches/PS4Recomp/<TITLE_ID>` | about 2.0 GB after one played session |
| Game build folder | about 1.3 GB |
| The `ps4-recomp` tool and its build | about 200 MB |

Saves and settings live in `~/Library/Application Support/PS4Recomp`. Deleting the cache folder is safe: the next
start runs the first-start preparation again.

## Memory

On the 24 GB laptop a short warm session ended at 6.7 to 7.8 GB footprint (two runs). A 7 minute session stayed at
8.2 GB. Before the memory work described on the [GNM lessons page](gnm-on-metal-lessons.md), a long session reached 19.6 GB and the machine swapped. Plan
for up to about 13 GB in long sessions. That figure is an estimate from the memory breakdown, not a measured long session.

### 8 GB Macs and the GPU driver's wired limit

On an 8 GB M2 the macOS GPU driver wires at most about two thirds of RAM (5461 MiB) for the GPU. Runs that reached that
limit got command buffers failed out of memory, and 3 of 59 such runs ended in a kernel panic of the GPU driver (none of
the runs without out-of-memory failures did). A user process should not be able to cause that, but the renderer now stays
clear of the pattern that triggered it. In low-memory mode (`PS4_LOW_MEMORY`, on in the 8 GB profiles), by default:

- `PS4_GNM_HARD_CAP_MB`: a hard cap at 80 % of the GPU working-set limit (or of `iogpu.wired_limit_mb` when lower). Above it
  large new GPU buffers are refused, caches are purged every 2 s and kept guest windows are released. `0` turns it off.
- `PS4_GNM_OOM_GUARD`: the out-of-memory guard (purge and hold after a failed command buffer) is on; `0` turns it off.
- `PS4_GNM_OOM_BACKOFF_MS` (10000): after a failed command buffer, a new one first waits (up to 50 ms) for the ones in
  flight instead of queueing more work at the limit. `0` turns it off.
- `PS4_GNM_WINDOW_REUSE` (10 s): a guest memory window made again soon after its release is kept while in use instead of
  being released and re-made every second. `0` turns it off.

Per title, Spider-Man's 8 GB profile also sets `PS4_GNM_RES_TRIM=60`: guest windows and textures unused for 60 frames
leave the GPU residency sets (still allocated), so the driver can unwire them instead of failing to free memory before
every command buffer, which otherwise drops it to 12-18 fps in some runs. A related word for tests, off by
default: `PS4_GNM_WINDOW_CALM=<s>` (keep guest windows over the memory budget until idle that long or over the hard cap)
did not hold the fast state on its own.

Always, on every Mac:

- Residency sets are changed in the order the driver expects (`PS4_GNM_RES_SAFE`): an allocation leaves its set in the
  commit before it is let go, and one commit never removes and adds the same allocation; removals are applied once per
  frame (`PS4_GNM_RES_FRAME_COMMIT`). `0` restores the old order (for comparisons only).
- On quit and after a crash no more GPU work is committed and the process waits up to 3 s for the work in flight before it
  ends (`PS4_GNM_EXIT_QUIESCE`, `PS4_GNM_EXIT_QUIESCE_MS`).

## Troubleshooting

| You see | Cause and fix |
|---|---|
| Nothing happens for minutes on the first start | The compile phase is quiet in the terminal. Look at the card in the game window. |
| A settings window blocks an unattended start | Set `PS4_LANG` or `PS4_NO_DIALOGS=1`. |
| The first start fails after you moved the game folder | Set `PS4_APP_DIR` to the new path. |
| Hitches in a new area | Shaders the pack did not predict. They are compiled once and kept. |
| The game feels too fast or physics misbehave | Check that your profile does not unlock the frame rate; see "Pacing and video out" on the [GNM lessons page](gnm-on-metal-lessons.md). |
| The window opens on the wrong display | `PS4_WINDOW_SCREEN` and `PS4_WINDOW_PERCENT`. |
| `go test ./...` fails in `TestKernelThreads/create` and `/suspend` | Known: these also fail on unchanged upstream on macOS 27. |

## Where to go next

- [Shader pipeline on Metal](metal-shader-pipeline.md): how the first start works and why some compiles remain.
- [GNM on Metal: lessons](gnm-on-metal-lessons.md): the driver problems we found and how they were fixed.
- [Performance results and negative results](performance-and-negative-results.md).
- [Process: testing, gates and reviews](process-and-testing.md).
