#ifndef MUSICSTATS_H
#define MUSICSTATS_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// R1 fork 1.4.2: Music stats, a tile for the home page. How much has been
// listened to, and the most played artists, genres, albums and formats, from
// the play counts the library already keeps (library_stats_*). Read when the
// page is opened and at no other time: nothing runs while music plays.

extern lv_obj_t *musicstats_screen;

void musicstats_init(gui_config_t *cfg);

#endif /* MUSICSTATS_H */
