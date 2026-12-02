/* Fatal errors with a native backtrace (symbol names come from the func_<ADDR> exports). */
#include <execinfo.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "runtime.h"

#ifdef ALBW_NATIVE_PE
void albw_crash_fatal(const char *msg);   /* crash.c: the crash report (log, clipboard, dialog) */
#endif

void runtime_fatal(const char *fmt, ...) {
    va_list ap;
#ifdef ALBW_NATIVE_PE
    {
        char msg[512];
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        albw_crash_fatal(msg);
        abort();
    }
#endif
    va_start(ap, fmt);
    fputs("FATAL: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    void *bt[32];
    int n = backtrace(bt, 32);
    backtrace_symbols_fd(bt, n, 2);
    abort();
}

/* A function of the game's code that the decompilation has no source for, reached through a
 * pointer in the game data (a vtable slot of the USA build that no decompiled function covers:
 * tools/gen_data.py points such slots here instead of at the raw 3DS address). */
void albw_missing_fn(void) {
    runtime_fatal("a game function with no native implementation was called (USA-only code; called from %p, "
                  "see build/data/missing_functions.txt)", __builtin_return_address(0));
}
