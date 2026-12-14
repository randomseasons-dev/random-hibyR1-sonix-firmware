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
#include "src/gui/shell/gridpage.h"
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

static void rebuild_tiles(void) {
	if (!tile_grid || !grid_cfg) {
		return;
	}
	order_load();
	grid_entry_t entries[HOME_TILES_MAX];
	for (int i = 0; i < in_use_n; i++) {
		entries[i] = TILES[in_use[i]].entry;
	}
	gridpage_set_entries_styled(tile_grid, grid_cfg, entries, in_use_n, 2, 3, false,
								(int)config_get_int("home", "style", GRID_STYLE_LINE));
}

// R1 fork 1.5.4: Display -> Home screen style.
int main_menu_style(void) {
	long style = config_get_int("home", "style", GRID_STYLE_LINE);
	return style >= GRID_STYLE_LINE && style < GRID_STYLE_COUNT ? (int)style : GRID_STYLE_LINE;
}

void main_menu_set_style(int style) {
	if (style < GRID_STYLE_LINE || style >= GRID_STYLE_COUNT || style == main_menu_style()) {
		return;
	}
	config_set_int("home", "style", style);
	config_save();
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
	rebuild_tiles();
}
