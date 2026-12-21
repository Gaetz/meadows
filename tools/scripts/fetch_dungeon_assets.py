#!/usr/bin/env python3
"""Fetches the CC0 sources of the dungeon materials and props, and cooks them.

The dungeons wear textures from Poly Haven and ambientCG and are dressed with
Poly Haven models (docs/DUNGEON-GEN.md §8). The sources live in
assets-src/dungeons, which is gitignored: only the cooked arrays, meshes and
albedos ship. This script brings the sources back on a machine that lacks
them, and re-cooks what the repository holds.

    python tools/scripts/fetch_dungeon_assets.py            # download only
    python tools/scripts/fetch_dungeon_assets.py --cook     # + cook
    python tools/scripts/fetch_dungeon_assets.py --cook --cooker <path>

Files already present are kept. The material arrays also read the sets of
assets-src/terrain (game/data/base/dungeons/materials.toml): the cook of the
materials fails without them, the props cook regardless.
"""

import argparse
import io
import json
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SOURCES = os.path.join(ROOT, 'assets-src', 'dungeons')
BASE = os.path.join(ROOT, 'game', 'data', 'base')

# Poly Haven texture sets (polyhaven.com/a/<slug>), 1K PNG.
POLYHAVEN_TEXTURES = [
    'castle_brick_01', 'monastery_stone_floor', 'medieval_blocks_03',
    'old_sandstone_02', 'marble_cliff_03', 'dark_rock_02', 'rusty_metal_04',
    'dark_wooden_planks', 'rough_wood', 'roots', 'brown_mud_03',
]
# Poly Haven map -> the suffix the cook manifest reads.
POLYHAVEN_MAPS = {
    'Diffuse': 'Color', 'nor_gl': 'NormalGL', 'AO': 'AmbientOcclusion',
    'Rough': 'Roughness', 'Displacement': 'Displacement',
}
# ambientCG sets (ambientcg.com/a/<id>), 1K PNG archives.
AMBIENTCG_TEXTURES = ['Moss002', 'Ice003']

# Poly Haven models: (slug, triangles to simplify to (0 = as authored), laid
# flat). A tool authored standing is laid on the ground: nothing holds it up
# where a scene drops it.
MODELS = [
    ('Barrel_01', 1500, False), ('wine_barrel_01', 1800, False),
    ('wooden_crate_02', 800, False), ('wooden_bucket_01', 900, False),
    ('treasure_chest', 2500, False), ('wooden_table_02', 0, False),
    ('wooden_stool_01', 700, False), ('painted_wooden_bench', 0, False),
    ('wooden_lantern_01', 1200, False), ('wooden_candlestick', 600, False),
    ('jug_01', 700, False), ('brass_pot_01', 700, False),
    ('picke_dirty_01', 700, True), ('rusted_spade_01', 600, True),
    ('sledgehammer_01', 500, True), ('wooden_ladder', 900, False),
    ('large_iron_gate', 4000, False), ('large_castle_door', 3000, False),
    ('gothic_statue', 4000, False), ('root_cluster_01', 4000, False),
    ('namaqualand_stones_01', 1500, False),
]

HEADERS = {'User-Agent': 'asset-fetch/1.0'}


def get(url):
    request = urllib.request.Request(url, headers=HEADERS)
    return urllib.request.urlopen(request, timeout=180).read()


def save(path, url):
    if os.path.exists(path):
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as out:
        out.write(get(url))
    return True


def fetch_textures():
    for slug in POLYHAVEN_TEXTURES:
        files = json.loads(get('https://api.polyhaven.com/files/' + slug))
        fetched = 0
        for key, suffix in POLYHAVEN_MAPS.items():
            if key in files and '1k' in files[key] and 'png' in files[key]['1k']:
                path = os.path.join(SOURCES, slug, '%s_%s.png' % (slug, suffix))
                fetched += save(path, files[key]['1k']['png']['url'])
        print('texture %-24s %d new file(s)' % (slug, fetched))
    for asset in AMBIENTCG_TEXTURES:
        folder = os.path.join(SOURCES, asset)
        if os.path.isdir(folder) and os.listdir(folder):
            print('texture %-24s present' % asset)
            continue
        os.makedirs(folder, exist_ok=True)
        archive = zipfile.ZipFile(io.BytesIO(
            get('https://ambientcg.com/get?file=%s_1K-PNG.zip' % asset)))
        names = [n for n in archive.namelist() if n.endswith('.png')]
        for name in names:
            with open(os.path.join(folder, os.path.basename(name)), 'wb') as out:
                out.write(archive.read(name))
        print('texture %-24s %d new file(s)' % (asset, len(names)))


def fetch_models():
    for slug, _, _ in MODELS:
        files = json.loads(get('https://api.polyhaven.com/files/' + slug))
        gltf = files['gltf']['1k']['gltf']
        wanted = {slug + '.gltf': gltf['url']}
        for relative, info in gltf.get('include', {}).items():
            wanted[relative] = info['url']
        fetched = 0
        for relative, url in wanted.items():
            fetched += save(os.path.join(SOURCES, 'models', slug, relative), url)
        print('model   %-24s %d new file(s)' % (slug, fetched))


def cook(cooker):
    if not os.path.exists(cooker):
        sys.exit('cooker not found at %s (build it, or pass --cooker)' % cooker)
    result = subprocess.run(
        [cooker, 'cook-terrain-materials',
         os.path.join(BASE, 'dungeons', 'materials.toml'),
         os.path.join(BASE, 'textures', 'dungeons'), 'dungeon'],
        cwd=ROOT)
    print('materials: %s' % ('cooked' if result.returncode == 0 else
                             'FAILED (assets-src/terrain missing?)'))
    meshes = os.path.join(BASE, 'models', 'dungeon')
    albedos = os.path.join(BASE, 'textures', 'props')
    os.makedirs(meshes, exist_ok=True)
    os.makedirs(albedos, exist_ok=True)
    for slug, triangles, lay in MODELS:
        folder = os.path.join(SOURCES, 'models', slug)
        command = [cooker, 'cook-prop', os.path.join(folder, slug + '.gltf'),
                   os.path.join(meshes, slug + '.cmesh'), str(triangles)]
        if lay:
            command.append('lay')
        ok = subprocess.run(command, cwd=ROOT,
                            stdout=subprocess.DEVNULL).returncode == 0
        # The prop's albedo: its first diffuse map that is not glass.
        textures = os.path.join(folder, 'textures')
        diffuse = sorted(name for name in os.listdir(textures)
                         if name.endswith('diff_1k.jpg') and 'glass' not in name)
        if diffuse:
            shutil.copyfile(os.path.join(textures, diffuse[0]),
                            os.path.join(albedos, slug + '.jpg'))
        print('prop    %-24s %s' % (slug, 'cooked' if ok else 'FAILED'))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--cook', action='store_true',
                        help='cook the material arrays and the props after')
    parser.add_argument('--cooker',
                        default=os.path.join(ROOT, 'cmake-build-release',
                                             'tools', 'cooker'),
                        help='path to the cooker binary')
    args = parser.parse_args()
    fetch_textures()
    fetch_models()
    if args.cook:
        cook(args.cooker)


if __name__ == '__main__':
    main()
