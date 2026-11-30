/* Host audio output.
 * Windows: waveOut, 16-bit PCM, a small ring of queued buffers.
 * Others (until the iOS AudioUnit backend exists): a timed null sink. */
#include "audio_out.h"
#include "os.h"
#include <stdlib.h>
#include <string.h>

static uint32_t out_rate = 48000, out_ch = 2;

static int16_t to_s16(float v)
{
    v *= 32767.0f;
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32768.0f) v = -32768.0f;
    return (int16_t)v;
}

/* null sink: consume frames at real-time speed */
static void null_write(uint32_t nframes)
{
    static uint64_t next;
    uint64_t now = os_ticks_ns();
    if (!next || now > next + 200000000ull) next = now;
    next += (uint64_t)nframes * 1000000000ull / out_rate;
    while ((now = os_ticks_ns()) + 1000000 < next) os_sleep_ms((uint32_t)((next - now) / 1000000));
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#define NBUF 6
#define BUF_FRAMES 480     /* 10 ms at 48 kHz */
static HWAVEOUT wo;
static HANDLE wo_event;
static WAVEHDR hdr[NBUF];
static int16_t *pcm[NBUF];
static int cur;
static uint32_t fill;      /* frames already in hdr[cur] */

int audio_out_open(uint32_t rate, uint32_t channels)
{
    out_rate = rate;
    out_ch = channels;
    WAVEFORMATEX f = {0};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = (WORD)channels;
    f.nSamplesPerSec = rate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = (WORD)(2 * channels);
    f.nAvgBytesPerSec = rate * f.nBlockAlign;
    wo_event = CreateEventW(0, FALSE, FALSE, 0);
    if (waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)wo_event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) { wo = 0; return 0; }
    for (int i = 0; i < NBUF; i++) {
        pcm[i] = calloc(BUF_FRAMES * channels, 2);
        hdr[i].lpData = (LPSTR)pcm[i];
        hdr[i].dwBufferLength = BUF_FRAMES * channels * 2;
        hdr[i].dwFlags = WHDR_DONE;
    }
    return 1;
}

void audio_out_write(const float *frames, uint32_t nframes)
{
    if (!wo) { null_write(nframes); return; }
    while (nframes) {
        WAVEHDR *h = &hdr[cur];
        if (!fill) {
            while (!(h->dwFlags & WHDR_DONE)) WaitForSingleObject(wo_event, 20);
            if (h->dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, h, sizeof *h);
        }
        uint32_t n = BUF_FRAMES - fill < nframes ? BUF_FRAMES - fill : nframes;
        for (uint32_t i = 0; i < n * out_ch; i++) pcm[cur][fill * out_ch + i] = to_s16(frames[i]);
        frames += n * out_ch;
        nframes -= n;
        fill += n;
        if (fill == BUF_FRAMES) {
            h->dwFlags = 0;
            waveOutPrepareHeader(wo, h, sizeof *h);
            waveOutWrite(wo, h, sizeof *h);
            cur = (cur + 1) % NBUF;
            fill = 0;
        }
    }
}
#elif defined(__APPLE__)
/* iOS: RemoteIO audio unit pulling interleaved float frames from a ring buffer.
 * (The app shell activates the AVAudioSession.) */
#include <AudioToolbox/AudioToolbox.h>

#define RING_FRAMES 8192u   /* ~185 ms at 44.1 kHz */
static float *ring;
static volatile uint32_t rd, wr;   /* frame counters (wrap freely) */
static AudioComponentInstance unit;

static OSStatus render_cb(void *ud, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io)
{
    (void)ud; (void)fl; (void)ts; (void)bus;
    float *dst = io->mBuffers[0].mData;
    uint32_t avail = wr - rd;
    for (uint32_t i = 0; i < n; i++) {
        if (i < avail) {
            uint32_t at = (rd + i) % RING_FRAMES;
            for (uint32_t c = 0; c < out_ch; c++) dst[i * out_ch + c] = ring[at * out_ch + c];
        } else {
            for (uint32_t c = 0; c < out_ch; c++) dst[i * out_ch + c] = 0;
        }
    }
    __atomic_store_n(&rd, rd + (n < avail ? n : avail), __ATOMIC_RELEASE);
    return noErr;
}

int audio_out_open(uint32_t rate, uint32_t channels)
{
    out_rate = rate;
    out_ch = channels;
    ring = calloc((size_t)RING_FRAMES * channels, sizeof(float));
    AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_RemoteIO, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent comp = AudioComponentFindNext(0, &d);
    if (!comp || AudioComponentInstanceNew(comp, &unit)) return 0;
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    f.mChannelsPerFrame = channels;
    f.mBitsPerChannel = 32;
    f.mBytesPerFrame = f.mBytesPerPacket = 4 * channels;
    f.mFramesPerPacket = 1;
    AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
    AURenderCallbackStruct cb = {render_cb, 0};
    AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
    if (AudioUnitInitialize(unit) || AudioOutputUnitStart(unit)) return 0;
    return 1;
}

void audio_out_write(const float *frames, uint32_t nframes)
{
    if (!unit) { null_write(nframes); return; }
    while (nframes) {
        uint32_t space = RING_FRAMES - (wr - __atomic_load_n(&rd, __ATOMIC_ACQUIRE));
        if (!space) { os_sleep_ms(2); continue; }
        uint32_t n = nframes < space ? nframes : space;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t at = (wr + i) % RING_FRAMES;
            for (uint32_t c = 0; c < out_ch; c++) ring[at * out_ch + c] = frames[i * out_ch + c];
        }
        __atomic_store_n(&wr, wr + n, __ATOMIC_RELEASE);
        frames += n * out_ch;
        nframes -= n;
    }
}
#else
int audio_out_open(uint32_t rate, uint32_t channels) { out_rate = rate; out_ch = channels; return 0; }
void audio_out_write(const float *frames, uint32_t nframes) { (void)frames; null_write(nframes); }
#endif
