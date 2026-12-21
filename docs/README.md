# Documentation

## Bring-up notes: a PS4 title on Apple silicon

This fork was used to bring up two PS4 titles (`CUSA08034`, US 1.00, and `CUSA02299`, 1.00 + update 1.18) natively on
Apple silicon with the Metal GNM driver. These pages share what we learned, for others who port PS4 titles to the Mac. Apart from
the setup page, they are written as general lessons, not as notes about one game.

| Page | For whom | What it covers |
|---|---|---|
| [Running a PS4 title on Apple silicon](running-on-apple-silicon.md) | players and testers | build, the ~15 minute first start, disk, memory, troubleshooting |
| [Shader pipeline on Metal](metal-shader-pipeline.md) | renderer developers | reading shader programs from the game files, translating without a draw, preparing before play, adaptive compile threads, which compiles remain and why |
| [GNM on Metal: lessons](gnm-on-metal-lessons.md) | renderer developers | pacing, compute ordering, CPU-read data, resource tables, translator faults found through the picture, triangle expansion, texture streaming, audio, quit |
| [Lessons from a second title](open-world-title-lessons.md) | renderer developers | base + update builds, tessellation (LS/HS/DS) on Metal, compressed reflection arrays, async-read snapshots, GPU timer labels, loops that wait for GPU time, barriers and clears, shader caches across sessions |
| [Performance results and negative results](performance-and-negative-results.md) | anyone optimising | where a frame goes, steps that paid off, what limits it now, ideas that did not work |
| [Process: testing, gates and reviews](process-and-testing.md) | contributors | measuring, proving correctness, tests with negative controls, gates, review loops |

All numbers come from an Apple M4 Pro MacBook Pro (24 GB, macOS 27) unless a page names another machine. Most are
single runs; the pages say so.

## Reference documents

| Page | What it covers |
|---|---|
| [GCN recompiler custom patches](gcn-recompiler-custom-patches.md) | every change to `3rdparty/gcn-recompiler` against upstream shadPS4 |
| [Completion fence validation](completion-fence-validation.md) | GPU completion fences |
| [Metal 3 hazard performance](metal3-hazard-performance.md) | hazard tracking cost on Metal 3 |
| [Neo HTILE depth clears](neo-htile-depth-clears.md) | depth fast clears in PS4 Pro mode |
| [NGS2 custom audio](ngs2-custom-audio.md) | libSceNgs2 voices, effects and reverb |
| [RDTSC lowering](rdtsc-lowering.md) | time stamp counter reads |
| [Render performance](render-performance.md) | linear texture upload |
| [Spin-wait throttle](spin-wait-throttle.md) | guest spin loops |
