#!/usr/bin/env python3
"""Writes the base game's own first-person sword clips (docs/PERSONNAGES.md).

    python tools/scripts/gen_first_person_anims.py [--report]

Out: game/data/base/models/fp_sword.glb — a skeleton and its animations, read
like any other pack's. The rig, the closed fingers and the standing legs come
from UAL1_Standard.glb (Quaternius, CC0); every arm and hand motion is keyed
below. Same input, same bytes.

A key says what a swordsman would: where the fist is, which way the palm
faces, how far the blade opens from the forearm, where the elbow leans. The
blade follows from the arm, so no key can ask a wrist for the impossible.

Space: metres from the eye, x to the LEFT, y up, z ahead. The rig carries its
eye as a joint, fp_eye: the engine then shows these clips as they are.
"""

import json
import math
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
MODELS = os.path.join(ROOT, "game", "data", "base", "models")
SOURCE = os.path.join(MODELS, "UAL1_Standard.glb")
TARGET = os.path.join(MODELS, "fp_sword.glb")

RATE = 60.0
EYE = (0.0, 1.649, 0.105)  # in the rig's model space, at rest
SHOULDER_FORWARD = 0.12    # the set's shoulderOffset (adventure.toml)
# The closed fist's centre from the wrist, in the hand joint's axes: -x the
# palm's side, y the fingers, z the thumb.
FIST = (-0.031, 0.107, -0.008)
# How far a held blade leans from the thumb's axis toward the knuckles,
# degrees: the set's gripTurn undoes the same.
GRIP_LEAN = 30.0
BLADE = 1.10


# --- Keys ------------------------------------------------------------------------
# t, fist, palm (the way it faces), open (degrees between forearm and blade:
# 30 = snapped straight, 85 = cocked), elbow (the way it leans), left fist,
# eye (how the head goes with it, degrees: bowed, turned left, leant right).
#
# A cut is keyed pose to pose: guard, a dip the other way, cocked (and still
# drifting: nothing alive holds still), the blade left behind while the hand
# goes, the snap through the middle of the view, the follow-through, the
# overshoot, and the way home round an arc.

LEFT_REST = (0.30, -0.50, 0.16)
GUARD = dict(fist=(-0.225, -0.285, 0.43), palm=(1.0, 0.06, 0.0), open=30,
             elbow=(-0.8, -0.60, -0.2), left=LEFT_REST, eye=(0.0, 0.0, 0.0))

# How long after the fist each part follows, seconds: a blow starts at the
# elbow and runs out along the arm, the blade last; the other arm answers.
# Faded out toward both ends of a clip, which meet the guard exactly.
DRAG = dict(elbow=-0.012, fist=0.0, palm=0.008, open=0.014, left=0.03,
            eye=0.02)


def key(t, **changes):
    return {**GUARD, "t": t, **changes}


CLIPS = {
    # Breathing: the hand rises with the chest, the point answers late.
    "FP_Sword_Guard": dict(loop=True, keys=[
        key(0.0),
        key(0.8, fist=(-0.223, -0.278, 0.428), open=32.0),
        key(1.7, fist=(-0.227, -0.272, 0.426), open=33.0),
        key(2.6, fist=(-0.229, -0.281, 0.429), open=31.6),
        key(3.4),
    ]),
    # From high on the right down across the body and on round it: the blade
    # is heavier than the arm that threw it, hangs where it ends, and is
    # brought home. The free hand goes out to measure the distance, then is
    # thrown back.
    "FP_Sword_CutLeft": dict(strike=(0.25, 0.45), keys=[
        key(0.0),
        key(0.05, fist=(-0.205, -0.305, 0.425), open=27,
            left=(0.31, -0.42, 0.24)),
        key(0.17, fist=(-0.35, -0.01, 0.37), palm=(0.95, 0.40, -0.1), open=70,
            elbow=(-1.0, -0.55, -0.1), left=(0.29, -0.24, 0.42),
            eye=(-0.6, -0.9, 0.8)),
        key(0.26, fist=(-0.375, 0.025, 0.345), palm=(0.75, 0.68, -0.1),
            open=80, elbow=(-1.0, -0.42, 0.0), left=(0.28, -0.21, 0.45),
            eye=(-0.8, -1.2, 1.0)),
        key(0.32, fist=(-0.27, -0.05, 0.45), palm=(0.38, 0.95, 0.0), open=70,
            elbow=(-1.0, -0.15, 0.0), left=(0.31, -0.28, 0.36),
            eye=(-0.5, -0.8, 0.7)),
        key(0.375, fist=(-0.07, -0.15, 0.51), palm=(-0.10, 1.0, 0.1), open=38,
            elbow=(-1.0, -0.05, 0.0), left=(0.36, -0.42, 0.18),
            eye=(0.6, 0.6, -0.6)),
        key(0.42, fist=(0.10, -0.195, 0.44), palm=(-0.32, 0.96, 0.2), open=17,
            elbow=(-1.0, -0.10, 0.2), left=(0.39, -0.50, 0.06),
            eye=(1.1, 1.6, -1.3)),
        key(0.48, fist=(0.19, -0.195, 0.325), palm=(-0.35, 0.95, 0.2), open=9,
            elbow=(-0.66, -0.20, 0.72), left=(0.40, -0.53, 0.02),
            eye=(1.3, 2.1, -1.7)),
        key(0.60, fist=(0.205, -0.165, 0.255), palm=(-0.25, 0.95, 0.3),
            open=6, elbow=(-0.60, -0.12, 0.78), left=(0.40, -0.54, 0.01),
            eye=(1.2, 2.3, -1.8)),
        key(0.80, fist=(0.10, -0.285, 0.375), palm=(0.45, 0.75, 0.1), open=30,
            elbow=(-0.8, -0.45, 0.2), left=(0.35, -0.52, 0.09),
            eye=(0.5, 0.9, -0.7)),
        key(0.96, fist=(-0.242, -0.278, 0.42), palm=(1.0, -0.02, 0.0), open=34,
            elbow=(-0.8, -0.60, -0.2), left=(0.295, -0.49, 0.17),
            eye=(-0.1, -0.25, 0.2)),
        key(1.09),
    ]),
    # Back the other way: the hand rolls over, the blade trails behind the
    # left shoulder, whips level to the right and pulls the arm out after it.
    "FP_Sword_CutRight": dict(strike=(0.25, 0.45), keys=[
        key(0.0),
        key(0.05, fist=(-0.245, -0.275, 0.425), open=33),
        key(0.16, fist=(0.13, -0.10, 0.42), palm=(0.20, -1.0, -0.1), open=68,
            elbow=(-1.0, -0.25, 0.1), left=(0.34, -0.50, 0.06),
            eye=(-0.3, 1.0, -0.8)),
        key(0.26, fist=(0.185, -0.065, 0.385), palm=(0.05, -1.0, 0.0), open=82,
            elbow=(-1.0, -0.18, 0.2), left=(0.36, -0.52, 0.02),
            eye=(-0.4, 1.3, -1.0)),
        key(0.315, fist=(0.09, -0.11, 0.48), palm=(-0.15, -1.0, 0.0), open=74,
            elbow=(-1.0, -0.20, 0.0), left=(0.35, -0.48, 0.10),
            eye=(-0.2, 0.9, -0.7)),
        key(0.365, fist=(-0.12, -0.21, 0.52), palm=(-0.60, -1.0, 0.0), open=42,
            elbow=(-0.8, -0.28, -0.2), left=(0.31, -0.38, 0.27),
            eye=(0.4, -0.5, 0.5)),
        key(0.41, fist=(-0.31, -0.28, 0.46), palm=(-1.05, -1.0, 0.0), open=17,
            elbow=(-0.1, -0.38, -0.7), left=(0.28, -0.30, 0.38),
            eye=(0.8, -1.6, 1.2)),
        key(0.47, fist=(-0.40, -0.235, 0.375), palm=(-0.90, -1.0, 0.0), open=6,
            elbow=(0.80, -0.25, 0.40), left=(0.27, -0.28, 0.41),
            eye=(0.9, -2.1, 1.6)),
        key(0.60, fist=(-0.415, -0.195, 0.32), palm=(-0.60, -1.0, 0.0), open=4,
            elbow=(0.84, -0.15, 0.54), left=(0.27, -0.29, 0.40),
            eye=(0.8, -2.3, 1.7)),
        key(0.84, fist=(-0.365, -0.24, 0.39), palm=(0.55, -0.75, 0.0), open=28,
            elbow=(-0.3, -0.6, -0.2), left=(0.29, -0.40, 0.28),
            eye=(0.3, -0.9, 0.6)),
        key(0.96, fist=(-0.218, -0.292, 0.43), palm=(1.0, 0.12, 0.0), open=28,
            elbow=(-0.8, -0.60, -0.2), left=(0.30, -0.51, 0.15),
            eye=(-0.1, 0.25, -0.2)),
        key(1.09),
    ]),
    # The charged blow: from over the right shoulder down across the view to
    # beside the left foot, the whole arm thrown after it. The last of the
    # wind-up is what the charge draws out (PlayerBody), the blade sinking
    # behind the shoulder. It ends by the ground, stays there a moment under
    # its own weight, and is lifted home without haste: a way home as quick
    # as the blow reads as a second one.
    "FP_Sword_Heavy": dict(strike=(0.55, 0.75), keys=[
        key(0.0),
        key(0.09, fist=(-0.215, -0.31, 0.42), open=27,
            left=(0.31, -0.42, 0.24)),
        key(0.26, fist=(-0.31, 0.05, 0.37), palm=(0.95, 0.30, 0.0), open=66,
            elbow=(-1.0, -0.5, -0.1), left=(0.29, -0.26, 0.41),
            eye=(-1.0, -0.8, 0.7)),
        key(0.55, fist=(-0.25, 0.14, 0.31), palm=(0.85, 0.50, -0.1), open=84,
            elbow=(-1.0, -0.35, 0.1), left=(0.27, -0.20, 0.45),
            eye=(-2.2, -1.4, 1.2)),
        key(0.58, fist=(-0.22, 0.09, 0.42), palm=(0.80, 0.60, 0.0), open=74,
            elbow=(-1.0, -0.30, 0.0), left=(0.30, -0.27, 0.37),
            eye=(-1.2, -0.9, 0.8)),
        key(0.61, fist=(-0.12, -0.08, 0.51), palm=(0.75, 0.70, 0.0), open=42,
            elbow=(-1.0, 0.10, 0.0), left=(0.35, -0.41, 0.20),
            eye=(1.2, 0.4, -0.4)),
        key(0.64, fist=(-0.01, -0.27, 0.48), palm=(0.75, 0.70, 0.1), open=12,
            elbow=(-0.90, 0.50, 0.0), left=(0.38, -0.49, 0.08),
            eye=(3.6, 1.4, -1.2)),
        key(0.67, fist=(0.07, -0.43, 0.38), palm=(0.72, 0.65, 0.2), open=1,
            elbow=(-0.70, 0.80, 0.0), left=(0.40, -0.53, 0.02),
            eye=(5.4, 2.2, -1.7)),
        key(0.72, fist=(0.10, -0.53, 0.29), palm=(0.70, 0.60, 0.3), open=-3,
            elbow=(-0.60, 0.90, 0.0), left=(0.40, -0.54, 0.01),
            eye=(6.2, 2.5, -1.9)),
        key(0.81, fist=(0.105, -0.535, 0.29), palm=(0.70, 0.60, 0.3), open=-4,
            elbow=(-0.60, 0.90, 0.0), left=(0.40, -0.54, 0.01),
            eye=(5.6, 2.3, -1.7)),
        key(0.99, fist=(-0.03, -0.44, 0.38), palm=(0.85, 0.40, 0.1), open=12,
            elbow=(-0.8, 0.10, 0.0), left=(0.35, -0.52, 0.09),
            eye=(2.4, 0.9, -0.7)),
        key(1.21, fist=(-0.232, -0.28, 0.427), open=32,
            left=(0.295, -0.49, 0.17), eye=(-0.2, -0.1, 0.1)),
        key(1.33),
    ]),
}


def chained(name, after, *way):
    """The same blow, wound up from where the one before left the arm: the
    blade is carried up and over the hand, the two cuts drawing an eight."""
    blow = CLIPS[name]
    left_at = next(k for k in CLIPS[after]["keys"] if k["t"] == 0.60)
    return dict(blow, keys=[{**left_at, "t": 0.0}, *way,
                            *(k for k in blow["keys"] if k["t"] > 0.2)])


CLIPS["FP_Sword_CutRight_Chain"] = chained(
    "FP_Sword_CutRight", "FP_Sword_CutLeft",
    key(0.07, fist=(0.185, -0.20, 0.40), palm=(0.25, 0.75, -0.45), open=28,
        elbow=(-1.0, -0.15, 0.1), left=(0.39, -0.53, 0.02),
        eye=(0.8, 2.1, -1.6)),
    key(0.15, fist=(0.20, -0.11, 0.41), palm=(0.60, -0.10, -0.60), open=58,
        elbow=(-1.0, -0.20, 0.1), left=(0.37, -0.52, 0.02),
        eye=(0.0, 1.7, -1.3)))
CLIPS["FP_Sword_CutLeft_Chain"] = chained(
    "FP_Sword_CutLeft", "FP_Sword_CutRight",
    key(0.07, fist=(-0.43, -0.25, 0.355), palm=(-0.05, -1.0, 0.0), open=24,
        elbow=(-0.2, -0.55, -0.7), left=(0.27, -0.28, 0.41),
        eye=(0.4, -2.1, 1.6)),
    key(0.15, fist=(-0.42, -0.12, 0.35), palm=(0.95, -0.35, 0.2), open=52,
        elbow=(-0.7, -0.60, -0.4), left=(0.27, -0.23, 0.44),
        eye=(-0.3, -1.7, 1.3)))


# --- Small vector kit ---------------------------------------------------------------

def add(a, b): return tuple(x + y for x, y in zip(a, b))
def sub(a, b): return tuple(x - y for x, y in zip(a, b))
def mul(a, k): return tuple(x * k for x in a)
def dot(a, b): return sum(x * y for x, y in zip(a, b))
def length(a): return math.sqrt(dot(a, a))
def unit(a): return mul(a, 1.0 / length(a))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def square_to(a, along): return unit(sub(a, mul(along, dot(a, along))))


# Quaternions as glTF writes them: x, y, z, w.
def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qinv(q): return (-q[0], -q[1], -q[2], q[3])


def qturn(q, v):
    t = mul(cross(q[:3], v), 2.0)
    return add(add(v, mul(t, q[3])), cross(q[:3], t))


def qaxes(x, y, z):
    """The rotation whose columns are x, y, z."""
    trace = x[0] + y[1] + z[2]
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        q = ((y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4)
    elif x[0] > y[1] and x[0] > z[2]:
        s = math.sqrt(1.0 + x[0] - y[1] - z[2]) * 2.0
        q = (s / 4, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s)
    elif y[1] > z[2]:
        s = math.sqrt(1.0 + y[1] - x[0] - z[2]) * 2.0
        q = ((y[0] + x[1]) / s, s / 4, (z[1] + y[2]) / s, (z[0] - x[2]) / s)
    else:
        s = math.sqrt(1.0 + z[2] - x[0] - y[1]) * 2.0
        q = ((z[0] + x[2]) / s, (z[1] + y[2]) / s, s / 4, (x[1] - y[0]) / s)
    return unit(q)


# --- The source rig ------------------------------------------------------------------

class Rig:
    def __init__(self, path):
        with open(path, "rb") as file:
            data = file.read()
        size = struct.unpack_from("<I", data, 12)[0]
        self.gltf = json.loads(data[20:20 + size])
        self.blob = data[28 + size:]
        nodes = self.gltf["nodes"]
        joints = self.gltf["skins"][0]["joints"]
        parent = {c: i for i, n in enumerate(nodes)
                  for c in n.get("children", [])}
        self.names = [nodes[j]["name"] for j in joints]
        self.parent = {nodes[j]["name"]: nodes[parent[j]]["name"]
                       if parent.get(j) in joints else None for j in joints}
        self.at = {nodes[j]["name"]: tuple(nodes[j].get("translation",
                                                        (0, 0, 0)))
                   for j in joints}
        self.turn = {nodes[j]["name"]: tuple(nodes[j].get("rotation",
                                                          (0, 0, 0, 1)))
                     for j in joints}

    def first_frame(self, animation):
        """Every joint's place and turn at the start of a clip."""
        at, turn = dict(self.at), dict(self.turn)
        clip = next(a for a in self.gltf["animations"]
                    if a["name"] == animation)
        for channel in clip["channels"]:
            name = self.gltf["nodes"][channel["target"]["node"]]["name"]
            entry = self.gltf["accessors"][
                clip["samplers"][channel["sampler"]]["output"]]
            view = self.gltf["bufferViews"][entry["bufferView"]]
            start = view.get("byteOffset", 0) + entry.get("byteOffset", 0)
            path = channel["target"]["path"]
            if name in at and path == "translation":
                at[name] = struct.unpack_from("<3f", self.blob, start)
            elif name in turn and path == "rotation":
                turn[name] = struct.unpack_from("<4f", self.blob, start)
        return at, turn

    def world(self, at, turn, name):
        """Model-space place and turn of a joint."""
        p, q = at[name], turn[name]
        up = self.parent[name]
        while up:
            p, q = add(at[up], qturn(turn[up], p)), qmul(turn[up], q)
            up = self.parent[up]
        return p, unit(q)


# --- Motion ----------------------------------------------------------------------------

FIELDS = (("fist", 3), ("palm", 3), ("open", 1), ("elbow", 3), ("left", 3),
          ("eye", 3))


def flat(k):
    out = []
    for name, width in FIELDS:
        out.extend(k[name] if width > 1 else (k[name],))
    return out


def sample(keys, t, loop):
    """Cubic through the keys, at rest on the first and last."""
    values = [flat(k) for k in keys]
    times = [k["t"] for k in keys]

    def slope(i, c):
        if 0 < i < len(keys) - 1:
            a, b = i - 1, i + 1
            span = times[b] - times[a]
            before = (values[i][c] - values[a][c]) / (times[i] - times[a])
            after = (values[b][c] - values[i][c]) / (times[b] - times[i])
            if before * after <= 0.0:
                return 0.0  # a turning point stays one: no overshoot
            weight = (times[b] - times[i]) / span
            raw = before * weight + after * (1.0 - weight)
            limit = 3.0 * min(abs(before), abs(after))
            return max(-limit, min(limit, raw))
        return 0.0

    i = max(j for j in range(len(keys) - 1) if times[j] <= t + 1e-9)
    step = times[i + 1] - times[i]
    u = min(max((t - times[i]) / step, 0.0), 1.0)
    h = (2 * u**3 - 3 * u**2 + 1, u**3 - 2 * u**2 + u, -2 * u**3 + 3 * u**2,
         u**3 - u**2)
    row = [h[0] * values[i][c] + h[1] * step * slope(i, c) +
           h[2] * values[i + 1][c] + h[3] * step * slope(i + 1, c)
           for c in range(len(values[i]))]
    out, at = {}, 0
    for name, width in FIELDS:
        out[name] = tuple(row[at:at + width]) if width > 1 else row[at]
        at += width
    return out


def dragged(keys, t, loop):
    """The state at t, each part of it as late as its place in the arm."""
    end = keys[-1]["t"]
    ease = 1.0 if loop else min(1.0, t / 0.12, (end - t) / 0.12)
    return {name: sample(keys, (t - lag * ease) % end if loop else
                         min(max(t - lag * ease, 0.0), end), loop)[name]
            for name, lag in DRAG.items()}


def bend(shoulder, wrist, upper, lower, lean):
    """The elbow of an arm reaching a wrist, leaning one way."""
    line = sub(wrist, shoulder)
    far = length(line)
    along = mul(line, 1.0 / far)
    far = min(far, (upper + lower) * 0.998)
    a = (upper**2 - lower**2 + far**2) / (2 * far)
    off = math.sqrt(max(upper**2 - a**2, 0.0))
    side = square_to(lean, along)
    return (add(add(shoulder, mul(along, a)), mul(side, off)),
            add(shoulder, mul(along, far)))


class Arm:
    """One arm of the rig, posed in model space, given back as local turns."""

    def __init__(self, rig, at, turn, side):
        self.rig, self.at, self.turn = rig, at, turn
        self.names = [n + side for n in ("upperarm", "lowerarm", "hand")]
        self.upper = length(rig.at["lowerarm" + side])
        self.lower = length(rig.at["hand" + side])
        self.shoulder, _ = rig.world(at, turn, self.names[0])

    def pose(self, elbow, wrist, hand_turn):
        parent = self.rig.parent[self.names[0]]
        above = self.rig.world(self.at, self.turn, parent)[1]
        out = {}
        # The rig's arm bones run along their own +y; x is kept near the
        # hand's so the forearm shares its roll instead of wringing the
        # wrist.
        hand_x = qturn(hand_turn, (1.0, 0.0, 0.0))
        for name, start, end in ((self.names[0], self.shoulder, elbow),
                                 (self.names[1], elbow, wrist)):
            y = unit(sub(end, start))
            x = square_to(hand_x, y)
            turn = qaxes(x, y, cross(x, y))
            out[name] = unit(qmul(qinv(above), turn))
            above = turn
        out[self.names[2]] = unit(qmul(qinv(above), hand_turn))
        return out


def solve_right(arm, state):
    """Elbow, wrist, hand turn and blade for one sampled state."""
    fist = add(EYE, state["fist"])
    wrist = sub(fist, (0.0, 0.0, 0.09))
    lean = math.radians(GRIP_LEAN)
    opened = math.radians(state["open"])
    for _ in range(24):  # the wrist hangs from the hand, which follows the arm
        elbow, reached = bend(arm.shoulder, wrist, arm.upper, arm.lower,
                              state["elbow"])
        f = unit(sub(reached, elbow))
        palm = square_to(state["palm"], f)
        thumb = cross(f, palm)
        blade = add(mul(f, math.cos(opened)), mul(thumb, math.sin(opened)))
        ahead = add(mul(f, math.sin(opened)), mul(thumb, -math.cos(opened)))
        z = sub(mul(blade, math.cos(lean)), mul(ahead, math.sin(lean)))
        y = add(mul(blade, math.sin(lean)), mul(ahead, math.cos(lean)))
        turn = qaxes(cross(y, z), y, z)
        wrist = sub(fist, qturn(turn, FIST))
    short = length(sub(wrist, reached))
    bent = math.degrees(math.acos(max(-1.0, min(1.0, dot(y, f)))))
    return elbow, reached, turn, blade, short, bent


def solve_left(arm, state):
    wrist = add(EYE, state["left"])
    elbow, reached = bend(arm.shoulder, wrist, arm.upper, arm.lower,
                          (0.6, -0.6, -0.6))
    y = unit(sub(reached, elbow))
    # Relaxed: in line with the forearm, the palm toward the body, the thumb
    # on top. The rig's hands mirror each other: the left palm is on +x.
    x = square_to((-1.0, -0.1, 0.0), y)
    return elbow, reached, qaxes(x, y, cross(x, y))


def head_turn(degrees):
    """A small turn about the body's x, y and z at once."""
    half = [math.radians(d) / 2 for d in degrees]
    return unit((*half, 1.0))


def build(rig, report):
    stand_at, stand = rig.first_frame("Idle_Loop")
    _, grip = rig.first_frame("Sword_Idle")
    fingers = ("index", "middle", "ring", "pinky", "thumb")
    lower = ("pelvis", "thigh", "calf", "foot", "ball")
    at, turn = dict(rig.at), dict(rig.turn)
    for name in rig.names:
        if name.startswith(lower):
            at[name], turn[name] = stand_at[name], stand[name]
        elif name.startswith(fingers):
            turn[name] = (grip if name.endswith("_r") else stand)[name]
    # The torso upright over whatever the pelvis does, shoulders brought
    # forward as the engine brings the player's.
    pelvis = rig.world(at, turn, "pelvis")
    rest = rig.world(rig.at, rig.turn, "spine_01")
    turn["spine_01"] = unit(qmul(qinv(pelvis[1]), rest[1]))
    at["spine_01"] = qturn(qinv(pelvis[1]), sub(rest[0], pelvis[0]))
    chest = rig.world(at, turn, "spine_03")[1]
    for side in ("_l", "_r"):
        at["clavicle" + side] = add(rig.at["clavicle" + side], qturn(
            qinv(chest), (0.0, 0.0, SHOULDER_FORWARD)))

    right, left = Arm(rig, at, turn, "_r"), Arm(rig, at, turn, "_l")
    animations = []
    for name, clip in CLIPS.items():
        keys = clip["keys"]
        end = keys[-1]["t"]
        count = int(round(end * RATE)) + 1
        frames, tips = [], []
        worst_short = worst_bent = late = 0.0
        for i in range(count):
            state = dragged(keys, min(i / RATE, end), clip.get("loop"))
            elbow, wrist, hand, blade, short, bent = solve_right(right, state)
            pose = right.pose(elbow, wrist, hand)
            pose.update(left.pose(*solve_left(left, state)))
            pose["fp_eye"] = qmul(qinv(rig.turn[rig.names[0]]),
                                  head_turn(state["eye"]))
            if frames:  # keys stay on one side of the sphere
                for joint, q in pose.items():
                    if dot(q, frames[-1][joint]) < 0.0:
                        pose[joint] = mul(q, -1.0)
            frames.append(pose)
            fist = add(wrist, qturn(hand, FIST))
            tips.append((sub(fist, EYE),
                         sub(add(fist, mul(blade, BLADE + 0.055)), EYE)))
            if short > worst_short:
                worst_short, late = short, i / RATE
            worst_bent = max(worst_bent, bent)
        if worst_short > 0.005:
            raise SystemExit("{}: {:.1f} cm out of the arm's reach at {:.2f} s"
                             .format(name, worst_short * 100, late))
        animations.append((name, [i / RATE for i in range(count)], frames))
        # What stands still is keyed too: the rig rests in its T, the pose
        # that retargeting measures from.
        held = {n: turn[n] for n in rig.names
                if turn[n] != rig.turn[n] and n not in frames[0]}
        for pose in frames:
            pose.update(held)
        if report:
            print("{} — {:.2f} s, wrist bent {:.0f} degrees at most".format(
                name, end, worst_bent))
            for i in range(0, count, 2 if count < 90 else count // 8):
                fist, tip = tips[i]
                speed = (length(sub(tips[min(i + 1, count - 1)][1], tip)) *
                         RATE)
                print("  {:.2f}  fist ({:5.2f} {:5.2f} {:5.2f})  tip "
                      "({:5.2f} {:5.2f} {:5.2f})  {:5.1f} m/s".format(
                          i / RATE, *fist, *tip, speed))
    moved = {n: at[n] for n in rig.names if at[n] != rig.at[n]}
    return moved, animations


# --- Writing ------------------------------------------------------------------------------

def write(rig, moved, animations):
    names = rig.names + ["fp_eye"]
    index = {name: i for i, name in enumerate(names)}
    # The eye hangs from the root, whatever way the root lies.
    root = rig.names[0]
    upright = qinv(rig.turn[root])
    eye_at = qturn(upright, sub(EYE, rig.at[root]))
    nodes = []
    for name in names:
        eye = name == "fp_eye"
        node = {"name": name,
                "translation": list(eye_at if eye else rig.at[name]),
                "rotation": list(upright if eye else
                                 rig.turn[name])}
        children = [index[c] for c in rig.names if rig.parent[c] == name]
        if name == rig.names[0]:
            children.append(index["fp_eye"])
        if children:
            node["children"] = children
        nodes.append(node)

    blob, views, accessors = bytearray(), [], []

    def store(rows, kind):
        start = len(blob)
        for row in rows:
            blob.extend(struct.pack("<%df" % len(row), *row))
        views.append({"buffer": 0, "byteOffset": start,
                      "byteLength": len(blob) - start})
        entry = {"bufferView": len(views) - 1, "componentType": 5126,
                 "count": len(rows), "type": kind}
        if kind == "SCALAR":
            entry["min"], entry["max"] = [rows[0][0]], [rows[-1][0]]
        accessors.append(entry)
        return len(accessors) - 1

    clips = []
    for name, times, frames in animations:
        clock = store([(t,) for t in times], "SCALAR")
        samplers, channels = [], []
        for joint in sorted(frames[0]):
            samplers.append({"input": clock, "interpolation": "LINEAR",
                             "output": store([f[joint] for f in frames],
                                             "VEC4")})
            channels.append({"sampler": len(samplers) - 1,
                             "target": {"node": index[joint],
                                        "path": "rotation"}})
        for joint in sorted(moved):
            samplers.append({"input": clock, "interpolation": "LINEAR",
                             "output": store([moved[joint]] * len(times),
                                             "VEC3")})
            channels.append({"sampler": len(samplers) - 1,
                             "target": {"node": index[joint],
                                        "path": "translation"}})
        clips.append({"name": name, "samplers": samplers,
                      "channels": channels})

    gltf = {"asset": {"version": "2.0",
                      "generator": "meadows gen_first_person_anims.py"},
            "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes,
            "skins": [{"joints": list(range(len(names))), "skeleton": 0}],
            "animations": clips, "accessors": accessors,
            "bufferViews": views, "buffers": [{"byteLength": len(blob)}]}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    with open(TARGET, "wb") as file:
        file.write(struct.pack("<4sII", b"glTF", 2,
                               28 + len(text) + len(blob)))
        file.write(struct.pack("<I4s", len(text), b"JSON") + text)
        file.write(struct.pack("<I4s", len(blob), b"BIN\0") + bytes(blob))
    print("{} — {} clips, {} KB".format(os.path.relpath(TARGET, ROOT),
                                        len(clips),
                                        (28 + len(text) + len(blob)) // 1024))


if __name__ == "__main__":
    source = Rig(SOURCE)
    write(source, *build(source, "--report" in sys.argv[1:]))
