/* Runs each sampled instruction natively and through its recompiled C
 * translation on identical random inputs; reports any difference. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "harness.h"

uint64_t xr_g;
uint64_t g_fl;
void run_native(NState *s, void (*fn)(void));
void xr_fault(Ctx *c, const char *w) { (void)c; (void)w; }
void xr_failfast(Ctx *c) { (void)c; }
void xr_unimpl(Ctx *c, uint32_t r, const char *t) { (void)c; (void)r; (void)t; }
void xr_cpuid(Ctx *c) { (void)c; }
uint64_t xr_rdtsc(void) { return 0; }
void xr_mxcsr_changed(Ctx *c) { (void)c; }
xr_fn xr_resolve(Ctx *c, uint64_t t) { (void)c; return (xr_fn)(uintptr_t)t; }

static _Alignas(64) uint8_t mem_native[8192]; static _Alignas(64) uint8_t mem_xlat[8192]; static _Alignas(64) uint8_t mem_init[8192];
static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static uint64_t interesting(void)
{
    static const uint64_t v[] = {0, 1, 2, 0xffffffffffffffffull, 0x7fffffff, 0x80000000, 0xffffffff, 0x7fffffffffffffffull,
                                 0x8000000000000000ull, 0xff, 0x80, 0x7f, 0xffff, 0x8000, 31, 32, 63, 64, 0x100000000ull};
    switch (rnd() % 4) {
    case 0: return v[rnd() % (sizeof v / sizeof *v)];
    case 1: return rnd() % 1000;
    default: return rnd();
    }
}
static void rnd_xmm(uint8_t *x)
{
    for (int lane = 0; lane < 8; lane++) {
        float f;
        uint32_t u;
        switch (rnd() % 8) {
        case 0: f = (float)((int64_t)(rnd() % 2001) - 1000) / 8.0f; memcpy(&u, &f, 4); break;
        case 1: f = (float)(rnd() % 100000) * 0.01f - 300.0f; memcpy(&u, &f, 4); break;
        case 2: u = 0x7fc00000u; break;            /* NaN */
        case 3: u = (rnd() & 1) ? 0x7f800000u : 0xff800000u; break;
        case 4: u = (rnd() & 1) ? 0x80000000u : 0; break;
        case 5: { double d = (double)((int64_t)(rnd() % 20001) - 10000) / 16.0; uint64_t q; memcpy(&q, &d, 8); memcpy(x + lane * 4, &q, 8); lane++; continue; }
        default: u = (uint32_t)rnd(); break;
        }
        memcpy(x + lane * 4, &u, 4);
    }
}

/* flags that are undefined (or that we do not model, AF) per mnemonic */
static uint64_t undefined_flags(const char *shape)
{
    char m[32];
    sscanf(shape, "%31s", m);
    const uint64_t CF = 1, PF = 4, ZF = 0x40, SF = 0x80, OF = 0x800;
    if (!strcmp(m, "mul") || !strcmp(m, "imul")) return PF | ZF | SF;
    if (!strncmp(m, "sh", 2) || !strcmp(m, "sar") || !strcmp(m, "sal")) return OF;
    if (!strncmp(m, "ro", 2) || !strncmp(m, "rc", 2)) return PF | ZF | SF | ((strchr(shape, 'i') ? 0 : OF));
    if (!strncmp(m, "bt", 2)) return PF | ZF | SF | OF;
    if (!strcmp(m, "bsf") || !strcmp(m, "bsr")) return CF | PF | SF | OF;
    if (!strcmp(m, "tzcnt") || !strcmp(m, "lzcnt")) return PF | SF | OF;
    if (!strcmp(m, "shld") || !strcmp(m, "shrd")) return OF;
    return 0;
}

static XrJmpBuf fault_jb;
static volatile int in_native;
static LONG WINAPI veh(EXCEPTION_POINTERS *e)
{
    if (in_native && (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
                      e->ExceptionRecord->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                      e->ExceptionRecord->ExceptionCode == EXCEPTION_INT_OVERFLOW)) {
        in_native = 0;
        XR_LONGJMP(fault_jb);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv)
{
    int iters = argc > 1 ? atoi(argv[1]) : 200;
    const char *only = argc > 2 ? argv[2] : 0;
    AddVectoredExceptionHandler(1, veh);
    setvbuf(stdout, 0, _IONBF, 0);
    int verbose = getenv("CONF_VERBOSE") != 0;
    int failed_tests = 0, total = 0, skipped = 0;
    for (int t = 0; t < ntests; t++) {
        const Test *T = &tests[t];
        if (only && !strstr(T->shape, only)) continue;
        int bad = 0;
        char why[256] = "";
        if (verbose) printf("test %d %s | %s\n", t, T->shape, T->text);
        for (int it = 0; it < iters && !bad; it++) {
            NState ns;
            memset(&ns, 0, sizeof ns);
            for (int r = 0; r < 16; r++) ns.r[r] = interesting();
            for (int r = 0; r < 16; r++) rnd_xmm(ns.x[r]);
            ns.fl = 0x202 | (rnd() & 0x8d5);
            for (size_t i = 0; i < sizeof mem_init; i++) mem_init[i] = (uint8_t)rnd();
            if (T->index >= 0) ns.r[T->index] = T->vec ? 0 : rnd() % 16;
            /* vector memory operands: effective address 32-byte aligned */
            uint64_t base_off = T->vec ? (uint64_t)(2048 - T->disp) : 2048;
            if (T->vec && ((uint64_t)(2048 - T->disp) > 6000 || (int64_t)(2048 - T->disp) < 64)) base_off = 2048;
            Ctx c;
            memset(&c, 0, sizeof c);
            memcpy(mem_native, mem_init, sizeof mem_init);
            memcpy(mem_xlat, mem_init, sizeof mem_init);
            NState in = ns;
            if (T->base >= 0) ns.r[T->base] = (uint64_t)mem_native + base_off;
            for (int r = 0; r < 16; r++) c.r[r] = in.r[r];
            if (T->base >= 0) c.r[T->base] = (uint64_t)mem_native + base_off;   /* same buffer: addresses match */
            if (T->index >= 0) c.r[T->index] = ns.r[T->index];
            memcpy(c.x, in.x, sizeof c.x);
            c.mxcsr = 0x1f80;
            g_fl = in.fl;
            {
                int faulted = 0;
                __try { run_native(&ns, T->native); }
                __except (EXCEPTION_EXECUTE_HANDLER) { faulted = 1; }
                if (faulted) { skipped++; goto next; }
            }
            /* native result -> mem_xlat (snapshot), restore input, run translation in place */
            memcpy(mem_xlat, mem_native, sizeof mem_native);
            memcpy(mem_native, mem_init, sizeof mem_init);
            T->xlat(&c);
            {   /* swap so mem_native = native result, mem_xlat = translated result */
                static uint8_t tmp[8192];
                memcpy(tmp, mem_native, sizeof tmp);
                memcpy(mem_native, mem_xlat, sizeof tmp);
                memcpy(mem_xlat, tmp, sizeof tmp);
            }
            /* compare */
            for (int r = 0; r < 16 && !bad; r++) {
                if (r == 4) continue;
                uint64_t a = ns.r[r], b = c.r[r];
                if (a != b) { bad = 1; snprintf(why, sizeof why, "r%d native %016llx xlat %016llx (in %016llx)", r, (unsigned long long)a, (unsigned long long)b, (unsigned long long)in.r[r]); }
            }
            for (int r = 0; r < 16 && !bad; r++)
                if (memcmp(ns.x[r], &c.x[r], 32)) {
                    bad = 1;
                    uint32_t *p = (uint32_t *)ns.x[r], *q = (uint32_t *)&c.x[r], *i0 = (uint32_t *)in.x[r];
                    snprintf(why, sizeof why, "xmm%d native %08x %08x %08x %08x | %08x.. xlat %08x %08x %08x %08x | %08x.. (in %08x %08x)", r, p[0], p[1], p[2], p[3], p[4],
                             q[0], q[1], q[2], q[3], q[4], i0[0], i0[1]);
                }
            uint64_t mask = 0x8c5 & ~undefined_flags(T->shape);
            if (!bad && (ns.fl & mask) != (g_fl & mask)) {
                bad = 1;
                snprintf(why, sizeof why, "flags native %03llx xlat %03llx (mask %03llx, in %03llx)", (unsigned long long)(ns.fl & 0x8d5),
                         (unsigned long long)(g_fl & 0x8d5), (unsigned long long)mask, (unsigned long long)in.fl);
            }
            if (!bad && memcmp(mem_native, mem_xlat, sizeof mem_native)) {
                bad = 1;
                for (size_t i = 0; i < sizeof mem_native; i++)
                    if (mem_native[i] != mem_xlat[i]) { snprintf(why, sizeof why, "memory differs at +%d", (int)i - (int)base_off); break; }
            }
        next:;
        }
        total++;
        if (bad) { failed_tests++; printf("FAIL %-40s %-50s %s\n", T->shape, T->text, why); }
    }
    printf("\n%d tests, %d failed, %d native faults skipped\n", total, failed_tests, skipped);
    return failed_tests != 0;
}
