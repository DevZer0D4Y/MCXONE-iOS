#include "dxbc_refl.h"
#include <string.h>

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

uint64_t dxbc_hash(const void *blob, uint64_t len)
{
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *b = blob;
    for (uint64_t i = 0; i < len; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

int dxbc_reflect(const void *blob, uint64_t len, DxbcRefl *r)
{
    const uint8_t *d = blob;
    memset(r, 0, sizeof *r);
    if (len < 32 || memcmp(d, "DXBC", 4)) return 0;
    uint32_t n = rd32(d + 28);
    for (uint32_t c = 0; c < n; c++) {
        uint32_t off = rd32(d + 32 + 4 * c);
        if (off + 8 > len) return 0;
        const uint8_t *ch = d + off, *body = ch + 8;
        if (!memcmp(ch, "ISGN", 4)) {
            uint32_t cnt = rd32(body);
            for (uint32_t i = 0; i < cnt && r->nin < 32; i++) {
                const uint8_t *e = body + 8 + 24 * i;
                DxbcSigElem *s = &r->in[r->nin++];
                const char *nm = (const char *)body + rd32(e);
                strncpy(s->name, nm, sizeof s->name - 1);
                s->index = rd32(e + 4);
                s->sv = rd32(e + 8);
                s->comptype = rd32(e + 12);
                s->reg = rd32(e + 16);
                s->mask = e[20];
            }
        } else if (!memcmp(ch, "SHDR", 4) || !memcmp(ch, "SHEX", 4)) {
            uint32_t ver = rd32(body), ntok = rd32(body + 4);
            r->stage = (int)(ver >> 16);
            const uint8_t *t = body;
            for (uint32_t p = 2; p < ntok;) {
                uint32_t tok = rd32(t + 4 * p), op = tok & 0x7ff, l = (tok >> 24) & 0x7f;
                if (op == 53) l = rd32(t + 4 * (p + 1));   /* customdata */
                if (!l) break;
                /* dcl_resource 88, dcl_constantbuffer 89, dcl_sampler 90: operand token then the register index */
                if ((op == 88 || op == 89 || op == 90) && p + 2 < ntok) {
                    uint32_t optok = rd32(t + 4 * (p + 1));
                    uint32_t slot = rd32(t + 4 * (p + 2 + (optok >> 31)));
                    if (slot < 32) {
                        if (op == 88) r->tex_mask |= 1u << slot;
                        else if (op == 89) r->cb_mask |= 1u << slot;
                        else r->samp_mask |= 1u << slot;
                    }
                }
                p += l;
            }
        }
    }
    return 1;
}
