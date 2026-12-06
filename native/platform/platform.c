/* SDL3 + OpenGL 3.3 platform layer. */
#include "platform.h"
/* native/sdk/os.c (app-core scheduler) in the game build; weak no-ops here so the platform layer
 * also links on its own (asset viewer, Qt frontend, tests) */
__attribute__((weak)) void albw_sched_block_begin(void) {}
__attribute__((weak)) void albw_sched_block_end(void) {}
/* the same for the renderer (native/render/render.c: internal resolution) and the profiler
 * (native/runtime/prof.c), which builds without them (asset viewer, render tests) lack */
#include "../render/render.h"
__attribute__((weak)) int render_ready(void) { return 0; }
__attribute__((weak)) int render_get_scale(void) { return 1; }
__attribute__((weak)) void render_set_scale(int scale) { (void)scale; }
__attribute__((weak)) void render_set_tex_upscale(int s) { (void)s; }
__attribute__((weak)) void render_set_widescreen(int rows) { (void)rows; }
__attribute__((weak)) void prof_frame(void) {}
#include <SDL3/SDL.h>
#include <stdio.h>
#include <time.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>

/* Screen layout engine (presets, custom layout, touch mapping), shared with the Qt frontend.
 * Compiled into this translation unit so the build scripts that compile platform.c alone
 * (tools/link.sh, native/assets/build.sh, native/render/test/build.sh) need no change.
 * A build that compiles layout.c separately defines PLAT_LAYOUT_SEPARATE. */
#ifndef PLAT_LAYOUT_SEPARATE
#include "layout.c"
#else
#include "layout.h"
#endif
#include "drmlease.h"   /* the bottom screen on a leased panel (Armada Game Mode on the AYN Thor) */

/* Keyboard + game controller input (input.h), compiled in the same way as layout.c; a build
 * that compiles input.c separately defines PLAT_INPUT_SEPARATE. */
#ifndef PLAT_INPUT_SEPARATE
#include "input.c"
#else
#include "input.h"
#endif

#define GL_DEFINE(ret, name, args) ret (GLPCS *name) args;
GL_FUNCS(GL_DEFINE)
#undef GL_DEFINE

int gl_load(void *(*get_proc)(const char *)) {
    int missing = 0;
#define GL_LOAD(ret, name, args) \
    name = (ret(GLPCS *) args)get_proc(#name); \
    if (!name) { fprintf(stderr, "GL: missing %s\n", #name); missing++; }
    GL_FUNCS(GL_LOAD)
#undef GL_LOAD
    return missing;
}

/* KHR_debug (core in 4.3, extension on most 3.3 drivers): optional, never required */
typedef void (*GLDebugProc)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
static void debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar *msg,
                     const void *user) {
    if (severity == 0x826B) return;  /* GL_DEBUG_SEVERITY_NOTIFICATION */
    fprintf(stderr, "GL debug [type %#x sev %#x]: %s\n", type, severity, msg);
}

void gl_enable_debug(void *(*get_proc)(const char *)) {
    void (*cb)(GLDebugProc, const void *) = (void (*)(GLDebugProc, const void *))get_proc("glDebugMessageCallback");
    if (!cb) {
        fprintf(stderr, "GL: KHR_debug not available, ALBW_GL_DEBUG ignored\n");
        return;
    }
    glEnable(0x92E0);  /* GL_DEBUG_OUTPUT */
    glEnable(0x8242);  /* GL_DEBUG_OUTPUT_SYNCHRONOUS */
    cb(debug_cb, NULL);
    fprintf(stderr, "GL: debug output enabled\n");
}

int g_gl_es;

/* "#version 330 core" -> ES 3.20 with default precisions (ES has none for these in a fragment shader) */
static const char *es_source(const char *src, char **owned) {
    static const char V[] = "#version 330 core\n";
    static const char ES[] = "#version 320 es\n"
        "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\nprecision highp samplerCube;\n"
        "precision highp usampler2D;\nprecision highp isampler2D;\nprecision highp sampler2DArray;\n"
        "precision highp sampler3D;\nprecision highp sampler2DShadow;\n";
    *owned = NULL;
    if (!g_gl_es || strncmp(src, V, sizeof V - 1)) return src;
    size_t n = strlen(src) - (sizeof V - 1);
    char *o = malloc(sizeof ES + n);
    if (!o) return src;
    memcpy(o, ES, sizeof ES - 1);
    memcpy(o + sizeof ES - 1, src + sizeof V - 1, n + 1);
    return *owned = o;
}

static GLuint shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    char *owned;
    src = es_source(src, &owned);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "shader compile failed:\n%s\n", log);
        if (g_gl_es) fprintf(stderr, "source:\n%s\n", src);
        abort();
    }
    free(owned);
    return s;
}

GLuint gl_program(const char *vs, const char *fs) {
    GLuint p = glCreateProgram(), v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "program link failed:\n%s\n", log);
        abort();
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

/* ------------------------------------------------------------------ state */
/* Windows: "separate" (default) = one window per screen, "joined" = both screens in one window
 * (see the window mode section below). `win` always exists and owns the GL context: it is the
 * joined window, or the top screen's window; `win_bottom` exists only while separate. Both
 * windows share the one context (SDL_GL_MakeCurrent per window before drawing into it). */
static SDL_Window *win;
static SDL_Window *win_bottom;
static int g_separate;               /* current mode; layout.cfg "windows" is the saved choice */
static int g_gamescope;   /* Steam Deck Game Mode / gamescope session (plat_init) */
static int g_joined_w, g_joined_h;   /* joined window size (points), restored when joining again */
static int g_last_two_preset = LAYOUT_DEFAULT;  /* separate F2: "both windows" returns to it */
static uint64_t g_geom_dirty_ns;     /* a separate window moved/resized: save once it settles */
static SDL_GLContext ctx;
static PlatConfig cfg;
static PlatInput in;
static uint64_t next_frame_ns;
/* screen layout state (see the layout section below) */
static LayoutConfig g_layout_cfg;
static Layout g_layout;
static LayoutEdit g_layout_edit;
static int g_layout_editing;
static char g_layout_base_title[256];
static SDL_Cursor *g_layout_cursor[4];   /* default, move, nwse, nesw */
static void plat_layout_title(void);
static int plat_windows_init(void);
static void plat_set_windows(int separate, int save);
static void plat_layout_changed(void);
static void plat_layout_cursor(int which);
static int g_menu_open, g_menu_sel, g_menu_cur, g_quit_req;   /* Esc menu bar (menu.c): open, item, menu */
static char g_menu_note[160];
static void plat_audio_settings(void);   /* the Audio settings to the mixer (below) */
/* Debug menu switches (menu.c): read by sdk/eft.c and render/render.c through weak references, so
 * builds without the platform layer see them as off. Speed: percent of 60 Hz, 0 = unlimited. */
int g_dbg_eft_off, g_dbg_fog_off;
static int g_dbg_show_fps, g_dbg_speed = 100;
/* save states (native/runtime/savestate.c; weak: the asset viewer has none): ALBW_ROUTE save / load steps */
__attribute__((weak)) void albw_ss_request(int op, int slot);
__attribute__((weak)) void albw_ss_frame_point(void);
__attribute__((weak)) int albw_ss_slot_info(int slot, char *buf, size_t n);
__attribute__((weak)) const char *albw_ss_note(void);
#define SS_SLOTS_UI 10
static int g_ss_slot;
static char g_title_fps[160];
static const char *g_title_msg;   /* save-state outcome, shown for a few seconds */
static int g_title_dirty;   /* " - 59.9 fps" while Debug > Show FPS is on, + a save-state message */

typedef struct { GLuint fbo, color, depth; int w, h; } Target;
static Target screens[2];
static GLuint blit_prog, blit_vao;
static const char *BLIT_VS =
    "#version 330 core\n"
    "uniform vec4 rect; out vec2 uv;\n"
    "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); uv = p;\n"
    "  gl_Position = vec4(rect.xy + p * rect.zw, 0, 1); }\n";
static const char *BLIT_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex;\n"
    "void main(){ o = texture(tex, uv); }\n";

static void target_init(Target *t, int w, int h) {
    t->w = w;
    t->h = h;
    glGenTextures(1, &t->color);
    glBindTexture(GL_TEXTURE_2D, t->color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &t->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, t->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, t->depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "screen render target incomplete\n");
        abort();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void plat_composite_to(GLuint fbo, const Layout *l);
#ifdef ALBW_ANDROID
#include <jni.h>   /* plat_restart: the activity's albwRestart */
/* on-screen controls (vpad.c, #included after menu.c) */
static void vpad_layout(int ww, int wh, Layout *l);
static int vpad_event(const SDL_Event *e);
static uint32_t vpad_keys(void);
static int vpad_stick(int16_t *sx, int16_t *sy);
static int vpad_touch(int *tx, int *ty);
static void vpad_draw(void);
static int vpad_menu_tap(void);
#endif

/* ------------------------------------------------------------------ leased bottom panel (drmlease.h)
 * Armada's Game Mode on the AYN Thor: gamescope shows the top panel only and leases the bottom one to
 * a program that asks. ALBW_DRM_LEASE=<connector>|auto (a launcher sets it there) puts the bottom
 * screen on the leased panel: it is composited upright at the panel's size as in a window, then
 * drawn turned straight into the panel's buffer (imported as an EGL image: SDL runs on EGL then), and
 * the flip waits in the kernel for the GPU's fence. The CPU copies nothing and waits for nothing: the
 * window shows the top screen alone, with no added delay, and the panel the same frame's bottom screen.
 * Touches come from the panel's own touchscreen, ALBW_TOUCH_DEVICE (its axes turned as the panel is,
 * ALBW_TOUCH_ROTATE=0|90|180|270 overrides). Without a lease nothing changes. */
#ifdef ALBW_DRM_LEASE
#include <SDL3/SDL_egl.h>
#include <unistd.h>
static int g_lease;
static Target lease_target;   /* the bottom screen, upright, at the panel's size */
static struct { GLuint tex, fbo; EGLImageKHR image; } lease_buf[DRMLEASE_BUFFERS];   /* the panel's buffers */
static int lease_panel_w, lease_panel_h;   /* the panel's own size (unturned) */
static GLuint lease_prog;
static GLint lease_s, lease_t;
static EGLDisplay lease_dpy;
static PFNEGLCREATESYNCKHRPROC lease_create_sync;
static PFNEGLDESTROYSYNCKHRPROC lease_destroy_sync;
static PFNEGLDUPNATIVEFENCEFDANDROIDPROC lease_dup_fence;

/* the upright picture turned onto the panel: the panel's point p (0..1, row 0 = the buffer's first =
 * the panel's top) samples the picture at (dot(s.xy, p) + s.z, dot(t.xy, p) + t.z), by the turns in
 * drmlease.c (270: u = y, v = pw-1-x). The picture's texture has its bottom row first. */
static const char *LEASE_VS =
    "#version 330 core\n"
    "uniform vec3 s, t; out vec2 uv;\n"
    "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  uv = vec2(dot(s.xy, p) + s.z, dot(t.xy, p) + t.z); gl_Position = vec4(p * 2.0 - 1.0, 0, 1); }\n";

/* SDL on EGL (the panel's buffers are EGL images): before the first window */
static void plat_lease_prefer_egl(void) {
    const char *want = getenv("ALBW_DRM_LEASE");
    if ((want && *want) || getenv("ALBW_DRM_LEASE_TEST")) SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
}

static int plat_lease_import(int i) {
    int fd, pitch, w, h;
    drmlease_buffer(i, &fd, &pitch, &w, &h);
    lease_panel_w = w, lease_panel_h = h;
    PFNEGLCREATEIMAGEKHRPROC create_image = (PFNEGLCREATEIMAGEKHRPROC)SDL_EGL_GetProcAddress("eglCreateImageKHR");
    void (*target_texture)(GLenum, void *) = (void (*)(GLenum, void *))SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
    if (!create_image || !target_texture) return 0;
    const EGLint attrs[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, 0x34325258 /* XRGB8888 */,
                            EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                            EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch, EGL_NONE};
    lease_buf[i].image = create_image(lease_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (lease_buf[i].image == EGL_NO_IMAGE_KHR) return 0;
    glGenTextures(1, &lease_buf[i].tex);
    glBindTexture(GL_TEXTURE_2D, lease_buf[i].tex);
    target_texture(GL_TEXTURE_2D, lease_buf[i].image);
    glGenFramebuffers(1, &lease_buf[i].fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, lease_buf[i].fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lease_buf[i].tex, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return ok;
}

static void plat_lease_init(void) {
    const char *want = getenv("ALBW_DRM_LEASE");
    if ((!want || !*want) && !getenv("ALBW_DRM_LEASE_TEST")) return;
    lease_dpy = SDL_EGL_GetCurrentDisplay();
    lease_create_sync = (PFNEGLCREATESYNCKHRPROC)SDL_EGL_GetProcAddress("eglCreateSyncKHR");
    lease_destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)SDL_EGL_GetProcAddress("eglDestroySyncKHR");
    lease_dup_fence = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)SDL_EGL_GetProcAddress("eglDupNativeFenceFDANDROID");
    if (!lease_dpy || !lease_create_sync || !lease_destroy_sync || !lease_dup_fence) {
        fprintf(stderr, "platform: no EGL with native fences (%s): the bottom screen stays in the window\n",
                lease_dpy ? "eglDupNativeFenceFDANDROID missing" : "SDL is not on EGL");
        return;
    }
    int w, h;
    if (!drmlease_open(want, &w, &h)) return;
    int imported = 0;
    while (imported < DRMLEASE_BUFFERS && plat_lease_import(imported)) imported++;
    if (imported < DRMLEASE_BUFFERS) {   /* (a buffer left out would be framebuffer 0: the window) */
        fprintf(stderr, "platform: the panel's buffers cannot be drawn into (EGL image or framebuffer refused): the bottom screen stays in the window\n");
        drmlease_close();
        return;
    }
    target_init(&lease_target, w, h);
    lease_prog = gl_program(LEASE_VS, BLIT_FS);
    lease_s = glGetUniformLocation(lease_prog, "s");
    lease_t = glGetUniformLocation(lease_prog, "t");
    g_lease = 1;
    fprintf(stderr, "platform: bottom screen on the leased panel (%dx%d), the window shows the top screen\n", w, h);
}

/* the bottom screen in the upright picture (layout_compute_single at the panel's upright size) */
static void plat_lease_layout(Layout *l) { layout_compute_single(&g_layout_cfg, SCREEN_BOTTOM, lease_target.w, lease_target.h, l); }

/* After the window's picture, before its swap: this frame's bottom screen onto the panel. Skipped
 * while the last flip is still on its way (the panel then keeps the frame before). */
static void plat_lease_draw(void) {
    int i = drmlease_free_buffer();
    if (i < 0) return;
    Layout l;
    plat_lease_layout(&l);
    plat_composite_to(lease_target.fbo, &l);
    static const float turns[4][6] = {   /* s, t for rotations 0, 90, 180, 270 */
        {1, 0, 0, 0, -1, 1}, {0, -1, 1, -1, 0, 1}, {-1, 0, 1, 0, 1, 0}, {0, 1, 0, 1, 0, 0}};
    const float *m = turns[(drmlease_rotation() / 90) & 3];
    glBindFramebuffer(GL_FRAMEBUFFER, lease_buf[i].fbo);
    glViewport(0, 0, lease_panel_w, lease_panel_h);
    glUseProgram(lease_prog);
    glUniform3f(lease_s, m[0], m[1], m[2]);
    glUniform3f(lease_t, m[3], m[4], m[5]);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, lease_target.color);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    EGLSyncKHR sync = lease_create_sync(lease_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    glFlush();   /* the fence's file exists once the commands are flushed */
    int fence = sync != EGL_NO_SYNC_KHR ? lease_dup_fence(lease_dpy, sync) : EGL_NO_NATIVE_FENCE_FD_ANDROID;
    if (sync != EGL_NO_SYNC_KHR) lease_destroy_sync(lease_dpy, sync);
    drmlease_flip(i, fence);
}

/* the panel's touchscreen as the bottom screen's touch: *pressed, *inside and the 3DS point */
static int plat_lease_touch(int *pressed, int *inside, int *tx, int *ty) {
    const char *dev = getenv("ALBW_TOUCH_DEVICE");
    const char *rot = getenv("ALBW_TOUCH_ROTATE");
    int down;
    float nx, ny;
    if (!dev || !*dev || !lease_touch_poll(dev, rot ? atoi(rot) : (360 - drmlease_rotation()) % 360, &down, &nx, &ny))
        return 0;
    Layout l;
    plat_lease_layout(&l);
    *inside = layout_to_screen(&l, SCREEN_BOTTOM, nx * lease_target.w, ny * lease_target.h, tx, ty);
    *pressed = down;
    return 1;
}
#endif

/* Internal resolution (Esc menu, layout.cfg render_scale, --render-scale, ALBW_RENDER_SCALE):
 * the renderer's surfaces and these screen targets are re-created at the new multiple. */
static int g_want_render_scale;
static void plat_apply_render_scale(int r) {
    if (r < 1 || r > 8) return;
    render_set_scale(r);
    if (render_get_scale() != r) return;
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        glDeleteFramebuffers(1, &t->fbo);
        glDeleteRenderbuffers(1, &t->depth);
        glDeleteTextures(1, &t->color);
        target_init(t, (i == SCREEN_TOP ? TOP_W : BOTTOM_W) * r, SCREEN_H * r);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    cfg.render_scale = r;
}


#ifndef ALBW_WINDOWS
/* Hybrid laptops (Intel / AMD graphics + an NVIDIA GPU, "Optimus"): OpenGL runs on the built-in GPU
 * unless the program asks for the NVIDIA one (GitHub issue 5). Ask the way NVIDIA's prime-run does:
 * __NV_PRIME_RENDER_OFFLOAD=1 and __GLX_VENDOR_LIBRARY_NAME=nvidia, set before SDL loads OpenGL.
 * Only when the machine has an NVIDIA GPU and another one; a value the user already set wins.
 * ALBW_GPU=integrated keeps the built-in GPU, ALBW_GPU=nvidia forces the offload. */
static void plat_pick_hybrid_gpu(void) {
    const char *want = getenv("ALBW_GPU");
    if (want && !strcmp(want, "integrated")) return;
    int nvidia = 0, other = 0;
    for (int i = 0; i < 8; i++) {
        char path[64];
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/vendor", i);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        unsigned vendor = 0;
        if (fscanf(f, "%x", &vendor) == 1) {
            if (vendor == 0x10de) nvidia = 1;            /* NVIDIA */
            else if (vendor == 0x8086 || vendor == 0x1002) other = 1;   /* Intel, AMD */
        }
        fclose(f);
    }
    if (!(nvidia && other) && !(want && !strcmp(want, "nvidia"))) return;
    /* the game is a 32-bit program: it needs the 32-bit NVIDIA OpenGL library */
    if (access("/usr/lib32/libGLX_nvidia.so.0", F_OK) != 0 &&
        access("/usr/lib/i386-linux-gnu/libGLX_nvidia.so.0", F_OK) != 0) {
        fprintf(stderr, "platform: hybrid GPU, but the 32-bit NVIDIA OpenGL library is missing: running on the\n"
                        "    built-in GPU. Install it (Arch: lib32-nvidia-utils; Ubuntu / Debian: libnvidia-gl-<version>:i386).\n");
        return;
    }
    setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 0);
    setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 0);
    fprintf(stderr, "platform: hybrid GPU: using the NVIDIA GPU (ALBW_GPU=integrated to keep the built-in one)\n");
}
#endif

int plat_init(const char *title, const PlatConfig *c) {
    cfg = *c;
    if (cfg.scale < 1) cfg.scale = 2;
#ifndef ALBW_WINDOWS   /* Linux only (the legacy loader build used SDL's own driver) */
    {
        /* GPU on NVIDIA + Wayland: this 32-bit build's EGL needs the 32-bit egl-wayland platform
         * library; without it EGL falls back to Mesa's software rasteriser (llvmpipe: ~20-25 fps,
         * every core busy). X11 (XWayland) reaches the GPU through the 32-bit NVIDIA GLX, so
         * prefer it in that case unless the user chose a driver (SDL_VIDEO_DRIVER). */
        const char *drv = getenv("SDL_VIDEO_DRIVER");
        plat_pick_hybrid_gpu();
        if ((!drv || !*drv) && getenv("DISPLAY") && access("/proc/driver/nvidia/version", F_OK) == 0) {
            const char *libs[] = {"/usr/lib32/libnvidia-egl-wayland.so.1", "/usr/lib/i386-linux-gnu/libnvidia-egl-wayland.so.1"};
            int have = 0;
            for (size_t i = 0; i < sizeof libs / sizeof *libs; i++) have |= access(libs[i], F_OK) == 0;
            if (!have) {
                SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland");
                fprintf(stderr, "platform: NVIDIA without 32-bit egl-wayland: using X11 for GPU OpenGL\n");
            }
        }
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
#ifndef ALBW_WINDOWS
        /* say why (issue 8: "x11 not available" in Steam Game Mode): can the X11 libraries load, can the display open? */
        {
            const char *xl[] = {"libX11.so.6", "libXext.so.6", "libXcursor.so.1", "libXi.so.6", "libXfixes.so.3",
                                "libXrandr.so.2", "libXrender.so.1", "libXss.so.1", "libxkbcommon.so.0"};
            for (size_t i = 0; i < sizeof xl / sizeof *xl; i++) {
                SDL_SharedObject *h = SDL_LoadObject(xl[i]);
                fprintf(stderr, "platform: %s: %s\n", xl[i], h ? "loads" : SDL_GetError());
                if (h && i == 0) {
                    void *(*xod)(const char *) = (void *(*)(const char *))SDL_LoadFunction(h, "XOpenDisplay");
                    void *dpy = xod ? xod(getenv("DISPLAY")) : NULL;
                    fprintf(stderr, "platform: XOpenDisplay(%s): %s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "(null)",
                            dpy ? "ok" : "failed");
                }
            }
        }
        /* second try: let SDL choose among all its drivers (Wayland on gamescope's own socket if that is all there is) */
        if (getenv("SDL_VIDEO_DRIVER") || SDL_GetHint(SDL_HINT_VIDEO_DRIVER)) {
            fprintf(stderr, "platform: retrying with SDL's automatic video driver choice\n");
            unsetenv("SDL_VIDEO_DRIVER");
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "");
            const char *gw = getenv("GAMESCOPE_WAYLAND_DISPLAY");
            if (gw && *gw && !(getenv("WAYLAND_DISPLAY") && *getenv("WAYLAND_DISPLAY"))) setenv("WAYLAND_DISPLAY", gw, 1);
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) goto sdl_ok;
            fprintf(stderr, "SDL_Init (retry): %s\n", SDL_GetError());
        }
#endif
        return -1;
    }
#ifndef ALBW_WINDOWS
sdl_ok:
#endif
    input_init();  /* keyboard + controllers: config, mapping DB, already connected pads */
    int debug = getenv("ALBW_GL_DEBUG") != NULL;
#ifdef ALBW_GLES
    g_gl_es = 1;
#else
    g_gl_es = getenv("ALBW_GLES") && strcmp(getenv("ALBW_GLES"), "0");
#endif
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, g_gl_es ? 2 : 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, g_gl_es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, (g_gl_es ? 0 : SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG) |
                                              (debug ? SDL_GL_CONTEXT_DEBUG_FLAG : 0));
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    /* the window needs no depth/stencil: the game renders into the screen targets */
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    snprintf(g_layout_base_title, sizeof g_layout_base_title, "%s", title);
    int have_layout_cfg = layout_load(&g_layout_cfg, NULL) == 0;  /* defaults if there is no layout.cfg yet */
    render_set_tex_upscale(g_layout_cfg.tex_upscale);   /* before any texture is uploaded */
    /* Steam Deck Game Mode / any gamescope session: one window is shown at a time, full screen, and
     * there may be no keyboard. Joined window, full screen (this run only); on the first start the
     * large-top layout (the bottom screen stays reachable through the touchscreen). */
    const char *xdg_desk = getenv("XDG_CURRENT_DESKTOP");
    g_gamescope = getenv("GAMESCOPE_WAYLAND_DISPLAY") || (xdg_desk && strstr(xdg_desk, "gamescope")) ||
                  (getenv("SteamDeck") && getenv("SteamGamepadUI"));
    if (g_gamescope && !have_layout_cfg) g_layout_cfg.preset = LAYOUT_LARGE_TOP;
    {   /* internal resolution: ALBW_RENDER_SCALE, else --render-scale, else layout.cfg render_scale */
        const char *rs = getenv("ALBW_RENDER_SCALE");
        int r = rs && atoi(rs) >= 1 && atoi(rs) <= 8 ? atoi(rs) : c->render_scale >= 1 ? c->render_scale : g_layout_cfg.render_scale;
        cfg.render_scale = r >= 1 && r <= 8 ? r : 1;
        g_want_render_scale = cfg.render_scale;
    }
    g_separate = g_layout_cfg.separate;
    const char *wm = getenv("ALBW_WINDOWS");  /* for this run only: not written to layout.cfg */
    if (wm && *wm) {
        int v = layout_windows_from_key(wm);
        if (v >= 0) g_separate = v;
        else fprintf(stderr, "ALBW_WINDOWS=%s: expected separate or joined\n", wm);
    }
    if (g_layout_cfg.single_screen) g_separate = 0;   /* single-screen mode: one window (saved choice kept) */
    if (g_gamescope) g_separate = 0;
    if (g_layout_cfg.widescreen) { layout_set_top_w(LAYOUT_WIDE_TOP_W); render_set_widescreen(LAYOUT_WIDE_TOP_W); }
    if (g_layout_cfg.preset != LAYOUT_TOP_ONLY && g_layout_cfg.preset != LAYOUT_BOTTOM_ONLY)
        g_last_two_preset = g_layout_cfg.preset;
    g_joined_w = TOP_W * cfg.scale;
    g_joined_h = SCREEN_H * 2 * cfg.scale;
#ifdef ALBW_DRM_LEASE
    plat_lease_prefer_egl();
#endif
    if (plat_windows_init()) return -1;
    ctx = SDL_GL_CreateContext(win);
    if (!ctx) {
        fprintf(stderr, "Could not create an OpenGL 3.3 core context (%s).\n"
                "This port needs OpenGL 3.3: any Intel GPU since 2011 (HD 2000+), AMD since 2009 (HD 5000+)\n"
                "or NVIDIA since 2008 (GeForce 400+), with Mesa or the vendor driver.\n", SDL_GetError());
        return -1;
    }
    if (gl_load((void *(*)(const char *))SDL_GL_GetProcAddress)) return -1;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    fprintf(stderr, "GL: %s | %s | %s (context %d.%d)\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER),
            glGetString(GL_VERSION), major, minor);
    {
        const char *rnd = (const char *)glGetString(GL_RENDERER);
        if (rnd && (strstr(rnd, "llvmpipe") || strstr(rnd, "softpipe") || strstr(rnd, "SWR")))
            fprintf(stderr, "GL: WARNING: software rasteriser (%s): expect ~20-25 fps and every core busy.\n"
                    "    On NVIDIA + Wayland the 32-bit EGL needs lib32 egl-wayland; or run with SDL_VIDEO_DRIVER=x11.\n", rnd);
    }
    if (g_gl_es && major * 10 + minor < 32) {
        fprintf(stderr, "OpenGL ES %d.%d is too old: 3.2 is required.\n", major, minor);
        return -1;
    }
    if (!g_gl_es && major * 10 + minor < 33) {
        fprintf(stderr, "OpenGL %d.%d is too old: 3.3 is required.\n", major, minor);
        return -1;
    }
    if (debug) gl_enable_debug((void *(*)(const char *))SDL_GL_GetProcAddress);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    target_init(&screens[SCREEN_TOP], TOP_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    target_init(&screens[SCREEN_BOTTOM], BOTTOM_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    blit_prog = gl_program(BLIT_VS, BLIT_FS);
    glGenVertexArrays(1, &blit_vao);
    /* separate: the bottom screen's window (shares ctx); sets the swap intervals in both modes */
    plat_set_windows(g_separate, 0);
#ifdef ALBW_DRM_LEASE
    if (!g_separate) plat_lease_init();
#endif
    if (g_layout_cfg.fullscreen && !g_gamescope) SDL_SetWindowFullscreen(win, true);   /* layout.cfg fullscreen */
    plat_audio_settings();
    if (g_gamescope) {
        SDL_SetWindowFullscreen(win, true);
        fprintf(stderr, "platform: gamescope / Steam Deck Game Mode: one full-screen window; "
                "menu: both sticks clicked (L3+R3)\n");
    }
    next_frame_ns = plat_ticks_ns();
    return 0;
}

void plat_shutdown(void) {
    input_shutdown();
#ifdef ALBW_DRM_LEASE
    if (g_lease) drmlease_close();
#endif
    if (g_geom_dirty_ns && layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
    if (win && ctx) SDL_GL_MakeCurrent(win, ctx);
    if (win_bottom) SDL_DestroyWindow(win_bottom);
    if (ctx) SDL_GL_DestroyContext(ctx);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
}

uint64_t plat_ticks_ns(void) { return SDL_GetTicksNS(); }

/* ------------------------------------------------------------------ window mode
 * Separate (default): the top screen in its own window (400x240 x scale), the bottom screen in
 * another (320x240 x scale), each resizable, the screen letterboxed in it; the mouse touches the
 * bottom screen in the bottom window. Joined: one window, laid out by the presets / custom
 * layout below, exactly as before separate windows existed.
 *   F5              join / separate the windows (saved in layout.cfg "windows")
 *   ALBW_WINDOWS=separate|joined   overrides layout.cfg for one run (not saved unless F5 is used)
 * With separate windows the presets that place two screens in one window have no effect (they
 * stay the joined layout); top_only / bottom_only hide the other screen's window, and F2 cycles
 * both windows -> top only -> bottom only. F3 joins the windows and opens the layout editor; F4
 * (swap) and Ctrl+drag only apply to the joined window. Keyboard, controllers, the frontend
 * menu binding and the F-keys work from either window (SDL keyboard state is global); closing
 * either window quits. Each separate window's size (and position, where the windowing system
 * reports one: not Wayland) is remembered in layout.cfg. */

#define PLAT_WINDOW_FLAGS (SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY)

static SDL_Window *plat_window_of(int screen) { return screen == SCREEN_TOP ? win : win_bottom; }

/* Wayland neither reports nor lets clients choose window positions */
static int plat_pos_known(void) {
    const char *d = SDL_GetCurrentVideoDriver();
    return !d || strcmp(d, "wayland") != 0;
}

static void plat_separate_size(int s, int *w, int *h) {
    const LayoutWindowGeom *g = &g_layout_cfg.window[s];
    if (g->has_size) {
        *w = g->w;
        *h = g->h;
    } else {
        *w = (s == SCREEN_TOP ? TOP_W : BOTTOM_W) * cfg.scale;
        *h = SCREEN_H * cfg.scale;
    }
}

/* a saved position is used only if the window would still be on a connected display */
static int plat_saved_pos(int s, int *x, int *y) {
    const LayoutWindowGeom *g = &g_layout_cfg.window[s];
    if (!g->has_pos || !plat_pos_known()) return 0;
    int w, h, n = 0, ok = 0;
    plat_separate_size(s, &w, &h);
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    for (int i = 0; ids && i < n && !ok; i++) {
        SDL_Rect r;
        int cx = g->x + w / 2;
        if (SDL_GetDisplayUsableBounds(ids[i], &r) && cx >= r.x && cx < r.x + r.w && g->y >= r.y && g->y < r.y + r.h) ok = 1;
    }
    SDL_free(ids);
    if (ok) {
        *x = g->x;
        *y = g->y;
    }
    return ok;
}

static void plat_set_size_restored(SDL_Window *w, int ww, int wh) {
    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) SDL_RestoreWindow(w);
    SDL_SetWindowSize(w, ww, wh);
}

/* First window: the joined window, or the top screen's window. Created hidden so that it can be
 * placed before it is mapped (window managers honour a position best at map time). */
static int plat_windows_init(void) {
    int w = g_joined_w, h = g_joined_h, x, y;
    if (g_separate) plat_separate_size(SCREEN_TOP, &w, &h);
    win = SDL_CreateWindow(g_layout_base_title, w, h, PLAT_WINDOW_FLAGS | SDL_WINDOW_HIDDEN);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return -1;
    }
    if (g_separate && plat_saved_pos(SCREEN_TOP, &x, &y)) {
        SDL_SetWindowPosition(win, x, y);
    } else if (g_separate && plat_pos_known()) {
        /* first separate run: centre the pair (top above bottom) on the primary display */
        int bw, bh;
        SDL_Rect u;
        plat_separate_size(SCREEN_BOTTOM, &bw, &bh);
        int pair_h = h + bh + 2 * 32;   /* both windows + typical title bars (positions are the client area's) */
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &u) && pair_h <= u.h)
            SDL_SetWindowPosition(win, u.x + (u.w - w) / 2, u.y + (u.h - pair_h) / 2 + 32);
        else
            SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    {   /* debug: ALBW_WINDOW_POS=x,y puts the window there (desktop pixels), e.g. on another monitor
           for test runs; not saved */
        const char *wp = getenv("ALBW_WINDOW_POS");
        int px, py;
        if (wp && sscanf(wp, "%d,%d", &px, &py) == 2) SDL_SetWindowPosition(win, px, py);
    }
    if (!g_separate || layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) SDL_ShowWindow(win);
    return 0;
}

/* default place of the bottom window: under the top one (centred), or to its right if the
 * display has no room below */
static void plat_place_bottom(void) {
    int x, y;
    if (plat_saved_pos(SCREEN_BOTTOM, &x, &y)) {
        SDL_SetWindowPosition(win_bottom, x, y);
        return;
    }
    if (!plat_pos_known()) return;
    int tx, ty, tw, th, bw, bh, bt = 0, bl = 0, bb = 0, br = 0;
    SDL_SyncWindow(win);  /* the window manager has placed (and decorated) the top window */
    SDL_GetWindowPosition(win, &tx, &ty);
    SDL_GetWindowSize(win, &tw, &th);
    SDL_GetWindowSize(win_bottom, &bw, &bh);
    if (!SDL_GetWindowBordersSize(win, &bt, &bl, &bb, &br)) bt = 30;  /* unknown: a typical title bar */
    x = tx + (tw - bw) / 2;
    y = ty + th + bb + bt;   /* the bottom window's title bar just below the top window's frame */
    SDL_Rect u;
    SDL_DisplayID d = SDL_GetDisplayForWindow(win);
    if (d && SDL_GetDisplayUsableBounds(d, &u) && y + bh > u.y + u.h) {
        x = tx + tw + br + bl;
        y = ty;
    }
    SDL_SetWindowPosition(win_bottom, x, y);
}

/* Swap intervals: only one window waits for vsync (the top one, or the bottom one while the top
 * is hidden); the other presents immediately, so two swaps per frame never wait twice. */
static void plat_apply_vsync(void) {
    SDL_Window *primary = win;
    if (g_separate && win_bottom && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) primary = win_bottom;
    SDL_Window *ws[2] = {win, win_bottom};
    for (int i = 0; i < 2; i++) {
        if (!ws[i]) continue;
        SDL_GL_MakeCurrent(ws[i], ctx);
        if (ws[i] == primary && cfg.vsync) {  /* adaptive if the driver has it, else on, else off */
            if (!SDL_GL_SetSwapInterval(-1) && !SDL_GL_SetSwapInterval(1)) SDL_GL_SetSwapInterval(0);
        } else {
            SDL_GL_SetSwapInterval(0);
        }
    }
    SDL_GL_MakeCurrent(win, ctx);
}

/* separate: show the windows of the screens top_only / bottom_only leave visible */
static void plat_windows_visibility(void) {
    if (!g_separate || !win_bottom) {
        SDL_ShowWindow(win);
        return;
    }
    SDL_Window *focus = SDL_GetKeyboardFocus();
    for (int s = 0; s < 2; s++) {
        SDL_Window *w = plat_window_of(s);
        if (layout_separate_visible(&g_layout_cfg, s)) SDL_ShowWindow(w);
        else SDL_HideWindow(w);
    }
    /* keep the keyboard on one of our windows when the focused one was hidden */
    for (int s = 0; s < 2; s++)
        if (focus == plat_window_of(s) && !layout_separate_visible(&g_layout_cfg, s))
            SDL_RaiseWindow(plat_window_of(1 - s));
}

/* Switch between joined and separate. save: also make it the saved choice (F5); at start-up the
 * mode comes from layout.cfg / ALBW_WINDOWS and nothing is written. */
static void plat_set_windows(int separate, int save) {
    int was = g_separate && win_bottom;
    SDL_Window *focus = SDL_GetKeyboardFocus();
    int had_focus = focus && (focus == win || focus == win_bottom);
    if (separate && !was) {
        if (win_bottom == NULL && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) &&
            !g_separate)
            SDL_GetWindowSize(win, &g_joined_w, &g_joined_h);   /* runtime split: remember the joined size */
        if (g_layout_editing) {
            g_layout_editing = 0;
            layout_edit_end(&g_layout_edit);
            plat_layout_cursor(0);
        }
        int bw, bh, x, y;
        plat_separate_size(SCREEN_BOTTOM, &bw, &bh);
        win_bottom = SDL_CreateWindow(g_layout_base_title, bw, bh, PLAT_WINDOW_FLAGS | SDL_WINDOW_HIDDEN);
        if (!win_bottom) {
            fprintf(stderr, "SDL_CreateWindow (bottom screen): %s; keeping one window\n", SDL_GetError());
            g_separate = 0;
        } else {
            if (!g_separate) {   /* runtime split: the joined window becomes the top screen's window */
                int tw, th;
                plat_separate_size(SCREEN_TOP, &tw, &th);
                plat_set_size_restored(win, tw, th);
                if (plat_saved_pos(SCREEN_TOP, &x, &y)) SDL_SetWindowPosition(win, x, y);
            }
            g_separate = 1;
            SDL_SetWindowMinimumSize(win, TOP_W / 4, SCREEN_H / 4);
            SDL_SetWindowMinimumSize(win_bottom, BOTTOM_W / 4, SCREEN_H / 4);
            plat_place_bottom();
        }
    } else if (!separate && (was || g_separate)) {
        SDL_GL_MakeCurrent(win, ctx);   /* never leave the context current on a destroyed window */
        if (win_bottom) SDL_DestroyWindow(win_bottom);
        win_bottom = NULL;
        g_separate = 0;
        plat_set_size_restored(win, g_joined_w, g_joined_h);
    }
    plat_windows_visibility();
    /* keep the keyboard on our side: window managers may focus the new bottom window, or another
     * application when the focused bottom window goes away */
    if (had_focus) {
        SDL_Window *keep = focus == win_bottom ? win_bottom : win;   /* win_bottom is NULL once joined */
        if (g_separate && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) keep = win_bottom;
        SDL_RaiseWindow(keep);
    }
    plat_apply_vsync();
    if (save) {
        g_layout_cfg.separate = g_separate;
        plat_layout_changed();
    } else {
        plat_layout_title();
    }
}

/* the layout inside the window of one separate screen */
static void plat_window_layout(int s, Layout *l) {
    int ww, wh;
    SDL_GetWindowSizeInPixels(plat_window_of(s), &ww, &wh);
    layout_compute_single(&g_layout_cfg, s, ww, wh, l);
}

/* separate window moved / resized: remember it (layout.cfg, written once it settles) */
static void plat_window_geom_event(SDL_WindowID id) {
    if (!g_separate) return;
    for (int s = 0; s < 2; s++) {
        SDL_Window *w = plat_window_of(s);
        if (!w || SDL_GetWindowID(w) != id) continue;
        if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))
            return;
        LayoutWindowGeom g = g_layout_cfg.window[s];
        SDL_GetWindowSize(w, &g.w, &g.h);
        g.has_size = 1;
        if (plat_pos_known()) {
            SDL_GetWindowPosition(w, &g.x, &g.y);
            g.has_pos = 1;
        }
        if (memcmp(&g, &g_layout_cfg.window[s], sizeof g)) {
            g_layout_cfg.window[s] = g;
            g_geom_dirty_ns = plat_ticks_ns();
        }
    }
}

/* separate F2: both windows -> top only -> bottom only (Shift: backwards). "Both" restores the
 * two-screen preset of the joined window, so the joined layout is not lost on the way. */
static void plat_separate_cycle(int back) {
    int p = g_layout_cfg.preset, idx = p == LAYOUT_TOP_ONLY ? 1 : p == LAYOUT_BOTTOM_ONLY ? 2 : 0;
    if (idx == 0) g_last_two_preset = p;
    static const int ONE[3] = {-1, LAYOUT_TOP_ONLY, LAYOUT_BOTTOM_ONLY};
    idx = (idx + (back ? 2 : 1)) % 3;
    g_layout_cfg.preset = idx ? ONE[idx] : g_last_two_preset;
    plat_windows_visibility();
    plat_apply_vsync();
    plat_layout_changed();
}

/* ------------------------------------------------------------------ screen layout (layout.c)
 * Where the two screens go in the joined window: presets or a custom layout, saved in layout.cfg.
 * (F5 and the separate-window meaning of F2-F4: see the window mode section above.)
 *   F1              frontend menu (input.cfg binding; input.c)
 *   Escape          Esc menu: pause + window / layout / filter / fullscreen options, quit
 *                   (menu.c; QUIT binding of input.cfg; ALBW_ESC_QUITS=1 restores quit-on-Esc)
 *   F2 / Shift+F2   next / previous preset
 *   F3              custom layout editor on/off (Esc also leaves it). In the editor:
 *                   left drag = move a screen, drag a corner or right drag = resize,
 *                   wheel = scale, Shift = free aspect, Alt = no snapping
 *   F4              swap the screens (presets) / bring the other screen to the front (custom)
 *   F5              separate windows / one joined window
 *   F9              single-screen mode on / off (SCREEN binding, Tab: show the other screen)
 *   Ctrl + left/right drag   move/resize a screen without entering the editor (-> custom) */

#define LAYOUT_HANDLE 10.0f      /* corner handle size, window points */

/* single-screen mode: the bottom screen slides up from below the window over the top one and back down
 * (layout.c, ss_slide), and makes room for the info panel (ss_info) */
static float g_slide_lin, g_info_lin;
static int g_ss_info_want;   /* (below) */
static void ss_animate(void) {
    static uint64_t last;
    uint64_t now = plat_ticks_ns();
    float dt = last ? (float)(now - last) / 1e9f : 0.0f;
    last = now;
    if (dt > 0.1f) dt = 0.1f;
    int up = g_layout_cfg.single_screen && g_layout_cfg.show_bottom;
    float st = dt / 0.25f, it = dt / 0.18f;
    g_slide_lin = up ? (g_slide_lin + st > 1 ? 1 : g_slide_lin + st) : (g_slide_lin - st < 0 ? 0 : g_slide_lin - st);
    int info = up && g_ss_info_want;
    g_info_lin = info ? (g_info_lin + it > 1 ? 1 : g_info_lin + it) : (g_info_lin - it < 0 ? 0 : g_info_lin - it);
    if (!g_layout_cfg.single_screen) g_slide_lin = g_info_lin = 0;
    float a = g_slide_lin, b = g_info_lin;
    g_layout_cfg.ss_slide = a * a * (3 - 2 * a);   /* ease in and out */
    g_layout_cfg.ss_info = b * b * (3 - 2 * b);
}

static void plat_layout_update(void) {
    int ww, wh;
    ss_animate();
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    layout_compute(&g_layout_cfg, ww, wh, &g_layout);
#ifdef ALBW_ANDROID
    vpad_layout(ww, wh, &g_layout);   /* portrait: screens at the top, controls below */
#endif
}

static void plat_layout_title(void) {
    char t[512];
    if (g_separate && win_bottom) {
        snprintf(t, sizeof t, "%s - Top%s", g_layout_base_title, g_title_fps);
        SDL_SetWindowTitle(win, t);
        snprintf(t, sizeof t, "%s - Bottom%s", g_layout_base_title, g_title_fps);
        SDL_SetWindowTitle(win_bottom, t);
        return;
    }
    if (!g_layout_editing && g_layout_cfg.preset == LAYOUT_DEFAULT && !g_layout_cfg.swap) snprintf(t, sizeof t, "%s%s", g_layout_base_title, g_title_fps);
    else snprintf(t, sizeof t, "%s%s  [%s%s]%s", g_layout_base_title, g_title_fps, layout_preset_name(g_layout_cfg.preset),
                  g_layout_cfg.swap && g_layout_cfg.preset != LAYOUT_CUSTOM ? ", swapped" : "",
                  g_layout_editing ? "  LAYOUT EDITOR: drag = move, corner/right-drag = resize, wheel = scale, "
                               "Shift = free aspect, Alt = no snap, F3 = done" : "");
    SDL_SetWindowTitle(win, t);
}

static void plat_layout_changed(void) {
    render_set_tex_upscale(g_layout_cfg.tex_upscale);   /* Esc > Video > Textures (no-op when unchanged) */
    plat_layout_update();
    plat_layout_title();
    if (layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
}

/* single-screen mode (layout.cfg single_screen, F9, Esc menu > Video): one screen at a time, the
 * top one; the SCREEN binding (Tab / right-stick click) brings the bottom one up in its place and
 * back. Touch follows the screen that is shown (layout_hit). */
/* At the title or the file select: no player, or the title's hidden player, which the game parks at
 * (1000, 1000, 1000). Used by the single-screen file-select switch (plat_poll). */
static int at_title(void) {
    const float *albw_debug_player_pos(void);
    const float *p = albw_debug_player_pos();
    return !p || (p[0] == 1000.0f && p[1] == 1000.0f && p[2] == 1000.0f);
}

/* Bottom screen brought up for the title's file select (see plat_poll): while set, the game keeps
 * Start and the D-pad (its own file cursor), the bottom-screen selector stays off, and the top
 * screen comes back by itself once Link is in the field. */
static int g_ss_front;

/* Start in the field (single-screen mode): the bottom screen comes up and the game pauses, as the
 * pause screens of other Zelda games do. The game's frame is held in plat_end_frame (ss_pause_run)
 * while the field would run; a tap on the bottom screen (mouse, or A on the selector) lets the game run
 * for SS_RESUME frames to act on it: Gear and Items stop the field themselves, so the game keeps running
 * while they are open, and is held again once it is back in the field. Music is muffled meanwhile. */
static int g_ss_pause;
static int g_ss_resume;                 /* frames the game runs before it is held again */
#define SS_RESUME 45
static int g_ss_info_want;              /* the top screen shows a description window (Gear / Items): shown beside */
unsigned albw_player_updates;           /* player updates (tools/recomp/translate.py ENTRY_HOOKS) */
long g_game_frames;              /* frames the game ran (plat_end_frame calls, not the held ones) */
static long g_field_game_frame = -1000; /* the last of them in which the player update ran */
void aud_set_muffle(int on) __attribute__((weak));
void aud_set_user_volume(float v) __attribute__((weak));
/* the Audio settings (layout.cfg volume, pause_muffle; Esc menu > Audio) to the mixer */
static void plat_audio_settings(void) {
    if (aud_set_user_volume) aud_set_user_volume(g_layout_cfg.volume / 100.0f);
    if (aud_set_muffle) aud_set_muffle(g_ss_pause && g_layout_cfg.pause_muffle);
}
static long g_ss_close_t0 = -1;         /* the pause ended with Gear / Items open: B presses close it from this frame */
static void ss_pause_set(int on) {
    if (g_ss_pause == on) return;
    g_ss_pause = on;
    g_ss_resume = 0;
    plat_audio_settings();
    g_ss_close_t0 = !on && g_game_frames - g_field_game_frame > 2 ? g_game_frames : -1;
}

/* Title in single-screen mode (BOOT_LOG: first press left a blank screen). The game's title shows "Press A" on the
 * BOTTOM screen, which single-screen mode does not show, and a press made before that prompt was up (the boot, the
 * logo) flipped to a black bottom screen. Now: while the prompt is up, the top screen carries the same text; a press
 * at the title is passed to the game and the bottom screen comes up only once the file list is actually there. */
static int g_title_prompt;     /* the bottom screen shows "Press A" */
static long g_title_pending;   /* frame of the press that is waiting for the file list, 0 = none */
static int g_title_gone;       /* the file screens were left for a new game's intro: presses are the game's
                                  until Link is in the field or the title's "Press A" is back */
static void menu_title_hint(int ww, int wh, float rx, float ry, float rw, float rh);
static void menu_zoom_overlay(int ww, int wh, float rx, float ry, float rw, float rh);
static void plat_single_screen_flip(void);
static __attribute__((noinline)) void title_composite(const Layout *l) {
    extern long g_plat_frames;
    static int prev_list;     /* file list was visible on the previous check */
    /* past the title but not in the field (a new game's intro: the player position is 0, not the title's 1000)
       with the file screens still up: checked too, for the black bottom screen below */
    if (!g_layout_cfg.single_screen || (!at_title() && !(g_layout_cfg.show_bottom && g_ss_front)) ||
        (g_layout_cfg.show_bottom && !g_ss_front)) {
        g_title_prompt = 0; g_title_pending = 0; prev_list = 0;
        if (!at_title()) g_title_gone = 0;
        return;
    }
    const Target *bt = &screens[SCREEN_BOTTOM];
    int w = bt->w, h = bt->h;
    static unsigned frame;
    static int prompt_seen;   /* checks in a row with the title's "Press A" back on the bottom screen */
    if (w > 0 && h > 0 && frame++ % 6 == 0) {
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        /* file list (or its "Start with this file?" page): parchment in the first and second entries, the mean
           colour of a strip of each (a texture pack's parchment is darker and blotchier than the game's) */
        int list = 1;
        for (int k = 0; k < 2; k++) {
            int sw = 120 * w / 320 > 0 ? 120 * w / 320 : 1, sh = 20 * h / 240 > 0 ? 20 * h / 240 : 1;
            uint8_t *sp = (uint8_t *)malloc((size_t)sw * sh * 4);
            if (!sp) { list = 0; break; }
            glReadPixels(130 * w / 320, h - (k ? 145 : 80) * h / 240, sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, sp);
            double m[3] = {0};
            for (int q = 0; q < sw * sh; q++) for (int c = 0; c < 3; c++) m[c] += sp[q * 4 + c];
            free(sp);
            for (int c = 0; c < 3; c++) m[c] /= (double)sw * sh;
            list &= m[0] > 120 && m[1] > 70 && m[2] > 35 && m[0] - m[2] > 50 && m[0] > m[1] + 25;
        }
        int rw = 60 * w / 320 > 0 ? 60 * w / 320 : 1, rh = 14 * h / 240 > 0 ? 14 * h / 240 : 1;
        uint8_t *reg = (uint8_t *)malloc((size_t)rw * rh * 4);
        int orange = 0;
        if (reg) {   /* the orange "Press A" text, centre of the screen */
            glReadPixels(130 * w / 320, h - 1 - 127 * h / 240, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, reg);
            for (int k = 0; k < rw * rh; k++) if (reg[k * 4] > 190 && reg[k * 4 + 1] > 50 && reg[k * 4 + 1] < 150 && reg[k * 4 + 2] < 70) orange++;
            free(reg);
        }
        /* a black bottom screen: the file screens are gone (a new game's intro, or a save loading) */
        int dark = 0;
        if (g_layout_cfg.show_bottom && !list) {
            int dw = 280 * w / 320 > 0 ? 280 * w / 320 : 1, dh = 8 * h / 240 > 0 ? 8 * h / 240 : 1;
            uint8_t *dp = (uint8_t *)malloc((size_t)dw * dh * 4);
            if (dp) {
                dark = 1;
                for (int k = 0; k < 3 && dark; k++) {   /* three strips across the screen: all near black */
                    glReadPixels(20 * w / 320, h - (40 + 80 * k) * h / 240, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE, dp);
                    long s = 0;
                    for (int q = 0; q < dw * dh; q++) s += dp[q * 4] + dp[q * 4 + 1] + dp[q * 4 + 2];
                    dark = s < (long)dw * dh * 3 * 12;
                }
                free(dp);
            }
        }
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
        g_title_prompt = orange >= 8 && !list;
        if (g_layout_cfg.show_bottom) {
            /* the file select was left (B) for the title: the title scene comes back; or the game went on past
               the file screens without Link in the field yet (a new game's intro): the top screen comes back */
            static int dark_seen;
            prompt_seen = g_title_prompt ? prompt_seen + 1 : 0;
            dark_seen = dark ? dark_seen + 1 : 0;
            if (prompt_seen >= 2 || dark_seen >= 5) {
                g_title_gone = dark_seen >= 5 && prompt_seen < 2;
                prompt_seen = dark_seen = 0;
                plat_single_screen_flip();
            }
            prev_list = list;
            return;
        }
        prompt_seen = 0;
        if (g_title_prompt) g_title_gone = 0;
        if (g_title_gone) { prev_list = list; g_title_pending = 0; return; }
        if (list && (g_title_pending || !prev_list)) {   /* the file list is up: show it */
            prev_list = 1;
            g_title_pending = 0;
            plat_single_screen_flip();
            g_ss_front = 1;
            return;
        }
        if (g_title_pending && g_plat_frames - g_title_pending > 900) {   /* 15 s and no list */
            g_title_pending = 0;
            if (!g_title_prompt) { prev_list = list; plat_single_screen_flip(); g_ss_front = 1; return; }   /* prompt not recognised: do not leave the player stuck */
        }
        prev_list = list;
    }
    if (!g_layout_cfg.show_bottom && g_title_prompt && (!g_title_pending || g_plat_frames - g_title_pending > 180) &&
        l->visible[SCREEN_TOP])
        menu_title_hint(l->ww, l->wh, l->r[SCREEN_TOP].x, l->r[SCREEN_TOP].y, l->r[SCREEN_TOP].w, l->r[SCREEN_TOP].h);
}

/* Single-screen mode, top screen up, in the game: the equipped items are on the bottom screen, which
 * is not shown. Each slot holding an item (the round X and Y slots, the B sword) is drawn as a round icon
 * cut out of the bottom screen's target, with its small button-letter badge, in a row packed into the
 * upper-left corner of the top screen; the wood around the slots is left out (layout.cfg ss_items,
 * Esc > Video > Items shown). Hidden while a game text box (talk, sign, item get) covers the top screen
 * (sdk/lyt.c albw_ui_corner_frame). Slot positions on the bottom screen (3DS pixels, y down) from the
 * game's own screen. A slot is drawn only while it holds something: an empty slot (a plain dark disc)
 * or no slot at all (the X slot before it opens: plain wood) is flat inside, an item icon is not
 * (checked every 20 frames: the colour spread inside the slot). */
static GLuint icon_prog;
static const char *ICON_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex; uniform vec4 src;\n"
    "void main(){ float a = clamp((1.0 - length(uv * 2.0 - 1.0)) * 10.0, 0.0, 1.0); if (a <= 0.0) discard;\n"
    "  o = vec4(texture(tex, src.xy + uv * src.zw).rgb, a); }\n";
typedef struct { float cx, cy, r, lx, ly, lr; } ItemSlot;   /* slot centre / radius, badge centre / radius */
static const ItemSlot item_slots[3] = {
    {289, 72, 25, 265, 49, 8},     /* X */
    {289, 137, 25, 265, 113, 8},   /* Y */
    {299, 191, 14, 286, 179, 6},   /* B */
};

/* source circle (cx, cy, r) of the bottom screen -> window circle centre (x, y) (window pixels, y down), radius rd */
static void icon_disc(const Layout *l, float cx, float cy, float r, float x, float y, float rd) {
    float src[4] = {(cx - r) / 320.0f, 1.0f - (cy + r) / 240.0f, 2 * r / 320.0f, 2 * r / 240.0f};
    float rect[4] = {(x - rd) / l->ww * 2 - 1, 1 - (y + rd) / l->wh * 2, 2 * rd / l->ww * 2, 2 * rd / l->wh * 2};
    glUniform4fv(glGetUniformLocation(icon_prog, "src"), 1, src);
    glUniform4fv(glGetUniformLocation(icon_prog, "rect"), 1, rect);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* does slot i hold an item? the largest per-channel standard deviation inside 60 % of its radius:
   plain wood / an empty disc stay under ~8, an icon is far above */
static int item_slot_full(const Target *bt, int i) {
    const ItemSlot *s = &item_slots[i];
    float r = s->r * 0.6f;
    int x0 = (int)((s->cx - r) * bt->w / 320), x1 = (int)((s->cx + r) * bt->w / 320);
    int y0 = bt->h - (int)((s->cy + r) * bt->h / 240), y1 = bt->h - (int)((s->cy - r) * bt->h / 240);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return 0;
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!px) return 0;
    glReadPixels(x0, y0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    double sum[3] = {0}, sq[3] = {0};
    int n = 0;
    float rr = (w / 2.0f) * (w / 2.0f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float dx = x - w / 2.0f, dy = (y - h / 2.0f) * w / h;
            if (dx * dx + dy * dy > rr) continue;
            const uint8_t *p = px + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; c++) { sum[c] += p[c]; sq[c] += (double)p[c] * p[c]; }
            n++;
        }
    free(px);
    if (!n) return 0;
    double sd = 0;
    for (int c = 0; c < 3; c++) {
        double m = sum[c] / n, v = sq[c] / n - m * m;
        if (v > sd) sd = v;
    }
    return sd > 14.0 * 14.0;
}

static void items_composite(GLuint fbo, const Layout *l) {
    if (!g_layout_cfg.single_screen || !g_layout_cfg.ss_items || g_layout_cfg.show_bottom || g_ss_front) return;
    if (!l->visible[SCREEN_TOP] || l->visible[SCREEN_BOTTOM] || at_title()) return;
    extern long albw_ui_corner_frame, g_plat_frames;   /* sdk/lyt.c: a text box covers the corner (this or the last frame) */
    if (g_plat_frames - albw_ui_corner_frame <= 1) return;
    const Target *bt = &screens[SCREEN_BOTTOM];
    if (bt->w <= 0 || bt->h <= 0) return;
    if (!icon_prog) icon_prog = gl_program(BLIT_VS, ICON_FS);
    if (!icon_prog) return;
    static int full[3];
    static unsigned frame;
    if (frame++ % 20 == 0) {
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        for (int i = 0; i < 3; i++) full[i] = item_slot_full(bt, i);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    }
    if (!full[0] && !full[1] && !full[2]) return;
    const LayoutRect *r = &l->r[SCREEN_TOP];
    float u = r->h / 240.0f, k = 0.7f * u;   /* window pixels per 3DS pixel; the icons' scale */
    float left = r->x + 6 * u, cy = r->y + 6 * u + 32.0f * k;   /* upper-left corner, 6 px in */
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(icon_prog);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bt->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    for (int i = 0; i < 3; i++) {   /* X, then Y, then B, packed into the upper-left corner */
        if (!full[i]) continue;
        const ItemSlot *s = &item_slots[i];
        float left_ext = (s->cx - (s->lx - s->lr)) * k;   /* badge extends further left than the disc */
        float cx = left + left_ext;
        icon_disc(l, s->cx, s->cy, s->r, cx, cy, s->r * k);
        icon_disc(l, s->lx, s->ly, s->lr, cx + (s->lx - s->cx) * k, cy + (s->ly - s->cy) * k, s->lr * k);
        left = cx + s->r * k + 3.0f * k;
    }
    glDisable(GL_BLEND);
    glUseProgram(blit_prog);
}

static void plat_single_screen_set(int on) {
    g_layout_cfg.single_screen = on != 0;
    g_layout_cfg.show_bottom = 0;
    g_layout_cfg.ss_slide = g_layout_cfg.ss_info = 0;
    g_ss_front = 0;
    ss_pause_set(0);
    if (on) {
        /* always one window: join separate windows (not saved: turning the mode off restores
         * them) and size it for one screen */
        if (g_separate) plat_set_windows(0, 0);
        if (!(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
            int tw, th;
            plat_separate_size(SCREEN_TOP, &tw, &th);
            plat_set_size_restored(win, tw, th);
        }
    } else if (g_layout_cfg.separate && !g_separate) {
        plat_set_windows(1, 0);
    } else if (!g_separate && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        plat_set_size_restored(win, g_joined_w, g_joined_h);
    }
    plat_windows_visibility();
    plat_layout_changed();
    fprintf(stderr, "layout: single-screen mode %s\n", on ? "on (Tab / right-stick click: other screen)" : "off");
}
/* widescreen (layout.cfg widescreen, F10, Esc menu > Video): a 16:9 top screen. The renderer
 * draws the top screen LAYOUT_WIDE_TOP_W wide and the game widens its projections to match
 * (render.c albw_ws_factor): more of the world at the sides, nothing stretched. */
static int g_ws_pending;   /* 1 off, 2 on: applied between frames (plat_frame_end_hook) */
static void plat_widescreen_apply(int on);
static void plat_widescreen_set(int on) {
    g_ws_pending = on ? 2 : 1;
    if (!render_ready()) { g_ws_pending = 0; plat_widescreen_apply(on); }
}
/* zoom out (layout.cfg zoom, Esc menu > Video, PageUp / PageDown, Ctrl + mouse wheel): the game builds its
 * top-screen projections for a wider view (gameplay/view_projection.c) */
static float g_view_zoom = 1.0f;   /* the value in use; follows the setting between frames */
float albw_view_zoom(void) { return g_view_zoom; }
static uint64_t g_zoom_shown_ns;   /* the on-screen bar is up for a moment after a change while playing */
static int plat_zoom_set(int percent) {
    if (percent < LAYOUT_ZOOM_MIN) percent = LAYOUT_ZOOM_MIN;
    if (percent > LAYOUT_ZOOM_MAX) percent = LAYOUT_ZOOM_MAX;
    if (percent == g_layout_cfg.zoom) return 0;
    g_layout_cfg.zoom = percent;
    plat_layout_changed();
    fprintf(stderr, "layout: zoom %d %%\n", percent);
    return 1;
}
static void plat_zoom_key(int step) {
    plat_zoom_set(g_layout_cfg.zoom + step);
    g_zoom_shown_ns = plat_ticks_ns();
}
/* render.c render_frame_end: after the present, before the next frame's game update builds its
 * projections (pumping events can happen mid-frame) */
void plat_frame_end_hook(void) {
    g_view_zoom = (float)g_layout_cfg.zoom / 100.0f;
    if (!g_ws_pending) return;
    int on = g_ws_pending == 2;
    g_ws_pending = 0;
    if (on != g_layout_cfg.widescreen) plat_widescreen_apply(on);
}
static void plat_widescreen_apply(int on) {
    g_layout_cfg.widescreen = on != 0;
    int old_w = TOP_W;
    int w = on ? LAYOUT_WIDE_TOP_W : 400;
    layout_set_top_w(w);
    render_set_widescreen(w);
    Target *t = &screens[SCREEN_TOP];
    glDeleteFramebuffers(1, &t->fbo);
    glDeleteRenderbuffers(1, &t->depth);
    glDeleteTextures(1, &t->color);
    target_init(t, TOP_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_joined_w = TOP_W * cfg.scale;
    SDL_Window *tw = win;   /* the top screen's window in both modes */
    if (!(SDL_GetWindowFlags(tw) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        int ww, wh;
        if (g_separate || g_layout_cfg.single_screen) {
            /* keep the user's window size, only widened / narrowed with the screen */
            LayoutWindowGeom *gw = &g_layout_cfg.window[SCREEN_TOP];
            if (gw->has_size) gw->w = (int)((long)gw->w * w / old_w);
            plat_separate_size(SCREEN_TOP, &ww, &wh);
            if (!(g_layout_cfg.single_screen && g_layout_cfg.show_bottom))   /* bottom shown: its size stays */
                plat_set_size_restored(tw, ww, wh);
        } else {
            plat_set_size_restored(tw, g_joined_w, g_joined_h);
        }
    }
    plat_layout_changed();
    fprintf(stderr, "layout: widescreen %s (top screen %dx240)\n", on ? "on" : "off", w);
}
/* Esc > File > Reset game: like the console's reset, the game starts over from the boot (what was
 * not saved in game is lost; save files and save states stay). Two presses within 3 s. The
 * process restarts itself (same arguments, environment and working directory): a clean boot,
 * nothing of the running game's memory or threads carried over. */
extern char **albw_argv;
static uint64_t g_reset_armed_ns;
static int plat_reset_armed(void) { return g_reset_armed_ns && plat_ticks_ns() - g_reset_armed_ns < 3000000000ull; }
static void plat_restart(void) {
    fprintf(stderr, "menu: restarting\n");
    fflush(NULL);
    plat_shutdown();
#ifdef ALBW_ANDROID
    {   /* the activity's albwRestart (packaging/android/java): another process ends this one and
         * starts the game again; wait for it */
        JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
        jobject act = (jobject)SDL_GetAndroidActivity();
        jclass cls = env && act ? (*env)->GetObjectClass(env, act) : NULL;
        jmethodID m = cls ? (*env)->GetMethodID(env, cls, "albwRestart", "()V") : NULL;
        if (m) {
            (*env)->CallVoidMethod(env, act, m);
            for (int i = 0; i < 100; i++) SDL_Delay(100);
        }
        fprintf(stderr, "menu: restart failed: start the game again\n");
        _exit(0);
    }
#endif
    const char *exe = getenv("ALBW_EXE");
    if (exe && *exe) {   /* started through a bundled loader (/proc/self/exe): the loader again, then the program */
        int argc = 0;
        while (albw_argv[argc]) argc++;
        char **av = calloc((size_t)argc + 2, sizeof *av);
        if (av) {
            av[0] = "/proc/self/exe";
            av[1] = (char *)exe;
            for (int i = 1; i < argc; i++) av[i + 1] = albw_argv[i];
            execv("/proc/self/exe", av);
        }
    } else
        execv("/proc/self/exe", albw_argv);
    fprintf(stderr, "menu: restart failed (%s)\n", strerror(errno));
    _exit(1);
}
static void plat_reset_press(void) {
    if (!plat_reset_armed()) { g_reset_armed_ns = plat_ticks_ns(); return; }
    fprintf(stderr, "menu: reset game\n");
    plat_restart();
}
static void plat_single_screen_flip(void) {
    if (!g_layout_cfg.single_screen) return;
    g_layout_cfg.show_bottom ^= 1;
    g_ss_front = 0;   /* a manual flip takes over from the file-select switch */
    if (!g_layout_cfg.show_bottom) ss_pause_set(0);
    extern long g_plat_frames;
    if (getenv("ALBW_SEL_TRACE")) fprintf(stderr, "selector: f=%ld single-screen shows the %s screen\n", g_plat_frames, g_layout_cfg.show_bottom ? "bottom" : "top");
    plat_windows_visibility();
    plat_layout_update();
    plat_layout_title();
}

static void plat_layout_cursor(int which) {
    static const SDL_SystemCursor ids[4] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_MOVE,
                                            SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE};
    if (!g_layout_cursor[which]) g_layout_cursor[which] = SDL_CreateSystemCursor(ids[which]);
    if (g_layout_cursor[which]) SDL_SetCursor(g_layout_cursor[which]);
}

/* F12: save both screens (the last finished frame) to ~/.local/share/lorule/screenshots/
 * shot_<time>_top.ppm / _bottom.ppm. Kept out of plat_end_frame (save states record its code). */
static void __attribute__((noinline)) plat_screenshot_now(void) {
    const char *home = getenv("HOME"), *xdg = getenv("XDG_DATA_HOME");
    char dir[600];
    if (xdg && *xdg) snprintf(dir, sizeof dir, "%s/lorule/screenshots", xdg);
    else snprintf(dir, sizeof dir, "%s/.local/share/lorule/screenshots", home ? home : ".");
    char cmd[700];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", dir);
    if (system(cmd) != 0) return;
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tmv);
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        unsigned char *px = malloc((size_t)t->w * t->h * 4);
        if (!px) return;
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glReadPixels(0, 0, t->w, t->h, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
        char path[760];
        snprintf(path, sizeof path, "%s/shot_%s_%s.ppm", dir, stamp, i ? "bottom" : "top");
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", t->w, t->h);
            for (int y = t->h - 1; y >= 0; y--)
                for (int x = 0; x < t->w; x++) fwrite(px + ((size_t)y * t->w + x) * 4, 1, 3, f);
            fclose(f);
            fprintf(stderr, "screenshot: %s\n", path);
        }
        free(px);
    }
}

/* Layout keys and mouse editing. Returns 1 if the event was consumed (not passed to the game). */
static int plat_layout_event(const SDL_Event *e) {
    float pd = SDL_GetWindowPixelDensity(win);
    SDL_Keymod mod = SDL_GetModState();
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (e->key.key == SDLK_F5) {
            if (!e->key.repeat) {
                if (g_layout_cfg.single_screen) plat_single_screen_set(0);   /* F5 leaves single-screen mode */
                else plat_set_windows(!g_separate, 1);
            }
            return 1;
        }
        if (e->key.key == SDLK_F12) {   /* screenshot of both screens */
            if (!e->key.repeat) plat_screenshot_now();
            return 1;
        }
        if (e->key.key == SDLK_F10) {   /* widescreen on / off */
            if (!e->key.repeat) plat_widescreen_set(!g_layout_cfg.widescreen);
            return 1;
        }
        if (e->key.key == SDLK_PAGEDOWN || e->key.key == SDLK_PAGEUP) {   /* zoom out / back in (a held key repeats) */
            plat_zoom_key(e->key.key == SDLK_PAGEDOWN ? 10 : -10);
            return 1;
        }
        if (e->key.key == SDLK_F9) {   /* single-screen mode on / off */
            if (!e->key.repeat) plat_single_screen_set(!g_layout_cfg.single_screen);
            return 1;
        }
        if (e->key.key == SDLK_F2 && g_separate) {
            if (!e->key.repeat) plat_separate_cycle((mod & SDL_KMOD_SHIFT) != 0);
            return 1;
        }
        if (e->key.key == SDLK_F2) {
            if (!e->key.repeat) {
                int n = LAYOUT_PRESET_COUNT, step = (mod & SDL_KMOD_SHIFT) ? n - 1 : 1;
                g_layout_cfg.preset = (g_layout_cfg.preset + step) % n;
                plat_layout_changed();
            }
            return 1;
        }
        if (e->key.key == SDLK_F3) {
            if (!e->key.repeat) {
                if (g_separate) plat_set_windows(0, 1);  /* the editor arranges the joined window */
                g_layout_editing = !g_layout_editing;
                plat_layout_update();
                if (g_layout_editing) layout_make_custom(&g_layout_cfg, &g_layout);
                layout_edit_end(&g_layout_edit);
                plat_layout_cursor(0);
                plat_layout_changed();
            }
            return 1;
        }
        if (e->key.key == SDLK_F4 && g_separate) {
            if (!e->key.repeat) fprintf(stderr, "layout: F4 (swap) applies to the joined window (F5 joins)\n");
            return 1;
        }
        if (e->key.key == SDLK_F4) {
            if (!e->key.repeat) {
                if (g_layout_cfg.preset == LAYOUT_CUSTOM) g_layout_cfg.custom_front ^= 1;
                else g_layout_cfg.swap ^= 1;
                plat_layout_changed();
            }
            return 1;
        }
        if (e->key.key == SDLK_ESCAPE && g_layout_editing) {  /* leave the editor instead of quitting */
            g_layout_editing = 0;
            layout_edit_end(&g_layout_edit);
            plat_layout_cursor(0);
            plat_layout_changed();
            return 1;
        }
        return 0;
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
        plat_window_geom_event(e->window.windowID);
        return 0;
    case SDL_EVENT_MOUSE_WHEEL:   /* Ctrl + wheel: zoom (without Ctrl: the layout editor, below) */
        if ((mod & SDL_KMOD_CTRL) && !g_layout_editing && e->wheel.y != 0) {
            plat_zoom_key(e->wheel.y < 0 ? 5 : -5);
            return 1;
        }
        break;
    default:
        break;
    }
    if (g_separate) return 0;   /* the mouse only touches the bottom screen (plat_poll) */
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT && e->button.button != SDL_BUTTON_RIGHT) return g_layout_editing;
        if (!g_layout_editing && !(mod & SDL_KMOD_CTRL)) return 0;
        plat_layout_update();
        if (layout_edit_begin(&g_layout_edit, &g_layout_cfg, &g_layout, e->button.x * pd, e->button.y * pd, LAYOUT_HANDLE * pd,
                              e->button.button == SDL_BUTTON_RIGHT)) {
            plat_layout_title();
            return 1;
        }
        return g_layout_editing;
    case SDL_EVENT_MOUSE_MOTION:
        if (g_layout_edit.mode != LAYOUT_EDIT_NONE) {
            plat_layout_update();
            layout_edit_update(&g_layout_edit, &g_layout_cfg, &g_layout, e->motion.x * pd, e->motion.y * pd, (mod & SDL_KMOD_SHIFT) != 0,
                               (mod & SDL_KMOD_ALT) != 0);
            return 1;
        }
        if (g_layout_editing) {
            int s, c;
            plat_layout_update();
            int m = layout_edit_hit(&g_layout, e->motion.x * pd, e->motion.y * pd, LAYOUT_HANDLE * pd, &s, &c);
            plat_layout_cursor(m == LAYOUT_EDIT_RESIZE ? (c == 0 || c == 3 ? 2 : 3) : m == LAYOUT_EDIT_MOVE ? 1 : 0);
        }
        return 0;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (g_layout_edit.mode != LAYOUT_EDIT_NONE) {
            layout_edit_end(&g_layout_edit);
            plat_layout_changed();
            return 1;
        }
        return g_layout_editing;
    case SDL_EVENT_MOUSE_WHEEL:
        if (g_layout_editing && e->wheel.y != 0) {
            plat_layout_update();
            int s = layout_hit(&g_layout, e->wheel.mouse_x * pd, e->wheel.mouse_y * pd);
            if (s >= 0) {
                layout_edit_scale(&g_layout_cfg, &g_layout, s, e->wheel.y > 0 ? 1.1f : 1 / 1.1f);
                plat_layout_changed();
            }
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

/* editor overlay: outlines, corner handles and snap guides, drawn with scissored clears */
static void plat_layout_fill(int x, int y, int w, int h, float r, float g, float b) {
    if (w <= 0 || h <= 0) return;
    glScissor(x, g_layout.wh - (y + h), w, h);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void plat_layout_overlay(void) {
    float pd = SDL_GetWindowPixelDensity(win);
    int t = pd > 1.5f ? 3 : 2, hs = (int)(LAYOUT_HANDLE * pd);
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < 2; k++) {
        int s = g_layout.order[k];
        if (!g_layout.visible[s]) continue;
        int x = (int)g_layout.r[s].x, y = (int)g_layout.r[s].y, w = (int)g_layout.r[s].w, h = (int)g_layout.r[s].h;
        float cr = s ? 0.3f : 1.0f, cg = s ? 0.8f : 0.75f, cb = s ? 1.0f : 0.2f;  /* top amber, bottom blue */
        plat_layout_fill(x, y, w, t, cr, cg, cb);
        plat_layout_fill(x, y + h - t, w, t, cr, cg, cb);
        plat_layout_fill(x, y, t, h, cr, cg, cb);
        plat_layout_fill(x + w - t, y, t, h, cr, cg, cb);
        for (int c = 0; c < 4; c++)
            plat_layout_fill((c & 1 ? x + w : x) - hs / 2, (c & 2 ? y + h : y) - hs / 2, hs, hs, 1, 1, 1);
    }
    if (g_layout_edit.guide_x >= 0) plat_layout_fill((int)g_layout_edit.guide_x - 1, 0, 2, g_layout.wh, 1, 0.2f, 0.8f);
    if (g_layout_edit.guide_y >= 0) plat_layout_fill(0, (int)g_layout_edit.guide_y - 1, g_layout.ww, 2, 1, 0.2f, 0.8f);
    glDisable(GL_SCISSOR_TEST);
}

/* presented frames (plat_end_frame calls), the frame numbers of ALBW_SHOT and ALBW_PRESS */
long g_plat_frames; /* platform frame counter (also read by debug traces) */

/* ALBW_PRESS=<frame>:<button>[:<frames>][,...] (debug aid, headless runs): hold a 3DS button from
 * that presented frame on for <frames> frames (default 6). Buttons: A B X Y L R START SELECT UP
 * DOWN LEFT RIGHT; circle pad: CUP CDOWN CLEFT CRIGHT (full deflection + the direction bits,
 * combinable for diagonals). Example: ALBW_PRESS=1800:A,2400:START,3000:CUP:120 */
static uint32_t scripted_keys(void) {
    static const char *spec;
    static int init;
    if (!init) { init = 1; spec = getenv("ALBW_PRESS"); }
    if (!spec) return 0;
    static const struct { const char *name; uint32_t bit; } names[] = {
        {"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R},
        {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
        {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT},
        {"CUP", KEY_CPAD_UP}, {"CDOWN", KEY_CPAD_DOWN}, {"CLEFT", KEY_CPAD_LEFT}, {"CRIGHT", KEY_CPAD_RIGHT}};
    uint32_t keys = 0;
    for (const char *s = spec; *s;) {
        char *e;
        long f = strtol(s, &e, 10);
        if (e == s || *e != ':') break;
        const char *b = e + 1;
        size_t n = strcspn(b, ":,");
        long len = 6;
        const char *t = b + n;
        if (*t == ':') { len = strtol(t + 1, &e, 10); t = e; }
        for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
            if (strlen(names[k].name) == n && !strncmp(names[k].name, b, n) && g_plat_frames >= f &&
                g_plat_frames < f + len)
                keys |= names[k].bit;
        s = (*t == ',') ? t + 1 : t;
        if (!*t) break;
    }
    return keys;
}

/* ALBW_ROUTE (debug aid, headless runs): a closed-loop input script that steers Link by his real
 * position, so it reaches the same spot whatever the timing variance (blind ALBW_PRESS routes miss:
 * DIDNT_WORK iteration 17). Steps separated by ';', run one after another:
 *   at F            wait for presented frame F
 *   goto X Z [TOL]  circle pad towards world (X, Z) until within TOL (default 0.3); when Link stops
 *                   getting closer for 90 frames (walked into something) it prints "route: blocked"
 *                   and goes on; after 1800 frames it gives up (prints "route: FAILED", route stops)
 *   wait N          N frames
 *   press BTN [N]   hold a button (ALBW_PRESS names, incl. CUP..) N frames (default 6), then 1 frame off
 *   spawn NAME [DX DZ]  spawn actor profile NAME (e.g. EnemyKeese) at Link + (DX, 0, DZ) (default 0 2)
 *   profiles        list the registered actor profile names
 *   warp X Y Z      set Link's position (debug)
 *   event NAME      start a scripted sequence by flowchart entry name (debug)
 *   actors          list live actors (profile, position)
 *   touch X Y [N]   touch the bottom screen at (X, Y) (0..319, 0..239) for N frames (default 6), then
 *                   1 frame off
 *   save S | load S save state slot S
 *   log             print Link's position
 *   quit            leave the game
 * Link's position: the object of the player update 001EA96C (albw_dbg_player), +0x30 x / y / z
 * (the words its velocity step integrates).
 * Pad mapping (screen up = -Z, right = +X) can be flipped with ALBW_ROUTE_AXES=<sx><sz>, e.g. "+-".
 * ALBW_PLAYER_LOG=N prints the position every N frames. Example (yard state -> vane):
 *   ALBW_ROUTE='at 30;goto 4 12;goto 4 15 0.2;press CDOWN 10;press A;wait 120;save 9;quit' */
__attribute__((weak)) void *albw_dbg_player;
const float *albw_debug_player_pos(void);                         /* runtime/debug_spawn.c */
void *albw_debug_spawn(const char *name, float dx, float dz);
void albw_debug_list_profiles(void);
int albw_debug_preload(const char *name);
void albw_debug_list_actors(void);
void albw_debug_area_check(void);
static long g_spawn_wait = 45;   /* ALBW_SPAWN_WAIT: frames between the resource request and the create */
static const float *route_player_pos(void) {
    /* the game's own player position (00520FC0); the player-update object + 0x30 used before went
     * stale in Lorule Castle */
    const float *p = albw_debug_player_pos();
    if (p) return p;
    return albw_dbg_player ? (const float *)((const char *)albw_dbg_player + 0x30) : NULL;
}
static uint32_t route_button(const char *name, size_t n) {
    static const struct { const char *name; uint32_t bit; } names[] = {
        {"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R},
        {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
        {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT},
        {"CUP", KEY_CPAD_UP}, {"CDOWN", KEY_CPAD_DOWN}, {"CLEFT", KEY_CPAD_LEFT}, {"CRIGHT", KEY_CPAD_RIGHT}};
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
        if (strlen(names[k].name) == n && !strncmp(names[k].name, name, n)) return names[k].bit;
    return 0;
}
static int g_route_touch, g_route_tx, g_route_ty;   /* touch step: applied in plat_poll */
#include "debugtools.c"   /* warp / spawn: the Debug menu and the route steps */
/* returns the buttons to hold this frame; *pad_x / *pad_y get an analogue circle pad (or stay 0) */
static uint32_t route_step(int *pad_x, int *pad_y) {
    static const char *spec, *cur;
    static int init, sx = 1, sz = -1;
    static long t0 = -1, best_f;
    static float best_d;
    *pad_x = *pad_y = 0;
    if (!init) {
        init = 1;
        cur = spec = getenv("ALBW_ROUTE");
        const char *ax = getenv("ALBW_ROUTE_AXES");
        if (ax && ax[0] && ax[1]) { sx = ax[0] == '-' ? -1 : 1; sz = ax[1] == '-' ? -1 : 1; }
    }
    const char *pl = getenv("ALBW_PLAYER_LOG");   /* each call: a cached static comes back from save states */
    long log_every = pl ? atol(pl) : 0;
    const float *pp = route_player_pos();
    if (log_every > 0 && pp && g_plat_frames % log_every == 0)
        fprintf(stderr, "player f=%ld pos %.3f %.3f %.3f obj %p\n", g_plat_frames, pp[0], pp[1], pp[2], albw_dbg_player);
    if (!cur || !*cur) return 0;
    while (*cur == ';' || *cur == ' ') cur++;
    if (!*cur) return 0;
    char op[16] = {0}, arg[16] = {0};
    double a = 0, b = 0, c = 0;
    int n = sscanf(cur, " %15[^ ;]", op);
    const char *rest = cur + strcspn(cur, " ;");
    size_t len = strcspn(cur, ";");
    char step[128];
    snprintf(step, sizeof step, "%.*s", (int)(len < 127 ? len : 127), cur);
    if (t0 < 0) { t0 = g_plat_frames; best_d = 1e30f; best_f = g_plat_frames; }
    long el = g_plat_frames - t0;
    int done = 0;
    uint32_t keys = 0;
    (void)n;
    g_route_touch = 0;
    if (!strcmp(op, "touch")) {
        long hold = 6;
        int tx = 0, ty = 0;
        int k = sscanf(rest, " %d %d %ld", &tx, &ty, &hold);
        if (k < 3) hold = 6;
        if (el < hold) { g_route_touch = 1; g_route_tx = tx; g_route_ty = ty; }
        done = el >= hold + 1;
    } else if (!strcmp(op, "spawn")) {
        char nm[64] = {0};
        double dx = 0, dz = 2;
        sscanf(rest, " %63[^ ;] %lf %lf", nm, &dx, &dz);
        if (el == 0) { albw_debug_preload(nm); const char *w = getenv("ALBW_SPAWN_WAIT"); if (w) g_spawn_wait = atol(w); }
        if (el >= g_spawn_wait) { albw_debug_spawn(nm, (float)dx, (float)dz); done = 1; }
    } else if (!strcmp(op, "warp")) {   /* debug: set Link's position (x y z) */
        double wx = 0, wy = 0, wz = 0;
        sscanf(rest, " %lf %lf %lf", &wx, &wy, &wz);
        float *pp = (float *)albw_debug_player_pos();
        if (pp) { pp[0] = (float)wx; pp[1] = (float)wy; pp[2] = (float)wz; }
        fprintf(stderr, "route: warp to %.2f %.2f %.2f%s\n", wx, wy, wz, pp ? "" : " (no player)");
        done = 1;
    } else if (!strcmp(op, "scene")) {
        /* debug: scene COURSE SCENE POINT [TRANSITION] - SCENE as in the file names (DungeonEast3 = 3);
         * COURSE: a number or a name (FieldLight .. AttractionDark). See debugtools.c. */
        char cn[32] = "";
        int scene = 1, point = 0, tr = 0;
        sscanf(rest, " %31s %d %d %d", cn, &scene, &point, &tr);
        int course = -1;
        for (int i = 0; i < DBG_COURSES; i++)
            if (!strcasecmp(cn, dbg_courses[i].name)) course = i;
        if (course < 0 && cn[0] >= '0' && cn[0] <= '9') course = atoi(cn);
        extern char data_00709DF8[];
        if (course < 0 || !*(uint32_t *)data_00709DF8) {
            fprintf(stderr, "route: scene %s: %s\n", cn, course < 0 ? "unknown course" : "no scene manager");
        } else {
            int ok = dbg_warp(course, scene, point, tr);
            fprintf(stderr, "route: scene: course %d (%s) scene %d point %d transition %d: %s\n", course,
                    course < DBG_COURSES ? dbg_courses[course].name : "?", scene, point, tr,
                    ok ? "requested" : "refused");
        }
        done = 1;
    } else if (!strcmp(op, "event")) {   /* debug: start a flowchart entry (SCRIPTED_EVENTS.md) */
        extern int albw_debug_event(const char *name);
        char nm[128] = "";
        sscanf(rest, " %127[^; ]", nm);
        albw_debug_event(nm);
        done = 1;
    } else if (!strcmp(op, "speed")) {   /* speed <percent>: like ALBW_SPEED, after a state load (0 = unlimited) */
        g_dbg_speed = atoi(rest);
        done = 1;
    } else if (!strcmp(op, "reset")) {   /* Esc > File > Reset game (both presses) */
        plat_reset_press();
        plat_reset_press();
        done = 1;
    } else if (!strcmp(op, "actors")) {
        albw_debug_list_actors();
        done = 1;
    } else if (!strcmp(op, "profiles")) {
        albw_debug_list_profiles();
        done = 1;
    } else if (!strcmp(op, "at")) {
        done = g_plat_frames >= atol(rest);
    } else if (!strcmp(op, "wait")) {
        done = el >= atol(rest);
    } else if (!strcmp(op, "press") || !strcmp(op, "hold")) {   /* hold: no release frame after it */
        long hold = 6;
        int k = sscanf(rest, " %15[^ ;] %ld", arg, &hold);
        if (k < 1) hold = 6;
        uint32_t bit = 0;   /* "A+CDOWN": several buttons at once */
        for (const char *b = arg; *b;) {
            size_t n = strcspn(b, "+");
            bit |= route_button(b, n);
            b += n;
            if (*b == '+') b++;
        }
        if (el < hold) keys = bit;
        done = op[0] == 'h' ? el >= hold - 1 : el >= hold + 1;
        if (bit & (KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT) && el < hold) {
            *pad_x = (bit & KEY_CPAD_RIGHT ? 156 : 0) - (bit & KEY_CPAD_LEFT ? 156 : 0);
            *pad_y = (bit & KEY_CPAD_UP ? 156 : 0) - (bit & KEY_CPAD_DOWN ? 156 : 0);
        }
    } else if (!strcmp(op, "goto")) {
        c = 0.3;
        sscanf(rest, "%lf %lf %lf", &a, &b, &c);
        if (!pp) {
            if (el > 1800) { fprintf(stderr, "route: FAILED %s (no player)\n", step); cur = ""; return 0; }
        } else {
            float dx = (float)a - pp[0], dz = (float)b - pp[2];
            float d = sqrtf(dx * dx + dz * dz);
            if (d < best_d - 0.05f) { best_d = d; best_f = g_plat_frames; }
            if (d <= c) {
                fprintf(stderr, "route: reached (%.2f, %.2f) at f=%ld pos %.3f %.3f %.3f\n", a, b, g_plat_frames,
                        pp[0], pp[1], pp[2]);
                done = 1;
            } else if (el > 1800) {
                fprintf(stderr, "route: FAILED %s at f=%ld pos %.3f %.3f %.3f (timeout)\n", step,
                        g_plat_frames, pp[0], pp[1], pp[2]);
                cur = "";
                return 0;
            } else if (g_plat_frames - best_f > 90) {   /* walked into something: go on from here */
                fprintf(stderr, "route: blocked %s at f=%ld pos %.3f %.3f %.3f\n", step, g_plat_frames, pp[0],
                        pp[1], pp[2]);
                done = 1;
            } else {
                /* full deflection far away, slower in the last unit so it does not overshoot */
                float m = d > 1.0f ? 156.0f : 60.0f + 96.0f * d;
                float px = sx * dx / d * m, py = sz * dz / d * m;
                *pad_x = (int)px;
                *pad_y = (int)py;
                if (*pad_x > 40) keys |= KEY_CPAD_RIGHT;
                if (*pad_x < -40) keys |= KEY_CPAD_LEFT;
                if (*pad_y > 40) keys |= KEY_CPAD_UP;
                if (*pad_y < -40) keys |= KEY_CPAD_DOWN;
            }
        }
    } else if (!strcmp(op, "save") || !strcmp(op, "load")) {
        if (albw_ss_request) albw_ss_request(op[0] == 's' ? 1 : 2, atoi(rest));
        fprintf(stderr, "route: %s at f=%ld\n", step, g_plat_frames);
        done = 1;
    } else if (!strcmp(op, "log")) {
        {   /* + where: the scene manager's current {course, scene} (004EECD4: +0x18 / +0x1C, scene from 0) */
            extern char data_00709DF8[];
            uint32_t mgr = *(uint32_t *)data_00709DF8;
            if (mgr) fprintf(stderr, "route: f=%ld course %d scene %d (file %d)\n", g_plat_frames,
                             *(int8_t *)(uintptr_t)(mgr + 0x18), *(int32_t *)(uintptr_t)(mgr + 0x1C),
                             *(int32_t *)(uintptr_t)(mgr + 0x1C) + 1);
        }
        if (pp) fprintf(stderr, "route: f=%ld pos %.3f %.3f %.3f\n", g_plat_frames, pp[0], pp[1], pp[2]);
        else fprintf(stderr, "route: f=%ld no player\n", g_plat_frames);
        done = 1;
    } else if (!strcmp(op, "quit")) {
        fprintf(stderr, "route: quit at f=%ld\n", g_plat_frames);
        g_quit_req = 1;
        done = 1;
    } else {
        fprintf(stderr, "route: unknown step '%s', route stopped\n", step);
        cur = "";
        return 0;
    }
    if (done) { cur += len; t0 = -1; }
    return keys;
}

static int g_ss_swallow_b;   /* root pause menu closed via B: suppress B until released so gameplay does not act */
#include "selector.c"   /* single-screen bottom-screen selector (D-pad + A) */

int plat_poll(void) {
    if (g_quit_req) return 0;   /* "Quit game" in the Esc menu */
    uint32_t prev = in.held;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
#ifdef ALBW_ANDROID
        if (vpad_event(&e)) continue;   /* fingers: on-screen controls and the stylus */
#endif
        if (plat_layout_event(&e)) continue;  /* layout keys (F2-F4) and layout editing with the mouse */
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return 0;  /* either window */
        input_handle_event(&e);  /* controller hotplug, MENU/QUIT keys, binding capture */
    }
    /* buttons (keyboard kb, controllers gp), circle pad (+ its direction bits cp), C-stick,
     * motion, frontend menu: input.c, mapping from input.cfg */
    uint32_t kb, gp, cp;
    int quit_ev = !input_update(&in, &kb, &gp, &cp);
    {   /* ALBW_INPUT_TRACE=1: every change of the keyboard / controller button words (which source
         * pressed Start, Select, ...); read per call (a save state restores statics) */
        static uint32_t pkb, pgp;
        if ((kb != pkb || gp != pgp) && getenv("ALBW_INPUT_TRACE"))
            fprintf(stderr, "input: f=%ld keyboard %#x controller %#x%s%s\n", g_plat_frames, kb, gp,
                    ((kb | gp) & KEY_START) ? " START" : "", ((kb | gp) & KEY_SELECT) ? " SELECT" : "");
        pkb = kb; pgp = gp;
    }
    /* QUIT binding (Escape): the Esc menu, not an exit. The MENU binding (controller: Guide, or both
     * sticks clicked; F1) opens it as well: without a keyboard (Steam Deck) it was out of reach */
#ifdef ALBW_ANDROID
    if (vpad_menu_tap()) in.menu = 1;   /* the MENU button of the on-screen controls */
#endif
    {   /* ALBW_MENU_TEST=<frame> (debug): open the menu at that frame (menu.c screenshots each tab) */
        static long at = -2;
        if (at == -2) { const char *t = getenv("ALBW_MENU_TEST"); at = t ? atol(t) : -1; }
        if (at > 0 && g_plat_frames == at) { in.menu = 1; at = -1; }
    }
    {   /* ALBW_CRASH_TEST=<frame> (debug): crash on purpose at that frame, to check the crash report */
        static long at = -2;
        if (at == -2) { const char *t = getenv("ALBW_CRASH_TEST"); at = t ? atol(t) : -1; }
        if (at > 0 && g_plat_frames >= at) { at = -1; *(volatile int *)(uintptr_t)(g_plat_frames & 0) = 1; }
    }
    if (quit_ev || in.menu) {
        static int esc_quits = -1;
        if (esc_quits < 0) esc_quits = getenv("ALBW_ESC_QUITS") != NULL;
        if (esc_quits && quit_ev) return 0;
        g_menu_open = 1;
        g_menu_cur = 0;
        g_menu_sel = 0;
        g_menu_note[0] = 0;
    }
    if (in.screen) plat_single_screen_flip();
    if (g_geom_dirty_ns && plat_ticks_ns() - g_geom_dirty_ns > 500000000ull) {  /* moves settled */
        g_geom_dirty_ns = 0;
        if (layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
    }

    /* touch: left mouse button on the bottom screen, wherever the layout draws it (separate: in
     * the bottom window, in its own coordinates). A touch starts inside the screen and, while held,
     * follows the pointer clamped to the screen's edges (SDL captures the mouse while a button is
     * held, so the coordinates stay relative to the window the press started in). */
    static int touching;
    float mx, my;
    SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
    int tx, ty, inside, pressed;
    if (g_separate) {
        SDL_Window *mw = SDL_GetMouseFocus();
        Layout bl;
        int vis = win_bottom && mw == win_bottom && layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM);
        float pd = vis ? SDL_GetWindowPixelDensity(win_bottom) : 1;
        if (vis) plat_window_layout(SCREEN_BOTTOM, &bl);
        inside = vis && layout_to_screen(&bl, SCREEN_BOTTOM, mx * pd, my * pd, &tx, &ty);
        pressed = vis && (mb & SDL_BUTTON_LMASK);
    } else {
        float pd = SDL_GetWindowPixelDensity(win);
        plat_layout_update();
        inside = layout_to_screen(&g_layout, SCREEN_BOTTOM, mx * pd, my * pd, &tx, &ty);
        pressed = (mb & SDL_BUTTON_LMASK) && !g_layout_editing && g_layout_edit.mode == LAYOUT_EDIT_NONE &&
                  g_layout.visible[SCREEN_BOTTOM];
    }
#ifdef ALBW_DRM_LEASE
    if (g_lease) {
        pressed = inside = 0;
        plat_lease_touch(&pressed, &inside, &tx, &ty);
    }
#endif
    touching = pressed && (inside || touching);
    in.touch = touching;
    if (in.touch) {
        in.touch_x = tx;
        in.touch_y = ty;
    }
#ifdef ALBW_ANDROID
    {   /* on-screen controls: buttons, circle pad, and a finger on the bottom screen as the stylus */
        int vx, vy;
        if (vpad_touch(&vx, &vy)) in.touch = 1, in.touch_x = vx, in.touch_y = vy;
        int16_t px, py;
        if (vpad_stick(&px, &py) && abs(px) + abs(py) >= abs(in.cpad_x) + abs(in.cpad_y)) {
            in.cpad_x = px, in.cpad_y = py;
            cp = (px > 40 ? KEY_CPAD_RIGHT : 0) | (px < -40 ? KEY_CPAD_LEFT : 0) | (py > 40 ? KEY_CPAD_UP : 0) |
                 (py < -40 ? KEY_CPAD_DOWN : 0);
        }
        kb |= vpad_keys();
    }
#endif
    uint32_t sk = scripted_keys();
    if (sk & (KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT)) {  /* scripted circle pad */
        in.cpad_x = (int16_t)((sk & KEY_CPAD_RIGHT ? 156 : 0) - (sk & KEY_CPAD_LEFT ? 156 : 0));
        in.cpad_y = (int16_t)((sk & KEY_CPAD_UP ? 156 : 0) - (sk & KEY_CPAD_DOWN ? 156 : 0));
    }
    int rpx, rpy;
    uint32_t rk = route_step(&rpx, &rpy);   /* ALBW_ROUTE autopilot */
    dbg_tick();   /* warp / spawn asked for in the Debug menu */
    albw_debug_area_check();
    if (rpx || rpy) {
        in.cpad_x = (int16_t)rpx;
        in.cpad_y = (int16_t)rpy;
    }
    sk |= rk;
    if (g_route_touch) {   /* ALBW_ROUTE touch step */
        in.touch = 1;
        in.touch_x = g_route_tx;
        in.touch_y = g_route_ty;
    }
    in.held = kb | gp | cp | (in.touch ? KEY_TOUCH : 0) | sk;
    /* single-screen remaps only in the field (Link exists): at the title and the file select
     * Start goes to the game (straight to picking a save) and its own cursor works with the D-pad */
    /* in the field = the player update (001EA96C, it sets albw_dbg_player) ran within the last 10
     * seconds of frames: taken and cleared here. The Gear / Items menus and the Pause stop the field
     * for as long as they are open, so a short window flipped the screen back to the top while a
     * menu was up (it blinked); at the title after boot the player never ran at all. */
    static long field_frame = -100000;
    if (&albw_dbg_player && albw_dbg_player) { field_frame = g_plat_frames; albw_dbg_player = NULL; }
    int in_field = g_plat_frames - field_frame < 600;
    /* File select: the save list ("Select a file") is on the bottom screen, the top only previews
     * the highlighted file. In single-screen mode, Start or A at the title (no player yet)
     * brings the bottom screen up; the top comes back once the player update runs (a save was
     * loaded). The game keeps its buttons meanwhile (g_ss_front). */
    if (g_layout_cfg.single_screen) {
        uint32_t pressed = in.held & ~prev;
        /* at_title(), not "!in_field": during a long
         * cutscene (Yuga's speech) the player update pauses for over 10 s, and every A press to
         * advance the text flipped to the bottom screen - the map covered the scene (user). */
        if (pressed && getenv("ALBW_SEL_TRACE")) {
            const float *albw_debug_player_pos(void); const float *pp = albw_debug_player_pos();
            fprintf(stderr, "selector: f=%ld press, player %s %.3f %.3f %.3f\n", g_plat_frames, pp ? "yes" : "no", pp ? pp[0] : 0, pp ? pp[1] : 0, pp ? pp[2] : 0);
        }
        if (at_title() && !g_title_gone && !g_layout_cfg.show_bottom && pressed) {
            /* the bottom screen follows once the file list shows
               (title_composite). Before that the press was the boot / logo's and used to leave a blank screen. */
            g_title_pending = g_plat_frames ? g_plat_frames : 1;
        } else if (in_field && g_ss_front && g_plat_frames == field_frame) {
            plat_single_screen_flip();   /* clears g_ss_front */
        }
    }
    /* Start flips while the bottom screen is up (a menu may stay open any time) or in the field;
     * not at the title / file select, where Start belongs to the game. No automatic flip. */
    /* also outside the field once past the title: in a cutscene the player update stops (Mother
     * Maiamai: "tap the Maiamai Map icon on your Touch Screen") and Start went to the game's Pause,
     * leaving no way to reach the bottom screen without Tab (user) */
    if (g_layout_cfg.single_screen && !g_ss_front && (in_field || g_layout_cfg.show_bottom || !at_title())) {
        /* single-screen mode: Start brings the bottom screen (map, Gear, Items) up and back instead
         * of the game's Pause box; Select is the game's Start (Pause: Continue / Quit). The game
         * does not use Select on the field. */
        static int start_prev;
        int st = (in.held & KEY_START) != 0;
        if (st && !start_prev) {
            plat_single_screen_flip();
            if (g_layout_cfg.show_bottom && in_field) ss_pause_set(1);   /* Start in the field: the pause screen */
        }
        start_prev = st;
        in.held &= ~KEY_START;
        if (in.held & KEY_SELECT) in.held = (in.held & ~KEY_SELECT) | KEY_START;
    }
    int raw_b = (in.held & KEY_B) != 0;
    sel_input(&in);   /* bottom screen up in single-screen mode: D-pad moves the selector, A taps */
    if (g_ss_swallow_b) {
        if (!raw_b) g_ss_swallow_b = 0;
        else in.held &= ~KEY_B;
    }
    {
        extern long albw_ui_corner_frame;
        if (g_layout_cfg.single_screen && !g_layout_cfg.show_bottom && !g_ss_front && !at_title() &&
            g_game_frames - g_field_game_frame <= 2 && g_plat_frames - albw_ui_corner_frame > 1) {
            /* Single-screen field camera: move from controller D-pad to right analog stick (C-stick) */
            const uint32_t dpad = KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT;
            uint32_t ccam = (in.cstick_x > 40 ? KEY_DRIGHT : 0) | (in.cstick_x < -40 ? KEY_DLEFT : 0) |
                            (in.cstick_y > 40 ? KEY_DUP : 0) | (in.cstick_y < -40 ? KEY_DDOWN : 0);
            in.held = (in.held & ~(gp & dpad)) | (kb & dpad) | (sk & dpad) | ccam;
        }
    }
    if (g_ss_close_t0 >= 0) {
        /* the pause ended while the game's Gear / Items page was open (its field stopped): B (the page's
           Close) until the field runs again, 6 frames of every 40, at most 3 times */
        long t = g_game_frames - g_ss_close_t0;
        if (g_game_frames - g_field_game_frame <= 2 || t >= 120) g_ss_close_t0 = -1;
        else if (t % 40 < 6) in.held |= KEY_B;
    }
    if (g_ss_pause) {
        /* paused: a new tap on the bottom screen lets the game run to act on it (ss_pause_run); while the
           field would run only the tap reaches the game (no walking, sword or items behind the pause
           screen), in Gear / Items / Bell warp map everything passes through unless owned by selector */
        if (in.held & KEY_TOUCH) g_ss_resume = SS_RESUME;
        if (g_game_frames - g_field_game_frame <= 2) {
            in.held &= KEY_TOUCH;
            in.held &= ~(KEY_CPAD_RIGHT | KEY_CPAD_LEFT | KEY_CPAD_UP | KEY_CPAD_DOWN);
            in.cpad_x = in.cpad_y = 0;
            in.cstick_x = in.cstick_y = 0;
        }
    }
    in.down = in.held & ~prev;
    in.up = prev & ~in.held;
    return 1;
}

const PlatInput *plat_input(void) { return &in; }

void plat_screen_size(int screen, int *w, int *h) {
    *w = screens[screen].w;
    *h = screens[screen].h;
}

void plat_begin_screen(int screen) {
    Target *t = &screens[screen];
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
}

/* Debug screenshots: ALBW_SHOT=<frame>[,<frame>...] writes both screen targets as PPM files
 * (ALBW_SHOT_DIR, default ".") when plat_end_frame is called for the n-th time:
 * shot_<frame>_top.ppm / shot_<frame>_bottom.ppm (unrotated screen orientation). */
static void shot_maybe(void) {
    static long frame;
    static const char *spec;
    static int init;
    if (!init) { init = 1; spec = getenv("ALBW_SHOT"); }
    frame++;
    g_plat_frames = frame;
    { void albw_x87_guard(const char *, void *); albw_x87_guard("frame start", 0); }
    { /* ALBW_TRAP_FRAME=<n>: SIGTRAP once at presented frame n (gdb inspection of a given moment) */
        static long trap = -2;
        if (trap == -2) { const char *e = getenv("ALBW_TRAP_FRAME"); trap = e ? atol(e) : -1; }
        if (trap > 0 && frame == trap) raise(SIGTRAP);
    }
    if (!spec) return;
    int hit = 0;
    for (const char *s = spec; *s;) {
        char *e;
        long v = strtol(s, &e, 10);
        if (e == s) break;
        if (v == frame) hit = 1;
        s = (*e == ',') ? e + 1 : e;
    }
    if (!hit) return;
    const char *dir = getenv("ALBW_SHOT_DIR");
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        unsigned char *px = malloc((size_t)t->w * t->h * 4);
        if (!px) return;
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glReadPixels(0, 0, t->w, t->h, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
        char path[512];
        snprintf(path, sizeof path, "%s/shot_%ld_%s.ppm", dir ? dir : ".", frame, i ? "bottom" : "top");
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", t->w, t->h);
            for (int y = t->h - 1; y >= 0; y--)
                for (int x = 0; x < t->w; x++) fwrite(px + ((size_t)y * t->w + x) * 4, 1, 3, f);
            fclose(f);
            fprintf(stderr, "plat: wrote %s\n", path);
        }
        free(px);
    }
}

/* Single-screen mode, bottom screen up: the game shows the description of the Gear / Items entry picked on
 * the bottom screen in a window on the TOP screen, which is not shown. While that window is there
 * (its dark red title bar and pink body, sampled every 6 frames) the bottom screen moves aside and the
 * window's part of the top screen (LAYOUT_INFO_*) is drawn beside it (layout.c: Layout.info). */
static GLuint info_prog;
static const char *INFO_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex;\n"
    "void main(){ o = vec4(texture(tex, uv).rgb, 1.0); }\n";
static void info_check(void) {
    static unsigned frame;
    if (!g_layout_cfg.single_screen || !g_layout_cfg.show_bottom || g_ss_front || at_title()) { g_ss_info_want = 0; return; }
    if (frame++ % 6) return;
    const Target *tt = &screens[SCREEN_TOP];
    if (tt->w <= 0 || tt->h <= 0) return;
    int ox = (TOP_W - 400) / 2;
    static const int pts[4][2] = {{120, 37}, {60, 110}, {200, 110}, {340, 110}};
    uint8_t p[4][4];
    glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, tt->fbo);
    for (int i = 0; i < 4; i++)
        glReadPixels((ox + pts[i][0]) * tt->w / TOP_W, tt->h - 1 - pts[i][1] * tt->h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[i]);
    glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
    int bar = p[0][0] > 35 && p[0][0] < 120 && p[0][1] < 30 && p[0][2] < 30;
    int body = 1;
    for (int i = 1; i < 4; i++) body &= p[i][0] > 160 && p[i][1] > 55 && p[i][1] < 130 && p[i][2] > 45 && p[i][2] < 125;
    g_ss_info_want = bar && body;
}
static void info_composite(GLuint fbo, const Layout *l) {
    if (l->info.w <= 0 || l->info.h <= 0 || !l->visible[SCREEN_BOTTOM]) return;
    if (!info_prog) info_prog = gl_program(SEL_VS, INFO_FS);
    if (!info_prog) return;
    const Target *tt = &screens[SCREEN_TOP];
    float ox = (TOP_W - 400) / 2.0f;
    float uvr[4] = {(ox + LAYOUT_INFO_X) / TOP_W, 1.0f - (LAYOUT_INFO_Y + LAYOUT_INFO_H) / 240.0f,
                    (float)LAYOUT_INFO_W / TOP_W, LAYOUT_INFO_H / 240.0f};
    const LayoutRect *r = &l->info;
    float rect[4] = {r->x / l->ww * 2 - 1, 1 - (r->y + r->h) / l->wh * 2, r->w / l->ww * 2, r->h / l->wh * 2};
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glUseProgram(info_prog);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tt->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUniform4fv(glGetUniformLocation(info_prog, "rect"), 1, rect);
    glUniform4fv(glGetUniformLocation(info_prog, "uvr"), 1, uvr);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glUseProgram(blit_prog);
}

/* Single-screen pause: the game's frame is held here (from plat_end_frame) while the bottom screen is up
 * from Start and the field would run. The window keeps being drawn (the selector moves, the screens
 * slide), input is read as usual; a tap on the bottom screen (g_ss_resume), Start (the pause ends) or
 * Esc's menu end or interrupt the hold. Like menu_run: the game's other threads run meanwhile (music). */
static void plat_composite(const Layout *l);
static void menu_run(void);
static void ss_pause_run(void) {
    int held = 0;
    while (g_ss_pause && !g_ss_resume && g_layout_cfg.single_screen && g_layout_cfg.show_bottom && !g_separate &&
           g_game_frames - g_field_game_frame <= 2) {
        held = 1;
        if (!plat_poll()) { plat_shutdown(); _exit(0); }
        if (g_menu_open) menu_run();
        shot_maybe();   /* the platform's frame count goes on (debug scripts, screenshots) */
        plat_layout_update();
        SDL_GL_MakeCurrent(win, ctx);
        plat_composite(&g_layout);
        SDL_GL_SwapWindow(win);
        SDL_DelayNS(16000000ull);
    }
    if (held) next_frame_ns = plat_ticks_ns();   /* no catch-up burst after the pause */
}

/* draw the screens of layout l into the current window's default framebuffer */
static void plat_composite_to(GLuint fbo, const Layout *l) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, l->ww, l->wh);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(blit_prog);
    glBindVertexArray(blit_vao);
    GLint loc = glGetUniformLocation(blit_prog, "rect");
    GLint filter = g_layout_cfg.linear_filter ? GL_LINEAR : GL_NEAREST;
    for (int k = 0; k < 2; k++) {
        int i = l->order[k];
        if (!l->visible[i]) continue;
        float rect[4];
        layout_rect_ndc(l, i, rect);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, screens[i].color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glUniform4fv(loc, 1, rect);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    if (fbo == 0) info_check();
    info_composite(fbo, l);   /* single-screen: the top screen's description window beside the bottom one */
    sel_composite(l);   /* single-screen selector over the bottom screen (selector.c) */
    title_composite(l); /* single-screen title: "Press A" on the top screen, file list switch */
    items_composite(fbo, l);   /* single-screen: equipped items in the top screen's corner */
    if (fbo == 0 && !g_menu_open && g_zoom_shown_ns && l->visible[SCREEN_TOP]) {
        if (plat_ticks_ns() - g_zoom_shown_ns > 1500000000ull) g_zoom_shown_ns = 0;
        else menu_zoom_overlay(l->ww, l->wh, l->r[SCREEN_TOP].x, l->r[SCREEN_TOP].y, l->r[SCREEN_TOP].w, l->r[SCREEN_TOP].h);
    }
    {   /* debug: ALBW_WIN_SHOT=<frame>[,<frame>...] writes the composed window (both screens, selector, overlays) as
           win_<frame>.ppm in ALBW_SHOT_DIR (default .): ALBW_SHOT only saves the two screen targets */
        extern long g_plat_frames;
        static const char *spec; static int init;
        if (!init) { init = 1; spec = getenv("ALBW_WIN_SHOT"); }
        if (spec) {
            for (const char *q = spec; *q;) {
                char *e; long f = strtol(q, &e, 10);
                if (e == q) break;
                if (f == g_plat_frames && l->ww > 0 && l->wh > 0) {
                    const char *dir = getenv("ALBW_SHOT_DIR");
                    char path[800]; snprintf(path, sizeof path, "%s/win_%ld.ppm", dir ? dir : ".", f);
                    unsigned char *px = malloc((size_t)l->ww * l->wh * 4);
                    FILE *fp = px ? fopen(path, "wb") : NULL;
                    if (fp) {
                        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
                        glReadPixels(0, 0, l->ww, l->wh, 0x1908, 0x1401, px);
                        fprintf(fp, "P6\n%d %d\n255\n", l->ww, l->wh);
                        for (int y = l->wh - 1; y >= 0; y--)
                            for (int x = 0; x < l->ww; x++) fwrite(px + ((size_t)y * l->ww + x) * 4, 1, 3, fp);
                        fclose(fp);
                    }
                    free(px);
                }
                q = *e ? e + 1 : e;
            }
        }
    }
}

static void plat_composite(const Layout *l) { plat_composite_to(0, l); }


#include "menu.c"   /* Esc menu overlay (pauses the game inside plat_end_frame) */
#ifdef ALBW_ANDROID
#include "vpad.c"   /* on-screen controls */
#endif

/* debug: ALBW_FRAME_MS (kept out of plat_end_frame: its stack frame must stay as in older builds,
 * save states resume inside it) */
static __attribute__((noinline)) void frame_ms_trace(void) {
{   /* debug: ALBW_FRAME_MS=<ms>: log every frame that took longer (game + render, wall clock) */
    static long lim = -2;
    static uint64_t last;
    if (lim == -2) { const char *e = getenv("ALBW_FRAME_MS"); lim = e ? atol(e) : -1; }
    if (lim >= 0) {
        uint64_t now = SDL_GetTicksNS();
        extern unsigned long render_variant_builds, render_spec_builds;
        static unsigned long pb, ps; static uint64_t pt;
        RStats rs = render_stats();
        if (last && (now - last) / 1000000 > (uint64_t)lim) {
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            fprintf(stderr, "frame-ms: f=%ld %.1f ms end %ld.%09ld (shader variants built %lu, specialised programs %lu, textures uploaded %llu)\n",
                    g_plat_frames, (double)(now - last) / 1e6, (long)ts.tv_sec, (long)ts.tv_nsec,
                    render_variant_builds - pb, render_spec_builds - ps, (unsigned long long)(rs.tex_uploads - pt));
        }
        pb = render_variant_builds; ps = render_spec_builds; pt = rs.tex_uploads;
        last = now;
    }
}
}

void plat_end_frame(void) {
    frame_ms_trace();

    /* save / load state requests (keys, menu) run here: the main game thread still holds the app
     * core (released below for the swap). A load continues from the saved frame's same point. */
    if (albw_ss_request) {   /* ALBW_SS_AT=<frame>:save|load:<slot 1..>[,...] (debug, headless tests) */
        static const char *spec = (const char *)1;
        if (spec == (const char *)1) spec = getenv("ALBW_SS_AT");
        for (const char *q = spec; q && *q;) {
            char *e;
            long f = strtol(q, &e, 10);
            if (e == q || *e != ':') break;
            int op = !strncmp(e + 1, "save", 4) ? 1 : !strncmp(e + 1, "load", 4) ? 2 : 0;
            const char *c = strchr(e + 1, ':');
            int slot = c ? atoi(c + 1) - 1 : 0;
            if (op && f == g_plat_frames + 1) albw_ss_request(op, slot < 0 ? 0 : slot);
            q = strchr(e, ',');
            q = q ? q + 1 : NULL;
        }
    }
    if (albw_ss_frame_point) {
        albw_ss_frame_point();
        static const char *last;
        const char *msg = albw_ss_note ? albw_ss_note() : NULL;
        if (msg && msg[0] && msg != last) { last = msg; }
        {   /* show the outcome in the title for ~3 s */
            static char shown[200];
            static long until;
            if (msg && strcmp(msg, shown)) { snprintf(shown, sizeof shown, "%s", msg); until = 180; g_title_dirty = 1; }
            if (until > 0 && --until == 0) g_title_dirty = 1;
            g_title_msg = until > 0 ? shown : NULL;
        }
    }
    shot_maybe();
    prof_frame();
    SDL_Window *last;   /* presented after the block below starts: may wait for vsync */
    if (!g_separate) {
        plat_layout_update();
#ifdef ALBW_DRM_LEASE
        if (g_lease) {   /* the window shows the top screen alone, the panel the bottom one */
            int ww, wh;
            SDL_GetWindowSizeInPixels(win, &ww, &wh);
            layout_compute_single(&g_layout_cfg, SCREEN_TOP, ww, wh, &g_layout);
        }
#endif
        plat_composite(&g_layout);
#ifdef ALBW_ANDROID
        vpad_draw();
#endif
#ifdef ALBW_DRM_LEASE
        if (g_lease) plat_lease_draw();   /* after the top screen: the GPU draws the window first */
#endif
        if (g_layout_editing || g_layout_edit.mode != LAYOUT_EDIT_NONE) plat_layout_overlay();
        last = win;
    } else {
        /* one window per screen, one shared context: the window that does not wait for vsync
         * (plat_apply_vsync) is drawn and presented first, then the one that does */
        int vis[2] = {layout_separate_visible(&g_layout_cfg, SCREEN_TOP), layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM)};
        int order[2] = {vis[SCREEN_TOP] ? SCREEN_BOTTOM : SCREEN_TOP, vis[SCREEN_TOP] ? SCREEN_TOP : SCREEN_BOTTOM};
        last = NULL;
        for (int k = 0; k < 2; k++) {
            int s = order[k];
            if (!vis[s]) continue;
            Layout l;
            SDL_GL_MakeCurrent(plat_window_of(s), ctx);
            plat_window_layout(s, &l);
            plat_composite(&l);
            if (k == 0) SDL_GL_SwapWindow(plat_window_of(s));
            else last = plat_window_of(s);
        }
    }
    /* swap + pacing block the calling thread; when that is a game thread (os.c app-core
     * scheduling) the other game threads run meanwhile, as during a 3DS vblank wait */
    albw_sched_block_begin();
    if (last) SDL_GL_SwapWindow(last);
    if (g_want_render_scale && render_ready()) {   /* the start scale, once the renderer is up */
        if (g_want_render_scale != render_get_scale()) plat_apply_render_scale(g_want_render_scale);
        g_want_render_scale = 0;
    }
    {   /* ALBW_RESCALE_AT=<frame>:<scale> (debug): the Esc menu's Resolution change at that frame */
        static long at = -2; static int to;
        static long nf;
        if (at == -2) { const char *e = getenv("ALBW_RESCALE_AT"); at = e ? atol(e) : -1; to = e && strchr(e, ':') ? atoi(strchr(e, ':') + 1) : 0; }
        if (at > 0 && ++nf == at && render_ready()) plat_apply_render_scale(to);
    }
    if (g_menu_open) menu_run();   /* Esc menu: the game is paused here until it closes */
    {   /* single-screen pause (Start in the field): count the game's frames, hold the game while it would run the field */
        static unsigned seen;
        int was_away = g_game_frames - g_field_game_frame > 2;
        g_game_frames++;
        if (albw_player_updates != seen) {
            seen = albw_player_updates;
            g_field_game_frame = g_game_frames;
            if (g_ss_pause && was_away && g_ss_resume < SS_RESUME) g_ss_resume = SS_RESUME;
        }
        if (g_ss_resume > 0) g_ss_resume--;
        ss_pause_run();
    }

    /* 60 Hz pacing (on top of vsync, which may run at a different refresh rate); Debug > Speed
     * scales the period, unlimited skips the wait */
    uint64_t now = plat_ticks_ns();
    {   /* ALBW_SPEED=<percent>[:<frame>] (debug, e.g. tools/boot_save.sh): the start speed (0 =
         * unlimited), back to 100 % at <frame> */
        static int init; static long until = -1, nf;
        if (!init) {
            init = 1;
            const char *e = getenv("ALBW_SPEED");
            if (e) { g_dbg_speed = atoi(e); until = strchr(e, ':') ? atol(strchr(e, ':') + 1) : -1; }
        }
        if (until > 0 && ++nf == until) g_dbg_speed = 100;
    }
    if (g_dbg_speed > 0) {
        next_frame_ns += 1666666700ull / (uint64_t)g_dbg_speed;
        if (next_frame_ns > now) SDL_DelayNS(next_frame_ns - now);
        else if (now - next_frame_ns > 100000000ull) next_frame_ns = now;
    } else next_frame_ns = now;
    {   /* Debug > Show FPS: game frames per second in the window title, updated twice a second */
        static uint64_t t0; static int n, shown;
        n++;
        uint64_t t = plat_ticks_ns();
        if (!t0) t0 = t;
        if (t - t0 >= 500000000ull || shown != g_dbg_show_fps || g_title_dirty) {
            int len = 0;
            g_title_fps[0] = 0;
            if (g_dbg_show_fps) len = snprintf(g_title_fps, sizeof g_title_fps, " - %.1f fps", n * 1e9 / (double)(t - t0 ? t - t0 : 1));
            if (g_title_msg && len >= 0 && (size_t)len < sizeof g_title_fps)
                snprintf(g_title_fps + len, sizeof g_title_fps - (size_t)len, "  [%s]", g_title_msg);
            if (g_dbg_show_fps || shown || g_title_dirty) plat_layout_title();
            g_title_dirty = 0;
            shown = g_dbg_show_fps;
            t0 = t;
            n = 0;
        }
    }
    albw_sched_block_end();
}
