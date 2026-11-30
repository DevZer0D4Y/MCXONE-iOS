/* Replacement for the Windows/Xbox kernel API surface (kernel32 / kernelx /
 * api-ms-win-core-* / ntdll) used by the game and the recompiled MSVC
 * runtime.  Portable C on top of os.h. */
#include "hle.h"
#include <stdarg.h>

/* ------------------------------------------------------------------ errors */
void hle_set_last_error(uint32_t e) { XrThread *t = xr_thread_current(); if (t) S32((uint64_t)t->teb + TEB_LAST_ERROR, e); }
uint32_t hle_get_last_error(void) { XrThread *t = xr_thread_current(); return t ? L32((uint64_t)t->teb + TEB_LAST_ERROR) : 0; }
HLE(GetLastError) { RET(hle_get_last_error()); }
HLE(SetLastError) { hle_set_last_error((uint32_t)A1); RET(0); }
HLE(RtlGetLastWin32Error) { RET(hle_get_last_error()); }
HLE(SetErrorMode) { RET(0); }

/* ------------------------------------------------------------------ strings */
size_t w16len(const wchar16 *s) { size_t n = 0; while (s[n]) n++; return n; }
char *w16_to_utf8(const wchar16 *s, int64_t len)
{
    if (len < 0) len = (int64_t)w16len(s);
    char *o = malloc((size_t)len * 3 + 1), *p = o;
    for (int64_t i = 0; i < len; i++) {
        uint32_t ch = s[i];
        if (ch >= 0xd800 && ch < 0xdc00 && i + 1 < len && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
            ch = 0x10000 + ((ch - 0xd800) << 10) + (s[i + 1] - 0xdc00);
            i++;
            o = realloc(o, (size_t)len * 3 + 8); /* conservative */
        }
        if (ch < 0x80) *p++ = (char)ch;
        else if (ch < 0x800) { *p++ = (char)(0xc0 | ch >> 6); *p++ = (char)(0x80 | (ch & 63)); }
        else if (ch < 0x10000) { *p++ = (char)(0xe0 | ch >> 12); *p++ = (char)(0x80 | ((ch >> 6) & 63)); *p++ = (char)(0x80 | (ch & 63)); }
        else { *p++ = (char)(0xf0 | ch >> 18); *p++ = (char)(0x80 | ((ch >> 12) & 63)); *p++ = (char)(0x80 | ((ch >> 6) & 63)); *p++ = (char)(0x80 | (ch & 63)); }
    }
    *p = 0;
    return o;
}
static int utf8_decode(const unsigned char **ps, const unsigned char *end, uint32_t *out)
{
    const unsigned char *s = *ps;
    uint32_t c = *s++;
    int n = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    if (c >= 0x80) c &= (0x3f >> n);
    for (int i = 0; i < n; i++) {
        if (s >= end || (*s & 0xc0) != 0x80) { *ps = s; *out = 0xfffd; return 0; }
        c = (c << 6) | (*s++ & 63);
    }
    *ps = s;
    *out = c;
    return 1;
}
wchar16 *utf8_to_w16(const char *s)
{
    size_t n = strlen(s);
    wchar16 *o = malloc((n + 1) * 4), *p = o;
    const unsigned char *u = (const unsigned char *)s, *end = u + n;
    while (u < end) {
        uint32_t ch;
        utf8_decode(&u, end, &ch);
        if (ch >= 0x10000) { ch -= 0x10000; *p++ = (wchar16)(0xd800 + (ch >> 10)); *p++ = (wchar16)(0xdc00 + (ch & 0x3ff)); }
        else *p++ = (wchar16)ch;
    }
    *p = 0;
    return o;
}
int w16icmp_ascii(const wchar16 *a, const char *b)
{
    for (;; a++, b++) {
        int x = *a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return x - y;
        if (!x) return 0;
    }
}

/* Path mapping.  The title sees its package at G:\ (and relative paths are
 * relative to the package); writable locations map to the data dir. */
char *hle_map_path8(const char *p)
{
    char buf[4096];
    const char *rest = p;
    const char *base = xr_game_dir;
    if (!strncmp(rest, "\\\\?\\", 4)) rest += 4;
    if (rest[0] && rest[1] == ':') {
        char d = rest[0] | 32;
        rest += 2;
        if (d == 't' || d == 'd' || d == 's') base = xr_data_dir;
    }
    while (*rest == '\\' || *rest == '/') rest++;
    snprintf(buf, sizeof buf, "%s/%s", base, rest);
    for (char *q = buf; *q; q++) if (*q == '\\') *q = '/';
    return strdup(buf);
}
char *hle_map_path(const wchar16 *p)
{
    char *u = w16_to_utf8(p, -1);
    char *r = hle_map_path8(u);
    free(u);
    return r;
}

/* ------------------------------------------------------------------ objects & waiting */
static OsMutex wait_lock;
static OsCond wait_cv;
void hle_wait_lock(void) { os_mutex_lock(&wait_lock); }
void hle_wait_unlock(void) { os_mutex_unlock(&wait_lock); }
void hle_wait_broadcast(void) { os_cond_broadcast(&wait_cv); }
int hle_wait_cond(int64_t ms) { return os_cond_wait(&wait_cv, &wait_lock, ms); }

HleObj *hle_obj_new(uint32_t type, size_t extra)
{
    HleObj *o = calloc(1, sizeof *o + extra);
    o->magic = HLE_OBJ_MAGIC;
    o->type = type;
    o->refs = 1;
    if (extra) o->data = o + 1;
    return o;
}
HleObj *hle_obj_get(uint64_t h, uint32_t type)
{
    if (h < 0x10000 || h >= 0xffffffffffff0000ull) return 0;   /* null / pseudo handles */
    HleObj *o = (HleObj *)(uintptr_t)h;
    if (o->magic != HLE_OBJ_MAGIC) return 0;
    if (type && o->type != type) return 0;
    return o;
}
void hle_obj_release(HleObj *o)
{
    if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) == 0) {
        if (o->destroy) o->destroy(o);
        o->magic = 0;
        free(o);
    }
}

static uint64_t cur_thread_handle(void);
HLE(CloseHandle)
{
    HleObj *o = hle_obj_get(A1, 0);
    if (!o) { if (A1 == (uint64_t)-2 || A1 == (uint64_t)-1) RET(1); hle_set_last_error(ERROR_INVALID_HANDLE_); RET(0); }
    hle_obj_release(o);
    RET(1);
}
HLE(DuplicateHandle)
{
    uint64_t src = A2;
    uint64_t out = A4;
    HleObj *o = src == (uint64_t)-2 ? hle_obj_get(cur_thread_handle(), 0) : hle_obj_get(src, 0);
    if (!o) RET(0);
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (out) S64(out, (uint64_t)o);
    RET(1);
}

/* is the object signaled?  (wait lock held) */
static int obj_ready(HleObj *o, int consume)
{
    switch (o->type) {
    case OBJ_EVENT:
        if (!o->signaled) return 0;
        if (consume && !o->manual) o->signaled = 0;
        return 1;
    case OBJ_SEMAPHORE:
        if (o->signaled <= 0) return 0;
        if (consume) o->signaled--;
        return 1;
    case OBJ_THREAD: return o->signaled;
    case OBJ_MUTEX:
        if (o->signaled && (uint32_t)o->max != os_thread_id()) return 0;
        if (consume) { o->signaled++; o->max = (int32_t)os_thread_id(); }
        return 1;
    default: return 1;
    }
}

static uint32_t wait_multiple(uint32_t n, const uint64_t *hs, int all, uint32_t ms)
{
    uint64_t deadline = ms == INFINITE_ ? 0 : os_ticks_ns() + (uint64_t)ms * 1000000ull;
    HleObj *objs[64];
    if (n > 64) return WAIT_FAILED_;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t h = hs[i];
        if (h == (uint64_t)-2) h = cur_thread_handle();
        objs[i] = hle_obj_get(h, 0);
        if (!objs[i]) { hle_set_last_error(ERROR_INVALID_HANDLE_); return WAIT_FAILED_; }
    }
    hle_wait_lock();
    for (;;) {
        if (all) {
            uint32_t k;
            for (k = 0; k < n && obj_ready(objs[k], 0); k++) {}
            if (k == n) { for (k = 0; k < n; k++) obj_ready(objs[k], 1); hle_wait_unlock(); return WAIT_OBJECT_0_; }
        } else {
            for (uint32_t k = 0; k < n; k++)
                if (obj_ready(objs[k], 1)) { hle_wait_unlock(); return WAIT_OBJECT_0_ + k; }
        }
        int64_t left = -1;
        if (deadline) {
            uint64_t now = os_ticks_ns();
            if (now >= deadline) { hle_wait_unlock(); return WAIT_TIMEOUT_; }
            left = (int64_t)((deadline - now) / 1000000ull) + 1;
        }
        hle_wait_cond(left);
    }
}
HLE(WaitForSingleObject) { uint64_t h = A1; RET(wait_multiple(1, &h, 0, (uint32_t)A2)); }
HLE(WaitForSingleObjectEx) { uint64_t h = A1; RET(wait_multiple(1, &h, 0, (uint32_t)A2)); }
HLE(WaitForMultipleObjects)
{
    uint64_t hs[64];
    uint32_t n = (uint32_t)A1;
    for (uint32_t i = 0; i < n && i < 64; i++) hs[i] = L64(A2 + 8 * i);
    RET(wait_multiple(n, hs, (int)(uint32_t)A3, (uint32_t)A4));
}
HLE(WaitForMultipleObjectsEx)
{
    uint64_t hs[64];
    uint32_t n = (uint32_t)A1;
    for (uint32_t i = 0; i < n && i < 64; i++) hs[i] = L64(A2 + 8 * i);
    RET(wait_multiple(n, hs, (int)(uint32_t)A3, (uint32_t)A4));
}
HLE(SignalObjectAndWait)
{
    HleObj *o = hle_obj_get(A1, 0);
    if (o) { hle_wait_lock(); if (o->type == OBJ_EVENT) o->signaled = 1; else if (o->type == OBJ_SEMAPHORE) o->signaled++; hle_wait_broadcast(); hle_wait_unlock(); }
    uint64_t h = A2;
    RET(wait_multiple(1, &h, 0, (uint32_t)A3));
}

static uint64_t make_event(int manual, int initial)
{
    HleObj *o = hle_obj_new(OBJ_EVENT, 0);
    o->manual = manual;
    o->signaled = initial;
    return (uint64_t)o;
}
HLE(CreateEventW) { RET(make_event((int)(uint32_t)A2, (int)(uint32_t)A3)); }
HLE(CreateEventExW) { uint32_t fl = (uint32_t)A3; RET(make_event((fl & 1) != 0, (fl & 2) != 0)); }
static int set_event(uint64_t h, int v)
{
    HleObj *o = hle_obj_get(h, OBJ_EVENT);
    if (!o) return 0;
    hle_wait_lock();
    o->signaled = v;
    if (v) hle_wait_broadcast();
    hle_wait_unlock();
    return 1;
}
HLE(SetEvent) { RET(set_event(A1, 1)); }
HLE(ResetEvent) { RET(set_event(A1, 0)); }
HLE(CreateSemaphoreExW)
{
    HleObj *o = hle_obj_new(OBJ_SEMAPHORE, 0);
    o->signaled = (int32_t)A2;
    o->max = (int32_t)A3;
    RET(o);
}
HLE(CreateSemaphoreW) { HleObj *o = hle_obj_new(OBJ_SEMAPHORE, 0); o->signaled = (int32_t)A2; o->max = (int32_t)A3; RET(o); }
HLE(ReleaseSemaphore)
{
    HleObj *o = hle_obj_get(A1, OBJ_SEMAPHORE);
    if (!o) RET(0);
    hle_wait_lock();
    if (A3) S32(A3, (uint32_t)o->signaled);
    o->signaled += (int32_t)A2;
    hle_wait_broadcast();
    hle_wait_unlock();
    RET(1);
}

/* ------------------------------------------------------------------ critical sections, SRW locks, condition variables */
/* CRITICAL_SECTION (40 bytes): field 0 (DebugInfo) holds our host mutex. */
static OsMutex cs_init_lock;
static OsMutex *cs_mutex(uint64_t cs)
{
    OsMutex *m = (OsMutex *)(uintptr_t)L64(cs);
    if (m && m != (OsMutex *)(uintptr_t)-1) return m;
    os_mutex_lock(&cs_init_lock);
    m = (OsMutex *)(uintptr_t)L64(cs);
    if (!m || m == (OsMutex *)(uintptr_t)-1) {
        m = malloc(sizeof *m);
        os_mutex_init(m);
        S64(cs, (uint64_t)m);
    }
    os_mutex_unlock(&cs_init_lock);
    return m;
}
static void cs_init(uint64_t cs)
{
    memset(PTR(cs), 0, 40);
    S32(cs + 8, (uint32_t)-1); /* LockCount */
    OsMutex *m = malloc(sizeof *m);
    os_mutex_init(m);
    S64(cs, (uint64_t)m);
}
HLE(InitializeCriticalSection) { cs_init(A1); RET(0); }
HLE(InitializeCriticalSectionEx) { cs_init(A1); RET(1); }
HLE(InitializeCriticalSectionAndSpinCount) { cs_init(A1); RET(1); }
HLE(EnterCriticalSection)
{
    uint64_t cs = A1;
    os_mutex_lock(cs_mutex(cs));
    S32(cs + 12, L32(cs + 12) + 1);                       /* RecursionCount */
    S64(cs + 16, xr_thread_current() ? xr_thread_current()->tid : 1); /* OwningThread */
    RET(0);
}
HLE(TryEnterCriticalSection)
{
    uint64_t cs = A1;
    if (!os_mutex_trylock(cs_mutex(cs))) RET(0);
    S32(cs + 12, L32(cs + 12) + 1);
    S64(cs + 16, xr_thread_current() ? xr_thread_current()->tid : 1);
    RET(1);
}
HLE(LeaveCriticalSection)
{
    uint64_t cs = A1;
    uint32_t rc = L32(cs + 12) - 1;
    S32(cs + 12, rc);
    if (!rc) S64(cs + 16, 0);
    os_mutex_unlock(cs_mutex(cs));
    RET(0);
}
HLE(DeleteCriticalSection)
{
    OsMutex *m = (OsMutex *)(uintptr_t)L64(A1);
    if (m && m != (OsMutex *)(uintptr_t)-1) { os_mutex_destroy(m); free(m); }
    S64(A1, 0);
    RET(0);
}

/* SRW locks live in the guest's pointer-sized word: bit0 = writer, rest = readers*2 */
static void srw_acquire_excl(uint64_t p)
{
    for (int spin = 0;; spin++) {
        uint64_t z = 0;
        if (__atomic_compare_exchange_n((uint64_t *)PTR(p), &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if (spin > 64) os_yield();
        if (spin > 2000) os_sleep_ms(1);
    }
}
static int srw_try_excl(uint64_t p) { uint64_t z = 0; return __atomic_compare_exchange_n((uint64_t *)PTR(p), &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
static void srw_acquire_shared(uint64_t p)
{
    for (int spin = 0;; spin++) {
        uint64_t v = __atomic_load_n((uint64_t *)PTR(p), __ATOMIC_RELAXED);
        if (!(v & 1) && __atomic_compare_exchange_n((uint64_t *)PTR(p), &v, v + 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if (spin > 64) os_yield();
        if (spin > 2000) os_sleep_ms(1);
    }
}
static int srw_try_shared(uint64_t p)
{
    uint64_t v = __atomic_load_n((uint64_t *)PTR(p), __ATOMIC_RELAXED);
    return !(v & 1) && __atomic_compare_exchange_n((uint64_t *)PTR(p), &v, v + 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
HLE(InitializeSRWLock) { S64(A1, 0); RET(0); }
HLE(AcquireSRWLockExclusive) { srw_acquire_excl(A1); RET(0); }
HLE(ReleaseSRWLockExclusive) { __atomic_store_n((uint64_t *)PTR(A1), 0, __ATOMIC_RELEASE); RET(0); }
HLE(TryAcquireSRWLockExclusive) { RET(srw_try_excl(A1)); }
HLE(AcquireSRWLockShared) { srw_acquire_shared(A1); RET(0); }
HLE(ReleaseSRWLockShared) { __atomic_sub_fetch((uint64_t *)PTR(A1), 2, __ATOMIC_RELEASE); RET(0); }
HLE(TryAcquireSRWLockShared) { RET(srw_try_shared(A1)); }

/* condition variables: the word holds a generation counter */
HLE(InitializeConditionVariable) { S64(A1, 0); RET(0); }
static int cv_sleep(uint64_t cv, uint32_t ms, void (*rel)(uint64_t), void (*acq)(uint64_t), uint64_t lk)
{
    hle_wait_lock();
    uint64_t gen = L64(cv);
    rel(lk);
    uint64_t deadline = ms == INFINITE_ ? 0 : os_ticks_ns() + (uint64_t)ms * 1000000ull;
    int ok = 1;
    while (L64(cv) == gen) {
        int64_t left = -1;
        if (deadline) {
            uint64_t now = os_ticks_ns();
            if (now >= deadline) { ok = 0; break; }
            left = (int64_t)((deadline - now) / 1000000ull) + 1;
        }
        hle_wait_cond(left);
    }
    hle_wait_unlock();
    acq(lk);
    return ok;
}
static void cs_rel(uint64_t cs) { uint32_t rc = L32(cs + 12) - 1; S32(cs + 12, rc); if (!rc) S64(cs + 16, 0); os_mutex_unlock(cs_mutex(cs)); }
static void cs_acq(uint64_t cs) { os_mutex_lock(cs_mutex(cs)); S32(cs + 12, L32(cs + 12) + 1); }
static void srw_rel_x(uint64_t p) { __atomic_store_n((uint64_t *)PTR(p), 0, __ATOMIC_RELEASE); }
static void srw_rel_s(uint64_t p) { __atomic_sub_fetch((uint64_t *)PTR(p), 2, __ATOMIC_RELEASE); }
HLE(SleepConditionVariableCS)
{
    if (!cv_sleep(A1, (uint32_t)A3, cs_rel, cs_acq, A2)) { hle_set_last_error(1460); RET(0); }
    RET(1);
}
HLE(SleepConditionVariableSRW)
{
    int shared = (uint32_t)A4 & 1;
    if (!cv_sleep(A1, (uint32_t)A3, shared ? srw_rel_s : srw_rel_x, shared ? srw_acquire_shared : srw_acquire_excl, A2)) {
        hle_set_last_error(1460);
        RET(0);
    }
    RET(1);
}
static void cv_wake(uint64_t cv)
{
    hle_wait_lock();
    S64(cv, L64(cv) + 1);
    hle_wait_broadcast();
    hle_wait_unlock();
}
HLE(WakeConditionVariable) { cv_wake(A1); RET(0); }
HLE(WakeAllConditionVariable) { cv_wake(A1); RET(0); }

/* InitOnce: 0 = not started, 1 = in progress, 2 = done */
HLE(InitOnceExecuteOnce)
{
    uint64_t once = A1, fn = A2, param = A3, ctxp = A4;
    for (;;) {
        uint64_t v = 0;
        if (__atomic_compare_exchange_n((uint64_t *)PTR(once), &v, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            uint64_t ok = GCALL(c, fn, once, param, ctxp);
            __atomic_store_n((uint64_t *)PTR(once), (uint32_t)ok ? 2 : 0, __ATOMIC_RELEASE);
            if (!(uint32_t)ok) RET(0);
            RET(1);
        }
        if (v == 2) RET(1);
        os_yield();
    }
}

/* Interlocked SLists (16-byte header: Next, Depth|Sequence) */
static OsMutex slist_lock;
HLE(InitializeSListHead) { memset(PTR(A1), 0, 16); RET(0); }
HLE(InterlockedPushEntrySList)
{
    os_mutex_lock(&slist_lock);
    uint64_t old = L64(A1);
    S64(A2, old);
    S64(A1, A2);
    S16(A1 + 8, (uint16_t)(L16(A1 + 8) + 1));
    os_mutex_unlock(&slist_lock);
    RET(old);
}
HLE(InterlockedPopEntrySList)
{
    os_mutex_lock(&slist_lock);
    uint64_t e = L64(A1);
    if (e) { S64(A1, L64(e)); S16(A1 + 8, (uint16_t)(L16(A1 + 8) - 1)); }
    os_mutex_unlock(&slist_lock);
    RET(e);
}
HLE(InterlockedFlushSList)
{
    os_mutex_lock(&slist_lock);
    uint64_t e = L64(A1);
    S64(A1, 0);
    S16(A1 + 8, 0);
    os_mutex_unlock(&slist_lock);
    RET(e);
}
HLE(QueryDepthSList) { RET(L16(A1 + 8)); }

/* ------------------------------------------------------------------ TLS / FLS */
static uint8_t tls_used[XR_TLS_SLOTS];
static uint8_t fls_used[XR_FLS_SLOTS];
static uint64_t fls_callbacks[XR_FLS_SLOTS];
static OsMutex slot_lock;
HLE(TlsAlloc)
{
    os_mutex_lock(&slot_lock);
    for (int i = 0; i < XR_TLS_SLOTS; i++)
        if (!tls_used[i]) { tls_used[i] = 1; os_mutex_unlock(&slot_lock); RET(i); }
    os_mutex_unlock(&slot_lock);
    RET(0xffffffffu);
}
HLE(TlsFree) { if ((uint32_t)A1 < XR_TLS_SLOTS) tls_used[(uint32_t)A1] = 0; RET(1); }
HLE(TlsGetValue) { hle_set_last_error(0); RET((uint32_t)A1 < XR_TLS_SLOTS ? xr_thread_current()->tls[(uint32_t)A1] : 0); }
HLE(TlsSetValue) { if ((uint32_t)A1 >= XR_TLS_SLOTS) RET(0); xr_thread_current()->tls[(uint32_t)A1] = A2; RET(1); }
HLE(FlsAlloc)
{
    os_mutex_lock(&slot_lock);
    for (int i = 1; i < XR_FLS_SLOTS; i++)
        if (!fls_used[i]) { fls_used[i] = 1; fls_callbacks[i] = A1; os_mutex_unlock(&slot_lock); RET(i); }
    os_mutex_unlock(&slot_lock);
    RET(0xffffffffu);
}
HLE(FlsFree) { if ((uint32_t)A1 < XR_FLS_SLOTS) fls_used[(uint32_t)A1] = 0; RET(1); }
HLE(FlsGetValue) { RET((uint32_t)A1 < XR_FLS_SLOTS ? xr_thread_current()->fls[(uint32_t)A1] : 0); }
HLE(FlsSetValue) { if ((uint32_t)A1 >= XR_FLS_SLOTS) RET(0); xr_thread_current()->fls[(uint32_t)A1] = A2; RET(1); }
HLE(IsThreadAFiber) { RET(0); }
static void run_fls_callbacks(Ctx *c, XrThread *t)
{
    for (int i = 1; i < XR_FLS_SLOTS; i++)
        if (fls_used[i] && fls_callbacks[i] && t->fls[i]) {
            uint64_t v = t->fls[i];
            t->fls[i] = 0;
            GCALL(c, fls_callbacks[i], v);
        }
}

/* ------------------------------------------------------------------ threads */
typedef struct ThreadStart { uint64_t fn, param, stack; HleObj *obj; uint32_t tid; int suspended; } ThreadStart;
void xr_run_thread_attach(Ctx *c);
static void thread_entry(void *p)
{
    ThreadStart *s = p;
    if (s->suspended) {
        hle_wait_lock();
        while (s->suspended) hle_wait_cond(-1);
        hle_wait_unlock();
    }
    XrThread *t = xr_thread_create_ctx(s->stack);
    t->tid = s->tid;
    S64((uint64_t)t->teb + TEB_TID, s->tid);
    t->self_obj = s->obj;
    Ctx *c = &t->ctx;
    xr_run_thread_attach(c);
    uint64_t r = GCALL(c, s->fn, s->param);
    run_fls_callbacks(c, t);
    hle_wait_lock();
    s->obj->exit_code = (uint32_t)r;
    s->obj->signaled = 1;
    hle_wait_broadcast();
    hle_wait_unlock();
    hle_obj_release(s->obj);
    xr_thread_destroy_ctx(t);
    free(s);
}
HLE(CreateThread)
{
    uint64_t stack = A2, fn = A3, param = A4, flags = ARG(5), tidp = ARG(6);
    HleObj *o = hle_obj_new(OBJ_THREAD, sizeof(ThreadStart *));
    o->refs = 2; /* caller handle + running thread */
    ThreadStart *s = calloc(1, sizeof *s);
    s->fn = fn; s->param = param; s->stack = stack; s->obj = o;
    s->tid = xr_next_tid();
    s->suspended = (flags & 4) != 0;
    *(ThreadStart **)o->data = s;
    o->exit_code = 259; /* STILL_ACTIVE */
    if (tidp) S32(tidp, s->tid);
    if (xr_trace) xr_log("[hle] CreateThread fn=%llx tid=%u\n", (unsigned long long)fn, s->tid);
    if (!os_thread_start(thread_entry, s, 64u << 20)) RET(0);
    RET(o);
}
HLE(ResumeThread)
{
    HleObj *o = hle_obj_get(A1, OBJ_THREAD);
    if (!o) RET(0xffffffffu);
    ThreadStart *s = *(ThreadStart **)o->data;
    hle_wait_lock();
    int was = s && s->suspended;
    if (s) s->suspended = 0;
    hle_wait_broadcast();
    hle_wait_unlock();
    RET(was);
}
static uint64_t cur_thread_handle(void)
{
    XrThread *t = xr_thread_current();
    if (!t->self_obj) {
        HleObj *o = hle_obj_new(OBJ_THREAD, sizeof(ThreadStart *));
        o->exit_code = 259;
        t->self_obj = o;
    }
    return (uint64_t)t->self_obj;
}
HLE(GetCurrentThread) { RET((uint64_t)-2); }
HLE(GetCurrentThreadId) { RET(xr_thread_current()->tid); }
HLE(GetCurrentProcess) { RET((uint64_t)-1); }
HLE(GetCurrentProcessId) { RET(0x1234); }
HLE(GetCurrentProcessorNumber) { RET(0); }
HLE(GetCurrentProcessorNumberEx) { if (A1) { S16(A1, 0); S8(A1 + 2, 0); } RET(0); }
HLE(GetExitCodeThread)
{
    HleObj *o = hle_obj_get(A1 == (uint64_t)-2 ? cur_thread_handle() : A1, OBJ_THREAD);
    if (!o) RET(0);
    S32(A2, o->exit_code);
    RET(1);
}
HLE(SetThreadPriority) { RET(1); }
HLE(GetThreadPriority) { RET(0); }
HLE(SetThreadAffinityMask) { RET(0xff); }
HLE(SetThreadGroupAffinity) { if (A3) memset(PTR(A3), 0, 16); RET(1); }
HLE(GetThreadGroupAffinity) { memset(PTR(A2), 0, 16); S64(A2, 0xff); RET(1); }
HLE(GetProcessAffinityMask) { S64(A2, 0xff); S64(A3, 0xff); RET(1); }
HLE(SetProcessAffinityMask) { RET(1); }
HLE(SetThreadIdealProcessor) { RET(0); }
HLE(SetThreadName) { RET(0); }
HLE(SetThreadDescription) { RET(0); }
HLE(GetThreadTimes) { for (int i = 0; i < 4; i++) { uint64_t p = i == 0 ? A2 : i == 1 ? A3 : i == 2 ? A4 : ARG(5); if (p) S64(p, 0); } RET(1); }
HLE(SwitchToThread) { os_yield(); RET(1); }
HLE(Sleep) { uint32_t ms = (uint32_t)A1; if (ms) os_sleep_ms(ms); else os_yield(); RET(0); }
HLE(SleepEx) { uint32_t ms = (uint32_t)A1; if (ms) os_sleep_ms(ms); else os_yield(); RET(0); }
HLE(ExitThread) { xr_fatal(c, "ExitThread(%llu) not supported yet", (unsigned long long)A1); }
HLE(FreeLibraryAndExitThread) { xr_fatal(c, "FreeLibraryAndExitThread not supported yet"); }

/* ------------------------------------------------------------------ memory */
#define HEAP_ZERO 8
static uint64_t process_heap = 0x7e570000;
HLE(GetProcessHeap) { RET(process_heap); }
HLE(HeapCreate) { RET(process_heap); }
HLE(HeapDestroy) { RET(1); }
HLE(HeapAlloc)
{
    uint64_t n = A3 ? A3 : 1;
    void *p = ((uint32_t)A2 & HEAP_ZERO) ? calloc(1, n) : malloc(n);
    RET(p);
}
HLE(HeapFree) { free(PTR(A3)); RET(1); }
HLE(HeapReAlloc)
{
    void *old = PTR(A3);
    uint64_t n = A4 ? A4 : 1;
    size_t os = old ? os_msize(old) : 0;
    void *p = realloc(old, n);
    if (p && ((uint32_t)A2 & HEAP_ZERO) && n > os) memset((char *)p + os, 0, n - os);
    RET(p);
}
HLE(HeapSize) { RET(A3 ? os_msize(PTR(A3)) : (uint64_t)-1); }
HLE(HeapValidate) { RET(1); }
HLE(HeapCompact) { RET(0); }
HLE(HeapQueryInformation) { RET(0); }
HLE(HeapSetInformation) { RET(1); }
HLE(HeapWalk) { hle_set_last_error(ERROR_NO_MORE_ITEMS_); RET(0); }
HLE(LocalAlloc) { void *p = ((uint32_t)A1 & 0x40) ? calloc(1, A2 ? A2 : 1) : malloc(A2 ? A2 : 1); RET(p); }
HLE(LocalFree) { free(PTR(A1)); RET(0); }

/* VirtualAlloc: track reservations so MEM_COMMIT inside a reservation works */
#define MEM_COMMIT_ 0x1000
#define MEM_RESERVE_ 0x2000
#define MEM_RELEASE_ 0x8000
HLE(VirtualAlloc)
{
    uint64_t addr = A1, size = A2;
    uint32_t type = (uint32_t)A3;
    size = (size + 0xffff) & ~0xffffull;
    if (!addr || (type & MEM_RESERVE_)) {
        void *p = os_vm_reserve(size, addr);
        if (!p) { hle_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); RET(0); }
        if (type & MEM_COMMIT_) os_vm_commit(p, size);
        RET(p);
    }
    if (type & MEM_COMMIT_) {
        uint64_t lo = addr & ~0xfffull, hi = (A1 + A2 + 0xfff) & ~0xfffull;
        if (!os_vm_commit(PTR(lo), hi - lo)) { hle_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); RET(0); }
        RET(addr);
    }
    RET(0);
}
HLE(VirtualFree) { if ((uint32_t)A3 & MEM_RELEASE_) os_vm_release(PTR(A1), 0); RET(1); }
HLE(VirtualProtect) { if (A4) S32(A4, 4); RET(1); }
HLE(VirtualQuery) { memset(PTR(A2), 0, A3); S64(A2, A1 & ~0xfffull); S64(A2 + 8, A1 & ~0xfffull); S32(A2 + 16, 4); S64(A2 + 24, 0x1000); S32(A2 + 32, MEM_COMMIT_); S32(A2 + 36, 4); S32(A2 + 40, 0x20000); RET(48); }
HLE(XMemAllocDefault) { uint64_t n = A1 ? A1 : 1; void *p = 0; uint32_t align = 1u << ((A2 >> 24) & 0x1f); if (align < 16) align = 16;
#ifdef _WIN32
    p = _aligned_malloc(n, align);
#else
    if (posix_memalign(&p, align, n)) p = 0;
#endif
    if (p) memset(p, 0, n);
    RET(p); }
HLE(XMemFreeDefault) {
#ifdef _WIN32
    _aligned_free(PTR(A1));
#else
    free(PTR(A1));
#endif
    RET(0); }

/* ------------------------------------------------------------------ time */
HLE(QueryPerformanceCounter) { S64(A1, os_ticks_ns() / 100); RET(1); }
HLE(QueryPerformanceFrequency) { S64(A1, 10000000); RET(1); }
HLE(GetTickCount) { RET((uint32_t)(os_ticks_ns() / 1000000)); }
HLE(GetTickCount64) { RET(os_ticks_ns() / 1000000); }
HLE(GetSystemTimeAsFileTime) { S64(A1, os_unix_time_100ns()); RET(0); }
HLE(GetSystemTimePreciseAsFileTime) { S64(A1, os_unix_time_100ns()); RET(0); }
static int is_leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static void ft_to_st(uint64_t ft, uint64_t st)
{
    uint64_t ms = ft / 10000;
    uint64_t days = ms / 86400000ull;
    uint32_t msday = (uint32_t)(ms % 86400000ull);
    int y = 1601;
    uint32_t dow = (uint32_t)((days + 1) % 7);
    for (;;) { int n = is_leap(y) ? 366 : 365; if (days < (uint64_t)n) break; days -= n; y++; }
    static const int md[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int m = 0;
    for (;; m++) { int n = md[m] + (m == 1 && is_leap(y)); if (days < (uint64_t)n) break; days -= n; }
    S16(st, (uint16_t)y); S16(st + 2, (uint16_t)(m + 1)); S16(st + 4, (uint16_t)dow); S16(st + 6, (uint16_t)(days + 1));
    S16(st + 8, (uint16_t)(msday / 3600000)); S16(st + 10, (uint16_t)(msday / 60000 % 60));
    S16(st + 12, (uint16_t)(msday / 1000 % 60)); S16(st + 14, (uint16_t)(msday % 1000));
}
static uint64_t st_to_ft(uint64_t st)
{
    int y = L16(st), m = L16(st + 2), d = L16(st + 6);
    static const int md[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint64_t days = 0;
    for (int k = 1601; k < y; k++) days += is_leap(k) ? 366 : 365;
    for (int k = 0; k < m - 1; k++) days += md[k] + (k == 1 && is_leap(y));
    days += (uint64_t)(d - 1);
    uint64_t ms = days * 86400000ull + L16(st + 8) * 3600000ull + L16(st + 10) * 60000ull + L16(st + 12) * 1000ull + L16(st + 14);
    return ms * 10000;
}
HLE(GetSystemTime) { ft_to_st(os_unix_time_100ns(), A1); RET(0); }
HLE(GetLocalTime) { ft_to_st(os_unix_time_100ns(), A1); RET(0); }
HLE(FileTimeToSystemTime) { ft_to_st(L64(A1), A2); RET(1); }
HLE(SystemTimeToFileTime) { S64(A2, st_to_ft(A1)); RET(1); }
HLE(FileTimeToLocalFileTime) { S64(A2, L64(A1)); RET(1); }
HLE(SystemTimeToTzSpecificLocalTime) { memcpy(PTR(A3), PTR(A2), 16); RET(1); }
HLE(TzSpecificLocalTimeToSystemTime) { memcpy(PTR(A3), PTR(A2), 16); RET(1); }
HLE(GetTimeZoneInformation) { memset(PTR(A1), 0, 172); RET(0); }
HLE(GetDynamicTimeZoneInformation) { memset(PTR(A1), 0, 432); RET(0); }

/* ------------------------------------------------------------------ files */
typedef struct FileObj { OsFile *f; char *path; int is_console; } FileObj;
static void file_destroy(HleObj *o) { FileObj *f = o->data; if (f->f) os_file_close(f->f); free(f->path); }
static uint64_t std_handles[3];
#define GENERIC_WRITE_ 0x40000000u
static uint64_t open_file(const wchar16 *name, uint32_t access, uint32_t disp)
{
    char *path = hle_map_path(name);
    int write = (access & (GENERIC_WRITE_ | 0x10000000u | 2u | 4u)) != 0;
    int st = os_stat(path, 0, 0);
    /* 1 CREATE_NEW 2 CREATE_ALWAYS 3 OPEN_EXISTING 4 OPEN_ALWAYS 5 TRUNCATE_EXISTING */
    if (st == 2) {
        /* directories can be opened for attribute queries */
        HleObj *o = hle_obj_new(OBJ_FILE, sizeof(FileObj));
        ((FileObj *)o->data)->path = path;
        o->destroy = file_destroy;
        return (uint64_t)o;
    }
    if (disp == 1 && st) { hle_set_last_error(ERROR_FILE_EXISTS_); free(path); return INVALID_HANDLE_; }
    if ((disp == 3 || disp == 5) && !st) { hle_set_last_error(ERROR_FILE_NOT_FOUND_); if (xr_trace) xr_log("[hle] open %s: not found\n", path); free(path); return INVALID_HANDLE_; }
    OsFile *f = os_file_open(path, write || disp == 1 || disp == 2 || disp == 4, disp == 1 || disp == 2 || disp == 4, disp == 2 || disp == 5);
    if (!f) { hle_set_last_error(ERROR_ACCESS_DENIED_); if (xr_trace) xr_log("[hle] open %s: failed\n", path); free(path); return INVALID_HANDLE_; }
    if (xr_trace) xr_log("[hle] open %s\n", path);
    {
        const char *bt = getenv("XR_OPEN_BT");
        XrThread *th = xr_thread_current();
        if (bt && strstr(path, bt) && th) { xr_log("[hle] backtrace for open %s\n", path); xr_backtrace(&th->ctx); }
    }
    HleObj *o = hle_obj_new(OBJ_FILE, sizeof(FileObj));
    FileObj *fo = o->data;
    fo->f = f;
    fo->path = path;
    o->destroy = file_destroy;
    hle_set_last_error((disp == 2 || disp == 4) && st ? ERROR_ALREADY_EXISTS_ : 0);
    return (uint64_t)o;
}
HLE(CreateFileW) { RET(open_file(PTR(A1), (uint32_t)A2, (uint32_t)ARG(5))); }
HLE(CreateFile2) { RET(open_file(PTR(A1), (uint32_t)A2, (uint32_t)A4)); }
HLE(CreateFileA) { wchar16 *w = utf8_to_w16(PTR(A1)); uint64_t r = open_file(w, (uint32_t)A2, (uint32_t)ARG(5)); free(w); RET(r); }
static FileObj *file_of(uint64_t h)
{
    HleObj *o = hle_obj_get(h, OBJ_FILE);
    return o ? o->data : 0;
}
HLE(ReadFile)
{
    FileObj *f = file_of(A1);
    if (!f || !f->f) { hle_set_last_error(ERROR_INVALID_HANDLE_); RET(0); }
    int64_t r = os_file_read(f->f, PTR(A2), (uint32_t)A3);
    if (A4) S32(A4, r < 0 ? 0 : (uint32_t)r);
    if (xr_trace > 1) xr_log("[hle] read %s: want %u got %lld\n", f->path, (uint32_t)A3, (long long)r);
    RET(r >= 0);
}
HLE(WriteFile)
{
    uint64_t h = A1;
    if (h == std_handles[1] || h == std_handles[2]) {
        char *s = malloc((uint32_t)A3 + 1);
        memcpy(s, PTR(A2), (uint32_t)A3);
        s[(uint32_t)A3] = 0;
        os_debug_print(s);
        free(s);
        if (A4) S32(A4, (uint32_t)A3);
        RET(1);
    }
    FileObj *f = file_of(h);
    if (!f || !f->f) { hle_set_last_error(ERROR_INVALID_HANDLE_); RET(0); }
    int64_t r = os_file_write(f->f, PTR(A2), (uint32_t)A3);
    if (A4) S32(A4, r < 0 ? 0 : (uint32_t)r);
    RET(r >= 0);
}
HLE(GetFileSizeEx) { FileObj *f = file_of(A1); if (!f || !f->f) RET(0); S64(A2, (uint64_t)os_file_size(f->f)); RET(1); }
HLE(GetFileSize) { FileObj *f = file_of(A1); if (!f || !f->f) RET(0xffffffffu); int64_t s = os_file_size(f->f); if (A2) S32(A2, (uint32_t)(s >> 32)); RET((uint32_t)s); }
HLE(SetFilePointer)
{
    FileObj *f = file_of(A1);
    if (!f || !f->f) RET(0xffffffffu);
    int64_t off = (int32_t)A2;
    if (A3) off = (int64_t)(((uint64_t)L32(A3) << 32) | (uint32_t)A2);
    int64_t r = os_file_seek(f->f, off, (int)(uint32_t)A4);
    if (A3) S32(A3, (uint32_t)(r >> 32));
    RET((uint32_t)r);
}
HLE(SetFilePointerEx)
{
    FileObj *f = file_of(A1);
    if (!f || !f->f) RET(0);
    int64_t r = os_file_seek(f->f, (int64_t)A2, (int)(uint32_t)A4);
    if (A3) S64(A3, (uint64_t)r);
    RET(r >= 0);
}
HLE(SetEndOfFile) { FileObj *f = file_of(A1); RET(f && f->f && os_file_truncate(f->f)); }
HLE(FlushFileBuffers) { RET(1); }
HLE(GetFileType) { uint64_t h = A1; if (h == std_handles[0] || h == std_handles[1] || h == std_handles[2]) RET(2); RET(file_of(h) ? 1 : 0); }
HLE(GetStdHandle)
{
    int k = (int)(-(int32_t)(uint32_t)A1) - 10;
    if (k < 0 || k > 2) RET(INVALID_HANDLE_);
    if (!std_handles[k]) { HleObj *o = hle_obj_new(OBJ_FILE, sizeof(FileObj)); ((FileObj *)o->data)->is_console = 1; std_handles[k] = (uint64_t)o; }
    RET(std_handles[k]);
}
HLE(SetStdHandle) { RET(1); }
static void fill_attr_data(uint64_t out, int st, uint64_t size, uint64_t mtime)
{
    S32(out, st == 2 ? 0x10 : 0x80);
    S64(out + 4, mtime); S64(out + 12, mtime); S64(out + 20, mtime);
    S32(out + 28, (uint32_t)(size >> 32)); S32(out + 32, (uint32_t)size);
}
HLE(GetFileAttributesExW)
{
    char *p = hle_map_path(PTR(A1));
    uint64_t size, mt;
    int st = os_stat(p, &size, &mt);
    if (xr_trace) xr_log("[hle] stat %s -> %d\n", p, st);
    free(p);
    if (!st) { hle_set_last_error(ERROR_FILE_NOT_FOUND_); RET(0); }
    fill_attr_data(A3, st, size, mt);
    RET(1);
}
HLE(GetFileAttributesW)
{
    char *p = hle_map_path(PTR(A1));
    int st = os_stat(p, 0, 0);
    if (xr_trace) xr_log("[hle] stat %s -> %d\n", p, st);
    free(p);
    if (!st) { hle_set_last_error(ERROR_FILE_NOT_FOUND_); RET(0xffffffffu); }
    RET(st == 2 ? 0x10 : 0x80);
}
HLE(SetFileAttributesW) { RET(1); }
HLE(GetFileInformationByHandle)
{
    FileObj *f = file_of(A1);
    if (!f) RET(0);
    uint64_t size = 0, mt = 0;
    int st = os_stat(f->path, &size, &mt);
    memset(PTR(A2), 0, 52);
    S32(A2, st == 2 ? 0x10 : 0x80);
    S64(A2 + 4, mt); S64(A2 + 12, mt); S64(A2 + 20, mt);
    S32(A2 + 32, (uint32_t)(size >> 32)); S32(A2 + 36, (uint32_t)size);
    S32(A2 + 40, 1);
    RET(1);
}
HLE(GetFileInformationByHandleEx)
{
    FileObj *f = file_of(A1);
    if (!f) RET(0);
    uint32_t cls = (uint32_t)A2;
    uint64_t size = 0, mt = 0;
    int st = os_stat(f->path, &size, &mt);
    if (cls == 0) { /* FileBasicInfo */ memset(PTR(A3), 0, 40); S64(A3, mt); S64(A3 + 8, mt); S64(A3 + 16, mt); S64(A3 + 24, mt); S32(A3 + 32, st == 2 ? 0x10 : 0x80); RET(1); }
    if (cls == 1) { /* FileStandardInfo */ memset(PTR(A3), 0, 24); S64(A3, size); S64(A3 + 8, size); S32(A3 + 16, 1); S8(A3 + 21, st == 2); RET(1); }
    hle_set_last_error(ERROR_INVALID_PARAMETER_);
    RET(0);
}
HLE(SetFileInformationByHandle) { RET(1); }
HLE(SetFileTime) { RET(1); }
HLE(CreateDirectoryW) { char *p = hle_map_path(PTR(A1)); int st = os_stat(p, 0, 0); int ok = st ? 0 : os_mkdir(p); free(p); if (!ok) hle_set_last_error(st ? ERROR_ALREADY_EXISTS_ : ERROR_PATH_NOT_FOUND_); RET(ok); }
HLE(RemoveDirectoryW) { char *p = hle_map_path(PTR(A1)); int ok = os_rmdir(p); free(p); RET(ok); }
HLE(DeleteFileW) { char *p = hle_map_path(PTR(A1)); int ok = os_remove(p); free(p); if (!ok) hle_set_last_error(ERROR_FILE_NOT_FOUND_); RET(ok); }
HLE(MoveFileExW) { char *a = hle_map_path(PTR(A1)), *b = hle_map_path(PTR(A2)); int ok = os_rename(a, b); free(a); free(b); RET(ok); }
HLE(GetFullPathNameW)
{
    size_t n = w16len(PTR(A1));
    if (A2 < n + 1) RET(n + 1);
    memcpy(PTR(A3), PTR(A1), (n + 1) * 2);
    if (A4) S64(A4, 0);
    RET(n);
}
HLE(GetTempPathW) { static const char t[] = "T:\\temp\\"; for (int i = 0; t[i]; i++) S16(A2 + 2 * i, (uint8_t)t[i]); S16(A2 + 2 * (sizeof t - 1), 0); RET(sizeof t - 1); }
HLE(GetDiskFreeSpaceExW) { if (A2) S64(A2, 8ull << 30); if (A3) S64(A3, 16ull << 30); if (A4) S64(A4, 8ull << 30); RET(1); }
HLE(GetDiskFreeSpaceW) { RET(0); }
HLE(GetDriveTypeW) { RET(3); }
HLE(GetLogicalDrives) { RET(1u << 6); }
HLE(LockFileEx) { RET(1); }
HLE(UnlockFileEx) { RET(1); }

/* FindFirstFile: pattern matching on the final component */
typedef struct FindObj { OsDir *d; char *pattern; int ansi; } FindObj;
static void find_destroy(HleObj *o) { FindObj *f = o->data; if (f->d) os_dir_close(f->d); free(f->pattern); }
static int wild_match(const char *p, const char *s)
{
    if (!*p) return !*s;
    if (*p == '*') { for (;; s++) { if (wild_match(p + 1, s)) return 1; if (!*s) return 0; } }
    char a = *p, b = *s;
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    if (!*s) return 0;
    if (*p == '?' || a == b) return wild_match(p + 1, s + 1);
    return 0;
}
static int find_fill(FindObj *f, uint64_t out)
{
    const char *name;
    int isdir;
    uint64_t size;
    while (os_dir_next(f->d, &name, &isdir, &size)) {
        if (!wild_match(f->pattern, name) && strcmp(f->pattern, "*.*")) continue;
        memset(PTR(out), 0, f->ansi ? 320 : 592);
        S32(out, isdir ? 0x10 : 0x80);
        S32(out + 28, (uint32_t)(size >> 32));
        S32(out + 32, (uint32_t)size);
        if (f->ansi) {   /* WIN32_FIND_DATAA: cFileName[260] at +44 */
            size_t n = strlen(name);
            if (n > 259) n = 259;
            memcpy(PTR(out + 44), name, n);
            return 1;
        }
        wchar16 *w = utf8_to_w16(name);
        size_t n = w16len(w);
        if (n > 259) n = 259;
        memcpy(PTR(out + 44), w, n * 2);
        free(w);
        return 1;
    }
    return 0;
}
static uint64_t find_first_x(const wchar16 *pat, uint64_t out, int ansi)
{
    char *p = hle_map_path(pat);
    char *slash = strrchr(p, '/');
    FindObj fo = {0};
    fo.ansi = ansi;
    if (slash) { *slash = 0; fo.pattern = strdup(slash + 1); }
    else fo.pattern = strdup("*");
    fo.d = os_dir_open(p);
    if (xr_trace) xr_log("[hle] find %s / %s -> %p\n", p, fo.pattern, (void *)fo.d);
    free(p);
    if (!fo.d) { free(fo.pattern); hle_set_last_error(ERROR_FILE_NOT_FOUND_); return INVALID_HANDLE_; }
    HleObj *o = hle_obj_new(OBJ_FIND, sizeof(FindObj));
    *(FindObj *)o->data = fo;
    o->destroy = find_destroy;
    if (!find_fill(o->data, out)) { hle_obj_release(o); hle_set_last_error(ERROR_FILE_NOT_FOUND_); return INVALID_HANDLE_; }
    return (uint64_t)o;
}
static uint64_t find_first(const wchar16 *pat, uint64_t out) { return find_first_x(pat, out, 0); }
HLE(FindFirstFileW) { RET(find_first(PTR(A1), A2)); }
HLE(FindFirstFileA)
{
    xr_log("[hle] FindFirstFileA %s\n", (char *)PTR(A1));
    wchar16 *w = utf8_to_w16(PTR(A1));
    uint64_t r = find_first_x(w, A2, 1);
    free(w);
    RET(r);
}
HLE(FindFirstFileExW) { RET(find_first(PTR(A1), A3)); }
HLE(FindNextFileW)
{
    HleObj *o = hle_obj_get(A1, OBJ_FIND);
    if (!o) RET(0);
    if (!find_fill(o->data, A2)) { hle_set_last_error(ERROR_NO_MORE_FILES_); RET(0); }
    RET(1);
}
HLE(FindNextFileA)
{
    HleObj *o = hle_obj_get(A1, OBJ_FIND);
    if (!o) RET(0);
    if (!find_fill(o->data, A2)) { hle_set_last_error(ERROR_NO_MORE_FILES_); RET(0); }
    RET(1);
}
/* vectored exception handlers: exceptions are dispatched through the
 * recompiled frames' own handlers; a registration only needs a handle */
HLE(AddVectoredExceptionHandler) { RET(A2 ? A2 : 1); }
HLE(RemoveVectoredExceptionHandler) { RET(1); }
HLE(SetThreadIdealProcessorEx) { if (A3) { S16(A3, 0); S8(A3 + 2, 0); S8(A3 + 3, 0); } RET(1); }
HLE(FindClose) { HleObj *o = hle_obj_get(A1, OBJ_FIND); if (o) hle_obj_release(o); RET(1); }

/* console: not available */
HLE(GetConsoleMode) { RET(0); }
HLE(SetConsoleMode) { RET(0); }
HLE(GetConsoleCP) { RET(65001); }
HLE(GetConsoleOutputCP) { RET(65001); }
HLE(WriteConsoleW) { char *s = w16_to_utf8(PTR(A2), (int64_t)(uint32_t)A3); os_debug_print(s); free(s); if (A4) S32(A4, (uint32_t)A3); RET(1); }
HLE(ReadConsoleW) { RET(0); }
HLE(ReadConsoleInputW) { RET(0); }
HLE(PeekConsoleInputA) { RET(0); }
HLE(GetNumberOfConsoleInputEvents) { RET(0); }
HLE(SetConsoleCtrlHandler) { RET(1); }
HLE(CreatePipe) { RET(0); }
HLE(PeekNamedPipe) { RET(0); }
HLE(GetConsoleType) { RET(1); } /* Xbox One */

/* ------------------------------------------------------------------ modules */
static const char *module_names[][2] = {
    {"ucrtbase.dll", "ucrt"}, {"vcruntime140.dll", "vcrt"}, {"vcruntime140_1.dll", "vcrt1"}, {"msvcp140.dll", "msvcp"},
    {"concrt140.dll", "concrt"}, {"vccorlib140.dll", "corlib"}, {"minecraft.client.exe", "mc"},
    {"mssdurango.dll", "mss"}, {"binkadurango.asi", "binka"},
};
/* pseudo-modules for OS DLLs: handle = address of this table entry */
static char pseudo_mods[16][64];
static int npseudo;
static uint64_t module_handle_for(const char *name)
{
    if (!name) return (uint64_t)xr_mods[xr_nmods - 1].img;
    for (const char *q = name; *q; q++) if (*q == '\\' || *q == '/') name = q + 1;
    char l[128];
    size_t i;
    for (i = 0; name[i] && i < 120; i++) l[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    l[i] = 0;
    if (!strchr(l, '.')) strcat(l, ".dll");
    for (size_t k = 0; k < sizeof module_names / sizeof *module_names; k++)
        if (!strcmp(l, module_names[k][0])) {
            LoadedModule *lm = xr_module_by_name(module_names[k][1]);
            if (lm) return (uint64_t)lm->img;
        }
    if (!strncmp(l, "api-ms-win-crt", 14)) return (uint64_t)xr_module_by_name("ucrt")->img;
    for (int k = 0; k < npseudo; k++) if (!strcmp(pseudo_mods[k], l)) return (uint64_t)pseudo_mods[k];
    if (npseudo < 16) { snprintf(pseudo_mods[npseudo], 64, "%s", l); return (uint64_t)pseudo_mods[npseudo++]; }
    return 0;
}
static uint64_t module_handle_w(uint64_t w)
{
    if (!w) return module_handle_for(0);
    char *s = w16_to_utf8(PTR(w), -1);
    uint64_t h = module_handle_for(s);
    free(s);
    return h;
}
HLE(GetModuleHandleW) { RET(module_handle_w(A1)); }
HLE(GetModuleHandleA) { RET(A1 ? module_handle_for(PTR(A1)) : module_handle_for(0)); }
HLE(GetModuleHandleExW)
{
    uint64_t h;
    if ((uint32_t)A1 & 4) { LoadedModule *lm = xr_module_by_addr(A2); h = lm ? (uint64_t)lm->img : (uint64_t)xr_mods[xr_nmods - 1].img; }
    else h = module_handle_w(A2);
    if (A3) S64(A3, h);
    RET(h != 0);
}
HLE(LoadLibraryExW) { RET(module_handle_w(A1)); }
HLE(LoadLibraryW) { RET(module_handle_w(A1)); }
HLE(LoadLibraryA) { RET(module_handle_for(PTR(A1))); }
HLE(LoadPackagedLibrary) { RET(module_handle_w(A1)); }
HLE(FreeLibrary) { RET(1); }
HLE(DisableThreadLibraryCalls) { RET(1); }
HLE(GetProcAddress)
{
    uint64_t h = A1;
    const char *name = A2 < 0x10000 ? 0 : PTR(A2);
    LoadedModule *lm = xr_module_by_addr(h);
    uint64_t v = 0;
    if (lm) v = xr_export_lookup(lm, name, name ? 0 : (int)A2);
    else if (name) {
        const char *dll = "";
        for (int k = 0; k < npseudo; k++) if (h == (uint64_t)pseudo_mods[k]) dll = pseudo_mods[k];
        v = (uint64_t)hle_lookup(dll, name);
    }
    if (xr_trace) xr_log("[hle] GetProcAddress(%s) -> %llx\n", name ? name : "#", (unsigned long long)v);
    if (!v) hle_set_last_error(ERROR_PROC_NOT_FOUND_);
    RET(v);
}
HLE(GetModuleFileNameW)
{
    LoadedModule *lm = A1 ? xr_module_by_addr(A1) : &xr_mods[xr_nmods - 1];
    char buf[512];
    snprintf(buf, sizeof buf, "G:\\%s", lm ? lm->m->file : "unknown.dll");
    wchar16 *w = utf8_to_w16(buf);
    uint32_t n = (uint32_t)w16len(w), cap = (uint32_t)A3;
    uint32_t k = n < cap ? n : cap - 1;
    memcpy(PTR(A2), w, k * 2);
    S16(A2 + 2 * k, 0);
    free(w);
    RET(k);
}
HLE(RtlPcToFileHeader)
{
    LoadedModule *lm = xr_module_by_addr(A1);
    S64(A2, lm ? (uint64_t)lm->img : 0);
    RET(lm ? (uint64_t)lm->img : 0);
}

/* ------------------------------------------------------------------ process / misc */
static wchar16 cmdline_w[] = {'M', 'i', 'n', 'e', 'c', 'r', 'a', 'f', 't', '.', 'C', 'l', 'i', 'e', 'n', 't', '.', 'e', 'x', 'e', 0};
static char cmdline_a[] = "Minecraft.Client.exe";
static wchar16 env_w[] = {0, 0};
HLE(GetCommandLineW) { RET(cmdline_w); }
HLE(GetCommandLineA) { RET(cmdline_a); }
HLE(GetEnvironmentStringsW) { RET(env_w); }
HLE(FreeEnvironmentStringsW) { RET(1); }
HLE(GetEnvironmentVariableW) { hle_set_last_error(203); RET(0); }
HLE(SetEnvironmentVariableW) { RET(1); }
HLE(GetCurrentDirectoryW) { static const char d[] = "G:\\"; if (A1 < sizeof d) RET(sizeof d); for (int i = 0; d[i]; i++) S16(A2 + 2 * i, (uint8_t)d[i]); S16(A2 + 6, 0); RET(3); }
HLE(SetCurrentDirectoryW) { RET(1); }
HLE(GetStartupInfoW) { memset(PTR(A1), 0, 104); S32(A1, 104); RET(0); }
HLE(IsProcessorFeaturePresent)
{
    switch ((uint32_t)A1) {
    case 6: case 7: case 8: case 10: case 13: case 17: case 36: case 37: case 38: case 39: RET(1); /* SSE..SSE4.2 */
    case 23: RET(0); /* PF_FASTFAIL_AVAILABLE: report absent so failures go through our handler */
    default: RET(0);
    }
}
HLE(IsDebuggerPresent) { RET(0); }
HLE(DebugBreak) { xr_fatal(c, "DebugBreak()"); }
HLE(OutputDebugStringW) { char *s = w16_to_utf8(PTR(A1), -1); xr_log("[dbg] %s", s); free(s); RET(0); }
HLE(OutputDebugStringA) { xr_log("[dbg] %s", (char *)PTR(A1)); RET(0); }
HLE(EncodePointer) { RET(A1); }
HLE(DecodePointer) { RET(A1); }
HLE(SetUnhandledExceptionFilter) { RET(0); }
HLE(UnhandledExceptionFilter) { RET(0); }
HLE(ExitProcess) { xr_log("[xr] ExitProcess(%u)\n", (uint32_t)A1); os_exit((int)(uint32_t)A1); }
HLE(TerminateProcess) { xr_log("[xr] TerminateProcess(%u)\n", (uint32_t)A2); os_exit((int)(uint32_t)A2); }
HLE(GetExitCodeProcess) { S32(A2, 259); RET(1); }
HLE(CreateProcessW) { RET(0); }
HLE(Beep) { RET(1); }
HLE(GetSystemInfo)
{
    memset(PTR(A1), 0, 48);
    S16(A1, 9);
    S32(A1 + 4, 0x1000);
    S64(A1 + 8, 0x10000);
    S64(A1 + 16, 0x7ffffffeffffull);
    S64(A1 + 24, 0x3f);
    S32(A1 + 32, 6);
    S32(A1 + 36, 8664);
    S32(A1 + 40, 0x10000);
    S16(A1 + 44, 0x16);
    RET(0);
}
HLE(GetNativeSystemInfo) { hle_GetSystemInfo(c); }
/* Topology as a title sees it on Xbox One: 6 cores, one package / NUMA node / group. */
#define XR_CORES 6
HLE(GetLogicalProcessorInformationEx)
{
    uint32_t rel = (uint32_t)A1;
    uint64_t buf = A2, plen = A3;
    uint8_t tmp[2048];
    uint32_t n = 0;
#define REC(kind, size) do { memset(tmp + n, 0, size); S32((uint64_t)tmp + n, kind); S32((uint64_t)tmp + n + 4, size); } while (0)
    if (rel == 0 || rel == 0xffff)
        for (int k = 0; k < XR_CORES; k++) {
            REC(0, 48);
            S16((uint64_t)tmp + n + 30, 1);                 /* GroupCount */
            S64((uint64_t)tmp + n + 32, 1ull << k);         /* GroupMask[0].Mask */
            n += 48;
        }
    if (rel == 1 || rel == 0xffff) {
        REC(1, 48);
        S16((uint64_t)tmp + n + 30, 1);
        S64((uint64_t)tmp + n + 32, (1ull << XR_CORES) - 1);
        n += 48;
    }
    if (rel == 3 || rel == 0xffff) {
        REC(3, 48);
        S16((uint64_t)tmp + n + 30, 1);
        S64((uint64_t)tmp + n + 32, (1ull << XR_CORES) - 1);
        n += 48;
    }
    if (rel == 4 || rel == 0xffff) {
        REC(4, 80);
        S16((uint64_t)tmp + n + 8, 1);                      /* MaximumGroupCount */
        S16((uint64_t)tmp + n + 10, 1);                     /* ActiveGroupCount */
        S8((uint64_t)tmp + n + 32, XR_CORES);               /* GroupInfo[0].MaximumProcessorCount */
        S8((uint64_t)tmp + n + 33, XR_CORES);               /* ActiveProcessorCount */
        S64((uint64_t)tmp + n + 72, (1ull << XR_CORES) - 1); /* ActiveProcessorMask */
        n += 80;
    }
#undef REC
    uint32_t have = L32(plen);
    S32(plen, n);
    if (!buf || have < n) { hle_set_last_error(ERROR_INSUFFICIENT_BUFFER_); RET(0); }
    memcpy(PTR(buf), tmp, n);
    RET(1);
}
HLE(GetNumaHighestNodeNumber) { S32(A1, 0); RET(1); }
HLE(VerifyVersionInfoW) { RET(1); }
HLE(VerSetConditionMask) { RET(A1); }
HLE(FlushProcessWriteBuffers) { __atomic_thread_fence(__ATOMIC_SEQ_CST); RET(0); }
HLE(RtlCaptureStackBackTrace) { RET(0); }
HLE(FormatMessageW) { RET(0); }
HLE(FormatMessageA) { RET(0); }
HLE(AreFileApisANSI) { RET(1); }
HLE(GetUserGeoID) { RET(244); }

/* ------------------------------------------------------------------ locale & code pages */
#define CP_UTF8_ 65001
static uint32_t acp(void) { return 1252; }
HLE(GetACP) { RET(acp()); }
HLE(GetOEMCP) { RET(437); }
HLE(IsValidCodePage) { uint32_t cp = (uint32_t)A1; RET(cp == 1252 || cp == 65001 || cp == 437 || cp == 20127); }
HLE(GetCPInfo)
{
    uint32_t cp = (uint32_t)A1;
    memset(PTR(A2), 0, 20);
    S32(A2, cp == CP_UTF8_ ? 4 : 1);
    S8(A2 + 4, '?');
    RET(1);
}
HLE(MultiByteToWideChar)
{
    uint32_t cp = (uint32_t)A1;
    const unsigned char *s = PTR(A3);
    int32_t n = (int32_t)A4;
    uint64_t out = ARG(5);
    int32_t cap = (int32_t)ARG(6);
    if (n < 0) n = (int32_t)strlen((const char *)s) + 1;
    int32_t k = 0;
    const unsigned char *end = s + n;
    while (s < end) {
        uint32_t ch;
        if (cp == CP_UTF8_) utf8_decode(&s, end, &ch);
        else ch = *s++;
        int need = ch >= 0x10000 ? 2 : 1;
        if (out && cap) {
            if (k + need > cap) { hle_set_last_error(ERROR_INSUFFICIENT_BUFFER_); RET(0); }
            if (need == 2) { S16(out + 2 * k, (uint16_t)(0xd800 + ((ch - 0x10000) >> 10))); S16(out + 2 * k + 2, (uint16_t)(0xdc00 + ((ch - 0x10000) & 0x3ff))); }
            else S16(out + 2 * k, (uint16_t)ch);
        }
        k += need;
    }
    RET(k);
}
HLE(WideCharToMultiByte)
{
    uint32_t cp = (uint32_t)A1;
    uint64_t s = A3;
    int32_t n = (int32_t)A4;
    uint64_t out = ARG(5);
    int32_t cap = (int32_t)ARG(6);
    uint64_t useddef = ARG(8);
    if (n < 0) n = (int32_t)w16len(PTR(s)) + 1;
    int32_t k = 0;
    if (useddef) S32(useddef, 0);
    for (int32_t i = 0; i < n; i++) {
        uint32_t ch = L16(s + 2 * i);
        char buf[4];
        int m = 0;
        if (cp == CP_UTF8_) {
            if (ch >= 0xd800 && ch < 0xdc00 && i + 1 < n) { ch = 0x10000 + ((ch - 0xd800) << 10) + (L16(s + 2 * i + 2) - 0xdc00); i++; }
            if (ch < 0x80) buf[m++] = (char)ch;
            else if (ch < 0x800) { buf[m++] = (char)(0xc0 | ch >> 6); buf[m++] = (char)(0x80 | (ch & 63)); }
            else if (ch < 0x10000) { buf[m++] = (char)(0xe0 | ch >> 12); buf[m++] = (char)(0x80 | ((ch >> 6) & 63)); buf[m++] = (char)(0x80 | (ch & 63)); }
            else { buf[m++] = (char)(0xf0 | ch >> 18); buf[m++] = (char)(0x80 | ((ch >> 12) & 63)); buf[m++] = (char)(0x80 | ((ch >> 6) & 63)); buf[m++] = (char)(0x80 | (ch & 63)); }
        } else {
            if (ch < 256) buf[m++] = (char)ch;
            else { buf[m++] = '?'; if (useddef) S32(useddef, 1); }
        }
        if (out && cap) {
            if (k + m > cap) { hle_set_last_error(ERROR_INSUFFICIENT_BUFFER_); RET(0); }
            memcpy(PTR(out + k), buf, m);
        }
        k += m;
    }
    RET(k);
}
static uint16_t ctype1(uint32_t ch)
{
    uint16_t r = 0x200;
    if (ch >= 'A' && ch <= 'Z') r |= 1 | 0x100;
    else if (ch >= 'a' && ch <= 'z') r |= 2 | 0x100;
    else if (ch >= '0' && ch <= '9') r |= 4;
    else if (ch == ' ' || (ch >= 9 && ch <= 13)) r |= 8;
    else if (ch < 32 || ch == 127) r |= 0x20;
    else if (ch < 127) r |= 0x10;
    else if (ch >= 0xc0 && ch <= 0xde && ch != 0xd7) r |= 1 | 0x100;
    else if (ch >= 0xdf && ch <= 0xff && ch != 0xf7) r |= 2 | 0x100;
    else if (ch > 0xff) r |= 0x100;
    else if (ch >= 0xa0) r |= 0x10;
    if (ch == ' ' || ch == 9) r |= 0x40;
    if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) r |= 0x80;
    return r;
}
HLE(GetStringTypeW)
{
    int32_t n = (int32_t)A3;
    if (n < 0) n = (int32_t)w16len(PTR(A2)) + 1;
    for (int32_t i = 0; i < n; i++) {
        uint32_t ch = L16(A2 + 2 * i);
        S16(A4 + 2 * i, (uint32_t)A1 == 1 ? ctype1(ch) : 0);
    }
    RET(1);
}
HLE(GetStringTypeExW) { int32_t n = (int32_t)A4; if (n < 0) n = (int32_t)w16len(PTR(A3)) + 1; for (int32_t i = 0; i < n; i++) S16(ARG(5) + 2 * i, (uint32_t)A2 == 1 ? ctype1(L16(A3 + 2 * i)) : 0); RET(1); }
static uint32_t w_lower(uint32_t c) { if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7)) return c + 32; return c; }
static uint32_t w_upper(uint32_t c) { if ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7)) return c - 32; return c; }
static uint64_t lcmap(uint32_t flags, uint64_t src, int32_t n, uint64_t dst, int32_t cap)
{
    if (n < 0) n = (int32_t)w16len(PTR(src)) + 1;
    if (flags & 0x400) { /* LCMAP_SORTKEY: bytes */
        int32_t need = n * 2 + 1;
        if (!cap) return need;
        if (cap < need) return 0;
        for (int32_t i = 0; i < n; i++) { uint32_t ch = w_upper(L16(src + 2 * i)); S8(dst + 2 * i, (uint8_t)(ch >> 8)); S8(dst + 2 * i + 1, (uint8_t)ch); }
        S8(dst + 2 * n, 0);
        return need;
    }
    if (!cap) return n;
    if (cap < n) return 0;
    for (int32_t i = 0; i < n; i++) {
        uint32_t ch = L16(src + 2 * i);
        if (flags & 0x100) ch = w_lower(ch);
        if (flags & 0x200) ch = w_upper(ch);
        S16(dst + 2 * i, (uint16_t)ch);
    }
    return n;
}
HLE(LCMapStringEx) { RET(lcmap((uint32_t)A2, A3, (int32_t)A4, ARG(5), (int32_t)ARG(6))); }
HLE(LCMapStringW) { RET(lcmap((uint32_t)A2, A3, (int32_t)A4, ARG(5), (int32_t)ARG(6))); }
static int cmpw(uint64_t a, int32_t na, uint64_t b, int32_t nb, int icase)
{
    if (na < 0) na = (int32_t)w16len(PTR(a));
    if (nb < 0) nb = (int32_t)w16len(PTR(b));
    for (int32_t i = 0; i < na && i < nb; i++) {
        uint32_t x = L16(a + 2 * i), y = L16(b + 2 * i);
        if (icase) { x = w_lower(x); y = w_lower(y); }
        if (x != y) return x < y ? 1 : 3;
    }
    return na == nb ? 2 : na < nb ? 1 : 3;
}
HLE(CompareStringEx) { RET(cmpw(A3, (int32_t)A4, ARG(5), (int32_t)ARG(6), ((uint32_t)A2 & 1) != 0)); }
HLE(CompareStringW) { RET(cmpw(A3, (int32_t)A4, ARG(5), (int32_t)ARG(6), ((uint32_t)A2 & 1) != 0)); }
HLE(CompareStringOrdinal) { RET(cmpw(A1, (int32_t)A2, A3, (int32_t)A4, (int)(uint32_t)ARG(5))); }
static const char *user_locale(void) { const char *l = getenv("XR_LOCALE"); return l ? l : "en-US"; }
static uint64_t put_w(uint64_t out, int32_t cap, const char *s)
{
    int32_t n = (int32_t)strlen(s) + 1;
    if (!cap) return n;
    if (cap < n) { hle_set_last_error(ERROR_INSUFFICIENT_BUFFER_); return 0; }
    for (int32_t i = 0; i < n; i++) S16(out + 2 * i, (uint8_t)s[i]);
    return n;
}
HLE(GetUserDefaultLocaleName) { RET(put_w(A1, (int32_t)A2, user_locale())); }
HLE(GetSystemDefaultLocaleName) { RET(put_w(A1, (int32_t)A2, user_locale())); }
HLE(GetUserDefaultLCID) { RET(0x409); }
HLE(GetUserDefaultLangID) { RET(0x409); }
HLE(GetThreadLocale) { RET(0x409); }
HLE(IsValidLocale) { RET(1); }
HLE(IsValidLocaleName) { RET(1); }
HLE(EnumSystemLocalesW) { RET(1); }
HLE(EnumSystemLocalesEx) { RET(1); }
HLE(LocaleNameToLCID) { RET(0x409); }
HLE(LCIDToLocaleName) { RET(put_w(A2, (int32_t)A3, "en-US")); }
static uint64_t locale_info(uint32_t type, uint64_t out, int32_t cap)
{
    uint32_t t = type & 0xffff;
    int asnum = (type & 0x20000000u) != 0; /* LOCALE_RETURN_NUMBER */
    if (asnum) {
        uint32_t v = 0;
        switch (t) {
        case 0x1004: v = 1252; break; /* IDEFAULTANSICODEPAGE */
        case 0x000b: v = 437; break;  /* IDEFAULTCODEPAGE */
        case 0x1001: v = 0; break;
        default: v = 0; break;
        }
        if (cap >= 2) { S32(out, v); }
        return 2;
    }
    const char *s = "";
    switch (t) {
    case 0x0e: s = "."; break;          /* SDECIMAL */
    case 0x0f: s = ","; break;          /* STHOUSAND */
    case 0x10: s = "3;0"; break;        /* SGROUPING */
    case 0x14: s = "$"; break;
    case 0x15: s = "USD"; break;
    case 0x16: s = "."; break;
    case 0x17: s = ","; break;
    case 0x18: s = "3;0"; break;
    case 0x50: s = ""; break;
    case 0x51: s = "-"; break;
    case 0x1004: s = "1252"; break;
    case 0x0b: s = "437"; break;
    case 0x59: s = "en"; break;         /* SISO639LANGNAME */
    case 0x5a: s = "US"; break;         /* SISO3166CTRYNAME */
    case 0x5c: s = "en-US"; break;
    case 0x1d: s = "/"; break;
    case 0x1e: s = ":"; break;
    case 0x1f: s = "M/d/yyyy"; break;
    case 0x20: s = "dddd, MMMM d, yyyy"; break;
    case 0x1003: s = "h:mm:ss tt"; break;
    case 0x28: s = "AM"; break;
    case 0x29: s = "PM"; break;
    default:
        if (t >= 0x2a && t <= 0x30) { static const char *d[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"}; s = d[t - 0x2a]; }
        else if (t >= 0x31 && t <= 0x37) { static const char *d[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"}; s = d[t - 0x31]; }
        else if (t >= 0x38 && t <= 0x43) { static const char *m[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"}; s = m[t - 0x38]; }
        else if (t >= 0x44 && t <= 0x4f) { static const char *m[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}; s = m[t - 0x44]; }
        break;
    }
    return put_w(out, cap, s);
}
HLE(GetLocaleInfoEx) { RET(locale_info((uint32_t)A2, A3, (int32_t)A4)); }
HLE(GetLocaleInfoW) { RET(locale_info((uint32_t)A2, A3, (int32_t)A4)); }
HLE(GetDateFormatW) { RET(0); }
HLE(GetTimeFormatW) { RET(0); }
HLE(GetDateFormatEx) { RET(0); }
HLE(GetTimeFormatEx) { RET(0); }

/* ------------------------------------------------------------------ exceptions: see hle_eh.c */
HLE(RtlCaptureContext)
{
    /* CONTEXT: Rax at 0x78 ... R15 at 0xf0, Rip 0xf8, MxCsr 0x34, ContextFlags 0x30 */
    uint64_t p = A1;
    S32(p + 0x30, 0x10000f);
    S32(p + 0x34, c->mxcsr);
    for (int i = 0; i < 16; i++) S64(p + 0x78 + 8 * i, c->r[i]);
    S64(p + 0x78 + 8 * 4, c->r[4] + 8);
    S64(p + 0xf8, L64(c->r[4]));
    for (int i = 0; i < 16; i++) memcpy(PTR(p + 0x1a0 + 16 * i), &c->x[i], 16);
    RET(0);
}
HLE(RtlLookupFunctionEntry)
{
    uint64_t pc = A1;
    LoadedModule *lm = xr_module_by_addr(pc);
    if (!lm || !lm->pdata_rva) RET(0);
    uint32_t rva = (uint32_t)(pc - (uint64_t)lm->img);
    uint32_t n = lm->pdata_size / 12, lo = 0, hi = n;
    uint8_t *pd = lm->img + lm->pdata_rva;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint32_t b = L32((uint64_t)pd + 12 * mid), e = L32((uint64_t)pd + 12 * mid + 4);
        if (rva < b) hi = mid;
        else if (rva >= e) lo = mid + 1;
        else { if (A2) S64(A2, (uint64_t)lm->img); RET(pd + 12 * mid); }
    }
    RET(0);
}
/* ------------------------------------------------------------------ registry */
const HleEntry hle_kernel_table[] = {
    REG(GetLastError), REG(SetLastError), REG(RtlGetLastWin32Error), REG(SetErrorMode),
    REG(CloseHandle), REG(DuplicateHandle),
    REG(WaitForSingleObject), REG(WaitForSingleObjectEx), REG(WaitForMultipleObjects), REG(WaitForMultipleObjectsEx), REG(SignalObjectAndWait),
    REG(CreateEventW), REG(CreateEventExW), REG(SetEvent), REG(ResetEvent), REG(CreateSemaphoreExW), REG(CreateSemaphoreW), REG(ReleaseSemaphore),
    REG(InitializeCriticalSection), REG(InitializeCriticalSectionEx), REG(InitializeCriticalSectionAndSpinCount),
    REG(EnterCriticalSection), REG(TryEnterCriticalSection), REG(LeaveCriticalSection), REG(DeleteCriticalSection),
    REG(InitializeSRWLock), REG(AcquireSRWLockExclusive), REG(ReleaseSRWLockExclusive), REG(TryAcquireSRWLockExclusive),
    REG(AcquireSRWLockShared), REG(ReleaseSRWLockShared), REG(TryAcquireSRWLockShared),
    REG(InitializeConditionVariable), REG(SleepConditionVariableCS), REG(SleepConditionVariableSRW), REG(WakeConditionVariable), REG(WakeAllConditionVariable),
    REG(InitOnceExecuteOnce), REG(InitializeSListHead), REG(InterlockedPushEntrySList), REG(InterlockedPopEntrySList), REG(InterlockedFlushSList), REG(QueryDepthSList),
    REG(TlsAlloc), REG(TlsFree), REG(TlsGetValue), REG(TlsSetValue), REG(FlsAlloc), REG(FlsFree), REG(FlsGetValue), REG(FlsSetValue), REG(IsThreadAFiber),
    REG(CreateThread), REG(ResumeThread), REG(GetCurrentThread), REG(GetCurrentThreadId), REG(GetCurrentProcess), REG(GetCurrentProcessId),
    REG(GetCurrentProcessorNumber), REG(GetCurrentProcessorNumberEx), REG(GetExitCodeThread), REG(SetThreadPriority), REG(GetThreadPriority),
    REG(SetThreadAffinityMask), REG(SetThreadGroupAffinity), REG(GetThreadGroupAffinity), REG(GetProcessAffinityMask), REG(SetProcessAffinityMask),
    REG(SetThreadIdealProcessor), REG(SetThreadName), REG(SetThreadDescription), REG(GetThreadTimes), REG(SwitchToThread), REG(Sleep), REG(SleepEx),
    REG(ExitThread), REG(FreeLibraryAndExitThread),
    REG(GetProcessHeap), REG(HeapCreate), REG(HeapDestroy), REG(HeapAlloc), REG(HeapFree), REG(HeapReAlloc), REG(HeapSize), REG(HeapValidate),
    REG(HeapCompact), REG(HeapQueryInformation), REG(HeapSetInformation), REG(HeapWalk), REG(LocalAlloc), REG(LocalFree),
    REG(VirtualAlloc), REG(VirtualFree), REG(VirtualProtect), REG(VirtualQuery), REG(XMemAllocDefault), REG(XMemFreeDefault),
    REG(QueryPerformanceCounter), REG(QueryPerformanceFrequency), REG(GetTickCount), REG(GetTickCount64), REG(GetSystemTimeAsFileTime),
    REG(GetSystemTimePreciseAsFileTime), REG(GetSystemTime), REG(GetLocalTime), REG(FileTimeToSystemTime), REG(SystemTimeToFileTime),
    REG(FileTimeToLocalFileTime), REG(SystemTimeToTzSpecificLocalTime), REG(TzSpecificLocalTimeToSystemTime), REG(GetTimeZoneInformation),
    REG(GetDynamicTimeZoneInformation),
    REG(CreateFileW), REG(CreateFile2), REG(CreateFileA), REG(ReadFile), REG(WriteFile), REG(GetFileSizeEx), REG(GetFileSize), REG(SetFilePointer),
    REG(SetFilePointerEx), REG(SetEndOfFile), REG(FlushFileBuffers), REG(GetFileType), REG(GetStdHandle), REG(SetStdHandle),
    REG(GetFileAttributesExW), REG(GetFileAttributesW), REG(SetFileAttributesW), REG(GetFileInformationByHandle), REG(GetFileInformationByHandleEx),
    REG(SetFileInformationByHandle), REG(SetFileTime), REG(CreateDirectoryW), REG(RemoveDirectoryW), REG(DeleteFileW), REG(MoveFileExW),
    REG(GetFullPathNameW), REG(GetTempPathW), REG(GetDiskFreeSpaceExW), REG(GetDiskFreeSpaceW), REG(GetDriveTypeW), REG(GetLogicalDrives),
    REG(LockFileEx), REG(UnlockFileEx), REG(FindFirstFileW), REG(FindFirstFileExW), REG(FindNextFileW), REG(FindClose),
    REG(FindFirstFileA), REG(FindNextFileA), REG(AddVectoredExceptionHandler), REG(RemoveVectoredExceptionHandler),
    REG(SetThreadIdealProcessorEx),
    REG(GetConsoleMode), REG(SetConsoleMode), REG(GetConsoleCP), REG(GetConsoleOutputCP), REG(WriteConsoleW), REG(ReadConsoleW), REG(ReadConsoleInputW),
    REG(PeekConsoleInputA), REG(GetNumberOfConsoleInputEvents), REG(SetConsoleCtrlHandler), REG(CreatePipe), REG(PeekNamedPipe), REG(GetConsoleType),
    REG(GetModuleHandleW), REG(GetModuleHandleA), REG(GetModuleHandleExW), REG(LoadLibraryExW), REG(LoadLibraryW), REG(LoadLibraryA),
    REG(LoadPackagedLibrary), REG(FreeLibrary), REG(DisableThreadLibraryCalls), REG(GetProcAddress),
    REG(GetModuleFileNameW), REG(RtlPcToFileHeader),
    REG(GetCommandLineW), REG(GetCommandLineA), REG(GetEnvironmentStringsW), REG(FreeEnvironmentStringsW), REG(GetEnvironmentVariableW),
    REG(SetEnvironmentVariableW), REG(GetCurrentDirectoryW), REG(SetCurrentDirectoryW), REG(GetStartupInfoW), REG(IsProcessorFeaturePresent),
    REG(IsDebuggerPresent), REG(DebugBreak), REG(OutputDebugStringW), REG(OutputDebugStringA), REG(EncodePointer), REG(DecodePointer),
    REG(SetUnhandledExceptionFilter), REG(UnhandledExceptionFilter), REG(ExitProcess), REG(TerminateProcess), REG(GetExitCodeProcess),
    REG(CreateProcessW), REG(Beep), REG(GetSystemInfo), REG(GetNativeSystemInfo), REG(GetLogicalProcessorInformationEx), REG(GetNumaHighestNodeNumber),
    REG(VerifyVersionInfoW), REG(VerSetConditionMask), REG(FlushProcessWriteBuffers), REG(RtlCaptureStackBackTrace), REG(FormatMessageW),
    REG(FormatMessageA), REG(AreFileApisANSI), REG(GetUserGeoID),
    REG(GetACP), REG(GetOEMCP), REG(IsValidCodePage), REG(GetCPInfo), REG(MultiByteToWideChar), REG(WideCharToMultiByte), REG(GetStringTypeW),
    REG(GetStringTypeExW), REG(LCMapStringEx), REG(LCMapStringW), REG(CompareStringEx), REG(CompareStringW), REG(CompareStringOrdinal),
    REG(GetUserDefaultLocaleName), REG(GetSystemDefaultLocaleName), REG(GetUserDefaultLCID), REG(GetUserDefaultLangID), REG(GetThreadLocale),
    REG(IsValidLocale), REG(IsValidLocaleName), REG(EnumSystemLocalesW), REG(EnumSystemLocalesEx), REG(LocaleNameToLCID), REG(LCIDToLocaleName),
    REG(GetLocaleInfoEx), REG(GetLocaleInfoW), REG(GetDateFormatW), REG(GetTimeFormatW), REG(GetDateFormatEx), REG(GetTimeFormatEx),
    REG(RtlCaptureContext), REG(RtlLookupFunctionEntry),
    {0, 0}};

void hle_kernel_init(void)
{
    os_mutex_init(&wait_lock);
    os_cond_init(&wait_cv);
    os_mutex_init(&cs_init_lock);
    os_mutex_init(&slist_lock);
    os_mutex_init(&slot_lock);
}
