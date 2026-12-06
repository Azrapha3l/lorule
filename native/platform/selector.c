/* Single-screen bottom-screen selector (included by platform.c; BOOT_LOG 160ab).
 *
 * In single-screen mode the bottom screen (map, Items, Gear) is shown in place of the top one and
 * there is no mouse on a controller: the D-pad (or a circle-pad flick) moves a selector between the
 * page's touch targets and A taps the one under it. The selector is the user's grid-selector
 * graphic (native/platform/assets/grid-selector.png, embedded by selector_img.h) drawn as an
 * overlay on the bottom screen's image, not a pointer. The page is recognised every frame from pixels
 * of the bottom screen: Gear (red frame), Items (the greige rim of its grid), a dungeon map (blue-grey
 * frame), the world map (orange scroll top left; with the bell button bottom left once Link has the
 * bell: its yellow icon), else another page with
 * controls of its own (the bell's warp menu), where the D-pad and A go to the game. Targets are in 3DS bottom
 * screen pixels (320 x 240, origin top left), measured on the game's pages. */
#include "selector_img.h"

/* the platform blit with a texture sub-rectangle (uvr = u0, v0, du, dv) */
static const char *SEL_VS =
    "#version 330 core\n"
    "uniform vec4 rect; uniform vec4 uvr; out vec2 uv;\n"
    "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); uv = uvr.xy + p * uvr.zw;\n"
    "  gl_Position = vec4(rect.xy + p * rect.zw, 0, 1); }\n";

typedef struct { int16_t x, y, w, h; uint8_t native; uint8_t tag; } SelTarget;   /* centre, size; native: game draws cursor */
enum { SEL_TAG_NONE = 0, SEL_TAG_DMAP_UP = 1, SEL_TAG_DMAP_DOWN = 2, SEL_TAG_DMAP_FLOOR = 3 };

/* Live dungeon map widgets reported by sdk/lyt.c (Issue 4) */
typedef struct { int16_t x, y, w, h; } AlbwUiRect;
typedef struct {
    long frame;
    int up_on, down_on;
    AlbwUiRect up_rect, down_rect;
    int floor_count;
    int selected_floor;
    AlbwUiRect floor_rect[3];
} AlbwDungeonMapUi;
extern AlbwDungeonMapUi albw_dmap_ui;

static const SelTarget SEL_MAP[] = {
    {22, 20, 40, 40},                        /* + (pins) */
    {22, 72, 40, 40},                        /* Maiamai Map icon (once Link has the map; Mother Maiamai asks for a tap) */
    {22, 142, 36, 40},                       /* pin counter */
    {80, 226, 156, 26}, {240, 226, 156, 26}, /* Gear / Items tabs */
};
/* the map page once Link has the bell (Irene's weather-vane warp): a bell button bottom left, the
   Gear / Items tabs move right and get narrower */
static const SelTarget SEL_MAP_BELL[] = {
    {22, 20, 40, 40},                        /* + (pins) */
    {22, 72, 40, 40},                        /* Maiamai Map icon (once Link has the map; Mother Maiamai asks for a tap) */
    {22, 142, 36, 40},                       /* pin counter */
    {28, 226, 52, 26},                       /* bell */
    {124, 226, 124, 26}, {255, 226, 128, 26}, /* Gear / Items tabs */
};
/* dungeon map fallback layout before live lyt geometry arrives (dynamically replaced by sel_build_dungeon_targets) */
static const SelTarget SEL_DUNGEON[] = {
    {35, 54, 62, 34, 0, SEL_TAG_DMAP_FLOOR},
    {35, 97, 62, 34, 0, SEL_TAG_DMAP_FLOOR},
    {35, 139, 62, 34, 0, SEL_TAG_DMAP_FLOOR},
    {80, 226, 156, 26}, {240, 226, 156, 26},
};
static const SelTarget SEL_ITEMS[] = {
    {33, 27, 46, 44, 1}, {80, 27, 46, 44, 1}, {127, 27, 46, 44, 1}, {174, 27, 46, 44, 1}, {221, 27, 46, 44, 1},
    {33, 72, 46, 44, 1}, {80, 72, 46, 44, 1}, {127, 72, 46, 44, 1}, {174, 72, 46, 44, 1}, {221, 72, 46, 44, 1},
    {33, 117, 46, 44, 1}, {80, 117, 46, 44, 1}, {127, 117, 46, 44, 1}, {174, 117, 46, 44, 1}, {221, 117, 46, 44, 1},
    {33, 162, 46, 44, 1}, {80, 162, 46, 44, 1}, {127, 162, 46, 44, 1}, {174, 162, 46, 44, 1}, {221, 162, 46, 44, 1},
    {285, 135, 50, 50},                      /* Y item slot */
    {160, 226, 300, 26},                     /* Close */
};
static const SelTarget SEL_GEAR[] = {
    {37, 40, 40, 40}, {82, 40, 40, 40}, {125, 40, 40, 40},                       /* sword, tunic, - */
    {37, 92, 40, 40}, {80, 92, 40, 40}, {122, 92, 40, 40},                       /* rings */
    {37, 133, 40, 40}, {80, 133, 40, 40}, {122, 133, 40, 40},
    {232, 26, 30, 32}, {185, 40, 30, 32}, {285, 40, 30, 32}, {232, 63, 30, 30},  /* pendants etc. */
    {169, 95, 28, 32}, {208, 101, 30, 30}, {256, 101, 30, 30}, {298, 95, 28, 32},
    {202, 140, 30, 32}, {262, 140, 30, 32},
    {33, 178, 40, 36},                                                            /* heart */
    {85, 178, 40, 24}, {127, 178, 40, 24}, {165, 178, 40, 24}, {205, 178, 40, 24}, {245, 178, 40, 24}, {285, 178, 40, 24},
    {160, 226, 300, 26},                                                          /* Close */
};
/* the world map dimmed by a cutscene with only the Maiamai Map icon lit (Mother Maiamai: "tap the Maiamai
   Map icon on your Touch Screen"): that icon is the one target */
static const SelTarget SEL_MAIAMAI[] = {
    {22, 72, 40, 40},
};
enum { SEL_PAGE_MAP, SEL_PAGE_ITEMS, SEL_PAGE_GEAR, SEL_PAGE_MAP_BELL, SEL_PAGE_DUNGEON, SEL_PAGE_MAIAMAI,
       SEL_PAGE_OTHER /* a page with controls of its own (the bell's warp menu): input passes through */ };
static const struct { const SelTarget *t; int n; } SEL_PAGES[6] = {
    {SEL_MAP, (int)(sizeof SEL_MAP / sizeof *SEL_MAP)},
    {SEL_ITEMS, (int)(sizeof SEL_ITEMS / sizeof *SEL_ITEMS)},
    {SEL_GEAR, (int)(sizeof SEL_GEAR / sizeof *SEL_GEAR)},
    {SEL_MAP_BELL, (int)(sizeof SEL_MAP_BELL / sizeof *SEL_MAP_BELL)},
    {SEL_DUNGEON, (int)(sizeof SEL_DUNGEON / sizeof *SEL_DUNGEON)},
    {SEL_MAIAMAI, (int)(sizeof SEL_MAIAMAI / sizeof *SEL_MAIAMAI)},
};

static int g_sel_page, g_sel_idx, g_sel_on;
static int g_sel_has_bell;
static int g_dmap_up_vis, g_dmap_down_vis, g_dmap_up_hold, g_dmap_down_hold;
static AlbwUiRect g_dmap_up_rect, g_dmap_down_rect;
static SelTarget g_sel_dmap[16];
static int g_sel_dmap_n;
static int g_sel_warp, g_sel_warp_ok;      /* the bell's warp map is up / its "A OK" button is offered */
static int g_sel_close_in;                 /* frames until the bottom screen is put away (warp confirmed) */
static int g_sel_zoomed;                   /* world map is zoomed in (shows '-' instead of '+') */
static int g_sel_tap_frames, g_sel_tap_x, g_sel_tap_y;   /* synthesized 4-frame tap (e.g. L/R zoom) */
static int g_sel_pan;
static float g_sel_pan_x, g_sel_pan_y;     /* right-stick panning while the map is zoomed in */
static int g_sel_pin_drag, g_sel_pin_timer; /* 0 off, 1 grabbing pin, 2 dragging on map, 3 cancelling back */
static float g_sel_pin_x, g_sel_pin_y;
static int g_sel_wait_release;
static int g_sel_x = 160, g_sel_y = 120;   /* last selected centre (kept across pages) */
static int g_sel_touch;                    /* A held: touch at the target */
static int g_sel_autotap;                  /* frames of a tap when moving onto a native-cursor target */
static int g_sel_arrive;                   /* frames until the Items page, just opened, gets that tap */
static uint32_t g_sel_prev;
static GLuint g_sel_tex;

static void sel_dmap_sync(int new_frame) {
    if (g_game_frames - albw_dmap_ui.frame > 4) return;
    if (albw_dmap_ui.up_on) {
        g_dmap_up_vis = 1;
        g_dmap_up_hold = 0;
        g_dmap_up_rect = albw_dmap_ui.up_rect;
    } else if (g_dmap_up_vis) {
        if (g_sel_touch || g_sel_tap_frames > 0) g_dmap_up_hold = 0;
        else if (new_frame && ++g_dmap_up_hold >= 10) g_dmap_up_vis = 0;
    }
    if (albw_dmap_ui.down_on) {
        g_dmap_down_vis = 1;
        g_dmap_down_hold = 0;
        g_dmap_down_rect = albw_dmap_ui.down_rect;
    } else if (g_dmap_down_vis) {
        if (g_sel_touch || g_sel_tap_frames > 0) g_dmap_down_hold = 0;
        else if (new_frame && ++g_dmap_down_hold >= 10) g_dmap_down_vis = 0;
    }
}

static void sel_build_dungeon_targets(void) {
    int n = 0;
    int have_ui = (g_game_frames - albw_dmap_ui.frame <= 4) &&
                  (albw_dmap_ui.floor_count > 0 || g_dmap_up_vis || g_dmap_down_vis);
    if (have_ui) {
        if (g_dmap_up_vis && n < 12)
            g_sel_dmap[n++] = (SelTarget){g_dmap_up_rect.x, g_dmap_up_rect.y,
                                          g_dmap_up_rect.w, g_dmap_up_rect.h, 0, SEL_TAG_DMAP_UP};
        for (int i = 0; i < albw_dmap_ui.floor_count && n < 12; i++)
            g_sel_dmap[n++] = (SelTarget){albw_dmap_ui.floor_rect[i].x, albw_dmap_ui.floor_rect[i].y,
                                          albw_dmap_ui.floor_rect[i].w, albw_dmap_ui.floor_rect[i].h, 0, SEL_TAG_DMAP_FLOOR};
        if (g_dmap_down_vis && n < 12)
            g_sel_dmap[n++] = (SelTarget){g_dmap_down_rect.x, g_dmap_down_rect.y,
                                          g_dmap_down_rect.w, g_dmap_down_rect.h, 0, SEL_TAG_DMAP_DOWN};
    } else {
        for (int i = 0; i < 3; i++) g_sel_dmap[n++] = SEL_DUNGEON[i];
    }
    if (g_sel_has_bell) {
        g_sel_dmap[n++] = (SelTarget){28, 226, 52, 26, 0, SEL_TAG_NONE};
        g_sel_dmap[n++] = (SelTarget){124, 226, 124, 26, 0, SEL_TAG_NONE};
        g_sel_dmap[n++] = (SelTarget){255, 226, 128, 26, 0, SEL_TAG_NONE};
    } else {
        g_sel_dmap[n++] = (SelTarget){80, 226, 156, 26, 0, SEL_TAG_NONE};
        g_sel_dmap[n++] = (SelTarget){240, 226, 156, 26, 0, SEL_TAG_NONE};
    }
    g_sel_dmap_n = n;
}

static void sel_page_targets(int page, const SelTarget **out_t, int *out_n) {
    if (page == SEL_PAGE_DUNGEON) {
        sel_build_dungeon_targets();
        *out_t = g_sel_dmap;
        *out_n = g_sel_dmap_n;
        return;
    }
    *out_t = SEL_PAGES[page].t;
    *out_n = SEL_PAGES[page].n;
}

static int sel_active(void) { return g_layout_cfg.single_screen && g_layout_cfg.show_bottom && !g_ss_front; }

static int sel_nearest(int page, int x, int y) {
    const SelTarget *t;
    int n;
    sel_page_targets(page, &t, &n);
    int best = 0;
    long bd = -1;
    for (int i = 0; i < n; i++) {
        long dx = t[i].x - x, dy = t[i].y - y, d = dx * dx + dy * dy;
        if (bd < 0 || d < bd) { bd = d; best = i; }
    }
    return best;
}

/* the target nearest in direction (dx, dy): ahead along that axis, the side offset counted double */
static int sel_step(int page, int cur, int dx, int dy) {
    const SelTarget *t;
    int n;
    sel_page_targets(page, &t, &n);
    int best = cur;
    long bs = -1;
    for (int i = 0; i < n; i++) {
        if (i == cur) continue;
        long ax = t[i].x - t[cur].x, ay = t[i].y - t[cur].y;
        long along = ax * dx + ay * dy, side = dx ? ay : ax;
        if (along <= 4 || along * 17 < (side < 0 ? -side : side) * 10) continue;   /* ~60 degree cone */
        long s = along + 2 * (side < 0 ? -side : side);
        if (bs < 0 || s < bs) { bs = s; best = i; }
    }
    return best;
}

/* plat_poll: D-pad / circle-pad flicks move, A taps (both taken from the game while active) */
static void sel_input(PlatInput *pin) {
    static long last_f = -1;
    int new_frame = last_f != g_plat_frames;
    last_f = g_plat_frames;
    if (!sel_active()) {
        g_sel_on = 0;
        g_sel_touch = 0;
        g_sel_pin_drag = 0;
        g_sel_pan = 0;
        g_sel_tap_frames = 0;
        g_sel_wait_release = 0;
        g_dmap_up_vis = g_dmap_down_vis = g_dmap_up_hold = g_dmap_down_hold = 0;
        g_sel_prev = pin->held;
        return;
    }
    if (g_sel_close_in > 0 && new_frame && --g_sel_close_in == 0 && g_layout_cfg.show_bottom) {
        g_sel_warp = g_sel_warp_ok = 0;
        plat_single_screen_flip();   /* the warp was confirmed: show the scene (Irene arriving) */
        g_sel_prev = pin->held;
        return;
    }
    int on_map = g_sel_page == SEL_PAGE_MAP || g_sel_page == SEL_PAGE_MAP_BELL;
    int on_dmap = g_sel_page == SEL_PAGE_DUNGEON;
    int on_root = on_map || on_dmap;
    if (!on_map) {
        g_sel_pin_drag = 0;
        g_sel_pan = 0;
    }
    if (!on_root) {
        g_sel_tap_frames = 0;
    }
    if (on_dmap) sel_dmap_sync(new_frame);
    if (g_sel_page == SEL_PAGE_OTHER) {   /* the game's own menu (bell warp list): D-pad and A are its */
        /* the warp map with a destination picked: A (or a tap on "A OK") confirms the warp; the game keeps
         * the warp map on the bottom screen while Irene flies in, so put the panel away after it (user) */
        uint32_t edge = pin->held & ~g_sel_prev;
        int tap_ok = pin->touch && pin->touch_x >= 200 && pin->touch_y >= 212;
        if (g_sel_warp && g_sel_warp_ok && ((edge & KEY_A) || tap_ok) && !g_sel_close_in) {
            g_sel_close_in = 3;
            if (getenv("ALBW_SEL_TRACE")) fprintf(stderr, "selector: f=%ld warp confirmed: bottom screen closes\n", g_plat_frames);
        }
        g_sel_on = 0;
        g_sel_touch = 0;
        g_sel_prev = pin->held;
        return;
    }
    if (!g_sel_on) { g_sel_on = 1; g_sel_idx = sel_nearest(g_sel_page, g_sel_x, g_sel_y); }
    const uint32_t up = KEY_DUP | KEY_CPAD_UP, down = KEY_DDOWN | KEY_CPAD_DOWN;
    const uint32_t left = KEY_DLEFT | KEY_CPAD_LEFT, right = KEY_DRIGHT | KEY_CPAD_RIGHT;
    uint32_t held = pin->held, edge = held & ~g_sel_prev;
    g_sel_prev = held;
    if (g_sel_wait_release) {
        if (!(held & (KEY_A | KEY_B))) g_sel_wait_release = 0;
        else { held &= ~(KEY_A | KEY_B); edge &= ~(KEY_A | KEY_B); }
    }
    if (g_sel_pin_drag) {
        if (g_sel_pin_drag == 1) {
            pin->touch = 1;
            pin->touch_x = 22;
            pin->touch_y = 142;
            held |= KEY_TOUCH;
            if (new_frame && --g_sel_pin_timer <= 0) g_sel_pin_drag = 2;
        } else if (g_sel_pin_drag == 2) {
            if (new_frame) {
                float mdx = (float)pin->cpad_x / 156.0f * 2.5f + ((held & KEY_DRIGHT) ? 2.0f : 0.0f) - ((held & KEY_DLEFT) ? 2.0f : 0.0f);
                float mdy = -(float)pin->cpad_y / 156.0f * 2.5f + ((held & KEY_DDOWN) ? 2.0f : 0.0f) - ((held & KEY_DUP) ? 2.0f : 0.0f);
                g_sel_pin_x += mdx;
                g_sel_pin_y += mdy;
                if (g_sel_pin_x < 60.0f) g_sel_pin_x = 60.0f;
                if (g_sel_pin_x > 228.0f) g_sel_pin_x = 228.0f;
                if (g_sel_pin_y < 20.0f) g_sel_pin_y = 20.0f;
                if (g_sel_pin_y > 188.0f) g_sel_pin_y = 188.0f;
            }
            if (edge & KEY_A) {
                g_sel_pin_drag = 0;
                g_sel_wait_release = 1;
                pin->touch = 0;
                held &= ~KEY_TOUCH;
            } else if (edge & KEY_B) {
                g_sel_pin_drag = 3;
                g_sel_pin_timer = 4;
                pin->touch = 1;
                pin->touch_x = 22;
                pin->touch_y = 142;
                held |= KEY_TOUCH;
            } else {
                pin->touch = 1;
                pin->touch_x = (int)g_sel_pin_x;
                pin->touch_y = (int)g_sel_pin_y;
                held |= KEY_TOUCH;
            }
        } else if (g_sel_pin_drag == 3) {
            pin->touch = 1;
            pin->touch_x = 22;
            pin->touch_y = 142;
            held |= KEY_TOUCH;
            if (new_frame && --g_sel_pin_timer <= 0) {
                g_sel_pin_drag = 0;
                g_sel_wait_release = 1;
                pin->touch = 0;
                held &= ~KEY_TOUCH;
                if (g_ss_pause && g_ss_resume < 75) g_ss_resume = 75;
            }
        }
        g_sel_touch = 0;
        pin->held = held & ~(up | down | left | right | KEY_A | KEY_B | KEY_L | KEY_R);
        pin->cpad_x = pin->cpad_y = 0;
        return;
    }
    if (on_root && (edge & KEY_B)) {
        if (getenv("ALBW_SEL_TRACE"))
            fprintf(stderr, "selector: f=%ld B closes root menu (page %d)\n", g_plat_frames, g_sel_page);
        plat_single_screen_flip();
        g_ss_close_t0 = -1;
        g_ss_swallow_b = 1;
        g_sel_on = 0;
        g_sel_touch = 0;
        g_sel_tap_frames = 0;
        g_sel_pan = 0;
        pin->held = held & ~(up | down | left | right | KEY_A | KEY_B | KEY_L | KEY_R);
        pin->cpad_x = pin->cpad_y = 0;
        return;
    }
    const SelTarget *targets;
    int n;
    sel_page_targets(g_sel_page, &targets, &n);
    if (on_dmap) g_sel_idx = sel_nearest(g_sel_page, g_sel_x, g_sel_y);
    if (g_sel_idx >= n) g_sel_idx = n - 1;
    int dx = (edge & right) ? 1 : (edge & left) ? -1 : 0;
    int dy = (edge & down) ? 1 : (edge & up) ? -1 : 0;
    int was = g_sel_idx;
    int dmap_scrolled = 0;
    if (dx) g_sel_idx = sel_step(g_sel_page, g_sel_idx, dx, 0);
    if (dy) {
        if (on_dmap && dy < 0 && targets[g_sel_idx].tag == SEL_TAG_DMAP_UP && g_dmap_up_vis) {
            g_sel_tap_frames = 4;
            g_sel_tap_x = g_dmap_up_rect.x;
            g_sel_tap_y = g_dmap_up_rect.y;
            dmap_scrolled = 1;
        } else {
            g_sel_idx = sel_step(g_sel_page, g_sel_idx, 0, dy);
        }
    }
    /* the game draws its own cursor on these (Items grid): select by a short tap so it follows */
    if (g_sel_idx != was && targets[g_sel_idx].native) g_sel_autotap = 4;
    /* the Items page has just opened with the game's cursor elsewhere: the same tap, once the page has
       faded in, brings it here (two cursors were shown). A move or A meanwhile makes it unnecessary. */
    if (g_sel_arrive > 0) {
        if (g_sel_page != SEL_PAGE_ITEMS || g_sel_idx != was || (held & KEY_A)) g_sel_arrive = 0;
        else if (new_frame && --g_sel_arrive == 0 && targets[g_sel_idx].native) g_sel_autotap = 4;
    }
    const SelTarget *t = &targets[g_sel_idx];
    g_sel_x = t->x;
    g_sel_y = t->y;
    (void)dmap_scrolled;
    if (on_map && t->x == 22 && t->y == 142 && (edge & KEY_A)) {
        /* map pin: enter drag mode instead of a momentary tap (pins require click-and-drag) */
        g_sel_pin_drag = 1;
        g_sel_pin_timer = 4;
        g_sel_pin_x = 150.0f;
        g_sel_pin_y = 108.0f;
        g_sel_touch = 0;
        pin->touch = 1;
        pin->touch_x = 22;
        pin->touch_y = 142;
        held |= KEY_TOUCH;
        pin->held = held & ~(up | down | left | right | KEY_A | KEY_L | KEY_R);
        pin->cpad_x = pin->cpad_y = 0;
        return;
    }
    if (on_map) {
        if ((edge & KEY_R) && !g_sel_zoomed) {
            g_sel_tap_frames = 4;
            g_sel_tap_x = 22;
            g_sel_tap_y = 20;
        } else if ((edge & KEY_L) && g_sel_zoomed) {
            g_sel_tap_frames = 4;
            g_sel_tap_x = 22;
            g_sel_tap_y = 20;
        }
    } else if (on_dmap) {
        if ((edge & KEY_R) && g_dmap_up_vis) {
            g_sel_tap_frames = 4;
            g_sel_tap_x = g_dmap_up_rect.x;
            g_sel_tap_y = g_dmap_up_rect.y;
        } else if ((edge & KEY_L) && g_dmap_down_vis) {
            g_sel_tap_frames = 4;
            g_sel_tap_x = g_dmap_down_rect.x;
            g_sel_tap_y = g_dmap_down_rect.y;
        }
    }
    {   /* ALBW_SEL_TRACE=1: page / target changes and taps */
        static int lp = -1, li = -1, la;
        int tap = (held & KEY_A) != 0;
        if ((lp != g_sel_page || li != g_sel_idx || la != tap) && getenv("ALBW_SEL_TRACE"))
            fprintf(stderr, "selector: page %s target %d at %d,%d%s\n", g_sel_page == SEL_PAGE_GEAR ? "gear" : g_sel_page == SEL_PAGE_ITEMS ? "items" : g_sel_page == SEL_PAGE_DUNGEON ? "dungeon" : g_sel_page == SEL_PAGE_MAP_BELL ? "map+bell" : g_sel_page == SEL_PAGE_MAIAMAI ? "maiamai" : "map",
                    g_sel_idx, t->x, t->y, tap ? " TAP" : "");
        lp = g_sel_page; li = g_sel_idx; la = tap;
    }
    g_sel_touch = (held & KEY_A) != 0;
    if (g_sel_autotap > 0 && new_frame) g_sel_autotap--;
    if (g_sel_touch || g_sel_autotap > 0) {
        pin->touch = 1;
        pin->touch_x = t->x;
        pin->touch_y = t->y;
        held |= KEY_TOUCH;
    } else if (g_sel_tap_frames > 0) {
        if (new_frame) g_sel_tap_frames--;
        pin->touch = 1;
        pin->touch_x = g_sel_tap_x;
        pin->touch_y = g_sel_tap_y;
        held |= KEY_TOUCH;
    }
    if (on_map && g_sel_zoomed && !g_sel_touch && g_sel_tap_frames == 0 && !pin->touch) {
        if (abs(pin->cstick_x) > 30 || abs(pin->cstick_y) > 30) {
            if (!g_sel_pan) {
                g_sel_pan = 1;
                g_sel_pan_x = 150.0f;
                g_sel_pan_y = 108.0f;
            } else if (new_frame) {
                g_sel_pan_x -= (float)pin->cstick_x * (4.0f / 156.0f);
                g_sel_pan_y += (float)pin->cstick_y * (4.0f / 156.0f);
            }
            if (g_sel_pan_x < 70.0f || g_sel_pan_x > 220.0f || g_sel_pan_y < 30.0f || g_sel_pan_y > 180.0f) {
                g_sel_pan = 0;   /* lift for 1 frame to re-center */
            } else {
                pin->touch = 1;
                pin->touch_x = (int)g_sel_pan_x;
                pin->touch_y = (int)g_sel_pan_y;
                held |= KEY_TOUCH;
            }
        } else {
            g_sel_pan = 0;
        }
    } else {
        g_sel_pan = 0;
    }
    pin->held = held & ~(up | down | left | right | KEY_A | (on_root ? (KEY_L | KEY_R) : 0));
    pin->cpad_x = pin->cpad_y = 0;
}

/* the greige of the Items panel's rim (about 178, 155, 114): the dungeon map there is blue-grey, the world
   map orange, the Gear page red */
static int sel_is_items_rim(const uint8_t *p) { return p[0] > 150 && p[0] < 210 && p[1] > 130 && p[1] < 185 && p[2] > 85 && p[2] < 145; }

/* plat_composite (the screens were just drawn into the window): recognise the page from the bottom
 * screen's target, draw the selector over the bottom screen's place in the window.
 * Not in render_scanout / plat_end_frame: save states resume inside those (their code must stay). */
static __attribute__((noinline)) void sel_composite(const Layout *l) {
    if (!sel_active() || !l->visible[SCREEN_BOTTOM]) return;
    const Target *bt = &screens[SCREEN_BOTTOM];
    int w = bt->w, h = bt->h;
    if (w <= 0 || h <= 0) return;
    {   /* every frame: the screen has just come up, or its page has just changed, and the selector takes that
           page's place and size at once (looking every 10th frame left the old page's size on screen) */
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        uint8_t a[4] = {0}, b[3][4] = {{0}}, d[4] = {0};   /* d: top-left corner */
        glReadPixels(300 * w / 320, h - 1 - 60 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
        /* the Items grid's panel, its rim below the last row: no item is drawn there (the middle of the grid,
           checked before, is a bottle's cell in some games: the page was not recognised). The X / Y bubble of
           the game's cursor reaches the rim, so two of three spots count */
        int rim = 0;
        for (int i = 0; i < 3; i++) {
            static const int x[3] = {80, 130, 176};
            glReadPixels(x[i] * w / 320, h - 1 - 196 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b[i]);
            rim += sel_is_items_rim(b[i]);
        }
        /* center bottom seam (x=157..163, y=226): dark gap without bell, flat Gear wood with bell */
        int mid_min = 999;
        {
            static uint8_t mbuf[128 * 4];
            int mx = 157 * w / 320, my = h - 1 - 226 * h / 240, mw = 7 * w / 320;
            if (mw < 1) mw = 1;
            if (mw > 128) mw = 128;
            glReadPixels(mx, my, mw, 1, GL_RGBA, GL_UNSIGNED_BYTE, mbuf);
            for (int i = 0; i < mw; i++) {
                int s = mbuf[i * 4] + mbuf[i * 4 + 1] + mbuf[i * 4 + 2];
                if (s < mid_min) mid_min = s;
            }
        }
        /* bottom-left bell icon block (x=16..43, y=218..235): counts dark outline & gold body across packs */
        int bell_dark = 0, bell_gold = 0;
        {
            static uint8_t bbuf[256 * 160 * 4];
            int bx = 16 * w / 320, by = h - 1 - 235 * h / 240, bw = 28 * w / 320, bh = 18 * h / 240;
            if (bw < 1) bw = 1;
            if (bh < 1) bh = 1;
            if (bw > 256) bw = 256;
            if (bh > 160) bh = 160;
            glReadPixels(bx, by, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, bbuf);
            int total = bw * bh;
            int step = total > 400 ? total / 250 : 1;
            for (int i = 0; i < total; i += step) {
                const uint8_t *px = bbuf + i * 4;
                if (px[0] + px[1] + px[2] < 150) bell_dark++;
                if (px[0] > 195 && px[1] > 140 && px[2] < 145 && px[0] - px[2] > 70) bell_gold++;
            }
        }
        /* map zoom button (+ vs -): sample vertical bar area at (25, 16) and (25, 24) */
        uint8_t z0[4] = {0}, z1[4] = {0};
        glReadPixels(25 * w / 320, h - 1 - 16 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, z0);
        glReadPixels(25 * w / 320, h - 1 - 24 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, z1);
        glReadPixels(5 * w / 320, h - 1 - 5 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, d);   /* map frame colour */
        uint8_t mi[4] = {0};   /* the Maiamai Map icon's gold (about 230, 146, 3 lit) */
        glReadPixels(22 * w / 320, h - 1 - 72 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mi);
        uint8_t ws[3][4] = {{0}};   /* the bell's warp map: the scroll rolled at x 40, dark wood left of it; "A OK" text */
        glReadPixels(40 * w / 320, h - 1 - 120 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, ws[0]);
        glReadPixels(25 * w / 320, h - 1 - 120 * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, ws[1]);
        int ok_dark = 0;
        {   /* the "A OK" label: a block over it (x 244..263, y 221..230), dark letters counted (only wood otherwise) */
            static uint8_t blk[64 * 32 * 4];
            int bx = 244 * w / 320, by = h - 1 - 230 * h / 240, bw = 20 * w / 320, bh = 10 * h / 240;
            if (bw > 64) bw = 64;
            if (bh > 32) bh = 32;
            if (bw > 0 && bh > 0) {
                glReadPixels(bx, by, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, blk);
                for (int i = 0; i < bw * bh; i++) ok_dark += blk[i * 4] < 120;
            }
            (void)ws[2];
        }
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
        int world_map = d[0] > 200 && d[1] > 140 && d[2] < 110;   /* the orange scroll top left */
        int dungeon_map = (d[2] > 140 && d[2] > d[0] + 10);       /* blue-grey dungeon frame */
        /* the map's bell button (world or dungeon): Gear tab occupies the center seam (no dark gap at x=160) and
           the bottom-left slot shows the bell icon rather than plain wood */
        static int bell, wood_frames;
        if ((world_map || dungeon_map) && mid_min > 180 && (bell_gold >= 3 || bell_dark >= 3)) bell = 1, wood_frames = 0;
        else if ((world_map || dungeon_map) && mid_min < 150 && bell_gold == 0 && bell_dark == 0) {
            if (++wood_frames >= 10) bell = 0;
        } else {
            wood_frames = 0;
        }
        g_sel_has_bell = bell;
        int page = (a[0] > 90 && a[1] < 45) ? SEL_PAGE_GEAR
                 : rim >= 2 ? SEL_PAGE_ITEMS
                 : dungeon_map ? SEL_PAGE_DUNGEON
                 : !world_map && d[0] > 70 && d[0] < 170 && d[1] > 45 && d[1] < 125 && d[2] < 60 &&
                   mi[0] > 190 && mi[1] > 100 && mi[1] < 185 && mi[2] < 50 ? SEL_PAGE_MAIAMAI   /* dimmed map scroll (about 108, 82, 29), icon lit */
                 : !world_map ? SEL_PAGE_OTHER                                    /* no orange map scroll: warp menu */
                 : bell ? SEL_PAGE_MAP_BELL : SEL_PAGE_MAP;
        g_sel_zoomed = (page == SEL_PAGE_MAP || page == SEL_PAGE_MAP_BELL) &&
                       (z0[0] + z0[1] + z0[2] > 250) && (z1[0] + z1[1] + z1[2] > 250);
        {   /* warp map: dark wood top left and left of the scroll, the scroll's orange at x 40 */
            int dark = d[0] > 35 && d[0] < 110 && d[1] > 20 && d[1] < 75 && d[2] < 40 && ws[1][0] < 110 && ws[1][2] < 40;
            int warp = page == SEL_PAGE_OTHER && dark && ws[0][0] > 200 && ws[0][1] > 140 && ws[0][1] < 210 && ws[0][2] < 100;
            int ok = warp && ok_dark >= 4;   /* dark letters of "A OK" (wood there otherwise: about 181) */
            if ((warp != g_sel_warp || ok != g_sel_warp_ok) && getenv("ALBW_SEL_TRACE"))
                fprintf(stderr, "selector: f=%ld warp map %d, OK offered %d\n", g_plat_frames, warp, ok);
            g_sel_warp = warp;
            g_sel_warp_ok = ok;
        }
        if (page != g_sel_page && getenv("ALBW_SEL_TRACE")) {
            extern long g_plat_frames;
            fprintf(stderr, "selector: f=%ld sees page %d (was %d)\n", g_plat_frames, page, g_sel_page);
        }
        if (page != g_sel_page && page == SEL_PAGE_OTHER) {
            g_sel_page = page;
        } else if (page != g_sel_page) {
            int from_sub = g_sel_page == SEL_PAGE_ITEMS || g_sel_page == SEL_PAGE_GEAR || g_sel_page == SEL_PAGE_OTHER;
            int to_root = page == SEL_PAGE_MAP || page == SEL_PAGE_MAP_BELL || page == SEL_PAGE_DUNGEON;
            if (from_sub && to_root) g_sel_wait_release = 1;
            if (page == SEL_PAGE_DUNGEON) {
                int fresh = (g_game_frames - albw_dmap_ui.frame <= 4);
                g_dmap_up_vis = fresh && albw_dmap_ui.up_on;
                g_dmap_up_hold = 0;
                g_dmap_up_rect = albw_dmap_ui.up_rect;
                g_dmap_down_vis = fresh && albw_dmap_ui.down_on;
                g_dmap_down_hold = 0;
                g_dmap_down_rect = albw_dmap_ui.down_rect;
            }
            g_sel_page = page;
            g_sel_idx = sel_nearest(page, g_sel_x, g_sel_y);
            const SelTarget *pt;
            int pn;
            sel_page_targets(page, &pt, &pn);
            const SelTarget *t = &pt[g_sel_idx];
            g_sel_x = t->x;
            g_sel_y = t->y;
            g_sel_arrive = page == SEL_PAGE_ITEMS ? 20 : 0;
        } else if (page == SEL_PAGE_DUNGEON) {
            sel_dmap_sync(0);
            g_sel_idx = sel_nearest(page, g_sel_x, g_sel_y);
        }
    }
    if (g_sel_page == SEL_PAGE_OTHER || g_sel_pin_drag) return;   /* the game's own menu or pin drag: no selector */
    if (!g_sel_tex) {
        glGenTextures(1, &g_sel_tex);
        glBindTexture(GL_TEXTURE_2D, g_sel_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SELECTOR_W, SELECTOR_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, SELECTOR_RGBA);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    const SelTarget *pt;
    int pn;
    sel_page_targets(g_sel_page, &pt, &pn);
    const SelTarget *t = &pt[g_sel_idx < pn ? g_sel_idx : 0];
    if (t->native) {
        /* the game's bracket marks the selected Items cell (only cells holding an item): its
         * bottom-right corner is light just outside the cell (x + 27, y + 19). Shown -> no
         * selector of ours; an empty cell -> ours */
        uint8_t c[4] = {0};
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        glReadPixels((t->x + 27) * w / 320, h - 1 - (t->y + 19) * h / 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
        if (c[0] > 210 && c[2] > 155) return;
    }
    static GLuint prog;
    if (!prog) prog = gl_program(SEL_VS, BLIT_FS);
    float pad = g_sel_touch ? 2.0f : 5.0f;   /* closes in a little while A is held */
    float x0 = t->x - t->w * 0.5f - pad, y0 = t->y - t->h * 0.5f - pad;
    float rw = t->w + 2 * pad, rh = t->h + 2 * pad;
    /* four corners of the graphic at a fixed size (not stretched with the target's shape) */
    float cs = 14.0f;
    if (cs > rw * 0.5f) cs = rw * 0.5f;
    if (cs > rh * 0.5f) cs = rh * 0.5f;
    float sr[4];
    layout_rect_ndc(l, SCREEN_BOTTOM, sr);   /* x, y (bottom left), w, h of the bottom screen */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(prog);
    GLint lr = glGetUniformLocation(prog, "rect"), lu = glGetUniformLocation(prog, "uvr");
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_sel_tex);
    glBindVertexArray(blit_vao);
    for (int qy = 0; qy < 2; qy++)          /* 0 bottom, 1 top (window up) */
        for (int qx = 0; qx < 2; qx++) {
            float px = qx ? x0 + rw - cs : x0;                 /* 3DS pixels, y down */
            float py = qy ? y0 : y0 + rh - cs;
            const float r4[4] = {sr[0] + px / 320.0f * sr[2], sr[1] + (1.0f - (py + cs) / 240.0f) * sr[3],
                                 cs / 320.0f * sr[2], cs / 240.0f * sr[3]};
            /* image quadrant (texture rows top first): u from qx, v from bottom (1) or top (0.5) */
            const float uv[4] = {qx * 0.5f, qy ? 0.5f : 1.0f, 0.5f, -0.5f};
            glUniform4fv(lr, 1, r4);
            glUniform4fv(lu, 1, uv);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
    glDisable(GL_BLEND);
}
