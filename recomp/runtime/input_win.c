/* Windows host input: XInput controllers, with a keyboard fallback. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include "input.h"
#include "os.h"

typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XIGamepad;
typedef struct { DWORD dwPacketNumber; XIGamepad Gamepad; } XIState;
static DWORD (WINAPI *xinput_get)(DWORD, XIState *);
static volatile uint8_t keys[256];

void xr_input_init(void)
{
    HMODULE h = LoadLibraryA("xinput1_4.dll");
    if (!h) h = LoadLibraryA("xinput9_1_0.dll");
    if (h) xinput_get = (DWORD (WINAPI *)(DWORD, XIState *))GetProcAddress(h, "XInputGetState");
}
void xr_input_key(int vk, int down) { if (vk >= 0 && vk < 256) keys[vk] = (uint8_t)down; }

/* XR_INPUT_SCRIPT="40:A,46.5:down,50:B": press a button for 200 ms at the given second after start */
static float scripted_ly;
static uint32_t scripted_buttons(void)
{
    static uint64_t t0;
    static const char *script;
    static int init;
    if (!init) { init = 1; script = getenv("XR_INPUT_SCRIPT"); t0 = os_ticks_ns(); }
    if (!script) return 0;
    double now = (os_ticks_ns() - t0) / 1e9;
    static const struct { const char *n; int bit; } names[] = {{"menu", 2}, {"view", 3}, {"A", 4}, {"B", 5}, {"X", 6}, {"Y", 7},
        {"up", 8}, {"down", 9}, {"left", 10}, {"right", 11}, {"LB", 12}, {"RB", 13}};
    uint32_t b = 0;
    scripted_ly = 0;
    for (const char *q = script; *q;) {
        char *end;
        double t = strtod(q, &end);
        if (end == q || *end != ':') break;
        const char *nm = end + 1;
        size_t len = strcspn(nm, ",");
        if (now >= t && now < t + 0.2)
            for (size_t i = 0; i < sizeof names / sizeof *names; i++)
                if (strlen(names[i].n) == len && !_strnicmp(names[i].n, nm, len)) b |= 1u << names[i].bit;
        if (now >= t && now < t + 0.2 && len == 6 && !_strnicmp(nm, "lsdown", 6)) scripted_ly = -1;
        if (now >= t && now < t + 0.2 && len == 4 && !_strnicmp(nm, "lsup", 4)) scripted_ly = 1;
        q = nm + len;
        if (*q == ',') q++;
    }
    return b;
}

static float axis(SHORT v) { float f = v / 32767.0f; if (f < -1) f = -1; return (f > -0.24f && f < 0.24f) ? 0 : f; }
void xr_input_poll(int index, XrPad *p)
{
    memset(p, 0, sizeof *p);
    p->timestamp = os_ticks_ns() / 100;
    XIState s;
    if (xinput_get && xinput_get((DWORD)index, &s) == 0) {
        WORD b = s.Gamepad.wButtons;
        /* XInput: 1 up 2 down 4 left 8 right 0x10 start 0x20 back 0x40 LS 0x80 RS 0x100 LB 0x200 RB 0x1000 A 0x2000 B 0x4000 X 0x8000 Y */
        static const struct { WORD xi; int bit; } map[] = {{0x10, 2}, {0x20, 3}, {0x1000, 4}, {0x2000, 5}, {0x4000, 6}, {0x8000, 7},
            {1, 8}, {2, 9}, {4, 10}, {8, 11}, {0x100, 12}, {0x200, 13}, {0x40, 14}, {0x80, 15}};
        for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (b & map[i].xi) p->buttons |= 1u << map[i].bit;
        p->lt = s.Gamepad.bLeftTrigger / 255.0f;
        p->rt = s.Gamepad.bRightTrigger / 255.0f;
        p->lx = axis(s.Gamepad.sThumbLX); p->ly = axis(s.Gamepad.sThumbLY);
        p->rx = axis(s.Gamepad.sThumbRX); p->ry = axis(s.Gamepad.sThumbRY);
        p->connected = 1;
    }
    if (index != 0) return;
    p->buttons |= scripted_buttons();
    if (scripted_ly) p->ly = scripted_ly;
    /* keyboard: WASD move, arrows look, Enter=A Esc=B Space=A Q=X E=Y Tab=View F1=Menu, LShift/RShift shoulders, mouse buttons -> triggers */
    if (keys[VK_RETURN] || keys[VK_SPACE]) p->buttons |= 1u << 4;
    if (keys[VK_ESCAPE] || keys[VK_BACK]) p->buttons |= 1u << 5;
    if (keys['Q']) p->buttons |= 1u << 6;
    if (keys['E']) p->buttons |= 1u << 7;
    if (keys[VK_TAB]) p->buttons |= 1u << 3;
    if (keys[VK_F1]) p->buttons |= 1u << 2;
    if (keys['Z']) p->buttons |= 1u << 12;
    if (keys['C']) p->buttons |= 1u << 13;
    if (keys[VK_LSHIFT] || keys[VK_SHIFT]) p->buttons |= 1u << 14;
    if (keys[VK_UP]) p->buttons |= 1u << 8;
    if (keys[VK_DOWN]) p->buttons |= 1u << 9;
    if (keys[VK_LEFT]) p->buttons |= 1u << 10;
    if (keys[VK_RIGHT]) p->buttons |= 1u << 11;
    if (keys['W']) p->ly = 1; if (keys['S']) p->ly = -1;
    if (keys['A']) p->lx = -1; if (keys['D']) p->lx = 1;
    if (keys['I']) p->ry = 1; if (keys['K']) p->ry = -1;
    if (keys['J']) p->rx = -1; if (keys['L']) p->rx = 1;
    if (keys[VK_LBUTTON] || keys['R']) p->rt = 1;
    if (keys[VK_RBUTTON] || keys['F']) p->lt = 1;
    p->connected = 1;
}
#endif
