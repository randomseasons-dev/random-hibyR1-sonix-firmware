#include "src/gui/ebook/bookstats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/ebook/bookicons.h"
#include "src/gui/ebook/ebookcovers.h"
#include "src/gui/ebook/ebookpage.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/ebook/booklib.h"

// See bookstats.h.

lv_obj_t *bookstats_screen;

#define TOP_N 5
#define DAYS 7
#define DAY_BAR_H 72
#define THUMB_W 40
#define THUMB_H 60

static gui_config_t *g_cfg;
static lv_obj_t *page;
static lv_obj_t *body; // rebuilt every time the page opens or the period changes

typedef enum { PERIOD_TODAY, PERIOD_3_DAYS, PERIOD_WEEK, PERIOD_MONTH, PERIOD_YEAR, PERIOD_ALL, PERIOD_COUNT } period_t;
static const char *const PERIOD_KEYS[PERIOD_COUNT] = {
	"musicstats_today", "musicstats_3_days", "musicstats_week", "musicstats_month", "musicstats_year", "musicstats_all",
};
static const int PERIOD_DAYS[PERIOD_COUNT] = {1, 3, 7, 30, 365, 0};
static period_t period = PERIOD_WEEK;
static lv_obj_t *period_value;

static uint32_t covers_token;
static lv_obj_t *thumb_image[TOP_N];
static cover_image_t thumbs[TOP_N];
static bool thumb_there[TOP_N];

// The first day of the period, 0 for all of them.
static long period_since(void) { return PERIOD_DAYS[period] ? booklib_today() - PERIOD_DAYS[period] + 1 : 0; }

static lv_obj_t *card(void) {
	lv_obj_t *c = lv_obj_create(body);
	lv_obj_add_style(c, &theme_style_card, 0);
	lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_radius(c, 16, 0);
	lv_obj_set_style_border_width(c, 0, 0);
	lv_obj_set_style_shadow_width(c, 0, 0);
	lv_obj_set_style_pad_all(c, 16, 0);
	lv_obj_set_style_pad_row(c, 12, 0);
	lv_obj_set_scrollable(c, false);
	lv_obj_set_clickable(c, false);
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

static lv_obj_t *wrapped(lv_obj_t *parent, const char *s, const lv_font_t *font) {
	lv_obj_t *label = text(parent, s, font, true);
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(label, lv_pct(100));
	return label;
}

static lv_obj_t *box(lv_obj_t *parent, lv_flex_flow_t flow) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(b, flow);
	lv_obj_set_clickable(b, false);
	lv_obj_set_scrollable(b, false);
	return b;
}

static void icon_badge(lv_obj_t *parent, const lv_image_dsc_t *icon, int size) {
	lv_obj_t *circle = lv_obj_create(parent);
	lv_obj_remove_style_all(circle);
	lv_obj_set_size(circle, size, size);
	lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(circle, theme()->accent, 0);
	lv_obj_set_style_bg_opa(circle, LV_OPA_20, 0);
	lv_obj_set_clickable(circle, false);
	lv_obj_set_scrollable(circle, false);
	lv_obj_t *img = lv_image_create(circle);
	lv_image_set_src(img, icon);
	lv_obj_set_style_image_recolor(img, theme()->accent_text, 0);
	lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
	lv_obj_center(img);
}

// A badge, the number, and what it counts under it.
static void stat_tile(lv_obj_t *row, const lv_image_dsc_t *icon, const char *number, const char *what) {
	lv_obj_t *t = box(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_width(t, lv_pct(48));
	lv_obj_set_style_radius(t, 14, 0);
	lv_obj_set_style_bg_color(t, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(t, 10, 0);
	lv_obj_set_style_pad_column(t, 8, 0);
	lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	icon_badge(t, icon, 44);
	lv_obj_t *words = box(t, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_grow(words, 1);
	text(words, number, &font_ui_22_bold, false);
	wrapped(words, what, &font_ui_18);
}

static lv_obj_t *tile_row(lv_obj_t *parent) {
	lv_obj_t *row = box(parent, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	return row;
}

static void totals_card(const book_totals_t *t) {
	lv_obj_t *c = card();
	lv_obj_t *head = box(c, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(head, 14, 0);
	icon_badge(head, &icon_books_clock, 56);
	lv_obj_t *words = box(head, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_grow(words, 1);
	text(words, tr("bookstats_time_read"), &font_ui_20, true);
	char line[64];
	book_time_text(t->seconds, line, sizeof(line));
	lv_obj_t *big = text(words, line, &font_ui_36_bold, false);
	lv_obj_set_style_text_color(big, theme()->accent_text, 0);

	lv_obj_t *row = tile_row(c);
	snprintf(line, sizeof(line), "%ld", t->pages);
	stat_tile(row, &icon_books_open, line, tr("bookstats_pages"));
	snprintf(line, sizeof(line), "%ld", t->finished);
	stat_tile(row, &icon_books_finished, line, tr("bookstats_finished"));

	row = tile_row(c);
	snprintf(line, sizeof(line), "%ld", t->streak);
	stat_tile(row, &icon_books_flame, line, tr("bookstats_streak"));
	// Over the days of the period, or since the first day read when that is
	// later: a week in which the counting began on Thursday is not seven days.
	long days = t->first_day > 0 ? booklib_today() - t->first_day + 1 : 1;
	book_time_text(t->seconds / (days > 0 ? days : 1), line, sizeof(line));
	stat_tile(row, &icon_books_history, line, tr("bookstats_average"));
}

// The last seven days, today on the right, whatever the period.
static void days_card(void) {
	long seconds[DAYS];
	long from = booklib_today() - DAYS + 1;
	booklib_days(from, DAYS, seconds);
	long most = 1;
	for (int i = 0; i < DAYS; i++) {
		most = seconds[i] > most ? seconds[i] : most;
	}

	// "Sun\nMon\n..." as one entry of the language file.
	char names[128];
	snprintf(names, sizeof(names), "%s", tr("bookstats_weekdays"));
	const char *name[7] = {"", "", "", "", "", "", ""};
	char *at = names;
	for (int i = 0; i < 7 && at; i++) {
		name[i] = at;
		at = strchr(at, '\n');
		if (at) {
			*at++ = '\0';
		}
	}

	settingsrow_heading(body, "bookstats_each_day");
	lv_obj_t *row = box(card(), LV_FLEX_FLOW_ROW);
	for (int i = 0; i < DAYS; i++) {
		lv_obj_t *day = box(row, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_grow(day, 1);
		lv_obj_set_flex_align(day, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_row(day, 6, 0);

		lv_obj_t *well = lv_obj_create(day);
		lv_obj_remove_style_all(well);
		lv_obj_set_size(well, 34, DAY_BAR_H);
		lv_obj_set_clickable(well, false);
		lv_obj_t *bar = lv_obj_create(well);
		lv_obj_remove_style_all(bar);
		int h = (int)(seconds[i] * DAY_BAR_H / most);
		lv_obj_set_size(bar, 34, seconds[i] <= 0 ? 4 : h < 8 ? 8 : h);
		lv_obj_set_style_radius(bar, seconds[i] <= 0 ? 2 : 6, 0);
		if (seconds[i] > 0) {
			lv_obj_add_style(bar, &theme_style_fill_bg, 0);
		} else {
			lv_obj_set_style_bg_color(bar, theme()->text_secondary, 0);
			lv_obj_set_style_bg_opa(bar, LV_OPA_20, 0);
		}
		lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);

		// 1970-01-01 was a Thursday.
		text(day, name[(from + i + 4) % 7], &font_ui_18, true);
	}
}

static void share_bar(lv_obj_t *parent, long value, long most) {
	lv_obj_t *track = lv_obj_create(parent);
	lv_obj_remove_style_all(track);
	lv_obj_set_size(track, lv_pct(100), 8);
	lv_obj_set_style_radius(track, 4, 0);
	lv_obj_set_style_bg_color(track, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
	lv_obj_set_clickable(track, false);
	lv_obj_t *bar = lv_obj_create(track);
	lv_obj_remove_style_all(bar);
	int pct = most > 0 ? (int)(value * 100 / most) : 0;
	lv_obj_set_size(bar, lv_pct(pct < 3 ? 3 : pct), 8);
	lv_obj_set_style_radius(bar, 4, 0);
	lv_obj_add_style(bar, &theme_style_fill_bg, 0);
}

static bool thumb_ready(int index, const char *title, const cover_image_t *cover) {
	(void)title;
	if (index < 0 || index >= TOP_N || !cover || !thumb_image[index] || thumb_there[index]) {
		return false;
	}
	thumbs[index] = *cover;
	thumb_there[index] = true;
	lv_image_set_src(thumb_image[index], &thumbs[index].dsc);
	lv_obj_set_hidden(thumb_image[index], false);
	return true;
}

static void thumbs_free(void) {
	ebookcovers_stop(covers_token);
	for (int i = 0; i < TOP_N; i++) {
		thumb_image[i] = NULL;
		if (thumb_there[i]) {
			cover_free(&thumbs[i]);
			thumb_there[i] = false;
		}
	}
}

static void books_card(void) {
	settingsrow_heading(body, "bookstats_most_read");
	lv_obj_t *c = card();
	book_top_t *rows = calloc(TOP_N, sizeof(*rows));
	char(*files)[256] = calloc(TOP_N, sizeof(files[0]));
	int n = rows && files ? booklib_top(period_since(), rows, TOP_N) : 0;
	if (n == 0) {
		wrapped(c, tr("bookstats_nothing_yet"), &font_ui_20);
	}
	for (int i = 0; i < n; i++) {
		snprintf(files[i], sizeof(files[i]), "%s", rows[i].file);
		lv_obj_t *item = box(c, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(item, 14, 0);

		lv_obj_t *plate = lv_obj_create(item);
		lv_obj_remove_style_all(plate);
		lv_obj_set_size(plate, THUMB_W, THUMB_H);
		lv_obj_set_style_radius(plate, 4, 0);
		lv_obj_set_style_bg_color(plate, theme()->surface_pressed, 0);
		lv_obj_set_style_bg_opa(plate, LV_OPA_COVER, 0);
		lv_obj_set_clickable(plate, false);
		lv_obj_set_scrollable(plate, false);
		thumb_image[i] = lv_image_create(plate);
		lv_obj_center(thumb_image[i]);
		lv_obj_set_hidden(thumb_image[i], true);

		lv_obj_t *right = box(item, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_grow(right, 1);
		lv_obj_set_style_pad_row(right, 6, 0);
		lv_obj_t *line = box(right, LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(line, 10, 0);
		lv_obj_t *name = text(line, "", &font_ui_22, false);
		lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
		lv_obj_set_height(name, lv_font_get_line_height(&font_ui_22));
		lv_obj_set_flex_grow(name, 1);
		lv_label_set_text(name, rows[i].title);
		char when[32];
		book_time_text(rows[i].seconds, when, sizeof(when));
		lv_obj_t *time = text(line, when, &font_ui_22_bold, false);
		lv_obj_set_style_text_color(time, theme()->accent_text, 0);
		share_bar(right, rows[i].seconds, rows[0].seconds);
	}
	if (n > 0) {
		char dir[512];
		snprintf(dir, sizeof(dir), "%s/Ebook", g_cfg->sd_root_path ? g_cfg->sd_root_path : "");
		covers_token = ebookcovers_start(dir, (const char(*)[256])files, n, THUMB_W, THUMB_H, thumb_ready);
		ebookcovers_want(covers_token, 0, n - 1);
	}
	free(rows);
	free(files);
}

static void body_free(void) {
	ebookcovers_stop(covers_token);
	if (body) {
		lv_obj_delete(body); // the pictures go after the objects that show them
		body = NULL;
	}
	thumbs_free();
}

static void build_body(void) {
	body_free();
	body = box(page, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(body, 10, 0);
	lv_obj_set_style_pad_bottom(body, 24, 0);

	book_totals_t totals;
	booklib_totals(period_since(), &totals);
	totals_card(&totals);
	days_card();
	books_card();
	wrapped(body, tr("bookstats_note"), &font_ui_18);
}

static void period_draw(void) { lv_label_set_text(period_value, tr(PERIOD_KEYS[period])); }

static void period_chosen(void *user) {
	period_t chosen = (period_t)(intptr_t)user;
	if (chosen == period) {
		return;
	}
	period = chosen;
	config_store_set_int(config_ebook_store(), "ebook", "stats_period", (long)period);
	config_store_save(config_ebook_store());
	period_draw();
	build_body();
	lv_obj_scroll_to_y(page, 0, LV_ANIM_OFF);
}

static void period_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	static popover_item_t items[PERIOD_COUNT];
	for (int i = 0; i < PERIOD_COUNT; i++) {
		items[i].label = PERIOD_KEYS[i];
		items[i].action = period_chosen;
		items[i].user = (void *)(intptr_t)i;
		items[i].checked = i == (int)period;
	}
	popover_show(lv_event_get_current_target(e), items, PERIOD_COUNT);
}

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
	lv_obj_add_style(chevron, &theme_style_icon, 0);
	lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, 0, 0);
	period_value = text(btn, "", &font_ui_24_bold, false);
	lv_obj_align(period_value, LV_ALIGN_RIGHT_MID, -40, 0);
}

static void refresh(void) {
	lv_obj_set_style_text_color(period_value, theme()->accent_text, 0);
	period_draw();
	build_body();
}

static void loaded_cb(lv_event_t *e) {
	(void)e;
	long saved = config_store_get_int(config_ebook_store(), "ebook", "stats_period", PERIOD_WEEK);
	period = saved >= 0 && saved < PERIOD_COUNT ? (period_t)saved : PERIOD_WEEK;
	refresh();
	lv_obj_scroll_to_y(page, 0, LV_ANIM_OFF);
}

// Nothing kept while the page is closed.
static void unloaded_cb(lv_event_t *e) {
	(void)e;
	body_free();
}

static void theme_changed(void) {
	if (lv_screen_active() == bookstats_screen) {
		refresh();
	}
}

void bookstats_init(gui_config_t *cfg) {
	g_cfg = cfg;
	bookstats_screen = lv_obj_create(NULL);
	page = settingsrow_page(bookstats_screen, cfg, "bookstats_title");
	build_period_button();
	lv_obj_add_event_cb(bookstats_screen, loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(bookstats_screen, unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(bookstats_screen);
	theme_register_refresh(theme_changed);
}
