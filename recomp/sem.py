"""x86-64 instruction semantics -> C source.

Each handler returns a list of C statements.  Flags are kept in per-function
locals (cf, zf, sf, of, pf); a flag is only computed when the liveness pass in
xrecomp.py says a later instruction can read it (`live`).
"""
from capstone import x86

OP_REG, OP_IMM, OP_MEM = x86.X86_OP_REG, x86.X86_OP_IMM, x86.X86_OP_MEM

GPR64 = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi'] + ['r%d' % i for i in range(8, 16)]
REGS = {}
for i, n in enumerate(GPR64):
    REGS[n] = ('g', i, 8, False)
for i, n in enumerate(['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']):
    REGS[n] = ('g', i, 4, False)
for i, n in enumerate(['ax', 'cx', 'dx', 'bx', 'sp', 'bp', 'si', 'di']):
    REGS[n] = ('g', i, 2, False)
for i, n in enumerate(['al', 'cl', 'dl', 'bl', 'spl', 'bpl', 'sil', 'dil']):
    REGS[n] = ('g', i, 1, False)
for i, n in enumerate(['ah', 'ch', 'dh', 'bh']):
    REGS[n] = ('g', i, 1, True)
for i in range(8, 16):
    REGS['r%dd' % i] = ('g', i, 4, False)
    REGS['r%dw' % i] = ('g', i, 2, False)
    REGS['r%db' % i] = ('g', i, 1, False)
for i in range(8):
    REGS['mm%d' % i] = ('m', i, 8, False)
for i in range(16):
    REGS['xmm%d' % i] = ('x', i, 16, False)
    REGS['ymm%d' % i] = ('x', i, 32, False)

UT = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}
ST = {1: 'int8_t', 2: 'int16_t', 4: 'int32_t', 8: 'int64_t'}
BITS = {1: 8, 2: 16, 4: 32, 8: 64}
MASK = {1: 0xff, 2: 0xffff, 4: 0xffffffff, 8: 0xffffffffffffffff}

ALLF = frozenset('czsop')

COND = {
    'o': ('of', 'o'), 'no': ('!of', 'o'),
    'b': ('cf', 'c'), 'c': ('cf', 'c'), 'nae': ('cf', 'c'),
    'ae': ('!cf', 'c'), 'nb': ('!cf', 'c'), 'nc': ('!cf', 'c'),
    'e': ('zf', 'z'), 'z': ('zf', 'z'), 'ne': ('!zf', 'z'), 'nz': ('!zf', 'z'),
    'be': ('(cf|zf)', 'cz'), 'na': ('(cf|zf)', 'cz'),
    'a': ('!(cf|zf)', 'cz'), 'nbe': ('!(cf|zf)', 'cz'),
    's': ('sf', 's'), 'ns': ('!sf', 's'),
    'p': ('pf', 'p'), 'pe': ('pf', 'p'), 'np': ('!pf', 'p'), 'po': ('!pf', 'p'),
    'l': ('(sf!=of)', 'so'), 'nge': ('(sf!=of)', 'so'),
    'ge': ('(sf==of)', 'so'), 'nl': ('(sf==of)', 'so'),
    'le': ('(zf|(sf!=of))', 'zso'), 'ng': ('(zf|(sf!=of))', 'zso'),
    'g': ('(!zf&&(sf==of))', 'zso'), 'nle': ('(!zf&&(sf==of))', 'zso'),
}


class Unsupported(Exception):
    pass


def hx(v):
    return '0x%xull' % (v & 0xffffffffffffffff)


class Emitter:
    """Per-instruction context: operand access helpers."""

    def __init__(self, ctx, ins, live):
        self.ctx = ctx          # translation context (image base, reloc set, functions, imports)
        self.ins = ins
        self.live = live        # set of flag letters live after this instruction
        self.ops = list(ins.operands)
        self.next = ins.address + ins.size

    # ---- addresses -----------------------------------------------------
    def stk(self, op):
        """'S' for rsp-based (thread-private stack) accesses: plain LS/SS forms instead of ordered L/S"""
        m = op.mem
        return 'S' if m.base == x86.X86_REG_RSP and not m.segment else ''

    def addr(self, op):
        m = op.mem
        parts = []
        if m.base == x86.X86_REG_RIP:
            tgt = self.next + m.disp
            return self.ctx.rva_expr(tgt)
        if m.base:
            parts.append(self.greg64(m.base))
        if m.index:
            ix = self.greg64(m.index)
            parts.append(ix if m.scale == 1 else '%s*%d' % (ix, m.scale))
        if m.disp:
            parts.append(hx(m.disp))
        seg = self.ins.reg_name(m.segment) if m.segment else None
        if seg == 'gs':
            parts.append('c->gs')
        elif seg == 'fs':
            parts.append('c->fs')
        if not parts:
            return '0ull'
        e = ' + '.join(parts)
        return '(uint64_t)(%s)' % e

    def greg64(self, regid):
        name = self.ins.reg_name(regid)
        k, i, sz, hi = REGS[name]
        if sz == 8:
            return 'R%d' % i
        if sz == 4:  # 32-bit address size (rare: addr32 prefix)
            return '(uint64_t)(uint32_t)R%d' % i
        raise Unsupported('addr reg ' + name)

    def reg(self, op):
        return REGS[self.ins.reg_name(op.reg)]

    # ---- integer operand read / write ---------------------------------
    def rd(self, op, size=None):
        size = size or op.size
        if op.type == OP_REG:
            k, i, sz, hi = self.reg(op)
            if k != 'g':
                raise Unsupported('gpr read of xmm')
            if hi:
                return '(uint8_t)(R%d>>8)' % i
            if sz == 8:
                return 'R%d' % i
            return '(%s)R%d' % (UT[sz], i)
        if op.type == OP_IMM:
            return hx(op.imm & MASK[size]) if size else hx(op.imm)
        if op.type == OP_MEM:
            return 'L%s%d(%s)' % (self.stk(op), BITS[size], self.addr(op))
        raise Unsupported('operand type')

    def wr(self, op, val, size=None):
        size = size or op.size
        if op.type == OP_REG:
            k, i, sz, hi = self.reg(op)
            if hi:
                return 'R%d = (R%d & ~0xff00ull) | ((uint64_t)(uint8_t)(%s) << 8);' % (i, i, val)
            if sz == 8:
                return 'R%d = (uint64_t)(%s);' % (i, val)
            if sz == 4:
                return 'R%d = (uint32_t)(%s);' % (i, val)
            if sz == 2:
                return 'R%d = (R%d & ~0xffffull) | (uint16_t)(%s);' % (i, i, val)
            return 'R%d = (R%d & ~0xffull) | (uint8_t)(%s);' % (i, i, val)
        if op.type == OP_MEM:
            return 'S%s%d(%s, %s);' % (self.stk(op), BITS[size], self.addr(op), val)
        raise Unsupported('write to imm')

    # ---- flags ---------------------------------------------------------
    def fl_logic(self, r, size, live=None):
        live = self.live if live is None else live
        out = []
        b = BITS[size]
        if 'c' in live: out.append('cf = 0;')
        if 'o' in live: out.append('of = 0;')
        if 'z' in live: out.append('zf = (%s)%s == 0;' % (UT[size], r))
        if 's' in live: out.append('sf = (%s)%s >> %d;' % (UT[size], r, b - 1))
        if 'p' in live: out.append('pf = PARITY(%s);' % r)
        return out

    def fl_add(self, a, b_, r, size, carry=None, live=None):
        live = self.live if live is None else live
        out = []
        b = BITS[size]
        t = UT[size]
        if 'c' in live:
            if carry is None:
                out.append('cf = (%s)%s < (%s)%s;' % (t, r, t, a))
            else:
                out.append('cf = %s ? ((%s)%s <= (%s)%s) : ((%s)%s < (%s)%s);' % (carry, t, r, t, a, t, r, t, a))
        if 'o' in live:
            out.append('of = (%s)((~(%s ^ %s)) & (%s ^ %s)) >> %d;' % (t, a, b_, a, r, b - 1))
        out += self.fl_zsp(r, size, live)
        return out

    def fl_sub(self, a, b_, r, size, borrow=None, live=None):
        live = self.live if live is None else live
        out = []
        b = BITS[size]
        t = UT[size]
        if 'c' in live:
            if borrow is None:
                out.append('cf = (%s)%s < (%s)%s;' % (t, a, t, b_))
            else:
                out.append('cf = %s ? ((%s)%s <= (%s)%s) : ((%s)%s < (%s)%s);' % (borrow, t, a, t, b_, t, a, t, b_))
        if 'o' in live:
            out.append('of = (%s)((%s ^ %s) & (%s ^ %s)) >> %d;' % (t, a, b_, a, r, b - 1))
        out += self.fl_zsp(r, size, live)
        return out

    def fl_zsp(self, r, size, live=None):
        live = self.live if live is None else live
        out = []
        if 'z' in live: out.append('zf = (%s)%s == 0;' % (UT[size], r))
        if 's' in live: out.append('sf = (%s)%s >> %d;' % (UT[size], r, BITS[size] - 1))
        if 'p' in live: out.append('pf = PARITY(%s);' % r)
        return out


# ---------------------------------------------------------------------------
# Flag read/write sets used by liveness
# ---------------------------------------------------------------------------
def base_mnemonic(m):
    for p in ('lock ', 'rep ', 'repe ', 'repne ', 'repz ', 'repnz ', 'bnd ', 'notrack ', 'xacquire ', 'xrelease '):
        if m.startswith(p):
            m = m[len(p):]
    return m


FULL_WRITERS = set('pcmpistri pcmpestri pcmpistrm pcmpestrm vpcmpistri vpcmpestri vpcmpistrm vpcmpestrm '
                   'add sub cmp neg adc sbb and or xor test imul mul div idiv xadd cmpxchg '
                   'comiss ucomiss vcomiss vucomiss comisd ucomisd vcomisd vucomisd sahf popfq '
                   'scasb scasw scasd scasq cmpsb cmpsw cmpsd cmpsq popcnt lzcnt tzcnt bsf bsr '
                   'ptest vptest andn blsr blsi blsmsk bzhi'.split())


def flag_rw(ins):
    """returns (reads, writes) as sets of flag letters"""
    m = base_mnemonic(ins.mnemonic)
    if m.startswith('j') and m not in ('jmp', 'jrcxz', 'jecxz'):
        c = COND.get(m[1:])
        return (set(c[1]) if c else set(ALLF)), set()
    if m.startswith('set') and m[3:] in COND:
        return set(COND[m[3:]][1]), set()
    if m.startswith('cmov') and m[4:] in COND:
        return set(COND[m[4:]][1]), set()
    if m in ('adc', 'sbb', 'rcl', 'rcr'):
        return {'c'}, set(ALLF) if m in ('adc', 'sbb') else {'c', 'o'}
    if m in ('lahf', 'pushfq', 'pushf'):
        return set(ALLF), set()
    if m in ('loope', 'loopne'):
        return {'z'}, set()
    if m == 'cmc':
        return {'c'}, {'c'}
    if m in ('clc', 'stc'):
        return set(), {'c'}
    if m in ('inc', 'dec'):
        return set(), set('zsop')
    if m in ('bt', 'bts', 'btr', 'btc'):
        return set(), {'c'}
    if m in FULL_WRITERS:
        return set(), set(ALLF)
    if m in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror'):
        if len(ins.operands) > 1 and ins.operands[1].type == OP_REG:
            return set(ALLF), set(ALLF)  # count may be zero: flags preserved
        if len(ins.operands) > 1 and ins.operands[1].type == OP_IMM and (ins.operands[1].imm & 0x3f) == 0:
            return set(), set()
        return set(), (set(ALLF) if m in ('shl', 'sal', 'shr', 'sar') else {'c', 'o'})
    if m in ('shld', 'shrd'):
        return set(ALLF), set(ALLF)
    if m == 'call':
        return set(), set(ALLF)
    return set(), set()
