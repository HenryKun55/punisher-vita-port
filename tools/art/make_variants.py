#!/usr/bin/env python3
"""Make the Vita presentation art of the port in several variants, from the user's own pictures.

Every variant is a complete art_local folder (docs/VITA_ART.md):
  sce_sys/icon0.png                      128x128 bubble icon             (8-bit palette)
  sce_sys/pic0.png                       960x544 boot picture, the opening's first frame (8-bit palette)
  sce_sys/livearea/contents/bg.png       840x500 LiveArea background     (8-bit palette)
  sce_sys/livearea/contents/startup.png  280x158 LiveArea start gate     (8-bit palette)
  splash/logo.png                        960x544 what fades in over it   (RGBA, transparent around)
  and, for the full opening (variant F; each optional, shim/src/vita_splash.c):
  splash/bg_blur1.png, bg_blur2.png      960x544 the backdrop out of focus, a little and a lot (RGB)
  splash/logo_blur.png                   960x544 the logo out of focus (RGBA)
  splash/blood.png                       960x544 the red that fills the skull (RGBA)
  splash/blood_time.png                  960x544 when each pixel turns red (grey 0-250, 255 never)
plus, beside it, a contact sheet (all pieces, a home screen bubble mock and a LiveArea mock)
and a preview of the animated splash (MP4 at 60 fps and a GIF), drawn on the same timeline as
shim/src/vita_splash.c.

The sources (never in the repo: official promotional art) are given as a folder holding
  background.png  16:9 poster, the Punisher on the right, dark left half
  skull.png       the skull, black on transparent
  skull-text.png  white skull and "THE PUNISHER" on a black square
  text.png        "THE PUNISHER" in textured white/red letters on transparent (small)
Flat shapes (the skulls, the plain title) are vectorized with potrace and rendered at each
size; the textured title is upscaled 4x with Real-ESRGAN and its edge redrawn from the traced
alpha (tools/art/artlib.py).

usage: tools/art/make_variants.py <sources dir> <output dir> [variant letters, default: all]
       e.g. tools/art/make_variants.py ~/Downloads/punisher-art /tmp/art_variants A C
Needs Pillow and numpy, potrace, ffmpeg (previews), and realesrgan-ncnn-vulkan (else Lanczos).
"""
import importlib.util
import os
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageOps

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import artlib as A  # noqa: E402

W, H = 960, 544

# The splash's timeline, in seconds: the same numbers as shim/src/vita_splash.c (change both).
BLUR1 = (1.2, 2.0)        # it goes out of focus: sharp to bg_blur1
BLUR2 = (2.0, 2.8)        # then bg_blur1 to bg_blur2
DARK = (1.2, 2.8)         # and darkens meanwhile, to DARK_TO
DARK_TO = 0.55
LOGO_IN = (2.4, 3.2)      # the logo appears (ease-out cubic)
LOGO_FOCUS = (2.4, 3.4)   # and comes into focus: logo_blur to logo
BLOOD = (3.6, 5.2)        # the blood runs down the skull (blood_time 0 to 255, linear)
OUT = (6.0, 6.6)          # held, then faded to black; the game comes next
END = 6.6
BLOOD_EDGE = 96           # the blood's edge: full after 255 / 96 = 3 levels of blood_time


def ramp(t, span):
    return min(1.0, max(0.0, (t - span[0]) / (span[1] - span[0])))


def ease_out(t, p=3):
    t = min(1.0, max(0.0, t))
    return 1 - (1 - t) ** p


# ---- the sources, prepared once ------------------------------------------------------------

class Sources:
    def __init__(self, src, cache):
        self.src, self.cache = src, cache
        os.makedirs(cache, exist_ok=True)
        self.poster = Image.open(os.path.join(src, 'background.png')).convert('RGB')
        # skull.png: the shape is its alpha.
        sk = Image.open(os.path.join(src, 'skull.png')).convert('RGBA')
        a = sk.getchannel('A').point(lambda v: 255 if v >= 128 else 0)
        self.skull_mask = a.crop(a.getbbox())
        # skull-text.png: white shapes inside a black square with a white frame around it.
        st = Image.open(os.path.join(src, 'skull-text.png')).convert('L')
        dark = st.point(lambda v: 255 if v < 60 else 0)
        st = st.crop(dark.getbbox())
        white = st.point(lambda v: 255 if v >= 128 else 0)
        white = white.crop((4, 4, white.width - 4, white.height - 4))   # the frame's own edge
        rows = np.asarray(white).max(axis=1) > 0
        ys = np.nonzero(rows)[0]
        gaps = np.nonzero(np.diff(ys) > 8)[0]
        cut = ys[gaps[-1]] + 1          # the last gap: between the skull and the text
        self.st_skull = white.crop((0, 0, white.width, cut)).crop(white.crop((0, 0, white.width, cut)).getbbox())
        txt = white.crop((0, cut, white.width, white.height))
        self.st_text = txt.crop(txt.getbbox())
        # text.png: Real-ESRGAN x4 (cached), the alpha traced for its edge, the colour dilated outwards.
        up = os.path.join(cache, 'text_x4.png')
        if not os.path.exists(up):
            self.title_method = A.upscale_x4(os.path.join(src, 'text.png'), up)
        else:
            self.title_method = 'cached'
        t = Image.open(up).convert('RGBA')
        ta = t.getchannel('A').point(lambda v: 255 if v >= 110 else 0)
        box = ta.getbbox()
        self.title_mask = ta.crop(box)
        rgb = t.convert('RGB').crop(box)
        # Real-ESRGAN darkens the colour along the letters' edges (it saw them over transparent black): the
        # colour is kept well inside the letters and spread outwards from there, under the traced edge.
        inner = t.getchannel('A').crop(box).point(lambda v: 255 if v >= 250 else 0).filter(ImageFilter.MinFilter(7))
        grown = rgb
        for _ in range(4):
            grown = Image.composite(rgb, grown.filter(ImageFilter.MaxFilter(5)), inner)
            inner = inner.filter(ImageFilter.MaxFilter(5))
        self.title_rgb = grown
        A.svg(self.skull_mask, os.path.join(cache, 'skull.svg'))
        A.svg(self.st_text, os.path.join(cache, 'title_plain.svg'))
        A.svg(self.st_skull, os.path.join(cache, 'skull_text_skull.svg'))

    # The pieces, at a size.
    def skull(self, height, color=(255, 255, 255)):
        m = A.trace(self.skull_mask, round(self.skull_mask.width * height / self.skull_mask.height), height)
        return A.solid(m, color)

    def skull_alpha(self, height):
        return A.trace(self.skull_mask, round(self.skull_mask.width * height / self.skull_mask.height), height)

    def white_skull(self, height, color=(255, 255, 255)):
        """The skull of skull-text.png (white on black there: its eyes are cut out)."""
        m = A.trace(self.st_skull, round(self.st_skull.width * height / self.st_skull.height), height)
        return A.solid(m, color)

    def plain_title(self, width, color=(255, 255, 255)):
        return A.solid(A.trace(self.st_text, width), color)

    def title(self, width):
        """The textured title at width: Real-ESRGAN colour, potrace edge."""
        m = A.trace(self.title_mask, width)
        rgb = self.title_rgb.resize(m.size, Image.LANCZOS)
        layer = rgb.convert('RGBA')
        layer.putalpha(m)
        return layer


# ---- the variants -----------------------------------------------------------------------------
# Each returns: backdrop (960x544 RGB), logo (960x544 RGBA), icon (128 RGB),
# LiveArea background without credits (840x500 RGB), gate (280x158 RGB).

# The LiveArea page (style a1, as Vita3K lays it out: vita3k/gui-qt/src/live_area_widget.cpp): the background at
# (60, 44) on the 960x544 screen, the start gate at (340, 183), so over the background's middle (x 280-560, y 139-297).
# What matters in the background goes left or right of it.
LA_BG_X, LA_BG_Y, LA_GATE_X, LA_GATE_Y = 60, 44, 340, 183
LA_LEFT, LA_RIGHT = 140, 700


def layer_canvas(size=(W, H)):
    return Image.new('RGBA', size, (0, 0, 0, 0))


def place(canvas, layer, cx, cy, opacity=1.0):
    return A.over(canvas, layer, A.centered(canvas.size, layer, cx, cy), opacity)


def red_rule(canvas, cx, y, width, thick=4, color=(190, 14, 14)):
    d = ImageDraw.Draw(canvas)
    d.rectangle((cx - width / 2, y, cx + width / 2, y + thick - 1), fill=color + (255,))
    return canvas


def variant_a(s):
    """Poster: the key art, the textured title in its dark left half."""
    bg = A.cover(s.poster, (W, H))
    logo = layer_canvas()
    logo = place(logo, s.skull(120), 248, 168)
    logo = place(logo, s.title(420), 248, 290)
    logo = red_rule(logo, 248, 328, 300)
    icon = A.crop_scaled(s.poster, (1250, 70, 1870, 690), (128, 128))
    la = A.cover(s.poster, (840, 500))
    la_logo = place(layer_canvas((840, 500)), s.skull(110), LA_LEFT, 150)
    la_logo = place(la_logo, s.title(250), LA_LEFT, 250)
    la_logo = red_rule(la_logo, LA_LEFT, 276, 180)
    la = A.over(la, la_logo).convert('RGB')
    gate = A.crop_scaled(s.poster, (330, 40, 1920, 937), (280, 158))
    gate = place(gate, s.skull(44), 66, 52)
    gate = place(gate, s.title(118), 66, 98).convert('RGB')
    return bg, logo, icon, la, gate


def variant_b(s):
    """Minimal: the white skull and the plain title on black, nothing else."""
    bg = Image.new('RGB', (W, H), (0, 0, 0))
    logo = layer_canvas()
    logo = place(logo, s.white_skull(300), W / 2, 30 + 150)
    logo = place(logo, s.plain_title(440), W / 2, 450)
    icon = A.over(Image.new('RGB', (128, 128)), s.white_skull(100), (64 - s.white_skull(100).width / 2, 14)).convert('RGB')
    la = Image.new('RGB', (840, 500))
    la = place(la, s.white_skull(250), LA_LEFT, 218)
    la = place(la, s.plain_title(240), LA_RIGHT, 218).convert('RGB')
    gate = Image.new('RGB', (280, 158))
    gate = place(gate, s.white_skull(112), 62, 79)
    gate = place(gate, s.plain_title(150), 192, 79).convert('RGB')
    return bg, logo, icon, la, gate


def grunge_backdrop(size, seed, tint=(40, 6, 6), base=8):
    """Near black with a faint stained-concrete texture."""
    w, h = size
    n = A.noise(size, seed, octaves=7, base=4)
    g = A.grain(size, seed + 7, 0.6)
    v = (n * 0.8 + g * 0.2) ** 1.6
    vig = A.vignette(size, 0.75)
    rgb = np.stack([base + v * tint[0], base * 0.6 + v * tint[1], base * 0.6 + v * tint[2]], -1) * vig[..., None]
    return Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), 'RGB')


def blood_skull(s, height, seed):
    """The skull in blood red, worn by a grunge texture, darker at the edges."""
    m = s.skull_alpha(height)
    m = A.erode_grunge(m, seed, strength=0.3, scale=height / 300)
    w, h = m.size
    n = A.noise((w, h), seed + 3, octaves=6, base=3)
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    r = 120 + 110 * n - 40 * y
    rgb = np.stack([r, 6 + 14 * n, 6 + 10 * n], -1)
    return A.textured(m, rgb)


def variant_c(s):
    """Red: a large blood-red grunge skull, the textured title under it."""
    bg = grunge_backdrop((W, H), 11)
    logo = layer_canvas()
    logo = place(logo, blood_skull(s, 380, 5), W / 2, 22 + 190)
    logo = place(logo, s.title(400), W / 2, 466)
    icon_bg = grunge_backdrop((128, 128), 12, base=10)
    icon = place(icon_bg, blood_skull(s, 112, 6), 64, 64).convert('RGB')
    la = grunge_backdrop((840, 500), 13)
    la = place(la, blood_skull(s, 280, 7), LA_LEFT, 218)
    la = place(la, s.title(250), LA_RIGHT, 218).convert('RGB')
    gate = grunge_backdrop((280, 158), 14, base=10)
    gate = place(gate, blood_skull(s, 130, 8), 62, 79)
    gate = place(gate, s.title(150), 192, 79).convert('RGB')
    return bg, logo, icon, la, gate


def variant_d(s):
    """Close: the Punisher up close; a large faint skull and the plain title on the left."""
    bg = A.crop_scaled(s.poster, (640, 40, 1920, 760), (W, H))
    shade = np.clip(np.linspace(-0.25, 1.6, W, dtype=np.float32), 0, 1)[None, :].repeat(H, 0)
    bg = A.multiply(bg, 0.12 + 0.88 * shade)
    logo = layer_canvas()
    logo = place(logo, s.white_skull(400), 230, H / 2, opacity=0.10)
    logo = place(logo, s.plain_title(380), 230, 272)
    logo = red_rule(logo, 230, 302, 220)
    icon = A.crop_scaled(s.poster, (1395, 170, 1815, 590), (128, 128))
    icon = ImageOps.autocontrast(icon, cutoff=1)
    la = A.multiply(A.crop_scaled(s.poster, (640, 40, 1920, 802), (840, 500)), 0.12 + 0.88 * shade[:500, :840])
    la = place(la, s.white_skull(380), LA_LEFT, 218, opacity=0.10)
    la = place(la, s.plain_title(240), LA_LEFT, 212)
    la = red_rule(la, LA_LEFT, 234, 160).convert('RGB')
    gate = A.crop_scaled(s.poster, (1180, 150, 1900, 556), (280, 158))
    gshade = np.clip(np.linspace(-0.6, 1.5, 280, dtype=np.float32), 0, 1)[None, :].repeat(158, 0) ** 1.5
    gate = A.multiply(gate, 0.06 + 0.94 * gshade)
    gate = place(gate, s.plain_title(112), 66, 79)
    gate = red_rule(gate, 66, 92, 70, thick=2).convert('RGB')
    return bg, logo, icon, la, gate


def hud_badge(s, size, seed):
    """The game's HUD look: a white skull over a red blood splatter (as by the score)."""
    w, h = size
    sp = A.splatter(size, seed, radius=min(w, h) * 0.22, drops=int(w * h / 1200))
    n = A.noise(size, seed + 2, octaves=6, base=3)
    rgb = np.stack([110 + 90 * n, 4 + 10 * n, 6 + 10 * n], -1)
    badge = A.textured(sp, rgb)
    sk = s.white_skull(round(h * 0.56), (245, 245, 240))
    return place(badge, sk, w / 2, h / 2)


def variant_e(s):
    """Game HUD: the white skull on a red splatter, dark alley tones, the plain title."""
    bg = grunge_backdrop((W, H), 21, tint=(14, 16, 22), base=10)
    logo = layer_canvas()
    logo = place(logo, hud_badge(s, (560, 430), 3), W / 2, 212)
    logo = place(logo, s.plain_title(420), W / 2, 470)
    icon = place(Image.new('RGB', (128, 128), (14, 14, 18)), hud_badge(s, (170, 170), 4), 64, 64).convert('RGB')
    la = grunge_backdrop((840, 500), 22, tint=(14, 16, 22), base=10)
    la = place(la, hud_badge(s, (300, 300), 5), LA_LEFT, 218)
    la = place(la, s.plain_title(240), LA_RIGHT, 218).convert('RGB')
    gate = grunge_backdrop((280, 158), 23, tint=(14, 16, 22), base=12)
    gate = place(gate, hud_badge(s, (150, 150), 6), 64, 79)
    gate = place(gate, s.plain_title(140), 200, 79).convert('RGB')
    return bg, logo, icon, la, gate


def blood_time_map(alpha, seed):
    """When each pixel of the skull turns red (0-250; 255 outside): a curtain coming down from the top with a
    wavy edge, and runs of blood ahead of it, faster, with round heads (the drips of a 007-style opening)."""
    a = np.asarray(alpha, np.float32) / 255
    ys, xs = np.nonzero(a > 0)
    x0, x1, y0, y1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    hs, ws = y1 - y0, x1 - x0
    rng = np.random.default_rng(seed)
    span = hs * 1.2                       # the curtain goes span pixels in the whole time
    xx = np.arange(ws, dtype=np.float32)
    wave = np.zeros(ws, np.float32)
    for k in range(1, 6):                 # a wavy, uneven edge
        wave += rng.uniform(-1, 1) * np.sin(xx / ws * np.pi * (k * 2 + rng.uniform(0, 1)) + rng.uniform(0, 6)) / k
    wave *= hs * 0.035
    yy = np.arange(hs, dtype=np.float32)[:, None]
    t = (yy + wave[None, :] + hs * 0.06) / span
    # runs: (count, width, start, speed): long fast ones, then many short slow ones that scallop the edge
    for count, wr, tsr, vr in ((12, (0.016, 0.038), (0.03, 0.55), (1.8, 3.4)),
                               (34, (0.012, 0.03), (0.0, 0.75), (1.15, 1.5))):
        for _ in range(count):
            cx = rng.uniform(0.02, 0.98) * ws
            w = hs * rng.uniform(*wr)
            ts = rng.uniform(*tsr)
            v = rng.uniform(*vr)
            ystart = ts * span + wave[int(min(ws - 1, cx))]
            dx = np.abs(xx - cx) / w
            # a drop's round head: its middle leads, its sides follow on a half circle
            head = np.where(dx < 1, w * (1 - np.sqrt(np.clip(1 - dx ** 2, 0, 1))), np.inf)
            tf = ts + (yy - ystart + head[None, :]) / (span * v)
            t = np.minimum(t, np.where(yy >= ystart - w, tf, np.inf))
    t = np.clip(t, 0, 1)
    level = np.full(a.shape, 255, np.uint8)
    sub_a = a[y0:y1, x0:x1]
    lv = np.clip(np.round(t * 250), 0, 250).astype(np.uint8)
    level[y0:y1, x0:x1] = np.where(sub_a > 0, lv, 255)
    return Image.fromarray(level, 'L')


def blood_fill(alpha, seed):
    """The red of the skull: dark blood with light vertical streaks, a little lighter at the top."""
    w, h = alpha.size
    n = A.noise((w, max(8, h // 10)), seed, octaves=5, base=6).astype(np.float32)
    streak = np.asarray(Image.fromarray((n * 255).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255
    fine = A.noise((w, h), seed + 1, octaves=6, base=8)
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    r = 128 + 60 * streak + 20 * fine - 30 * y
    rgb = np.stack([r, 6 + 10 * streak, 8 + 8 * fine], -1)
    return A.textured(alpha, rgb)


def blur_rgba(layer, radius):
    """A layer out of focus, its colour blurred premultiplied (no dark fringe)."""
    a = np.asarray(layer, np.float32) / 255
    pm = np.concatenate([a[..., :3] * a[..., 3:], a[..., 3:]], -1)
    out = []
    for c in range(4):
        ch = Image.fromarray((pm[..., c] * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius))
        out.append(np.asarray(ch, np.float32) / 255)
    pm = np.stack(out, -1)
    al = pm[..., 3:]
    rgb = np.where(al > 1e-4, pm[..., :3] / np.maximum(al, 1e-4), 0)
    return Image.fromarray((np.clip(np.concatenate([rgb, al], -1), 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA')


def gate_logo(s, size=(280, 158)):
    """The logo of variant A (white skull, textured title, red rule) on black, for the start gate."""
    w, h = size
    k = h / 158
    g = Image.new('RGB', size, (0, 0, 0))
    g = place(g, s.skull(round(62 * k)), w / 2, 42 * k)
    g = place(g, s.title(round(236 * k)), w / 2, 106 * k)
    return red_rule(g, w / 2, round(127 * k), round(170 * k), thick=max(2, round(3 * k))).convert('RGB')


def red_icon(s):
    """The bubble: the vector skull in blood red, a light texture, on a very dark red."""
    bgc = np.zeros((128, 128, 3), np.float32) + (22, 3, 3)
    vig = A.vignette((128, 128), 0.5)
    bg = Image.fromarray((bgc * vig[..., None]).astype(np.uint8), 'RGB')
    m = s.skull_alpha(104)
    w, h = m.size
    n = A.noise((w, h), 31, octaves=5, base=3)
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    rgb = np.stack([150 + 50 * n - 20 * y, 14 + 10 * n, 12 + 8 * n], -1)
    return place(bg, A.textured(m, rgb), 64, 64).convert('RGB')


def variant_f(s):
    """Final (the user's choice): the poster alone as the background, A's logo on the gate, the red skull as
    the icon; the opening: the poster blurs and darkens, the logo comes into focus, blood runs down the skull."""
    bg = A.cover(s.poster, (W, H))
    logo = layer_canvas()
    skull_h, skull_cy = 230, 196
    sk = s.skull(skull_h)
    skull_pos = A.centered((W, H), sk, W / 2, skull_cy)
    logo = A.over(logo, sk, skull_pos)
    logo = place(logo, s.title(560), W / 2, 384)
    logo = red_rule(logo, W / 2, 440, 400, thick=5)
    skull_a = layer_canvas()
    skull_a = A.over(skull_a, A.solid(s.skull_alpha(skull_h), (255, 255, 255)), skull_pos).getchannel('A')
    blood = blood_fill(skull_a, 41)
    la = A.cover(s.poster, (840, 500))
    return dict(bg=bg, logo=logo, icon=red_icon(s), la=la, gate=gate_logo(s), pic0=bg,
                bg_blur1=bg.filter(ImageFilter.GaussianBlur(5)), bg_blur2=bg.filter(ImageFilter.GaussianBlur(16)),
                logo_blur=blur_rgba(logo, 9), blood=blood, blood_time=blood_time_map(skull_a, 7))


VARIANTS = {
    'A': ('poster', 'Poster: the key art, textured title in the dark left half', variant_a),
    'B': ('minimal', 'Minimal: white skull and plain title on black (only the logo animates)', variant_b),
    'C': ('red', 'Red: large blood-red grunge skull, textured title', variant_c),
    'D': ('close', 'Close: the Punisher up close, faint skull watermark, plain title', variant_d),
    'E': ('hud', "Game HUD: white skull on a red splatter, as the game's score badge", variant_e),
    'F': ('final', 'Final: the poster alone, A\'s logo on the gate, red skull icon, blood-filled skull opening', variant_f),
}


# ---- output: art_local, contact sheet, splash preview ---------------------------------------

def credits(img):
    spec = importlib.util.spec_from_file_location('mkla', os.path.join(A.ROOT, 'tools', 'make_vita_livearea.py'))
    mkla = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mkla)
    return mkla.draw_credits(img, '')


class Splash:
    """The splash's layers as float arrays, drawn frame by frame as shim/src/vita_splash.c draws them."""

    def __init__(self, pieces):
        f = lambda im: np.asarray(im.convert('RGB'), np.float32) / 255  # noqa: E731

        def pm(im):
            a = np.asarray(im.convert('RGBA'), np.float32) / 255
            return np.concatenate([a[..., :3] * a[..., 3:], a[..., 3:]], -1)
        self.bg = f(pieces['bg'])
        self.blur1 = f(pieces['bg_blur1']) if 'bg_blur1' in pieces else self.bg
        self.blur2 = f(pieces['bg_blur2']) if 'bg_blur2' in pieces else self.blur1
        self.logo = pm(pieces['logo'])
        self.logo_blur = pm(pieces['logo_blur']) if 'logo_blur' in pieces else self.logo
        self.blood = pm(pieces['blood']) if 'blood' in pieces else None
        self.time = np.asarray(pieces['blood_time'], np.float32) if 'blood_time' in pieces else None

    def frame(self, t):
        b1, b2 = ramp(t, BLUR1), ramp(t, BLUR2)
        bright = 1 - (1 - DARK_TO) * ramp(t, DARK)
        if b2 > 0:
            out = self.blur1 * (1 - b2) + self.blur2 * b2
        else:
            out = self.bg * (1 - b1) + self.blur1 * b1
        out = out * bright
        k, focus = ease_out(ramp(t, LOGO_IN), 3), ease_out(ramp(t, LOGO_FOCUS), 3)
        if k > 0:
            lp = (self.logo_blur * (1 - focus) + self.logo * focus) * k
            out = lp[..., :3] + out * (1 - lp[..., 3:])
        if self.blood is not None and t >= BLOOD[0]:
            level = ramp(t, BLOOD) * 255
            cov = np.clip((level - self.time) * BLOOD_EDGE / 255, 0, 1)[..., None]
            cov = np.where(self.time[..., None] >= 255, 0, cov)
            bp = self.blood * cov
            out = bp[..., :3] + out * (1 - bp[..., 3:])
        out = out * (1 - ramp(t, OUT))
        return Image.fromarray(np.clip(out * 255 + 0.5, 0, 255).astype(np.uint8), 'RGB')


STRIP_TIMES = (0.0, 1.8, 2.8, 3.3, 4.2, 5.6)


def preview(pieces, outdir, name):
    sp = Splash(pieces)
    mp4 = os.path.join(outdir, name + '_splash.mp4')
    gif = os.path.join(outdir, name + '_splash.gif')
    n = int(END * 60) + 30
    ff = ['nice', '-n', '15', 'ffmpeg', '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', '%dx%d' % (W, H),
          '-framerate', '60', '-i', '-']
    enc = subprocess.Popen(ff + ['-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '16', mp4], stdin=subprocess.PIPE)
    still = np.asarray(pieces['bg'].convert('RGB'), np.uint8).tobytes()
    for i in range(60):   # a second of pic0.png as the system shows it while the app loads
        enc.stdin.write(still)
    for i in range(n):
        enc.stdin.write(sp.frame(i / 60).tobytes())
    enc.stdin.close()
    enc.wait()
    subprocess.run(['nice', '-n', '15', 'ffmpeg', '-v', 'error', '-y', '-i', mp4, '-vf',
                    'fps=30,scale=480:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=200[p];[b][p]paletteuse',
                    '-loop', '0', gif], check=True)
    keys = [sp.frame(t).resize((320, 181), Image.LANCZOS) for t in STRIP_TIMES]
    strip = Image.new('RGB', (320 * len(keys) + 8 * (len(keys) - 1), 181), (40, 40, 44))
    for i, k in enumerate(keys):
        strip.paste(k, (i * 328, 0))
    return strip


def circle(img, d):
    im = img.resize((d, d), Image.LANCZOS).convert('RGBA')
    m = Image.new('L', (d * 4, d * 4), 0)
    ImageDraw.Draw(m).ellipse((0, 0, d * 4 - 1, d * 4 - 1), fill=255)
    im.putalpha(m.resize((d, d), Image.LANCZOS))
    return im


def home_mock(icon):
    """A Vita home screen page with the bubble among others (approximate layout)."""
    scr = Image.new('RGB', (W, H))
    y, x = np.mgrid[0:H, 0:W]
    grad = np.stack([20 + x / W * 30, 40 + y / H * 50, 90 + x / W * 60], -1)
    scr = Image.fromarray(grad.astype(np.uint8), 'RGB').convert('RGBA')
    d = ImageDraw.Draw(scr)
    d.rectangle((0, 0, W, 30), fill=(0, 0, 0, 120))
    rows = [(4, 150), (3, 290), (3, 430)]
    spots = []
    for count, cy in rows:
        for i in range(count):
            spots.append((W / 2 + (i - (count - 1) / 2) * 175 + (40 if count == 3 else 0), cy))
    for i, (cx, cy) in enumerate(spots):
        b = circle(icon, 116) if i == 4 else None
        if b is None:
            d.ellipse((cx - 58, cy - 58, cx + 58, cy + 58), fill=(200, 205, 215, 200))
            continue
        shadow = Image.new('RGBA', (W, H), (0, 0, 0, 0))
        ImageDraw.Draw(shadow).ellipse((cx - 60, cy - 56, cx + 60, cy + 64), fill=(0, 0, 0, 110))
        scr = Image.alpha_composite(scr, shadow.filter(ImageFilter.GaussianBlur(5)))
        scr = A.over(scr, b, (cx - 58, cy - 58))
        d = ImageDraw.Draw(scr)
        d.ellipse((cx - 58, cy - 58, cx + 58, cy + 58), outline=(255, 255, 255, 90), width=2)
    return scr.convert('RGB')


def livearea_mock(bg, gate):
    """The LiveArea page: the background and the start gate (approximate layout)."""
    scr = Image.new('RGB', (W, H), (12, 12, 14))
    scr.paste(bg, (LA_BG_X, LA_BG_Y))
    d = ImageDraw.Draw(scr)
    d.rectangle((0, 0, W, 30), fill=(0, 0, 0))
    gx, gy = LA_GATE_X, LA_GATE_Y
    d.rounded_rectangle((gx - 6, gy - 6, gx + 286, gy + 164), 10, fill=(235, 235, 235))
    scr.paste(gate, (gx, gy))
    return scr


def label(img, text, size=22):
    f = ImageFont.truetype(A.FONT, size)
    f.set_variation_by_name('Regular')
    out = Image.new('RGB', (img.width, img.height + size + 14), (30, 30, 34))
    out.paste(img, (0, size + 14))
    ImageDraw.Draw(out).text((4, 4), text, font=f, fill=(225, 225, 225))
    return out


def contact_sheet(letter, desc, pieces, strip, path):
    icon, pic0, labg, gate, logo, bg = pieces
    checker = Image.new('RGB', (W, H), (60, 60, 60))
    cd = ImageDraw.Draw(checker)
    for y in range(0, H, 16):
        for x in range(0, W, 16):
            if (x // 16 + y // 16) % 2:
                cd.rectangle((x, y, x + 15, y + 15), fill=(90, 90, 90))
    logo_view = Image.alpha_composite(checker.convert('RGBA'), logo).convert('RGB')
    icons = Image.new('RGB', (430, 300), (30, 30, 34))
    icons.paste(icon.resize((256, 256), Image.NEAREST), (0, 0))
    icons.paste(icon, (270, 0))
    icons.paste(circle(icon, 116), (270, 140), circle(icon, 116))
    icons.paste(circle(icon, 64), (396, 140), circle(icon, 64))
    icons.paste(circle(icon, 30), (396, 214), circle(icon, 30))
    tiles = [
        [label(pic0, 'pic0.png 960x544 (the loading picture = the first frame of the opening)'), label(livearea_mock(labg, gate), 'LiveArea mock (bg 840x500 + gate 280x158)')],
        [label(home_mock(icon), 'Home screen bubble mock'), label(logo_view, 'splash/logo.png (RGBA) over a checkerboard')],
        [label(icons, 'icon0 128x128: 2x, 1:1, bubble 116 / 64 / 30 px'), label(gate.resize((560, 316), Image.LANCZOS), 'startup.png 280x158 (2x)'),
         label(bg.resize((480, 272), Image.LANCZOS), 'splash/bg.png')],
        [label(strip, 'splash at ' + ' / '.join('%.1f' % t for t in STRIP_TIMES) + ' s (of %.1f)' % END)],
    ]
    rows = []
    for r in tiles:
        h = max(t.height for t in r)
        row = Image.new('RGB', (sum(t.width for t in r) + 16 * (len(r) - 1), h), (30, 30, 34))
        x = 0
        for t in r:
            row.paste(t, (x, 0))
            x += t.width + 16
        rows.append(row)
    sw = max(r.width for r in rows) + 32
    title_h = 56
    sheet = Image.new('RGB', (sw, title_h + sum(r.height + 16 for r in rows) + 16), (30, 30, 34))
    f = ImageFont.truetype(A.FONT, 32)
    f.set_variation_by_name('Bold')
    ImageDraw.Draw(sheet).text((16, 10), 'Variant %s - %s' % (letter, desc), font=f, fill=(255, 255, 255))
    y = title_h
    for r in rows:
        sheet.paste(r, (16, y))
        y += r.height + 16
    sheet.save(path)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    letters = [l.upper() for l in sys.argv[3:]] or list(VARIANTS)
    s = Sources(src, os.path.join(out, '_cache'))
    print('textured title upscale: %s' % s.title_method)
    for letter in letters:
        name, desc, fn = VARIANTS[letter]
        pieces = fn(s)
        if isinstance(pieces, tuple):
            pieces = dict(zip(('bg', 'logo', 'icon', 'la', 'gate'), pieces))
        bg, logo = pieces['bg'], pieces['logo']
        # pic0.png is the opening's first picture (the system shows it while the app loads; vita_splash.c
        # starts from it): the backdrop alone.
        pic0 = bg
        labg = credits(pieces['la'])
        vdir = os.path.join(out, '%s_%s' % (letter, name))
        art = os.path.join(vdir, 'art_local')
        if os.path.isdir(os.path.join(art, 'splash')):
            for f in os.listdir(os.path.join(art, 'splash')):
                os.remove(os.path.join(art, 'splash', f))
        A.save_png8(pieces['icon'], os.path.join(art, 'sce_sys', 'icon0.png'))
        A.save_png8(pic0, os.path.join(art, 'sce_sys', 'pic0.png'))
        A.save_png8(labg, os.path.join(art, 'sce_sys', 'livearea', 'contents', 'bg.png'))
        A.save_png8(pieces['gate'], os.path.join(art, 'sce_sys', 'livearea', 'contents', 'startup.png'))
        for key in ('logo', 'bg_blur1', 'bg_blur2', 'logo_blur', 'blood', 'blood_time'):
            if key in pieces:
                A.save_png(pieces[key], os.path.join(art, 'splash', key + '.png'))
        # What the Vita shows comes from the palette files: the sheet uses them too.
        ld = lambda p: Image.open(os.path.join(art, 'sce_sys', p)).convert('RGB')  # noqa: E731
        # the opening starts from pic0.png as the Vita decodes it (256 colours)
        pieces['bg'] = ld('pic0.png')
        strip = preview(pieces, vdir, letter)
        sheet = (ld('icon0.png'), ld('pic0.png'), ld('livearea/contents/bg.png'), ld('livearea/contents/startup.png'), logo, bg)
        contact_sheet(letter, desc, sheet, strip, os.path.join(vdir, '%s_contact_sheet.png' % letter))
        print('variant %s: %s' % (letter, vdir))


if __name__ == '__main__':
    main()
