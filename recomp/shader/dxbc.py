"""DXBC (shader model 4/5) container and token-stream parser.

Produces a Shader with signatures, declarations and a flat instruction list;
xlat.py turns that into HLSL (for validation on the PC build) or Metal."""
import struct

OPCODES = {
    0: 'add', 1: 'and', 2: 'break', 3: 'breakc', 4: 'call', 5: 'callc', 6: 'case', 7: 'continue', 8: 'continuec',
    9: 'cut', 10: 'default', 11: 'deriv_rtx', 12: 'deriv_rty', 13: 'discard', 14: 'div', 15: 'dp2', 16: 'dp3', 17: 'dp4',
    18: 'else', 19: 'emit', 20: 'emitthencut', 21: 'endif', 22: 'endloop', 23: 'endswitch', 24: 'eq', 25: 'exp',
    26: 'frc', 27: 'ftoi', 28: 'ftou', 29: 'ge', 30: 'iadd', 31: 'if', 32: 'ieq', 33: 'ige', 34: 'ilt', 35: 'imad',
    36: 'imax', 37: 'imin', 38: 'imul', 39: 'ine', 40: 'ineg', 41: 'ishl', 42: 'ishr', 43: 'itof', 44: 'label',
    45: 'ld', 46: 'ld_ms', 47: 'log', 48: 'loop', 49: 'lt', 50: 'mad', 51: 'min', 52: 'max', 53: 'customdata',
    54: 'mov', 55: 'movc', 56: 'mul', 57: 'ne', 58: 'nop', 59: 'not', 60: 'or', 61: 'resinfo', 62: 'ret', 63: 'retc',
    64: 'round_ne', 65: 'round_ni', 66: 'round_pi', 67: 'round_z', 68: 'rsq', 69: 'sample', 70: 'sample_c',
    71: 'sample_c_lz', 72: 'sample_l', 73: 'sample_d', 74: 'sample_b', 75: 'sqrt', 76: 'switch', 77: 'sincos',
    78: 'udiv', 79: 'ult', 80: 'uge', 81: 'umul', 82: 'umad', 83: 'umax', 84: 'umin', 85: 'ushr', 86: 'utof', 87: 'xor',
    88: 'dcl_resource', 89: 'dcl_constantbuffer', 90: 'dcl_sampler', 91: 'dcl_index_range', 92: 'dcl_gs_output_topology',
    93: 'dcl_gs_input_primitive', 94: 'dcl_max_output_vertex_count', 95: 'dcl_input', 96: 'dcl_input_sgv',
    97: 'dcl_input_siv', 98: 'dcl_input_ps', 99: 'dcl_input_ps_sgv', 100: 'dcl_input_ps_siv', 101: 'dcl_output',
    102: 'dcl_output_sgv', 103: 'dcl_output_siv', 104: 'dcl_temps', 105: 'dcl_indexable_temp', 106: 'dcl_global_flags',
}

# operand types
T_TEMP, T_INPUT, T_OUTPUT, T_INDEXABLE_TEMP, T_IMM32, T_IMM64, T_SAMPLER, T_RESOURCE, T_CB, T_ICB = range(10)
T_NULL = 13
T_OUTPUT_DEPTH = 12


class Operand:
    def __init__(self):
        self.type = 0
        self.ncomp = 0
        self.sel_mode = 0        # 0 mask, 1 swizzle, 2 select1
        self.mask = 0xf
        self.swizzle = (0, 1, 2, 3)
        self.index = []          # list of (imm, rel_operand_or_None)
        self.imm = []            # immediate values (raw 32-bit)
        self.neg = False
        self.abs = False

    def comps(self):
        """source component selection, as 4 component indices"""
        if self.ncomp == 1:
            return (0, 0, 0, 0)
        if self.sel_mode == 1:
            return self.swizzle
        if self.sel_mode == 2:
            return (self.swizzle[0],) * 4
        return (0, 1, 2, 3)

    def __repr__(self):
        return 'Op(t%d idx=%r mask=%x swz=%r)' % (self.type, self.index, self.mask, self.swizzle)


class Insn:
    def __init__(self, op, name):
        self.op = op
        self.name = name
        self.sat = False
        self.test_nz = False
        self.ops = []
        self.offsets = (0, 0, 0)
        self.extra = 0           # opcode-specific control bits (11..23)


class SigElem:
    def __init__(self, name, index, sv, comptype, reg, mask, rwmask):
        self.name, self.index, self.sv, self.comptype, self.reg, self.mask, self.rwmask = name, index, sv, comptype, reg, mask, rwmask

    @property
    def ncomp(self):
        m, n = self.mask, 0
        while m:
            n += m & 1
            m >>= 1
        return n

    @property
    def first(self):
        for i in range(4):
            if self.mask >> i & 1:
                return i
        return 0

    def __repr__(self):
        return '%s%d(reg %d mask %x sv %d type %d)' % (self.name, self.index, self.reg, self.mask, self.sv, self.comptype)


class Shader:
    def __init__(self):
        self.stage = ''
        self.major = self.minor = 0
        self.isgn, self.osgn = [], []
        self.temps = 0
        self.itemps = {}         # x# -> (size, comps)
        self.cbs = {}            # cb index -> size in float4
        self.cb_names = {}
        self.resources = {}      # t# -> (dim, return type)
        self.samplers = {}       # s# -> mode
        self.inputs = {}         # v# -> (interp, sv)
        self.outputs = {}        # o# -> sv
        self.icb = []            # immediate constant buffer (raw dwords)
        self.insns = []
        self.global_flags = 0


def _sig(d, off):
    n = struct.unpack_from('<I', d, off)[0]
    out = []
    for i in range(n):
        name_off, sidx, sv, ctype, reg, m, rw = struct.unpack_from('<IIIIIBB', d, off + 8 + 24 * i)
        e = d.index(b'\0', off + name_off)
        out.append(SigElem(d[off + name_off:e].decode(), sidx, sv, ctype, reg, m, rw))
    return out


def _rdef_cb_names(d, off):
    """constant buffer names by bind point (cosmetic)"""
    names = {}
    try:
        ncb, cboff, nbind, bindoff = struct.unpack_from('<IIII', d, off)
        for i in range(nbind):
            noff, typ, rtype, dim, samples, point, count, flags = struct.unpack_from('<IIIIIIII', d, off + bindoff + 32 * i)
            e = d.index(b'\0', off + noff)
            if typ == 0:   # cbuffer
                names[point] = d[off + noff:e].decode()
    except Exception:
        pass
    return names


def parse(data):
    s = Shader()
    n = struct.unpack_from('<I', data, 28)[0]
    offs = struct.unpack_from('<%dI' % n, data, 32)
    code = None
    for o in offs:
        tag = data[o:o + 4]
        body = o + 8
        if tag == b'ISGN':
            s.isgn = _sig(data, body)
        elif tag == b'OSGN':
            s.osgn = _sig(data, body)
        elif tag in (b'SHDR', b'SHEX'):
            code = body
        elif tag == b'RDEF':
            s.cb_names = _rdef_cb_names(data, body)
    ver, length = struct.unpack_from('<II', data, code)
    s.stage = {0: 'ps', 1: 'vs', 2: 'gs', 3: 'hs', 4: 'ds', 5: 'cs'}[ver >> 16]
    s.major, s.minor = (ver >> 4) & 15, ver & 15
    toks = struct.unpack_from('<%dI' % length, data, code)
    p = 2
    while p < length:
        t = toks[p]
        op = t & 0x7ff
        ln = (t >> 24) & 0x7f
        if op == 53:   # customdata: length in the next token
            ln = toks[p + 1]
            cls = (t >> 11) & 0x1fffff
            if cls == 3:   # immediate constant buffer
                s.icb = list(toks[p + 2:p + ln])
            p += ln
            continue
        end = p + ln
        ins = Insn(op, OPCODES.get(op, 'op%d' % op))
        ins.extra = (t >> 11) & 0x1fff
        ins.sat = bool(t >> 13 & 1)
        ins.test_nz = bool(t >> 18 & 1)
        q = p + 1
        ext = t >> 31
        while ext:
            et = toks[q]
            q += 1
            if et & 0x3f == 1:   # sample offsets
                def s4(v):
                    v &= 0xf
                    return v - 16 if v & 8 else v
                ins.offsets = (s4(et >> 9), s4(et >> 13), s4(et >> 17))
            ext = et >> 31
        if op in (88, 89, 90, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106):
            _decl(s, ins, toks, q, end)
        else:
            while q < end:
                o, q = _operand(toks, q)
                ins.ops.append(o)
            s.insns.append(ins)
        p = end
    return s


def _operand(toks, q):
    t = toks[q]
    q += 1
    o = Operand()
    nc = t & 3
    o.ncomp = {0: 0, 1: 1, 2: 4, 3: 4}[nc]
    if nc == 2:
        o.sel_mode = (t >> 2) & 3
        v = (t >> 4) & 0xff
        if o.sel_mode == 0:
            o.mask = v >> 0 & 0xf
        elif o.sel_mode == 1:
            o.swizzle = tuple((v >> (2 * i)) & 3 for i in range(4))
        else:
            o.swizzle = (v & 3,) * 4
    o.type = (t >> 12) & 0xff
    idim = (t >> 20) & 3
    reps = [(t >> 22) & 7, (t >> 25) & 7, (t >> 28) & 7]
    if t >> 31:
        e = toks[q]
        q += 1
        if e & 0x3f == 1:
            mod = (e >> 6) & 0xff
            o.neg = mod in (1, 3)
            o.abs = mod in (2, 3)
    if o.type in (T_IMM32, T_IMM64):
        n = o.ncomp if o.type == T_IMM32 else 2 * o.ncomp
        o.imm = list(toks[q:q + n])
        q += n
        return o, q
    for i in range(idim):
        r = reps[i]
        imm, rel = 0, None
        if r in (0, 3):
            imm = toks[q]
            q += 1
        elif r in (1, 4):
            imm = toks[q] | toks[q + 1] << 32
            q += 2
        if r in (2, 3, 4):
            rel, q = _operand(toks, q)
        o.index.append((imm, rel))
    return o, q


def _decl(s, ins, toks, q, end):
    op = ins.op
    if op == 104:
        s.temps = toks[q]
        return
    if op == 105:
        reg, size, comps = toks[q:q + 3]
        s.itemps[reg] = (size, comps)
        return
    if op == 106:
        s.global_flags = ins.extra
        return
    o, q2 = _operand(toks, q)
    if op == 89:
        s.cbs[o.index[0][0]] = o.index[1][0] if len(o.index) > 1 else 4096
    elif op == 88:
        dim = ins.extra & 0x1f
        s.resources[o.index[0][0]] = (dim, toks[q2] if q2 < end else 0)
    elif op == 90:
        s.samplers[o.index[0][0]] = ins.extra & 0xf
    elif op in (95, 96, 97, 98, 99, 100):
        interp = (ins.extra & 0xf) if op in (98, 99, 100) else 0
        sv = toks[q2] if op in (96, 97, 99, 100) and q2 < end else 0
        if o.type == T_INPUT:
            reg = o.index[0][0]
            prev = s.inputs.get(reg, (interp, sv))
            s.inputs[reg] = (interp or prev[0], sv or prev[1])
    elif op in (101, 102, 103):
        sv = toks[q2] if op in (102, 103) and q2 < end else 0
        if o.type == T_OUTPUT:
            s.outputs[o.index[0][0]] = sv
