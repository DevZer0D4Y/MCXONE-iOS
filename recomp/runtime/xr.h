/* Runtime contract for statically recompiled Minecraft.Client.exe code.
 *
 * Guest (original x86-64) code runs as ahead-of-time compiled C.  Guest
 * pointers are host pointers: the image is mapped at runtime base `G` and
 * relocated; heap memory comes from the host allocator.  Each guest function
 * becomes `void f_<rva>(Ctx *)`.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* Generated code is freestanding: no libc headers, only compiler builtins. */
#ifndef XR_NO_BUILTIN_REMAP
#define memcpy __builtin_memcpy
#define memmove __builtin_memmove
#define memset __builtin_memset
#define sqrtf __builtin_sqrtf
#define sqrt __builtin_sqrt
#define nearbyintf __builtin_nearbyintf
#define nearbyint __builtin_nearbyint
#define floorf __builtin_floorf
#define floor __builtin_floor
#define ceilf __builtin_ceilf
#define ceil __builtin_ceil
#define truncf __builtin_truncf
#define trunc __builtin_trunc
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef union XMM {
    uint8_t b[32]; int8_t sb[32];
    uint16_t w[16]; int16_t sw[16];
    uint32_t d[8]; int32_t sd[8];
    uint64_t q[4]; int64_t sq[4];
    float f[8]; double df[4];
} XMM;

typedef struct Ctx {
    uint64_t r[16];
    XMM x[16];
    uint64_t gs, fs;          /* segment bases (TEB) */
    uint32_t mxcsr;
    uint32_t pad;
    struct XrThread *thread;
    struct XrEhFrame *ehtop;  /* innermost function that can be resumed (catch/except/setjmp) */
    uint64_t resume_rva;
    uint64_t mm[8];           /* MMX registers (rare: hand-written mixer code) */
} Ctx;

/* Landing pad of a recompiled function that contains resume points. */
#ifdef _WIN32
/* Windows bring-up host: the CRT's setjmp (no __builtin_setjmp on this target) */
typedef struct { _Alignas(16) uint64_t b[32]; } XrJmpBuf;
int _setjmp(void *, void *);
__declspec(noreturn) void longjmp(void *, int);
#define XR_SETJMP(jb) _setjmp(&(jb), __builtin_frame_address(0))
#define XR_LONGJMP(jb) longjmp(&(jb), 1)
#else
/* Darwin _setjmp/_longjmp: no signal-mask save */
#include <setjmp.h>
typedef struct { jmp_buf b; } XrJmpBuf;
#define XR_SETJMP(jb) _setjmp((jb).b)
#define XR_LONGJMP(jb) _longjmp((jb).b, 1)
#endif

typedef struct XrEhFrame {
    XrJmpBuf jb;
    struct XrEhFrame *prev;
    uint64_t *base;           /* module image base (G) */
    uint64_t rsp;             /* guest rsp at function entry */
    uint32_t entry_rva;
} XrEhFrame;

typedef void (*xr_fn)(Ctx *);
typedef struct XrFunc { uint32_t rva; xr_fn fn; } XrFunc;

typedef struct XrImport { const char *dll, *name; uint32_t slot; } XrImport;
typedef struct XrModule {
    const char *id, *file;
    const XrFunc *functab; unsigned nfunc;
    const XrImport *imports; unsigned nimport;
    uint64_t *base;          /* runtime image base (G) */
    xr_fn *imp;              /* direct-call import targets */
    uint32_t *counts;        /* per-function entry counts (only when generated with --fncount) */
} XrModule;
#define R0 r0
#define R1 r1
#define R2 r2
#define R3 r3
#define R4 r4
#define R5 r5
#define R6 r6
#define R7 r7
#define R8 r8
#define R9 r9
#define R10 r10
#define R11 r11
#define R12 r12
#define R13 r13
#define R14 r14
#define R15 r15
#define X(n) x##n

#define XR_INLINE static inline __attribute__((always_inline))

/* Guest memory access.
 * x86 is TSO: every load has acquire and every store release semantics, and
 * the title's multithreaded code may rely on that without explicit barriers.
 * On weakly ordered ARM64 hosts heap/global accesses therefore use
 * acquire loads (LDAPR) and release stores (STLR); unaligned ones fall back to
 * a plain access plus fence.  Stack accesses (rsp-based, thread private) use
 * the plain LS / SS forms.  Define XR_NO_TSO to measure the cost. */
#if defined(__aarch64__) && !defined(XR_NO_TSO)
#define XR_TSO 1
#else
#define XR_TSO 0
#endif

XR_INLINE uint8_t LS8(uint64_t a) { return *(uint8_t *)(uintptr_t)a; }
XR_INLINE uint16_t LS16(uint64_t a) { uint16_t v; memcpy(&v, (void *)(uintptr_t)a, 2); return v; }
XR_INLINE uint32_t LS32(uint64_t a) { uint32_t v; memcpy(&v, (void *)(uintptr_t)a, 4); return v; }
XR_INLINE uint64_t LS64(uint64_t a) { uint64_t v; memcpy(&v, (void *)(uintptr_t)a, 8); return v; }
XR_INLINE void SS8(uint64_t a, uint8_t v) { *(uint8_t *)(uintptr_t)a = v; }
XR_INLINE void SS16(uint64_t a, uint16_t v) { memcpy((void *)(uintptr_t)a, &v, 2); }
XR_INLINE void SS32(uint64_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }
XR_INLINE void SS64(uint64_t a, uint64_t v) { memcpy((void *)(uintptr_t)a, &v, 8); }
XR_INLINE void LDXS(XMM *d, uint64_t a, int n) { memset(d, 0, sizeof *d); memcpy(d, (void *)(uintptr_t)a, n); }
XR_INLINE void STXS(uint64_t a, const XMM *s, int n) { memcpy((void *)(uintptr_t)a, s, n); }

#if XR_TSO
#define XR_TSO_LOAD(T, n)                                                                       XR_INLINE T L##n(uint64_t a)                                                                {                                                                                               if (a & (sizeof(T) - 1)) { T v = LS##n(a); __atomic_thread_fence(__ATOMIC_ACQUIRE); return v; }         return __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_ACQUIRE);                            }
#define XR_TSO_STORE(T, n)                                                                      XR_INLINE void S##n(uint64_t a, T v)                                                        {                                                                                               if (a & (sizeof(T) - 1)) { __atomic_thread_fence(__ATOMIC_RELEASE); SS##n(a, v); return; }         __atomic_store_n((T *)(uintptr_t)a, v, __ATOMIC_RELEASE);                               }
XR_TSO_LOAD(uint8_t, 8) XR_TSO_LOAD(uint16_t, 16) XR_TSO_LOAD(uint32_t, 32) XR_TSO_LOAD(uint64_t, 64)
XR_TSO_STORE(uint8_t, 8) XR_TSO_STORE(uint16_t, 16) XR_TSO_STORE(uint32_t, 32) XR_TSO_STORE(uint64_t, 64)
XR_INLINE void LDX(XMM *d, uint64_t a, int n) { LDXS(d, a, n); __atomic_thread_fence(__ATOMIC_ACQUIRE); }
XR_INLINE void STX(uint64_t a, const XMM *s, int n) { __atomic_thread_fence(__ATOMIC_RELEASE); STXS(a, s, n); }
#else
#define L8 LS8
#define L16 LS16
#define L32 LS32
#define L64 LS64
#define S8 SS8
#define S16 SS16
#define S32 SS32
#define S64 SS64
#define LDX LDXS
#define STX STXS
#endif

#define PARITY(v) ((uint8_t)(__builtin_parity((unsigned)((v) & 0xff)) ^ 1))

/* atomics (x86 lock-prefixed ops are sequentially consistent) */
#define XR_AT(T, a) ((T *)(uintptr_t)(a))
#define ATOMIC_FETCH_ADD8(a, v) __atomic_fetch_add(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_ADD16(a, v) __atomic_fetch_add(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_ADD32(a, v) __atomic_fetch_add(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_ADD64(a, v) __atomic_fetch_add(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_SUB8(a, v) __atomic_fetch_sub(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_SUB16(a, v) __atomic_fetch_sub(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_SUB32(a, v) __atomic_fetch_sub(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_SUB64(a, v) __atomic_fetch_sub(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_AND8(a, v) __atomic_fetch_and(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_AND16(a, v) __atomic_fetch_and(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_AND32(a, v) __atomic_fetch_and(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_AND64(a, v) __atomic_fetch_and(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_OR8(a, v) __atomic_fetch_or(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_OR16(a, v) __atomic_fetch_or(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_OR32(a, v) __atomic_fetch_or(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_OR64(a, v) __atomic_fetch_or(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_XOR8(a, v) __atomic_fetch_xor(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_XOR16(a, v) __atomic_fetch_xor(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_XOR32(a, v) __atomic_fetch_xor(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_FETCH_XOR64(a, v) __atomic_fetch_xor(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_XCHG8(a, v) __atomic_exchange_n(XR_AT(uint8_t, a), (uint8_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_XCHG16(a, v) __atomic_exchange_n(XR_AT(uint16_t, a), (uint16_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_XCHG32(a, v) __atomic_exchange_n(XR_AT(uint32_t, a), (uint32_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_XCHG64(a, v) __atomic_exchange_n(XR_AT(uint64_t, a), (uint64_t)(v), __ATOMIC_SEQ_CST)
#define ATOMIC_CAS8(a, e, n) __atomic_compare_exchange_n(XR_AT(uint8_t, a), (e), (n), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define ATOMIC_CAS16(a, e, n) __atomic_compare_exchange_n(XR_AT(uint16_t, a), (e), (n), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define ATOMIC_CAS32(a, e, n) __atomic_compare_exchange_n(XR_AT(uint32_t, a), (e), (n), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define ATOMIC_CAS64(a, e, n) __atomic_compare_exchange_n(XR_AT(uint64_t, a), (e), (n), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)

/* saturation helpers */
#define SATU8(v) ((uint8_t)((v) < 0 ? 0 : (v) > 255 ? 255 : (v)))
#define SATS8(v) ((int8_t)((v) < -128 ? -128 : (v) > 127 ? 127 : (v)))
#define SATU16(v) ((uint16_t)((v) < 0 ? 0 : (v) > 65535 ? 65535 : (v)))
#define SATS16(v) ((int16_t)((v) < -32768 ? -32768 : (v) > 32767 ? 32767 : (v)))

/* float -> int with x86 "integer indefinite" on overflow / NaN */
XR_INLINE int32_t xr_cvttf_i32(float f) { return (f >= -2147483648.0f && f < 2147483648.0f) ? (int32_t)f : INT32_MIN; }
XR_INLINE int64_t xr_cvttf_i64(float f) { return (f >= -9223372036854775808.0f && f < 9223372036854775808.0f) ? (int64_t)f : INT64_MIN; }
XR_INLINE int32_t xr_cvttd_i32(double f) { return (f > -2147483649.0 && f < 2147483648.0) ? (int32_t)f : INT32_MIN; }
XR_INLINE int64_t xr_cvttd_i64(double f) { return (f >= -9223372036854775808.0 && f < 9223372036854775808.0) ? (int64_t)f : INT64_MIN; }
XR_INLINE int32_t xr_cvtf_i32(float f) { return xr_cvttf_i32(nearbyintf(f)); }
XR_INLINE int64_t xr_cvtf_i64(float f) { return xr_cvttf_i64(nearbyintf(f)); }
XR_INLINE int32_t xr_cvtd_i32(double f) { return xr_cvttd_i32(nearbyint(f)); }
XR_INLINE int64_t xr_cvtd_i64(double f) { return xr_cvttd_i64(nearbyint(f)); }

/* runtime services */
void xr_fault(Ctx *c, const char *what) __attribute__((noreturn));
void xr_failfast(Ctx *c) __attribute__((noreturn));
void xr_unimpl(Ctx *c, uint32_t rva, const char *text);
void xr_cpuid(Ctx *c);
uint64_t xr_rdtsc(void);
void xr_mxcsr_changed(Ctx *c);
xr_fn xr_resolve(Ctx *c, uint64_t target);

/* Each generated function defines SPILL / RELOAD for the registers it keeps
 * in locals.  Calls write them back to the Ctx and reload afterwards. */
#define CALL(f, ret) do { R4 -= 8; SS64(R4, G + (ret)); SPILL; f(c); RELOAD; } while (0)
#define CALLV(t, ret) do { uint64_t t_ = (t); R4 -= 8; SS64(R4, G + (ret)); SPILL; xr_resolve(c, t_)(c); RELOAD; } while (0)
#define XR_TAIL(f) do { SPILL; XR_EXIT; __attribute__((musttail)) return f(c); } while (0)
#define XR_TAILV(t) do { uint64_t t_ = (t); SPILL; XR_EXIT; xr_fn f_ = xr_resolve(c, t_); __attribute__((musttail)) return f_(c); } while (0)
#define XR_RET(n) do { R4 += (n); SPILL; XR_EXIT; return; } while (0)
#define XR_FAULT(msg) do { SPILL; xr_fault(c, msg); } while (0)
#define XR_UNIMPL(rva, txt) do { SPILL; xr_unimpl(c, rva, txt); RELOAD; } while (0)
#define XR_MOVS(n) do { memmove((void *)(uintptr_t)R7, (void *)(uintptr_t)R6, R1 * (n)); R7 += R1 * (n); R6 += R1 * (n); R1 = 0; } while (0)

#ifdef __cplusplus
}
#endif
