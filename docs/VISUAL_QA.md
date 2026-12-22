# Visual QA: Mac and Vita

The sweep of task #12: "nothing wrong, nothing black" on the Mac build and the
Vita build (Vita3K), as far into the game as scripts reach. Every point below
was looked at on both, side by side, at the same moment; a difference beyond
resolution is a bug.

## How to reach any point

- **Every mission**: the game's own cheat profile name, `V PIRATE`, opens all
  17 missions in the war zone. `tools/qa/make_cheat_profile.sh` creates it
  through the profile screen (NEW, name, Easy). Make it on a copy of the
  installation's profiles if the user's own must stay as they are: the sweep
  used `gamedata/qa` (symlinks to the installation, `profiles/` copied) with
  `gamedata/pc` pointing at it.
- **Mac**: `tools/qa/mission_select.sh N [build] [out]` (N = 0 Crackhouse ..
  15 Ryker's Island; the list has 16 entries, 16 wraps to 0): war zone, briefing, cutscene shots, skip (`SKIPS=n`; the default per mission
  is the number of cutscenes seen in the sweep: 2 for 0, 1, 4, 8, 9; none for
  11, 12, which start in play; 1 otherwise, since an extra Esc opens the pause menu), then walk, fire, turn, slaughter mode (Tab).
  ~100 s plus loading.
- **Vita3K**: `tools/qa/vita_mission.sh N [out]`: the same path and shot names
  (`tools/qa_vita3k.sh`, touch panels off), ~7 min at 444 MHz.
- **Bisecting a defect**: `DIAGS="14 17 ..."` takes one shot per renderer
  diagnostic mode at 07_walk (render_gl.c `diag_names`: 14 no blended, 17 no
  alpha test, 6 depth LEQUAL, 3 flip z remap, ...); `SKIPDRAWS="0-1600 ..."`
  one per range of the frame's draw calls dropped (input action `skip=A-B`,
  d3d8.c); `TRACE=1` / `PUN_QA_TRACE=1` logs every draw of one frame with its
  state and depth range.

## Defects found and fixed

| # | Where | Platform | Defect | Cause | Fix (commit) |
|---|-------|----------|--------|-------|--------------|
| 1 | every 3D view in 16:9 | Vita | a lighter vertical band: the middle 4:3 brighter than the sides | widescreen (hor+) spreads the game's full-screen passes (scene target, glow, fades) to the whole width by reading their positions from client arrays; on the Vita all packed draws come from the GPU arena (a buffer object), so none was recognized and they stayed 4:3 | positions read from the arena too (render_backend.c `draw_is_fullscreen_pass`), e8de459 |
| 2 | Gnucci Estate (5), any heavy frame | Vita | trees and bushes behind walls drawn over the walls, the pergola, the columns | the GPU vertex arena filled mid-frame (indices at 1 MiB in most gameplay frames, then vertices past 6 MiB); its `glFinish` ends vitaGL's scene, whose depth buffer is not kept (no STORE_DEPTH_STENCIL): later draws lost the occlusion of earlier ones | segments of 12 MiB vertices + 3 MiB indices (render_gl.c): 0 mid-frame breaks in play, 94d5367 |

## Points checked

Each mission: war zone map, briefing, cutscene, first frames of play, walk,
gunfire (muzzle flash, impacts, sparks, shells), a turn, slaughter mode (Tab)
and firing in it. Contact sheets of the runs: `/tmp/a12_mac/mN`,
`/tmp/a12_vita/mN` (not in git).

| Mission | Mac | Vita3K |
|---------|-----|--------|
| 0 Crackhouse | ok (white flash after the skip is the game's own paper transition) | ok |
| 1 The Chop Shop | ok | ok |
| 2 Lucky's Bar | ok | bar in play ok; the run's load was longer than `LOAD`, so later shots are the pause menu (script timing) |
| 3 Central Zoo | ok (fog, street lamps, lit windows) | |
| 4 Grey's Funeral Home | ok | |
| 5 Gnucci Estate | ok | defect 2, fixed; ok after |
| 6 Pier 24 | ok (night water, lights) | |
| 7 The Igor Baltiysky | ok (fire sky, blood) | |
| 8 Castle's Apartment | ok | |
| 9 Grand Nixon Island | ok (jungle foliage, both alpha passes) | |
| 10 Fisk Industries | ok (lobby, glass, lit signs) | |
| 11 Pier 24 Revisited | ok | |
| 12 Meat Packing Plant | ok | |
| 13 Stark Towers | ok (bright corridor, glow strips) | |
| 14 The Takagi Building | ok (club lights, windows) | |
| 15 Ryker's Island | ok | |
| first mission path (`tools/qa/gameplay.sh`) | ok: the dark shots after the turn (central's question) measure the same mean luminance, 24.1/255, with the options at their defaults, with every post effect off, and in the pre-#8 base; the darker sheet was a run where the second tip came late and the full turn faced the wall | |

Not a defect: Vita3K draws a small dark square in the bottom-left corner of
some frames: it is the emulator's own indicator (shader compiling), not the
game (nothing of ours draws there; the debug overlay is top-left).

## Only the console can tell

- Vita3K is not the GPU: blending precision, the depth format (DF32M), S3TC
  decoding and vitaGL's shaders run through Vulkan/Metal there. A pass on the
  real console of the same points is still needed.
