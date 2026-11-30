/* Miles Sound System (mssdurango.dll) - silent implementation for now.
 * Handles are real heap objects so the title can store and compare them;
 * events are accepted and finish immediately.  Audio output (Bink Audio
 * decoding of Minecraft.msscmp / *.binka and mixing) is a later stage. */
#include "hle.h"

static char last_error[] = "";
static uint64_t new_handle(const char *kind)
{
    char *h = calloc(1, 64);
    snprintf(h, 64, "miles:%s", kind);
    return (uint64_t)h;
}

HLE(AIL_startup) { RET(1); }
HLE(AIL_shutdown) { RET(0); }
HLE(AIL_set_redist_directory) { RET(A1); }
HLE(AIL_last_error) { RET(last_error); }
HLE(AIL_open_generic_digital_driver) { xr_log("[miles] digital driver %u Hz, %u channels (silent)\n", (uint32_t)A1, (uint32_t)A3); RET(new_handle("driver")); }
HLE(AIL_close_digital_driver) { RET(0); }
HLE(MilesSetEventErrorCallback) { RET(0); }
HLE(AIL_register_falloff_function_callback) { RET(0); }
HLE(MilesStartupEventSystem) { RET(1); }
HLE(MilesAddSoundBank)
{
    char *f = A1 ? strdup(PTR(A1)) : strdup("?");
    xr_log("[miles] sound bank %s\n", f);
    free(f);
    RET(new_handle("bank"));
}
HLE(MilesEnqueueEventByName) { RET(1); }
HLE(AIL_enqueue_event_start) { RET(new_handle("evbuf")); }
HLE(AIL_enqueue_event_buffer) { RET(1); }
HLE(AIL_enqueue_event_end_named) { RET(1); }
HLE(MilesBeginEventQueueProcessing) { RET(1); }
HLE(MilesCompleteEventQueueProcessing) { RET(1); }
HLE(MilesEnumerateSoundInstances) { RET(0); }
HLE(AIL_enumerate_events) { RET(0); }
HLE(AIL_open_stream)
{
    if (xr_trace && A2) xr_log("[miles] open stream %s\n", (char *)PTR(A2));
    RET(new_handle("stream"));
}
HLE(AIL_close_stream) { RET(0); }
HLE(AIL_start_stream) { RET(0); }
HLE(AIL_pause_stream) { RET(0); }
HLE(AIL_stream_status) { RET(2); } /* SMP_DONE */
HLE(AIL_stream_sample_handle) { RET(new_handle("sample")); }
HLE(AIL_set_sample_is_3D) { RET(0); }
HLE(AIL_set_sample_playback_rate_factor) { RET(0); }
HLE(AIL_set_sample_volume_levels) { RET(0); }
HLE(AIL_set_3D_rolloff_factor) { RET(0); }
HLE(AIL_set_sample_3D_distances) { RET(0); }
HLE(AIL_set_sample_3D_position) { RET(0); }
HLE(AIL_set_listener_3D_position) { RET(0); }
HLE(AIL_set_listener_3D_orientation) { RET(0); }

const HleEntry hle_miles_table[] = {
    REG(AIL_startup), REG(AIL_shutdown), REG(AIL_set_redist_directory), REG(AIL_last_error), REG(AIL_open_generic_digital_driver),
    REG(AIL_close_digital_driver), REG(MilesSetEventErrorCallback), REG(AIL_register_falloff_function_callback),
    REG(MilesStartupEventSystem), REG(MilesAddSoundBank), REG(MilesEnqueueEventByName), REG(AIL_enqueue_event_start),
    REG(AIL_enqueue_event_buffer), REG(AIL_enqueue_event_end_named), REG(MilesBeginEventQueueProcessing),
    REG(MilesCompleteEventQueueProcessing), REG(MilesEnumerateSoundInstances), REG(AIL_enumerate_events),
    REG(AIL_open_stream), REG(AIL_close_stream), REG(AIL_start_stream), REG(AIL_pause_stream), REG(AIL_stream_status),
    REG(AIL_stream_sample_handle), REG(AIL_set_sample_is_3D), REG(AIL_set_sample_playback_rate_factor),
    REG(AIL_set_sample_volume_levels), REG(AIL_set_3D_rolloff_factor), REG(AIL_set_sample_3D_distances),
    REG(AIL_set_sample_3D_position), REG(AIL_set_listener_3D_position), REG(AIL_set_listener_3D_orientation),
    {0, 0}};
