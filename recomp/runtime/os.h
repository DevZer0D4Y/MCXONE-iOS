/* Thin host OS layer.  Implemented by os_win.c (bring-up host) and
 * os_posix.c (iOS).  Everything above this layer is portable C. */
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct OsMutex { void *p; } OsMutex;   /* recursive */
typedef struct OsCond { void *p; } OsCond;

void os_mutex_init(OsMutex *m);
void os_mutex_destroy(OsMutex *m);
void os_mutex_lock(OsMutex *m);
int os_mutex_trylock(OsMutex *m);
void os_mutex_unlock(OsMutex *m);
void os_cond_init(OsCond *c);
/* returns 0 on timeout; ms < 0 = infinite */
int os_cond_wait(OsCond *c, OsMutex *m, int64_t ms);
void os_cond_broadcast(OsCond *c);

typedef void (*os_thread_fn)(void *);
int os_thread_start(os_thread_fn fn, void *arg, size_t stack_size);
uint32_t os_thread_id(void);
void os_yield(void);
void os_sleep_ms(uint32_t ms);
uint64_t os_ticks_ns(void);         /* monotonic */
uint64_t os_unix_time_100ns(void);  /* wall clock, 100ns units since 1601 */
int os_cpu_count(void);

void *os_vm_reserve(uint64_t size, uint64_t hint);
int os_vm_commit(void *p, uint64_t size);
int os_vm_protect_ro(void *p, uint64_t size);
void os_vm_release(void *p, uint64_t size);
size_t os_msize(void *p);

/* files: UTF-8 host paths */
typedef struct OsFile OsFile;
OsFile *os_file_open(const char *path, int write, int create, int truncate);
int64_t os_file_read(OsFile *f, void *buf, uint64_t n);
int64_t os_file_write(OsFile *f, const void *buf, uint64_t n);
int64_t os_file_seek(OsFile *f, int64_t off, int whence);
int64_t os_file_size(OsFile *f);
void os_file_close(OsFile *f);
int os_file_truncate(OsFile *f);
/* 0 = missing, 1 = file, 2 = directory */
int os_stat(const char *path, uint64_t *size, uint64_t *mtime_100ns);
int os_mkdir(const char *path);
int os_remove(const char *path);
int os_rmdir(const char *path);
int os_rename(const char *from, const char *to);
typedef struct OsDir OsDir;
OsDir *os_dir_open(const char *path);
/* returns 0 at end; name is valid until the next call */
int os_dir_next(OsDir *d, const char **name, int *is_dir, uint64_t *size);
void os_dir_close(OsDir *d);

void os_debug_print(const char *s);
void os_host_backtrace(void *stop);   /* debug: host frames via the system unwinder */
void os_set_crash_handler(void (*cb)(const char *what, uint64_t fault_addr, uint64_t host_pc));
void os_exit(int code) __attribute__((noreturn));
