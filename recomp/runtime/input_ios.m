/* iOS input: game controllers (Xbox / PlayStation / MFi) through the
 * GameController framework, in Windows.Xbox.Input GamepadButtons terms:
 * bit2 Menu, 3 View, 4 A, 5 B, 6 X, 7 Y, 8-11 DPad Up/Down/Left/Right,
 * 12/13 shoulders, 14/15 thumbstick clicks. */
#import <GameController/GameController.h>
#include "input.h"
#include "os.h"
#include <string.h>
#include "rt.h"
#include <pthread.h>

void xr_input_init(void)
{
    [GCController startWirelessControllerDiscoveryWithCompletionHandler:nil];
}
void xr_input_key(int vk, int down) { (void)vk; (void)down; }

static float dz(float v) { return (v > -0.2f && v < 0.2f) ? 0 : v; }

/* on-screen touch controls (ios/main.m) feed player 1 */
static pthread_mutex_t touch_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t touch_buttons;
static float touch_axes[6];   /* lx ly rx ry lt rt */
void xr_touch_set(uint32_t buttons, const float axes[6])
{
    pthread_mutex_lock(&touch_lock);
    memcpy(touch_axes, axes, sizeof touch_axes);
    touch_buttons = buttons;
    pthread_mutex_unlock(&touch_lock);
}
int xr_controller_connected(void)
{
    for (GCController *c in [GCController controllers]) if (c.extendedGamepad) return 1;
    return 0;
}
static void merge_touch(XrPad *p)
{
    float a[6];
    pthread_mutex_lock(&touch_lock);
    p->buttons |= touch_buttons;
    memcpy(a, touch_axes, sizeof a);
    pthread_mutex_unlock(&touch_lock);
    if (a[0] || a[1]) { p->lx = a[0]; p->ly = a[1]; }
    if (a[2] || a[3]) { p->rx = a[2]; p->ry = a[3]; }
    if (a[4] > p->lt) p->lt = a[4];
    if (a[5] > p->rt) p->rt = a[5];
    p->connected = 1;
}

static void poll_pad(int index, XrPad *p)
{
    memset(p, 0, sizeof *p);
    p->timestamp = os_ticks_ns() / 100;
    if (index == 0) merge_touch(p);
    NSArray<GCController *> *cs = [GCController controllers];
    /* index 0 also takes the first controller with an extended profile */
    GCExtendedGamepad *g = nil;
    int n = 0;
    for (GCController *c in cs) {
        if (!c.extendedGamepad) continue;
        if (n++ == index) { g = c.extendedGamepad; break; }
    }
    if (!g) return;
    uint32_t b = p->buttons;
    if (g.buttonMenu.pressed) b |= 1u << 2;
    if (g.buttonOptions.pressed) b |= 1u << 3;
    if (g.buttonA.pressed) b |= 1u << 4;
    if (g.buttonB.pressed) b |= 1u << 5;
    if (g.buttonX.pressed) b |= 1u << 6;
    if (g.buttonY.pressed) b |= 1u << 7;
    if (g.dpad.up.pressed) b |= 1u << 8;
    if (g.dpad.down.pressed) b |= 1u << 9;
    if (g.dpad.left.pressed) b |= 1u << 10;
    if (g.dpad.right.pressed) b |= 1u << 11;
    if (g.leftShoulder.pressed) b |= 1u << 12;
    if (g.rightShoulder.pressed) b |= 1u << 13;
    if (g.leftThumbstickButton.pressed) b |= 1u << 14;
    if (g.rightThumbstickButton.pressed) b |= 1u << 15;
    p->buttons = b;
    p->lt = g.leftTrigger.value;
    p->rt = g.rightTrigger.value;
    p->lx = dz(g.leftThumbstick.xAxis.value);
    p->ly = dz(g.leftThumbstick.yAxis.value);
    p->rx = dz(g.rightThumbstick.xAxis.value);
    p->ry = dz(g.rightThumbstick.yAxis.value);
    p->connected = 1;
}

void xr_input_poll(int index, XrPad *p)
{
    /* The title polls on a pthread, outside UIKit's event-loop pools. Keep
     * temporary GameController objects bounded to one input sample. */
    @autoreleasepool {
        poll_pad(index, p);
    }
    /* Device-only breadcrumb: distinguish an input failure from the game's
     * Host Options UI/rendering path without suppressing or remapping View. */
    static uint32_t previous[8];
    if (index >= 0 && index < 8) {
        if ((p->buttons ^ previous[index]) & (1u << 3))
            xr_log("[input] player %d View %s\n", index + 1,
                   (p->buttons & (1u << 3)) ? "pressed" : "released");
        previous[index] = p->buttons;
    }
}
