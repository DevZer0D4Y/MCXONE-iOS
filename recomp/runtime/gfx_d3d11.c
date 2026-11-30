/* Windows bring-up backend: executes the title's D3D11.x stream on desktop
 * Direct3D 11 and shows the swap chain in a window.  (iOS uses gfx_metal.) */
#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include "gfx.h"
#include "gfx_format.h"
#include "input.h"

static ID3D11Device *dev;
static ID3D11Device1 *dev1;
static ID3D11DeviceContext *ctx;
static ID3D11DeviceContext1 *ctx1;
static IDXGISwapChain1 *swap;
static HWND hwnd;
static OsMutex ctx_lock;     /* the D3D11 immediate context is not free-threaded */
static uint64_t frames, draws, failures;

const char *gfx_backend_name(void) { return "d3d11"; }

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    switch (msg) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: xr_input_key((int)w, 1); return 0;
    case WM_KEYUP: case WM_SYSKEYUP: xr_input_key((int)w, 0); return 0;
    case WM_LBUTTONDOWN: xr_input_key(VK_LBUTTON, 1); return 0;
    case WM_LBUTTONUP: xr_input_key(VK_LBUTTON, 0); return 0;
    case WM_RBUTTONDOWN: xr_input_key(VK_RBUTTON, 1); return 0;
    case WM_RBUTTONUP: xr_input_key(VK_RBUTTON, 0); return 0;
    case WM_CLOSE: os_exit(0);
    }
    return DefWindowProcW(h, msg, w, l);
}

static ID3D11InfoQueue *iq;
static void drain_debug(void)
{
    if (!iq) return;
    UINT64 n = ID3D11InfoQueue_GetNumStoredMessages(iq);
    for (UINT64 i = 0; i < n && i < 64; i++) {
        SIZE_T len = 0;
        ID3D11InfoQueue_GetMessage(iq, i, 0, &len);
        D3D11_MESSAGE *m = malloc(len);
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(iq, i, m, &len)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
            xr_log("[d3d11 debug] %.*s\n", (int)m->DescriptionByteLength, m->pDescription);
        free(m);
    }
    ID3D11InfoQueue_ClearStoredMessages(iq);
}
static void fail(const char *what, HRESULT hr)
{
    if (failures++ < 40) {
        xr_log("[d3d11] %s failed: 0x%08x\n", what, (unsigned)hr);
        if (hr == (HRESULT)0x887a0005) xr_log("[d3d11] device removed reason 0x%08x\n", (unsigned)ID3D11Device_GetDeviceRemovedReason(dev));
        drain_debug();
    }
}

void gfx_init(DObj *context)
{
    (void)context;
    os_mutex_init(&ctx_lock);
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"mcxr";
    wc.hCursor = LoadCursor(0, IDC_ARROW);
    RegisterClassW(&wc);
    RECT r = {0, 0, 1280, 720};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    hwnd = CreateWindowW(L"mcxr", L"Minecraft: Xbox One Edition (recompiled)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0, got;
    UINT flags = getenv("XR_D3D_DEBUG") ? D3D11_CREATE_DEVICE_DEBUG : 0;
    HRESULT hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, flags, &fl, 1, D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (FAILED(hr) && flags) { xr_log("[d3d11] debug layer unavailable\n"); flags = 0; hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, &fl, 1, D3D11_SDK_VERSION, &dev, &got, &ctx); }
    if (FAILED(hr)) xr_fatal(0, "D3D11CreateDevice failed 0x%08x", (unsigned)hr);
    ID3D11Device_QueryInterface(dev, &IID_ID3D11Device1, (void **)&dev1);
    if (flags) ID3D11Device_QueryInterface(dev, &IID_ID3D11InfoQueue, (void **)&iq);
    ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&ctx1);
    xr_log("[d3d11] desktop device ready (window 1280x720)\n");
}

void gfx_swapchain_create(DObj *sw, uint32_t w, uint32_t h, uint32_t fmt)
{
    (void)sw;
    IDXGIDevice *xd;
    IDXGIAdapter *ad;
    IDXGIFactory2 *fac;
    ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd);
    IDXGIDevice_GetAdapter(xd, &ad);
    IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&fac);
    DXGI_SWAP_CHAIN_DESC1 d = {0};
    d.Width = w; d.Height = h;
    d.Format = (fmt == 29 || fmt == 91) ? DXGI_FORMAT_R8G8B8A8_UNORM : (DXGI_FORMAT)fmt;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_STRETCH;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)dev, hwnd, &d, 0, 0, &swap);
    if (FAILED(hr)) fail("CreateSwapChainForHwnd", hr);
    IDXGIFactory2_Release(fac);
    IDXGIAdapter_Release(ad);
    IDXGIDevice_Release(xd);
}

/* ---------------------------------------------------------------- resources */
#define XBOX_MISC_MASK (D3D11_RESOURCE_MISC_GENERATE_MIPS | D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | \
                        D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_RESOURCE_CLAMP)
static uint32_t res_subresources(DObj *r)
{
    if (r->kind == 3) { uint32_t m = L32((uint64_t)r->desc + 8), a = L32((uint64_t)r->desc + 12); return (m ? m : 1) * (a ? a : 1); }
    if (r->kind == 2) { uint32_t m = L32((uint64_t)r->desc + 4), a = L32((uint64_t)r->desc + 8); return (m ? m : 1) * (a ? a : 1); }
    if (r->kind == 4) { uint32_t m = L32((uint64_t)r->desc + 12); return m ? m : 1; }
    return 1;
}
void gfx_resource_create(DObj *r, uint64_t init)
{
    HRESULT hr = E_FAIL;
    const D3D11_SUBRESOURCE_DATA *sd = init ? (const D3D11_SUBRESOURCE_DATA *)(uintptr_t)init : 0;
    if (r->kind == 1) {
        D3D11_BUFFER_DESC d;
        memcpy(&d, r->desc, sizeof d);
        d.MiscFlags &= XBOX_MISC_MASK;
        if (d.Usage == D3D11_USAGE_DYNAMIC) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (d.ByteWidth == 0) d.ByteWidth = 16;
        if (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER) d.ByteWidth = (d.ByteWidth + 15) & ~15u;
        hr = ID3D11Device_CreateBuffer(dev, &d, sd, (ID3D11Buffer **)&r->be);
        r->shadow_size = d.ByteWidth;
    } else if (r->kind == 2) {
        D3D11_TEXTURE1D_DESC d;
        memcpy(&d, r->desc, sizeof d);
        d.MiscFlags &= XBOX_MISC_MASK;
        hr = ID3D11Device_CreateTexture1D(dev, &d, sd, (ID3D11Texture1D **)&r->be);
    } else if (r->kind == 3) {
        D3D11_TEXTURE2D_DESC d;
        memcpy(&d, r->desc, sizeof d);
        d.MiscFlags &= XBOX_MISC_MASK;
        if (d.SampleDesc.Count == 0) d.SampleDesc.Count = 1;
        if (d.SampleDesc.Quality == 0xffffffffu) d.SampleDesc.Quality = 0;
        if (d.Usage == D3D11_USAGE_DYNAMIC) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        hr = ID3D11Device_CreateTexture2D(dev, &d, sd, (ID3D11Texture2D **)&r->be);
        if (xr_trace) xr_log("[d3d11] texture %ux%u fmt %u mips %u usage %u bind %x init %p\n", d.Width, d.Height, d.Format, d.MipLevels, d.Usage, d.BindFlags, (void *)sd);
        r->shadow_size = (uint64_t)fmt_row_bytes(d.Format, d.Width) * fmt_rows(d.Format, d.Height) * (d.ArraySize ? d.ArraySize : 1);
    } else if (r->kind == 4) {
        D3D11_TEXTURE3D_DESC d;
        memcpy(&d, r->desc, sizeof d);
        d.MiscFlags &= XBOX_MISC_MASK;
        hr = ID3D11Device_CreateTexture3D(dev, &d, sd, (ID3D11Texture3D **)&r->be);
    }
    if (FAILED(hr)) {
        char b[96];
        snprintf(b, sizeof b, "create resource kind %u (fmt %u bind %x)", r->kind, L32((uint64_t)r->desc + (r->kind == 3 ? 16 : 12)),
                 L32((uint64_t)r->desc + (r->kind == 1 ? 8 : r->kind == 3 ? 32 : 20)));
        fail(b, hr);
    }
    (void)res_subresources;
}

void gfx_default_view_desc(DObj *v) { (void)v; }
void gfx_view_create(DObj *v, int has_desc)
{
    if (!v->res || !v->res->be) return;
    ID3D11Resource *res = (ID3D11Resource *)v->res->be;
    HRESULT hr = E_FAIL;
    const void *d = has_desc ? v->vdesc : 0;
    switch (v->kind) {
    case 1: hr = ID3D11Device_CreateShaderResourceView(dev, res, d, (ID3D11ShaderResourceView **)&v->be); break;
    case 2: hr = ID3D11Device_CreateUnorderedAccessView(dev, res, d, (ID3D11UnorderedAccessView **)&v->be); break;
    case 3: hr = ID3D11Device_CreateRenderTargetView(dev, res, d, (ID3D11RenderTargetView **)&v->be); break;
    case 4: hr = ID3D11Device_CreateDepthStencilView(dev, res, d, (ID3D11DepthStencilView **)&v->be); break;
    }
    if (FAILED(hr)) fail(v->kind == 1 ? "CreateShaderResourceView" : v->kind == 3 ? "CreateRenderTargetView" : v->kind == 4 ? "CreateDepthStencilView" : "CreateUAV", hr);
}

void gfx_input_layout_create(DObj *il, uint64_t code, uint64_t len)
{
    HRESULT hr = ID3D11Device_CreateInputLayout(dev, (const D3D11_INPUT_ELEMENT_DESC *)il->extra, il->kind, PTR(code), (SIZE_T)len,
                                                (ID3D11InputLayout **)&il->be);
    if (FAILED(hr)) fail("CreateInputLayout", hr);
}

void gfx_shader_create(DObj *s)
{
    HRESULT hr = E_FAIL;
    const void *b = s->shadow;
    SIZE_T n = (SIZE_T)s->shadow_size;
    void *repl = 0;
    {   /* XR_SHADER_REPLACE=<dir>: use translated shaders (<stage>_<fnv64>.cso) to validate the DXBC translator */
        const char *dir = getenv("XR_SHADER_REPLACE");
        const char *only = getenv("XR_SHADER_REPLACE_STAGE");
        static const char *const stn0[] = {"vs", "hs", "ds", "gs", "ps", "cs"};
        if (dir && only && strcmp(only, stn0[s->kind])) dir = 0;
        if (dir) {
            uint64_t h = 0xcbf29ce484222325ull;
            for (SIZE_T i = 0; i < n; i++) h = (h ^ ((const uint8_t *)b)[i]) * 0x100000001b3ull;
            static const char *const stn[] = {"vs", "hs", "ds", "gs", "ps", "cs"};
            char p[512];
            snprintf(p, sizeof p, "%s/%s_%016llx.cso", dir, stn[s->kind], (unsigned long long)h);
            FILE *f = fopen(p, "rb");
            if (f) {
                fseek(f, 0, SEEK_END);
                long len = ftell(f);
                fseek(f, 0, SEEK_SET);
                repl = malloc((size_t)len);
                if (fread(repl, 1, (size_t)len, f) == (size_t)len) { b = repl; n = (SIZE_T)len; }
                fclose(f);
                xr_log("[d3d11] using translated shader %s\n", p);
            } else xr_log("[d3d11] no translated shader %s (original used)\n", p);
        }
    }
    switch (s->kind) {
    case GFX_VS: hr = ID3D11Device_CreateVertexShader(dev, b, n, 0, (ID3D11VertexShader **)&s->be); break;
    case GFX_PS: hr = ID3D11Device_CreatePixelShader(dev, b, n, 0, (ID3D11PixelShader **)&s->be); break;
    case GFX_GS: hr = ID3D11Device_CreateGeometryShader(dev, b, n, 0, (ID3D11GeometryShader **)&s->be); break;
    case GFX_HS: hr = ID3D11Device_CreateHullShader(dev, b, n, 0, (ID3D11HullShader **)&s->be); break;
    case GFX_DS: hr = ID3D11Device_CreateDomainShader(dev, b, n, 0, (ID3D11DomainShader **)&s->be); break;
    case GFX_CS: hr = ID3D11Device_CreateComputeShader(dev, b, n, 0, (ID3D11ComputeShader **)&s->be); break;
    }
    if (FAILED(hr)) {
        char nm[64];
        snprintf(nm, sizeof nm, "create shader stage %u (%llu bytes)", s->kind, (unsigned long long)n);
        fail(nm, hr);
    }
    free(repl);
}

void gfx_state_create(DObj *st, int kind)
{
    HRESULT hr = E_FAIL;
    switch (kind) {
    case GFX_BLEND: hr = ID3D11Device_CreateBlendState(dev, (const D3D11_BLEND_DESC *)st->desc, (ID3D11BlendState **)&st->be); break;
    case GFX_DEPTH: hr = ID3D11Device_CreateDepthStencilState(dev, (const D3D11_DEPTH_STENCIL_DESC *)st->desc, (ID3D11DepthStencilState **)&st->be); break;
    case GFX_RASTER: hr = ID3D11Device_CreateRasterizerState(dev, (const D3D11_RASTERIZER_DESC *)st->desc, (ID3D11RasterizerState **)&st->be); break;
    case GFX_SAMPLER: hr = ID3D11Device_CreateSamplerState(dev, (const D3D11_SAMPLER_DESC *)st->desc, (ID3D11SamplerState **)&st->be); break;
    }
    if (FAILED(hr)) fail("create state", hr);
}

/* ---------------------------------------------------------------- draws */
static void *be(DObj *o) { return o ? o->be : 0; }
static void apply(GfxState *s)
{
    /* bind outputs first so last pass's render targets can become inputs */
    {
        ID3D11RenderTargetView *rt0[GFX_MAX_RT];
        for (int i = 0; i < GFX_MAX_RT; i++) rt0[i] = be(s->rtv[i]);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, GFX_MAX_RT, rt0, be(s->dsv));
    }
    for (int st = 0; st < GFX_STAGES; st++) {
        GfxStage *g = &s->st[st];
        ID3D11Buffer *cb[GFX_MAX_CB];
        UINT first[GFX_MAX_CB], num[GFX_MAX_CB];
        int use1 = 0;
        for (int i = 0; i < GFX_MAX_CB; i++) {
            cb[i] = be(g->cb[i]);
            first[i] = g->cb_first[i];
            num[i] = g->cb_num[i] ? g->cb_num[i] : 4096;
            if (g->cb_num[i]) use1 = 1;
        }
        ID3D11ShaderResourceView *srv[GFX_MAX_SRV];
        for (int i = 0; i < GFX_MAX_SRV; i++) srv[i] = be(g->srv[i]);
        ID3D11SamplerState *ss[GFX_MAX_SAMP];
        for (int i = 0; i < GFX_MAX_SAMP; i++) ss[i] = be(g->samp[i]);
#define STG(P, T)                                                                                      \
        ID3D11DeviceContext_##P##SetShader(ctx, (T *)be(g->shader), 0, 0);                            \
        if (use1 && ctx1) ID3D11DeviceContext1_##P##SetConstantBuffers1(ctx1, 0, GFX_MAX_CB, cb, first, num); \
        else ID3D11DeviceContext_##P##SetConstantBuffers(ctx, 0, GFX_MAX_CB, cb);                    \
        ID3D11DeviceContext_##P##SetShaderResources(ctx, 0, GFX_MAX_SRV, srv);                        \
        ID3D11DeviceContext_##P##SetSamplers(ctx, 0, GFX_MAX_SAMP, ss)
        switch (st) {
        case GFX_VS: STG(VS, ID3D11VertexShader); break;
        case GFX_HS: STG(HS, ID3D11HullShader); break;
        case GFX_DS: STG(DS, ID3D11DomainShader); break;
        case GFX_GS: STG(GS, ID3D11GeometryShader); break;
        case GFX_PS: STG(PS, ID3D11PixelShader); break;
        case GFX_CS: STG(CS, ID3D11ComputeShader); break;
        }
#undef STG
    }
    ID3D11DeviceContext_IASetInputLayout(ctx, be(s->layout));
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, (D3D11_PRIMITIVE_TOPOLOGY)s->topology);
    ID3D11Buffer *vb[GFX_MAX_VB];
    for (int i = 0; i < GFX_MAX_VB; i++) vb[i] = be(s->vb[i]);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, GFX_MAX_VB, vb, s->vb_stride, s->vb_offset);
    ID3D11DeviceContext_IASetIndexBuffer(ctx, be(s->ib), (DXGI_FORMAT)(s->ib_format ? s->ib_format : DXGI_FORMAT_R16_UINT), s->ib_offset);
    ID3D11RenderTargetView *rt[GFX_MAX_RT];
    for (int i = 0; i < GFX_MAX_RT; i++) rt[i] = be(s->rtv[i]);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, GFX_MAX_RT, rt, be(s->dsv));
    ID3D11DeviceContext_OMSetBlendState(ctx, be(s->blend), s->blend_factor, s->sample_mask);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, be(s->depth), s->stencil_ref);
    ID3D11DeviceContext_RSSetState(ctx, be(s->raster));
    ID3D11DeviceContext_RSSetViewports(ctx, s->nvp, (const D3D11_VIEWPORT *)s->vp);
    ID3D11DeviceContext_RSSetScissorRects(ctx, s->nsc, (const D3D11_RECT *)s->sc);
}
static int drawlog = -1;
static void log_draw(GfxState *s, int kind, uint32_t count, uint32_t inst)
{
    if (drawlog < 0) drawlog = getenv("XR_DRAWLOG") ? atoi(getenv("XR_DRAWLOG")) : 0;
    if (drawlog <= 0) return;
    drawlog--;
    int ncb = 0, nsrv = 0;
    for (int i = 0; i < GFX_MAX_CB; i++) ncb += s->st[GFX_VS].cb[i] != 0;
    for (int i = 0; i < GFX_MAX_SRV; i++) nsrv += s->st[GFX_PS].srv[i] != 0;
    DObj *t0 = s->st[GFX_PS].srv[0] ? s->st[GFX_PS].srv[0]->res : 0;
    if (count == 0) {
        static int bt_done;
        XrThread *th = xr_thread_current();
        if (!bt_done++ && th) { xr_log("[draw] zero-count draw, guest stack:\n"); xr_backtrace(&th->ctx); }
    }
    if (t0 && t0->kind == 3) {
        xr_log("[draw]   ps srv0 texture %ux%u fmt %u (%p)\n", L32((uint64_t)t0->desc), L32((uint64_t)t0->desc + 4), L32((uint64_t)t0->desc + 16), (void *)t0);
        const char *dir = getenv("XR_TEXDUMP_DIR");
        static void *dumped[256];
        static int ndumped;
        int seen = 0;
        for (int i = 0; i < ndumped; i++) seen |= dumped[i] == t0;
        if (dir && !seen && ndumped < 256 && L32((uint64_t)t0->desc + 16) == 28) {
            dumped[ndumped++] = t0;
            char path[512];
            snprintf(path, sizeof path, "%s/tex_%02d_%ux%u.bmp", dir, ndumped, L32((uint64_t)t0->desc), L32((uint64_t)t0->desc + 4));
            extern void gfx_d3d11_screenshot(DObj *bb, const char *path);
            gfx_d3d11_screenshot(t0, path);
        }
    }
    xr_log("[draw] kind %d count %u inst %u topo %u vs %p(%p) ps %p(%p) il %p vb0 %p/%u ib %p fmt %u | vscb %d pssrv %d rt0 %p(%p) dsv %p vp %ux %.0fx%.0f blend %p depth %p rs %p\n",
           kind, count, inst, s->topology, (void *)s->st[GFX_VS].shader, s->st[GFX_VS].shader ? s->st[GFX_VS].shader->be : 0,
           (void *)s->st[GFX_PS].shader, s->st[GFX_PS].shader ? s->st[GFX_PS].shader->be : 0, (void *)s->layout, (void *)s->vb[0], s->vb_stride[0],
           (void *)s->ib, s->ib_format, ncb, nsrv, (void *)s->rtv[0], s->rtv[0] ? s->rtv[0]->be : 0, (void *)s->dsv, s->nvp,
           s->nvp ? s->vp[0].w : 0.f, s->nvp ? s->vp[0].h : 0.f, (void *)s->blend, (void *)s->depth, (void *)s->raster);
}
void gfx_draw(GfxState *s, int kind, uint32_t count, uint32_t inst, uint32_t first, int32_t bv, uint32_t fi)
{
    log_draw(s, kind, count, inst);
    os_mutex_lock(&ctx_lock);
    apply(s);
    switch (kind) {
    case GFX_DRAW: ID3D11DeviceContext_Draw(ctx, count, first); break;
    case GFX_DRAW_INDEXED: ID3D11DeviceContext_DrawIndexed(ctx, count, first, bv); break;
    case GFX_DRAW_INSTANCED: ID3D11DeviceContext_DrawInstanced(ctx, count, inst, first, fi); break;
    case GFX_DRAW_INDEXED_INSTANCED: ID3D11DeviceContext_DrawIndexedInstanced(ctx, count, inst, first, bv, fi); break;
    }
    draws++;
    os_mutex_unlock(&ctx_lock);
}
void gfx_dispatch(GfxState *s, uint32_t x, uint32_t y, uint32_t z)
{
    os_mutex_lock(&ctx_lock);
    apply(s);
    ID3D11UnorderedAccessView *u[GFX_MAX_UAV];
    for (int i = 0; i < GFX_MAX_UAV; i++) u[i] = be(s->uav[i]);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, GFX_MAX_UAV, u, 0);
    ID3D11DeviceContext_Dispatch(ctx, x, y, z);
    os_mutex_unlock(&ctx_lock);
}
void gfx_clear_rtv(DObj *v, const float color[4])
{
    if (!be(v)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, v->be, color);
    os_mutex_unlock(&ctx_lock);
}
void gfx_clear_dsv(DObj *v, uint32_t flags, float depth, uint8_t stencil)
{
    if (!be(v)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, v->be, flags, depth, stencil);
    os_mutex_unlock(&ctx_lock);
}
void *gfx_map(DObj *r, uint32_t sub, uint32_t type, uint32_t *rp, uint32_t *dp)
{
    if (!be(r)) return 0;
    D3D11_MAPPED_SUBRESOURCE m;
    os_mutex_lock(&ctx_lock);
    HRESULT hr = ID3D11DeviceContext_Map(ctx, r->be, sub, (D3D11_MAP)type, 0, &m);
    os_mutex_unlock(&ctx_lock);
    if (FAILED(hr)) { fail("Map", hr); return 0; }
    *rp = m.RowPitch;
    *dp = m.DepthPitch;
    return m.pData;
}
void gfx_unmap(DObj *r, uint32_t sub)
{
    if (!be(r)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_Unmap(ctx, r->be, sub);
    os_mutex_unlock(&ctx_lock);
}
void gfx_update_subresource(DObj *r, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp)
{
    if (xr_trace && r)
        xr_log("[d3d11] UpdateSubresource kind %u %ux%u fmt %u sub %u box %s %u,%u-%u,%u rp %u\n", r->kind, L32((uint64_t)r->desc),
               r->kind == 3 ? L32((uint64_t)r->desc + 4) : 0, r->kind == 3 ? L32((uint64_t)r->desc + 16) : 0, sub, box ? "y" : "n",
               box ? box[0] : 0, box ? box[1] : 0, box ? box[3] : 0, box ? box[4] : 0, rp);
    if (!be(r)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_UpdateSubresource(ctx, r->be, sub, (const D3D11_BOX *)box, data, rp, dp);
    os_mutex_unlock(&ctx_lock);
}
void gfx_copy_resource(DObj *d, DObj *s)
{
    if (!be(d) || !be(s)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_CopyResource(ctx, d->be, s->be);
    os_mutex_unlock(&ctx_lock);
}
void gfx_copy_subresource_region(DObj *d, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, DObj *s, uint32_t ss, const uint32_t *box)
{
    if (!be(d) || !be(s)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_CopySubresourceRegion(ctx, d->be, ds, x, y, z, s->be, ss, (const D3D11_BOX *)box);
    os_mutex_unlock(&ctx_lock);
}
void gfx_generate_mips(DObj *v)
{
    if (!be(v)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_GenerateMips(ctx, v->be);
    os_mutex_unlock(&ctx_lock);
}

void gfx_present(DObj *sw, DObj *bb, uint32_t sync)
{
    (void)sw;
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if (!swap || !be(bb)) return;
    os_mutex_lock(&ctx_lock);
    ID3D11Texture2D *back;
    if (SUCCEEDED(IDXGISwapChain1_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&back))) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)back, bb->be);
        ID3D11Texture2D_Release(back);
    }
    HRESULT hr = IDXGISwapChain1_Present(swap, sync ? 1 : 0, 0);
    os_mutex_unlock(&ctx_lock);
    if (FAILED(hr)) fail("Present", hr);
    frames++;
    drain_debug();
    {
        const char *f = getenv("XR_DRAWLOG_FRAME");
        if (f) {
            if (frames + 1 == (uint64_t)atoll(f)) { drawlog = 2000; xr_log("[draw] ---- frame %llu ----\n", (unsigned long long)frames + 1); }
            else if (frames == (uint64_t)atoll(f)) drawlog = 0;
        }
    }
    if (frames <= 3 || frames % 600 == 0) xr_log("[d3d11] frame %llu (%llu draws)\n", (unsigned long long)frames, (unsigned long long)draws);
    /* XR_SHOT_EVERY=<seconds>: numbered screenshots shot_<n>.bmp in XR_SHOT_DIR */
    {
        static uint64_t next_ns;
        static int shot_n;
        const char *ev = getenv("XR_SHOT_EVERY");
        uint64_t now = os_ticks_ns();
        if (ev && now >= next_ns) {
            if (next_ns) {
                char path[512];
                snprintf(path, sizeof path, "%s/shot_%02d.bmp", getenv("XR_SHOT_DIR") ? getenv("XR_SHOT_DIR") : ".", shot_n++);
                extern void gfx_d3d11_screenshot(DObj *bb, const char *path);
                gfx_d3d11_screenshot(bb, path);
            }
            next_ns = now + (uint64_t)(atof(ev) * 1e9);
        }
    }
    if (getenv("XR_SHOT_FRAME") && frames == (uint64_t)atoi(getenv("XR_SHOT_FRAME"))) {
        extern void gfx_d3d11_screenshot(DObj *bb, const char *path);
        gfx_d3d11_screenshot(bb, getenv("XR_SHOT") ? getenv("XR_SHOT") : "frame.bmp");
    }
}

/* write the back buffer as a BMP (for verification without watching the window) */
void gfx_d3d11_screenshot(DObj *bb, const char *path)
{
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)bb->be, &d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D *st;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, 0, &st))) return;
    os_mutex_lock(&ctx_lock);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, bb->be);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        FILE *f = fopen(path, "wb");
        if (f) {
            uint32_t w = d.Width, h = d.Height, row = w * 3, pad = (4 - row % 4) % 4, size = 54 + (row + pad) * h;
            uint8_t hdr[54] = {'B', 'M'};
            memcpy(hdr + 2, &size, 4); hdr[10] = 54; hdr[14] = 40;
            memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); hdr[26] = 1; hdr[28] = 24;
            fwrite(hdr, 1, 54, f);
            uint8_t *line = malloc(row + pad + 4);
            int bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            for (int y = (int)h - 1; y >= 0; y--) {
                const uint8_t *src = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                for (uint32_t x = 0; x < w; x++) {
                    uint8_t r = src[4 * x], g = src[4 * x + 1], b = src[4 * x + 2];
                    if (bgra) { uint8_t t = r; r = b; b = t; }
                    line[3 * x] = b; line[3 * x + 1] = g; line[3 * x + 2] = r;
                }
                memset(line + row, 0, pad);
                fwrite(line, 1, row + pad, f);
            }
            free(line);
            fclose(f);
            xr_log("[d3d11] screenshot %s\n", path);
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    os_mutex_unlock(&ctx_lock);
    ID3D11Texture2D_Release(st);
}
#endif
