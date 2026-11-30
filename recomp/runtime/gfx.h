/* Rendering backend interface used by the D3D11.x front end.
 * Implementations: gfx_d3d11.c (Windows bring-up host), gfx_metal.m (iOS),
 * gfx_null.c (no output). */
#pragma once
#include "d3d.h"

enum { GFX_VS, GFX_HS, GFX_DS, GFX_GS, GFX_PS, GFX_CS, GFX_STAGES };
enum { GFX_BLEND = 1, GFX_DEPTH, GFX_RASTER, GFX_SAMPLER };

#define GFX_MAX_CB 14
#define GFX_MAX_SRV 32
#define GFX_MAX_SAMP 16
#define GFX_MAX_VB 16
#define GFX_MAX_RT 8
#define GFX_MAX_UAV 8

typedef struct GfxStage {
    DObj *shader;
    DObj *cb[GFX_MAX_CB];
    uint32_t cb_first[GFX_MAX_CB], cb_num[GFX_MAX_CB];   /* in 16-byte constants (Set*ConstantBuffers1); 0 = whole */
    DObj *srv[GFX_MAX_SRV];
    DObj *samp[GFX_MAX_SAMP];
} GfxStage;

typedef struct GfxViewport { float x, y, w, h, zmin, zmax; } GfxViewport;
typedef struct GfxRect { int32_t l, t, r, b; } GfxRect;

typedef struct GfxState {
    GfxStage st[GFX_STAGES];
    DObj *layout;
    uint32_t topology;
    DObj *vb[GFX_MAX_VB];
    uint32_t vb_stride[GFX_MAX_VB], vb_offset[GFX_MAX_VB];
    DObj *ib;
    uint32_t ib_format, ib_offset;
    DObj *rtv[GFX_MAX_RT];
    DObj *dsv;
    DObj *uav[GFX_MAX_UAV];
    DObj *blend;
    float blend_factor[4];
    uint32_t sample_mask;
    DObj *depth;
    uint32_t stencil_ref;
    DObj *raster;
    GfxViewport vp[16];
    uint32_t nvp;
    GfxRect sc[16];
    uint32_t nsc;
    uint64_t dirty;
} GfxState;

void gfx_init(DObj *context);
void gfx_resource_create(DObj *res, uint64_t init);        /* init: D3D11_SUBRESOURCE_DATA* or 0 */
void gfx_default_view_desc(DObj *view);
void gfx_view_create(DObj *view, int has_desc);
void gfx_input_layout_create(DObj *layout, uint64_t code, uint64_t len);
void gfx_shader_create(DObj *shader);
void gfx_state_create(DObj *state, int kind);
void gfx_swapchain_create(DObj *swap, uint32_t w, uint32_t h, uint32_t fmt);
void gfx_present(DObj *swap, DObj *backbuffer, uint32_t sync);

/* draw kinds */
enum { GFX_DRAW, GFX_DRAW_INDEXED, GFX_DRAW_INSTANCED, GFX_DRAW_INDEXED_INSTANCED };
void gfx_draw(GfxState *s, int kind, uint32_t count, uint32_t instances, uint32_t first, int32_t base_vertex, uint32_t first_instance);
void gfx_dispatch(GfxState *s, uint32_t x, uint32_t y, uint32_t z);
void gfx_clear_rtv(DObj *rtv, const float color[4]);
void gfx_clear_dsv(DObj *dsv, uint32_t flags, float depth, uint8_t stencil);
/* map: returns CPU pointer; row/depth pitch written */
void *gfx_map(DObj *res, uint32_t sub, uint32_t type, uint32_t *row_pitch, uint32_t *depth_pitch);
void gfx_unmap(DObj *res, uint32_t sub);
void gfx_update_subresource(DObj *res, uint32_t sub, const uint32_t *box, const void *data, uint32_t row_pitch, uint32_t depth_pitch);
void gfx_copy_resource(DObj *dst, DObj *src);
void gfx_copy_subresource_region(DObj *dst, uint32_t dsub, uint32_t x, uint32_t y, uint32_t z, DObj *src, uint32_t ssub, const uint32_t *box);
void gfx_generate_mips(DObj *srv);
const char *gfx_backend_name(void);
