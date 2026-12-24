# punisher-recomp

A static recompilation of **The Punisher** (Volition / THQ, 2005) from its x86
Windows executable to portable C, aimed at the **PlayStation Vita** and running
natively on **macOS** while it is being brought up.

No game data is included. You need your own copy of the PC game: the build
recompiles *your* `pun.exe`, and the game reads its data from your installation.

## Status

- macOS: the game boots to its menus (profile screen), drawn through its
  render-to-texture post-processing.
- Sound: DirectSound8 on SDL audio, the game's MS ADPCM sounds decoded behind
  MSACM (`PUN_WAV_DUMP=<file>` records the mixed output).
- Bink movies with picture and sound, decoded by FFmpeg (`brew install ffmpeg`;
  without it they run black and silent). `tools/qa/movies.sh` checks them.
- Not yet: input mapping for a controller, the Vita build.

## How it works

1. `tools/recomp` disassembles `pun.exe` (Capstone), finds its functions and
   translates every one of them to C, against a flat 32-bit guest memory image,
   with an exact x87 model where the game needs it.
2. `runtime/` loads the executable image and runs the generated code.
3. `shim/` reimplements the parts of Windows the game uses: kernel32 (real
   threads), user32, the C runtime's imports, winmm timers, Direct3D 8 on OpenGL
   (vitaGL on the Vita) with render targets as framebuffer objects, DirectSound
   and DirectInput 8.

The recompiler, runtime and renderer come from the author's Freedom Fighters
and Project IGI ports.

## Building (macOS)

Requirements: CMake 3.20+, Ninja, SDL2, FFmpeg (optional), Python 3 with `capstone`, and your game
installation, whose directory (the one with `pun.exe`) is expected at
`gamedata/pc` (or pass `-DPUN_EXE=/path/to/pun.exe`).

```sh
brew install cmake ninja sdl2 ffmpeg
pip3 install capstone
cmake -S . -B build -G Ninja
cmake --build build
cd gamedata/pc && ../../build/punisher .
```

Diagnostics: `PUN_LOG=<file>`; `PUN_SHOT=N` saves every Nth frame as a BMP;
`PUN_TRACE_EVERY=N` logs every draw of every Nth frame; `PUN_RTT_DEBUG=1` logs
the render target textures and their sampling.
