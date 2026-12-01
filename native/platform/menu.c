/* The Esc / F1 menu of the SDL backend (#included by platform.c after its layout section).
 *
 * The QUIT binding (Escape) and the MENU binding (F1; controller: LT + RT, Guide, or both sticks clicked; input.cfg)
 * open it instead of ending the game; closing the window still quits. While it is open the game is paused:
 * plat_end_frame() runs menu_run(), which keeps redrawing the last game frame with the menu on top and handles input
 * until it closes (the game thread is blocked like during a vblank wait).
 *
 * The menu is Trirod's settings window (native/ui/menu_ui.cpp, Dear ImGui): tabs Controls (device, one row per
 * input.cfg action, language), Video (fullscreen, single screen, widescreen, zoom, resolution, textures, filter),
 * Audio (volume, muffle when paused) and Quit (to the title screen / to the desktop). This file holds what those rows
 * show and do (native/ui/menu_ui.h: lorule_*), binding capture, and the bitmap-font text still drawn over the game
 * outside the menu (the single-screen title hint, the zoom bar): native/platform/menu_font.h. */
#include "menu_font.h"
#include "../ui/menu_ui.h"

/* g_menu_open, g_quit_req, g_menu_note: declared at the top of platform.c */
static int g_bind_pad;        /* Controls: 0 keyboard, 1 controller */
static int g_bind_wait = -1;  /* Controls: action waiting for a key / button */

/* ------------------------------------------------------------------ bitmap text (outside the menu) */
typedef struct { float x, y, u, v, r, g, b, a; } MenuVtx;
#define MENU_MAX_VTX (6 * 512)
static MenuVtx menu_vtx[MENU_MAX_VTX];
static int menu_nv;
static GLuint menu_prog, menu_vao, menu_vbo, menu_tex;
static GLint menu_loc_size;

static const char *MENU_VS =
    "#version 330 core\n"
    "layout(location=0) in vec2 pos; layout(location=1) in vec2 uv; layout(location=2) in vec4 col;\n"
    "uniform vec4 size; out vec2 v_uv; out vec4 v_col;\n"
    "void main() { gl_Position = vec4(pos.x / size.x * 2.0 - 1.0, 1.0 - pos.y / size.y * 2.0, 0.0, 1.0);\n"
    "  v_uv = uv; v_col = col; }\n";
static const char *MENU_FS =
    "#version 330 core\n"
    "in vec2 v_uv; in vec4 v_col; uniform sampler2D tex; out vec4 o;\n"
    "void main() { o = vec4(v_col.rgb, v_col.a * texture(tex, v_uv).r); }\n";

static void menu_gl_init(void) {
    if (menu_prog) return;
    menu_prog = gl_program(MENU_VS, MENU_FS);
    menu_loc_size = glGetUniformLocation(menu_prog, "size");
    glUseProgram(menu_prog);
    glUniform1i(glGetUniformLocation(menu_prog, "tex"), 0);
    glGenVertexArrays(1, &menu_vao);
    glGenBuffers(1, &menu_vbo);
    glBindVertexArray(menu_vao);
    glBindBuffer(GL_ARRAY_BUFFER, menu_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof menu_vtx, NULL, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVtx), (void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVtx), (void *)(2 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(MenuVtx), (void *)(4 * sizeof(float)));
    glBindVertexArray(0);
    glGenTextures(1, &menu_tex);
    glBindTexture(GL_TEXTURE_2D, menu_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x8229 /* GL_R8 */, MENU_FONT_ATLAS_W, MENU_FONT_ATLAS_H, 0, 0x1903 /* GL_RED */,
                 GL_UNSIGNED_BYTE, menu_font_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

/* one quad: atlas cell `c` (32..127; 127 = solid) stretched over (x, y, w, h) */
static void menu_quad(float x, float y, float w, float h, int c, float r, float g, float b, float a) {
    if (menu_nv + 6 > MENU_MAX_VTX || c < 32 || c > 127) return;
    int i = c - 32;
    float u0 = (float)((i % 16) * MENU_FONT_W) / MENU_FONT_ATLAS_W, v0 = (float)((i / 16) * MENU_FONT_H) / MENU_FONT_ATLAS_H;
    float u1 = u0 + (float)MENU_FONT_W / MENU_FONT_ATLAS_W, v1 = v0 + (float)MENU_FONT_H / MENU_FONT_ATLAS_H;
    if (c == 127) {   /* sample the middle of the solid cell: no filtering at its edges */
        u0 = u1 = (u0 + u1) * 0.5f;
        v0 = v1 = (v0 + v1) * 0.5f;
    }
    MenuVtx q[4] = {{x, y, u0, v0, r, g, b, a}, {x + w, y, u1, v0, r, g, b, a}, {x, y + h, u0, v1, r, g, b, a},
                    {x + w, y + h, u1, v1, r, g, b, a}};
    static const int idx[6] = {0, 1, 2, 2, 1, 3};
    for (int k = 0; k < 6; k++) menu_vtx[menu_nv++] = q[idx[k]];
}
static void menu_rect(float x, float y, float w, float h, float r, float g, float b, float a) {
    menu_quad(x, y, w, h, 127, r, g, b, a);
}
static void menu_text(float x, float y, float s, const char *t, float r, float g, float b, float a) {
    for (; *t; t++, x += MENU_FONT_W * s)
        if (*t != ' ') menu_quad(x, y, MENU_FONT_W * s, MENU_FONT_H * s, (unsigned char)*t, r, g, b, a);
}
static void menu_flush(int ww, int wh) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(menu_prog);
    glUniform4fv(menu_loc_size, 1, (float[4]){(float)ww, (float)wh, 0, 0});
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, menu_tex);
    glBindVertexArray(menu_vao);
    glBindBuffer(GL_ARRAY_BUFFER, menu_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(menu_nv * sizeof(MenuVtx)), menu_vtx);
    glDrawArrays(GL_TRIANGLES, 0, menu_nv);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

/* single-screen mode at the title: the game's "Press A" prompt is on the bottom screen, which is not shown, so
 * say it on the top screen (platform.c title_composite). (rx, ry, rw, rh) = the top screen in the window. */
static void menu_title_hint(int ww, int wh, float rx, float ry, float rw, float rh) {
    static const char *const txt = "Press A or Enter to start";
    menu_gl_init();
    float s = rw / (MENU_FONT_W * 44.0f);
    if (s < 1.0f) s = 1.0f;
    float w = (float)strlen(txt) * MENU_FONT_W * s, h = MENU_FONT_H * s;
    float x = rx + (rw - w) * 0.5f, y = ry + rh * 0.80f;
    menu_nv = 0;
    menu_rect(x - 8 * s, y - 5 * s, w + 16 * s, h + 10 * s, 0.0f, 0.0f, 0.0f, 0.55f);
    menu_text(x, y, s, txt, 1.0f, 0.85f, 0.45f, 1.0f);
    menu_flush(ww, wh);
}

/* the zoom bar over the running game, for a moment after PageDown / PageUp / Ctrl + wheel */
#define ZOOM_BAR_AT 15
#define ZOOM_BAR_CHARS 20
static void menu_zoom_overlay(int ww, int wh, float rx, float ry, float rw, float rh) {
    menu_gl_init();
    float s = rw / (MENU_FONT_W * 50.0f);
    if (s < 0.8f) s = 0.8f;
    float cw = MENU_FONT_W * s, th = MENU_FONT_H * s, w = (ZOOM_BAR_AT + ZOOM_BAR_CHARS + 7) * cw;
    float x = rx + (rw - w) * 0.5f, y = ry + rh * 0.06f;   /* the top: the hearts are at the bottom */
    char buf[96];
    snprintf(buf, sizeof buf, "Zoom out%*s%3d %%", ZOOM_BAR_AT - 8 + ZOOM_BAR_CHARS + 2, "", g_layout_cfg.zoom);
    menu_nv = 0;
    menu_rect(x - cw, y - 6 * s, w + 2 * cw, th + 12 * s, 0.0f, 0.0f, 0.0f, 0.65f);
    menu_text(x, y, s, buf, 1.0f, 0.95f, 0.85f, 1.0f);
    float bx = x + ZOOM_BAR_AT * cw, by = y + th * 0.5f, bw = ZOOM_BAR_CHARS * cw;
    float at = bx + bw * (float)(g_layout_cfg.zoom - LAYOUT_ZOOM_MIN) / (LAYOUT_ZOOM_MAX - LAYOUT_ZOOM_MIN);
    menu_rect(bx, by - 2.5f * s, bw, 5 * s, 0.35f, 0.38f, 0.42f, 1);
    menu_rect(bx, by - 2.5f * s, at - bx, 5 * s, 0.85f, 0.70f, 0.25f, 1);
    menu_rect(at - 3 * s, by - 8 * s, 6 * s, 16 * s, 1.0f, 0.92f, 0.65f, 1);
    menu_flush(ww, wh);
}

/* ------------------------------------------------------------------ what the menu's rows show and do */
static int menu_fullscreen(void) { return (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0; }

int lorule_opt_get(int opt) {
    switch (opt) {
    case LO_FULLSCREEN: return menu_fullscreen();
    case LO_SINGLE: return g_layout_cfg.single_screen;
    case LO_SS_ITEMS: return g_layout_cfg.ss_items;
    case LO_WIDE: return g_layout_cfg.widescreen;
    case LO_ZOOM: return g_layout_cfg.zoom;
    case LO_RES: return render_get_scale();
    case LO_TEXTURES: return g_layout_cfg.tex_upscale >= 4 ? 2 : g_layout_cfg.tex_upscale >= 2 ? 1 : 0;
    case LO_FILTER: return !g_layout_cfg.linear_filter;
    case LO_VOLUME: return g_layout_cfg.volume;
    case LO_MUFFLE: return g_layout_cfg.pause_muffle;
    case LO_LANG: return (unsigned)g_layout_cfg.language < 6 ? g_layout_cfg.language : 0;
    case LO_BIND_DEV: return g_bind_pad;
    }
    return 0;
}

void lorule_opt_set(int opt, int v) {
    g_menu_note[0] = 0;
    switch (opt) {
    case LO_FULLSCREEN:
        g_layout_cfg.fullscreen = v != 0;
        SDL_SetWindowFullscreen(win, g_layout_cfg.fullscreen);
        plat_layout_changed();   /* saved: the next start is full screen too */
        break;
    case LO_SINGLE: plat_single_screen_set(v); break;
    case LO_SS_ITEMS: g_layout_cfg.ss_items = v != 0; plat_layout_changed(); break;
    case LO_WIDE: plat_widescreen_set(v); break;
    case LO_ZOOM: plat_zoom_set(v); break;
    case LO_RES:
        if (v < 1 || v > 8) break;
        plat_apply_render_scale(v);   /* renderer surfaces and the screen targets */
        g_layout_cfg.render_scale = render_get_scale();
        plat_layout_changed();
        break;
    case LO_TEXTURES: g_layout_cfg.tex_upscale = v >= 2 ? 4 : v == 1 ? 2 : 0; plat_layout_changed(); break;
    case LO_FILTER: g_layout_cfg.linear_filter = !v; plat_layout_changed(); break;
    case LO_VOLUME:
        g_layout_cfg.volume = v < 0 ? 0 : v > 200 ? 200 : v;
        plat_audio_settings();
        plat_layout_changed();
        break;
    case LO_MUFFLE: g_layout_cfg.pause_muffle = v != 0; plat_audio_settings(); plat_layout_changed(); break;
    case LO_LANG:   /* the text archive loads at start-up: saved now, used after a restart */
        g_layout_cfg.language = (unsigned)v < 6 ? v : 0;
        if (layout_save(&g_layout_cfg, NULL) == 0) snprintf(g_menu_note, sizeof g_menu_note, "Language saved: used after Quit > Quit to Title Screen");
        else snprintf(g_menu_note, sizeof g_menu_note, "Cannot save the language setting");
        break;
    case LO_BIND_DEV: g_bind_pad = v != 0; g_bind_wait = -1; break;
    }
}

static const char *bind_action_label(int a) {
    static const char *const L[IN_ACTION_COUNT] = {
        "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Start", "Select",
        "D-pad up", "D-pad down", "D-pad left", "D-pad right",
        "Circle pad up", "Circle pad down", "Circle pad left", "Circle pad right",
        "C-stick up", "C-stick down", "C-stick left", "C-stick right",
        "Input menu", "Esc menu", "Other screen"};
    return (unsigned)a < IN_ACTION_COUNT ? L[a] : "?";
}
int lorule_bind_count(void) { return IN_ACTION_COUNT; }
const char *lorule_bind_label(int a) { return bind_action_label(a); }
void lorule_bind_value(int a, char *buf, int n) {
    if (a == g_bind_wait) { snprintf(buf, (size_t)n, "Press a %s...", g_bind_pad ? "button" : "key"); return; }
    InputConfig c;
    input_get_config(&c);
    const char *b = g_bind_pad ? c.pad.bind[a] : c.key[a];
    snprintf(buf, (size_t)n, "%s", b[0] ? b : "-");
}
void lorule_bind_start(int a) { if ((unsigned)a < IN_ACTION_COUNT) g_bind_wait = a; }
int lorule_bind_waiting(void) { return g_bind_wait; }

/* set (or clear: name "") the binding of action a for the current device and save input.cfg */
static void bind_set(int a, const char *name) {
    InputConfig c;
    input_get_config(&c);
    char *dst = g_bind_pad ? c.pad.bind[a] : c.key[a];
    snprintf(dst, IN_BIND_LEN, "%s", name);
    if (input_set_config(&c) == 0 && input_save(NULL) == 0)
        snprintf(g_menu_note, sizeof g_menu_note, name[0] ? "%s = %s (saved)" : "%s cleared (saved)", bind_action_label(a), name);
    else
        snprintf(g_menu_note, sizeof g_menu_note, "Cannot save: %s", input_last_error());
}
void lorule_bind_reset(void) {
    InputConfig c, d;
    input_get_config(&c);
    input_defaults(&d);
    for (int a = 0; a < IN_ACTION_COUNT; a++) {
        if (g_bind_pad) memcpy(c.pad.bind[a], d.pad.bind[a], IN_BIND_LEN);
        else memcpy(c.key[a], d.key[a], IN_BIND_LEN);
    }
    if (input_set_config(&c) == 0 && input_save(NULL) == 0) snprintf(g_menu_note, sizeof g_menu_note, "Defaults restored (saved)");
    else snprintf(g_menu_note, sizeof g_menu_note, "Cannot save: %s", input_last_error());
}

const char *lorule_menu_note(void) { return g_menu_note; }
void lorule_menu_close(void) { g_menu_open = 0; g_bind_wait = -1; }
int lorule_in_game(void) { return !at_title(); }
void lorule_to_title(void) { g_menu_open = 0; plat_reset_press(); plat_reset_press(); }   /* both presses: restart */
void lorule_quit(void) { g_quit_req = 1; g_menu_open = 0; }
const char *lorule_version(void) { const char *v = getenv("ALBW_VERSION"); return v && *v ? v : ""; }

/* ------------------------------------------------------------------ input while the menu is open */
static void menu_event(const SDL_Event *e) {
    if (g_bind_wait >= 0) {   /* Controls: waiting for the new key / button (the menu itself gets nothing) */
        if (e->type == SDL_EVENT_QUIT || e->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) { g_bind_wait = -1; g_quit_req = 1; g_menu_open = 0; return; }
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_ESCAPE) { g_bind_wait = -1; return; }
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_DELETE) { bind_set(g_bind_wait, ""); g_bind_wait = -1; return; }
        input_handle_event(e);
        char nm[48];
        uint32_t id;
        if (input_capture(nm, sizeof nm, &id)) {
            char err[160];
            if (input_check_binding(nm, !g_bind_pad, (InAction)g_bind_wait, err, sizeof err) == 0) {
                bind_set(g_bind_wait, nm);
                g_bind_wait = -1;
            }   /* a key while binding the controller (or the reverse): keep waiting */
        }
        return;
    }
    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: g_quit_req = 1; g_menu_open = 0; return;
    case SDL_EVENT_KEY_DOWN:   /* F1 closes as it opened (Esc: the menu's own Back) */
        if (e->key.key == SDLK_F1 && !e->key.repeat) { g_menu_open = 0; return; }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:   /* Start / Guide close it */
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_START || e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) { g_menu_open = 0; return; }
        break;
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED: plat_window_geom_event(e->window.windowID); break;
    default: break;
    }
    input_handle_event(e);   /* controller hotplug etc. */
    menu_ui_event(e);
}

/* modal loop: the last game frame + the menu until it closes (game paused) */
static void menu_run(void) {
    SDL_GL_MakeCurrent(win, ctx);
    static int ui_ok = -1;
    if (ui_ok < 0) {
        ui_ok = menu_ui_init(win, ctx) == 0;
        if (!ui_ok) fprintf(stderr, "menu: the settings window could not start (OpenGL)\n");
    }
    if (!ui_ok) { g_menu_open = 0; return; }
    menu_ui_opened();
    g_bind_wait = -1;
    /* ALBW_MENU_TEST (debug, headless): with the menu opened by plat_poll at its frame, each tab is shown for 30
       frames and the window written as menu_tab<N>.ppm (ALBW_SHOT_DIR), then the menu closes */
    const char *test = getenv("ALBW_MENU_TEST");
    int test_n = 0;
    while (g_menu_open) {
        if (test && test_n % 30 == 0) menu_ui_select_tab(test_n / 30);
        SDL_Event e;
        while (SDL_PollEvent(&e)) menu_event(&e);
        if (!g_menu_open) break;
        Layout l;
        if (!g_separate) {
            plat_layout_update();
            l = g_layout;
        } else {   /* separate windows: the menu in the top screen's window */
            plat_window_layout(SCREEN_TOP, &l);
        }
        SDL_GL_MakeCurrent(win, ctx);
        plat_composite(&l);
        menu_ui_set_gamepad(input_active_gamepad());
        menu_ui_frame(l.ww, l.wh);
        if (test) {
            if (test_n % 30 == 29) {
                int ww, wh;
                SDL_GetWindowSizeInPixels(win, &ww, &wh);
                unsigned char *px = malloc((size_t)ww * wh * 4);
                const char *dir = getenv("ALBW_SHOT_DIR");
                char path[800];
                snprintf(path, sizeof path, "%s/menu_tab%d.ppm", dir ? dir : ".", test_n / 30);
                FILE *fp = px ? fopen(path, "wb") : NULL;
                if (fp) {
                    glReadPixels(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, px);
                    fprintf(fp, "P6\n%d %d\n255\n", ww, wh);
                    for (int y = wh - 1; y >= 0; y--)
                        for (int x = 0; x < ww; x++) fwrite(px + ((size_t)y * ww + x) * 4, 1, 3, fp);
                    fclose(fp);
                }
                free(px);
                if (test_n / 30 == 3) g_menu_open = 0;
            }
            test_n++;
        }
        SDL_GL_SwapWindow(win);
        if (g_separate && win_bottom && layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM)) {
            Layout b;
            SDL_GL_MakeCurrent(win_bottom, ctx);
            plat_window_layout(SCREEN_BOTTOM, &b);
            plat_composite(&b);
            SDL_GL_SwapWindow(win_bottom);
            SDL_GL_MakeCurrent(win, ctx);
        }
        SDL_DelayNS(16000000ull);
    }
    g_bind_wait = -1;
    next_frame_ns = plat_ticks_ns();   /* no catch-up burst after the pause */
}
