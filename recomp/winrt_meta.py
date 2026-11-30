"""Extract WinRT interface metadata (IID, vtable slot order, out-param sizes)
from WinDurango's winrt_x.pdb type dump and generate runtime/winrt_meta.c.

usage: python winrt_meta.py work/winrt_types.txt winrt_iids.json runtime/winrt_meta.c
"""
import json
import re
import sys
import uuid

types_txt, iids_json, out_c = sys.argv[1:4]
lines = open(types_txt, encoding='utf-8', errors='replace').read().split('\n')

# split into records keyed by type index
recs = {}
cur = None
for l in lines:
    m = re.match(r'\s+0x([0-9A-F]+) \| (LF_\w+)(.*)', l)
    if m:
        cur = int(m.group(1), 16)
        recs[cur] = [m.group(2) + m.group(3)]
    elif cur is not None:
        recs[cur].append(l)

PRIM_SIZE = {0x30: 1, 0x68: 1, 0x69: 1, 0x20: 1, 0x10: 1, 0x70: 1, 0x71: 2, 0x11: 2, 0x21: 2, 0x74: 4, 0x75: 4, 0x12: 4, 0x22: 4,
             0x40: 4, 0x41: 8, 0x76: 8, 0x77: 8, 0x13: 8, 0x23: 8, 0x7a: 2, 0x7b: 4}


def type_size(ti):
    if ti < 0x1000:
        mode = (ti >> 8) & 0xf
        if mode:
            return 8
        return PRIM_SIZE.get(ti & 0xff, 8)
    r = recs.get(ti)
    if not r:
        return 8
    head = r[0]
    if head.startswith('LF_POINTER'):
        return 8
    if head.startswith('LF_ENUM'):
        return 4
    if head.startswith('LF_MODIFIER'):
        m = re.search(r'referent = 0x([0-9A-F]+)', ' '.join(r))
        return type_size(int(m.group(1), 16)) if m else 8
    m = re.search(r'sizeof (\d+)', ' '.join(r))
    if m:
        return int(m.group(1))
    return 8


def out_size(ti):
    """size of the object an out-pointer parameter points to, else 0"""
    r = recs.get(ti) if ti >= 0x1000 else None
    if ti < 0x1000:
        return 8 if (ti >> 8) & 0xf and (ti & 0xff) == 0x03 else (PRIM_SIZE.get(ti & 0xff, 8) if (ti >> 8) & 0xf else 0)
    if not r or not r[0].startswith('LF_POINTER'):
        return 0
    m = re.search(r'referent = 0x([0-9A-F]+)', ' '.join(r))
    return type_size(int(m.group(1), 16)) if m else 8


def arglist(ti):
    r = recs.get(ti)
    if not r:
        return []
    return [int(x, 16) for x in re.findall(r'0x([0-9A-F]+)', ' '.join(r[1:]))]


ifaces = {}
outtypes = {}
name_cur = ['']
for ti, r in recs.items():
    head = r[0]
    m = re.match(r"LF_STRUCTURE .*`winrt::impl::abi<winrt::(.+),void>::type`", head)
    if not m:
        continue
    name = m.group(1).replace('::', '.').replace(' ', '')
    name_cur[0] = name
    fl = re.search(r'field list: 0x([0-9A-F]+)', ' '.join(r))
    if not fl:
        continue
    fr = recs.get(int(fl.group(1), 16), [])
    methods = []
    body = '\n'.join(fr)
    for mm in re.finditer(r"LF_ONEMETHOD \[name = `([^`]+)`\]\s+type = 0x([0-9A-F]+), vftable offset = (\d+)", body):
        mname, mt, off = mm.group(1), int(mm.group(2), 16), int(mm.group(3))
        mrec = ' '.join(recs.get(mt, []))
        pl = re.search(r'param list = 0x([0-9A-F]+)', mrec)
        params = arglist(int(pl.group(1), 16)) if pl else []
        outs = [out_size(p) for p in params]
        if params:
            pr = recs.get(params[-1], [''])
            outtypes[(name_cur[0], mname)] = 'void**' if ('void**' in ' '.join(pr) or params[-1] == 0x1787) else ''
        methods.append((off // 8, mname, len(params), outs[-1] if outs else 0))
    if methods and (name not in ifaces or len(methods) > len(ifaces[name])):
        ifaces[name] = sorted(methods)

iids = json.load(open(iids_json))
allnames = set(ifaces) | set(iids)


def guess_out_iface(iface, mname):
    """for void** outs: guess the interface type from the method name"""
    ns = iface.rsplit('.', 1)[0]
    mname = re.sub(r'(Async)\d+$', r'\1', mname)   # overloads: GetSessionsAsync1 -> GetSessionsAsync
    x = mname
    fm = re.match(r'__I(\w+)Factory$', iface.rsplit('.', 1)[1])
    if fm and mname.startswith('CreateInstance'):
        for cand in (ns + '.I' + fm.group(1), ns + '.__I' + fm.group(1) + 'PublicNonVirtuals'):
            if cand in allnames:
                return cand
    sm = re.match(r'I(\w+)Statics\d*$', iface.rsplit('.', 1)[1])
    if sm and mname in ('GetDefault', 'get_Default', 'GetForCurrentView', 'get_Current', 'GetCurrent'):
        for cand in (ns + '.I' + sm.group(1), ns + '.__I' + sm.group(1) + 'PublicNonVirtuals'):
            if cand in allnames:
                return cand
    for p in ('get_', 'Get', 'Create', 'Open', 'Find', 'Lookup', 'Try'):
        if x.startswith(p) and len(x) > len(p):
            x = x[len(p):]
            break
    if x.endswith('Async'):
        # result type: statics GetFor*/Create* return the class itself; else guess from the name
        m2 = re.match(r'I(\w+)Statics$', iface.rsplit('.', 1)[1])
        res = ''
        if m2 and (x.startswith('For') or mname.startswith('Create')):
            for cand in (ns + '.I' + m2.group(1), ns + '.__I' + m2.group(1) + 'PublicNonVirtuals'):
                if cand in allnames:
                    res = cand
        if not res:
            inner = x[:-5]
            res = guess_out_iface(iface, 'Get' + inner) if inner and inner != x else ''
            if res.startswith('async'):
                res = ''
        return 'async:' + (res if res != '*' else '')
    cands = [ns + '.I' + x, ns + '.__I' + x + 'PublicNonVirtuals']
    for n in sorted(allnames):
        if n.startswith(ns + '.I') and n.rsplit('.', 1)[1][1:] == x:
            cands.append(n)
    for c in cands:
        if c in allnames:
            return c
    # a type from a sub-namespace (XboxLiveContext.MultiplayerService -> Multiplayer.__IMultiplayerServicePublicNonVirtuals)
    sub = sorted((n for n in allnames if n.startswith(ns + '.') and '<' not in n and
                  n.rsplit('.', 1)[1] in ('I' + x, '__I' + x + 'PublicNonVirtuals')), key=len)
    if sub:
        return sub[0]
    words = re.findall(r'[A-Z][a-z0-9]*', x)
    for k in range(len(words)):
        suffix = ''.join(words[k:])
        for n in sorted(allnames):
            if n.startswith(ns + '.I') and n.endswith(suffix) and '<' not in n and '.' not in n[len(ns) + 1:]:
                return n
    return ''

# method names whose C++/WinRT projection returns IAsyncAction: their GetResults()
# takes no out parameter, so stubs must not write one
action_types = {ti for ti, r in recs.items() if re.match(r"LF_(STRUCTURE|CLASS) .*`winrt::Windows::Foundation::IAsyncAction`", r[0])}
action_fns = {ti for ti, r in recs.items() if r[0].startswith(('LF_MFUNCTION', 'LF_PROCEDURE')) and
              (lambda m: m and int(m.group(1), 16) in action_types)(re.search(r'return type = 0x([0-9A-F]+)', ' '.join(r)))}
action_names = set()
for ti, r in recs.items():
    if r[0].startswith('LF_FIELDLIST'):
        for mm in re.finditer(r"LF_ONEMETHOD \[name = `([^`]+)`\]\s+type = 0x([0-9A-F]+)", '\n'.join(r)):
            if int(mm.group(2), 16) in action_fns:
                action_names.add(mm.group(1))
print('IAsyncAction-returning methods:', len(action_names), file=sys.stderr)

# merge: Windows SDK metadata (authoritative for Windows.*), WinDurango PDB for Windows.Xbox.*
entries = {}
for name in sorted(set(ifaces) | set(iids)):
    ms = []
    for slot, mn, na, osz in ifaces.get(name, []):
        oi = (guess_out_iface(name, mn) or '*') if osz == 8 and na >= 1 and outtypes.get((name, mn)) == 'void**' else ''
        if oi.startswith('async:') and re.sub(r'(Async)\d+$', r'\1', mn) in action_names:
            oi = 'asynca:'
        ms.append((slot, mn, na, osz, oi))
    entries[name] = (iids.get(name), ms)
if len(sys.argv) > 4:
    wm = json.load(open(sys.argv[4]))
    for name, v in wm.items():
        if name == '__classes__':
            continue
        if name in entries and name.startswith('Windows.Xbox.') and entries[name][1]:
            continue
        entries[name] = (v['iid'], [tuple(m) for m in v['methods']])

# Xbox-only interfaces identified by hand from the game's code
MANUAL = {
    # CoreApplication statics: Full (0) / Constrained (1) resource mode
    'Windows.ApplicationModel.Core.ICoreApplicationResourceAvailability': ('9ff3799e-6e83-468c-a5b0-501ce6bb0fa1', [
        (6, 'get_ResourceAvailability', 1, 4, ''),
        (7, 'add_ResourceAvailabilityChanged', 2, 8, ''),
        (8, 'remove_ResourceAvailabilityChanged', 1, 0, '')]),
}
# Xbox One (Durango) ICoreWindow: trimmed member list.  Derived from the game:
# Run() calls slot 7 for the dispatcher; SetWindow() registers handlers at
# 17 (CharacterReceived), 19 (Closed), 23/25 (KeyDown/KeyUp, same delegate type).
_ev = ['Activated', 'AutomationProviderRequested', 'CharacterReceived', 'Closed', 'InputEnabled', 'KeyDown', 'KeyUp',
       'SizeChanged', 'VisibilityChanged']
_cw = [(6, 'get_Bounds', 1, 16, ''), (7, 'get_Dispatcher', 1, 8, 'Windows.UI.Core.ICoreDispatcher'),
       (8, 'get_IsInputEnabled', 1, 1, ''), (9, 'put_IsInputEnabled', 1, 0, ''), (10, 'get_Visible', 1, 1, ''),
       (11, 'Activate', 0, 0, ''), (12, 'Close', 0, 0, '')]
for k, e in enumerate(_ev):
    _cw += [(13 + 2 * k, 'add_' + e, 2, 8, ''), (14 + 2 * k, 'remove_' + e, 1, 0, '')]
MANUAL['Windows.UI.Core.ICoreWindow'] = (entries['Windows.UI.Core.ICoreWindow'][0], _cw)
entries.update(MANUAL)

with open(out_c, 'w', newline='\n') as f:
    f.write('/* generated by winrt_meta.py (Windows SDK metadata + WinDurango winrt_x.pdb) - interface ABI metadata */\n')
    f.write('#include "winrt.h"\n\n')
    names = sorted(entries)
    for k, name in enumerate(names):
        f.write('static const WMethod m_%d[] = {' % k)
        for slot, mn, na, osz, oi in entries[name][1]:
            f.write('{%d,"%s",%d,%d,"%s"},' % (slot, mn, na, osz, oi))
        f.write('{0}};\n')
    f.write('\nconst WIfaceMeta winrt_meta[] = {\n')
    for k, name in enumerate(names):
        g = entries[name][0]
        gb = uuid.UUID(g).bytes_le if g else bytes(16)
        nm = max([m[0] for m in entries[name][1]] + [5]) + 1
        f.write('{"%s",{%s},%d,%d,m_%d},\n' % (name, ','.join('0x%02x' % b for b in gb), 1 if g else 0, nm, k))
    f.write('{0}};\nconst unsigned winrt_meta_count = %d;\n' % len(names))
    # runtime class -> default interface
    cd = {}
    if len(sys.argv) > 4:
        cd.update(wm.get('__classes__', {}))
    for name in names:
        ns, _, last = name.rpartition('.')
        if last.startswith('I') and len(last) > 1 and last[1].isupper() and '<' not in name:
            cd.setdefault(ns + '.' + last[1:], name)
        if last.startswith('__I') and last.endswith('PublicNonVirtuals'):
            cd[ns + '.' + last[3:-len('PublicNonVirtuals')]] = name
    f.write('const WClassDefault winrt_class_defaults[] = {\n')
    for k in sorted(cd):
        if cd[k] in entries:
            f.write('{"%s","%s"},\n' % (k, cd[k]))
    f.write('{0}};\n')
print('interfaces', len(entries))
