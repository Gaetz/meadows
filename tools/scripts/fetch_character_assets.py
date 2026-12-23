#!/usr/bin/env python3
"""Fetches the CC0 MakeHuman sources of the character base, and cooks them.

The characters are built on the MakeHuman base mesh, its morph targets and
one of its rigs, as shipped by the MPFB2 repository (docs/PERSONNAGES.md
§3.1). The sources live in assets-src/characters, which is gitignored: only
the cooked base and morph packs ship. This script brings the sources back on
a machine that lacks them, and re-cooks what the repository holds.

    python tools/scripts/fetch_character_assets.py            # download only
    python tools/scripts/fetch_character_assets.py --cook     # + cook
    python tools/scripts/fetch_character_assets.py --cook --cooker <path>

--cook also fetches MakeHuman's system assets (280 MB, resumed where a
dropped connection left it): skins, eyeballs and eye colours, eyebrows,
eyelashes and hair, cooked into game/data/base/characters and declared by
the generated character-wear.toml.

The repository is read at a pinned revision, so two machines cook the same
bytes. Files already present are kept. The download stops before writing
anything when the revision no longer states its assets as CC0.
"""

import argparse
import concurrent.futures
import gzip
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request
import uuid
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SOURCES = os.path.join(ROOT, 'assets-src', 'characters')
BASE = os.path.join(ROOT, 'game', 'data', 'base')

REPOSITORY = 'makehumancommunity/mpfb2'
REVISION = '30c159e4632ce72a6c0c6ec9650987cf432608cc'
DATA = 'src/mpfb/data/'
RIG = 'game_engine_with_breast'

# Paths under DATA: exact files, then directories taken whole.
FILES = [
    '3dobjs/base.obj',
    'mesh_metadata/basemesh_vertex_groups.json',
    'mesh_metadata/hm08.mirror',
    'mesh_metadata/hm08_config.json',
    'rigs/standard/rig.%s.json' % RIG,
    'rigs/standard/weights.%s.json' % RIG,
]
DIRECTORIES = ['targets/']
SKIPPED = ['targets/_images/']  # slider thumbnails, unused

# The morphology components of the macro targets, and the namespace the
# slider guids derive from (stable across runs: saves and mods name them).
BLEND_COMPONENTS = ['african', 'asian', 'caucasian']
# The age axis runs from a young adult (0) to very old (1): the middle is
# already past sixty.
AXIS_DEFAULTS = {'age': 0.1}
# MakeHuman's height axis runs from about 1.45 m to a head joint past 2.1 m:
# the creator keeps the middle of it.
AXIS_RANGES = {'height': (0.2, 0.8)}
# A random character is a man or a woman, not the average of the two.
BIMODAL_AXES = ['gender']
SLIDER_NAMESPACE = 'c4a2ac70-5a7c-4e30-8000-51de125a11d0'

HEADERS = {'User-Agent': 'asset-fetch/1.0'}


def get(url):
    request = urllib.request.Request(url, headers=HEADERS)
    return urllib.request.urlopen(request, timeout=180).read()


def raw(path):
    return get('https://raw.githubusercontent.com/%s/%s/%s'
               % (REPOSITORY, REVISION, path))


def check_licence():
    """The assets are CC0 by the repository's own statement; refuse otherwise."""
    text = raw('LICENSE.md').decode('utf-8')
    lowered = text.lower()
    if not all(needle in lowered for needle in
               ('released under cc0', 'base mesh', 'targets', 'rigs')):
        sys.exit('LICENSE.md of %s no longer states the base mesh and the '
                 'targets as CC0: read it before using this revision' % REVISION)
    return text


def wanted_paths():
    tree = json.loads(get('https://api.github.com/repos/%s/git/trees/%s?recursive=1'
                          % (REPOSITORY, REVISION)))
    if tree.get('truncated'):
        sys.exit('the repository listing came back truncated')
    paths = []
    for entry in tree['tree']:
        path = entry['path']
        if entry['type'] != 'blob' or not path.startswith(DATA):
            continue
        relative = path[len(DATA):]
        if any(relative.startswith(skip) for skip in SKIPPED):
            continue
        if relative in FILES or any(relative.startswith(d) for d in DIRECTORIES):
            paths.append(relative)
    missing = [f for f in FILES if f not in paths]
    if missing:
        sys.exit('missing from the revision: %s' % ', '.join(missing))
    return sorted(paths)


def fetch_one(relative):
    # The targets are stored unpacked: the cooker reads plain text.
    packed = relative.endswith('.gz')
    target = os.path.join(SOURCES, relative[:-3] if packed else relative)
    if os.path.exists(target):
        return 0
    os.makedirs(os.path.dirname(target), exist_ok=True)
    content = raw(DATA + relative)
    if packed:
        content = gzip.decompress(content)
    with open(target + '.part', 'wb') as out:
        out.write(content)
    os.replace(target + '.part', target)
    return 1


def check_fields():
    """Per-file statements, where a file carries one."""
    weights = os.path.join(SOURCES, 'rigs', 'standard', 'weights.%s.json' % RIG)
    with open(weights, encoding='utf-8') as source:
        licence = json.load(source).get('license')
    if licence != 'CC0':
        sys.exit('%s is under "%s", not CC0' % (weights, licence))
    with open(os.path.join(SOURCES, '3dobjs', 'base.obj'), encoding='utf-8') as source:
        if 'CC0' not in source.read(600):
            sys.exit('base.obj no longer carries its CC0 header')


def fetch():
    licence = check_licence()
    paths = wanted_paths()
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        fetched = sum(pool.map(fetch_one, paths))
    with open(os.path.join(SOURCES, 'LICENSE.md'), 'w', encoding='utf-8') as out:
        out.write(licence)
    with open(os.path.join(SOURCES, 'REVISION'), 'w', encoding='utf-8') as out:
        out.write('%s %s\n' % (REPOSITORY, REVISION))
    check_fields()
    print('characters: %d file(s), %d new' % (len(paths), fetched))


def slider_label(name):
    words = [w for w in name.split('-') if w not in ('decr', 'incr', 'down',
                                                      'up', 'in', 'out')]
    return ' '.join(words).capitalize()


def write_sliders():
    """The creator's sliders, as an ordinary plugin: one MorphSliderForm per
    slider MakeHuman defines (targets/target.json) and per macro axis."""
    namespace = uuid.UUID(SLIDER_NAMESPACE)
    with open(os.path.join(SOURCES, 'targets', 'target.json'),
              encoding='utf-8') as source:
        groups = json.load(source)
    with open(os.path.join(SOURCES, 'targets', 'macrodetails', 'macro.json'),
              encoding='utf-8') as source:
        axes = json.load(source)['macrotargets']
    known = set()
    for _, _, names in os.walk(os.path.join(SOURCES, 'targets')):
        known.update(n[:-7] for n in names if n.endswith('.target'))

    records = []

    def record(name, fields):
        lines = ['', '[[records]]',
                 'form = "%s"' % uuid.uuid5(namespace, 'slider:' + name),
                 'type = "MorphSliderForm"', 'new = true', '[records.fields]',
                 'editorId = "Slider%s"' % ''.join(
                     w.capitalize() for w in name.split('-'))]
        for key, value in fields:
            if isinstance(value, bool):
                lines.append('%s = %s' % (key, 'true' if value else 'false'))
            elif isinstance(value, str):
                lines.append('%s = "%s"' % (key, value))
            elif isinstance(value, float):
                lines.append('%s = %s' % (key, repr(value)))
            else:
                lines.append('%s = %d' % (key, value))
        records.append('\n'.join(lines))

    order = 0
    for axis, definition in axes.items():
        record('axis-' + axis, [('category', 'macro'),
                                ('displayName', definition['label']),
                                ('kind', 'axis'), ('axis', axis),
                                ('minValue', AXIS_RANGES.get(axis, (0.0, 1.0))[0]),
                                ('maxValue', AXIS_RANGES.get(axis, (0.0, 1.0))[1]),
                                ('defaultValue', AXIS_DEFAULTS.get(axis, 0.5)),
                                ('order', order)] +
               ([('bimodal', True)] if axis in BIMODAL_AXES else []))
        order += 1
    # The three morphology axes: MakeHuman names them after continents, the
    # game shows neutral labels (docs/PERSONNAGES.md §6).
    for index, component in enumerate(BLEND_COMPONENTS):
        record('blend-' + component,
               [('category', 'macro'),
                ('displayName', 'Morphology %d' % (index + 1)),
                ('kind', 'blend'), ('axis', component), ('minValue', 0.0),
                ('maxValue', 1.0), ('defaultValue', 1.0), ('order', order)])
        order += 1

    missing = 0
    for group, definition in groups.items():
        for order, category in enumerate(definition['categories']):
            sided = category['has_left_and_right']
            # A one-way slider (a head shape) has its single target only.
            opposites = category.get('opposites') or {
                'negative-unsided': '',
                'positive-unsided': category['targets'][0]}
            negative = opposites['negative-left' if sided
                                 else 'negative-unsided']
            positive = opposites['positive-left' if sided
                                 else 'positive-unsided']
            fields = [('category', group),
                      ('displayName', slider_label(category['name'])),
                      ('kind', 'detail'), ('negative', negative),
                      ('positive', positive)]
            if sided:
                fields += [('negativeRight', opposites['negative-right']),
                           ('positiveRight', opposites['positive-right'])]
            targets = [value for key, value in fields[3:] if value]
            if not targets or any(t not in known for t in targets):
                missing += 1
                continue
            fields += [('minValue', -1.0 if negative else 0.0),
                       ('maxValue', 1.0 if positive else 0.0),
                       ('defaultValue', 0.0), ('order', order)]
            record(category['name'], fields)

    header = '''# True Adventurer — the sliders of the character creator.
# GENERATED by tools/scripts/fetch_character_assets.py from the MakeHuman
# slider definitions (CC0): do not edit by hand, patch a slider from another
# plugin instead (§5). One MorphSliderForm per slider; the morph targets they
# name live in the cooked packs (docs/PERSONNAGES.md §3.5).

[plugin]
id = "%s"
name = "true-adventurer-character-sliders"
''' % uuid.uuid5(namespace, 'plugin')
    with open(os.path.join(BASE, 'character-sliders.toml'), 'w',
              encoding='utf-8') as out:
        out.write(header + '\n'.join(records) + '\n')
    print('sliders: %d written, %d left out (target not shipped)'
          % (len(records), missing))


# --- The system assets: skins, eyes, eyebrows, eyelashes, hair ----------------

SYSTEM_URL = ('https://files.makehumancommunity.org/asset_packs/'
              'makehuman_system_assets/makehuman_system_assets_cc0.zip')
SYSTEM = os.path.join(SOURCES, 'system')
PACK = os.path.join(SYSTEM, 'pack')
WEAR_NAMESPACE = 'c4a2ac70-5a7c-4e30-8000-3ea27a55e700'
HUMAN_BASE = 'c4a2ac70-0000-4000-8000-000000000020'  # characters.toml
# Skin name -> the age it suits on the creator's axis (0 a young adult, 1
# very old).
SKIN_AGES = {'young': 0.0, 'middleage': 0.3, 'old': 0.75}


def fetch_system():
    """The pack, resumed where a dropped connection left it, then unpacked
    (hair, eyes, eyebrows, eyelashes, skins; not the modern clothes)."""
    archive = os.path.join(SYSTEM, 'makehuman_system_assets_cc0.zip')
    os.makedirs(SYSTEM, exist_ok=True)
    if not os.path.isdir(PACK):
        for attempt in range(40):
            have = os.path.getsize(archive) if os.path.exists(archive) else 0
            request = urllib.request.Request(
                SYSTEM_URL, headers=dict(HEADERS, Range='bytes=%d-' % have))
            try:
                with urllib.request.urlopen(request, timeout=60) as response, \
                        open(archive, 'ab') as out:
                    while True:
                        block = response.read(1 << 20)
                        if not block:
                            break
                        out.write(block)
                break
            except urllib.error.HTTPError as error:
                if error.code == 416:  # nothing left to fetch
                    break
                print('system assets: %s, retrying' % error)
            except OSError as error:
                print('system assets: %s, retrying' % error)
            time.sleep(8)
        with zipfile.ZipFile(archive) as pack:
            root = os.path.abspath(PACK)
            for entry in pack.infolist():
                name = entry.filename
                if (entry.is_dir() or name.endswith('.thumb') or
                        name.startswith(('clothes/', 'proxymeshes/'))):
                    continue
                target = os.path.abspath(os.path.join(root, name))
                if not target.startswith(root + os.sep):
                    sys.exit('unsafe path in the system assets: %s' % name)
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with open(target, 'wb') as out:
                    out.write(pack.read(entry))
    # Every text file of the pack states its own licence.
    for folder, _, names in os.walk(PACK):
        for name in names:
            if name.endswith(('.mhclo', '.mhmat', '.obj')):
                with open(os.path.join(folder, name), encoding='utf-8',
                          errors='replace') as source:
                    if 'released as CC0' not in source.read(1200):
                        sys.exit('%s does not state CC0' %
                                 os.path.join(folder, name))


def diffuse_of(mhmat):
    """The texture a MakeHuman material names, as an absolute path."""
    with open(mhmat, encoding='utf-8', errors='replace') as source:
        for line in source:
            if line.startswith('diffuseTexture'):
                return os.path.join(os.path.dirname(mhmat),
                                    line.split(None, 1)[1].strip())
    return None


def wear(cooker):
    """Cooks the fitted parts, copies the textures, and writes the plugin
    that declares them all (character-wear.toml)."""
    namespace = uuid.UUID(WEAR_NAMESPACE)
    out = os.path.join(BASE, 'characters')
    assets = []
    records = []

    def guid(kind, name):
        return str(uuid.uuid5(namespace, kind + ':' + name))

    def texture(slot, source):
        relative = 'characters/textures/%s/%s' % (slot,
                                                  os.path.basename(source))
        target = os.path.join(BASE, relative)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if not os.path.exists(target):
            shutil.copyfile(source, target)
        asset = guid('texture', relative)
        assets.append((asset, relative))
        return asset

    def label(name):
        head = name.rstrip('0123456789')
        return (head.replace('_', ' ').capitalize() + ' ' +
                name[len(head):].lstrip('0')).strip()

    def record(kind, name, fields):
        lines = ['', '[[records]]', 'form = "%s"' % guid('form', name),
                 'type = "%s"' % kind, 'new = true', '[records.fields]',
                 'editorId = "%s"' % ''.join(
                     w.capitalize() for w in name.replace(':', '_').split('_')),
                 'parent = "%s"' % HUMAN_BASE]
        for key, value in fields:
            if isinstance(value, bool):
                lines.append('%s = %s' % (key, 'true' if value else 'false'))
            elif isinstance(value, float):
                lines.append('%s = %s' % (key, repr(value)))
            else:
                lines.append('%s = "%s"' % (key, value))
        records.append('\n'.join(lines))

    def part(slot, folder, name, tinted, two_sided, albedo=True):
        mhclo = os.path.join(PACK, folder, name, name + '.mhclo')
        relative = 'characters/parts/%s-%s.mfit' % (slot, name)
        target = os.path.join(BASE, relative)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if subprocess.run([cooker, 'cook-fitted', mhclo, target], cwd=ROOT,
                          stdout=subprocess.DEVNULL).returncode != 0:
            print('part    %-22s FAILED' % name)
            return
        mesh = guid('mesh', relative)
        assets.append((mesh, relative))
        fields = [('slot', slot), ('displayName', label(name)),
                  ('mesh', mesh)]
        if albedo:
            source = diffuse_of(os.path.join(PACK, folder, name,
                                             name + '.mhmat'))
            if source and os.path.exists(source):
                fields.append(('albedo', texture(slot, source)))
        fields += [('tinted', tinted), ('twoSided', two_sided)]
        record('CharacterPartForm', 'part_%s_%s' % (slot, name), fields)

    # The eyeballs first: the base's own, every colour below is theirs.
    part('eyes', 'eyes', 'high-poly', False, False, albedo=False)
    colours = [name[:-6] for name in
               os.listdir(os.path.join(PACK, 'eyes', 'materials'))
               if name.endswith('.mhmat')]
    # Brown first: the colour an appearance gets when it names none.
    for colour in sorted(colours, key=lambda c: (c != 'brown', c)):
        source = diffuse_of(os.path.join(PACK, 'eyes', 'materials',
                                         colour + '.mhmat'))
        record('CharacterMaterialForm', 'eyes_' + colour,
               [('slot', 'eyes'), ('displayName', label(colour)),
                ('albedo', texture('eyes', source))])
    for name in sorted(os.listdir(os.path.join(PACK, 'eyebrows'))):
        part('eyebrows', 'eyebrows', name, True, True)
    for name in sorted(os.listdir(os.path.join(PACK, 'eyelashes'))):
        part('eyelashes', 'eyelashes', name, False, True)
    for name in sorted(os.listdir(os.path.join(PACK, 'hair'))):
        part('hair', 'hair', name, True, True)
    for name in sorted(os.listdir(os.path.join(PACK, 'skins'))):
        words = name.split('_')
        if words[0] not in SKIN_AGES or 'special' in words:
            continue  # the toon skin, the skins with painted underwear
        source = diffuse_of(os.path.join(PACK, 'skins', name,
                                         name + '.mhmat'))
        if not source or not os.path.exists(source):
            continue
        gender = 1.0 if words[2].startswith('male') else 0.0
        record('CharacterMaterialForm', 'skin_' + name,
               [('slot', 'skin'), ('displayName', label(name)),
                ('albedo', texture('skin', source)), ('gender', gender),
                ('age', SKIN_AGES[words[0]]), ('component', words[1])])

    header = '''# True Adventurer — what the morphed body wears of its own.
# GENERATED by tools/scripts/fetch_character_assets.py --cook from the
# MakeHuman system assets (CC0): the eyeballs and their colours, eyebrows,
# eyelashes, hair and skins. The files these records name are NOT in the
# repository (the script makes them); a part or a texture that is missing is
# left out at load, the body is still drawn.

[plugin]
id = "%s"
name = "true-adventurer-character-wear"
dependencies = ["c4a2ac70-0000-4000-8000-000000000000"]

[assets]
''' % guid('plugin', 'wear')
    with open(os.path.join(BASE, 'character-wear.toml'), 'w',
              encoding='utf-8') as file:
        file.write(header)
        for asset, relative in sorted(set(assets), key=lambda a: a[1]):
            file.write('"%s" = "%s"\n' % (asset, relative))
        file.write('\n'.join(records) + '\n')
    print('wear: %d records, %d files' % (len(records), len(set(assets))))


def cook(cooker):
    if not os.path.exists(cooker):
        sys.exit('cooker not found at %s (build it, or pass --cooker)' % cooker)
    out = os.path.join(BASE, 'characters')
    os.makedirs(out, exist_ok=True)
    result = subprocess.run([cooker, 'cook-character', SOURCES, out, RIG],
                            cwd=ROOT)
    print('characters: %s' % ('cooked' if result.returncode == 0 else 'FAILED'))
    if result.returncode == 0:
        fetch_system()
        wear(cooker)
    return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--cook', action='store_true',
                        help='cook the base and the morph packs after')
    parser.add_argument('--cooker',
                        default=os.path.join(ROOT, 'cmake-build-release',
                                             'tools', 'cooker'),
                        help='path to the cooker binary')
    args = parser.parse_args()
    fetch()
    write_sliders()
    if args.cook:
        sys.exit(cook(args.cooker))


if __name__ == '__main__':
    main()
