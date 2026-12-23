#!/usr/bin/env python3
"""Exports Unreal animations as .glb, for the player's body (docs/PERSONNAGES.md).

Two halves in one file:

1. Inside Unreal, headless. The project must enable the Python Editor Script
   Plugin and the glTF Exporter. MEADOWS_ANIM_PATH is the content folder to
   search, MEADOWS_ANIM_OUT where the files go, MEADOWS_ANIM_MATCH an optional
   part of the names wanted (start with ONE clip):

     set MEADOWS_ANIM_PATH=/Game/MyPack/Animations
     set MEADOWS_ANIM_OUT=C:\\meadows-anims
     set MEADOWS_ANIM_MATCH=Attack_01
     UnrealEditor-Cmd.exe "C:\\MyProject.uproject" -run=pythonscript ^
         -script="C:\\...\\unreal_export_anims.py"

2. With any Python, on what came out: the bones, their place at rest, how far
   the root and the hands travel. That is what a RetargetMapForm and a
   FirstPersonAnimForm (eyeJoint, eyeOffset) are filled from:

     python tools/scripts/unreal_export_anims.py describe <file.glb>...

The .glb files stay out of the repository until the pack's licence is read.
"""

import json
import os
import struct
import sys


# --- Inside Unreal ---------------------------------------------------------------

def export_from_unreal(unreal):
    source = os.environ.get("MEADOWS_ANIM_PATH")
    out = os.environ.get("MEADOWS_ANIM_OUT")
    match = os.environ.get("MEADOWS_ANIM_MATCH", "").lower()
    if not source or not out:
        unreal.log_error("set MEADOWS_ANIM_PATH and MEADOWS_ANIM_OUT")
        return
    os.makedirs(out, exist_ok=True)

    options = unreal.GLTFExportOptions()
    wanted = {
        "export_uniform_scale": 0.01,  # centimetres -> metres
        # The skeleton travels as the skin of the preview mesh: without it
        # the file holds curves and no rig to read them on.
        "export_preview_mesh": True,
        "export_vertex_skin_weights": True,
        "export_animation_sequences": True,
        "export_morph_targets": False,
    }
    for enum, member, option in (
            ("GLTFMaterialBakeMode", "DISABLED", "bake_material_inputs"),
            ("GLTFTextureImageFormat", "NONE", "texture_image_format")):
        value = getattr(getattr(unreal, enum, None), member, None)
        if value is not None:
            wanted[option] = value
    for name, value in wanted.items():
        try:
            options.set_editor_property(name, value)
        except Exception as error:  # options come and go between versions
            unreal.log_warning("option {} not set: {}".format(name, error))

    library = unreal.EditorAssetLibrary
    done = failed = 0
    for path in library.list_assets(source, recursive=True):
        name = path.rsplit("/", 1)[-1].split(".")[0]
        if match and match not in name.lower():
            continue
        asset = library.load_asset(path)
        if not isinstance(asset, unreal.AnimSequence):
            continue
        target = os.path.join(out, name + ".glb")
        if os.path.exists(target):
            os.remove(target)  # our own last export: a stale one would pass
        unreal.GLTFExporter.export_to_gltf(asset, target, options, set())
        # The file is the proof; what the call returns varies.
        if os.path.exists(target):
            done += 1
            unreal.log("exported {}".format(target))
        else:
            failed += 1
            unreal.log_error("nothing written for {}".format(path))
    unreal.log("{} exported, {} failed".format(done, failed))


# --- Outside: what is in a file ---------------------------------------------------

def read_glb(path):
    with open(path, "rb") as file:
        data = file.read()
    if data[:4] != b"glTF":
        raise ValueError("not a binary glTF")
    length = struct.unpack_from("<I", data, 12)[0]
    return json.loads(data[20:20 + length]), data[28 + length:]


def accessor(gltf, blob, index):
    entry = gltf["accessors"][index]
    width = {"SCALAR": 1, "VEC3": 3, "VEC4": 4}[entry["type"]]
    if entry["componentType"] != 5126:
        raise ValueError("quantized animation: export it as floats")
    view = gltf["bufferViews"][entry["bufferView"]]
    start = view.get("byteOffset", 0) + entry.get("byteOffset", 0)
    stride = view.get("byteStride", width * 4)
    return [struct.unpack_from("<%df" % width, blob, start + i * stride)
            for i in range(entry["count"])]


def turned(q, v):
    x, y, z, w = q
    t = (2 * (y * v[2] - z * v[1]), 2 * (z * v[0] - x * v[2]),
         2 * (x * v[1] - y * v[0]))
    return (v[0] + w * t[0] + y * t[2] - z * t[1],
            v[1] + w * t[1] + z * t[0] - x * t[2],
            v[2] + w * t[2] + x * t[1] - y * t[0])


def describe(path):
    gltf, blob = read_glb(path)
    nodes = gltf["nodes"]
    print("\n== {}".format(os.path.basename(path)))
    if not gltf.get("skins"):
        print("  NO SKIN: the engine reads the skeleton from it "
              "(export_preview_mesh, export_vertex_skin_weights)")
        return False
    joints = gltf["skins"][0]["joints"]
    parent = {child: i for i, node in enumerate(nodes)
              for child in node.get("children", [])}

    def place(index, channels, key):
        at = (0.0, 0.0, 0.0)
        while index is not None and index in joints:
            node = nodes[index]
            move = channels.get((index, "translation"))
            turn = channels.get((index, "rotation"))
            scale = node.get("scale", (1, 1, 1))
            pick = lambda keys: keys[min(int(key * len(keys)), len(keys) - 1)]
            at = tuple(a * s for a, s in zip(at, scale))
            at = turned(pick(turn) if turn
                        else node.get("rotation", (0, 0, 0, 1)), at)
            offset = (pick(move) if move
                      else node.get("translation", (0, 0, 0)))
            at = tuple(a + b for a, b in zip(at, offset))
            index = parent.get(index)
        return at

    shown = lambda p: "({:6.2f} {:6.2f} {:6.2f})".format(*p)
    print("  {} joints, at rest (metres, y up, character facing +z):"
          .format(len(joints)))
    for joint in joints:
        depth, up = 0, parent.get(joint)
        while up in joints:
            depth, up = depth + 1, parent.get(up)
        print("    {}{} {}".format("  " * depth, nodes[joint].get("name"),
                                   shown(place(joint, {}, 0))))
    for animation in gltf.get("animations", []):
        channels, duration = {}, 0.0
        for channel in animation["channels"]:
            sampler = animation["samplers"][channel["sampler"]]
            duration = max(duration,
                           accessor(gltf, blob, sampler["input"])[-1][0])
            channels[(channel["target"].get("node"),
                      channel["target"]["path"])] = accessor(
                          gltf, blob, sampler["output"])
        print("  '{}' {:.2f} s".format(animation.get("name"), duration))
        for joint in joints:
            name = (nodes[joint].get("name") or "").lower()
            if joint == joints[0] or name in ("hand_r", "hand_l") \
                    or "camera" in name or "weapon" in name:
                path3 = [place(joint, channels, k / 8.0) for k in range(9)]
                reach = [(min(p[a] for p in path3), max(p[a] for p in path3))
                         for a in range(3)]
                print("    {:16} from {} — x {:.2f}..{:.2f}, y {:.2f}..{:.2f},"
                      " z {:.2f}..{:.2f}".format(
                          nodes[joint].get("name"), shown(path3[0]),
                          *[v for pair in reach for v in pair]))
    return True


def main():
    if len(sys.argv) < 3 or sys.argv[1] != "describe":
        print(__doc__)
        return 2
    whole = True
    for path in sys.argv[2:]:
        try:
            whole &= describe(path)
        except (ValueError, KeyError, OSError) as error:
            print("{}: {}".format(path, error))
            whole = False
    return 0 if whole else 1


try:
    import unreal as _unreal
except ImportError:
    _unreal = None

if _unreal is not None:
    export_from_unreal(_unreal)
elif __name__ == "__main__":
    sys.exit(main())
