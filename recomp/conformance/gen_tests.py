"""Differential conformance tests for the recompiler.

For every distinct (mnemonic, operand shape) found in the given PE files, take
up to N real instruction encodings, and emit:
  * native.S   : the original instruction bytes, each wrapped as a callable
                 stub (registers are loaded/stored by the harness), and
  * tests.c    : the recompiler's translation of the same instruction.
The harness (harness.c) runs both on identical random inputs and compares
GPRs, XMM registers, flags and the scratch memory buffer.

usage: python gen_tests.py out_dir pe [pe...]
"""
import collections
import os
import sys

import capstone
from capstone import x86

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import insn  # noqa: E402
from pe import PE  # noqa: E402
from sem import Emitter, Unsupported, OP_REG, OP_IMM, OP_MEM, REGS, base_mnemonic, ALLF  # noqa: E402

PER_SHAPE = 3
SKIP = {'call', 'ret', 'jmp', 'int3', 'ud2', 'hlt', 'int', 'int1', 'cpuid', 'rdtsc', 'xgetbv', 'syscall', 'nop', 'pause',
        'lfence', 'mfence', 'sfence', 'prefetchw', 'prefetcht0', 'prefetchnta', 'vzeroupper', 'vzeroall', 'endbr64', 'wait',
        'stmxcsr', 'ldmxcsr', 'vstmxcsr', 'vldmxcsr', 'fnstcw', 'fldcw', 'leave', 'enter', 'in', 'out', 'insb', 'insd', 'outsb',
        'outsd', 'iretd', 'retf', 'cli', 'sti', 'std', 'cld', 'lahf', 'sahf', 'pushfq', 'popfq', 'rdsspq', 'xlatb', 'verw'}


class FakeCtx:
    """minimal translation context: rip-relative operands are never sampled"""

    def __init__(self):
        self.funcs = set()
        self.iat = {}

    def rva_expr(self, rva):
        raise Unsupported('rip')

    def imm_expr(self, ins, imm, size):
        return '0x%xull' % (imm & 0xffffffffffffffff)


def shape(ins):
    parts = [base_mnemonic(ins.mnemonic) if not ins.mnemonic.startswith('lock ') else ins.mnemonic]
    for op in ins.operands:
        if op.type == OP_REG:
            k = REGS.get(ins.reg_name(op.reg))
            parts.append('r%s%d%s' % (k[0], k[2], 'h' if k and k[3] else '') if k else 'r?')
        elif op.type == OP_IMM:
            parts.append('i%d' % op.size)
        else:
            parts.append('m%d%s%s' % (op.size, 'b' if op.mem.base else '', 'x' if op.mem.index else ''))
    return ' '.join(parts)


def usable(ins):
    m = base_mnemonic(ins.mnemonic)
    if m in SKIP or m.startswith(('j', 'loop', 'rep')) or ins.mnemonic.startswith(('rep', 'bnd')):
        return False
    for op in ins.operands:
        if op.type == OP_MEM:
            if op.mem.base == x86.X86_REG_RIP or op.mem.segment:
                return False
            if op.mem.base in (x86.X86_REG_RSP,) or op.mem.index == x86.X86_REG_RSP:
                return False
            if abs(op.mem.disp) > 1500 or not op.mem.base:
                return False
            if REGS.get(ins.reg_name(op.mem.base), (0, 0, 0))[2] != 8:
                return False
            if op.mem.index and REGS.get(ins.reg_name(op.mem.index), (0, -1))[1] in (-1, REGS[ins.reg_name(op.mem.base)][1]):
                return False
        if op.type == OP_REG:
            n = ins.reg_name(op.reg)
            if n in ('rsp', 'esp', 'sp', 'spl') or n not in REGS:
                return False
    if m in ('push', 'pop', 'div', 'idiv'):
        return False
    if sum(1 for op in ins.operands if op.type == OP_MEM) > 1:
        return False
    if 0x62 in bytes(ins.bytes)[:2] or m.endswith(('dqu8', 'dqu16', 'dqu32', 'dqu64', 'dqa32', 'dqa64')):
        return False   # AVX-512 (EVEX): never executed, CPUID reports no AVX-512
    if ins.mnemonic.startswith('lock ') and (not ins.operands or ins.operands[0].type != OP_MEM):
        return False
    if m in ('bt', 'bts', 'btr', 'btc') and ins.operands[0].type == OP_MEM and ins.operands[1].type == OP_REG:
        return False
    if m[:4] in ('movs', 'stos', 'lods', 'cmps', 'scas') and not any(op.type == OP_REG and ins.reg_name(op.reg).startswith(('xmm', 'ymm')) for op in ins.operands):
        return False
    return True


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    samples = collections.OrderedDict()
    for path in sys.argv[2:]:
        pe = PE(path)
        for b, e, u in pe.runtime_functions():
            for ins in md.disasm(pe.image[b:e], b):
                if not usable(ins):
                    continue
                k = shape(ins)
                lst = samples.setdefault(k, [])
                if len(lst) < PER_SHAPE and all(bytes(x.bytes) != bytes(ins.bytes) for x in lst):
                    lst.append(ins)
    ctx = FakeCtx()
    tests = []
    for k, lst in samples.items():
        for ins in lst:
            em = Emitter(ctx, ins, set(ALLF))
            try:
                body = insn.translate(em)
            except Exception:
                continue
            mems = [op for op in ins.operands if op.type == OP_MEM]
            base = ins.reg_name(mems[0].mem.base) if mems and mems[0].mem.base else ''
            index = ins.reg_name(mems[0].mem.index) if mems and mems[0].mem.index else ''
            tests.append((k, ins, body, base, index))
    with open(os.path.join(out, 'native.S'), 'w', newline='\n') as f:
        f.write('.intel_syntax noprefix\n.text\n')
        for i, (k, ins, body, base, index) in enumerate(tests):
            f.write('.globl native_%d\nnative_%d:\n  .byte %s\n  ret\n' % (i, i, ','.join('0x%02x' % b for b in ins.bytes)))
    with open(os.path.join(out, 'tests.c'), 'w', newline='\n') as f:
        f.write('#include "harness.h"\nextern uint64_t g_fl;\n')
        for i, (k, ins, body, base, index) in enumerate(tests):
            f.write('static void xlat_%d(Ctx *c) {\n  uint8_t cf = g_fl & 1, pf = (g_fl >> 2) & 1, zf = (g_fl >> 6) & 1, sf = (g_fl >> 7) & 1, of = (g_fl >> 11) & 1;\n' % i)
            for r in range(16):
                f.write('  uint64_t r%d = c->r[%d];\n' % (r, r))
            for r in range(16):
                f.write('  XMM x%d = c->x[%d];\n' % (r, r))
            f.write('#define SPILL do{}while(0)\n#define RELOAD do{}while(0)\n')
            for line in body:
                f.write('  %s\n' % line)
            f.write('#undef SPILL\n#undef RELOAD\n')
            for r in range(16):
                f.write('  c->r[%d] = r%d;\n' % (r, r))
            for r in range(16):
                f.write('  c->x[%d] = x%d;\n' % (r, r))
            f.write('  g_fl = (uint64_t)cf | ((uint64_t)pf << 2) | ((uint64_t)zf << 6) | ((uint64_t)sf << 7) | ((uint64_t)of << 11);\n}\n')
        f.write('\n')
        for i in range(len(tests)):
            f.write('void native_%d(void);\n' % i)
        f.write('const Test tests[] = {\n')
        gi = {n: v[1] for n, v in REGS.items() if v[0] == 'g'}
        for i, (k, ins, body, base, index) in enumerate(tests):
            mems = [op for op in ins.operands if op.type == OP_MEM]
            disp = mems[0].mem.disp if mems else 0
            vec = any(op.type == OP_REG and REGS.get(ins.reg_name(op.reg), ('g',))[0] == 'x' for op in ins.operands)
            f.write('{"%s", "%s %s", xlat_%d, native_%d, %d, %d, %d, %d},\n' % (k.replace('"', ''), ins.mnemonic, ins.op_str.replace('"', ''), i, i,
                                                                             gi.get(base, -1), gi.get(index, -1), disp, 1 if vec else 0))
        f.write('};\nconst int ntests = %d;\n' % len(tests))
    print('shapes', len(samples), 'tests', len(tests))


if __name__ == '__main__':
    main()
