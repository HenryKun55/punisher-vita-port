# Options of the port and the game's hidden settings

## The settings file

`punisher.toml`, read at start and written whenever an option changes (in the
game's OPTIONS menu or the F10 overlay). Where it is:

- macOS: `~/Library/Application Support/Punisher/punisher.toml`
- Linux: `$XDG_CONFIG_HOME/punisher/punisher.toml` (or `~/.config/punisher/`)
- Vita: `ux0:data/punisher/punisher.toml`
- `PUN_SETTINGS=<file>` uses another file (the QA scripts do);
  `PUN_SET_<key>=<value>` overrides one option for a run (`PUN_SET_msaa=8`).

Flat `key = value` lines; a missing line means the default. The file the port
writes lists every key with a comment.

## The options and what they cost

GPU time per frame measured with `PUN_GPU_TIME=1` (GL_TIME_ELAPSED around the
whole frame) in the first mission's alley, on this Mac (Apple GPU, GL 2.1 over
Metal), output 2560x1920 pixels (a 1280x960-point window on a Retina display),
everything else at its default. Base: 3.2 ms with render scale 100%, MSAA off,
post AA off. "Live" means the change shows at once. The others are
**restart-only**: they touch render targets, the GPU's memory, texture loading,
the audio device or the string table, and changing them while the game runs
re-created render targets under the renderer (on the Vita that corrupted the
heap: crash in the vitaGL garbage collector's `free` after render scale 100 ->
110). A change to one is saved at once and used at the next start; the running
game keeps the value it started with. The menu marks those rows, says "Restart
the game to apply" while one waits, and leaving OPTIONS offers RESTART NOW /
LATER (the Vita reloads its own eboot with sceAppMgrLoadExec, the desktop
build exec()s itself).

| Option (key) | Default | Live | Cost | Notes |
|---|---|---|---|---|
| **Display** | | | | |
| Display mode (`display_mode`) | Windowed | no | - | Borderless = desktop fullscreen; fullscreen sets the display mode. Never applied with `PUN_HIDDEN`. |
| Width / Height (`width`, `height`) | 0 (auto) | no | as render scale | Pixels; 0 keeps the window (or the desktop when not windowed). Native 4K: set 3840 x 2160 (or a 4K display with auto). |
| Game resolution (`game_resolution`) | 640x480 | no | none | The game's layouts exist for 640x480, 800x600, 1024x768, 1280x960 only (gui.tbl); larger ones make the menus and HUD smaller. The image itself follows the output, below. |
| Render resolution % (`render_scale`) | 100 | no | 50%: 1.9 ms, 100%: 3.2, 150%: 4.2, 200%: 5.5 | Every render target (the 3D scene, its effects, the projected shadows) at the output's size x this %. Before the port drew them at 640x480 and stretched them. |
| Widescreen (`widescreen`) | on | no | none measurable (16:9 window, MSAA 4x + SMAA: 5.2 ms at 4:3, 5.0 ms wide) | Hor+: at a window wider than 4:3 the 3D fills the width (more to the sides, nothing stretched); the HUD, menus and subtitles as their options below say, movies 4:3 in the middle. 16:9 and 21:9 checked. Off: 4:3 with bars. |
| Field of view % (`fov`) | 100 | yes | - | 75-150 % of the game's, after hor+. |
| Wide view culling (`wide_cull`) | on | yes | more draws at the sides (see below) | The game decides what to draw at the widened view (widescreen, field of view above 100), not at its own 4:3 one: without it walls, props and crates outside the 4:3 area are missing and pop in at the sides as the camera turns (shim/src/wide_cull.c). Off: the game's 4:3 culling, less to draw. |
| HUD (`hud`) | Screen corners | yes | none | With widescreen: the HUD at the corners of the wide screen (health bottom left, score top right, tips on their side), or in its 4:3 middle as the game drew it (see below). |
| HUD margin % (`hud_margin`) | 2 | yes | - | 0-15 % of the screen's width kept clear between the HUD (and subtitles, menu titles) at the edges and the sides (TV safe area). |
| Menus (`menus`) | Full screen | yes | none | With widescreen: the menus' backgrounds, bands and a cutscene's black bars over the whole width (a background's art blurred and dimmed at the sides, a band continued; nothing stretched or cropped, movies with black sides), their titles, button hints and footers at the edges; the items stay where the game put them. 4:3 middle: as the game drew them. |
| Subtitles (`subtitles`) | Wide | yes | none | With widescreen: the speech subtitles, tips and messages on the wide screen's sides (a box at the left goes to the left edge; centred ones stay centred). 4:3 middle: where the game put them. |
| V-Sync (`vsync`) | on | yes | - | `PUN_VSYNC=0/1` overrides it. |
| Max frame rate (`fps_cap`) | Game (120) | yes | - | Rewrites the game's shortest frame. Measured: 30 -> 29.7 fps, 60 -> 58, Unlocked -> ~125 (the game's own CPU frame, ~8 ms in the recomp, is then the limit). Above 120 is experimental. |
| FPS counter (`show_fps`) | off | yes | - | Drawn by the overlay in the corner. |
| **Graphics** | | | | |
| MSAA (`msaa`) | 4x | no | 2x: +0.6 ms, 4x: +1.3, 8x: +3.6 | Multisampled scene targets, resolved when sampled. |
| Post anti-aliasing (`post_aa`) | SMAA | no | FXAA: +0.3 ms, SMAA: +0.9, TAA: +1.4 (0.5 over SMAA) | On the 3D scene only. MSAA 4x + SMAA together: 5.4 ms (+2.2). TAA is experimental, see below. |
| Anisotropic filtering (`anisotropic_filtering`) | 16x | no | not measurable (5.6 ms at 1x and at 16x with MSAA 4x + SMAA) | |
| Ambient occlusion (`ambient_occlusion`, `ao_strength`) | off, 100 % | no | +0.8 ms (5.6 -> 6.4 with MSAA 4x + SMAA) | SSAO from the scene's depth: contact shadows under props and at the foot of walls. |
| Sharpen % (`sharpen`) | 0 | no | +0.1 ms | AMD CAS after the anti-aliasing. |
| Extra brightness % (`brightness_boost`) | 0 | no | +0.1 ms (same pass as sharpen) | A gamma curve on the 3D scene; the game's own BRIGHTNESS is in AUDIO/VIDEO. |
| Low-res textures (`lowres_textures`) | off | no | - | The game's own registry switch. |
| **Sound** | | | | |
| Master volume % (`master_volume`) | 100 | yes | - | The whole mix (the game's effects, music, voice volumes stay in AUDIO/VIDEO). Measured on the intro's mixed output: RMS 0.0251 at 100, 0.0127 at 50. |
| Movie volume % (`movie_volume`) | 100 | yes | - | The movies' sound (intro, briefings, cutscenes): 50 -> RMS 0.0127, 0 -> silence. |
| Output device (`audio_device`) | Default | no | - | The system's default or one of SDL's output devices (first 8), by its position in the list; a device that is gone falls back to the default. |
| **Controller** | | | | |
| Button layout (`control_preset`) | Default | yes | - | Default, Classic (L combinations), Southpaw (L/R, the rear zones and the sticks swapped); Custom once an action is rebound. |
| Look sensitivity X / Y % (`stick_sensitivity`, `stick_sensitivity_y`) | 50 | yes | - | The right stick's look speed per axis with the free camera, 10 to 300 in steps of 5 (100 % about 900 mouse counts/s at full tilt); the game's mouse sensitivity applies on top; `PUN_PAD_SENS` still multiplies. A settings file from before the aim sensitivities with the old default (100) gets 50. |
| Aim sensitivity X / Y % (`aim_sensitivity_x`, `aim_sensitivity_y`) | 35 | yes | - | The same while aiming: the game's own fine aim state (a toggle; its third-person camera f_00404CD0, flags +0x2F0 of its argument: 0x400 zoomed in, the view going to 35 degrees, 0x800 going back out). Other cameras (cutscenes, a 90-degree one) count as free. |
| Response curve (`stick_curve`) | Linear | yes | - | The stick's tilt to speed: linear; exponential (tilt cubed, fine near the centre); classic (0.35 t + 0.65 t squared). |
| Gyro aim (`gyro_aim`) | Off | yes | - | Vita only. The console's motion sensors (sceMotion) add to the look: Off, While aiming (the game's fine aim state, above) or Always. See Gyro aim below. |
| Gyro sensitivity % (`gyro_sensitivity`) | 100 | yes | - | Vita only. 10 to 400. |
| Invert gyro X / Y (`gyro_invert_x`, `gyro_invert_y`) | off | yes | - | Vita only. |
| Invert look X / Y (`invert_stick_x`, `invert_stick_y`) | off | yes | - | Right stick, in play. |
| Left / right stick dead zone % (`stick_deadzone`, `stick_deadzone_right`) | 22 | yes | - | Per stick; linear from the dead zone's edge. |
| Swap sticks (`swap_sticks`) | off | yes | - | Look with the left stick, move with the right. |
| Front / rear touch (`front_touch`, `rear_touch`) | on | yes | - | Vita only: the front screen's top corners and the rear pad's four quarters as buttons in play (they replace `front_touch`/`rear_touch` of the old punisher.cfg). |
| Bindings (`bind_<action>`) | the layout's | yes | - | One control per game action, written as `"R"`, `"L+CROSS"`, `"REAR_LR"`... See CONTROL MAPPING below. |
| **Recomp** | | | | |
| Texture replacement (`texture_replacement`) | on | no | loading only | PNGs from `textures/replacement/`, see below. |
| Texture dumping (`texture_dump`) | off | no | none measurable (on a worker thread) | Every texture to `textures/dump/` once. |
| Language (`language`) | English | no | - | The game's text in English, French, Spanish or Italian (the columns of strings.tbl); voices stay English. The release has no Portuguese. |
| Gore (`gore`) | Original | no | - | Original / Gore patch: the PC Gore Patch 3.7's kill tables, built by the port from your own `tables.vpp` (see docs/MODS.md). |
| Mods (`mods`) | on | no | - | The folders of `mods/` replace the game's `dvd_pc` files (Extended Cut's data...). |
| Skip intro (`skip_intro`) | off | no | - | The menu at 8.7 s instead of ~37 s. |
| Execution filter (`execution_filter`) | Black & white | yes | - | The game turns the screen black and white during executions (quick kills, interrogations, slaughter kills). Colour leaves them in colour, as the PC patch "The Punisher No Black & White.exe" does: see below. |
| Pause on focus loss (`pause_on_focus_loss`) | on | yes | - | The game thread waits and the sound stops while the window is in the background. |

### Gyro aim

Vita only (the rows are not offered on the desktop). `pad_gyro` (shim/src/pad_input.c)
takes the angular velocity of the console in rad/s (sceMotionGetState: turning it
to the right and tilting its top up are positive; polled with the pad, sampling
starts when the setting leaves Off and stops when it goes back); `pad_sticks` adds
`rate x seconds x 250 counts x sensitivity %` to the look's mouse counts, on top of
the stick: 100 % is a quarter turn of the console per second for about 400 counts/s
(the full stick is 900). A rate under 0.03 rad/s is noise. The sensors give a speed,
not a position, so "recentre on aim start" means: when the fine aim starts the first
0.12 s are thrown away (the shake of the button press, the drift collected). In
While aiming the sensors only act while the game's fine aim state is on; Always,
also in free look. Only in play (never in the menus). The signs follow the console's
axes; Invert gyro X / Y flips them. QA: `gyro=YAW/PITCH` in the input script adds a
scripted rate on any platform, `set=gyro_aim=2` selects Always.
### Execution filter (colour executions)

The PC "No Black & White" launcher (part of the Gore Patch) does not change
pun.exe: it starts the game and, every 30 ms, writes 0 into four bytes of its
memory, 0x0070E22E..0x0070E231 (the `Time` slider of its .ini is that period).
0x0070E22C is the game's mode dword (0 to 3), so the bytes above it are always
0 and the flag that matters is 0x0070E231: set when a kill's slaughter shot
starts (f_004C1600, f_004D84xx), read by the frame function f_0045D280 -> the
fade of the screen's saturation (f_0045D630, through f_00514BC0), and by
f_0045CF00. With the byte at 0, the fade is skipped and the scene stays in
colour. The port does it in its own way: with `execution_filter` = Colour, a
hook on f_0045D280 (`pun_frame_filter`, shim/src/game_options.c) clears the
byte at the start of each frame, before the game reads it; the game's code is
not otherwise touched, and the launcher is never run. QA: the input script's
`slaughter=MS` starts the fade without a fight (the flag, and the player's fade
timer MS ahead); the log says each time the game's flag goes on or off
(`execution filter: ...`).

Who turns the flag on (the black and white is chosen per animation, not for every
kill): f_004D84xx, an animation event, sets it when the animation descriptor
([0x7E2DBC]) is of a type >= 4 and its flags +0xCC do not have 0x400; the same
event sets 0x0070E232 (a full-screen flash at the end, descriptor flag 0x8000) and
0x0070E233 (+0xCE bit 0). f_004C1600 (a kill taking the player's fine aim state
and the meter at +0x168C) sets it at its start. f_004E8E80, an entry of a table in
.rdata (0x602A30), sets it too (no direct caller: a scripted action). Cleared at
the end of the timers, at the player's reset (f_004B7D20) and at a mission start.

What the game draws with it, f_00514BC0(amount): amount runs 0 to 1 over the
player's timer +0x1690 (400 ms), stays at 1 while +0x1694 runs and falls back in
its last 400 ms. With pixel shaders ([0x676764], set from the device caps) it
runs the shaders.vpp `slaughter_mode_*.pso`. Without them (the port reports none)
it takes the fixed-function branch: a full-screen copy of the scene's render
target, then a second full-screen quad of that copy with stage 1 =
MODULATE(CURRENT, TFACTOR), the factor going from white to (R, 50, 50) or
(R, 200, 200) with R from [0x9132D8/DC] (never written: 0). That is a tint, not
a desaturation. The port used to drop it: a stage without a texture was treated as
off (render_gl.c stages_for_draw) where D3D8 runs it with the factor; now such a
stage (stage 1 after a textured stage 0, operations 2..10 not reading the texture)
runs on a white texel. Measured on Mac: the QA fade (`slaughter=MS`) tints the
whole scene dark (mean RGB 33/32/35 -> 17/19/19), and with `execution_filter` =
Colour the picture stays as it is; five missions (0, 4, 8, 9, 14, the whole QA
script, Tab slaughter mode included, which does not set the flag) never meet such a
stage outside that fade. No real execution was reached in QA.

### Temporal AA (experimental)

`post_aa = TAA (exp.)`: the 3D is drawn with a sub-pixel jitter (Halton 2,3,
8 frames); a pass rebuilds where each pixel was last frame from its depth and
the two frames' camera matrices, reads the history there, clamps it to the
3x3 neighbourhood's colour range (variance clipping in YCoCg) and blends in
10-25 % of the new frame. Static scenery comes out steadier and smoother than
with SMAA (it accumulates 8 sample positions). It is experimental because the
game gives no motion vectors: what moves by itself (characters, the player's
model while the camera turns around him) is only held by the clamp and can
leave a faint trail. Checked: the reprojection alone (clamp off) keeps the
walls sharp while turning; the HUD is never reprojected (see below); works with
MSAA and AO.

AO and TAA run on the 3D alone: the game draws its HUD and full-screen passes
(glow, fades) into the same target as the 3D, so the port runs them at the
first 2D draw after the 3D, and SMAA/FXAA, sharpen and brightness when the
target is read.

### Wide view culling

The game culls with its own frustum: planes made from its 4:3 view's scales
(0x00515890 sets them, 0x00515110 and 0x00515CC0 make the planes, 0x004A12A0
finds the rooms through their portals with the device's projection). The port
widens the perspective only when it draws, so whatever lay outside the 4:3 area
was not drawn: in the first mission's alley at 16:9 the near walls on the left
(the sky showed through), the crates and the gate on the right. `wide_cull`
runs those functions with the widened scales (and GetTransform gives the
widened projection) and puts the scales back after, so the game's own sprite
projections and its detail by screen size stay as at 4:3.

Cost, `tools/qa/wide_turn.sh` (the alley, a slow turn, each step drawn with it on
and off; draws a frame, steady value): looking down the alley (the heaviest view,
~940 draws) nothing changes, everything is in front already; turned towards the
walls, 16:9: 259 -> 355, 383 -> 577, 529 -> 875; 21:9: 245 -> 363, 372 -> 850.
At 4:3 the two are the same (no widening, the game's code runs as is). The game
thread's frame on the Mac did not move (8.4 ms p50 in the first mission's
gameplay either way). The extra draws come in the lighter views, not in the
heaviest frame. Vita3K (960x544, x 0.756), tools/qa/vita_mission.sh 0, the
gameplay segment: game frame p50 35.6 ms on, 37.4 off (Vita3K's noise; no cost
seen); the console's number is still to be taken. If it ever costs too much on
the Vita, `wide_cull = false` in punisher.toml goes back to the 4:3 culling.

### HUD at the corners

The game draws its HUD in 2D at its 640x480 screen; with widescreen that screen
is the 4:3 middle of the wide picture. `hud` = Screen corners gives each piece of
the HUD an anchor and draws the left ones in a 4:3 area moved to the left edge,
the right ones to the right edge (less `hud_margin`), the centre ones where they
were (shim/src/hud_anchor.c, render_backend.c region_hud). The HUD is what the
game draws from 0x00465530 (its "Hud Render Phase 2": health and armour, score,
...) and its messages and tips (0x00467D00 called by the HUD, not by the menus);
what it projects from the world (markers, the target's reticle) stays where the
3D puts it. A piece's anchor is the third of the screen its middle is in; a text
or a framed box (a tip) takes one anchor for all its pieces, and a box drawn in a
clip window takes the window's. Checked with tools/qa/hud_wide.sh (the first
mission's alley, both layouts on the same frame) at 16:9 and 21:9, mission 4 on
the Mac and in Vita3K (960x544); the menus, briefing and pause menu are the same
with either layout. At 4:3 nothing moves.

The messages (0x00467D00: speech subtitles, tips, a cutscene's place and time)
follow `subtitles` instead. A text's side comes from its middle: the game's own
measure (0x00518520) gives its width, so a centred caption drawn from x = 121
stays centred.

### Menus over the whole width

The game's menus are 2D at 640x480 too, drawn into a render target the size of
the window and shown over it. With `menus` = Full screen
(shim/src/hud_anchor.c, render_backend.c side_viewport):

- a full-screen background, or a picture as tall as the screen at a side of it
  (a menu's art), is drawn behind the wide screen's sides scaled to cover the
  whole width, blurred (16 passes at offsets up to 18 game pixels, averaged by
  their alpha) and dimmed to 42%: the page goes on, out of focus, never its edge
  stretched nor its content twice (the war zone's map has its minimap in it).
  The picture itself stays whole and sharp, as in 4:3 (the OPTIONS paper: what
  is on it never under the blur);
- a band that spans the game's screen (the header's and footer's, a cutscene's
  black bars) is mirrored from 1/48 of the width inside the 4:3 edge: it goes on,
  continuous;
- a movie the size of the screen (the intro, the apartment's movie to the war
  zone) keeps black sides: never stretched nor repeated. bink.c says when one
  gave a picture in the last quarter second;
- the header's and footer's pieces (the title, the button hints, the version and
  profile) go to the edge of their half (less `hud_margin`); a key and its action
  are two texts, by halves they stay together in every language;
- everything else (the lists, the briefing's video, the map) stays where the game
  put it, which is where the mouse and the Vita's touch find it.

The port's OPTIONS pages (shim/src/menu_options.c) put their rows in the
middle of that paper, the same margin on both sides (labels from x 50, the
restart markers ending at 590), in both settings. Checked with
tools/qa/options_wide.sh (OPTIONS and every row of it, the game's pages and
the port's, both settings on the same frame). Also checked with tools/qa/menus_wide.sh (profiles, apartment, war zone, briefing,
cutscene, tip, subtitle, pause menu, options, the port's DISPLAY page; each with
both settings on the same frame) at 16:9 in English and at 21:9 in Brazilian
Portuguese (plus the intro movie, the war zone movie), and in Vita3K (960x544),
which shows the same as the Mac at ~30 fps (33-34 ms).

### Shadows

The game's projected shadows are drawn into 256 x 256 render targets. Those
follow the render resolution like every other target (x the output's scale
over 640x480, x `render_scale`): 1024 x 1024 at 2560x1920, 1536 x 1536 at 4K,
so there is no separate shadow setting.

### Textures

Dumping names each texture by the hash of its pixels as the game made them
(16 hex digits) and saves it once: `textures/dump/<hash>.png`. To replace one,
put a PNG of any size whose name starts with that hash in
`textures/replacement/` (`<hash>.png`, or `<hash>_anything.png`); its mip
levels are made by the GPU. `textures/` is the folder beside the game, or
`PUN_TEXTURE_DIR`. First mission: 627 textures, 36 MB of PNGs; all 627
replaced by 2x copies loaded and drawn with no change in frame time.

### Not done

- **HDR**: not on macOS here. The port draws through a GL 2.1 legacy context
  (OpenGL over Metal), which has no extended-range output (EDR needs a Metal
  layer or a float pixel format SDL does not offer for GL), and the game's art
  and lighting are 8-bit SDR: HDR would only be an inverse tone map. Extra
  brightness and the game's own BRIGHTNESS cover the useful part.
- Aim assist: the weapons table has `can_auto_aim`, but no switch for it was
  found in pun.exe, so there is no option.
- Controller vibration: not wired. The port's DirectInput lists only a
  keyboard and a mouse (the controller reaches the game through pad_input.c),
  so there is no force-feedback device; whether the PC game would drive one
  was not looked into.
- Switching the audio device without a restart.

## In the game's OPTIONS menu

OPTIONS lists CONTROLS, GAME SETTINGS, AUDIO/VIDEO and then the port's DISPLAY,
GRAPHICS, SOUND, CONTROLLER, CONTROL MAPPING and RECOMP. On the Vita: GAME
SETTINGS, AUDIO/VIDEO, DISPLAY (display and graphics), SOUND, CONTROLLER,
CONTROL MAPPING, GENERAL; the game's keyboard CONTROLS row and the desktop-only
options (window mode, width/height, game resolution, v-sync, frame cap, MSAA,
post AA, anisotropy, AO, sharpen, brightness, texture replacement and dumping,
audio device, focus pause) are left out, and the key help is drawn as Vita
button glyphs. Each page opens the game's own AUDIO/VIDEO screen with its rows
in place of the screen's, so it looks and handles like the game's screens:
Up/Down (or the mouse, or the controller) pick a row, Left/Right (or Enter, or a
click on a value or its arrows) change it, RESTORE DEFAULT SETTINGS puts the
page's defaults back, Esc goes back. Every text is in the game's language
(English, French, Spanish, Italian: the game's own words where strings.tbl has
them, shim/src/menu_text.c for the rest).

- Pages longer than 15 rows scroll by whole rows inside the paper, with arrows
  above/below while more rows are there.
- The content changes only when the screen opens (after the fade, over the
  empty paper); during transitions the page takes no input and its art is
  hidden, then fades in over 150 ms.
- Leaving a page selects its row in OPTIONS again; each page keeps its row.
- Restart-only rows carry a restart marker (faint; bright once a change waits).

CONTROL MAPPING lists the game's actions (fire, alt fire, dodge, crouch,
grab/use, quick kill, reload, pistol, rifle, next weapon, release held, pickup,
fine aim, slaughter mode, continue, pause menu) with their button glyphs. Enter
(cross) on an action waits up to 6 s for a button: any face button, L, R, the
d-pad, START, SELECT, a front-screen top corner or a rear-pad quarter, or L, R
or SELECT held with another button for a combination; Esc cancels. An action
that had that button gets the other's old one (swap). On the Vita a drawing of
the console shows every bound control, the selected action's ringed in red.
The menus themselves keep cross = accept, circle = back. The button art is
drawn by `tools/make_menu_art.py` at build time (own drawings; the text in
Oswald, SIL Open Font License 1.1: `platform/vita/fonts/OFL.txt`, shipped in
the vpk as `font/Oswald-OFL.txt`).
With the controller in use (always on the Vita; on the desktop once a
controller button was pressed after the last key or click) the game's own texts
name its buttons instead of keys: the screens' key help is drawn as button
glyphs with the game's word beside it (cross select, circle back, d-pad change;
the patched f_00479170), the help tokens such as `$PRESS_FIRE$` give the button
bound to that action (f_0046D3F0), and the strings that spell out the keyboard
or the PS2's pad are swapped for controller sentences while the controller is
in use: strings.tbl 23 (WASD and mouse), 191 "Enter:", 324 "Press Enter", 325
"Press Start Button", 35/36/38 (no controller, press START), 497 and 500 (the
interrogations by mouse and keys), 676 "Move the mouse", 724 "keyboard and
mouse"; and, where they are drawn, the interrogations' PC instructions of
env_kills.tbl ("Use mouse to interrogate.", "Move the mouse up and@down...").
In all of these a button is its picture, drawn inside the line in the game's
own font size: the player's binding (a combination is two pictures with "+"),
the sticks for moving and looking. How (`shim/src/text_glyphs.c`): a button is
a control byte in the text, which the game's text drawing skips; the patched
character metrics (0x00518470) give it its picture's width, so centring and
the tutorial boxes' sizes and line breaks count it, and the text drawing
(0x005186B0) draws the words in pieces and each button with the game's sprite
drawing from a small texture of its own (the buttons of the controls page
again, tools/make_menu_art.py). Texts take tokens ({CROSS}, {START}, {MOVE},
{LOOK}, {CONTINUE}... `shim/include/text_glyphs.h`).

The F10 overlay shows the settings table and stays as a shortcut.

How it is done (`shim/src/menu_options.c`): OPTIONS' row list is a data source
(count at +0x168, rows at +0x178, `char **` each) that the port lengthens; its
input handler f_00486FE0 is hooked to put the rows in, and the block that opens
screen 0xC/0xD/0xE for the chosen row (0x4870B4) opens AUDIO/VIDEO for the
port's rows after swapping that screen's title, row sources and list rectangles
(gui.tbl's are put back when the screen opens, so the port's are set every
frame). AUDIO/VIDEO's handler f_0047E320 is replaced while a port page is shown;
it uses the game's own key, controller, mouse and sound functions. Leaving the
page puts the screen's own values back. `tools/qa/options_menu.sh` walks through
the pages.

## PC profiles on the Vita

A profile (`profiles/NAME.pun`) made on the PC holds that PC's keyboard and mouse
bindings in its record (the controls at +0x10: the mouse sensitivities, then one
16-byte entry per game action from +0x38, a key and a mouse button each;
tools/pun_profile.py does not print them). The port presses the game's default keys
for its controller, so a rebound action would never fire. When a profile is loaded
(f_004DA1C0, which both loaders call right after reading the file) the Vita sets
the controls back to the game's defaults with the game's own f_0046D700 (the
"Restore Default Settings" of CONFIGURE COMMANDS), in memory: progress, medals,
cheats, difficulty and the other options of the record are not touched. The file
changes only when the game saves the profile by itself (it does, at the usual
points), after which it carries the default bindings. `PUN_RESET_BINDINGS=1` does
it on the desktop too (QA), `=0` not even on the Vita.

## What pun.exe itself reads

The game has no settings file. The launcher (`punisher.exe`, Windows only) wrote
its choices to the registry, `HKCU\Software\THQ\The Punisher`; the port answers
those reads from the settings (shim/src/registry.c):

| value                  | read by            | what it does                                                     | port |
|------------------------|--------------------|------------------------------------------------------------------|------|
| `Resolution Width/Height` | f_004DD650      | back buffer size; default 640 x 480                               | `game_resolution` |
| `Resolution Bit Depth` | f_00511C80         | 16 or 32-bit back buffer (16 picks R5G6B5)                        | always 32 |
| `Lowres Textures`      | f_004DD650 -> byte 0x736101 | half-size textures (the launcher's low end setting)      | `lowres_textures`, off |
| `Selected Video Card`  | f_00511C80         | adapter number                                                   | 0 |
| `Soundcard`            | f_004DD650 -> 0xE60854 | the string "No Sound" turns sound off                         | absent (sound on) |
| `major`, `minor`       | written at start   | version 1.0                                                      | ignored |

**Only four resolutions exist.** The menus and the HUD are laid out by
`gui.tbl` and `hud.tbl` (tables.vpp) in absolute pixels, one section per size:
`#640x480`, `#800x600`, `#1024x768`, `#1280x960` (gui.tbl also has `#640x448`
and `#640x512`, the console sizes). f_00477D10 looks the section up as
`"#%dx%d"` of the back buffer and, when it is missing, spins forever
(`jmp $` at 0x477D81): any other size hangs the game before the intro movie.
At the larger sizes the fonts and HUD pictures keep their pixel size, so the
menus shrink (half size at 1280x960). The port therefore keeps the game at
640x480 by default and renders it at the window's resolution itself (render
scale, below); the larger layouts stay available as `game_resolution`.

Not read by the PC build:

- Command line: pun.exe parses no switches (GetCommandLineA only feeds the C
  runtime).
- `debug_menu.tbl` (tables.vpp) is the Red Faction engine's debug menu: level
  loader, `give_all`, `invulnerable`, `never_die`, free/orbit cameras,
  `fullbright`, `shadows`, `show_level_fog`, `glares_off`, `fps`, `hud_off`,
  profilers. None of these command names is in pun.exe: the console and its
  commands were compiled out of the release, only the table shipped.
- The game's own cheats (Extras > Cheats) are unlocked by play (medals) and
  stored in the profile: Invulnerability, Unlimited Ammo, Unlimited Slaughter
  Mode, No Reload, One Shot One Kill, Gun Splitters, Crazy Deaths, each
  unlocked or not and on or off (a new profile: all off). A profile named
  `V PIRATE` can switch them all. `tools/pun_profile.py profiles/*.pun` lists a
  profile's name, difficulty and cheats (read only). The difficulty sets the
  player's most health (Easy 5, Normal 3, Hard 2; f_00462120) and multiplies every
  hit the player takes (Easy 0.5, Normal 1, Hard 2; f_004620D0, applied in the
  damage function f_004AA710 at 0x4AA7FE to a player target), so Hard is 3 times
  fewer hits than Normal (2/2 against 3/1) and Easy 3.3 times more; nothing else
  regenerates. Enemies' own health also follows it (f_00452900). The port changes
  none of it. `PUN_QA_LIFELOG=1` logs each change of the player's health with the
  profile's difficulty and cheats (qa_life.c); measured on QA copies of a profile
  set to each difficulty: most health 5 / 3 / 2, difficulty read as set, no cheat on.
- Shader paths: the D3D caps the port reports say "no vertex or pixel
  shaders" (VertexShaderVersion / PixelShaderVersion 0.0), so the game uses its
  fixed-function fallback; its shaders (shaders.vpp: `embm_pc`, `chrome_pc`,
  `charred_skin_pc`, `flashbang_*`, `slaughter_mode_*`) are not used.
