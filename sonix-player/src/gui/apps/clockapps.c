#include "clockapps.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/iconpacks.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/audio/audio.h"
#include "src/system/audio/metronome.h"
#include "src/system/core/config.h"
#include "src/system/core/countdown.h"
#include "src/system/core/lang.h"
#include "src/system/device/led.h"
#include "src/system/device/power.h"
#include "src/system/device/system.h"

lv_obj_t *countdownpage_screen;
lv_obj_t *stopwatchpage_screen;

static gui_config_t *g_cfg;

#define PLAY_BTN 96
#define PILL_H 56
#define RING_SIZE 300
#define RING_WIDTH 14
#define ROLLER_W 104

// How long the alarm beeps before it goes quiet on its own. The card stays.
#define ALARM_SOUND_MS 60000

#define DEFAULT_MINUTES 10
#define QUICK_STEP_MIN 5
#define QUICK_MAX_MIN 60

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

static int64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void show_if(lv_obj_t *obj, bool shown) {
	if (shown) {
		lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
	}
}

static lv_obj_t *column(lv_obj_t *parent) {
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	return box;
}

static lv_obj_t *row(lv_obj_t *parent) {
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	return box;
}

// The page under the title, like the metronome's.
static lv_obj_t *page_body(lv_obj_t *screen, const char *title) {
	lv_obj_add_style(screen, &theme_style_screen, 0);
	lv_obj_set_scrollable(screen, false);
	settingsrow_title(screen, g_cfg, title);

	int top = settingsrow_content_top(g_cfg);
	lv_obj_t *page = lv_obj_create(screen);
	lv_obj_set_pos(page, g_cfg->padding, top);
	lv_obj_set_size(page, (int32_t)g_cfg->screen_width - 2 * g_cfg->padding,
					(int32_t)g_cfg->screen_height - top - g_cfg->padding);
	lv_obj_set_style_bg_opa(page, 0, 0);
	lv_obj_set_style_border_width(page, 0, 0);
	lv_obj_set_style_pad_all(page, 0, 0);
	lv_obj_set_style_pad_row(page, 0, 0);
	lv_obj_set_scrollable(page, false);
	lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	switcher_attach_back_gesture(page);
	return page;
}

static lv_obj_t *round_button(lv_obj_t *parent, int size, const lv_image_dsc_t *glyph, lv_obj_t **glyph_out) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_size(btn, size, size);
	lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_pad_all(btn, 0, 0);
	lv_obj_t *icon = lv_image_create(btn);
	lv_image_set_src(icon, glyph);
	lv_obj_set_style_image_recolor(icon, lv_color_white(), 0);
	lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
	lv_obj_center(icon);
	*glyph_out = icon;
	return btn;
}

static lv_obj_t *pill_button(lv_obj_t *parent, const char *tag, lv_obj_t **label_out) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_size(btn, LV_SIZE_CONTENT, PILL_H);
	lv_obj_set_style_min_width(btn, 120, 0);
	lv_obj_set_style_pad_hor(btn, 24, 0);
	lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_t *label = lv_label_create(btn);
	lv_label_set_text(label, tr(tag));
	lv_obj_set_style_text_font(label, &font_ui_22, 0);
	lv_obj_center(label);
	*label_out = label;
	return btn;
}

// "1:05:09" past an hour, "05:09" under it.
static void format_left(int64_t ms, char *out, size_t size) {
	int64_t s = (ms + 999) / 1000; // 0.2 s left still reads 1
	int h = (int)(s / 3600), m = (int)(s / 60 % 60), sec = (int)(s % 60);
	if (h > 0) {
		snprintf(out, size, "%d:%02d:%02d", h, m, sec);
	} else {
		snprintf(out, size, "%02d:%02d", m, sec);
	}
}

// What a countdown was set to, in words: "1 h 30 min", "10 min", "45 s".
static void format_length(int64_t ms, char *out, size_t size) {
	int s = (int)(ms / 1000);
	int h = s / 3600, m = s / 60 % 60, sec = s % 60;
	size_t used = 0;
	out[0] = '\0';
	if (h) {
		used += (size_t)snprintf(out + used, size - used, "%d h", h);
	}
	if (m && used < size) {
		used += (size_t)snprintf(out + used, size - used, "%s%d min", used ? " " : "", m);
	}
	if (sec && used < size) {
		snprintf(out + used, size - used, "%s%d s", used ? " " : "", sec);
	}
}

// ---------------------------------------------------------------------------
// the alarm
// ---------------------------------------------------------------------------

static lv_obj_t *alarm_overlay;
static int64_t alarm_since;
static bool alarm_beeping;
static int64_t alarm_length_ms;

static void alarm_silence(void) {
	if (alarm_beeping) {
		alarm_beeping = false;
		if (metronome_alarm_sounding()) {
			metronome_stop();
		}
	}
}

static void alarm_dismiss(void) {
	alarm_silence();
	led_set_alarm(false);
	if (alarm_overlay) {
		lv_obj_delete_async(alarm_overlay);
		alarm_overlay = NULL;
	}
}

static void alarm_stop_cb(lv_event_t *e) {
	(void)e;
	alarm_dismiss();
}

static void alarm_show_card(void) {
	if (alarm_overlay) {
		return;
	}
	alarm_overlay = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(alarm_overlay);
	lv_obj_set_size(alarm_overlay, lv_pct(100), lv_pct(100));
	lv_obj_set_style_bg_color(alarm_overlay, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(alarm_overlay, LV_OPA_70, 0);
	lv_obj_set_clickable(alarm_overlay, true); // nothing underneath takes a tap
	lv_obj_set_scrollable(alarm_overlay, false);

	lv_obj_t *card = lv_obj_create(alarm_overlay);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_width(card, lv_pct(88));
	lv_obj_set_height(card, LV_SIZE_CONTENT);
	lv_obj_center(card);
	lv_obj_set_scrollable(card, false);
	lv_obj_set_style_pad_all(card, 28, 0);
	lv_obj_set_style_pad_row(card, 20, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

	lv_obj_t *icon = lv_image_create(card);
	iconpacks_apply(icon, &icon_menu_countdown, LV_SCALE_NONE);

	lv_obj_t *title = lv_label_create(card);
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_32, 0);
	lv_label_set_text(title, tr("countdown_time_up"));

	char length[48];
	format_length(alarm_length_ms, length, sizeof(length));
	lv_obj_t *note = lv_label_create(card);
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note, &font_ui_22, 0);
	lv_obj_set_width(note, lv_pct(100));
	lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_label_set_text_fmt(note, tr("countdown_time_up_note"), length);

	lv_obj_t *stop = lv_btn_create(card);
	lv_obj_set_width(stop, lv_pct(100));
	lv_obj_set_height(stop, 72);
	lv_obj_set_style_radius(stop, 36, 0);
	lv_obj_set_style_shadow_width(stop, 0, 0);
	lv_obj_set_style_border_width(stop, 0, 0);
	lv_obj_set_style_bg_color(stop, theme()->accent, 0);
	lv_obj_set_style_bg_opa(stop, LV_OPA_COVER, 0);
	lv_obj_add_event_cb(stop, alarm_stop_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *label = lv_label_create(stop);
	lv_obj_set_style_text_font(label, &font_ui_28, 0);
	lv_obj_set_style_text_color(label, lv_color_white(), 0);
	lv_label_set_text(label, tr("countdown_stop_alarm"));
	lv_obj_center(label);

	lv_obj_move_foreground(alarm_overlay);
}

static void alarm_begin(void) {
	alarm_length_ms = countdown_total_ms();
	power_screen_on();
	power_notify_activity();

	// The beeps share the music's output: a local track is paused for them, as
	// a phone's alarm would. A station or a phone streaming in is left alone,
	// and the card and the LED say it instead.
	if (audio_get_status() == AUDIO_STATUS_PLAYING) {
		audio_pause();
	}
	if (metronome_running()) {
		metronome_stop(); // the metronome page's clicks
	}
	alarm_beeping = metronome_alarm_start();
	if (!alarm_beeping) {
		printf("clockapps: the alarm could not sound; card and LED only\n");
	}
	alarm_since = mono_ms();
	led_set_alarm(true);
	alarm_show_card();
}

// ---------------------------------------------------------------------------
// Countdown page
// ---------------------------------------------------------------------------

static lv_obj_t *cd_set_box;
static lv_obj_t *cd_rollers[3];
static lv_obj_t *cd_roller_units[3];
static lv_obj_t *cd_run_box;
static lv_obj_t *cd_ring;
static lv_obj_t *cd_time;
static lv_obj_t *cd_length;
static lv_obj_t *cd_reset_btn;
static lv_obj_t *cd_reset_label;
static lv_obj_t *cd_play_btn;
static lv_obj_t *cd_play_glyph;
static lv_timer_t *cd_timer;
static bool cd_shown_active = true; // forces the first repaint

static int roller_seconds(void) {
	int h = (int)lv_roller_get_selected(cd_rollers[0]);
	int m = (int)lv_roller_get_selected(cd_rollers[1]);
	int s = (int)lv_roller_get_selected(cd_rollers[2]);
	return h * 3600 + m * 60 + s;
}

static void rollers_show(int seconds) {
	lv_roller_set_selected(cd_rollers[0], (uint32_t)(seconds / 3600), LV_ANIM_OFF);
	lv_roller_set_selected(cd_rollers[1], (uint32_t)(seconds / 60 % 60), LV_ANIM_OFF);
	lv_roller_set_selected(cd_rollers[2], (uint32_t)(seconds % 60), LV_ANIM_OFF);
}

static void cd_paint(void) {
	if (!cd_set_box) {
		return;
	}
	bool active = countdown_active();
	if (active != cd_shown_active) {
		cd_shown_active = active;
		show_if(cd_set_box, !active);
		show_if(cd_run_box, active);
		show_if(cd_reset_btn, active);
		if (!active) {
			rollers_show((int)config_get_int("countdown", "last_seconds", DEFAULT_MINUTES * 60));
		}
	}
	lv_image_set_src(cd_play_glyph, countdown_running() ? &icon_pause_large : &icon_play_large);
	if (!active) {
		return;
	}
	char text[16];
	int64_t left = countdown_remaining_ms();
	format_left(left, text, sizeof(text));
	lv_label_set_text(cd_time, text);
	int64_t total = countdown_total_ms();
	lv_arc_set_value(cd_ring, total > 0 ? (int32_t)(left * 1000 / total) : 0);
	char length[48];
	format_length(total, length, sizeof(length));
	lv_label_set_text(cd_length, length);
	lv_obj_set_style_text_opa(cd_time, countdown_paused() ? LV_OPA_50 : LV_OPA_COVER, 0);
}

static void cd_timer_cb(lv_timer_t *timer) {
	(void)timer;
	if (lv_screen_active() != countdownpage_screen) {
		return;
	}
	cd_paint();
}

static void cd_play_cb(lv_event_t *e) {
	(void)e;
	if (countdown_running()) {
		countdown_pause();
	} else if (countdown_paused()) {
		countdown_resume();
	} else {
		int seconds = roller_seconds();
		if (seconds <= 0) {
			toast_error("countdown_choose_time");
			return;
		}
		config_set_int("countdown", "last_seconds", seconds);
		config_save();
		countdown_start(seconds);
	}
	cd_paint();
}

static void cd_reset_cb(lv_event_t *e) {
	(void)e;
	countdown_reset();
	cd_paint();
}

static void fill_numbers(char *out, size_t size, int last) {
	size_t used = 0;
	for (int v = 0; v <= last && used < size; v++) {
		used += (size_t)snprintf(out + used, size - used, v == last ? "%02d" : "%02d\n", v);
	}
}

static lv_obj_t *make_roller(lv_obj_t *parent, int last, const char *unit_tag, lv_obj_t **unit_out) {
	lv_obj_t *box = column(parent);
	lv_obj_set_width(box, ROLLER_W);
	lv_obj_set_style_pad_row(box, 6, 0);

	static char options[3][200];
	static int made;
	char *text = options[made < 3 ? made++ : 2];
	fill_numbers(text, sizeof(options[0]), last);

	lv_obj_t *roller = lv_roller_create(box);
	lv_roller_set_options(roller, text, LV_ROLLER_MODE_NORMAL);
	lv_obj_set_width(roller, ROLLER_W);
	lv_obj_set_style_bg_opa(roller, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(roller, 0, 0);
	lv_obj_set_style_shadow_width(roller, 0, 0);
	lv_obj_set_style_text_font(roller, &font_ui_32, 0);
	lv_obj_set_style_text_line_space(roller, 18, 0);
	lv_obj_set_style_text_align(roller, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_SELECTED);
	lv_obj_set_style_radius(roller, 12, LV_PART_SELECTED);
	lv_obj_set_style_text_font(roller, &font_ui_32, LV_PART_SELECTED);
	// After the font and the spacing: the height is worked out from them now
	// (see timeset.c).
	lv_roller_set_visible_row_count(roller, 5);

	lv_obj_t *unit = lv_label_create(box);
	lv_obj_add_style(unit, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(unit, &font_ui_22, 0);
	lv_label_set_text(unit, tr(unit_tag));
	*unit_out = unit;
	return roller;
}

static void cd_loaded_cb(lv_event_t *e) {
	(void)e;
	cd_shown_active = !countdown_active();
	cd_paint();
	lv_timer_resume(cd_timer);
}

static void cd_unloaded_cb(lv_event_t *e) {
	(void)e;
	lv_timer_pause(cd_timer);
}

static void countdown_page_build(void) {
	lv_obj_t *page = page_body(countdownpage_screen, "countdown");

	// The wheels, while nothing is counting.
	cd_set_box = row(page);
	lv_obj_set_flex_grow(cd_set_box, 1);
	lv_obj_set_style_pad_column(cd_set_box, 18, 0);
	cd_rollers[0] = make_roller(cd_set_box, 23, "countdown_hours", &cd_roller_units[0]);
	cd_rollers[1] = make_roller(cd_set_box, 59, "countdown_minutes", &cd_roller_units[1]);
	cd_rollers[2] = make_roller(cd_set_box, 59, "countdown_seconds", &cd_roller_units[2]);

	// The ring and the time left, while it counts.
	cd_run_box = column(page);
	lv_obj_set_flex_grow(cd_run_box, 1);
	lv_obj_set_flex_align(cd_run_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	cd_ring = lv_arc_create(cd_run_box);
	lv_obj_set_size(cd_ring, RING_SIZE, RING_SIZE);
	lv_arc_set_rotation(cd_ring, 270);
	lv_arc_set_bg_angles(cd_ring, 0, 360);
	lv_arc_set_range(cd_ring, 0, 1000);
	lv_arc_set_value(cd_ring, 1000);
	lv_obj_remove_style(cd_ring, NULL, LV_PART_KNOB);
	lv_obj_remove_flag(cd_ring, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_arc_width(cd_ring, RING_WIDTH, LV_PART_MAIN);
	lv_obj_set_style_arc_width(cd_ring, RING_WIDTH, LV_PART_INDICATOR);
	lv_obj_set_style_arc_rounded(cd_ring, true, LV_PART_INDICATOR);
	cd_time = lv_label_create(cd_ring);
	lv_obj_add_style(cd_time, &theme_style_text, 0);
	lv_obj_set_style_text_font(cd_time, &font_ui_64_bold, 0);
	lv_obj_center(cd_time);
	cd_length = lv_label_create(cd_ring);
	lv_obj_add_style(cd_length, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(cd_length, &font_ui_22, 0);
	lv_obj_align(cd_length, LV_ALIGN_CENTER, 0, 56);

	// Reset beside start / pause.
	lv_obj_t *bottom = row(page);
	lv_obj_set_style_pad_column(bottom, 28, 0);
	lv_obj_set_style_margin_bottom(bottom, 16, 0);
	cd_reset_btn = pill_button(bottom, "reset", &cd_reset_label);
	lv_obj_add_event_cb(cd_reset_btn, cd_reset_cb, LV_EVENT_CLICKED, NULL);
	cd_play_btn = round_button(bottom, PLAY_BTN, &icon_play_large, &cd_play_glyph);
	lv_obj_add_event_cb(cd_play_btn, cd_play_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_add_event_cb(countdownpage_screen, cd_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(countdownpage_screen, cd_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	cd_timer = lv_timer_create(cd_timer_cb, 250, NULL);
	lv_timer_pause(cd_timer);
	cd_paint();
}

// ---------------------------------------------------------------------------
// Stopwatch page
// ---------------------------------------------------------------------------

#define HISTORY_MAX 50
#define HISTORY_FILE "stopwatch-history.txt"

typedef struct {
	long long at; // when it was stopped, epoch seconds; 0 when the clock was not set
	long long ms;
} sw_result_t;

static sw_result_t history[HISTORY_MAX];
static int history_n;
static bool history_loaded;

static lv_obj_t *sw_time;
static lv_obj_t *sw_button;
static lv_obj_t *sw_button_label;
static lv_obj_t *sw_list;
static lv_obj_t *sw_empty;
static lv_obj_t *sw_clear_btn;
static lv_timer_t *sw_timer;
static bool sw_running;
static int64_t sw_started;
static int64_t sw_last_ms;

static bool history_path(char *out, size_t size) {
	const char *root = storage_sd_root();
	if (!root || !root[0]) {
		return false;
	}
	char dir[256];
	snprintf(dir, sizeof(dir), "%s/.local", root);
	mkdir(dir, 0755);
	snprintf(out, size, "%s/" HISTORY_FILE, dir);
	return true;
}

static void history_load(void) {
	if (history_loaded) {
		return;
	}
	char path[300];
	if (!history_path(path, sizeof(path))) {
		return; // no card yet: tried again next time
	}
	history_loaded = true;
	history_n = 0;
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[96];
	while (fgets(line, sizeof(line), f)) {
		long long at = 0, ms = 0;
		if (sscanf(line, "%lld %lld", &at, &ms) != 2 || ms < 0) {
			continue;
		}
		if (history_n == HISTORY_MAX) {
			memmove(&history[0], &history[1], sizeof(history[0]) * (HISTORY_MAX - 1));
			history_n--;
		}
		history[history_n++] = (sw_result_t){at, ms};
	}
	fclose(f);
}

static void history_save(void) {
	char path[300];
	if (!history_path(path, sizeof(path))) {
		return;
	}
	char tmp[310];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		return;
	}
	for (int i = 0; i < history_n; i++) {
		fprintf(f, "%lld %lld\n", history[i].at, history[i].ms);
	}
	fflush(f);
	fsync(fileno(f));
	fclose(f);
	rename(tmp, path);
}

// "01:02.34", or "1:02:03.45" past an hour.
static void format_elapsed(int64_t ms, char *out, size_t size) {
	int h = (int)(ms / 3600000), m = (int)(ms / 60000 % 60), s = (int)(ms / 1000 % 60), cs = (int)(ms / 10 % 100);
	if (h > 0) {
		snprintf(out, size, "%d:%02d:%02d.%02d", h, m, s, cs);
	} else {
		snprintf(out, size, "%02d:%02d.%02d", m, s, cs);
	}
}

static void history_paint(void) {
	lv_obj_clean(sw_list);
	show_if(sw_empty, history_n == 0);
	show_if(sw_clear_btn, history_n > 0);
	// Newest first.
	for (int i = history_n - 1; i >= 0; i--) {
		lv_obj_t *line = lv_obj_create(sw_list);
		lv_obj_add_style(line, &theme_style_card, 0);
		lv_obj_set_size(line, lv_pct(100), 56);
		lv_obj_set_style_radius(line, 12, 0);
		lv_obj_set_style_border_width(line, 0, 0);
		lv_obj_set_style_shadow_width(line, 0, 0);
		lv_obj_set_style_pad_hor(line, 18, 0);
		lv_obj_set_style_pad_ver(line, 0, 0);
		lv_obj_set_scrollable(line, false);
		lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);

		lv_obj_t *number = lv_label_create(line);
		lv_obj_add_style(number, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(number, &font_ui_22, 0);
		lv_label_set_text_fmt(number, "%d", i + 1);
		lv_obj_align(number, LV_ALIGN_LEFT_MID, 0, 0);

		char text[32];
		format_elapsed(history[i].ms, text, sizeof(text));
		lv_obj_t *value = lv_label_create(line);
		lv_obj_add_style(value, &theme_style_text, 0);
		lv_obj_set_style_text_font(value, &font_ui_26, 0);
		lv_label_set_text(value, text);
		lv_obj_align(value, LV_ALIGN_LEFT_MID, 52, 0);

		// When it was taken, if the clock was set then.
		if (history[i].at > 1600000000LL) {
			time_t t = (time_t)history[i].at;
			struct tm tm;
			localtime_r(&t, &tm);
			char when[32];
			strftime(when, sizeof(when), "%d %b  %H:%M", &tm);
			lv_obj_t *date = lv_label_create(line);
			lv_obj_add_style(date, &theme_style_text_dim, 0);
			lv_obj_set_style_text_font(date, &font_ui_20, 0);
			lv_label_set_text(date, when);
			lv_obj_align(date, LV_ALIGN_RIGHT_MID, 0, 0);
		}
	}
}

static void sw_show_time(int64_t ms) {
	char text[32];
	format_elapsed(ms, text, sizeof(text));
	lv_label_set_text(sw_time, text);
}

static void sw_paint_button(void) {
	lv_label_set_text(sw_button_label, tr(sw_running ? "stopwatch_stop" : "stopwatch_start"));
	lv_obj_set_style_bg_color(sw_button, sw_running ? lv_color_make(0xc0, 0x1c, 0x28) : theme()->accent, 0);
}

// Ends the count and writes the result down.
static void sw_stop(void) {
	if (!sw_running) {
		return;
	}
	sw_running = false;
	sw_last_ms = mono_ms() - sw_started;
	lv_timer_pause(sw_timer);
	sw_show_time(sw_last_ms);
	sw_paint_button();
	if (sw_last_ms <= 0) {
		return;
	}
	history_load();
	if (history_n == HISTORY_MAX) {
		memmove(&history[0], &history[1], sizeof(history[0]) * (HISTORY_MAX - 1));
		history_n--;
	}
	time_t now = time(NULL);
	history[history_n++] = (sw_result_t){(long long)now, (long long)sw_last_ms};
	history_save();
	history_paint();
}

static void sw_button_cb(lv_event_t *e) {
	(void)e;
	if (sw_running) {
		sw_stop();
		return;
	}
	sw_running = true;
	sw_started = mono_ms();
	sw_show_time(0);
	sw_paint_button();
	lv_timer_resume(sw_timer);
}

static void sw_timer_cb(lv_timer_t *timer) {
	(void)timer;
	if (!sw_running) {
		return;
	}
	// Again every time: the player's sheet lets go of the same hold when it
	// closes over this page (see the metronome).
	power_hold_screen_for_view(true);
	sw_show_time(mono_ms() - sw_started);
}

static void sw_clear(void *user) {
	(void)user;
	history_n = 0;
	history_save();
	history_paint();
}

static void sw_clear_cb(lv_event_t *e) {
	(void)e;
	confirm_show(tr("stopwatch_clear"), NULL, tr("stopwatch_clear_ok"), sw_clear, NULL);
}

static void sw_loaded_cb(lv_event_t *e) {
	(void)e;
	// The screen stays on for as long as the page is open.
	power_hold_screen_for_view(true);
	history_load();
	history_paint();
	sw_show_time(sw_running ? mono_ms() - sw_started : sw_last_ms);
	sw_paint_button();
}

// Leaving stops the count at once, and lets the screen sleep again.
static void sw_unloaded_cb(lv_event_t *e) {
	(void)e;
	sw_stop();
	power_hold_screen_for_view(false);
}

static void stopwatch_page_build(void) {
	lv_obj_t *page = page_body(stopwatchpage_screen, "stopwatch");

	// The trash in the corner, for the history.
	sw_clear_btn = lv_btn_create(stopwatchpage_screen);
	lv_obj_set_size(sw_clear_btn, 56, 56);
	lv_obj_set_style_bg_opa(sw_clear_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(sw_clear_btn, 0, 0);
	lv_obj_set_style_shadow_width(sw_clear_btn, 0, 0);
	lv_obj_set_style_pad_all(sw_clear_btn, 0, 0);
	lv_obj_align(sw_clear_btn, LV_ALIGN_TOP_RIGHT, -g_cfg->padding, g_cfg->padding + g_cfg->top_bar_height);
	lv_obj_t *bin = lv_image_create(sw_clear_btn);
	lv_image_set_src(bin, &icon_trash);
	lv_obj_add_style(bin, &theme_style_icon, 0);
	lv_obj_center(bin);
	lv_obj_add_event_cb(sw_clear_btn, sw_clear_cb, LV_EVENT_CLICKED, NULL);

	sw_time = lv_label_create(page);
	lv_obj_add_style(sw_time, &theme_style_text, 0);
	lv_obj_set_style_text_font(sw_time, &font_ui_64_bold, 0);
	lv_obj_set_style_margin_top(sw_time, 8, 0);

	// The one big button, in the middle.
	sw_button = lv_btn_create(page);
	lv_obj_set_size(sw_button, 200, 200);
	lv_obj_set_style_margin_top(sw_button, 18, 0);
	lv_obj_set_style_margin_bottom(sw_button, 18, 0);
	lv_obj_set_style_radius(sw_button, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(sw_button, 0, 0);
	lv_obj_set_style_border_width(sw_button, 0, 0);
	lv_obj_set_style_bg_opa(sw_button, LV_OPA_COVER, 0);
	// On the press, not the release: a stopwatch is timed by when the finger
	// lands.
	lv_obj_add_event_cb(sw_button, sw_button_cb, LV_EVENT_PRESSED, NULL);
	sw_button_label = lv_label_create(sw_button);
	lv_obj_set_style_text_font(sw_button_label, &font_ui_32, 0);
	lv_obj_set_style_text_color(sw_button_label, lv_color_white(), 0);
	lv_obj_center(sw_button_label);

	lv_obj_t *heading = lv_label_create(page);
	lv_obj_add_style(heading, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(heading, &font_ui_22, 0);
	lv_obj_set_width(heading, lv_pct(100));
	lv_label_set_text(heading, tr("stopwatch_history"));

	sw_list = lv_obj_create(page);
	lv_obj_remove_style_all(sw_list);
	lv_obj_set_width(sw_list, lv_pct(100));
	lv_obj_set_flex_grow(sw_list, 1);
	lv_obj_set_style_pad_top(sw_list, 8, 0);
	lv_obj_set_style_pad_row(sw_list, 8, 0);
	lv_obj_set_flex_flow(sw_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(sw_list, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(sw_list, LV_SCROLLBAR_MODE_ACTIVE);

	sw_empty = lv_label_create(page);
	lv_obj_add_style(sw_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(sw_empty, &font_ui_22, 0);
	lv_obj_set_width(sw_empty, lv_pct(100));
	lv_label_set_long_mode(sw_empty, LV_LABEL_LONG_WRAP);
	lv_label_set_text(sw_empty, tr("stopwatch_history_empty"));
	lv_obj_add_flag(sw_empty, LV_OBJ_FLAG_FLOATING);
	lv_obj_align_to(sw_empty, heading, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 16);

	sw_show_time(0);
	sw_paint_button();

	lv_obj_add_event_cb(stopwatchpage_screen, sw_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(stopwatchpage_screen, sw_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	sw_timer = lv_timer_create(sw_timer_cb, 50, NULL);
	lv_timer_pause(sw_timer);
}

// ---------------------------------------------------------------------------
// shared
// ---------------------------------------------------------------------------

static void refresh_theme(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < 3; i++) {
		lv_obj_set_style_text_color(cd_rollers[i], t->text_secondary, 0);
		lv_obj_set_style_bg_color(cd_rollers[i], t->surface_pressed, LV_PART_SELECTED);
		lv_obj_set_style_text_color(cd_rollers[i], t->accent, LV_PART_SELECTED);
	}
	lv_obj_set_style_arc_color(cd_ring, t->surface_pressed, LV_PART_MAIN);
	lv_obj_set_style_arc_color(cd_ring, t->fill, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(cd_play_btn, t->accent, 0);
	lv_obj_set_style_bg_color(cd_reset_btn, t->surface_pressed, 0);
	lv_obj_set_style_text_color(cd_reset_label, t->text_primary, 0);
	sw_paint_button();
}

void clockapps_tick(void) {
	if (countdown_take_finished()) {
		alarm_begin();
		if (lv_screen_active() == countdownpage_screen) {
			cd_paint();
		}
	}
	if (alarm_beeping && (mono_ms() - alarm_since >= ALARM_SOUND_MS || !metronome_alarm_sounding())) {
		// A minute, or something else took the output.
		alarm_silence();
	}
}

bool clockapps_key(gui_key_t key) {
	(void)key;
	if (!alarm_overlay) {
		return false;
	}
	alarm_dismiss();
	return true;
}

void clockapps_open_countdown(void) {
	if (lv_screen_active() != countdownpage_screen) {
		switch_screen(countdownpage_screen);
	}
}

int clockapps_default_minutes(void) {
	int minutes = (int)config_get_int("countdown", "default_minutes", DEFAULT_MINUTES);
	minutes = minutes / QUICK_STEP_MIN * QUICK_STEP_MIN;
	return minutes < QUICK_STEP_MIN ? QUICK_STEP_MIN : minutes > QUICK_MAX_MIN ? QUICK_MAX_MIN : minutes;
}

void clockapps_set_default_minutes(int minutes) {
	minutes = minutes < QUICK_STEP_MIN ? QUICK_STEP_MIN : minutes > QUICK_MAX_MIN ? QUICK_MAX_MIN : minutes;
	config_set_int("countdown", "default_minutes", minutes);
	config_save();
}

void clockapps_quick_start(void) {
	countdown_start(clockapps_default_minutes() * 60);
	if (lv_screen_active() == countdownpage_screen) {
		cd_paint();
	}
}

void clockapps_init(gui_config_t *cfg) {
	g_cfg = cfg;
	countdown_page_build();
	stopwatch_page_build();
	refresh_theme();
	theme_register_refresh(refresh_theme);
}
