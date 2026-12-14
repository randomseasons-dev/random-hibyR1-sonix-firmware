#include "musicstats.h"

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/lang.h"
#include "src/system/library/library.h"

lv_obj_t *musicstats_screen;

#define TOP_N 5
#define BAR_H 8

static lv_obj_t *page;
static lv_obj_t *body; // rebuilt every time the page opens

// R1 fork 1.5.3: the time filter. A row of pills above the cards; All is the
// default and the page goes back to it each time it is opened.
typedef enum { PERIOD_TODAY, PERIOD_3_DAYS, PERIOD_WEEK, PERIOD_MONTH, PERIOD_YEAR, PERIOD_ALL, PERIOD_COUNT } period_t;
static const char *const PERIOD_KEYS[PERIOD_COUNT] = {
	"musicstats_today", "musicstats_3_days", "musicstats_week", "musicstats_month", "musicstats_year", "musicstats_all",
};
static period_t period = PERIOD_ALL;
static lv_obj_t *period_pills[PERIOD_COUNT];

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
	lv_obj_set_style_radius(c, 12, 0);
	lv_obj_set_style_border_width(c, 0, 0);
	lv_obj_set_style_shadow_width(c, 0, 0);
	lv_obj_set_style_pad_all(c, 18, 0);
	lv_obj_set_style_pad_row(c, 12, 0);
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

// "12 h 05 min", or "35 min".
static void format_time(long seconds, char *out, size_t size) {
	long h = seconds / 3600, m = seconds / 60 % 60;
	if (h > 0) {
		snprintf(out, size, "%ld h %02ld min", h, m);
	} else {
		snprintf(out, size, "%ld min", m);
	}
}

static void totals_card(void) {
	long plays = 0, tracks = 0, seconds = 0;
	library_stats_totals(period_since(), &plays, &tracks, &seconds);

	lv_obj_t *c = card(body);
	text(c, tr("musicstats_listened"), &font_ui_22, true);
	char line[64];
	format_time(seconds, line, sizeof(line));
	text(c, line, &font_ui_36_bold, false);

	lv_obj_t *row = lv_obj_create(c);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	snprintf(line, sizeof(line), tr("musicstats_plays"), plays);
	text(row, line, &font_ui_22, false);
	snprintf(line, sizeof(line), tr("musicstats_tracks"), tracks);
	text(row, line, &font_ui_22, false);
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
		lv_obj_t *item = lv_obj_create(c);
		lv_obj_remove_style_all(item);
		lv_obj_set_size(item, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(item, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_row(item, 6, 0);

		lv_obj_t *line = lv_obj_create(item);
		lv_obj_remove_style_all(line);
		lv_obj_set_size(line, lv_pct(100), LV_SIZE_CONTENT);

		lv_obj_t *name = text(line, rows[i].name, &font_ui_24, false);
		lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
		lv_obj_set_width(name, lv_pct(75));
		lv_obj_align(name, LV_ALIGN_LEFT_MID, 0, 0);

		char count[24];
		snprintf(count, sizeof(count), "%ld", rows[i].plays);
		lv_obj_t *plays = text(line, count, &font_ui_22, true);
		lv_obj_align(plays, LV_ALIGN_RIGHT_MID, 0, 0);

		lv_obj_t *track = lv_obj_create(item);
		lv_obj_remove_style_all(track);
		lv_obj_set_size(track, lv_pct(100), BAR_H);
		lv_obj_set_style_radius(track, BAR_H / 2, 0);
		lv_obj_set_style_bg_color(track, theme()->surface_pressed, 0);
		lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
		lv_obj_t *bar = lv_obj_create(track);
		lv_obj_remove_style_all(bar);
		int pct = (int)(rows[i].plays * 100 / most);
		lv_obj_set_size(bar, lv_pct(pct < 3 ? 3 : pct), BAR_H);
		lv_obj_set_style_radius(bar, BAR_H / 2, 0);
		lv_obj_add_style(bar, &theme_style_fill_bg, 0);
	}
}

static void build_body(void);

static void pills_draw(void) {
	for (int i = 0; i < PERIOD_COUNT; i++) {
		if (!period_pills[i]) {
			continue;
		}
		if (i == (int)period) {
			lv_obj_add_state(period_pills[i], LV_STATE_CHECKED);
		} else {
			lv_obj_remove_state(period_pills[i], LV_STATE_CHECKED);
		}
	}
}

static void pill_clicked_cb(lv_event_t *e) {
	period_t chosen = (period_t)(intptr_t)lv_event_get_user_data(e);
	if (switcher_back_drag_active() || chosen == period) {
		return;
	}
	period = chosen;
	pills_draw();
	build_body();
}

static void build_pills(void) {
	lv_obj_t *row = lv_obj_create(page);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(row, 8, 0);
	lv_obj_set_style_pad_bottom(row, 6, 0);
	lv_obj_set_event_bubble(row, true);
	for (int i = 0; i < PERIOD_COUNT; i++) {
		lv_obj_t *pill = lv_btn_create(row);
		lv_obj_set_size(pill, lv_pct(32), 48);
		lv_obj_add_style(pill, &theme_style_card, 0);
		lv_obj_add_style(pill, &theme_style_text, 0);
		lv_obj_add_style(pill, &theme_style_accent_bg, LV_STATE_CHECKED);
		lv_obj_set_style_text_color(pill, lv_color_white(), LV_STATE_CHECKED);
		lv_obj_set_style_shadow_width(pill, 0, 0);
		lv_obj_set_style_radius(pill, 24, 0);
		lv_obj_set_style_pad_all(pill, 0, 0);
		lv_obj_add_event_cb(pill, pill_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_t *label = lv_label_create(pill);
		lv_label_set_text(label, tr(PERIOD_KEYS[i]));
		lv_obj_set_style_text_font(label, &font_ui_20, 0);
		lv_obj_center(label);
		period_pills[i] = pill;
	}
	pills_draw();
}

static void loaded_cb(lv_event_t *e) {
	(void)e;
	period = PERIOD_ALL; // the default each time the page opens
	pills_draw();
	build_body();
	lv_obj_scroll_to_y(page, 0, LV_ANIM_OFF);
}

static void build_body(void) {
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

	lv_obj_t *note = text(body, tr(period == PERIOD_ALL ? "musicstats_note" : "musicstats_note_dated"), &font_ui_20, true);
	lv_obj_set_width(note, lv_pct(100));
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
}

// Nothing kept while the page is closed.
static void unloaded_cb(lv_event_t *e) {
	(void)e;
	if (body) {
		lv_obj_delete(body);
		body = NULL;
	}
}

void musicstats_init(gui_config_t *cfg) {
	page = settingsrow_page(musicstats_screen, cfg, "music_stats");
	build_pills();
	lv_obj_add_event_cb(musicstats_screen, loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(musicstats_screen, unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(musicstats_screen);
}
