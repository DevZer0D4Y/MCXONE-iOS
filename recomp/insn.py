"""Instruction handlers (non control-flow).  translate(em) -> list[str]"""
from sem import (Emitter, Unsupported, OP_REG, OP_IMM, OP_MEM, REGS, UT, ST, BITS, MASK,
                 COND, hx, base_mnemonic)

H = {}


def h(*names):
    def d(f):
        for n in names:
            H[n] = f
        return f
    return d


def translate(em):
    m = base_mnemonic(em.ins.mnemonic)
    import mmx
    if mmx.uses_mmx(em):
        return mmx.translate(em, m)
    f = H.get(m)
    if f is None:
        raise Unsupported(m)
    return f(em, m)


def locked(em):
    return em.ins.mnemonic.startswith('lock ')


# ---------------------------------------------------------------- moves
@h('mov', 'movabs')
def _mov(em, m):
    d, s = em.ops
    if d.type == OP_REG and em.reg(d)[0] == 'x' or s.type == OP_REG and em.reg(s)[0] == 'x':
        raise Unsupported('mov xmm')
    if s.type == OP_IMM:
        v = em.ctx.imm_expr(em.ins, s.imm & MASK[d.size], d.size)
    else:
        v = em.rd(s, d.size)
    return [em.wr(d, v)]


@h('movzx')
def _movzx(em, m):
    d, s = em.ops
    return [em.wr(d, em.rd(s))]


@h('movsx', 'movsxd')
def _movsx(em, m):
    d, s = em.ops
    return [em.wr(d, '(%s)(%s)(%s)' % (UT[d.size], ST[s.size], em.rd(s)))]


@h('lea')
def _lea(em, m):
    d, s = em.ops
    a = em.addr(s)
    if s.mem.base == 263:  # placeholder: rip handled in addr()
        pass
    return [em.wr(d, a)]


@h('cdqe')
def _cdqe(em, m): return ['R0 = (uint64_t)(int64_t)(int32_t)R0;']


@h('cwde')
def _cwde(em, m): return ['R0 = (uint32_t)(int32_t)(int16_t)R0;']


@h('cbw')
def _cbw(em, m): return ['R0 = (R0 & ~0xffffull) | (uint16_t)(int16_t)(int8_t)R0;']


@h('cdq')
def _cdq(em, m): return ['R2 = (uint32_t)((int32_t)R0 >> 31);']


@h('cqo')
def _cqo(em, m): return ['R2 = (uint64_t)((int64_t)R0 >> 63);']


@h('cwd')
def _cwd(em, m): return ['R2 = (R2 & ~0xffffull) | (uint16_t)((int16_t)R0 >> 15);']


@h('xchg')
def _xchg(em, m):
    a, b = em.ops
    sz = a.size
    if a.type == OP_MEM or b.type == OP_MEM:
        mem, rg = (a, b) if a.type == OP_MEM else (b, a)
        return ['{ %s t = ATOMIC_XCHG%d(%s, %s); %s }' % (UT[sz], BITS[sz], em.addr(mem), em.rd(rg), em.wr(rg, 't'))]
    return ['{ %s t = %s; %s %s }' % (UT[sz], em.rd(a), em.wr(a, em.rd(b)), em.wr(b, 't'))]


@h('bswap')
def _bswap(em, m):
    d = em.ops[0]
    return [em.wr(d, '__builtin_bswap%d(%s)' % (BITS[d.size], em.rd(d)))]


@h('nop', 'pause', 'prefetchw', 'prefetcht0', 'prefetcht1', 'prefetcht2', 'prefetchnta', 'prefetch',
   'lfence', 'sfence', 'endbr64', 'wait', 'fwait')
def _nop(em, m): return []


@h('mfence')
def _mfence(em, m): return ['__atomic_thread_fence(__ATOMIC_SEQ_CST);']


@h('vzeroupper', 'vzeroall')
def _vzu(em, m):
    return ['XR_VZERO%s;' % ('ALL' if m == 'vzeroall' else 'UPPER')]


@h('push')
def _push(em, m):
    s = em.ops[0]
    if s.type == OP_IMM:
        v = em.ctx.imm_expr(em.ins, s.imm & MASK[8], 8)
    else:
        v = em.rd(s, 8)
    return ['{ uint64_t t = %s; R4 -= 8; SS64(R4, t); }' % v]


@h('pop')
def _pop(em, m):
    d = em.ops[0]
    return ['{ uint64_t t = LS64(R4); R4 += 8; %s }' % em.wr(d, 't', 8)]


@h('leave')
def _leave(em, m): return ['R4 = R5; R5 = LS64(R4); R4 += 8;']


@h('enter')
def _enter(em, m):
    raise Unsupported('enter')


@h('pushfq', 'pushf')
def _pushf(em, m):
    return ['{ uint64_t t = 0x202 | cf | (pf<<2) | (zf<<6) | (sf<<7) | ((uint64_t)of<<11); R4 -= 8; SS64(R4, t); }']


@h('popfq', 'popf')
def _popf(em, m):
    return ['{ uint64_t t = LS64(R4); R4 += 8; cf = t&1; pf = (t>>2)&1; zf = (t>>6)&1; sf = (t>>7)&1; of = (t>>11)&1; }']


@h('lahf')
def _lahf(em, m):
    return ['R0 = (R0 & ~0xff00ull) | ((uint64_t)(2 | cf | (pf<<2) | (zf<<6) | (sf<<7)) << 8);']


@h('sahf')
def _sahf(em, m):
    return ['{ uint8_t t = R0 >> 8; cf = t&1; pf = (t>>2)&1; zf = (t>>6)&1; sf = (t>>7)&1; }']


@h('clc')
def _clc(em, m): return ['cf = 0;']


@h('stc')
def _stc(em, m): return ['cf = 1;']


@h('cmc')
def _cmc(em, m): return ['cf ^= 1;']


@h('cld')
def _cld(em, m): return []


@h('std')
def _std(em, m): raise Unsupported('std')


# ---------------------------------------------------------------- ALU
ATOMIC_OPS = {'add': 'ADD', 'sub': 'SUB', 'and': 'AND', 'or': 'OR', 'xor': 'XOR'}


@h('add', 'sub', 'and', 'or', 'xor', 'cmp', 'test', 'adc', 'sbb')
def _alu(em, m):
    d, s = em.ops
    sz = d.size
    t = UT[sz]
    a = em.rd(d)
    if s.type == OP_IMM:
        b = hx(s.imm & MASK[sz])
    else:
        b = em.rd(s, sz)
    # zero idiom
    if m in ('xor', 'sub') and d.type == OP_REG and s.type == OP_REG and d.reg == s.reg:
        out = [em.wr(d, '0')]
        if em.live:
            out.append('{ %s r = 0; %s }' % (t, ' '.join(em.fl_logic('r', sz))))
        return out
    opc = {'add': '+', 'sub': '-', 'and': '&', 'or': '|', 'xor': '^', 'cmp': '-', 'test': '&', 'adc': '+', 'sbb': '-'}[m]
    body = []
    if locked(em) and d.type == OP_MEM and m in ATOMIC_OPS:
        body.append('%s b = %s;' % (t, b))
        body.append('%s a = ATOMIC_FETCH_%s%d(%s, b);' % (t, ATOMIC_OPS[m], BITS[sz], em.addr(d)))
        body.append('%s r = a %s b;' % (t, opc))
        write = False
    elif locked(em) and m in ('adc', 'sbb'):
        raise Unsupported('lock adc')
    else:
        body.append('%s a = %s; %s b = %s;' % (t, a, t, b))
        if m == 'adc':
            body.append('%s r = a + b + cf;' % t)
        elif m == 'sbb':
            body.append('%s r = a - b - cf;' % t)
        else:
            body.append('%s r = a %s b;' % (t, opc))
        write = m not in ('cmp', 'test')
    if m in ('add',):
        fl = em.fl_add('a', 'b', 'r', sz)
    elif m == 'adc':
        fl = ['{ uint8_t ci = cf; %s }' % ' '.join(em.fl_add('a', 'b', 'r', sz, carry='ci'))]
    elif m in ('sub', 'cmp'):
        fl = em.fl_sub('a', 'b', 'r', sz)
    elif m == 'sbb':
        fl = ['{ uint8_t ci = cf; %s }' % ' '.join(em.fl_sub('a', 'b', 'r', sz, borrow='ci'))]
    else:
        fl = em.fl_logic('r', sz)
    if m in ('adc', 'sbb'):
        # flags must be computed from the pre-instruction cf, which body already used
        body = body + fl
        fl = []
    if write:
        body.append(em.wr(d, 'r'))
    body += fl
    return ['{ ' + ' '.join(body) + ' }']


@h('inc', 'dec')
def _incdec(em, m):
    d = em.ops[0]
    sz = d.size
    t = UT[sz]
    live = em.live - {'c'}
    opc = '+' if m == 'inc' else '-'
    if locked(em):
        body = ['%s a = ATOMIC_FETCH_%s%d(%s, 1);' % (t, 'ADD' if m == 'inc' else 'SUB', BITS[sz], em.addr(d)),
                '%s b = 1; %s r = a %s 1;' % (t, t, opc)]
    else:
        body = ['%s a = %s; %s b = 1; %s r = a %s 1;' % (t, em.rd(d), t, t, opc), em.wr(d, 'r')]
    body += (em.fl_add if m == 'inc' else em.fl_sub)('a', 'b', 'r', sz, live=live)
    return ['{ ' + ' '.join(body) + ' }']


@h('neg')
def _neg(em, m):
    d = em.ops[0]
    sz = d.size
    t = UT[sz]
    body = ['%s a = 0; %s b = %s; %s r = a - b;' % (t, t, em.rd(d), t), em.wr(d, 'r')]
    body += em.fl_sub('a', 'b', 'r', sz)
    if 'c' in em.live:
        body.append('cf = b != 0;')
    return ['{ ' + ' '.join(body) + ' }']


@h('not')
def _not(em, m):
    d = em.ops[0]
    return [em.wr(d, '~%s' % em.rd(d))]


@h('imul')
def _imul(em, m):
    ops = em.ops
    if len(ops) == 1:
        s = ops[0]
        sz = s.size
        if sz == 8:
            body = ['__int128 p = (__int128)(int64_t)R0 * (__int128)(int64_t)%s;' % em.rd(s),
                    'R0 = (uint64_t)p; R2 = (uint64_t)((unsigned __int128)p >> 64);',
                    'cf = of = p != (__int128)(int64_t)(uint64_t)p;']
        elif sz == 4:
            body = ['int64_t p = (int64_t)(int32_t)R0 * (int64_t)(int32_t)%s;' % em.rd(s),
                    'R0 = (uint32_t)p; R2 = (uint32_t)((uint64_t)p >> 32);',
                    'cf = of = p != (int64_t)(int32_t)p;']
        elif sz == 2:
            body = ['int32_t p = (int32_t)(int16_t)R0 * (int32_t)(int16_t)%s;' % em.rd(s),
                    'R0 = (R0 & ~0xffffull) | (uint16_t)p; R2 = (R2 & ~0xffffull) | (uint16_t)((uint32_t)p >> 16);',
                    'cf = of = p != (int32_t)(int16_t)p;']
        else:
            body = ['int16_t p = (int16_t)(int8_t)R0 * (int16_t)(int8_t)%s;' % em.rd(s),
                    'R0 = (R0 & ~0xffffull) | (uint16_t)p;', 'cf = of = p != (int16_t)(int8_t)p;']
        return ['{ ' + ' '.join(body) + ' }']
    if len(ops) == 2:
        d, s = ops
        a, b = em.rd(d), em.rd(s, d.size)
    else:
        d, s, i = ops
        a, b = em.rd(s, d.size), hx(i.imm & MASK[d.size])
    sz = d.size
    W = {8: '__int128', 4: 'int64_t', 2: 'int32_t'}[sz]
    body = ['%s p = (%s)(%s)%s * (%s)(%s)%s;' % (W, W, ST[sz], a, W, ST[sz], b),
            em.wr(d, '(%s)p' % UT[sz])]
    if em.live & set('co'):
        body.append('cf = of = p != (%s)(%s)p;' % (W, ST[sz]))
    if 'z' in em.live: body.append('zf = (%s)p == 0;' % UT[sz])
    if 's' in em.live: body.append('sf = (%s)p < 0;' % ST[sz])
    if 'p' in em.live: body.append('pf = PARITY(p);')
    return ['{ ' + ' '.join(body) + ' }']


@h('mul')
def _mul(em, m):
    s = em.ops[0]
    sz = s.size
    if sz == 8:
        body = ['unsigned __int128 p = (unsigned __int128)R0 * %s;' % em.rd(s),
                'R0 = (uint64_t)p; R2 = (uint64_t)(p >> 64); cf = of = R2 != 0;']
    elif sz == 4:
        body = ['uint64_t p = (uint64_t)(uint32_t)R0 * %s;' % em.rd(s),
                'R0 = (uint32_t)p; R2 = (uint32_t)(p >> 32); cf = of = (p >> 32) != 0;']
    elif sz == 2:
        body = ['uint32_t p = (uint32_t)(uint16_t)R0 * %s;' % em.rd(s),
                'R0 = (R0 & ~0xffffull) | (uint16_t)p; R2 = (R2 & ~0xffffull) | (uint16_t)(p >> 16); cf = of = (p >> 16) != 0;']
    else:
        body = ['uint16_t p = (uint16_t)(uint8_t)R0 * %s;' % em.rd(s),
                'R0 = (R0 & ~0xffffull) | p; cf = of = (p >> 8) != 0;']
    return ['{ ' + ' '.join(body) + ' }']


@h('div', 'idiv')
def _div(em, m):
    s = em.ops[0]
    sz = s.size
    sg = m == 'idiv'
    if sz == 8:
        if sg:
            body = ['int64_t d = (int64_t)%s; if (!d) XR_FAULT("div0");' % em.rd(s),
                    '__int128 n = (__int128)(((unsigned __int128)R2 << 64) | R0);',
                    'R0 = (uint64_t)(int64_t)(n / d); R2 = (uint64_t)(int64_t)(n % d);']
        else:
            body = ['uint64_t d = %s; if (!d) XR_FAULT("div0");' % em.rd(s),
                    'unsigned __int128 n = ((unsigned __int128)R2 << 64) | R0;',
                    'R0 = (uint64_t)(n / d); R2 = (uint64_t)(n % d);']
    elif sz == 4:
        if sg:
            body = ['int32_t d = (int32_t)%s; if (!d) XR_FAULT("div0");' % em.rd(s),
                    'int64_t n = (int64_t)(((uint64_t)(uint32_t)R2 << 32) | (uint32_t)R0);',
                    'R0 = (uint32_t)(int32_t)(n / d); R2 = (uint32_t)(int32_t)(n % d);']
        else:
            body = ['uint32_t d = %s; if (!d) XR_FAULT("div0");' % em.rd(s),
                    'uint64_t n = ((uint64_t)(uint32_t)R2 << 32) | (uint32_t)R0;',
                    'R0 = (uint32_t)(n / d); R2 = (uint32_t)(n % d);']
    elif sz == 2:
        T, W = ('int16_t', 'int32_t') if sg else ('uint16_t', 'uint32_t')
        body = ['%s d = (%s)%s; if (!d) XR_FAULT("div0");' % (T, T, em.rd(s)),
                '%s n = (%s)(((uint32_t)(uint16_t)R2 << 16) | (uint16_t)R0);' % (W, W),
                'R0 = (R0 & ~0xffffull) | (uint16_t)(n / d); R2 = (R2 & ~0xffffull) | (uint16_t)(n % d);']
    else:
        T, W = ('int8_t', 'int16_t') if sg else ('uint8_t', 'uint16_t')
        body = ['%s d = (%s)%s; if (!d) XR_FAULT("div0");' % (T, T, em.rd(s)),
                '%s n = (%s)(uint16_t)R0;' % (W, W),
                'R0 = (R0 & ~0xffffull) | (uint8_t)(n / d) | ((uint16_t)(uint8_t)(n %% d) << 8);']
    return ['{ ' + ' '.join(body) + ' }']


@h('shl', 'sal', 'shr', 'sar', 'rol', 'ror')
def _shift(em, m):
    d = em.ops[0]
    sz = d.size
    t = UT[sz]
    b = BITS[sz]
    cm = 0x3f if sz == 8 else 0x1f
    if len(em.ops) == 1:
        cnt = '1'
    elif em.ops[1].type == OP_IMM:
        cnt = str(em.ops[1].imm & cm)
    else:
        cnt = '(%s & %d)' % (em.rd(em.ops[1], 1), cm)
    if cnt == '0':
        # flags and value unchanged, but a 32-bit register destination is still zero-extended
        if d.type == OP_REG and d.size == 4:
            return [em.wr(d, em.rd(d))]
        return []
    body = ['%s a = %s; unsigned n = %s;' % (t, em.rd(d), cnt)]
    dyn = not cnt.isdigit()
    if m in ('shl', 'sal'):
        r = '(%s)(a << n)' % t
        cfv = '(a >> (%d - n)) & 1' % b
        ofv = '(uint8_t)((r >> %d) ^ cf)' % (b - 1)
    elif m == 'shr':
        r = '(%s)(a >> n)' % t
        cfv = '(a >> (n - 1)) & 1'
        ofv = '(uint8_t)(a >> %d)' % (b - 1)
    elif m == 'sar':
        r = '(%s)((%s)a >> n)' % (t, ST[sz])
        cfv = '((%s)a >> (n - 1)) & 1' % ST[sz]
        ofv = '0'
    elif m == 'rol':
        rn = 'n %% %d' % b if sz < 4 else 'n'
        r = '(%s)((a << (%s)) | (a >> ((%d - (%s)) %% %d)))' % (t, rn, b, rn, b)
        cfv = 'r & 1'
        ofv = '(uint8_t)(((r >> %d) ^ r) & 1)' % (b - 1)
    else:
        rn = 'n %% %d' % b if sz < 4 else 'n'
        r = '(%s)((a >> (%s)) | (a << ((%d - (%s)) %% %d)))' % (t, rn, b, rn, b)
        cfv = '(uint8_t)(r >> %d)' % (b - 1)
        ofv = '(uint8_t)(((r >> %d) ^ (r >> %d)) & 1)' % (b - 1, b - 2)
    body.append('%s r = %s;' % (t, r))
    body.append(em.wr(d, 'r'))
    fl = []
    live = em.live
    if 'c' in live or 'o' in live and m in ('shl', 'sal'):
        fl.append('cf = %s;' % cfv)
    if 'o' in live:
        fl.append('of = %s;' % ofv)
    if m in ('shl', 'sal', 'shr', 'sar'):
        fl += em.fl_zsp('r', sz)
    if fl:
        if dyn:
            body.append('if (n) { %s }' % ' '.join(fl))
        else:
            body += fl
    return ['{ ' + ' '.join(body) + ' }']


@h('rcl', 'rcr')
def _rc(em, m):
    d = em.ops[0]
    sz = d.size
    if len(em.ops) == 1 or (em.ops[1].type == OP_IMM and em.ops[1].imm == 1):
        t = UT[sz]
        b = BITS[sz]
        if m == 'rcl':
            body = ['%s a = %s; %s r = (%s)((a << 1) | cf); cf = a >> %d;' % (t, em.rd(d), t, t, b - 1),
                    em.wr(d, 'r'), 'of = (uint8_t)(r >> %d) ^ cf;' % (b - 1)]
        else:
            body = ['%s a = %s; %s r = (%s)((a >> 1) | ((%s)cf << %d));' % (t, em.rd(d), t, t, t, b - 1),
                    'of = (uint8_t)(r >> %d) ^ (uint8_t)((r >> %d) & 1); cf = a & 1;' % (b - 1, b - 2), em.wr(d, 'r')]
        return ['{ ' + ' '.join(body) + ' }']
    raise Unsupported('rcl n')


@h('shld', 'shrd')
def _shd(em, m):
    d, s, c_ = em.ops
    sz = d.size
    if sz not in (4, 8):
        raise Unsupported('shld16')
    t, b = UT[sz], BITS[sz]
    cm = 0x3f if sz == 8 else 0x1f
    cnt = str(c_.imm & cm) if c_.type == OP_IMM else '(%s & %d)' % (em.rd(c_, 1), cm)
    if m == 'shld':
        r = '(%s)((a << n) | (s >> (%d - n)))' % (t, b)
        cfv = '(a >> (%d - n)) & 1' % b
    else:
        r = '(%s)((a >> n) | (s << (%d - n)))' % (t, b)
        cfv = '(a >> (n - 1)) & 1'
    body = ['%s a = %s, s = %s; unsigned n = %s;' % (t, em.rd(d), em.rd(s), cnt),
            'if (n) { %s r = %s; %s cf = %s; zf = r == 0; sf = r >> %d; pf = PARITY(r); of = 0; }' % (t, r, em.wr(d, 'r'), cfv, b - 1)]
    return ['{ ' + ' '.join(body) + ' }']


@h('bt', 'bts', 'btr', 'btc')
def _bt(em, m):
    d, s = em.ops
    sz = d.size
    t = UT[sz]
    b = BITS[sz]
    if d.type == OP_MEM and s.type == OP_REG:
        # bit offset may address outside the operand
        body = ['int64_t off = (int64_t)(%s)%s;' % (ST[sz], em.rd(s)),
                'uint64_t ea = %s + (uint64_t)((off >> 3) & ~(int64_t)%d);' % (em.addr(d), sz - 1),
                'unsigned n = (unsigned)(off & %d);' % (b - 1)]
        acc = 'L%d(ea)' % b
        if m == 'bt':
            body.append('cf = (%s >> n) & 1;' % acc)
        else:
            op = {'bts': '|', 'btr': '& ~', 'btc': '^'}[m]
            if locked(em):
                at = {'bts': 'OR', 'btr': 'AND', 'btc': 'XOR'}[m]
                mask = '((%s)1 << n)' % t if m != 'btr' else '(%s)~((%s)1 << n)' % (t, t)
                body.append('cf = (ATOMIC_FETCH_%s%d(ea, %s) >> n) & 1;' % (at, b, mask))
            else:
                body.append('%s v = %s; cf = (v >> n) & 1; S%d(ea, v %s ((%s)1 << n));' % (t, acc, b, op, t))
        return ['{ ' + ' '.join(body) + ' }']
    n = str(s.imm & (b - 1)) if s.type == OP_IMM else '(%s & %d)' % (em.rd(s), b - 1)
    if m == 'bt':
        return ['cf = (%s >> %s) & 1;' % (em.rd(d), n)]
    op = {'bts': '|', 'btr': '& ~', 'btc': '^'}[m]
    if locked(em) and d.type == OP_MEM:
        at = {'bts': 'OR', 'btr': 'AND', 'btc': 'XOR'}[m]
        mask = '((%s)1 << %s)' % (t, n) if m != 'btr' else '(%s)~((%s)1 << %s)' % (t, t, n)
        return ['cf = (ATOMIC_FETCH_%s%d(%s, %s) >> %s) & 1;' % (at, b, em.addr(d), mask, n)]
    return ['{ %s v = %s; unsigned n = %s; cf = (v >> n) & 1; %s }' % (t, em.rd(d), n, em.wr(d, 'v %s ((%s)1 << n)' % (op, t)))]


@h('bsf', 'bsr', 'tzcnt', 'lzcnt', 'popcnt')
def _bitscan(em, m):
    d, s = em.ops
    sz = d.size
    t = UT[sz]
    b = BITS[sz]
    ctz = '__builtin_ctzll' if sz == 8 else '__builtin_ctz'
    clz = '__builtin_clzll' if sz == 8 else '__builtin_clz'
    body = ['%s v = %s;' % (t, em.rd(s))]
    if m == 'bsf':
        body.append('zf = v == 0; if (v) { %s }' % em.wr(d, '%s(v)' % ctz))
    elif m == 'bsr':
        body.append('zf = v == 0; if (v) { %s }' % em.wr(d, '%d - %s(v)' % ((63 if sz == 8 else 31), clz)))
    elif m == 'tzcnt':
        body.append('cf = v == 0; %s zf = v ? (%s(v) == 0) : 0;' % (em.wr(d, 'v ? %s(v) : %d' % (ctz, b)), ctz))
    elif m == 'lzcnt':
        body.append('cf = v == 0; %s zf = v ? ((%s(v) - %d) == 0) : 0;' % (
            em.wr(d, 'v ? (%s(v) - %d) : %d' % (clz, 32 - b if sz < 8 else 0, b)), clz, 32 - b if sz < 8 else 0))
    else:
        body.append('%s zf = v == 0; cf = of = sf = pf = 0;' % em.wr(d, '%s(v)' % ('__builtin_popcountll' if sz == 8 else '__builtin_popcount')))
    return ['{ ' + ' '.join(body) + ' }']


@h('xadd')
def _xadd(em, m):
    d, s = em.ops
    sz = d.size
    t = UT[sz]
    if d.type == OP_MEM:
        body = ['%s b = %s; %s a = ATOMIC_FETCH_ADD%d(%s, b); %s r = a + b;' % (t, em.rd(s), t, BITS[sz], em.addr(d), t),
                em.wr(s, 'a')]
    else:
        body = ['%s a = %s, b = %s, r = a + b;' % (t, em.rd(d), em.rd(s)), em.wr(s, 'a'), em.wr(d, 'r')]
    body += em.fl_add('a', 'b', 'r', sz)
    return ['{ ' + ' '.join(body) + ' }']


@h('cmpxchg')
def _cmpxchg(em, m):
    d, s = em.ops
    sz = d.size
    t = UT[sz]
    acc = {8: 'R0', 4: '(uint32_t)R0', 2: '(uint16_t)R0', 1: '(uint8_t)R0'}[sz]
    if d.type == OP_MEM:
        body = ['%s e = %s; %s a = e; %s n = %s;' % (t, acc, t, t, em.rd(s)),
                'zf = ATOMIC_CAS%d(%s, &a, n);' % (BITS[sz], em.addr(d)),
                '/* a = old value */']
    else:
        body = ['%s e = %s; %s a = %s; %s n = %s;' % (t, acc, t, em.rd(d), t, em.rd(s)),
                'zf = a == e; if (zf) { %s }' % em.wr(d, 'n')]
    # on failure accumulator gets old value
    accw = {8: 'R0 = a;', 4: 'R0 = (uint32_t)a;', 2: 'R0 = (R0 & ~0xffffull) | a;', 1: 'R0 = (R0 & ~0xffull) | a;'}[sz]
    body.append('if (!zf) { %s }' % accw)
    live = em.live - {'z'}
    body += ['{ %s r = e - a; %s }' % (t, ' '.join(em.fl_sub('e', 'a', 'r', sz, live=live)))] if live else []
    return ['{ ' + ' '.join(body) + ' }']


@h(*['set' + k for k in COND])
def _setcc(em, m):
    return [em.wr(em.ops[0], COND[m[3:]][0] + ' ? 1 : 0')]


@h(*['cmov' + k for k in COND])
def _cmov(em, m):
    d, s = em.ops
    if d.size == 4:
        # 32-bit cmov zero-extends even when false
        return ['%s' % em.wr(d, '%s ? %s : %s' % (COND[m[4:]][0], em.rd(s), em.rd(d)))]
    return ['if (%s) { %s }' % (COND[m[4:]][0], em.wr(d, em.rd(s)))]


# ---------------------------------------------------------------- string ops
@h('stosb', 'stosw', 'stosd', 'stosq', 'movsb', 'movsw', 'movsd', 'movsq', 'lodsb', 'lodsd', 'lodsq', 'lodsw')
def _str(em, m):
    if m == 'movsd' and any(o.type == OP_REG and em.reg(o)[0] == 'x' for o in em.ops):
        return SSE['movsd'](em, m)
    sz = {'b': 1, 'w': 2, 'd': 4, 'q': 8}[m[-1]]
    rep = em.ins.mnemonic.startswith('rep')
    b = BITS[sz]
    kind = m[:-1]
    if kind == 'stos':
        one = 'S%d(R7, (%s)R0); R7 += %d;' % (b, UT[sz], sz)
        if rep and sz == 1:
            return ['memset((void *)R7, (uint8_t)R0, R1); R7 += R1; R1 = 0;']
    elif kind == 'movs':
        one = 'S%d(R7, L%d(R6)); R7 += %d; R6 += %d;' % (b, b, sz, sz)
        if rep:
            return ['XR_MOVS(%d);' % sz]
    else:
        one = '%s R6 += %d;' % ({1: 'R0 = (R0 & ~0xffull) | L8(R6);', 2: 'R0 = (R0 & ~0xffffull) | L16(R6);',
                                  4: 'R0 = L32(R6);', 8: 'R0 = L64(R6);'}[sz], sz)
    if rep:
        return ['while (R1) { %s R1--; }' % one]
    return [one]


# ---------------------------------------------------------------- misc system
@h('cpuid')
def _cpuid(em, m): return ['SPILL; xr_cpuid(c); RELOAD;']


@h('xgetbv')
def _xgetbv(em, m): return ['R0 = 7; R2 = 0;']


@h('rdtsc')
def _rdtsc(em, m): return ['{ uint64_t t = xr_rdtsc(); R0 = (uint32_t)t; R2 = t >> 32; }']


@h('int3', 'ud2', 'hlt', 'int1', 'into')
def _trap(em, m): return ['XR_FAULT("%s");' % m]


@h('int')
def _int(em, m):
    if em.ops and em.ops[0].type == OP_IMM and em.ops[0].imm == 0x29:
        return ['xr_failfast(c);']
    return ['XR_FAULT("int");']


@h('stmxcsr', 'vstmxcsr')
def _stmx(em, m): return [em.wr(em.ops[0], 'c->mxcsr', 4)]


@h('ldmxcsr', 'vldmxcsr')
def _ldmx(em, m): return ['c->mxcsr = %s; xr_mxcsr_changed(c);' % em.rd(em.ops[0], 4)]


from sse import SSE  # noqa: E402

for k in SSE:
    if k not in H:
        H[k] = SSE[k]


# x87 control/status word (only used by setjmp / CRT FP-environment helpers)
@h('fnstcw', 'fstcw')
def _fnstcw(em, m): return [em.wr(em.ops[0], '0x027f', 2)]


@h('fldcw', 'fnclex', 'fclex', 'fninit', 'finit')
def _fldcw(em, m): return []


@h('fnstsw', 'fstsw')
def _fnstsw(em, m): return [em.wr(em.ops[0], '0', 2)]
