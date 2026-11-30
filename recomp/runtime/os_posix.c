/* POSIX (iOS / macOS) implementation of os.h. */
#ifndef _WIN32
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <strings.h>
#include <execinfo.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#include <mach/mach_time.h>
#include <os/log.h>
#include <sys/sysctl.h>
#include <mach-o/dyld.h>
#else
#include <malloc.h>
#endif
#include "os.h"

void os_mutex_init(OsMutex *m)
{
    pthread_mutex_t *p = malloc(sizeof *p);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(p, &a);
    pthread_mutexattr_destroy(&a);
    m->p = p;
}
void os_mutex_destroy(OsMutex *m) { pthread_mutex_destroy(m->p); free(m->p); m->p = 0; }
void os_mutex_lock(OsMutex *m) { pthread_mutex_lock(m->p); }
int os_mutex_trylock(OsMutex *m) { return pthread_mutex_trylock(m->p) == 0; }
void os_mutex_unlock(OsMutex *m) { pthread_mutex_unlock(m->p); }
void os_cond_init(OsCond *c) { pthread_cond_t *p = malloc(sizeof *p); pthread_cond_init(p, 0); c->p = p; }
int os_cond_wait(OsCond *c, OsMutex *m, int64_t ms)
{
    if (ms < 0) { pthread_cond_wait(c->p, m->p); return 1; }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    return pthread_cond_timedwait(c->p, m->p, &ts) != ETIMEDOUT;
}
void os_cond_broadcast(OsCond *c) { pthread_cond_broadcast(c->p); }

typedef struct { os_thread_fn fn; void *arg; } Start;
static void *thread_main(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return 0; }
int os_thread_start(os_thread_fn fn, void *arg, size_t stack_size)
{
    Start *s = malloc(sizeof *s);
    s->fn = fn; s->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack_size);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    int r = pthread_create(&t, &a, thread_main, s);
    pthread_attr_destroy(&a);
    if (r) { free(s); return 0; }
    return 1;
}
uint32_t os_thread_id(void)
{
#ifdef __APPLE__
    uint64_t id;
    pthread_threadid_np(0, &id);
    return (uint32_t)id;
#else
    return (uint32_t)(uintptr_t)pthread_self();
#endif
}
void os_yield(void) { sched_yield(); }
void os_sleep_ms(uint32_t ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&ts, 0); }
uint64_t os_ticks_ns(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
uint64_t os_unix_time_100ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ((uint64_t)ts.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)ts.tv_nsec / 100;
}
int os_cpu_count(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }

void *os_vm_reserve(uint64_t size, uint64_t hint)
{
    void *p = mmap((void *)(uintptr_t)hint, size, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}
int os_vm_commit(void *p, uint64_t size) { return mprotect(p, size, PROT_READ | PROT_WRITE) == 0; }
int os_vm_protect_ro(void *p, uint64_t size) { return mprotect(p, size, PROT_READ) == 0; }
void os_vm_release(void *p, uint64_t size) { if (p && size) munmap(p, size); }
size_t os_msize(void *p)
{
#ifdef __APPLE__
    return malloc_size(p);
#else
    return malloc_usable_size(p);
#endif
}

/* The title was written for a case-insensitive file system; iOS volumes are
 * case-sensitive.  When a path does not exist as spelled, resolve it one
 * component at a time against the directory contents (ignoring case).
 * Missing trailing components keep their spelling (so files can be created). */
static int resolve_ci(const char *in, char *out, size_t cap)
{
    struct stat st;
    if (!stat(in, &st)) { snprintf(out, cap, "%s", in); return 1; }
    char buf[2048];
    snprintf(buf, sizeof buf, "%s", in);
    size_t o = 0;
    out[0] = 0;
    char *save = 0, *comp = strtok_r(buf, "/", &save);
    if (in[0] == '/') { out[o++] = '/'; out[o] = 0; }
    int found_all = 1;
    while (comp) {
        char cand[2048];
        snprintf(cand, sizeof cand, "%s%s%s", out, (o && out[o - 1] != '/') ? "/" : "", comp);
        if (found_all && stat(cand, &st)) {
            DIR *d = opendir(o ? out : ".");
            const char *match = 0;
            struct dirent *e;
            if (d) {
                while ((e = readdir(d)))
                    if (!strcasecmp(e->d_name, comp)) { match = e->d_name; break; }
            }
            if (match) snprintf(cand, sizeof cand, "%s%s%s", out, (o && out[o - 1] != '/') ? "/" : "", match);
            else found_all = 0;
            if (d) closedir(d);
        }
        snprintf(out, cap, "%s", cand);
        o = strlen(out);
        comp = strtok_r(0, "/", &save);
    }
    return found_all;
}

struct OsFile { int fd; };
OsFile *os_file_open(const char *path0, int write, int create, int truncate)
{
    char path[2048];
    resolve_ci(path0, path, sizeof path);
    int fl = write ? O_RDWR : O_RDONLY;
    if (create) fl |= O_CREAT;
    if (truncate) fl |= O_TRUNC;
    int fd = open(path, fl, 0644);
    if (fd < 0) return 0;
    OsFile *f = malloc(sizeof *f);
    f->fd = fd;
    return f;
}
int64_t os_file_read(OsFile *f, void *buf, uint64_t n) { return read(f->fd, buf, n); }
int64_t os_file_write(OsFile *f, const void *buf, uint64_t n) { return write(f->fd, buf, n); }
int64_t os_file_seek(OsFile *f, int64_t off, int whence) { return lseek(f->fd, off, whence); }
int64_t os_file_size(OsFile *f) { struct stat st; return fstat(f->fd, &st) ? -1 : st.st_size; }
void os_file_close(OsFile *f) { close(f->fd); free(f); }
int os_file_truncate(OsFile *f) { off_t p = lseek(f->fd, 0, SEEK_CUR); return ftruncate(f->fd, p) == 0; }
int os_stat(const char *path0, uint64_t *size, uint64_t *mtime)
{
    char path[2048];
    resolve_ci(path0, path, sizeof path);
    struct stat st;
    if (stat(path, &st)) return 0;
    if (size) *size = (uint64_t)st.st_size;
    if (mtime) *mtime = ((uint64_t)st.st_mtime + 11644473600ull) * 10000000ull;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}
int os_mkdir(const char *path) { return mkdir(path, 0755) == 0; }
int os_remove(const char *path) { return unlink(path) == 0; }
int os_rmdir(const char *path) { return rmdir(path) == 0; }
int os_rename(const char *a, const char *b) { return rename(a, b) == 0; }
struct OsDir { DIR *d; char path[1024]; };
OsDir *os_dir_open(const char *path0)
{
    char path[2048];
    resolve_ci(path0, path, sizeof path);
    DIR *d = opendir(path);
    if (!d) return 0;
    OsDir *o = malloc(sizeof *o);
    o->d = d;
    snprintf(o->path, sizeof o->path, "%s", path);
    return o;
}
int os_dir_next(OsDir *d, const char **name, int *is_dir, uint64_t *size)
{
    struct dirent *e;
    while ((e = readdir(d->d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", d->path, e->d_name);
        struct stat st;
        if (stat(full, &st)) continue;
        *name = e->d_name;
        *is_dir = S_ISDIR(st.st_mode);
        *size = (uint64_t)st.st_size;
        return 1;
    }
    return 0;
}
void os_dir_close(OsDir *d) { closedir(d->d); free(d); }
void os_debug_print(const char *s)
{
    fputs(s, stderr);
#ifdef __APPLE__
    os_log(OS_LOG_DEFAULT, "%{public}s", s);
#endif
}
void os_exit(int code) { fflush(stdout); fflush(stderr); _exit(code); }

/* crash reporting: SIGSEGV/SIGBUS/SIGILL/SIGFPE on an alternate stack */
static void (*crash_cb)(const char *, uint64_t, uint64_t);
static void on_signal(int sig, siginfo_t *si, void *uc_)
{
    uint64_t pc = 0;
#if defined(__APPLE__) && defined(__aarch64__)
    ucontext_t *uc = uc_;
    pc = uc->uc_mcontext->__ss.__pc;
#elif defined(__APPLE__) && defined(__x86_64__)
    ucontext_t *uc = uc_;
    pc = uc->uc_mcontext->__ss.__rip;
#else
    (void)uc_;
#endif
    const char *what = sig == SIGSEGV ? "access violation" : sig == SIGBUS ? "bus error" : sig == SIGILL ? "illegal instruction" : "arithmetic fault";
    if (crash_cb) crash_cb(what, (uint64_t)(uintptr_t)si->si_addr, pc);
    _exit(128 + sig);
}
void os_set_crash_handler(void (*cb)(const char *, uint64_t, uint64_t))
{
    crash_cb = cb;
    static char altstack[64 * 1024];
    stack_t ss = {0};
    ss.ss_sp = altstack;
    ss.ss_size = sizeof altstack;
    sigaltstack(&ss, 0);
    struct sigaction sa = {0};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGFPE, &sa, 0);
}
uint64_t os_host_image_base(void)
{
#ifdef __APPLE__
    return (uint64_t)(uintptr_t)_dyld_get_image_header(0);
#else
    return 0;
#endif
}
uint64_t os_memsearch(const void *pat, size_t n, uint64_t *first) { (void)pat; (void)n; (void)first; return 0; }   /* Windows-only debug aid */
void os_host_backtrace(void *stop)
{
    (void)stop;
    void *f[64];
    int n = backtrace(f, 64);
    char **s = backtrace_symbols(f, n);
    for (int i = 0; i < n; i++) { os_debug_print(s ? s[i] : "?"); os_debug_print("\n"); }
    free(s);
}
#endif
