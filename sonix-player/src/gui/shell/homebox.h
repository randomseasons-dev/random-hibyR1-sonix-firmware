#ifndef HOMEBOX_H
#define HOMEBOX_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.5-beta1: the play box at the top of the home page -- the
// current song's cover, title and artist with previous, play/pause and next.
// An option on the Display page, off by default.

#define HOMEBOX_HEIGHT 210

bool homebox_enabled(void);
// Drops the cached choice, after the config changed (main_menu.c).
void homebox_forget_cache(void);
// Saves the choice and lays the home page out again.
void homebox_set_enabled(bool on);

// Builds the box on the home page, under the status bar. Hidden while off.
void homebox_init(lv_obj_t *screen, int top);
void homebox_show(bool on);

#endif
