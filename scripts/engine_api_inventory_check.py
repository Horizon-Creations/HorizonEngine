#!/usr/bin/env python3
"""Checks docs/engine-api-inventory (Thema 360) against the registry.

1. Every registry id in src/HE_Scene/src/EngineApi.cpp is a table row (env.* X-macro
   rows are inventoried in macro form and skipped).
2. Every "merge"/"moved" row points at an Engine:: path that some surviving row
   defines, or at a path inside its own module (a merge that defines the function).
Exit code 1 when either check finds something.
"""
import glob, re, sys

DOCS = 'docs/engine-api-inventory/*.md'

def expand(p):
    m = re.search(r'\{([^}]*)\}', p)
    if not m:
        return [p]
    return sum((expand(p[:m.start()] + x.strip() + p[m.end():]) for x in m.group(1).split(',')), [])

def rows():
    for f in sorted(glob.glob(DOCS)):
        for line in open(f, encoding='utf-8'):
            if not line.startswith('|') or line.startswith('|---') or 'Old id' in line:
                continue
            c = [x.strip() for x in line.strip().strip('|').split('|')]
            if len(c) >= 6:
                yield f.split('/')[-1], c

ids = set(re.findall(r't\.push_back\(\{ *"([^"]+)"', open('src/HE_Scene/src/EngineApi.cpp', encoding='utf-8').read()))
cells, surv, merges = set(), set(), []
for f, c in rows():
    cells.add(c[0].strip('`'))
    act = c[5].lower()
    paths = [p for p in expand(c[2].replace('`', '').split(' ')[0]) if p.startswith('Engine::')]
    if act.startswith(('merge', 'moved')):
        merges += [(f, c[0], p) for p in paths]
    elif not act.startswith('remove'):
        surv.update(paths)

missing = sorted(i for i in ids if i not in cells and not i.startswith('env.') and not i[:1].isupper())   # upper case = a new public row
dangling = sorted({m for m in merges if m[2] not in surv and m[2].split('::')[1] + '.md' != m[0]})
for i in missing:
    print('not inventoried:', i)
for f, old, p in dangling:
    print(f'no survivor for {p} ({f}: {old})')
print(f'{len(ids)} registry ids, {len(missing)} not inventoried; {len(merges)} merge/moved rows, {len(dangling)} dangling')
sys.exit(1 if missing or dangling else 0)
