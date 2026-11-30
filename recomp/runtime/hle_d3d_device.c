/* ID3D11DeviceX, DXGI device/adapter/factory/swap chain, resource and
 * state-object creation. */
#include "d3d.h"
#include "gfx.h"

void d3d_stat_device(const char *n);
#define M(name) static void name##_impl(Ctx *c);     static void name(Ctx *c) { d3d_stat_device(#name); name##_impl(c); }     static void name##_impl(Ctx *c)

/* ---------------------------------------------------------------- classes */
#define CHAIN(n, ...) static const char *const n[] = {__VA_ARGS__, 0}
CHAIN(ch_buffer, "ID3D11Buffer", "ID3D11Resource", "ID3D11DeviceChild");
CHAIN(ch_tex1d, "ID3D11Texture1D", "ID3D11Resource", "ID3D11DeviceChild");
CHAIN(ch_tex2d, "ID3D11Texture2D", "ID3D11Resource", "ID3D11DeviceChild");
CHAIN(ch_tex3d, "ID3D11Texture3D", "ID3D11Resource", "ID3D11DeviceChild");
CHAIN(ch_srv, "ID3D11ShaderResourceView", "ID3D11View", "ID3D11DeviceChild");
CHAIN(ch_rtv, "ID3D11RenderTargetView", "ID3D11View", "ID3D11DeviceChild");
CHAIN(ch_dsv, "ID3D11DepthStencilView", "ID3D11View", "ID3D11DeviceChild");
CHAIN(ch_uav, "ID3D11UnorderedAccessView", "ID3D11View", "ID3D11DeviceChild");
CHAIN(ch_vs, "ID3D11VertexShader", "ID3D11DeviceChild");
CHAIN(ch_ps, "ID3D11PixelShader", "ID3D11DeviceChild");
CHAIN(ch_gs, "ID3D11GeometryShader", "ID3D11DeviceChild");
CHAIN(ch_hs, "ID3D11HullShader", "ID3D11DeviceChild");
CHAIN(ch_ds, "ID3D11DomainShader", "ID3D11DeviceChild");
CHAIN(ch_cs, "ID3D11ComputeShader", "ID3D11DeviceChild");
CHAIN(ch_il, "ID3D11InputLayout", "ID3D11DeviceChild");
CHAIN(ch_blend, "ID3D11BlendState", "ID3D11DeviceChild");
CHAIN(ch_dss, "ID3D11DepthStencilState", "ID3D11DeviceChild");
CHAIN(ch_rs, "ID3D11RasterizerState", "ID3D11DeviceChild");
CHAIN(ch_ss, "ID3D11SamplerState", "ID3D11DeviceChild");
CHAIN(ch_query, "ID3D11Query", "ID3D11DeviceChild");
CHAIN(ch_pred, "ID3D11Predicate", "ID3D11Query", "ID3D11DeviceChild");
CHAIN(ch_counter, "ID3D11Counter", "ID3D11DeviceChild");
CHAIN(ch_device, "ID3D11DeviceX", "ID3D11Device2", "ID3D11Device1", "ID3D11Device");
CHAIN(ch_context, "ID3D11DeviceContextX", "ID3D11DeviceContext2", "ID3D11DeviceContext1", "ID3D11DeviceContext", "ID3D11DeviceChild");
CHAIN(ch_dxgidev, "IDXGIDevice2", "IDXGIDevice1", "IDXGIDevice", "IDXGIObject");
CHAIN(ch_adapter, "IDXGIAdapter", "IDXGIObject");
CHAIN(ch_factory, "IDXGIFactory2", "IDXGIFactory1", "IDXGIFactory", "IDXGIObject");
CHAIN(ch_swap, "IDXGISwapChain1", "IDXGISwapChain", "IDXGIDeviceSubObject", "IDXGIObject");

/* DeviceChild::GetDevice for every child */
M(child_GetDevice) { DObj *o = dthis(c); DObj *d = dobj(o->device); if (d) dobj_addref(d); S64(A2, o->device); RET(0); }
M(child_SetName) { RET(0); }
M(child_SetPrivateData) { RET(0); }
M(child_GetPrivateData) { if (A3) S32(A3, 0); RET(0x887a0002u); } /* DXGI_ERROR_NOT_FOUND */
#define CHILD_IMPLS {"GetDevice", child_GetDevice}, {"SetName", child_SetName}, {"SetPrivateData", child_SetPrivateData}, \
    {"GetPrivateData", child_GetPrivateData}, {"SetPrivateDataInterface", child_SetPrivateData}, {"SetPrivateDataInterfaceGraphics", child_SetPrivateData}

/* resources */
M(res_GetType) { S32(A2, dthis(c)->kind); RET(0); }
M(res_GetDesc) { DObj *o = dthis(c); size_t n = o->kind == 1 ? 24 : o->kind == 2 ? 32 : o->kind == 3 ? 44 : 36; memcpy(PTR(A2), o->desc, n); RET(0); }
M(res_SetEvictionPriority) { RET(0); }
M(res_GetEvictionPriority) { RET(0); }
static const DImpl buffer_impls[] = {CHILD_IMPLS, {"GetType", res_GetType}, {"GetDesc", res_GetDesc}, {"SetEvictionPriority", res_SetEvictionPriority}, {"GetEvictionPriority", res_GetEvictionPriority}, {0}};
const DClass cls_buffer = {"Buffer", ch_buffer, buffer_impls, 0};
const DClass cls_tex1d = {"Texture1D", ch_tex1d, buffer_impls, 0};
const DClass cls_tex2d = {"Texture2D", ch_tex2d, buffer_impls, 0};
const DClass cls_tex3d = {"Texture3D", ch_tex3d, buffer_impls, 0};

/* views */
M(view_GetResource) { DObj *o = dthis(c); if (o->res) dobj_addref(o->res); S64(A2, (uint64_t)o->res); RET(0); }
M(view_GetDesc) { DObj *o = dthis(c); memcpy(PTR(A2), o->vdesc, 24); RET(0); }
static const DImpl view_impls[] = {CHILD_IMPLS, {"GetResource", view_GetResource}, {"GetDesc", view_GetDesc}, {0}};
const DClass cls_srv = {"ShaderResourceView", ch_srv, view_impls, 0};
const DClass cls_rtv = {"RenderTargetView", ch_rtv, view_impls, 0};
const DClass cls_dsv = {"DepthStencilView", ch_dsv, view_impls, 0};
const DClass cls_uav = {"UnorderedAccessView", ch_uav, view_impls, 0};

/* shaders, layouts, states, queries */
static const DImpl child_impls[] = {CHILD_IMPLS, {0}};
M(state_GetDesc) { DObj *o = dthis(c); memcpy(PTR(A2), o->desc, o->kind); RET(0); }
static const DImpl state_impls[] = {CHILD_IMPLS, {"GetDesc", state_GetDesc}, {0}};
M(query_GetDataSize) { DObj *o = dthis(c); uint32_t t = L32((uint64_t)o->desc); RET(t == 0 ? 0 : t == 1 || t == 3 ? 8 : t == 2 ? 16 : t == 4 ? 4 : t == 5 ? 88 : 8); }
M(query_GetDesc) { memcpy(PTR(A2), dthis(c)->desc, 8); RET(0); }
static const DImpl query_impls[] = {CHILD_IMPLS, {"GetDataSize", query_GetDataSize}, {"GetDesc", query_GetDesc}, {0}};
const DClass cls_vs = {"VertexShader", ch_vs, child_impls, 0};
const DClass cls_ps = {"PixelShader", ch_ps, child_impls, 0};
const DClass cls_gs = {"GeometryShader", ch_gs, child_impls, 0};
const DClass cls_hs = {"HullShader", ch_hs, child_impls, 0};
const DClass cls_ds = {"DomainShader", ch_ds, child_impls, 0};
const DClass cls_cs = {"ComputeShader", ch_cs, child_impls, 0};
const DClass cls_il = {"InputLayout", ch_il, child_impls, 0};
const DClass cls_blend = {"BlendState", ch_blend, state_impls, 0};
const DClass cls_dss = {"DepthStencilState", ch_dss, state_impls, 0};
const DClass cls_rs = {"RasterizerState", ch_rs, state_impls, 0};
const DClass cls_ss = {"SamplerState", ch_ss, state_impls, 0};
const DClass cls_query = {"Query", ch_query, query_impls, 0};
const DClass cls_pred = {"Predicate", ch_pred, query_impls, 0};
const DClass cls_counter = {"Counter", ch_counter, query_impls, 0};

/* ---------------------------------------------------------------- the device */
static uint64_t g_ctx_guest;
static DObj *g_device, *g_context, *g_dxgidev, *g_adapter, *g_factory;
uint64_t d3d_device(void) { return (uint64_t)g_device; }

static void out_obj(uint64_t out, DObj *o) { if (out) S64(out, (uint64_t)o); }

/* sizes of Xbox D3D11 description structs */
#define SZ_BUFFER 24
#define SZ_TEX1D 32
#define SZ_TEX2D 44
#define SZ_TEX3D 36

static DObj *make_resource(const DClass *cls, int kind, uint64_t desc, size_t dsz, uint64_t init)
{
    DObj *o = dobj_new(cls, (uint64_t)g_device);
    o->kind = (uint32_t)kind;
    memcpy(o->desc, PTR(desc), dsz);
    gfx_resource_create(o, init);
    return o;
}
M(dev_CreateBuffer) { out_obj(A4, make_resource(&cls_buffer, 1, A2, SZ_BUFFER, A3)); RET(0); }
M(dev_CreateTexture1D) { out_obj(A4, make_resource(&cls_tex1d, 2, A2, SZ_TEX1D, A3)); RET(0); }
M(dev_CreateTexture2D) { out_obj(A4, make_resource(&cls_tex2d, 3, A2, SZ_TEX2D, A3)); RET(0); }
M(dev_CreateTexture3D) { out_obj(A4, make_resource(&cls_tex3d, 4, A2, SZ_TEX3D, A3)); RET(0); }

static DObj *make_view(const DClass *cls, int kind, uint64_t res, uint64_t desc)
{
    DObj *o = dobj_new(cls, (uint64_t)g_device);
    o->kind = (uint32_t)kind;
    o->res = dobj(res);
    if (o->res) dobj_addref(o->res);
    if (desc) memcpy(o->vdesc, PTR(desc), 24);
    else gfx_default_view_desc(o);
    gfx_view_create(o, desc != 0);
    return o;
}
M(dev_CreateShaderResourceView) { out_obj(A4, make_view(&cls_srv, 1, A2, A3)); RET(0); }
M(dev_CreateUnorderedAccessView) { out_obj(A4, make_view(&cls_uav, 2, A2, A3)); RET(0); }
M(dev_CreateRenderTargetView) { out_obj(A4, make_view(&cls_rtv, 3, A2, A3)); RET(0); }
M(dev_CreateDepthStencilView) { out_obj(A4, make_view(&cls_dsv, 4, A2, A3)); RET(0); }

M(dev_CreateInputLayout)
{
    /* (elements, count, bytecode, length, out) */
    DObj *o = dobj_new(&cls_il, (uint64_t)g_device);
    uint32_t n = (uint32_t)A3;
    o->extra = malloc(32 * (size_t)n + 1);
    memcpy(o->extra, PTR(A2), 32 * (size_t)n);
    o->kind = n;
    gfx_input_layout_create(o, A4, ARG(5));
    out_obj(ARG(6), o);
    RET(0);
}
static void make_shader(Ctx *c, const DClass *cls, int stage, uint64_t code, uint64_t len, uint64_t out)
{
    (void)c;
    DObj *o = dobj_new(cls, (uint64_t)g_device);
    o->kind = (uint32_t)stage;
    o->shadow = malloc(len);
    memcpy(o->shadow, PTR(code), len);
    o->shadow_size = len;
    {   /* XR_SHADER_DUMP=<dir>: collect every distinct shader blob (stage_hash.dxbc) */
        const char *dir = getenv("XR_SHADER_DUMP");
        if (dir) {
            uint64_t h = 0xcbf29ce484222325ull;
            for (uint64_t i = 0; i < len; i++) h = (h ^ ((uint8_t *)o->shadow)[i]) * 0x100000001b3ull;
            static const char *const stn[] = {"vs", "hs", "ds", "gs", "ps", "cs"};
            char p[512];
            snprintf(p, sizeof p, "%s/%s_%016llx.dxbc", dir, stn[stage], (unsigned long long)h);
            FILE *f = fopen(p, "rb");
            if (f) fclose(f);
            else if ((f = fopen(p, "wb"))) { fwrite(o->shadow, 1, len, f); fclose(f); }
        }
    }
    gfx_shader_create(o);
    out_obj(out, o);
}
M(dev_CreateVertexShader) { make_shader(c, &cls_vs, GFX_VS, A2, A3, ARG(5)); RET(0); }
M(dev_CreatePixelShader) { make_shader(c, &cls_ps, GFX_PS, A2, A3, ARG(5)); RET(0); }
M(dev_CreateGeometryShader) { make_shader(c, &cls_gs, GFX_GS, A2, A3, ARG(5)); RET(0); }
M(dev_CreateHullShader) { make_shader(c, &cls_hs, GFX_HS, A2, A3, ARG(5)); RET(0); }
M(dev_CreateDomainShader) { make_shader(c, &cls_ds, GFX_DS, A2, A3, ARG(5)); RET(0); }
M(dev_CreateComputeShader) { make_shader(c, &cls_cs, GFX_CS, A2, A3, ARG(5)); RET(0); }
M(dev_CreateGeometryShaderWithStreamOutput) { make_shader(c, &cls_gs, GFX_GS, A2, A3, ARG(10)); RET(0); }

/* identical descriptions return the same object (as in D3D11) */
#define STATE_CACHE 4096
static DObj *state_cache[STATE_CACHE];
static int nstate_cache;
static OsMutex state_lock;
static DObj *make_state(const DClass *cls, int kind, uint64_t desc, size_t n)
{
    if (!state_lock.p) os_mutex_init(&state_lock);
    os_mutex_lock(&state_lock);
    for (int i = 0; i < nstate_cache; i++) {
        DObj *s = state_cache[i];
        if (s->cls == cls && s->kind == n && !memcmp(s->desc, PTR(desc), n)) {
            dobj_addref(s);
            os_mutex_unlock(&state_lock);
            return s;
        }
    }
    os_mutex_unlock(&state_lock);
    DObj *o = dobj_new(cls, (uint64_t)g_device);
    os_mutex_lock(&state_lock);
    if (nstate_cache < STATE_CACHE) { state_cache[nstate_cache++] = o; dobj_addref(o); }
    os_mutex_unlock(&state_lock);
    memcpy(o->desc, PTR(desc), n);
    o->kind = (uint32_t)n;
    gfx_state_create(o, kind);
    return o;
}
M(dev_CreateBlendState) { out_obj(A3, make_state(&cls_blend, GFX_BLEND, A2, 264)); RET(0); }
M(dev_CreateDepthStencilState) { out_obj(A3, make_state(&cls_dss, GFX_DEPTH, A2, 52)); RET(0); }
M(dev_CreateRasterizerState) { out_obj(A3, make_state(&cls_rs, GFX_RASTER, A2, 40)); RET(0); }
M(dev_CreateSamplerState) { out_obj(A3, make_state(&cls_ss, GFX_SAMPLER, A2, 52)); RET(0); }
M(dev_CreateQuery) { DObj *o = dobj_new(&cls_query, (uint64_t)g_device); memcpy(o->desc, PTR(A2), 8); out_obj(A3, o); RET(0); }
M(dev_CreatePredicate) { DObj *o = dobj_new(&cls_pred, (uint64_t)g_device); memcpy(o->desc, PTR(A2), 8); out_obj(A3, o); RET(0); }
M(dev_CreateCounter) { DObj *o = dobj_new(&cls_counter, (uint64_t)g_device); memcpy(o->desc, PTR(A2), 8); out_obj(A3, o); RET(0); }
M(dev_CheckFormatSupport) { S32(A3, 0xffffffffu); RET(0); }
M(dev_CheckMultisampleQualityLevels) { S32(A4, (uint32_t)A3 <= 1 ? 1 : 0); RET(0); }
M(dev_CheckFeatureSupport) { memset(PTR(A3), 0, (uint32_t)A4); RET(0); }
M(dev_GetFeatureLevel) { RET(0xb000); }
M(dev_GetCreationFlags) { RET(0); }
M(dev_GetDeviceRemovedReason) { RET(0); }
M(dev_GetImmediateContext) { S64(A2, g_ctx_guest); RET(0); }
M(dev_CreateDeferredContext) { S64(A3, d3d_context_create((uint64_t)g_device, 1)); RET(0); }
M(dev_SetExceptionMode) { RET(0); }
M(dev_GetExceptionMode) { RET(0); }
M(dev_GetPrivateData) { if (A3) S32(A3, 0); RET(0x887a0002u); }
M(dev_SetPrivateData) { RET(0); }

static const DImpl device_impls[] = {
    {"CreateBuffer", dev_CreateBuffer}, {"CreateTexture1D", dev_CreateTexture1D}, {"CreateTexture2D", dev_CreateTexture2D},
    {"CreateTexture3D", dev_CreateTexture3D}, {"CreateShaderResourceView", dev_CreateShaderResourceView},
    {"CreateUnorderedAccessView", dev_CreateUnorderedAccessView}, {"CreateRenderTargetView", dev_CreateRenderTargetView},
    {"CreateDepthStencilView", dev_CreateDepthStencilView}, {"CreateInputLayout", dev_CreateInputLayout},
    {"CreateVertexShader", dev_CreateVertexShader}, {"CreateGeometryShader", dev_CreateGeometryShader},
    {"CreateGeometryShaderWithStreamOutput", dev_CreateGeometryShaderWithStreamOutput}, {"CreatePixelShader", dev_CreatePixelShader},
    {"CreateHullShader", dev_CreateHullShader}, {"CreateDomainShader", dev_CreateDomainShader}, {"CreateComputeShader", dev_CreateComputeShader},
    {"CreateBlendState", dev_CreateBlendState}, {"CreateDepthStencilState", dev_CreateDepthStencilState},
    {"CreateRasterizerState", dev_CreateRasterizerState}, {"CreateSamplerState", dev_CreateSamplerState},
    {"CreateQuery", dev_CreateQuery}, {"CreatePredicate", dev_CreatePredicate}, {"CreateCounter", dev_CreateCounter},
    {"CheckFormatSupport", dev_CheckFormatSupport}, {"CheckMultisampleQualityLevels", dev_CheckMultisampleQualityLevels},
    {"CheckFeatureSupport", dev_CheckFeatureSupport}, {"GetFeatureLevel", dev_GetFeatureLevel}, {"GetCreationFlags", dev_GetCreationFlags},
    {"GetDeviceRemovedReason", dev_GetDeviceRemovedReason}, {"GetImmediateContext", dev_GetImmediateContext},
    {"GetImmediateContextX", dev_GetImmediateContext}, {"CreateDeferredContext", dev_CreateDeferredContext},
    {"CreateDeferredContextX", dev_CreateDeferredContext}, {"SetExceptionMode", dev_SetExceptionMode}, {"GetExceptionMode", dev_GetExceptionMode},
    {"GetPrivateData", dev_GetPrivateData}, {"SetPrivateData", dev_SetPrivateData}, {"SetPrivateDataInterface", dev_SetPrivateData},
    {"SetPrivateDataInterfaceGraphics", dev_SetPrivateData},
    {0}};
static const DClass cls_device = {"DeviceX", ch_device, device_impls, 0};

/* ---------------------------------------------------------------- DXGI */
M(dxgi_GetParent)
{
    DObj *o = dthis(c);
    DObj *p = o == g_dxgidev ? g_adapter : o == g_adapter ? g_factory : g_factory;
    dobj_addref(p);
    S64(A3, (uint64_t)p);
    RET(0);
}
M(dxgi_GetAdapter) { dobj_addref(g_adapter); S64(A2, (uint64_t)g_adapter); RET(0); }
M(dxgi_SetPrivateData) { RET(0); }
M(dxgi_GetDesc) { memset(PTR(A2), 0, 296); RET(0); }
M(dxgi_SetMaxLatency) { RET(0); }
M(dxgi_GetMaxLatency) { S32(A2, 3); RET(0); }
static const DImpl dxgidev_impls[] = {{"GetParent", dxgi_GetParent}, {"GetAdapter", dxgi_GetAdapter}, {"SetPrivateData", dxgi_SetPrivateData},
    {"SetMaximumFrameLatency", dxgi_SetMaxLatency}, {"GetMaximumFrameLatency", dxgi_GetMaxLatency}, {0}};
/* one 1080p output */
CHAIN(ch_output, "IDXGIOutput", "IDXGIObject");
M(out_GetDesc)
{
    uint64_t d = A2;
    memset(PTR(d), 0, 96);
    static const char nm[] = "\\\\.\\DISPLAY1";
    for (int i = 0; nm[i]; i++) S16(d + 2 * i, (uint8_t)nm[i]);
    S32(d + 72, 1920); S32(d + 76, 1080); S32(d + 80, 1);
    RET(0);
}
static const uint32_t modes[][2] = {{1920, 1080}, {1280, 720}};
M(out_GetDisplayModeList)
{
    uint32_t fmt = (uint32_t)A2;
    uint64_t pnum = A4, out = ARG(5);
    uint32_t n = 2;
    if (out) {
        uint32_t cap = L32(pnum) < n ? L32(pnum) : n;
        for (uint32_t i = 0; i < cap; i++) {
            uint64_t m = out + 28 * (uint64_t)i;
            S32(m, modes[i][0]); S32(m + 4, modes[i][1]); S32(m + 8, 60); S32(m + 12, 1); S32(m + 16, fmt); S32(m + 20, 1); S32(m + 24, 0);
        }
        n = cap;
    }
    S32(pnum, n);
    RET(0);
}
M(out_FindClosestMatchingMode)
{
    uint64_t want = A2, out = A3;
    memcpy(PTR(out), PTR(want), 28);
    if (!L32(out)) { S32(out, 1920); S32(out + 4, 1080); }
    S32(out + 8, 60); S32(out + 12, 1);
    RET(0);
}
M(out_WaitForVBlank) { os_sleep_ms(16); RET(0); }
static const DImpl output_impls[] = {{"GetDesc", out_GetDesc}, {"GetDisplayModeList", out_GetDisplayModeList},
    {"FindClosestMatchingMode", out_FindClosestMatchingMode}, {"WaitForVBlank", out_WaitForVBlank},
    {"GetParent", dxgi_GetParent}, {"SetPrivateData", dxgi_SetPrivateData}, {0}};
static const DClass cls_output = {"DXGIOutput", ch_output, output_impls, 0};
static DObj *g_output;
M(adapter_EnumOutputs)
{
    if ((uint32_t)A2 != 0) { S64(A3, 0); RET(0x887a0002u); }
    if (!g_output) g_output = dobj_new(&cls_output, 0);
    dobj_addref(g_output);
    S64(A3, (uint64_t)g_output);
    RET(0);
}
static const DImpl adapter_impls[] = {{"GetParent", dxgi_GetParent}, {"GetDesc", dxgi_GetDesc}, {"EnumOutputs", adapter_EnumOutputs}, {0}};
static const DClass cls_dxgidev = {"DXGIDevice", ch_dxgidev, dxgidev_impls, 0};
static const DClass cls_adapter = {"DXGIAdapter", ch_adapter, adapter_impls, 0};

/* swap chain */
typedef struct SwapState { DObj *buffers[3]; uint32_t w, h, fmt, count; uint64_t frames; } SwapState;
M(swap_GetBuffer)
{
    DObj *o = dthis(c);
    SwapState *s = o->extra;
    uint32_t i = (uint32_t)A2 % (s->count ? s->count : 1);
    dobj_addref(s->buffers[i]);
    S64(A4, (uint64_t)s->buffers[i]);
    RET(0);
}
/* Pace presents to the requested sync interval. The host swap chain does not
 * block when the window is occluded or not composed, and the title expects
 * Present(1) to wait for vblank like it does on the console. */
static void pace(uint32_t sync)
{
    static uint64_t next_ns, period_ns;
    if (!period_ns) {
        const char *r = getenv("XR_REFRESH");
        int hz = r ? atoi(r) : 60;
        period_ns = hz > 0 ? 1000000000ull / (uint64_t)hz : 0;
    }
    if (!sync || !period_ns) return;
    uint64_t now = os_ticks_ns(), target = next_ns;
    if (now < target) {
        if (target - now > 2000000) os_sleep_ms((uint32_t)((target - now - 1500000) / 1000000));
        while ((now = os_ticks_ns()) < target) os_yield();
    }
    /* next deadline; do not accumulate debt after a slow frame */
    next_ns = (target + sync * period_ns > now) ? target + sync * period_ns : now + sync * period_ns;
}

M(swap_Present)
{
    DObj *o = dthis(c);
    SwapState *s = o->extra;
    s->frames++;
    if (s->frames == 1 || s->frames == 1000) xr_log("[d3d] Present(sync %u, flags %x) frame %u\n", (uint32_t)A2, (uint32_t)A3, s->frames);
    gfx_present(o, s->buffers[0], (uint32_t)A2);
    pace((uint32_t)A2);
    RET(0);
}
M(swap_Present1) { DObj *o = dthis(c); SwapState *s = o->extra; s->frames++; gfx_present(o, s->buffers[0], (uint32_t)A2); pace((uint32_t)A2); RET(0); }
M(swap_GetDesc1)
{
    DObj *o = dthis(c);
    SwapState *s = o->extra;
    memset(PTR(A2), 0, 48);
    S32(A2, s->w); S32(A2 + 4, s->h); S32(A2 + 8, s->fmt); S32(A2 + 16, 1); S32(A2 + 24, 0x20); S32(A2 + 28, s->count);
    RET(0);
}
M(swap_ResizeBuffers) { RET(0); }
M(swap_GetDevice) { dobj_addref(g_device); S64(A3, (uint64_t)g_device); RET(0); }
static const DImpl swap_impls[] = {{"GetBuffer", swap_GetBuffer}, {"Present", swap_Present}, {"Present1", swap_Present1},
                                   {"GetDesc1", swap_GetDesc1}, {"ResizeBuffers", swap_ResizeBuffers}, {"GetDevice", swap_GetDevice},
                                   {"SetPrivateData", dxgi_SetPrivateData}, {"GetParent", dxgi_GetParent}, {0}};
static const DClass cls_swap = {"SwapChain", ch_swap, swap_impls, 0};

M(factory_CreateSwapChainForCoreWindow)
{
    /* (device, window, desc1, restrictOutput, out) */
    uint64_t d = A4;
    SwapState *s = calloc(1, sizeof *s);
    s->w = L32(d); s->h = L32(d + 4); s->fmt = L32(d + 8);
    s->count = L32(d + 28);
    if (!s->w) { s->w = 1920; s->h = 1080; }
    if (!s->count || s->count > 3) s->count = 2;
    DObj *o = dobj_new(&cls_swap, (uint64_t)g_device);
    o->extra = s;
    xr_log("[d3d] CreateSwapChainForCoreWindow %ux%u format %u buffers %u\n", s->w, s->h, s->fmt, s->count);
    for (uint32_t i = 0; i < s->count; i++) {
        uint8_t td[SZ_TEX2D] = {0};
        S32((uint64_t)td, s->w); S32((uint64_t)td + 4, s->h); S32((uint64_t)td + 8, 1); S32((uint64_t)td + 12, 1);
        S32((uint64_t)td + 16, s->fmt); S32((uint64_t)td + 20, 1); S32((uint64_t)td + 32, 0x20 | 0x8); /* RT | SRV */
        s->buffers[i] = make_resource(&cls_tex2d, 3, (uint64_t)td, SZ_TEX2D, 0);
    }
    gfx_swapchain_create(o, s->w, s->h, s->fmt);
    S64(ARG(6), (uint64_t)o);
    RET(0);
}
static const DImpl factory_impls[] = {{"CreateSwapChainForCoreWindow", factory_CreateSwapChainForCoreWindow},
                                      {"SetPrivateData", dxgi_SetPrivateData}, {"GetParent", dxgi_GetParent}, {0}};
static const DClass cls_factory = {"DXGIFactory", ch_factory, factory_impls, 0};

/* QueryInterface across separate objects (device <-> DXGI device) */
int d3d_query_extra(DObj *o, const uint8_t *iid, uint64_t *out)
{
    const DIfaceMeta *m = 0;
    for (const DIfaceMeta *k = d3d_meta; k->name; k++) if (k->has_iid && !memcmp(k->iid, iid, 16)) m = k;
    if (!m) return 0;
    DObj *t = 0;
    if (!strncmp(m->name, "IDXGIDevice", 11)) t = g_dxgidev;
    else if (!strncmp(m->name, "ID3D11Device", 12) && !strstr(m->name, "Context")) t = g_device;
    if (!t || t == o) return 0;
    dobj_addref(t);
    *out = (uint64_t)t;
    return 1;
}

HLE(D3D11CreateDevice)
{
    /* (adapter, driverType, software, flags, featureLevels, nLevels, sdk, ppDevice, pLevel, ppContext) */
    uint64_t ppdev = ARG(8), plevel = ARG(9), ppctx = ARG(10);
    if (!g_device) {
        g_device = dobj_new(&cls_device, 0);
        g_device->device = (uint64_t)g_device;
        g_ctx_guest = d3d_context_create((uint64_t)g_device, 0);
        g_context = (DObj *)(uintptr_t)L64(g_ctx_guest + XCTX_PRIV);
        g_dxgidev = dobj_new(&cls_dxgidev, (uint64_t)g_device);
        g_adapter = dobj_new(&cls_adapter, (uint64_t)g_device);
        g_factory = dobj_new(&cls_factory, (uint64_t)g_device);
        gfx_init(g_context);
        xr_log("[d3d] D3D11CreateDevice (flags %x)\n", (uint32_t)A4);
    }
    if (ppdev) { dobj_addref(g_device); S64(ppdev, (uint64_t)g_device); }
    if (ppctx) S64(ppctx, g_ctx_guest);
    if (plevel) S32(plevel, 0xb000);
    RET(0);
}

const HleEntry hle_d3d_table[] = {REG(D3D11CreateDevice), {0, 0}};
