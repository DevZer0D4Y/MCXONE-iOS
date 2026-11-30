/* Host controller input, in Xbox Windows.Xbox.Input terms. */
#pragma once
#include <stdint.h>
/* buttons: bit2 Menu, 3 View, 4 A, 5 B, 6 X, 7 Y, 8-11 DPad Up/Down/Left/Right,
 * 12/13 Left/Right shoulder, 14/15 Left/Right thumbstick */
typedef struct XrPad {
    uint64_t timestamp;
    uint32_t buttons;
    float lt, rt, lx, ly, rx, ry;
    int connected;
} XrPad;
void xr_input_init(void);
void xr_input_poll(int index, XrPad *out);
/* keyboard state fed by the host window (virtual-key indexed) */
void xr_input_key(int vk, int down);
