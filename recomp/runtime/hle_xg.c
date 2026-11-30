/* XG (Xbox One texture layout library).  Every resource is reported as
 * linear: the backend owns real GPU textures, and placement memory only has
 * to be large enough for any CPU access the title performs. */
#include "hle.h"
#include "gfx_format.h"

#define XG_TILE_MODE_LINEAR 8
#define XG_PITCH_ALIGN 256
#define XG_BASE_ALIGN 65536

HLE(XGComputeOptimalTileMode) { RET(XG_TILE_MODE_LINEAR); }
HLE(XGComputeOptimalDepthStencilTileModes)
{
    /* (format, w, h, array, samples, htile, ..., *depthMode, *stencilMode) */
    uint64_t pd = ARG(9), ps = ARG(10);
    if (pd) S32(pd, XG_TILE_MODE_LINEAR);
    if (ps) S32(ps, XG_TILE_MODE_LINEAR);
    RET(0);
}

/* XG_TEXTURE2D_DESC: Width 0, Height 4, MipLevels 8, ArraySize 12, Format 16,
 * SampleDesc 20/24, Usage 28, BindFlags 32, CPUAccess 36, Misc 40,
 * ESRAMOffset 44, ESRAMUsage 48, TileMode 52, Pitch 56 */
typedef struct XgComputer {
    xr_fn *vtbl;
    uint8_t desc[64];
    int32_t refs;
} XgComputer;

static uint64_t mip_layout(const uint8_t *d, uint32_t mip, uint32_t *pitch, uint32_t *rows)
{
    uint32_t w = L32((uint64_t)d) >> mip, h = L32((uint64_t)d + 4) >> mip, fmt = L32((uint64_t)d + 16);
    if (!w) w = 1;
    if (!h) h = 1;
    uint32_t p = (fmt_row_bytes(fmt, w) + XG_PITCH_ALIGN - 1) & ~(XG_PITCH_ALIGN - 1);
    uint32_t r = fmt_rows(fmt, h);
    if (pitch) *pitch = p;
    if (rows) *rows = r;
    return (uint64_t)p * r;
}

static void xg_GetResourceLayout(Ctx *c)
{
    XgComputer *x = PTR(A1);
    uint64_t out = A2;
    const uint8_t *d = x->desc;
    uint32_t mips = L32((uint64_t)d + 8), array = L32((uint64_t)d + 12), fmt = L32((uint64_t)d + 16);
    uint32_t samples = L32((uint64_t)d + 20);
    if (!mips) mips = 1;
    if (!array) array = 1;
    if (!samples) samples = 1;
    memset(PTR(out), 0, 0x400);
    uint64_t total = 0;
    /* Plane[0] at +24, mip layouts at plane+40, 96 bytes each */
    uint64_t plane = out + 24;
    for (uint32_t m = 0; m < mips && m < 15; m++) {
        uint32_t pitch, rows;
        uint64_t slice = mip_layout(d, m, &pitch, &rows) * samples;
        uint64_t ml = plane + 40 + 96 * (uint64_t)m;
        S64(ml + 0, slice * array);
        S64(ml + 8, total);
        S64(ml + 16, slice);
        S32(ml + 24, pitch / (fmt_bytes(fmt) ? fmt_bytes(fmt) : 4) * (fmt_is_bc(fmt) ? 4 : 1));
        S32(ml + 28, pitch);
        S32(ml + 32, XG_PITCH_ALIGN);
        total += slice * array;
    }
    total = (total + XG_BASE_ALIGN - 1) & ~(uint64_t)(XG_BASE_ALIGN - 1);
    S64(out + 0, total);
    S64(out + 8, XG_BASE_ALIGN);
    S32(out + 16, mips);
    S32(out + 20, 1);
    S32(plane + 0, 0);
    S64(plane + 8, total);
    S64(plane + 16, 0);
    S64(plane + 24, XG_BASE_ALIGN);
    S32(plane + 32, fmt_bytes(fmt));
    if (xr_trace) xr_log("[xg] layout %ux%u fmt %u mips %u -> %llu bytes\n", L32((uint64_t)d), L32((uint64_t)d + 4), fmt, mips, (unsigned long long)total);
    RET(0);
}
static void xg_stub(Ctx *c, int slot)
{
    static int seen[16];
    if (!seen[slot & 15]++) xr_log("[xg] stub IXGTextureAddressComputer slot %d\n", slot);
    RET(0);
}
#define XS(n) static void xs_##n(Ctx *c) { xg_stub(c, n); }
XS(0) XS(1) XS(3) XS(4) XS(5) XS(6) XS(7) XS(8) XS(9) XS(10) XS(11) XS(12) XS(13) XS(14) XS(15)
static xr_fn xg_vtbl[16] = {xs_0, xs_1, xg_GetResourceLayout, xs_3, xs_4, xs_5, xs_6, xs_7, xs_8, xs_9, xs_10, xs_11, xs_12, xs_13, xs_14, xs_15};

HLE(XGCreateTexture2DComputer)
{
    XgComputer *x = calloc(1, sizeof *x);
    x->vtbl = xg_vtbl;
    x->refs = 1;
    memcpy(x->desc, PTR(A1), 60);
    S64(A2, (uint64_t)x);
    RET(0);
}

const HleEntry hle_xg_table[] = {REG(XGComputeOptimalTileMode), REG(XGComputeOptimalDepthStencilTileModes), REG(XGCreateTexture2DComputer), {0, 0}};
