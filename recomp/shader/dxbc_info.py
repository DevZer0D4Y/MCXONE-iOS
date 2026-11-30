"""Summarise DXBC blobs: chunks, shader version, opcode histogram."""
import glob, os, struct, sys, collections

ops = collections.Counter()
for f in sorted(glob.glob(os.path.join(sys.argv[1], '*.dxbc'))):
    d = open(f, 'rb').read()
    n = struct.unpack('<I', d[28:32])[0]
    offs = struct.unpack('<%dI' % n, d[32:32 + 4 * n])
    chunks = [d[o:o + 4].decode('latin1') for o in offs]
    ver = ''
    for o in offs:
        if d[o:o + 4] in (b'SHEX', b'SHDR'):
            o += 8
            tok = struct.unpack('<I', d[o:o + 4])[0]
            ver = '%s_%d_%d' % ({0: 'ps', 1: 'vs', 2: 'gs', 3: 'hs', 4: 'ds', 5: 'cs'}[tok >> 16], (tok >> 4) & 15, tok & 15)
            ln = struct.unpack('<I', d[o + 4:o + 8])[0]
            p, end = o + 8, o + ln * 4
            while p < end:
                t = struct.unpack('<I', d[p:p + 4])[0]
                op, l = t & 0x7ff, (t >> 24) & 0x7f
                if op == 0x35:
                    l = struct.unpack('<I', d[p + 4:p + 8])[0]
                ops[op] += 1
                p += 4 * max(l, 1)
    print(os.path.basename(f), len(d), chunks, ver)
print(sorted(ops.items()))
