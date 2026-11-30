"""Extract C++ interface vtable layouts (slot -> method name) from an
llvm-pdbutil type dump, following base classes and overload lists.

usage: python pdb_vtables.py types.txt prefix out.json
  prefix: only classes whose name starts with it (e.g. "wdi::")
"""
import json
import re
import sys

lines = open(sys.argv[1], encoding='utf-8', errors='replace').read().split('\n')
prefix = sys.argv[2]
recs = {}
cur = None
for l in lines:
    m = re.match(r'\s+0x([0-9A-F]+) \| (LF_\w+)(.*)', l)
    if m:
        cur = int(m.group(1), 16)
        recs[cur] = [m.group(2) + m.group(3)]
    elif cur is not None:
        recs[cur].append(l)

byname = {}
for ti, r in recs.items():
    m = re.match(r"LF_(?:CLASS|STRUCTURE|INTERFACE) \[size = \d+\] `([^`]+)`", r[0])
    if not m:
        continue
    body = ' '.join(r)
    if 'forward ref' in body:
        continue
    fl = re.search(r'field list: 0x([0-9A-F]+)', body)
    if fl:
        byname.setdefault(m.group(1), int(fl.group(1), 16))


def fieldlist(ti):
    r = recs.get(ti, [])
    items = []
    cur = None
    for l in r[1:]:
        m = re.match(r'\s+- (LF_\w+)(.*)', l)
        if m:
            cur = [m.group(1), m.group(2)]
            items.append(cur)
        elif cur is not None:
            cur[1] += ' ' + l.strip()
    return items


def methodlist(ti):
    out = []
    r = recs.get(ti, [])
    for l in r[1:]:
        m = re.search(r'vftable offset = (\d+)', l)
        if m:
            out.append(int(m.group(1)))
    return out


def name_of(ti):
    r = recs.get(ti)
    if not r:
        return None
    m = re.search(r"`([^`]+)`", r[0])
    return m.group(1) if m else None


cache = {}


def vtable(name):
    if name in cache:
        return cache[name]
    fl = byname.get(name)
    slots = {}
    if fl is None:
        cache[name] = slots
        return slots
    for kind, rest in fieldlist(fl):
        if kind == 'LF_BCLASS':
            m = re.search(r'type = 0x([0-9A-F]+)', rest)
            bn = name_of(int(m.group(1), 16)) if m else None
            if bn:
                slots.update(vtable(bn))
        elif kind == 'LF_ONEMETHOD':
            mn = re.search(r'name = `([^`]+)`', rest)
            vo = re.search(r'vftable offset = (\d+)', rest)
            if mn and vo:
                slots[int(vo.group(1)) // 8] = mn.group(1)
        elif kind == 'LF_METHOD':
            mn = re.search(r'name = `([^`]+)`', rest)
            ol = re.search(r'overload list = 0x([0-9A-F]+)', rest)
            if mn and ol:
                for vo in methodlist(int(ol.group(1), 16)):
                    slots.setdefault(vo // 8, mn.group(1))
    cache[name] = slots
    return slots


out = {}
for name in sorted(byname):
    if name.startswith(prefix):
        v = vtable(name)
        if v:
            out[name] = [[k, v[k]] for k in sorted(v)]
json.dump(out, open(sys.argv[3], 'w'), indent=0)
print('interfaces', len(out))
