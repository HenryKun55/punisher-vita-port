# The Punisher on the PS Vita

Phase 2 of docs/PLAN.md: the recompiled `pun.exe` built for the Vita (vitasdk),
run first in Vita3K, then on the console. Same code as the Mac build; Vita-only
code is behind `__vita__` (C) and `VITA` (CMake).

## Building

Needs [VitaSDK](https://vitasdk.org) (`export VITASDK=$HOME/vitasdk; export PATH=$VITASDK/bin:$PATH`,
with the vdpm packages SDL2, vitashark, libpng, curl, openssl, zlib, zstd),
Python 3 with `capstone` and `Pillow`, and the game installation in `gamedata/pc`.

```sh
tools/build_vitagl_vita.sh    # private vitaGL (pinned commit + tools/vitagl/*.patch) -> deps/vita
tools/build_ffmpeg_vita.sh    # FFmpeg 7.1, Bink demuxer and decoders only        -> deps/vita
cmake -S . -B build-vita -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
nice -n 10 cmake --build build-vita     # -> build-vita/punisher.vpk
```

`deps/` is not in git (`.gitignore`). Without deps/vita/lib/libavformat.a the
movies run black and silent; without the private vitaGL the SDK's is used.
The generated code (build-vita/gen, ~94 MB of C in 55 units) is compiled with
`-O2 -fwrapv -fno-strict-aliasing -fsigned-char`, ARM/Thumb-2 as vitasdk's GCC
defaults, `-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard`.

## Installing the game data

The expected layout (the PC installation folder, the one with `pun.exe`, copied whole):

```
ux0:data/punisher/
  pc/
    pun.exe                  read at start (Windows DLLs and launchers are never loaded)
    dvd_pc/
      data/                  tables.vpp, misc.vpp, misc_pc.vpp, shaders.vpp, audio.vpp, music.vpp,
                             voice.vpp, perm_mot.vpp, mini.vpp, legals.vpp, thp_guns.vpp,
                             and the folders anims/, extras/, movies/, shipping/ ...
    profiles/                written by the game
  punisher.log               the log (send it with a bug report)
  punisher.cfg, punisher.toml  the settings
```

A complete `dvd_pc` is 247 files, about 1.8 GB. The game writes its profiles into `pc/profiles/`.

- **Console**: copy the whole PC installation folder to `ux0:data/punisher/pc/` over FTP
  (VitaShell) or USB, then install the vpk.
- **Vita3K**: `tools/install_vita3k.sh` installs `build-vita/punisher.vpk` into
  the file system of Vita3K's config (`pref-path`) and links
  `ux0/data/punisher/pc` to the installation (no copy).

### Install mistakes it forgives (runtime/src/install.c)

At start, before `pun.exe` is read, the port looks for the install in this order and uses
the first folder that has `pun.exe` **and** all the packfiles above:

1. `ux0:data/punisher/pc/` (the right place);
2. `ux0:data/punisher/` (pun.exe and dvd_pc/ copied straight in, no `pc/` folder);
3. `ux0:data/The Punisher/pc/` and `ux0:data/The Punisher/` (also `ThePunisher`, `The_Punisher`);
4. `ux0:data/pc/`.

(The Vita's file system ignores case: `Punisher` is `punisher`.) In that folder the packfiles
may be in `dvd_pc/data/` (right) or straight in `dvd_pc/` (the files moved up a level): then
`win_path_to_host` (shim/src/kernel32.c) drops the `data/` level of every `dvd_pc/data/...` path
the game opens (`g_data_flat`). Which was used, and every path tried with its result, is in the
log (`install: ...` lines, `dvd_pc holds N files (a complete one: 247)`).

When no folder qualifies, the game does not start: a full-screen message on black says what
it expected and what it found (English, and Portuguese when the game's or the system's language is),
waits for a button and closes the game (`vita_bootui_message`, shim/src/vita_bootui.c, with the
port's own font: it needs nothing else of the game). Incomplete copies (some packfiles missing)
get the same message with the first missing ones. Files inside the packfiles' folders (movies,
anims) are not checked: a copy missing those starts and fails where it needs them (see the log).

QA of the layouts in Vita3K: `LAYOUT=ok|nopc|flat|thepunisher|partial|empty tools/qa_vita3k.sh
"" out/`: the QA file system gets that layout from symlinks to gamedata and a *copy* of
`profiles/`; the message layouts end with `message.png`.

## Mods (Gore Patch, Extended Cut data)

The game's folder is never changed. Mods go in `ux0:data/punisher/mods/<name>/`
laid out like the game's (`dvd_pc/data/tables.vpp`, `dvd_pc/data/mini.vpp`...);
the port opens a mod's file instead of the original of the same path
(folders in alphabetical order, a later one wins; a name starting with `-` or
`.` is off; OPTIONS > GENERAL > MODS switches them all). Details and what each
mod does: docs/MODS.md.

- **Gore Patch 3.7**: nothing to copy. OPTIONS > GENERAL > GORE > "Gore patch",
  restart: the port builds the patch's tables from your own `tables.vpp` into
  `ux0:data/punisher/mods/.cache/gore/` (a few seconds at the first start). If
  you prefer the patch's own file, `dvd_pc/data/tables.vpp` of the US zip
  into `mods/gore-patch/dvd_pc/data/`. The zip's `pun.exe` is the game's
  own; do not copy it over the game's (the UK one would be refused at start).
- **Extended Cut** (data only; its plugin, controller and menu parts do not
  exist on the Vita): on a PC run its installer on a copy of the game folder,
  then copy the changed `dvd_pc/data/*.vpp` into
  `ux0:data/punisher/mods/extended-cut/dvd_pc/...` (same sub-folders).
- A `pun.exe` that is not the US one the port was made from (the UK Gore Patch's)
  stops the start with a message on the boot screen; a patched US exe (the
  4 GB flag, a cracked or Gore Patch one) is accepted, its code changes do nothing.

## Running in Vita3K

- `tools/play_vita3k.sh [MHz]`: install and play (the CPU at 444 MHz by default).
- `tools/qa_vita3k.sh "<script>" [out dir]`: its own Vita3K instance and file
  system (build-vita3k-qa, firmware copied once), a timed input script
  (`ux0:data/punisher/input.txt`, the PUN_INPUT syntax), a screenshot of the
  window at every `shot=NAME`, the log copied to the output dir.

A QA run that plays the path of tools/qa/to_mission.sh (times have margin for
the intro movie, which runs slower than real time in Vita3K):

```sh
S="20000:shot=00_movie,84000:shot=01_profiles,85000:key+CD,85200:key-CD"; t=88000; n=2
for name in profile_selected apartment war_zone briefing start_mission cutscene; do
  S="${S},${t}:shot=0${n}_${name},$((t+500)):key+1C,$((t+700)):key-1C"; t=$((t+8000)); n=$((n+1)); done
S="${S},${t}:mark=mission,$((t+30000)):shot=09_mission_mid,$((t+60000)):mark=end,$((t+61000)):quit"
TIMEOUT=600 tools/qa_vita3k.sh "$S" /tmp/vita_qa
python3 tools/qa/contact_sheet.py /tmp/vita_qa /tmp/vita_qa/contact_sheet.png
```

## State (2026-12-18, Vita3K on the Mac, CPU at 444 MHz)

First vpk (eboot 8.8 MB, 13.0 MB of code): it boots, plays the intro movie with
picture and sound decoded, shows the profile screen, and the scripted path goes
through the apartment, the war zone, the briefing and START MISSION into the
first mission's in-engine cutscene (Ryker's Island). No FATAL, no unimplemented
instruction, no hang (the cross-thread spin of f_00484A60 is not reached since
the loading-screen timer runs on the game thread).

Frame times from the log (`frametime 10s`, game thread, Present to Present).
**Vita3K's timing is not the console's**: these only say where it is slow in the
emulator; the console's numbers decide what to optimise (docs/PLAN.md phase 3).

| where                  | avg ms | p50 ms | p95 ms |
|------------------------|--------|--------|--------|
| intro movie (Bink)     | 26-38  | 30-39  | 41-45  |
| profile screen, menus  | 16.7   | 16.7   | 20     |
| mission (60 s from START MISSION) | 230-250 | 99-111 | 1220-1360 |

### Phase 3 (Vita3K, path to the first mission's cutscene, `tools/qa_vita3k.sh`)

| measure                                   | before            | now                 |
|-------------------------------------------|-------------------|---------------------|
| newlib heap peak (in use, of 278 528 KiB) | ~277.7 MiB (<1 MiB free) | 180.5 MiB (184 805 KiB): **~91 MiB free** |
| intro.bik, BinkOpen to BinkClose (28 s)   | 52.8 s, 21.0 s of waits | 29.1-29.2 s, 5.2-5.6 s of waits, 0 dropped |
| Bink copy + YUV conversion per frame      | 8.8 ms            | 4.9-5.2 ms (NEON)   |
| render queue arenas at the peak           | 24.5 MiB          | 14-16 MiB (cap 4 MiB of chunks) |
| S3TC textures (path to the cutscene)      | 17 326 KiB as RGBA8 | 4331 KiB compressed |

Where the memory went (allocation trace, below): vitaGL's temporary pool
overflowed into the newlib heap by 83-94 MiB in the heavy cutscene frames, when
the render thread's GPU vertex arena (6 MiB per frame) filled and the draws fell
back to client arrays (copied by vitaGL once per attribute). Now a full arena
does glFinish and moves on to the next segment (render_gl.c; logged as
"vertex arena full"): the peak stays at the level of the menus.

Threads on the user cores: game thread core 0, GL (render) thread core 1, the
skinning worker (`pun_skin`, runtime/src/native_skin.c) core 2; the movie decoder
(priority above the game's) and SDL's audio thread on the fourth core when the
game may use it (see below), else on core 2 with the skinning. Vita3K runs guest
threads on host threads whatever the mask, so there it changes nothing (intro
29.17 s -> 29.10 s); it is for the console.

### The fourth core (CapUnlocker)

The Vita's fourth core is reserved for the system; the kernel plugin
[CapUnlocker](https://gamebrew.org/wiki/CapUnlocker_Vita) (GrapheneCt) lets
applications use it. To turn it on:

1. Copy `CapUnlocker.skprx` to `ur0:tai/`.
2. Add it under `*KERNEL` in `ur0:tai/config.txt`:
   ```
   *KERNEL
   ur0:tai/CapUnlocker.skprx
   ```
3. Reboot the console and start HENkaku again.

The game checks at the first movie or sound: it asks for the fourth core
(`SCE_KERNEL_CPU_MASK_SYSTEM`) and keeps it if the system allows it. Without
the plugin the request fails and those threads go to core 2 as before, so the
game runs either way. The log says which: `vita: movies and sound on core 3
(the fourth core is open: CapUnlocker)` or `on core 2 (the fourth core is the
system's)`. `core3=0` in `ux0:data/punisher/punisher.cfg` keeps them on core 2
even with the plugin.

**Allocation trace**: `cmake -S . -B build-vita -DPUN_MEMTRACE=ON` wraps malloc
and friends (and vitaGL's spill into the newlib heap); every 10 s the log gives
the call sites holding the most memory now and at the peak, with
`base mem_report=<addr>` to map them:
`arm-vita-eabi-addr2line -fe build-vita/punisher <site - base + ELF address of mem_report>`.
Turn it off again for measurements (it costs ~2 MiB and some time).

## What fails next

1. **Mission speed**: ~4-10 fps in Vita3K in the cutscene, and the frames that
   fill the vertex arena wait for the GPU (glFinish) in the middle. Measure on
   the console with the profile build (build-vita-prof, `-DPUN_PROFILE=ON`,
   ux0:data/punisher/profile.txt) before changing anything; the Mac profile
   points at CPU skinning (0051C6F0 + 005A3454, docs/PERF.md). A larger arena
   (it lives in the newlib heap, ~91 MiB free now) would avoid the waits.
2. Not yet checked: sound by ear (the log shows the DirectSound buffers playing),
   the controls on the console (the pad mapping of shim/src/pad_input.c), the
   game itself past the first cutscene, the real console (Bink speed, core
   placement).
3. Vita3K QA: run it with the touch panels off
   (`CFG="$(printf 'front_touch=0\nrear_touch=0')" tools/qa_vita3k.sh ...`) and keep
   the mouse off the window: Vita3K turns the host mouse into touches, and a
   stray click skipped the menus in one run.

The recompiler's loop hoisting is fixed (tools/recomp/gen.py): a loop with no
call re-reads guest memory every iteration (a compiler barrier at its head), so
cross-thread spins such as f_00484A60 work on ARM.
