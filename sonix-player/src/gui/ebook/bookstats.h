#ifndef BOOKSTATS_H
#define BOOKSTATS_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// Reading stats (R1 fork 1.5.8), opened from the corner of the shelf. The look
// is the listening stats' (src/gui/apps/musicstats.c), the numbers booklib's.

extern lv_obj_t *bookstats_screen;

void bookstats_init(gui_config_t *cfg);

#endif /* BOOKSTATS_H */
