"""DXBC -> HLSL / Metal Shading Language.

Registers are untyped 32-bit lanes; they are kept as uint4 and bit-cast per
instruction.  (Keeping them in float variables lets HLSL/Metal compilers treat
integer bit patterns as denormal floats and flush them to zero.)  Stage interfaces go through per-semantic struct
fields:  HLSL keeps the original signature (so the PC build can validate the
translation against the title's own shaders), Metal links vertex outputs to
fragment inputs by [[user(SEMANTICn)]] with full 4-component fields.

Metal binding convention (gfx_metal.m must match):
  constant buffer bN -> [[buffer(N)]], N < 14
  vertex buffer slot S -> [[buffer(16 + S)]] (vertex descriptor), attribute = input register
  texture tN -> [[texture(N)]], sampler sN -> [[sampler(N)]]
"""
import struct
import dxbc
from dxbc import T_TEMP, T_INPUT, T_OUTPUT, T_INDEXABLE_TEMP, T_IMM32, T_SAMPLER, T_RESOURCE, T_CB, T_ICB, T_NULL, T_OUTPUT_DEPTH

SW = 'xyzw'


class Unsupported(Exception):
    pass


def f32(bits):
    v = struct.unpack('<f', struct.pack('<I', bits & 0xffffffff))[0]
    if v != v or v in (float('inf'), float('-inf')):
        return None
    r = '%.9g' % v
    if 'e' not in r and '.' not in r:
        r += '.0'
    return r + 'f' if 'e' in r or '.' in r else r


class Xlat:
    def __init__(self, sh, lang):
        self.s = sh
        self.lang = lang
        self.out = []
        self.depth = 1
        self.msl = lang == 'msl'

    # ------------------------------------------------------------ helpers
    def vt(self, t, n):
        base = {'f': 'float', 'i': 'int', 'u': 'uint'}[t]
        return base if n == 1 else '%s%d' % (base, n)

    def cast(self, e, frm, to, n):
        """bit-cast expression e (type frm, width n) to type to"""
        if frm == to:
            return e
        if self.msl:
            return 'as_type<%s>(%s)' % (self.vt(to, n), e)
        return {'f': 'asfloat', 'i': 'asint', 'u': 'asuint'}[to] + '(' + e + ')'

    def emit(self, line):
        self.out.append('    ' * self.depth + line)

    def index_expr(self, imm, rel):
        if rel is None:
            return str(imm)
        r = self.src(rel, [0], 'i')
        return '%s + %d' % (r, imm) if imm else r

    def reg_base(self, o):
        """storage expression (float4) for a register operand"""
        t = o.type
        if t == T_TEMP:
            return 'r%d' % o.index[0][0]
        if t == T_INPUT:
            return 'v%d' % o.index[0][0]
        if t == T_OUTPUT:
            return 'o%d' % o.index[0][0]
        if t == T_INDEXABLE_TEMP:
            return 'x%d[%s]' % (o.index[0][0], self.index_expr(*o.index[1]))
        if t == T_CB:
            return 'cb%d[%s]' % (o.index[0][0], self.index_expr(*o.index[1]))
        if t == T_ICB:
            return 'icb[%s]' % self.index_expr(*o.index[0])
        if t == T_OUTPUT_DEPTH:
            return 'oDepth'
        raise Unsupported('operand type %d' % t)

    def src(self, o, comps, typ):
        """source operand o, taking components `comps` (positions into its swizzle), as type typ"""
        n = len(comps)
        if o.type == T_IMM32:
            vals = [o.imm[o.comps()[c] if o.ncomp == 4 else 0] for c in comps]
            lits = []
            for v in vals:
                if typ == 'f':
                    l = f32(v)
                    lits.append(l if l is not None else self.cast('0x%xu' % v, 'u', 'f', 1))
                elif typ == 'i':
                    sv = v - (1 << 32) if v & 0x80000000 else v
                    lits.append('(%d)' % sv if sv >= -2147483647 else '(int)0x80000000u')
                else:
                    lits.append('0x%xu' % v)
            e = lits[0] if n == 1 else '%s(%s)' % (self.vt(typ, n), ', '.join(lits))
        else:
            base = self.reg_base(o)
            sel = o.comps()
            if o.type == T_OUTPUT_DEPTH:
                e = self.cast(base, 'f', typ, 1)   # oDepth is a float
                if n > 1:
                    e = '%s(%s)' % (self.vt(typ, n), e)
            else:
                e = self.cast('%s.%s' % (base, ''.join(SW[sel[c]] for c in comps)), 'u', typ, n)
        if o.abs:
            e = 'abs(%s)' % e
        if o.neg:
            e = '(-%s)' % e
        return e

    def dst_comps(self, d):
        return [i for i in range(4) if d.mask >> i & 1] if d.ncomp == 4 else [0]

    def store(self, d, e, typ, comps, sat=False):
        """write expression e (type typ, width len(comps)) to destination d"""
        if d.type == T_NULL:
            return
        n = len(comps)
        if sat and typ == 'f':
            e = 'saturate(%s)' % e
        if d.type == T_OUTPUT_DEPTH:
            self.emit('oDepth = %s;' % self.cast(e, typ, 'f', 1))
            return
        self.emit('%s.%s = %s;' % (self.reg_base(d), ''.join(SW[c] for c in comps), self.cast(e, typ, 'u', n)))

    # ------------------------------------------------------------ instructions
    FBIN = {'add': '+', 'mul': '*', 'div': '/'}
    IBIN = {'iadd': ('i', '+'), 'and': ('u', '&'), 'or': ('u', '|'), 'xor': ('u', '^'), 'imul': ('i', '*'), 'umul': ('u', '*')}
    FCMP = {'lt': '<', 'ge': '>=', 'eq': '==', 'ne': '!='}
    ICMP = {'ieq': ('i', '=='), 'ine': ('i', '!='), 'ige': ('i', '>='), 'ilt': ('i', '<'), 'uge': ('u', '>='), 'ult': ('u', '<')}
    FUN = {'exp': 'exp2', 'log': 'log2', 'rsq': 'rsqrt', 'sqrt': 'sqrt', 'round_ni': 'floor', 'round_pi': 'ceil',
           'round_z': 'trunc', 'deriv_rtx': None, 'deriv_rty': None, 'frc': None, 'round_ne': None}

    def mask_of(self, b, n):
        return '(%s(%s) * 0xffffffffu)' % (self.vt('u', n), b)

    def sel(self, cond, a, b, n):
        if self.msl:
            return 'select(%s, %s, %s)' % (b, a, cond)
        return '((%s) ? %s : %s)' % (cond, a, b)

    def insn(self, ins):
        nm = ins.name
        ops = ins.ops
        if nm in ('ret',):
            if self.depth > 1 or ins is not self.s.insns[-1]:
                self.epilogue()
            return
        if nm == 'retc':
            self.emit('if (%s) {' % self.test(ins, ops[0]))
            self.depth += 1
            self.epilogue()
            self.depth -= 1
            self.emit('}')
            return
        if nm == 'if':
            self.emit('if (%s) {' % self.test(ins, ops[0]))
            self.depth += 1
            return
        if nm == 'else':
            self.depth -= 1
            self.emit('} else {')
            self.depth += 1
            return
        if nm in ('endif', 'endloop', 'endswitch'):
            self.depth -= 1
            self.emit('}')
            return
        if nm == 'loop':
            self.emit('while (true) {')
            self.depth += 1
            return
        if nm == 'break':
            self.emit('break;')
            return
        if nm == 'continue':
            self.emit('continue;')
            return
        if nm == 'breakc':
            self.emit('if (%s) break;' % self.test(ins, ops[0]))
            return
        if nm == 'continuec':
            self.emit('if (%s) continue;' % self.test(ins, ops[0]))
            return
        if nm == 'switch':
            self.emit('switch (%s) {' % self.src(ops[0], [0], 'i'))
            self.depth += 1
            return
        if nm == 'case':
            self.emit('case %s:' % self.src(ops[0], [0], 'i'))
            return
        if nm == 'default':
            self.emit('default:')
            return
        if nm == 'discard':
            self.emit('if (%s) %s' % (self.test(ins, ops[0]), 'discard_fragment();' if self.msl else 'discard;'))
            return
        if nm in ('nop', 'label', 'customdata'):
            return

        d = ops[0]
        dc = self.dst_comps(d)
        n = len(dc)
        sat = ins.sat
        if nm in self.FBIN:
            self.store(d, '%s %s %s' % (self.src(ops[1], dc, 'f'), self.FBIN[nm], self.src(ops[2], dc, 'f')), 'f', dc, sat)
        elif nm == 'mad':
            self.store(d, '%s * %s + %s' % tuple(self.src(o, dc, 'f') for o in ops[1:4]), 'f', dc, sat)
        elif nm in ('min', 'max'):
            self.store(d, '%s(%s, %s)' % (nm, self.src(ops[1], dc, 'f'), self.src(ops[2], dc, 'f')), 'f', dc, sat)
        elif nm in ('dp2', 'dp3', 'dp4'):
            k = int(nm[2])
            e = 'dot(%s, %s)' % (self.src(ops[1], list(range(k)), 'f'), self.src(ops[2], list(range(k)), 'f'))
            self.store(d, e if n == 1 else '%s(%s)' % (self.vt('f', n), e), 'f', dc, sat)
        elif nm == 'mov':
            self.store(d, self.src(ops[1], dc, 'f'), 'f', dc, sat)
        elif nm == 'movc':
            c = self.src(ops[1], dc, 'u')
            zero = '0u' if n == 1 else '%s(0u)' % self.vt('u', n)
            self.store(d, self.sel('%s != %s' % (c, zero), self.src(ops[2], dc, 'f'), self.src(ops[3], dc, 'f'), n), 'f', dc, sat)
        elif nm in self.FCMP:
            self.store(d, self.mask_of('%s %s %s' % (self.src(ops[1], dc, 'f'), self.FCMP[nm], self.src(ops[2], dc, 'f')), n), 'u', dc)
        elif nm in self.ICMP:
            t, o = self.ICMP[nm]
            self.store(d, self.mask_of('%s %s %s' % (self.src(ops[1], dc, t), o, self.src(ops[2], dc, t)), n), 'u', dc)
        elif nm in self.IBIN and nm not in ('imul', 'umul'):
            t, o = self.IBIN[nm]
            self.store(d, '%s %s %s' % (self.src(ops[1], dc, t), o, self.src(ops[2], dc, t)), t, dc)
        elif nm in ('imul', 'umul'):   # (hi, lo, a, b): only the low half is supported
            t = 'i' if nm == 'imul' else 'u'
            if ops[0].type != T_NULL:
                raise Unsupported('imul high result')
            dc = self.dst_comps(ops[1])
            self.store(ops[1], '%s * %s' % (self.src(ops[2], dc, t), self.src(ops[3], dc, t)), t, dc)
        elif nm in ('imad', 'umad'):
            t = nm[0] if nm[0] == 'i' else 'u'
            self.store(d, '%s * %s + %s' % tuple(self.src(o, dc, t) for o in ops[1:4]), t, dc)
        elif nm in ('imin', 'imax', 'umin', 'umax'):
            t = 'i' if nm[0] == 'i' else 'u'
            self.store(d, '%s(%s, %s)' % (nm[1:], self.src(ops[1], dc, t), self.src(ops[2], dc, t)), t, dc)
        elif nm in ('ishl', 'ishr', 'ushr'):
            t = 'u' if nm == 'ushr' else 'i'
            o = '<<' if nm == 'ishl' else '>>'
            self.store(d, '%s %s (%s & 31u)' % (self.src(ops[1], dc, t), o, self.src(ops[2], dc, 'u')), t, dc)
        elif nm == 'not':
            self.store(d, '~%s' % self.src(ops[1], dc, 'u'), 'u', dc)
        elif nm == 'ineg':
            self.store(d, '-%s' % self.src(ops[1], dc, 'i'), 'i', dc)
        elif nm in ('itof', 'utof'):
            self.store(d, '%s(%s)' % (self.vt('f', n), self.src(ops[1], dc, nm[0])), 'f', dc, sat)
        elif nm in ('ftoi', 'ftou'):
            t = nm[3]
            self.store(d, '%s(%s)' % (self.vt(t, n), self.src(ops[1], dc, 'f')), t, dc)
        elif nm in ('udiv',):
            q, r = ops[0], ops[1]
            dc = self.dst_comps(q if q.type != T_NULL else r)
            a, b = self.src(ops[2], dc, 'u'), self.src(ops[3], dc, 'u')
            self.store(q, '%s / %s' % (a, b), 'u', dc)
            self.store(r, '%s %% %s' % (a, b), 'u', self.dst_comps(r) if r.type != T_NULL else dc)
        elif nm == 'sincos':
            s_, c_ = ops[0], ops[1]
            if s_.type != T_NULL:
                dc = self.dst_comps(s_)
                self.store(s_, 'sin(%s)' % self.src(ops[2], dc, 'f'), 'f', dc, sat)
            if c_.type != T_NULL:
                dc = self.dst_comps(c_)
                self.store(c_, 'cos(%s)' % self.src(ops[2], dc, 'f'), 'f', dc, sat)
        elif nm in self.FUN:
            a = self.src(ops[1], dc, 'f')
            fn = {'deriv_rtx': 'dfdx' if self.msl else 'ddx', 'deriv_rty': 'dfdy' if self.msl else 'ddy',
                  'frc': 'fract' if self.msl else 'frac', 'round_ne': 'rint' if self.msl else 'round'}.get(nm) or self.FUN[nm]
            self.store(d, '%s(%s)' % (fn, a), 'f', dc, sat)
        elif nm in ('sample', 'sample_l', 'sample_b', 'sample_d'):
            self.sample(ins, d, dc)
        elif nm == 'ld':
            self.load(ins, d, dc)
        else:
            raise Unsupported(nm)

    def test(self, ins, o):
        c = self.src(o, [0], 'u')
        return '%s %s 0u' % (c, '!=' if ins.test_nz else '==')

    def tex_coord_n(self, t):
        dim = self.s.resources.get(t, (3, 0))[0]
        return {1: 1, 2: 1, 3: 2, 4: 2, 5: 3, 6: 3, 7: 2, 8: 3, 10: 4}.get(dim, 2)

    def sample(self, ins, d, dc):
        o = ins.ops
        t, smp = o[2].index[0][0], o[3].index[0][0]
        dim = self.s.resources.get(t, (3, 0))[0]
        nc = self.tex_coord_n(t)
        uv = self.src(o[1], list(range(nc)), 'f')
        off = ins.offsets
        has_off = any(off) and dim in (3, 8)
        offs = 'int2(%d, %d)' % off[:2]
        nm = ins.name
        if self.msl:
            args = []
            if dim == 8:      # 2D array: (uv, slice)
                args = [self.src(o[1], [0, 1], 'f'), 'uint(rint(%s))' % self.src(o[1], [2], 'f')]
            else:
                args = [uv]
            if nm == 'sample_l':
                args.append('level(%s)' % self.src(o[4], [0], 'f'))
            elif nm == 'sample_b':
                args.append('bias(%s)' % self.src(o[4], [0], 'f'))
            elif nm == 'sample_d':
                k = 'gradient2d' if dim in (3, 8) else 'gradientcube' if dim == 6 else 'gradient3d'
                args.append('%s(%s, %s)' % (k, self.src(o[4], list(range(nc)) if dim != 8 else [0, 1], 'f'),
                                             self.src(o[5], list(range(nc)) if dim != 8 else [0, 1], 'f')))
            if has_off:
                args.append(offs)
            e = 't%d.sample(s%d, %s)' % (t, smp, ', '.join(args))
        else:
            fn = {'sample': 'Sample', 'sample_l': 'SampleLevel', 'sample_b': 'SampleBias', 'sample_d': 'SampleGrad'}[nm]
            args = ['s%d' % smp, uv]
            if nm in ('sample_l', 'sample_b'):
                args.append(self.src(o[4], [0], 'f'))
            elif nm == 'sample_d':
                gn = 2 if dim in (3, 8) else 3
                args += [self.src(o[4], list(range(gn)), 'f'), self.src(o[5], list(range(gn)), 'f')]
            if has_off:
                args.append(offs)
            e = 't%d.%s(%s)' % (t, fn, ', '.join(args))
        self.tex_result(e, o[2], d, dc, ins.sat)

    def load(self, ins, d, dc):
        o = ins.ops
        t = o[2].index[0][0]
        dim = self.s.resources.get(t, (3, 0))[0]
        if dim == 1:   # buffer
            c = self.src(o[1], [0], 'i')
            e = ('t%d.read(uint(%s))' if self.msl else 't%d.Load(%s)') % (t, c)
        else:
            if self.msl:
                e = 't%d.read(uint2(%s), uint(%s))' % (t, self.src(o[1], [0, 1], 'i'), self.src(o[1], [3], 'i'))
            else:
                e = 't%d.Load(int3(%s, %s))' % (t, self.src(o[1], [0, 1], 'i'), self.src(o[1], [3], 'i'))
        self.tex_result(e, o[2], d, dc, ins.sat)

    def tex_result(self, e, res, d, dc, sat):
        rt = self.res_type(res.index[0][0])
        tmp = '%s(%s)' % (self.vt(rt, 4), e)
        sw = res.comps()
        self.emit('{ %s t_ = %s;' % (self.vt(rt, 4), tmp))
        self.depth += 1
        self.store(d, 't_.%s' % ''.join(SW[sw[c]] for c in dc), rt, dc, sat)
        self.depth -= 1
        self.emit('}')

    def res_type(self, t):
        rt = self.s.resources.get(t, (3, 0x5555))[1] & 0xf
        return {3: 'i', 4: 'u'}.get(rt, 'f')   # 1 unorm 2 snorm 3 sint 4 uint 5 float

    # ------------------------------------------------------------ declarations / interface
    def ftype(self, ct, n=4):
        return self.vt({1: 'u', 2: 'i'}.get(ct, 'f'), n)

    def sem(self, e):
        return '%s%d' % (e.name.upper(), e.index)

    def fieldname(self, e):
        return 'f_%s%d' % (e.name.replace('_', ''), e.index)

    def epilogue(self):
        self.emit('return output_(%s);' % self.out_args)

    def translate(self):
        s = self.s
        L = []
        msl = self.msl
        if msl:
            L += ['#include <metal_stdlib>', 'using namespace metal;', '']
        if s.icb:
            n = len(s.icb) // 4
            vals = ', '.join('%s(%s)' % ('uint4', ', '.join('0x%xu' % v for v in s.icb[4 * i:4 * i + 4])) for i in range(n))
            L.append('%s uint4 icb[%d] = { %s };' % ('constant' if msl else 'static const', n, vals))
        if not msl:
            for b, size in sorted(s.cbs.items()):
                L.append('cbuffer CB%d : register(b%d) { uint4 cb%d[%d]; };' % (b, b, b, max(size, 1)))
            for t, (dim, rt) in sorted(s.resources.items()):
                tt = {1: 'Buffer', 2: 'Texture1D', 3: 'Texture2D', 5: 'Texture3D', 6: 'TextureCube', 7: 'Texture1DArray',
                      8: 'Texture2DArray'}.get(dim, 'Texture2D')
                L.append('%s<%s> t%d : register(t%d);' % (tt, self.vt(self.res_type(t), 4), t, t))
            for smp in sorted(s.samplers):
                L.append('SamplerState s%d : register(s%d);' % (smp, smp))
        L.append('')
        stage = s.stage
        # ---- input struct
        ins_ = [e for e in s.isgn]
        outs = [e for e in s.osgn]
        # Metal: system values (vertex_id / instance_id) are entry parameters, not stage_in fields
        fields = [e for e in ins_ if not (msl and stage == 'vs' and e.sv in (6, 8))]
        self.stage_fields = bool(fields)
        if fields or not msl:
            L.append('struct In_ {')
            for e in fields:
                L.append('    ' + self.in_field(e, stage))
            if not fields:
                L.append('    uint dummy_ : SV_VertexID;')   # HLSL needs a non-empty struct; unused
            L.append('};')
        L.append('struct Out_ {')
        for e in outs:
            L.append('    ' + self.out_field(e, stage))
        L.append('};')
        L.append('')
        # ---- output packing function
        nout = max([e.reg for e in outs if e.sv in (0, 1) or e.name.upper().startswith('SV_TARGET')] + [-1]) + 1
        oregs = sorted(set(e.reg for e in outs if not e.name.upper() == 'SV_DEPTH'))
        params = ['uint4 o%d' % r for r in oregs] + (['float oDepth'] if any(e.name.upper() == 'SV_DEPTH' for e in outs) else [])
        self.out_args = ', '.join(['o%d' % r for r in oregs] + (['oDepth'] if any(e.name.upper() == 'SV_DEPTH' for e in outs) else []))
        L.append('static inline Out_ output_(%s) {' % ', '.join(params) if msl else 'Out_ output_(%s) {' % ', '.join(params))
        L.append('    Out_ out_;')
        for e in outs:
            fn = self.fieldname(e)
            if e.name.upper() == 'SV_DEPTH':
                L.append('    out_.%s = oDepth;' % fn)
                continue
            n = 4 if (msl and stage == 'vs' and e.sv == 0) else e.ncomp
            ot = {1: 'u', 2: 'i'}.get(e.comptype, 'f')
            comps = list(range(e.first, e.first + e.ncomp)) if not (msl and stage == 'vs' and e.sv == 0) else [0, 1, 2, 3]
            if msl and stage == 'vs' and e.sv == 0:
                src = 'o%d' % e.reg
                L.append('    out_.%s = %s;' % (fn, self.cast(src, 'u', ot, 4)))
            else:
                src = 'o%d.%s' % (e.reg, ''.join(SW[c] for c in comps))
                L.append('    out_.%s = %s;' % (fn, self.cast(src, 'u', ot, n)))
        L.append('    return out_;')
        L.append('}')
        L.append('')
        # ---- entry point
        res_params = []
        if msl:
            for b in sorted(s.cbs):
                res_params.append('constant uint4 *cb%d [[buffer(%d)]]' % (b, b))
            for t, (dim, rt) in sorted(s.resources.items()):
                tt = {1: 'texture_buffer', 2: 'texture1d', 3: 'texture2d', 5: 'texture3d', 6: 'texturecube',
                      7: 'texture1d_array', 8: 'texture2d_array'}.get(dim, 'texture2d')
                res_params.append('%s<%s> t%d [[texture(%d)]]' % (tt, {'f': 'float', 'i': 'int', 'u': 'uint'}[self.res_type(t)], t, t))
            for smp in sorted(s.samplers):
                res_params.append('sampler s%d [[sampler(%d)]]' % (smp, smp))
            kind = {'vs': 'vertex', 'ps': 'fragment'}[stage]
            params = []
            if self.stage_fields:
                params.append('In_ in_ [[stage_in]]')
            if stage == 'vs' and any(e.sv == 6 for e in ins_):
                params.append('uint vid_ [[vertex_id]]')
            if stage == 'vs' and any(e.sv == 8 for e in ins_):
                params.append('uint iid_ [[instance_id]]')
            L.append('%s Out_ %s(%s) {' % (kind, self.entry, ', '.join(params + res_params)))
        else:
            L.append('Out_ main(In_ in_) {')
        # registers
        nin = max([e.reg for e in ins_] + [-1]) + 1
        for r in range(nin):
            L.append('    uint4 v%d = uint4(0u, 0u, 0u, 0u);' % r)
        for e in ins_:
            if msl and stage == 'vs' and e.sv in (6, 8):
                src = 'vid_' if e.sv == 6 else 'iid_'
                L.append('    v%d.%s = %s;' % (e.reg, SW[e.first], src))
                continue
            comps = list(range(e.first, e.first + e.ncomp))
            fld = 'in_.%s' % self.fieldname(e)
            t = {1: 'u', 2: 'i'}.get(e.comptype, 'f')
            if e.sv == 9 and e.name.upper() == 'SV_ISFRONTFACE':   # bool -> D3D 0xffffffff / 0
                L.append('    v%d.%s = %s;' % (e.reg, SW[e.first], '(%s ? 0xffffffffu : 0u)' % fld))
                continue
            fn_ = self.field_n(e, stage, 'in')
            sel = '' if fn_ == len(comps) else '.' + 'xyzw'[:len(comps)] if fn_ == 4 else ''
            if fn_ == 4 and len(comps) < 4:
                sel = '.' + ''.join(SW[c] for c in comps) if msl and stage == 'ps' and e.sv == 0 else '.' + 'xyzw'[:len(comps)]
            L.append('    v%d.%s = %s;' % (e.reg, ''.join(SW[c] for c in comps), self.cast(fld + sel, t, 'u', len(comps))))
        for r in oregs:
            L.append('    uint4 o%d = uint4(0u, 0u, 0u, 0u);' % r)
        if any(e.name.upper() == 'SV_DEPTH' for e in outs):
            L.append('    float oDepth = 0.0f;')
        for r in range(s.temps):
            L.append('    uint4 r%d = uint4(0u, 0u, 0u, 0u);' % r)
        for x, (size, comps) in sorted(s.itemps.items()):
            L.append('    uint4 x%d[%d];' % (x, size))
        self.out = []
        self.depth = 1
        for ins in s.insns:
            self.insn(ins)
        if not s.insns or s.insns[-1].name != 'ret' or self.depth != 1:
            pass
        self.emit('return output_(%s);' % self.out_args)
        L += self.out
        L.append('}')
        return '\n'.join(L) + '\n'

    def field_n(self, e, stage, side):
        """component count of the interface field for element e"""
        if self.msl and e.sv == 0 and ((stage == 'ps' and side == 'in') or (stage == 'vs' and side == 'out')):
            return 4   # Metal user() varyings: always 4 components so both stages agree
        return e.ncomp

    def in_field(self, e, stage):
        fn = self.fieldname(e)
        n = self.field_n(e, stage, 'in')
        ty = self.ftype(e.comptype, n)
        if self.msl:
            if stage == 'vs':
                return '%s %s [[attribute(%d)]];' % (ty, fn, e.reg)
            if e.sv == 1:
                return 'float4 %s [[position]];' % fn
            if e.sv == 9:
                return 'bool %s [[front_facing]];' % fn
            interp = self.s.inputs.get(e.reg, (2, 0))[0]
            q = {1: ' [[flat]]', 3: ' [[centroid_perspective]]', 4: ' [[center_no_perspective]]',
                 5: ' [[centroid_no_perspective]]', 6: ' [[sample_perspective]]', 7: ' [[sample_no_perspective]]'}.get(interp, '')
            if e.comptype in (1, 2):
                q = ' [[flat]]'
            return '%s %s [[user(%s)]]%s;' % (ty, fn, self.sem(e), q)
        interp = self.s.inputs.get(e.reg, (0, 0))[0] if stage == 'ps' else 0
        q = {1: 'nointerpolation ', 3: 'centroid ', 4: 'noperspective ', 5: 'noperspective centroid ', 6: 'sample '}.get(interp, '')
        if e.sv == 9:
            return 'bool %s : SV_IsFrontFace;' % fn
        return '%s%s %s : %s;' % (q, ty, fn, e.name + str(e.index))

    def out_field(self, e, stage):
        fn = self.fieldname(e)
        if e.name.upper() == 'SV_DEPTH':
            return 'float %s %s;' % (fn, '[[depth(any)]]' if self.msl else ': SV_Depth')
        n = self.field_n(e, stage, 'out')
        ty = self.ftype(e.comptype, n)
        if self.msl:
            if e.sv == 1:
                return 'float4 %s [[position]];' % fn
            if stage == 'ps':
                return '%s %s [[color(%d)]];' % (ty, fn, e.index)
            return '%s %s [[user(%s)]];' % (ty, fn, self.sem(e))
        return '%s %s : %s;' % (ty, fn, e.name + str(e.index))


def translate(data, lang, entry='main0'):
    sh = dxbc.parse(data)
    x = Xlat(sh, lang)
    x.entry = entry
    return x.translate(), sh


if __name__ == '__main__':
    import sys
    src, sh = translate(open(sys.argv[1], 'rb').read(), sys.argv[2] if len(sys.argv) > 2 else 'hlsl')
    print(src)
