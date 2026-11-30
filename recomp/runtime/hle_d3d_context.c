/* ID3D11DeviceContextX: pipeline state tracking and command execution. */
#include "gfx.h"

/* Every context method first selects its context (thread-local `cur`).
 * Deferred contexts record commands with a snapshot of the pipeline state;
 * ExecuteCommandList replays them through the backend. */
enum { CMD_DRAW = 1, CMD_DISPATCH, CMD_CLEAR_RTV, CMD_CLEAR_DSV, CMD_UPDATE, CMD_COPY, CMD_COPY_REGION, CMD_MIPS, CMD_MAPDATA };
typedef struct Cmd {
    int op;
    GfxState *st;
    DObj *a, *b;
    uint32_t u[8];
    float f[4];
    void *data;
    uint64_t size;
    struct Cmd *next;
} Cmd;
typedef struct DCtx {
    DObj *obj;
    uint64_t guest;
    int deferred;
    GfxState st;
    Cmd *head, *tail;
    void *map_tmp[64];
    DObj *map_res[64];
    uint32_t map_sub[64];
    int nmaps;
} DCtx;
static _Thread_local DCtx *cur;
#define S (cur->st)
static DCtx *ctx_of(Ctx *c) { return (DCtx *)dthis(c)->extra; }
/* per-method call statistics (dumped by the watchdog / XR_D3DSTATS) */
#define D3D_MAX_STATS 256
static const char *stat_name[D3D_MAX_STATS];
static uint64_t stat_count[D3D_MAX_STATS];
static int nstats;
static int stat_id(const char *n) { int i = __atomic_fetch_add(&nstats, 1, __ATOMIC_SEQ_CST); if (i >= D3D_MAX_STATS) return 0; stat_name[i] = n; return i; }
static const char *dev_names[128];
static uint64_t dev_counts[128];
static int ndev;
static OsMutex *dev_lock;
void d3d_stat_device(const char *n)
{
    for (int i = 0; i < ndev; i++) if (dev_names[i] == n) { __atomic_add_fetch(&dev_counts[i], 1, __ATOMIC_RELAXED); return; }
    if (ndev < 128) { dev_names[ndev] = n; dev_counts[ndev] = 1; ndev++; }
}
void d3d_dump_stats(void)
{
    for (int i = 0; i < ndev; i++) xr_log("[d3d stats] device %-33s %llu\n", dev_names[i], (unsigned long long)dev_counts[i]);
    (void)dev_lock;
    for (int i = 0; i < nstats && i < D3D_MAX_STATS; i++) xr_log("[d3d stats] %-40s %llu\n", stat_name[i], (unsigned long long)stat_count[i]);
}
#define M(name) static void name##_impl(Ctx *c);     static void name(Ctx *c) { static int id_ = -1; if (id_ < 0) id_ = stat_id(#name); stat_count[id_]++; cur = ctx_of(c); name##_impl(c); }     static void name##_impl(Ctx *c)

static Cmd *rec(int op)
{
    Cmd *k = calloc(1, sizeof *k);
    k->op = op;
    if (cur->tail) cur->tail->next = k; else cur->head = k;
    cur->tail = k;
    return k;
}
static GfxState *snap(void) { GfxState *g = malloc(sizeof *g); *g = S; return g; }

static void set_ref(DObj **slot, uint64_t p)
{
    DObj *n = dobj(p);
    if (*slot == n) return;
    if (n) dobj_addref(n);
    if (*slot) dobj_release(*slot);
    *slot = n;
}
static float xf(Ctx *c, int i) { return c->x[i].f[0]; }
#define XDRAW(off) (cur->guest + XCTX_DRAW + (off))
/* the inline-state block is authoritative for topology / layout / VS / PS */
static void sync_inline(void)
{
    if (xr_trace) {
        static uint64_t seen[16]; static int ns;
        uint64_t v = L64(XDRAW(8)), d = L64(XDRAW(0));
        int k = 0; for (; k < ns && seen[k] != v; k++) {}
        if (k == ns && ns < 16) { seen[ns++] = v; xr_log("[d3d] inline topology field %016llx dirty %016llx\n", (unsigned long long)v, (unsigned long long)d); }
    }
    /* Inline IASetPrimitiveTopology stores a packed hardware value:
     * low dword 0xc0009e00, high dword: GCN primitive type in bits 9..14,
     * patch-list control points in bits 20.. */
    uint64_t tv = L64(XDRAW(8));
    if ((uint32_t)tv == 0xc0009e00u) {
        uint32_t h = (uint32_t)(tv >> 32);
        if (h >> 20) S.topology = 32 + (h >> 20);
        else {
            static const uint8_t hw2d3d[64] = {[1] = 1, [2] = 2, [3] = 3, [4] = 4, [6] = 5, [0xa] = 10, [0xb] = 11, [0xc] = 12, [0xd] = 13,
                                               [5] = 4 /* fan: approximated */};
            uint32_t hw = (h >> 9) & 0x3f;
            S.topology = hw2d3d[hw];
            if (!S.topology) { static int warned; if (!warned++) xr_log("[d3d] unsupported hardware primitive type %u\n", hw); S.topology = 4; }
        }
    } else S.topology = (uint32_t)tv;
    DObj *il = dobj(L64(XDRAW(16))), *vs = dobj(L64(XDRAW(24))), *ps = dobj(L64(XDRAW(32)));
    if (il != S.layout) set_ref(&S.layout, (uint64_t)il);
    if (vs != S.st[GFX_VS].shader) { set_ref(&S.st[GFX_VS].shader, (uint64_t)vs); S.dirty |= 1; }
    if (ps != S.st[GFX_PS].shader) { set_ref(&S.st[GFX_PS].shader, (uint64_t)ps); S.dirty |= 1ull << GFX_PS; }
}

static uint64_t res_bytes(DObj *r)
{
    if (!r) return 0;
    if (r->kind == 1) return L32((uint64_t)r->desc);
    return r->shadow_size ? r->shadow_size : 4096;
}

/* operations: execute now (immediate) or record (deferred) */
static void op_draw(int kind, uint32_t count, uint32_t inst, uint32_t first, int32_t bv, uint32_t fi)
{
    sync_inline();
    if (!cur->deferred) { gfx_draw(&S, kind, count, inst, first, bv, fi); return; }
    Cmd *k = rec(CMD_DRAW);
    k->st = snap();
    k->u[0] = (uint32_t)kind; k->u[1] = count; k->u[2] = inst; k->u[3] = first; k->u[4] = (uint32_t)bv; k->u[5] = fi;
}
static void op_dispatch(uint32_t x, uint32_t y, uint32_t z)
{
    if (!cur->deferred) { gfx_dispatch(&S, x, y, z); return; }
    Cmd *k = rec(CMD_DISPATCH);
    k->st = snap();
    k->u[0] = x; k->u[1] = y; k->u[2] = z;
}
static void op_clear_rtv(DObj *v, const float col[4])
{
    if (!cur->deferred) { gfx_clear_rtv(v, col); return; }
    Cmd *k = rec(CMD_CLEAR_RTV);
    k->a = v;
    memcpy(k->f, col, 16);
}
static void op_clear_dsv(DObj *v, uint32_t flags, float d, uint8_t s8)
{
    if (!cur->deferred) { gfx_clear_dsv(v, flags, d, s8); return; }
    Cmd *k = rec(CMD_CLEAR_DSV);
    k->a = v; k->u[0] = flags; k->f[0] = d; k->u[1] = s8;
}
static void op_update(DObj *r, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp)
{
    if (!cur->deferred) { gfx_update_subresource(r, sub, box, data, rp, dp); return; }
    Cmd *k = rec(CMD_UPDATE);
    k->a = r; k->u[0] = sub; k->u[1] = rp; k->u[2] = dp; k->u[3] = box != 0;
    uint64_t n = res_bytes(r);
    if (box) {
        memcpy(&k->u[4], box, 8);
        k->u[6] = box[2]; k->u[7] = box[3];
        k->f[0] = (float)box[4]; k->f[1] = (float)box[5];
        if (r->kind == 1) n = box[3] - box[0];
    }
    k->data = malloc((size_t)n);
    memcpy(k->data, data, (size_t)n);
    k->size = n;
}
static void op_copy(DObj *d, DObj *s2)
{
    if (!cur->deferred) { gfx_copy_resource(d, s2); return; }
    Cmd *k = rec(CMD_COPY);
    k->a = d; k->b = s2;
}
static void op_copy_region(DObj *d, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, DObj *s2, uint32_t ss, const uint32_t *box)
{
    if (!cur->deferred) { gfx_copy_subresource_region(d, ds, x, y, z, s2, ss, box); return; }
    Cmd *k = rec(CMD_COPY_REGION);
    k->a = d; k->b = s2; k->u[0] = ds; k->u[1] = x; k->u[2] = y; k->u[3] = z; k->u[4] = ss;
    if (box) { k->data = malloc(24); memcpy(k->data, box, 24); }
}
static void op_mips(DObj *v)
{
    if (!cur->deferred) { gfx_generate_mips(v); return; }
    rec(CMD_MIPS)->a = v;
}

/* ---------------------------------------------------------------- per-stage setters */
static void set_cbs(int st, uint32_t start, uint32_t n, uint64_t arr, uint64_t first, uint64_t num)
{
    for (uint32_t i = 0; i < n && start + i < GFX_MAX_CB; i++) {
        set_ref(&S.st[st].cb[start + i], arr ? L64(arr + 8 * i) : 0);
        S.st[st].cb_first[start + i] = first ? L32(first + 4 * i) : 0;
        S.st[st].cb_num[start + i] = num ? L32(num + 4 * i) : 0;
    }
    S.dirty |= 1ull << st;
}
static void set_srvs(int st, uint32_t start, uint32_t n, uint64_t arr)
{
    if (xr_trace && st == GFX_PS) {
        static int logged;
        if (logged++ < 12) xr_log("[d3d] PSSetShaderResources(%u, %u, %llx) [0]=%llx\n", start, n, (unsigned long long)arr, arr ? (unsigned long long)L64(arr) : 0ull);
    }
    for (uint32_t i = 0; i < n && start + i < GFX_MAX_SRV; i++) set_ref(&S.st[st].srv[start + i], arr ? L64(arr + 8 * i) : 0);
    S.dirty |= 1ull << st;
}
static void set_samps(int st, uint32_t start, uint32_t n, uint64_t arr)
{
    for (uint32_t i = 0; i < n && start + i < GFX_MAX_SAMP; i++) set_ref(&S.st[st].samp[start + i], arr ? L64(arr + 8 * i) : 0);
    S.dirty |= 1ull << st;
}
static void get_cbs(int st, uint32_t start, uint32_t n, uint64_t arr)
{
    for (uint32_t i = 0; i < n; i++) { DObj *o = start + i < GFX_MAX_CB ? S.st[st].cb[start + i] : 0; if (o) dobj_addref(o); S64(arr + 8 * i, (uint64_t)o); }
}
static void get_srvs(int st, uint32_t start, uint32_t n, uint64_t arr)
{
    for (uint32_t i = 0; i < n; i++) { DObj *o = start + i < GFX_MAX_SRV ? S.st[st].srv[start + i] : 0; if (o) dobj_addref(o); S64(arr + 8 * i, (uint64_t)o); }
}
static void get_samps(int st, uint32_t start, uint32_t n, uint64_t arr)
{
    for (uint32_t i = 0; i < n; i++) { DObj *o = start + i < GFX_MAX_SAMP ? S.st[st].samp[start + i] : 0; if (o) dobj_addref(o); S64(arr + 8 * i, (uint64_t)o); }
}

#define STAGE(P, SI)                                                                                         \
    M(P##SetConstantBuffers) { set_cbs(SI, (uint32_t)A2, (uint32_t)A3, A4, 0, 0); RET(0); }                  \
    M(P##SetConstantBuffers1) { set_cbs(SI, (uint32_t)A2, (uint32_t)A3, A4, ARG(5), ARG(6)); RET(0); }      \
    M(P##SetShaderResources) { set_srvs(SI, (uint32_t)A2, (uint32_t)A3, A4); RET(0); }                       \
    M(P##SetSamplers) { set_samps(SI, (uint32_t)A2, (uint32_t)A3, A4); RET(0); }                             \
    M(P##SetShader) { set_ref(&S.st[SI].shader, A2); S.dirty |= 1ull << SI; if (SI == GFX_VS) S64(XDRAW(24), A2); if (SI == GFX_PS) S64(XDRAW(32), A2); RET(0); } \
    M(P##GetConstantBuffers) { get_cbs(SI, (uint32_t)A2, (uint32_t)A3, A4); RET(0); }                        \
    M(P##GetShaderResources) { get_srvs(SI, (uint32_t)A2, (uint32_t)A3, A4); RET(0); }                       \
    M(P##GetSamplers) { get_samps(SI, (uint32_t)A2, (uint32_t)A3, A4); RET(0); }                             \
    M(P##GetShader) { DObj *o = S.st[SI].shader; if (o) dobj_addref(o); S64(A2, (uint64_t)o); if (A4) S32(A4, 0); RET(0); }
STAGE(VS, GFX_VS)
STAGE(HS, GFX_HS)
STAGE(DS, GFX_DS)
STAGE(GS, GFX_GS)
STAGE(PS, GFX_PS)
STAGE(CS, GFX_CS)
#define STAGE_IMPLS(P)                                                                                              \
    {#P "SetConstantBuffers", P##SetConstantBuffers}, {#P "SetConstantBuffers1", P##SetConstantBuffers1},           \
    {#P "SetShaderResources", P##SetShaderResources}, {#P "SetSamplers", P##SetSamplers}, {#P "SetShader", P##SetShader}, \
    {#P "GetConstantBuffers", P##GetConstantBuffers}, {#P "GetShaderResources", P##GetShaderResources},             \
    {#P "GetSamplers", P##GetSamplers}, {#P "GetShader", P##GetShader}

/* ---------------------------------------------------------------- input assembler */
M(IASetInputLayout) { set_ref(&S.layout, A2); S64(XDRAW(16), A2); RET(0); }
M(IAGetInputLayout) { if (S.layout) dobj_addref(S.layout); S64(A2, (uint64_t)S.layout); RET(0); }
M(IASetPrimitiveTopology) { S64(XDRAW(8), (uint32_t)A2); RET(0); }   /* not in the Xbox vtable; kept for completeness */
M(IAGetPrimitiveTopology) { S32(A2, L32(XDRAW(8))); RET(0); }
M(IASetVertexBuffers)
{
    uint32_t start = (uint32_t)A2, n = (uint32_t)A3;
    uint64_t bufs = A4, strides = ARG(5), offs = ARG(6);
    for (uint32_t i = 0; i < n && start + i < GFX_MAX_VB; i++) {
        set_ref(&S.vb[start + i], bufs ? L64(bufs + 8 * i) : 0);
        S.vb_stride[start + i] = strides ? L32(strides + 4 * i) : 0;
        S.vb_offset[start + i] = offs ? L32(offs + 4 * i) : 0;
    }
    RET(0);
}
M(IAGetVertexBuffers)
{
    uint32_t start = (uint32_t)A2, n = (uint32_t)A3;
    for (uint32_t i = 0; i < n; i++) {
        DObj *o = start + i < GFX_MAX_VB ? S.vb[start + i] : 0;
        if (A4) { if (o) dobj_addref(o); S64(A4 + 8 * i, (uint64_t)o); }
        if (ARG(5)) S32(ARG(5) + 4 * i, start + i < GFX_MAX_VB ? S.vb_stride[start + i] : 0);
        if (ARG(6)) S32(ARG(6) + 4 * i, start + i < GFX_MAX_VB ? S.vb_offset[start + i] : 0);
    }
    RET(0);
}
M(IASetIndexBuffer) { set_ref(&S.ib, A2); S.ib_format = (uint32_t)A3; S.ib_offset = (uint32_t)A4; RET(0); }
M(IAGetIndexBuffer) { if (S.ib) dobj_addref(S.ib); if (A2) S64(A2, (uint64_t)S.ib); if (A3) S32(A3, S.ib_format); if (A4) S32(A4, S.ib_offset); RET(0); }

/* ---------------------------------------------------------------- draws */
M(Draw) { op_draw(GFX_DRAW, (uint32_t)A2, 1, (uint32_t)A3, 0, 0); RET(0); }
M(DrawIndexed) { op_draw(GFX_DRAW_INDEXED, (uint32_t)A2, 1, (uint32_t)A3, (int32_t)A4, 0); RET(0); }
M(DrawInstanced) { op_draw(GFX_DRAW_INSTANCED, (uint32_t)A2, (uint32_t)A3, (uint32_t)A4, 0, (uint32_t)ARG(5)); RET(0); }
M(DrawIndexedInstanced) { op_draw(GFX_DRAW_INDEXED_INSTANCED, (uint32_t)A2, (uint32_t)A3, (uint32_t)A4, (int32_t)ARG(5), (uint32_t)ARG(6)); RET(0); }
M(Dispatch) { op_dispatch((uint32_t)A2, (uint32_t)A3, (uint32_t)A4); RET(0); }

/* ---------------------------------------------------------------- output merger / rasterizer */
M(OMSetRenderTargets)
{
    uint32_t n = (uint32_t)A2;
    for (uint32_t i = 0; i < GFX_MAX_RT; i++) set_ref(&S.rtv[i], i < n && A3 ? L64(A3 + 8 * i) : 0);
    set_ref(&S.dsv, A4);
    RET(0);
}
M(OMSetRenderTargetsAndUnorderedAccessViews)
{
    uint32_t n = (uint32_t)A2;
    if (n != 0xffffffffu) {
        for (uint32_t i = 0; i < GFX_MAX_RT; i++) set_ref(&S.rtv[i], i < n && A3 ? L64(A3 + 8 * i) : 0);
        set_ref(&S.dsv, A4);
    }
    uint32_t us = (uint32_t)ARG(5), un = (uint32_t)ARG(6);
    uint64_t uavs = ARG(7);
    if (un != 0xffffffffu)
        for (uint32_t i = 0; i < un && us + i < GFX_MAX_UAV; i++) set_ref(&S.uav[us + i], uavs ? L64(uavs + 8 * i) : 0);
    RET(0);
}
M(OMGetRenderTargets)
{
    uint32_t n = (uint32_t)A2;
    if (A3) for (uint32_t i = 0; i < n; i++) { DObj *o = i < GFX_MAX_RT ? S.rtv[i] : 0; if (o) dobj_addref(o); S64(A3 + 8 * i, (uint64_t)o); }
    if (A4) { if (S.dsv) dobj_addref(S.dsv); S64(A4, (uint64_t)S.dsv); }
    RET(0);
}
M(OMSetBlendState)
{
    set_ref(&S.blend, A2);
    if (A3) memcpy(S.blend_factor, PTR(A3), 16);
    else for (int i = 0; i < 4; i++) S.blend_factor[i] = 1.0f;
    S.sample_mask = (uint32_t)A4;
    RET(0);
}
M(OMGetBlendState) { if (A2) { if (S.blend) dobj_addref(S.blend); S64(A2, (uint64_t)S.blend); } if (A3) memcpy(PTR(A3), S.blend_factor, 16); if (A4) S32(A4, S.sample_mask); RET(0); }
M(OMSetDepthStencilState) { set_ref(&S.depth, A2); S.stencil_ref = (uint32_t)A3; RET(0); }
M(OMGetDepthStencilState) { if (A2) { if (S.depth) dobj_addref(S.depth); S64(A2, (uint64_t)S.depth); } if (A3) S32(A3, S.stencil_ref); RET(0); }
M(RSSetState) { set_ref(&S.raster, A2); RET(0); }
M(RSGetState) { if (S.raster) dobj_addref(S.raster); S64(A2, (uint64_t)S.raster); RET(0); }
M(RSSetViewports) { uint32_t n = (uint32_t)A2; if (n > 16) n = 16; S.nvp = n; memcpy(S.vp, PTR(A3), 24 * (size_t)n); RET(0); }
M(RSGetViewports) { if (A3) memcpy(PTR(A3), S.vp, 24 * (size_t)(L32(A2) < S.nvp ? L32(A2) : S.nvp)); S32(A2, S.nvp); RET(0); }
M(RSSetScissorRects) { uint32_t n = (uint32_t)A2; if (n > 16) n = 16; S.nsc = n; memcpy(S.sc, PTR(A3), 16 * (size_t)n); RET(0); }
M(RSGetScissorRects) { if (A3) memcpy(PTR(A3), S.sc, 16 * (size_t)(L32(A2) < S.nsc ? L32(A2) : S.nsc)); S32(A2, S.nsc); RET(0); }

/* ---------------------------------------------------------------- resources */
M(Map)
{
    uint32_t rp = 0, dp = 0;
    void *p;
    if (cur->deferred) {
        /* only WRITE_DISCARD / NO_OVERWRITE are legal: scratch memory, data recorded at Unmap */
        DObj *r = dobj(A2);
        uint64_t n = res_bytes(r);
        p = calloc(1, (size_t)n);
        rp = r->kind == 1 ? (uint32_t)n : 0;
        dp = (uint32_t)n;
        if (cur->nmaps < 64) { cur->map_tmp[cur->nmaps] = p; cur->map_res[cur->nmaps] = r; cur->map_sub[cur->nmaps] = (uint32_t)A3; cur->nmaps++; }
    } else p = gfx_map(dobj(A2), (uint32_t)A3, (uint32_t)A4, &rp, &dp);
    uint64_t out = ARG(6);
    if (out) { S64(out, (uint64_t)p); S32(out + 8, rp); S32(out + 12, dp); }
    RET(p ? 0 : E_FAIL_);
}
M(Unmap)
{
    DObj *r = dobj(A2);
    if (!cur->deferred) { gfx_unmap(r, (uint32_t)A3); RET(0); }
    for (int i = 0; i < cur->nmaps; i++)
        if (cur->map_res[i] == r && cur->map_sub[i] == (uint32_t)A3) {
            Cmd *k = rec(CMD_MAPDATA);
            k->a = r; k->u[0] = (uint32_t)A3; k->data = cur->map_tmp[i]; k->size = res_bytes(r);
            cur->nmaps--;
            cur->map_res[i] = cur->map_res[cur->nmaps];
            cur->map_tmp[i] = cur->map_tmp[cur->nmaps];
            cur->map_sub[i] = cur->map_sub[cur->nmaps];
            break;
        }
    RET(0);
}
M(UpdateSubresource) { op_update(dobj(A2), (uint32_t)A3, A4 ? PTR(A4) : 0, PTR(ARG(5)), (uint32_t)ARG(6), (uint32_t)ARG(7)); RET(0); }
M(UpdateSubresource1) { op_update(dobj(A2), (uint32_t)A3, A4 ? PTR(A4) : 0, PTR(ARG(5)), (uint32_t)ARG(6), (uint32_t)ARG(7)); RET(0); }
M(CopyResource) { op_copy(dobj(A2), dobj(A3)); RET(0); }
M(CopySubresourceRegion)
{
    op_copy_region(dobj(A2), (uint32_t)A3, (uint32_t)A4, (uint32_t)ARG(5), (uint32_t)ARG(6), dobj(ARG(7)), (uint32_t)ARG(8),
                   ARG(9) ? PTR(ARG(9)) : 0);
    RET(0);
}
M(CopySubresourceRegion1) { op_copy_region(dobj(A2), (uint32_t)A3, (uint32_t)A4, (uint32_t)ARG(5), (uint32_t)ARG(6), dobj(ARG(7)), (uint32_t)ARG(8), ARG(9) ? PTR(ARG(9)) : 0); RET(0); }
M(ClearRenderTargetView) { float col[4]; memcpy(col, PTR(A3), 16); op_clear_rtv(dobj(A2), col); RET(0); }
M(ClearDepthStencilView) { op_clear_dsv(dobj(A2), (uint32_t)A3, xf(c, 3), (uint8_t)ARG(5)); RET(0); }
M(GenerateMips) { op_mips(dobj(A2)); RET(0); }
M(DiscardResource) { RET(0); }
M(DiscardView) { RET(0); }

/* ---------------------------------------------------------------- queries / misc */
M(Begin) { RET(0); }
M(End) { RET(0); }
M(GetData)
{
    DObj *q = dobj(A2);
    uint32_t t = L32((uint64_t)q->desc);
    if (A3 && (uint32_t)A4) {
        memset(PTR(A3), 0, (uint32_t)A4);
        if (t == 0) S32(A3, 1);                                     /* EVENT: done */
        if (t == 1 || t == 3) S64(A3, 1);                          /* OCCLUSION: visible */
        if (t == 2) { S64(A3, 0); S64(A3 + 8, 1); S32(A3 + 16, 0); } /* TIMESTAMP_DISJOINT */
        if (t == 4) S32(A3, 1);                                     /* OCCLUSION_PREDICATE */
    }
    RET(0);
}
M(SetPredication) { RET(0); }
M(GetPredication) { if (A2) S64(A2, 0); if (A3) S32(A3, 0); RET(0); }
M(ClearState) { RET(0); }
M(Flush) { RET(0); }
M(GetType) { RET(cur->deferred ? 1 : 0); }
M(GetContextFlags) { RET(0); }
M(PIXBeginEvent) { RET(0); }
M(PIXEndEvent) { RET(0); }
M(PIXSetMarker) { RET(0); }
M(ctx_GetDevice) { DObj *d = dobj(cur->obj->device); dobj_addref(d); S64(A2, (uint64_t)d); RET(0); }
M(ctx_nop) { RET(0); }

/* ---------------------------------------------------------------- command lists */
static const char *const ch_cmdlist[] = {"ID3D11CommandList", "ID3D11DeviceChild", 0};
static void cl_GetContextFlags(Ctx *c) { RET(0); }
static const DImpl cmdlist_impls[] = {{"GetContextFlags", cl_GetContextFlags}, {0}};
static const DClass cls_cmdlist = {"CommandList", ch_cmdlist, cmdlist_impls, 0};

static void clear_state(GfxState *g) { memset(g, 0, sizeof *g); g->sample_mask = 0xffffffffu; for (int i = 0; i < 4; i++) g->blend_factor[i] = 1; }
M(FinishCommandList)
{
    DObj *cl = dobj_new(&cls_cmdlist, cur->obj->device);
    cl->extra = cur->head;
    cur->head = cur->tail = 0;
    if (!(uint32_t)A2) { clear_state(&S); memset(PTR(XDRAW(0)), 0, 40); }
    if (A3) S64(A3, (uint64_t)cl);
    RET(0);
}
static void replay(Cmd *k)
{
    for (; k; k = k->next) {
        switch (k->op) {
        case CMD_DRAW: gfx_draw(k->st, (int)k->u[0], k->u[1], k->u[2], k->u[3], (int32_t)k->u[4], k->u[5]); break;
        case CMD_DISPATCH: gfx_dispatch(k->st, k->u[0], k->u[1], k->u[2]); break;
        case CMD_CLEAR_RTV: gfx_clear_rtv(k->a, k->f); break;
        case CMD_CLEAR_DSV: gfx_clear_dsv(k->a, k->u[0], k->f[0], (uint8_t)k->u[1]); break;
        case CMD_UPDATE: {
            uint32_t box[6] = {k->u[4], k->u[5], k->u[6], k->u[7], (uint32_t)k->f[0], (uint32_t)k->f[1]};
            gfx_update_subresource(k->a, k->u[0], k->u[3] ? box : 0, k->data, k->u[1], k->u[2]);
            break;
        }
        case CMD_COPY: gfx_copy_resource(k->a, k->b); break;
        case CMD_COPY_REGION: gfx_copy_subresource_region(k->a, k->u[0], k->u[1], k->u[2], k->u[3], k->b, k->u[4], k->data); break;
        case CMD_MIPS: gfx_generate_mips(k->a); break;
        case CMD_MAPDATA: {
            uint32_t rp, dp;
            void *p = gfx_map(k->a, k->u[0], 4 /* WRITE_DISCARD */, &rp, &dp);
            if (p) memcpy(p, k->data, (size_t)k->size);
            gfx_unmap(k->a, k->u[0]);
            break;
        }
        }
    }
}
M(ExecuteCommandList)
{
    DObj *cl = dobj(A2);
    if (cl) replay(cl->extra);
    if (!(uint32_t)A3) { clear_state(&S); memset(PTR(XDRAW(0)), 0, 40); }
    RET(0);
}

static const DImpl context_impls[] = {
    STAGE_IMPLS(VS), STAGE_IMPLS(HS), STAGE_IMPLS(DS), STAGE_IMPLS(GS), STAGE_IMPLS(PS), STAGE_IMPLS(CS),
    {"IASetInputLayout", IASetInputLayout}, {"IAGetInputLayout", IAGetInputLayout},
    {"IAGetPrimitiveTopology", IAGetPrimitiveTopology}, {"IASetVertexBuffers", IASetVertexBuffers}, {"IAGetVertexBuffers", IAGetVertexBuffers},
    {"IASetIndexBuffer", IASetIndexBuffer}, {"IAGetIndexBuffer", IAGetIndexBuffer},
    {"Draw", Draw}, {"DrawIndexed", DrawIndexed}, {"DrawInstanced", DrawInstanced}, {"DrawIndexedInstanced", DrawIndexedInstanced},
    {"Dispatch", Dispatch},
    {"OMSetRenderTargets", OMSetRenderTargets}, {"OMSetRenderTargetsAndUnorderedAccessViews", OMSetRenderTargetsAndUnorderedAccessViews},
    {"OMGetRenderTargets", OMGetRenderTargets}, {"OMSetBlendState", OMSetBlendState}, {"OMGetBlendState", OMGetBlendState},
    {"OMSetDepthStencilState", OMSetDepthStencilState}, {"OMGetDepthStencilState", OMGetDepthStencilState},
    {"RSSetState", RSSetState}, {"RSGetState", RSGetState}, {"RSSetViewports", RSSetViewports}, {"RSGetViewports", RSGetViewports},
    {"RSSetScissorRects", RSSetScissorRects}, {"RSGetScissorRects", RSGetScissorRects},
    {"Map", Map}, {"Unmap", Unmap}, {"UpdateSubresource", UpdateSubresource}, {"UpdateSubresource1", UpdateSubresource1},
    {"CopyResource", CopyResource}, {"CopySubresourceRegion", CopySubresourceRegion}, {"CopySubresourceRegion1", CopySubresourceRegion1},
    {"ClearRenderTargetView", ClearRenderTargetView}, {"ClearDepthStencilView", ClearDepthStencilView}, {"GenerateMips", GenerateMips},
    {"DiscardResource", DiscardResource}, {"DiscardView", DiscardView},
    {"Begin", Begin}, {"End", End}, {"GetData", GetData}, {"SetPredication", SetPredication}, {"GetPredication", GetPredication},
    {"ClearState", ClearState}, {"Flush", Flush}, {"GetType", GetType}, {"GetContextFlags", GetContextFlags},
    {"PIXBeginEvent", PIXBeginEvent}, {"PIXEndEvent", PIXEndEvent}, {"PIXSetMarker", PIXSetMarker},
    {"FinishCommandList", FinishCommandList}, {"ExecuteCommandList", ExecuteCommandList},
    {"GetDevice", ctx_GetDevice}, {"SetName", ctx_nop}, {"SetPrivateData", ctx_nop}, {"SetPrivateDataInterface", ctx_nop},
    {"SetPrivateDataInterfaceGraphics", ctx_nop},
    {0}};
static const char *const ch_context[] = {"ID3D11DeviceContextX", "ID3D11DeviceContext2", "ID3D11DeviceContext1", "ID3D11DeviceContext", "ID3D11DeviceChild", 0};
const DClass cls_context = {"DeviceContextX", ch_context, context_impls, 0};

/* ---------------------------------------------------------------- function-table ABI
 * The D3D11.x function table mirrors the vtable, except for entries the
 * fast-semantics header calls with a different signature (observed in the
 * title's inline code):
 *   [10]/[26] PS/VSSetShaderResources(this, ppSRV, slot, packedRegister)   one view
 *   [21]      IASetIndexBuffer(this, formatIndex, pBuffer, offset)         0 = R16, 1 = R32
 *   [14]      DrawIndexed(this, (IndexCount << 32) | StartIndex, BaseVertex) */
M(ft_PSSetShaderResources) { set_srvs(GFX_PS, (uint32_t)A3, 1, A2); RET(0); }
M(ft_VSSetShaderResources) { set_srvs(GFX_VS, (uint32_t)A3, 1, A2); RET(0); }
M(ft_DrawIndexed) { op_draw(GFX_DRAW_INDEXED, (uint32_t)(A2 >> 32), 1, (uint32_t)A2, (int32_t)A3, 0); RET(0); }
M(ft_IASetIndexBuffer)
{
    set_ref(&S.ib, A3);
    S.ib_format = (uint32_t)A2 == 1 ? 42 : (uint32_t)A2 == 0 ? 57 : (uint32_t)A2;
    S.ib_offset = (uint32_t)A4;
    RET(0);
}

/* ---------------------------------------------------------------- context creation */
xr_fn *d3d_ctx_vtbl;
uint64_t d3d_context_create(uint64_t device, int deferred)
{
    DObj *proto = dobj_new(&cls_context, device);          /* builds the vtable */
    d3d_ctx_vtbl = proto->vtbl;
    /* the private object doubles as a dthis() target: self pointer at +XCTX_PRIV */
    DObj *o = calloc(1, XCTX_SIZE);
    memcpy(o, proto, sizeof *o);
    free(proto);
    S64((uint64_t)o + XCTX_PRIV, (uint64_t)o);
    uint8_t *g = calloc(1, XCTX_SIZE);
    S64((uint64_t)g, (uint64_t)o->vtbl);
    S32((uint64_t)g + 12, 1);
    S64((uint64_t)g + 16, device);
    memcpy(g + XCTX_FUNCS, o->vtbl, 270 * sizeof(xr_fn));
    xr_fn *ft = (xr_fn *)(g + XCTX_FUNCS);
    ft[10] = ft_PSSetShaderResources;
    ft[26] = ft_VSSetShaderResources;
    ft[21] = ft_IASetIndexBuffer;
    ft[14] = ft_DrawIndexed;
    g[912] = 2;   /* m_OutOfLineFlags bit 1: guarded inline setters call the function table instead */
    S64((uint64_t)g + XCTX_PRIV, (uint64_t)o);
    DCtx *x = calloc(1, sizeof *x);
    x->obj = o;
    x->guest = (uint64_t)g;
    x->deferred = deferred;
    clear_state(&x->st);
    o->extra = x;
    if (deferred) xr_log("[d3d] deferred context %p\n", (void *)g);
    return (uint64_t)g;
}
uint64_t d3d_context_guest(DObj *o)
{
    if (o->cls == &cls_context) return ((DCtx *)o->extra)->guest;
    return (uint64_t)o;
}
