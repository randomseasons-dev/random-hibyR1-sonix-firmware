#ifndef SEARCH_H
#define SEARCH_H

#include "src/gui/shell/gui.h"

#include "src/system/library/library.h"

#include "lvgl/lvgl.h"

// The search page: a text field with the on-screen keyboard, results grouped
// under Tracks / Albums / Artists as the query is typed. Opened from the
// magnifier button on the Music page.
extern lv_obj_t *search_screen;

void search_init(gui_config_t *cfg);
void search_open(void);

// The same page, looking through one list alone: every track, or every album.
void search_open_in(library_list_t list);

#endif // SEARCH_H
