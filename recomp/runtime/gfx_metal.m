/* iOS rendering backend: executes the title's D3D11.x command stream on Metal.
 *
 * - Shaders: the title's 29 DXBC shaders are translated offline (shader/xlat.py)
 *   into shaders.metallib; functions are named vs_<fnv64> / ps_<fnv64>.
 *   Binding convention: constant buffer bN -> buffer(N), vertex buffer slot S ->
 *   buffer(16 + S), tN -> texture(N), sN -> sampler(N).
 * - One command buffer per frame; a render pass lasts while the bound render
 *   targets stay the same.  Clears, uploads and copies are ordered in the same
 *   command buffer (blit passes), matching D3D11 immediate-context ordering.
 * - Constant buffers live in CPU memory and are uploaded per draw.  Map
 *   WRITE_DISCARD on vertex/index buffers renames the MTLBuffer (Metal keeps the
 *   previous one alive while in use); NO_OVERWRITE writes in place.
 * - Pipeline states are created on demand from (shaders, input layout, strides,
 *   attachment formats, blend state) and cached. */
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <float.h>
#include <strings.h>
#include "gfx.h"
#include "gfx_format.h"
#include "dxbc_refl.h"
#include "present_layout.h"

#define RETAIN(o) ((__bridge_retained void *)(o))
#define OBJ(T, p) ((__bridge T)(p))
static void release_obj(void *p) { if (p) CFRelease(p); }

void *gfx_metal_layer;             /* CAMetalLayer, set by the app shell before the runtime starts */
static int present_fill;           /* default Fit, UI thread may change atomically */
void gfx_set_present_fill(int fill) { __atomic_store_n(&present_fill, !!fill, __ATOMIC_RELAXED); }

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> lib;
static id<MTLCommandBuffer> cmd;
static id<MTLRenderCommandEncoder> renc;
static id<MTLBlitCommandEncoder> benc;
static id<MTLRenderPipelineState> present_pso;
static id<MTLSamplerState> present_samp;
static dispatch_semaphore_t inflight;
static OsMutex glock;
static uint64_t serial_next = 1;
static volatile uint64_t serial_done;
static uint64_t frames, draws;
static id<MTLBuffer> ring;          /* per-command-buffer upload ring for large constant buffers */
static uint32_t ring_off;
#define RING_SIZE (4u << 20)

const char *gfx_backend_name(void) { return "metal"; }

/* ---------------------------------------------------------------- object payloads */
enum { MK_BUF = 1, MK_TEX, MK_VIEW, MK_SHADER, MK_LAYOUT, MK_STATE };
typedef struct MBuf {
    int mk;
    void *mtl;                 /* id<MTLBuffer> (0 for constant buffers) */
    uint8_t *cpu;              /* contents (MTLBuffer contents or malloc for constant buffers) */
    uint32_t size, bind, usage;
    uint64_t used;             /* last command buffer serial referencing it */
} MBuf;
typedef struct MTex {
    int mk;
    void *mtl;                 /* id<MTLTexture>, or id<MTLBuffer> for staging textures */
    uint32_t dxgi, w, h, d, mips, layers, cube, usage, bind, dim;
    MTLPixelFormat pf;
    int staging;
    uint64_t sub_off[64];      /* staging: byte offset and row pitch per subresource */
    uint32_t sub_pitch[64], sub_rows[64];
    uint8_t *shadow;           /* dynamic textures: CPU copy written by Map */
    uint64_t used;
} MTex;
typedef struct MView {
    int mk;
    void *tex;                 /* id<MTLTexture> (a view, or the resource's texture) */
    MTex *t;
    uint32_t level, slice, nslices;
} MView;
typedef struct MShader {
    int mk;
    void *fn;                  /* id<MTLFunction> */
    DxbcRefl refl;
    uint64_t hash;
} MShader;
typedef struct MLayout {
    int mk;
    uint32_t n;
    struct { char name[32]; uint32_t index, fmt, slot, offset, inst, rate; } e[32];
} MLayout;
typedef struct MState {
    int mk;
    void *obj;                 /* depth-stencil or sampler state */
} MState;

static void *be(DObj *o) { return o ? o->be : 0; }

/* ---------------------------------------------------------------- formats */
static MTLPixelFormat pixfmt(uint32_t f, uint32_t bind)
{
    int ds = (bind & 0x40) != 0;   /* D3D11_BIND_DEPTH_STENCIL */
    switch (f) {
    case 1: case 2: return MTLPixelFormatRGBA32Float;
    case 3: return MTLPixelFormatRGBA32Uint;
    case 4: return MTLPixelFormatRGBA32Sint;
    case 9: case 10: return MTLPixelFormatRGBA16Float;
    case 11: return MTLPixelFormatRGBA16Unorm;
    case 12: return MTLPixelFormatRGBA16Uint;
    case 13: return MTLPixelFormatRGBA16Snorm;
    case 14: return MTLPixelFormatRGBA16Sint;
    case 15: case 16: return MTLPixelFormatRG32Float;
    case 17: return MTLPixelFormatRG32Uint;
    case 19: case 20: case 21: case 22: return MTLPixelFormatDepth32Float_Stencil8;
    case 23: case 24: return MTLPixelFormatRGB10A2Unorm;
    case 25: return MTLPixelFormatRGB10A2Uint;
    case 26: return MTLPixelFormatRG11B10Float;
    case 27: case 28: return MTLPixelFormatRGBA8Unorm;
    case 29: return MTLPixelFormatRGBA8Unorm_sRGB;
    case 30: return MTLPixelFormatRGBA8Uint;
    case 31: return MTLPixelFormatRGBA8Snorm;
    case 32: return MTLPixelFormatRGBA8Sint;
    case 33: case 34: return MTLPixelFormatRG16Float;
    case 35: return MTLPixelFormatRG16Unorm;
    case 36: return MTLPixelFormatRG16Uint;
    case 37: return MTLPixelFormatRG16Snorm;
    case 38: return MTLPixelFormatRG16Sint;
    case 39: return ds ? MTLPixelFormatDepth32Float : MTLPixelFormatR32Float;
    case 40: return MTLPixelFormatDepth32Float;
    case 41: return MTLPixelFormatR32Float;
    case 42: return MTLPixelFormatR32Uint;
    case 43: return MTLPixelFormatR32Sint;
    case 44: case 45: case 46: case 47: return MTLPixelFormatDepth32Float_Stencil8;   /* no 24-bit depth on iOS */
    case 48: case 49: return MTLPixelFormatRG8Unorm;
    case 50: return MTLPixelFormatRG8Uint;
    case 51: return MTLPixelFormatRG8Snorm;
    case 52: return MTLPixelFormatRG8Sint;
    case 53: return ds ? MTLPixelFormatDepth16Unorm : MTLPixelFormatR16Unorm;
    case 54: return MTLPixelFormatR16Float;
    case 55: return MTLPixelFormatDepth16Unorm;
    case 56: return MTLPixelFormatR16Unorm;
    case 57: return MTLPixelFormatR16Uint;
    case 58: return MTLPixelFormatR16Snorm;
    case 59: return MTLPixelFormatR16Sint;
    case 60: case 61: return MTLPixelFormatR8Unorm;
    case 62: return MTLPixelFormatR8Uint;
    case 63: return MTLPixelFormatR8Snorm;
    case 64: return MTLPixelFormatR8Sint;
    case 65: return MTLPixelFormatA8Unorm;
    case 70: case 71: return MTLPixelFormatBC1_RGBA;
    case 72: return MTLPixelFormatBC1_RGBA_sRGB;
    case 73: case 74: return MTLPixelFormatBC2_RGBA;
    case 75: return MTLPixelFormatBC2_RGBA_sRGB;
    case 76: case 77: return MTLPixelFormatBC3_RGBA;
    case 78: return MTLPixelFormatBC3_RGBA_sRGB;
    case 79: case 80: return MTLPixelFormatBC4_RUnorm;
    case 81: return MTLPixelFormatBC4_RSnorm;
    case 82: case 83: return MTLPixelFormatBC5_RGUnorm;
    case 84: return MTLPixelFormatBC5_RGSnorm;
    case 85: return MTLPixelFormatB5G6R5Unorm;
    case 86: return MTLPixelFormatBGR5A1Unorm;
    case 87: case 88: case 90: case 92: return MTLPixelFormatBGRA8Unorm;
    case 91: case 93: return MTLPixelFormatBGRA8Unorm_sRGB;
    case 97: case 98: return MTLPixelFormatBC7_RGBAUnorm;
    case 99: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
    case 115: return MTLPixelFormatABGR4Unorm;
    default: return MTLPixelFormatRGBA8Unorm;
    }
}
static int is_depth(MTLPixelFormat p)
{
    return p == MTLPixelFormatDepth32Float || p == MTLPixelFormatDepth16Unorm || p == MTLPixelFormatDepth32Float_Stencil8;
}
static int has_stencil(MTLPixelFormat p) { return p == MTLPixelFormatDepth32Float_Stencil8; }

static MTLVertexFormat vtxfmt(uint32_t f)
{
    switch (f) {
    case 2: return MTLVertexFormatFloat4;
    case 3: return MTLVertexFormatUInt4;
    case 4: return MTLVertexFormatInt4;
    case 6: return MTLVertexFormatFloat3;
    case 7: return MTLVertexFormatUInt3;
    case 8: return MTLVertexFormatInt3;
    case 10: return MTLVertexFormatHalf4;
    case 11: return MTLVertexFormatUShort4Normalized;
    case 12: return MTLVertexFormatUShort4;
    case 13: return MTLVertexFormatShort4Normalized;
    case 14: return MTLVertexFormatShort4;
    case 16: return MTLVertexFormatFloat2;
    case 17: return MTLVertexFormatUInt2;
    case 18: return MTLVertexFormatInt2;
    case 24: return MTLVertexFormatUInt1010102Normalized;
    case 28: return MTLVertexFormatUChar4Normalized;
    case 30: return MTLVertexFormatUChar4;
    case 31: return MTLVertexFormatChar4Normalized;
    case 32: return MTLVertexFormatChar4;
    case 34: return MTLVertexFormatHalf2;
    case 35: return MTLVertexFormatUShort2Normalized;
    case 36: return MTLVertexFormatUShort2;
    case 37: return MTLVertexFormatShort2Normalized;
    case 38: return MTLVertexFormatShort2;
    case 41: return MTLVertexFormatFloat;
    case 42: return MTLVertexFormatUInt;
    case 43: return MTLVertexFormatInt;
    case 49: return MTLVertexFormatUChar2Normalized;
    case 50: return MTLVertexFormatUChar2;
    case 51: return MTLVertexFormatChar2Normalized;
    case 52: return MTLVertexFormatChar2;
    case 54: return MTLVertexFormatHalf;
    case 56: return MTLVertexFormatUShortNormalized;
    case 57: return MTLVertexFormatUShort;
    case 58: return MTLVertexFormatShortNormalized;
    case 59: return MTLVertexFormatShort;
    case 61: return MTLVertexFormatUCharNormalized;
    case 62: return MTLVertexFormatUChar;
    case 87: return MTLVertexFormatUChar4Normalized_BGRA;
    default: return MTLVertexFormatInvalid;
    }
}
static uint32_t vtxfmt_size(uint32_t f) { return fmt_bytes(f); }

/* ---------------------------------------------------------------- command buffers */
static id<MTLCommandBuffer> cur_cmd(void)
{
    if (!cmd) {
        cmd = [queue commandBuffer];
        uint64_t s = serial_next++;
        [cmd addCompletedHandler:^(id<MTLCommandBuffer> b) {
            (void)b;
            if (s > serial_done) serial_done = s;
        }];
        ring = nil;
    }
    return cmd;
}
static uint64_t cur_serial(void) { cur_cmd(); return serial_next - 1; }
static void end_encoders(void)
{
    if (renc) { [renc endEncoding]; renc = nil; }
    if (benc) { [benc endEncoding]; benc = nil; }
}
static id<MTLBlitCommandEncoder> blit(void)
{
    if (renc) { [renc endEncoding]; renc = nil; }
    if (!benc) benc = [cur_cmd() blitCommandEncoder];
    return benc;
}
static void submit(int wait)
{
    if (!cmd) return;
    end_encoders();
    id<MTLCommandBuffer> c = cmd;
    cmd = nil;
    [c commit];
    if (wait) [c waitUntilCompleted];
}
static void wait_idle_for(uint64_t used)
{
    if (used && used == serial_next - 1 && cmd) submit(1);
    else if (used && used > serial_done) {
        submit(0);
        while (serial_done < used) os_yield();
    }
}

/* small staging buffer holding `len` bytes, filled from data */
static id<MTLBuffer> staging(const void *data, uint64_t len)
{
    id<MTLBuffer> b = [dev newBufferWithLength:(len ? len : 16) options:MTLResourceStorageModeShared];
    if (data && len) memcpy(b.contents, data, len);
    return b;
}

/* ---------------------------------------------------------------- init / swap chain */
void gfx_init(DObj *context)
{
    (void)context;
    os_mutex_init(&glock);
    CAMetalLayer *layer = OBJ(CAMetalLayer *, gfx_metal_layer);
    dev = layer && layer.device ? layer.device : MTLCreateSystemDefaultDevice();
    if (layer) {
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES;
    }
    queue = [dev newCommandQueue];
    inflight = dispatch_semaphore_create(3);
    NSError *err = nil;
    NSURL *url = [[NSBundle mainBundle] URLForResource:@"shaders" withExtension:@"metallib"];
    lib = url ? [dev newLibraryWithURL:url error:&err] : nil;
    if (!lib) xr_log("[metal] shaders.metallib missing: %s\n", err ? err.localizedDescription.UTF8String : "not in bundle");
    id<MTLFunction> pv = [lib newFunctionWithName:@"present_vs"], pf = [lib newFunctionWithName:@"present_fs"];
    if (pv && pf) {
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = pv;
        pd.fragmentFunction = pf;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        present_pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    }
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    present_samp = [dev newSamplerStateWithDescriptor:sd];
    xr_log("[metal] device %s, BC textures %s\n", dev.name.UTF8String, dev.supportsBCTextureCompression ? "yes" : "no");
}

void gfx_swapchain_create(DObj *sw, uint32_t w, uint32_t h, uint32_t fmt)
{
    (void)sw; (void)fmt;
    xr_log("[metal] swap chain %ux%u\n", w, h);
}

/* ---------------------------------------------------------------- resources */
static void upload_tex(MTex *t, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp);

void gfx_resource_create(DObj *r, uint64_t init)
{
    os_mutex_lock(&glock);
    const uint8_t *d = r->desc;
    if (r->kind == 1) {   /* D3D11_BUFFER_DESC: ByteWidth, Usage, BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride */
        MBuf *b = calloc(1, sizeof *b);
        b->mk = MK_BUF;
        memcpy(&b->size, d, 4);
        memcpy(&b->usage, d + 4, 4);
        memcpy(&b->bind, d + 8, 4);
        if (!b->size) b->size = 16;
        uint32_t sz = (b->size + 15) & ~15u;
        if (b->bind & 4) {   /* constant buffer: CPU memory, uploaded per draw */
            b->cpu = calloc(1, sz);
        } else {
            id<MTLBuffer> mb = [dev newBufferWithLength:sz options:MTLResourceStorageModeShared];
            b->mtl = RETAIN(mb);
            b->cpu = mb.contents;
        }
        if (init) memcpy(b->cpu, PTR(L64(init)), b->size);
        r->be = b;
        r->shadow_size = sz;
    } else if (r->kind >= 2 && r->kind <= 4) {
        MTex *t = calloc(1, sizeof *t);
        t->mk = MK_TEX;
        t->dim = r->kind;
        uint32_t misc;
        if (r->kind == 3) {   /* Width Height MipLevels ArraySize Format SampleDesc(2) Usage BindFlags CPUAccessFlags MiscFlags */
            memcpy(&t->w, d, 4); memcpy(&t->h, d + 4, 4); memcpy(&t->mips, d + 8, 4); memcpy(&t->layers, d + 12, 4);
            memcpy(&t->dxgi, d + 16, 4); memcpy(&t->usage, d + 28, 4); memcpy(&t->bind, d + 32, 4); memcpy(&misc, d + 40, 4);
            t->d = 1;
        } else if (r->kind == 2) {   /* Width MipLevels ArraySize Format Usage BindFlags CPU Misc */
            memcpy(&t->w, d, 4); memcpy(&t->mips, d + 4, 4); memcpy(&t->layers, d + 8, 4); memcpy(&t->dxgi, d + 12, 4);
            memcpy(&t->usage, d + 16, 4); memcpy(&t->bind, d + 20, 4); memcpy(&misc, d + 28, 4);
            t->h = t->d = 1;
        } else {   /* Width Height Depth MipLevels Format Usage BindFlags CPU Misc */
            memcpy(&t->w, d, 4); memcpy(&t->h, d + 4, 4); memcpy(&t->d, d + 8, 4); memcpy(&t->mips, d + 12, 4);
            memcpy(&t->dxgi, d + 16, 4); memcpy(&t->usage, d + 20, 4); memcpy(&t->bind, d + 24, 4); memcpy(&misc, d + 32, 4);
            t->layers = 1;
        }
        if (!t->layers) t->layers = 1;
        if (!t->mips) {
            uint32_t m = 1, s = t->w > t->h ? t->w : t->h;
            while (s > 1) { s >>= 1; m++; }
            t->mips = m;
        }
        t->cube = (misc & 4) != 0;
        t->pf = pixfmt(t->dxgi, t->bind);
        if (fmt_is_bc(t->dxgi) && !dev.supportsBCTextureCompression) xr_log("[metal] BC texture format %u unsupported on this GPU\n", t->dxgi);
        t->staging = t->usage == 3;
        if (t->staging) {   /* linear buffer with every subresource (Map / copy target) */
            uint64_t off = 0;
            uint32_t n = 0;
            for (uint32_t a = 0; a < t->layers; a++)
                for (uint32_t m = 0; m < t->mips && n < 64; m++, n++) {
                    uint32_t mw = t->w >> m ? t->w >> m : 1, mh = t->h >> m ? t->h >> m : 1;
                    t->sub_off[n] = off;
                    t->sub_pitch[n] = (fmt_row_bytes(t->dxgi, mw) + 255) & ~255u;
                    t->sub_rows[n] = fmt_rows(t->dxgi, mh);
                    off += (uint64_t)t->sub_pitch[n] * t->sub_rows[n] * (t->dim == 4 ? (t->d >> m ? t->d >> m : 1) : 1);
                }
            t->mtl = RETAIN([dev newBufferWithLength:(off ? off : 16) options:MTLResourceStorageModeShared]);
        } else {
            MTLTextureDescriptor *td = [MTLTextureDescriptor new];
            td.pixelFormat = t->pf;
            td.width = t->w;
            td.height = t->h;
            td.depth = t->d;
            td.mipmapLevelCount = t->mips;
            if (t->dim == 4) td.textureType = MTLTextureType3D;
            else if (t->cube) { td.textureType = t->layers > 6 ? MTLTextureTypeCubeArray : MTLTextureTypeCube; td.arrayLength = t->layers / 6; }
            else if (t->dim == 2) td.textureType = t->layers > 1 ? MTLTextureType1DArray : MTLTextureType1D;
            else if (t->layers > 1) { td.textureType = MTLTextureType2DArray; td.arrayLength = t->layers; }
            else td.textureType = MTLTextureType2D;
            MTLTextureUsage u = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
            if (t->bind & 0x60) u |= MTLTextureUsageRenderTarget;     /* render target / depth stencil */
            if (t->bind & 0x80) u |= MTLTextureUsageShaderWrite;
            td.usage = u;
            td.storageMode = MTLStorageModePrivate;
            id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
            if (!tex) xr_log("[metal] texture %ux%u fmt %u failed\n", t->w, t->h, t->dxgi);
            t->mtl = RETAIN(tex);
            if (t->usage == 2) t->shadow = calloc(1, (size_t)fmt_row_bytes(t->dxgi, t->w) * fmt_rows(t->dxgi, t->h) + 16);
        }
        r->be = t;
        r->shadow_size = (uint64_t)fmt_row_bytes(t->dxgi, t->w) * fmt_rows(t->dxgi, t->h) * t->layers;
        if (init && !t->staging) {   /* D3D11_SUBRESOURCE_DATA { pSysMem, SysMemPitch, SysMemSlicePitch } per subresource */
            for (uint32_t s = 0; s < t->mips * t->layers; s++) {
                uint64_t sd = init + 16ull * s;
                if (L64(sd)) upload_tex(t, s, 0, PTR(L64(sd)), L32(sd + 8), L32(sd + 12));
            }
        }
    }
    os_mutex_unlock(&glock);
}

static void sub_dims(MTex *t, uint32_t sub, uint32_t *mip, uint32_t *slice, uint32_t *w, uint32_t *h, uint32_t *dd)
{
    *mip = sub % t->mips;
    *slice = sub / t->mips;
    *w = t->w >> *mip ? t->w >> *mip : 1;
    *h = t->h >> *mip ? t->h >> *mip : 1;
    *dd = t->dim == 4 ? (t->d >> *mip ? t->d >> *mip : 1) : 1;
}

/* copy CPU data into a texture region through an ordered blit */
static void upload_tex(MTex *t, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp)
{
    uint32_t mip, slice, w, h, dd;
    sub_dims(t, sub, &mip, &slice, &w, &h, &dd);
    uint32_t x = 0, y = 0, z = 0, bw = w, bh = h, bd = dd;
    if (box) { x = box[0]; y = box[1]; z = box[2]; bw = box[3] - box[0]; bh = box[4] - box[1]; bd = box[5] - box[2]; }
    if (!bw || !bh || !bd) return;
    uint32_t rows = fmt_rows(t->dxgi, bh), row = fmt_row_bytes(t->dxgi, bw);
    if (!rp) rp = row;
    if (!dp) dp = rp * rows;
    if (t->staging) {
        uint8_t *dst = (uint8_t *)OBJ(id<MTLBuffer>, t->mtl).contents + t->sub_off[sub];
        for (uint32_t k = 0; k < bd; k++)
            for (uint32_t r_ = 0; r_ < rows; r_++)
                memcpy(dst + (uint64_t)(z + k) * t->sub_pitch[sub] * t->sub_rows[sub] + (uint64_t)(y / (fmt_is_bc(t->dxgi) ? 4 : 1) + r_) * t->sub_pitch[sub] +
                           fmt_row_bytes(t->dxgi, x), (const uint8_t *)data + (uint64_t)k * dp + (uint64_t)r_ * rp, row);
        return;
    }
    id<MTLBuffer> sb = staging(0, (uint64_t)row * rows * bd);
    for (uint32_t k = 0; k < bd; k++)
        for (uint32_t r_ = 0; r_ < rows; r_++)
            memcpy((uint8_t *)sb.contents + ((uint64_t)k * rows + r_) * row, (const uint8_t *)data + (uint64_t)k * dp + (uint64_t)r_ * rp, row);
    [blit() copyFromBuffer:sb sourceOffset:0 sourceBytesPerRow:row sourceBytesPerImage:(NSUInteger)row * rows
                sourceSize:MTLSizeMake(bw, bh, bd) toTexture:OBJ(id<MTLTexture>, t->mtl) destinationSlice:slice
          destinationLevel:mip destinationOrigin:MTLOriginMake(x, y, z)];
    t->used = cur_serial();
}

void gfx_default_view_desc(DObj *v) { (void)v; }

void gfx_view_create(DObj *v, int has_desc)
{
    if (!v->res || !v->res->be) return;
    os_mutex_lock(&glock);
    MView *mv = calloc(1, sizeof *mv);
    mv->mk = MK_VIEW;
    if (((MBuf *)v->res->be)->mk == MK_BUF) {   /* buffer views are not used by the title */
        v->be = mv;
        os_mutex_unlock(&glock);
        return;
    }
    MTex *t = v->res->be;
    mv->t = t;
    id<MTLTexture> tex = OBJ(id<MTLTexture>, t->mtl);
    const uint8_t *d = v->vdesc;
    uint32_t fmt = t->dxgi, vdim = 0, a = 0, b = 0, c = 0, e = 0;
    if (has_desc) { memcpy(&fmt, d, 4); memcpy(&vdim, d + 4, 4); memcpy(&a, d + 8, 4); memcpy(&b, d + 12, 4); memcpy(&c, d + 16, 4); memcpy(&e, d + 20, 4); }
    if (!fmt) fmt = t->dxgi;
    if (v->kind == 1) {   /* SRV: (MostDetailedMip, MipLevels[, FirstArraySlice, ArraySize]) */
        MTLPixelFormat pf = pixfmt(fmt, t->bind);
        if (is_depth(t->pf)) pf = t->pf;   /* depth sampled through its own format */
        uint32_t first = has_desc ? a : 0, n = has_desc && b != 0xffffffffu && b ? b : t->mips - first;
        if (first + n > t->mips) n = t->mips - first;
        if (tex && (pf != t->pf || first != 0 || n != t->mips))
            tex = [tex newTextureViewWithPixelFormat:pf textureType:tex.textureType levels:NSMakeRange(first, n)
                                              slices:NSMakeRange(0, tex.textureType == MTLTextureTypeCube ? 6 : tex.arrayLength)];
        mv->tex = RETAIN(tex);
    } else {   /* RTV (MipSlice[, FirstArraySlice, ArraySize]) / DSV (Flags, MipSlice[, First, Size]) */
        if (v->kind == 4) { mv->level = has_desc ? b : 0; mv->slice = has_desc && (vdim == 4 || vdim == 6) ? c : 0; }
        else { mv->level = has_desc ? a : 0; mv->slice = has_desc && (vdim == 5 || vdim == 7) ? b : 0; }
        if (v->kind == 3) {
            MTLPixelFormat pf = pixfmt(fmt, t->bind);
            if (tex && pf != t->pf && !is_depth(t->pf))
                tex = [tex newTextureViewWithPixelFormat:pf];
        }
        mv->tex = RETAIN(tex);
    }
    v->be = mv;
    os_mutex_unlock(&glock);
}

void gfx_input_layout_create(DObj *il, uint64_t code, uint64_t len)
{
    (void)code; (void)len;
    MLayout *l = calloc(1, sizeof *l);
    l->mk = MK_LAYOUT;
    l->n = il->kind > 32 ? 32 : il->kind;
    uint32_t next[16] = {0};
    for (uint32_t i = 0; i < l->n; i++) {   /* D3D11_INPUT_ELEMENT_DESC (32 bytes) */
        uint64_t e = (uint64_t)il->extra + 32ull * i;
        const char *nm = PTR(L64(e));
        snprintf(l->e[i].name, sizeof l->e[i].name, "%s", nm ? nm : "");
        l->e[i].index = L32(e + 8);
        l->e[i].fmt = L32(e + 12);
        l->e[i].slot = L32(e + 16) & 15;
        l->e[i].offset = L32(e + 20);
        l->e[i].inst = L32(e + 24);
        l->e[i].rate = L32(e + 28);
        if (l->e[i].offset == 0xffffffffu) l->e[i].offset = next[l->e[i].slot];
        next[l->e[i].slot] = l->e[i].offset + vtxfmt_size(l->e[i].fmt);
    }
    il->be = l;
}

void gfx_shader_create(DObj *s)
{
    MShader *m = calloc(1, sizeof *m);
    m->mk = MK_SHADER;
    m->hash = dxbc_hash(s->shadow, s->shadow_size);
    dxbc_reflect(s->shadow, s->shadow_size, &m->refl);
    static const char *const stn[] = {"vs", "hs", "ds", "gs", "ps", "cs"};
    NSString *name = [NSString stringWithFormat:@"%s_%016llx", stn[s->kind], (unsigned long long)m->hash];
    id<MTLFunction> fn = [lib newFunctionWithName:name];
    if (!fn) xr_log("[metal] no translated shader %s\n", name.UTF8String);
    m->fn = RETAIN(fn);
    s->be = m;
}

static MTLCompareFunction cmpf(uint32_t f)
{
    static const MTLCompareFunction t[] = {MTLCompareFunctionAlways, MTLCompareFunctionNever, MTLCompareFunctionLess, MTLCompareFunctionEqual,
                                           MTLCompareFunctionLessEqual, MTLCompareFunctionGreater, MTLCompareFunctionNotEqual,
                                           MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways};
    return f < 9 ? t[f] : MTLCompareFunctionAlways;
}
static MTLStencilOperation stencilop(uint32_t o)
{
    static const MTLStencilOperation t[] = {MTLStencilOperationKeep, MTLStencilOperationKeep, MTLStencilOperationZero, MTLStencilOperationReplace,
                                            MTLStencilOperationIncrementClamp, MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
                                            MTLStencilOperationIncrementWrap, MTLStencilOperationDecrementWrap};
    return o < 9 ? t[o] : MTLStencilOperationKeep;
}
static MTLSamplerAddressMode addr(uint32_t a)
{
    switch (a) {
    case 2: return MTLSamplerAddressModeMirrorRepeat;
    case 3: return MTLSamplerAddressModeClampToEdge;
    case 4: return MTLSamplerAddressModeClampToBorderColor;
    case 5: return MTLSamplerAddressModeMirrorClampToEdge;
    default: return MTLSamplerAddressModeRepeat;
    }
}

void gfx_state_create(DObj *st, int kind)
{
    MState *ms = calloc(1, sizeof *ms);
    ms->mk = MK_STATE;
    const uint8_t *d = st->desc;
    uint32_t v[16];
    memcpy(v, d, sizeof v);
    if (kind == GFX_DEPTH) {   /* DepthEnable DepthWriteMask DepthFunc StencilEnable ReadMask WriteMask Front{4} Back{4} */
        MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
        dd.depthCompareFunction = v[0] ? cmpf(v[2]) : MTLCompareFunctionAlways;
        dd.depthWriteEnabled = v[0] && v[1];
        if (v[3]) {
            uint32_t f[4], b[4];
            memcpy(f, d + 20, 16);
            memcpy(b, d + 36, 16);
            MTLStencilDescriptor *sf = [MTLStencilDescriptor new], *sb = [MTLStencilDescriptor new];
            sf.stencilFailureOperation = stencilop(f[0]); sf.depthFailureOperation = stencilop(f[1]);
            sf.depthStencilPassOperation = stencilop(f[2]); sf.stencilCompareFunction = cmpf(f[3]);
            sb.stencilFailureOperation = stencilop(b[0]); sb.depthFailureOperation = stencilop(b[1]);
            sb.depthStencilPassOperation = stencilop(b[2]); sb.stencilCompareFunction = cmpf(b[3]);
            sf.readMask = sb.readMask = d[16];
            sf.writeMask = sb.writeMask = d[17];
            dd.frontFaceStencil = sf;
            dd.backFaceStencil = sb;
        }
        ms->obj = RETAIN([dev newDepthStencilStateWithDescriptor:dd]);
    } else if (kind == GFX_SAMPLER) {   /* Filter AddressU V W MipLODBias MaxAnisotropy ComparisonFunc BorderColor[4] MinLOD MaxLOD */
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        uint32_t f = v[0];
        int aniso = (f & 0x55) == 0x55;
        sd.minFilter = (f & 0x10) || aniso ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.magFilter = (f & 0x04) || aniso ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.mipFilter = (f & 0x01) || aniso ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        if (aniso) sd.maxAnisotropy = v[5] ? (v[5] > 16 ? 16 : v[5]) : 1;
        sd.sAddressMode = addr(v[1]);
        sd.tAddressMode = addr(v[2]);
        sd.rAddressMode = addr(v[3]);
        if (f & 0x80) sd.compareFunction = cmpf(v[6]);
        float bc[4], minl, maxl;
        memcpy(bc, d + 28, 16);
        memcpy(&minl, d + 44, 4);
        memcpy(&maxl, d + 48, 4);
        sd.borderColor = bc[3] == 0 ? MTLSamplerBorderColorTransparentBlack : bc[0] > 0.5f ? MTLSamplerBorderColorOpaqueWhite : MTLSamplerBorderColorOpaqueBlack;
        sd.lodMinClamp = minl > 0 ? minl : 0;
        sd.lodMaxClamp = maxl < 1000 ? maxl : FLT_MAX;
        ms->obj = RETAIN([dev newSamplerStateWithDescriptor:sd]);
    }
    st->be = ms;   /* blend / rasterizer states are read from st->desc at draw time */
}

/* ---------------------------------------------------------------- render passes */
typedef struct PassKey { void *rt[GFX_MAX_RT]; uint32_t rtl[GFX_MAX_RT], rts[GFX_MAX_RT]; void *ds; uint32_t dsl, dss; } PassKey;
static PassKey cur_pass;
static uint32_t pass_w, pass_h;

static id<MTLRenderCommandEncoder> begin_pass(const PassKey *k, int clear_rt, const float *color, int clear_ds, uint32_t dsflags,
                                              float depth, uint8_t stencil)
{
    end_encoders();
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    pass_w = pass_h = 0;
    for (int i = 0; i < GFX_MAX_RT; i++) {
        if (!k->rt[i]) continue;
        id<MTLTexture> t = OBJ(id<MTLTexture>, k->rt[i]);
        rp.colorAttachments[i].texture = t;
        rp.colorAttachments[i].level = k->rtl[i];
        if (t.textureType == MTLTextureType3D) rp.colorAttachments[i].depthPlane = k->rts[i];
        else rp.colorAttachments[i].slice = k->rts[i];
        rp.colorAttachments[i].loadAction = clear_rt ? MTLLoadActionClear : MTLLoadActionLoad;
        if (clear_rt) rp.colorAttachments[i].clearColor = MTLClearColorMake(color[0], color[1], color[2], color[3]);
        rp.colorAttachments[i].storeAction = MTLStoreActionStore;
        uint32_t w = (uint32_t)t.width >> k->rtl[i], h = (uint32_t)t.height >> k->rtl[i];
        if (!pass_w || w < pass_w) pass_w = w ? w : 1;
        if (!pass_h || h < pass_h) pass_h = h ? h : 1;
    }
    if (k->ds) {
        id<MTLTexture> t = OBJ(id<MTLTexture>, k->ds);
        rp.depthAttachment.texture = t;
        rp.depthAttachment.level = k->dsl;
        rp.depthAttachment.slice = k->dss;
        rp.depthAttachment.loadAction = clear_ds && (dsflags & 1) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.depthAttachment.clearDepth = depth;
        rp.depthAttachment.storeAction = MTLStoreActionStore;
        if (has_stencil(t.pixelFormat)) {
            rp.stencilAttachment.texture = t;
            rp.stencilAttachment.level = k->dsl;
            rp.stencilAttachment.slice = k->dss;
            rp.stencilAttachment.loadAction = clear_ds && (dsflags & 2) ? MTLLoadActionClear : MTLLoadActionLoad;
            rp.stencilAttachment.clearStencil = stencil;
            rp.stencilAttachment.storeAction = MTLStoreActionStore;
        }
        uint32_t w = (uint32_t)t.width >> k->dsl, h = (uint32_t)t.height >> k->dsl;
        if (!pass_w || w < pass_w) pass_w = w ? w : 1;
        if (!pass_h || h < pass_h) pass_h = h ? h : 1;
    }
    if (!pass_w) { pass_w = 1; pass_h = 1; }
    renc = [cur_cmd() renderCommandEncoderWithDescriptor:rp];
    cur_pass = *k;
    return renc;
}

static void pass_key(GfxState *s, PassKey *k)
{
    memset(k, 0, sizeof *k);
    for (int i = 0; i < GFX_MAX_RT; i++) {
        MView *v = be(s->rtv[i]);
        if (v && v->tex) { k->rt[i] = v->tex; k->rtl[i] = v->level; k->rts[i] = v->slice; }
    }
    MView *v = be(s->dsv);
    if (v && v->tex) { k->ds = v->tex; k->dsl = v->level; k->dss = v->slice; }
}

void gfx_clear_rtv(DObj *v, const float color[4])
{
    MView *mv = be(v);
    if (!mv || !mv->tex) return;
    os_mutex_lock(&glock);
    PassKey k = {0};
    k.rt[0] = mv->tex; k.rtl[0] = mv->level; k.rts[0] = mv->slice;
    begin_pass(&k, 1, color, 0, 0, 0, 0);
    end_encoders();
    memset(&cur_pass, 0, sizeof cur_pass);
    os_mutex_unlock(&glock);
}
void gfx_clear_dsv(DObj *v, uint32_t flags, float depth, uint8_t stencil)
{
    MView *mv = be(v);
    if (!mv || !mv->tex) return;
    os_mutex_lock(&glock);
    PassKey k = {0};
    k.ds = mv->tex; k.dsl = mv->level; k.dss = mv->slice;
    begin_pass(&k, 0, 0, 1, flags, depth, stencil);
    end_encoders();
    memset(&cur_pass, 0, sizeof cur_pass);
    os_mutex_unlock(&glock);
}

/* ---------------------------------------------------------------- pipelines */
static MTLBlendFactor bfac(uint32_t b)
{
    switch (b) {
    case 1: return MTLBlendFactorZero;
    case 2: return MTLBlendFactorOne;
    case 3: return MTLBlendFactorSourceColor;
    case 4: return MTLBlendFactorOneMinusSourceColor;
    case 5: return MTLBlendFactorSourceAlpha;
    case 6: return MTLBlendFactorOneMinusSourceAlpha;
    case 7: return MTLBlendFactorDestinationAlpha;
    case 8: return MTLBlendFactorOneMinusDestinationAlpha;
    case 9: return MTLBlendFactorDestinationColor;
    case 10: return MTLBlendFactorOneMinusDestinationColor;
    case 11: return MTLBlendFactorSourceAlphaSaturated;
    case 14: return MTLBlendFactorBlendColor;
    case 15: return MTLBlendFactorOneMinusBlendColor;
    case 16: return MTLBlendFactorSource1Color;
    case 17: return MTLBlendFactorOneMinusSource1Color;
    case 18: return MTLBlendFactorSource1Alpha;
    case 19: return MTLBlendFactorOneMinusSource1Alpha;
    default: return MTLBlendFactorOne;
    }
}
static MTLBlendOperation bop(uint32_t o)
{
    switch (o) {
    case 2: return MTLBlendOperationSubtract;
    case 3: return MTLBlendOperationReverseSubtract;
    case 4: return MTLBlendOperationMin;
    case 5: return MTLBlendOperationMax;
    default: return MTLBlendOperationAdd;
    }
}

typedef struct PsoKey {
    void *vs, *ps, *layout;
    uint32_t strides[GFX_MAX_VB];
    uint32_t color[GFX_MAX_RT], depth, stencil;
    uint8_t blend[8 + 8 * 32];
} PsoKey;
typedef struct PsoEnt { PsoKey k; void *pso; int used; } PsoEnt;
#define PSO_CAP 4096
static PsoEnt psos[PSO_CAP];

static id<MTLRenderPipelineState> pipeline(GfxState *s, MShader *vs, MShader *ps, MLayout *lay)
{
    PsoKey k;
    memset(&k, 0, sizeof k);
    k.vs = vs; k.ps = ps; k.layout = lay;
    if (lay)
        for (uint32_t i = 0; i < lay->n; i++) k.strides[lay->e[i].slot] = s->vb_stride[lay->e[i].slot];
    for (int i = 0; i < GFX_MAX_RT; i++) if (cur_pass.rt[i]) k.color[i] = (uint32_t)OBJ(id<MTLTexture>, cur_pass.rt[i]).pixelFormat;
    if (cur_pass.ds) {
        MTLPixelFormat pf = OBJ(id<MTLTexture>, cur_pass.ds).pixelFormat;
        k.depth = (uint32_t)pf;
        k.stencil = has_stencil(pf) ? (uint32_t)pf : 0;
    }
    if (s->blend) memcpy(k.blend, s->blend->desc, sizeof k.blend);
    uint64_t h = dxbc_hash(&k, sizeof k);
    for (uint32_t i = 0; i < PSO_CAP; i++) {
        PsoEnt *e = &psos[(h + i) % PSO_CAP];
        if (!e->used) break;
        if (!memcmp(&e->k, &k, sizeof k)) return OBJ(id<MTLRenderPipelineState>, e->pso);
    }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = OBJ(id<MTLFunction>, vs->fn);
    pd.fragmentFunction = ps ? OBJ(id<MTLFunction>, ps->fn) : nil;
    if (lay) {
        MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
        for (uint32_t i = 0; i < lay->n; i++) {
            int reg = -1;
            for (int j = 0; j < vs->refl.nin; j++)
                if (!strcasecmp(vs->refl.in[j].name, lay->e[i].name) && vs->refl.in[j].index == lay->e[i].index) reg = (int)vs->refl.in[j].reg;
            if (reg < 0) continue;
            vd.attributes[reg].format = vtxfmt(lay->e[i].fmt);
            vd.attributes[reg].offset = lay->e[i].offset;
            vd.attributes[reg].bufferIndex = 16 + lay->e[i].slot;
            MTLVertexBufferLayoutDescriptor *bl = vd.layouts[16 + lay->e[i].slot];
            bl.stride = k.strides[lay->e[i].slot] ? k.strides[lay->e[i].slot] : 4;
            if (lay->e[i].inst) { bl.stepFunction = MTLVertexStepFunctionPerInstance; bl.stepRate = lay->e[i].rate ? lay->e[i].rate : 1; }
        }
        pd.vertexDescriptor = vd;
    }
    const uint8_t *bd = s->blend ? s->blend->desc : 0;
    uint32_t a2c = 0, indep = 0;
    if (bd) { memcpy(&a2c, bd, 4); memcpy(&indep, bd + 4, 4); }
    pd.alphaToCoverageEnabled = a2c != 0;
    for (int i = 0; i < GFX_MAX_RT; i++) {
        if (!k.color[i]) continue;
        MTLRenderPipelineColorAttachmentDescriptor *ca = pd.colorAttachments[i];
        ca.pixelFormat = (MTLPixelFormat)k.color[i];
        if (bd) {
            uint32_t r[8];
            memcpy(r, bd + 8 + 32 * (indep ? i : 0), 32);
            ca.blendingEnabled = r[0] != 0;
            ca.sourceRGBBlendFactor = bfac(r[1]);
            ca.destinationRGBBlendFactor = bfac(r[2]);
            ca.rgbBlendOperation = bop(r[3]);
            ca.sourceAlphaBlendFactor = bfac(r[4]);
            ca.destinationAlphaBlendFactor = bfac(r[5]);
            ca.alphaBlendOperation = bop(r[6]);
            uint32_t m = r[7] & 15;
            ca.writeMask = (m & 1 ? MTLColorWriteMaskRed : 0) | (m & 2 ? MTLColorWriteMaskGreen : 0) | (m & 4 ? MTLColorWriteMaskBlue : 0) |
                           (m & 8 ? MTLColorWriteMaskAlpha : 0);
        }
    }
    pd.depthAttachmentPixelFormat = (MTLPixelFormat)k.depth;
    pd.stencilAttachmentPixelFormat = (MTLPixelFormat)k.stencil;
    NSError *err = nil;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    if (!pso) {
        static int nerr;
        if (nerr++ < 20) xr_log("[metal] pipeline (vs %016llx ps %016llx) failed: %s\n", (unsigned long long)vs->hash,
                                ps ? (unsigned long long)ps->hash : 0ull, err.localizedDescription.UTF8String);
        return nil;
    }
    for (uint32_t i = 0; i < PSO_CAP; i++) {
        PsoEnt *e = &psos[(h + i) % PSO_CAP];
        if (e->used) continue;
        e->k = k;
        e->pso = RETAIN(pso);
        e->used = 1;
        break;
    }
    return pso;
}

/* ---------------------------------------------------------------- draws */
static void bind_cbs(id<MTLRenderCommandEncoder> e, GfxState *s, int stage, uint32_t mask)
{
    GfxStage *g = &s->st[stage];
    for (int i = 0; i < GFX_MAX_CB; i++) {
        if (!(mask >> i & 1)) continue;
        MBuf *b = be(g->cb[i]);
        if (!b) continue;
        uint32_t off = g->cb_first[i] * 16, len = g->cb_num[i] ? g->cb_num[i] * 16 : b->size;
        if (off >= b->size) continue;
        if (off + len > ((b->size + 15) & ~15u)) len = ((b->size + 15) & ~15u) - off;
        const uint8_t *p = b->cpu + off;
        if (len <= 4096) {
            if (stage == GFX_VS) [e setVertexBytes:p length:len atIndex:i];
            else [e setFragmentBytes:p length:len atIndex:i];
        } else {
            if (!ring || ring_off + len > RING_SIZE) { ring = [dev newBufferWithLength:RING_SIZE options:MTLResourceStorageModeShared]; ring_off = 0; }
            memcpy((uint8_t *)ring.contents + ring_off, p, len);
            if (stage == GFX_VS) [e setVertexBuffer:ring offset:ring_off atIndex:i];
            else [e setFragmentBuffer:ring offset:ring_off atIndex:i];
            ring_off = (ring_off + len + 255) & ~255u;
        }
    }
}
static void bind_tex(id<MTLRenderCommandEncoder> e, GfxState *s, int stage, uint32_t tmask, uint32_t smask)
{
    GfxStage *g = &s->st[stage];
    uint64_t ser = cur_serial();
    for (int i = 0; i < 32; i++) {
        if (!(tmask >> i & 1) || i >= GFX_MAX_SRV) continue;
        MView *v = be(g->srv[i]);
        id<MTLTexture> t = v ? OBJ(id<MTLTexture>, v->tex) : nil;
        if (v && v->t) v->t->used = ser;
        if (stage == GFX_VS) [e setVertexTexture:t atIndex:i]; else [e setFragmentTexture:t atIndex:i];
    }
    for (int i = 0; i < GFX_MAX_SAMP; i++) {
        if (!(smask >> i & 1)) continue;
        MState *st = be(g->samp[i]);
        id<MTLSamplerState> ss = st ? OBJ(id<MTLSamplerState>, st->obj) : nil;
        if (!ss) {
            static id<MTLSamplerState> def;
            if (!def) { MTLSamplerDescriptor *d = [MTLSamplerDescriptor new]; d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear; def = [dev newSamplerStateWithDescriptor:d]; }
            ss = def;
        }
        if (stage == GFX_VS) [e setVertexSamplerState:ss atIndex:i]; else [e setFragmentSamplerState:ss atIndex:i];
    }
}

static id<MTLRenderCommandEncoder> prepare(GfxState *s, MShader **vso)
{
    MShader *vs = be(s->st[GFX_VS].shader), *ps = be(s->st[GFX_PS].shader);
    if (!vs || !vs->fn) return nil;
    PassKey k;
    pass_key(s, &k);
    if (!renc || memcmp(&k, &cur_pass, sizeof k)) begin_pass(&k, 0, 0, 0, 0, 0, 0);
    id<MTLRenderCommandEncoder> e = renc;
    id<MTLRenderPipelineState> pso = pipeline(s, vs, ps && ps->fn ? ps : 0, be(s->layout));
    if (!pso) return nil;
    [e setRenderPipelineState:pso];
    /* depth-stencil */
    MState *ds = be(s->depth);
    static id<MTLDepthStencilState> def_ds;
    if (!def_ds) {
        MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
        d.depthCompareFunction = MTLCompareFunctionLess;
        d.depthWriteEnabled = YES;
        def_ds = [dev newDepthStencilStateWithDescriptor:d];
    }
    [e setDepthStencilState:ds && ds->obj ? OBJ(id<MTLDepthStencilState>, ds->obj) : def_ds];
    [e setStencilReferenceValue:s->stencil_ref];
    [e setBlendColorRed:s->blend_factor[0] green:s->blend_factor[1] blue:s->blend_factor[2] alpha:s->blend_factor[3]];
    /* rasterizer: FillMode CullMode FrontCounterClockwise DepthBias DepthBiasClamp SlopeScaledDepthBias DepthClipEnable ScissorEnable */
    uint32_t fill = 3, cull = 3, ccw = 0, clip = 1, scis = 0;
    int32_t bias = 0;
    float bclamp = 0, slope = 0;
    if (s->raster) {
        const uint8_t *r = s->raster->desc;
        memcpy(&fill, r, 4); memcpy(&cull, r + 4, 4); memcpy(&ccw, r + 8, 4); memcpy(&bias, r + 12, 4);
        memcpy(&bclamp, r + 16, 4); memcpy(&slope, r + 20, 4); memcpy(&clip, r + 24, 4); memcpy(&scis, r + 28, 4);
    }
    [e setTriangleFillMode:fill == 2 ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    [e setCullMode:cull == 2 ? MTLCullModeFront : cull == 3 ? MTLCullModeBack : MTLCullModeNone];
    [e setFrontFacingWinding:ccw ? MTLWindingCounterClockwise : MTLWindingClockwise];
    /* D3D depth bias is in units of the depth format's resolution: 2^-24 for 24-bit UNORM.  Depth32Float near
     * the far plane (exponent -1) has the same 2^-24 spacing, so the title's values carry over unchanged. */
    [e setDepthBias:(float)bias slopeScale:slope clamp:bclamp];
    [e setDepthClipMode:clip ? MTLDepthClipModeClip : MTLDepthClipModeClamp];
    /* viewport / scissor */
    GfxViewport vp = s->nvp ? s->vp[0] : (GfxViewport){0, 0, (float)pass_w, (float)pass_h, 0, 1};
    [e setViewport:(MTLViewport){vp.x, vp.y, vp.w, vp.h, vp.zmin, vp.zmax}];
    MTLScissorRect sr = {0, 0, pass_w, pass_h};
    if (scis && s->nsc) {
        int32_t l = s->sc[0].l < 0 ? 0 : s->sc[0].l, t = s->sc[0].t < 0 ? 0 : s->sc[0].t;
        int32_t r = s->sc[0].r > (int32_t)pass_w ? (int32_t)pass_w : s->sc[0].r, b = s->sc[0].b > (int32_t)pass_h ? (int32_t)pass_h : s->sc[0].b;
        if (r < l) r = l;
        if (b < t) b = t;
        sr = (MTLScissorRect){(NSUInteger)l, (NSUInteger)t, (NSUInteger)(r - l), (NSUInteger)(b - t)};
    }
    [e setScissorRect:sr];
    /* resources */
    bind_cbs(e, s, GFX_VS, vs->refl.cb_mask);
    bind_tex(e, s, GFX_VS, vs->refl.tex_mask, vs->refl.samp_mask);
    if (ps && ps->fn) {
        bind_cbs(e, s, GFX_PS, ps->refl.cb_mask);
        bind_tex(e, s, GFX_PS, ps->refl.tex_mask, ps->refl.samp_mask);
    }
    uint64_t ser = cur_serial();
    for (int i = 0; i < GFX_MAX_VB; i++) {
        MBuf *b = be(s->vb[i]);
        if (!b || !b->mtl) continue;
        b->used = ser;
        [e setVertexBuffer:OBJ(id<MTLBuffer>, b->mtl) offset:s->vb_offset[i] atIndex:16 + i];
    }
    *vso = vs;
    return e;
}

static MTLPrimitiveType prim(uint32_t t)
{
    switch (t) {
    case 1: return MTLPrimitiveTypePoint;
    case 2: return MTLPrimitiveTypeLine;
    case 3: return MTLPrimitiveTypeLineStrip;
    case 5: return MTLPrimitiveTypeTriangleStrip;
    default: return MTLPrimitiveTypeTriangle;
    }
}

void gfx_draw(GfxState *s, int kind, uint32_t count, uint32_t inst, uint32_t first, int32_t bv, uint32_t fi)
{
    if (!count) return;
    os_mutex_lock(&glock);
    MShader *vs;
    id<MTLRenderCommandEncoder> e = prepare(s, &vs);
    if (e) {
        MTLPrimitiveType pt = prim(s->topology);
        if (kind == GFX_DRAW || kind == GFX_DRAW_INSTANCED) {
            [e drawPrimitives:pt vertexStart:first vertexCount:count instanceCount:kind == GFX_DRAW ? 1 : inst baseInstance:kind == GFX_DRAW ? 0 : fi];
        } else {
            MBuf *ib = be(s->ib);
            if (ib && ib->mtl) {
                int is32 = s->ib_format == 42;
                uint32_t isz = is32 ? 4 : 2;
                uint64_t off = s->ib_offset + (uint64_t)first * isz;
                id<MTLBuffer> buf = OBJ(id<MTLBuffer>, ib->mtl);
                if (off & 3) {   /* Metal wants 4-byte aligned index offsets: copy the range */
                    buf = staging(ib->cpu + off, (uint64_t)count * isz);
                    off = 0;
                }
                ib->used = cur_serial();
                [e drawIndexedPrimitives:pt indexCount:count indexType:is32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16 indexBuffer:buf
                       indexBufferOffset:off instanceCount:kind == GFX_DRAW_INDEXED ? 1 : inst baseVertex:bv
                            baseInstance:kind == GFX_DRAW_INDEXED ? 0 : fi];
            }
        }
        draws++;
    }
    os_mutex_unlock(&glock);
}

void gfx_dispatch(GfxState *s, uint32_t x, uint32_t y, uint32_t z)
{
    (void)s; (void)x; (void)y; (void)z;
    static int warned;
    if (!warned++) xr_log("[metal] compute dispatch not supported (the title's shaders contain none)\n");
}

/* ---------------------------------------------------------------- map / copy */
void *gfx_map(DObj *r, uint32_t sub, uint32_t type, uint32_t *rp, uint32_t *dp)
{
    os_mutex_lock(&glock);
    void *ret = 0;
    MBuf *b = be(r);
    if (b && b->mk == MK_BUF) {
        if (b->mtl && type == 4 && b->used > serial_done) {   /* WRITE_DISCARD while in use: rename */
            release_obj(b->mtl);
            id<MTLBuffer> nb = [dev newBufferWithLength:(b->size + 15) & ~15u options:MTLResourceStorageModeShared];
            b->mtl = RETAIN(nb);
            b->cpu = nb.contents;
            b->used = 0;
        } else if (b->mtl && (type == 1 || type == 2 || type == 3)) {
            wait_idle_for(b->used);
        }
        *rp = b->size;
        *dp = b->size;
        ret = b->cpu;
    } else if (b && b->mk == MK_TEX) {
        MTex *t = (MTex *)b;
        if (t->staging) {
            wait_idle_for(t->used);
            *rp = t->sub_pitch[sub % 64];
            *dp = t->sub_pitch[sub % 64] * t->sub_rows[sub % 64];
            ret = (uint8_t *)OBJ(id<MTLBuffer>, t->mtl).contents + t->sub_off[sub % 64];
        } else {
            if (!t->shadow) t->shadow = calloc(1, (size_t)fmt_row_bytes(t->dxgi, t->w) * fmt_rows(t->dxgi, t->h) + 16);
            uint32_t mip, slice, w, h, dd;
            sub_dims(t, sub, &mip, &slice, &w, &h, &dd);
            *rp = fmt_row_bytes(t->dxgi, w);
            *dp = *rp * fmt_rows(t->dxgi, h);
            ret = t->shadow;
        }
    }
    os_mutex_unlock(&glock);
    return ret;
}
void gfx_unmap(DObj *r, uint32_t sub)
{
    MTex *t = be(r);
    if (!t || t->mk != MK_TEX || t->staging || !t->shadow) return;
    os_mutex_lock(&glock);
    uint32_t mip, slice, w, h, dd;
    sub_dims(t, sub, &mip, &slice, &w, &h, &dd);
    upload_tex(t, sub, 0, t->shadow, fmt_row_bytes(t->dxgi, w), 0);
    os_mutex_unlock(&glock);
}
void gfx_update_subresource(DObj *r, uint32_t sub, const uint32_t *box, const void *data, uint32_t rp, uint32_t dp)
{
    void *p = be(r);
    if (!p) return;
    os_mutex_lock(&glock);
    if (((MBuf *)p)->mk == MK_BUF) {
        MBuf *b = p;
        uint32_t x0 = box ? box[0] : 0, x1 = box ? box[3] : b->size;
        if (x1 > b->size) x1 = b->size;
        if (x1 > x0) {
            if (!b->mtl) memcpy(b->cpu + x0, data, x1 - x0);   /* constant buffer: CPU copy, uploaded at draw */
            else {
                id<MTLBuffer> sb = staging(data, x1 - x0);
                [blit() copyFromBuffer:sb sourceOffset:0 toBuffer:OBJ(id<MTLBuffer>, b->mtl) destinationOffset:x0 size:x1 - x0];
                b->used = cur_serial();
            }
        }
    } else {
        upload_tex(p, sub, box, data, rp, dp);
    }
    os_mutex_unlock(&glock);
}

static void copy_tex_region(MTex *dt, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, MTex *st, uint32_t ss, const uint32_t *box)
{
    uint32_t smip, ssl, sw, sh, sd, dmip, dsl, dw, dh, dd;
    sub_dims(st, ss, &smip, &ssl, &sw, &sh, &sd);
    sub_dims(dt, ds, &dmip, &dsl, &dw, &dh, &dd);
    uint32_t bx = 0, by = 0, bz = 0, bw = sw, bh = sh, bd = sd;
    if (box) { bx = box[0]; by = box[1]; bz = box[2]; bw = box[3] - box[0]; bh = box[4] - box[1]; bd = box[5] - box[2]; }
    if (!bw || !bh || !bd) return;
    id<MTLBlitCommandEncoder> b = blit();
    if (!st->staging && !dt->staging) {
        [b copyFromTexture:OBJ(id<MTLTexture>, st->mtl) sourceSlice:ssl sourceLevel:smip sourceOrigin:MTLOriginMake(bx, by, bz)
                sourceSize:MTLSizeMake(bw, bh, bd) toTexture:OBJ(id<MTLTexture>, dt->mtl) destinationSlice:dsl destinationLevel:dmip
         destinationOrigin:MTLOriginMake(x, y, z)];
    } else if (!st->staging && dt->staging) {   /* GPU -> CPU readback */
        uint64_t off = dt->sub_off[ds % 64] + (uint64_t)(y / (fmt_is_bc(dt->dxgi) ? 4 : 1)) * dt->sub_pitch[ds % 64] + fmt_row_bytes(dt->dxgi, x);
        [b copyFromTexture:OBJ(id<MTLTexture>, st->mtl) sourceSlice:ssl sourceLevel:smip sourceOrigin:MTLOriginMake(bx, by, bz)
                sourceSize:MTLSizeMake(bw, bh, bd) toBuffer:OBJ(id<MTLBuffer>, dt->mtl) destinationOffset:off
         destinationBytesPerRow:dt->sub_pitch[ds % 64] destinationBytesPerImage:(NSUInteger)dt->sub_pitch[ds % 64] * dt->sub_rows[ds % 64]];
    } else if (st->staging && !dt->staging) {
        uint64_t off = st->sub_off[ss % 64] + (uint64_t)(by / (fmt_is_bc(st->dxgi) ? 4 : 1)) * st->sub_pitch[ss % 64] + fmt_row_bytes(st->dxgi, bx);
        [b copyFromBuffer:OBJ(id<MTLBuffer>, st->mtl) sourceOffset:off sourceBytesPerRow:st->sub_pitch[ss % 64]
            sourceBytesPerImage:(NSUInteger)st->sub_pitch[ss % 64] * st->sub_rows[ss % 64] sourceSize:MTLSizeMake(bw, bh, bd)
                      toTexture:OBJ(id<MTLTexture>, dt->mtl) destinationSlice:dsl destinationLevel:dmip destinationOrigin:MTLOriginMake(x, y, z)];
    }
    uint64_t ser = cur_serial();
    st->used = dt->used = ser;
}

void gfx_copy_resource(DObj *d, DObj *s)
{
    void *dp = be(d), *sp = be(s);
    if (!dp || !sp) return;
    os_mutex_lock(&glock);
    if (((MBuf *)dp)->mk == MK_BUF && ((MBuf *)sp)->mk == MK_BUF) {
        MBuf *db = dp, *sb = sp;
        uint32_t n = db->size < sb->size ? db->size : sb->size;
        if (db->mtl && sb->mtl) {
            [blit() copyFromBuffer:OBJ(id<MTLBuffer>, sb->mtl) sourceOffset:0 toBuffer:OBJ(id<MTLBuffer>, db->mtl) destinationOffset:0 size:n];
            db->used = sb->used = cur_serial();
        } else memcpy(db->cpu, sb->cpu, n);
    } else if (((MTex *)dp)->mk == MK_TEX && ((MTex *)sp)->mk == MK_TEX) {
        MTex *dt = dp, *st = sp;
        uint32_t n = dt->mips * dt->layers;
        for (uint32_t i = 0; i < n && i < st->mips * st->layers; i++) copy_tex_region(dt, i, 0, 0, 0, st, i, 0);
    }
    os_mutex_unlock(&glock);
}
void gfx_copy_subresource_region(DObj *d, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, DObj *s, uint32_t ss, const uint32_t *box)
{
    void *dp = be(d), *sp = be(s);
    if (!dp || !sp) return;
    os_mutex_lock(&glock);
    if (((MBuf *)dp)->mk == MK_BUF && ((MBuf *)sp)->mk == MK_BUF) {
        MBuf *db = dp, *sb = sp;
        uint32_t x0 = box ? box[0] : 0, x1 = box ? box[3] : sb->size;
        if (x1 > x0 && x + (x1 - x0) <= db->size) {
            if (db->mtl && sb->mtl) {
                [blit() copyFromBuffer:OBJ(id<MTLBuffer>, sb->mtl) sourceOffset:x0 toBuffer:OBJ(id<MTLBuffer>, db->mtl) destinationOffset:x size:x1 - x0];
                db->used = sb->used = cur_serial();
            } else memcpy(db->cpu + x, sb->cpu + x0, x1 - x0);
        }
    } else if (((MTex *)dp)->mk == MK_TEX && ((MTex *)sp)->mk == MK_TEX) {
        copy_tex_region(dp, ds, x, y, z, sp, ss, box);
    }
    os_mutex_unlock(&glock);
}
void gfx_generate_mips(DObj *v)
{
    MView *mv = be(v);
    if (!mv || !mv->t || mv->t->staging) return;
    os_mutex_lock(&glock);
    [blit() generateMipmapsForTexture:OBJ(id<MTLTexture>, mv->t->mtl)];
    mv->t->used = cur_serial();
    os_mutex_unlock(&glock);
}

/* ---------------------------------------------------------------- present */
void gfx_present(DObj *sw, DObj *bb, uint32_t sync)
{
    (void)sw; (void)sync;
    os_mutex_lock(&glock);
    MTex *t = be(bb);
    CAMetalLayer *layer = OBJ(CAMetalLayer *, gfx_metal_layer);
    if (layer && t && t->mk == MK_TEX && !t->staging && present_pso) {
        end_encoders();
        memset(&cur_pass, 0, sizeof cur_pass);
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer nextDrawable];
            if (drawable) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = drawable.texture;
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [cur_cmd() renderCommandEncoderWithDescriptor:rp];
                /* Default Fit shows the entire console frame. Optional Fill
                 * crops UVs; both modes preserve the original game aspect. */
                uint32_t dw = (uint32_t)drawable.texture.width, dh = (uint32_t)drawable.texture.height;
                float uv[4]; double vp[4];
                gfx_present_layout(t->w, t->h, dw, dh,
                    __atomic_load_n(&present_fill, __ATOMIC_RELAXED), uv, vp);
                [e setViewport:(MTLViewport){vp[0], vp[1], vp[2], vp[3], 0, 1}];
                [e setRenderPipelineState:present_pso];
                [e setFragmentBytes:uv length:sizeof uv atIndex:0];
                [e setFragmentTexture:OBJ(id<MTLTexture>, t->mtl) atIndex:0];
                [e setFragmentSamplerState:present_samp atIndex:0];
                [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [e endEncoding];
                [cur_cmd() presentDrawable:drawable];
            }
        }
    }
    if (cmd) {
        dispatch_semaphore_t sem = inflight;
        [cmd addCompletedHandler:^(id<MTLCommandBuffer> b) {
            if (b.status == MTLCommandBufferStatusError)
                xr_log("[metal] command buffer failed: %s\n", b.error.localizedDescription.UTF8String);
            dispatch_semaphore_signal(sem);
        }];
        submit(0);
        os_mutex_unlock(&glock);
        dispatch_semaphore_wait(inflight, DISPATCH_TIME_FOREVER);
    } else {
        os_mutex_unlock(&glock);
    }
    frames++;
    if (frames <= 3 || frames % 600 == 0) xr_log("[metal] frame %llu (%llu draws)\n", (unsigned long long)frames, (unsigned long long)draws);
}
