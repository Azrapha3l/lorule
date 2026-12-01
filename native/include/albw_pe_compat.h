/* POSIX pieces the native layer uses that MinGW-w64 lacks or spells differently, for the
 * standalone Windows PE build (ALBW_NATIVE_PE). Force-included (-include) into every native
 * source of that build only, together with the shim headers in native/include/pe/ (execinfo.h,
 * sys/mman.h). The implementations are in native/platform/win_posix.c. Linux builds never see
 * this file. */
#ifndef ALBW_PE_COMPAT_H
#define ALBW_PE_COMPAT_H
#ifdef ALBW_NATIVE_PE

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <io.h>
#include <direct.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>

#ifndef PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef SIGTRAP
#define SIGTRAP SIGBREAK
#endif

/* mkdir(path, mode): MinGW's takes the path only */
static inline int albw_pe_mkdir(const char *path, ...) { return _mkdir(path); }
#define mkdir(...) albw_pe_mkdir(__VA_ARGS__)
#define lstat stat

static inline struct tm *albw_pe_localtime_r(const time_t *t, struct tm *r) { return localtime_s(r, t) ? NULL : r; }
static inline struct tm *albw_pe_gmtime_r(const time_t *t, struct tm *r) { return gmtime_s(r, t) ? NULL : r; }
#undef localtime_r
#undef gmtime_r
#define localtime_r albw_pe_localtime_r
#define gmtime_r albw_pe_gmtime_r

/* struct stat has no st_mtim: whole seconds */
#define ALBW_ST_MTIM(st) ((struct timespec){(st).st_mtime, 0})

ssize_t albw_pe_pread(int fd, void *buf, size_t n, int64_t off);
ssize_t albw_pe_pwrite(int fd, const void *buf, size_t n, int64_t off);
#define pread(fd, buf, n, off) albw_pe_pread(fd, buf, n, off)
#define pwrite(fd, buf, n, off) albw_pe_pwrite(fd, buf, n, off)
FILE *albw_pe_fmemopen(void *buf, size_t size, const char *mode);
#define fmemopen albw_pe_fmemopen

/* POSIX rename() replaces an existing target (the native layer writes settings and saves to
 * <file>.tmp and renames it over <file>); the C runtime's fails when the target exists */
int albw_pe_rename(const char *from, const char *to);
#define rename albw_pe_rename

#define fdatasync(fd) _commit(fd)
#define fsync(fd) _commit(fd)
#ifndef F_DUPFD_CLOEXEC
#define F_DUPFD_CLOEXEC 1030
#endif
int albw_pe_fcntl(int fd, int cmd, ...);
#define fcntl albw_pe_fcntl
#ifndef _SC_PAGESIZE
#define _SC_PAGESIZE 30
#endif
static inline long albw_pe_sysconf(int name) { return name == _SC_PAGESIZE ? 4096 : -1; }
#define sysconf albw_pe_sysconf
/* OpenGL entry points are __stdcall on Windows (the callee pops its arguments); the native layer
 * calls them through plain cdecl pointers. Every pointer SDL_GL_GetProcAddress hands out becomes a
 * cdecl -> stdcall thunk (win_posix.c, as windows/loader.c did for the ELF build). */
#define SDL_GL_GetProcAddress albw_pe_GL_GetProcAddress
/* winpthreads measures pthread_cond_timedwait deadlines on CLOCK_REALTIME whatever
 * pthread_condattr_setclock asked for; the native layer's timed waits (audio/output.c,
 * sdk/os.c) pass CLOCK_MONOTONIC deadlines, which then lie in the past: every wait returned at
 * once (the audio thread pushed silence ~300x faster than real time). Converted here. */
struct timespec;
int albw_pe_cond_timedwait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *monotonic_deadline);
#define pthread_cond_timedwait albw_pe_cond_timedwait
/* winpthreads: _pthread_tryjoin is the non-blocking join */
#define pthread_tryjoin_np _pthread_tryjoin

/* Recompiled game (tools/link_pe.py --recomp): the 3DS .code image (0x00100000..0x007B0000) lives in
 * a moved copy (native/runtime/pe_gamedata.c). A guest pointer that native code reads out of memory
 * (va_list words, struct fields) goes through this; identity in the decomp build (no moved copy). */
#include <stdint.h>
extern uint8_t *rt_low_base;
static inline void *albw_host_ptr(uint32_t a) {
    if (!rt_low_base || a - 0x00100000u >= 0x006B0000u) return (void *)(uintptr_t)a;
    /* .rodata / .data / .bss: the fixed copies (tools/gen_data.py FIXED), .text: the moved image */
    if (a >= 0x00693000u && a < 0x006FE5F8u) return (void *)(uintptr_t)(0x30000000u + (a - 0x00693000u));
    if (a >= 0x006FF000u && a < 0x007279F0u) return (void *)(uintptr_t)(0x30100000u + (a - 0x006FF000u));
    if (a >= 0x007279F0u && a < 0x007AF434u) return (void *)(uintptr_t)(0x30200000u + (a - 0x007279F0u));
    return (void *)(rt_low_base + (a - 0x00100000u));
}

#endif /* ALBW_NATIVE_PE */
#endif
