/* Runtime internals shared by the loader and the HLE (OS replacement) layer. */
#pragma once
#define XR_NO_BUILTIN_REMAP
#include <string.h>
#include <math.h>
#include "xr.h"
#include "os.h"
#ifndef _WIN32
#include <strings.h>
#define _strnicmp strncasecmp
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LoadedModule {
    const XrModule *m;
    const char *path;
    uint8_t *img;
    uint64_t size, pref_base;
    uint32_t entry_rva;
    uint32_t text_lo, text_hi;
    uint32_t pdata_rva, pdata_size;
    uint32_t export_rva, export_size;
    uint32_t tls_rva;
    int tls_index;
    int is_dll;
} LoadedModule;

#define XR_MAX_MODULES 16
extern LoadedModule xr_mods[XR_MAX_MODULES];
extern int xr_nmods;

/* Fake Windows TEB (only the fields x64 MSVC code reads). */
#define TEB_SIZE 0x2000
#define TEB_STACK_BASE 0x08
#define TEB_STACK_LIMIT 0x10
#define TEB_SELF 0x30
#define TEB_PID 0x40
#define TEB_TID 0x48
#define TEB_TLS_PTR 0x58
#define TEB_PEB 0x60
#define TEB_LAST_ERROR 0x68
#define TEB_TLS_SLOTS 0x1480

#define XR_TLS_SLOTS 1088
#define XR_FLS_SLOTS 128

typedef struct XrThread {
    Ctx ctx;
    uint8_t *teb;
    uint8_t *stack;           /* guest stack */
    uint64_t stack_size;
    uint32_t tid;
    void *tls_blocks[XR_MAX_MODULES];
    uint64_t tls[XR_TLS_SLOTS];
    uint64_t fls[XR_FLS_SLOTS];
    struct HleObj *self_obj;  /* thread handle object */
} XrThread;

XrThread *xr_thread_current(void);
XrThread *xr_thread_create_ctx(uint64_t guest_stack_size);
void xr_thread_destroy_ctx(XrThread *t);
uint32_t xr_next_tid(void);

/* call guest function `fn` (host fn pointer or guest address) with integer args */
uint64_t xr_guest_call(Ctx *c, uint64_t fn, int n, const uint64_t *args);
#define GCALL(c, fn, ...) xr_guest_call((c), (uint64_t)(fn), sizeof((uint64_t[]){__VA_ARGS__}) / 8, (uint64_t[]){__VA_ARGS__})
#define GCALL0(c, fn) xr_guest_call((c), (uint64_t)(fn), 0, 0)

/* module lookup */
LoadedModule *xr_module_by_addr(uint64_t a);
LoadedModule *xr_module_by_name(const char *name);
uint64_t xr_export_lookup(LoadedModule *lm, const char *name, int ordinal);
const char *xr_describe(uint64_t a, char *buf, size_t n);

/* HLE function registry */
typedef struct HleEntry { const char *name; xr_fn fn; } HleEntry;
xr_fn hle_lookup(const char *dll, const char *name);
void hle_init(void);

/* logging */
extern int xr_trace;
void xr_log(const char *fmt, ...);
void xr_backtrace(Ctx *c);
void xr_fatal(Ctx *c, const char *fmt, ...) __attribute__((noreturn));

/* configuration */
extern const char *xr_game_dir;   /* Mount/ */
extern const char *xr_sys_dir;    /* recompiled runtime DLLs */
extern const char *xr_data_dir;   /* writable user data */
