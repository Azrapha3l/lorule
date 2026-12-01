"""The Esc / F1 menu's sources (native/ui: Trirod's settings window on Dear ImGui, third_party/imgui) and their flags,
for tools/link_pe.py and tools/link_recomp_elf.py. C++ without exceptions, RTTI or thread-safe statics and without the
C++ library, so the program still links with the C toolchain alone."""

UI_SOURCES = [
    "third_party/imgui/imgui.cpp",
    "third_party/imgui/imgui_draw.cpp",
    "third_party/imgui/imgui_tables.cpp",
    "third_party/imgui/imgui_widgets.cpp",
    "third_party/imgui/backends/imgui_impl_sdl3.cpp",
    "third_party/imgui/backends/imgui_impl_opengl3.cpp",
    "native/ui/option_rows.cpp",
    "native/ui/menu_ui.cpp",
    "native/ui/menu_font_data.c",   # the embedded font (.incbin, relative to the source folder)
]


def ui_flags(src, base, sdl_include):
    """compiler flags for one UI source: base = the target / FP flags of the native layer"""
    inc = ["-Ithird_party/imgui", "-Inative/ui", "-I" + sdl_include]
    if src.endswith(".c"):
        return base + ["-std=gnu11", "-O2"] + inc
    return base + ["-std=c++17", "-O2", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-strict-aliasing",
                   "-DIMGUI_DISABLE_DEMO_WINDOWS", "-DIMGUI_DISABLE_DEBUG_TOOLS", "-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS",
                   "-DIMGUI_DISABLE_WIN32_FUNCTIONS", "-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS", "-w"] + inc


def obj_name(nobj, src):
    return "%s/ui/%s.o" % (nobj, src.replace("/", "_").rsplit(".", 1)[0])
