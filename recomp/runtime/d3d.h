/* Direct3D 11.x (Xbox One) front end.
 *
 * Objects use the Xbox IGraphicsUnknown layout that title code relies on:
 *   +0 vtable, +8 device index / flags, +12 reference count (title code may
 *   AddRef/Release inline), +16 device, +24 private data.
 * Rendering is executed by a backend (gfx.h): desktop D3D11 on the Windows
 * bring-up host, Metal on iOS. */
#pragma once
#include "hle.h"

typedef struct DIfaceMeta {
    const char *name;
    uint8_t iid[16];
    int has_iid;
    int nslots;
    const char *const *slots;   /* method name per slot */
} DIfaceMeta;
extern const DIfaceMeta d3d_meta[];
const DIfaceMeta *d3d_meta_by_name(const char *name);

typedef struct DImpl { const char *method; xr_fn fn; } DImpl;
typedef struct DObj DObj;
typedef struct DClass {
    const char *name;
    const char *const *chain;   /* interfaces, most derived first */
    const DImpl *impls;
    void (*destroy)(DObj *);
} DClass;

struct DObj {
    xr_fn *vtbl;            /* +0  */
    uint32_t flags;         /* +8  */
    uint32_t refs;          /* +12 */
    uint64_t device;        /* +16 */
    uint64_t privdata;      /* +24 */
    /* ---- not visible to the title ---- */
    const DClass *cls;
    void *be;               /* backend object */
    DObj *res;              /* views: the viewed resource */
    uint32_t kind;          /* resource dimension etc. */
    uint8_t desc[288];      /* creation description */
    uint8_t vdesc[64];      /* view description */
    void *shadow;           /* CPU copy for map/unmap */
    uint64_t shadow_size;
    void *extra;
};

DObj *dobj_new(const DClass *cls, uint64_t device);
uint64_t dobj_ptr(DObj *o);

/* Device contexts have the Xbox D3D11.x in-memory layout (title code
 * accesses it inline), so their private DObj lives separately:
 *   +32   D3D11XTinyDevice (command-buffer pointers; kept null = always "full")
 *   +360  D3D11XShaderUserDataManagerDraw: +0 dirty flags, +8 topology,
 *         +16 input layout, +24 VS, +32 PS
 *   +976  function_table[270] = copy of the vtable (fast-path calls)
 *   +3136 (ours) pointer to the context's private DObj */
#define XCTX_SIZE 4096
#define XCTX_DRAW 360
#define XCTX_FUNCS 976
#define XCTX_PRIV 3136
extern xr_fn *d3d_ctx_vtbl;
static inline DObj *dthis(Ctx *c)
{
    DObj *o = (DObj *)(uintptr_t)c->r[1];
    if (d3d_ctx_vtbl && o->vtbl == d3d_ctx_vtbl) return (DObj *)(uintptr_t)L64((uint64_t)o + XCTX_PRIV);
    return o;
}
static inline DObj *dobj(uint64_t p) { return (DObj *)(uintptr_t)p; }
uint64_t d3d_context_create(uint64_t device, int deferred);   /* guest pointer */
uint64_t d3d_context_guest(DObj *ctxobj);
void dobj_addref(DObj *o);
void dobj_release(DObj *o);
