#ifndef HOMETILES_H
#define HOMETILES_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// R1 fork 1.4.2: Appearance > Home page tiles. The tiles on the home page on
// top, in their order (at most six), the rest underneath; a row is dragged by
// its grip between the two or within the first. The choice itself lives in
// main_menu.c.

extern lv_obj_t *hometiles_screen;

void hometiles_init(gui_config_t *cfg);

#endif /* HOMETILES_H */
