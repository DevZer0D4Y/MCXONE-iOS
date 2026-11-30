"""Minimal ECMA-335 metadata reader for Windows.winmd.

Extracts, for every WinRT interface: IID (GuidAttribute), methods in vtable
order, ABI argument count and the size/type of the trailing [out, retval]
parameter.  Output JSON: {name: {"iid": str, "methods": [[slot, name, nargs, out_size, out_iface]]},
                         "__classes__": {class: default_interface}}
usage: python winmd.py Windows.winmd out.json
"""
import json
import struct
import sys
import uuid


class MD:
    def __init__(self, data):
        self.d = data
        pe = struct.unpack_from('<I', data, 0x3c)[0]
        nsec = struct.unpack_from('<H', data, pe + 6)[0]
        optsz = struct.unpack_from('<H', data, pe + 20)[0]
        opt = pe + 24
        magic = struct.unpack_from('<H', data, opt)[0]
        ddir = opt + (96 if magic == 0x10b else 112)
        cli_rva = struct.unpack_from('<I', data, ddir + 14 * 8)[0]
        self.secs = []
        so = opt + optsz
        for i in range(nsec):
            vs, va, rs, ro = struct.unpack_from('<IIII', data, so + 40 * i + 8)
            self.secs.append((va, max(vs, rs), ro))
        cli = self.off(cli_rva)
        md_rva = struct.unpack_from('<I', data, cli + 8)[0]
        root = self.off(md_rva)
        vlen = struct.unpack_from('<I', data, root + 12)[0]
        p = root + 16 + vlen + 2
        nstreams = struct.unpack_from('<H', data, p)[0]
        p += 2
        self.streams = {}
        for _ in range(nstreams):
            o, sz = struct.unpack_from('<II', data, p)
            p += 8
            e = data.index(b'\0', p)
            name = data[p:e].decode()
            p = (e + 4) & ~3
            self.streams[name] = (root + o, sz)
        self.parse_tables()

    def off(self, rva):
        for va, sz, ro in self.secs:
            if va <= rva < va + sz:
                return rva - va + ro
        raise ValueError(hex(rva))

    def string(self, i):
        b, _ = self.streams['#Strings']
        e = self.d.index(b'\0', b + i)
        return self.d[b + i:e].decode('utf-8')

    def blob(self, i):
        b, _ = self.streams['#Blob']
        p = b + i
        n, k = self.cint(p)
        return self.d[p + k:p + k + n]

    def cint(self, p):
        x = self.d[p]
        if x & 0x80 == 0:
            return x, 1
        if x & 0xc0 == 0x80:
            return ((x & 0x3f) << 8) | self.d[p + 1], 2
        return ((x & 0x1f) << 24) | (self.d[p + 1] << 16) | (self.d[p + 2] << 8) | self.d[p + 3], 4

    def guid(self, i):
        b, _ = self.streams['#GUID']
        return self.d[b + 16 * (i - 1):b + 16 * i]

    def parse_tables(self):
        b, _ = self.streams['#~']
        d = self.d
        hs = d[b + 6]
        valid = struct.unpack_from('<Q', d, b + 8)[0]
        p = b + 24
        rows = [0] * 64
        for i in range(64):
            if valid >> i & 1:
                rows[i] = struct.unpack_from('<I', d, p)[0]
                p += 4
        self.rows = rows
        si = 4 if hs & 1 else 2
        gi = 4 if hs & 2 else 2
        bi = 4 if hs & 4 else 2

        def idx(t):
            return 4 if rows[t] >= 0x10000 else 2

        def cidx(tables, bits):
            m = max(rows[t] for t in tables if t is not None)
            return 4 if m >= (1 << (16 - bits)) else 2

        TypeDefOrRef = cidx([2, 1, 0x1b], 2)
        HasConstant = cidx([4, 8, 0x17], 2)
        HasCustomAttribute = cidx([6, 4, 1, 2, 8, 9, 0xa, 0, 0xe, 0x17, 0x14, 0x11, 0x1a, 0x1b, 0x20, 0x23, 0x26, 0x27, 0x28, 0x2a, 0x2c, 0x2b], 5)
        CustomAttributeType = cidx([6, 0xa], 3)
        ResolutionScope = cidx([0, 0x1a, 0x23, 1], 2)
        MemberRefParent = cidx([2, 1, 0x1a, 6, 0x1b], 3)
        HasSemantics = cidx([0x14, 0x17], 1)
        TypeOrMethodDef = cidx([2, 6], 1)
        self.sz = dict(si=si, gi=gi, bi=bi)
        schema = {
            0x00: [2, si, gi, gi, gi],
            0x01: [ResolutionScope, si, si],
            0x02: [4, si, si, TypeDefOrRef, idx(4), idx(6)],
            0x04: [2, si, bi],
            0x06: [4, 2, 2, si, bi, idx(8)],
            0x08: [2, 2, si],
            0x09: [idx(2), TypeDefOrRef],
            0x0a: [MemberRefParent, si, bi],
            0x0b: [2, HasConstant, bi],
            0x0c: [HasCustomAttribute, CustomAttributeType, bi],
            0x0d: [cidx([4, 8], 1), bi],
            0x0e: [2, cidx([2, 6, 0x20], 2), bi],
            0x0f: [2, 4, idx(2)],
            0x10: [4, idx(4)],
            0x11: [bi],
            0x12: [idx(2), idx(0x14)],
            0x14: [2, si, TypeDefOrRef],
            0x15: [idx(2), idx(0x17)],
            0x17: [2, si, bi],
            0x18: [2, idx(6), HasSemantics],
            0x19: [idx(2), cidx([6, 0xa], 1), cidx([6, 0xa], 1)],
            0x1a: [si],
            0x1b: [bi],
            0x1c: [2, cidx([4, 6], 1), si, idx(0x1a)],
            0x1d: [4, idx(4)],
            0x20: [4, 2, 2, 2, 2, 4, bi, si, si],
            0x23: [2, 2, 2, 2, 4, bi, si, si, bi],
            0x29: [idx(2), idx(2)],
            0x2a: [2, 2, TypeOrMethodDef, si],
            0x2b: [cidx([6, 0xa], 1), bi],
            0x2c: [idx(0x2a), TypeDefOrRef],
        }
        self.t = {}
        for i in range(64):
            if not rows[i]:
                continue
            sch = schema.get(i)
            if sch is None:
                raise ValueError('table %x not supported' % i)
            out = []
            for r in range(rows[i]):
                row = []
                for w in sch:
                    row.append(struct.unpack_from('<I' if w == 4 else '<H', d, p)[0])
                    p += w
                out.append(row)
            self.t[i] = out
        self.TypeDefOrRef = TypeDefOrRef

    def typedef_name(self, i):
        r = self.t[2][i - 1]
        return self.string(r[2]) + '.' + self.string(r[1])

    def typeref_name(self, i):
        r = self.t[1][i - 1]
        return self.string(r[2]) + '.' + self.string(r[1])

    def tdor_name(self, coded):
        tag, i = coded & 3, coded >> 2
        if tag == 0:
            return self.typedef_name(i)
        if tag == 1:
            return self.typeref_name(i)
        return None


def main():
    md = MD(open(sys.argv[1], 'rb').read())
    td = md.t[2]
    methods = md.t[6]
    nmeth = len(methods)

    # struct sizes for out params (value types)
    def method_range(i):
        start = td[i][5]
        end = td[i + 1][5] if i + 1 < len(td) else nmeth + 1
        return start, end

    def field_range(i):
        start = td[i][4]
        end = td[i + 1][4] if i + 1 < len(td) else len(md.t.get(4, [])) + 1
        return start, end

    name_to_td = {md.typedef_name(i + 1): i for i in range(len(td))}

    # GuidAttribute custom attributes: parent = TypeDef
    guid_of = {}
    for parent, ctype, val in md.t.get(0xc, []):
        tag, idx = parent & 31, parent >> 5
        if tag != 3:
            continue
        ttag, tidx = ctype & 7, ctype >> 3
        if ttag != 3:
            continue
        mref = md.t[0xa][tidx - 1]
        ptag, pidx = mref[0] & 7, mref[0] >> 3
        pname = md.typeref_name(pidx) if ptag == 1 else md.typedef_name(pidx) if ptag == 0 else ''
        if pname != 'Windows.Foundation.Metadata.GuidAttribute':
            continue
        b = md.blob(val)
        a, b1, c1 = struct.unpack_from('<IHH', b, 2)
        rest = b[10:18]
        g = uuid.UUID(fields=(a, b1, c1, rest[0], rest[1], int.from_bytes(rest[2:8], 'big')))
        guid_of[idx] = str(g)

    # default interfaces of runtime classes
    default_iface = {}
    for ii, (cls, iface) in enumerate(md.t.get(9, [])):
        cname = md.typedef_name(cls)
        iname = md.tdor_name(iface)
        if cname not in default_iface and iname:
            default_iface[cname] = iname

    PRIM = {0x02: 1, 0x03: 2, 0x04: 1, 0x05: 1, 0x06: 2, 0x07: 2, 0x08: 4, 0x09: 4, 0x0a: 8, 0x0b: 8, 0x0c: 4, 0x0d: 8,
            0x0e: 8, 0x18: 8, 0x19: 8, 0x1c: 8}

    def read_type(sig, p):
        """returns (size, iface_name or '', newp)"""
        e = sig[p]
        p += 1
        if e in PRIM:
            return PRIM[e], ('*' if e == 0x1c else ''), p
        if e == 0x10:  # byref
            return read_type(sig, p)
        if e in (0x11, 0x12):  # valuetype / class
            v, k = md.cint(0) if False else (None, None)
            coded, k = cint_bytes(sig, p)
            p += k
            name = md.tdor_name(coded)
            if e == 0x11:
                return struct_size(name), '', p
            return 8, iface_name_for(name), p
        if e == 0x15:  # genericinst
            kind = sig[p]
            p += 1
            coded, k = cint_bytes(sig, p)
            p += k
            gname = md.tdor_name(coded) or ''
            n, k = cint_bytes(sig, p)
            p += k
            args = []
            for _ in range(n):
                _, ai, p = read_type(sig, p)
                args.append(ai)
            if gname.startswith('Windows.Foundation.IAsync'):
                prog = 'WithProgress' in gname
                act = gname.startswith('Windows.Foundation.IAsyncAction')   # GetResults() has no out parameter
                res = args[0] if (args and gname.startswith('Windows.Foundation.IAsyncOperation')) else ''
                return 8, 'async' + ('p' if prog else '') + ('a' if act else '') + ':' + (res or ''), p
            return (8 if kind == 0x12 else 8), ('*' if kind == 0x12 else ''), p
        if e == 0x1d:  # szarray
            _, _, p = read_type(sig, p)
            return 8, '', p
        if e in (0x13, 0x1e):
            _, k = cint_bytes(sig, p)
            return 8, '*', p + k
        if e == 0x01:
            return 0, '', p
        return 8, '', p

    def cint_bytes(b, p):
        x = b[p]
        if x & 0x80 == 0:
            return x, 1
        if x & 0xc0 == 0x80:
            return ((x & 0x3f) << 8) | b[p + 1], 2
        return ((x & 0x1f) << 24) | (b[p + 1] << 16) | (b[p + 2] << 8) | b[p + 3], 4

    struct_cache = {}

    def struct_size(name):
        if name in struct_cache:
            return struct_cache[name]
        if name == 'System.Guid':
            return 16
        i = name_to_td.get(name)
        if i is None:
            return 8
        flags = td[i][0]
        ext = md.tdor_name(td[i][3]) if td[i][3] else ''
        if ext == 'System.Enum':
            struct_cache[name] = 4
            return 4
        size = 0
        align = 1
        fs, fe = field_range(i)
        for f in range(fs, fe):
            fflags, fname, fsig = md.t[4][f - 1]
            if fflags & 0x10:  # static
                continue
            s = md.blob(fsig)
            sz, _, _ = read_type(s, 1)
            a = min(sz, 8) if sz else 1
            size = (size + a - 1) & ~(a - 1)
            size += sz
            align = max(align, a)
        size = (size + align - 1) & ~(align - 1)
        struct_cache[name] = size or 1
        return size or 1

    def iface_name_for(name):
        if not name:
            return '*'
        i = name_to_td.get(name)
        if i is None:
            return '*'
        if td[i][0] & 0x20:  # interface
            return name
        return default_iface.get(name, '*') if (md.tdor_name(td[i][3]) or '') != 'System.MulticastDelegate' else name

    out = {}
    for i in range(len(td)):
        flags = td[i][0]
        if not flags & 0x20:
            # delegates are interfaces at the ABI level too (Invoke at slot 3)
            ext = md.tdor_name(td[i][3]) if td[i][3] else ''
            if ext != 'System.MulticastDelegate':
                continue
        name = md.typedef_name(i + 1)
        if '`' in name:
            continue
        ms, me = method_range(i)
        lst = []
        slot = 6 if flags & 0x20 else 3
        for m in range(ms, me):
            mflags, mname = methods[m - 1][2], md.string(methods[m - 1][3])
            if mname == '.ctor':
                continue
            sig = md.blob(methods[m - 1][4])
            p = 1
            n, k = cint_bytes(sig, p)
            p += k
            rsize, riface, p = read_type(sig, p)
            nargs = n
            psizes = []
            for _ in range(n):
                psz, pif, p = read_type(sig, p)
                psizes.append(psz)
            if rsize:
                nargs += 1
            lst.append([slot, mname, nargs, rsize, riface if rsize == 8 else ''])
            slot += 1
        out[name] = {'iid': guid_of.get(i + 1), 'methods': lst}
    out['__classes__'] = default_iface
    json.dump(out, open(sys.argv[2], 'w'), indent=0)
    print('types', len(out) - 1, 'with iid', sum(1 for k, v in out.items() if k != '__classes__' and v['iid']))


main()
