/* Android: start-up glue for the 32-bit ARM build (tools/link.sh ALBW_ARCH=android).
 *
 *   folders   everything lives in the app's external files folder (Android/data/<package>/files,
 *             reachable over USB / adb), else its internal one: HOME and the three XDG folders point
 *             there, so saves, settings, save states, texture packs and logs keep their Linux layout
 *             under it (.local/share/lorule, .config/lorule, ...).
 *   log       stderr / stdout go to logcat (tag "albw") and to albw.log in that folder.
 *   ROM       ALBW_ROM, else rom.3ds in that folder, else the file chosen in Android's file picker,
 *             copied once to rom.3ds (the game reads the ROM with pread, a content URI has no path).
 *   backtrace bionic declares backtrace() from API 33 only: an unwinder-based one (android_compat.h). */
#ifdef ALBW_ANDROID
#include <SDL3/SDL.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unwind.h>

static char g_base[1024];

/* ------------------------------------------------------------------ log */
static FILE *g_logfile;
static int g_pipe[2];

static void *log_thread(void *p) {
    (void)p;
    char buf[2048];
    size_t have = 0;
    for (;;) {
        ssize_t n = read(g_pipe[0], buf + have, sizeof buf - 1 - have);
        if (n <= 0) break;
        have += (size_t)n;
        if (g_logfile) { fwrite(buf + have - n, 1, (size_t)n, g_logfile); fflush(g_logfile); }
        char *start = buf, *nl;
        buf[have] = 0;
        while ((nl = memchr(start, '\n', have - (size_t)(start - buf)))) {
            *nl = 0;
            __android_log_write(ANDROID_LOG_INFO, "albw", start);
            start = nl + 1;
        }
        have -= (size_t)(start - buf);
        memmove(buf, start, have);
        if (have == sizeof buf - 1) { buf[have] = 0; __android_log_write(ANDROID_LOG_INFO, "albw", buf); have = 0; }
    }
    return NULL;
}

static void log_to_logcat(void) {
    char path[1100];
    snprintf(path, sizeof path, "%s/albw.log", g_base);
    g_logfile = fopen(path, "w");
    if (pipe(g_pipe)) return;
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    dup2(g_pipe[1], 1);
    dup2(g_pipe[1], 2);
    pthread_t t;
    pthread_create(&t, NULL, log_thread, NULL);
    pthread_detach(t);
}

/* ------------------------------------------------------------------ ROM */
static int file_ok(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0x4000;
}

static SDL_AtomicInt g_picked;   /* 0 waiting, 1 chosen, 2 cancelled */
static char g_pick[2048];

static void SDLCALL picked(void *ud, const char *const *files, int filter) {
    (void)ud; (void)filter;
    if (files && files[0]) { snprintf(g_pick, sizeof g_pick, "%s", files[0]); SDL_SetAtomicInt(&g_picked, 1); }
    else SDL_SetAtomicInt(&g_picked, 2);
}

static int copy_rom(const char *from, const char *to) {
    SDL_IOStream *in = SDL_IOFromFile(from, "rb");
    if (!in) { fprintf(stderr, "android: cannot open %s: %s\n", from, SDL_GetError()); return -1; }
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.part", to);
    FILE *out = fopen(tmp, "wb");
    if (!out) { SDL_CloseIO(in); fprintf(stderr, "android: cannot write %s (%s)\n", tmp, strerror(errno)); return -1; }
    static char buf[1 << 20];
    size_t n, total = 0;
    while ((n = SDL_ReadIO(in, buf, sizeof buf)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { n = 0; total = 0; break; }
        total += n;
        if ((total & ((64u << 20) - 1)) < n) fprintf(stderr, "android: copying the ROM: %zu MiB\n", total >> 20);
    }
    SDL_CloseIO(in);
    if (fclose(out) || total == 0) { unlink(tmp); return -1; }
    if (rename(tmp, to)) { unlink(tmp); return -1; }
    fprintf(stderr, "android: ROM copied (%zu MiB) to %s\n", total >> 20, to);
    return 0;
}

static void choose_rom(void) {
    if (getenv("ALBW_ROM") && *getenv("ALBW_ROM")) return;
    static char rom[1100];
    snprintf(rom, sizeof rom, "%s/rom.3ds", g_base);
    while (!file_ok(rom)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "A Link Between Worlds",
                                 "Choose your decrypted game file (.3ds / .cci / .cxi). It is copied into the app's "
                                 "folder once; this takes a minute.", NULL);
        static const SDL_DialogFileFilter filters[] = {{"3DS game", "3ds;cci;cxi"}, {"All files", "*"}};
        SDL_SetAtomicInt(&g_picked, 0);
        SDL_ShowOpenFileDialog(picked, NULL, NULL, filters, 2, NULL, false);
        while (SDL_GetAtomicInt(&g_picked) == 0) {
            SDL_PumpEvents();
            SDL_Delay(50);
        }
        if (SDL_GetAtomicInt(&g_picked) == 2) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "A Link Between Worlds", "The game needs its ROM to start.", NULL);
            exit(1);
        }
        if (copy_rom(g_pick, rom))
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "A Link Between Worlds", "That file could not be copied.", NULL);
    }
    setenv("ALBW_ROM", rom, 1);
}

/* ------------------------------------------------------------------ start-up */
void albw_android_setup(void) {
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");   /* Back opens / closes the menu instead of leaving */   /* fingers go to the on-screen controls (platform/vpad.c) */
    SDL_Init(SDL_INIT_VIDEO);   /* message boxes and the file picker (plat_init's SDL_Init adds to it) */
    const char *ext = SDL_GetAndroidExternalStoragePath();
    const char *in = SDL_GetAndroidInternalStoragePath();
    snprintf(g_base, sizeof g_base, "%s", ext && *ext ? ext : in ? in : ".");
    mkdir(g_base, 0755);
    log_to_logcat();
    {   /* env.txt in the data folder: KEY=VALUE lines set before anything reads them (debug switches) */
        char ep[1100], line[1024];
        snprintf(ep, sizeof ep, "%s/env.txt", g_base);
        FILE *ef = fopen(ep, "r");
        while (ef && fgets(line, sizeof line, ef)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (line[0] == '#' || !eq) continue;
            *eq = 0;
            setenv(line, eq + 1, 1);
            fprintf(stderr, "android: env %s=%s\n", line, eq + 1);
        }
        if (ef) fclose(ef);
    }
    char d[1200];
    static const char *const sub[3][2] = {{"XDG_DATA_HOME", ".local/share"}, {"XDG_CONFIG_HOME", ".config"},
                                          {"XDG_STATE_HOME", ".local/state"}};
    setenv("HOME", g_base, 1);
    snprintf(d, sizeof d, "%s/.local", g_base);
    mkdir(d, 0755);
    for (int i = 0; i < 3; i++) {
        snprintf(d, sizeof d, "%s/%s", g_base, sub[i][1]);
        mkdir(d, 0755);
        setenv(sub[i][0], d, 1);
        snprintf(d, sizeof d, "%s/%s/lorule", g_base, sub[i][1]);   /* the files written there assume it exists */
        mkdir(d, 0755);
    }
    if (chdir(g_base)) { /* relative paths then resolve against / (read-only): logged below */ }
    fprintf(stderr, "android: data folder %s\n", g_base);
    choose_rom();
}

/* ------------------------------------------------------------------ backtrace */
struct BtState { void **buf; int n, max; };
static _Unwind_Reason_Code bt_step(struct _Unwind_Context *ctx, void *p) {
    struct BtState *s = p;
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc) {
        if (s->n >= s->max) return _URC_END_OF_STACK;
        s->buf[s->n++] = (void *)pc;
    }
    return _URC_NO_REASON;
}

int albw_backtrace(void **buf, int size) {
    struct BtState s = {buf, 0, size};
    _Unwind_Backtrace(bt_step, &s);
    return s.n;
}

void albw_backtrace_symbols_fd(void *const *buf, int size, int fd) {
    for (int i = 0; i < size; i++) {
        Dl_info di;
        if (dladdr(buf[i], &di) && di.dli_sname)
            dprintf(fd, "%s(%s+%#lx) [%p]\n", di.dli_fname ? di.dli_fname : "?", di.dli_sname,
                    (unsigned long)((char *)buf[i] - (char *)di.dli_saddr), buf[i]);
        else
            dprintf(fd, "%s [%p]\n", di.dli_fname ? di.dli_fname : "?", buf[i]);
    }
}
#endif

#ifdef ALBW_ANDROID
/* bcmp: built with the generic ARM Linux triple (hard-float), the compiler turns memcmp() == 0 into
 * bcmp(), which glibc has and bionic does not. A plain loop (a memcmp call here could become bcmp). */
int bcmp(const void *a, const void *b, size_t n) {
    const volatile unsigned char *p = a, *q = b;
    for (size_t i = 0; i < n; i++)
        if (p[i] != q[i]) return 1;
    return 0;
}
#endif

#ifdef ALBW_ANDROID
/* The stack-protector guard of the game library. Bionic's is random per process and shared with the
 * system's own threads; a save state's frames carry the saving run's value, which a load installs
 * (runtime/ss_ctx.c albw_canary_set). Defined here, the library's code checks against this one only
 * (-Bsymbolic), and changing it leaves Java and system threads alone. */
uintptr_t __stack_chk_guard = 0x2f6a91c3u;
#endif
