/* Low memory for the x86-64 low-4GB mode (native/64BIT.md).
 *
 * The decompiled game keeps addresses in 32-bit words (game objects, its data, Ghidra-derived C
 * with int-typed pointers). On x86-64 every address the game can see must therefore fit in 31
 * bits (below 2 GiB, so signed and unsigned int casts both give it back): the binary is linked
 * non-PIE at 0x400000, and all memory handed to the game (heaps, VRAM, thread stacks, the main
 * stack, the SDK TLS block) comes from here (MAP_32BIT: the first 2 GiB).
 * On i386 these are plain allocations: the 32-bit build's behaviour is unchanged. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#ifdef ALBW_NATIVE_PE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#if !defined(ALBW_NATIVE_PE)
#include <ucontext.h>
#endif
#include "runtime.h"

#if defined(__x86_64__)
#define LOW_FLAGS MAP_32BIT
#else
#define LOW_FLAGS 0
#endif

void *albw_low_map(size_t size, int prot, int extra_flags) {
#ifdef ALBW_NATIVE_PE
    (void)extra_flags;
    DWORD flags = MEM_RESERVE;
    DWORD page = PAGE_NOACCESS;
    if (prot) { flags |= MEM_COMMIT; page = PAGE_READWRITE; }
    return VirtualAlloc(NULL, size, flags, page);
#else
    void *p = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | LOW_FLAGS | extra_flags, -1, 0);
    if (p == MAP_FAILED) return NULL;
    albw_check_low(p, "albw_low_map");
    return p;
#endif
}

void albw_check_low(const void *p, const char *what) {
#if defined(__x86_64__)
    if ((uintptr_t)p >= 0x80000000u)
        runtime_fatal("%s: address %p is not below 2 GiB (low-4GB mode, native/64BIT.md)", what, p);
#else
    (void)p; (void)what;
#endif
}

/* A thread whose stack (and, with glibc, its static TLS and thread descriptor, which live in a
 * user-provided stack) is low memory. On i386: an ordinary thread with `stack_size`. */
int albw_thread_create_low(pthread_t *out, const pthread_attr_t *attr_in, void *(*fn)(void *), void *arg,
                           size_t stack_size) {
#if defined(__x86_64__)
    pthread_attr_t attr;
    if (attr_in) attr = *attr_in; else pthread_attr_init(&attr);
    size_t guard = 0x10000;
    uint8_t *m = albw_low_map(stack_size + guard, PROT_READ | PROT_WRITE, MAP_NORESERVE);
    if (!m) return ENOMEM;
    mprotect(m, guard, PROT_NONE);  /* stack overflow guard below the stack */
    pthread_attr_setstack(&attr, m + guard, stack_size);
    int r = pthread_create(out, &attr, fn, arg);
    if (!attr_in) pthread_attr_destroy(&attr);
    if (r) munmap(m, stack_size + guard);
    return r;  /* the stack of a detached thread stays mapped after it exits (few threads) */
#else
    pthread_attr_t attr;
    if (attr_in) attr = *attr_in; else pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    int r = pthread_create(out, &attr, fn, arg);
    if (!attr_in) pthread_attr_destroy(&attr);
    return r;
#endif
}

/* Run fn(arg) on the calling thread on the fixed main-thread stack (pmem.c slot 0: at the same
 * address in every run, for persistent save states; low memory, as x86-64 also needs). Same thread:
 * SDL / Qt keep their main-thread state. */
#if defined(ALBW_NATIVE_PE)
extern int albw_win_call_on_stack(void *top, int (*fn)(void *), void *arg);
int albw_run_on_low_stack(int (*fn)(void *), void *arg, size_t stack_size) {
    void *lo = NULL;
    uint8_t *top = pmem_stack_slot(0, &lo, NULL);
    if (!top) runtime_fatal("main stack: no fixed stack slot");
    (void)lo;
    (void)stack_size;
    return albw_win_call_on_stack(top, fn, arg);
}
#elif defined(__ANDROID__)
/* bionic has no getcontext / makecontext / swapcontext: a thread on the fixed stack instead, joined
 * here. SDL already runs SDL_main on a thread of its own on Android, so no main-thread state is lost. */
struct LowRun { int (*fn)(void *); void *arg; int result; };
static void *low_thread(void *p) { struct LowRun *r = p; r->result = r->fn(r->arg); return NULL; }
int albw_run_on_low_stack(int (*fn)(void *), void *arg, size_t stack_size) {
    void *lo = NULL;
    uint8_t *top = pmem_stack_slot(0, &lo, NULL);
    if (!top) runtime_fatal("main stack: no fixed stack slot");
    struct LowRun r = {fn, arg, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, lo, (size_t)(top - (uint8_t *)lo));
    pthread_t t;
    if (pthread_create(&t, &attr, low_thread, &r)) runtime_fatal("main stack: thread not created");
    pthread_attr_destroy(&attr);
    pthread_join(t, NULL);
    (void)stack_size;
    return r.result;
}
#else
static ucontext_t g_ret_ctx, g_low_ctx;
static int (*g_low_fn)(void *);
static void *g_low_arg;
static int g_low_result;
static void low_trampoline(void) { g_low_result = g_low_fn(g_low_arg); }

int albw_run_on_low_stack(int (*fn)(void *), void *arg, size_t stack_size) {
    void *lo = NULL;
    uint8_t *top = pmem_stack_slot(0, &lo, NULL);
    if (!top) runtime_fatal("main stack: no fixed stack slot");
    stack_size = (size_t)(top - (uint8_t *)lo);
    g_low_fn = fn;
    g_low_arg = arg;
    getcontext(&g_low_ctx);
    g_low_ctx.uc_stack.ss_sp = lo;
    g_low_ctx.uc_stack.ss_size = stack_size;
    g_low_ctx.uc_link = &g_ret_ctx;
    makecontext(&g_low_ctx, low_trampoline, 0);
    swapcontext(&g_ret_ctx, &g_low_ctx);
    return g_low_result;
}
#endif
