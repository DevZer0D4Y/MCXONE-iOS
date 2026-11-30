"""MMX semantics (64-bit mm registers, kept in Ctx.mm[]).

Only reached for instructions with an mm operand (and emms); the same
mnemonics on xmm registers go through sse.py."""
from sem import Unsupported, OP_REG, OP_IMM, OP_MEM

MMU = 'union { uint64_t q; uint32_t d[2]; int32_t sd[2]; uint16_t w[4]; int16_t sw[4]; uint8_t b[8]; int8_t sb[8]; }'


def is_mm(em, op):
    return op.type == OP_REG and em.reg(op)[0] == 'm'


def uses_mmx(em):
    return em.ins.mnemonic == 'emms' or any(is_mm(em, o) for o in em.ops)


def src64(em, op):
    if is_mm(em, op):
        return 'c->mm[%d]' % em.reg(op)[1]
    if op.type == OP_MEM:
        return 'L64(%s)' % em.addr(op)
    if op.type == OP_IMM:
        return '0x%xull' % (op.imm & 0xffffffffffffffff)
    return em.rd(op, 8 if op.size == 8 else 4)


def dst_mm(em, op):
    if not is_mm(em, op):
        raise Unsupported('mmx dst')
    return 'c->mm[%d]' % em.reg(op)[1]


SHIFTS = {  # mnemonic: (lane, signed?, left?, bits)
    'psraw': ('sw', 1, 0, 16), 'psrad': ('sd', 1, 0, 32),
    'psrlw': ('w', 0, 0, 16), 'psrld': ('d', 0, 0, 32), 'psrlq': ('q', 0, 0, 64),
    'psllw': ('w', 0, 1, 16), 'pslld': ('d', 0, 1, 32), 'psllq': ('q', 0, 1, 64),
}
LANES = {  # mnemonic: (lane, count, expr over a, b)
    'paddb': ('b', 8, 'a.b[i] + b.b[i]'), 'paddw': ('w', 4, 'a.w[i] + b.w[i]'), 'paddd': ('d', 2, 'a.d[i] + b.d[i]'),
    'psubb': ('b', 8, 'a.b[i] - b.b[i]'), 'psubw': ('w', 4, 'a.w[i] - b.w[i]'), 'psubd': ('d', 2, 'a.d[i] - b.d[i]'),
    'paddsw': ('w', 4, 'SATS16((int)a.sw[i] + b.sw[i])'), 'psubsw': ('w', 4, 'SATS16((int)a.sw[i] - b.sw[i])'),
    'pmullw': ('w', 4, 'a.w[i] * b.w[i]'), 'pmulhw': ('w', 4, '(uint16_t)(((int32_t)a.sw[i] * b.sw[i]) >> 16)'),
    'pcmpeqw': ('w', 4, 'a.w[i] == b.w[i] ? 0xffff : 0'), 'pcmpgtw': ('w', 4, 'a.sw[i] > b.sw[i] ? 0xffff : 0'),
}
BITWISE = {'pxor': '^', 'por': '|', 'pand': '&'}


def translate(em, m):
    if m == 'emms':
        return []
    ops = em.ops
    if m == 'movd':
        d, s = ops
        if is_mm(em, d):
            v = 'L32(%s)' % em.addr(s) if s.type == OP_MEM else em.rd(s, 4)
            return ['%s = (uint32_t)(%s);' % (dst_mm(em, d), v)]
        return [em.wr(d, '(uint32_t)c->mm[%d]' % em.reg(s)[1], 4)]
    if m == 'movq':
        d, s = ops
        if is_mm(em, d):
            return ['%s = %s;' % (dst_mm(em, d), src64(em, s))]
        if d.type == OP_MEM:
            return ['S64(%s, c->mm[%d]);' % (em.addr(d), em.reg(s)[1])]
        return [em.wr(d, 'c->mm[%d]' % em.reg(s)[1], 8)]
    d = dst_mm(em, ops[0])
    if m in SHIFTS:
        lane, sgn, left, bits = SHIFTS[m]
        cnt = '(uint64_t)%s' % src64(em, ops[1])
        n = 64 // bits
        if sgn:
            body = 'r.%s[i] = (n > %d) ? (r.%s[i] < 0 ? -1 : 0) : r.%s[i] >> n;' % (lane, bits - 1, lane, lane)
        else:
            body = 'r.%s[i] = (n > %d) ? 0 : (%s)(r.%s[i] %s n);' % (lane, bits - 1, {'w': 'uint16_t', 'd': 'uint32_t', 'q': 'uint64_t'}[lane],
                                                                   lane, '<<' if left else '>>')
        return ['{ %s r; r.q = %s; uint64_t n = %s; for (int i = 0; i < %d; i++) %s %s = r.q; }' % (MMU, d, cnt, n, body, d)]
    if m in BITWISE:
        return ['%s = %s %s %s;' % (d, d, BITWISE[m], src64(em, ops[1]))]
    if m == 'pandn':
        return ['%s = ~%s & %s;' % (d, d, src64(em, ops[1]))]
    if m == 'packssdw':
        return ['{ %s a, b, r; a.q = %s; b.q = %s; r.sw[0] = SATS16(a.sd[0]); r.sw[1] = SATS16(a.sd[1]); '
                'r.sw[2] = SATS16(b.sd[0]); r.sw[3] = SATS16(b.sd[1]); %s = r.q; }' % (MMU, d, src64(em, ops[1]), d)]
    if m == 'packsswb':
        return ['{ %s a, b, r; a.q = %s; b.q = %s; for (int i = 0; i < 4; i++) { r.sb[i] = SATS8(a.sw[i]); r.sb[i + 4] = SATS8(b.sw[i]); } '
                '%s = r.q; }' % (MMU, d, src64(em, ops[1]), d)]
    if m in LANES:
        lane, n, expr = LANES[m]
        return ['{ %s a, b; a.q = %s; b.q = %s; for (int i = 0; i < %d; i++) a.%s[i] = %s; %s = a.q; }' % (MMU, d, src64(em, ops[1]), n, lane, expr, d)]
    raise Unsupported('mmx ' + m)
