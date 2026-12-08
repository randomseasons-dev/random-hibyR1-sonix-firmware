#ifndef GUI_GEARBOYPLAY_H
#define GUI_GEARBOYPLAY_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// The play screen: the Game Boy scaled three times at the top, the controls
// below.
//
// 160x144 times three is 480x432, exactly the panel width and 432 of its rows.
// What is left is the button pad: 368 rows on the R1, which hold the D-pad,
// A/B, and Select and Start under them.

extern lv_obj_t *gearboyplay_screen;

void gearboyplay_init(gui_config_t *cfg);

// Starts a game and opens the screen. The title comes from the database.
void gearboyplay_open(const char *rom_path, const char *title);

#endif /* GUI_GEARBOYPLAY_H */
