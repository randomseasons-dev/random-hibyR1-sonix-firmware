#ifndef SETTINGS_H
#define SETTINGS_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

extern lv_obj_t *settings_screen;

void settings_init(gui_config_t *cfg);

// Hands power.c the screen timeout as it was last left ([power]
// screen_off_seconds). Call once at startup, after power_init(); the Screen
// page calls it again whenever the slider moves.
void settings_apply_screen_off(void);

// Shows or hides the developer options entry according to whether it has been
// unlocked. The page is built once at startup, so it has to be told when the
// five taps on the build number unlock it.
void settings_refresh_devoptions(void);

// R1 fork 1.5.2: the screen's rows (brightness, screen off, screensaver,
// rotation), built into the Display page's list.
void settings_build_screen_rows(lv_obj_t *container, lv_obj_t *screen);

#endif // SETTINGS_H
