/* XAudio2 2.9 (xaudio2_9.dll as loaded by Miles) and X3DAudio.
 *
 * One engine thread (guest-capable, because voice callbacks are guest code)
 * runs 10 ms processing passes: voice callbacks, mixing of every started
 * source voice into the mastering format (format conversion, resampling,
 * output matrix, volumes), buffer/stream end callbacks, then a blocking write
 * to the host device which paces the whole engine.  Submix voices pass audio
 * through to the master with their volume; effects are accepted and bypassed.
 *
 * Interface layouts (no IUnknown on voices / callbacks):
 *   IXAudio2: 0 QI 1 AddRef 2 Release 3 RegisterForCallbacks 4 UnregisterForCallbacks
 *             5 CreateSourceVoice 6 CreateSubmixVoice 7 CreateMasteringVoice 8 StartEngine
 *             9 StopEngine 10 CommitChanges 11 GetPerformanceData 12 SetDebugConfiguration
 *   IXAudio2Voice: 0 GetVoiceDetails 1 SetOutputVoices 2 SetEffectChain 3 EnableEffect
 *             4 DisableEffect 5 GetEffectState 6 SetEffectParameters 7 GetEffectParameters
 *             8 SetFilterParameters 9 GetFilterParameters 10 SetOutputFilterParameters
 *             11 GetOutputFilterParameters 12 SetVolume 13 GetVolume 14 SetChannelVolumes
 *             15 GetChannelVolumes 16 SetOutputMatrix 17 GetOutputMatrix 18 DestroyVoice
 *   IXAudio2SourceVoice: 19 Start 20 Stop 21 SubmitSourceBuffer 22 FlushSourceBuffers
 *             23 Discontinuity 24 ExitLoop 25 GetState 26 SetFrequencyRatio 27 GetFrequencyRatio
 *             28 SetSourceSampleRate
 *   IXAudio2MasteringVoice: 19 GetChannelMask
 *   IXAudio2VoiceCallback: 0 OnVoiceProcessingPassStart(bytes) 1 OnVoiceProcessingPassEnd
 *             2 OnStreamEnd 3 OnBufferStart(ctx) 4 OnBufferEnd(ctx) 5 OnLoopEnd(ctx) 6 OnVoiceError
 *   IXAudio2EngineCallback: 0 OnProcessingPassStart 1 OnProcessingPassEnd 2 OnCriticalError */
#include "hle.h"
#include "audio_out.h"
#include <math.h>

#define M(name) static void name(Ctx *c)
#define QUANTUM 480            /* frames per pass at the mastering rate (10 ms at 48 kHz) */
#define MAXCH 8
#define MAXBUF 64
#define MAXVOICES 256

static float argf(uint64_t v) { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); return f; }

typedef struct XBuf { uint32_t flags, bytes; uint64_t data; uint32_t play_begin, play_len, loop_begin, loop_len, loop_count; uint64_t ctx; } XBuf;

enum { V_SOURCE, V_SUBMIX, V_MASTER };
typedef struct Voice {
    const xr_fn *vtbl;               /* guest-visible interface pointer = &voice */
    int kind, alive;
    uint32_t channels, rate;         /* input format */
    int fmt;                         /* 0 = s16, 1 = f32, 2 = u8, 3 = s24, 4 = s32 */
    uint32_t block;                  /* bytes per frame */
    uint64_t callback;               /* IXAudio2VoiceCallback* (guest) */
    float volume, chvol[MAXCH], matrix[MAXCH * MAXCH];
    int has_matrix;
    float freq_ratio;
    struct Voice *dest;              /* output voice (0 = master) */
    int started;
    XBuf q[MAXBUF];
    int qhead, qn;
    double pos;                      /* frame position in the current buffer */
    int started_cur;                 /* OnBufferStart sent for the current buffer */
    uint64_t samples_played;
} Voice;

static OsMutex lock;
static Voice *voices[MAXVOICES];
static int nvoices;
static Voice *master;
static uint64_t engine_cb[8];
static int nengine_cb, engine_running, thread_started;
static uint32_t out_rate = 48000, out_ch = 2;

/* ---------------------------------------------------------------- format */
static int parse_format(uint64_t wf, Voice *v)
{
    uint16_t tag = (uint16_t)L16(wf);
    v->channels = L16(wf + 2);
    v->rate = L32(wf + 4);
    v->block = L16(wf + 12);
    uint16_t bits = (uint16_t)L16(wf + 14);
    if (tag == 0xfffe && L16(wf + 16) >= 22) tag = (uint16_t)L16(wf + 24);   /* extensible: SubFormat GUID's first word */
    if (tag == 3 && bits == 32) v->fmt = 1;
    else if (tag == 1 && bits == 16) v->fmt = 0;
    else if (tag == 1 && bits == 8) v->fmt = 2;
    else if (tag == 1 && bits == 24) v->fmt = 3;
    else if (tag == 1 && bits == 32) v->fmt = 4;
    else { xr_log("[xaudio] unsupported source format tag %u bits %u\n", tag, bits); return 0; }
    if (v->channels > MAXCH) v->channels = MAXCH;
    return 1;
}
static float sample_at(const Voice *v, const uint8_t *p, uint32_t ch)
{
    switch (v->fmt) {
    case 0: { int16_t s; memcpy(&s, p + 2 * ch, 2); return s / 32768.0f; }
    case 1: { float f; memcpy(&f, p + 4 * ch, 4); return f; }
    case 2: return (p[ch] - 128) / 128.0f;
    case 3: { int32_t s = (int32_t)((uint32_t)p[3 * ch] << 8 | (uint32_t)p[3 * ch + 1] << 16 | (uint32_t)p[3 * ch + 2] << 24); return s / 2147483648.0f; }
    default: { int32_t s; memcpy(&s, p + 4 * ch, 4); return s / 2147483648.0f; }
    }
}

/* default source -> output channel mapping when no output matrix was set */
static float default_level(uint32_t sc, uint32_t s, uint32_t dc, uint32_t d)
{
    if (sc == dc) return s == d ? 1.0f : 0.0f;
    if (sc == 1) return d < 2 ? 0.7071f : 0.0f;          /* mono -> front pair */
    if (dc == 2) {                                         /* downmix (FL FR FC LFE BL BR SL SR) */
        static const float l[8] = {1, 0, 0.7071f, 0, 0.7071f, 0, 0.7071f, 0};
        static const float r[8] = {0, 1, 0.7071f, 0, 0, 0.7071f, 0, 0.7071f};
        return s < 8 ? (d == 0 ? l[s] : r[s]) : 0.0f;
    }
    return s == d ? 1.0f : 0.0f;
}

/* ---------------------------------------------------------------- callbacks */
typedef struct Pending { uint64_t cb; int slot; uint64_t arg; } Pending;
static void fire(Ctx *c, Pending *p, int n)
{
    for (int i = 0; i < n; i++)
        if (p[i].cb) {
            uint64_t fn = L64(L64(p[i].cb) + 8 * (uint64_t)p[i].slot);
            uint64_t a[2] = {p[i].cb, p[i].arg};
            xr_guest_call(c, fn, p[i].slot == 1 || p[i].slot == 2 ? 1 : 2, a);
        }
}

/* ---------------------------------------------------------------- mixing */
static float mixbuf[QUANTUM * MAXCH];

static void mix_voice(Voice *v, Pending *ev, int *nev, int maxev)
{
    if (!v->started || !v->qn) return;
    float gain = v->volume;
    for (Voice *d = v->dest; d && d->kind == V_SUBMIX; d = d->dest) gain *= d->volume;
    gain *= master ? master->volume : 1.0f;
    double step = (double)v->rate / out_rate * v->freq_ratio;
    float lv[MAXCH][MAXCH];
    for (uint32_t s = 0; s < v->channels; s++)
        for (uint32_t d = 0; d < out_ch; d++)
            lv[s][d] = (v->has_matrix ? v->matrix[d * v->channels + s] : default_level(v->channels, s, out_ch, d)) * v->chvol[s] * gain;
    for (uint32_t f = 0; f < QUANTUM && v->qn; f++) {
        XBuf *b = &v->q[v->qhead];
        if (!v->started_cur) {
            v->started_cur = 1;
            if (*nev < maxev) ev[(*nev)++] = (Pending){v->callback, 3, b->ctx};
        }
        uint32_t total = b->bytes / (v->block ? v->block : 1);
        uint32_t begin = b->play_begin, len = b->play_len ? b->play_len : total - begin;
        uint32_t i = (uint32_t)v->pos;
        if (i >= len) {   /* buffer end (or loop) */
            if (b->loop_count && b->loop_len) {
                if (b->loop_count != 255) b->loop_count--;
                v->pos = b->loop_begin - begin;
                if (*nev < maxev) ev[(*nev)++] = (Pending){v->callback, 5, b->ctx};
                f--;
                continue;
            }
            if (*nev < maxev) ev[(*nev)++] = (Pending){v->callback, 4, b->ctx};
            if ((b->flags & 0x40) && *nev < maxev) ev[(*nev)++] = (Pending){v->callback, 2, 0};
            v->qhead = (v->qhead + 1) % MAXBUF;
            v->qn--;
            v->pos -= len;
            if (v->pos < 0) v->pos = 0;
            v->started_cur = 0;
            f--;
            continue;
        }
        const uint8_t *p = (const uint8_t *)(uintptr_t)(b->data + (uint64_t)(begin + i) * v->block);
        float smp[MAXCH];
        for (uint32_t s = 0; s < v->channels; s++) smp[s] = sample_at(v, p, s);
        if (step != 1.0 && i + 1 < len) {   /* linear interpolation */
            const uint8_t *p2 = p + v->block;
            float t = (float)(v->pos - i);
            for (uint32_t s = 0; s < v->channels; s++) smp[s] += (sample_at(v, p2, s) - smp[s]) * t;
        }
        float *o = mixbuf + f * out_ch;
        for (uint32_t d = 0; d < out_ch; d++) {
            float acc = 0;
            for (uint32_t s = 0; s < v->channels; s++) acc += smp[s] * lv[s][d];
            o[d] += acc;
        }
        v->pos += step;
        v->samples_played++;
    }
}

/* diagnostics: periodic level/voice stats, optional WAV capture of the mix (XR_AUDIO_WAV) */
static void stats_and_capture(void)
{
    static uint64_t passes;
    static float peak;
    static FILE *wav;
    static uint32_t wav_frames;
    static int init;
    if (!init) {
        init = 1;
        const char *p = getenv("XR_AUDIO_WAV");
        if (p && (wav = fopen(p, "wb"))) { uint8_t h[44] = {0}; fwrite(h, 1, 44, wav); }
    }
    for (uint32_t i = 0; i < QUANTUM * out_ch; i++) { float a = fabsf(mixbuf[i]); if (a > peak) peak = a; }
    if (wav) {
        int16_t s[QUANTUM * MAXCH];
        for (uint32_t i = 0; i < QUANTUM * out_ch; i++) {
            float v = mixbuf[i] * 32767.0f;
            s[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        fwrite(s, 2 * out_ch, QUANTUM, wav);
        wav_frames += QUANTUM;
        if (!(passes % 100)) {   /* keep the header valid while running */
            long pos = ftell(wav);
            uint32_t data = wav_frames * 2 * out_ch;
            uint8_t h[44] = {'R', 'I', 'F', 'F'};
            uint32_t v32 = 36 + data; memcpy(h + 4, &v32, 4);
            memcpy(h + 8, "WAVEfmt ", 8);
            v32 = 16; memcpy(h + 16, &v32, 4);
            uint16_t v16 = 1; memcpy(h + 20, &v16, 2);
            v16 = (uint16_t)out_ch; memcpy(h + 22, &v16, 2);
            memcpy(h + 24, &out_rate, 4);
            v32 = out_rate * 2 * out_ch; memcpy(h + 28, &v32, 4);
            v16 = (uint16_t)(2 * out_ch); memcpy(h + 32, &v16, 2);
            v16 = 16; memcpy(h + 34, &v16, 2);
            memcpy(h + 36, "data", 4);
            memcpy(h + 40, &data, 4);
            fseek(wav, 0, SEEK_SET); fwrite(h, 1, 44, wav); fseek(wav, pos, SEEK_SET); fflush(wav);
        }
    }
    if (++passes % 500 == 0) {
        int nsrc = 0, nstarted = 0, queued = 0;
        os_mutex_lock(&lock);
        for (int i = 0; i < nvoices; i++)
            if (voices[i]->alive && voices[i]->kind == V_SOURCE) { nsrc++; nstarted += voices[i]->started; queued += voices[i]->qn; }
        os_mutex_unlock(&lock);
        xr_log("[xaudio] %llus: %d source voices (%d started), %d buffers queued, peak %.3f\n",
               (unsigned long long)(passes * QUANTUM / out_rate), nsrc, nstarted, queued, peak);
        peak = 0;
    }
}

static void engine_thread(void *arg)
{
    (void)arg;
    XrThread *t = xr_thread_create_ctx(1u << 20);
    Ctx *c = &t->ctx;
    extern void xr_run_thread_attach(Ctx *c);
    xr_run_thread_attach(c);
    static Pending ev[4096];
    for (;;) {
        int nev = 0;
        os_mutex_lock(&lock);
        int run = engine_running && master;
        for (int i = 0; i < nengine_cb && nev < 4096; i++) ev[nev++] = (Pending){engine_cb[i], 0, 0};
        if (run)
            for (int i = 0; i < nvoices && nev < 4096; i++) {
                Voice *v = voices[i];
                if (v->alive && v->kind == V_SOURCE && v->started && v->callback)
                    ev[nev++] = (Pending){v->callback, 0, (uint64_t)QUANTUM * v->block};
            }
        os_mutex_unlock(&lock);
        if (run) fire(c, ev, nev);   /* OnProcessingPassStart / OnVoiceProcessingPassStart (data is submitted here) */
        nev = 0;
        os_mutex_lock(&lock);
        memset(mixbuf, 0, sizeof mixbuf);
        if (run)
            for (int i = 0; i < nvoices; i++)
                if (voices[i]->alive && voices[i]->kind == V_SOURCE) {
                    mix_voice(voices[i], ev, &nev, 4000);
                    if (voices[i]->started && voices[i]->callback && nev < 4096) ev[nev++] = (Pending){voices[i]->callback, 1, 0};
                }
        for (int i = 0; i < nengine_cb && nev < 4096; i++) ev[nev++] = (Pending){engine_cb[i], 1, 0};
        os_mutex_unlock(&lock);
        if (run) fire(c, ev, nev);
        stats_and_capture();
        audio_out_write(mixbuf, QUANTUM);
    }
}

/* ---------------------------------------------------------------- voices */
static Voice *vthis(Ctx *c) { return (Voice *)(uintptr_t)A1; }
M(V_GetVoiceDetails)
{
    Voice *v = vthis(c);
    uint64_t p = A2;
    S32(p, 0); S32(p + 4, 0);
    S32(p + 8, v->kind == V_MASTER ? out_ch : v->channels);
    S32(p + 12, v->kind == V_MASTER ? out_rate : v->rate);
    RET(0);
}
M(V_SetOutputVoices)
{
    Voice *v = vthis(c);
    uint64_t sends = A2;
    os_mutex_lock(&lock);
    v->dest = 0;
    if (sends && L32(sends)) {
        uint64_t d0 = L64(L64(sends + 8) + 8);   /* XAUDIO2_SEND_DESCRIPTOR { Flags; pOutputVoice } */
        Voice *d = (Voice *)(uintptr_t)d0;
        if (d && d->kind != V_MASTER) v->dest = d;
    }
    os_mutex_unlock(&lock);
    RET(0);
}
M(V_ok) { RET(0); }
M(V_GetEffectState) { if (A3) S32(A3, 1); RET(0); }
M(V_SetVolume) { vthis(c)->volume = c->x[1].f[0]; RET(0); }
M(V_GetVolume) { float f = vthis(c)->volume; memcpy(PTR(A2), &f, 4); RET(0); }
M(V_SetChannelVolumes)
{
    Voice *v = vthis(c);
    uint32_t n = (uint32_t)A2;
    for (uint32_t i = 0; i < n && i < MAXCH; i++) memcpy(&v->chvol[i], PTR(A3 + 4 * i), 4);
    RET(0);
}
M(V_GetChannelVolumes)
{
    Voice *v = vthis(c);
    uint32_t n = (uint32_t)A2;
    for (uint32_t i = 0; i < n && i < MAXCH; i++) memcpy(PTR(A3 + 4 * i), &v->chvol[i], 4);
    RET(0);
}
M(V_SetOutputMatrix)
{
    Voice *v = vthis(c);
    uint32_t sc = (uint32_t)A3, dc = (uint32_t)A4;
    uint64_t m = ARG(5);
    if (sc <= MAXCH && dc <= MAXCH && m) {
        os_mutex_lock(&lock);
        /* matrices toward a submix use its channel layout; we mix straight to the master layout */
        if (dc == out_ch) {
            memcpy(v->matrix, PTR(m), 4 * sc * dc);
            v->has_matrix = 1;
        }
        os_mutex_unlock(&lock);
    }
    RET(0);
}
M(V_GetOutputMatrix)
{
    Voice *v = vthis(c);
    uint32_t sc = (uint32_t)A3, dc = (uint32_t)A4;
    uint64_t m = ARG(5);
    for (uint32_t d = 0; d < dc && d < MAXCH; d++)
        for (uint32_t s = 0; s < sc && s < MAXCH; s++) {
            float l = v->has_matrix ? v->matrix[d * sc + s] : default_level(sc, s, dc, d);
            memcpy(PTR(m + 4 * (d * sc + s)), &l, 4);
        }
    RET(0);
}
M(V_DestroyVoice)
{
    Voice *v = vthis(c);
    os_mutex_lock(&lock);
    v->alive = 0;
    v->started = 0;
    v->qn = 0;
    if (v == master) master = 0;
    os_mutex_unlock(&lock);
    RET(0);   /* the struct stays allocated: the engine may still be looking at it */
}
M(S_Start) { vthis(c)->started = 1; RET(0); }
M(S_Stop) { vthis(c)->started = 0; RET(0); }
M(S_SubmitSourceBuffer)
{
    Voice *v = vthis(c);
    uint64_t b = A2;
    os_mutex_lock(&lock);
    if (v->qn >= MAXBUF) { os_mutex_unlock(&lock); RET(0x88960001u); }   /* XAUDIO2_E_INVALID_CALL */
    XBuf *x = &v->q[(v->qhead + v->qn) % MAXBUF];
    x->flags = L32(b); x->bytes = L32(b + 4); x->data = L64(b + 8);
    x->play_begin = L32(b + 16); x->play_len = L32(b + 20);
    x->loop_begin = L32(b + 24); x->loop_len = L32(b + 28); x->loop_count = L32(b + 32);
    x->ctx = L64(b + 40);
    v->qn++;
    os_mutex_unlock(&lock);
    RET(0);
}
M(S_FlushSourceBuffers)
{
    Voice *v = vthis(c);
    os_mutex_lock(&lock);
    /* keep the buffer being played; drop the rest (their OnBufferEnd is not sent here) */
    if (v->qn > 1) v->qn = 1;
    os_mutex_unlock(&lock);
    RET(0);
}
M(S_ExitLoop) { Voice *v = vthis(c); if (v->qn) v->q[v->qhead].loop_count = 0; RET(0); }
M(S_GetState)
{
    Voice *v = vthis(c);
    uint64_t p = A2;
    os_mutex_lock(&lock);
    S64(p, v->qn ? v->q[v->qhead].ctx : 0);
    S32(p + 8, (uint32_t)v->qn);
    S64(p + 16, v->samples_played);
    os_mutex_unlock(&lock);
    RET(0);
}
M(S_SetFrequencyRatio) { float r = c->x[1].f[0]; vthis(c)->freq_ratio = r > 0 ? r : 1.0f; RET(0); }
M(S_GetFrequencyRatio) { float f = vthis(c)->freq_ratio; memcpy(PTR(A2), &f, 4); RET(0); }
M(S_SetSourceSampleRate) { vthis(c)->rate = (uint32_t)A2; RET(0); }
M(MV_GetChannelMask) { S32(A2, out_ch == 2 ? 3 : out_ch == 6 ? 0x3f : out_ch == 8 ? 0x63f : 4); RET(0); }

#define VOICE_COMMON V_GetVoiceDetails, V_SetOutputVoices, V_ok, V_ok, V_ok, V_GetEffectState, V_ok, V_ok, V_ok, V_ok, V_ok, \
                     V_ok, V_SetVolume, V_GetVolume, V_SetChannelVolumes, V_GetChannelVolumes, V_SetOutputMatrix, \
                     V_GetOutputMatrix, V_DestroyVoice
static const xr_fn source_vtbl[] = {VOICE_COMMON, S_Start, S_Stop, S_SubmitSourceBuffer, S_FlushSourceBuffers, V_ok,
                                    S_ExitLoop, S_GetState, S_SetFrequencyRatio, S_GetFrequencyRatio, S_SetSourceSampleRate};
static const xr_fn submix_vtbl[] = {VOICE_COMMON};
static const xr_fn master_vtbl[] = {VOICE_COMMON, MV_GetChannelMask};

static Voice *voice_new(int kind, const xr_fn *vt)
{
    Voice *v = calloc(1, sizeof *v);
    v->vtbl = vt;
    v->kind = kind;
    v->alive = 1;
    v->volume = 1.0f;
    v->freq_ratio = 1.0f;
    for (int i = 0; i < MAXCH; i++) v->chvol[i] = 1.0f;
    os_mutex_lock(&lock);
    if (nvoices < MAXVOICES) voices[nvoices++] = v;
    else {   /* reuse a destroyed voice slot */
        for (int i = 0; i < nvoices; i++) if (!voices[i]->alive) { voices[i] = v; break; }
    }
    os_mutex_unlock(&lock);
    return v;
}

/* ---------------------------------------------------------------- engine object */
typedef struct Engine { const xr_fn *vtbl; int32_t refs; } Engine;
M(E_QueryInterface) { S64(A3, A1); ((Engine *)(uintptr_t)A1)->refs++; RET(0); }
M(E_AddRef) { RET(++((Engine *)(uintptr_t)A1)->refs); }
M(E_Release) { RET(--((Engine *)(uintptr_t)A1)->refs); }
M(E_RegisterForCallbacks)
{
    os_mutex_lock(&lock);
    if (nengine_cb < 8) engine_cb[nengine_cb++] = A2;
    os_mutex_unlock(&lock);
    RET(0);
}
M(E_UnregisterForCallbacks)
{
    os_mutex_lock(&lock);
    for (int i = 0; i < nengine_cb; i++) if (engine_cb[i] == A2) engine_cb[i--] = engine_cb[--nengine_cb];
    os_mutex_unlock(&lock);
    RET(0);
}
M(E_CreateSourceVoice)
{
    uint64_t pp = A2, wf = A3;
    Voice *v = voice_new(V_SOURCE, source_vtbl);
    if (!parse_format(wf, v)) { v->alive = 0; S64(pp, 0); RET(0x80070057u); }
    v->callback = ARG(6);
    static int nlog; if (nlog++ < 8 || xr_trace) xr_log("[xaudio] source voice %u ch %u Hz fmt %d callback %llx\n", v->channels, v->rate, v->fmt, (unsigned long long)v->callback);
    S64(pp, (uint64_t)v);
    RET(0);
}
M(E_CreateSubmixVoice)
{
    uint64_t pp = A2;
    Voice *v = voice_new(V_SUBMIX, submix_vtbl);
    v->channels = (uint32_t)A3;
    v->rate = (uint32_t)A4;
    S64(pp, (uint64_t)v);
    RET(0);
}
static void start_thread(void)
{
    if (thread_started) return;
    thread_started = 1;
    int ok = audio_out_open(out_rate, out_ch);
    xr_log("[xaudio] engine %u Hz %u ch, host output %s\n", out_rate, out_ch, ok ? "open" : "unavailable (silent)");
    os_thread_start(engine_thread, 0, 1u << 20);
}
M(E_CreateMasteringVoice)
{
    uint64_t pp = A2;
    uint32_t ch = (uint32_t)A3, rate = (uint32_t)A4;
    /* the host device is stereo; the title adapts to what GetVoiceDetails / GetChannelMask report */
    (void)ch;
    out_ch = 2;
    out_rate = rate ? rate : 48000;
    Voice *v = voice_new(V_MASTER, master_vtbl);
    v->channels = out_ch;
    v->rate = out_rate;
    master = v;
    xr_log("[xaudio] mastering voice requested %u ch %u Hz -> %u ch %u Hz\n", ch, rate, out_ch, out_rate);
    start_thread();
    S64(pp, (uint64_t)v);
    RET(0);
}
M(E_StartEngine) { engine_running = 1; RET(0); }
M(E_StopEngine) { engine_running = 0; RET(0); }
M(E_CommitChanges) { RET(0); }
M(E_GetPerformanceData) { memset(PTR(A2), 0, 64); RET(0); }
M(E_SetDebugConfiguration) { RET(0); }
static const xr_fn engine_vtbl[] = {E_QueryInterface, E_AddRef, E_Release, E_RegisterForCallbacks, E_UnregisterForCallbacks,
                                    E_CreateSourceVoice, E_CreateSubmixVoice, E_CreateMasteringVoice, E_StartEngine,
                                    E_StopEngine, E_CommitChanges, E_GetPerformanceData, E_SetDebugConfiguration};

HLE(CreateXAudio2Object)
{
    uint64_t pp = A1;
    Engine *e = calloc(1, sizeof *e);
    e->vtbl = engine_vtbl;
    e->refs = 1;
    engine_running = 1;   /* XAudio2Create starts the engine */
    xr_log("[xaudio] XAudio2 engine created (flags %x)\n", (uint32_t)A2);
    S64(pp, (uint64_t)e);
    RET(0);
}

/* ---------------------------------------------------------------- effects (bypassed) */
typedef struct Fx { const xr_fn *vtbl; int32_t refs; } Fx;
M(F_QueryInterface) { S64(A3, A1); RET(0); }
M(F_AddRef) { RET(++((Fx *)(uintptr_t)A1)->refs); }
M(F_Release) { RET(--((Fx *)(uintptr_t)A1)->refs); }
M(F_ok) { RET(0); }
static const xr_fn fx_vtbl[] = {F_QueryInterface, F_AddRef, F_Release, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok,
                                F_ok, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok, F_ok};
static uint64_t fx_new(void) { Fx *f = calloc(1, sizeof *f); f->vtbl = fx_vtbl; f->refs = 1; return (uint64_t)f; }
HLE(CreateFX) { S64(A2, fx_new()); RET(0); }
HLE(CreateAudioReverb) { S64(A1, fx_new()); RET(0); }
HLE(CreateAudioVolumeMeter) { S64(A1, fx_new()); RET(0); }

/* ---------------------------------------------------------------- X3DAudio */
HLE(X3DAudioInitialize) { memset(PTR(A3), 0, 20); S32(A3, (uint32_t)A1); RET(0); }
/* X3DAudioCalculate(instance, listener, emitter, flags, dsp): equal-power pan by
 * azimuth in the listener frame and inverse-distance attenuation */
HLE(X3DAudioCalculate)
{
    uint64_t lis = A2, emi = A3, dsp = ARG(5);
    float lf[3], lt[3], lp[3], ep[3];
    for (int i = 0; i < 3; i++) {
        memcpy(&lf[i], PTR(lis + 4 * i), 4);       /* OrientFront */
        memcpy(&lt[i], PTR(lis + 12 + 4 * i), 4);  /* OrientTop */
        memcpy(&lp[i], PTR(lis + 24 + 4 * i), 4);  /* Position */
        memcpy(&ep[i], PTR(emi + 32 + 4 * i), 4);  /* emitter Position (after pCone, OrientFront, OrientTop) */
    }
    float d[3] = {ep[0] - lp[0], ep[1] - lp[1], ep[2] - lp[2]};
    float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    /* right = top x front (left-handed) */
    float rt[3] = {lt[1] * lf[2] - lt[2] * lf[1], lt[2] * lf[0] - lt[0] * lf[2], lt[0] * lf[1] - lt[1] * lf[0]};
    float x = dist > 1e-4f ? (d[0] * rt[0] + d[1] * rt[1] + d[2] * rt[2]) / dist : 0;
    float pan = (x + 1) * 0.5f;
    float att = dist > 1.0f ? 1.0f / dist : 1.0f;
    uint32_t sc = L32(dsp + 16), dc = L32(dsp + 20);
    uint64_t mat = L64(dsp);
    for (uint32_t s = 0; s < sc; s++)
        for (uint32_t k = 0; k < dc; k++) {
            float l = dc >= 2 ? (k == 0 ? cosf(pan * 1.5707963f) : k == 1 ? sinf(pan * 1.5707963f) : 0) * att : att;
            if (mat) memcpy(PTR(mat + 4 * (k * sc + s)), &l, 4);   /* same layout as SetOutputMatrix */
        }
    float one = 1.0f, zero = 0.0f;
    memcpy(PTR(dsp + 24), &one, 4);   /* LPFDirectCoefficient */
    memcpy(PTR(dsp + 28), &one, 4);   /* LPFReverbCoefficient */
    memcpy(PTR(dsp + 32), &zero, 4);  /* ReverbLevel */
    memcpy(PTR(dsp + 36), &one, 4);   /* DopplerFactor */
    memcpy(PTR(dsp + 44), &dist, 4);  /* EmitterToListenerDistance */
    RET(0);
}

void hle_xaudio_init(void) { os_mutex_init(&lock); }

const HleEntry hle_xaudio_table[] = {
    {"xaudio2_9.dll!CreateXAudio2Object", hle_CreateXAudio2Object}, {"xaudio2_9.dll!CreateFX", hle_CreateFX},
    {"xaudio2_9.dll!CreateAudioReverb", hle_CreateAudioReverb}, {"xaudio2_9.dll!CreateAudioVolumeMeter", hle_CreateAudioVolumeMeter},
    {"xaudio2_9.dll!X3DAudioInitialize", hle_X3DAudioInitialize}, {"xaudio2_9.dll!X3DAudioCalculate", hle_X3DAudioCalculate},
    {0, 0}};
