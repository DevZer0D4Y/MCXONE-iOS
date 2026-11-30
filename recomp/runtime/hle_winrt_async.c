/* WinRT asynchronous operations that complete immediately.
 *
 * IAsyncInfo:            6 get_Id, 7 get_Status, 8 get_ErrorCode, 9 Cancel, 10 Close
 * IAsyncOperation<T>:    6 put_Completed, 7 get_Completed, 8 GetResults(T*)
 * IAsyncAction:          6 put_Completed, 7 get_Completed, 8 GetResults()
 * IAsyncOperationWithProgress<T,P> / IAsyncActionWithProgress<P>:
 *                        6 put_Progress, 7 get_Progress, 8 put_Completed, 9 get_Completed, 10 GetResults
 * Completion handlers: Invoke(asyncInfo, status) at slot 3. */
#include "winrt.h"

#define M(name) static void name(Ctx *c)
typedef struct AsyncState {
    uint64_t result;      /* guest interface pointer (or value) */
    uint32_t hr;          /* error code; 0 = success */
    uint64_t handler;
    int progress_layout;
    int vsize;            /* 0 = interface pointer, -1 = IAsyncAction (no result), >0 = value of that many bytes */
} AsyncState;

static const WMethod m_async_op[] = {{6, "put_Completed", 1, 0, ""}, {7, "get_Completed", 1, 8, ""}, {8, "GetResults", 1, 8, ""}, {0}};
static const WMethod m_async_prog[] = {{6, "put_Progress", 1, 0, ""}, {7, "get_Progress", 1, 8, ""}, {8, "put_Completed", 1, 0, ""},
                                       {9, "get_Completed", 1, 8, ""}, {10, "GetResults", 1, 8, ""}, {0}};
static const WIfaceMeta meta_async_op = {"(IAsyncOperation<T>)", {0}, 0, 9, m_async_op};
static const WIfaceMeta meta_async_prog = {"(IAsyncOperationWithProgress<T,P>)", {0}, 0, 11, m_async_prog};

static uint64_t self_info(Ctx *c) { return (uint64_t)wobj_iface_by_name(wthis(c), "Windows.Foundation.IAsyncInfo"); }
M(A_get_Id) { S32(A2, 1); RET(S_OK_); }
M(A_get_Status) { AsyncState *s = wthis(c)->state; S32(A2, s->hr ? 3 : 1); RET(S_OK_); } /* Completed=1, Error=3 */
M(A_get_ErrorCode) { AsyncState *s = wthis(c)->state; S32(A2, s->hr); RET(S_OK_); }
M(A_Cancel) { RET(S_OK_); }
M(A_Close) { RET(S_OK_); }
M(A_put_Completed)
{
    WObj *o = wthis(c);
    AsyncState *s = o->state;
    uint64_t self = A1, h = A2;   /* capture before any nested guest call clobbers rcx/rdx */
    s->handler = h;
    if (h) {
        wguest_addref(c, h);
        /* already complete: invoke immediately with the operation interface the caller holds */
        WCALL(c, h, 3, self, (uint64_t)(s->hr ? 3 : 1));
    }
    RET(S_OK_);
}
M(A_get_Completed) { AsyncState *s = wthis(c)->state; if (s->handler) wguest_addref(c, s->handler); S64(A2, s->handler); RET(S_OK_); }
M(A_GetResults)
{
    AsyncState *s = wthis(c)->state;
    uint64_t out = A2;
    /* actions and failed operations produce no result; an operation of unknown
     * result type whose "out" is just the vtable left in rdx by the call is an action */
    if (s->vsize < 0 || s->hr) RET(s->hr);
    if (!s->vsize && !s->result && out == L64(A1)) RET(s->hr);
    if (out && s->vsize > 0) { memcpy(PTR(out), &s->result, (size_t)(s->vsize > 8 ? 8 : s->vsize)); RET(s->hr); }
    if (out) { if (s->result) wguest_addref(c, s->result); S64(out, s->result); }
    RET(s->hr);
}
M(A_put_Progress) { RET(S_OK_); }
M(A_get_Progress) { S64(A2, 0); RET(S_OK_); }

static const WImpl async_impls[] = {
    {"Windows.Foundation.IAsyncInfo", "get_Id", A_get_Id}, {"Windows.Foundation.IAsyncInfo", "get_Status", A_get_Status},
    {"Windows.Foundation.IAsyncInfo", "get_ErrorCode", A_get_ErrorCode}, {"Windows.Foundation.IAsyncInfo", "Cancel", A_Cancel},
    {"Windows.Foundation.IAsyncInfo", "Close", A_Close},
    {"(IAsyncOperation<T>)", "put_Completed", A_put_Completed}, {"(IAsyncOperation<T>)", "get_Completed", A_get_Completed},
    {"(IAsyncOperation<T>)", "GetResults", A_GetResults},
    {"(IAsyncOperationWithProgress<T,P>)", "put_Progress", A_put_Progress}, {"(IAsyncOperationWithProgress<T,P>)", "get_Progress", A_get_Progress},
    {"(IAsyncOperationWithProgress<T,P>)", "put_Completed", A_put_Completed}, {"(IAsyncOperationWithProgress<T,P>)", "get_Completed", A_get_Completed},
    {"(IAsyncOperationWithProgress<T,P>)", "GetResults", A_GetResults},
    {0}};
static const char *const async_ifaces[] = {"(IAsyncOperation<T>)", "Windows.Foundation.IAsyncInfo", 0};
static void async_destroy(WObj *o) { free(o->state); }
const WClass winrt_async_cls = {"(async operation)", async_impls, async_ifaces, 0, async_destroy};

/* Async objects accept any parameterized IID we cannot compute: the shape is
 * the same for every IAsyncOperation<T> and IAsyncAction. */
const WIfaceMeta *winrt_async_meta_for_unknown(WObj *o, const uint8_t *iid)
{
    (void)iid;
    AsyncState *s = o->state;
    return s->progress_layout ? &meta_async_prog : &meta_async_op;
}
const WIfaceMeta *winrt_async_meta(int progress) { return progress ? &meta_async_prog : &meta_async_op; }

uint64_t winrt_async_new(uint64_t result, uint32_t hr, int progress)
{
    AsyncState *s = calloc(1, sizeof *s);
    s->result = result;
    s->hr = hr;
    s->progress_layout = progress;
    WObj *o = wobj_new(&winrt_async_cls, s);
    if (progress) wobj_iface(o, &meta_async_prog);
    return progress ? (uint64_t)wobj_iface(o, &meta_async_prog) : wobj_default(o);
}

/* completed IAsyncOperation<T> for a value type T of `size` bytes (<= 8) */
uint64_t winrt_async_value(uint64_t value, int size, uint32_t hr)
{
    uint64_t r = winrt_async_new(value, hr, 0);
    ((AsyncState *)((WIface *)(uintptr_t)r)->obj->state)->vsize = size;
    return r;
}
/* completed IAsyncAction (IAsyncActionWithProgress when progress) */
uint64_t winrt_async_action_p(uint32_t hr, int progress);
uint64_t winrt_async_action(uint32_t hr) { return winrt_async_action_p(hr, 0); }
uint64_t winrt_async_action_p(uint32_t hr, int progress)
{
    uint64_t r = winrt_async_new(0, hr, progress);
    ((AsyncState *)((WIface *)(uintptr_t)r)->obj->state)->vsize = -1;
    return r;
}
