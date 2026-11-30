/* Windows host implementation of os.h (development / bring-up only). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include "os.h"

void os_mutex_init(OsMutex *m) { CRITICAL_SECTION *cs = malloc(sizeof *cs); InitializeCriticalSection(cs); m->p = cs; }
void os_mutex_destroy(OsMutex *m) { DeleteCriticalSection(m->p); free(m->p); m->p = 0; }
void os_mutex_lock(OsMutex *m) { EnterCriticalSection(m->p); }
int os_mutex_trylock(OsMutex *m) { return TryEnterCriticalSection(m->p) != 0; }
void os_mutex_unlock(OsMutex *m) { LeaveCriticalSection(m->p); }
void os_cond_init(OsCond *c) { CONDITION_VARIABLE *cv = malloc(sizeof *cv); InitializeConditionVariable(cv); c->p = cv; }
int os_cond_wait(OsCond *c, OsMutex *m, int64_t ms)
{
    if (!SleepConditionVariableCS(c->p, m->p, ms < 0 ? INFINITE : (DWORD)ms))
        return GetLastError() == ERROR_TIMEOUT ? 0 : 1;
    return 1;
}
void os_cond_broadcast(OsCond *c) { WakeAllConditionVariable(c->p); }

typedef struct { os_thread_fn fn; void *arg; } Start;
static DWORD WINAPI thread_main(LPVOID p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return 0; }
int os_thread_start(os_thread_fn fn, void *arg, size_t stack_size)
{
    Start *s = malloc(sizeof *s);
    s->fn = fn; s->arg = arg;
    HANDLE h = CreateThread(0, stack_size, thread_main, s, STACK_SIZE_PARAM_IS_A_RESERVATION, 0);
    if (!h) { free(s); return 0; }
    CloseHandle(h);
    return 1;
}
uint32_t os_thread_id(void) { return GetCurrentThreadId(); }
void os_yield(void) { SwitchToThread(); }
void os_sleep_ms(uint32_t ms) { Sleep(ms); }
uint64_t os_ticks_ns(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
}
uint64_t os_unix_time_100ns(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}
int os_cpu_count(void) { SYSTEM_INFO si; GetSystemInfo(&si); return si.dwNumberOfProcessors; }

void *os_vm_reserve(uint64_t size, uint64_t hint)
{
    void *p = hint ? VirtualAlloc((void *)hint, size, MEM_RESERVE, PAGE_READWRITE) : 0;
    if (!p) p = VirtualAlloc(0, size, MEM_RESERVE, PAGE_READWRITE);
    return p;
}
int os_vm_commit(void *p, uint64_t size) { return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != 0; }
int os_vm_protect_ro(void *p, uint64_t size) { DWORD old; return VirtualProtect(p, size, PAGE_READONLY, &old) != 0; }
void os_vm_release(void *p, uint64_t size) { (void)size; VirtualFree(p, 0, MEM_RELEASE); }
size_t os_msize(void *p) { return _msize(p); }

static wchar_t *wpath(const char *p)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, p, -1, 0, 0);
    wchar_t *w = malloc(n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, p, -1, w, n);
    for (wchar_t *q = w; *q; q++) if (*q == '/') *q = '\\';
    return w;
}

struct OsFile { HANDLE h; };
OsFile *os_file_open(const char *path, int write, int create, int truncate)
{
    wchar_t *w = wpath(path);
    DWORD disp = create ? (truncate ? CREATE_ALWAYS : OPEN_ALWAYS) : (truncate ? TRUNCATE_EXISTING : OPEN_EXISTING);
    HANDLE h = CreateFileW(w, GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, disp, FILE_ATTRIBUTE_NORMAL, 0);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    OsFile *f = malloc(sizeof *f);
    f->h = h;
    return f;
}
int64_t os_file_read(OsFile *f, void *buf, uint64_t n) { DWORD r = 0; if (!ReadFile(f->h, buf, (DWORD)n, &r, 0)) return -1; return r; }
int64_t os_file_write(OsFile *f, const void *buf, uint64_t n) { DWORD r = 0; if (!WriteFile(f->h, buf, (DWORD)n, &r, 0)) return -1; return r; }
int64_t os_file_seek(OsFile *f, int64_t off, int whence)
{
    LARGE_INTEGER d, r; d.QuadPart = off;
    if (!SetFilePointerEx(f->h, d, &r, whence)) return -1;
    return r.QuadPart;
}
int64_t os_file_size(OsFile *f) { LARGE_INTEGER s; if (!GetFileSizeEx(f->h, &s)) return -1; return s.QuadPart; }
void os_file_close(OsFile *f) { CloseHandle(f->h); free(f); }
int os_file_truncate(OsFile *f) { return SetEndOfFile(f->h) != 0; }
int os_stat(const char *path, uint64_t *size, uint64_t *mtime)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = wpath(path);
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok) return 0;
    if (size) *size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    if (mtime) *mtime = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    return (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
}
int os_mkdir(const char *path) { wchar_t *w = wpath(path); BOOL r = CreateDirectoryW(w, 0); free(w); return r != 0; }
int os_remove(const char *path) { wchar_t *w = wpath(path); BOOL r = DeleteFileW(w); free(w); return r != 0; }
int os_rmdir(const char *path) { wchar_t *w = wpath(path); BOOL r = RemoveDirectoryW(w); free(w); return r != 0; }
int os_rename(const char *a, const char *b)
{
    wchar_t *x = wpath(a), *y = wpath(b);
    BOOL r = MoveFileExW(x, y, MOVEFILE_REPLACE_EXISTING);
    free(x); free(y);
    return r != 0;
}
struct OsDir { HANDLE h; WIN32_FIND_DATAW d; int first; char name[1024]; };
OsDir *os_dir_open(const char *path)
{
    char buf[2048];
    snprintf(buf, sizeof buf, "%s\\*", path);
    wchar_t *w = wpath(buf);
    OsDir *d = calloc(1, sizeof *d);
    d->h = FindFirstFileW(w, &d->d);
    free(w);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return 0; }
    d->first = 1;
    return d;
}
int os_dir_next(OsDir *d, const char **name, int *is_dir, uint64_t *size)
{
    for (;;) {
        if (!d->first && !FindNextFileW(d->h, &d->d)) return 0;
        d->first = 0;
        if (!wcscmp(d->d.cFileName, L".") || !wcscmp(d->d.cFileName, L"..")) continue;
        WideCharToMultiByte(CP_UTF8, 0, d->d.cFileName, -1, d->name, sizeof d->name, 0, 0);
        *name = d->name;
        *is_dir = (d->d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        *size = ((uint64_t)d->d.nFileSizeHigh << 32) | d->d.nFileSizeLow;
        return 1;
    }
}
void os_dir_close(OsDir *d) { FindClose(d->h); free(d); }

static void (*crash_cb)(const char *what, uint64_t addr, uint64_t pc);
static LONG WINAPI veh(EXCEPTION_POINTERS *e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    if (crash_cb) crash_cb(code == EXCEPTION_ACCESS_VIOLATION ? "access violation" : code == EXCEPTION_STACK_OVERFLOW ? "host stack overflow" : "cpu exception",
                           e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0,
                           (uint64_t)e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}
void os_set_crash_handler(void (*cb)(const char *, uint64_t, uint64_t)) { crash_cb = cb; AddVectoredExceptionHandler(1, veh); }
uint64_t os_host_image_base(void) { return (uint64_t)GetModuleHandleW(0); }
/* debugging: count occurrences of a byte pattern in committed process memory */
uint64_t os_memsearch(const void *pat, size_t n, uint64_t *first)
{
    uint64_t hits = 0;
    MEMORY_BASIC_INFORMATION mi;
    for (uint8_t *p = 0; VirtualQuery(p, &mi, sizeof mi); p = (uint8_t *)mi.BaseAddress + mi.RegionSize) {
        if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)))
            continue;
        const uint8_t *b = mi.BaseAddress;
        for (size_t i = 0; i + n <= mi.RegionSize; i++)
            if (b[i] == ((const uint8_t *)pat)[0] && !memcmp(b + i, pat, n)) { if (!hits && first) *first = (uint64_t)(b + i); hits++; }
        if ((uint8_t *)mi.BaseAddress + mi.RegionSize < p) break;
    }
    return hits;
}
void os_debug_print(const char *s) { fputs(s, stderr); fflush(stderr); OutputDebugStringA(s); }
/* debug: walk the host stack with the system unwinder, printing each frame
 * (host image offset), until it fails or passes `stop` */
void os_host_backtrace(void *stop)
{
    CONTEXT cx;
    RtlCaptureContext(&cx);
    uint64_t hb = os_host_image_base();
    for (int i = 0; i < 64; i++) {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(cx.Rip, &base, 0);
        char line[160];
        snprintf(line, sizeof line, "[host bt] #%d pc %llx (host+%llx) rsp %llx %s\n", i, (unsigned long long)cx.Rip,
                 (unsigned long long)(cx.Rip - hb), (unsigned long long)cx.Rsp, fe ? "" : "NO UNWIND INFO");
        os_debug_print(line);
        if (stop && cx.Rsp > (DWORD64)(uintptr_t)stop) break;
        if (!fe) { cx.Rip = *(DWORD64 *)cx.Rsp; cx.Rsp += 8; continue; }
        void *hd; DWORD64 ef;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, cx.Rip, fe, &cx, &hd, &ef, 0);
        if (!cx.Rip) break;
    }
}
void os_exit(int code) { fflush(stdout); fflush(stderr); ExitProcess(code); }
#endif
