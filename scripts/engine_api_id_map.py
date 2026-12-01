#!/usr/bin/env python3
"""Writes docs/engine-api-inventory/id-map.json from the inventory tables (Thema 360).

For every old registry id (and every old script/C ABI name the tables list): the
new registry id (the Engine:: path with '.', e.g. "Rendering.DLSS.Upscaling.setMode")
or several when the old row splits (one per upscaling technology...). Saved graphs,
the game template and the step-10 migration read this; one-to-many entries need a
human (or a rule) to pick the target.
"""
import glob, json, re, sys

def expand(p):
    m = re.search(r'\{([^}]*)\}', p)
    if not m:
        return [p]
    return sum((expand(p[:m.start()] + x.strip() + p[m.end():]) for x in m.group(1).split(',')), [])

out = {}
for f in sorted(glob.glob('docs/engine-api-inventory/*.md')):
    for line in open(f, encoding='utf-8'):
        if not line.startswith('|') or line.startswith('|---') or 'Old id' in line:
            continue
        c = [x.strip() for x in line.strip().strip('|').split('|')]
        if len(c) < 6:
            continue
        old, act = c[0].strip('`'), c[5].lower()
        if not old or old.startswith('new:') or old.startswith('n/a'):
            continue
        paths = [p for p in expand(c[2].replace('`', '').split(' ')[0]) if p.startswith('Engine::')]
        entry = out.setdefault(old, {'targets': [], 'action': act.split()[0] if act else ''})
        for p in paths:
            t = p[len('Engine::'):].replace('::', '.')
            if t not in entry['targets']:
                entry['targets'].append(t)
        if act.startswith('remove'):
            entry['action'] = 'remove'

json.dump(dict(sorted(out.items())), open('docs/engine-api-inventory/id-map.json', 'w'), indent=1)
multi = sum(1 for v in out.values() if len(v['targets']) > 1)
none = sum(1 for v in out.values() if not v['targets'] and v['action'] != 'remove')
print(f'{len(out)} old names, {multi} split into several targets, {none} without a target (not removed)')
