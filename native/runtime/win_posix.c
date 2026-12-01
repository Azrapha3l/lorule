/* The POSIX functions native/include/albw_pe_compat.h and native/include/pe/ declare, for the
 * standalone Windows PE build (ALBW_NATIVE_PE). Empty on every other build. */
#ifdef ALBW_NATIVE_PE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <execinfo.h>
#include <sys/mman.h>

/* ------------------------------------------------------------------ pread / pwrite */
static ssize_t rw_at(int fd, void *buf, size_t n, int64_t off, int write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED o;
    memset(&o, 0, sizeof o);
    o.Offset = (DWORD)(uint64_t)off;
    o.OffsetHigh = (DWORD)((uint64_t)off >> 32);
    DWORD done = 0;
    BOOL ok = write ? WriteFile(h, buf, (DWORD)n, &done, &o) : ReadFile(h, buf, (DWORD)n, &done, &o);
    if (!ok) {
        if (!write && GetLastError() == ERROR_HANDLE_EOF) return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)done;
}
ssize_t albw_pe_pread(int fd, void *buf, size_t n, int64_t off) { return rw_at(fd, buf, n, off, 0); }
ssize_t albw_pe_pwrite(int fd, const void *buf, size_t n, int64_t off) { return rw_at(fd, (void *)buf, n, off, 1); }

/* ------------------------------------------------------------------ OpenGL: cdecl -> stdcall */
#undef SDL_GL_GetProcAddress
void *SDL_GL_GetProcAddress(const char *name);   /* SDL3.dll (SDL_FunctionPointer) */
static DWORD g_gl_tls_ret = TLS_OUT_OF_INDEXES, g_gl_tls_esp = TLS_OUT_OF_INDEXES;
static CRITICAL_SECTION g_gl_cs;
static INIT_ONCE g_gl_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK gl_init(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_gl_cs);
    g_gl_tls_ret = TlsAlloc();
    g_gl_tls_esp = TlsAlloc();
    return TRUE;
}
/* before SDL / the GL driver load: their DLLs take TLS indexes too, and only the first 64 live in
 * the TEB slots the thunks address directly */
__attribute__((constructor(103))) static void gl_tls_early(void) { InitOnceExecuteOnce(&g_gl_once, gl_init, NULL, NULL); }
/* pop the caller's return address into a TLS slot, remember esp, call the GL function (it pops
 * its own arguments), put esp back for the cdecl caller, push the return address back, return.
 * The TEB's TlsSlots[] (fs:0xE10) hold the two values: GL functions do not call back into us. */
static void *gl_thunk(void *target) {
    static uint8_t *page;
    static size_t used;
    EnterCriticalSection(&g_gl_cs);
    if (!page || used + 48 > 65536) {
        page = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        used = 0;
    }
    uint8_t *c = page ? page + used : NULL, *p = c;
    if (c) {
        uint32_t slot_ret = 0xE10 + 4 * g_gl_tls_ret, slot_esp = 0xE10 + 4 * g_gl_tls_esp;
        *p++ = 0x64; *p++ = 0x8F; *p++ = 0x05; memcpy(p, &slot_ret, 4); p += 4;   /* pop fs:[ret] */
        *p++ = 0x64; *p++ = 0x89; *p++ = 0x25; memcpy(p, &slot_esp, 4); p += 4;   /* mov fs:[esp_slot], esp */
        *p++ = 0xB8; memcpy(p, &target, 4); p += 4;                               /* mov eax, target */
        *p++ = 0xFF; *p++ = 0xD0;                                                 /* call eax */
        *p++ = 0x64; *p++ = 0x8B; *p++ = 0x25; memcpy(p, &slot_esp, 4); p += 4;   /* mov esp, fs:[esp_slot] */
        *p++ = 0x64; *p++ = 0xFF; *p++ = 0x35; memcpy(p, &slot_ret, 4); p += 4;   /* push fs:[ret] */
        *p++ = 0xC3;                                                              /* ret */
        used += 48;
    }
    LeaveCriticalSection(&g_gl_cs);
    return c;
}
void *albw_pe_GL_GetProcAddress(const char *name) {
    InitOnceExecuteOnce(&g_gl_once, gl_init, NULL, NULL);
    void *p = SDL_GL_GetProcAddress(name);
    if (!p) return NULL;
    if (g_gl_tls_ret >= 64 || g_gl_tls_esp >= 64) {   /* only the 64 TEB slots are reachable at fs:0xE10 */
        fprintf(stderr, "gl: no TLS slot for the stdcall thunks\n");
        abort();
    }
    return gl_thunk(p);
}

/* ------------------------------------------------------------------ fcntl (descriptor duplication only) */
int albw_pe_fcntl(int fd, int cmd, ...) {
    if (cmd == F_DUPFD_CLOEXEC || cmd == 0 /* F_DUPFD */) return _dup(fd);
    errno = EINVAL;
    return -1;
}

/* the decompiled sources that declare `extern void *stderr` themselves (built with -Dstderr=albw_pe_stderr) */
void *albw_pe_stderr;
__attribute__((constructor(102))) static void albw_pe_stderr_init(void) { albw_pe_stderr = stderr; }

/* ------------------------------------------------------------------ monotonic timed waits */
#undef pthread_cond_timedwait
int albw_pe_cond_timedwait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *dl) {
    struct timespec now_m, now_r, rt;
    clock_gettime(CLOCK_MONOTONIC, &now_m);
    clock_gettime(CLOCK_REALTIME, &now_r);
    int64_t rem = (int64_t)(dl->tv_sec - now_m.tv_sec) * 1000000000LL + (dl->tv_nsec - now_m.tv_nsec);
    if (rem < 0) rem = 0;
    int64_t t = (int64_t)now_r.tv_sec * 1000000000LL + now_r.tv_nsec + rem;
    rt.tv_sec = (time_t)(t / 1000000000LL);
    rt.tv_nsec = (long)(t % 1000000000LL);
    return pthread_cond_timedwait(cv, mu, &rt);
}

/* ------------------------------------------------------------------ rename over an existing file */
int albw_pe_rename(const char *from, const char *to) {
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
    errno = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
    return -1;
}

/* ------------------------------------------------------------------ fmemopen (read only) */
FILE *albw_pe_fmemopen(void *buf, size_t size, const char *mode) {
    if (!mode || mode[0] != 'r') { errno = EINVAL; return NULL; }
    FILE *f = tmpfile();
    if (!f) return NULL;
    if (size && fwrite(buf, 1, size, f) != size) { fclose(f); return NULL; }
    rewind(f);
    return f;
}

/* ------------------------------------------------------------------ execinfo */
int backtrace(void **buffer, int size) {
    if (size <= 0) return 0;
    return RtlCaptureStackBackTrace(1, (DWORD)(size > 62 ? 62 : size), buffer, NULL);
}
static void describe(void *pc, char *out, size_t n) {
    HMODULE m = NULL;
    char mod[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)pc, &m) && m) {
        GetModuleFileNameA(m, mod, sizeof mod);
        const char *b = strrchr(mod, '\\');
        snprintf(out, n, "%s+0x%lx [%p]", b ? b + 1 : mod, (unsigned long)((uintptr_t)pc - (uintptr_t)m), pc);
    } else {
        snprintf(out, n, "[%p]", pc);
    }
}
char **backtrace_symbols(void *const *buffer, int size) {
    char **out = calloc((size_t)size, sizeof *out + 160);
    if (!out) return NULL;
    char *txt = (char *)(out + size);
    for (int i = 0; i < size; i++) {
        out[i] = txt + 160 * i;
        describe(buffer[i], out[i], 160);
    }
    return out;
}
void backtrace_symbols_fd(void *const *buffer, int size, int fd) {
    char line[180];
    for (int i = 0; i < size; i++) {
        describe(buffer[i], line, sizeof line - 1);
        size_t l = strlen(line);
        line[l] = '\n';
        _write(fd, line, (unsigned)(l + 1));
    }
}

/* ------------------------------------------------------------------ anonymous mmap */
static DWORD win_prot(int prot) {
    if (prot & PROT_EXEC) return prot & PROT_WRITE ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (prot & PROT_WRITE) return PAGE_READWRITE;
    if (prot & PROT_READ) return PAGE_READONLY;
    return PAGE_NOACCESS;
}
void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)off;
    if (fd != -1 || !(flags & MAP_ANONYMOUS)) { errno = ENODEV; return MAP_FAILED; }
    void *want = (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) ? addr : NULL;
    DWORD type = prot == PROT_NONE ? MEM_RESERVE : MEM_RESERVE | MEM_COMMIT;
    void *p = VirtualAlloc(want, len, type, prot == PROT_NONE ? PAGE_NOACCESS : win_prot(prot));
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    return p;
}
int munmap(void *addr, size_t len) {
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery(addr, &mi, sizeof mi) && mi.AllocationBase == addr) return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
    return VirtualFree(addr, len, MEM_DECOMMIT) ? 0 : -1;
}
int mprotect(void *addr, size_t len, int prot) {
    if (prot == PROT_NONE) {
        DWORD old;
        return VirtualProtect(addr, len, PAGE_NOACCESS, &old) ? 0 : -1;
    }
    /* reserved-only pages (mmap PROT_NONE) are committed on their first mprotect */
    if (!VirtualAlloc(addr, len, MEM_COMMIT, win_prot(prot))) { errno = ENOMEM; return -1; }
    DWORD old;
    return VirtualProtect(addr, len, win_prot(prot), &old) ? 0 : -1;
}
#endif
