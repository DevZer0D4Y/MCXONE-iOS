"""Extract every DXBC shader embedded in the game executable and translate it to
Metal: one <stage>_<fnv64>.metal per shader (entry point named the same), plus
present.metal (the back-buffer blit used by gfx_metal.m).

usage: python build_msl.py <Minecraft.Client.exe> <outdir>"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import xlat
from pe import PE

PRESENT = """#include <metal_stdlib>
using namespace metal;
struct PV { float4 pos [[position]]; float2 uv; };
vertex PV present_vs(uint vid [[vertex_id]]) {
    float2 p = float2((vid << 1) & 2, vid & 2);
    PV o;
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = p;
    return o;
}
fragment float4 present_fs(PV in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],
                          constant float4 &crop [[buffer(0)]]) {
    return float4(t.sample(s, crop.xy + in.uv * crop.zw).rgb, 1);
}
"""


def fnv(b):
    h = 0xcbf29ce484222325
    for x in b:
        h = ((h ^ x) * 0x100000001b3) & 0xffffffffffffffff
    return h


def main():
    exe, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    img = bytes(PE(exe).image)
    n = 0
    i = img.find(b'DXBC')
    while i >= 0:
        size = struct.unpack_from('<I', img, i + 24)[0]
        if 32 < size < 1 << 20:
            blob = img[i:i + size]
            sh = xlat.dxbc.parse(blob)
            name = '%s_%016x' % (sh.stage, fnv(blob))
            src, _ = xlat.translate(blob, 'msl', entry=name)
            with open(os.path.join(out, name + '.metal'), 'w', newline='\n') as f:
                f.write(src)
            n += 1
        i = img.find(b'DXBC', i + 4)
    with open(os.path.join(out, 'present.metal'), 'w', newline='\n') as f:
        f.write(PRESENT)
    print('translated %d shaders' % n)


if __name__ == '__main__':
    main()
