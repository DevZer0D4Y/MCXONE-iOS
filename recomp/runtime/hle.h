/* Helpers for writing replacement implementations of OS imports.
 *
 * An import implementation has the guest calling convention: it receives the
 * Ctx with arguments in rcx/rdx/r8/r9 (xmm0-3 for floats) and further
 * arguments on the guest stack, and must pop the return address like `ret`. */
#pragma once
#include "rt.h"

#define A1 (c->r[1])
#define A2 (c->r[2])
#define A3 (c->r[8])
#define A4 (c->r[9])
/* n-th argument, 1-based (n >= 5 lives on the guest stack) */
#define ARG(n) L64(c->r[4] + 8 * (uint64_t)(n))
#define PTR(v) ((void *)(uintptr_t)(v))

#define HLE(name) static void hle_##name(Ctx *c)
#define RET(v) do { c->r[0] = (uint64_t)(v); c->r[4] += 8; return; } while (0)
#define RETF(v) do { c->x[0].f[0] = (float)(v); c->r[4] += 8; return; } while (0)
#define RETD(v) do { c->x[0].df[0] = (double)(v); c->r[4] += 8; return; } while (0)

#define REG(name) { #name, hle_##name }
#define REGAS(alias, name) { alias, hle_##name }

typedef uint16_t wchar16;

/* Windows status values */
#define TRUE_ 1
#define ERROR_SUCCESS_ 0
#define ERROR_FILE_NOT_FOUND_ 2
#define ERROR_PATH_NOT_FOUND_ 3
#define ERROR_ACCESS_DENIED_ 5
#define ERROR_INVALID_HANDLE_ 6
#define ERROR_NOT_ENOUGH_MEMORY_ 8
#define ERROR_NO_MORE_FILES_ 18
#define ERROR_FILE_EXISTS_ 80
#define ERROR_INVALID_PARAMETER_ 87
#define ERROR_INSUFFICIENT_BUFFER_ 122
#define ERROR_MOD_NOT_FOUND_ 126
#define ERROR_PROC_NOT_FOUND_ 127
#define ERROR_ALREADY_EXISTS_ 183
#define ERROR_NO_MORE_ITEMS_ 259
#define ERROR_NOT_FOUND_ 1168
#define WAIT_OBJECT_0_ 0
#define WAIT_TIMEOUT_ 258
#define WAIT_FAILED_ 0xffffffffu
#define INFINITE_ 0xffffffffu
#define INVALID_HANDLE_ (~0ull)
#define E_NOTIMPL_ 0x80004001u
#define E_NOINTERFACE_ 0x80004002u
#define E_POINTER_ 0x80004003u
#define E_FAIL_ 0x80004005u
#define E_OUTOFMEMORY_ 0x8007000eu
#define E_INVALIDARG_ 0x80070057u
#define REGDB_E_CLASSNOTREG_ 0x80040154u
#define S_OK_ 0
#define S_FALSE_ 1

void hle_set_last_error(uint32_t e);
uint32_t hle_get_last_error(void);

/* UTF-16 helpers */
size_t w16len(const wchar16 *s);
char *w16_to_utf8(const wchar16 *s, int64_t len);      /* malloc'd; len < 0 = NUL terminated */
wchar16 *utf8_to_w16(const char *s);                   /* malloc'd */
int w16icmp_ascii(const wchar16 *a, const char *b);
/* guest path (UTF-16) -> host path (UTF-8, malloc'd) */
char *hle_map_path(const wchar16 *p);
char *hle_map_path8(const char *p);

/* kernel objects referenced by HANDLE values */
enum { OBJ_FILE = 1, OBJ_EVENT, OBJ_THREAD, OBJ_SEMAPHORE, OBJ_MUTEX, OBJ_FIND, OBJ_TIMER, OBJ_MODULE, OBJ_GENERIC };
typedef struct HleObj {
    uint32_t magic, type;
    int32_t refs;
    int32_t signaled;     /* events, threads (exited), semaphores (count) */
    int32_t manual;       /* manual-reset event */
    int32_t max;          /* semaphore max */
    uint32_t exit_code;
    void *data;
    void (*destroy)(struct HleObj *);
} HleObj;
#define HLE_OBJ_MAGIC 0x6a624f58u
HleObj *hle_obj_new(uint32_t type, size_t extra);
HleObj *hle_obj_get(uint64_t h, uint32_t type);   /* type 0 = any */
void hle_obj_release(HleObj *o);
/* global wait machinery: every signal change broadcasts */
void hle_wait_lock(void);
void hle_wait_unlock(void);
void hle_wait_broadcast(void);
int hle_wait_cond(int64_t ms);   /* called with lock held; 0 on timeout */

/* registries provided by each hle_*.c file */
extern const HleEntry hle_kernel_table[];
extern const HleEntry hle_winrt_table[];
extern const HleEntry hle_misc_table[];
extern const HleEntry hle_eh_table[];
