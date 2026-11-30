/* WinRT object model: interface tables, QueryInterface, reference counting,
 * and generic logged stubs for interface methods without an implementation. */
#include "winrt.h"

static const uint8_t IID_IUnknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
static const uint8_t IID_IInspectable[16] = {0xe0, 0xe2, 0x86, 0xaf, 0x2d, 0xb1, 0x6a, 0x4c, 0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90};
static const uint8_t IID_IAgileObject[16] = {0x94, 0x2b, 0xea, 0x94, 0xcc, 0xe9, 0xe0, 0x49, 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90};
static const uint8_t IID_IActivationFactory[16] = {0x35, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};

static const WMethod m_IActivationFactory[] = {{6, "ActivateInstance", 1, 8}, {0}};
static const WIfaceMeta meta_IActivationFactory = {"Windows.Foundation.IActivationFactory", {0x35, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46}, 1, 7, m_IActivationFactory};
static const WMethod m_none[] = {{0}};
static const WIfaceMeta meta_IInspectable = {"Windows.Foundation.IInspectable", {0}, 1, 6, m_none};

void winrt_iid_str(const uint8_t *g, char *buf)
{
    sprintf(buf, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", L32((uint64_t)g), L16((uint64_t)g + 4), L16((uint64_t)g + 6),
            g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

const WIfaceMeta *winrt_dyn_lookup_iid(const uint8_t *iid);
const WIfaceMeta *winrt_dyn_lookup_name(const char *n);
const WIfaceMeta *winrt_meta_by_iid(const uint8_t *iid)
{
    if (!memcmp(iid, IID_IActivationFactory, 16)) return &meta_IActivationFactory;
    const WIfaceMeta *d = winrt_dyn_lookup_iid(iid);
    if (d) return d;
    for (unsigned i = 0; i < winrt_meta_count; i++)
        if (winrt_meta[i].has_iid && !memcmp(winrt_meta[i].iid, iid, 16)) return &winrt_meta[i];
    return 0;
}
const WIfaceMeta *winrt_meta_by_name(const char *name)
{
    if (!strcmp(name, meta_IActivationFactory.name)) return &meta_IActivationFactory;
    const WIfaceMeta *d = winrt_dyn_lookup_name(name);
    if (d) return d;
    extern const WIfaceMeta *winrt_async_meta(int progress);
    if (!strcmp(name, "(IAsyncOperation<T>)")) return winrt_async_meta(0);
    if (!strcmp(name, "(IAsyncOperationWithProgress<T,P>)")) return winrt_async_meta(1);
    for (unsigned i = 0; i < winrt_meta_count; i++)
        if (!strcmp(winrt_meta[i].name, name)) return &winrt_meta[i];
    return 0;
}

/* ---------------------------------------------------------------- IUnknown / IInspectable */
static void m_QueryInterface(Ctx *c);
static void m_AddRef(Ctx *c) { WObj *o = wthis(c); RET(__atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST)); }
static void m_Release(Ctx *c)
{
    WObj *o = wthis(c);
    int32_t r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (!r) {
        if (o->cls->destroy) o->cls->destroy(o);
        free(o);
    }
    RET(r);
}
static void m_GetIids(Ctx *c)
{
    WObj *o = wthis(c);
    uint64_t cnt = A2, out = A3;
    uint8_t *arr = malloc(16 * (size_t)(o->niface ? o->niface : 1));
    for (int i = 0; i < o->niface; i++) memcpy(arr + 16 * i, o->ifaces[i].meta->iid, 16);
    S32(cnt, (uint32_t)o->niface);
    S64(out, (uint64_t)arr);
    RET(S_OK_);
}
static void m_GetRuntimeClassName(Ctx *c) { WObj *o = wthis(c); S64(A2, hstring_from_utf8(o->cls->name)); RET(S_OK_); }
static void m_GetTrustLevel(Ctx *c) { S32(A2, 0); RET(S_OK_); }

/* ---------------------------------------------------------------- generic stubs */
static const WMethod *method_at(const WIfaceMeta *m, int slot)
{
    for (const WMethod *w = m->methods; w && w->name; w++)
        if (w->slot == slot) return w;
    return 0;
}
static uint64_t arg_n(Ctx *c, int n) /* 1-based, including this */
{
    switch (n) { case 1: return A1; case 2: return A2; case 3: return A3; case 4: return A4; default: return ARG(n); }
}
typedef struct Seen { const void *k; int slot; struct Seen *next; } Seen;
static Seen *seen;
static OsMutex seen_lock;
static void generic_stub(Ctx *c, int slot)
{
    WIface *wi = (WIface *)(uintptr_t)c->r[1];
    const WMethod *w = method_at(wi->meta, slot);
    int first = 1;
    os_mutex_lock(&seen_lock);
    for (Seen *s = seen; s; s = s->next) if (s->k == wi->meta && s->slot == slot) first = 0;
    if (first) { Seen *s = malloc(sizeof *s); s->k = wi->meta; s->slot = slot; s->next = seen; seen = s; }
    os_mutex_unlock(&seen_lock);
    if (first || xr_trace)
        xr_log("[winrt] stub %s.%s slot %d (class %s)\n", wi->meta->name, w ? w->name : "?", slot, wi->obj->cls->name);
    if (w && w->nargs > 0 && w->out_size > 0) {
        uint64_t p = arg_n(c, w->nargs + 1);
        if (p > 0x10000) {
            memset(PTR(p), 0, (size_t)(w->out_size > 64 ? 64 : w->out_size));
            if (w->out_iface && !strncmp(w->out_iface, "async", 5)) {
                const char *res = strchr(w->out_iface, ':') + 1;
                /* Xbox Live is offline: service calls fail like they do on a console without network */
                int live = !strncmp(wi->meta->name, "Microsoft.Xbox.Services.", 24);
                uint64_t result = res[0] && !live ? winrt_stub_object(res) : 0;
                int prog = w->out_iface[5] == 'p', act = w->out_iface[5] == 'a' || w->out_iface[6] == 'a';
                uint64_t winrt_async_action_p(uint32_t hr, int progress);
                uint64_t op = act ? winrt_async_action_p(live ? 0x80072ee7u : 0, prog) : winrt_async_new(result, live ? 0x80072ee7u : 0, prog);
                S64(p, op);
            } else if (w->out_iface && w->out_iface[0]) S64(p, winrt_stub_object(w->out_iface));
        }
    }
    RET(S_OK_);
}
#define GS(n) static void gs_##n(Ctx *c) { generic_stub(c, n); }
#define GS10(p) GS(p##0) GS(p##1) GS(p##2) GS(p##3) GS(p##4) GS(p##5) GS(p##6) GS(p##7) GS(p##8) GS(p##9)
GS10() GS10(1) GS10(2) GS10(3) GS10(4) GS10(5) GS10(6) GS10(7) GS10(8)
GS(90) GS(91) GS(92) GS(93) GS(94) GS(95)
#define GP(n) gs_##n,
#define GP10(p) GP(p##0) GP(p##1) GP(p##2) GP(p##3) GP(p##4) GP(p##5) GP(p##6) GP(p##7) GP(p##8) GP(p##9)
static const xr_fn gstubs[WMAX_SLOTS] = {GP10() GP10(1) GP10(2) GP10(3) GP10(4) GP10(5) GP10(6) GP10(7) GP10(8) GP(90) GP(91) GP(92) GP(93) GP(94) GP(95)};

/* IActivationFactory.ActivateInstance for classes without an implementation:
 * a logged-stub instance exposing the class's default interface */
static void m_ActivateInstance_stub(Ctx *c)
{
    WObj *f = wthis(c);
    uint64_t out = A2;
    xr_log("[winrt] stub activation of %s\n", f->cls->name);
    S64(out, winrt_stub_instance(f->cls->name));
    RET(S_OK_);
}

const char *winrt_default_iface(const char *cls)
{
    for (const WClassDefault *d = winrt_class_defaults; d->cls; d++)
        if (!strcmp(d->cls, cls)) return d->iface;
    return 0;
}

/* vtables are cached per (class, interface) */
typedef struct VtCache { const WClass *cls; const WIfaceMeta *m; xr_fn *vt; struct VtCache *next; } VtCache;
static VtCache *vtcache;
static OsMutex vt_lock;
static xr_fn *vtable_for(const WClass *cls, const WIfaceMeta *m)
{
    os_mutex_lock(&vt_lock);
    for (VtCache *v = vtcache; v; v = v->next)
        if (v->cls == cls && v->m == m) { os_mutex_unlock(&vt_lock); return v->vt; }
    /* each vtable on its own page, made read-only once built: a stray guest
     * write into one faults at the writer instead of corrupting every object */
    xr_fn *vt = os_vm_reserve(4096, 0);
    os_vm_commit(vt, 4096);
    vt[0] = m_QueryInterface; vt[1] = m_AddRef; vt[2] = m_Release;
    vt[3] = m_GetIids; vt[4] = m_GetRuntimeClassName; vt[5] = m_GetTrustLevel;
    for (int s = 6; s < WMAX_SLOTS; s++) vt[s] = gstubs[s];
    if (m == &meta_IActivationFactory) vt[6] = m_ActivateInstance_stub;
    for (const WImpl *im = cls->impls; im && im->iface; im++) {
        if (strcmp(im->iface, m->name)) continue;
        for (const WMethod *w = m->methods; w && w->name; w++)
            if (!strcmp(w->name, im->method)) vt[w->slot] = im->fn;
    }
    os_vm_protect_ro(vt, 4096);
    VtCache *v = malloc(sizeof *v);
    v->cls = cls; v->m = m; v->vt = vt; v->next = vtcache; vtcache = v;
    os_mutex_unlock(&vt_lock);
    return vt;
}

WIface *wobj_iface(WObj *o, const WIfaceMeta *m)
{
    for (int i = 0; i < o->niface; i++)
        if (o->ifaces[i].meta == m) return &o->ifaces[i];
    if (o->niface >= WMAX_IFACES) return 0;
    WIface *wi = &o->ifaces[o->niface++];
    wi->vtbl = vtable_for(o->cls, m);
    wi->obj = o;
    wi->meta = m;
    return wi;
}
WIface *wobj_iface_by_name(WObj *o, const char *name)
{
    const WIfaceMeta *m = winrt_meta_by_name(name);
    if (!m) xr_fatal(0, "no WinRT metadata for interface %s", name);
    return wobj_iface(o, m);
}

WObj *wobj_new(const WClass *cls, void *state)
{
    WObj *o = calloc(1, sizeof *o);
    o->refs = 1;
    o->cls = cls;
    o->state = state;
    if (cls->ifaces)
        for (const char *const *n = cls->ifaces; *n; n++) wobj_iface_by_name(o, *n);
    if (!o->niface) wobj_iface(o, &meta_IInspectable);
    return o;
}
uint64_t wobj_default(WObj *o) { return (uint64_t)&o->ifaces[0]; }
void wobj_addref(WObj *o) { __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST); }
void wobj_release(WObj *o)
{
    if (!__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST)) {
        if (o->cls->destroy) o->cls->destroy(o);
        free(o);
    }
}

static void m_QueryInterface(Ctx *c)
{
    WObj *o = wthis(c);
    const uint8_t *iid = PTR(A2);
    uint64_t out = A3;
    WIface *wi = 0;
    if (!memcmp(iid, IID_IUnknown, 16) || !memcmp(iid, IID_IInspectable, 16) || !memcmp(iid, IID_IAgileObject, 16)) {
        wi = &o->ifaces[0];
    } else {
        for (int i = 0; i < o->niface; i++)
            if (!memcmp(o->ifaces[i].meta->iid, iid, 16) && o->ifaces[i].meta->has_iid) wi = &o->ifaces[i];
        extern const WClass winrt_async_cls;
        const WIfaceMeta *winrt_async_meta_for_unknown(WObj *, const uint8_t *);
        if (!wi && o->cls == &winrt_async_cls && !winrt_meta_by_iid(iid) &&
            !(L32((uint64_t)iid + 4) == 0 && L32((uint64_t)iid + 8) == 0xc0 && L32((uint64_t)iid + 12) == 0x46000000)) {
            wi = wobj_iface(o, winrt_async_meta_for_unknown(o, iid));
        }
        if (!wi && o->cls->accept_any_known) {
            const WIfaceMeta *m = winrt_meta_by_iid(iid);
            if (m) wi = wobj_iface(o, m);
        }
    }
    if (!wi) {
        char g[48];
        winrt_iid_str(iid, g);
        const WIfaceMeta *m = winrt_meta_by_iid(iid);
        if (xr_trace || !m) xr_log("[winrt] %s: QueryInterface {%s} (%s) -> E_NOINTERFACE\n", o->cls->name, g, m ? m->name : "unknown IID");
        S64(out, 0);
        RET(E_NOINTERFACE_);
    }
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    S64(out, (uint64_t)wi);
    RET(S_OK_);
}

/* ---------------------------------------------------------------- calling guest objects */
uint64_t wcall(Ctx *c, uint64_t p, int slot, int n, const uint64_t *args)
{
    uint64_t a[16];
    a[0] = p;
    for (int i = 0; i < n && i < 15; i++) a[i + 1] = args[i];
    uint64_t fn = L64(L64(p) + 8 * (uint64_t)slot);
    return xr_guest_call(c, fn, n + 1, a);
}
void wguest_addref(Ctx *c, uint64_t p) { if (p) wcall(c, p, 1, 0, 0); }
void wguest_release(Ctx *c, uint64_t p) { if (p) wcall(c, p, 2, 0, 0); }

/* ---------------------------------------------------------------- factories */
static const WClass *classes[512];
static int nclasses;
static OsMutex cls_lock;
void winrt_register_class(const WClass *cls) { classes[nclasses++] = cls; }
/* Classes without an implementation get a stub class that accepts every
 * interface we have metadata for and logs each method call. */
const WClass *winrt_find_class(const char *name, int create_stub)
{
    os_mutex_lock(&cls_lock);
    for (int i = 0; i < nclasses; i++)
        if (!strcmp(classes[i]->name, name)) { os_mutex_unlock(&cls_lock); return classes[i]; }
    const WClass *r = 0;
    if (create_stub && nclasses < 512) {
        WClass *k = calloc(1, sizeof *k);
        k->name = strdup(name);
        k->accept_any_known = 1;
        classes[nclasses++] = k;
        r = k;
        if (name[0] != '(') xr_log("[winrt] runtime class %s has no implementation: using logged stubs\n", name);
    }
    os_mutex_unlock(&cls_lock);
    return r;
}
uint64_t winrt_activation_factory(Ctx *c, const char *name, const uint8_t *iid, uint64_t out)
{
    const WClass *cls = winrt_find_class(name, 1);
    WObj *o = wobj_new(cls, 0);
    uint64_t r = WCALL(c, wobj_default(o), 0, (uint64_t)iid, out);
    wobj_release(o);
    return r;
}

uint64_t winrt_stub_object(const char *iface)
{
    char name[256];
    snprintf(name, sizeof name, "(stub %s)", iface);
    const WClass *cls = winrt_find_class(name, 1);
    WObj *o = calloc(1, sizeof *o);
    o->refs = 1;
    o->cls = cls;
    const WIfaceMeta *m = strcmp(iface, "*") ? winrt_meta_by_name(iface) : 0;
    wobj_iface(o, m ? m : &meta_IInspectable);
    return wobj_default(o);
}

uint64_t winrt_stub_instance(const char *clsname)
{
    const WClass *cls = winrt_find_class(clsname, 1);
    WObj *o = calloc(1, sizeof *o);
    o->refs = 1;
    o->cls = cls;
    const char *di = winrt_default_iface(clsname);
    const WIfaceMeta *m = di ? winrt_meta_by_name(di) : 0;
    if (!m) xr_log("[winrt] no default interface known for %s\n", clsname);
    wobj_iface(o, m ? m : &meta_IInspectable);
    return wobj_default(o);
}

void hle_winrt_obj_init(void)
{
    os_mutex_init(&cls_lock);
    os_mutex_init(&seen_lock);
    os_mutex_init(&vt_lock);
}
