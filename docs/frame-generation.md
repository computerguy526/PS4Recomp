# Frame generation (experimental, off by default)

`PS4_FRAMEGEN=1` makes the presenter show one generated picture between two real frames when the game
runs slowly (frames of 45 ms and more, below about 22 fps). It is meant for Macs that cannot hold a
title's 30 fps cap (an 8 GB M1/M2 in 8 GB mode). The game itself is not changed: it renders, flips and
keeps its game time exactly as before; only the display gets more pictures.

## How it works

A PS4 title does not hand its motion vectors or depth to the presenter, so the presenter estimates the
motion itself:

1. Every flipped frame is scaled to the working size (720 lines by default) and turned into a luma
   pyramid (1/2, 1/4, 1/8, 1/16 of the working size).
2. Block matching from the coarsest level down (+-64 working pixels reach at the top, sub-pixel at the
   finest level, a 3 x 3 median per level, a zero-motion candidate always tried so the HUD and static
   screens stay still) gives a motion vector per pixel: where the pixel was in the previous frame.
3. MetalFX frame interpolation (`MTLFXFrameInterpolator`, macOS 26 or later) gets the previous and the
   current picture, the motion and a flat depth, and makes the picture halfway between them.
4. A slow frame that took `k` display refreshes is shown as the generated picture after `floor(k/2)`
   refreshes and then the real frame after the rest. Frames that are fast enough are shown as before.

The generated picture includes the HUD (the title draws it into the same picture); the motion search
keeps still HUD parts still, moving HUD parts can smear. A camera cut or a pause of 250 ms or more
starts a new history; the interpolator's first three pictures after that are not shown.

What it costs: one extra picture's latency for a slow frame (the real frame waits `ceil(k/2)`
refreshes behind the generated one), the GPU time of the motion search and the interpolation per slow
frame, and about 55 MiB of GPU memory at 720 lines (33 MiB at 540).

## Settings

| Variable | Use |
|---|---|
| `PS4_FRAMEGEN=1` | Turns it on (default off). Needs macOS 26 and `PS4_PRESENT_MODE=vsync` (the default). |
| `PS4_FRAMEGEN_LINES=n` | Working height, 360..1080 (default 720). The generated picture has this height. |
| `PS4_FRAMEGEN_MIN_MS=ms` | Shortest real frame that gets a generated picture (default 45). 30 also doubles 30 fps frames. |
| `PS4_FRAMEGEN_LOG=0` | No `[framegen]` line every 10 s. |
| `PS4_FRAMEGEN_DUMP=dir:skip:count` | Test word: previous, generated and current picture of `count` generations after `skip` s (raw BGRA). |

The 10 s line: `[framegen] 10.0 s: 200 real, 190 generated (39.0 shown/s), warm-up 3, fast 7, cuts 1,
refused 0; GPU 3.10 ms median, ... ; 55.2 MiB` (GPU = motion search + interpolation + the generated
picture's present, sampled every 8th).

## Tests

`go test ./pkg/hosttest -run TestFrameGenPolicy` (words, plan on 60 Hz and ProMotion displays, cuts,
warm-up) and `tools/framegen_unit.sh` (the GPU part on synthetic pans: motion to within 0.5 pixels,
the generated picture against the true middle frame).
