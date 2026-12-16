#include "main_menu.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/gui/apps/clockapps.h"
#include "src/gui/apps/musicstats.h"
#include "src/gui/audio/metronomepage.h"
#include "src/gui/ebook/ebookpage.h"
#include "src/gui/flappybird/flappybird.h"
#include "src/gui/gearboy/gearboypage.h"
#include "src/gui/library/audiobooks.h"
#include "src/gui/library/filespage.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/homebox.h"
#include "src/gui/shell/iconpacks.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/morepage.h"
#include "src/gui/library/music.h"
#include "src/gui/settings/settings.h"
#include "src/gui/streaming/streaming.h"
#include "src/gui/wireless/wireless.h"
#include "src/gui/shell/switcher.h"
#include "src/system/core/config.h"

#include "lvgl/lvgl.h"

lv_obj_t *main_menu_screen;

typedef struct {
	const char *key; // what [home] tiles carries; never renamed
	grid_entry_t entry;
	const lv_image_dsc_t *small_icon; // the 112 px picture, for the settings list
} home_tile_def_t;

// The six of the stock home page first, in their stock order, then the More
// page's tiles at the home page's size.
static const home_tile_def_t TILES[HOME_TILE_COUNT] = {
	[HOME_TILE_MUSIC] = {"music", {"music", &icon_menu_music, &music_screen, NULL}, &icon_menu_music},
	[HOME_TILE_STREAMING] = {"streaming", {"streaming", &icon_menu_streaming, &streaming_screen, NULL},
							 &icon_menu_streaming},
	[HOME_TILE_WIRELESS] = {"wireless", {"wireless", &icon_menu_wireless, &wireless_screen, NULL},
							&icon_menu_wireless},
	[HOME_TILE_AUDIOBOOKS] = {"audiobooks", {"audiobooks", &icon_menu_audiobooks, &audiobooks_screen, NULL},
							  &icon_menu_audiobooks},
	[HOME_TILE_MORE] = {"more", {"more", &icon_menu_more, &morepage_screen, NULL}, &icon_menu_more},
	[HOME_TILE_SETTINGS] = {"settings", {"settings", &icon_menu_settings, &settings_screen, NULL},
							&icon_menu_settings},
#if GB_CORE
	[HOME_TILE_GEARBOY] = {"gearboy", {"gearboy", &icon_menu_gearboy_home, &gearboypage_screen, NULL},
						   &icon_menu_gearboy},
#endif
	[HOME_TILE_BOOKS] = {"books", {"books", &icon_menu_books_home, NULL, ebookpage_open}, &icon_menu_books},
	[HOME_TILE_FILES] = {"file_explorer", {"file_explorer", &icon_menu_file_explorer_home, NULL, filespage_open},
						 &icon_menu_file_explorer},
	[HOME_TILE_FLAPPY] = {"flappy_bird", {"flappy_bird", &icon_menu_flappy_bird_home, NULL, flappybird_open},
						  &icon_menu_flappy_bird},
	[HOME_TILE_METRONOME] = {"metronome", {"metronome", &icon_menu_metronome_home, &metronomepage_screen, NULL},
							 &icon_menu_metronome},
	[HOME_TILE_COUNTDOWN] = {"countdown", {"countdown", &icon_menu_countdown_home, &countdownpage_screen, NULL},
							 &icon_menu_countdown},
	[HOME_TILE_STOPWATCH] = {"stopwatch", {"stopwatch", &icon_menu_stopwatch_home, &stopwatchpage_screen, NULL},
							 &icon_menu_stopwatch},
	[HOME_TILE_STATS] = {"music_stats", {"music_stats", &icon_menu_stats_home, &musicstats_screen, NULL},
						 &icon_menu_stats},
};

static home_tile_t in_use[HOME_TILES_MAX];
static int in_use_n;
static home_tile_t hidden_list[HOME_TILE_COUNT];
static int hidden_n;
static bool order_loaded;
static lv_obj_t *tile_grid;
static gui_config_t *grid_cfg;

static bool tile_exists(int t) { return t >= 0 && t < HOME_TILE_COUNT && TILES[t].key != NULL; }

static int tile_by_key(const char *key, size_t len) {
	for (int t = 0; t < HOME_TILE_COUNT; t++) {
		if (tile_exists(t) && strlen(TILES[t].key) == len && strncmp(TILES[t].key, key, len) == 0) {
			return t;
		}
	}
	return -1;
}

// The ones not on the page, in the table's order.
static void hidden_rebuild(void) {
	hidden_n = 0;
	for (int t = 0; t < HOME_TILE_COUNT; t++) {
		if (!tile_exists(t)) {
			continue;
		}
		bool used = false;
		for (int i = 0; i < in_use_n; i++) {
			used |= in_use[i] == (home_tile_t)t;
		}
		if (!used) {
			hidden_list[hidden_n++] = (home_tile_t)t;
		}
	}
}

static void order_load(void) {
	if (order_loaded) {
		return;
	}
	order_loaded = true;
	in_use_n = 0;

	const char *saved = config_get("home", "tiles", "");
	if (!saved || !saved[0]) {
		// Never arranged: the stock six.
		for (int t = HOME_TILE_MUSIC; t <= HOME_TILE_SETTINGS; t++) {
			in_use[in_use_n++] = (home_tile_t)t;
		}
	} else {
		const char *p = saved;
		while (*p && in_use_n < HOME_TILES_MAX) {
			const char *end = strchr(p, ',');
			size_t len = end ? (size_t)(end - p) : strlen(p);
			int t = tile_by_key(p, len);
			bool dup = false;
			for (int i = 0; i < in_use_n; i++) {
				dup |= (int)in_use[i] == t;
			}
			if (t >= 0 && !dup) {
				in_use[in_use_n++] = (home_tile_t)t;
			}
			if (!end) {
				break;
			}
			p = end + 1;
		}
	}

	// Settings always: a file that left it out gets it back, in the last place
	// if the page was full.
	bool settings = false;
	for (int i = 0; i < in_use_n; i++) {
		settings |= in_use[i] == HOME_TILE_SETTINGS;
	}
	if (!settings) {
		if (in_use_n == HOME_TILES_MAX) {
			in_use_n--;
		}
		in_use[in_use_n++] = HOME_TILE_SETTINGS;
	}
	hidden_rebuild();
}

static void order_save(void) {
	char text[256];
	size_t used = 0;
	text[0] = '\0';
	for (int i = 0; i < in_use_n; i++) {
		int wrote = snprintf(text + used, sizeof(text) - used, "%s%s", i ? "," : "", TILES[in_use[i]].key);
		if (wrote <= 0 || (size_t)wrote >= sizeof(text) - used) {
			break;
		}
		used += (size_t)wrote;
	}
	config_set("home", "tiles", text);
	config_save();
}

// R1 fork 1.5.5-beta1: with the play box on, the tiles go under it, three
// across in two rows, their pictures shown smaller.
#define BOXED_COLUMNS 3
#define BOXED_ROWS 2
#define BOXED_ICON (iconpacks_current() == ICONPACK_TILES ? 112 : 96)
#define BOXED_NAME_GAP 10
#define BOXED_GAP 14 // gridpage.c's GRID_GAP

static void fit_boxed_icons(void) {
	if (!tile_grid || !homebox_enabled()) {
		return;
	}
	uint32_t n = lv_obj_get_child_count(tile_grid);
	for (uint32_t i = 0; i < n; i++) {
		lv_obj_t *tile = lv_obj_get_child(tile_grid, (int32_t)i);
		lv_obj_t *icon = tile && lv_obj_get_child_count(tile) > 0 ? lv_obj_get_child(tile, 0) : NULL;
		const lv_image_dsc_t *line = icon ? lv_obj_get_user_data(icon) : NULL;
		if (!line) {
			continue;
		}
		const lv_image_dsc_t *shown = line;
		iconpacks_lookup(line, iconpacks_current(), &shown, NULL);
		uint32_t w = shown->header.w ? shown->header.w : BOXED_ICON;
		iconpacks_apply(icon, line, (uint32_t)(LV_SCALE_NONE * BOXED_ICON / w));
		lv_obj_set_size(icon, BOXED_ICON, BOXED_ICON);
		lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CENTER);
	}
}

static void layout_home(void) {
	if (!tile_grid || !grid_cfg) {
		return;
	}
	int top = grid_cfg->top_bar_height;
	bool boxed = homebox_enabled();
	int grid_top = boxed ? top + HOMEBOX_HEIGHT : top;
	int grid_h = grid_cfg->screen_height - grid_top;
	lv_obj_set_height(tile_grid, grid_h);
	lv_obj_align(tile_grid, LV_ALIGN_TOP_LEFT, 0, grid_top);
	if (!boxed) {
		return;
	}
	int usable_w = grid_cfg->screen_width - 2 * grid_cfg->padding;
	int usable_h = grid_h - 2 * grid_cfg->padding;
	int tile_w = (usable_w - (BOXED_COLUMNS - 1) * BOXED_GAP) / BOXED_COLUMNS;
	int tile_h = (usable_h - (BOXED_ROWS - 1) * BOXED_GAP) / BOXED_ROWS;
	// Every picture at the same height whatever its name needs: the block is
	// hung from the top of the tile, with room for a name of two lines, rather
	// than centred, which lifted the pictures over the longer names.
	int name_h = 2 * lv_font_get_line_height(&font_ui_22);
	int spare = tile_h - BOXED_ICON - BOXED_NAME_GAP - name_h;
	uint32_t n = lv_obj_get_child_count(tile_grid);
	for (uint32_t i = 0; i < n; i++) {
		lv_obj_t *tile = lv_obj_get_child(tile_grid, (int32_t)i);
		lv_obj_set_size(tile, tile_w, tile_h);
		lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_top(tile, spare > 0 ? spare / 2 : 0, 0);
		lv_obj_set_style_pad_bottom(tile, 0, 0);
		lv_obj_set_style_pad_gap(tile, BOXED_NAME_GAP, 0);
		lv_obj_t *name = lv_obj_get_child(tile, 1);
		if (name) {
			lv_obj_set_style_text_font(name, &font_ui_22, 0);
			lv_obj_set_style_text_line_space(name, 0, 0);
			lv_obj_set_height(name, name_h);
			lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
		}
	}
	fit_boxed_icons();
}

static void rebuild_tiles(void) {
	if (!tile_grid || !grid_cfg) {
		return;
	}
	order_load();
	grid_entry_t entries[HOME_TILES_MAX];
	for (int i = 0; i < in_use_n; i++) {
		entries[i] = TILES[in_use[i]].entry;
	}
	gridpage_set_entries(tile_grid, grid_cfg, entries, in_use_n, 2, 3, false);
	layout_home();
}

void homebox_set_enabled(bool on) {
	if (on == homebox_enabled()) {
		return;
	}
	config_set_bool("ui", "home_play_box", on);
	config_save();
	homebox_forget_cache(); // homebox_enabled() caches the choice
	homebox_show(on);
	rebuild_tiles();
}

int home_tiles_in_use_count(void) {
	order_load();
	return in_use_n;
}

home_tile_t home_tiles_in_use_at(int position) {
	order_load();
	return position >= 0 && position < in_use_n ? in_use[position] : HOME_TILE_SETTINGS;
}

int home_tiles_hidden_count(void) {
	order_load();
	return hidden_n;
}

home_tile_t home_tiles_hidden_at(int position) {
	order_load();
	return position >= 0 && position < hidden_n ? hidden_list[position] : HOME_TILE_SETTINGS;
}

bool home_tiles_move_in_use(home_tile_t tile, int position) {
	order_load();
	int from = -1;
	for (int i = 0; i < in_use_n; i++) {
		if (in_use[i] == tile) {
			from = i;
		}
	}
	if (from < 0 && in_use_n >= HOME_TILES_MAX) {
		return false;
	}
	if (from >= 0) {
		memmove(&in_use[from], &in_use[from + 1], (size_t)(in_use_n - from - 1) * sizeof(in_use[0]));
		in_use_n--;
	}
	if (position < 0) {
		position = 0;
	}
	if (position > in_use_n) {
		position = in_use_n;
	}
	memmove(&in_use[position + 1], &in_use[position], (size_t)(in_use_n - position) * sizeof(in_use[0]));
	in_use[position] = tile;
	in_use_n++;
	hidden_rebuild();
	order_save();
	rebuild_tiles();
	return true;
}

bool home_tiles_move_hidden(home_tile_t tile, int position) {
	(void)position; // the ones left out keep the table's order
	order_load();
	if (tile == HOME_TILE_SETTINGS) {
		return false;
	}
	for (int i = 0; i < in_use_n; i++) {
		if (in_use[i] == tile) {
			memmove(&in_use[i], &in_use[i + 1], (size_t)(in_use_n - i - 1) * sizeof(in_use[0]));
			in_use_n--;
			hidden_rebuild();
			order_save();
			rebuild_tiles();
			break;
		}
	}
	return true;
}

const char *home_tile_tag(home_tile_t tile) { return tile_exists(tile) ? TILES[tile].entry.label : "settings"; }

const lv_image_dsc_t *home_tile_icon(home_tile_t tile) {
	return tile_exists(tile) ? TILES[tile].small_icon : &icon_menu_settings;
}

void main_menu_init(gui_config_t *cfg) {
	// Music and Audiobooks both open with the card out or at a computer, and
	// say so on their own page. Built empty and filled from the saved choice.
	grid_cfg = cfg;
	tile_grid = gridpage_build(main_menu_screen, cfg, NULL, 0, 2, 3, false);
	homebox_init(main_menu_screen, cfg->top_bar_height);
	// A pack change repaints the tiles at full size; this puts them back.
	iconpacks_register_refresh(layout_home);
	rebuild_tiles();
}
