/* Crash reporting: SIGSEGV / SIGBUS / SIGILL / SIGFPE / SIGABRT print what a bug report needs
 * (signal, fault address, faulting instruction, presented frame number, symbolized backtrace:
 * the game functions keep their func_<USA ADDR> names through -rdynamic) to stderr and append
 * it to a crash log, then the default action runs (core dump / exit status unchanged, so gdb,
 * coredumpctl and the test scripts see the crash as before).
 *   log file: $ALBW_CRASH_LOG, else $XDG_STATE_HOME/lorule/crash.log, else
 *             ~/.local/state/lorule/crash.log (directory created at install)
 *   ALBW_CRASH_HANDLER=0 leaves the signals alone.
 * Runs on an alternate signal stack, so a stack overflow is reported too. Only async-signal-safe
 * calls in the handler (write/open/close, backtrace pre-warmed at install so it does not load
 * libgcc from inside the handler). */
#define _GNU_SOURCE
#ifdef ALBW_NATIVE_PE
/* Windows PE build: an unhandled-exception filter (and runtime_fatal, through albw_crash_fatal) writes
 * a report for a bug report: what happened, the frame, the game registers, and the call chain named
 * from the linker map next to the program (lorule.exe.map: f_XXXXXXXX = the game function at USA
 * address XXXXXXXX). The report goes to stderr, is appended to the crash log (config\state\lorule\
 * crash.log in the game folder), copied to the clipboard, and a dialog says so (not in headless test
 * runs: ALBW_ROUTE / ALBW_SHOT set, or ALBW_CRASH_DIALOG=0). ALBW_CRASH_HANDLER=0 leaves it alone. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <execinfo.h>
#include "runtime.h"

extern long g_plat_frames; /* native/platform/platform.c */
static char g_log_path[512];
uintptr_t albw_code_lo, albw_code_hi;
void albw_code_range_init(void);
__attribute__((weak)) const uint32_t *albw_recomp_regs(void) { return 0; }   /* the recompiled game */
__attribute__((weak)) uint32_t albw_recomp_entry(void) { return 0; }

static char g_rep[24 * 1024];
static size_t g_rep_n;
static void rp(const char *fmt, ...) {
    if (g_rep_n >= sizeof g_rep - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(g_rep + g_rep_n, sizeof g_rep - g_rep_n, fmt, ap);
    va_end(ap);
    if (k > 0) g_rep_n += (size_t)k < sizeof g_rep - g_rep_n ? (size_t)k : sizeof g_rep - 1 - g_rep_n;
}

/* --- names from the linker map: symbol lines "<rva> 00000000 0 <symbol>" */
#define MAX_ADDR 40
static uintptr_t g_addr[MAX_ADDR];
static int g_naddr;
static uintptr_t g_sym_at[MAX_ADDR];
static char g_sym[MAX_ADDR][48];
static int symbolize(void) {
    char path[MAX_PATH + 8];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    strcpy(path + n, ".map");
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    static char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long rva, size;
        int align;
        char name[256], extra[8];
        if (sscanf(line, "%8lx %8lx %d %255s %7s", &rva, &size, &align, name, extra) != 4 || align != 0 || size != 0)
            continue;
        if (!strncmp(name, ".weak.", 6)) continue;
        uintptr_t at = base + rva;
        for (int i = 0; i < g_naddr; i++)
            if (at <= g_addr[i] && at >= g_sym_at[i]) {
                g_sym_at[i] = at;
                snprintf(g_sym[i], sizeof g_sym[i], "%s", name[0] == '_' ? name + 1 : name);
            }
    }
    fclose(f);
    return 1;
}
static void add_addr(uintptr_t v) {
    if (g_naddr < MAX_ADDR && (!g_naddr || g_addr[g_naddr - 1] != v)) g_addr[g_naddr++] = v;
}
static void put_addr(int i) {
    const char *s = g_sym[i];
    rp("  %08lx  ", (unsigned long)g_addr[i]);
    if (!s[0]) { rp("?\n"); return; }
    rp("%s+0x%lx", s, (unsigned long)(g_addr[i] - g_sym_at[i]));
    const char *hex = !strncmp(s, "f_", 2) ? s + 2 : !strncmp(s, "func_", 5) ? s + 5 : 0;
    if (hex && strlen(hex) == 8) rp("   (game function %s)", hex);
    rp("\n");
}

static void report_body(const char *what, CONTEXT *c) {
    time_t now = time(0);
    char ts[32] = "";
    struct tm *tm = localtime(&now);
    if (tm) strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", tm);
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    const char *ver = getenv("ALBW_VERSION");
    rp("\n=== Lorule crash report  %s  (build %08lx%s%s)\n", ts, (unsigned long)nt->FileHeader.TimeDateStamp,
       ver && *ver ? ", " : "", ver && *ver ? ver : "");
    rp("%s\nframe %ld\n", what, g_plat_frames);
    const uint32_t *g = albw_recomp_regs();
    if (g) {
        static const char *nm[16] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
                                     "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc*"};
        rp("game registers as last stored (entered from C at %08X):\n", albw_recomp_entry());
        for (int i = 0; i < 16; i++) rp("  %-3s %08X%s", nm[i], g[i], i % 4 == 3 ? "\n" : "");
    }
    g_naddr = 0;
    memset(g_sym_at, 0, sizeof g_sym_at);
    memset(g_sym, 0, sizeof g_sym);
#if defined(__i386__)
    if (c) {
        rp("eip %08lx esp %08lx ebp %08lx eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx\n",
           c->Eip, c->Esp, c->Ebp, c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi);
        add_addr(c->Eip);
        /* return addresses found on the stack (the game code keeps no frame pointers): the likely call
         * chain, innermost first, with some stale entries */
        uint32_t *sp = (uint32_t *)(uintptr_t)c->Esp;
        for (int i = 0; i < 4096 && g_naddr < MAX_ADDR; i++) {
            if (i == 0 || ((uintptr_t)(sp + i) & 0xFFF) == 0) {
                MEMORY_BASIC_INFORMATION mi;
                if (!VirtualQuery(sp + i, &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
            }
            uintptr_t v = sp[i];
            if (v >= albw_code_lo && v < albw_code_hi) add_addr(v);
        }
    }
#else
    (void)c;
#endif
    int named = g_naddr && symbolize();
    rp("call chain (innermost first)%s:\n", named ? "" : "; no lorule.exe.map next to the program, addresses only");
    for (int i = 0; i < g_naddr; i++) put_addr(i);
    rp("=== end of crash report\n");
}

static void deliver(void) {
    fwrite(g_rep, 1, g_rep_n, stderr);
    fflush(stderr);
    if (g_log_path[0]) {
        FILE *f = fopen(g_log_path, "a");
        if (f) { fwrite(g_rep, 1, g_rep_n, f); fclose(f); }
    }
    int copied = 0;
    if (OpenClipboard(NULL)) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, g_rep_n + 1);
        char *p = h ? (char *)GlobalLock(h) : 0;
        if (p) {
            memcpy(p, g_rep, g_rep_n);
            p[g_rep_n] = 0;
            GlobalUnlock(h);
            EmptyClipboard();
            copied = SetClipboardData(CF_TEXT, h) != NULL;
            if (!copied) GlobalFree(h);
        }
        CloseClipboard();
    }
    const char *d = getenv("ALBW_CRASH_DIALOG");
    if ((d && !strcmp(d, "0")) || getenv("ALBW_ROUTE") || getenv("ALBW_SHOT")) return;
    char msg[1024];
    snprintf(msg, sizeof msg, "Lorule crashed.\n\nThe crash report %sis saved in:\n%s\n\nPaste it into a bug report.",
             copied ? "was copied to the clipboard and " : "", g_log_path[0] ? g_log_path : "(no log file)");
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (fg && pid == GetCurrentProcessId()) ShowWindow(fg, SW_MINIMIZE);   /* out of the way of a fullscreen game */
    MessageBoxA(NULL, msg, "Lorule", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep) {
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    char what[256];
    int k = snprintf(what, sizeof what, "exception 0x%08lX at %p", er->ExceptionCode, er->ExceptionAddress);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 && k > 0)
        snprintf(what + k, sizeof what - k, ": %s address %p", er->ExceptionInformation[0] == 1 ? "write to" :
                 er->ExceptionInformation[0] == 8 ? "execute at" : "read from", (void *)er->ExceptionInformation[1]);
    g_rep_n = 0;
    report_body(what, ep->ContextRecord);
    deliver();
    return EXCEPTION_CONTINUE_SEARCH;
}

/* runtime_fatal (fatal.c): a stop the game code ran into (e.g. a jump to an address with no function) */
void albw_crash_fatal(const char *msg) {
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return;
    CONTEXT c;
    memset(&c, 0, sizeof c);
    RtlCaptureContext(&c);
    char what[600];
    snprintf(what, sizeof what, "FATAL: %s", msg);
    g_rep_n = 0;
    report_body(what, &c);
    deliver();
}

void runtime_install_crash_handler(void) {
    const char *off = getenv("ALBW_CRASH_HANDLER");
    if (off && !strcmp(off, "0")) return;
    const char *p = getenv("ALBW_CRASH_LOG"), *st = getenv("XDG_STATE_HOME"), *la = getenv("LOCALAPPDATA");
    if (p && *p) snprintf(g_log_path, sizeof g_log_path, "%s", p);
    else if (st && *st) snprintf(g_log_path, sizeof g_log_path, "%s/lorule/crash.log", st);
    else if (la && *la) snprintf(g_log_path, sizeof g_log_path, "%s/lorule/crash.log", la);
    if (g_log_path[0]) {
        char d[512];
        snprintf(d, sizeof d, "%s", g_log_path);
        for (char *q = d + 1; *q; q++)
            if (*q == '/' || *q == 0x5C) { char k = *q; *q = 0; CreateDirectoryA(d, NULL); *q = k; }
    }
    if (!albw_code_hi) albw_code_range_init();
    SetUnhandledExceptionFilter(on_crash);
}

/* the executable's code sections (robust_pmf.h), from the PE headers of the running image */
void albw_code_range_init(void) {
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    albw_code_lo = albw_code_hi = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uintptr_t lo = (uintptr_t)base + s->VirtualAddress, hi = lo + s->Misc.VirtualSize;
        if (!albw_code_hi || lo < albw_code_lo) albw_code_lo = lo;
        if (hi > albw_code_hi) albw_code_hi = hi;
    }
    if (!albw_code_hi) { albw_code_lo = 0; albw_code_hi = UINTPTR_MAX; }
}
#else /* Linux / Android */
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#include "runtime.h"

extern long g_plat_frames; /* native/platform/platform.c */

static char g_log_path[512];
static char g_altstack[64 * 1024];

/* --- async-signal-safe formatting */
static void put(int fd, const char *s) {
    size_t n = strlen(s);
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; return; }
        s += w; n -= (size_t)w;
    }
}
static void put_hex(int fd, uintptr_t v) {
    char b[2 + 2 * sizeof v + 1];
    int i = (int)sizeof b - 1;
    b[i] = 0;
    do { b[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
    b[--i] = 'x'; b[--i] = '0';
    put(fd, b + i);
}
static void put_dec(int fd, long v) {
    char b[24];
    int i = (int)sizeof b - 1;
    b[i] = 0;
    unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u && i > 1);
    if (v < 0) b[--i] = '-';
    put(fd, b + i);
}

static const char *sig_name(int s) {
    switch (s) {
    case SIGSEGV: return "SIGSEGV (invalid memory access)";
    case SIGBUS: return "SIGBUS (bus error)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    case SIGABRT: return "SIGABRT (abort)";
    default: return "signal";
    }
}

static void report(int fd, int sig, siginfo_t *si, void *uc_v) {
    put(fd, "\n==== ALBW crash: ");
    put(fd, sig_name(sig));
    put(fd, "\n  fault address ");
    put_hex(fd, (uintptr_t)(si ? si->si_addr : 0));
    uintptr_t pc = 0;
#if defined(__i386__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_EIP];
#elif defined(__x86_64__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_RIP];
#elif defined(__arm__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.arm_pc;
#endif
    put(fd, "  pc ");
    put_hex(fd, pc);
    put(fd, "  frame ");
    put_dec(fd, g_plat_frames);
    put(fd, "\n  backtrace (innermost first; func_XXXXXXXX = USA game address):\n");
    if (pc < 0x10000) {
        /* a call through a bad pointer (pc in the low pages): the unwinder faults on such a
         * frame (lamp / bush crash, BOOT_LOG 160t: no report at all). The caller's return
         * address is on top of the stack. */
        uintptr_t sp = 0;
#if defined(__i386__)
        if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_ESP];
#elif defined(__x86_64__)
        if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_RSP];
#endif
        (void)sp;
        put(fd, "  jumped to a bad address; called from:\n  ");
#if defined(__arm__)
        /* ARM: the return address is in lr, not on the stack */
        if (uc_v) {
            void *ra = (void *)((ucontext_t *)uc_v)->uc_mcontext.arm_lr;
            backtrace_symbols_fd(&ra, 1, fd);
        }
#else
        if (sp) {
            void *ra = *(void **)sp;
            backtrace_symbols_fd(&ra, 1, fd);
        }
#endif
        put(fd, "==== end of crash report\n");
        return;
    }
    void *bt[48];
    int n = backtrace(bt, 48);
    if (pc) {
        void *p = (void *)pc;
        put(fd, "  [pc] ");
        backtrace_symbols_fd(&p, 1, fd);
    }
    backtrace_symbols_fd(bt, n, fd);
    put(fd, "  (unnamed ./albw() [0x...] frames: addr2line -f -e build/albw <addresses>)\n");
    put(fd, "==== end of crash report\n");
}

/* the path as runtime_install_crash_handler made it: absolute, printable, ending in ".log". A save
 * state loaded from another build can leave other bytes here (its data is written at the old
 * addresses before it is moved); a report then must not create a file with a garbage name (Android:
 * hundreds of them, one over 1 GB, in the app's folder) */
static int log_path_ok(void) {
    size_t n = 0;
    if (g_log_path[0] != '/') return 0;
    while (n < sizeof g_log_path && g_log_path[n]) {
        if (g_log_path[n] < 0x20 || g_log_path[n] > 0x7e) return 0;
        n++;
    }
    return n < sizeof g_log_path && n > 4 && !memcmp(g_log_path + n - 4, ".log", 4);
}

static void on_crash(int sig, siginfo_t *si, void *uc) {
    int saved = errno;
    int log_ok = log_path_ok();
    /* the log file first: if writing the report faults again, the file still has it */
    if (log_ok) {
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            report(fd, sig, si, uc);
            close(fd);
        }
    }
    report(2, sig, si, uc);
    if (log_ok) {
        put(2, "crash report appended to ");
        put(2, g_log_path);
        put(2, "\n");
    }
    errno = saved;
    /* SA_RESETHAND restored the default action: re-raise for the core dump / exit status (a fault
     * would also repeat on return, but SIGABRT / raised signals would not) */
    raise(sig);
}

static void mkdir_p(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(path, 0755);
        *p = '/';
    }
}

void runtime_install_crash_handler(void) {
    const char *off = getenv("ALBW_CRASH_HANDLER");
    if (off && !strcmp(off, "0")) return;
    const char *p = getenv("ALBW_CRASH_LOG");
    if (p && *p) {
        snprintf(g_log_path, sizeof g_log_path, "%s", p);
    } else {
        const char *st = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
        if (st && *st) snprintf(g_log_path, sizeof g_log_path, "%s/lorule/crash.log", st);
        else if (home && *home) snprintf(g_log_path, sizeof g_log_path, "%s/.local/state/lorule/crash.log", home);
    }
    if (g_log_path[0]) mkdir_p(g_log_path);
    { void *warm[2]; (void)backtrace(warm, 2); } /* load libgcc's unwinder now, not in the handler */
    stack_t ss = {0};
    ss.ss_sp = g_altstack;
    ss.ss_size = sizeof g_altstack;
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
}

/* the executable's code segment (PT_LOAD with PF_X of the main program), for robust_pmf.h. Kept
 * here, outside what save states hold (BOOT_LOG 172): restored from a state of another build, the old
 * bounds rejected real functions and their delegate calls were skipped. */
#include <link.h>
uintptr_t albw_code_lo, albw_code_hi;
static int code_range_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size; (void)data;
    if (info->dlpi_name && info->dlpi_name[0])   /* the main program comes first, with no name */
        return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X)) {
            uintptr_t lo = info->dlpi_addr + ph->p_vaddr, hi = lo + ph->p_memsz;
            if (!albw_code_hi || lo < albw_code_lo) albw_code_lo = lo;
            if (hi > albw_code_hi) albw_code_hi = hi;
        }
    }
    return 1;
}
void albw_code_range_init(void) {
    dl_iterate_phdr(code_range_cb, 0);
    if (!albw_code_hi) { albw_code_lo = 0; albw_code_hi = UINTPTR_MAX; }   /* unknown: never reject */
}
#endif /* !ALBW_NATIVE_PE */
