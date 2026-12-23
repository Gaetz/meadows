#!/usr/bin/env python3
"""Generates the characters' eye texture: the white, the iris and the pupil
of an eye seen from the front, 256 x 256 RGBA.

The colour is the eye in greys — the iris is tinted by the appearance — and
the ALPHA is the tint mask: 1 on the iris, 0 on the white and the pupil, so
one tint colours the iris alone (docs/PERSONNAGES.md, brick 10). The eyes'
UVs are projected at bake to match: the centre of the texture is where the
eye looks, the iris a quarter of the width in radius.

    python tools/scripts/gen_eye_texture.py
"""

import math
import os
import struct
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, 'game', 'data', 'base', 'textures', 'characters',
                   'eye.png')
SIZE = 256
IRIS = 0.25    # radius, in texture widths
PUPIL = 0.095


def smooth(edge0, edge1, x):
    t = min(max((x - edge0) / (edge1 - edge0), 0.0), 1.0)
    return t * t * (3.0 - 2.0 * t)


def texel(x, y):
    dx = (x + 0.5) / SIZE - 0.5
    dy = (y + 0.5) / SIZE - 0.5
    r = math.hypot(dx, dy)
    angle = math.atan2(dy, dx)
    # Iris: brighter toward the pupil's rim, a dark ring at its edge, fine
    # radial fibres. Deterministic: no random source.
    fibres = 0.5 + 0.5 * math.sin(angle * 37.0) * math.sin(angle * 11.0 + 1.3)
    t = r / IRIS
    iris = 0.62 + 0.25 * (1.0 - t) + 0.10 * fibres * t - 0.35 * smooth(0.82, 1.0, t)
    white = 0.93 - 0.10 * smooth(0.30, 0.50, r)  # shaded toward the lids
    in_iris = 1.0 - smooth(IRIS - 0.006, IRIS + 0.006, r)
    in_pupil = 1.0 - smooth(PUPIL - 0.006, PUPIL + 0.006, r)
    grey = white * (1.0 - in_iris) + iris * in_iris
    grey *= 1.0 - 0.97 * in_pupil
    # A catch light, up and to one side: what makes an eye look wet.
    glint = 1.0 - smooth(0.018, 0.034, math.hypot(dx + 0.055, dy + 0.065))
    grey = grey + (1.0 - grey) * glint * 0.9
    mask = in_iris * (1.0 - in_pupil) * (1.0 - glint)
    value = int(round(min(max(grey, 0.0), 1.0) * 255))
    return bytes((value, value, value, int(round(mask * 255))))


def chunk(kind, data):
    body = kind + data
    return struct.pack('>I', len(data)) + body + struct.pack(
        '>I', zlib.crc32(body) & 0xFFFFFFFF)


def main():
    rows = b''.join(b'\x00' + b''.join(texel(x, y) for x in range(SIZE))
                    for y in range(SIZE))
    png = (b'\x89PNG\r\n\x1a\n' +
           chunk(b'IHDR', struct.pack('>IIBBBBB', SIZE, SIZE, 8, 6, 0, 0, 0)) +
           chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b''))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'wb') as out:
        out.write(png)
    print('eye texture: %s (%d bytes)' % (OUT, len(png)))


if __name__ == '__main__':
    main()
