"""Picture helpers for the Vita art (tools/art/make_variants.py): upscaling with Real-ESRGAN,
vectorizing flat shapes with potrace, noise, blood splatter and compositing.

The user's source pictures are never in the repo (docs/VITA_ART.md); everything here works on
files given on the command line and writes into an output folder.
Needs Pillow and numpy; potrace (brew install potrace) and, for the upscale, the
realesrgan-ncnn-vulkan binary (github.com/xinntao/Real-ESRGAN, release v0.2.5.0).
"""
import os
import shutil
import subprocess
import tempfile

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
FONT = os.path.join(ROOT, 'platform', 'vita', 'fonts', 'Oswald.ttf')


# ---- tools ----------------------------------------------------------------------------------

def realesrgan_binary():
    """The realesrgan-ncnn-vulkan binary: $REALESRGAN, the PATH, or ~/tools/realesrgan."""
    for c in (os.environ.get('REALESRGAN'), shutil.which('realesrgan-ncnn-vulkan'),
              os.path.expanduser('~/tools/realesrgan/realesrgan-ncnn-vulkan')):
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    return None


def upscale_x4(src, dst, model='realesrgan-x4plus'):
    """src upscaled 4x by Real-ESRGAN into dst (PNG; alpha kept). Falls back to Lanczos (said so)."""
    exe = realesrgan_binary()
    if exe:
        models = os.path.join(os.path.dirname(exe), 'models')
        cmd = ['nice', '-n', '15', exe, '-i', src, '-o', dst, '-n', model, '-s', '4']
        if os.path.isdir(models):
            cmd += ['-m', models]
        r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        if r.returncode == 0 and os.path.exists(dst):
            return 'realesrgan'
        print('realesrgan failed (%d): %s' % (r.returncode, r.stderr.decode(errors='replace')[-300:]))
    print('WARNING: no Real-ESRGAN, %s upscaled with Lanczos' % src)
    im = Image.open(src)
    im.resize((im.width * 4, im.height * 4), Image.LANCZOS).save(dst)
    return 'lanczos'


def trace(mask, width, height=None, supersample=2, alphamax=1.0, turdsize=2):
    """A shape mask ('L', 255 = inside) traced by potrace and rendered at width x height ('L').

    Rendered by potrace's own anti-aliased graymap backend at `supersample` times the size, then
    reduced: the edges come out as clean curves at any size, sharper than any upscale of the bitmap.
    """
    if not shutil.which('potrace'):
        raise SystemExit('potrace not found (brew install potrace)')
    height = height or round(mask.height * width / mask.width)
    with tempfile.TemporaryDirectory() as tmp:
        pbm, pgm = os.path.join(tmp, 'm.pbm'), os.path.join(tmp, 'm.pgm')
        # potrace traces the black pixels.
        mask.point(lambda v: 0 if v >= 128 else 255).convert('1').save(pbm)
        scale = width * supersample / mask.width
        subprocess.run(['potrace', pbm, '-g', '-x', '%.6f' % scale, '-a', str(alphamax), '-t', str(turdsize),
                        '-o', pgm], check=True)
        out = Image.open(pgm).convert('L')
        out = out.point(lambda v: 255 - v)
        return out.resize((width, height), Image.LANCZOS if supersample == 1 else Image.BOX)


def svg(mask, path, alphamax=1.0, turdsize=2):
    """The traced shape as an SVG file (for editing elsewhere)."""
    with tempfile.TemporaryDirectory() as tmp:
        pbm = os.path.join(tmp, 'm.pbm')
        mask.point(lambda v: 0 if v >= 128 else 255).convert('1').save(pbm)
        subprocess.run(['potrace', pbm, '-s', '-a', str(alphamax), '-t', str(turdsize), '-o', path], check=True)


# ---- masks and textures ----------------------------------------------------------------------

def noise(size, seed, octaves=6, base=4, persistence=0.55):
    """Fractal value noise in 0..1 (float32 array h x w)."""
    w, h = size
    rng = np.random.default_rng(seed)
    acc = np.zeros((h, w), np.float32)
    amp, total = 1.0, 0.0
    cells = base
    for _ in range(octaves):
        grid = rng.random((cells, max(1, round(cells * w / h)))).astype(np.float32)
        layer = Image.fromarray((grid * 255).astype(np.uint8)).resize((w, h), Image.BICUBIC)
        acc += amp * np.asarray(layer, np.float32) / 255
        total += amp
        amp *= persistence
        cells *= 2
    acc /= total
    acc -= acc.min()
    return acc / max(1e-6, acc.max())


def grain(size, seed, amount=1.0):
    """Fine speckle (0..1), for a print-like grain over flat colour."""
    rng = np.random.default_rng(seed)
    w, h = size
    return np.clip(rng.normal(0.5, 0.25 * amount, (h, w)), 0, 1).astype(np.float32)


def splatter(size, seed, center=None, radius=None, drops=260):
    """A blood splatter mask ('L'): a central blot, spikes and drops thrown outwards."""
    w, h = size
    cx, cy = center or (w / 2, h / 2)
    radius = radius or min(w, h) * 0.3
    rng = np.random.default_rng(seed)
    ss = 3
    im = Image.new('L', (w * ss, h * ss), 0)
    d = ImageDraw.Draw(im)

    def blob(x, y, r):
        d.ellipse(((x - r) * ss, (y - r) * ss, (x + r) * ss, (y + r) * ss), fill=255)

    for _ in range(60):   # the blot: overlapping discs
        a, dist = rng.random() * 2 * np.pi, abs(rng.normal(0, radius * 0.35))
        blob(cx + np.cos(a) * dist, cy + np.sin(a) * dist * 0.8, radius * rng.uniform(0.25, 0.55))
    for _ in range(26):   # spikes: chains of shrinking discs
        a = rng.random() * 2 * np.pi
        length = radius * rng.uniform(0.9, 2.2)
        r0 = radius * rng.uniform(0.06, 0.14)
        for t in np.linspace(0.4, 1, 24):
            blob(cx + np.cos(a) * length * t, cy + np.sin(a) * length * t * 0.8, r0 * (1.1 - t) + 0.6)
        blob(cx + np.cos(a) * length * 1.04, cy + np.sin(a) * length * 1.04 * 0.8, r0 * 0.55)
    for _ in range(drops):  # drops
        a, dist = rng.random() * 2 * np.pi, radius * (0.8 + abs(rng.normal(0, 0.9)))
        blob(cx + np.cos(a) * dist, cy + np.sin(a) * dist * 0.8, max(0.7, rng.exponential(radius * 0.025)))
    im = im.filter(ImageFilter.GaussianBlur(ss * 1.2)).point(lambda v: 255 if v > 110 else 0)
    return im.resize((w, h), Image.BOX)


def erode_grunge(mask, seed, strength=0.35, scale=1.0):
    """mask with worn holes: noise above a threshold eats into it (grunge / stencil wear)."""
    n = noise(mask.size, seed, octaves=7, base=max(2, int(6 * scale)))
    g = grain(mask.size, seed + 1, 0.8)
    wear = np.clip((n * 0.75 + g * 0.25 - (1 - strength)) * 6, 0, 1)
    a = np.asarray(mask, np.float32) / 255 * (1 - wear)
    return Image.fromarray((a * 255).astype(np.uint8))


# ---- compositing ----------------------------------------------------------------------------

def solid(mask, color):
    """An RGBA layer of one colour with mask as its alpha."""
    layer = Image.new('RGBA', mask.size, tuple(color) + (255,))
    layer.putalpha(mask)
    return layer


def textured(mask, rgb_array):
    """An RGBA layer: colours from an h x w x 3 float array (0..255), alpha from mask."""
    layer = Image.fromarray(np.clip(rgb_array, 0, 255).astype(np.uint8), 'RGB').convert('RGBA')
    layer.putalpha(mask)
    return layer


def over(base, layer, pos=(0, 0), opacity=1.0):
    """layer (RGBA) composited over base (RGB or RGBA) at pos; returns RGBA."""
    base = base.convert('RGBA')
    if opacity < 1:
        layer = layer.copy()
        layer.putalpha(layer.getchannel('A').point(lambda v: round(v * opacity)))
    tmp = Image.new('RGBA', base.size, (0, 0, 0, 0))
    tmp.paste(layer, (round(pos[0]), round(pos[1])))
    return Image.alpha_composite(base, tmp)


def centered(size, layer, cx=None, cy=None):
    """Top-left position that puts layer's center at (cx, cy) (default: the middle of size)."""
    w, h = size
    cx = w / 2 if cx is None else cx
    cy = h / 2 if cy is None else cy
    return (cx - layer.width / 2, cy - layer.height / 2)


def cover(img, size, focus=(0.5, 0.5)):
    """img scaled to cover size, cropped around focus (fractions of the scaled picture)."""
    w, h = size
    s = max(w / img.width, h / img.height)
    sc = img.resize((round(img.width * s), round(img.height * s)), Image.LANCZOS)
    x = min(max(0, round(sc.width * focus[0] - w / 2)), sc.width - w)
    y = min(max(0, round(sc.height * focus[1] - h / 2)), sc.height - h)
    return sc.crop((x, y, x + w, y + h))


def crop_scaled(img, box, size):
    """The box (l, t, r, b) of img resized to size."""
    return img.crop(tuple(round(v) for v in box)).resize(size, Image.LANCZOS)


def vignette(size, strength=0.6, power=2.2):
    """A darkening factor (h x w float, 1 in the middle) for the corners."""
    w, h = size
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    r = np.sqrt(((x - w / 2) / (w / 2)) ** 2 + ((y - h / 2) / (h / 2)) ** 2) / np.sqrt(2)
    return 1 - strength * np.clip(r, 0, 1) ** power


def multiply(img, factor):
    """img (RGB) times a per-pixel factor (h x w float)."""
    a = np.asarray(img.convert('RGB'), np.float32) * factor[..., None]
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8), 'RGB')


def save_png8(img, path):
    """An 8-bit palette PNG, as the LiveArea wants (256 colours, dithered)."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    img.convert('RGB').quantize(colors=256, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG).save(path, optimize=True)


def save_png(img, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    img.save(path, optimize=True)
