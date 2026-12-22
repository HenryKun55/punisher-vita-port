# Performance on the Mac (2026-12-17)

Where the time goes in the first mission (the in-engine cutscene that
`tools/qa/to_mission.sh` reaches), what was the port's own overhead, and what is
left. Measured on an 18-core Mac loaded by other projects: the load average is
given with every number; compare runs made under similar load.

## How to measure

```sh
cmake -S . -B build-prof -G Ninja -DPUN_PROFILE=ON -DPUN_CALLCOUNT=ON && nice -n 10 cmake --build build-prof
tools/qa/to_mission.sh build-prof <out dir> 40      # PUN_VSYNC=0 to take the display out
```

`to_mission.sh` sends `profreset` with `mark=mission`, so `<out>/pun_profile.txt`
and `<out>/pun_calls.txt` cover the 40 s in the mission only. The profile has two
columns of the same samples (one per ms): the game thread (exclusive guest
function, import or COM thunk) and the render thread (host section ids FD0000xx,
named in runtime/src/profile.c). The frame-time summary at the end of the run is
the normal build's measure (game = Present to Present on the game thread).

## Summary

| first mission, 40 s           | game thread ms/frame (avg, p50, p95) | fps  | load avg |
|-------------------------------|--------------------------------------|------|----------|
| before (0d2842e)              | 51.35 / 50.6 / 59.9                  | ~19  | 35       |
| pack only referenced vertices | 8.93 / 8.5 / 13.3                    | ~112 | 30       |
| no frame-end readback         | 8.77 / 8.7 / 10.1                    | ~114 | 29-32    |
| same, PUN_VSYNC=0             | 9.04 / 9.1 / 10.7                    | ~110 | 32-40    |

The mission now runs at the game's own frame limit (about 110 fps, see below) with
both threads mostly idle: **the 60 fps target (16.7 ms) is met with a wide margin
on the loaded machine**. Menus: 9.5 ms before, 9.1 ms after (menus.sh, load 38).

## Where the time went (before)

Profile build, mission only, load avg 28-29 (prof2):

| thread  | share of samples | what                                                    |
|---------|------------------|---------------------------------------------------------|
| game    | 95.6%            | `IDirect3DSurface8::LockRect` (waiting, see below)      |
| game    | 2.7%             | recompiled game code, all functions together           |
| game    | 1.5%             | other D3D8 thunks (Present, Unlock, draws), imports     |
| render  | 76.2%            | "pack": converting vertices for GL                      |
| render  | 8.7%             | swap                                                    |
| render  | 5.7% + 5.1%      | other commands (the readback) + GL draw calls           |
| render  | 3.1%             | idle                                                    |

The render thread was saturated and the game thread waited for it every frame.
Two causes, both the port's:

1. **Vertex ranges packed in full** (fixed in e40eadf). The game draws
   ~7150 indexed primitives per frame, and each names the vertex range
   `[MinIndex, MinIndex + NumVertices)` of a whole mesh while its indices use
   2 triangles: on average 2600 vertices in range for 6.5 indices (fvf 0x11A:
   2.65 M draws, average range 1049; 0x112: average 350; 0x142: 411). The
   renderer packed every range into the GL batch. Now pk_exec_buf numbers the
   vertices the indices reference (a generation-stamped table, no clearing) and
   packs only those (GuestVerts.src). "pack" fell from 76% to 1.5% of the render
   thread, and since whole ranges no longer fill the batches, GL draws fell from
   ~1500 to ~156 per frame (backend log: 20000 draws every 0.68 s at 19 fps
   before, 36 x 20000 over 4616 frames after).
2. **A GPU sync read back every frame** (fixed in 9010e57). At 0x510F47 (in
   f_00510D50, after EndScene, before Present) the game locks the whole back
   buffer `D3DLOCK_READONLY` and unlocks it without reading it: the usual PC
   trick to stop the CPU running ahead of the GPU. The shim answered it with a
   flush, a wait for the render thread to finish the frame, a glReadPixels of
   the frame and its conversion, and on unlock drew the converted frame back
   over itself. That one lock (that return address, no rect, READONLY) now just
   hands out the memory; READONLY back buffer locks are never written back.
   The render queue's frame slots already bound how far the game runs ahead.
   Render thread idle 18% -> 76%; frame p95 13.3 -> 10.1 ms.

Other suspects checked and found cheap: SetRenderTarget (f_00510D50 sets a
render target texture and then the back buffer once per frame; render_set_target
returns at once when the target does not change; not visible in the profile), the game thread's copies of draws ("draws copied ~316 KiB per frame":
"host batch" 0.7% of the game thread now).

## Where the time goes now

Profile build, mission only, PUN_VSYNC=0, load avg 36-39 (prof4), 8.98 ms/frame:

| thread  | share  | what                                                                |
|---------|--------|---------------------------------------------------------------------|
| game    | 81.7%  | `kernel32!Sleep` from f_00525100 <- f_00524A90: the game's limiter  |
| game    | 13.7%  | recompiled game code (about 1.2 ms per frame)                       |
| game    | 2.2%   | D3D8 thunks (PeekMessage 1.1%, DrawIndexedPrimitive 0.6%, Present)  |
| game    | 1.0%   | host renderer front end ("batch", "gl state")                       |
| render  | 75.7%  | idle (waiting for the game thread)                                  |
| render  | 7.8%   | GL draw calls                                                       |
| render  | 6.7%   | other commands (state, texture uploads, the RTT post-processing)    |
| render  | 5.8%   | swap                                                                |
| render  | 1.5% + 1.0% + 0.7% | pack, batch, index scan                                 |

So a frame costs about 1.6 ms of game thread work and 2.2 ms of render thread
work on this machine, under load; the rest is the game sleeping in its frame
limiter (f_00524A90, reading the clock through f_005DA43C and sleeping the
remainder). With vsync on (the default) the swap waits for the display instead.

### Top guest functions (prof4, mission)

Inclusive share of the game thread's samples (81.7% of them are the limiter's
Sleep, so the work is the remaining 18.3%); calls from pun_calls.txt (40 s).

| function  | incl.  | excl.  | calls (40 s) | appears to do                                                        |
|-----------|--------|--------|--------------|----------------------------------------------------------------------|
| 004DE940  | 100%   |        |              | main loop entry (WinMain side) -> 004DE790 -> 004DE2B0               |
| 004DE2B0  | 100%   |        |              | the frame: update, render, limiter (calls 00524A90 twice)            |
| 00524A90  | 81.8%  | 0.1%   |              | frame limiter: clock (005DA43C), Sleep through 00525100              |
| 00525100  | 81.7%  |        |              | `Sleep(ms)` wrapper                                                  |
| 00460DA0  | 17.4%  |        |              | game frame (calls 004DE010 and the timers/scripts around it)         |
| 004DE010  | 17.4%  |        |              | big frame body (4148 instructions): world update and render calls    |
| 00492F00  | 17.4%  |        |              | scene render: objects, cameras                                       |
| 0051C8F0  | 12.7%  | 0.9%   |              | skinned mesh draw: locks a vertex buffer, calls 0051C6F0, draws      |
| 0051C6F0  | 9.8%   | 7.7%   |              | CPU skinning: per vertex (44 bytes) blends bone matrices into the VB |
| 005A3454  | 2.0%   | 2.1%   | 436.8 M      | vector x 4x3 matrix (x87): the skinning's inner transform            |
| 0045D280  | 7.9%   |        |              | per-object update (196 x87 ops, matrix and clock calls)              |
| 004A0A10  | 7.8%   |        |              | AI/actor update loop                                                 |
| 0045CFC0  | 7.6%   |        |              | actor think (calls 004A0620, 004AA250)                               |
| 004A0620  | 7.5%   |        |              | virtual dispatch to 00495020                                         |
| 004A9F20  | 7.5%   |        |              | actor update chain (8 subsystems)                                    |
| 004AA250  | 6.9%   |        |              | actor state update                                                   |
| 00430CD0  | 6.8%   |        |              | animation / pose update                                              |
| 0053E240  | 6.1%   |        |              | render of a mesh list (514 x87 ops, 16 indirect calls: D3D)          |
| 0053DF00  | 5.7%   |        |              | mesh draw dispatcher (calls 0051C8F0 for skinned meshes)             |
| 005311C0  | 0.5%   | 0.5%   |              | x87-heavy math (bounds/visibility)                                   |

The descriptions are read from each function's shape (what it calls, its x87
density, the D3D methods it uses), not verified one by one.

Most called: 005A3454 436.8 M (about 97 000 per frame), 00540230 10.2 M (a
two-instruction getter), 00519670 2.9 M, 005DA43C 1.6 M (x87 float to int, the
CRT's _ftol), 00532B00 0.96 M, 005A34ED 0.95 M.

**CPU skinning (0051C6F0 + 005A3454) is about 70% of the game code's own time**
in this scene. It is the first native candidate for the Vita (or skinning on the
GPU), to be chosen from Vita profiles, not from these.

### Host costs now

- Game thread: PeekMessageA 1.1% (pumps SDL events), DrawIndexedPrimitive
  recording 0.6%, Present 0.3%, "batch" (draw recording, buffer copies) 0.7%.
- Render thread: GL draw calls 7.8% (~156 GL draws per frame after batching),
  other commands 6.7%, swap 5.8%.

## What is left, and what stands in the way of more

- The frame rate is now set by the game's own limiter (~110 fps) or the display
  (vsync), not by the port. Nothing of the port's costs more than ~1 ms per
  frame in the mission.
- The generated code's flags (-O2, exact x87, RelWithDebInfo) are not worth
  changing on the Mac: all guest code together is ~1.2 ms per frame here. On
  the Vita (10-20x slower CPU) that becomes 12-25 ms, with CPU skinning the
  biggest piece; PUN_X87_FLOAT and the native skinning are the levers to measure
  there.
- The game thread still copies whole vertex ranges for buffers rewritten with
  plain locks (d3d8.c draw path, copy_draws): ~316 KiB per frame, cheap here,
  worth compacting on the Vita.
- Only this scene was measured (the first mission's cutscene). Gameplay with
  more actors, and other levels, should be profiled the same way once the
  controls let the harness play.
