/* Backend without output: keeps CPU memory for map/unmap so the title runs. */
#include "gfx.h"

const char *gfx_backend_name(void) { return "null"; }
void gfx_init(DObj *context) { (void)context; }
static uint64_t res_bytes(DObj *r)
{
    if (r->kind == 1) return L32((uint64_t)r->desc);                      /* buffer ByteWidth */
    uint64_t w = L32((uint64_t)r->desc), h = r->kind >= 3 ? L32((uint64_t)r->desc + 4) : 1;
    return w * h * 16 + 4096;
}
void gfx_resource_create(DObj *res, uint64_t init)
{
    res->shadow_size = res_bytes(res);
    res->shadow = calloc(1, (size_t)res->shadow_size);
    if (init && res->kind == 1 && L64(init)) memcpy(res->shadow, PTR(L64(init)), (size_t)res->shadow_size);
}
void gfx_default_view_desc(DObj *view) { (void)view; }
void gfx_view_create(DObj *view, int has_desc) { (void)view; (void)has_desc; }
void gfx_input_layout_create(DObj *layout, uint64_t code, uint64_t len) { (void)layout; (void)code; (void)len; }
void gfx_shader_create(DObj *shader) { (void)shader; }
void gfx_state_create(DObj *state, int kind) { (void)state; (void)kind; }
void gfx_swapchain_create(DObj *swap, uint32_t w, uint32_t h, uint32_t fmt) { (void)swap; (void)w; (void)h; (void)fmt; }
static uint64_t frames, draws;
void gfx_present(DObj *swap, DObj *bb, uint32_t sync)
{
    (void)swap; (void)bb; (void)sync;
    frames++;
    if (frames <= 5 || frames % 300 == 0) xr_log("[gfx] present frame %llu (%llu draws so far)\n", (unsigned long long)frames, (unsigned long long)draws);
}
void gfx_draw(GfxState *s, int kind, uint32_t count, uint32_t inst, uint32_t first, int32_t bv, uint32_t fi)
{ (void)s; (void)kind; (void)count; (void)inst; (void)first; (void)bv; (void)fi; draws++; }
void gfx_dispatch(GfxState *s, uint32_t x, uint32_t y, uint32_t z) { (void)s; (void)x; (void)y; (void)z; }
void gfx_clear_rtv(DObj *rtv, const float color[4]) { (void)rtv; (void)color; }
void gfx_clear_dsv(DObj *dsv, uint32_t flags, float depth, uint8_t stencil) { (void)dsv; (void)flags; (void)depth; (void)stencil; }
void *gfx_map(DObj *res, uint32_t sub, uint32_t type, uint32_t *rp, uint32_t *dp)
{
    (void)sub; (void)type;
    if (!res) return 0;
    *rp = res->kind == 1 ? (uint32_t)res->shadow_size : L32((uint64_t)res->desc) * 16;
    *dp = (uint32_t)res->shadow_size;
    return res->shadow;
}
void gfx_unmap(DObj *res, uint32_t sub) { (void)res; (void)sub; }
void gfx_update_subresource(DObj *res, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp)
{
    (void)sub; (void)rp; (void)dp;
    if (res && res->kind == 1 && !box && data) memcpy(res->shadow, data, (size_t)res->shadow_size);
}
void gfx_copy_resource(DObj *dst, DObj *src) { (void)dst; (void)src; }
void gfx_copy_subresource_region(DObj *d, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, DObj *s, uint32_t ss, const uint32_t *box)
{ (void)d; (void)ds; (void)x; (void)y; (void)z; (void)s; (void)ss; (void)box; }
void gfx_generate_mips(DObj *srv) { (void)srv; }
