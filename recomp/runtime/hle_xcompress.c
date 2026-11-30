/* xcompress (XMemCompress/XMemDecompress, LZX). */
#include "hle.h"

typedef struct XCtx { uint32_t type, flags, window; } XCtx;
HLE(XMemCreateDecompressionContext)
{
    XCtx *x = calloc(1, sizeof *x);
    x->type = (uint32_t)A1;
    x->flags = (uint32_t)A3;
    x->window = 128 * 1024;
    if (A2) { uint32_t w = L32(A2 + 4); if (w) x->window = w; }
    S64(A4, (uint64_t)x);
    if (xr_trace) xr_log("[xmem] decompression context type %u window %u\n", x->type, x->window);
    RET(0);
}
HLE(XMemCreateCompressionContext)
{
    XCtx *x = calloc(1, sizeof *x);
    x->type = (uint32_t)A1;
    S64(A4, (uint64_t)x);
    RET(0);
}
HLE(XMemDestroyDecompressionContext) { free(PTR(A1)); RET(0); }
HLE(XMemDestroyCompressionContext) { free(PTR(A1)); RET(0); }
int xmem_lzx_decompress(uint32_t window, const uint8_t *src, size_t srclen, uint8_t *dst, size_t *dstlen);
HLE(XMemDecompress)
{
    XCtx *x = PTR(A1);
    uint64_t dst = A2, pdlen = A3, src = A4, slen = ARG(5);
    size_t dlen = (size_t)L64(pdlen);
    int r = xmem_lzx_decompress(x->window, PTR(src), (size_t)slen, PTR(dst), &dlen);
    if (xr_trace || r) xr_log("[xmem] XMemDecompress %llu -> %zu bytes: %s\n", (unsigned long long)slen, dlen, r ? "FAILED" : "ok");
    S64(pdlen, dlen);
    {   /* debug: XR_XMEM_DUMP=<dir> writes every decompressed buffer */
        static int seq;
        const char *dir = getenv("XR_XMEM_DUMP");
        if (dir && !r) {
            char p[512];
            snprintf(p, sizeof p, "%s/xmem_%03d_%zu.bin", dir, seq++, dlen);
            FILE *f = fopen(p, "wb");
            if (f) { fwrite(PTR(dst), 1, dlen, f); fclose(f); }
        }
    }
    RET(r ? 0x81de2001u : 0);
}
const HleEntry hle_xmem_table[] = {REG(XMemCreateDecompressionContext), REG(XMemCreateCompressionContext), REG(XMemDestroyDecompressionContext),
                                   REG(XMemDestroyCompressionContext), REG(XMemDecompress), {0, 0}};
