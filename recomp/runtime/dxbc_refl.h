/* Minimal DXBC reflection for backends that do not consume DXBC directly:
 * the vertex input signature and which constant buffers / textures /
 * samplers a shader declares. */
#pragma once
#include <stdint.h>

typedef struct DxbcSigElem {
    char name[32];
    uint32_t index, sv, comptype, reg, mask;
} DxbcSigElem;

typedef struct DxbcRefl {
    DxbcSigElem in[32];
    int nin;
    uint32_t cb_mask;        /* bit per constant buffer slot */
    uint32_t tex_mask;       /* bit per texture slot (t0..t31) */
    uint32_t samp_mask;      /* bit per sampler slot */
    int stage;               /* 0 ps, 1 vs, ... (DXBC program type) */
} DxbcRefl;

int dxbc_reflect(const void *blob, uint64_t len, DxbcRefl *out);
uint64_t dxbc_hash(const void *blob, uint64_t len);   /* FNV-1a 64, matches the shader dump / translator file names */
