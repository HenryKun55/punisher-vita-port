# The Punisher port: state and plan (2026-12-17)

Goal now: the game smooth on macOS, with sound and controls; the Vita build after.
The repo recompiles the user's own `pun.exe` and reads their installation
(`gamedata/pc` links to it). No game file is ever committed.

## Where it is

- Base: the Freedom Fighters port (`../ff`), its natives removed. Renderer, runtime and
  recompiler come from there (and from the IGI port before it).
- Boots, menus work with the keyboard (arrows, Enter, Esc), the first mission loads and its
  in-engine cutscene plays (tools/qa/to_mission.sh reaches it).
- Done so far (git log): bt/bts in the recompiler; the missing imports (shim/src/pun_win32.c);
  render to texture (framebuffer objects, v flip, Present on the screen); Bink movies that run
  for their length, silent and black.

## Findings to start from

- **No sound at all**: the game creates DirectSound through
  `CoCreateInstance(CLSID_DirectSound8 3901CC3F-84B5-4FA4-BA35-AA8172B8A09B, IID_IDirectSound8
  C50A7E93-...)`, which shim/src/ole32.c answers "class not available". shim/src/dsound.c only
  serves DirectSoundCreate. Then the WAV reader (winmm `mmio*`, stubs failing in pun_win32.c)
  and MSACM (13 imports, used only by 0x535D8A-0x536077, stubs failing) are needed for the
  game's sound files.
- **Speed**: menus 47 fps (21 ms) on the Mac with the machine loaded (load avg 50-110 from other
  projects' tests); the mission was visibly slow. Not yet measured where the time goes.
  `-DPUN_PROFILE=ON` (build-prof/) writes pun_profile.txt / pun_calls.txt; `PUN_FINE_TIMING=1`
  splits state and GL time. Suspects: every SetRenderTarget does render_flush and a framebuffer
  switch (several per frame); draws "copied" per frame (d3d8 log: draws copied ~10 MB / 600
  frames); the generated code at -O2 with no natives yet.
- **Mouse**: the ff shim captures the mouse as a shooter's aim (click to capture, Cmd releases);
  the menus have their own cursor and clicks do not work yet.
- Movies: ffmpeg decodes Bink 1 (video and audio); `../ff` builds ffmpeg for the Vita
  (tools/build_ffmpeg_vita.sh, shim/src/video_ffmpeg.c).

## Workstreams (one subagent each; worktree when two touch shim/)

1. **Sound**: DirectSound8 through CoCreateInstance (and IDirectSound8::Initialize),
   mmio RIFF reader, the codec MSACM converts (find the format in the sound files first:
   likely IMA/MS ADPCM). Done when the menus and the mission have sound and music, checked in
   the log (buffers created, played) and by ear by the user.
2. **Performance, measure first**: profile build in the mission (to_mission.sh with a longer
   stay), split game thread / render thread / GL time, then fix the biggest cost. Each change
   with the before/after frame time in the commit. Done when the mission holds 60 fps on the
   Mac with the machine idle (or the remaining cost is named and planned).
3. **Controls**: keyboard and mouse in the mission (move, aim, fire, interact), mouse as
   the menu cursor with clicks, a controller through SDL (the Vita mapping comes from
   shim/src/pad_input.c). Done when the first mission can be played through.
4. **Bink movies**: decode with ffmpeg (libavcodec bink/binkaudio) into the surface the game
   copies with BinkCopyToBufferRect, audio through the sound backend. Done when the intro and
   the briefing movies show with sound.
5. **QA harness** (small, first): to_mission.sh with the window off the user's screen
   (hidden or minimized), a frame-time summary in the log, used by the others.

## Phases

1. **Mac working** (the five workstreams above): sound, controls, movies, the first mission
   playable to the end. It is the reference for everything after.
2. **Vita running, even slow**: start as soon as sound and controls work, without waiting for
   the Mac to be perfect (a Mac CPU is 10-20x a Vita's: only Vita numbers say what to rewrite).
   VPK build, Vita3K in its Vita-speed mode, then the console. Bring the ff/IGI Vita parts:
   render thread, vitaGL render targets, D-pad menu navigation and on-screen buttons (IGI),
   settings (igi shim/src/vita_settings.c), boot UI, updater.
3. **Engine work for the Vita** (the recipe of ../ESTUDO-PORTS-VITA.md), driven by the Vita
   profiler, never by guesses:
   - natives: hand-written C for the hot functions only, each checked against its recompiled
     code by the difftest build (PUN_DIFFTEST), as in ff and BLACK;
   - a native GXM backend in place of vitaGL when drawing is the bottleneck, render targets
     included (this game uses them every frame), shaders precompiled in one pack;
   - logic split over cores only where a memtrace proves it safe (BLACK's draw-ahead), the
     fourth core through CapUnlocker;
   - hot code order at link time, optimisation flags measured.
   The base stays the recompiled pun.exe: only what is hot gets a verified native version.

## Rules for every subagent

- Never commit game files; no `Co-Authored-By` or any AI attribution in commits.
- Build: `cmake -S . -B build -G Ninja && cmake --build build` (Python with capstone:
  /private/tmp/... venv or `pip3 install capstone`). Run from the game folder:
  `cd gamedata/pc && ../../build/punisher .` (gamedata/pc is a symlink: use absolute paths).
- Measure with numbers in the commit message; check the log for FATAL / missing imports.
