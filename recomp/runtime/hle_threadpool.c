/* Win32 thread pool (CreateThreadpoolWork/Timer/Wait) on guest worker threads. */
#include "hle.h"

#define M(name) HLE(name)
enum { TP_WORK = 1, TP_TIMER, TP_WAIT };
typedef struct TpObj {
    uint32_t magic, kind;
    uint64_t fn, ctx;
    int32_t pending;           /* queued or running callbacks */
    int closed;
    /* timer */
    uint64_t due_ns, period_ns;
    int armed;
    /* wait */
    uint64_t handle, timeout_ns;
    int wait_armed;
    struct TpObj *next_timer;
} TpObj;
#define TP_MAGIC 0x50547078u

typedef struct TpItem { TpObj *o; uint64_t arg; struct TpItem *next; } TpItem;
static TpItem *q_head, *q_tail;
static OsMutex q_lock;
static OsCond q_cv;
static int nworkers, idle_workers;
static TpObj *timers;
static OsCond timer_cv;
static int timer_thread_started;

static void enqueue(TpObj *o, uint64_t arg);
static void worker(void *p)
{
    (void)p;
    XrThread *t = xr_thread_create_ctx(1u << 20);
    Ctx *c = &t->ctx;
    extern void xr_run_thread_attach(Ctx *c);
    xr_run_thread_attach(c);
    for (;;) {
        os_mutex_lock(&q_lock);
        while (!q_head) { idle_workers++; os_cond_wait(&q_cv, &q_lock, -1); idle_workers--; }
        TpItem *it = q_head;
        q_head = it->next;
        if (!q_head) q_tail = 0;
        os_mutex_unlock(&q_lock);
        TpObj *o = it->o;
        /* callback(PTP_CALLBACK_INSTANCE, context, object [, result]) */
        if (o->kind == TP_WAIT) GCALL(c, o->fn, 0, o->ctx, (uint64_t)o, it->arg);
        else GCALL(c, o->fn, 0, o->ctx, (uint64_t)o);
        free(it);
        hle_wait_lock();
        o->pending--;
        hle_wait_broadcast();
        hle_wait_unlock();
    }
}
static void enqueue(TpObj *o, uint64_t arg)
{
    TpItem *it = calloc(1, sizeof *it);
    it->o = o;
    it->arg = arg;
    hle_wait_lock();
    o->pending++;
    hle_wait_unlock();
    os_mutex_lock(&q_lock);
    if (q_tail) q_tail->next = it; else q_head = it;
    q_tail = it;
    int spawn = idle_workers == 0 && nworkers < 16;
    if (spawn) nworkers++;
    os_cond_broadcast(&q_cv);
    os_mutex_unlock(&q_lock);
    if (spawn) os_thread_start(worker, 0, 64u << 20);
}

static TpObj *tp_new(int kind, uint64_t fn, uint64_t ctx)
{
    TpObj *o = calloc(1, sizeof *o);
    o->magic = TP_MAGIC;
    o->kind = kind;
    o->fn = fn;
    o->ctx = ctx;
    return o;
}
static TpObj *tp(uint64_t p) { TpObj *o = PTR(p); return o && o->magic == TP_MAGIC ? o : 0; }
static void wait_callbacks(TpObj *o)
{
    hle_wait_lock();
    while (o->pending > 0) hle_wait_cond(-1);
    hle_wait_unlock();
}

M(CreateThreadpoolWork) { RET(tp_new(TP_WORK, A1, A2)); }
M(SubmitThreadpoolWork) { TpObj *o = tp(A1); if (o) enqueue(o, 0); RET(0); }
M(WaitForThreadpoolWorkCallbacks) { TpObj *o = tp(A1); if (o) wait_callbacks(o); RET(0); }
M(CloseThreadpoolWork) { TpObj *o = tp(A1); if (o) o->closed = 1; RET(0); }
M(TrySubmitThreadpoolCallback)
{
    /* PTP_SIMPLE_CALLBACK(instance, context) */
    TpObj *o = tp_new(TP_WORK, A1, A2);
    enqueue(o, 0);
    RET(1);
}

/* timers */
static void timer_thread(void *p)
{
    (void)p;
    os_mutex_lock(&q_lock);
    for (;;) {
        uint64_t now = os_ticks_ns(), next = 0;
        for (TpObj *o = timers; o; o = o->next_timer) {
            if (!o->armed || o->closed) continue;
            if (o->due_ns <= now) {
                os_mutex_unlock(&q_lock);
                enqueue(o, 0);
                os_mutex_lock(&q_lock);
                if (o->period_ns) o->due_ns = now + o->period_ns;
                else o->armed = 0;
            }
            if (o->armed && (!next || o->due_ns < next)) next = o->due_ns;
        }
        int64_t ms = next ? (int64_t)((next > now ? next - now : 0) / 1000000) + 1 : -1;
        os_cond_wait(&timer_cv, &q_lock, ms);
    }
}
M(CreateThreadpoolTimer)
{
    TpObj *o = tp_new(TP_TIMER, A1, A2);
    os_mutex_lock(&q_lock);
    o->next_timer = timers;
    timers = o;
    int start = !timer_thread_started;
    timer_thread_started = 1;
    os_mutex_unlock(&q_lock);
    if (start) os_thread_start(timer_thread, 0, 1u << 20);
    RET(o);
}
static uint64_t filetime_due(uint64_t pft)
{
    if (!pft) return 0;
    int64_t v = (int64_t)L64(pft);
    uint64_t now = os_ticks_ns();
    if (v < 0) return now + (uint64_t)(-v) * 100;                 /* relative, 100 ns units */
    uint64_t wall = os_unix_time_100ns();
    return now + ((uint64_t)v > wall ? ((uint64_t)v - wall) * 100 : 0); /* absolute */
}
M(SetThreadpoolTimer)
{
    TpObj *o = tp(A1);
    if (!o) RET(0);
    os_mutex_lock(&q_lock);
    if (!A2) o->armed = 0;
    else { o->due_ns = filetime_due(A2); o->period_ns = (uint64_t)(uint32_t)A3 * 1000000ull; o->armed = 1; }
    os_cond_broadcast(&timer_cv);
    os_mutex_unlock(&q_lock);
    RET(0);
}
M(SetThreadpoolTimerEx) { hle_SetThreadpoolTimer(c); }
M(IsThreadpoolTimerSet) { TpObj *o = tp(A1); RET(o && o->armed); }
M(WaitForThreadpoolTimerCallbacks) { TpObj *o = tp(A1); if (o) { if (A2) o->armed = 0; wait_callbacks(o); } RET(0); }
M(CloseThreadpoolTimer) { TpObj *o = tp(A1); if (o) { o->armed = 0; o->closed = 1; } RET(0); }

/* waits: one helper thread per armed wait */
typedef struct WaitArm { TpObj *o; uint64_t handle; uint64_t timeout_ms; } WaitArm;
static void wait_thread(void *p)
{
    WaitArm *w = p;
    XrThread *t = xr_thread_create_ctx(1u << 20);
    Ctx *c = &t->ctx;
    /* reuse WaitForSingleObject through the import table semantics */
    extern xr_fn hle_lookup(const char *, const char *);
    xr_fn wfso = hle_lookup("kernel32.dll", "WaitForSingleObject");
    uint64_t r = GCALL(c, (uint64_t)wfso, w->handle, w->timeout_ms);
    if (!w->o->closed && w->o->wait_armed) { w->o->wait_armed = 0; enqueue(w->o, (uint32_t)r); }
    xr_thread_destroy_ctx(t);
    free(w);
}
M(CreateThreadpoolWait) { RET(tp_new(TP_WAIT, A1, A2)); }
M(SetThreadpoolWait)
{
    TpObj *o = tp(A1);
    if (!o) RET(0);
    if (!A2) { o->wait_armed = 0; RET(0); }
    WaitArm *w = calloc(1, sizeof *w);
    w->o = o;
    w->handle = A2;
    w->timeout_ms = 0xffffffffu;
    if (A3) { uint64_t due = filetime_due(A3), now = os_ticks_ns(); w->timeout_ms = due > now ? (due - now) / 1000000 : 0; }
    o->wait_armed = 1;
    os_thread_start(wait_thread, w, 1u << 20);
    RET(0);
}
M(WaitForThreadpoolWaitCallbacks) { TpObj *o = tp(A1); if (o) wait_callbacks(o); RET(0); }
M(CloseThreadpoolWait) { TpObj *o = tp(A1); if (o) { o->closed = 1; o->wait_armed = 0; } RET(0); }
M(CallbackMayRunLong) { RET(1); }
M(FreeLibraryWhenCallbackReturns) { RET(0); }

const HleEntry hle_tp_table[] = {
    REG(CreateThreadpoolWork), REG(SubmitThreadpoolWork), REG(WaitForThreadpoolWorkCallbacks), REG(CloseThreadpoolWork),
    REG(TrySubmitThreadpoolCallback), REG(CreateThreadpoolTimer), REG(SetThreadpoolTimer), REG(SetThreadpoolTimerEx),
    REG(IsThreadpoolTimerSet), REG(WaitForThreadpoolTimerCallbacks), REG(CloseThreadpoolTimer), REG(CreateThreadpoolWait),
    REG(SetThreadpoolWait), REG(WaitForThreadpoolWaitCallbacks), REG(CloseThreadpoolWait), REG(CallbackMayRunLong),
    REG(FreeLibraryWhenCallbackReturns),
    {0, 0}};
void hle_tp_init(void) { os_mutex_init(&q_lock); os_cond_init(&q_cv); os_cond_init(&timer_cv); }
