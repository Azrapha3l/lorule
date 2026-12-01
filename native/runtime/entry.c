/* Native entry point: the same sequence as the game's own startup code (USA 0x00100000),
 *     runtime init x4 -> C++ static constructors -> initialiser table -> final init -> game main,
 * with the platform layer brought up first. SDK functions in this chain are replaced natively
 * (native/sdk/); everything else is the decompiled game code. */
#define _GNU_SOURCE
#ifdef ALBW_NATIVE_PE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <sys/stat.h>
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../platform/platform.h"
#include "runtime.h"
#ifdef ALBW_ANDROID
#include <SDL3/SDL_main.h>   /* main() becomes SDL_main, called by SDL's Java activity */
void albw_android_setup(void);   /* platform/android.c */
#endif

typedef void (*InitFn)(void);
extern const InitFn albw_ctors[];
extern const uint32_t albw_ctors_count;
extern const InitFn albw_inits[];
extern const uint32_t albw_inits_count;

/* startup chain, in the order the game calls it */
void func_00100024(void);
void func_00100E60(void);
void func_00100C18(void);
void func_00100C90(void);
void albw_fp_set_3ds_mode(void);   /* native/sdk/os.c */
void albw_sched_main_thread(void); /* native/sdk/os.c */

struct MainArgs { int argc; char **argv; };
static int game_main(void *p);

char **albw_argv;   /* for Esc > File > Reset game (platform.c: re-exec) */

const char *albw_exe_path(void) {
    static char path[4096];
    if (!path[0]) {
        const char *env = getenv("ALBW_EXE");
        if (env && *env) snprintf(path, sizeof path, "%s", env);
#ifdef ALBW_NATIVE_PE
        else {
            DWORD n = GetModuleFileNameA(NULL, path, (DWORD)sizeof path);
            path[n < sizeof path ? n : sizeof path - 1] = 0;
            for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
        }
#elif defined(ALBW_ANDROID)
        /* the game is libmain.so (extracted to the app's library folder: the manifest's
         * extractNativeLibs), not /proc/self/exe (app_process) */
        else {
            Dl_info di;
            if (dladdr((void *)albw_exe_path, &di) && di.dli_fname) snprintf(path, sizeof path, "%s", di.dli_fname);
        }
#else
        else {
            ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
            path[n > 0 ? n : 0] = 0;
        }
#endif
    }
    return path;
}

static int albw_mkdir(const char *path) {
#ifdef ALBW_NATIVE_PE
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

static void albw_setenv(const char *name, const char *value) {
#ifdef ALBW_NATIVE_PE
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* Portable mode (GitHub issue 6): keep saves, save states, settings, screenshots and logs in one
 * folder instead of ~/.local/share, ~/.config and ~/.local/state. The folder is
 *   ALBW_DATA_DIR=<folder>, or
 *   a folder named "lorule-data" (or the older "albw-data") next to the program (next to the AppImage file).
 * Every path in the port comes from XDG_DATA_HOME / XDG_CONFIG_HOME / XDG_STATE_HOME, so setting
 * those three (before anything reads them) moves everything. Runs in main, not game_main: game_main
 * is on the saved stack of every save state and must not change. */
/* A folder prepared by the launcher (tools/launcher.py): game/ (extracted game data, native/sdk/fs.c),
 * saves/ and config/ next to the program. In-game saves go to saves/, save states and texture packs
 * to saves/data, settings to config/, logs and the crash log to config/state. Returns 1 when used. */
static int albw_prepared_dirs(void) {
    char dir[4096], f[4300];
    snprintf(dir, sizeof dir, "%s", albw_exe_path());
    char *slash = strrchr(dir, '/');
    if (!slash) return 0;
    *slash = 0;
    struct stat st;
    snprintf(f, sizeof f, "%s/game/romfs.bin", dir);
    if (stat(f, &st) != 0) return 0;
    static char saves[4300], data[4400], cfg[4300], state[4400];
    snprintf(saves, sizeof saves, "%s/saves", dir);
    snprintf(data, sizeof data, "%s/data", saves);
    snprintf(cfg, sizeof cfg, "%s/config", dir);
    snprintf(state, sizeof state, "%s/state", cfg);
    albw_mkdir(saves); albw_mkdir(data); albw_mkdir(cfg); albw_mkdir(state);
    if (!getenv("ALBW_SAVE_DIR")) albw_setenv("ALBW_SAVE_DIR", saves);
    albw_setenv("XDG_DATA_HOME", data);
    albw_setenv("XDG_CONFIG_HOME", cfg);
    albw_setenv("XDG_STATE_HOME", state);
    return 1;
}

static void albw_portable_dirs(void) {
    char base[4096] = "";
    const char *env = getenv("ALBW_DATA_DIR");
    if (!(env && *env) && albw_prepared_dirs()) return;
    if (env && *env) {
        snprintf(base, sizeof base, "%s", env);
    } else {
        char prog[4096] = "";
        const char *appimage = getenv("APPIMAGE");   /* set by the AppImage runtime: the .AppImage file */
        if (appimage && *appimage) snprintf(prog, sizeof prog, "%s", appimage);
        else snprintf(prog, sizeof prog, "%s", albw_exe_path());
        char *slash = strrchr(prog, '/');
        if (!slash) return;
        *slash = 0;
        snprintf(base, sizeof base, "%s/lorule-data", prog);
        struct stat st;
        if (stat(base, &st) != 0 || !S_ISDIR(st.st_mode)) {
            snprintf(base, sizeof base, "%s/albw-data", prog);   /* the folder's earlier name */
            if (stat(base, &st) != 0 || !S_ISDIR(st.st_mode)) return;   /* no folder: normal locations */
        }
    }
    char d[4200];
    const char *sub[3][2] = {{"XDG_DATA_HOME", "share"}, {"XDG_CONFIG_HOME", "config"}, {"XDG_STATE_HOME", "state"}};
    albw_mkdir(base);
    for (int i = 0; i < 3; i++) {
        snprintf(d, sizeof d, "%s/%s", base, sub[i][1]);
        albw_mkdir(d);
        albw_setenv(sub[i][0], d);
    }
    /* the save folder is not an XDG path in fs.c ($HOME/.local/share/lorule/save): name it here, or the
     * saves stay outside the folder (an explicit ALBW_SAVE_DIR still wins) */
    if (!getenv("ALBW_SAVE_DIR")) {
        static char sd[4300];
        snprintf(sd, sizeof sd, "%s/share/lorule/save", base);
        albw_setenv("ALBW_SAVE_DIR", sd);
        struct stat sst;
        const char *home = getenv("HOME");
        char old[4300], oldsave[4400];
        snprintf(old, sizeof old, "%s/.local/share/lorule/save", home ? home : ".");
        snprintf(oldsave, sizeof oldsave, "%s/savedata", old);
        if (stat(sd, &sst) != 0 && stat(oldsave, &sst) == 0)
            fprintf(stderr, "portable: earlier saves exist in %s; copy the contents of that folder to %s to use them here\n", old, sd);
    }
    fprintf(stderr, "portable: saves, settings and logs in %s\n", base);
}

/* LORULE_<NAME> environment variables work for every ALBW_<NAME> one (the project's name; an ALBW_
 * name set as well wins). */
#ifdef ALBW_NATIVE_PE
#define LORULE_ENVIRON _environ
#else
extern char **environ;
#define LORULE_ENVIRON environ
#endif
static void lorule_env_aliases(void) {
    char *names[256];
    int n = 0;
    for (char **e = LORULE_ENVIRON; e && *e && n < 256; e++)
        if (!strncmp(*e, "LORULE_", 7)) names[n++] = strdup(*e);
    for (int i = 0; i < n; i++) {
        char *eq = strchr(names[i], '='), k[300];
        if (eq) {
            *eq = 0;
            snprintf(k, sizeof k, "ALBW_%s", names[i] + 7);
            if (!getenv(k)) albw_setenv(k, eq + 1);
        }
        free(names[i]);
    }
}

/* settings, saves and logs moved from <base>/albw-port to <base>/lorule: move an earlier folder once */
static void lorule_migrate_dir(const char *xdg_var, const char *home_sub) {
    const char *x = getenv(xdg_var), *h = getenv("HOME");
    char base[4096], from[4200], to[4200];
    struct stat st;
    if (x && *x) snprintf(base, sizeof base, "%s", x);
    else if (h && *h) snprintf(base, sizeof base, "%s/%s", h, home_sub);
    else return;
    snprintf(from, sizeof from, "%s/albw-port", base);
    snprintf(to, sizeof to, "%s/lorule", base);
    if (stat(to, &st) == 0 || stat(from, &st) != 0) return;
    if (rename(from, to) == 0) fprintf(stderr, "moved %s to %s\n", from, to);
    else fprintf(stderr, "could not move %s to %s: keep using it by renaming it yourself\n", from, to);
}

int main(int argc, char **argv) {
    albw_argv = argv;
    lorule_env_aliases();
#ifdef ALBW_ANDROID
    albw_android_setup();   /* data folder, log, ROM (instead of portable mode) */
    (void)albw_portable_dirs;
#else
    albw_portable_dirs();
#endif
    lorule_migrate_dir("XDG_CONFIG_HOME", ".config");
    lorule_migrate_dir("XDG_DATA_HOME", ".local/share");
    lorule_migrate_dir("XDG_STATE_HOME", ".local/state");
    /* x86-64 low-4GB mode: the game runs on a low stack (game code keeps stack addresses in
     * 32-bit words), same thread; on i386 game_main is called directly (runtime/lowmem.c) */
    struct MainArgs a = {argc, argv};
    pmem_init();   /* fixed-address areas before anything else maps memory (save states) */
    return albw_run_on_low_stack(game_main, &a, 16u << 20);
}

void albw_ss_set_main_base(uintptr_t base);   /* savestate.c */

static int game_main(void *p) {
    /* the saved part of the main thread's stack ends here (frames above: the ucontext start) */
    albw_ss_set_main_base((uintptr_t)__builtin_frame_address(0));
    int argc = ((struct MainArgs *)p)->argc;
    char **argv = ((struct MainArgs *)p)->argv;
    runtime_install_crash_handler();
    prof_init();
    PlatConfig cfg = {2, 0, 1};   /* render_scale 0: layout.cfg (Esc menu) decides */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--scale") && i + 1 < argc) cfg.scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--render-scale") && i + 1 < argc) cfg.render_scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-vsync")) cfg.vsync = 0;
    }
    if (plat_init("Lorule - A Link Between Worlds", &cfg)) return 1;
    /* the game's main thread runs with the same VFP mode as its other threads (FZ: the kernel's
     * initial FPSCR is not in the game code; 00106314 sets 0x03000000 on every thread it
     * creates). After plat_init: host libraries (SDL, GL drivers) keep their IEEE mode at init. */
    albw_fp_set_3ds_mode();
    /* this is the game's main thread: it owns the app core from here on (native/sdk/os.md,
     * "App-core scheduling"; ALBW_SCHED=parallel turns the model off) */
#if defined(ALBW_WINDOWS) || defined(ALBW_ANDROID)
    { void albw_os_pin_main_tls(void); albw_os_pin_main_tls(); }   /* native/sdk/os.c: before they are used */
#endif
    albw_sched_main_thread();

    fprintf(stderr, "startup: runtime init\n");
    func_00100024();  /* zero .bss (decompiled, harmless) */
    /* 00100BC4 / 00100D84: armcc C-library start-up (per-thread library state, stdio). On Linux,
     * libc did all of this before main(); the native replacement is to not run the 3DS version. */
    /* 00100E60: nn startup (nninitStartUp): SetHeapSize(0x60000) (native, sdk/memory.c) and the
     * nn allocator on a 0x40000 MemoryBlock (00100E78). The framework bootstrap 00100F68 puts
     * sead's RootHeapMemory right after it (albw_os_heap_address() + 0x40000). */
    func_00100E60();
    fprintf(stderr, "startup: %u static constructors\n", albw_ctors_count);
    int verbose = getenv("ALBW_TRACE_CTORS") != NULL;
    for (uint32_t i = 0; i < albw_ctors_count; i++) {
        if (verbose || (i & 63) == 0) {
#ifdef ALBW_NATIVE_PE
            const char *name = "?";  /* PE symbol lookup is supplied by the Windows crash reporter later. */
#else
            Dl_info di;
            const char *name = dladdr((void *)albw_ctors[i], &di) && di.dli_sname ? di.dli_sname : "?";
#endif
            fprintf(stderr, "ctor %u/%u %s\n", i, albw_ctors_count, name);
        }
        albw_ctors[i]();
    }
    for (uint32_t i = 0; i < albw_inits_count; i++) albw_inits[i]();
    fprintf(stderr, "startup: game main\n");
    func_00100C18();
    func_00100C90();
    fprintf(stderr, "game returned\n");
    plat_shutdown();
    /* exit here, not through the ucontext start frames above (after a state load this stack's
     * lower frames came from the saving run) */
    exit(0);
}
