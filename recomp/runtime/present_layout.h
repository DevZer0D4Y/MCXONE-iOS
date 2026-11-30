/* Center-crop a fixed-aspect game frame to fill the display without stretching.
 * UV transform is (offset.x, offset.y, scale.x, scale.y). */
#pragma once
#include <stdint.h>
static inline void gfx_present_fill_uv(uint32_t sw, uint32_t sh,
                                       uint32_t dw, uint32_t dh, float uv[4])
{
    uv[0] = uv[1] = 0;
    uv[2] = uv[3] = 1;
    if (!sw || !sh || !dw || !dh) return;
    double source = (double)sw / sh, display = (double)dw / dh;
    if (display > source) uv[3] = (float)(source / display);
    else uv[2] = (float)(display / source);
    uv[0] = (1 - uv[2]) * 0.5f;
    uv[1] = (1 - uv[3]) * 0.5f;
}

/* Fit is the default: preserve the entire console frame instead of magnifying
 * it to fill a wide phone. Fill remains an explicit player option. */
static inline void gfx_present_layout(uint32_t sw, uint32_t sh, uint32_t dw,
                                      uint32_t dh, int fill, float uv[4], double vp[4])
{
    uv[0] = uv[1] = 0; uv[2] = uv[3] = 1;
    vp[0] = vp[1] = 0; vp[2] = dw; vp[3] = dh;
    if (!sw || !sh || !dw || !dh) return;
    if (fill) { gfx_present_fill_uv(sw, sh, dw, dh, uv); return; }
    double scale = (double)dw / sw;
    if ((double)dh / sh < scale) scale = (double)dh / sh;
    vp[2] = sw * scale; vp[3] = sh * scale;
    vp[0] = (dw - vp[2]) * 0.5; vp[1] = (dh - vp[3]) * 0.5;
}
