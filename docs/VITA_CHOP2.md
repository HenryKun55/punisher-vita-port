# Chop2 test with no human input (#30)

The junkyard's part 2 (`Chop2`) is where the console's slow stretches were (render thread 45-72 ms
a frame, 500-800 GL draws a frame, 0.3.2 log at t = 606-746 s and 1237-1477 s). Reaching it by
playing needs the whole of Chop1, so the game has a QA autoplay: one file,
`ux0:data/punisher/qa_autoplay.txt` (shim/src/qa_level.c). Absent, nothing changes (off by default).

What the file does when it is there:

- `qa_level=chop2.rfl`: when the game loads `chop1.rfl` (hook on f_00494620, the level loader; every
  level load is logged as `level load: NAME`) it loads `chop2.rfl` instead. The mission is still
  The Chop Shop: its two cutscenes play (skipped by the script), then Chop2 starts. The log's
  `CreateFileA(...chop2.vpp)` line shows which level pack opened.
- `qa_god=1`: the player's health is kept at its most (at each HUD drawing, qa_life.c).
- the profiles are the game's own folder `profiles_qa` (emptied at start, created by the run as
  "V PIRATE", the game's cheat name with every mission open): the real `profiles/` is neither
  listed nor loaded nor written, so no progress of the user is touched.
- `do=ACTION` lines: the input script (platform_common.c), which follows the game's log instead of
  a clock (`arm=TEXT`, `wait=@SECONDS`, `sleep=MS`, `deadline=SECONDS`), so a slow console and the
  emulator take the same path: profile name, Easy, skip the new game's movie, WAR ZONE, mission 1,
  briefing, START MISSION, skip two cutscenes, the tips, then a walk, turns, the pistol and the
  use key for `PLAY_SECONDS` (default 60), and `quit` (the log is complete when the game closes).
  `deadline=` ends the run by itself whatever it waits for (PLAY + 1500 s).

The log lines to read: `frametime 10s (...)` every 10 s (game and render thread, p50/p95, render
cpu and swap wait), `frametime segment chop2 (...)` for the stay in Chop2 (from `mark=chop2` to
`mark=end`), `render (300 frames): ... N GL draws and V vertices a frame`.

## Vita3K

`tools/qa/vita_chop2.sh [out dir]` (QA copy build-vita3k-qa, one run at a time through
/tmp/pun-vita3k.lock): writes the file with `tools/qa/chop2_autoplay.sh`, runs the package of
build-vita, prints the level loads, the frame times and the draws a frame; screenshots and the
log are in the out directory. Vita3K does not reproduce the console's render cost (docs/VITA_PERF.md):
it validates the path and counts the draws; the real numbers come from the console.

## The console

1. The file for the console is `docs/qa_autoplay_chop2_console.txt`, made by
   `SHOTS=0 PLAY_SECONDS=60 tools/qa/chop2_autoplay.sh <file>` (no screenshots; a longer stay: a
   bigger PLAY_SECONDS). The hooks that read it are in this branch's build only.
2. Upload (FTP, VitaShell): the VPK of this branch's build (the new hooks) and that file to
   `ux0:data/punisher/qa_autoplay.txt`. Nothing else: not punisher.cfg, not the profiles.
3. The user opens the game and does not touch it: ~5 to 6 minutes (boot ~50 s, menus and the two
   cutscene loads ~2 min, Chop2 60 s); the game closes itself.
4. Fetch `ux0:data/punisher/punisher.log`.
5. Off again: delete `ux0:data/punisher/qa_autoplay.txt` (and the folder
   `ux0:data/punisher/pc/profiles_qa`, which only the run made). The user's profiles were never touched.
