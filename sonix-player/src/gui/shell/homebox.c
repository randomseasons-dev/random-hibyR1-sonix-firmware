// R1 fork 1.5.5-beta1: the play box on the home page (see homebox.h).
#include "src/gui/shell/homebox.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/main_menu.h"
#include "src/gui/shell/theme.h"
#include "src/system/audio/audio.h"
#include "src/system/bluetooth/btreceiver.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/library/metadata.h"
#include "src/system/playback/device_state.h"

#define BOX_MARGIN 16
#define BOX_PAD 14
#define COVER_SIZE 160
#define TEXT_TOP 6
#define TEXT_GAP 4
#define POLL_MS 1000
#define BTN_SIZE 64

static lv_obj_t *box;
static lv_obj_t *cover_obj;
static lv_obj_t *placeholder;
static lv_obj_t *title_label;
static lv_obj_t *artist_label;
static lv_obj_t *prev_icon;
static lv_obj_t *next_icon;
static lv_obj_t *play_btn;
static lv_obj_t *play_icon;
static lv_timer_t *poll_timer;

static cover_image_t pic;
static uint64_t pic_id;
static int shown_status = -1;
static char shown_file[512];
static char shown_title[256];

static int enabled = -1;

void homebox_forget_cache(void) { enabled = -1; }

bool homebox_enabled(void) {
	if (enabled < 0) {
		enabled = config_get_bool("ui", "home_play_box", false) ? 1 : 0;
	}
	return enabled == 1;
}

static void paint(void) {
	if (!box) {
		return;
	}
	lv_obj_set_style_bg_color(box, theme()->surface, 0);
	lv_obj_set_style_text_color(title_label, theme()->text_primary, 0);
	lv_obj_set_style_text_color(artist_label, theme()->text_secondary, 0);
	lv_obj_set_style_image_recolor(prev_icon, theme()->text_primary, 0);
	lv_obj_set_style_image_recolor(next_icon, theme()->text_primary, 0);
	lv_obj_set_style_bg_color(play_btn, theme()->accent, 0);
	lv_obj_set_style_bg_color(cover_obj, theme()->surface_pressed, 0);
	lv_obj_set_style_image_recolor(placeholder, theme()->text_secondary, 0);
}

// The title takes one line or two, then dots; the artist goes right under it.
// The heights are set outright because a label only ends in dots when it has
// one -- left to itself it grew over the artist (1.5.5-beta1). No running text:
// that would redraw the box all the time.
static void set_names(const char *title, const char *artist) {
	int32_t line = lv_font_get_line_height(&font_ui_24_bold);
	lv_point_t size;
	lv_text_get_size(&size, title, &font_ui_24_bold, 0, 0, lv_obj_get_style_width(title_label, 0), LV_TEXT_FLAG_NONE);
	int32_t h = size.y > line ? 2 * line : line;
	lv_obj_set_height(title_label, h);
	lv_obj_set_height(artist_label, lv_font_get_line_height(&font_ui_22));
	lv_obj_set_y(artist_label, TEXT_TOP + h + TEXT_GAP);
	lv_label_set_text(title_label, title);
	lv_label_set_text(artist_label, artist ? artist : "");
}

// Only while the home page is on screen and the box is on: the work is a
// state read and two string compares, plus a scaled cover copy on a new song.
static void refresh(bool force) {
	if (!box || !homebox_enabled()) {
		return;
	}
	device_state_t state;
	device_state_get(&state);

	char title[256];
	const char *artist = "";
	if (state.live) {
		snprintf(title, sizeof(title), "%s", state.metadata.title);
		artist = state.metadata.artist;
	} else if (state.current_file[0]) {
		const char *slash = strrchr(state.current_file, '/');
		snprintf(title, sizeof(title), "%s",
				 state.metadata.title[0] ? state.metadata.title : (slash ? slash + 1 : state.current_file));
		artist = metadata_shown_artist(&state.metadata);
	} else {
		snprintf(title, sizeof(title), "%s", tr("homebox_nothing"));
	}

	if (force || strcmp(title, shown_title) != 0) {
		snprintf(shown_title, sizeof(shown_title), "%s", title);
		set_names(title, artist);
	}

	int status = (int)state.status;
	if (force || status != shown_status) {
		shown_status = status;
		lv_image_set_src(play_icon, state.status == AUDIO_STATUS_PLAYING ? &icon_pause_large : &icon_play_large);
	}

	// The cover: a small copy, made once per song, so drawing it is a plain
	// copy and not a scale of the full-size picture on every frame.
	bool file_changed = strcmp(state.current_file, shown_file) != 0;
	if (force || file_changed || !pic.pixels) {
		cover_image_t fresh;
		uint64_t id = 0;
		memset(&fresh, 0, sizeof(fresh));
		if (player_cover_copy(COVER_SIZE, &fresh, &id)) {
			if (id != pic_id || !pic.pixels) {
				lv_image_set_src(cover_obj, NULL);
				cover_free(&pic);
				pic = fresh;
				pic.dsc.data = pic.pixels;
				pic_id = id;
				lv_image_set_src(cover_obj, &pic.dsc);
			} else {
				cover_free(&fresh);
			}
			snprintf(shown_file, sizeof(shown_file), "%s", state.current_file);
		} else if (!state.current_file[0] && pic.pixels) {
			lv_image_set_src(cover_obj, NULL);
			cover_free(&pic);
			pic_id = 0;
			shown_file[0] = '\0';
		}
		lv_obj_set_hidden(placeholder, pic.pixels != NULL);
	}
}

static void poll_cb(lv_timer_t *t) {
	(void)t;
	if (lv_screen_active() == main_menu_screen && !player_sheet_is_open()) {
		refresh(false);
	}
}

static void open_cb(lv_event_t *e) {
	if (lv_event_get_target(e) != lv_event_get_current_target(e)) {
		return; // a button's own tap, bubbling up for the swipe's sake
	}
	player_sheet_open(true);
}

static void prev_cb(lv_event_t *e) {
	(void)e;
	if (!btreceiver_key(BTRECEIVER_PREV)) {
		player_screen_prev();
	}
	refresh(false);
}

static void next_cb(lv_event_t *e) {
	(void)e;
	if (!btreceiver_key(BTRECEIVER_NEXT)) {
		player_screen_next();
	}
	refresh(false);
}

static void play_cb(lv_event_t *e) {
	(void)e;
	if (!btreceiver_key(BTRECEIVER_PLAY_PAUSE)) {
		player_key_play_pause();
	}
	refresh(false);
}

static lv_obj_t *make_button(lv_obj_t *parent, const lv_image_dsc_t *glyph, lv_event_cb_t cb, lv_obj_t **icon_out) {
	lv_obj_t *btn = lv_obj_create(parent);
	lv_obj_remove_style_all(btn);
	lv_obj_set_size(btn, BTN_SIZE, BTN_SIZE);
	lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_ext_click_area(btn, 8);
	lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_event_bubble(btn, true);
	lv_obj_t *icon = lv_image_create(btn);
	lv_image_set_src(icon, glyph);
	lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
	lv_obj_center(icon);
	lv_obj_set_clickable(icon, false);
	*icon_out = icon;
	return btn;
}

void homebox_init(lv_obj_t *screen, int top) {
	int screen_w = lv_obj_get_width(screen) > 0 ? lv_obj_get_width(screen) : 480;
	box = lv_obj_create(screen);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, screen_w - 2 * BOX_MARGIN, HOMEBOX_HEIGHT - BOX_MARGIN);
	lv_obj_set_pos(box, BOX_MARGIN, top + BOX_MARGIN / 2);
	lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(box, 22, 0);
	lv_obj_set_style_pad_all(box, BOX_PAD, 0);
	lv_obj_set_scrollable(box, false);
	lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(box, open_cb, LV_EVENT_CLICKED, NULL);
	player_sheet_attach_drag(box, true); // the swipe works from here too

	cover_obj = lv_image_create(box);
	lv_obj_set_size(cover_obj, COVER_SIZE, COVER_SIZE);
	lv_obj_align(cover_obj, LV_ALIGN_LEFT_MID, 0, 0);
	lv_obj_set_style_radius(cover_obj, 14, 0);
	lv_obj_set_style_clip_corner(cover_obj, true, 0);
	lv_obj_set_style_bg_opa(cover_obj, LV_OPA_COVER, 0);
	lv_image_set_inner_align(cover_obj, LV_IMAGE_ALIGN_CENTER);
	lv_obj_set_clickable(cover_obj, false);

	placeholder = lv_image_create(cover_obj);
	lv_image_set_src(placeholder, &icon_music_note);
	lv_obj_set_style_image_recolor_opa(placeholder, LV_OPA_COVER, 0);
	lv_obj_center(placeholder);
	lv_obj_set_clickable(placeholder, false);

	int text_x = COVER_SIZE + BOX_PAD;
	int text_w = screen_w - 2 * BOX_MARGIN - 2 * BOX_PAD - text_x;

	title_label = lv_label_create(box);
	lv_obj_set_width(title_label, text_w);
	lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_font(title_label, &font_ui_24_bold, 0);
	lv_obj_set_style_text_line_space(title_label, 0, 0);
	lv_obj_set_pos(title_label, text_x, TEXT_TOP);
	lv_obj_set_clickable(title_label, false);

	artist_label = lv_label_create(box);
	lv_obj_set_width(artist_label, text_w);
	lv_label_set_long_mode(artist_label, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_font(artist_label, &font_ui_22, 0);
	lv_obj_set_pos(artist_label, text_x, 44); // set_names() places it
	lv_obj_set_clickable(artist_label, false);

	lv_obj_t *row = lv_obj_create(box);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, text_w, BTN_SIZE);
	lv_obj_align(row, LV_ALIGN_BOTTOM_LEFT, text_x, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_clickable(row, false); // between the buttons it is the box
	lv_obj_set_event_bubble(row, true);

	make_button(row, &icon_skip_back_large, prev_cb, &prev_icon);
	play_btn = make_button(row, &icon_play_large, play_cb, &play_icon);
	lv_obj_set_style_bg_opa(play_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_image_recolor(play_icon, lv_color_white(), 0);
	make_button(row, &icon_skip_forward_large, next_cb, &next_icon);

	theme_register_refresh(paint);
	paint();
	poll_timer = lv_timer_create(poll_cb, POLL_MS, NULL);
	homebox_show(homebox_enabled());
}

void homebox_show(bool on) {
	if (!box) {
		return;
	}
	lv_obj_set_hidden(box, !on);
	if (on) {
		lv_timer_resume(poll_timer);
		refresh(true);
	} else {
		lv_timer_pause(poll_timer);
		lv_image_set_src(cover_obj, NULL);
		cover_free(&pic);
		pic_id = 0;
		shown_file[0] = '\0';
	}
}
