#!/usr/bin/env python3
"""Make the port's own menu art (shim/src/menu_art.c): one RGBA atlas with the
Vita's button glyphs, a drawing of the Vita (front and back) for the controls
diagram, the pages' icons, a skull, the restart and scroll markers, and the
Oswald font (SIL Open Font License, platform/vita/fonts/OFL.txt) in two sizes.

Everything is drawn here, in the look of the game's own menus (black, white,
the red of its selection bar); nothing is taken from the game or other games.
Run by CMake; writes a C file with the atlas (zlib) and the sprite tables.

usage: tools/make_menu_art.py <output .c> [preview .png]
Needs Pillow.

Coordinates: the atlas is drawn at SCALE pixels per game pixel (the menus are
640x480); the C tables give sprite sizes in game pixels.
"""
import math
import os
import sys
import zlib

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = os.path.join(ROOT, 'platform', 'vita', 'fonts', 'Oswald.ttf')
SCALE = 2
ATLAS_W, ATLAS_H = 1024, 1024

RED = (190, 16, 16, 255)
RED_DARK = (110, 8, 8, 255)
WHITE = (236, 236, 236, 255)
GREY = (150, 150, 150, 255)
GREY_DARK = (58, 58, 58, 255)
BODY = (24, 24, 26, 255)
BLACK = (0, 0, 0, 255)
# the face buttons' symbols (the console's own colours, muted to sit on black)
C_CROSS = (120, 160, 230, 255)
C_CIRCLE = (230, 90, 90, 255)
C_SQUARE = (220, 130, 200, 255)
C_TRIANGLE = (90, 200, 160, 255)


def S(v):
    return int(round(v * SCALE))


def canvas(w, h):
    """A sprite of w x h game pixels, drawn 4x larger and scaled down (smooth edges)."""
    img = Image.new('RGBA', (S(w) * 4, S(h) * 4), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img), SCALE * 4


def finish(img, w, h):
    return img.resize((S(w), S(h)), Image.LANCZOS)


def ellipse(d, k, x0, y0, x1, y1, **kw):
    if 'width' in kw:
        kw['width'] = max(1, int(kw['width'] * k))
    d.ellipse([x0 * k, y0 * k, x1 * k, y1 * k], **kw)


def rrect(d, k, x0, y0, x1, y1, r, **kw):
    if 'width' in kw:
        kw['width'] = max(1, int(kw['width'] * k))
    d.rounded_rectangle([x0 * k, y0 * k, x1 * k, y1 * k], radius=r * k, **kw)


def poly(d, k, pts, **kw):
    d.polygon([(x * k, y * k) for x, y in pts], **kw)


def line(d, k, pts, w, fill):
    d.line([(x * k, y * k) for x, y in pts], fill=fill, width=max(1, int(w * k)), joint='curve')


def font(size, weight='Bold'):
    f = ImageFont.truetype(FONT, int(size))
    try:
        f.set_variation_by_name(weight)
    except Exception:
        pass
    return f


def text_center(d, k, cx, cy, s, size, fill, weight='Bold'):
    f = font(size * k, weight)
    box = d.textbbox((0, 0), s, font=f)
    d.text((cx * k - (box[0] + box[2]) / 2, cy * k - (box[1] + box[3]) / 2), s, font=f, fill=fill)


# ---- button glyphs (24 x 24 game pixels) ----------------------------------------

G = 24


def round_button(symbol):
    img, d, k = canvas(G, G)
    ellipse(d, k, 1, 1, G - 1, G - 1, fill=BODY, outline=GREY, width=1.4)
    c = G / 2
    if symbol == 'cross':
        a = 5.2
        line(d, k, [(c - a, c - a), (c + a, c + a)], 2.4, C_CROSS)
        line(d, k, [(c - a, c + a), (c + a, c - a)], 2.4, C_CROSS)
    elif symbol == 'circle':
        ellipse(d, k, c - 5.6, c - 5.6, c + 5.6, c + 5.6, outline=C_CIRCLE, width=2.3)
    elif symbol == 'square':
        rrect(d, k, c - 5.2, c - 5.2, c + 5.2, c + 5.2, 0.6, outline=C_SQUARE, width=2.2)
    elif symbol == 'triangle':
        h = 11.0
        pts = [(c, c - h * 0.58), (c + h * 0.58, c + h * 0.42), (c - h * 0.58, c + h * 0.42), (c, c - h * 0.58)]
        line(d, k, pts, 2.2, C_TRIANGLE)
    return finish(img, G, G)


def shoulder(label, right):
    w, h = 30, 20
    img, d, k = canvas(w, h)
    # a trigger seen from the front: flat bottom, rounded outer top corner
    rrect(d, k, 1, 1, w - 1, h - 1, 6, fill=BODY, outline=GREY, width=1.4)
    text_center(d, k, w / 2, h / 2 + 0.5, label, 13, WHITE)
    return finish(img, w, h), w, h


def pill(label, w=38, h=16, size=9.5):
    img, d, k = canvas(w, h)
    rrect(d, k, 1, 1, w - 1, h - 1, h / 2 - 1, fill=BODY, outline=GREY, width=1.2)
    text_center(d, k, w / 2, h / 2 + 0.3, label, size, WHITE)
    return finish(img, w, h), w, h


def dpad(arm):
    img, d, k = canvas(G, G)
    c, a, t = G / 2, 10.5, 4.2
    shape = [(c - t, c - a), (c + t, c - a), (c + t, c - t), (c + a, c - t), (c + a, c + t), (c + t, c + t),
             (c + t, c + a), (c - t, c + a), (c - t, c + t), (c - a, c + t), (c - a, c - t), (c - t, c - t)]
    poly(d, k, shape, fill=BODY, outline=GREY)
    arms = {'up': (0, -1), 'down': (0, 1), 'left': (-1, 0), 'right': (1, 0)}
    if arm in arms:
        dx, dy = arms[arm]
        # the pressed arm in red, with a small arrow
        if dx == 0:
            y0, y1 = (c - a, c - t) if dy < 0 else (c + t, c + a)
            poly(d, k, [(c - t, y0), (c + t, y0), (c + t, y1), (c - t, y1)], fill=RED)
            tip = c - a + 2 if dy < 0 else c + a - 2
            poly(d, k, [(c, tip), (c + 2.4, tip - 3 * dy), (c - 2.4, tip - 3 * dy)], fill=WHITE)
        else:
            x0, x1 = (c - a, c - t) if dx < 0 else (c + t, c + a)
            poly(d, k, [(x0, c - t), (x1, c - t), (x1, c + t), (x0, c + t)], fill=RED)
            tip = c - a + 2 if dx < 0 else c + a - 2
            poly(d, k, [(tip, c), (tip - 3 * dx, c + 2.4), (tip - 3 * dx, c - 2.4)], fill=WHITE)
    return finish(img, G, G)


def stick(label):
    img, d, k = canvas(G, G)
    c = G / 2
    ellipse(d, k, 1, 1, G - 1, G - 1, fill=BODY, outline=GREY, width=1.4)
    ellipse(d, k, c - 6, c - 6, c + 6, c + 6, fill=GREY_DARK, outline=GREY, width=1)
    text_center(d, k, c, c + 0.4, label, 8.5, WHITE)
    return finish(img, G, G)


def touch_front(corner):
    img, d, k = canvas(G, G)
    rrect(d, k, 1, 4, G - 1, G - 4, 3, fill=BODY, outline=GREY, width=1.3)
    x0 = 2.5 if corner == 'TL' else G - 9.5
    rrect(d, k, x0, 5.5, x0 + 7, 11, 1.2, fill=RED)
    # a fingertip
    ellipse(d, k, x0 + 2, 6.8, x0 + 5, 9.8, fill=WHITE)
    return finish(img, G, G)


def touch_rear(q):
    img, d, k = canvas(G, G)
    rrect(d, k, 1, 4, G - 1, G - 4, 3, fill=BODY, outline=GREY, width=1.3)
    line(d, k, [(G / 2, 5), (G / 2, G - 5)], 0.8, GREY_DARK)
    line(d, k, [(2, G / 2), (G - 2, G / 2)], 0.8, GREY_DARK)
    x0 = 3 if q[1] == 'L' else G / 2 + 1
    y0 = 6 if q[0] == 'U' else G / 2 + 1
    rrect(d, k, x0, y0, x0 + G / 2 - 4, y0 + G / 2 - 7, 1, fill=RED)
    # two dots: the back's camera, so the side reads as the rear
    ellipse(d, k, G / 2 - 1.3, 4.6, G / 2 + 1.3, 7.2, fill=GREY)
    return finish(img, G, G)


# ---- markers and icons ---------------------------------------------------------------

def restart_marker():
    n = 14
    img, d, k = canvas(n, n)
    c = n / 2
    d.arc([2 * k, 2 * k, (n - 2) * k, (n - 2) * k], start=-60, end=250, fill=RED, width=int(2.1 * k))
    a = math.radians(-60)
    tx, ty = c + (c - 2) * math.cos(a), c + (c - 2) * math.sin(a)
    poly(d, k, [(tx + 2.6, ty - 2.6), (tx + 2.8, ty + 3.2), (tx - 3.0, ty + 1.2)], fill=RED)
    return finish(img, n, n)


def scroll_arrow(up):
    w, h = 16, 9
    img, d, k = canvas(w, h)
    pts = [(1, h - 1), (w / 2, 1), (w - 1, h - 1)] if up else [(1, 1), (w / 2, h - 1), (w - 1, 1)]
    poly(d, k, pts, fill=RED)
    return finish(img, w, h)


def skull(w=36, h=42, color=WHITE):
    """An original, angular skull: wide cranium, long teeth (the game's emblem is a
    skull; this one is drawn here)."""
    img, d, k = canvas(w, h)
    cx = w / 2
    ellipse(d, k, 2, 1, w - 2, h * 0.62, fill=color)
    poly(d, k, [(4.5, h * 0.42), (w - 4.5, h * 0.42), (w - 8, h * 0.72), (8, h * 0.72)], fill=color)
    # teeth: long slats
    n = 5
    tw = (w - 16) / n
    for i in range(n):
        x0 = 8 + i * tw + 0.5
        poly(d, k, [(x0, h * 0.70), (x0 + tw - 1.0, h * 0.70), (x0 + tw - 1.6, h - 1.5), (x0 + 0.6, h - 1.5)],
             fill=color)
    # eyes: slanted, menacing
    poly(d, k, [(5.5, h * 0.33), (cx - 2, h * 0.38), (cx - 3, h * 0.53), (8, h * 0.52)], fill=(0, 0, 0, 0))
    poly(d, k, [(w - 5.5, h * 0.33), (cx + 2, h * 0.38), (cx + 3, h * 0.53), (w - 8, h * 0.52)], fill=(0, 0, 0, 0))
    # nose
    poly(d, k, [(cx, h * 0.55), (cx + 2.2, h * 0.64), (cx - 2.2, h * 0.64)], fill=(0, 0, 0, 0))
    return finish(img, w, h)


def icon(kind):
    n = 22
    img, d, k = canvas(n, n)
    if kind == 'display':
        rrect(d, k, 2, 3, n - 2, n - 6, 1.5, outline=WHITE, width=1.8)
        line(d, k, [(n / 2, n - 6), (n / 2, n - 3)], 1.8, WHITE)
        line(d, k, [(n / 2 - 5, n - 2.5), (n / 2 + 5, n - 2.5)], 1.8, WHITE)
        poly(d, k, [(5, n - 9), (9, 7), (12, 11), (15, 8), (n - 5, n - 9)], fill=RED)
    elif kind == 'graphics':
        poly(d, k, [(n / 2, 2), (n - 3, n / 2), (n / 2, n - 2), (3, n / 2)], outline=WHITE)
        poly(d, k, [(n / 2, 6), (n - 7, n / 2), (n / 2, n - 6), (7, n / 2)], fill=RED)
    elif kind == 'sound':
        poly(d, k, [(3, 8), (7, 8), (12, 3.5), (12, n - 3.5), (7, n - 8), (3, n - 8)], fill=WHITE)
        d.arc([10 * k, 6 * k, 17 * k, 16 * k], start=-55, end=55, fill=RED, width=int(1.8 * k))
        d.arc([10 * k, 3 * k, 21 * k, 19 * k], start=-55, end=55, fill=RED, width=int(1.8 * k))
    elif kind == 'controller':
        rrect(d, k, 1.5, 6, n - 1.5, n - 6, 5, outline=WHITE, width=1.6)
        line(d, k, [(5, n / 2), (9, n / 2)], 1.6, WHITE)
        line(d, k, [(7, n / 2 - 2), (7, n / 2 + 2)], 1.6, WHITE)
        ellipse(d, k, 13, 8.5, 15.5, 11, fill=RED)
        ellipse(d, k, 16, 11, 18.5, 13.5, fill=RED)
    elif kind == 'buttons':
        ellipse(d, k, 2, 2, 11, 11, outline=WHITE, width=1.6)
        line(d, k, [(4.5, 4.5), (8.5, 8.5)], 1.5, WHITE)
        line(d, k, [(4.5, 8.5), (8.5, 4.5)], 1.5, WHITE)
        ellipse(d, k, 11, 11, n - 2, n - 2, fill=RED)
        ellipse(d, k, 13.6, 13.6, n - 4.6, n - 4.6, outline=BLACK, width=1.3)
    elif kind == 'general':
        c = n / 2
        for i in range(8):
            a = i * math.pi / 4
            line(d, k, [(c + 5 * math.cos(a), c + 5 * math.sin(a)), (c + 9 * math.cos(a), c + 9 * math.sin(a))],
                 3.0, WHITE)
        ellipse(d, k, c - 6.5, c - 6.5, c + 6.5, c + 6.5, fill=WHITE)
        ellipse(d, k, c - 3, c - 3, c + 3, c + 3, fill=RED)
    elif kind == 'restart':
        return restart_marker().resize((S(n), S(n)), Image.LANCZOS)
    return finish(img, n, n)


# ---- the Vita (front, back) for the controls diagram --------------------------------

# The front view, in game pixels: the console is 300 x 128, its controls' centres
# are listed (the runtime draws the labels and their leader lines from these).
VW, VH = 300, 128
FRONT_POINTS = {
    'L': (36, 6), 'R': (VW - 36, 6),
    'UP': (34, 40), 'DOWN': (34, 64), 'LEFT': (22, 52), 'RIGHT': (46, 52),
    'LSTICK': (40, 94),
    'TRIANGLE': (VW - 34, 36), 'CROSS': (VW - 34, 68), 'SQUARE': (VW - 50, 52), 'CIRCLE': (VW - 18, 52),
    'RSTICK': (VW - 40, 94),
    'SELECT': (VW - 52, 116), 'START': (VW - 32, 116),
    'FRONT_TL': (80, 22), 'FRONT_TR': (VW - 80, 22),
}
RW, RH = 120, 52
REAR_POINTS = {'REAR_UL': (36, 16), 'REAR_UR': (RW - 36, 16), 'REAR_LL': (36, 36), 'REAR_LR': (RW - 36, 36)}


def vita_front():
    img, d, k = canvas(VW, VH)
    # body: a long rounded slab, the grips a touch lighter, a thin red line round it
    rrect(d, k, 1, 4, VW - 1, VH - 1, 56, fill=BODY, outline=GREY_DARK, width=1.5)
    rrect(d, k, 3, 6, VW - 3, VH - 3, 54, outline=RED_DARK, width=1.0)
    # shoulders
    rrect(d, k, 16, 0, 64, 10, 4, fill=GREY_DARK)
    rrect(d, k, VW - 64, 0, VW - 16, 10, 4, fill=GREY_DARK)
    # screen
    sx0, sy0, sx1, sy1 = 66, 10, VW - 66, VH - 12
    rrect(d, k, sx0, sy0, sx1, sy1, 3, fill=(6, 6, 8, 255), outline=GREY_DARK, width=1)
    # the front panel's corner zones, dashed
    for zx in (sx0 + 2, sx1 - 2 - 28):
        rrect(d, k, zx, sy0 + 2, zx + 28, sy0 + 24, 2, outline=RED, width=0.9)
    # d-pad
    c = FRONT_POINTS
    for name in ('UP', 'DOWN', 'LEFT', 'RIGHT'):
        x, y = c[name]
        rrect(d, k, x - 6, y - 6, x + 6, y + 6, 2, fill=GREY_DARK, outline=GREY, width=0.8)
    # face buttons
    for name, col in (('TRIANGLE', C_TRIANGLE), ('CROSS', C_CROSS), ('SQUARE', C_SQUARE), ('CIRCLE', C_CIRCLE)):
        x, y = c[name]
        ellipse(d, k, x - 7, y - 7, x + 7, y + 7, fill=GREY_DARK, outline=GREY, width=0.8)
    # symbols on them
    x, y = c['CROSS']
    line(d, k, [(x - 3, y - 3), (x + 3, y + 3)], 1.4, C_CROSS)
    line(d, k, [(x - 3, y + 3), (x + 3, y - 3)], 1.4, C_CROSS)
    x, y = c['CIRCLE']
    ellipse(d, k, x - 3.4, y - 3.4, x + 3.4, y + 3.4, outline=C_CIRCLE, width=1.3)
    x, y = c['SQUARE']
    rrect(d, k, x - 3.2, y - 3.2, x + 3.2, y + 3.2, 0.3, outline=C_SQUARE, width=1.3)
    x, y = c['TRIANGLE']
    line(d, k, [(x, y - 3.8), (x + 3.6, y + 2.6), (x - 3.6, y + 2.6), (x, y - 3.8)], 1.3, C_TRIANGLE)
    # sticks
    for name in ('LSTICK', 'RSTICK'):
        x, y = c[name]
        ellipse(d, k, x - 9, y - 9, x + 9, y + 9, fill=(12, 12, 14, 255), outline=GREY, width=1)
        ellipse(d, k, x - 5, y - 5, x + 5, y + 5, fill=GREY_DARK)
    # select, start, the PS button's place
    for name in ('SELECT', 'START'):
        x, y = c[name]
        rrect(d, k, x - 7, y - 2.4, x + 7, y + 2.4, 2.4, fill=GREY_DARK, outline=GREY, width=0.6)
    ellipse(d, k, 30, 110, 38, 118, fill=GREY_DARK)
    out = finish(img, VW, VH)
    sk = skull(34, 40, (70, 16, 16, 255))
    out.alpha_composite(sk, (S(VW / 2 - 17), S(VH / 2 - 21)))
    return out


def vita_rear():
    img, d, k = canvas(RW, RH)
    rrect(d, k, 1, 1, RW - 1, RH - 1, 22, fill=BODY, outline=GREY_DARK, width=1.2)
    # the touch pad and its quarters
    px0, py0, px1, py1 = 14, 6, RW - 14, RH - 6
    rrect(d, k, px0, py0, px1, py1, 4, fill=(12, 12, 14, 255), outline=RED, width=0.9)
    line(d, k, [(RW / 2, py0 + 2), (RW / 2, py1 - 2)], 0.7, GREY_DARK)
    line(d, k, [(px0 + 2, RH / 2), (px1 - 2, RH / 2)], 0.7, GREY_DARK)
    return finish(img, RW, RH)


# ---- the font --------------------------------------------------------------------------

FONT_SIZES = {'small': 11, 'big': 15}   # game pixels (cap height ~ 0.7 of it)


# ASCII and the accented letters French, Spanish and Italian use (Latin-1).
FONT_CODES = list(range(32, 127)) + [ord(c) for c in '¡¿«»°ºªÀÁÂÃÄÇÈÉÊËÌÍÎÏÑÒÓÔÕÖÙÚÛÜàáâãäçèéêëìíîïñòóôõöùúûü']


def font_glyphs(size_px, weight):
    f = font(size_px * SCALE, weight)
    ascent, descent = f.getmetrics()
    glyphs = {}
    for code in FONT_CODES:
        ch = bytes([code]).decode('latin-1')
        adv = f.getlength(ch)
        box = f.getbbox(ch)
        if box[2] <= box[0] or box[3] <= box[1]:
            glyphs[code] = (None, 0, 0, adv)
            continue
        w, h = box[2] - box[0] + 2, box[3] - box[1] + 2
        img = Image.new('L', (w, h), 0)
        ImageDraw.Draw(img).text((1 - box[0], 1 - box[1]), ch, font=f, fill=255)
        rgba = Image.new('RGBA', (w, h), (255, 255, 255, 0))
        rgba.putalpha(img)
        glyphs[code] = (rgba, box[0] - 1, box[1] - 1, adv)
    return glyphs, ascent, descent


# ---- packing ----------------------------------------------------------------------------

class Packer:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.x = self.y = self.row = 0
        self.img = Image.new('RGBA', (w, h), (0, 0, 0, 0))

    def put(self, im):
        w, h = im.size
        if self.x + w + 1 > self.w:
            self.x, self.y, self.row = 0, self.y + self.row + 1, 0
        if self.y + h > self.h:
            sys.exit('menu art: atlas full')
        x, y = self.x, self.y
        self.img.alpha_composite(im, (x, y))
        self.x += w + 1
        self.row = max(self.row, h)
        return x, y, w, h


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    out_c = sys.argv[1]
    sprites = []   # (name, image)
    for s in ('cross', 'circle', 'square', 'triangle'):
        sprites.append(('BTN_' + s.upper(), round_button(s)))
    for name, right in (('L', 0), ('R', 1)):
        sprites.append(('BTN_' + name, shoulder(name, right)[0]))
    sprites.append(('BTN_START', pill('START')[0]))
    sprites.append(('BTN_SELECT', pill('SELECT')[0]))
    for arm in ('up', 'down', 'left', 'right'):
        sprites.append(('BTN_' + arm.upper(), dpad(arm)))
    sprites.append(('BTN_DPAD', dpad(None)))
    sprites.append(('BTN_LSTICK', stick('L')))
    sprites.append(('BTN_RSTICK', stick('R')))
    for q in ('UL', 'UR', 'LL', 'LR'):
        sprites.append(('BTN_REAR_' + q, touch_rear(q)))
    for c in ('TL', 'TR'):
        sprites.append(('BTN_FRONT_' + c, touch_front(c)))
    for name in ('LB', 'RB', 'L3', 'R3'):
        sprites.append(('BTN_' + name, pill(name, 30, 16, 10)[0]))
    sprites.append(('PLUS', None))
    sprites.append(('RESTART', restart_marker()))
    sprites.append(('ARROW_UP', scroll_arrow(True)))
    sprites.append(('ARROW_DOWN', scroll_arrow(False)))
    sprites.append(('SKULL', skull()))
    for kind in ('display', 'graphics', 'sound', 'controller', 'buttons', 'general', 'restart'):
        sprites.append(('ICON_' + kind.upper(), icon(kind)))
    sprites.append(('VITA_FRONT', vita_front()))
    sprites.append(('VITA_REAR', vita_rear()))
    sprites.append(('WHITE', Image.new('RGBA', (4, 4), (255, 255, 255, 255))))
    # a "+" between the parts of a combination
    img, d, k = canvas(8, 8)
    line(d, k, [(4, 1), (4, 7)], 1.6, WHITE)
    line(d, k, [(1, 4), (7, 4)], 1.6, WHITE)
    sprites = [(n, finish(img, 8, 8) if n == 'PLUS' else im) for n, im in sprites]

    pk = Packer(ATLAS_W, ATLAS_H)
    # big things first
    order = sorted(range(len(sprites)), key=lambda i: -sprites[i][1].size[1])
    rects = [None] * len(sprites)
    for i in order:
        rects[i] = pk.put(sprites[i][1])
    fonts = {}
    for fname, size in FONT_SIZES.items():
        glyphs, asc, desc = font_glyphs(size, 'Bold' if fname == 'big' else 'Regular')
        table = {}
        for code in sorted(glyphs):
            im, ox, oy, adv = glyphs[code]
            r = pk.put(im) if im is not None else (0, 0, 0, 0)
            table[code] = (r, ox, oy, adv)
        fonts[fname] = (table, asc, desc)
    used_h = pk.y + pk.row + 1
    h = 1
    while h < used_h:
        h *= 2
    atlas = pk.img.crop((0, 0, ATLAS_W, h))
    if len(sys.argv) > 2:
        prev = Image.new('RGBA', atlas.size, (40, 0, 0, 255))
        prev.alpha_composite(atlas)
        prev.save(sys.argv[2])
    raw = atlas.tobytes()
    z = zlib.compress(raw, 9)

    with open(out_c, 'w') as f:
        f.write('/* Generated by tools/make_menu_art.py: do not edit. */\n')
        f.write('#include "menu_art.h"\n\n')
        f.write('const int menu_art_w = %d, menu_art_h = %d, menu_art_scale = %d;\n' % (ATLAS_W, h, SCALE))
        f.write('const unsigned menu_art_z_size = %d;\n' % len(z))
        f.write('const unsigned char menu_art_z[] = {\n')
        for i in range(0, len(z), 24):
            f.write('    ' + ', '.join('%d' % b for b in z[i:i + 24]) + ',\n')
        f.write('};\n\n')
        f.write('const ArtSprite menu_art_sprites[ART_COUNT] = {\n')
        for (name, im), (x, y, w, hh) in zip(sprites, rects):
            f.write('    [ART_%s] = { %d, %d, %d, %d },\n' % (name, x, y, w, hh))
        f.write('};\n\n')
        for fname, (table, asc, desc) in fonts.items():
            f.write('const ArtFont menu_art_font_%s = { %d, %d, {\n' % (fname, asc, asc + desc))
            for code in range(256):
                if code in table:
                    (x, y, w, hh), ox, oy, adv = table[code]
                    f.write('    [%d] = { %d, %d, %d, %d, %d, %d, %d },\n' % (code, x, y, w, hh, ox, oy,
                                                                          int(round(adv))))
            f.write('} };\n\n')
        f.write('const ArtPoint menu_art_front_points[] = {\n')
        for name, (x, y) in FRONT_POINTS.items():
            f.write('    { "%s", %d, %d },\n' % (name, x, y))
        f.write('    { 0, 0, 0 }\n};\n')
        f.write('const ArtPoint menu_art_rear_points[] = {\n')
        for name, (x, y) in REAR_POINTS.items():
            f.write('    { "%s", %d, %d },\n' % (name, x, y))
        f.write('    { 0, 0, 0 }\n};\n')
        # The buttons again, on their own, for the game's texts (shim/src/text_glyphs.c):
        # TEXT_GLYPH_H pixels high, a small texture of the game's own.
        tw, tz, trects, th = text_glyph_atlas([im for n, im in sprites[:TEXT_GLYPHS]])
        f.write('\nconst int menu_text_glyph_w = %d, menu_text_glyph_h = %d;\n' % (tw, th))
        f.write('const unsigned menu_text_glyph_z_size = %d;\n' % len(tz))
        f.write('const unsigned char menu_text_glyph_z[] = {\n')
        for i in range(0, len(tz), 24):
            f.write('    ' + ', '.join('%d' % b for b in tz[i:i + 24]) + ',\n')
        f.write('};\n')
        f.write('const ArtSprite menu_text_glyph_rects[%d] = {\n' % TEXT_GLYPHS)
        for (x, y, w, hh) in trects:
            f.write('    { %d, %d, %d, %d },\n' % (x, y, w, hh))
        f.write('};\n')
    print('menu art: %dx%d atlas, %d KiB compressed, %d sprites' % (ATLAS_W, h, len(z) // 1024, len(sprites)))


TEXT_GLYPHS = 25        # ART_BTN_CROSS .. ART_BTN_R3
TEXT_GLYPH_H = 32
TEXT_GLYPH_W = 256


def text_glyph_atlas(images):
    """The button glyphs TEXT_GLYPH_H high in a TEXT_GLYPH_W wide atlas, a pixel apart."""
    cells = []
    for im in images:
        w = max(1, int(round(im.size[0] * TEXT_GLYPH_H / im.size[1])))
        # premultiplied while scaling, so the edges keep no dark fringe
        pm = im.convert('RGBa').resize((w, TEXT_GLYPH_H), Image.LANCZOS).convert('RGBA')
        cells.append(pm)
    x = y = 1
    rects = []
    for c in cells:
        if x + c.size[0] + 1 > TEXT_GLYPH_W:
            x, y = 1, y + TEXT_GLYPH_H + 2
        rects.append((x, y, c.size[0], TEXT_GLYPH_H))
        x += c.size[0] + 2
    h = 1
    while h < y + TEXT_GLYPH_H + 1:
        h *= 2
    atlas = Image.new('RGBA', (TEXT_GLYPH_W, h), (0, 0, 0, 0))
    for c, (rx, ry, rw, rh) in zip(cells, rects):
        atlas.paste(c, (rx, ry))
    # BGRA (the texture is D3DFMT_A8R8G8B8)
    r, g, b, a = atlas.split()
    raw = Image.merge('RGBA', (b, g, r, a)).tobytes()
    return TEXT_GLYPH_W, zlib.compress(raw, 9), rects, h


if __name__ == '__main__':
    main()
