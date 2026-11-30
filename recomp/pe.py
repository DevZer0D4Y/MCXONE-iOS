"""Minimal PE32+ reader for the supplied Minecraft.Client.exe."""
import struct

class Section:
    def __init__(s, name, va, vsize, raw, rawsize, chars):
        s.name, s.va, s.vsize, s.raw, s.rawsize, s.chars = name, va, vsize, raw, rawsize, chars
    @property
    def executable(s): return bool(s.chars & 0x20000000)

class PE:
    def __init__(self, path):
        self.data = open(path, 'rb').read()
        d = self.data
        peo = struct.unpack_from('<I', d, 0x3c)[0]
        assert d[peo:peo+4] == b'PE\0\0'
        self.machine, nsec, _, _, _, optsize, _ = struct.unpack_from('<HHIIIHH', d, peo+4)
        opt = peo + 24
        assert struct.unpack_from('<H', d, opt)[0] == 0x20b
        self.entry = struct.unpack_from('<I', d, opt+16)[0]
        self.image_base = struct.unpack_from('<Q', d, opt+24)[0]
        self.image_size = struct.unpack_from('<I', d, opt+56)[0]
        ndirs = struct.unpack_from('<I', d, opt+108)[0]
        self.dirs = [struct.unpack_from('<II', d, opt+112+8*i) for i in range(ndirs)]
        self.sections = []
        so = opt + optsize
        for i in range(nsec):
            name = d[so+40*i:so+40*i+8].rstrip(b'\0').decode()
            vsize, va, rawsize, raw = struct.unpack_from('<IIII', d, so+40*i+8)
            chars = struct.unpack_from('<I', d, so+40*i+36)[0]
            self.sections.append(Section(name, va, vsize, raw, rawsize, chars))
        # flat image
        img = bytearray(self.image_size)
        img[:0x1000] = d[:0x1000]
        for s in self.sections:
            n = min(s.rawsize, s.vsize)
            img[s.va:s.va+n] = d[s.raw:s.raw+n]
        self.image = bytes(img)

    def section_of(self, rva):
        for s in self.sections:
            if s.va <= rva < s.va + max(s.vsize, s.rawsize): return s
        return None

    def u32(self, rva): return struct.unpack_from('<I', self.image, rva)[0]
    def u64(self, rva): return struct.unpack_from('<Q', self.image, rva)[0]
    def cstr(self, rva):
        e = self.image.index(b'\0', rva); return self.image[rva:e].decode('latin1')

    def runtime_functions(self):
        rva, size = self.dirs[3]
        return [struct.unpack_from('<III', self.image, rva+12*i) for i in range(size//12)]

    def imports(self):
        """[(dll, name_or_ordinal, iat_slot_rva)]"""
        out = []
        rva, _ = self.dirs[1]
        while True:
            ilt, _, _, name, iat = struct.unpack_from('<IIIII', self.image, rva)
            if not name: break
            dll = self.cstr(name)
            ilt = ilt or iat
            i = 0
            while True:
                e = self.u64(ilt + 8*i)
                if not e: break
                sym = ('#%d' % (e & 0xffff)) if e >> 63 else self.cstr((e & 0x7fffffff) + 2)
                out.append((dll, sym, iat + 8*i))
                i += 1
            rva += 20
        return out

    def relocs(self):
        """RVAs of DIR64 relocation sites."""
        rva, size = self.dirs[5]
        out, off = [], 0
        while off < size:
            page, blk = struct.unpack_from('<II', self.image, rva+off)
            for j in range((blk-8)//2):
                e = struct.unpack_from('<H', self.image, rva+off+8+2*j)[0]
                if e >> 12 == 10: out.append(page + (e & 0xfff))
            off += blk
        return out

    def exports(self):
        """[(name or None, ordinal, rva, forwarder or None)]"""
        rva, size = self.dirs[0]
        if not rva:
            return []
        _, _, _, _, _, base, nfunc, nnames, afuncs, anames, aords = struct.unpack_from('<IIHHIIIIIII', self.image, rva)
        names = {}
        for i in range(nnames):
            n = self.cstr(self.u32(anames + 4 * i))
            o = struct.unpack_from('<H', self.image, aords + 2 * i)[0]
            names[o] = n
        out = []
        for i in range(nfunc):
            f = self.u32(afuncs + 4 * i)
            if not f:
                continue
            fwd = self.cstr(f) if rva <= f < rva + size else None
            out.append((names.get(i), base + i, f, fwd))
        return out
