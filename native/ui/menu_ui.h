/* The Esc / F1 menu (Trirod's settings window: Dear ImGui, tabs Controls / Video / Audio / Quit).
 * menu_ui.cpp draws it; native/platform/menu.c holds what it shows and does (the lorule_* calls below),
 * opens it and runs it while the game is paused. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

/* ---- menu_ui.cpp (GL thread, the window's GL context current) */
int menu_ui_init(void *sdl_window, void *gl_context);   /* once; 0 = ready */
void menu_ui_event(const void *sdl_event);              /* each SDL event while the menu is open */
void menu_ui_opened(void);                              /* the menu just opened: the cursor on the first tab */
void menu_ui_frame(int ww, int wh);                     /* draw the menu over the default framebuffer (ww x wh pixels) */
void menu_ui_set_gamepad(void *sdl_gamepad);           /* the controller the menu navigates with (NULL: none) */
void menu_ui_select_tab(int tab);                       /* 0 Controls, 1 Video, 2 Audio, 3 Quit (tests) */

/* ---- native/platform/menu.c: the settings the pages show (values are indexes / whole numbers) */
enum {
    LO_FULLSCREEN, LO_SINGLE, LO_SS_ITEMS, LO_WIDE, LO_ZOOM,   /* Video: display */
    LO_RES, LO_TEXTURES, LO_FILTER,                            /* Video: rendering (render scale 1..8, 0/1/2, 0 linear 1 nearest) */
    LO_VOLUME, LO_MUFFLE,                                      /* Audio: percent 0..200, 0/1 */
    LO_LANG, LO_BIND_DEV,                                      /* Controls: 0..5, 0 keyboard 1 controller */
    LO_COUNT
};
int lorule_opt_get(int opt);
void lorule_opt_set(int opt, int value);

int lorule_bind_count(void);
const char *lorule_bind_label(int action);
void lorule_bind_value(int action, char *buf, int n);   /* the binding, or the prompt while it waits for a key */
void lorule_bind_start(int action);                     /* wait for the new key / button (Esc cancels, Delete clears) */
int lorule_bind_waiting(void);                          /* the action waiting, -1 = none */
void lorule_bind_reset(void);                           /* the device's defaults */

const char *lorule_menu_note(void);   /* the last action's result ("" = none) */
void lorule_menu_close(void);
int lorule_in_game(void);             /* a save is loaded (not at the title / file select) */
void lorule_to_title(void);           /* restart the game (back to the title screen) */
void lorule_quit(void);               /* close the program */
const char *lorule_version(void);

#ifdef __cplusplus
}
#endif
