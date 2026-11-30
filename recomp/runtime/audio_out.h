/* Host audio output: interleaved float frames, blocking write (paces the mixer). */
#pragma once
#include <stdint.h>

/* opens the default device; returns 0 when no device is available (writes then
 * just take real time, so the engine keeps its pace) */
int audio_out_open(uint32_t rate, uint32_t channels);
/* blocks until the device has room for `frames` more frames */
void audio_out_write(const float *frames, uint32_t nframes);
