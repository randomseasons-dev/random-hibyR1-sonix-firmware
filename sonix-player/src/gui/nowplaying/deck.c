#include "deck.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/coverloader.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/utils.h"
#include "src/system/device/power.h"
#include "src/system/playback/playlist.h"

// P, the progress of a swipe: -FULL the card before has come to the front,
// 0 at rest, FULL the next one has.
#define FULL 1000
#define DRAG_PX 10		// past this, up or down, a swipe (as the other swipes here)
#define COMMIT (FULL / 3) // let go beyond this and it goes through
#define FLICK (FULL / 8)  // or beyond this, when it was quick
#define FLICK_MS 250
#define SLIDE_MS 240
#define FADE_IN_MS 200
#define COLLECT_MS 40

typedef struct {
	char path[512];	   // "" when there is no such song
	unsigned asked;	   // generation of the request its pictures belong to
	bool loading;	   // the loader has been asked
	bool ready;		   // the pictures are this song's
	bool art;		   // and it has artwork
	cover_image_t front_pic, back_pic;
	lv_obj_t *front, *back, *note;
} card_t;

// Made on a thread: the two pictures of one card.
typedef struct {
	int card;
	unsigned asked;
	int front, back;
	uint32_t plain;
	bool art;
	cover_image_t src; // no pixels: a plain card
	cover_image_t front_pic, back_pic;
} make_t;

enum { BEFORE, NOW, NEXT };

static lv_obj_t *box;
static void (*step_cb)(int direction);
static card_t cards[3];
static int order[3] = {0, 1, 2}; // order[BEFORE], order[NOW], order[NEXT]: which card that is
static unsigned asked_last;
static int page_w, front_size, back_size, beside, middle;
static bool shown;
static lv_timer_t *collector;

static int progress;
static bool sliding;	   // an animation is running
static bool by_finger;	   // and it ends in a change of track
static bool held;		   // a finger has hold of the cards
static lv_timer_t *watch;  // looks for a finger whose release never came
static lv_indev_t *finger;
static char playing[512];  // what deck_track() was last told
static unsigned seen_revision;
static int seen_index = -2, seen_count = -1;
static playback_mode_t seen_mode;

static card_t *at(int place) { return &cards[order[place]]; }

static void put(lv_obj_t *obj, int cy, int opa) {
	if (opa <= 0) {
		lv_obj_set_hidden(obj, true);
		return;
	}
	lv_obj_set_style_opa(obj, (lv_opa_t)(opa > 255 ? 255 : opa), 0);
	const lv_image_dsc_t *dsc = lv_image_get_src(obj);
	if (!dsc) {
		lv_obj_set_hidden(obj, true);
		return;
	}
	lv_obj_set_pos(obj, (page_w - (int)dsc->header.w) / 2, cy - (int)dsc->header.h / 2);
	lv_obj_set_hidden(obj, false);
}

static int mix(int from, int to, int p) { return from + (to - from) * p / FULL; }

// `p` of the way through a stretch from `from` to `to`, 0..255.
static int ramp(int p, int from, int to) {
	if (p <= from) {
		return 0;
	}
	if (p >= to) {
		return 255;
	}
	return (p - from) * 255 / (to - from);
}

// Draws the cards at `progress`. A card changes between its blurred picture
// and its sharp one while it travels; one of the two is always solid, so the
// page never shows through the middle of it. The one coming to the front does
// so early, and the one leaving late, when it is mostly covered: two covers
// half and half over each other are a muddle.
static void draw(void) {
	int p = progress < 0 ? -progress : progress;
	int dir = progress < 0 ? -1 : 1;
	card_t *now = at(NOW);
	card_t *in = at(dir > 0 ? NEXT : BEFORE);	 // coming to the front
	card_t *out = at(dir > 0 ? BEFORE : NEXT); // leaving the page on the other side

	put(out->front, 0, 0);
	put(out->back, middle - dir * mix(beside, beside * 3 / 2, p), 255 - ramp(p, 0, 700));

	int cy = middle - dir * mix(0, beside, p);
	put(now->back, cy, ramp(p, 550, 650));
	put(now->front, cy, 255 - ramp(p, 650, FULL));

	cy = middle + dir * mix(beside, 0, p);
	put(in->back, cy, 255 - ramp(p, 200, 400));
	put(in->front, cy, ramp(p, 0, 200));
}

// Who is over whom: the one coming to the front on top. At rest the order
// between the two behind does not show.
static void stack(int dir) {
	card_t *in = at(dir > 0 ? NEXT : BEFORE);
	card_t *out = at(dir > 0 ? BEFORE : NEXT);
	lv_obj_t *const up[] = {out->back, at(NOW)->back, in->back, at(NOW)->front, in->front};
	for (size_t i = 0; i < sizeof(up) / sizeof(up[0]); i++) {
		lv_obj_move_foreground(up[i]);
	}
}

// ---------------------------------------------------------------------------
// the pictures
// ---------------------------------------------------------------------------

static void drop_pictures(card_t *c) {
	lv_obj_set_hidden(c->front, true);
	lv_obj_set_hidden(c->back, true);
	lv_image_set_src(c->front, NULL);
	lv_image_set_src(c->back, NULL);
	cover_free(&c->front_pic);
	cover_free(&c->back_pic);
	c->ready = false;
}

static void fade_exec(void *obj, int32_t v) {
	if (progress == 0) {
		lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
	}
}

static void made(void *user) {
	make_t *m = user;
	card_t *c = &cards[m->card];
	if (!shown || c->asked != m->asked || !m->front_pic.pixels || !m->back_pic.pixels) {
		cover_free(&m->front_pic);
		cover_free(&m->back_pic);
		free(m);
		return;
	}
	bool had = c->front_pic.pixels != NULL;
	lv_image_set_src(c->front, NULL);
	lv_image_set_src(c->back, NULL);
	cover_free(&c->front_pic);
	cover_free(&c->back_pic);
	c->front_pic = m->front_pic;
	c->back_pic = m->back_pic;
	c->front_pic.dsc.data = c->front_pic.pixels; // struct moved, buffer didn't
	c->back_pic.dsc.data = c->back_pic.pixels;
	c->art = m->art;
	c->ready = true;
	lv_image_set_src(c->front, &c->front_pic.dsc);
	lv_image_set_src(c->back, &c->back_pic.dsc);
	lv_obj_set_hidden(c->note, c->art);
	free(m);

	draw();
	if (!had && progress == 0 && c != at(NOW)) {
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, c->back);
		lv_anim_set_exec_cb(&a, fade_exec);
		lv_anim_set_values(&a, 0, 255);
		lv_anim_set_duration(&a, FADE_IN_MS);
		lv_anim_start(&a);
	}
}

static void *maker(void *arg) {
	make_t *m = arg;
	thread_be_low_priority("cards");
	cover_card_images(m->src.pixels ? &m->src : NULL, m->plain, m->front, m->back, &m->front_pic, &m->back_pic);
	cover_free(&m->src);
	if (!gui_post(made, m)) {
		cover_free(&m->front_pic);
		cover_free(&m->back_pic);
		free(m);
	}
	return NULL;
}

// The loader's answer is in: `src` is taken over. Without pixels, a plain card.
static void make(int index, cover_image_t src) {
	make_t *m = calloc(1, sizeof(*m));
	if (!m) {
		cover_free(&src);
		return;
	}
	m->card = index;
	m->asked = cards[index].asked;
	m->front = front_size;
	m->back = back_size;
	m->plain = lv_color_to_u32(theme()->cover_bg) & 0xFFFFFF;
	m->art = src.pixels != NULL;
	m->src = src;
	m->src.dsc.data = m->src.pixels;
	pthread_t thread;
	if (pthread_create(&thread, NULL, maker, m) != 0) {
		cover_free(&m->src);
		free(m);
		return;
	}
	pthread_detach(thread);
}

static void collect_cb(lv_timer_t *timer) {
	bool waiting = false;
	for (int i = 0; i < 3; i++) {
		if (!cards[i].loading) {
			continue;
		}
		cover_image_t image;
		memset(&image, 0, sizeof(image));
		bool finished = false;
		bool found = coverloader_take(COVERLOADER_DECK_BASE + i, &image, &finished);
		if (!found && !finished) {
			waiting = true;
			continue;
		}
		cards[i].loading = false;
		if (!found) {
			memset(&image, 0, sizeof(image));
		}
		make(i, image);
	}
	if (!waiting) {
		lv_timer_pause(timer);
	}
}

// Asks for the pictures of `path` on this card. The old ones stay up until the
// new ones are there when `keep`.
static void ask(card_t *c, const char *path, bool keep) {
	int index = (int)(c - cards);
	if (strcmp(c->path, path) == 0 && path[0] && (c->ready || c->loading || c->asked)) {
		return;
	}
	coverloader_release(COVERLOADER_DECK_BASE + index);
	c->loading = false;
	c->ready = false;
	if (!keep) {
		lv_anim_delete(c->back, fade_exec);
		drop_pictures(c);
	}
	snprintf(c->path, sizeof(c->path), "%s", path);
	if (!path[0]) {
		c->asked = 0;
		drop_pictures(c);
		return;
	}
	c->asked = ++asked_last;
	c->loading = true;
	coverloader_request_shared(COVERLOADER_DECK_BASE + index, path, front_size, front_size, front_size);
	lv_timer_resume(collector);
}

// ---------------------------------------------------------------------------
// which songs
// ---------------------------------------------------------------------------

// The song beside the one playing, as next and previous would choose it, or ""
// where that is not settled yet (a shuffle about to be dealt again) or there is
// only one.
static void beside_path(int dir, char *out, size_t size) {
	out[0] = '\0';
	int count = playlist_count();
	int index = playlist_current_index();
	if (count < 2 || index < 0) {
		return;
	}
	char now[512];
	if (!playlist_path_at(index, now, sizeof(now)) || strcmp(now, playing) != 0) {
		return; // the queue is not about the song playing
	}
	int want = index + dir;
	if (want >= count) {
		playback_mode_t mode = playlist_get_mode();
		if (mode == PLAYBACK_MODE_SHUFFLE || mode == PLAYBACK_MODE_SHUFFLE_REPEAT) {
			return;
		}
		want = 0;
	} else if (want < 0) {
		want = count - 1;
	}
	if (!playlist_path_at(want, out, size)) {
		out[0] = '\0';
	}
}

static void rotate(int dir) {
	int first = order[BEFORE], now = order[NOW], next = order[NEXT];
	if (dir > 0) {
		order[BEFORE] = now;
		order[NOW] = next;
		order[NEXT] = first;
	} else {
		order[BEFORE] = next;
		order[NOW] = first;
		order[NEXT] = now;
	}
}

static void slide(int to, bool finger_did);

// Brings the cards in line with `playing`. Not while they are moving: whatever
// ends the movement asks again.
static void settle(bool animate) {
	if (!shown || sliding || held || !playing[0]) {
		return;
	}
	if (strcmp(at(NOW)->path, playing) != 0) {
		int dir = strcmp(at(NEXT)->path, playing) == 0 ? 1 : strcmp(at(BEFORE)->path, playing) == 0 ? -1 : 0;
		if (dir && animate && at(dir > 0 ? NEXT : BEFORE)->ready && power_screen_is_on() && lv_obj_is_visible(box)) {
			slide(dir * FULL, false);
			return;
		}
		if (dir) {
			rotate(dir);
		} else {
			ask(at(NOW), playing, true);
		}
	}
	char path[512];
	beside_path(-1, path, sizeof(path));
	ask(at(BEFORE), path, false);
	beside_path(1, path, sizeof(path));
	ask(at(NEXT), path, false);
	stack(1);
	draw();
}

void deck_track(const char *path, bool animate) {
	if (!shown) {
		return;
	}
	unsigned revision = playlist_revision();
	int index = playlist_current_index();
	int count = playlist_count();
	playback_mode_t mode = playlist_get_mode();
	if (strcmp(path, playing) == 0 && revision == seen_revision && index == seen_index && count == seen_count &&
		mode == seen_mode) {
		return;
	}
	snprintf(playing, sizeof(playing), "%s", path);
	seen_revision = revision;
	seen_index = index;
	seen_count = count;
	seen_mode = mode;
	settle(animate);
}

// ---------------------------------------------------------------------------
// moving
// ---------------------------------------------------------------------------

static void slide_exec(void *obj, int32_t v) {
	(void)obj;
	progress = v;
	draw();
}

static void slid(lv_anim_t *a) {
	(void)a;
	sliding = false;
	int dir = progress >= FULL ? 1 : progress <= -FULL ? -1 : 0;
	progress = 0;
	if (!dir) {
		settle(false);
		return;
	}
	rotate(dir);
	stack(1);
	draw();
	if (by_finger) {
		by_finger = false;
		// The card is already in front: the track follows, and deck_track()
		// finds it there. If the queue went somewhere else, it corrects the cards.
		step_cb(dir);
	}
	settle(true);
}

static void slide(int to, bool finger_did) {
	int way = to - progress;
	stack(to ? (to > 0 ? 1 : -1) : (progress < 0 ? -1 : 1));
	sliding = true;
	by_finger = finger_did;
	lv_anim_delete(box, slide_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, box);
	lv_anim_set_exec_cb(&a, slide_exec);
	lv_anim_set_values(&a, progress, to);
	lv_anim_set_duration(&a, 80 + (uint32_t)(SLIDE_MS * (way < 0 ? -way : way) / FULL));
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slid);
	lv_anim_start(&a);
}

static uint32_t held_since;

static void let_go(void) {
	if (!held) {
		return;
	}
	held = false;
	int p = progress < 0 ? -progress : progress;
	int dir = progress < 0 ? -1 : 1;
	bool there = at(dir > 0 ? NEXT : BEFORE)->path[0] != '\0';
	bool through = there && (p > COMMIT || (p > FLICK && lv_tick_elaps(held_since) < FLICK_MS));
	slide(through ? dir * FULL : 0, through);
}

static void watch_cb(lv_timer_t *timer) {
	if (held && lv_indev_get_state(finger) == LV_INDEV_STATE_PRESSED) {
		return;
	}
	let_go();
	watch = NULL;
	lv_timer_delete(timer);
}

void deck_gesture(lv_event_t *e, bool allowed) {
	static lv_point_t start;
	static bool tracking;

	lv_indev_t *indev = lv_indev_active();
	if (!indev || !shown) {
		return;
	}
	lv_event_code_t code = lv_event_get_code(e);
	lv_point_t p;
	lv_indev_get_point(indev, &p);

	if (code == LV_EVENT_PRESSED) {
		start = p;
		tracking = allowed && !sliding && !held;
		return;
	}
	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		tracking = false;
		let_go();
		return;
	}
	if (code != LV_EVENT_PRESSING || !tracking) {
		return;
	}

	int dx = p.x - start.x, dy = p.y - start.y;
	if (!held) {
		if (!allowed) {
			tracking = false; // another swipe has taken this finger
			return;
		}
		if (LV_ABS(dx) >= DRAG_PX && LV_ABS(dx) >= LV_ABS(dy)) {
			tracking = false; // sideways: the lyrics, or the page being put away
			return;
		}
		if (LV_ABS(dy) < DRAG_PX) {
			return;
		}
		held = true;
		held_since = lv_tick_get();
		start = p; // from here, so the cards do not jump
		finger = indev;
		lv_anim_delete(at(BEFORE)->back, fade_exec);
		lv_anim_delete(at(NEXT)->back, fade_exec);
		if (!watch) {
			watch = lv_timer_create(watch_cb, 100, NULL);
		}
		return;
	}

	int want = -dy * FULL / (beside * 2);
	if (want && at(want > 0 ? NEXT : BEFORE)->path[0] == '\0') {
		want /= 5; // nothing on that side: it gives a little and goes back
	}
	want = LV_CLAMP(-FULL, want, FULL);
	if (want == progress) {
		return;
	}
	if ((want > 0) != (progress > 0) || progress == 0) {
		stack(want > 0 ? 1 : -1);
	}
	progress = want;
	draw();
}

// ---------------------------------------------------------------------------

static void forget(void) {
	lv_anim_delete(box, slide_exec);
	sliding = held = by_finger = false;
	progress = 0;
	for (int i = 0; i < 3; i++) {
		lv_anim_delete(cards[i].back, fade_exec);
		coverloader_release(COVERLOADER_DECK_BASE + i);
		cards[i].path[0] = '\0';
		cards[i].loading = false;
		cards[i].asked = 0;
		drop_pictures(&cards[i]);
	}
	playing[0] = '\0';
	seen_index = -2;
}

void deck_init(lv_obj_t *parent, void (*step)(int direction)) {
	step_cb = step;
	box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_ignore_layout(box, true);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_clickable(box, false); // presses go to the artwork's panel
	lv_obj_set_hidden(box, true);
	for (int i = 0; i < 3; i++) {
		cards[i].back = lv_image_create(box);
		cards[i].front = lv_image_create(box);
		cards[i].note = lv_image_create(cards[i].front);
		lv_image_set_src(cards[i].note, &icon_music_note);
		lv_obj_set_style_image_recolor(cards[i].note, theme()->text_secondary, 0);
		lv_obj_set_style_image_recolor_opa(cards[i].note, LV_OPA_COVER, 0);
		lv_obj_center(cards[i].note);
		lv_obj_set_hidden(cards[i].note, true);
		lv_obj_set_clickable(cards[i].back, false);
		lv_obj_set_clickable(cards[i].front, false);
		lv_obj_set_clickable(cards[i].note, false);
		lv_obj_set_hidden(cards[i].back, true);
		lv_obj_set_hidden(cards[i].front, true);
	}
	collector = lv_timer_create(collect_cb, COLLECT_MS, NULL);
	lv_timer_pause(collector);
}

void deck_place(int width, int height, int front, int top) {
	if (!box) {
		return;
	}
	lv_obj_set_pos(box, 0, 0);
	lv_obj_set_size(box, width, height);
	bool other = front != front_size;
	page_w = width;
	front_size = front;
	back_size = (front * DECK_BACK_REF / DECK_FRONT_REF) & ~1;
	beside = front * DECK_BESIDE_REF / DECK_FRONT_REF;
	middle = top + front / 2;
	if (!shown) {
		return;
	}
	if (other) {
		char path[512];
		snprintf(path, sizeof(path), "%s", playing);
		forget();
		if (path[0]) {
			deck_track(path, false);
		}
	} else {
		draw();
	}
}

void deck_show(bool on) {
	if (!box || on == shown) {
		return;
	}
	if (!on) {
		forget();
	}
	shown = on;
	lv_obj_set_hidden(box, !on);
}

void deck_refresh_theme(void) {
	if (!box) {
		return;
	}
	for (int i = 0; i < 3; i++) {
		lv_obj_set_style_image_recolor(cards[i].note, theme()->text_secondary, 0);
	}
	if (shown) {
		char path[512];
		snprintf(path, sizeof(path), "%s", playing);
		forget();
		if (path[0]) {
			deck_track(path, false);
		}
	}
}

lv_obj_t *deck_object(void) { return box; }
