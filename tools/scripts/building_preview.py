"""Offline preview of the building generator (docs/BATI.md): renders the .obj
files the bench test "building: dump the types" writes, with a small z-buffer
rasteriser, three views per building. Back faces are drawn red, so a hole or a
flipped face shows. Needs numpy and Pillow.

  set MEADOWS_BUILDING_DUMP=<dir>   (and MEADOWS_BUILDING_RUIN=0..1)
  meadows-tests -tc="building: dump the types" --no-skip
  python tools/scripts/building_preview.py <dir> <sheet prefix> [names...]

VIEWS="yaw:pitch,..." (degrees) and ZOOM override the camera; PICK="x,y"
prints the triangle under a pixel of the first view."""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

LAYER = {
    -1: (20, 22, 30), 0: (128, 124, 114), 1: (118, 108, 96), 2: (96, 112, 84),
    3: (158, 154, 146), 4: (214, 204, 180), 5: (190, 176, 150),
    6: (150, 74, 52), 7: (120, 90, 62), 8: (176, 92, 62), 9: (84, 92, 104),
    10: (176, 150, 92), 11: (74, 56, 40), 12: (128, 100, 70),
    13: (160, 132, 96), 14: (58, 42, 30), 15: (80, 110, 60),
}


def load(path):
    verts, layers, faces = [], [], []
    for line in open(path):
        if line.startswith('v '):
            a = line.split()
            verts.append((float(a[1]), float(a[2]), float(a[3])))
            layers.append(int(round(float(a[4]))))
        elif line.startswith('f '):
            a = line.split()
            faces.append((int(a[1]) - 1, int(a[2]) - 1, int(a[3]) - 1))
    # The ground: what is below it is buried. A grid, so the squares
    # that pass behind the eye can be dropped.
    n = len(verts)
    if os.environ.get('NOGROUND'):
        return np.array(verts), np.array(layers), np.array(faces), n, 0
    xs = [v[0] for v in verts]; zs = [v[2] for v in verts]
    m, g = 5.0, 14
    x0, x1, z0, z1 = min(xs) - m, max(xs) + m, min(zs) - m, max(zs) + m
    for j in range(g + 1):
        for i in range(g + 1):
            verts.append((x0 + (x1 - x0) * i / g, 0.0, z0 + (z1 - z0) * j / g))
            layers.append(15)
    for j in range(g):
        for i in range(g):
            a0 = n + j * (g + 1) + i
            faces += [(a0, a0 + g + 2, a0 + 1), (a0, a0 + g + 1, a0 + g + 2)]
    return np.array(verts), np.array(layers), np.array(faces), n, 2 * g * g


def render(verts, layers, faces, count, yaw, pitch, w, h, zoom=float(os.environ.get('ZOOM', '1.45'))):
    lo, hi = verts[:count].min(0), verts[:count].max(0)
    lo[1] = 0.0
    centre = (lo + hi) / 2
    radius = np.linalg.norm(hi - lo) / 2
    cy, sy, cp, sp = math.cos(yaw), math.sin(yaw), math.cos(pitch), math.sin(pitch)
    fwd = np.array([-sy * cp, -sp, cy * cp])      # camera looks along fwd
    right = np.cross(fwd, [0, 1, 0]); right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    dist = radius * 3.2 / zoom
    eye = centre - fwd * dist
    rel = verts - eye
    x, y, z = rel @ right, rel @ up, rel @ fwd
    f = 1.9 * h / 2
    sx = w / 2 + f * x / z
    sy_ = h / 2 - f * y / z
    img = np.zeros((h, w, 3), np.float32)
    img[:] = (196, 208, 220)
    zbuf = np.full((h, w), 1e9, np.float32)
    ids = np.full((h, w), -1, np.int32)
    light = np.array([0.45, 0.8, -0.4]); light /= np.linalg.norm(light)
    tri = verts[faces]
    normals = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
    lens = np.linalg.norm(normals, axis=1)
    for i, (a, b, c) in enumerate(faces):
        if lens[i] < 1e-9 or min(z[a], z[b], z[c]) < 0.5:
            continue
        n = normals[i] / lens[i]
        xs = np.array([sx[a], sx[b], sx[c]]); ys = np.array([sy_[a], sy_[b], sy_[c]])
        zs = np.array([z[a], z[b], z[c]])
        x0, x1 = max(int(xs.min()), 0), min(int(xs.max()) + 1, w - 1)
        y0, y1 = max(int(ys.min()), 0), min(int(ys.max()) + 1, h - 1)
        if x1 < x0 or y1 < y0:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        d = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
        if abs(d) < 1e-9:
            continue
        l0 = ((ys[1] - ys[2]) * (gx - xs[2]) + (xs[2] - xs[1]) * (gy - ys[2])) / d
        l1 = ((ys[2] - ys[0]) * (gx - xs[2]) + (xs[0] - xs[2]) * (gy - ys[2])) / d
        l2 = 1 - l0 - l1
        inside = (l0 >= 0) & (l1 >= 0) & (l2 >= 0)
        depth = l0 * zs[0] + l1 * zs[1] + l2 * zs[2]
        sub = zbuf[y0:y1 + 1, x0:x1 + 1]
        hit = inside & (depth < sub)
        if not hit.any():
            continue
        facing = -np.dot(n, tri[i, 0] - eye)
        if facing > 0:
            base = np.array(LAYER.get(int(layers[a]), (200, 0, 200)), np.float32)
            shade = 0.45 + 0.55 * max(np.dot(n, light), 0.0)
            colour = base * shade
        else:
            colour = np.array((230, 40, 40), np.float32)
        sub[hit] = depth[hit]
        ids[y0:y1 + 1, x0:x1 + 1][hit] = i
        img[y0:y1 + 1, x0:x1 + 1][hit] = colour
    if os.environ.get('PICK'):
        px, py = [int(t) for t in os.environ['PICK'].split(',')]
        i = ids[py, px]
        print('pick', i, [int(layers[k]) for k in faces[i]], np.round(verts[faces[i]], 2).tolist())
    return Image.fromarray(img.clip(0, 255).astype(np.uint8))


def main():
    src, out = sys.argv[1], sys.argv[2]
    names = sys.argv[3:] or sorted(f[:-4] for f in os.listdir(src) if f.endswith('.obj'))
    w, h = [int(t) for t in os.environ.get('SIZE', '560,400').split(',')]
    views = [(math.radians(35), math.radians(22)), (math.radians(215), math.radians(22)),
             (math.radians(100), math.radians(55))]
    if os.environ.get('VIEWS'):
        views = [(math.radians(float(a.split(':')[0])), math.radians(float(a.split(':')[1])))
                 for a in os.environ['VIEWS'].split(',')]
    per = 3
    for s in range(0, len(names), per):
        chunk = names[s:s + per]
        sheet = Image.new('RGB', (w * len(views), h * len(chunk)))
        dr = ImageDraw.Draw(sheet)
        for r, name in enumerate(chunk):
            v, l, f, n, ground = load(os.path.join(src, name + '.obj'))
            for c, (yaw, pitch) in enumerate(views):
                sheet.paste(render(v, l, f, n, yaw, pitch, w, h), (c * w, r * h))
            dr.text((6, r * h + 4), '%s  %d tris' % (name, len(f) - ground), fill=(0, 0, 0))
        sheet.save('%s_%d.png' % (out, s // per))
        print('%s_%d.png' % (out, s // per), chunk)


main()
