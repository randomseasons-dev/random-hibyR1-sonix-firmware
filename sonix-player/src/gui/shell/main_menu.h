#ifndef MAIN_MENU_H
#define MAIN_MENU_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

extern lv_obj_t *main_menu_screen;

void main_menu_init(gui_config_t *cfg);

// R1 fork 1.5.4: the home page's look, one of GRID_STYLE_* (gridpage.h).
int main_menu_style(void);
void main_menu_set_style(int style);

// R1 fork 1.4.2: the home page's tiles are the user's to choose: any of the
// tiles below, at most HOME_TILES_MAX of them (the page does not scroll), in
// the order they are arranged in (settings/hometiles.c). Settings is always
// among them: without it there would be no way back to this choice. Kept in
// [home] tiles, by name.
typedef enum {
	HOME_TILE_MUSIC = 0,
	HOME_TILE_STREAMING,
	HOME_TILE_WIRELESS,
	HOME_TILE_AUDIOBOOKS,
	HOME_TILE_MORE,
	HOME_TILE_SETTINGS,
	HOME_TILE_GEARBOY,
	HOME_TILE_BOOKS,
	HOME_TILE_FILES,
	HOME_TILE_FLAPPY,
	HOME_TILE_METRONOME,
	HOME_TILE_COUNTDOWN,
	HOME_TILE_STOPWATCH,
	HOME_TILE_STATS,
	HOME_TILE_COUNT,
} home_tile_t;

#define HOME_TILES_MAX 6

int home_tiles_in_use_count(void);
home_tile_t home_tiles_in_use_at(int position);
int home_tiles_hidden_count(void);
home_tile_t home_tiles_hidden_at(int position);

// Puts `tile` on the home page at `position`, or moves it there. False, and
// nothing changes, when the page is full and the tile is not on it yet.
bool home_tiles_move_in_use(home_tile_t tile, int position);
// Takes `tile` off the home page. False for Settings, which stays.
bool home_tiles_move_hidden(home_tile_t tile, int position);

const char *home_tile_tag(home_tile_t tile);
const lv_image_dsc_t *home_tile_icon(home_tile_t tile);

#endif
