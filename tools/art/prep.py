#!/usr/bin/env python3
"""Prepare a small picture for the Vita art (docs/VITA_ART.md): upscale it, or vectorize a flat shape.

  tools/art/prep.py upscale   <in.png> <out.png>
      4x with Real-ESRGAN (realesrgan-x4plus; alpha kept). For pictures with texture or shading
      (the textured title, a photo). Without the binary: Lanczos, with a warning.

  tools/art/prep.py vectorize <in.png> <out.svg> [--from alpha|light|dark] [--png out.png --width N]
      Traces the shape with potrace into an SVG; with --png also renders it, anti-aliased, at N pixels
      wide (white on transparent). For flat one-colour shapes (a skull, plain letters): sharp at any size.
      --from: what the shape is: the opaque pixels (alpha, default), the light ones or the dark ones.

Needs Pillow and numpy; potrace (brew install potrace); realesrgan-ncnn-vulkan (github.com/xinntao/
Real-ESRGAN, release v0.2.5.0: in the PATH, in ~/tools/realesrgan, or $REALESRGAN).
"""
import argparse
import os
import sys

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import artlib as A  # noqa: E402


def shape_mask(path, source):
    im = Image.open(path).convert('RGBA')
    if source == 'alpha':
        m = im.getchannel('A')
    else:
        flat = Image.new('RGBA', im.size, (0, 0, 0, 255) if source == 'light' else (255, 255, 255, 255))
        luma = Image.alpha_composite(flat, im).convert('L')
        m = luma if source == 'light' else luma.point(lambda v: 255 - v)
    return m.point(lambda v: 255 if v >= 128 else 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    up = sub.add_parser('upscale')
    up.add_argument('src')
    up.add_argument('dst')
    vec = sub.add_parser('vectorize')
    vec.add_argument('src')
    vec.add_argument('svg')
    vec.add_argument('--from', dest='source', choices=('alpha', 'light', 'dark'), default='alpha')
    vec.add_argument('--png')
    vec.add_argument('--width', type=int, default=1024)
    a = ap.parse_args()
    if a.cmd == 'upscale':
        print('upscaled with %s: %s' % (A.upscale_x4(a.src, a.dst), a.dst))
        return
    m = shape_mask(a.src, a.source)
    box = m.getbbox()
    if not box:
        sys.exit('no shape found in %s (try --from light or dark)' % a.src)
    m = m.crop(box)
    A.svg(m, a.svg)
    print('traced: %s' % a.svg)
    if a.png:
        A.solid(A.trace(m, a.width), (255, 255, 255)).save(a.png)
        print('rendered: %s (%d px wide)' % (a.png, a.width))


if __name__ == '__main__':
    main()
