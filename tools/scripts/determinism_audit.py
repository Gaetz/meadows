"""Determinism audit of the world-generation code.

Reference: docs/DETERMINISM.md. A generated world is a function of its
seed, whatever compiler, OS or CPU built the binary. This script reads
the generation sources and reports every construct whose result the C++
standard leaves to the implementation:

  math      a transcendental from <cmath> / glm (each libm rounds its own
            way) — call namespace dmath (engine/core/DetMath.hpp)
  random    a standard distribution, engine or shuffle (implementation-
            defined sequences) — use core::Rng / the hash helpers
  hash      std::hash (implementation-defined values)
  unordered a range-for over an unordered container (the library's order)
            — collect the keys, sort, then walk
  sort      std::sort / std::priority_queue whose comparator reads one
            key only: equal keys come out in the library's order — give
            it a total order, or use std::stable_sort on an input whose
            order is itself determined

    python tools/scripts/determinism_audit.py                  # the report
    python tools/scripts/determinism_audit.py --baseline FILE  # + verdict:
        exit 1 on any finding missing from FILE, or any FILE line whose
        finding is gone (a fixed site removes its line)
    python tools/scripts/determinism_audit.py --write-baseline FILE

A finding is "path: kind: the offending text" — no line number, so an
edit elsewhere in the file does not move it. A site that is correct for
a reason the script cannot see (a comparator over a full key, a hash
table only looked up) carries `// det-ok: <reason>` on its line or the
line above; that comment is the review trail.
"""
import argparse
import os
import re
import sys

# The code a generated world is made of. A new generator adds its
# directory here.
SCOPE = [
    'engine/terrain',
    'engine/building',
    'engine/dungeon',
    'engine/rock', 'world/rock',
    'world/terrain',
    'world/building',
    'world/dungeon',
    'engine/render/landscape/VegetationScatter.cpp',
    'engine/render/landscape/CliffDressing.cpp',
    'engine/render/landscape/TreeWood.cpp',
    'engine/render/landscape/TreeGrowth.cpp',
    'engine/render/landscape/GrassSystem.cpp',
    'game/MapBaker.cpp',
]

MATH = ('sin|cos|tan|asin|acos|atan|atan2|sinh|cosh|tanh|asinh|acosh|atanh|'
        'exp|exp2|expm1|log|log2|log10|log1p|pow|hypot|cbrt|erf|erfc|tgamma|lgamma')
RULES = [
    ('math', re.compile(r'\b(?:std|glm)::(?:%s)[fl]?\s*\(' % MATH)),
    ('math', re.compile(r'(?<![\w:.])(?:%s)f\s*\(' % MATH)),
    ('math', re.compile(r'\bglm::(?:angleAxis|rotate|eulerAngles|slerp|yaw|pitch|roll|'
                        r'perspective|orientedAngle|angle)\s*\(')),
    ('random', re.compile(r'\bstd::(?:mt19937(?:_64)?|minstd_rand0?|default_random_engine|'
                          r'random_device|shuffle|random_shuffle|\w+_distribution)\b')),
    ('random', re.compile(r'(?<![\w:.])s?rand\s*\(')),
    ('hash', re.compile(r'\bstd::hash\s*<')),
]
UNORDERED_DECL = re.compile(r'\bstd::unordered_(?:map|set|multimap|multiset)\s*<.*>\s*(\w+)\s*[;{=]')
RANGE_FOR = re.compile(r'\bfor\s*\(.*:\s*(\w+)\s*\)')
SORT = re.compile(r'\bstd::(?:sort|partial_sort|nth_element)\s*\(')
HEAP = re.compile(r'\bstd::priority_queue\s*<')
OK = re.compile(r'//\s*det-ok\b')
COMMENT = re.compile(r'//.*$')


def files_of(root):
    for entry in SCOPE:
        full = os.path.join(root, entry)
        if os.path.isfile(full):
            yield entry
            continue
        for dp, _dn, fn in os.walk(full):
            for name in sorted(fn):
                if name.endswith(('.cpp', '.hpp', '.h', '.inl')):
                    yield os.path.relpath(os.path.join(dp, name), root).replace(os.sep, '/')


def statement(lines, start):
    """The text from line `start` to the ';' that closes its statement."""
    depth = 0
    out = []
    for line in lines[start:start + 40]:
        code = COMMENT.sub('', line)
        out.append(code.strip())
        depth += code.count('(') + code.count('{') - code.count(')') - code.count('}')
        if depth <= 0 and ';' in code:
            break
    return ' '.join(out)


def single_key(text):
    """True when a comparator compares one key and nothing breaks its ties."""
    if '[' not in text or 'return' not in text:
        return False  # no lambda: operator< of the element, judged at its type
    body = text[text.index('return'):]
    return '||' not in body and '==' not in body and 'std::tie' not in body and 'tuple' not in body


def audit(root):
    findings = []
    for rel in files_of(root):
        with open(os.path.join(root, rel), encoding='utf-8', errors='replace') as fh:
            lines = fh.read().splitlines()
        unordered = set()
        for line in lines:
            m = UNORDERED_DECL.search(COMMENT.sub('', line))
            if m:
                unordered.add(m.group(1))
        for i, raw in enumerate(lines):
            if OK.search(raw) or (i > 0 and OK.search(lines[i - 1])):
                continue
            code = COMMENT.sub('', raw)
            for kind, rule in RULES:
                m = rule.search(code)
                if m:
                    findings.append('%s: %s: %s' % (rel, kind, m.group(0).strip(' (')))
            m = RANGE_FOR.search(code)
            if m and m.group(1) in unordered:
                findings.append('%s: unordered: for over %s' % (rel, m.group(1)))
            if SORT.search(code):
                text = statement(lines, i)
                if single_key(text):
                    findings.append('%s: sort: %s' % (rel, re.sub(r'\s+', ' ', text)[:110]))
            if HEAP.search(code) and 'std::pair' not in code and 'Entry' not in code and 'Item' not in code:
                findings.append('%s: sort: %s' % (rel, re.sub(r'\s+', ' ', code.strip())[:110]))
    return sorted(set(findings))


def read_baseline(path):
    out = []
    with open(path, encoding='utf-8') as fh:
        for line in fh:
            line = line.split('#', 1)[0].strip()
            if line:
                out.append(line)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.join(os.path.dirname(__file__), '..', '..'))
    ap.add_argument('--baseline')
    ap.add_argument('--write-baseline')
    args = ap.parse_args()
    findings = audit(os.path.abspath(args.root))
    if args.write_baseline:
        with open(args.write_baseline, 'w', encoding='utf-8', newline='\n') as fh:
            fh.write('# Tolerated determinism findings (tools/scripts/determinism_audit.py).\n'
                     '# One per line; write the reason after a #. Empty is the goal.\n')
            for f in findings:
                fh.write(f + '\n')
        print('wrote %d finding(s) to %s' % (len(findings), args.write_baseline))
        return 0
    for f in findings:
        print(f)
    print('determinism audit: %d finding(s) over %s' % (len(findings), ', '.join(SCOPE)))
    if not args.baseline:
        return 0
    known = set(read_baseline(args.baseline))
    new = [f for f in findings if f not in known]
    stale = [k for k in sorted(known) if k not in findings]
    for f in new:
        print('NEW: ' + f)
    for k in stale:
        print('STALE baseline line (fixed? remove it): ' + k)
    return 1 if (new or stale) else 0


if __name__ == '__main__':
    sys.exit(main())
