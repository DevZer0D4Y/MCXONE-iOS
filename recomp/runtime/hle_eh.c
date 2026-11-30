/* Windows x64 structured exception handling over the guest stack.
 *
 * The recompiled code keeps the original stack layout (return addresses,
 * saved registers, frames), so the original .pdata/.xdata unwind tables
 * describe it exactly.  This file implements RtlVirtualUnwind and the
 * two-phase dispatcher (RaiseException / RtlUnwindEx). */
#include "hle.h"

/* CONTEXT field offsets */
#define CX_FLAGS 0x30
#define CX_MXCSR 0x34
#define CX_EFLAGS 0x44
#define CX_REG(i) (0x78 + 8 * (i))
#define CX_RIP 0xf8
#define CX_XMM(i) (0x1a0 + 16 * (i))
#define CONTEXT_SIZE 0x4d0

enum { UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL, UWOP_SAVE_NONVOL_FAR,
       UWOP_EPILOG, UWOP_SPARE, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR, UWOP_PUSH_MACHFRAME };

static uint64_t creg(uint64_t cx, int i) { return L64(cx + CX_REG(i)); }
static void sreg(uint64_t cx, int i, uint64_t v) { S64(cx + CX_REG(i), v); }

/* Is the code at pc an epilog?  If so, emulate it and return 1. */
static int try_epilog(uint64_t base, uint64_t fe, uint64_t pc, uint64_t cx, int frame_reg)
{
    const uint8_t *p = PTR(pc);
    uint64_t rsp = creg(cx, 4);
    int i = 0;
    /* optional: add rsp, imm  |  lea rsp, [frame + disp] */
    if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xc4) { rsp += (int8_t)p[3]; i = 4; }
    else if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xc4) { rsp += (int32_t)L32(pc + 3); i = 7; }
    else if ((p[0] & 0xfe) == 0x48 && p[1] == 0x8d) {
        int rex_b = p[0] & 1;
        int modrm = p[2];
        if (((modrm >> 3) & 7) != 4) goto pops; /* dest must be rsp */
        int rm = (modrm & 7) | (rex_b << 3);
        if (rm != frame_reg) return 0;
        if ((modrm >> 6) == 1) { rsp = creg(cx, rm) + (int8_t)p[3]; i = 4; }
        else if ((modrm >> 6) == 2) { rsp = creg(cx, rm) + (int32_t)L32(pc + 3); i = 7; }
        else return 0;
    }
pops:;
    int j = i;
    uint64_t sp2 = rsp;
    /* pops */
    for (;;) {
        if ((p[j] & 0xf8) == 0x58) { j += 1; sp2 += 8; continue; }
        if (p[j] == 0x41 && (p[j + 1] & 0xf8) == 0x58) { j += 2; sp2 += 8; continue; }
        break;
    }
    int is_ret = p[j] == 0xc3 || (p[j] == 0xc2) || (p[j] == 0xf3 && p[j + 1] == 0xc3);
    int is_jmp = p[j] == 0xe9 || p[j] == 0xeb || (p[j] == 0xff && (p[j + 1] & 0x38) == 0x20) ||
                 ((p[j] & 0xf0) == 0x40 && p[j + 1] == 0xff && (p[j + 2] & 0x38) == 0x20);
    if (!is_ret && !is_jmp) return 0;
    if (is_jmp && i == 0 && j == 0) return 0; /* a plain jmp is not an epilog */
    (void)base; (void)fe;
    /* execute */
    for (j = i;;) {
        if ((p[j] & 0xf8) == 0x58) { sreg(cx, p[j] & 7, L64(rsp)); rsp += 8; j += 1; continue; }
        if (p[j] == 0x41 && (p[j + 1] & 0xf8) == 0x58) { sreg(cx, 8 + (p[j + 1] & 7), L64(rsp)); rsp += 8; j += 2; continue; }
        break;
    }
    S64(cx + CX_RIP, L64(rsp));
    sreg(cx, 4, rsp + 8);
    return 1;
}

/* returns language handler (host fn pointer / guest address) or 0 */
uint64_t xr_virtual_unwind(uint32_t type, uint64_t base, uint64_t pc, uint64_t fe, uint64_t cx, uint64_t *hdata, uint64_t *frame)
{
    uint32_t begin = L32(fe);
    uint64_t ui = base + L32(fe + 8);
    uint8_t flags = L8(ui) >> 3, prolog = L8(ui + 1), ncodes = L8(ui + 2), fr = L8(ui + 3);
    int frame_reg = fr & 15, frame_off = fr >> 4;
    uint64_t off = pc - (base + begin);

    /* establisher frame */
    if (frame_reg) {
        int in_prolog_before_set = 0;
        if (off < prolog) {
            in_prolog_before_set = 1;
            for (int i = 0; i < ncodes; i++) {
                uint8_t code_off = L8(ui + 4 + 2 * i), op = L8(ui + 5 + 2 * i) & 15;
                if (op == UWOP_SET_FPREG && off >= code_off) in_prolog_before_set = 0;
            }
        }
        *frame = in_prolog_before_set ? creg(cx, 4) : creg(cx, frame_reg) - 16ull * frame_off;
    } else {
        *frame = creg(cx, 4);
    }

    if (off >= prolog && try_epilog(base, fe, pc, cx, frame_reg)) return 0;

    for (;;) {
        for (int i = 0; i < ncodes; i++) {
            uint8_t code_off = L8(ui + 4 + 2 * i), opinfo = L8(ui + 5 + 2 * i);
            uint8_t op = opinfo & 15, info = opinfo >> 4;
            int skip = off < prolog && code_off > off; /* not yet executed */
            int slots = 1;
            switch (op) {
            case UWOP_ALLOC_LARGE: slots = info ? 3 : 2; break;
            case UWOP_SAVE_NONVOL: case UWOP_SAVE_XMM128: slots = 2; break;
            case UWOP_SAVE_NONVOL_FAR: case UWOP_SAVE_XMM128_FAR: slots = 3; break;
            case UWOP_EPILOG: slots = 2; break;
            default: break;
            }
            if (!skip) {
                uint64_t rsp = creg(cx, 4);
                switch (op) {
                case UWOP_PUSH_NONVOL: sreg(cx, info, L64(rsp)); sreg(cx, 4, rsp + 8); break;
                case UWOP_ALLOC_LARGE:
                    if (!info) sreg(cx, 4, rsp + 8ull * L16(ui + 6 + 2 * i));
                    else sreg(cx, 4, rsp + L32(ui + 6 + 2 * i));
                    break;
                case UWOP_ALLOC_SMALL: sreg(cx, 4, rsp + 8ull * info + 8); break;
                case UWOP_SET_FPREG: sreg(cx, 4, creg(cx, frame_reg) - 16ull * frame_off); break;
                case UWOP_SAVE_NONVOL: sreg(cx, info, L64(*frame + 8ull * L16(ui + 6 + 2 * i))); break;
                case UWOP_SAVE_NONVOL_FAR: sreg(cx, info, L64(*frame + L32(ui + 6 + 2 * i))); break;
                case UWOP_SAVE_XMM128: memcpy(PTR(cx + CX_XMM(info)), PTR(*frame + 16ull * L16(ui + 6 + 2 * i)), 16); break;
                case UWOP_SAVE_XMM128_FAR: memcpy(PTR(cx + CX_XMM(info)), PTR(*frame + L32(ui + 6 + 2 * i)), 16); break;
                case UWOP_PUSH_MACHFRAME: {
                    uint64_t sp = rsp + (info ? 8 : 0);
                    S64(cx + CX_RIP, L64(sp));
                    sreg(cx, 4, L64(sp + 24));
                    return 0;
                }
                default: break;
                }
            }
            i += slots - 1;
        }
        if (!(flags & 4)) break; /* UNW_FLAG_CHAININFO */
        uint64_t chained = ui + 4 + 2 * ((ncodes + 1) & ~1);
        ui = base + L32(chained + 8);
        flags = L8(ui) >> 3; prolog = L8(ui + 1); ncodes = L8(ui + 2);
        off = ~0ull >> 1; /* chained parts are fully executed */
    }
    uint64_t rsp = creg(cx, 4);
    S64(cx + CX_RIP, L64(rsp));
    sreg(cx, 4, rsp + 8);

    uint64_t uiorig = base + L32(fe + 8);
    uint8_t f0 = L8(uiorig) >> 3, n0 = L8(uiorig + 2);
    if ((f0 & type & 3) && !(f0 & 4)) {
        uint64_t hp = uiorig + 4 + 2 * ((n0 + 1) & ~1);
        *hdata = hp + 4;
        LoadedModule *lm = xr_module_by_addr(base);
        uint32_t hrva = L32(hp);
        /* language handler: resolve to host function via an export-free lookup */
        extern xr_fn xr_resolve(Ctx *, uint64_t);
        (void)lm;
        return base + hrva;
    }
    return 0;
}

static uint64_t lookup_fe(uint64_t pc, uint64_t *base)
{
    LoadedModule *lm = xr_module_by_addr(pc);
    if (!lm || !lm->pdata_rva) return 0;
    uint32_t rva = (uint32_t)(pc - (uint64_t)lm->img);
    uint32_t lo = 0, hi = lm->pdata_size / 12;
    uint8_t *pd = lm->img + lm->pdata_rva;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint32_t b = L32((uint64_t)pd + 12 * mid), e = L32((uint64_t)pd + 12 * mid + 4);
        if (rva < b) hi = mid;
        else if (rva >= e) lo = mid + 1;
        else { *base = (uint64_t)lm->img; return (uint64_t)(pd + 12 * mid); }
    }
    return 0;
}

HLE(RtlVirtualUnwind)
{
    uint64_t hd = 0, fr = 0;
    uint64_t h = xr_virtual_unwind((uint32_t)A1, A2, A3, A4, ARG(5), &hd, &fr);
    if (ARG(6)) S64(ARG(6), hd);
    if (ARG(7)) S64(ARG(7), fr);
    RET(h);
}

/* ---------------------------------------------------------------- dispatch */
#define EXC_NONCONTINUABLE 1
#define EXC_UNWINDING 2
#define EXC_EXIT_UNWIND 4
#define EXC_TARGET_UNWIND 0x20
enum { ExceptionContinueExecution, ExceptionContinueSearch, ExceptionNestedException, ExceptionCollidedUnwind };

static void describe_cpp(uint64_t rec, char *name, size_t n)
{
    snprintf(name, n, "?");
    if (L32(rec) != 0xe06d7363) return;
    uint64_t ti = L64(rec + 0x20 + 16), base = L64(rec + 0x20 + 24);
    if (!ti || !base) return;
    uint32_t cta = L32(ti + 12);
    if (!cta) return;
    uint32_t ct0 = L32(base + cta + 4);
    uint32_t td = L32(base + ct0 + 4);
    snprintf(name, n, "%s", (char *)PTR(base + td + 16));
}

/* Phase 1: search for a handler.  Handlers that accept the exception call
 * RtlUnwindEx themselves (C++ / SEH), which performs phase 2. */
/* context of the raise site while its handlers run (per thread) */
static _Thread_local uint64_t raise_cx;
static void dispatch(Ctx *c, uint64_t rec, uint64_t cx0)
{
    uint64_t saved_raise = raise_cx;
    raise_cx = cx0;
    uint8_t *cx = malloc(CONTEXT_SIZE);
    memcpy(cx, PTR(cx0), CONTEXT_SIZE);
    uint8_t *dc = calloc(1, 0x50); /* DISPATCHER_CONTEXT */
    for (int depth = 0; depth < 512; depth++) {
        uint64_t pc = L64((uint64_t)cx + CX_RIP), base = 0;
        uint64_t fe = lookup_fe(pc, &base);
        if (!fe) {
            if (!xr_module_by_addr(pc)) break; /* left recompiled code (thread start) */
            /* leaf function */
            uint64_t rsp = creg((uint64_t)cx, 4);
            S64((uint64_t)cx + CX_RIP, L64(rsp));
            sreg((uint64_t)cx, 4, rsp + 8);
            continue;
        }
        uint8_t prev[CONTEXT_SIZE];
        memcpy(prev, cx, CONTEXT_SIZE);
        uint64_t hd = 0, frame = 0;
        uint64_t handler = xr_virtual_unwind(1, base, pc, fe, (uint64_t)cx, &hd, &frame);
        if (handler) {
            S64((uint64_t)dc + 0x00, pc);
            S64((uint64_t)dc + 0x08, base);
            S64((uint64_t)dc + 0x10, fe);
            S64((uint64_t)dc + 0x18, frame);
            S64((uint64_t)dc + 0x20, 0);
            S64((uint64_t)dc + 0x28, (uint64_t)prev);
            S64((uint64_t)dc + 0x30, handler);
            S64((uint64_t)dc + 0x38, hd);
            if (xr_trace) { char b[64]; xr_log("[eh] phase1 handler %s for frame %llx\n", xr_describe(handler, b, sizeof b), (unsigned long long)frame); }
            uint64_t disp = GCALL(c, handler, rec, frame, (uint64_t)prev, (uint64_t)dc);
            if ((uint32_t)disp == ExceptionContinueExecution) {
                xr_fatal(c, "exception handler requested continue-execution (resuming at a raise site is not supported)");
            }
        }
    }
    raise_cx = saved_raise;
    char name[256];
    describe_cpp(rec, name, sizeof name);
    xr_fatal(c, "unhandled exception 0x%08x (%s)", L32(rec), name);
}

HLE(RaiseException)
{
    uint32_t code = (uint32_t)A1, flags = (uint32_t)A2, nargs = (uint32_t)A3;
    uint64_t args = A4;
    if (code == 0x406D1388) RET(0); /* thread naming */
    uint8_t rec[0x98] = {0};
    S32((uint64_t)rec, code);
    S32((uint64_t)rec + 4, flags & EXC_NONCONTINUABLE);
    S64((uint64_t)rec + 0x10, L64(c->r[4]));
    if (nargs > 15) nargs = 15;
    S32((uint64_t)rec + 0x18, nargs);
    for (uint32_t i = 0; i < nargs; i++) S64((uint64_t)rec + 0x20 + 8 * i, L64(args + 8 * i));
    uint8_t *cx = calloc(1, CONTEXT_SIZE);
    for (int i = 0; i < 16; i++) S64((uint64_t)cx + CX_REG(i), c->r[i]);
    S64((uint64_t)cx + CX_REG(4), c->r[4] + 8);
    S64((uint64_t)cx + CX_RIP, L64(c->r[4]));
    for (int i = 0; i < 16; i++) memcpy(cx + CX_XMM(i), &c->x[i], 16);
    S32((uint64_t)cx + CX_MXCSR, c->mxcsr);
    char name[256];
    describe_cpp((uint64_t)rec, name, sizeof name);
    xr_log("[eh] RaiseException 0x%08x %s\n", code, name);
    if (xr_trace) xr_backtrace(c);
    dispatch(c, (uint64_t)rec, (uint64_t)cx);
}

/* ---------------------------------------------------------------- resuming */
static uint32_t primary_begin(uint64_t fe, uint64_t base)
{
    for (int i = 0; i < 32; i++) {
        uint64_t ui = base + L32(fe + 8);
        if (!((L8(ui) >> 3) & 4)) return L32(fe);
        fe = ui + 4 + 2 * ((L8(ui + 2) + 1) & ~1);
    }
    return L32(fe);
}

/* Transfer control to guest address `ip` with register state `cx`, inside
 * the live host frame of the recompiled function that owns `ip`. */
static void resume_at(Ctx *c, uint64_t cx, uint64_t ip) __attribute__((noreturn));
static void resume_at(Ctx *c, uint64_t cx, uint64_t ip)
{
    uint64_t base = 0;
    uint64_t fe = lookup_fe(ip, &base);
    if (!fe) xr_fatal(c, "resume target %llx is not inside a known function", (unsigned long long)ip);
    uint32_t owner = primary_begin(fe, base);
    uint64_t rsp = creg(cx, 4);
    XrEhFrame *f = c->ehtop;
    for (; f; f = f->prev)
        if (*f->base == base && f->entry_rva == owner && f->rsp >= rsp) break;
    if (!f) {
        char b[64];
        xr_fatal(c, "no landing pad for resume at %s (owner rva %x)", xr_describe(ip, b, sizeof b), owner);
    }
    for (int i = 0; i < 16; i++) c->r[i] = creg(cx, i);
    for (int i = 0; i < 16; i++) memcpy(&c->x[i], PTR(cx + CX_XMM(i)), 16);
    c->ehtop = f;
    c->resume_rva = ip - base;
    if (xr_trace) {
        char b[64];
        xr_log("[eh] resuming at %s rsp=%llx (pad frame %p, host sp %p)\n", xr_describe(ip, b, sizeof b), (unsigned long long)rsp,
               (void *)f, __builtin_frame_address(0));
        for (XrEhFrame *g = c->ehtop; g; g = g->prev) xr_log("[eh]   chain %p rva %x rsp %llx\n", (void *)g, g->entry_rva, (unsigned long long)g->rsp);
        os_host_backtrace(f);
    }
    if ((uintptr_t)f < (uintptr_t)__builtin_frame_address(0))
        xr_fatal(c, "landing pad frame %p for %llx is below the current host stack (stale)", (void *)f, (unsigned long long)ip);
    XR_LONGJMP(f->jb);
}

#define STATUS_UNWIND 0xc0000027u
#define STATUS_UNWIND_CONSOLIDATE 0x80000029u

static void unwind_to(Ctx *c, uint64_t target_frame, uint64_t target_ip, uint64_t rec, uint64_t retval) __attribute__((noreturn));
static void unwind_to(Ctx *c, uint64_t target_frame, uint64_t target_ip, uint64_t rec, uint64_t retval)
{
    /* context of RtlUnwindEx's caller */
    uint8_t *cx = calloc(1, CONTEXT_SIZE);
    for (int i = 0; i < 16; i++) S64((uint64_t)cx + CX_REG(i), c->r[i]);
    S64((uint64_t)cx + CX_REG(4), c->r[4] + 8);
    S64((uint64_t)cx + CX_RIP, L64(c->r[4]));
    for (int i = 0; i < 16; i++) memcpy(cx + CX_XMM(i), &c->x[i], 16);
    uint8_t localrec[0x98] = {0};
    if (!rec) { rec = (uint64_t)localrec; S32(rec, STATUS_UNWIND); }
    S32(rec + 4, L32(rec + 4) | EXC_UNWINDING | (target_frame ? 0 : EXC_EXIT_UNWIND));
    uint8_t *dc = calloc(1, 0x50);
    uint8_t *prev = malloc(CONTEXT_SIZE);
    for (int depth = 0;; depth++) {
        if (depth > 4096) xr_fatal(c, "unwind did not reach target frame %llx", (unsigned long long)target_frame);
        uint64_t pc = L64((uint64_t)cx + CX_RIP), base = 0;
        uint64_t fe = lookup_fe(pc, &base);
        memcpy(prev, cx, CONTEXT_SIZE);
        if (!fe && !xr_module_by_addr(pc) && raise_cx) {
            /* reached the dispatcher boundary: continue from the raise site */
            memcpy(cx, PTR(raise_cx), CONTEXT_SIZE);
            raise_cx = 0;
            continue;
        }
        if (!fe) {
            if (!xr_module_by_addr(pc)) xr_fatal(c, "unwind left recompiled code before reaching frame %llx", (unsigned long long)target_frame);
            uint64_t rsp = creg((uint64_t)cx, 4);
            S64((uint64_t)cx + CX_RIP, L64(rsp));
            sreg((uint64_t)cx, 4, rsp + 8);
            continue;
        }
        uint64_t hd = 0, frame = 0;
        uint64_t handler = xr_virtual_unwind(2, base, pc, fe, (uint64_t)cx, &hd, &frame);
        int is_target = frame == target_frame;
        if (is_target) S32(rec + 4, L32(rec + 4) | EXC_TARGET_UNWIND);
        if (handler) {
            S64((uint64_t)dc + 0x00, pc);
            S64((uint64_t)dc + 0x08, base);
            S64((uint64_t)dc + 0x10, fe);
            S64((uint64_t)dc + 0x18, frame);
            S64((uint64_t)dc + 0x20, target_ip);
            S64((uint64_t)dc + 0x28, (uint64_t)prev);
            S64((uint64_t)dc + 0x30, handler);
            S64((uint64_t)dc + 0x38, hd);
            S32((uint64_t)dc + 0x48, 0);
            GCALL(c, handler, rec, frame, (uint64_t)prev, (uint64_t)dc);
        }
        if (is_target) break;
    }
    /* `prev` is now the target function's own context */
    if (L32(rec) == STATUS_UNWIND_CONSOLIDATE) {
        /* e.g. __CxxCallCatchBlock: runs the catch funclet, returns the continuation */
        uint64_t cb = L64(rec + 0x20);
        target_ip = GCALL(c, cb, rec);
    } else {
        sreg((uint64_t)prev, 0, retval);
    }
    S64((uint64_t)prev + CX_RIP, target_ip);
    resume_at(c, (uint64_t)prev, target_ip);
}

HLE(RtlUnwindEx)
{
    if (xr_trace) xr_log("[eh] RtlUnwindEx frame=%llx ip=%llx\n", (unsigned long long)A1, (unsigned long long)A2);
    unwind_to(c, A1, A2, A3, A4);
}
HLE(RtlUnwind) { unwind_to(c, A1, A2, A3, A4); }

/* MSVC _JUMP_BUFFER: Frame 0, Rbx 8, Rsp 16, Rbp 24, Rsi 32, Rdi 40, R12..R15 48..72, Rip 80, MxCsr 88, Xmm6.. 96 */
HLE(longjmp)
{
    uint64_t jb = A1;
    uint64_t val = (uint32_t)A2 ? (uint32_t)A2 : 1;
    uint8_t *cx = calloc(1, CONTEXT_SIZE);
    for (int i = 0; i < 16; i++) S64((uint64_t)cx + CX_REG(i), c->r[i]);
    static const int regs[] = {3, 4, 5, 6, 7, 12, 13, 14, 15};
    for (int i = 0; i < 9; i++) sreg((uint64_t)cx, regs[i], L64(jb + 8 + 8 * (uint64_t)i));
    sreg((uint64_t)cx, 0, val);
    for (int i = 0; i < 10; i++) memcpy(cx + CX_XMM(6 + i), PTR(jb + 96 + 16 * (uint64_t)i), 16);
    resume_at(c, (uint64_t)cx, L64(jb + 80));
}

const HleEntry hle_eh_table[] = {REG(RtlVirtualUnwind), REG(RaiseException), REG(RtlUnwindEx), REG(RtlUnwind), {0, 0}};
/* implementations that take precedence over recompiled runtime-DLL exports */
const HleEntry hle_override_table[] = {REG(longjmp), {0, 0}};
