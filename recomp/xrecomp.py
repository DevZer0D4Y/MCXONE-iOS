"""Static recompiler: Minecraft.Client.exe (x86-64 PE) -> portable C.

usage: python xrecomp.py <pe> <outdir> <module-id> [--asm] [--only RVA,RVA]
"""
import bisect
import re
import collections
import os
import struct
import sys
import time

import capstone
from capstone import x86

import insn
from pe import PE
from sem import Emitter, Unsupported, OP_REG, OP_IMM, OP_MEM, REGS, COND, base_mnemonic, flag_rw, hx, ALLF

FUNCS_PER_FILE = 600


class Ctx:
    def __init__(self, pe):
        self.pe = pe
        self.base = pe.image_base
        self.texts = [(s.va, s.va + s.vsize) for s in pe.sections if s.executable]
        self.tlo, self.thi = self.texts[0]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True
        self.cache = {}
        # imports
        self.imports = pe.imports()
        self.iat = {slot: i for i, (_, _, slot) in enumerate(self.imports)}
        # relocations
        self.relocs = sorted(pe.relocs())
        self.reloc_set = set(self.relocs)
        # pdata regions
        self.rf = pe.runtime_functions()
        self.owner = {}
        regions = []
        for b, e, u in self.rf:
            p = self.primary(b, e, u)
            regions.append((b, e, p))
        regions.sort()
        self.reg_starts = [r[0] for r in regions]
        self.regions = regions
        self.region_of = collections.defaultdict(list)
        for b, e, p in regions:
            self.region_of[p].append((b, e))
        self.funcs = set()
        self.unsupported = collections.Counter()
        self.unsupported_sites = 0

    def primary(self, b, e, u):
        seen = 0
        while True:
            flags = self.pe.image[u] >> 3
            if not (flags & 4):
                return b
            cnt = self.pe.image[u + 2]
            off = u + 4 + 2 * ((cnt + 1) & ~1)
            b, e, u = struct.unpack_from('<III', self.pe.image, off)
            seen += 1
            if seen > 32:
                return b

    def region_owner(self, a):
        i = bisect.bisect_right(self.reg_starts, a) - 1
        if i >= 0:
            b, e, p = self.regions[i]
            if b <= a < e:
                return p
        return None

    def in_text(self, a):
        return any(lo <= a < hi for lo, hi in self.texts)

    def decode(self, a):
        r = self.cache.get(a)
        if r is None:
            r = next(self.md.disasm(self.pe.image[a:a + 16], a, 1), None)
            self.cache[a] = r
        return r

    # ---- expressions used by Emitter
    def rva_expr(self, rva):
        return '(G + 0x%xull)' % rva

    def imm_expr(self, ins, imm, size):
        if size == 8:
            for r in range(ins.address, ins.address + ins.size):
                if r in self.reloc_set:
                    tgt = imm - self.base
                    if tgt in self.funcs:
                        return '(uint64_t)&f_%x' % tgt
                    return '(G + 0x%xull)' % tgt
        return hx(imm)

    # ---- discovery seeds
    def seed(self):
        F = self.funcs
        for b, e, u in self.rf:
            if self.primary(b, e, u) == b:
                F.add(b)
        if self.pe.entry:
            F.add(self.pe.entry)
        # language-specific exception handlers referenced from unwind info
        for b, e, u in self.rf:
            flags = self.pe.image[u] >> 3
            if flags & 3 and not flags & 4:
                cnt = self.pe.image[u + 2]
                h = self.pe.u32(u + 4 + 2 * ((cnt + 1) & ~1))
                if self.in_text(h):
                    F.add(h)
        for name, ordv, rva, fwd in self.pe.exports():
            if not fwd and self.in_text(rva):
                F.add(rva)
        for r in self.relocs:
            t = self.pe.u64(r) - self.base
            if self.in_text(t):
                F.add(t)
        # leaf functions referenced only through RVA tables (e.g. FH4 unwind
        # maps): 16-byte aligned code after int3 padding, outside any pdata range
        img = self.pe.image
        for lo, hi in self.texts:
            for p in range(lo + 16, hi, 16):
                if img[p - 1] == 0xcc and img[p] != 0xcc and self.region_owner(p) is None and self.decode(p) is not None:
                    F.add(p)
        self.find_resume_points()

    def handler_name(self, h):
        """name of the import or export a language handler RVA leads to"""
        for name, ordv, rva, fwd in self.exports_cache:
            if rva == h:
                return name or ''
        ins = self.decode(h)
        if ins is not None and ins.mnemonic == 'jmp' and ins.operands[0].type == OP_MEM and ins.operands[0].mem.base == x86.X86_REG_RIP:
            slot = h + ins.size + ins.operands[0].mem.disp
            if slot in self.iat:
                return self.imports[self.iat[slot]][1]
        return ''

    def find_resume_points(self):
        """Addresses where control can re-enter the middle of a function:
        C++ catch continuations, SEH __except targets, setjmp return points."""
        self.resume = collections.defaultdict(set)
        self.exports_cache = self.pe.exports()
        img = self.pe.image
        # SEH scope tables (__C_specific_handler)
        for b, e, u in self.rf:
            flags = img[u] >> 3
            if not (flags & 1) or flags & 4:
                continue
            cnt = img[u + 2]
            hp = u + 4 + 2 * ((cnt + 1) & ~1)
            h = self.pe.u32(hp)
            if self.handler_name(h) != '__C_specific_handler':
                continue
            owner = self.primary(b, e, u)
            n = self.pe.u32(hp + 4)
            for k in range(min(n, 256)):
                sb, se, sh, st = struct.unpack_from('<IIII', img, hp + 8 + 16 * k)
                if sh > 1 and self.in_text(sh):
                    self.funcs.add(sh)          # filter / __finally handler
                if st and self.in_text(st):
                    self.resume[owner].add(st)  # __except block
        # catch continuations: `lea reg, [rip+X]` where X is inside another function
        for b, e, u in self.rf:
            for ins in self.md.disasm(img[b:e], b):
                if ins.mnemonic == 'lea' and ins.operands[1].mem.base == x86.X86_REG_RIP:
                    t = ins.address + ins.size + ins.operands[1].mem.disp
                    o = self.region_owner(t)
                    if o is not None and o != t and self.region_owner(ins.address) != o:
                        self.resume[o].add(t)
                elif ins.mnemonic == 'call' and ins.operands[0].type == OP_MEM and ins.operands[0].mem.base == x86.X86_REG_RIP:
                    slot = ins.address + ins.size + ins.operands[0].mem.disp
                    if slot in self.iat and 'setjmp' in self.imports[self.iat[slot]][1]:
                        o = self.region_owner(ins.address)
                        if o is not None:
                            self.resume[o].add(ins.address + ins.size)
        print('resume points', sum(len(v) for v in self.resume.values()), 'in', len(self.resume), 'functions')


class Func:
    def __init__(self, entry):
        self.entry = entry
        self.insns = {}        # addr -> ins
        self.succ = {}         # addr -> list of internal successor addrs
        self.kind = {}         # addr -> extra info for control flow
        self.labels = set()
        self.ft_tail = {}


def jump_table(ctx, fn, ins, order):
    """Recognise MSVC x64 jump tables: mov r32,[rb+ri*4+tbl]; add r,rb; jmp r"""
    reg = ins.operands[0]
    if reg.type != OP_REG:
        return None
    jr = ins.reg_name(reg.reg)
    idx = order.index(ins.address)
    tbl = None
    basereg = None
    for k in range(idx - 1, max(-1, idx - 10), -1):
        p = fn.insns[order[k]]
        mn = base_mnemonic(p.mnemonic)
        ops = p.operands
        if mn == 'add' and len(ops) == 2 and ops[0].type == OP_REG and p.reg_name(ops[0].reg) == jr and ops[1].type == OP_REG:
            basereg = p.reg_name(ops[1].reg)
        elif mn in ('mov', 'movsxd') and len(ops) == 2 and ops[0].type == OP_REG and ops[1].type == OP_MEM and basereg:
            dst = REGS.get(p.reg_name(ops[0].reg))
            if dst and dst[1] == REGS[jr][1]:
                mem = ops[1].mem
                if mem.base and mem.scale == 4 and mem.index:
                    tbl = mem.disp
                break
    if tbl is None or not (0 < tbl < len(ctx.pe.image)):
        return None
    region = ctx.region_of.get(fn.entry)
    targets = []
    for k in range(4096):
        if tbl + 4 * k + 4 > len(ctx.pe.image):
            break
        v = ctx.pe.u32(tbl + 4 * k)
        ok = False
        if region:
            ok = any(b <= v < e for b, e in region)
        else:
            ok = fn.entry <= v < fn.entry + 0x4000 and ctx.in_text(v)
        if not ok:
            break
        targets.append(v)
    return targets or None


def discover(ctx, entry):
    fn = Func(entry)
    region = ctx.region_of.get(entry)

    def internal(t):
        if t == entry:
            return True
        if region:
            return any(b <= t < e for b, e in region)
        return t not in ctx.funcs

    work = [entry] + sorted(ctx.resume.get(entry, ()))
    fn.labels |= set(ctx.resume.get(entry, ()))
    pending_tables = []
    while work:
        a = work.pop()
        while a not in fn.insns:
            ins = ctx.decode(a)
            if ins is None:
                fn.insns[a] = None
                fn.succ[a] = []
                fn.kind[a] = ('bad',)
                break
            fn.insns[a] = ins
            m = base_mnemonic(ins.mnemonic)
            nxt = a + ins.size
            ops = ins.operands
            if m == 'ret' or m == 'retf':
                fn.succ[a] = []
                fn.kind[a] = ('ret', ops[0].imm if ops else 0)
                break
            if m in ('int3', 'ud2', 'hlt'):
                fn.succ[a] = []
                fn.kind[a] = ('trap',)
                break
            if m == 'jmp':
                if ops[0].type == OP_IMM:
                    t = ops[0].imm
                    if internal(t):
                        fn.succ[a] = [t]
                        fn.kind[a] = ('jmp', t)
                        fn.labels.add(t)
                        work.append(t)
                    else:
                        ctx.funcs.add(t)
                        fn.succ[a] = []
                        fn.kind[a] = ('tail', t)
                else:
                    fn.succ[a] = []
                    fn.kind[a] = ('ijmp',)
                    pending_tables.append(a)
                break
            if m.startswith('j') or m in ('loop', 'loope', 'loopne'):
                t = ops[0].imm
                if internal(t):
                    fn.succ[a] = [t, nxt]
                    fn.kind[a] = ('jcc', t)
                    fn.labels.add(t)
                    work.append(t)
                else:
                    ctx.funcs.add(t)
                    fn.succ[a] = [nxt]
                    fn.kind[a] = ('jcc_tail', t)
            elif m == 'call':
                if ops[0].type == OP_IMM:
                    ctx.funcs.add(ops[0].imm)
                fn.succ[a] = [nxt]
            else:
                if m == 'lea' and ops[1].mem.base == x86.X86_REG_RIP:
                    t = nxt + ops[1].mem.disp
                    if ctx.in_text(t) and ctx.decode(t) is not None and (ctx.region_owner(t) in (t, None) or t in ctx.funcs):
                        ctx.funcs.add(t)
                fn.succ[a] = [nxt]
            # fall through into another function?
            if not internal(nxt) and (nxt in ctx.funcs or region):
                ctx.funcs.add(nxt)
                fn.succ[a] = [x for x in fn.succ[a] if x != nxt]
                fn.ft_tail[a] = nxt
                break
            a = nxt
        if not work and pending_tables:
            order = sorted(k for k in fn.insns if fn.insns[k] is not None)
            for a in pending_tables:
                tg = jump_table(ctx, fn, fn.insns[a], order)
                if tg:
                    fn.kind[a] = ('switch', sorted(set(tg)))
                    fn.succ[a] = sorted(set(tg))
                    for t in tg:
                        fn.labels.add(t)
                        work.append(t)
            pending_tables = []
    return fn


def liveness(fn):
    order = sorted(fn.insns)
    rw = {}
    for a in order:
        ins = fn.insns[a]
        rw[a] = flag_rw(ins) if ins is not None else (set(), set())
    live_in = {a: frozenset() for a in order}
    live_out = {a: frozenset() for a in order}
    changed = True
    while changed:
        changed = False
        for a in reversed(order):
            lo = set()
            for s in fn.succ.get(a, []):
                lo |= live_in.get(s, frozenset())
            r, w = rw[a]
            li = frozenset(r | (lo - w))
            lo = frozenset(lo)
            if li != live_in[a] or lo != live_out[a]:
                live_in[a] = li
                live_out[a] = lo
                changed = True
    return live_out


def cond_of(m):
    if m in ('loop', 'loope', 'loopne', 'jrcxz', 'jecxz'):
        return None
    return COND[m[1:]][0]


def emit_func(ctx, fn, asm=False, count_idx=None):
    order = sorted(a for a in fn.insns)
    live = liveness(fn)
    cnt = ' XR_COUNT(%d);' % count_idx if count_idx is not None else ''
    out = ['void f_%x(Ctx *c) {' % fn.entry, '  uint8_t cf = 0, zf = 0, sf = 0, of = 0, pf = 0; (void)cf; (void)zf; (void)sf; (void)of; (void)pf;' + cnt]
    pos = {a: i for i, a in enumerate(order)}
    labels = set(fn.labels)
    # fallthrough gaps need labels
    for i, a in enumerate(order):
        for s in fn.succ.get(a, []):
            if s == a + (fn.insns[a].size if fn.insns[a] else 0) and (i + 1 >= len(order) or order[i + 1] != s):
                labels.add(s)
    if fn.entry in labels and order[0] != fn.entry:
        pass
    # entry must be first emitted: jump to it
    resume = sorted(t for t in ctx.resume.get(fn.entry, ()) if fn.insns.get(t) is not None)
    if resume:
        labels |= set(resume)
        cases = ' '.join('case 0x%x: goto L_%x;' % (t, t) for t in resume)
        out.append('  XrEhFrame xf; xf.prev = c->ehtop; xf.base = &G; xf.rsp = R4; xf.entry_rva = 0x%x; c->ehtop = &xf; /* XR_EHFRAME */' % fn.entry)
        out.append('  if (XR_SETJMP(xf.jb)) { RELOAD; switch (c->resume_rva) { %s } XR_FAULT("bad resume target"); }' % cases)
    if order[0] != fn.entry:
        out.append('  goto L_%x;' % fn.entry)
        labels.add(fn.entry)
    for i, a in enumerate(order):
        ins = fn.insns[a]
        if a in labels:
            out.append('L_%x:;' % a)
        if ins is None:
            out.append('  XR_FAULT("bad decode @%x");' % a)
            continue
        if asm:
            out.append('  /* %x: %s %s */' % (a, ins.mnemonic, ins.op_str.replace('*/', '* /')))
        m = base_mnemonic(ins.mnemonic)
        k = fn.kind.get(a)
        nxt = a + ins.size
        ops = ins.operands
        lines = []
        try:
            if k and k[0] == 'ret':
                lines.append('XR_RET(%d);' % (8 + k[1]))
            elif k and k[0] == 'trap':
                lines.append('XR_FAULT("%s @%x");' % (m, a))
            elif k and k[0] == 'jmp':
                lines.append('goto L_%x;' % k[1])
            elif k and k[0] == 'tail':
                lines.append('XR_TAIL(f_%x);' % k[1])
            elif k and k[0] in ('ijmp', 'switch'):
                op = ops[0]
                if op.type == OP_MEM and op.mem.base == x86.X86_REG_RIP and (nxt + op.mem.disp) in ctx.iat:
                    lines.append('XR_TAIL(XI(%d));' % ctx.iat[nxt + op.mem.disp])
                else:
                    em = Emitter(ctx, ins, set())
                    v = em.rd(op, 8)
                    if k[0] == 'switch':
                        cases = ' '.join('case 0x%x: goto L_%x;' % (t, t) for t in k[1])
                        lines.append('{ uint64_t t = %s; switch (t - G) { %s default: XR_TAILV(t); } }' % (v, cases))
                    else:
                        lines.append('{ uint64_t t = %s; XR_TAILV(t); }' % v)
            elif m == 'call':
                op = ops[0]
                if op.type == OP_IMM:
                    lines.append('CALL(f_%x, 0x%x);' % (op.imm, nxt))
                elif op.type == OP_MEM and op.mem.base == x86.X86_REG_RIP and (nxt + op.mem.disp) in ctx.iat:
                    lines.append('CALL(XI(%d), 0x%x);' % (ctx.iat[nxt + op.mem.disp], nxt))
                else:
                    em = Emitter(ctx, ins, set())
                    lines.append('{ uint64_t t = %s; CALLV(t, 0x%x); }' % (em.rd(op, 8), nxt))
            elif k and k[0] in ('jcc', 'jcc_tail'):
                t = k[1]
                if m in ('loop', 'loope', 'loopne'):
                    cnd = '--R1 != 0' + {'loop': '', 'loope': ' && zf', 'loopne': ' && !zf'}[m]
                elif m in ('jrcxz', 'jecxz'):
                    cnd = 'R1 == 0' if m == 'jrcxz' else '(uint32_t)R1 == 0'
                else:
                    cnd = cond_of(m)
                if k[0] == 'jcc':
                    lines.append('if (%s) goto L_%x;' % (cnd, t))
                else:
                    lines.append('if (%s) XR_TAIL(f_%x);' % (cnd, t))
            else:
                em = Emitter(ctx, ins, live[a])
                if m == 'lea' and ops[1].mem.base == x86.X86_REG_RIP and (nxt + ops[1].mem.disp) in ctx.funcs:
                    lines.append(em.wr(ops[0], '(uint64_t)&f_%x' % (nxt + ops[1].mem.disp)))
                else:
                    lines += insn.translate(em)
        except Unsupported as e:
            ctx.unsupported[str(e)] += 1
            ctx.unsupported_sites += 1
            lines = ['XR_UNIMPL(0x%x, "%s %s");' % (a, ins.mnemonic, ins.op_str)]
        except Exception as e:  # translator bug: keep going, record
            ctx.unsupported['ERR %s %s' % (m, type(e).__name__)] += 1
            ctx.unsupported_sites += 1
            lines = ['XR_UNIMPL(0x%x, "%s %s");' % (a, ins.mnemonic, ins.op_str)]
        for l in lines:
            out.append('  ' + l)
        # fallthrough handling
        if a in fn.ft_tail:
            out.append('  XR_TAIL(f_%x);' % fn.ft_tail[a])
            continue
        if k and k[0] in ('ret', 'trap', 'jmp', 'tail', 'ijmp', 'switch'):
            continue
        if ins is not None and nxt in fn.insns:
            if i + 1 >= len(order) or order[i + 1] != nxt:
                out.append('  goto L_%x;' % nxt)
        elif nxt not in fn.insns:
            out.append('  XR_FAULT("fell off @%x");' % nxt)
    out.append('}')
    return finish_func(out)


REG_RE = re.compile(r'\bR(\d+)\b')
XMM_RE = re.compile(r'\bX\((\d+)\)')


def finish_func(out):
    body = '\n'.join(out[2:-1])
    gr = sorted({int(x) for x in REG_RE.findall(body)} | {4})
    xr = sorted({int(x) for x in XMM_RE.findall(body)})
    if 'XR_VZERO' in body:
        vz = ' '.join(('X(%d).q[2] = 0; X(%d).q[3] = 0;' % (i, i)) if i in xr else ('c->x[%d].q[2] = 0; c->x[%d].q[3] = 0;' % (i, i)) for i in range(16))
        va = ' '.join(('memset(&X(%d), 0, 32);' % i) if i in xr else ('memset(&c->x[%d], 0, 32);' % i) for i in range(16))
        body = body.replace('XR_VZEROUPPER;', vz).replace('XR_VZEROALL;', va)
    spill = ' '.join(['c->r[%d] = r%d;' % (i, i) for i in gr] + ['c->x[%d] = x%d;' % (i, i) for i in xr])
    reload = ' '.join(['r%d = c->r[%d];' % (i, i) for i in gr] + ['x%d = c->x[%d];' % (i, i) for i in xr])
    decl = ['  uint64_t r%d = c->r[%d];' % (i, i) for i in gr] + ['  XMM x%d = c->x[%d];' % (i, i) for i in xr]
    ex = 'c->ehtop = xf.prev' if 'XR_EHFRAME' in body else '(void)0'
    return (['#define SPILL do { %s } while (0)' % spill, '#define RELOAD do { %s } while (0)' % reload, '#define XR_EXIT %s' % ex, out[0]] + decl +
            [out[1], body, out[-1], '#undef SPILL', '#undef RELOAD', '#undef XR_EXIT'])


def main():
    exe, outdir, mod = sys.argv[1], sys.argv[2], sys.argv[3]
    asm = '--asm' in sys.argv
    fncount = '--fncount' in sys.argv
    only = None
    if '--only' in sys.argv:
        only = [int(x, 16) for x in sys.argv[sys.argv.index('--only') + 1].split(',')]
    t0 = time.time()
    pe = PE(exe)
    ctx = Ctx(pe)
    ctx.seed()
    print('seed functions', len(ctx.funcs))
    funcs = {}
    todo = sorted(ctx.funcs) if not only else list(only)
    while todo:
        for e in todo:
            if e not in funcs:
                funcs[e] = discover(ctx, e)
        todo = sorted(f for f in ctx.funcs if f not in funcs) if not only else []
        print('functions', len(funcs), 'pending', len(todo), '%.1fs' % (time.time() - t0))
    os.makedirs(outdir, exist_ok=True)
    names = sorted(funcs)
    P = 'f%s_' % mod
    ren = re.compile(r'\bf_([0-9a-f]+)\b')
    fix = lambda t: ren.sub(lambda m_: P + m_.group(1), t)
    with open(os.path.join(outdir, 'xr_%s_funcs.h' % mod), 'w') as f:
        f.write('#pragma once\n#include "xr.h"\n#define G xr_g_%s\n#define XI(n) xr_imp_%s[n]\n' % (mod, mod))
        f.write('extern uint64_t xr_g_%s;\nextern xr_fn xr_imp_%s[];\nextern uint32_t xr_cnt_%s[];\n#define XR_COUNT(i) (xr_cnt_%s[i]++)\n' % (mod, mod, mod, mod))
        for e in names:
            f.write('void %s%x(Ctx *c);\n' % (P, e))
    with open(os.path.join(outdir, 'xr_%s_module.c' % mod), 'w') as f:
        f.write('#include "xr_%s_funcs.h"\n' % mod)
        f.write('uint64_t xr_g_%s;\nxr_fn xr_imp_%s[%d];\nuint32_t xr_cnt_%s[%d];\n' % (mod, mod, max(1, len(ctx.imports)), mod, len(names)))
        f.write('static const XrFunc functab[] = {\n')
        for e in names:
            f.write('{0x%x, %s%x},\n' % (e, P, e))
        f.write('};\nstatic const XrImport imports[] = {\n')
        for d, sname, slot in ctx.imports:
            f.write('{"%s", "%s", 0x%x},\n' % (d, sname, slot))
        f.write('{0}};\n')
        f.write('const XrModule xr_module_%s = { "%s", "%s", functab, %d, imports, %d, &xr_g_%s, xr_imp_%s, xr_cnt_%s };\n' % (
            mod, mod, os.path.basename(exe), len(names), len(ctx.imports), mod, mod, mod))
    names_idx = {e: i for i, e in enumerate(names)}
    nfile = 0
    ninsn = 0
    for i in range(0, len(names), FUNCS_PER_FILE):
        chunk = names[i:i + FUNCS_PER_FILE]
        with open(os.path.join(outdir, 'xr_%s_%04d.c' % (mod, nfile)), 'w') as f:
            f.write('#include "xr_%s_funcs.h"\n' % mod)
            for e in chunk:
                fn = funcs[e]
                ninsn += len(fn.insns)
                f.write(fix('\n'.join(emit_func(ctx, fn, asm, names_idx[e] if fncount else None))))
                f.write('\n\n')
        nfile += 1
    print('files', nfile, 'insns emitted', ninsn, 'unsupported sites', ctx.unsupported_sites, '%.1fs' % (time.time() - t0))
    with open(os.path.join(outdir, 'unsupported.txt'), 'w') as f:
        for k, v in ctx.unsupported.most_common():
            f.write('%7d %s\n' % (v, k))
    for k, v in ctx.unsupported.most_common(40):
        print('%7d %s' % (v, k))


if __name__ == '__main__':
    main()
