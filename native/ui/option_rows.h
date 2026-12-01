// Two-pane settings pages for the Esc / F1 menu (menu_ui.cpp), as in Trirod (the Echoes of Wisdom recomp, MIT, same
// author: runtime/ui/option_rows.mm): option rows on the left - an uppercase label, the value on the right (brighter
// when it isn't the default) - and the selected (controller) or hovered (mouse) row's description on the right.
// A / click changes a row (toggle / next value), left / right step it.
//
//   opt_begin("##video", scale);
//   opt_section("Display");
//   if (opt_toggle("Fullscreen", &fs, false, "Fills the screen.")) ...;
//   opt_end();
#pragma once

void opt_begin(const char *id, float scale);
void opt_section(const char *title);
bool opt_toggle(const char *label, bool *v, bool def, const char *desc);
// wrap: past the last value back to the first (and the other way); false: stops at the ends
bool opt_choice(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap = true);
// whole numbers lo..hi in steps of `step`; fmt formats it (e.g. "%d%%")
bool opt_int(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc);
// an action / item row with a value on the right (upper: the label in capitals); true when activated
bool opt_action(const char *label, const char *value, const char *desc, bool upper = true);
// the next row is shown greyed out and can't be changed
void opt_disable_next(void);
// rows after this sit one step in (+1) or back out (-1): options that belong to the row above
void opt_indent(int step);
void opt_end(void);
// the next page's first row takes the controller's cursor (Down from the tab bar)
void opt_focus_first(bool on);
