#include "pulse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/audio/envelope.h"
#include "src/system/device/power.h"

#define SPIKES 46
// The outline goes up to a spike and down to the hollow after it: the ends are
// hollows too.
#define POINTS (2 * SPIKES + 1)
#define REST 4		 // half the height of a spike when nothing plays
#define FLOOR 2		 // and of the line the spikes stand on
#define HOLLOW_PCT 22 // how deep the hollows stay filled, of the spikes beside them
#define FRAME_MS 50
#define SPREAD_MS 140 // how much later the ends do what the middle does
#define NOISE_MS 220  // how fast a spike drifts from its neighbours
// The shape is told to the screen in this many pieces, side by side: the ends
// are low, and the room over them need not be drawn again.
#define PIECES 5
#define SUB 16 // heights are worked out to a sixteenth of a pixel

// What of the full height each spike may reach: taller in the middle. 0..255.
static uint8_t reach[SPIKES];
// Where the left edge of each column falls on the outline: after which point,
// and how far from it to the next, 0..255.
static uint8_t edge_point[PULSE_W + 1];
static uint8_t edge_part[PULSE_W + 1];

static lv_obj_t *parent_obj;
static lv_obj_t *canvas;
static uint8_t *pixels;
static bool no_room;
static lv_timer_t *frame;
static int tall;	// the canvas, always even
static int place_x, place_y;
static int height[SPIKES]; // from the middle line up, in pixels
static int drawn[PIECES];  // how far from the middle each piece reaches on screen
static bool shown, running;
static double from_secs;
static uint32_t from_tick;
static uint16_t colour_now;
static bool colour_known;

static int lerp(int a, int b, int t, int full) { return a + (b - a) * t / full; }

// The shape from `height`, into the alpha plane. A row of it at a time, from the
// middle line outwards, the upper one copied to the lower: along the rows is the
// way this processor's small cache likes.
static void paint(bool whole) {
	static int16_t low[PULSE_W], high[PULSE_W]; // a column is full below `low`, empty above `high`
	static uint16_t slope[PULSE_W];

	int point[POINTS];
	point[0] = point[POINTS - 1] = FLOOR * SUB;
	for (int i = 0; i < SPIKES; i++) {
		point[2 * i + 1] = height[i] * SUB;
		if (i > 0) {
			point[2 * i] = FLOOR * SUB + (height[i - 1] + height[i]) * SUB * HOLLOW_PCT / 200;
			// Never over the lower of the two, which would be a step and not a spike.
			int least = LV_MIN(height[i - 1], height[i]) * SUB;
			point[2 * i] = LV_MIN(point[2 * i], least);
		}
	}

	int far[PIECES] = {0};
	int left = point[0];
	for (int x = 0; x < PULSE_W; x++) {
		int p = edge_point[x + 1];
		int right = p >= POINTS - 1 ? point[POINTS - 1] : lerp(point[p], point[p + 1], edge_part[x + 1], 256);
		int lo = LV_MIN(left, right), hi = LV_MAX(left, right);
		if (p != edge_point[x]) { // a tip or a hollow inside this column
			lo = LV_MIN(lo, point[p]);
			hi = LV_MAX(hi, point[p]);
		}
		if (hi - lo < SUB) {
			hi = lo + SUB; // the top pixel of a flat stretch, smoothed as well
		}
		low[x] = (int16_t)lo;
		high[x] = (int16_t)hi;
		slope[x] = (uint16_t)(255 * 256 / (hi - lo));
		int *f = &far[x * PIECES / PULSE_W];
		*f = LV_MAX(*f, hi);
		left = right;
	}

	int half = tall / 2;
	int rows = 0;
	for (int i = 0; i < PIECES; i++) {
		far[i] = LV_MIN((far[i] + SUB - 1) / SUB + 1, half);
		rows = LV_MAX(rows, LV_MAX(far[i], drawn[i]));
	}
	if (whole) {
		rows = half;
	}

	uint8_t *alpha = pixels + (size_t)PULSE_W * tall * 2;
	for (int r = 0; r < rows; r++) {
		uint8_t *up = alpha + (size_t)(half - 1 - r) * PULSE_W;
		int at = r * SUB + SUB / 2;
		for (int x = 0; x < PULSE_W; x++) {
			if (at >= high[x]) {
				up[x] = 0;
			} else if (at <= low[x]) {
				up[x] = 255;
			} else {
				up[x] = (uint8_t)(((uint32_t)(high[x] - at) * slope[x]) >> 8);
			}
		}
		memcpy(alpha + (size_t)(half + r) * PULSE_W, up, PULSE_W);
	}

	if (whole) {
		lv_obj_invalidate(canvas);
	} else {
		lv_area_t box;
		lv_obj_get_coords(canvas, &box);
		for (int i = 0; i < PIECES; i++) {
			int reached = LV_MAX(far[i], drawn[i]);
			lv_area_t a;
			a.x1 = box.x1 + i * PULSE_W / PIECES;
			a.x2 = box.x1 + (i + 1) * PULSE_W / PIECES - 1;
			a.y1 = box.y1 + half - reached;
			a.y2 = box.y1 + half + reached - 1;
			lv_obj_invalidate_area(canvas, &a);
		}
	}
	memcpy(drawn, far, sizeof(drawn));
}

static void settle(void) {
	for (int i = 0; i < SPIKES; i++) {
		height[i] = REST;
	}
}

// A number of its own for each spike and each stretch of time, 0..255.
static int noise(uint32_t spike, uint32_t when) {
	uint32_t h = spike * 374761393u + when * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return (int)((h >> 16) & 0xFF);
}

static void frame_cb(lv_timer_t *timer) {
	if (!canvas || !shown || !power_screen_is_on() || !lv_obj_is_visible(canvas)) {
		lv_timer_pause(timer); // the poll starts it again
		return;
	}
	double at = from_secs + (double)lv_tick_elaps(from_tick) / 1000.0;
	uint32_t when = (uint32_t)(at > 0 ? at * 1000.0 : 0);
	uint32_t slot = when / NOISE_MS;
	int part = (int)(when % NOISE_MS);
	int full = tall / 2 - 2;

	bool changed = false, resting = true;
	for (int i = 0; i < SPIKES; i++) {
		int want = 0;
		if (running) {
			// 1 in the two middle spikes, SPIKES - 1 at the ends.
			int off = 2 * i - (SPIKES - 1);
			off = off < 0 ? -off : off;
			uint8_t v[ENVELOPE_BANDS];
			envelope_at(at - (double)(off * SPREAD_MS) / (SPIKES * 1000.0), v);
			int half = SPIKES / 2;
			int level = off < half ? lerp(v[ENVELOPE_LOW], v[ENVELOPE_MID], off, half)
								   : lerp(v[ENVELOPE_MID], v[ENVELOPE_HIGH], off - half, half);
			// Music today is loud all the way through, so the upper part of the
			// scale, where it moves, is opened out.
			level = level > 80 ? (level - 80) * 255 / 175 : 0;
			int own = lerp(noise((uint32_t)i, slot), noise((uint32_t)i, slot + 1), part, NOISE_MS);
			want = level * (110 + own * 190 / 255) / 255;
			want = LV_MIN(want, 255) * reach[i] / 255;
		}
		want = REST + want * (full - REST) / 255;
		// Up at once, down more slowly, as a meter's needle.
		int h = want >= height[i] ? (want * 3 + height[i]) / 4 : (want + height[i] * 3) / 4;
		h = LV_CLAMP(REST, h, full);
		if (h != height[i]) {
			height[i] = h;
			changed = true;
		}
		if (h > REST) {
			resting = false;
		}
	}
	if (changed) {
		paint(false);
	}
	if (!running && (resting || !changed)) {
		settle();
		paint(false);
		lv_timer_pause(timer);
	}
}

static void fill_colour(void) {
	uint16_t *p = (uint16_t *)pixels;
	for (int i = 0; i < PULSE_W * tall; i++) {
		p[i] = colour_now;
	}
}

// The canvas at its present size, at rest.
static void fit(void) {
	lv_canvas_set_buffer(canvas, pixels, PULSE_W, tall, LV_COLOR_FORMAT_RGB565A8);
	lv_obj_set_size(canvas, PULSE_W, tall);
	lv_obj_set_pos(canvas, place_x, place_y);
	fill_colour();
	settle();
	paint(true);
}

// Made the first time the page is wanted: half a megabyte nobody else pays for.
static bool build(void) {
	if (canvas) {
		return true;
	}
	if (no_room || !parent_obj || !tall) {
		return false;
	}
	pixels = calloc((size_t)PULSE_W * PULSE_H_MAX, 3);
	if (!pixels) {
		fprintf(stderr, "pulse: no room for the waveform\n");
		no_room = true;
		return false;
	}
	for (int x = 0; x <= PULSE_W; x++) {
		int at = x * (POINTS - 1) * 256 / PULSE_W;
		edge_point[x] = (uint8_t)(at / 256);
		edge_part[x] = (uint8_t)(at % 256);
	}
	for (int i = 0; i < SPIKES; i++) {
		// 30% at the ends to the whole height in the middle, on a parabola.
		int off = 2 * i - (SPIKES - 1);
		reach[i] = (uint8_t)(255 - 178 * off * off / ((SPIKES - 1) * (SPIKES - 1)));
	}
	canvas = lv_canvas_create(parent_obj);
	lv_obj_set_ignore_layout(canvas, true);
	lv_obj_set_clickable(canvas, false);
	lv_obj_move_to_index(canvas, 0); // under the names and the buttons
	frame = lv_timer_create(frame_cb, FRAME_MS, NULL);
	lv_timer_pause(frame);
	fit();
	return true;
}

void pulse_init(lv_obj_t *parent) { parent_obj = parent; }

void pulse_place(int x, int y, int h) {
	h = LV_CLAMP(PULSE_H_MIN, h, PULSE_H_MAX) & ~1;
	bool sized = h != tall;
	place_x = x;
	place_y = y;
	tall = h;
	if (!canvas) {
		if (shown) {
			build();
		}
		return;
	}
	if (sized) {
		fit();
	} else {
		lv_obj_set_pos(canvas, x, y);
	}
}

void pulse_show(bool on) {
	if (on == shown) {
		return;
	}
	shown = on;
	if (on) {
		build(); // or when it is told its place
	}
	if (!canvas) {
		return;
	}
	lv_obj_set_hidden(canvas, !on);
	if (!on) {
		running = false;
		lv_timer_pause(frame);
		settle();
		paint(true);
	}
}

void pulse_colour(lv_color_t colour) {
	uint16_t c = lv_color_to_u16(colour);
	if (colour_known && c == colour_now) {
		return;
	}
	colour_known = true;
	colour_now = c;
	if (canvas) {
		fill_colour();
		lv_obj_invalidate(canvas);
	}
}

void pulse_run(bool on, double seconds, uint32_t tick) {
	if (!canvas || !shown) {
		return;
	}
	from_secs = seconds;
	from_tick = tick;
	bool was = running;
	running = on;
	if (on || was) {
		lv_timer_resume(frame);
	}
}

lv_obj_t *pulse_object(void) { return canvas; }
