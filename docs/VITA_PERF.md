# Performance on the Vita path (2026-12-18)

Goal: a locked 30 fps through the first mission (gameplay and cutscenes) on the
console, without hitches. This page says where the time goes on the Vita build,
what was changed and what is left. Mac numbers are in docs/PERF.md.

**Vita3K is not the console.** Its CPU runs at the MHz asked (444 here) but its
caches, its GPU and its memory are the Mac's: its numbers give shares and counts
(which thread, which function, how many draws), not the console's frame time.
The console decides; the build and the steps to measure it are below.

## How to measure

Vita3K (on the Mac), the profile build, the scripted path to the first mission
with the profile restarted when the mission starts (`profreset` with
`mark=mission`), 60 s in the mission:

```sh
export VITASDK=$HOME/vitasdk PATH=$VITASDK/bin:$PATH
cmake -S . -B build-vita-prof -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake \
      -DPUN_PROFILE=ON -DPUN_CALLCOUNT=ON
nice -n 10 cmake --build build-vita-prof
S="20000:shot=00_movie,84000:shot=01_profiles,85000:key+CD,85200:key-CD"; t=88000; n=2
for name in profile_selected apartment war_zone briefing start_mission cutscene; do
  S="${S},${t}:shot=0${n}_${name},$((t+500)):key+1C,$((t+700)):key-1C"; t=$((t+8000)); n=$((n+1)); done
S="${S},${t}:mark=mission,${t}:profreset,$((t+30000)):shot=09_mission_mid,$((t+60000)):mark=end,$((t+61000)):quit"
BUILD=build-vita-prof TIMEOUT=900 tools/qa_vita3k.sh "$S" /tmp/vita_prof
cp build-vita3k-qa/fs/ux0/data/punisher/calls.txt /tmp/vita_prof/
```

`profile.txt` has the game thread (exclusive guest function, import or COM
thunk; inclusive guest functions; callers) and, in the same samples, the render
thread (host sections FD0000xx, "vgl" = inside vitaGL, named in
runtime/src/profile.c). The log has the frame times (`frametime 10s`), the draw
path counters (`d3d8 draws`, `backend:`) and the memory.

### On the console

1. Install `build-vita-prof/punisher.vpk` (the profile build) over the game.
2. Play to the first mission. Once in it, press **L + R + Triangle**: the profile
   restarts from there (the log says `profile: restarted`).
3. Play 1-2 minutes (gameplay and the cutscenes), then quit from the game's menu
   (or just close the app: the files are rewritten every 10 s).
4. Copy back `ux0:data/punisher/profile.txt`, `ux0:data/punisher/calls.txt` and
   `ux0:data/punisher/punisher.log`.

Settings in `ux0:data/punisher/punisher.cfg` (one per line) for the comparisons:

| line | effect |
|---|---|
| `cpu_mhz=240` / `333` / `444` | ARM clock (default 444; the log says what was set) |
| `fps=30` / `60` / `0` | frame pacing: every 2nd vblank (default), every vblank, none |
| `native=0` | hand-written natives off (skinning, vec4 x mat4, inflate) |
| `native_simd=0` | skinning without NEON (the scalar native) |
| `native_check=1` | natives checked against the game's code (slow; counts in the log) |
| `native_static=0` | the static meshes' strips drawn one by one again (see "The jungle", below) |
| `cutout_blend=0` | alpha-tested draws that write depth (foliage) drawn without their blend (opt-in; for the console's GPU) |
| `near_clip=1` | near-plane clipping on the CPU again (off by default since it cost ~13 ms of the render thread; GXM clips at z = 0 itself) |

The most useful console run: the profile build three times in the mission, with
`cpu_mhz=240`, `333` and `444`, copying back the three `punisher.log`
(`frametime segment` lines) and `profile.txt`.

Vita3K at 240 MHz: `MHZ=240` (the emulator's instruction rate) and
`CFG="$(printf 'front_touch=0\nrear_touch=0\ncpu_mhz=240')"` for
tools/qa_vita3k.sh; `VITA3K_PROFILE=<file>` makes Vita3K write its own profile
(guest PCs, instructions per thread), symbolized with the ELF
(`arm-vita-eabi-nm`). Caveats:

- **Frame times need `CORES=8`.** Vita3K's speed mode lets only `VITA3K_CORES`
  (default 3) guest threads run at once, through one counting semaphore that
  ignores the threads' affinities. With 3, the render thread spent ~60% of the
  mission waiting for a slot (macOS `sample` of the emulator) while the threads
  holding slots added up to ~1.2 cores: the game and render threads ran in
  turn (26 + 22 ms of instructions -> ~45 ms frames), which the console, with
  the game on core 0, GL on core 1 and audio/Bink on core 2, does not do. With
  `CORES=8` the same build holds 33.3 ms. To be fixed in the Vita3K fork.
- **The profile is keyed by (thread, pc)** and prints the last LR seen for each
  pc: difference two snapshots by (thread, pc), never by (thread, pc, lr) (an LR
  change would count the pc's whole cumulative weight again: that is what made
  memcpy, a texture hash loop and the game thread look 2-3 times larger here
  before). Take the window inside the mission (~35 to ~50 s in, not the
  loading before it) and the frames drawn in it from the log's
  `frametime 10s` lines.
- The model is one instruction per cycle (the A9 does less); HLE calls are
  billed as guest time (sceGxm calls a fixed cost, memcpy at 400 MB/s); the GPU
  is not modelled unless `VITA3K_GPU_SCALE` is set.

## Where the time goes (first mission, Vita3K)

The game issues ~5300 draws a frame in the mission before #13's strip lists
(~1000 after), skins ~27000-32000 vertices a frame and keeps inflating packed
files while playing.

Mission, 444 MHz model (first measures, before this work): 244 ms a frame on
average, p50 107 ms.

Now (main with #13, near_clip off), 240 MHz model, 40 s inside the mission,
instructions per frame:

| thread | ms/frame at 240 M instr/s | main items |
|---|---|---|
| game | 25.8-26.5 | skinning 5.9, d3d_draw_strips 2.7, memcpy 1.9, inflate 1.5 |
| render | 22.0 | pack_guest_to 7.4, pk_exec_buf 5.7 (index compaction), append_indices 3.2, sceGxmDraw 1.2, vitaGL ~1 |
| audio mix / Bink | 1.6 / 2.1 | |

Frame time, same build, `CORES=8`: 33.2-33.4 ms in the mission (30 fps held,
p50 33.7, the 60 s segment's average 38.2 with the loading hitch at its end).
With the default 3 core slots: p50 43 ms (the limiter above).

## Gameplay: the alley (resident vertex ranges and index lists)

The segment above is the mission's cutscene. In gameplay, after it, the first
alley is heavier: ~1100 draws a frame, ~250000 vertices and ~390000 indices
packed every frame. `vita_mission.sh 0` at 240 MHz with `CORES=8` and
`overlay=1` (frames from the `perf:` lines, profile window inside the alley):

| build | frame (wall) | render thread busy | GL draws | render thread, instructions |
|---|---|---|---|---|
| before (e75c69d) | 88-92 ms | 88-92 ms | ~630 | pack_guest_to 22, pk_exec_buf 18, append_indices 17, vitaGL+GXM ~8 |
| vertex ranges resident (638136f) | 65 ms | 65 ms | ~700 | pack_guest_to 6.4, append 25, pk_exec_buf 19 |
| + index lists resident | 42-48 ms | 38-42 ms | ~905 | ~33 ms: sceGxmDraw 5.5, pack_guest_to 4.4, pk_exec_buf 3.5, bk_draw 3.4 |
| + consecutive resident draws merged (e36707d) | 47-61 ms (machine load ~30) | 34-40 ms | ~699 | ~29 ms: pack_guest_to 3.7, sceGxmDraw 3.5, pk_exec_buf 2.9, bk_draw 2.1 |

Wall times there were taken with the machine at load 25-40 (other projects
building), which stretches them; the instruction profile does not depend on
it. The frame is now held by the game thread (~32 ms of instructions in the
alley: skinning 4.2, d3d_draw_strips 1.7, memcpy 1.3, game code), not by the
render thread.

How it works (render_gl.c, "resident vertex ranges"): ~80% of an alley
frame's vertices come from vertex buffers the game does not touch between
frames (not DYNAMIC, read in place). Each range of such a buffer is packed
once per buffer version into a 16 MiB pool reserved with the vertex arena, and
each index list of an unchanged index buffer is converted once (rebased,
strips and fans as lists without their degenerate triangles). A draw of both
then copies nothing: it opens a batch pointing at the cached list; when the
next draw uses the same range with the same state, the two lists are copied
into the stream storage and drawn as one. Buffer versions (`gen`) are unique
among buffers, so a buffer created at a freed address never matches a cached
range. `gpu_vb=0` in punisher.cfg turns it off; on the desktop it is off
unless `PUN_GPU_VB=1` (there the gameplay segment is unchanged, 8.6 ms
average, but the mission load frame took 16-23 s against 8-9).

In Vita3K (not on a real Vita, where the same shot was checked right at 30 fps)
the first shots after a scene loads draw stretched triangles and false colours
with the resident ranges: mission 0's street shot after the opening skip, in
every run, a few seconds into the shot; with `gpu_vb=0` it is right. The cause
is not found. Ruled out: the pool's memory (16 MiB taken without the pool
leaves the shot right), freed pool memory reused before the GPU is done (it now
waits for vitaGL's scene fence), the render thread reusing a freed buffer name
(it now takes fresh ones), the index lists drawn from the pool (copied to the
stream storage: still wrong), Vita3K's memory-mapping mode. The workaround,
`gpu_vb_settle=1` in punisher.cfg (off by default; tools/qa_vita3k.sh turns it
on), holds the resident draws off for 300 frames (~10 s; 2 s was not enough)
after any render-thread frame over 250 ms (a load). Those 10 s are slower
(mission 4 without the resident ranges: render ~65 ms a frame in Vita3K), so it
is for emulator QA only. With it the street shot is right in three runs, and
mission 4's gameplay segment is unchanged (render cpu 23.46 ms, game frame
40.5 ms at 240 MHz, host load 14-21; no hold in the segment).

The pool is reserved up front on purpose: `vglForceAlloc` in the middle of the
game, when vitaGL's pools run short, does a glFinish and waits for its garbage
collector's semaphore, signalled from this same render thread. The first
version allocated each range that way and the game hung at the mission's
loading (both threads at 0 instructions in the profile).

Checks: Mac A/B in the same paused frame (feature toggled between two
screenshots): 0 differing pixels for vertex ranges (~193000 draws through
them), index lists (~179000) and merged draws (~192000).

The Vita3K screenshots of these `overlay=1` runs came out black (before this
work too); pictures were compared on the Mac. Cause, fixed since: the game
presents with its scene texture still the render target, so the present binds
the screen again, and vitaGL starts a new GXM scene on it that does not load
what the screen held; a scene only starts with a draw, and the overlay was that
draw (its numbers over black). The frame's end draws on the screen (overlay,
bars outside a 4:3 image) are now made when the game leaves the screen for a
texture, while the screen's scene still holds the frame (render_set_target),
and at the present only when the screen stayed bound.

## What changed (commits on this branch)

| change | measured |
|---|---|
| Native skinning (0x51C713 block, NEON per bone count) + vec4 x mat4 native | Mac check 0 differ, max 2 ulps; skinning 15.9% -> 1.8% of the game thread's samples (240 model) |
| General path decodes only the referenced vertices, in place | render thread decode 33% -> 0.9% |
| Frame pacing on vblank (fps=30 default) | menus 33.4 ms p50 (were 16.6) |
| Hot code order (tools/recomp/hot_order.ld) | |
| Critical sections without a system call | ~20% of the game thread's samples at 240 -> ~0 |
| Inflate on the host's zlib | 9.1 -> 4.1 ms/frame; 2001 files identical |
| Mirror check on 1 KiB slices | memcmp 6.0 -> 0.9 ms/frame |
| cpu_mhz=, near_clip=, native_simd= | for measuring on the console |
| Index loops per primitive, degenerate strip triangles dropped, compaction reading the game's indices | Mac A/B 0 differing pixels; append_indices 8.3 -> 7.2 ms |
| Linker gap after the code (platform/vita/sce_gap.ld) | vita-elf-create failed on some code sizes (see below) |
| No CPU near-plane clipping by default (near_clip=1 brings it back) | render thread 34.9 -> 22.0 ms (cutscene segment) |
| Resident vertex ranges and index lists, merged resident draws | alley render thread 90 -> 34-40 ms wall, ~29 ms instructions (section above) |

**Before measuring in Vita3K, check the date of `punisher.vpk`.** Until
`sce_gap.ld`, vita-elf-create could fail ("Cannot allocate N bytes for SCE
data at end of segment 0; segment 1 overlaps") while the ELF itself linked:
the old .vpk stayed and tools/qa_vita3k.sh installed it without a word.

### Tried and dropped: a per-frame vertex range cache

Of the ~6500 draws a frame in the mission, ~5700 come from vertex buffers the
game rewrites every frame (skinned meshes, CPU-lit vertices), ~800 from
unchanged buffers, so "static geometry resident in GPU memory" covers little of
the work. A cache that packed each buffer range once a frame (draws then only
appending indices, windows of 65536 vertices) gave identical pictures (Mac A/B
in the same frame: 0 pixels) and the same GL draw count (~650 a frame), but
made the Vita3K render thread slower, 73 -> 98 ms: a range has ~4 times the
vertices its draws reference, and computing its bounds for the near-plane test
cost more than the compacted per-draw packing it replaced. Not committed.

What does cut the render thread is fewer draws: #13 merges each skinned mesh's
~700 strips (each naming the whole ~6400-vertex buffer) into one list draw on
the game side; those then take one compaction-free pack (BATCH_MAX_V is 16384).

## The game thread under 30 ms at 240 MHz (strip lists, skinning)

Method: Vita3K at 240 MHz (`MHZ=240`, `cpu_mhz=240`), the first mission 60 s,
`VITA3K_PROFILE` (cumulative, rewritten every 5 s: snapshots kept); the
difference of two snapshots ~35 and ~50 s into the mission, its instructions per
thread divided by the frames drawn in between (from the log's frame lines) and
by 240 M instructions a second: ms/frame "at 240".

| | game thread | render thread |
|---|---|---|
| before (merge b8ab5bd) | 54.3 ms/frame | 56.8 |
| skinned strips as one triangle list per run | 28.9 | 32.5 |
| skinning 3-4 bones in assembly | **25.1** | 35.7 (#11's work since) |

1. **One draw per strip.** 0x0051C8F0 draws a skinned mesh with one
   DrawIndexedPrimitive(TRIANGLESTRIP) per strip, ~700 a mesh, ~5000 of the
   ~5300 draws a frame, each paying the COM thunk, the state check and
   pk_record_buffers. Its two strip loops are native block hooks
   (runtime/src/native_strips.c) handing the run to `d3d_draw_strips`
   (d3d8.c): one TRIANGLELIST, indices built in the frame's memory with the
   strips' winding. Per-draw path 15.6 -> 3.2 ms; draws recorded ~1000 a frame.
   Off when a draw bisection (`skip=A-B`) runs, since it counts the game's draws.
2. **The skinned vertex buffers.** Their only unreported writer was 0x0052EC50
   (position patches once a frame), now reported (block hook, never takes
   over). 069A0590 (point 4 of the old list) is not a skinned buffer: it is the
   sprite ring of 0x00519AA0, NOOVERWRITE, and its draws copy only their small
   ranges. The skinned buffers are still copied whole each frame (~600 KB,
   `sceClibMemcpy` 1.7 ms of the game thread): the skinning rewrites all of them
   each frame, so a mirror would copy the same bytes.
3. **Skinning layout.** Every vertex is needed (no mesh is skinned twice a
   frame; stats=1 now counts vertices: ~32000 a frame at most). The groups are the
   mesh's strips, 3 to 5 vertices each, so keeping the bones' rows in registers
   over a group saves little; with 3 or 4 bones GCC spilled the 12-16 rows and
   moved the weights through memory (~70 instructions a vertex). Passes per bone
   were tried and were slower (13.6 ms against 9.4: global reloads, positions read
   again per pass). Kept: 1-2 bones in C with lane operands, 3-4 bones in a short
   ARMv7 assembly block (a vldmia per bone matrix). Bit-identical to the previous
   native (every mesh compared: Mac 39500, Vita3K 3500, 0 words differ).
   Skinning 9.4 -> 5.3 ms/frame.

What remains on the game thread (25.1 ms at 240): skinning 5.3, d3d_draw_strips
2.5 (index building), sceClibMemcpy 1.7 (skinned buffers), inflate 1.7 + adler32
0.4, f_005A34ED 0.9 (matrix product), f_00529800 0.6, strstr (f_005DAD60) 0.5,
emutls 0.4, then a long tail of game functions under 0.5 ms each. Natives of
those would give ~2-3 ms more; the game thread already fits 30 fps with ~5 ms
to spare in this model, so splitting it over more cores (ESTUDO-PORTS-VITA.md
section 3) is not needed for it. The render thread (35.7) is #11's.

Mac (QA scripts, screenshots against main: only timing differences): gameplay
8.41 ms avg (main 8.45), mission 8.39 (8.38), mission_select 3 and 10 8.49
(main 8.92 and 8.64).

## The game thread in gameplay, missions 0 and 4 (#14)

Goal: the game thread at most 25 ms a frame at 240 MHz in gameplay (not only
cutscenes), in the first mission and in a heavy one. The heavy one is mission 4,
Grey's Funeral Home: ~20 characters on screen (the mourners, then the fight),
~56000 skinned vertices a frame, ~1900 draws.

Method: `tools/qa/vita_prof.py` around `tools/qa/vita_mission.sh` (Vita3K,
`MHZ=240 CORES=8`, `cpu_mhz=240`, `ROUNDS=3`, `KEYS=12` for mission 4's "sit
up"), release build (`build-vita`, symbols from its ELF):

```sh
python3 tools/qa/vita_prof.py run /tmp/m4p -- bash tools/qa/vita_mission.sh 4 /tmp/m4
cp /tmp/m4/punisher.log /tmp/m4p/
python3 tools/qa/vita_prof.py report /tmp/m4p build-vita/punisher --from 0 --to 60 --top 40
python3 tools/qa/vita_prof.py report /tmp/m4p build-vita/punisher --lines pk_record_ex     # by source line
python3 tools/qa/vita_prof.py report /tmp/m4p build-vita/punisher --mark shot=03_cutscene --from -2 --to 8
```

`run` keeps every rewrite of Vita3K's profile (snapshots) and the host time of
each log line; `report` takes the two snapshots around a window of the log's
time from a mark and divides the instructions by the frames drawn in between
(`frametime 10s` lines). Use a profile directory other than the QA script's
out directory (vita_mission.sh empties it). Vita3K samples every 20000
instructions and bills a sample to the last pc of its block, so `--lines`
points at the end of a basic block (an x87 compare often), not at one line.

| game thread, ms/frame at 240 | mission 0 (alley) | mission 4 (funeral) |
|---|---|---|
| before (e603ce1, profile build) | 26.1 (worst 10 s: 33.5) | 54.8 |
| strip lists kept by mesh and pieces | | 4.4 -> 0.2 ms of strip work |
| skinning and its copies on a worker (core 2) | 19.9 | 43.6 |
| no wait at the skinning's own Lock, no emutls per host call | 16.9 | 35.5 |
| native mat4 product, ADPCM loops, _ftol2 inline, inline state compares, index switches | | 29.8 (release) |
| **now** (release, the mission's fight from the new vita_mission.sh) | **14.6** (worst 10 s: 17.5) | **~31** (10 s windows 30.9-36.6) |

Mission 4's last line is a different scene from the ones above it: the new
`vita_mission.sh` (event driven, on main since this work started) reaches the
fight (mourners running, shooting, AI and collision queries); the older script
left them standing in their pews (29.8 ms there). In the fight the frame still
holds 30 fps in Vita3K (297-299 frames per 10 s after the first 20 s); the 25 ms
target is not met there.

Cutscenes (#13's run: the first mission's start, 60 s after `mark=mission`,
the cutscene and its walk-in): game thread 8.8-9.1 ms/frame (#13: 25.8-26.5),
300 frames per 10 s.

What changed, by commit (numbers in each message):

1. **Strip lists kept across frames** (d3d8.c `d3d_draw_strips`, native_strips.c):
   keyed by the mesh and its run of pieces plus the index buffer's serial,
   block and version; a hit skips building the strip list. memcmp and
   hashing gone (mission 4: 125400 of 125400 runs from kept lists).
2. **Skinning on a worker thread** (runtime/src/native_skin.c, `pun_skin` on
   core 2): the skinning block queues a job with a snapshot of the bones it
   reads; a draw of a skinned buffer queues the copy of its vertices after
   it, and the render thread waits for that copy (`pk_exec_skin_wait`, a
   command of its own, recorded by the game side). Any other Lock, Release or
   general draw path of a skinned buffer waits for the worker first; the
   skinning's own Lock (returning to 0x0051C713) does not, since jobs run in
   order and the meshes of one model share a buffer (waiting there was 66% of
   the game thread). `skin_async=0` in punisher.cfg (PUN_SKIN_ASYNC=0 on the
   desktop) skins inline; `skin_async=2` also skins inline and compares the
   worker's result (Mac mission 4: 84686 meshes, 0 differ).
3. **g_current_thunk is not `__thread`** (an emulated TLS call per host call
   on the Vita, 1.1 ms/frame).
4. **Native 4x4 matrix product 0x005A34ED** (NEON; difftest 852757 calls, 0
   differ), **MS ADPCM decoding** without a division per sample (bit-exact on
   200000 random blocks), the statically linked **_ftol2** inlined like the
   imported _ftol, **inline 32-bit compares** in the transform, material and
   light setters (newlib's memcmp is a byte loop behind a call).
5. **Jump tables as a switch on the index** (gen.py): the bytecode
   interpreters below spend their time in x87 math, not in the dispatch (-0.15 ms).

6. **x87 compares straight from the compared values** (gen.py): MSVC's
   `fcomp; fnstsw ax; [fstp st(0)]; test ah, K; jp/jnp` no longer builds the
   status word (rt_fstsw 6678 -> 3691 and rt_parity 4981 -> 101 in the generated
   code); within the run-to-run spread of the fight.
7. **Stack slots in C locals** (tools/recomp/locals.py, `PUN_RECOMP_LOCALS`, on by
   default for 0x0055A470, 0x0057ECA0 and 0x00589CD0): the recompiled code keeps
   locals in guest memory, where the C compiler must reload them around every
   store through a guest pointer; slots whose address never leaves the function
   become C locals (registers). The analysis follows esp's static offset (calls:
   the callee's `ret N`, or the pushed arguments with a run-time esp check),
   keeps in memory what is lea'd or indexed (per-function ranges for these
   three), what a callee reads (its arguments, computed from its code: the C
   runtime's math helpers read their caller's frame), what may be read before
   it is written (stack garbage the game really reads) and overlaps. In a
   PUN_DIFFTEST build the locals version runs as the native version of the
   function. The three tree walkers (collision queries, Havok MOPP-like):
   difftest 163000 top-level calls with their recursion, 0 differ; mission 4's
   fight, two runs each side: the three together 3.53 / 3.88 -> 2.52 / 2.84
   ms/frame (-1.0 ms; 0x55A470 and 0x57ECA0 -35 %, 0x589CD0 -20 %).
   The frame left behind must stay the recompiled code's: the game reads stack
   it has not written (0x4A6800 found 0x4084E0's temporaries there), so every
   ret stores the slots back, and the slots not written on every path are loaded
   when the frame is created. With that, the three functions take 8.9 / 9.4 % of
   the game thread in the fight (11.2-11.7 % without locals, 8.2-8.7 % without the
   store-back).
   `PUN_RECOMP_LOCALS=all` (597 functions) passes the broad difftest on the Mac
   (116 functions exercised, no difference but the older natives 0x527B00/60/70),
   and has a run-time esp check after guessed calls; it is not the default yet:
   it needs a full Vita3K run and a measurement first.

Mission 4's fight after merging main on 2026-12-18 (widescreen culling at the
widened view, bb40c5b, and the render pool changes) is heavier: ~36-37 ms/frame
at 240 MHz on the game thread (more objects drawn and skinned; the game thread
waits for the skinning worker 10852 times in a run against 3992 before).

Tried and dropped: **x87 registers as float** (`PUN_X87_FLOAT`, whole game):
mission 4's fight 30.3-30.7 against 30.9-31.7 ms, ~0.7 ms for a change of
precision in physics, collision and AI code. Not worth the risk.

What is left on mission 4's game thread (~31 ms in the fight before item 7, ~30
after it; flat profile):
two recursive bytecode interpreters of the same family, 0x00589CD0 (1.9 ms)
and 0x0055A470 (1.6 ms; 32 and 23 handlers over a 108-opcode byte table, x87
box and plane tests: collision or visibility queries), 0x0052CB20 (via
0x00529800, 1.3-2.0: per-model light and bone setup), pk_record_ex 1.3 and
render_pk_prepare 0.5 (per draw), the game's render-state wrappers
0x00519670 / 0x00517D60 / 0x00518470 / 0x00519870 / 0x00519CA0 (0.6-0.9
each, thousands of calls a frame), thunk_run 0.5-0.9, then game code under 0.7
ms each. sceClibMemcpy (copies of rewritten vertex buffers) is billed by Vita3K
at 400 MB/s and is no measure of the console. Getting the fight to 25 ms takes
natives of most of these (each verified with difftest), ~0.3-1 ms apiece.

Mac (QA scripts, same pictures): gameplay.sh 8.56-8.61 ms; mission_select.sh 4
on a quiet machine 8.94 against main's 9.06 (another run with load 10: 10.08
against 8.37, p50 8.3 both: hitches from the machine, swap-block up to 118 ms).

## What is left (by size)

1. **The render thread** (~29 ms in the alley): per GL draw in vitaGL/GXM
   (~700 draws: sceGxmDraw, bk_draw, reload_ffp_shaders, vertex streams, ~10
   ms), then packing what still changes every frame (skinned meshes, sprites:
   pack_guest_to 3.7) and the remaining non-resident draws (pk_exec_buf 2.9).
   __udivmoddi4 (0.9 ms) is a 64-bit division per draw somewhere in the path.
   The game thread (~32 ms there) is now the one that holds the frame.
2. ~~Per-draw cost on the game thread~~, ~~skinning~~, ~~069A0590 copied~~:
   done by #13, see the section above.
5. **Clears**: ~4 full clears a frame, ~5 ms each in Vita3K. glClear itself is
   cheap in vitaGL; the cost is the render-target switch around it (the
   shadow/RTT target: vitaGL ends one GXM scene and begins another), which
   Vita3K emulates expensively; the console's cost is unknown.
6. Vertex arena: 12 MiB vertices + 3 MiB indices per segment now (#12). No
   glFinish/glFlush or framebuffer switch may happen in the middle of the 3D
   scene (the depth buffer is lost): code here must fall back to client arrays
   when the arena is full, never call arena_next() mid-scene.

## Clears and GXM scenes per frame

On a real Vita the slow stretches of mission 0 (render cpu 29-43 ms with no swap
wait) spent up to 2.8 s per 17 s inside glClear: in vitaGL a clear on a target
with nothing drawn yet opens a GXM scene, and the new scene waits there for the
GPU. The log has, every 300 frames, the frame ends at which the GPU was still on
the frame before (vitaGL's scene fence), the scenes per frame and the time inside
clears.

A gameplay frame clears its back buffer and then draws into a 640x480 texture
(a scene holding only that clear), and clears that texture's colour and depth
separately (two full-screen quads). Full clears are now deferred (render_backend.c,
punisher.cfg `lazy_clear=0` turns it off): kept as pending for their target and
done, colour and depth in one glClear, right before the first draw on it; a
texture's at the latest when another target is bound (done later, it would
rebind that texture in the middle of another target's scene), the window's at
its first draw. Vita3K, mission 0 gameplay at 240 MHz: 6.00 scenes a frame
before, 5.00 after; a quarter of the clears merged into another; the same
images (cutscene, street, gameplay, in-game menu, its dialog: under 0.3% of the
pixels differ, the world's own animation).

## The frozen pause

Paused (the pause menu, the options under it, the tutorial's tip boxes) the
world stands still, but the game draws all of it every frame under the menu:
a gameplay frame's cost (render cpu ~24 ms in mission 0) for a still picture.
On the Vita (d3d8.c, punisher.cfg `pause_freeze=0` turns it off) a frame a few
frames into a pause (the game's pause flag, byte 0x736109) is watched: at the
first pretransformed draw into the texture that got the 3D (the scene target),
its colour is kept in a texture of its own. Later paused frames drop the draws
before that point and draw the kept picture back instead; the HUD, the menu and
the composite are drawn as usual. A frame drawn otherwise (the screen or 3D
after that point) ends it until the game is unpaused. Vita3K, mission 0, 240 MHz:
render cpu in the pause menu 24.2 ms before, 3.2 ms after (options 24.4 -> 3.4,
tip boxes too); images the same (pause menu 0.28% of pixels differ, options 0%,
tip box and street ~0.25%: the world's own animation between runs).

## The jungle: mission 9, Grand Nixon Island (#22)

A player reported 5-12 fps on a console in this mission (mission 0 holds 30). The
mission is index 9 of the war zone (`tools/qa/vita_mission.sh 9`).

**What a jungle frame is** (the d3d8 trace of one gameplay frame, `TRACE=1`): 1532 GL
draws (mission 0's alley: ~400-580), 133 000 vertices and 71 000 triangles in the main view, plus
~260 draws into the 256x256 shadow texture. 957 of the draws are foliage and sprites with
the blend and the alpha test on and the depth write on (alpha >= 160), 424 of them single quads of
4 indices. Per-draw state is not the cost (the render thread's profile, 25 s: host batch 10 %,
"draw: depth/offset" 8.6 %, vitaGL uniforms 6.9 %, programs 6.7 %, index scan 5.3 %, textures
3.8 %, sceGxmDraw 3.7 %): it is the count, each draw pays all of them.
In Vita3K at 444 MHz the render thread, not the game thread, holds the frame
(render cpu 27-29 ms, swap wait ~6 ms; avg frame 37 ms against mission 0's 33.4 ms, whose
render cpu is 6-9 ms). The same build on the console is far slower than that, so the rest is
the console's: draw cost in vitaGL/GXM and the GPU's fill rate behind 387 blended and
alpha-tested draws of foliage over each other (Vita3K cannot show the latter).

**What changed**

1. **Static meshes' strips as one list** (native_strips.c, `rt_block_static1/2`, BLOCK_HOOKS
   0x51C4D5 and 0x51C5C6): 0x0051C2D0 draws a static mesh (foliage, rocks, 32-byte
   vertices) with one DrawIndexedPrimitive per strip, two passes, nothing between the calls: the
   same loops as the skinned meshes' 0x0051C8F0 (strips of 2 triangles), now handed
   to `d3d_draw_strips` as one triangle list kept across frames. 822 of the frame's 1532
   recorded draws went (trace: 1532 -> 962). The registers and locals the loops leave are
   written back (comment on `static_group`). `native_static=0` / `PUN_NATIVE_STATIC=0`
   turns it off. Mac, same script (mission 9), 600 frames: draws recorded 951 008 -> 606 910
   (-36 %). **On the Vita the GL draws do not change** (1150-1200 a frame, off and on): the
   resident batcher (render_gl.c) already joined consecutive draws of one range and state into one
   GL draw. What goes is the game thread's and the command queue's per-draw work (COM thunk,
   pk_record, one queue command each): Vita3K, 444 MHz, four runs alternating off/on, render cpu
   29.1 / 26.9 ms (off) against 27.9 / 23.8 ms (on), frame time 37.4 / 36.9 against 37.6 / 35.3 ms
   (the Vita3K frame is held by the vsync; the console's is not). Pictures: the first gameplay
   shot differs from the off run by 0.15-0.7 % of the pixels over 8/255 (two off runs differ by
   0.73 %: the world's own motion); Mac side by side, the foliage is the same.
2. **cutout_blend=0** (punisher.cfg, `PUN_CUTOUT_BLEND=0` on the desktop; render_backend.c):
   alpha-tested draws that write depth are drawn without their blend. Not the default: the leaves'
   edges (alpha 160-255) become fully covered. It is for the console, to see whether the GPU
   (not the CPU) holds the jungle; the numbers of a console run with it on and off settle
   whether it should be a menu option. Vita3K, same script, 444 MHz: render cpu 28.7 -> 25.5 ms, frame
   37.8 -> 35.9 ms, 1 % of the pixels over 8/255 (0.04 % over 24) of the default's picture (the GL
   draws: 1205 -> 1144 a frame).
3. **The log** (for the console): every 300 frames `render (300 frames): ... N GL draws and N
   vertices a frame` and `render: vitaGL free: cdram/ram/slow/external KiB` (a texture that finds
   CDRAM full goes to slower memory); the memory line now says the heap's size and the room left
   (`heap 278528 KiB, room left 93352 KiB`: "KiB free in it" counted only what the
   arena taken so far held, 1.4 MiB, which is not the heap's headroom); a failed malloc /
   calloc / realloc / memalign is logged as `MALLOC FAILED: malloc(N bytes) called from ADDR` with the
   memory line after it (runtime/src/memory.c, wrappers linked in all Vita builds except
   PUN_MEMTRACE).

**Memory in the jungle** (Vita3K, 444 MHz): newlib 185 MiB in use of a 272 MiB heap (160 MiB of it the
guest's memory), 93 MiB left; the system's main memory is vitaGL's but 24 MiB (the
`ram_threshold` of vglInitExtended). Nothing near a malloc failure in 6 runs, with
CORES=3 (Vita3K's guest threads on 3 cores) included.

**The crash on 3 cores** was not reproduced (Vita3K with 3 cores, jungle: no crash, 36.6 ms
frames). Without CapUnlocker the movie decoder, SDL's audio thread and the skinning worker all
share core 2 (docs/VITA.md). What to ask a player who crashes: `ux0:data/punisher/punisher.log`
(its last lines say the memory, the frame times and now any failed allocation), the
`psp2core-*.psp2dmp` crash dump the console writes to `ux0:data` (with the build's version;
the program counter and LR in it map to functions with `arm-vita-eabi-addr2line -fe
build-vita/punisher`), and whether CapUnlocker was on (`vita: movies and sound on core N`).

## Every mission, Vita3K at 444 MHz (#25)

`tools/qa/vita_bench.sh <mission>...` runs `vita_mission.sh` for each mission in Vita3K at 444 MHz
(`MHZ=444 CORES=8`, `overlay=1`), under the machine's lock (`mkdir /tmp/pun-vita3k.lock`), keeps the
instruction profile (`vita_prof.py`) and prints one row per mission (`bench_log.py`: fps, frame, p50/p95,
draws -> GPU draws, GPU lateness, the instruction ms per thread 3-25 s into play). Needs the QA copy
of the installation with the profile "V PIRATE" (`gamedata/qa`: symlinks to the files, a `profiles/`
folder of its own with `V PIRATE.pun`; without it every mission index lands on mission 0), and
`MENU_WAIT` (ms after each menu Enter, 20000 in the bench) on a loaded machine.

Read the numbers as shares, not as the console's frame time (see the top of this page): ms/frame of
guest instructions at 444 MHz (one instruction per cycle). The scene of the script varies 10-15 % from
run to run (where the character stands and what is in view) and the host's load stretches wall times
(mission 4 read 25.8 fps at load 40 and 30.0 at load 14), so an A/B needs the same mission twice.

| mission | game thread | render thread | draws -> GPU draws |
|---|---|---|---|
| 0 Crackhouse | 11.5 | 6.8 | 364 -> 223 |
| 1 The Chop Shop | 19.5 | 15.8 | 2177 -> 667 |
| 2 Lucky's Bar | 15.3 | 9.8 | 443 -> 338 |
| 3 Central Zoo | 15.4 | 18.5 | 602 -> 274 |
| 4 Grey's Funeral Home | 24.2 (19.8 in a second run) | 13.3 | 1473 -> 660 |
| 5 Gnucci Estate | 15.1 | 17.2 | 684 -> 239 |
| 6 Pier 24 | 12.4 | 9.7 | 2611 -> 1373 |
| 7 The Igor Baltiysky | 17.2 | 13.0 | 1506 -> 716 |
| 8 Castle's Apartment | 19.2 | 30.3 | 2227 -> 1805 |
| 9 Grand Nixon Island | 24.2 | 26.5 | 3416 -> 1418 (28.4 fps) |
| 10 Fisk Industries | 11.4 | 8.7 | 670 -> 552 |
| 11 Pier 24 Revisited | 17.8 | 17.7 | 1927 -> 637 |
| 12 Meat Packing Plant | 15.1 | 8.6 | 872 -> 284 |
| 13 Stark Towers | 9.9 | 6.4 | 333 -> 237 |
| 14 The Takagi Building | 23.9 | 11.1 | 974 -> 412 |
| 15 Ryker's Island | 9.1 | 6.3 | 290 -> 241 |

Heaviest: 9 (both threads), 4 and 14 (game thread), 8 (render thread: 1805 GL draws), then 1, 3, 5, 11.
All hold 33.3 ms in Vita3K but 9 (and 4 under load); the console, whose game thread costs ~3 times the
model's in mission 0 (~33 ms there, a guess to be checked), would be under 30 fps in the heavy ones.

What was measured and changed:

| change | result |
|---|---|
| `PUN_RECOMP_LOCALS=all` (593 functions) in a full Vita3K run | mission 4: game thread 24.40 against 24.20, mission 14: 24.37 against 23.88: **no gain**, not made the default |
| Controller sentences rebuilt every frame (`menu_text_pad_strings`: tr = strcmp over the table, latin1, glyph expansion, strchr) | gone from the profile: -0.7 ms/frame at 444 MHz in mission 0 (13.2 -> 12.4), more on the console (a table walk per frame) |
| NEON 4x4 product and matrix compare in the backend (render_backend.c) | mission 8 render thread: mat_mul 1.6 ms/frame gone (30.3 -> 27.2-28.7 over two runs) |
| the perf: line of the log: time the game and render threads wait for the skinning worker | mission 4: ~0 ms most frames, 3-4 ms in short stretches of the fight: the worker's core is not the limit there |

The game thread's profile is flat (pk_record_ex ~5 %, the game's own render-state wrappers 0x517D60,
0x519670, 0x51ADC0, 0x51D470 ~15-20 % together, the D3D thunks ~5 %, the rest under 3 % each): no
single hot spot is left in the translator's output. A COM call costs ~100 instructions (site ~35,
thunk ~15, handler ~25, state cache ~20); the generated sites save and reload the registers around
every call, which only matters with ~13000 calls a frame (mission 0).

### COM fast paths and the spill bug (#25)

Calls through the device's vtable to SetRenderState, SetTextureStageState, SetTexture, SetTransform, SetStreamSource,
SetIndices and SetVertexShader (`FAST_COM` in tools/recomp/gen.py) go straight to `d3d_fast_*` in the d3d8 shim when
the target is the host method (`g_fast_*` hold the thunk addresses): no context spill/reload, thunk or ARG reads.
In mission 9 (Vita3K, 444 MHz model) thunk_run went from 0.69 to 0.30 ms a frame, the two hottest handlers from 0.69 to
0.30, f_00517D60 from 1.35 to 0.97; game thread m4 18.53 -> 17.9, m9 20.1 -> 19.3-19.8 ms.

Gotcha: gen.py's spill pass (`CSPILL`) skips registers unchanged since the last spill by walking the text; a spill
inside only one branch left the context stale for the next generic call, which reloaded an old ebx (the game then read
a float as a pointer: Vita3K "MemoryRead: invalid read", a loop of them, tens of GB of stdout). The spill goes before the
branch. When a run hangs, kill it: Vita3K's stdout (`$TMPDIR/pun_qa_v*`) grows without bound.
