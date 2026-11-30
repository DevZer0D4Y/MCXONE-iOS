"""SSE / AVX semantics."""
from sem import Unsupported, OP_REG, OP_IMM, OP_MEM, REGS, UT, ST, BITS, MASK, hx

SSE = {}


def h(*names):
    def d(f):
        for n in names:
            SSE[n] = f
        return f
    return d


def isx(em, op):
    return op.type == OP_REG and em.reg(op)[0] == 'x'


def xi(em, op):
    return em.reg(op)[1]


def ld(em, op, var, nbytes):
    """statement loading xmm operand `op` (nbytes wide when memory) into local XMM `var`"""
    if op.type == OP_REG:
        if isx(em, op):
            return 'XMM %s = X(%d);' % (var, xi(em, op))
        # gpr source (movd/movq/cvtsi2ss handled elsewhere)
        raise Unsupported('gpr as xmm')
    if op.type == OP_MEM:
        return 'XMM %s; LDX%s(&%s, %s, %d);' % (var, em.stk(op), var, em.addr(op), nbytes)
    raise Unsupported('imm xmm')


def vex(em):
    return em.ins.mnemonic.startswith('v')


def store_dst(em, dop, var='d', width=None):
    """write local XMM var to destination operand"""
    if dop.type == OP_MEM:
        n = width or dop.size
        return 'STX%s(%s, &%s, %d);' % (em.stk(dop), em.addr(dop), var, n)
    i = xi(em, dop)
    if vex(em) and dop.size == 16:
        return '%s.q[2] = 0; %s.q[3] = 0; X(%d) = %s;' % (var, var, i, var)
    if not vex(em) and dop.size == 16:
        # legacy SSE: upper 128 bits of the ymm register are preserved
        return 'memcpy(&X(%d), &%s, 16);' % (i, var)
    return 'X(%d) = %s;' % (i, var)


def srcs(em):
    """returns (dst, src1, src2) operands; legacy form uses dst as src1"""
    ops = em.ops
    if vex(em) and len(ops) >= 3:
        return ops[0], ops[1], ops[2]
    return ops[0], ops[0], ops[1]


def wrap(stmts):
    return ['{ ' + ' '.join(stmts) + ' }']


# ---------------------------------------------------------------- scalar float
SC_OPS = {'add': '+', 'sub': '-', 'mul': '*', 'div': '/'}


def scalar(em, m):
    base = m[1:] if m.startswith('v') else m
    op, ty = base[:-2], base[-2:]
    lane, nb = ('f', 4) if ty == 'ss' else ('df', 8)
    d, s1, s2 = srcs(em)
    st = [ld(em, s1, 'a', 16), ld(em, s2, 'b', nb), 'XMM d = a;']
    if op in SC_OPS:
        st.append('d.%s[0] = a.%s[0] %s b.%s[0];' % (lane, lane, SC_OPS[op], lane))
    elif op == 'min':
        st.append('d.%s[0] = a.%s[0] < b.%s[0] ? a.%s[0] : b.%s[0];' % ((lane,) * 5))
    elif op == 'max':
        st.append('d.%s[0] = a.%s[0] > b.%s[0] ? a.%s[0] : b.%s[0];' % ((lane,) * 5))
    elif op == 'sqrt':
        st.append('d.%s[0] = %s(b.%s[0]);' % (lane, 'sqrtf' if lane == 'f' else 'sqrt', lane))
    elif op == 'rcp':
        st.append('d.f[0] = 1.0f / b.f[0];')
    elif op == 'rsqrt':
        st.append('d.f[0] = 1.0f / sqrtf(b.f[0]);')
    else:
        raise Unsupported(m)
    st.append(store_dst(em, d))
    return wrap(st)


for _o in ('add', 'sub', 'mul', 'div', 'min', 'max', 'sqrt', 'rcp', 'rsqrt'):
    for _t in ('ss', 'sd'):
        if _o in ('rcp', 'rsqrt') and _t == 'sd':
            continue
        SSE[_o + _t] = scalar
        SSE['v' + _o + _t] = scalar


# ---------------------------------------------------------------- packed float / int lanes
def lanes(em, m, lane, n_per16, expr):
    """generic lane-wise binary op: expr uses a.L[i], b.L[i]"""
    d, s1, s2 = srcs(em)
    width = d.size
    n = n_per16 * width // 16
    st = [ld(em, s1, 'a', width), ld(em, s2, 'b', width), 'XMM d = a;',
          'for (int i = 0; i < %d; i++) d.%s[i] = %s;' % (n, lane, expr)]
    st.append(store_dst(em, d))
    return wrap(st)


PACKED = {
    # name: (lane, per16, expr)
    'addps': ('f', 4, 'a.f[i] + b.f[i]'), 'subps': ('f', 4, 'a.f[i] - b.f[i]'),
    'mulps': ('f', 4, 'a.f[i] * b.f[i]'), 'divps': ('f', 4, 'a.f[i] / b.f[i]'),
    'minps': ('f', 4, 'a.f[i] < b.f[i] ? a.f[i] : b.f[i]'), 'maxps': ('f', 4, 'a.f[i] > b.f[i] ? a.f[i] : b.f[i]'),
    'addsubps': ('f', 4, '(i & 1) ? a.f[i] + b.f[i] : a.f[i] - b.f[i]'),
    'addsubpd': ('df', 2, '(i & 1) ? a.df[i] + b.df[i] : a.df[i] - b.df[i]'),
    'addpd': ('df', 2, 'a.df[i] + b.df[i]'), 'subpd': ('df', 2, 'a.df[i] - b.df[i]'),
    'mulpd': ('df', 2, 'a.df[i] * b.df[i]'), 'divpd': ('df', 2, 'a.df[i] / b.df[i]'),
    'minpd': ('df', 2, 'a.df[i] < b.df[i] ? a.df[i] : b.df[i]'), 'maxpd': ('df', 2, 'a.df[i] > b.df[i] ? a.df[i] : b.df[i]'),
    'andps': ('q', 2, 'a.q[i] & b.q[i]'), 'andpd': ('q', 2, 'a.q[i] & b.q[i]'), 'pand': ('q', 2, 'a.q[i] & b.q[i]'),
    'andnps': ('q', 2, '~a.q[i] & b.q[i]'), 'andnpd': ('q', 2, '~a.q[i] & b.q[i]'), 'pandn': ('q', 2, '~a.q[i] & b.q[i]'),
    'orps': ('q', 2, 'a.q[i] | b.q[i]'), 'orpd': ('q', 2, 'a.q[i] | b.q[i]'), 'por': ('q', 2, 'a.q[i] | b.q[i]'),
    'xorps': ('q', 2, 'a.q[i] ^ b.q[i]'), 'xorpd': ('q', 2, 'a.q[i] ^ b.q[i]'), 'pxor': ('q', 2, 'a.q[i] ^ b.q[i]'),
    'paddb': ('b', 16, 'a.b[i] + b.b[i]'), 'paddw': ('w', 8, 'a.w[i] + b.w[i]'),
    'paddd': ('d', 4, 'a.d[i] + b.d[i]'), 'paddq': ('q', 2, 'a.q[i] + b.q[i]'),
    'psubb': ('b', 16, 'a.b[i] - b.b[i]'), 'psubw': ('w', 8, 'a.w[i] - b.w[i]'),
    'psubd': ('d', 4, 'a.d[i] - b.d[i]'), 'psubq': ('q', 2, 'a.q[i] - b.q[i]'),
    'pmulld': ('d', 4, 'a.d[i] * b.d[i]'), 'pmullw': ('w', 8, 'a.w[i] * b.w[i]'),
    'pmulhw': ('w', 8, '(uint16_t)(((int32_t)a.sw[i] * b.sw[i]) >> 16)'),
    'pcmpeqb': ('b', 16, 'a.b[i] == b.b[i] ? 0xff : 0'), 'pcmpeqw': ('w', 8, 'a.w[i] == b.w[i] ? 0xffff : 0'),
    'pcmpeqd': ('d', 4, 'a.d[i] == b.d[i] ? 0xffffffffu : 0'), 'pcmpeqq': ('q', 2, 'a.q[i] == b.q[i] ? ~0ull : 0'),
    'pcmpgtb': ('b', 16, 'a.sb[i] > b.sb[i] ? 0xff : 0'), 'pcmpgtw': ('w', 8, 'a.sw[i] > b.sw[i] ? 0xffff : 0'),
    'pcmpgtd': ('d', 4, 'a.sd[i] > b.sd[i] ? 0xffffffffu : 0'),
    'pminsd': ('d', 4, 'a.sd[i] < b.sd[i] ? a.d[i] : b.d[i]'), 'pmaxsd': ('d', 4, 'a.sd[i] > b.sd[i] ? a.d[i] : b.d[i]'),
    'pminud': ('d', 4, 'a.d[i] < b.d[i] ? a.d[i] : b.d[i]'), 'pmaxud': ('d', 4, 'a.d[i] > b.d[i] ? a.d[i] : b.d[i]'),
    'pminub': ('b', 16, 'a.b[i] < b.b[i] ? a.b[i] : b.b[i]'), 'pmaxub': ('b', 16, 'a.b[i] > b.b[i] ? a.b[i] : b.b[i]'),
    'pminsw': ('w', 8, 'a.sw[i] < b.sw[i] ? a.w[i] : b.w[i]'), 'pmaxsw': ('w', 8, 'a.sw[i] > b.sw[i] ? a.w[i] : b.w[i]'),
    'pavgb': ('b', 16, '(a.b[i] + b.b[i] + 1) >> 1'), 'pavgw': ('w', 8, '(a.w[i] + b.w[i] + 1) >> 1'),
    'paddusb': ('b', 16, 'SATU8((int)a.b[i] + b.b[i])'), 'psubusb': ('b', 16, 'SATU8((int)a.b[i] - b.b[i])'),
    'paddusw': ('w', 8, 'SATU16((int)a.w[i] + b.w[i])'), 'psubusw': ('w', 8, 'SATU16((int)a.w[i] - b.w[i])'),
    'paddsw': ('w', 8, 'SATS16((int)a.sw[i] + b.sw[i])'), 'psubsw': ('w', 8, 'SATS16((int)a.sw[i] - b.sw[i])'),
    'paddsb': ('b', 16, 'SATS8((int)a.sb[i] + b.sb[i])'), 'psubsb': ('b', 16, 'SATS8((int)a.sb[i] - b.sb[i])'),
    'pabsd': ('d', 4, '(uint32_t)(b.sd[i] < 0 ? -b.sd[i] : b.sd[i])'),
}


def _packed(em, m):
    k = m[1:] if m.startswith('v') and m[1:] in PACKED else m
    lane, per, expr = PACKED[k]
    if k == 'pabsd':
        d = em.ops[0]
        s = em.ops[-1]
        st = [ld(em, s, 'b', d.size), 'XMM d = b;',
              'for (int i = 0; i < %d; i++) d.d[i] = %s;' % (4 * d.size // 16, expr), store_dst(em, d)]
        return wrap(st)
    return lanes(em, m, lane, per, expr)


for _k in PACKED:
    SSE[_k] = _packed
    SSE['v' + _k] = _packed


@h('sqrtps', 'vsqrtps', 'rcpps', 'vrcpps', 'rsqrtps', 'vrsqrtps', 'sqrtpd', 'vsqrtpd')
def _unary_ps(em, m):
    d, s = em.ops[0], em.ops[-1]
    w = d.size
    base = m.lstrip('v')
    if base.endswith('pd'):
        n, lane, ex = 2 * w // 16, 'df', 'sqrt(b.df[i])'
    else:
        n, lane = 4 * w // 16, 'f'
        ex = {'sqrtps': 'sqrtf(b.f[i])', 'rcpps': '1.0f / b.f[i]', 'rsqrtps': '1.0f / sqrtf(b.f[i])'}[base]
    return wrap([ld(em, s, 'b', w), 'XMM d = b;', 'for (int i = 0; i < %d; i++) d.%s[i] = %s;' % (n, lane, ex),
                 store_dst(em, d)])


# ---------------------------------------------------------------- moves
@h('movaps', 'movups', 'movapd', 'movupd', 'movdqa', 'movdqu', 'vmovaps', 'vmovups', 'vmovapd', 'vmovupd',
   'vmovdqa', 'vmovdqu', 'movntps', 'vmovntps', 'movntdq', 'vmovntdq', 'lddqu', 'vlddqu', 'vmovdqu8', 'vmovdqa64')
def _movx(em, m):
    d, s = em.ops
    w = d.size if d.type == OP_REG else s.size
    st = [ld(em, s, 'd', w)]
    if d.type == OP_MEM:
        st.append('STX%s(%s, &d, %d);' % (em.stk(d), em.addr(d), w))
    else:
        if w == 16 and vex(em):
            st.append('d.q[2] = 0; d.q[3] = 0;')
        st.append('memcpy(&X(%d), &d, %d);' % (xi(em, d), 32 if (vex(em) or w == 32) else 16))
    return wrap(st)


@h('movss', 'vmovss', 'movsd', 'vmovsd')
def _movs(em, m):
    nb = 4 if m.endswith('ss') else 8
    ops = em.ops
    if len(ops) == 3:  # vmovss x1, x2, x3
        d, a, b = ops
        return wrap(['XMM d = X(%d);' % xi(em, a), 'memcpy(&d, &X(%d), %d);' % (xi(em, b), nb), store_dst(em, d)])
    d, s = ops
    if d.type == OP_MEM:
        return ['STX%s(%s, &X(%d), %d);' % (em.stk(d), em.addr(d), xi(em, s), nb)]
    if s.type == OP_MEM:
        st = ['XMM d; LDX%s(&d, %s, %d);' % (em.stk(s), em.addr(s), nb)]
        if vex(em):
            st.append('X(%d) = d;' % xi(em, d))
        else:
            st.append('memcpy(&X(%d), &d, 16);' % xi(em, d))
        return wrap(st)
    # legacy reg-reg: merge low lane
    return ['memcpy(&X(%d), &X(%d), %d);' % (xi(em, d), xi(em, s), nb)]


@h('movd', 'vmovd', 'movq', 'vmovq')
def _movdq(em, m):
    d, s = em.ops
    nb = 4 if m.endswith('d') else 8
    if isx(em, d):
        if isx(em, s):  # movq xmm, xmm : copy low 64, zero rest
            return wrap(['XMM d = {0};', 'd.q[0] = X(%d).q[0];' % xi(em, s), store_dst(em, d) if vex(em) else 'memcpy(&X(%d), &d, 16);' % xi(em, d)])
        v = em.rd(s, nb)
        st = ['XMM d = {0};', 'd.q[0] = (uint64_t)(%s)%s;' % (UT[nb], v)]
        st.append('X(%d) = d;' % xi(em, d) if vex(em) else 'memcpy(&X(%d), &d, 16);' % xi(em, d))
        return wrap(st)
    # to gpr / mem
    return [em.wr(d, '(%s)X(%d).q[0]' % (UT[nb], xi(em, s)), nb)]


@h('movhlps', 'vmovhlps')
def _movhlps(em, m):
    d, s1, s2 = srcs(em)
    return wrap(['XMM a = X(%d), b = X(%d);' % (xi(em, s1), xi(em, s2)), 'XMM d = a; d.q[0] = b.q[1];', store_dst(em, d)])


@h('movlhps', 'vmovlhps')
def _movlhps(em, m):
    d, s1, s2 = srcs(em)
    return wrap(['XMM a = X(%d), b = X(%d);' % (xi(em, s1), xi(em, s2)), 'XMM d = a; d.q[1] = b.q[0];', store_dst(em, d)])


@h('movhpd', 'vmovhpd', 'movhps', 'vmovhps', 'movlpd', 'vmovlpd', 'movlps', 'vmovlps')
def _movhl(em, m):
    hi = 'h' in m[-3:-2] or m.lstrip('v').startswith('movh')
    lane = 1 if hi else 0
    ops = em.ops
    if ops[0].type == OP_MEM:
        return ['S64(%s, X(%d).q[%d]);' % (em.addr(ops[0]), xi(em, ops[1]), lane)]
    if len(ops) == 3:
        d, a, mem = ops
    else:
        d, a, mem = ops[0], ops[0], ops[1]
    return wrap(['XMM d = X(%d);' % xi(em, a), 'd.q[%d] = L64(%s);' % (lane, em.addr(mem)), store_dst(em, d)])


@h('movddup', 'vmovddup')
def _movddup(em, m):
    d, s = em.ops
    return wrap([ld(em, s, 'b', 8 if d.size == 16 else 32), 'XMM d = b; d.q[1] = b.q[0];',
                 'd.q[3] = b.q[2];' if d.size == 32 else '', store_dst(em, d)])


@h('vbroadcastss')
def _bcast(em, m):
    d, s = em.ops
    return wrap([ld(em, s, 'b', 4), 'XMM d; for (int i = 0; i < 8; i++) d.d[i] = b.d[0];', store_dst(em, d)])


@h('movmskps', 'vmovmskps', 'movmskpd', 'vmovmskpd', 'pmovmskb', 'vpmovmskb')
def _movmsk(em, m):
    d, s = em.ops
    i = xi(em, s)
    w = s.size
    if 'ps' in m:
        n, lane, sh = 4 * w // 16, 'd', 31
    elif 'pd' in m:
        n, lane, sh = 2 * w // 16, 'q', 63
    else:
        n, lane, sh = 16 * w // 16, 'b', 7
    return wrap(['uint32_t r = 0;', 'for (int i = 0; i < %d; i++) r |= (uint32_t)((X(%d).%s[i] >> %d) & 1) << i;' % (n, i, lane, sh),
                 em.wr(d, 'r', 4)])


# ---------------------------------------------------------------- compare
@h('comiss', 'ucomiss', 'vcomiss', 'vucomiss', 'comisd', 'ucomisd', 'vcomisd', 'vucomisd')
def _comis(em, m):
    a, b = em.ops
    lane, nb = ('f', 4) if m.endswith('ss') else ('df', 8)
    T = 'float' if lane == 'f' else 'double'
    return wrap([ld(em, a, 'a', nb), ld(em, b, 'b', nb),
                 '%s x = a.%s[0], y = b.%s[0];' % (T, lane, lane),
                 'if (x != x || y != y) { zf = pf = cf = 1; } else { zf = x == y; cf = x < y; pf = 0; } of = sf = 0;'])


CMP_PRED = ['(x == y)', '(x < y)', '(x <= y)', '(x != x || y != y)', '!(x == y)', '!(x < y)', '!(x <= y)',
            '(x == x && y == y)',
            '(x == y || x != x || y != y)', '!(x >= y)', '!(x > y)', '0', '(x != y && x == x && y == y)',
            '(x >= y)', '(x > y)', '1']


@h('cmpps', 'vcmpps', 'cmpss', 'vcmpss', 'cmppd', 'vcmppd', 'cmpsd_sse', 'vcmpsd',
   *['vcmp%s%s' % (p, t) for p in ('eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord', 'eq_uq', 'nge', 'ngt',
                                   'false', 'neq_oq', 'ge', 'gt', 'true') for t in ('ps', 'ss', 'pd', 'sd')],
   *['cmp%s%s' % (p, t) for p in ('eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord') for t in ('ps', 'ss', 'pd')])
def _cmpp(em, m):
    names = ['eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord', 'eq_uq', 'nge', 'ngt', 'false', 'neq_oq', 'ge', 'gt', 'true']
    base = m[1:] if m.startswith('v') else m
    ty = base[-2:]
    pname = base[3:-2]
    ops = list(em.ops)
    if pname == '':
        pred = ops[-1].imm & 0x1f
        ops = ops[:-1]
    else:
        pred = names.index(pname)
    lane, ilane, nb = ('f', 'd', 4) if ty in ('ps', 'ss') else ('df', 'q', 8)
    T = 'float' if lane == 'f' else 'double'
    if vex(em) and len(ops) == 3:
        d, s1, s2 = ops
    else:
        d, s1, s2 = ops[0], ops[0], ops[1]
    scalar = ty in ('ss', 'sd')
    w = d.size
    n = 1 if scalar else (w // nb)
    st = [ld(em, s1, 'a', w), ld(em, s2, 'b', nb if scalar else w), 'XMM d = a;',
          'for (int i = 0; i < %d; i++) { %s x = a.%s[i], y = b.%s[i]; d.%s[i] = %s ? %s : 0; }' % (
              n, T, lane, lane, ilane, CMP_PRED[pred & 15], '0xffffffffu' if nb == 4 else '~0ull'),
          store_dst(em, d)]
    return wrap(st)


# ---------------------------------------------------------------- conversions
def _int_src(em, s):
    return em.rd(s)


@h('cvtsi2ss', 'vcvtsi2ss', 'cvtsi2sd', 'vcvtsi2sd')
def _cvtsi2(em, m):
    ops = em.ops
    if len(ops) == 3:
        d, a, s = ops
    else:
        d, a, s = ops[0], ops[0], ops[1]
    sz = s.size
    v = '(%s)%s' % (ST[sz], em.rd(s))
    if m.endswith('ss'):
        e = 'd.f[0] = (float)%s;' % v
    else:
        e = 'd.df[0] = (double)%s;' % v
    return wrap(['XMM d = X(%d);' % xi(em, a), e, store_dst(em, d)])


@h('cvttss2si', 'vcvttss2si', 'cvtss2si', 'vcvtss2si', 'cvttsd2si', 'vcvttsd2si', 'cvtsd2si', 'vcvtsd2si')
def _cvt2si(em, m):
    d, s = em.ops
    base = m.lstrip('v')
    trunc = base.startswith('cvtt')
    lane, nb = ('f', 4) if 'ss2' in base else ('df', 8)
    fn = 'xr_cvt%s%s_i%d' % ('t' if trunc else '', 'f' if lane == 'f' else 'd', 64 if d.size == 8 else 32)
    return wrap([ld(em, s, 'b', nb), em.wr(d, '%s(b.%s[0])' % (fn, lane))])


@h('cvtss2sd', 'vcvtss2sd', 'cvtsd2ss', 'vcvtsd2ss')
def _cvtsd(em, m):
    d, a, s = srcs(em)
    if m.lstrip('v') == 'cvtss2sd':
        return wrap([ld(em, a, 'a', 16), ld(em, s, 'b', 4), 'XMM d = a; d.df[0] = (double)b.f[0];', store_dst(em, d)])
    return wrap([ld(em, a, 'a', 16), ld(em, s, 'b', 8), 'XMM d = a; d.f[0] = (float)b.df[0];', store_dst(em, d)])


@h('cvtdq2ps', 'vcvtdq2ps')
def _cvtdq2ps(em, m):
    d, s = em.ops
    n = d.size // 4
    return wrap([ld(em, s, 'b', d.size), 'XMM d;', 'for (int i = 0; i < %d; i++) d.f[i] = (float)b.sd[i];' % n, store_dst(em, d)])


@h('cvttps2dq', 'vcvttps2dq', 'cvtps2dq', 'vcvtps2dq')
def _cvtps2dq(em, m):
    d, s = em.ops
    n = d.size // 4
    fn = 'xr_cvttf_i32' if 'tt' in m else 'xr_cvtf_i32'
    return wrap([ld(em, s, 'b', d.size), 'XMM d;', 'for (int i = 0; i < %d; i++) d.sd[i] = %s(b.f[i]);' % (n, fn), store_dst(em, d)])


@h('cvtps2pd', 'vcvtps2pd')
def _cvtps2pd(em, m):
    d, s = em.ops
    n = d.size // 8
    return wrap([ld(em, s, 'b', d.size // 2), 'XMM d;', 'for (int i = 0; i < %d; i++) d.df[i] = (double)b.f[i];' % n, store_dst(em, d)])


@h('cvtpd2ps', 'vcvtpd2ps')
def _cvtpd2ps(em, m):
    d, s = em.ops
    n = s.size // 8
    return wrap([ld(em, s, 'b', s.size), 'XMM d = {0};', 'for (int i = 0; i < %d; i++) d.f[i] = (float)b.df[i];' % n,
                 store_dst(em, d) if vex(em) else 'memcpy(&X(%d), &d, 16);' % xi(em, d)])


@h('cvtdq2pd', 'vcvtdq2pd')
def _cvtdq2pd(em, m):
    d, s = em.ops
    n = d.size // 8
    return wrap([ld(em, s, 'b', n * 4), 'XMM d;', 'for (int i = 0; i < %d; i++) d.df[i] = (double)b.sd[i];' % n, store_dst(em, d)])


@h('cvttpd2dq', 'vcvttpd2dq', 'cvtpd2dq', 'vcvtpd2dq')
def _cvtpd2dq(em, m):
    d, s = em.ops
    n = s.size // 8
    fn = 'xr_cvttd_i32' if 'tt' in m else 'xr_cvtd_i32'
    return wrap([ld(em, s, 'b', s.size), 'XMM d = {0};', 'for (int i = 0; i < %d; i++) d.sd[i] = %s(b.df[i]);' % (n, fn),
                 store_dst(em, d) if vex(em) else 'memcpy(&X(%d), &d, 16);' % xi(em, d)])


@h('roundss', 'vroundss', 'roundsd', 'vroundsd', 'roundps', 'vroundps', 'roundpd', 'vroundpd')
def _round(em, m):
    ops = list(em.ops)
    imm = ops[-1].imm
    ops = ops[:-1]
    base = m.lstrip('v')
    if len(ops) == 3:
        d, a, s = ops
    elif base.endswith(('ss', 'sd')):
        d, a, s = ops[0], ops[0], ops[1]
    else:
        d, a, s = ops[0], ops[1], ops[1]
    lane, nb = ('f', 4) if base[-1] == 's' else ('df', 8)
    sfx = 'f' if lane == 'f' else ''
    mode = imm & 3 if not (imm & 4) else None
    fn = {0: 'nearbyint', 1: 'floor', 2: 'ceil', 3: 'trunc', None: 'nearbyint'}[mode] + sfx
    if base.endswith(('ss', 'sd')):
        return wrap([ld(em, a, 'a', 16), ld(em, s, 'b', nb), 'XMM d = a; d.%s[0] = %s(b.%s[0]);' % (lane, fn, lane), store_dst(em, d)])
    n = d.size // nb
    return wrap([ld(em, s, 'b', d.size), 'XMM d = b;', 'for (int i = 0; i < %d; i++) d.%s[i] = %s(b.%s[i]);' % (n, lane, fn, lane), store_dst(em, d)])


# ---------------------------------------------------------------- shuffles
@h('shufps', 'vshufps')
def _shufps(em, m):
    ops = list(em.ops)
    imm = ops[-1].imm
    d, s1, s2 = (ops[0], ops[1], ops[2]) if len(ops) == 4 else (ops[0], ops[0], ops[1])
    w = d.size
    st = [ld(em, s1, 'a', w), ld(em, s2, 'b', w), 'XMM d;']
    for half in range(w // 16):
        o = half * 4
        st.append('d.d[%d] = a.d[%d]; d.d[%d] = a.d[%d]; d.d[%d] = b.d[%d]; d.d[%d] = b.d[%d];' % (
            o, o + (imm & 3), o + 1, o + ((imm >> 2) & 3), o + 2, o + ((imm >> 4) & 3), o + 3, o + ((imm >> 6) & 3)))
    st.append(store_dst(em, d))
    return wrap(st)


@h('shufpd', 'vshufpd')
def _shufpd(em, m):
    ops = list(em.ops)
    imm = ops[-1].imm
    d, s1, s2 = (ops[0], ops[1], ops[2]) if len(ops) == 4 else (ops[0], ops[0], ops[1])
    return wrap([ld(em, s1, 'a', 16), ld(em, s2, 'b', 16), 'XMM d = a;',
                 'd.q[0] = a.q[%d]; d.q[1] = b.q[%d];' % (imm & 1, (imm >> 1) & 1), store_dst(em, d)])


@h('pshufd', 'vpshufd', 'vpermilps')
def _pshufd(em, m):
    ops = list(em.ops)
    if ops[-1].type != OP_IMM:
        # vpermilps variable form
        d, a, b = ops
        w = d.size
        st = [ld(em, a, 'a', w), ld(em, b, 'b', w), 'XMM d;']
        st.append('for (int i = 0; i < %d; i++) d.d[i] = a.d[(i & ~3) + (b.d[i] & 3)];' % (w // 4))
        st.append(store_dst(em, d))
        return wrap(st)
    imm = ops[-1].imm
    d, s = ops[0], ops[1]
    w = d.size
    st = [ld(em, s, 'b', w), 'XMM d;']
    for half in range(w // 16):
        o = half * 4
        st.append(' '.join('d.d[%d] = b.d[%d];' % (o + k, o + ((imm >> (2 * k)) & 3)) for k in range(4)))
    st.append(store_dst(em, d))
    return wrap(st)


@h('pshuflw', 'vpshuflw', 'pshufhw', 'vpshufhw')
def _pshuflw(em, m):
    d, s, i = em.ops
    imm = i.imm
    o = 0 if 'lw' in m else 4
    return wrap([ld(em, s, 'b', 16), 'XMM d = b;',
                 ' '.join('d.w[%d] = b.w[%d];' % (o + k, o + ((imm >> (2 * k)) & 3)) for k in range(4)), store_dst(em, d)])


@h('pshufb', 'vpshufb')
def _pshufb(em, m):
    d, s1, s2 = srcs(em)
    w = d.size
    return wrap([ld(em, s1, 'a', w), ld(em, s2, 'b', w), 'XMM d;',
                 'for (int i = 0; i < %d; i++) d.b[i] = (b.b[i] & 0x80) ? 0 : a.b[(i & ~15) + (b.b[i] & 15)];' % w,
                 store_dst(em, d)])


def _unpck(lane, n, hi):
    def f(em, m):
        d, s1, s2 = srcs(em)
        w = d.size
        per = 16 // {'b': 1, 'w': 2, 'd': 4, 'q': 8}[lane]
        st = [ld(em, s1, 'a', w), ld(em, s2, 'b', w), 'XMM d;']
        for half in range(w // 16):
            base = half * per
            off = per // 2 if hi else 0
            for k in range(per // 2):
                st.append('d.%s[%d] = a.%s[%d]; d.%s[%d] = b.%s[%d];' % (lane, base + 2 * k, lane, base + off + k, lane, base + 2 * k + 1, lane, base + off + k))
        st.append(store_dst(em, d))
        return wrap(st)
    return f


for _nm, _l, _hi in [('unpcklps', 'd', 0), ('unpckhps', 'd', 1), ('unpcklpd', 'q', 0), ('unpckhpd', 'q', 1),
                     ('punpcklbw', 'b', 0), ('punpckhbw', 'b', 1), ('punpcklwd', 'w', 0), ('punpckhwd', 'w', 1),
                     ('punpckldq', 'd', 0), ('punpckhdq', 'd', 1), ('punpcklqdq', 'q', 0), ('punpckhqdq', 'q', 1)]:
    SSE[_nm] = SSE['v' + _nm] = _unpck(_l, 0, _hi)


def _pack(src_lane, dst_lane, sat):
    def f(em, m):
        d, s1, s2 = srcs(em)
        n = {'d': 4, 'w': 8}[src_lane]
        st = [ld(em, s1, 'a', 16), ld(em, s2, 'b', 16), 'XMM d;',
              'for (int i = 0; i < %d; i++) { d.%s[i] = %s(a.s%s[i]); d.%s[i + %d] = %s(b.s%s[i]); }' % (
                  n, dst_lane, sat, src_lane, dst_lane, n, sat, src_lane),
              store_dst(em, d)]
        return wrap(st)
    return f


SSE['packssdw'] = SSE['vpackssdw'] = _pack('d', 'w', 'SATS16')
SSE['packusdw'] = SSE['vpackusdw'] = _pack('d', 'w', 'SATU16')
SSE['packsswb'] = SSE['vpacksswb'] = _pack('w', 'b', 'SATS8')
SSE['packuswb'] = SSE['vpackuswb'] = _pack('w', 'b', 'SATU8')


@h('pmaddwd', 'vpmaddwd')
def _pmaddwd(em, m):
    d, s1, s2 = srcs(em)
    return wrap([ld(em, s1, 'a', 16), ld(em, s2, 'b', 16), 'XMM d;',
                 'for (int i = 0; i < 4; i++) d.sd[i] = (int32_t)a.sw[2*i] * b.sw[2*i] + (int32_t)a.sw[2*i+1] * b.sw[2*i+1];',
                 store_dst(em, d)])


@h('pmuludq', 'vpmuludq', 'pmuldq', 'vpmuldq')
def _pmuludq(em, m):
    d, s1, s2 = srcs(em)
    if 'uludq' in m:
        e = '(uint64_t)a.d[2*i] * b.d[2*i]'
    else:
        e = '(uint64_t)((int64_t)a.sd[2*i] * b.sd[2*i])'
    return wrap([ld(em, s1, 'a', 16), ld(em, s2, 'b', 16), 'XMM d;', 'for (int i = 0; i < 2; i++) d.q[i] = %s;' % e, store_dst(em, d)])


def _pshift(lane, bits, kind):
    def f(em, m):
        ops = list(em.ops)
        if len(ops) == 3:
            d, a, c_ = ops
        else:
            d, a, c_ = ops[0], ops[0], ops[1]
        w = d.size
        n = w * 8 // bits
        st = [ld(em, a, 'a', w), 'XMM d;']
        if c_.type == OP_IMM:
            st.append('uint64_t n = %d;' % c_.imm)
        else:
            st.append(ld(em, c_, 'cc', 16) + ' uint64_t n = cc.q[0];')
        if kind == 'l':
            st.append('for (int i = 0; i < %d; i++) d.%s[i] = n >= %d ? 0 : a.%s[i] << n;' % (n, lane, bits, lane))
        elif kind == 'r':
            st.append('for (int i = 0; i < %d; i++) d.%s[i] = n >= %d ? 0 : a.%s[i] >> n;' % (n, lane, bits, lane))
        else:
            st.append('for (int i = 0; i < %d; i++) d.s%s[i] = a.s%s[i] >> (n >= %d ? %d : n);' % (n, lane, lane, bits, bits - 1))
        st.append(store_dst(em, d))
        return wrap(st)
    return f


for _l, _b in (('w', 16), ('d', 32), ('q', 64)):
    SSE['psll' + _l] = SSE['vpsll' + _l] = _pshift(_l, _b, 'l')
    SSE['psrl' + _l] = SSE['vpsrl' + _l] = _pshift(_l, _b, 'r')
    if _l != 'q':
        SSE['psra' + _l] = SSE['vpsra' + _l] = _pshift(_l, _b, 'a')


@h('pslldq', 'vpslldq', 'psrldq', 'vpsrldq')
def _pbyteshift(em, m):
    ops = list(em.ops)
    d, a, c_ = (ops[0], ops[1], ops[2]) if len(ops) == 3 else (ops[0], ops[0], ops[1])
    n = min(c_.imm, 16)
    left = 'll' in m
    st = [ld(em, a, 'a', 16), 'XMM d = {0};']
    if n < 16:
        if left:
            st.append('memcpy(&d.b[%d], &a.b[0], %d);' % (n, 16 - n))
        else:
            st.append('memcpy(&d.b[0], &a.b[%d], %d);' % (n, 16 - n))
    st.append(store_dst(em, d))
    return wrap(st)


@h('pextrb', 'vpextrb', 'pextrw', 'vpextrw', 'pextrd', 'vpextrd', 'pextrq', 'vpextrq', 'extractps', 'vextractps')
def _pextr(em, m):
    d, s, i = em.ops
    lane, n = {'b': ('b', 16), 'w': ('w', 8), 'd': ('d', 4), 'q': ('q', 2), 's': ('d', 4)}[m[-1]]
    v = 'X(%d).%s[%d]' % (xi(em, s), lane, i.imm % n)
    if d.type == OP_REG:
        return [em.wr(d, v, d.size)]
    return [em.wr(d, v, {'b': 1, 'w': 2, 'd': 4, 'q': 8}[lane])]


@h('pinsrb', 'vpinsrb', 'pinsrw', 'vpinsrw', 'pinsrd', 'vpinsrd', 'pinsrq', 'vpinsrq')
def _pinsr(em, m):
    ops = list(em.ops)
    d, a, s, i = (ops[0], ops[1], ops[2], ops[3]) if len(ops) == 4 else (ops[0], ops[0], ops[1], ops[2])
    lane, n, sz = {'b': ('b', 16, 1), 'w': ('w', 8, 2), 'd': ('d', 4, 4), 'q': ('q', 2, 8)}[m[-1]]
    return wrap([ld(em, a, 'a', 16), 'XMM d = a;', 'd.%s[%d] = (%s)%s;' % (lane, i.imm % n, UT[sz], em.rd(s, sz)), store_dst(em, d)])


@h('insertps', 'vinsertps')
def _insertps(em, m):
    ops = list(em.ops)
    d, a, s, i = (ops[0], ops[1], ops[2], ops[3]) if len(ops) == 4 else (ops[0], ops[0], ops[1], ops[2])
    imm = i.imm
    if s.type == OP_MEM:
        src = 'L32(%s)' % em.addr(s)
    else:
        src = 'X(%d).d[%d]' % (xi(em, s), (imm >> 6) & 3)
    st = [ld(em, a, 'a', 16), 'XMM d = a;', 'd.d[%d] = %s;' % ((imm >> 4) & 3, src)]
    for k in range(4):
        if imm & (1 << k):
            st.append('d.d[%d] = 0;' % k)
    st.append(store_dst(em, d))
    return wrap(st)


@h('blendps', 'vblendps', 'blendpd', 'vblendpd')
def _blend(em, m):
    ops = list(em.ops)
    imm = ops[-1].imm
    d, s1, s2 = (ops[0], ops[1], ops[2]) if len(ops) == 4 else (ops[0], ops[0], ops[1])
    lane, n = ('d', d.size // 4) if 'ps' in m else ('q', d.size // 8)
    return wrap([ld(em, s1, 'a', d.size), ld(em, s2, 'b', d.size), 'XMM d = a;',
                 'for (int i = 0; i < %d; i++) if ((%d >> i) & 1) d.%s[i] = b.%s[i];' % (n, imm, lane, lane), store_dst(em, d)])


@h('vblendvps', 'blendvps', 'vblendvpd', 'blendvpd', 'pblendvb', 'vpblendvb')
def _blendv(em, m):
    ops = list(em.ops)
    if len(ops) == 4:
        d, s1, s2, mk = ops
        mask = 'X(%d)' % xi(em, mk)
    else:
        d, s1, s2 = ops[0], ops[0], ops[1]
        mask = 'X(0)'
    if 'ps' in m:
        lane, n, sh = 'd', d.size // 4, 31
    elif 'pd' in m:
        lane, n, sh = 'q', d.size // 8, 63
    else:
        lane, n, sh = 'b', d.size, 7
    return wrap([ld(em, s1, 'a', d.size), ld(em, s2, 'b', d.size), 'XMM mk = %s; XMM d = a;' % mask,
                 'for (int i = 0; i < %d; i++) if ((mk.%s[i] >> %d) & 1) d.%s[i] = b.%s[i];' % (n, lane, sh, lane, lane),
                 store_dst(em, d)])


@h('dpps', 'vdpps')
def _dpps(em, m):
    ops = list(em.ops)
    imm = ops[-1].imm
    d, s1, s2 = (ops[0], ops[1], ops[2]) if len(ops) == 4 else (ops[0], ops[0], ops[1])
    if d.size != 16:
        raise Unsupported('vdpps ymm')
    terms = ['(%d & %d ? a.f[%d] * b.f[%d] : 0.0f)' % (imm, 16 << k, k, k) for k in range(4)]
    return wrap([ld(em, s1, 'a', 16), ld(em, s2, 'b', 16),
                 'float t0 = %s, t1 = %s, t2 = %s, t3 = %s; float s = (t0 + t1) + (t2 + t3);' % tuple(terms),
                 'XMM d; for (int i = 0; i < 4; i++) d.f[i] = (%d >> i) & 1 ? s : 0.0f;' % imm, store_dst(em, d)])


@h('vinsertf128', 'vinserti128')
def _vinsertf128(em, m):
    d, a, s, i = em.ops
    return wrap([ld(em, a, 'a', 32), ld(em, s, 'b', 16), 'XMM d = a;', 'memcpy(&d.b[%d], &b, 16);' % (16 * (i.imm & 1)), 'X(%d) = d;' % xi(em, d)])


@h('vextractf128', 'vextracti128')
def _vextractf128(em, m):
    d, s, i = em.ops
    off = 16 * (i.imm & 1)
    if d.type == OP_MEM:
        return ['STX%s(%s, (XMM *)&X(%d).b[%d], 16);' % (em.stk(d), em.addr(d), xi(em, s), off)]
    return wrap(['XMM d = {0};', 'memcpy(&d, &X(%d).b[%d], 16);' % (xi(em, s), off), 'X(%d) = d;' % xi(em, d)])


@h('vperm2f128', 'vperm2i128')
def _vperm2f128(em, m):
    d, a, b, i = em.ops
    imm = i.imm
    st = [ld(em, a, 'a', 32), ld(em, b, 'b', 32), 'XMM d;']
    for half, sh in ((0, 0), (1, 4)):
        sel = (imm >> sh) & 3
        z = (imm >> (sh + 3)) & 1
        if z:
            st.append('memset(&d.b[%d], 0, 16);' % (16 * half))
        else:
            src = ['a', 'a', 'b', 'b'][sel]
            st.append('memcpy(&d.b[%d], &%s.b[%d], 16);' % (16 * half, src, 16 * (sel & 1)))
    st.append('X(%d) = d;' % xi(em, d))
    return wrap(st)


def _pmovx(src_lane, dst_lane, n, signed):
    def f(em, m):
        d, s = em.ops
        sb = {'b': 1, 'w': 2, 'd': 4}[src_lane]
        sl = ('s' + src_lane) if signed else src_lane
        dl = ('s' + dst_lane) if signed else dst_lane
        return wrap([ld(em, s, 'b', n * sb), 'XMM d;', 'for (int i = 0; i < %d; i++) d.%s[i] = b.%s[i];' % (n, dl, sl), store_dst(em, d)])
    return f


for _s, _d, _n in (('b', 'w', 8), ('b', 'd', 4), ('b', 'q', 2), ('w', 'd', 4), ('w', 'q', 2), ('d', 'q', 2)):
    SSE['pmovzx' + _s + _d] = SSE['vpmovzx' + _s + _d] = _pmovx(_s, _d, _n, False)
    SSE['pmovsx' + _s + _d] = SSE['vpmovsx' + _s + _d] = _pmovx(_s, _d, _n, True)


@h('pcmpistri', 'vpcmpistri', 'pcmpestri', 'vpcmpestri', 'pcmpistrm', 'vpcmpistrm', 'pcmpestrm', 'vpcmpestrm')
def _pcmpstr(em, m):
    a, b, i = em.ops
    imm = i.imm & 0xff
    explicit = 'pcmpe' in m
    lens = '(int64_t)(int32_t)R0 < 0 ? -(int64_t)(int32_t)R0 : (int64_t)(int32_t)R0, (int64_t)(int32_t)R2 < 0 ? -(int64_t)(int32_t)R2 : (int64_t)(int32_t)R2'         if explicit else '-1, -1'
    st = ['extern uint32_t xr_pcmpstr(const XMM *, const XMM *, int64_t, int64_t, uint32_t, int *, uint32_t *);',
          ld(em, a, 'a', 16), ld(em, b, 'b', 16), 'int n; uint32_t fl;',
          'uint32_t r = xr_pcmpstr(&a, &b, %s, 0x%x, &n, &fl);' % (lens, imm),
          'cf = fl & 1; zf = (fl >> 1) & 1; sf = (fl >> 2) & 1; of = (fl >> 3) & 1; pf = 0;']
    if m.endswith('i'):
        idx = ('r ? 31 - __builtin_clz(r) : n' if imm & 0x40 else 'r ? __builtin_ctz(r) : n')
        st.append('R1 = (uint32_t)(%s);' % idx)
    else:
        if imm & 0x40:   # expanded element mask
            st.append('XMM d = {0}; for (int i = 0; i < n; i++) if (r >> i & 1) { if (n == 16) d.b[i] = 0xff; else d.w[i] = 0xffff; }')
        else:
            st.append('XMM d = {0}; d.d[0] = r;')
        st.append('memcpy(&X(0), &d, 16);')
    return wrap(st)


@h('ptest', 'vptest')
def _ptest(em, m):
    a, b = em.ops
    w = a.size
    return wrap([ld(em, a, 'a', w), ld(em, b, 'b', w), 'uint64_t z = 0, cc = 0;',
                 'for (int i = 0; i < %d; i++) { z |= a.q[i] & b.q[i]; cc |= ~a.q[i] & b.q[i]; }' % (w // 8),
                 'zf = z == 0; cf = cc == 0; of = sf = pf = 0;'])


@h('haddps', 'vhaddps')
def _haddps(em, m):
    d, s1, s2 = srcs(em)
    return wrap([ld(em, s1, 'a', 16), ld(em, s2, 'b', 16), 'XMM d;',
                 'd.f[0] = a.f[0] + a.f[1]; d.f[1] = a.f[2] + a.f[3]; d.f[2] = b.f[0] + b.f[1]; d.f[3] = b.f[2] + b.f[3];',
                 store_dst(em, d)])


@h('movshdup', 'vmovshdup', 'movsldup', 'vmovsldup')
def _movshdup(em, m):
    d, s = em.ops
    o = 1 if 'shdup' in m else 0
    return wrap([ld(em, s, 'b', d.size), 'XMM d;', 'for (int i = 0; i < %d; i += 2) { d.d[i] = b.d[i + %d]; d.d[i + 1] = b.d[i + %d]; }' % (d.size // 4, o, o),
                 store_dst(em, d)])


@h('palignr', 'vpalignr')
def _palignr(em, m):
    ops = list(em.ops)
    d, a, b, i = (ops[0], ops[1], ops[2], ops[3]) if len(ops) == 4 else (ops[0], ops[0], ops[1], ops[2])
    return wrap([ld(em, a, 'a', 16), ld(em, b, 'b', 16), 'uint8_t t[32]; memcpy(t, &b, 16); memcpy(t + 16, &a, 16);',
                 'XMM d = {0}; for (int i = 0; i < 16; i++) d.b[i] = (i + %d) < 32 ? t[i + %d] : 0;' % (i.imm, i.imm),
                 store_dst(em, d)])
