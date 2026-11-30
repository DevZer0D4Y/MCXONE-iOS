/* LZX decoder for XMemDecompress (Xbox "native" framing: per frame either
 * [FF][frame size hi lo][block size hi lo] or [block size hi lo] with a
 * 32 KiB frame).  Decoder state (window, tree lengths, repeat offsets,
 * remaining block) persists across frames. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MIN_MATCH 2
#define NUM_CHARS 256
#define PRETREE_NUM 20
#define ALIGNED_NUM 8
#define NUM_PRIMARY_LENGTHS 7
#define NUM_SECONDARY_LENGTHS 249
#define MAX_MAIN (NUM_CHARS + 50 * 8)

typedef struct Bits { const uint8_t *p, *end; uint32_t buf; int n; } Bits;
static void bits_init(Bits *b, const uint8_t *p, size_t len) { b->p = p; b->end = p + len; b->buf = 0; b->n = 0; }
static void bits_fill(Bits *b)
{
    while (b->n <= 16) {
        uint32_t w = 0;
        if (b->p + 1 < b->end) { w = (uint32_t)b->p[0] | ((uint32_t)b->p[1] << 8); b->p += 2; }
        else if (b->p < b->end) { w = b->p[0]; b->p = b->end; }
        b->buf |= w << (16 - b->n);
        b->n += 16;
    }
}
static uint32_t peek(Bits *b, int n) { bits_fill(b); return b->buf >> (32 - n); }
static void drop(Bits *b, int n) { b->buf <<= n; b->n -= n; }
static uint32_t readbits(Bits *b, int n)
{
    if (!n) return 0;
    if (n > 16) { uint32_t hi = readbits(b, 16); return (hi << (n - 16)) | readbits(b, n - 16); }
    uint32_t v = peek(b, n);
    drop(b, n);
    return v;
}

/* canonical Huffman decoder */
typedef struct Huff { uint16_t count[17], sym[MAX_MAIN + 8]; int nsym; } Huff;
static int huff_build(Huff *h, const uint8_t *len, int n)
{
    uint16_t offs[17];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 16; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    h->nsym = n;
    return 0;
}
static int huff_decode(Huff *h, Bits *b)
{
    int code = 0, first = 0, index = 0;
    bits_fill(b);
    for (int len = 1; len <= 16; len++) {
        code |= (int)readbits(b, 1);
        int cnt = h->count[len];
        if (code - cnt < first) return h->sym[index + (code - first)];
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

typedef struct Lzx {
    uint8_t *window;
    uint32_t wsize, wpos;
    uint32_t R0, R1, R2;
    uint8_t main_len[MAX_MAIN], length_len[NUM_SECONDARY_LENGTHS + 1], aligned_len[ALIGNED_NUM];
    Huff main, length, aligned;
    int nmain;
    int header_read, block_type, intel_started;
    int32_t intel_filesize;
    uint32_t block_remaining, block_length;
    uint64_t frames_done;
} Lzx;

static uint8_t extra_bits[52];
static uint32_t position_base[52];
static void tables(void)
{
    static int done;
    if (done) return;
    int j = 0;
    for (int i = 0; i < 51; i += 2) { extra_bits[i] = extra_bits[i + 1] = (uint8_t)j; if (i && j < 17) j++; }
    uint32_t p = 0;
    for (int i = 0; i < 51; i++) { position_base[i] = p; p += 1u << extra_bits[i]; }
    done = 1;
}

static int read_lengths(Bits *b, uint8_t *lens, int first, int last)
{
    uint8_t pre[PRETREE_NUM];
    Huff pt;
    for (int i = 0; i < PRETREE_NUM; i++) pre[i] = (uint8_t)readbits(b, 4);
    huff_build(&pt, pre, PRETREE_NUM);
    for (int x = first; x < last;) {
        int z = huff_decode(&pt, b);
        if (z < 0) return -1;
        if (z == 17) { int y = (int)readbits(b, 4) + 4; while (y-- && x < last) lens[x++] = 0; }
        else if (z == 18) { int y = (int)readbits(b, 5) + 20; while (y-- && x < last) lens[x++] = 0; }
        else if (z == 19) {
            int y = (int)readbits(b, 1) + 4;
            int z2 = huff_decode(&pt, b);
            if (z2 < 0) return -1;
            uint8_t v = (uint8_t)((lens[x] + 17 - z2) % 17);
            while (y-- && x < last) lens[x++] = v;
        } else {
            lens[x] = (uint8_t)((lens[x] + 17 - z) % 17);
            x++;
        }
    }
    return 0;
}

static int lzx_frame(Lzx *z, const uint8_t *in, size_t inlen, uint8_t *out, uint32_t frame_size)
{
    Bits b;
    bits_init(&b, in, inlen);
    if (!z->header_read) {
        if (readbits(&b, 1)) { uint32_t i = readbits(&b, 16), j = readbits(&b, 16); z->intel_filesize = (int32_t)((i << 16) | j); }
        z->header_read = 1;
    }
    uint32_t frame_start = z->wpos;
    uint32_t todo = frame_size;
    while (todo > 0) {
        if (!z->block_remaining) {
            if (z->block_type == 3 && (z->block_length & 1)) { /* realign after odd uncompressed block */ }
            z->block_type = (int)readbits(&b, 3);
            uint32_t i = readbits(&b, 16), j = readbits(&b, 8);
            z->block_remaining = z->block_length = (i << 8) | j;
            switch (z->block_type) {
            case 2:
                for (int k = 0; k < ALIGNED_NUM; k++) z->aligned_len[k] = (uint8_t)readbits(&b, 3);
                huff_build(&z->aligned, z->aligned_len, ALIGNED_NUM);
                /* fall through */
            case 1:
                if (read_lengths(&b, z->main_len, 0, 256) || read_lengths(&b, z->main_len, 256, z->nmain)) return -1;
                huff_build(&z->main, z->main_len, z->nmain);
                if (z->main_len[0xe8]) z->intel_started = 1;
                if (read_lengths(&b, z->length_len, 0, NUM_SECONDARY_LENGTHS)) return -1;
                huff_build(&z->length, z->length_len, NUM_SECONDARY_LENGTHS);
                break;
            case 3: {
                z->intel_started = 1;
                /* align to 16 bits, then R0..R2 as raw little-endian dwords */
                int consumed_extra = b.n >= 16 ? 2 : 0;
                const uint8_t *p = b.p - consumed_extra;
                if (b.n > 16) p = b.p - 2;
                if (p + 12 > b.end) return -1;
                z->R0 = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
                z->R1 = p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24;
                z->R2 = p[8] | p[9] << 8 | p[10] << 16 | (uint32_t)p[11] << 24;
                b.p = p + 12;
                b.buf = 0;
                b.n = 0;
                break;
            }
            default: return -1;
            }
        }
        uint32_t this_run = z->block_remaining < todo ? z->block_remaining : todo;
        todo -= this_run;
        z->block_remaining -= this_run;
        int32_t run = (int32_t)this_run;
        if (z->block_type == 3) {
            while (run > 0) {
                if (b.p >= b.end) return -1;
                z->window[z->wpos] = *b.p++;
                z->wpos = (z->wpos + 1) & (z->wsize - 1);
                run--;
            }
            if ((z->block_length & 1) && !z->block_remaining && b.p < b.end) b.p++;
            continue;
        }
        while (run > 0) {
            int m = huff_decode(&z->main, &b);
            if (m < 0) return -1;
            if (m < NUM_CHARS) {
                z->window[z->wpos] = (uint8_t)m;
                z->wpos = (z->wpos + 1) & (z->wsize - 1);
                run--;
                continue;
            }
            m -= NUM_CHARS;
            uint32_t len = (uint32_t)(m & NUM_PRIMARY_LENGTHS);
            if (len == NUM_PRIMARY_LENGTHS) { int f = huff_decode(&z->length, &b); if (f < 0) return -1; len += (uint32_t)f; }
            len += MIN_MATCH;
            uint32_t off = (uint32_t)(m >> 3);
            if (off > 2) {
                if (z->block_type == 1) {
                    if (off != 3) { int e = extra_bits[off]; off = position_base[off] - 2 + readbits(&b, e); }
                    else off = 1;
                } else {
                    int e = extra_bits[off];
                    off = position_base[off] - 2;
                    if (e > 3) { e -= 3; off += readbits(&b, e) << 3; int a = huff_decode(&z->aligned, &b); if (a < 0) return -1; off += (uint32_t)a; }
                    else if (e == 3) { int a = huff_decode(&z->aligned, &b); if (a < 0) return -1; off += (uint32_t)a; }
                    else if (e > 0) off += readbits(&b, e);
                    else off = 1;
                }
                z->R2 = z->R1; z->R1 = z->R0; z->R0 = off;
            } else if (off == 0) off = z->R0;
            else if (off == 1) { off = z->R1; z->R1 = z->R0; z->R0 = off; }
            else { off = z->R2; z->R2 = z->R0; z->R0 = off; }
            run -= (int32_t)len;
            uint32_t src = (z->wpos - off) & (z->wsize - 1);
            while (len--) {
                z->window[z->wpos] = z->window[src];
                z->wpos = (z->wpos + 1) & (z->wsize - 1);
                src = (src + 1) & (z->wsize - 1);
            }
        }
        if (run < 0) {
            /* a match ran over the frame boundary */
            if ((uint32_t)(-run) > z->block_remaining) return -1;
            z->block_remaining -= (uint32_t)(-run);
        }
    }
    for (uint32_t i = 0; i < frame_size; i++) out[i] = z->window[(frame_start + i) & (z->wsize - 1)];
    /* Intel E8 call translation */
    if (z->intel_started && z->intel_filesize && frame_size > 10 && z->frames_done < 32768) {
        int32_t curpos = (int32_t)(z->frames_done * 32768);
        for (uint32_t i = 0; i + 10 < frame_size;) {
            if (out[i] != 0xe8) { i++; curpos++; continue; }
            int32_t abs = (int32_t)(out[i + 1] | out[i + 2] << 8 | out[i + 3] << 16 | (uint32_t)out[i + 4] << 24);
            if (abs >= -curpos && abs < z->intel_filesize) {
                int32_t rel = abs >= 0 ? abs - curpos : abs + z->intel_filesize;
                out[i + 1] = (uint8_t)rel; out[i + 2] = (uint8_t)(rel >> 8); out[i + 3] = (uint8_t)(rel >> 16); out[i + 4] = (uint8_t)(rel >> 24);
            }
            i += 5;
            curpos += 5;
        }
    }
    z->frames_done++;
    return 0;
}

int xmem_lzx_decompress(uint32_t window, const uint8_t *src, size_t srclen, uint8_t *dst, size_t *dstlen)
{
    tables();
    Lzx *z = calloc(1, sizeof *z);
    uint32_t wbits = 15;
    while ((1u << wbits) < window && wbits < 21) wbits++;
    z->wsize = 1u << wbits;
    z->window = calloc(1, z->wsize);
    z->R0 = z->R1 = z->R2 = 1;
    static const int slots[] = {30, 32, 34, 36, 38, 42, 50};
    z->nmain = NUM_CHARS + slots[wbits - 15] * 8;
    size_t pos = 0, outpos = 0, cap = *dstlen;
    int rc = 0;
    while (pos + 2 <= srclen) {
        uint32_t frame = 32768, block;
        if (src[pos] == 0xff) {
            if (pos + 5 > srclen) break;
            frame = (uint32_t)src[pos + 1] << 8 | src[pos + 2];
            block = (uint32_t)src[pos + 3] << 8 | src[pos + 4];
            pos += 5;
        } else {
            block = (uint32_t)src[pos] << 8 | src[pos + 1];
            pos += 2;
        }
        if (!block || !frame) break;
        if (pos + block > srclen) { rc = -1; break; }
        if (outpos + frame > cap) frame = (uint32_t)(cap - outpos);
        if (!frame) break;
        if (lzx_frame(z, src + pos, block, dst + outpos, frame)) { rc = -1; break; }
        pos += block;
        outpos += frame;
    }
    *dstlen = outpos;
    free(z->window);
    free(z);
    return rc;
}
