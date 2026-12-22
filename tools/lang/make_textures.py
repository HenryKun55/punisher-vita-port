#!/usr/bin/env python3
"""The pt-BR overlays of the game's textures with story text drawn in them
(data/lang/textures/<hash>.png, shim/src/texture_files.c's texfile_lang).

Each overlay is our own drawing, at 4x the game texture's size: in pt-BR the
game's texture is scaled up to it and the overlay laid on top (its alpha), so the
parts we leave transparent (the mugshot's photos) stay the game's. Nothing of the
game's pixels is in them. <hash> is the texture's dump name (texture_dump).

    tools/lang/make_textures.py [out dir]            # data/lang/textures by default
    tools/lang/make_textures.py --preview <dump dir> <out dir>
        the game's dumped textures with the overlays on (a check, keep out of git)

Fonts (tools/lang/fonts, Apache 2.0): Permanent Marker (Font Diner) for the
marker notes, Special Elite (Astigmatic) for the typed forms; Oswald (SIL OFL,
platform/vita/fonts) for printed labels.
"""
import os
import random
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONTS = os.path.join(ROOT, 'tools', 'lang', 'fonts')
MARKER = os.path.join(FONTS, 'PermanentMarker-Regular.ttf')
TYPED = os.path.join(FONTS, 'SpecialElite-Regular.ttf')
PRINTED = os.path.join(ROOT, 'platform', 'vita', 'fonts', 'Oswald.ttf')
S = 4   # overlay scale over the game texture


def font(path, size):
    return ImageFont.truetype(path, size)


def text_fit(d, xy, text, path, size, width, fill, anchor='la', rot=0, img=None):
    """Text at xy, its size shrunk until it fits width; optionally tilted."""
    while size > 6:
        f = font(path, size)
        if d.textlength(text, font=f) <= width:
            break
        size -= 1
    if not rot:
        d.text(xy, text, font=f, fill=fill, anchor=anchor)
        return
    w = int(d.textlength(text, font=f)) + 20
    layer = Image.new('RGBA', (w, size * 2), (0, 0, 0, 0))
    ImageDraw.Draw(layer).text((10, size), text, font=f, fill=fill, anchor='lm')
    layer = layer.rotate(rot, resample=Image.BICUBIC, expand=True)
    img.alpha_composite(layer, (int(xy[0]), int(xy[1] - layer.height / 2)))


def gradient(w, h, top, bottom):
    g = Image.new('RGBA', (w, h))
    px = g.load()
    for y in range(h):
        t = y / max(h - 1, 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
        for x in range(w):
            px[x, y] = c
    return g


def sticky_notes():
    """The apartment wall's notes (256x256): four notes, marker on paper."""
    W = 256 * S
    img = Image.new('RGBA', (W, W), (208, 205, 208, 0))
    mask = Image.new('L', (W, W), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, W - 1, 245 * S), radius=14 * S, fill=255)
    notes = [  # box (game pixels), top and bottom color, text lines, ink, tilt
        ((0, 0, 128, 121), (172, 198, 164), (146, 190, 133), ['YAKUZA'], (25, 25, 25), 4),
        ((128, 0, 256, 121), (194, 160, 197), (184, 136, 192), ['FAMÍLIA', 'GNUCCI'], (25, 25, 25), -6),
        ((0, 121, 128, 246), (205, 203, 116), (206, 207, 150), ['MERCENÁRIOS?'], (25, 25, 25), 8),
        ((128, 121, 256, 246), (140, 172, 198), (160, 184, 206), ['PRÉDIO', 'STARK'], (60, 95, 170), -4),
    ]
    for (x0, y0, x1, y1), top, bottom, lines, ink, rot in notes:
        g = gradient((x1 - x0) * S, (y1 - y0) * S, top, bottom)
        img.paste(g, (x0 * S, y0 * S))
    img.putalpha(mask)
    d = ImageDraw.Draw(img)
    random.seed(18)
    for (x0, y0, x1, y1), top, bottom, lines, ink, rot in notes:
        cy = (y0 + 30) * S if len(lines) == 1 else (y0 + 22) * S
        if y0 > 0:
            cy = (y0 + 40) * S
        for k, line in enumerate(lines):
            text_fit(d, ((x0 + 10) * S, cy + k * 26 * S), line, MARKER, 24 * S, (x1 - x0 - 20) * S,
                     ink + (255,), rot=rot, img=img)
        if lines == ['YAKUZA']:   # underlined, as on the wall
            d.line(((x0 + 12) * S, cy + 20 * S, (x1 - 18) * S, cy + 16 * S), fill=ink + (255,), width=2 * S)
    return img


def police_folder():
    """The case folder (256x256): kraft board, the department's header, a typed label box."""
    W = 256 * S
    random.seed(7)
    img = Image.new('RGBA', (W, W), (165, 122, 70, 255))
    px = img.load()
    for y in range(W):
        for x in range(W):
            n = random.randint(-7, 7)
            r, g, b, a = px[x, y]
            px[x, y] = (r + n, g + n, b + n // 2, 255)
    img = img.filter(ImageFilter.GaussianBlur(1.2))
    d = ImageDraw.Draw(img)
    ink = (28, 24, 22, 255)
    # the seal: rings and a star, ours
    cx, cy, r = 62 * S, 44 * S, 12 * S
    d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=ink, width=S)
    d.ellipse((cx - r + 3 * S, cy - r + 3 * S, cx + r - 3 * S, cy + r - 3 * S), outline=ink, width=S)
    d.regular_polygon((cx, cy, 6 * S), 5, fill=ink)
    text_fit(d, (80 * S, 31 * S), 'POLÍCIA DE', PRINTED, 13 * S, 130 * S, ink)
    text_fit(d, (80 * S, 45 * S), 'NOVA YORK', PRINTED, 13 * S, 130 * S, ink)
    box = (51 * S, 62 * S, 204 * S, 170 * S)
    d.rectangle(box, outline=ink, width=S)
    rows = [('DEPARTAMENTO:', 'HOMICÍDIOS', 66), ('CASO:', 'O "JUSTICEIRO"', 95),
            ('POLICIAL RESPONSÁVEL:', 'DETETIVE MARTIN SOAP', 122)]
    for label, value, y in rows:
        text_fit(d, (56 * S, y * S), label, PRINTED, 8 * S, 140 * S, ink)
        text_fit(d, (128 * S, (y + 20) * S), value, TYPED, 10 * S, 138 * S, (40, 36, 34, 255), anchor='ms')
        d.line((58 * S, (y + 22) * S, 198 * S, (y + 22) * S), fill=ink, width=S)
    d.line((58 * S, 162 * S, 198 * S, 162 * S), fill=ink, width=S)
    # a signature in red ink over the last line
    sig = [(170, 178), (176, 150), (180, 130), (184, 160), (190, 140), (196, 158), (202, 150), (194, 168)]
    d.line([(x * S, y * S - 16 * S) for x, y in sig], fill=(170, 20, 30, 255), width=S + 1, joint='curve')
    return img


def mugshot_sheet():
    """The mugshot sheet (128x256): the photos and their bars stay the game's;
    the record below them (y 121 on) is ours."""
    img = Image.new('RGBA', (128 * S, 256 * S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rectangle((0, 121 * S, 128 * S, 256 * S), fill=(255, 251, 255, 255))
    ink = (40, 38, 40, 255)
    fields = [('NOME:', 'CASTLE, FRANK'), ('VULGO:', '"O JUSTICEIRO",'), ('', 'FRANK CASTIGLIONE'),
              ('NASC.:', '16/01/1970'), ('ALTURA:', '1,83 m'), ('PESO:', '91 kg'),
              ('CABELO:', 'PRETO'), ('OLHOS:', 'CASTANHOS')]
    y = 124
    for label, value in fields:
        text_fit(d, (4 * S, y * S), label, TYPED, 7 * S, 28 * S, ink)
        text_fit(d, (34 * S, y * S), value, TYPED, 7 * S, 90 * S, ink)
        y += 10
    text_fit(d, (4 * S, y * S), 'OUTROS:', TYPED, 7 * S, 28 * S, ink)
    para = ('Veterano de combate extremamente perigoso. Ex-capitão dos Fuzileiros '
            'Navais dos EUA, treinamento SEAL, UDT e LRRP. Domina a arte da guerra '
            'e o combate corpo a corpo.')
    f = font(TYPED, 5 * S)
    words, line, lines = para.split(), '', []
    for w in words:
        t = (line + ' ' + w).strip()
        if d.textlength(t, font=f) > 88 * S:
            lines.append(line)
            line = w
        else:
            line = t
    lines.append(line)
    for k, l in enumerate(lines):
        d.text((34 * S, (y + 1) * S + k * 6 * S), l, font=f, fill=ink)
    return img


# texture hash (texture_dump's name) -> what it is, the game texture's size, drawing
TEXTURES = {
    '9b453985660287f3': ('apartment wall notes', (256, 256), sticky_notes),
    'b4792bbba8444e25': ('police case folder', (256, 256), police_folder),
    '08c653f2dc5f6a4e': ('mugshot sheet', (128, 256), mugshot_sheet),
}


def main():
    args = sys.argv[1:]
    preview = args[:1] == ['--preview']
    if preview:
        dump, out = args[1], args[2]
    else:
        out = args[0] if args else os.path.join(ROOT, 'data', 'lang', 'textures')
    os.makedirs(out, exist_ok=True)
    for h, (what, (w, hh), draw) in TEXTURES.items():
        ov = draw()
        assert ov.size == (w * S, hh * S), (what, ov.size)
        if preview:
            base = Image.open(os.path.join(dump, h + '.png')).convert('RGBA').resize(ov.size, Image.BILINEAR)
            base.alpha_composite(ov)
            base.save(os.path.join(out, h + '_ptbr.png'))
        else:
            ov.save(os.path.join(out, h + '.png'), optimize=True)
        print(h, what, ov.size)


if __name__ == '__main__':
    main()
