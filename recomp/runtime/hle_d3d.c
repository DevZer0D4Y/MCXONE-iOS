/* D3D11.x COM object framework, device creation and logged stubs. */
#include "d3d.h"
#include "winrt.h"

const DIfaceMeta *d3d_meta_by_name(const char *name)
{
    for (const DIfaceMeta *m = d3d_meta; m->name; m++)
        if (!strcmp(m->name, name)) return m;
    return 0;
}

/* ---------------------------------------------------------------- IUnknown */
static void d_QueryInterface(Ctx *c)
{
    DObj *o = dthis(c);
    const uint8_t *iid = PTR(A2);
    uint64_t out = A3;
    static const uint8_t unk[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
    int ok = !memcmp(iid, unk, 16);
    for (const char *const *n = o->cls->chain; !ok && *n; n++)
        for (const DIfaceMeta *m = d3d_meta; m->name; m++)
            if (m->has_iid && !strcmp(m->name, *n) && !memcmp(m->iid, iid, 16)) { ok = 1; break; }
    extern int d3d_query_extra(DObj *o, const uint8_t *iid, uint64_t *out);
    if (!ok && d3d_query_extra(o, iid, (uint64_t *)PTR(out))) RET(S_OK_);
    if (!ok) {
        char g[48];
        winrt_iid_str(iid, g);
        const char *nm = "?";
        for (const DIfaceMeta *m = d3d_meta; m->name; m++) if (m->has_iid && !memcmp(m->iid, iid, 16)) nm = m->name;
        xr_log("[d3d] %s: QueryInterface {%s} (%s) -> E_NOINTERFACE\n", o->cls->name, g, nm);
        S64(out, 0);
        RET(E_NOINTERFACE_);
    }
    dobj_addref(o);
    S64(out, d3d_context_guest(o));
    RET(S_OK_);
}
static void d_AddRef(Ctx *c) { DObj *o = dthis(c); RET(__atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST)); }
static void d_Release(Ctx *c)
{
    DObj *o = dthis(c);
    uint32_t r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (!r) {
        if (o->cls->destroy) o->cls->destroy(o);
        /* objects are not freed: title code may still touch the refcount inline */
    }
    RET(r);
}
void dobj_addref(DObj *o) { __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST); }
void dobj_release(DObj *o)
{
    if (!__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) && o->cls->destroy) o->cls->destroy(o);
}

/* ---------------------------------------------------------------- logged stubs */
typedef struct DSeen { const void *k; int slot; struct DSeen *next; } DSeen;
static DSeen *dseen;
static OsMutex dseen_lock;
static void d_stub(Ctx *c, int slot)
{
    DObj *o = dthis(c);
    const DIfaceMeta *m = d3d_meta_by_name(o->cls->chain[0]);
    const char *mn = (m && slot < m->nslots && m->slots[slot]) ? m->slots[slot] : "?";
    int first = 1;
    os_mutex_lock(&dseen_lock);
    for (DSeen *s = dseen; s; s = s->next) if (s->k == o->cls && s->slot == slot) first = 0;
    if (first) { DSeen *s = malloc(sizeof *s); s->k = o->cls; s->slot = slot; s->next = dseen; dseen = s; }
    os_mutex_unlock(&dseen_lock);
    if (first || xr_trace) xr_log("[d3d] stub %s::%s (slot %d)\n", o->cls->name, mn, slot);
    RET(0);
}
#define DS(n) static void ds_##n(Ctx *c) { d_stub(c, (n) - 100); }
#define DS10(p) DS(p##0) DS(p##1) DS(p##2) DS(p##3) DS(p##4) DS(p##5) DS(p##6) DS(p##7) DS(p##8) DS(p##9)
#define DS100(p) DS10(p##0) DS10(p##1) DS10(p##2) DS10(p##3) DS10(p##4) DS10(p##5) DS10(p##6) DS10(p##7) DS10(p##8) DS10(p##9)
DS100(1) DS100(2) DS100(3)
#define DP(n) ds_##n,
#define DP10(p) DP(p##0) DP(p##1) DP(p##2) DP(p##3) DP(p##4) DP(p##5) DP(p##6) DP(p##7) DP(p##8) DP(p##9)
#define DP100(p) DP10(p##0) DP10(p##1) DP10(p##2) DP10(p##3) DP10(p##4) DP10(p##5) DP10(p##6) DP10(p##7) DP10(p##8) DP10(p##9)
static void (*const dstubs_raw[])(Ctx *) = {DP100(1) DP100(2) DP100(3)};
/* stub ds_N reports slot N-100 */
static void d_stub_fix(void) {}

#define DMAX_SLOTS 300
typedef struct DVt { const DClass *cls; xr_fn *vt; struct DVt *next; } DVt;
static DVt *dvts;
static OsMutex dvt_lock;
static xr_fn *dvtable(const DClass *cls)
{
    os_mutex_lock(&dvt_lock);
    for (DVt *v = dvts; v; v = v->next) if (v->cls == cls) { os_mutex_unlock(&dvt_lock); return v->vt; }
    xr_fn *vt = calloc(DMAX_SLOTS, sizeof(xr_fn));
    for (int s = 0; s < DMAX_SLOTS; s++) vt[s] = dstubs_raw[s];
    vt[0] = d_QueryInterface; vt[1] = d_AddRef; vt[2] = d_Release;
    const DIfaceMeta *m = d3d_meta_by_name(cls->chain[0]);
    if (!m) xr_fatal(0, "no D3D metadata for %s", cls->chain[0]);
    for (const DImpl *im = cls->impls; im && im->method; im++) {
        int found = 0;
        for (int s = 3; s < m->nslots; s++)
            if (m->slots[s] && !strcmp(m->slots[s], im->method)) { vt[s] = im->fn; found = 1; }
        if (!found) xr_fatal(0, "D3D method %s not in %s", im->method, cls->chain[0]);
    }
    DVt *v = malloc(sizeof *v);
    v->cls = cls; v->vt = vt; v->next = dvts; dvts = v;
    os_mutex_unlock(&dvt_lock);
    return vt;
}

DObj *dobj_new(const DClass *cls, uint64_t device)
{
    DObj *o = calloc(1, sizeof *o);
    o->vtbl = dvtable(cls);
    o->refs = 1;
    o->device = device;
    o->cls = cls;
    return o;
}
uint64_t dobj_ptr(DObj *o) { return (uint64_t)o; }

void d3d_stubs_init(void)
{
    (void)d_stub_fix;
    os_mutex_init(&dseen_lock);
    os_mutex_init(&dvt_lock);
}
