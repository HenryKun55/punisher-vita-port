# Vita art: icon, LiveArea, boot picture and animated splash

The vpk carries the port's presentation art: the bubble icon on the home screen, the LiveArea page
(background and start gate), the boot picture, and an animated opening played before the game starts.

The good art is made from **the user's own pictures** (official promotional art downloaded by the
user), so it is **never committed**: it lives in `platform/vita/art_local/`, which is git-ignored.
Without it, the build falls back to a title card drawn by `tools/make_vita_livearea.py` (Oswald,
white on black, our own) and there is no animation: the still `pic0.png` is the boot picture.

## The files

`platform/vita/art_local/` (what `tools/art/make_variants.py` writes in each variant's `art_local/`):

| File | Size | Format | Where it shows |
|---|---|---|---|
| `sce_sys/icon0.png` | 128x128 | PNG, **8-bit indexed** (palette) | the home screen bubble (masked to a circle, about 116 px across) |
| `sce_sys/pic0.png` | 960x544 | PNG, 8-bit indexed | the picture shown while the app loads, and **the opening's first frame**: the opening loads this very file, so the system's picture turns into the animation without a seam |
| `sce_sys/livearea/contents/bg.png` | 840x500 | PNG, 8-bit indexed | the LiveArea background, with the credit lines at the bottom |
| `sce_sys/livearea/contents/startup.png` | 280x158 | PNG, 8-bit indexed | the LiveArea start gate (the picture you tap to start) |
| `splash/logo.png` | 960x544 | PNG, RGBA, transparent around the logo | the logo layer (white skull, title, red rule) |
| `splash/bg_blur1.png`, `bg_blur2.png` | 960x544 | PNG, RGB | the backdrop a little / a lot out of focus (optional) |
| `splash/logo_blur.png` | 960x544 | PNG, RGBA | the logo out of focus, for its focus-in (optional) |
| `splash/blood.png` | 960x544 | PNG, RGBA | the red that fills the skull, exactly over the logo's skull (optional) |
| `splash/blood_time.png` | 960x544 | PNG, 8-bit grey | when each pixel turns red: 0-250 over the blood's 1.6 s, 255 never (optional) |

Rules of the LiveArea pictures (the system, not our code, reads them):

- Exactly those sizes. `icon0.png`, `pic0.png`, `bg.png` and `startup.png` as 8-bit palette PNGs
  (256 colours), as the LiveArea expects (the packing tools do not check it: a wrong picture shows up
  only on the Vita), and small (ours are 12-150 KB). `tools/art/artlib.py` `save_png8` quantizes with
  dithering.
- `template.xml` (`platform/vita/sce_sys/livearea/contents/template.xml`, committed) names `bg.png` and
  `startup.png`; style `a1`.
- On the LiveArea page (style a1) the background sits at (60, 44) of the 960x544 screen and the gate at
  (340, 183): **the gate covers the middle of the background** (x 280-560, y 139-297 in `bg.png`). Put
  what matters left or right of it (`LA_LEFT`/`LA_RIGHT` in `make_variants.py`), and leave the bottom
  ~70 px to the credit lines.
- The sce_sys pictures are installed with the app and an update from the game (`updater.bin`) does not
  replace them: changing them needs a vpk install.

`splash/` is read by `shim/src/vita_splash.c` (not by the system), so it can be truecolor with alpha.
The layers are full-screen: the code keeps only the box of their visible pixels, so the logo can be put
anywhere and be any shape. Only `pic0.png` and `logo.png` are needed: without the blurred pictures the
backdrop stays sharp, without `blood.png` + `blood_time.png` there is no blood.

## The animated splash

`shim/src/vita_splash.c`, called by `platform_vita.c` before vitaGL starts, draws on the CPU into two
display buffers, one shown while the other is drawn, at 60 frames a second (the user's storyboard, in the
style of a 007 opening):

| Time | What happens |
|---|---|
| 0 - 1.2 s | the poster as the system showed it (`pic0.png`, same pixels: no fade, no black, no jump), held |
| 1.2 - 2.8 s | it goes out of focus (`pic0.png` to `bg_blur1.png` to `bg_blur2.png`) and darkens to 55 % |
| 2.4 - 3.4 s | the logo appears and comes into focus (`logo_blur.png` to `logo.png`) |
| 3.6 - 5.2 s | blood runs down the skull from the top: each pixel of `blood.png` shows when the blood reaches its `blood_time.png` value; runs with round heads go ahead of an uneven edge; the title stays white |
| 5.2 - 6.0 s | held |
| 6.0 - 6.6 s | fade to black; the game starts (version and update panel of `vita_bootui.c` over the black) |

- Any button skips to the end. The update check runs in the background during the opening.
- The log says how it went: `splash: N frames in M ms, K over 16 ms (worst W us), loaded in L ms`.
- `blood_time.png` is made by `blood_time_map` in `make_variants.py` (the curtain's speed, the runs'
  number, width and speed); `blood_fill` makes the red.

The same timeline is in `tools/art/make_variants.py` (`BLUR1`, `BLUR2`, `DARK`, `LOGO_IN`, `LOGO_FOCUS`,
`BLOOD`, `OUT`, `END`, `BLOOD_EDGE`), which draws the MP4/GIF previews with it: change both together.

After the splash, once per port version, a "what's new" panel shows `platform/vita/notes/whatsnew.txt`
(committed: `[en]` and `[pt]` sections, one paragraph a line, Latin-1 characters only, Portuguese when the
Vita's language is Portuguese). It waits for X, O or START, or 8 s; `ux0:data/punisher/notes_seen.txt`
remembers the version shown. Rewrite the notes for every release.

## Swapping the art

1. Make the variants (or your own pictures in the same layout):

   ```sh
   tools/art/make_variants.py <sources dir> /tmp/art_variants          # all: A B C D E F
   tools/art/make_variants.py <sources dir> /tmp/art_variants A C      # some
   ```

   `<sources dir>` holds `background.png` (16:9 poster), `skull.png` (skull on transparent),
   `skull-text.png` (white skull and title on a black square) and `text.png` (the textured title on
   transparent; convert an AVIF first: `magick text.avif text.png`). Each variant gets `art_local/`, a
   contact sheet (`<X>_contact_sheet.png`: every piece, a home screen and a LiveArea mock, the splash at
   five moments) and `<X>_splash.mp4` / `.gif`.

   | Variant | Look |
   |---|---|
   | A poster | the key art, white skull and textured title in its dark left half |
   | B minimal | white skull and plain title on black; only the logo animates |
   | C red | large blood-red grunge skull, textured title |
   | D close | the Punisher up close, faint skull watermark, plain title |
   | E hud | white skull on a red blood splatter, like the game's score badge |
   | F final | **in use**: the poster alone as the background, A's logo on the gate, the red skull as the icon, the full opening above |

2. Install one: `tools/art/install_art.sh /tmp/art_variants/F_final` (copies it into
   `platform/vita/art_local/` and makes the next build repack the vpk). By hand: copy the files into
   `platform/vita/art_local/` with the names above; any of them can be replaced alone.
3. Rebuild the vpk:

   ```sh
   cmake -S . -B build-vita -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake ...
   nice -n 15 cmake --build build-vita -j 6
   ```

   The configure step says which art it took: `VPK: LiveArea pictures from .../art_local/sce_sys` and
   `VPK: animated boot splash from .../art_local/splash` (or that there is none). Check the vpk:
   `unzip -l build-vita/punisher.vpk | grep -E 'sce_sys|splash'`.
4. Install the vpk (VitaShell, or Vita3K: `tools/install_vita3k.sh`). The bubble and the LiveArea
   change only with a vpk install, not with the in-game update.

## Upscaling and vectorizing new pictures

The logos are small (a 300x150 title, a 320x320 skull). Two tools, for two kinds of picture:

- **Flat one-colour shapes** (a skull, plain letters): vectorize with potrace. The edge becomes curves,
  rendered anti-aliased at any size: sharper than any upscale.

  ```sh
  tools/art/prep.py vectorize skull.png skull.svg --png skull_1024.png --width 1024
  tools/art/prep.py vectorize skull-text.png skull-text.svg --from light     # white on black
  ```

- **Textured or shaded pictures** (the textured title, a photo): upscale 4x with Real-ESRGAN
  (`realesrgan-x4plus`), which keeps the texture and sharpens the edges.

  ```sh
  tools/art/prep.py upscale text.png text_x4.png
  ```

  `make_variants.py` goes one step further for the textured title: colour from Real-ESRGAN, edge from
  potrace (the traced alpha), so the letters stay crisp at every size.

Tools: `brew install potrace`; Real-ESRGAN from its official release
(github.com/xinntao/Real-ESRGAN, v0.2.5.0, `realesrgan-ncnn-vulkan-20220424-macos.zip`), unzipped into
`~/tools/realesrgan` (or on the PATH, or `$REALESRGAN`); Python with Pillow and numpy; ffmpeg for the
previews. Image work is heavy: run it with `nice`, one picture at a time.
