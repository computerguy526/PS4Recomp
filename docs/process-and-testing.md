# Process: how we tested, gated and reviewed the work

The bring-up was done in a few days by several people and coding agents working in parallel on one renderer. This page
lists the working rules that held up, and the mistakes that taught them.

## 1. Measuring

- **One machine per number, and say which.** Every number in these docs names the machine and the number of runs.
  An M4 Pro laptop and an M6 test Mac differ in GPU features (see triangle expansion on the [GNM lessons page](gnm-on-metal-lessons.md)), not only in speed.
- **In-run A/B instead of run against run.** The switch under test flips every few hundred frames inside one run, so
  both arms (switch on and switch off) see the same scene, the same caches and the same machine state. Two separate runs on a laptop differed by
  more than most effects we measured (power mode, other work, thermal state).
- **Quiet machine for timing.** Run timing tests with nothing else busy. Picture checks do not need that.
- **Short runs, stop early.** A run that has its data stops. Most of ours were 80 to 180 s. A run that is clearly not
  working is stopped at once.
- **Read the right counter.** When the encoder is the longest stage, a CP saving does not move fps; read "CP ms" per
  arm instead. Frame-gap numbers in the log are present-call times, not what the display showed.
- **Stand still for steady numbers.** Averages over a run mix in loading screens and menus. Compare windows of the same
  work count (draws plus dispatches per frame).
- **Count the expensive things in every run.** `[gnm-live] session: N live compiles`, draws skipped, peak footprint,
  longest frame. A smoke run (a short test run of a finished build) aims for 0 live compiles.
- **Memory is footprint, not RSS.** RSS showed 2.7 GB at a real footprint of 19.6 GB. A memory guard reading RSS never fired.

## 2. Proving correctness

- **Compare, do not trust.** New fast paths ran beside the old path and compared results: 0 of 1,647,396 draws differed
  for the CPU table fill, 0 of 135,346 commits for the replay thread, 0 of 256,875 for the worker pool. A fast path with
  a non-zero difference stays off.
- **Look at the picture.** One picture a second, compared with console footage after correcting for the capture's own
  brightness (the footage was 9 % brighter than console output). Where nothing is wrong our picture matched almost
  pixel for pixel; real faults showed as sharp-edged regions 2 to 3 times off, which no exposure change can cause.
- **Count one-frame faults.** Many GPU ordering faults show for a single flip. Count them per run (for example 47 of 391
  frames against 0 of 406) instead of watching.
- **Prove a translator fault offline first.** Every translator change re-makes stored shaders for all titles. We tested
  suspect kernels with made-up input against a CPU model before touching a pass, and twice the kernel was right.

## 3. Tests for every change

- Every fix lands with a focused test on synthetic data: host tests in `pkg/hosttest`, GPU tests in
  `tests/gnm_metal_test` and `tests/gnmdriver/gpu` (run by hand; they need a GPU).
- **Negative control.** Each test must fail on the old code. We kept the old behaviour in the test as a control case, or
  broke the fix on purpose and checked that the test fails. In one round, 9 deliberate faults were put into an audio
  change and 8 failed a test; the ninth hung, which showed that a guard was needed.
- **Check what the test harness passes on.** One GPU suite dropped the caller's environment variables, so "with the switch
  on" tested the defaults for days.
- **Check what the linker took.** A weak stand-in silently replaced real code (see the [GNM lessons page](gnm-on-metal-lessons.md)). The next update adds a test
  that fails if the stand-in comes back.
- Known failures are named, not ignored: `TestKernelThreads/create` and `/suspend` fail on unchanged upstream on macOS 27,
  and a few timing tests are flaky under load. Re-run before you call a failure new.

## 4. Gates before a push

Every branch passes the same checks before it is pushed:

1. `scripts/build.sh`, `go vet ./...` and `go test -count=1 ./...`.
2. `ps4-recomp build hello_world.elf`: it compiles the whole runtime and Metal driver, so a change to a driver file is at
   least compiled.
3. A privacy and content check over the files and over every added line of history: no personal paths or names, no
   game data (no shader texts or dumps, no pictures, no saves), no code for opening protected packages, no foreign project code,
   one author identity, and the AI-assistance trailer on every commit.
4. For a release, a smoke run of the shipped build with 0 live compiles, and a check that the build loads the libraries
   it should.

## 5. Review loops

- **Reading-only reviews find real bugs.** Reviewers who only read the code found, among others: a draw that could pick
  its render pass before a wait that ended that pass; a replay backend that did not forward three Metal 4 calls; a
  search that retried for ever after three refused attempts; switches parsed two ways. Each is fixed in the next update, as its own commit
  with a test and a negative control.
- **Rounds with a cap.** Code review ran in rounds (findings, fixes, review of the fixes), at most three. A round with no
  important finding ends the loop. Nits that need an in-game check are written down, not fixed blind.
- **Write down confidence.** Findings were marked "confirmed" (the code does this, read twice), "likely" (mechanism
  confirmed, effect inferred) or "lead" (not verified). Many "likely" causes of a fault turned out wrong when measured.
- **Upstream first for generic work.** Pad, window placement, audio, quit, pacing and three translator fixes went to
  upstream as six small pull requests, each reviewed in two or three rounds. The next update merges upstream into the fork so
  that the reviewed versions replace the fork's own earlier ones.

## 6. Keeping changes safe for other titles

- **Off by default, on per title.** Nearly every new behaviour has a `PS4_GNM_*` switch that is off unless a profile in
  `profiles/` sets it. With all switches off, translations are byte for byte as before.
- **Title data out of code.** Per-title values (addresses, rule tables) live in the profile or a data file, keyed by
  hashes, never in driver code.
- **Exceptions are listed.** Two fork changes apply to every title: Metal 4 as the default backend and the lane-mask
  translator fix. The README says so.

## 7. Working with several agents on one driver

- One owner per area at a time (shader preparation, CP, encoder, picture), so two people do not fix the same path two
  ways.
- Every experiment ends with a short written result: what was tried, the numbers with machine and n, the verdict. These
  pages are built from those notes.
- One current best build for all tests. Testing on an older build without saying so cost us several wrong conclusions.
- Corrections are written next to the original claim, not over it, so readers see what changed and why.
