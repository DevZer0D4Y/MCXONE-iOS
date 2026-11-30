/* Windows.Xbox.Storage (ConnectedStorage) and Windows.Storage.Streams.Buffer.
 *
 * Connected storage is backed by host files:
 *   <XR_DATA_DIR>/connectedstorage/<space>/<container>/<blob>
 * with container and blob names %-escaped where the host file system would
 * object. Every operation completes synchronously. */
#include "winrt.h"
#include "os.h"
#include <stdio.h>

#define M(name) static void name(Ctx *c)
#define E_FAIL_ 0x80004005u
#define E_INVALIDARG_ 0x80070057u
#define E_NOTFOUND_ 0x80070002u

/* ---------------------------------------------------------------- IBuffer */
typedef struct BufState { uint8_t *data; uint32_t cap, len; } BufState;
static const WMethod m_bba[] = {{3, "Buffer", 1, 8, ""}, {0}};
static const WIfaceMeta meta_bba = {"IBufferByteAccess",
    {0xef, 0x0f, 0x5a, 0x90, 0x53, 0xbc, 0xdf, 0x11, 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}, 1, 4, m_bba};

M(Buf_get_Capacity) { BufState *b = wthis(c)->state; S32(A2, b ? b->cap : 0); RET(S_OK_); }
M(Buf_get_Length) { BufState *b = wthis(c)->state; S32(A2, b ? b->len : 0); RET(S_OK_); }
M(Buf_put_Length)
{
    BufState *b = wthis(c)->state;
    if (!b || (uint32_t)A2 > b->cap) RET(E_INVALIDARG_);
    b->len = (uint32_t)A2;
    RET(S_OK_);
}
M(Buf_Buffer) { BufState *b = wthis(c)->state; S64(A2, b ? (uint64_t)b->data : 0); RET(S_OK_); }
static const WClass buf_cls;
static uint64_t buffer_new(uint32_t cap)
{
    BufState *b = calloc(1, sizeof *b);
    b->data = calloc(1, cap ? cap : 1);
    b->cap = cap;
    WObj *o = wobj_new(&buf_cls, b);
    wobj_iface(o, &meta_bba);
    return wobj_default(o);
}
M(BufFactory_Create) { uint64_t out = A3; S64(out, buffer_new((uint32_t)A2)); RET(S_OK_); }
static void buf_destroy(WObj *o) { BufState *b = o->state; if (b) { free(b->data); free(b); } }
static const WImpl buf_impls[] = {
    {"Windows.Storage.Streams.IBuffer", "get_Capacity", Buf_get_Capacity},
    {"Windows.Storage.Streams.IBuffer", "get_Length", Buf_get_Length},
    {"Windows.Storage.Streams.IBuffer", "put_Length", Buf_put_Length},
    {"IBufferByteAccess", "Buffer", Buf_Buffer},
    {"Windows.Storage.Streams.IBufferFactory", "Create", BufFactory_Create},
    {0}};
static const char *const buf_ifaces[] = {"Windows.Storage.Streams.IBuffer", 0};
static const WClass buf_cls = {"Windows.Storage.Streams.Buffer", buf_impls, buf_ifaces, 1, buf_destroy};

/* ---------------------------------------------------------------- guest object helpers */
static uint8_t iid_iter_kvp_buf[16], iid_iter_str[16];
static uint64_t gqi(Ctx *c, uint64_t p, const uint8_t *iid)
{
    uint64_t out = 0;
    if (!p) return 0;
    if (WCALL(c, p, 0, (uint64_t)iid, (uint64_t)&out) & 0x80000000u) return 0;
    return out;
}
/* bytes of any IBuffer (ours or the guest's) */
static uint8_t *gbuf(Ctx *c, uint64_t ib, uint32_t *len, uint32_t *cap)
{
    uint64_t ba = gqi(c, ib, meta_bba.iid), p = 0;
    if (!ba) return 0;
    WCALL(c, ba, 3, (uint64_t)&p);
    wguest_release(c, ba);
    uint32_t l = 0, k = 0;
    WCALL(c, ib, 7, (uint64_t)&l);
    WCALL(c, ib, 6, (uint64_t)&k);
    if (len) *len = l;
    if (cap) *cap = k;
    return (uint8_t *)(uintptr_t)p;
}
typedef void (*pair_fn)(Ctx *c, const char *key, uint64_t ibuf, void *ud);
/* walk an IMapView<String, IBuffer> through its IIterable<IKeyValuePair<String, IBuffer>> */
static int for_each_pair(Ctx *c, uint64_t map, pair_fn fn, void *ud)
{
    if (!map) return 0;
    uint64_t able = gqi(c, map, iid_iter_kvp_buf), it = 0;
    if (!able) { xr_log("[storage] map does not expose IIterable<IKeyValuePair<String,IBuffer>>\n"); return -1; }
    WCALL(c, able, 6, (uint64_t)&it);
    wguest_release(c, able);
    uint8_t has = 0;
    if (it) WCALL(c, it, 7, (uint64_t)&has);
    int n = 0;
    while (it && has) {
        uint64_t kv = 0, key = 0, val = 0;
        WCALL(c, it, 6, (uint64_t)&kv);
        if (kv) {
            WCALL(c, kv, 6, (uint64_t)&key);
            WCALL(c, kv, 7, (uint64_t)&val);
            char *k = hstring_to_utf8(key);
            fn(c, k, val, ud);
            free(k);
            hstring_release(key);
            wguest_release(c, val);
            wguest_release(c, kv);
            n++;
        }
        has = 0;
        WCALL(c, it, 8, (uint64_t)&has);
    }
    wguest_release(c, it);
    return n;
}
typedef void (*str_fn)(Ctx *c, const char *s, void *ud);
static void for_each_string(Ctx *c, uint64_t iterable, str_fn fn, void *ud)
{
    if (!iterable) return;
    uint64_t able = gqi(c, iterable, iid_iter_str), it = 0;
    if (!able) { xr_log("[storage] deletes do not expose IIterable<String>\n"); return; }
    WCALL(c, able, 6, (uint64_t)&it);
    wguest_release(c, able);
    uint8_t has = 0;
    if (it) WCALL(c, it, 7, (uint64_t)&has);
    while (it && has) {
        uint64_t h = 0;
        WCALL(c, it, 6, (uint64_t)&h);
        char *s = hstring_to_utf8(h);
        fn(c, s, ud);
        free(s);
        hstring_release(h);
        has = 0;
        WCALL(c, it, 8, (uint64_t)&has);
    }
    wguest_release(c, it);
}

/* ---------------------------------------------------------------- host paths */
static void esc(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in && o + 4 < cap; in++) {
        unsigned char ch = (unsigned char)*in;
        if (ch < 32 || strchr("\\/:*?\"<>|%", ch)) o += (size_t)snprintf(out + o, cap - o, "%%%02X", ch);
        else out[o++] = (char)ch;
    }
    out[o] = 0;
}
static void unesc(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in && o + 1 < cap; in++) {
        if (in[0] == '%' && in[1] && in[2]) { unsigned v; v = (unsigned)strtoul((char[]){in[1], in[2], 0}, 0, 16); out[o++] = (char)v; in += 2; }
        else out[o++] = *in;
    }
    out[o] = 0;
}
static void mkdirs(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; os_mkdir(tmp); *p = '/'; }
    os_mkdir(tmp);
}
static void space_dir(const char *space, char *out, size_t cap) { snprintf(out, cap, "%s/connectedstorage/%s", xr_data_dir, space); }
static void container_dir(const char *space, const char *cont, char *out, size_t cap)
{
    char e[512];
    esc(cont, e, sizeof e);
    snprintf(out, cap, "%s/connectedstorage/%s/%s", xr_data_dir, space, e);
}
static void rmtree(const char *dir)
{
    OsDir *d = os_dir_open(dir);
    if (d) {
        const char *n; int isdir; uint64_t sz;
        while (os_dir_next(d, &n, &isdir, &sz)) {
            if (!strcmp(n, ".") || !strcmp(n, "..")) continue;
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", dir, n);
            if (isdir) rmtree(p); else os_remove(p);
        }
        os_dir_close(d);
    }
    os_rmdir(dir);
}

/* ---------------------------------------------------------------- value-type vectors (BlobInfo, ContainerInfo2) */
typedef struct SVec {
    uint8_t *items;
    uint32_t n, esz;
    int hoff[2], nh;        /* offsets of HSTRING fields (duplicated on copy-out) */
} SVec;
typedef struct SIter { WObj *vec; uint32_t pos; } SIter;
static void svec_copy(SVec *v, uint32_t i, uint64_t out)
{
    uint8_t *e = v->items + (size_t)i * v->esz;
    memcpy(PTR(out), e, v->esz);
    for (int k = 0; k < v->nh; k++) {
        char *s = hstring_to_utf8(L64((uint64_t)e + v->hoff[k]));
        S64(out + v->hoff[k], hstring_from_utf8(s));
        free(s);
    }
}
M(SV_GetAt)
{
    SVec *v = wthis(c)->state;
    uint32_t i = (uint32_t)A2;
    if (i >= v->n) RET(0x8000000bu);
    svec_copy(v, i, A3);
    RET(S_OK_);
}
M(SV_get_Size) { SVec *v = wthis(c)->state; S32(A2, v->n); RET(S_OK_); }
M(SV_IndexOf) { S32(A3, 0); S8(A4, 0); RET(S_OK_); }
M(SV_GetMany)
{
    SVec *v = wthis(c)->state;
    uint32_t start = (uint32_t)A2, cap = (uint32_t)A3, k = 0;
    uint64_t out = A4, actual = ARG(5);
    for (uint32_t i = start; i < v->n && k < cap; i++, k++) svec_copy(v, i, out + (uint64_t)k * v->esz);
    S32(actual, k);
    RET(S_OK_);
}
static const WClass *siter_class_for(WObj *vec);
M(SV_First)
{
    WObj *vo = wthis(c);
    SIter *s = calloc(1, sizeof *s);
    s->vec = vo;
    wobj_addref(vo);
    WObj *it = wobj_new(siter_class_for(vo), s);
    S64(A2, wobj_default(it));
    RET(S_OK_);
}
M(SI_get_Current)
{
    SIter *s = wthis(c)->state;
    SVec *v = s->vec->state;
    if (s->pos >= v->n) RET(0x8000000bu);
    svec_copy(v, s->pos, A2);
    RET(S_OK_);
}
M(SI_get_HasCurrent) { SIter *s = wthis(c)->state; S8(A2, s->pos < ((SVec *)s->vec->state)->n); RET(S_OK_); }
M(SI_MoveNext) { SIter *s = wthis(c)->state; s->pos++; S8(A2, s->pos < ((SVec *)s->vec->state)->n); RET(S_OK_); }
M(SI_GetMany)
{
    SIter *s = wthis(c)->state;
    SVec *v = s->vec->state;
    uint32_t cap = (uint32_t)A2, k = 0;
    uint64_t out = A3, actual = A4;
    for (; s->pos < v->n && k < cap; s->pos++, k++) svec_copy(v, s->pos, out + (uint64_t)k * v->esz);
    S32(actual, k);
    RET(S_OK_);
}
static void svec_destroy(WObj *o)
{
    SVec *v = o->state;
    for (uint32_t i = 0; i < v->n; i++)
        for (int k = 0; k < v->nh; k++) hstring_release(L64((uint64_t)v->items + (size_t)i * v->esz + v->hoff[k]));
    free(v->items);
    free(v);
}
static void siter_destroy(WObj *o) { SIter *s = o->state; wobj_release(s->vec); free(s); }

#define WFC "Windows.Foundation.Collections."
#define SVEC_CLASSES(tag, T)                                                                                               \
    static const WImpl tag##_vimpls[] = {                                                                                  \
        {WFC "IVectorView<" T ">", "GetAt", SV_GetAt}, {WFC "IVectorView<" T ">", "get_Size", SV_get_Size},                \
        {WFC "IVectorView<" T ">", "IndexOf", SV_IndexOf}, {WFC "IVectorView<" T ">", "GetMany", SV_GetMany},              \
        {WFC "IIterable<" T ">", "First", SV_First}, {0}};                                                                 \
    static const char *const tag##_vifaces[] = {WFC "IVectorView<" T ">", WFC "IIterable<" T ">", 0};                      \
    static const WClass tag##_vcls = {"(vector " T ")", tag##_vimpls, tag##_vifaces, 0, svec_destroy};                    \
    static const WImpl tag##_iimpls[] = {                                                                                  \
        {WFC "IIterator<" T ">", "get_Current", SI_get_Current}, {WFC "IIterator<" T ">", "get_HasCurrent", SI_get_HasCurrent}, \
        {WFC "IIterator<" T ">", "MoveNext", SI_MoveNext}, {WFC "IIterator<" T ">", "GetMany", SI_GetMany}, {0}};          \
    static const char *const tag##_iifaces[] = {WFC "IIterator<" T ">", 0};                                                \
    static const WClass tag##_icls = {"(iterator " T ")", tag##_iimpls, tag##_iifaces, 0, siter_destroy};
SVEC_CLASSES(blob, "winrt.Windows.Xbox.Storage.BlobInfo")
SVEC_CLASSES(cinfo2, "winrt.Windows.Xbox.Storage.ContainerInfo2")
static const WClass *siter_class_for(WObj *vec) { return vec->cls == &blob_vcls ? &blob_icls : &cinfo2_icls; }

/* BlobInfo { HSTRING Name; UINT32 Size; } */
#define BLOBINFO_SIZE 16
/* ContainerInfo2 { HSTRING Name; UINT64 TotalSize; HSTRING DisplayName; DateTime LastModifiedTime; bool NeedsSync; } */
#define CINFO2_SIZE 40

/* ---------------------------------------------------------------- spaces, containers, queries */
typedef struct Space { char id[64]; } Space;
typedef struct Container { Space *space; char name[512]; WObj *space_obj; } Container;
typedef struct Query { Space *space; char dir[1024]; char prefix[512]; WObj *owner; } Query;

static const WClass space_cls, cont_cls, bquery_cls, cquery_cls;
static OsMutex space_lock;   /* initialized in hle_winrt_storage_init */
static WObj *space_get(const char *id)
{
    static WObj *spaces[8];
    static int n;
    os_mutex_lock(&space_lock);
    for (int i = 0; i < n; i++)
        if (!strcmp(((Space *)spaces[i]->state)->id, id)) { wobj_addref(spaces[i]); os_mutex_unlock(&space_lock); return spaces[i]; }
    Space *s = calloc(1, sizeof *s);
    snprintf(s->id, sizeof s->id, "%s", id);
    char d[1024];
    space_dir(id, d, sizeof d);
    mkdirs(d);
    WObj *o = wobj_new(&space_cls, s);
    wobj_addref(o);   /* cache reference */
    spaces[n++] = o;
    os_mutex_unlock(&space_lock);
    xr_log("[storage] connected storage space '%s' at %s\n", id, d);
    return o;
}
static uint64_t space_async(const char *id) { return winrt_async_new(wobj_default(space_get(id)), 0, 0); }
M(St_GetForUserDefaultScidAsync) { S64(A3, space_async("user")); RET(S_OK_); }
M(St_GetForUserAsync) { S64(A4, space_async("user")); RET(S_OK_); }
M(St_GetForMachineDefaultScidAsync) { S64(A2, space_async("machine")); RET(S_OK_); }
M(St_GetForMachineAsync) { S64(A3, space_async("machine")); RET(S_OK_); }

M(Sp_get_User) { S64(A2, winrt_signed_in_user()); RET(S_OK_); }
M(Sp_get_ServiceConfigurationId) { S64(A2, hstring_from_utf8("00000000-0000-0000-0000-000000000000")); RET(S_OK_); }
M(Sp_get_IsReadOnly) { S8(A2, 0); RET(S_OK_); }
M(Sp_CreateContainer)
{
    WObj *so = wthis(c);
    uint64_t out = A3;
    char *name = hstring_to_utf8(A2);
    Container *k = calloc(1, sizeof *k);
    k->space = so->state;
    k->space_obj = so;
    wobj_addref(so);
    snprintf(k->name, sizeof k->name, "%s", name);
    free(name);
    if (xr_trace) xr_log("[storage] CreateContainer %s/%s\n", k->space->id, k->name);
    S64(out, wobj_default(wobj_new(&cont_cls, k)));
    RET(S_OK_);
}
M(Sp_DeleteContainerAsync)
{
    Space *s = wthis(c)->state;
    uint64_t out = A3;
    char *name = hstring_to_utf8(A2), d[1024];
    container_dir(s->id, name, d, sizeof d);
    xr_log("[storage] DeleteContainer %s/%s\n", s->id, name);
    free(name);
    rmtree(d);
    S64(out, winrt_async_action(0));
    RET(S_OK_);
}
static uint64_t query_new(const WClass *cls, Space *s, const char *dir, uint64_t prefix_h, WObj *owner)
{
    Query *q = calloc(1, sizeof *q);
    q->space = s;
    snprintf(q->dir, sizeof q->dir, "%s", dir);
    char *p = hstring_to_utf8(prefix_h);
    snprintf(q->prefix, sizeof q->prefix, "%s", p);
    free(p);
    q->owner = owner;
    wobj_addref(owner);
    return wobj_default(wobj_new(cls, q));
}
M(Sp_CreateContainerInfoQuery)
{
    Space *s = wthis(c)->state;
    char d[1024];
    space_dir(s->id, d, sizeof d);
    S64(A3, query_new(&cquery_cls, s, d, A2, wthis(c)));
    RET(S_OK_);
}
M(Sp_GetRemainingBytesInQuotaAsync) { S64(A2, winrt_async_value(256ull << 20, 8, 0)); RET(S_OK_); }
static void space_destroy(WObj *o) { free(o->state); }

/* container */
M(Ct_get_Name) { Container *k = wthis(c)->state; S64(A2, hstring_from_utf8(k->name)); RET(S_OK_); }
M(Ct_get_OwningSpace)
{
    Container *k = wthis(c)->state;
    wobj_addref(k->space_obj);
    S64(A2, wobj_default(k->space_obj));
    RET(S_OK_);
}
typedef struct WriteCtx { char dir[1024]; int nwritten; uint64_t bytes; uint32_t hr; } WriteCtx;
static void write_blob(Ctx *c, const char *key, uint64_t ib, void *ud)
{
    WriteCtx *w = ud;
    uint32_t len = 0;
    uint8_t *data = gbuf(c, ib, &len, 0);
    char e[512], path[1600], tmp[1700];
    esc(key, e, sizeof e);
    snprintf(path, sizeof path, "%s/%s", w->dir, e);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    OsFile *f = os_file_open(tmp, 1, 1, 1);
    if (!f || (len && (!data || os_file_write(f, data, len) != (int64_t)len))) {
        xr_log("[storage] write %s failed\n", path);
        if (f) os_file_close(f);
        w->hr = E_FAIL_;
        return;
    }
    os_file_close(f);
    os_remove(path);
    os_rename(tmp, path);
    w->nwritten++;
    w->bytes += len;
}
static void delete_blob(Ctx *c, const char *name, void *ud)
{
    (void)c;
    WriteCtx *w = ud;
    char e[512], path[1600];
    esc(name, e, sizeof e);
    snprintf(path, sizeof path, "%s/%s", w->dir, e);
    os_remove(path);
}
static uint32_t submit(Ctx *c, Container *k, uint64_t updates, uint64_t deletes, uint64_t display_h)
{
    WriteCtx w = {0};
    container_dir(k->space->id, k->name, w.dir, sizeof w.dir);
    mkdirs(w.dir);
    if (for_each_pair(c, updates, write_blob, &w) < 0) w.hr = E_INVALIDARG_;
    for_each_string(c, deletes, delete_blob, &w);
    if (display_h) {
        char *dn = hstring_to_utf8(display_h), path[1100];
        snprintf(path, sizeof path, "%s/.displayname", w.dir);
        OsFile *f = os_file_open(path, 1, 1, 1);
        if (f) { os_file_write(f, dn, strlen(dn)); os_file_close(f); }
        free(dn);
    }
    xr_log("[storage] SubmitUpdates %s/%s: %d blobs, %llu bytes -> %08x\n", k->space->id, k->name, w.nwritten,
           (unsigned long long)w.bytes, w.hr);
    return w.hr;
}
M(Ct_SubmitUpdatesAsync)
{
    uint64_t upd = A2, del = A3, out = A4;
    S64(out, winrt_async_action(submit(c, wthis(c)->state, upd, del, 0)));
    RET(S_OK_);
}
M(Ct_SubmitUpdatesAndDisplayNameAsync)
{
    uint64_t upd = A2, del = A3, dn = A4, out = ARG(5);
    S64(out, winrt_async_action(submit(c, wthis(c)->state, upd, del, dn)));
    RET(S_OK_);
}
typedef struct ReadCtx { char dir[1024]; int nread; uint32_t hr; } ReadCtx;
static void read_blob(Ctx *c, const char *key, uint64_t ib, void *ud)
{
    ReadCtx *r = ud;
    char e[512], path[1600];
    esc(key, e, sizeof e);
    snprintf(path, sizeof path, "%s/%s", r->dir, e);
    uint32_t cap = 0;
    uint8_t *data = gbuf(c, ib, 0, &cap);
    OsFile *f = os_file_open(path, 0, 0, 0);
    if (!f) { xr_log("[storage] read %s: not found\n", path); r->hr = E_NOTFOUND_; return; }
    int64_t sz = os_file_size(f);
    if (!data || sz > cap) {
        xr_log("[storage] read %s: %lld bytes do not fit buffer capacity %u\n", path, (long long)sz, cap);
        os_file_close(f);
        r->hr = E_INVALIDARG_;
        return;
    }
    int64_t got = os_file_read(f, data, (uint64_t)sz);
    os_file_close(f);
    WCALL(c, ib, 8, (uint64_t)(got < 0 ? 0 : got));   /* put_Length */
    r->nread++;
}
M(Ct_ReadAsync)
{
    Container *k = wthis(c)->state;
    uint64_t blobs = A2, out = A3;
    ReadCtx r = {0};
    container_dir(k->space->id, k->name, r.dir, sizeof r.dir);
    if (for_each_pair(c, blobs, read_blob, &r) < 0) r.hr = E_INVALIDARG_;
    xr_log("[storage] Read %s/%s: %d blobs -> %08x\n", k->space->id, k->name, r.nread, r.hr);
    S64(out, winrt_async_action(r.hr));
    RET(S_OK_);
}
M(Ct_CreateBlobInfoQuery)
{
    Container *k = wthis(c)->state;
    char d[1024];
    container_dir(k->space->id, k->name, d, sizeof d);
    S64(A3, query_new(&bquery_cls, k->space, d, A2, wthis(c)));
    RET(S_OK_);
}
static void cont_destroy(WObj *o) { Container *k = o->state; wobj_release(k->space_obj); free(k); }

/* queries: list the directory now (results are a snapshot, like the real API) */
static WObj *list_blobs(Query *q, uint32_t start, uint32_t count)
{
    SVec *v = calloc(1, sizeof *v);
    v->esz = BLOBINFO_SIZE; v->hoff[0] = 0; v->nh = 1;
    OsDir *d = os_dir_open(q->dir);
    uint32_t idx = 0, cap = 0;
    if (d) {
        const char *n; int isdir; uint64_t sz;
        while (os_dir_next(d, &n, &isdir, &sz)) {
            if (isdir || n[0] == '.' || strstr(n, ".tmp")) continue;
            char name[512];
            unesc(n, name, sizeof name);
            if (strncmp(name, q->prefix, strlen(q->prefix))) continue;
            if (idx++ < start || v->n >= count) continue;
            if (v->n == cap) { cap = cap ? cap * 2 : 16; v->items = realloc(v->items, (size_t)cap * v->esz); }
            uint8_t *e = v->items + (size_t)v->n++ * v->esz;
            memset(e, 0, v->esz);
            S64((uint64_t)e, hstring_from_utf8(name));
            S32((uint64_t)e + 8, (uint32_t)sz);
        }
        os_dir_close(d);
    }
    return wobj_new(&blob_vcls, v);
}
static WObj *list_containers(Query *q, uint32_t start, uint32_t count)
{
    SVec *v = calloc(1, sizeof *v);
    v->esz = CINFO2_SIZE; v->hoff[0] = 0; v->hoff[1] = 16; v->nh = 2;
    OsDir *d = os_dir_open(q->dir);
    uint32_t idx = 0, cap = 0;
    if (d) {
        const char *n; int isdir; uint64_t sz;
        while (os_dir_next(d, &n, &isdir, &sz)) {
            if (!isdir || n[0] == '.') continue;
            char name[512], cdir[1600];
            unesc(n, name, sizeof name);
            if (strncmp(name, q->prefix, strlen(q->prefix))) continue;
            if (idx++ < start || v->n >= count) continue;
            snprintf(cdir, sizeof cdir, "%s/%s", q->dir, n);
            uint64_t total = 0, mtime = 0;
            char dname[512] = "";
            OsDir *cd = os_dir_open(cdir);
            if (cd) {
                const char *bn; int bd; uint64_t bs;
                while (os_dir_next(cd, &bn, &bd, &bs)) {
                    if (bd) continue;
                    char bp[1800];
                    snprintf(bp, sizeof bp, "%s/%s", cdir, bn);
                    uint64_t s2, mt = 0;
                    os_stat(bp, &s2, &mt);
                    if (mt > mtime) mtime = mt;
                    if (!strcmp(bn, ".displayname")) {
                        OsFile *f = os_file_open(bp, 0, 0, 0);
                        if (f) { int64_t g = os_file_read(f, dname, sizeof dname - 1); dname[g > 0 ? g : 0] = 0; os_file_close(f); }
                    } else if (bn[0] != '.') total += bs;
                }
                os_dir_close(cd);
            }
            if (v->n == cap) { cap = cap ? cap * 2 : 16; v->items = realloc(v->items, (size_t)cap * v->esz); }
            uint8_t *e = v->items + (size_t)v->n++ * v->esz;
            memset(e, 0, v->esz);
            S64((uint64_t)e, hstring_from_utf8(name));
            S64((uint64_t)e + 8, total);
            S64((uint64_t)e + 16, hstring_from_utf8(dname));
            S64((uint64_t)e + 24, mtime);
            S8((uint64_t)e + 32, 0);
        }
        os_dir_close(d);
    }
    return wobj_new(&cinfo2_vcls, v);
}
static uint32_t count_vec(WObj *o) { uint32_t n = ((SVec *)o->state)->n; wobj_release(o); return n; }
M(BQ_GetBlobInfoAsync) { uint64_t out = A4; S64(out, winrt_async_new(wobj_default(list_blobs(wthis(c)->state, (uint32_t)A2, (uint32_t)A3)), 0, 0)); RET(S_OK_); }
M(BQ_GetBlobInfoAsyncDefault) { S64(A2, winrt_async_new(wobj_default(list_blobs(wthis(c)->state, 0, ~0u)), 0, 0)); RET(S_OK_); }
M(BQ_GetItemCountAsync) { S64(A2, winrt_async_value(count_vec(list_blobs(wthis(c)->state, 0, ~0u)), 4, 0)); RET(S_OK_); }
M(CQ_GetContainerInfo2Async) { uint64_t out = A4; S64(out, winrt_async_new(wobj_default(list_containers(wthis(c)->state, (uint32_t)A2, (uint32_t)A3)), 0, 0)); RET(S_OK_); }
M(CQ_GetContainerInfo2AsyncDefault) { S64(A2, winrt_async_new(wobj_default(list_containers(wthis(c)->state, 0, ~0u)), 0, 0)); RET(S_OK_); }
M(CQ_GetItemCountAsync) { S64(A2, winrt_async_value(count_vec(list_containers(wthis(c)->state, 0, ~0u)), 4, 0)); RET(S_OK_); }
static void query_destroy(WObj *o) { Query *q = o->state; wobj_release(q->owner); free(q); }

#define WXS "Windows.Xbox.Storage."
static const WImpl space_impls[] = {
    {WXS "IConnectedStorageSpaceStatics", "GetForUserDefaultScidAsync", St_GetForUserDefaultScidAsync},
    {WXS "IConnectedStorageSpaceStatics", "GetForUserAsync", St_GetForUserAsync},
    {WXS "IConnectedStorageSpaceStatics", "GetForMachineDefaultScidAsync", St_GetForMachineDefaultScidAsync},
    {WXS "IConnectedStorageSpaceStatics", "GetForMachineAsync", St_GetForMachineAsync},
    {WXS "IConnectedStorageSpaceStatics2", "GetSyncOnDemandForUserDefaultScidAsync", St_GetForUserDefaultScidAsync},
    {WXS "IConnectedStorageSpaceStatics2", "GetSyncOnDemandForUserAsync", St_GetForUserAsync},
    {WXS "IConnectedStorageSpace", "get_User", Sp_get_User},
    {WXS "IConnectedStorageSpace", "get_ServiceConfigurationId", Sp_get_ServiceConfigurationId},
    {WXS "IConnectedStorageSpace", "get_IsReadOnly", Sp_get_IsReadOnly},
    {WXS "IConnectedStorageSpace", "CreateContainer", Sp_CreateContainer},
    {WXS "IConnectedStorageSpace", "DeleteContainerAsync", Sp_DeleteContainerAsync},
    {WXS "IConnectedStorageSpace", "CreateContainerInfoQuery", Sp_CreateContainerInfoQuery},
    {WXS "IConnectedStorageSpace", "GetRemainingBytesInQuotaAsync", Sp_GetRemainingBytesInQuotaAsync},
    {WXS "IConnectedStorageSpace2", "GetRemainingBytesInQuota64Async", Sp_GetRemainingBytesInQuotaAsync},
    {0}};
static const char *const space_ifaces[] = {WXS "IConnectedStorageSpace", WXS "IConnectedStorageSpace2", 0};
/* the factory object (state 0) answers the statics; instances carry a Space */
static const WClass space_cls = {"Windows.Xbox.Storage.ConnectedStorageSpace", space_impls, space_ifaces, 1, space_destroy};

static const WImpl cont_impls[] = {
    {WXS "IConnectedStorageContainer", "get_Name", Ct_get_Name},
    {WXS "IConnectedStorageContainer", "get_OwningSpace", Ct_get_OwningSpace},
    {WXS "IConnectedStorageContainer", "SubmitUpdatesAsync", Ct_SubmitUpdatesAsync},
    {WXS "IConnectedStorageContainer", "ReadAsync", Ct_ReadAsync},
    {WXS "IConnectedStorageContainer2", "SubmitUpdatesAndDisplayNameAsync", Ct_SubmitUpdatesAndDisplayNameAsync},
    {WXS "IConnectedStorageContainer2", "CreateBlobInfoQuery", Ct_CreateBlobInfoQuery},
    {0}};
static const char *const cont_ifaces[] = {WXS "IConnectedStorageContainer", WXS "IConnectedStorageContainer2", 0};
static const WClass cont_cls = {"Windows.Xbox.Storage.ConnectedStorageContainer", cont_impls, cont_ifaces, 1, cont_destroy};

static const WImpl bquery_impls[] = {
    {WXS "IBlobInfoQueryResult", "GetBlobInfoAsync", BQ_GetBlobInfoAsync},
    {WXS "IBlobInfoQueryResult", "GetBlobInfoAsyncDefaultStartAndCount", BQ_GetBlobInfoAsyncDefault},
    {WXS "IBlobInfoQueryResult", "GetItemCountAsync", BQ_GetItemCountAsync},
    {0}};
static const char *const bquery_ifaces[] = {WXS "IBlobInfoQueryResult", 0};
static const WClass bquery_cls = {"Windows.Xbox.Storage.BlobInfoQueryResult", bquery_impls, bquery_ifaces, 1, query_destroy};

static const WImpl cquery_impls[] = {
    {WXS "IContainerInfo2QueryResult", "GetContainerInfo2Async", CQ_GetContainerInfo2Async},
    {WXS "IContainerInfo2QueryResult", "GetContainerInfo2AsyncDefaultStartAndCount", CQ_GetContainerInfo2AsyncDefault},
    {WXS "IContainerInfoQueryResult", "GetItemCountAsync", CQ_GetItemCountAsync},
    {0}};
static const char *const cquery_ifaces[] = {WXS "IContainerInfoQueryResult", WXS "IContainerInfo2QueryResult", 0};
static const WClass cquery_cls = {"Windows.Xbox.Storage.ContainerInfoQueryResult", cquery_impls, cquery_ifaces, 1, query_destroy};

/* ---------------------------------------------------------------- downloadable content: none installed */
/* FindPackages returns IIterable<IDownloadableContentPackage>; an empty one is
 * a plain COM-shaped object (QI answers itself) so no element IID is needed */
typedef struct EmptyColl { const xr_fn *vtbl; int32_t refs; } EmptyColl;
static const xr_fn empty_iter_vtbl[], empty_able_vtbl[], empty_view_vtbl[];
static uint64_t empty_new(const xr_fn *vt);
static const xr_fn empty_view_vtbl[];
/* QI: IIterable<T> gets an iterable face, everything else (IVectorView<T>, IUnknown, ...) the object itself */
M(EC_QI)
{
    uint64_t self = A1, iid = A2, out = A3;
    EmptyColl *e = (EmptyColl *)(uintptr_t)self;
    const WIfaceMeta *m = winrt_meta_by_iid(PTR(iid));
    if (m && strstr(m->name, ".IIterable<") && e->vtbl != empty_able_vtbl) { S64(out, empty_new(empty_able_vtbl)); RET(S_OK_); }
    e->refs++;
    S64(out, self);
    RET(S_OK_);
}
M(EC_AddRef) { RET(++((EmptyColl *)(uintptr_t)A1)->refs); }
M(EC_Release)
{
    EmptyColl *e = (EmptyColl *)(uintptr_t)A1;
    int32_t refs = --e->refs;
    if (!refs) free(e);
    RET(refs);
}
M(EC_GetIids) { S32(A2, 0); S64(A3, 0); RET(S_OK_); }
M(EC_GetRuntimeClassName) { S64(A2, 0); RET(S_OK_); }
M(EC_GetTrustLevel) { S32(A2, 0); RET(S_OK_); }
static uint64_t empty_new(const xr_fn *vt) { EmptyColl *e = calloc(1, sizeof *e); e->vtbl = vt; e->refs = 1; return (uint64_t)e; }
M(EC_First) { S64(A2, empty_new(empty_iter_vtbl)); RET(S_OK_); }
M(EI_get_Current) { S64(A2, 0); RET(0x8000000bu); }   /* E_BOUNDS */
M(EI_false) { S8(A2, 0); RET(S_OK_); }
M(EI_GetMany) { S32(A4, 0); RET(S_OK_); }
M(EV_GetAt) { S64(A3, 0); RET(0x8000000bu); }
M(EV_get_Size) { S32(A2, 0); RET(S_OK_); }
M(EV_IndexOf) { S32(A3, 0); S8(A4, 0); RET(S_OK_); }
M(EV_GetMany) { S32(ARG(5), 0); RET(S_OK_); }
static const xr_fn empty_view_vtbl[] = {EC_QI, EC_AddRef, EC_Release, EC_GetIids, EC_GetRuntimeClassName, EC_GetTrustLevel,
                                        EV_GetAt, EV_get_Size, EV_IndexOf, EV_GetMany};
static const xr_fn empty_able_vtbl[] = {EC_QI, EC_AddRef, EC_Release, EC_GetIids, EC_GetRuntimeClassName, EC_GetTrustLevel, EC_First};
static const xr_fn empty_iter_vtbl[] = {EC_QI, EC_AddRef, EC_Release, EC_GetIids, EC_GetRuntimeClassName, EC_GetTrustLevel,
                                        EI_get_Current, EI_false, EI_false, EI_GetMany};
M(Dlc_FindPackages) { S64(A3, empty_new(empty_view_vtbl)); RET(S_OK_); }   /* IVectorView<IDownloadableContentPackage> */   /* (scope, out) */
static const WImpl dlc_impls[] = {{"Windows.Xbox.Management.Deployment.IDownloadableContentPackageManager", "FindPackages", Dlc_FindPackages}, {0}};
static const WClass dlc_cls = {"Windows.Xbox.Management.Deployment.DownloadableContentPackageManager", dlc_impls, 0, 1, 0};

/* Game chat: no remote players, so the chat user list is empty (the player list screen asks for it) */
M(Chat_GetChatUsers) { S64(A2, empty_new(empty_view_vtbl)); RET(S_OK_); }   /* IVectorView<ChatUser> */
static const WImpl chat_impls[] = {{"Microsoft.Xbox.GameChat.__IChatManagerPublicNonVirtuals", "GetChatUsers", Chat_GetChatUsers}, {0}};
static const WClass chat_cls = {"Microsoft.Xbox.GameChat.ChatManager", chat_impls, 0, 1, 0};

void hle_winrt_storage_init(void)
{
    os_mutex_init(&space_lock);
    winrt_piid("pinterface({faa585ea-6214-4217-afda-7f46de5869b3};pinterface({02b51929-c1c4-4a7e-8940-0312b5c18500};string;"
               "{905a0fe0-bc53-11df-8c49-001e4fc686da}))", iid_iter_kvp_buf);
    winrt_piid("pinterface({faa585ea-6214-4217-afda-7f46de5869b3};string)", iid_iter_str);
    winrt_register_class(&buf_cls);
    winrt_register_class(&space_cls);
    winrt_register_class(&dlc_cls);
    winrt_register_class(&chat_cls);
}
