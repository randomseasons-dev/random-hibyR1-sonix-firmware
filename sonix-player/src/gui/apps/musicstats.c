#include "musicstats.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/library/library.h"

// ---------------------------------------------------------------------------
// Listening stats (R1 fork 1.4.2 as Music stats; 1.5.3 time filter; 1.5.4 one
// period button with a menu, remembered; numbers as tiles; artist pictures;
// most used outputs)
// ---------------------------------------------------------------------------

lv_obj_t *musicstats_screen;

#define TOP_N 5
#define BAR_H 8
#define THUMB 56	 // the round picture beside a most played artist
#define TILE_ICON 44 // the tinted circle an icon sits in

static lv_obj_t *page;
static lv_obj_t *body; // rebuilt every time the page opens or the period changes

// The time filter: one button that opens a menu. All is the default; the
// choice is kept ([stats] period) and the page opens on it next time.
typedef enum { PERIOD_TODAY, PERIOD_3_DAYS, PERIOD_WEEK, PERIOD_MONTH, PERIOD_YEAR, PERIOD_ALL, PERIOD_COUNT } period_t;
static const char *const PERIOD_KEYS[PERIOD_COUNT] = {
	"musicstats_today", "musicstats_3_days", "musicstats_week", "musicstats_month", "musicstats_year", "musicstats_all",
};
static period_t period = PERIOD_ALL;
static lv_obj_t *period_value;
static popover_item_t period_items[PERIOD_COUNT];

// The artist pictures: the cover of each artist's most played track, loaded
// one per timer tick after the page is drawn so opening it never waits on the
// card. Freed with the body.
static lv_obj_t *thumb_obj[TOP_N];
static char thumb_path[TOP_N][384];
static cover_image_t thumb_img[TOP_N];
static bool thumb_loaded[TOP_N];
static int thumb_count, thumb_next;
static lv_timer_t *thumb_timer;

// The Unix time the chosen period starts at; 0 for All.
static long long period_since(void) {
	time_t now = time(NULL);
	switch (period) {
	case PERIOD_TODAY: {
		struct tm local;
		if (!localtime_r(&now, &local)) {
			return (long long)now - 86400;
		}
		local.tm_hour = 0;
		local.tm_min = 0;
		local.tm_sec = 0;
		return (long long)mktime(&local);
	}
	case PERIOD_3_DAYS: return (long long)now - 3LL * 86400;
	case PERIOD_WEEK: return (long long)now - 7LL * 86400;
	case PERIOD_MONTH: return (long long)now - 30LL * 86400;
	case PERIOD_YEAR: return (long long)now - 365LL * 86400;
	default: return 0;
	}
}

static lv_obj_t *card(lv_obj_t *parent) {
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_add_style(c, &theme_style_card, 0);
	lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_radius(c, 16, 0);
	lv_obj_set_style_border_width(c, 0, 0);
	lv_obj_set_style_shadow_width(c, 0, 0);
	lv_obj_set_style_pad_all(c, 18, 0);
	lv_obj_set_style_pad_row(c, 14, 0);
	lv_obj_set_scrollable(c, false);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	return c;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *font, bool dim) {
	lv_obj_t *label = lv_label_create(parent);
	lv_obj_add_style(label, dim ? &theme_style_text_dim : &theme_style_text, 0);
	lv_obj_set_style_text_font(label, font, 0);
	lv_label_set_text(label, s);
	return label;
}

// A plain box with no style of its own, for layout.
static lv_obj_t *box(lv_obj_t *parent) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_scrollable(b, false);
	return b;
}

// An icon in a circle of the accent at low strength, the icon itself in the
// accent: the badge every tile and output row starts with.
static lv_obj_t *icon_badge(lv_obj_t *parent, const lv_image_dsc_t *icon, int size) {
	lv_obj_t *circle = lv_obj_create(parent);
	lv_obj_remove_style_all(circle);
	lv_obj_set_size(circle, size, size);
	lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(circle, theme()->accent, 0);
	lv_obj_set_style_bg_opa(circle, LV_OPA_20, 0);
	lv_obj_remove_flag(circle, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_scrollable(circle, false);
	lv_obj_t *img = lv_image_create(circle);
	lv_image_set_src(img, icon);
	lv_obj_set_style_image_recolor(img, theme()->accent_text, 0);
	lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
	lv_obj_center(img);
	return circle;
}

// "12 h 05 min", or "35 min".
static void format_time(long seconds, char *out, size_t size) {
	long h = seconds / 3600, m = seconds / 60 % 60;
	if (h > 0) {
		snprintf(out, size, "%ld h %02ld min", h, m);
	} else {
		snprintf(out, size, "%ld min", m);
	}
}

// One stat tile: badge, the number large, what it counts small.
static void stat_tile(lv_obj_t *row, const lv_image_dsc_t *icon, const char *number, const char *what) {
	lv_obj_t *t = lv_obj_create(row);
	lv_obj_remove_style_all(t);
	lv_obj_set_size(t, lv_pct(48), LV_SIZE_CONTENT);
	lv_obj_set_style_radius(t, 14, 0);
	lv_obj_set_style_bg_color(t, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(t, 14, 0);
	lv_obj_set_style_pad_row(t, 6, 0);
	lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_scrollable(t, false);
	icon_badge(t, icon, TILE_ICON);
	text(t, number, &font_ui_36_bold, false);
	text(t, what, &font_ui_20, true);
}

static void totals_card(void) {
	long plays = 0, tracks = 0, seconds = 0;
	library_stats_totals(period_since(), &plays, &tracks, &seconds);

	lv_obj_t *c = card(body);
	lv_obj_t *head = box(c);
	lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(head, 14, 0);
	icon_badge(head, &icon_headphones, TILE_ICON + 12);
	lv_obj_t *words = box(head);
	lv_obj_set_width(words, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(words, LV_FLEX_FLOW_COLUMN);
	text(words, tr("musicstats_listened"), &font_ui_20, true);
	char line[64];
	format_time(seconds, line, sizeof(line));
	lv_obj_t *big = text(words, line, &font_ui_36_bold, false);
	lv_obj_set_style_text_color(big, theme()->accent_text, 0);

	lv_obj_t *row = box(c);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	char number[24];
	snprintf(number, sizeof(number), "%ld", plays);
	stat_tile(row, &icon_circle_play, number, tr("musicstats_plays_word"));
	snprintf(number, sizeof(number), "%ld", tracks);
	stat_tile(row, &icon_music_note, number, tr("musicstats_tracks_word"));
}

// A bar as long as `value`'s share of `most`.
static void share_bar(lv_obj_t *parent, long value, long most) {
	lv_obj_t *track = lv_obj_create(parent);
	lv_obj_remove_style_all(track);
	lv_obj_set_size(track, lv_pct(100), BAR_H);
	lv_obj_set_style_radius(track, BAR_H / 2, 0);
	lv_obj_set_style_bg_color(track, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
	lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *bar = lv_obj_create(track);
	lv_obj_remove_style_all(bar);
	int pct = most > 0 ? (int)(value * 100 / most) : 0;
	lv_obj_set_size(bar, lv_pct(pct < 3 ? 3 : pct), BAR_H);
	lv_obj_set_style_radius(bar, BAR_H / 2, 0);
	lv_obj_add_style(bar, &theme_style_fill_bg, 0);
}

// A row: the name and count with the bar under them. The caller puts a badge
// or a picture in front (index 0 of the returned row).
static lv_obj_t *item_row(lv_obj_t *parent, const char *name, const char *count, long value, long most) {
	lv_obj_t *item = box(parent);
	lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(item, 14, 0);

	lv_obj_t *right = box(item);
	lv_obj_set_flex_grow(right, 1);
	lv_obj_set_width(right, 0);
	lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(right, 6, 0);

	lv_obj_t *line = box(right);
	lv_obj_t *label = text(line, name, &font_ui_24, false);
	lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
	lv_obj_set_width(label, lv_pct(68));
	lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
	lv_obj_t *n = text(line, count, &font_ui_22_bold, false);
	lv_obj_set_style_text_color(n, theme()->accent_text, 0);
	lv_obj_align(n, LV_ALIGN_RIGHT_MID, 0, 0);

	share_bar(right, value, most);
	return item;
}

// The round place an artist's picture goes into: the artist glyph until the
// picture is in.
static lv_obj_t *thumb_holder(lv_obj_t *row) {
	lv_obj_t *holder = lv_obj_create(row);
	lv_obj_remove_style_all(holder);
	lv_obj_set_size(holder, THUMB, THUMB);
	lv_obj_set_style_radius(holder, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_clip_corner(holder, true, 0);
	lv_obj_set_style_bg_color(holder, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(holder, LV_OPA_COVER, 0);
	lv_obj_remove_flag(holder, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_scrollable(holder, false);
	lv_obj_t *glyph = lv_image_create(holder);
	lv_image_set_src(glyph, &icon_artist);
	lv_obj_add_style(glyph, &theme_style_icon, 0);
	lv_obj_center(glyph);
	lv_obj_move_to_index(holder, 0);
	return holder;
}

static void thumbs_free(void) {
	if (thumb_timer) {
		lv_timer_delete(thumb_timer);
		thumb_timer = NULL;
	}
	for (int i = 0; i < TOP_N; i++) {
		if (thumb_loaded[i]) {
			cover_free(&thumb_img[i]);
			thumb_loaded[i] = false;
		}
		thumb_obj[i] = NULL;
	}
	thumb_count = thumb_next = 0;
}

static void thumb_timer_cb(lv_timer_t *timer) {
	(void)timer;
	if (thumb_next >= thumb_count) {
		lv_timer_delete(thumb_timer);
		thumb_timer = NULL;
		return;
	}
	int i = thumb_next++;
	if (!thumb_obj[i] || !thumb_path[i][0]) {
		return;
	}
	memset(&thumb_img[i], 0, sizeof(thumb_img[i]));
	if (!cover_load_for_file(thumb_path[i], THUMB, THUMB, COVER_FIT_COVER, &thumb_img[i])) {
		return; // no picture: the glyph stays
	}
	thumb_loaded[i] = true;
	lv_obj_clean(thumb_obj[i]);
	lv_obj_t *img = lv_image_create(thumb_obj[i]);
	lv_image_set_src(img, &thumb_img[i].dsc);
	lv_obj_center(img);
}

// The top few of one kind, each with a bar as long as its share of the first.
static void top_card(library_stat_t kind, const char *heading) {
	library_stat_row_t rows[TOP_N];
	int n = library_stats_top(kind, period_since(), rows, TOP_N);

	settingsrow_heading(body, heading);
	lv_obj_t *c = card(body);
	if (n == 0) {
		lv_obj_t *none = text(c, tr("musicstats_nothing_yet"), &font_ui_22, true);
		lv_obj_set_width(none, lv_pct(100));
		lv_label_set_long_mode(none, LV_LABEL_LONG_WRAP);
		return;
	}
	long most = rows[0].plays > 0 ? rows[0].plays : 1;
	for (int i = 0; i < n; i++) {
		char count[24];
		snprintf(count, sizeof(count), "%ld", rows[i].plays);
		lv_obj_t *row = item_row(c, rows[i].name, count, rows[i].plays, most);
		if (kind == LIBRARY_STAT_ARTIST && thumb_count < TOP_N) {
			snprintf(thumb_path[thumb_count], sizeof(thumb_path[0]), "%s", rows[i].path);
			thumb_obj[thumb_count++] = thumb_holder(row);
		}
	}
}

// R1 fork 1.5.4: listening time per output.
static void outputs_card(void) {
	static const char *const names[LIBRARY_OUTPUT_COUNT] = {
		"musicstats_out_jack", "musicstats_out_bluetooth", "musicstats_out_wired_dac", "musicstats_out_bt_dac",
	};
	const lv_image_dsc_t *icons[LIBRARY_OUTPUT_COUNT] = {
		&icon_headphones, &icon_bluetooth, &icon_usbaudioout, &icon_bluetooth_receiver,
	};
	int outputs[LIBRARY_OUTPUT_COUNT];
	long seconds[LIBRARY_OUTPUT_COUNT];
	int n = library_output_time_top(period_since(), outputs, seconds, LIBRARY_OUTPUT_COUNT);

	settingsrow_heading(body, "musicstats_outputs");
	lv_obj_t *c = card(body);
	if (n == 0) {
		lv_obj_t *none = text(c, tr("musicstats_outputs_nothing"), &font_ui_22, true);
		lv_obj_set_width(none, lv_pct(100));
		lv_label_set_long_mode(none, LV_LABEL_LONG_WRAP);
		return;
	}
	long most = seconds[0] > 0 ? seconds[0] : 1;
	for (int i = 0; i < n; i++) {
		int k = outputs[i];
		if (k < 0 || k >= LIBRARY_OUTPUT_COUNT) {
			continue;
		}
		char when[32];
		format_time(seconds[i], when, sizeof(when));
		lv_obj_t *row = item_row(c, tr(names[k]), when, seconds[i], most);
		lv_obj_t *badge = icon_badge(row, icons[k], TILE_ICON);
		lv_obj_move_to_index(badge, 0);
	}
}

static void build_body(void) {
	thumbs_free(); // the pictures go before the objects that show them
	if (body) {
		lv_obj_delete(body);
	}
	body = lv_obj_create(page);
	lv_obj_remove_style_all(body);
	lv_obj_set_size(body, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(body, 10, 0);
	lv_obj_set_style_pad_bottom(body, 24, 0);

	totals_card();
	top_card(LIBRARY_STAT_ARTIST, "musicstats_artists");
	top_card(LIBRARY_STAT_GENRE, "musicstats_genres");
	top_card(LIBRARY_STAT_ALBUM, "musicstats_albums");
	top_card(LIBRARY_STAT_FORMAT, "musicstats_formats");
	outputs_card();

	lv_obj_t *note = text(body, tr(period == PERIOD_ALL ? "musicstats_note" : "musicstats_note_dated"), &font_ui_20, true);
	lv_obj_set_width(note, lv_pct(100));
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);

	if (thumb_count > 0) {
		thumb_timer = lv_timer_create(thumb_timer_cb, 40, NULL);
	}
}

static void period_label_draw(void) {
	if (period_value) {
		lv_label_set_text(period_value, tr(PERIOD_KEYS[period]));
	}
}

static void period_chosen(void *user) {
	period_t chosen = (period_t)(intptr_t)user;
	if (chosen == period) {
		return;
	}
	period = chosen;
	config_set_int("stats", "period", (long)period);
	config_save();
	period_label_draw();
	build_body();
	lv_obj_scroll_to_y(page, 0, LV_ANIM_OFF);
}

static void period_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	for (int i = 0; i < PERIOD_COUNT; i++) {
		period_items[i].label = tr(PERIOD_KEYS[i]);
		period_items[i].action = period_chosen;
		period_items[i].user = (void *)(intptr_t)i;
		period_items[i].checked = i == (int)period;
	}
	popover_show(lv_event_get_current_target(e), period_items, PERIOD_COUNT);
}

// The one period button: "Period" on the left, the choice and a chevron on
// the right.
static void build_period_button(void) {
	lv_obj_t *btn = lv_btn_create(page);
	lv_obj_set_size(btn, lv_pct(100), 64);
	lv_obj_add_style(btn, &theme_style_card, 0);
	lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(btn, 16, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_hor(btn, 18, 0);
	lv_obj_set_style_pad_ver(btn, 0, 0);
	lv_obj_add_event_cb(btn, period_clicked_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *label = text(btn, tr("musicstats_period"), &font_ui_24, false);
	lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);

	lv_obj_t *chevron = lv_image_create(btn);
	lv_image_set_src(chevron, &icon_chevron_down);
	lv_obj_set_style_image_recolor(chevron, theme()->accent_text, 0);
	lv_obj_set_style_image_recolor_opa(chevron, LV_OPA_COVER, 0);
	lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, 0, 0);

	period_value = text(btn, "", &font_ui_24_bold, false);
	lv_obj_set_style_text_color(period_value, theme()->accent_text, 0);
	lv_obj_align(period_value, LV_ALIGN_RIGHT_MID, -40, 0);
	period_label_draw();
}

static void loaded_cb(lv_event_t *e) {
	(void)e;
	long saved = config_get_int("stats", "period", PERIOD_ALL);
	period = saved >= 0 && saved < PERIOD_COUNT ? (period_t)saved : PERIOD_ALL;
	period_label_draw();
	build_body();
	lv_obj_scroll_to_y(page, 0, LV_ANIM_OFF);
}

// Nothing kept while the page is closed.
static void unloaded_cb(lv_event_t *e) {
	(void)e;
	thumbs_free();
	if (body) {
		lv_obj_delete(body);
		body = NULL;
	}
}

void musicstats_init(gui_config_t *cfg) {
	page = settingsrow_page(musicstats_screen, cfg, "music_stats");
	build_period_button();
	lv_obj_add_event_cb(musicstats_screen, loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(musicstats_screen, unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(musicstats_screen);
}
