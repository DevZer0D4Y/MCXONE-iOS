#pragma once
#define XR_NO_BUILTIN_REMAP
#include <string.h>
#include <math.h>
#include "xr.h"

typedef struct Test {
    const char *shape, *text;
    void (*xlat)(Ctx *);
    void (*native)(void);
    int base, index;   /* GPR index used as memory base / index, -1 if none */
    int disp;          /* memory displacement */
    int vec;           /* uses vector registers: align the effective address */
} Test;
extern const Test tests[];
extern const int ntests;

/* state block shared with the assembly trampoline (layout fixed) */
typedef struct NState {
    uint64_t r[16];        /* 0   */
    uint64_t fl;           /* 128 */
    uint64_t pad;          /* 136 */
    uint8_t x[16][32];     /* 144 */
} NState;
