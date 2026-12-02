// The Esc / F1 menu: Trirod's settings window (the Echoes of Wisdom recomp, MIT, same author: runtime/ui/menu.mm) -
// Dear ImGui, a "Settings" title with a close X, the tabs Controls / Video / Audio / Quit (L / R or Q / E switch), two-
// pane option rows (option_rows.cpp), its dark green and gold style and the Baloo 2 font (OFL, embedded:
// menu_font_data.c). What the rows show and do is native/platform/menu.c's (menu_ui.h).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_sdl3.h"

#include "menu_ui.h"
#include "option_rows.h"

extern "C" const unsigned char lorule_menu_ttf[] __asm__("lorule_menu_ttf_sym");
extern "C" const unsigned char lorule_menu_ttf_end[] __asm__("lorule_menu_ttf_end_sym");

static bool g_inited;
static ImGuiContext *g_ctx;
static ImFont *g_font, *g_font_big;
static float g_font_scale = -1;   // the window scale the fonts were built for
static ImGuiStyle g_base_style;   // Trirod's style at 1080 p (scaled per window)
static int g_tab, g_tab_request = -2;
static int g_focus_tab = -99;     // put the nav cursor on this tab next frame (-99: none)
static int g_focus_frames;

static const ImVec4 kGoldV(0.93f, 0.76f, 0.33f, 1);

static void style_init(void) {
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 14; s.FrameRounding = 8; s.GrabRounding = 8; s.TabRounding = 8; s.ChildRounding = 10;
    s.WindowPadding = ImVec2(28, 24); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0; s.ScrollbarSize = 18;
    ImVec4 *c = s.Colors;
    ImVec4 gold(0.93f, 0.76f, 0.33f, 1), gold_dim(0.62f, 0.49f, 0.20f, 1), green(0.15f, 0.36f, 0.25f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.09f, 0.08f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.09f, 0.13f, 0.11f, 0.85f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.10f, 0.09f, 0.98f);
    c[ImGuiCol_Text] = ImVec4(0.96f, 0.94f, 0.88f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.64f, 0.58f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.19f, 0.16f, 1);
    c[ImGuiCol_FrameBgHovered] = green;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.22f, 0.18f, 1);
    c[ImGuiCol_ButtonHovered] = green;
    c[ImGuiCol_ButtonActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Header] = green;
    c[ImGuiCol_HeaderHovered] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Tab] = ImVec4(0.12f, 0.18f, 0.15f, 1);
    c[ImGuiCol_TabHovered] = green;
    c[ImGuiCol_TabSelected] = ImVec4(0.21f, 0.44f, 0.31f, 1);
    c[ImGuiCol_TabSelectedOverline] = gold;
    c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = gold_dim;
    c[ImGuiCol_SliderGrabActive] = gold;
    c[ImGuiCol_NavCursor] = gold;
    c[ImGuiCol_Separator] = ImVec4(0.30f, 0.36f, 0.30f, 1);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_WindowBg];
}

// the fonts at this window's size (Trirod: 39 / 72 px at 1080 p), sharp at any resolution
static void fonts_build(float scale) {
    ImGuiIO &io = ImGui::GetIO();
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;   // (the embedded file)
    cfg.OversampleH = 2;
    int size = (int)(lorule_menu_ttf_end - lorule_menu_ttf);
    g_font = io.Fonts->AddFontFromMemoryTTF((void *)lorule_menu_ttf, size, 39 * scale, &cfg);
    g_font_big = io.Fonts->AddFontFromMemoryTTF((void *)lorule_menu_ttf, size, 72 * scale, &cfg);
    if (!g_font) g_font = io.Fonts->AddFontDefault();
    if (!g_font_big) g_font_big = g_font;
    if (g_inited) {
        ImGui_ImplOpenGL3_DestroyFontsTexture();
        ImGui_ImplOpenGL3_CreateFontsTexture();
    }
    ImGui::GetStyle() = g_base_style;
    ImGui::GetStyle().ScaleAllSizes(scale);
    g_font_scale = scale;
}

extern "C" int menu_ui_init(void *sdl_window, void *gl_context) {
    if (g_inited) return 0;
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (!getenv("ALBW_MENU_NOPAD")) io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;   // (tests: no controller)
    io.IniFilename = NULL;
    io.LogFilename = NULL;
    style_init();
    g_base_style = ImGui::GetStyle();
    fonts_build(1.0f);
    if (!ImGui_ImplSDL3_InitForOpenGL((SDL_Window *)sdl_window, gl_context)) return -1;
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) return -1;
    g_inited = true;
    return 0;
}

extern "C" void menu_ui_event(const void *e) {
    if (!g_inited) return;
    ImGui::SetCurrentContext(g_ctx);
    ImGui_ImplSDL3_ProcessEvent((const SDL_Event *)e);
}

extern "C" void menu_ui_opened(void) { g_focus_tab = -100, g_focus_frames = 0; }
extern "C" void menu_ui_select_tab(int tab) { g_tab_request = tab; }
// the game's controller only (the backend's own pick, the first gamepad SDL lists, can be another device: a virtual
// pad of a remapper whose idle axis read as "right" drove the cursor across the tab bar)
extern "C" void menu_ui_set_gamepad(void *gp) {
    static void *cur = (void *)1;
    if (!g_inited || gp == cur) return;
    cur = gp;
    ImGui::SetCurrentContext(g_ctx);
    SDL_Gamepad *g = (SDL_Gamepad *)gp;
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, g ? &g : NULL, g ? 1 : 0);
}

static void hint(const char *t) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", t);
    ImGui::PopTextWrapPos();
}

// ------------------------------------------------------------------ pages
static bool opt_bool(const char *label, int opt, bool def, const char *desc) {
    bool v = lorule_opt_get(opt) != 0;
    if (!opt_toggle(label, &v, def, desc)) return false;
    lorule_opt_set(opt, v);
    return true;
}
static bool opt_pick(const char *label, int opt, const char *const *names, int n, int def, const char *desc, bool wrap = true) {
    int v = lorule_opt_get(opt);
    if (!opt_choice(label, &v, names, n, def, desc, wrap)) return false;
    lorule_opt_set(opt, v);
    return true;
}

static void tab_controls(float scale) {
    opt_begin("##controls", scale);
    opt_section("Device");
    static const char *const dev[] = {"Keyboard", "Controller"};
    opt_pick("Device", LO_BIND_DEV, dev, 2, 0,
             "The bindings below are this device's. Change one: select it and press A or Enter, then the new key or "
             "button. Delete clears it, Esc cancels. Several keys for one action: edit input.cfg (\"A, B\" or "
             "\"Ctrl&X\").");
    opt_section("Bindings");
    int waiting = lorule_bind_waiting();
    for (int a = 0; a < lorule_bind_count(); a++) {
        char v[96];
        lorule_bind_value(a, v, sizeof v);
        if (opt_action(lorule_bind_label(a), v,
                       "Press A or Enter, then the new key or button. Delete clears it, Esc cancels. Saved to input.cfg "
                       "at once.") &&
            waiting < 0)
            lorule_bind_start(a);
    }
    if (opt_action("Reset to defaults", "", "Puts this device's bindings back to Lorule's defaults (saved at once)."))
        lorule_bind_reset();
    opt_section("System language");
    static const char *const lang[] = {"Auto (computer's)", "English", "Francais", "Deutsch", "Italiano", "Espanol"};
    opt_pick("Language", LO_LANG, lang, 6, 0,
             "The game's text language, as its own system setting (the USA game has English). Applies when the game "
             "restarts: Quit > Quit to Title Screen.");
    opt_section("Menu");
    opt_disable_next();
    opt_action("Open / close this menu", "F1, Esc, LT + RT",
               "F1 or Esc on the keyboard; on a controller both triggers (LT + RT), the Home / Xbox / PlayStation "
               "button, or both sticks clicked. Switch tabs: L / R (Q / E). Back: B (Esc).");
    opt_end();
}

static void tab_video(float scale) {
    opt_begin("##video", scale);
    opt_section("Display");
    opt_bool("Fullscreen", LO_FULLSCREEN, false, "Fills the screen. Kept for the next start.");
    opt_bool("Single screen", LO_SINGLE, false,
             "One screen at a time: the game, and the touch screen (map, Gear, Items) brought up with Start, which "
             "pauses the game. Off: both screens, as on the 3DS. Also: F9.");
    opt_indent(1);
    if (!lorule_opt_get(LO_SINGLE)) opt_disable_next();
    opt_bool("Items shown", LO_SS_ITEMS, true,
             "Single screen: your equipped items (X, Y, B) as small icons at the bottom right of the game, left of the A-button prompt.");
    opt_indent(-1);
    static const char *const wide[] = {"Off (5:3)", "16:9"};
    opt_pick("Widescreen", LO_WIDE, wide, 2, 0,
             "16:9: the top screen is drawn wider and the camera shows more of the world at the sides, nothing "
             "stretched. Off: the 3DS's own 5:3 framing. Also: F10.");
    {
        int z = lorule_opt_get(LO_ZOOM);
        if (opt_int("Zoom out", &z, 100, 140, 10,   /* layout.h LAYOUT_ZOOM_MIN .. MAX */ 100, "%d%%",
                    "Pulls the camera back so the top screen shows more of the world. 100%: the game's own view. In "
                    "game: PageDown / PageUp, or Ctrl + mouse wheel."))
            lorule_opt_set(LO_ZOOM, z);
    }
    opt_section("Rendering");
    {
        static char labels[8][40];
        static const char *names[8];
        for (int i = 0; i < 8; i++) {
            snprintf(labels[i], sizeof labels[i], "%dx (%d x %d)", i + 1, 400 * (i + 1), 240 * (i + 1));
            names[i] = labels[i];
        }
        int r = lorule_opt_get(LO_RES) - 1;
        if (opt_choice("Internal resolution", &r, names, 8, 0,
                       "How sharp the 3D image is: the 3DS's 400 x 240 times this. Higher is sharper and needs a faster "
                       "GPU. 8x suits a 4K or ultrawide screen.", false))
            lorule_opt_set(LO_RES, r + 1);
    }
    static const char *const tex[] = {"Original", "Sharp 2x", "Sharp 4x"};
    opt_pick("Textures", LO_TEXTURES, tex, 3, 1,
             "The game's own textures enlarged and sharpened when they load (a texture pack replaces them where it "
             "has one). Original: as on the 3DS.");
    static const char *const filt[] = {"Linear", "Nearest"};
    opt_pick("Screen filter", LO_FILTER, filt, 2, 0,
             "How the screens are scaled to the window. Linear: smooth. Nearest: hard pixel edges.");
    opt_end();
}

static void tab_audio(float scale) {
    opt_begin("##audio", scale);
    opt_section("Sound");
    int v = lorule_opt_get(LO_VOLUME);
    if (opt_int("Volume", &v, 0, 200, 5, 100, "%d%%", "The game's volume. 100% is the game's own level; above it, louder."))
        lorule_opt_set(LO_VOLUME, v);
    opt_bool("Muffle when paused", LO_MUFFLE, true,
             "Single screen: while Start's pause screen is up, the music plays quieter and muffled, as in other Zelda "
             "games.");
    opt_end();
}

static void tab_quit(float scale) {
    static int ask;   // 0: the two choices; 1: title screen?; 2: desktop?
    if (ask && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        ask = 0;
    bool in_game = lorule_in_game() != 0;
    const char *lost = in_game ? "\n\nProgress since your last save is lost." : "";
    char d1[200], d2[200];
    snprintf(d1, sizeof d1, "Starts the game over from its title screen.%s", lost);
    snprintf(d2, sizeof d2, "Closes Lorule.%s", lost);
    opt_begin("##quit", scale);
    opt_section("Quit");
    if (!ask) {
        if (opt_action("Quit to Title Screen", "", d1)) ask = 1;
        if (opt_action("Quit to Desktop", "", d2)) ask = 2;
    } else {
        if (opt_action(ask == 1 ? "Yes, quit to Title Screen" : "Yes, quit to Desktop", "", ask == 1 ? d1 : d2)) {
            int a = ask;
            ask = 0;
            if (a == 1) lorule_to_title();
            else lorule_quit();
        }
        if (opt_action("Cancel", "", "Stays where you are.")) ask = 0;
    }
    opt_end();
}

static void tabs_body(float scale) {
    struct Tab { const char *name; int id; };
    static const Tab tabs[] = {{"Controls", 0}, {"Video", 1}, {"Audio", 2}, {"Quit", 3}};
    const int ntabs = 4;
    int cur = 0;
    for (int i = 0; i < ntabs; i++) if (tabs[i].id == g_tab) cur = i;
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), binding = lorule_bind_waiting() >= 0;
    static int focused_tab = -99;   // the tab the controller's cursor is on (from the frame before; -99: none)
    if (!any_popup && !binding) {   // L / R (or Q / E) switch tabs
        int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) {
            g_tab_request = tabs[(cur + step + ntabs) % ntabs].id;
            if (focused_tab != -99) g_focus_tab = g_tab_request, g_focus_frames = 0;
        }
    }
    // Down with the cursor on the tab bar: the page's first row
    bool down_from_tab = focused_tab != -99 && ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
                         (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
                          ImGui::IsKeyPressed(ImGuiKey_DownArrow));
    opt_focus_first(down_from_tab);
    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        for (int k = 0; k < ntabs; k++) {
            const Tab &t = tabs[k];
            ImGuiTabItemFlags f = g_tab_request == t.id ? ImGuiTabItemFlags_SetSelected : 0;
            char lbl[64];
            snprintf(lbl, sizeof lbl, "  %s  ", t.name);
            // focus: the tab lights up a little with a gold bar along its bottom, instead of ImGui's outline
            bool lit = focused_tab == t.id && ImGui::GetCurrentContext()->NavCursorVisible;
            ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
            if (lit) {
                ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0.19f, 0.27f, 0.22f, 1));
                ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0.19f, 0.27f, 0.22f, 1));
            }
            bool focus_here = g_focus_tab == t.id || (g_focus_tab == -100 && t.id == g_tab);
            bool open = ImGui::BeginTabItem(lbl, NULL, f);
            ImGui::PopStyleColor(lit ? 3 : 1);
            if (focus_here) {   // the controller's cursor starts on this tab
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
                if (++g_focus_frames >= 4) g_focus_tab = -99, g_focus_frames = 0;
                else g_focus_tab = t.id;
            }
            if (lit) {
                ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                float h = 4 * scale > 2 ? 4 * scale : 2;
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x + 2, b.y - h), ImVec2(b.x - 2, b.y), IM_COL32(236, 194, 84, 255));
            }
            if (ImGui::IsItemFocused()) focused_tab = t.id;
            else if (focused_tab == t.id) focused_tab = -99;
            if (open) {
                g_tab = t.id;
                ImGui::Spacing();
                ImGui::BeginChild("##page", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
                switch (t.id) {
                case 0: tab_controls(scale); break;
                case 1: tab_video(scale); break;
                case 2: tab_audio(scale); break;
                case 3: tab_quit(scale); break;
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        g_tab_request = -2;
        opt_focus_first(false);
        ImGui::EndTabBar();
    }
}

extern "C" void menu_ui_frame(int ww, int wh) {
    if (!g_inited || ww <= 0 || wh <= 0) return;
    ImGui::SetCurrentContext(g_ctx);
    // built for ~1080 px tall; scaled to the window (fonts rebuilt when it changes)
    float scale = wh / 1080.0f;
    if (scale < 0.45f) scale = 0.45f;
    if (fabsf(scale - g_font_scale) > 0.02f) fonts_build(scale);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)ww, (float)wh);   // (pixels: the window may be high-DPI)
    io.DisplayFramebufferScale = ImVec2(1, 1);
    ImGui::NewFrame();

    // dim the game behind the menu
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    float w = fminf(io.DisplaySize.x * 0.9f, 1500 * scale), h = io.DisplaySize.y - 2 * 18 * scale;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::Begin("##menu", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushFont(g_font);
    // header: the title, and a close X in the corner (B / Esc too)
    ImGui::PushFont(g_font_big);
    ImGui::TextColored(kGoldV, "Settings");
    ImGui::PopFont();
    {
        float bx = 44 * scale;
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - bx);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
        bool close = ImGui::InvisibleButton("##close", ImVec2(bx, bx), ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImU32 col = hot ? IM_COL32(236, 194, 84, 255) : IM_COL32(220, 216, 205, 255);
        float m = bx * 0.3f, t = (hot ? 3.0f : 2.4f) * scale * 1.5f;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        if (hot) dl->AddRectFilled(p, ImVec2(p.x + bx, p.y + bx), IM_COL32(255, 255, 255, 20), 8 * scale);
        dl->AddLine(ImVec2(p.x + m, p.y + m), ImVec2(p.x + bx - m, p.y + bx - m), col, t);
        dl->AddLine(ImVec2(p.x + bx - m, p.y + m), ImVec2(p.x + m, p.y + bx - m), col, t);
        if (close) lorule_menu_close();
    }
    const char *note = lorule_menu_note();
    if (note && note[0]) hint(note);
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    bool binding = lorule_bind_waiting() >= 0;
    tabs_body(scale);
    // B with nothing deeper open closes the menu (not while a binding waits: menu.c has those keys then)
    if (!any_popup && !binding && lorule_bind_waiting() < 0 && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        lorule_menu_close();
    ImGui::PopFont();
    ImGui::End();
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}
