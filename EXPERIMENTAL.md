# Experimental work in this fork

This branch is the fork's main line plus work that is not ready to go upstream as it is. Each part
below says what it does, where it stands and what it needs before it can be proposed upstream.
Everything here was written with AI assistance and checked with the tests named; much of it has
been run with one title only.

Parts that are already proposed upstream as separate pull requests (pad mapping, window placement,
NGS2 voices and effects, quit during a save, three translator fixes behind switches, frame pacing)
are not listed. Their upstream versions were reviewed and tidied further than the copies here.

## Renderer series (libSceGnmDriver, Metal)

Nine commits on the fork's main line (a 13-commit split of the same work exists locally for review). Most changes are behind `PS4_GNM_*` switches; a few change the
defaults (listed under "Changes every title").

| Part | What it does | Status | Needs before upstream |
|---|---|---|---|
| Indirect draws, read hazards, replicate fill | checks indirect draw arguments, drains a flattened read before a write to the same memory, fills replicated buffers on the CPU | ran in one title | split into single-topic commits; a GPU test per part |
| Shader library store, preparation before play, compile notice | keeps compiled Metal libraries and pipelines across runs, prepares recorded ones before the first frame, shows a notice while compiling | ran in one title; caches are keyed by the translator's profile | review of the cache format and its invalidation; a run of the titles in the compatibility table |
| Less CPU work per draw | lock-free texture lookups, remembered render state, 16 MiB buffer windows | ran in one title | CPU and GPU time comparison on more titles |
| Compute hazards, preparation workers, archive waits | a barrier between dependent compute dispatches; pipeline preparation on worker threads | ran in one title | GPU test for the hazard barrier on its own |
| Fast clears, shared windows, encoder wait mode, CPU index waits | clears by CP DMA, buffer windows with holes, an encoder that waits instead of splitting | ran in one title | per-part switches and tests |
| Shader and pipeline record | records shaders and pipelines by the keys the title states, for preparation on the next start; texture-detail report; Metal calls on one thread | ran in one title | review of the record format; no title data may ship with it |
| Shader lookup, read-ahead, GPU time switches, CPU fill result | faster lookup of translated shaders, reading the next ones ahead, switches for GPU timing | ran in one title | timing comparison on more titles |
| Left-out texture levels, compute queue waits | binds textures whose smaller levels are missing; waits between compute queues | ran in one title | GPU tests |
| CPU fill refinements, depth-slice clear, quick checks, relaxed maths, translation fixes | small renderer and translator fixes, most behind switches | ran in one title | split; each switch documented in `docs/gcn-recompiler-custom-patches.md` |

The commits are large and mix several topics. Splitting them into single-topic commits, each with
its own test and a run on more than one title, is the next step.

## Changes every title

- **GCN lane mask**: in predicated wave64 code, a lane outside EXEC keeps its bit of a mask that was
  saved in an outer scope. This changes the translation of every shader with that pattern, so every
  shader cache is rebuilt. Needs: a run of the titles in the compatibility table and the GPU test
  `wave_waterfall`.
- **Metal 4 by default**: the backend chooses Metal 4 where the GPU supports it (`PS4_GNM_METAL=3`
  goes back). Metal 3 cannot keep overlapping guest buffers consistent. Needs: a run of the titles
  in the compatibility table on Metal 4 hardware.

## Title modes (PS4_GAME_FPS, PS4_GAME_RES)

A table of known titles with the guest addresses of their own 60 fps or 1600x900 switch, checked by
code hashes before anything is written. Off by default. It works for one title. It is a per-title
table, so it should not go upstream as code in this form: a data file with a loader, or a patch
format the project already has (shadPS4 patch XML), would be the way to propose it.

## First-start shader preparation (tools/gnm_extract, scripts/play.sh)

`bin/gnm-extract` reads a title's shader programs out of its own game files (with the title's own,
translated decompression; no decryption), translates them and builds pipelines before the first
start, so far fewer shaders compile during play. `scripts/play.sh` runs it on the first start of a
title (on by default here; `PS4_NO_FIRST_RUN_EXTRACT=1` turns it off). Rule tables that pair
programs and pipeline states come from a recorded play of a title; such tables are kept out of
this branch. Needs before upstream: a decision by the upstream project whether such a tool belongs
in the repository, rule tables that can be made without a recorded play, and tests on more titles.

## Settings per title (profiles/, scripts/play.sh)

A settings file per title and a start script that applies it. Fork-only: the defaults are chosen
for this fork's users.
