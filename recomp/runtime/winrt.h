/* Minimal WinRT object model for replacement runtime classes.
 *
 * Guest code sees COM interface pointers: a pointer to a vtable pointer.
 * Our objects keep one WIface slot per interface; vtable entries are host
 * functions with the guest calling convention (this in rcx). */
#pragma once
#include "hle.h"

typedef struct WMethod { int slot; const char *name; int nargs; int out_size; const char *out_iface; } WMethod;
/* out_iface: "" = not an interface out-param, "*" = interface of unknown type */
typedef struct WIfaceMeta {
    const char *name;
    uint8_t iid[16];
    int has_iid;
    int nslots;
    const WMethod *methods;
} WIfaceMeta;
extern const WIfaceMeta winrt_meta[];
extern const unsigned winrt_meta_count;
typedef struct WClassDefault { const char *cls, *iface; } WClassDefault;
extern const WClassDefault winrt_class_defaults[];
const char *winrt_default_iface(const char *cls);
/* new logged-stub instance of a runtime class (default interface from metadata) */
uint64_t winrt_stub_instance(const char *cls);

#define WMAX_IFACES 24
#define WMAX_SLOTS 96

typedef struct WObj WObj;
typedef struct WIface {
    xr_fn *vtbl;            /* must be first: guest dereferences it */
    WObj *obj;
    const WIfaceMeta *meta;
} WIface;

typedef struct WClass WClass;
struct WObj {
    int32_t refs;
    const WClass *cls;
    int niface;
    WIface ifaces[WMAX_IFACES];
    void *state;            /* class-specific */
};

/* per-method override: implementation for (interface, method) on a class */
typedef struct WImpl { const char *iface; const char *method; xr_fn fn; } WImpl;

struct WClass {
    const char *name;               /* runtime class name */
    const WImpl *impls;             /* overrides; others become logged stubs */
    const char *const *ifaces;      /* interfaces created eagerly (first = default) */
    int accept_any_known;           /* QI succeeds for any interface with metadata */
    void (*destroy)(WObj *);
};

const WIfaceMeta *winrt_meta_by_iid(const uint8_t *iid);
const WIfaceMeta *winrt_meta_by_name(const char *name);
void winrt_iid_str(const uint8_t *iid, char *buf);

WObj *wobj_new(const WClass *cls, void *state);
WIface *wobj_iface(WObj *o, const WIfaceMeta *m);         /* get or create */
WIface *wobj_iface_by_name(WObj *o, const char *name);
uint64_t wobj_default(WObj *o);
uint64_t winrt_stub_object(const char *iface_name);         /* new logged-stub object, refcount 1 */
uint64_t winrt_async_new(uint64_t result, uint32_t hr, int progress); /* completed async operation */                           /* guest pointer to first interface */
uint64_t winrt_async_value(uint64_t value, int size, uint32_t hr);  /* IAsyncOperation<value type> */
uint64_t winrt_async_action(uint32_t hr);                            /* IAsyncAction */
const WIfaceMeta *winrt_dyn_meta(const char *name, const char *sig, const WMethod *methods, int nslots);
void winrt_piid(const char *sig, uint8_t iid[16]);
uint64_t winrt_signed_in_user(void);                                 /* new reference to the user's IUser */
void wobj_addref(WObj *o);
void wobj_release(WObj *o);
static inline WObj *wthis(Ctx *c) { return ((WIface *)(uintptr_t)c->r[1])->obj; }

/* guest-side helpers for calling methods on guest objects (delegates etc.) */
uint64_t wcall(Ctx *c, uint64_t iface_ptr, int slot, int n, const uint64_t *args);
#define WCALL(c, p, slot, ...) wcall((c), (p), (slot), sizeof((uint64_t[]){__VA_ARGS__}) / 8, (uint64_t[]){__VA_ARGS__})
void wguest_addref(Ctx *c, uint64_t p);
void wguest_release(Ctx *c, uint64_t p);

/* runtime class registration */
void winrt_register_class(const WClass *factory_cls);   /* factory object for a runtime class */
const WClass *winrt_find_class(const char *name, int create_stub);
uint64_t hstring_from_utf8(const char *s);              /* new HSTRING */
char *hstring_to_utf8(uint64_t h);
void hstring_release(uint64_t h);
