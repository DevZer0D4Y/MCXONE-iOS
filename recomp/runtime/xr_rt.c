/* Core runtime: PE image loading/linking for recompiled modules, guest
 * threads, guest<->host calls and diagnostics.  No CPU emulation happens
 * here: every guest instruction was compiled ahead of time. */
#include "rt.h"
#include <stdarg.h>

LoadedModule xr_mods[XR_MAX_MODULES];
int xr_nmods;
int xr_trace;
const char *xr_game_dir = ".";
const char *xr_sys_dir = ".";
const char *xr_data_dir = ".";
static uint8_t *xr_peb;

#define RET_SENTINEL 0xdeadbeefcafe0000ull

/* ------------------------------------------------------------------ logging */
static OsMutex log_lock;
void xr_log(const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (log_lock.p) os_mutex_lock(&log_lock);
    os_debug_print(buf);
    if (log_lock.p) os_mutex_unlock(&log_lock);
}

LoadedModule *xr_module_by_addr(uint64_t a)
{
    for (int i = 0; i < xr_nmods; i++)
        if (a - (uint64_t)xr_mods[i].img < xr_mods[i].size)
            return &xr_mods[i];
    return 0;
}

static const XrFunc *functab_find(const XrModule *m, uint32_t rva)
{
    unsigned lo = 0, hi = m->nfunc;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (m->functab[mid].rva < rva) lo = mid + 1;
        else hi = mid;
    }
    if (lo < m->nfunc && m->functab[lo].rva == rva) return &m->functab[lo];
    return 0;
}

/* host function pointer -> "module!rva" (for diagnostics) */
static const char *host_fn_name(uint64_t p, char *buf, size_t n)
{
    for (int i = 0; i < xr_nmods; i++) {
        const XrModule *m = xr_mods[i].m;
        for (unsigned k = 0; k < m->nfunc; k++)
            if ((uint64_t)m->functab[k].fn == p) {
                snprintf(buf, n, "%s!%x", m->id, m->functab[k].rva);
                return buf;
            }
    }
    return 0;
}

const char *xr_describe(uint64_t a, char *buf, size_t n)
{
    LoadedModule *lm = xr_module_by_addr(a);
    if (lm) snprintf(buf, n, "%s+0x%llx", lm->m->id, (unsigned long long)(a - (uint64_t)lm->img));
    else if (!host_fn_name(a, buf, n)) snprintf(buf, n, "0x%llx", (unsigned long long)a);
    return buf;
}

void xr_backtrace(Ctx *c)
{
    char b[128];
    xr_log("  regs: rax=%llx rcx=%llx rdx=%llx rbx=%llx rsp=%llx rbp=%llx rsi=%llx rdi=%llx\n",
           c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7]);
    xr_log("        r8=%llx r9=%llx r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx\n",
           c->r[8], c->r[9], c->r[10], c->r[11], c->r[12], c->r[13], c->r[14], c->r[15]);
    XrThread *t = c->thread;
    uint64_t sp = c->r[4];
    uint64_t top = t ? (uint64_t)t->stack + t->stack_size : sp + 0x2000;
    int shown = 0;
    xr_log("  guest stack return addresses:\n");
    for (uint64_t p = sp & ~7ull; p + 8 <= top && shown < 32; p += 8) {
        uint64_t v = L64(p);
        LoadedModule *lm = xr_module_by_addr(v);
        if (lm && v - (uint64_t)lm->img >= lm->text_lo && v - (uint64_t)lm->img < lm->text_hi) {
            xr_log("    [sp+%llx] %s\n", (unsigned long long)(p - sp), xr_describe(v, b, sizeof b));
            shown++;
        }
    }
}

void xr_fatal(Ctx *c, const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    xr_log("\n*** FATAL: %s\n", buf);
    if (c) xr_backtrace(c);
    os_exit(3);
}

void xr_fault(Ctx *c, const char *what) { xr_fatal(c, "guest fault: %s", what); }
void xr_failfast(Ctx *c) { xr_fatal(c, "__fastfail(%llu)", (unsigned long long)c->r[1]); }
void xr_unimpl(Ctx *c, uint32_t rva, const char *text)
{
    xr_fatal(c, "unimplemented instruction at rva %x: %s", rva, text);
}

void xr_cpuid(Ctx *c)
{
    /* Report an AMD Jaguar-class CPU (the Xbox One): SSE4.2 + AVX, no AVX2/FMA. */
    uint32_t leaf = (uint32_t)c->r[0], sub = (uint32_t)c->r[1];
    uint32_t a = 0, b = 0, cc = 0, d = 0;
    (void)sub;
    switch (leaf) {
    case 0: a = 0xd; b = 0x68747541; d = 0x69746e65; cc = 0x444d4163; break; /* AuthenticAMD */
    case 1:
        a = 0x00700f01;
        b = (8u << 16) | (8u << 8);
        cc = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23) |
             (1u << 25) | (1u << 26) | (1u << 27) | (1u << 28) | (1u << 29);
        d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 19) | (1u << 23) | (1u << 24) | (1u << 25) |
            (1u << 26) | (1u << 28);
        break;
    case 0xd: if (sub == 0) { a = 7; b = 0x340; cc = 0x340; } break;
    case 0x80000000: a = 0x80000008; break;
    case 0x80000001: cc = 1; d = (1u << 29) | (1u << 11) | (1u << 20); break;
    default: break;
    }
    c->r[0] = a; c->r[3] = b; c->r[1] = cc; c->r[2] = d;
}

uint64_t xr_rdtsc(void) { return os_ticks_ns(); }
void xr_mxcsr_changed(Ctx *c)
{
    static int once;
    if ((c->mxcsr & 0x6000) && !once) { once = 1; xr_log("[xr] note: guest set MXCSR rounding %x (ignored)\n", c->mxcsr); }
}

xr_fn xr_resolve(Ctx *c, uint64_t t)
{
    if (t < 0x10000) {
        /* most often a COM call on a bad object: show what rcx points at */
        uint64_t o = c->r[1];
        if (o > 0x10000) {
            xr_log("[xr] rcx=%llx: %llx %llx %llx %llx\n", (unsigned long long)o, (unsigned long long)L64(o), (unsigned long long)L64(o + 8),
                   (unsigned long long)L64(o + 16), (unsigned long long)L64(o + 24));
            uint64_t vt = L64(o);
            if (vt > 0x10000) {
                char b[64];
                xr_log("[xr]   vtable %s: %llx %llx %llx %llx\n", xr_describe(vt, b, sizeof b), (unsigned long long)L64(vt),
                       (unsigned long long)L64(vt + 8), (unsigned long long)L64(vt + 16), (unsigned long long)L64(vt + 24));
                extern uint64_t os_host_image_base(void);
                uint64_t hb = os_host_image_base();
                xr_log("[xr]   host offsets: [o+16] %llx, vt[1] %llx (llvm-symbolizer --obj=mcxr.exe 0x140000000+off)\n",
                       (unsigned long long)(L64(o + 16) - hb), (unsigned long long)(L64(vt + 8) - hb));
            }
        }
        xr_fatal(c, "call through null/small pointer 0x%llx", (unsigned long long)t);
    }
    for (int i = 0; i < xr_nmods; i++) {
        LoadedModule *lm = &xr_mods[i];
        uint64_t rva = t - (uint64_t)lm->img;
        if (rva < lm->size) {
            const XrFunc *f = functab_find(lm->m, (uint32_t)rva);
            if (!f) xr_fatal(c, "indirect branch to %s+0x%llx: not a recompiled function entry", lm->m->id, (unsigned long long)rva);
            return f->fn;
        }
    }
    return (xr_fn)(uintptr_t)t;
}

/* ------------------------------------------------------------------ threads */
static _Thread_local XrThread *cur_thread;
static uint32_t tid_counter = 0x100;
uint32_t xr_next_tid(void) { return __atomic_add_fetch(&tid_counter, 4, __ATOMIC_SEQ_CST); }
XrThread *xr_thread_current(void) { return cur_thread; }

static void tls_setup(XrThread *t)
{
    uint64_t *arr = calloc(XR_MAX_MODULES, 8);
    for (int i = 0; i < xr_nmods; i++) {
        LoadedModule *lm = &xr_mods[i];
        if (!lm->tls_rva) continue;
        uint8_t *td = lm->img + lm->tls_rva;
        uint64_t start = L64((uint64_t)td), end = L64((uint64_t)td + 8);
        uint32_t zero = L32((uint64_t)td + 32);
        uint64_t n = end - start;
        uint8_t *blk = calloc(1, n + zero + 16);
        memcpy(blk, (void *)start, n);
        t->tls_blocks[lm->tls_index] = blk;
        arr[lm->tls_index] = (uint64_t)blk;
    }
    S64((uint64_t)t->teb + TEB_TLS_PTR, (uint64_t)arr);
}

/* registry of live guest threads (diagnostics) */
#define XR_MAX_THREADS 256
static XrThread *all_threads[XR_MAX_THREADS];
static OsMutex threads_lock;
static void thread_register(XrThread *t, int add)
{
    if (!threads_lock.p) return;
    os_mutex_lock(&threads_lock);
    for (int i = 0; i < XR_MAX_THREADS; i++) {
        if (add && !all_threads[i]) { all_threads[i] = t; break; }
        if (!add && all_threads[i] == t) { all_threads[i] = 0; break; }
    }
    os_mutex_unlock(&threads_lock);
}
void xr_dump_threads(void)
{
    os_mutex_lock(&threads_lock);
    for (int i = 0; i < XR_MAX_THREADS; i++)
        if (all_threads[i]) {
            xr_log("---- guest thread tid %u\n", all_threads[i]->tid);
            xr_backtrace(&all_threads[i]->ctx);
        }
    os_mutex_unlock(&threads_lock);
}
static void watchdog(void *arg)
{
    uint32_t s = (uint32_t)(uintptr_t)arg;
    os_sleep_ms(s * 1000);
    xr_log("\n*** watchdog: %u s elapsed, dumping guest threads\n", s);
    xr_dump_threads();
    const char *ms = getenv("XR_MEMSEARCH");
    if (ms) {
        extern uint64_t os_memsearch(const void *, size_t, uint64_t *);
        uint16_t w[256];
        size_t n = strlen(ms);
        for (size_t i = 0; i < n && i < 256; i++) w[i] = (uint8_t)ms[i];
        uint64_t f1 = 0, f2 = 0;
        uint64_t a = os_memsearch(ms, n, &f1), b = os_memsearch(w, 2 * n, &f2);
        xr_log("[memsearch] '%s': %llu as UTF-8 (first %llx), %llu as UTF-16 (first %llx)\n", ms, (unsigned long long)a, (unsigned long long)f1,
               (unsigned long long)b, (unsigned long long)f2);
        const char *dump = getenv("XR_MEMDUMP");
        uint64_t at = f2 ? f2 : f1;
        if (dump && at) {
            FILE *f = fopen(dump, "wb");
            if (f) { fwrite((void *)(uintptr_t)(at - 4096), 1, 65536, f); fclose(f); }
            xr_log("[memsearch] dumped 64 KiB around %llx to %s\n", (unsigned long long)at, dump);
        }
    }
    extern void d3d_dump_stats(void);
    d3d_dump_stats();
    const char *cf = getenv("XR_COUNT_FILE");
    if (cf) {
        FILE *f = fopen(cf, "w");
        if (f) {
            for (int i = 0; i < xr_nmods; i++) {
                const XrModule *m = xr_mods[i].m;
                if (!m->counts) continue;
                for (unsigned k = 0; k < m->nfunc; k++)
                    if (m->counts[k]) fprintf(f, "%s %x %u\n", m->id, m->functab[k].rva, m->counts[k]);
            }
            fclose(f);
            xr_log("[xr] function entry counts written to %s\n", cf);
        }
    }
    os_exit(4);
}

XrThread *xr_thread_create_ctx(uint64_t guest_stack)
{
    XrThread *t = calloc(1, sizeof *t);
    if (guest_stack < (8u << 20)) guest_stack = 8u << 20;
    t->stack_size = guest_stack;
    t->stack = os_vm_reserve(guest_stack, 0);
    if (!t->stack || !os_vm_commit(t->stack, guest_stack)) xr_fatal(0, "cannot allocate guest stack");
    t->teb = calloc(1, TEB_SIZE);
    t->tid = xr_next_tid();
    S64((uint64_t)t->teb + TEB_STACK_BASE, (uint64_t)t->stack + guest_stack);
    S64((uint64_t)t->teb + TEB_STACK_LIMIT, (uint64_t)t->stack);
    S64((uint64_t)t->teb + TEB_SELF, (uint64_t)t->teb);
    S64((uint64_t)t->teb + TEB_PID, 0x1234);
    S64((uint64_t)t->teb + TEB_TID, t->tid);
    S64((uint64_t)t->teb + TEB_PEB, (uint64_t)xr_peb);
    t->ctx.gs = (uint64_t)t->teb;
    t->ctx.r[4] = ((uint64_t)t->stack + guest_stack - 0x100) & ~15ull;
    t->ctx.mxcsr = 0x1f80;
    t->ctx.thread = t;
    tls_setup(t);
    cur_thread = t;
    thread_register(t, 1);
    return t;
}

void xr_thread_destroy_ctx(XrThread *t)
{
    cur_thread = 0;
    thread_register(t, 0);
    for (int i = 0; i < XR_MAX_MODULES; i++) free(t->tls_blocks[i]);
    free((void *)L64((uint64_t)t->teb + TEB_TLS_PTR));
    os_vm_release(t->stack, t->stack_size);
    free(t->teb);
    free(t);
}

uint64_t xr_guest_call(Ctx *c, uint64_t fn, int n, const uint64_t *a)
{
    uint64_t save = c->r[4];
    /* HLE code reads its own arguments lazily from rcx/rdx/r8/r9 (and xmm0-3):
     * keep them intact across the nested guest call */
    uint64_t sv1 = c->r[1], sv2 = c->r[2], sv8 = c->r[8], sv9 = c->r[9], sv10 = c->r[10], sv11 = c->r[11];
    XMM sx[4];
    memcpy(sx, c->x, sizeof sx);
    struct Restore { int dummy; } restore_marker;
    (void)restore_marker;
    uint64_t sp = save - 0x40;
    int nstack = n > 4 ? n - 4 : 0;
    sp -= 0x20 + 8 * (uint64_t)nstack;
    sp &= ~15ull;
    static const int regs[4] = {1, 2, 8, 9};
    for (int i = 0; i < n && i < 4; i++) { c->r[regs[i]] = a[i]; c->x[i].q[0] = a[i]; }
    for (int i = 4; i < n; i++) S64(sp + 0x20 + 8 * (uint64_t)(i - 4), a[i]);
    sp -= 8;
    S64(sp, RET_SENTINEL);
    c->r[4] = sp;
    xr_resolve(c, fn)(c);
    if (c->r[4] != sp + 8)
        xr_log("[xr] warning: guest call to %llx returned with unbalanced stack (%llx vs %llx)\n",
               (unsigned long long)fn, (unsigned long long)c->r[4], (unsigned long long)(sp + 8));
    c->r[4] = save;
    c->r[1] = sv1; c->r[2] = sv2; c->r[8] = sv8; c->r[9] = sv9; c->r[10] = sv10; c->r[11] = sv11;
    uint64_t rax = c->r[0];
    memcpy(c->x, sx, sizeof sx);
    return rax;
}

/* ------------------------------------------------------------------ loader */
static uint8_t *read_file(const char *path, uint64_t *size)
{
    OsFile *f = os_file_open(path, 0, 0, 0);
    if (!f) return 0;
    int64_t n = os_file_size(f);
    uint8_t *p = malloc((size_t)n);
    int64_t got = 0;
    while (got < n) {
        int64_t r = os_file_read(f, p + got, (uint64_t)(n - got));
        if (r <= 0) break;
        got += r;
    }
    os_file_close(f);
    if (got != n) { free(p); return 0; }
    *size = (uint64_t)n;
    return p;
}

static int load_image(LoadedModule *lm)
{
    uint64_t fsize;
    uint8_t *d = read_file(lm->path, &fsize);
    if (!d) { xr_log("[xr] cannot read %s\n", lm->path); return 0; }
    uint32_t peo = L32((uint64_t)d + 0x3c);
    if (memcmp(d + peo, "PE\0\0", 4)) return 0;
    uint16_t nsec = *(uint16_t *)(d + peo + 6), optsize = *(uint16_t *)(d + peo + 20);
    uint16_t chars = *(uint16_t *)(d + peo + 22);
    uint8_t *opt = d + peo + 24;
    lm->entry_rva = L32((uint64_t)opt + 16);
    lm->pref_base = L64((uint64_t)opt + 24);
    lm->size = L32((uint64_t)opt + 56);
    uint32_t hdrsize = L32((uint64_t)opt + 60);
    uint8_t *dirs = opt + 112;
    lm->is_dll = (chars & 0x2000) != 0;
    lm->export_rva = L32((uint64_t)dirs + 0); lm->export_size = L32((uint64_t)dirs + 4);
    lm->pdata_rva = L32((uint64_t)dirs + 24); lm->pdata_size = L32((uint64_t)dirs + 28);
    uint32_t reloc_rva = L32((uint64_t)dirs + 40), reloc_size = L32((uint64_t)dirs + 44);
    lm->tls_rva = L32((uint64_t)dirs + 72);

    lm->img = os_vm_reserve(lm->size, lm->pref_base);
    if (!lm->img || !os_vm_commit(lm->img, lm->size)) { xr_log("[xr] cannot map %s\n", lm->path); return 0; }
    memcpy(lm->img, d, hdrsize);
    uint8_t *sec = opt + optsize;
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsize = L32((uint64_t)sec + 8), va = L32((uint64_t)sec + 12);
        uint32_t rawsize = L32((uint64_t)sec + 16), raw = L32((uint64_t)sec + 20);
        uint32_t ch = L32((uint64_t)sec + 36);
        uint32_t n = rawsize < vsize ? rawsize : vsize;
        if (!vsize) n = rawsize;
        memcpy(lm->img + va, d + raw, n);
        if ((ch & 0x20000000) && !lm->text_hi) { lm->text_lo = va; lm->text_hi = va + vsize; }
    }
    free(d);
    *lm->m->base = (uint64_t)lm->img;

    /* relocations: code targets become host function pointers */
    uint64_t delta = (uint64_t)lm->img - lm->pref_base;
    unsigned nfix = 0, nfn = 0;
    for (uint32_t off = 0; off < reloc_size;) {
        uint32_t page = L32((uint64_t)lm->img + reloc_rva + off), blk = L32((uint64_t)lm->img + reloc_rva + off + 4);
        if (!blk) break;
        for (uint32_t j = 0; j < (blk - 8) / 2; j++) {
            uint16_t e = *(uint16_t *)(lm->img + reloc_rva + off + 8 + 2 * j);
            if (e >> 12 != 10) continue;
            uint64_t site = (uint64_t)lm->img + page + (e & 0xfff);
            uint64_t v = L64(site);
            uint64_t rva = v - lm->pref_base;
            const XrFunc *f = rva < lm->size ? functab_find(lm->m, (uint32_t)rva) : 0;
            if (f) { S64(site, (uint64_t)f->fn); nfn++; }
            else S64(site, v + delta);
            nfix++;
        }
        off += blk;
    }
    xr_log("[xr] loaded %-6s %s at %p (%llu KiB, %u relocs, %u code pointers)\n", lm->m->id, lm->path, lm->img,
           (unsigned long long)(lm->size >> 10), nfix, nfn);
    return 1;
}

static const char *dll_to_module(const char *dll)
{
    char l[128];
    size_t i;
    for (i = 0; dll[i] && i < sizeof l - 1; i++) l[i] = (char)((dll[i] >= 'A' && dll[i] <= 'Z') ? dll[i] + 32 : dll[i]);
    l[i] = 0;
    if (!strcmp(l, "ucrtbase.dll") || !strncmp(l, "api-ms-win-crt-", 15)) return "ucrt";
    if (!strcmp(l, "vcruntime140.dll")) return "vcrt";
    if (!strcmp(l, "vcruntime140_1.dll")) return "vcrt1";
    if (!strcmp(l, "msvcp140.dll")) return "msvcp";
    if (!strcmp(l, "concrt140.dll")) return "concrt";
    if (!strcmp(l, "vccorlib140.dll")) return "corlib";
    if (!strcmp(l, "mssdurango.dll")) return "mss";
    if (!strcmp(l, "binkadurango.asi")) return "binka";
    return 0;
}

LoadedModule *xr_module_by_name(const char *name)
{
    const char *id = dll_to_module(name);
    for (int i = 0; i < xr_nmods; i++) {
        if (id && !strcmp(xr_mods[i].m->id, id)) return &xr_mods[i];
        if (!id && !strcmp(xr_mods[i].m->id, name)) return &xr_mods[i];
    }
    return 0;
}

xr_fn hle_missing_stub(int index);
void hle_register_missing(int index, const char *dll, const char *name);

uint64_t xr_export_lookup(LoadedModule *lm, const char *name, int ordinal)
{
    if (!lm->export_rva) return 0;
    uint8_t *ed = lm->img + lm->export_rva;
    uint32_t base = L32((uint64_t)ed + 16), nfunc = L32((uint64_t)ed + 20), nnames = L32((uint64_t)ed + 24);
    uint32_t afuncs = L32((uint64_t)ed + 28), anames = L32((uint64_t)ed + 32), aords = L32((uint64_t)ed + 36);
    int idx = -1;
    if (name) {
        int lo = 0, hi = (int)nnames - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            int r = strcmp((char *)lm->img + L32((uint64_t)lm->img + anames + 4 * mid), name);
            if (!r) { idx = *(uint16_t *)(lm->img + aords + 2 * mid); break; }
            if (r < 0) lo = mid + 1; else hi = mid - 1;
        }
    } else {
        idx = ordinal - (int)base;
    }
    if (idx < 0 || (uint32_t)idx >= nfunc) return 0;
    uint32_t rva = L32((uint64_t)lm->img + afuncs + 4 * idx);
    if (!rva) return 0;
    if (rva >= lm->export_rva && rva < lm->export_rva + lm->export_size) {
        /* forwarder "DLL.Func" */
        char fwd[256];
        snprintf(fwd, sizeof fwd, "%s", (char *)lm->img + rva);
        char *dot = strchr(fwd, '.');
        if (!dot) return 0;
        *dot = 0;
        char dll[300];
        snprintf(dll, sizeof dll, "%s.dll", fwd);
        LoadedModule *t = xr_module_by_name(dll);
        if (t) return xr_export_lookup(t, dot + 1, 0);
        return (uint64_t)hle_lookup(dll, dot + 1);
    }
    const XrFunc *f = functab_find(lm->m, rva);
    if (f) return (uint64_t)f->fn;
    return (uint64_t)lm->img + rva;
}

static int is_code_ptr(uint64_t v)
{
    if (!v) return 0;
    return xr_module_by_addr(v) == 0;
}

static int link_imports(void)
{
    int missing = 0, gidx = 0;
    for (int i = 0; i < xr_nmods; i++) {
        LoadedModule *lm = &xr_mods[i];
        const XrModule *m = lm->m;
        for (unsigned k = 0; k < m->nimport; k++, gidx++) {
            const XrImport *im = &m->imports[k];
            int ord = im->name[0] == '#' ? atoi(im->name + 1) : 0;
            LoadedModule *t = xr_module_by_name(im->dll);
            uint64_t v = 0;
            hle_register_missing(gidx, im->dll, im->name);
            extern const HleEntry hle_override_table[];
            for (const HleEntry *o = hle_override_table; o->name; o++)
                if (!strcmp(o->name, im->name)) v = (uint64_t)o->fn;
            if (v) {}
            else if (t) v = xr_export_lookup(t, ord ? 0 : im->name, ord);
            else if (!_strnicmp(im->dll, "msvcr1", 6)) {
                /* VS2012 CRT (Miles): same-named ucrt / vcruntime exports, HLE for its private helpers */
                v = xr_export_lookup(xr_module_by_name("ucrt"), im->name, 0);
                if (!v) v = xr_export_lookup(xr_module_by_name("vcrt"), im->name, 0);
                if (!v) v = (uint64_t)hle_lookup("msvcr110.dll", im->name);
            }
            else v = (uint64_t)hle_lookup(im->dll, im->name);
            if (!v) {
                v = (uint64_t)hle_missing_stub(gidx);
                missing++;
            }
            S64((uint64_t)lm->img + im->slot, v);
            m->imp[k] = is_code_ptr(v) ? (xr_fn)(uintptr_t)v : hle_missing_stub(gidx);
        }
    }
    return missing;
}

/* ------------------------------------------------------------------ startup */
extern const XrModule xr_module_mc, xr_module_ucrt, xr_module_vcrt, xr_module_vcrt1, xr_module_msvcp,
    xr_module_concrt, xr_module_corlib, xr_module_mss, xr_module_binka;

static void add_module(const XrModule *m, const char *dir, const char *file)
{
    LoadedModule *lm = &xr_mods[xr_nmods++];
    char *p = malloc(strlen(dir) + strlen(file) + 2);
    sprintf(p, "%s/%s", dir, file);
    lm->m = m;
    lm->path = p;
    lm->tls_index = -1;
}

static void run_tls_callbacks(Ctx *c, LoadedModule *lm, int reason)
{
    if (!lm->tls_rva) return;
    uint64_t cbs = L64((uint64_t)lm->img + lm->tls_rva + 24);
    for (; cbs && L64(cbs); cbs += 8)
        GCALL(c, L64(cbs), (uint64_t)lm->img, (uint64_t)reason, 0);
}

void xr_run_thread_attach(Ctx *c)
{
    for (int i = 0; i < xr_nmods; i++) run_tls_callbacks(c, &xr_mods[i], 2);
}

static void on_crash(const char *what, uint64_t addr, uint64_t pc)
{
    XrThread *t = xr_thread_current();
    xr_log("\n*** HOST %s at pc %p (address %llx)\n", what, (void *)pc, (unsigned long long)addr);
    {
        extern uint64_t os_host_image_base(void);
        xr_log("    host image offset 0x%llx (llvm-symbolizer --obj=mcxr.exe 0x%llx)\n", (unsigned long long)(pc - os_host_image_base()),
               (unsigned long long)(0x140000000ull + pc - os_host_image_base()));
    }
    /* nearest recompiled function at or below the host pc */
    uint64_t best = 0;
    const char *bm = "?";
    uint32_t brva = 0;
    for (int i = 0; i < xr_nmods; i++)
        for (unsigned k = 0; k < xr_mods[i].m->nfunc; k++) {
            uint64_t f = (uint64_t)xr_mods[i].m->functab[k].fn;
            if (f <= pc && f > best) { best = f; bm = xr_mods[i].m->id; brva = xr_mods[i].m->functab[k].rva; }
        }
    if (best && pc - best < 0x100000)
        xr_log("    in recompiled function %s!%x (+0x%llx host bytes)\n", bm, brva, (unsigned long long)(pc - best));
    xr_log("    (register values below are from the last spill and may be stale)\n");
    if (t) xr_backtrace(&t->ctx);
}

int xr_main(int argc, char **argv)
{
    os_set_crash_handler(on_crash);
    os_mutex_init(&threads_lock);
    if (getenv("XR_WATCHDOG")) os_thread_start(watchdog, (void *)(uintptr_t)atoi(getenv("XR_WATCHDOG")), 1 << 20);
    (void)argc; (void)argv;
    os_mutex_init(&log_lock);
    const char *e;
    if ((e = getenv("XR_GAME_DIR"))) xr_game_dir = e;
    if ((e = getenv("XR_SYS_DIR"))) xr_sys_dir = e;
    if ((e = getenv("XR_DATA_DIR"))) xr_data_dir = e;
    if ((e = getenv("XR_TRACE"))) xr_trace = atoi(e);

    /* load order = initialisation order */
    add_module(&xr_module_ucrt, xr_sys_dir, "ucrtbase.dll");
    add_module(&xr_module_vcrt, xr_sys_dir, "vcruntime140.dll");
    add_module(&xr_module_vcrt1, xr_sys_dir, "vcruntime140_1.dll");
    add_module(&xr_module_msvcp, xr_sys_dir, "msvcp140.dll");
    add_module(&xr_module_concrt, xr_sys_dir, "concrt140.dll");
    add_module(&xr_module_corlib, xr_sys_dir, "vccorlib140.dll");
    add_module(&xr_module_mss, xr_game_dir, "mssdurango.dll");           /* Miles Sound System (recompiled) */
    add_module(&xr_module_binka, xr_game_dir, "Miles/binkadurango.asi"); /* Bink Audio decoder plugin */
    add_module(&xr_module_mc, xr_game_dir, "Minecraft.Client.exe");
    for (int i = 0; i < xr_nmods; i++)
        if (!load_image(&xr_mods[i])) return 2;
    int tlsn = 0;
    for (int i = 0; i < xr_nmods; i++)
        if (xr_mods[i].tls_rva) {
            xr_mods[i].tls_index = tlsn;
            S32(L64((uint64_t)xr_mods[i].img + xr_mods[i].tls_rva + 16), (uint32_t)tlsn);
            tlsn++;
        }
    LoadedModule *exe = &xr_mods[xr_nmods - 1];
    xr_peb = calloc(1, 0x1000);
    S64((uint64_t)xr_peb + 0x10, (uint64_t)exe->img);
    hle_init();
    int missing = link_imports();
    xr_log("[xr] linked imports, %d not implemented (they fault when called)\n", missing);

    XrThread *t = xr_thread_create_ctx(16u << 20);
    Ctx *c = &t->ctx;
    for (int i = 0; i < xr_nmods; i++) {
        LoadedModule *lm = &xr_mods[i];
        run_tls_callbacks(c, lm, 1);
        if (lm->is_dll && lm->entry_rva) {
            if (xr_trace) xr_log("[xr] DllMain %s\n", lm->m->id);
            uint64_t ok = GCALL(c, (uint64_t)lm->img + lm->entry_rva, (uint64_t)lm->img, 1, 0);
            if (!(uint32_t)ok) xr_fatal(c, "DllMain of %s failed", lm->m->id);
        }
    }
    xr_log("[xr] runtime DLLs initialised; entering %s entry point\n", exe->m->file);
    uint64_t r = GCALL0(c, (uint64_t)exe->img + exe->entry_rva);
    xr_log("[xr] entry point returned %llu\n", (unsigned long long)r);
    return (int)r;
}

/* SSE4.2 PCMPxSTRx core: returns IntRes2 (bit j = result for element j of b),
 * element count in *n_out, and the flags (bit0 CF, bit1 ZF, bit2 SF, bit3 OF).
 * la / lb < 0 = implicit length (first zero element). */
uint32_t xr_pcmpstr(const XMM *a, const XMM *b, int64_t la, int64_t lb, uint32_t imm, int *n_out, uint32_t *flags)
{
    int words = imm & 1, sgn = (imm >> 1) & 1, agg = (imm >> 2) & 3, pol = (imm >> 4) & 3;
    int n = words ? 8 : 16;
    int64_t va[16], vb[16];
    for (int i = 0; i < n; i++) {
        va[i] = words ? (sgn ? (int64_t)a->sw[i] : (int64_t)a->w[i]) : (sgn ? (int64_t)a->sb[i] : (int64_t)a->b[i]);
        vb[i] = words ? (sgn ? (int64_t)b->sw[i] : (int64_t)b->w[i]) : (sgn ? (int64_t)b->sb[i] : (int64_t)b->b[i]);
    }
    if (la < 0) { la = n; for (int i = 0; i < n; i++) if (!va[i]) { la = i; break; } }
    else { if (la > n) la = n; }
    if (lb < 0) { lb = n; for (int i = 0; i < n; i++) if (!vb[i]) { lb = i; break; } }
    else { if (lb > n) lb = n; }
    uint32_t r1 = 0;
    for (int j = 0; j < n; j++) {
        int res = 0;
        switch (agg) {
        case 0:   /* equal any */
            if (j < lb) for (int i = 0; i < la; i++) if (va[i] == vb[j]) { res = 1; break; }
            break;
        case 1:   /* ranges */
            if (j < lb) for (int i = 0; i + 1 < la; i += 2)
                if (vb[j] >= va[i] && vb[j] <= va[i + 1]) { res = 1; break; }
            break;
        case 2:   /* equal each */
            res = (j >= la && j >= lb) ? 1 : (j < la && j < lb) ? va[j] == vb[j] : 0;
            break;
        default:  /* equal ordered */
            res = 1;
            for (int k = 0; k < n - j; k++) {
                int ai = k < la, bi = j + k < lb;
                if (!ai) break;                 /* needle exhausted: match */
                if (!bi || va[k] != vb[j + k]) { res = 0; break; }
            }
            break;
        }
        if (res) r1 |= 1u << j;
    }
    uint32_t all = n == 16 ? 0xffffu : 0xffu, r2 = r1;
    if (pol == 1) r2 = ~r1 & all;
    else if (pol == 3) r2 = (r1 ^ ((1u << lb) - 1)) & all;
    *n_out = n;
    *flags = (r2 != 0) | (lb < n) << 1 | (la < n) << 2 | (r2 & 1) << 3;
    return r2;
}
