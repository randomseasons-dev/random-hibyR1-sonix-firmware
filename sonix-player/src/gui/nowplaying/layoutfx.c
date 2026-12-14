#include "layoutfx.h"

#include <stdio.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/theme.h"
#include "src/system/audio/audio.h"
#include "src/system/core/lang.h"
#include "src/system/device/power.h"
#include "src/system/playback/playlist.h"

// ---------------------------------------------------------------------------
// shared
// ---------------------------------------------------------------------------
static lv_obj_t *panel;	  // the player's artwork square (parent)
static int side;		  // its size
static layoutfx_mode_t mode = LAYOUTFX_NONE;
static const lv_image_dsc_t *cover;
static uint32_t tone;
static bool playing;
static lv_timer_t *tick; // runs only while something moves
static lv_point_t press_at;

static lv_obj_t *vinyl_layer, *cards_layer, *wave_layer;

// Vinyl
#define DISC_MARGIN 34
#define LABEL_PART 38 // label diameter, percent of the disc
#define GROOVES 6
#define TURN_MS 66 // ~15 frames a second
#define TURN_STEP 130 // tenths of a degree per frame: about 33 turns a minute
static lv_obj_t *disc, *disc_label, *disc_label_plain, *disc_halo;
static int32_t angle;

// Cards
#define CARD_SIDE_PART 66 // percent of the square
#define CARD_RADIUS 18
#define SWIPE_PX 60
static lv_obj_t *card_now, *card_now_plain, *card_fade_top, *card_fade_bottom;
static lv_obj_t *card_prev, *card_next, *card_next2;
static lv_obj_t *card_prev_text, *card_next_text, *card_next2_text;

// Waveform
#define WAVE_BARS 70
#define WAVE_BAR_W 3
#define WAVE_MS 50 // 20 frames a second
#define WAVE_MIN_H 4
static lv_obj_t *wave_bar[WAVE_BARS];
static uint8_t wave_hist[WAVE_BARS];
static unsigned wave_cursor;
static lv_obj_t *wave_cover;
static int wave_mid, wave_reach;

static lv_color_t hex(uint32_t c) { return lv_color_hex(c); }

// The page colour of these layouts: the sleeve's colour, deepened, with a
// little of the theme's accent in it so every theme shows through. Dark, as
// in the designs, so the record, the cards and the bars stand out.
static lv_color_t page_top(void) {
	lv_color_t base = tone ? hex(tone) : theme()->accent;
	base = lv_color_mix(theme()->accent, base, 40);
	return lv_color_mix(base, lv_color_black(), 110);
}

static lv_color_t page_bottom(void) {
	lv_color_t base = tone ? hex(tone) : theme()->accent;
	return lv_color_mix(base, lv_color_black(), 40);
}

static void paint_page(lv_obj_t *layer) {
	if (!layer) {
		return;
	}
	lv_obj_set_style_bg_color(layer, page_top(), 0);
	lv_obj_set_style_bg_grad_color(layer, page_bottom(), 0);
	lv_obj_set_style_bg_grad_dir(layer, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(layer, LV_OPA_COVER, 0);
}

static lv_obj_t *make_layer(void) {
	lv_obj_t *o = lv_obj_create(panel);
	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, side, side);
	lv_obj_set_pos(o, 0, 0);
	lv_obj_set_clickable(o, false); // presses go to the panel beneath
	lv_obj_set_scrollable(o, false);
	lv_obj_set_hidden(o, true);
	return o;
}

static lv_obj_t *make_box(lv_obj_t *parent, int x, int y, int w, int h, int radius) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_style_radius(o, radius, 0);
	lv_obj_set_clickable(o, false);
	lv_obj_set_scrollable(o, false);
	return o;
}

// The sleeve, drawn smaller: the player's own picture at a scale, so no second
// copy is decoded or kept.
static void set_scaled(lv_obj_t *img, int size) {
	if (!img) {
		return;
	}
	if (cover && cover->header.w > 0) {
		lv_image_set_src(img, cover);
		lv_image_set_scale(img, (uint32_t)(LV_SCALE_NONE * size / (int)cover->header.w));
		lv_obj_set_hidden(img, false);
	} else {
		lv_image_set_src(img, NULL);
		lv_obj_set_hidden(img, true);
	}
}

static lv_obj_t *make_scaled(lv_obj_t *parent, int size, int radius) {
	lv_obj_t *img = lv_image_create(parent);
	lv_obj_set_size(img, size, size);
	lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CENTER);
	lv_obj_set_style_radius(img, radius, 0);
	lv_obj_set_clickable(img, false);
	lv_obj_set_hidden(img, true);
	return img;
}

// ---------------------------------------------------------------------------
// Vinyl
// ---------------------------------------------------------------------------
static void build_vinyl(void) {
	vinyl_layer = make_layer();
	int d = side - 2 * DISC_MARGIN;
	int x = DISC_MARGIN;

	// A thin ring round the record in the accent.
	disc_halo = make_box(vinyl_layer, x - 10, x - 10, d + 20, d + 20, LV_RADIUS_CIRCLE);
	lv_obj_set_style_border_width(disc_halo, 2, 0);
	lv_obj_set_style_border_opa(disc_halo, LV_OPA_50, 0);

	disc = make_box(vinyl_layer, x, x, d, d, LV_RADIUS_CIRCLE);
	lv_obj_set_style_bg_color(disc, hex(0x1C1C1E), 0);
	lv_obj_set_style_bg_grad_color(disc, hex(0x0A0A0B), 0);
	lv_obj_set_style_bg_grad_dir(disc, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);

	// The grooves: faint rings, still -- a record's grooves look the same at
	// every angle, so only the label needs to turn.
	int label = d * LABEL_PART / 100;
	for (int i = 0; i < GROOVES; i++) {
		int r = label + (d - label) * (i + 1) / (GROOVES + 1);
		lv_obj_t *g = make_box(disc, (d - r) / 2, (d - r) / 2, r, r, LV_RADIUS_CIRCLE);
		lv_obj_set_style_border_width(g, 1, 0);
		lv_obj_set_style_border_color(g, hex(0x8A8A8E), 0);
		lv_obj_set_style_border_opa(g, (lv_opa_t)(18 + 6 * (i % 2)), 0);
	}

	// The label: a plain disc when there is no sleeve, the sleeve otherwise.
	disc_label_plain = make_box(disc, (d - label) / 2, (d - label) / 2, label, label, LV_RADIUS_CIRCLE);
	lv_obj_set_style_bg_opa(disc_label_plain, LV_OPA_COVER, 0);
	disc_label = make_scaled(disc, label, LV_RADIUS_CIRCLE);
	lv_obj_set_pos(disc_label, (d - label) / 2, (d - label) / 2);

	// The spindle hole.
	lv_obj_t *hole = make_box(disc, d / 2 - 7, d / 2 - 7, 14, 14, LV_RADIUS_CIRCLE);
	lv_obj_set_style_bg_color(hole, hex(0x0A0A0B), 0);
	lv_obj_set_style_bg_opa(hole, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(hole, 2, 0);
	lv_obj_set_style_border_color(hole, hex(0x3A3A3C), 0);
}

static void paint_vinyl(void) {
	paint_page(vinyl_layer);
	if (disc_halo) {
		lv_obj_set_style_border_color(disc_halo, lv_color_mix(theme()->accent, lv_color_white(), 170), 0);
	}
	if (disc_label_plain) {
		lv_obj_set_style_bg_color(disc_label_plain, tone ? hex(tone) : theme()->accent, 0);
	}
	int d = side - 2 * DISC_MARGIN;
	set_scaled(disc_label, d * LABEL_PART / 100);
	lv_image_set_rotation(disc_label, angle);
}

// ---------------------------------------------------------------------------
// Cards
// ---------------------------------------------------------------------------
// The name a file goes by on a card: its file name, without the folder, the
// extension or a leading track number ("03 - ", "03. ").
static void card_name(const char *path, char *out, size_t size) {
	const char *slash = strrchr(path, '/');
	const char *name = slash ? slash + 1 : path;
	const char *p = name;
	while (*p >= '0' && *p <= '9') {
		p++;
	}
	if (p != name && p - name <= 3) {
		while (*p == ' ' || *p == '.' || *p == '-' || *p == '_') {
			p++;
		}
		if (*p) {
			name = p;
		}
	}
	snprintf(out, size, "%s", name);
	char *dot = strrchr(out, '.');
	if (dot && dot != out) {
		*dot = '\0';
	}
}

static lv_obj_t *make_back_card(int x, int y, int w, int h, lv_obj_t **text, bool text_at_bottom) {
	lv_obj_t *c = make_box(cards_layer, x, y, w, h, CARD_RADIUS);
	lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
	*text = lv_label_create(c);
	lv_label_set_long_mode(*text, LV_LABEL_LONG_DOT);
	lv_obj_set_width(*text, w - 32);
	lv_obj_set_style_text_font(*text, &font_ui_18, 0);
	lv_obj_set_style_text_color(*text, lv_color_white(), 0);
	lv_obj_set_style_text_opa(*text, LV_OPA_80, 0);
	lv_obj_align(*text, text_at_bottom ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_TOP_MID, 0, text_at_bottom ? -10 : 10);
	return c;
}

static void build_cards(void) {
	cards_layer = make_layer();
	int c = side * CARD_SIDE_PART / 100; // the current card
	int top = (side - c) / 2 - 12;
	int x = (side - c) / 2;

	// Behind, from the back: the one after next, the next, the one before.
	int w1 = c * 92 / 100, w2 = c * 84 / 100;
	card_next2 = make_back_card((side - w2) / 2, top + c - 120 + 74, w2, 120, &card_next2_text, true);
	card_next = make_back_card((side - w1) / 2, top + c - 120 + 44, w1, 120, &card_next_text, true);
	card_prev = make_back_card((side - w1) / 2, top - 44, w1, 120, &card_prev_text, false);

	card_now_plain = make_box(cards_layer, x, top, c, c, CARD_RADIUS);
	lv_obj_set_style_bg_opa(card_now_plain, LV_OPA_COVER, 0);
	card_now = make_scaled(cards_layer, c, CARD_RADIUS);
	lv_obj_set_pos(card_now, x, top);

	// The current card fades out at its top and bottom edges into the page,
	// so the cards behind read as one stack with it. Two gradient strips over
	// the card -- plain styles, drawn only when that part of the screen is.
	int fade = c * 16 / 100;
	card_fade_top = make_box(cards_layer, x, top, c, fade, 0);
	lv_obj_set_style_bg_grad_dir(card_fade_top, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(card_fade_top, LV_OPA_COVER, 0);
	card_fade_bottom = make_box(cards_layer, x, top + c - fade, c, fade, 0);
	lv_obj_set_style_bg_grad_dir(card_fade_bottom, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(card_fade_bottom, LV_OPA_COVER, 0);
}

static void name_card(lv_obj_t *card, lv_obj_t *text, int index, const char *prefix) {
	if (!card) {
		return;
	}
	char path[512];
	if (index < 0 || index >= playlist_count() || !playlist_path_at(index, path, sizeof(path))) {
		lv_obj_set_hidden(card, true);
		return;
	}
	char name[160];
	char line[200];
	card_name(path, name, sizeof(name));
	snprintf(line, sizeof(line), "%s%s", prefix, name);
	lv_label_set_text(text, line);
	lv_obj_set_hidden(card, false);
}

static void name_cards(void) {
	int now = playlist_current_index();
	if (now < 0) {
		lv_obj_set_hidden(card_prev, true);
		lv_obj_set_hidden(card_next, true);
		lv_obj_set_hidden(card_next2, true);
		return;
	}
	name_card(card_prev, card_prev_text, now - 1, "");
	char up_next[64];
	snprintf(up_next, sizeof(up_next), "%s  \xC2\xB7  ", tr("player_up_next"));
	name_card(card_next, card_next_text, now + 1, up_next);
	name_card(card_next2, card_next2_text, now + 2, "");
}

static void paint_cards(void) {
	paint_page(cards_layer);
	lv_color_t base = tone ? hex(tone) : theme()->accent;
	// The cards behind: the sleeve's colour, lighter the nearer they are,
	// slightly see-through so they sit back.
	lv_obj_set_style_bg_color(card_prev, lv_color_mix(base, page_top(), 120), 0);
	lv_obj_set_style_bg_opa(card_prev, LV_OPA_80, 0);
	lv_obj_set_style_bg_color(card_next, lv_color_mix(base, page_bottom(), 140), 0);
	lv_obj_set_style_bg_opa(card_next, LV_OPA_90, 0);
	lv_obj_set_style_bg_color(card_next2, lv_color_mix(base, page_bottom(), 90), 0);
	lv_obj_set_style_bg_opa(card_next2, LV_OPA_70, 0);
	lv_obj_set_style_bg_color(card_now_plain, base, 0);

	// The fades run from the page colour at the edge to nothing.
	lv_color_t top_col = lv_color_mix(page_bottom(), page_top(), 60);
	lv_color_t bottom_col = lv_color_mix(page_bottom(), page_top(), 200);
	lv_obj_set_style_bg_color(card_fade_top, top_col, 0);
	lv_obj_set_style_bg_main_opa(card_fade_top, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_grad_color(card_fade_top, top_col, 0);
	lv_obj_set_style_bg_grad_opa(card_fade_top, LV_OPA_TRANSP, 0);
	lv_obj_set_style_bg_color(card_fade_bottom, bottom_col, 0);
	lv_obj_set_style_bg_main_opa(card_fade_bottom, LV_OPA_TRANSP, 0);
	lv_obj_set_style_bg_grad_color(card_fade_bottom, bottom_col, 0);
	lv_obj_set_style_bg_grad_opa(card_fade_bottom, LV_OPA_COVER, 0);

	set_scaled(card_now, side * CARD_SIDE_PART / 100);
	lv_obj_set_hidden(card_now_plain, cover != NULL);
}

// Swipe up on the artwork square for the next song, down for the one before.
// Only a clearly vertical swipe counts: sideways drags still close the player
// or open the lyrics, as they always have.
static void swipe_cb(lv_event_t *e) {
	if (mode != LAYOUTFX_CARDS) {
		return;
	}
	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}
	lv_point_t p;
	lv_indev_get_point(indev, &p);
	if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
		press_at = p;
		return;
	}
	int dx = p.x - press_at.x;
	int dy = p.y - press_at.y;
	if (LV_ABS(dy) < SWIPE_PX || LV_ABS(dy) < 2 * LV_ABS(dx)) {
		return;
	}
	if (dy < 0) {
		player_screen_next();
	} else {
		player_screen_prev();
	}
}

// ---------------------------------------------------------------------------
// Waveform
// ---------------------------------------------------------------------------
static void build_wave(void) {
	wave_layer = make_layer();
	int pitch = (side - 40) / WAVE_BARS;
	int left = (side - pitch * WAVE_BARS) / 2;
	wave_mid = side / 2 + 20;
	wave_reach = side / 2 - 90;
	for (int i = 0; i < WAVE_BARS; i++) {
		wave_bar[i] = make_box(wave_layer, left + i * pitch + (pitch - WAVE_BAR_W) / 2, wave_mid - WAVE_MIN_H / 2,
							   WAVE_BAR_W, WAVE_MIN_H, 0);
		lv_obj_set_style_bg_opa(wave_bar[i], LV_OPA_COVER, 0);
	}
	wave_cover = make_scaled(wave_layer, 88, 14);
	lv_obj_set_pos(wave_cover, 24, 24);
}

static void paint_wave(void) {
	paint_page(wave_layer);
	// Warm gold to rose along the bars, with a little of the accent in them.
	lv_color_t from = lv_color_mix(theme()->accent, hex(0xFFCC6E), 40);
	lv_color_t to = lv_color_mix(theme()->accent, hex(0xFF6080), 40);
	for (int i = 0; i < WAVE_BARS; i++) {
		lv_obj_set_style_bg_color(wave_bar[i], lv_color_mix(to, from, (uint8_t)(255 * i / (WAVE_BARS - 1))), 0);
	}
	set_scaled(wave_cover, 88);
}

static void wave_draw(void) {
	for (int i = 0; i < WAVE_BARS; i++) {
		// The newest level in the middle, older ones spreading out to both
		// sides: the sound moves outwards from the centre.
		int from_mid = LV_ABS(i - WAVE_BARS / 2);
		int h = WAVE_MIN_H + wave_hist[from_mid < WAVE_BARS ? from_mid : WAVE_BARS - 1] * 2 * wave_reach / 255;
		lv_obj_set_height(wave_bar[i], h);
		lv_obj_set_y(wave_bar[i], wave_mid - h / 2);
	}
}

static void wave_step(void) {
	uint8_t fresh[AUDIO_LEVELS_RING];
	int n = audio_levels_read(&wave_cursor, fresh, AUDIO_LEVELS_RING);
	if (n <= 0) {
		// Nothing new (a gap in the stream): let the bars settle.
		memmove(wave_hist + 1, wave_hist, WAVE_BARS - 1);
		wave_hist[0] = (uint8_t)(wave_hist[0] * 3 / 4);
	} else {
		// One new bar per frame: the loudest of what arrived since the last.
		uint8_t peak = 0;
		for (int i = 0; i < n; i++) {
			if (fresh[i] > peak) {
				peak = fresh[i];
			}
		}
		memmove(wave_hist + 1, wave_hist, WAVE_BARS - 1);
		wave_hist[0] = peak;
	}
	wave_draw();
}

// ---------------------------------------------------------------------------
// what moves
// ---------------------------------------------------------------------------
static bool on_view(lv_obj_t *layer) { return layer && power_screen_is_on() && lv_obj_is_visible(layer); }

#define IDLE_MS 500 // while nothing is on view: just a look now and then

static uint32_t moving_period(void) { return mode == LAYOUTFX_VINYL ? TURN_MS : WAVE_MS; }

static void tick_cb(lv_timer_t *t) {
	lv_obj_t *layer = mode == LAYOUTFX_VINYL ? vinyl_layer : wave_layer;
	if (!on_view(layer)) {
		// The screen is off or the player is not showing: nothing to draw, and
		// no levels wanted. Look again twice a second.
		audio_levels_want(false);
		lv_timer_set_period(t, IDLE_MS);
		return;
	}
	lv_timer_set_period(t, moving_period());
	if (mode == LAYOUTFX_VINYL) {
		angle = (angle + TURN_STEP) % 3600;
		lv_image_set_rotation(disc_label, angle);
	} else if (mode == LAYOUTFX_WAVE) {
		audio_levels_want(true);
		wave_step();
	}
}

// The timer runs only while the record turns (Vinyl, playing) or the bars move
// (Waveform, playing); paused, the record stops where it is and the bars lie
// flat.
static void update_tick(void) {
	bool moving = playing && (mode == LAYOUTFX_VINYL || mode == LAYOUTFX_WAVE);
	if (!moving) {
		audio_levels_want(false);
		if (tick) {
			lv_timer_pause(tick);
		}
		memset(wave_hist, 0, sizeof(wave_hist));
		if (wave_layer) {
			wave_draw();
		}
		return;
	}
	if (!tick) {
		tick = lv_timer_create(tick_cb, moving_period(), NULL);
	} else {
		lv_timer_set_period(tick, moving_period());
		lv_timer_resume(tick);
	}
}

static void repaint_all(void) {
	if (!panel) {
		return;
	}
	paint_vinyl();
	paint_cards();
	paint_wave();
}

// ---------------------------------------------------------------------------
// public
// ---------------------------------------------------------------------------
void layoutfx_build(lv_obj_t *cover_panel, int size) {
	if (panel || !cover_panel || size <= 0) {
		return;
	}
	panel = cover_panel;
	side = size;
	build_vinyl();
	build_cards();
	build_wave();
	repaint_all();
	name_cards();
	lv_obj_add_event_cb(panel, swipe_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(panel, swipe_cb, LV_EVENT_RELEASED, NULL);
	theme_register_refresh(repaint_all);
}

void layoutfx_set_mode(layoutfx_mode_t m) {
	if (!panel || m == mode) {
		return;
	}
	mode = m;
	lv_obj_set_hidden(vinyl_layer, mode != LAYOUTFX_VINYL);
	lv_obj_set_hidden(cards_layer, mode != LAYOUTFX_CARDS);
	lv_obj_set_hidden(wave_layer, mode != LAYOUTFX_WAVE);
	// Over the sleeve, and under anything the player puts on top later (the
	// live badge and the source marks are brought forward when they show).
	lv_obj_t *layer = mode == LAYOUTFX_VINYL ? vinyl_layer : mode == LAYOUTFX_CARDS ? cards_layer
										   : mode == LAYOUTFX_WAVE				  ? wave_layer
																				  : NULL;
	if (layer) {
		lv_obj_move_foreground(layer);
	}
	if (mode == LAYOUTFX_CARDS) {
		name_cards();
	}
	update_tick();
}

void layoutfx_set_cover(const lv_image_dsc_t *c) {
	cover = c;
	if (!panel) {
		return;
	}
	int d = side - 2 * DISC_MARGIN;
	set_scaled(disc_label, d * LABEL_PART / 100);
	set_scaled(card_now, side * CARD_SIDE_PART / 100);
	lv_obj_set_hidden(card_now_plain, cover != NULL);
	set_scaled(wave_cover, 88);
}

void layoutfx_set_tone(uint32_t t) {
	if (t == tone) {
		return;
	}
	tone = t;
	repaint_all();
}

void layoutfx_set_playing(bool p) {
	if (p == playing) {
		return;
	}
	playing = p;
	update_tick();
}

void layoutfx_track_changed(void) {
	if (panel && mode == LAYOUTFX_CARDS) {
		name_cards();
	}
}
