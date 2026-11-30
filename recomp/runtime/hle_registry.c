/* Import name -> implementation lookup, and diagnostic stubs for imports
 * that have no implementation yet. */
#include "hle.h"

extern const HleEntry hle_d3d_table[], hle_xg_table[], hle_xmem_table[], hle_tp_table[], hle_miles_table[], hle_msvcr_table[], hle_xaudio_table[];
static const HleEntry *tables[] = {hle_kernel_table, hle_tp_table, hle_miles_table, hle_eh_table, hle_misc_table, hle_winrt_table, hle_d3d_table, hle_xg_table, hle_xmem_table, hle_msvcr_table, hle_xaudio_table};

xr_fn hle_lookup(const char *dll, const char *name)
{
    if (!name) return 0;
    char key[256];
    size_t k = 0;
    for (; dll && dll[k] && k < 200; k++) key[k] = (char)((dll[k] >= 'A' && dll[k] <= 'Z') ? dll[k] + 32 : dll[k]);
    snprintf(key + k, sizeof key - k, "!%s", name);
    for (size_t t = 0; t < sizeof tables / sizeof *tables; t++)
        for (const HleEntry *e = tables[t]; e->name; e++)
            if (!strcmp(e->name, key)) return e->fn;
    if (name[0] == '#') return 0;
    for (size_t t = 0; t < sizeof tables / sizeof *tables; t++)
        for (const HleEntry *e = tables[t]; e->name; e++)
            if (!strcmp(e->name, name)) return e->fn;
    return 0;
}

void hle_kernel_init(void);
void hle_winrt_init(void);
void d3d_stubs_init(void);
void hle_tp_init(void);
void hle_xaudio_init(void);
void hle_msvcr_init(void);
void hle_init(void)
{
    hle_tp_init();
    hle_xaudio_init();
    hle_msvcr_init();
    d3d_stubs_init();
    hle_kernel_init();
    hle_winrt_init();
}

/* ---- missing import stubs: one distinct function per import index */
#define XR_MAX_IMPORTS 2000
static const char *missing_name[XR_MAX_IMPORTS];
void hle_register_missing(int index, const char *dll, const char *name)
{
    if (index >= XR_MAX_IMPORTS) xr_fatal(0, "too many imports");
    char *s = malloc(strlen(dll) + strlen(name) + 2);
    sprintf(s, "%s!%s", dll, name);
    missing_name[index] = s;
}
static void hle_missing(Ctx *c, const char *idx)
{
    int i = atoi(idx) - 1000;
    xr_fatal(c, "called unimplemented import %s", missing_name[i] ? missing_name[i] : "?");
}
#define MS(n) static void ms_##n(Ctx *c) { hle_missing(c, #n); }
#define MS10(p) MS(p##0) MS(p##1) MS(p##2) MS(p##3) MS(p##4) MS(p##5) MS(p##6) MS(p##7) MS(p##8) MS(p##9)
#define MS100(p) MS10(p##0) MS10(p##1) MS10(p##2) MS10(p##3) MS10(p##4) MS10(p##5) MS10(p##6) MS10(p##7) MS10(p##8) MS10(p##9)
#define MS1000(p) MS100(p##0) MS100(p##1) MS100(p##2) MS100(p##3) MS100(p##4) MS100(p##5) MS100(p##6) MS100(p##7) MS100(p##8) MS100(p##9)
MS1000(1) MS1000(2)
#define MP(n) ms_##n,
#define MP10(p) MP(p##0) MP(p##1) MP(p##2) MP(p##3) MP(p##4) MP(p##5) MP(p##6) MP(p##7) MP(p##8) MP(p##9)
#define MP100(p) MP10(p##0) MP10(p##1) MP10(p##2) MP10(p##3) MP10(p##4) MP10(p##5) MP10(p##6) MP10(p##7) MP10(p##8) MP10(p##9)
#define MP1000(p) MP100(p##0) MP100(p##1) MP100(p##2) MP100(p##3) MP100(p##4) MP100(p##5) MP100(p##6) MP100(p##7) MP100(p##8) MP100(p##9)
static const xr_fn missing_stubs[] = {MP1000(1) MP1000(2)};
/* stub names are 1000..2999; index i uses stub 1000+i */
xr_fn hle_missing_stub(int index) { return missing_stubs[index]; }
