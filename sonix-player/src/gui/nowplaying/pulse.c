#include "pulse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/audio/envelope.h"
#include "src/system/core/utils.h"
#include "src/system/device/power.h"

#define BARS 40
#define BAR_W 7
#define PITCH 11
#define REST BAR_W // at rest a bar is a dot
#define FRAME_MS 50
#define SPREAD_MS 140 // how much later the ends do what the middle does
#define NOISE_MS 220  // how fast a bar drifts from its neighbours

// What of the full height each bar may reach: taller in the middle. 0..255.
static uint8_t reach[BARS];
static uint8_t cap[BAR_W]; // how much the round ends take off each pixel column

static lv_obj_t *canvas;
static uint8_t *pixels;
static lv_timer_t *frame;
static int height[BARS];
static bool shown, running;
static double from_secs;
static uint32_t from_tick;

static void paint(void) {
	uint8_t *alpha = pixels + (size_t)PULSE_W * PULSE_H * 2;
	memset(alpha, 0, (size_t)PULSE_W * PULSE_H);
	for (int i = 0; i < BARS; i++) {
		int h = height[i];
		int top = (PULSE_H - h) / 2;
		for (int dx = 0; dx < BAR_W; dx++) {
			uint8_t *a = alpha + (size_t)(top + cap[dx]) * PULSE_W + i * PITCH + dx;
			for (int y = cap[dx]; y < h - cap[dx]; y++) {
				*a = 255;
				a += PULSE_W;
			}
		}
	}
	lv_obj_invalidate(canvas);
}

// A number of its own for each bar and each stretch of time, 0..255.
static int noise(uint32_t bar, uint32_t when) {
	uint32_t h = bar * 374761393u + when * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return (int)((h >> 16) & 0xFF);
}

static int lerp(int a, int b, int t, int full) { return a + (b - a) * t / full; }

static void frame_cb(lv_timer_t *timer) {
	if (!shown || !power_screen_is_on() || !lv_obj_is_visible(canvas)) {
		lv_timer_pause(timer); // the poll starts it again
		return;
	}
	double at = from_secs + (double)lv_tick_elaps(from_tick) / 1000.0;
	uint32_t when = (uint32_t)(at > 0 ? at * 1000.0 : 0);
	uint32_t slot = when / NOISE_MS;
	int part = (int)(when % NOISE_MS);

	bool changed = false, resting = true;
	for (int i = 0; i < BARS; i++) {
		int want = 0;
		if (running) {
			// 1 in the two middle bars, BARS - 1 at the ends.
			int off = 2 * i - (BARS - 1);
			off = off < 0 ? -off : off;
			uint8_t v[ENVELOPE_BANDS];
			envelope_at(at - (double)(off * SPREAD_MS) / (BARS * 1000.0), v);
			int half = BARS / 2;
			int level = off < half ? lerp(v[ENVELOPE_LOW], v[ENVELOPE_MID], off, half)
								   : lerp(v[ENVELOPE_MID], v[ENVELOPE_HIGH], off - half, half);
			// Music today is loud all the way through, so the upper part of the
			// scale, where it moves, is opened out.
			level = level > 80 ? (level - 80) * 255 / 175 : 0;
			level = (level + level * level / 255) / 2;
			int own = lerp(noise((uint32_t)i, slot), noise((uint32_t)i, slot + 1), part, NOISE_MS);
			want = level * (140 + own * 115 / 255) / 255 * reach[i] / 255;
		}
		want = REST + want * (PULSE_H - REST) / 255;
		// Up at once, down more slowly, as a meter's needle.
		int h = want >= height[i] ? (want * 3 + height[i]) / 4 : (want + height[i] * 3) / 4;
		if (h > PULSE_H) {
			h = PULSE_H;
		}
		if (h < REST) {
			h = REST;
		}
		if (h != height[i]) {
			height[i] = h;
			changed = true;
		}
		if (h > REST) {
			resting = false;
		}
	}
	if (changed) {
		paint();
	}
	if (!running && (resting || !changed)) {
		for (int i = 0; i < BARS; i++) {
			height[i] = REST;
		}
		paint();
		lv_timer_pause(timer);
	}
}

void pulse_init(lv_obj_t *parent) {
	pixels = calloc((size_t)PULSE_W * PULSE_H, 3);
	if (!pixels) {
		fprintf(stderr, "pulse: no room for the bars\n");
		return;
	}
	for (int dx = 0; dx < BAR_W; dx++) {
		int d = 2 * dx - (BAR_W - 1);
		cap[dx] = (uint8_t)((BAR_W - (int)utils_isqrt32((uint32_t)(BAR_W * BAR_W - d * d))) / 2);
	}
	for (int i = 0; i < BARS; i++) {
		// 45% at the ends to the whole height in the middle, on a parabola.
		int off = 2 * i - (BARS - 1);
		height[i] = REST;
		reach[i] = (uint8_t)(255 - 140 * off * off / ((BARS - 1) * (BARS - 1)));
	}
	canvas = lv_canvas_create(parent);
	lv_obj_set_ignore_layout(canvas, true);
	lv_canvas_set_buffer(canvas, pixels, PULSE_W, PULSE_H, LV_COLOR_FORMAT_RGB565A8);
	lv_obj_set_size(canvas, PULSE_W, PULSE_H);
	lv_obj_set_clickable(canvas, false);
	lv_obj_set_hidden(canvas, true);
	paint();
	frame = lv_timer_create(frame_cb, FRAME_MS, NULL);
	lv_timer_pause(frame);
}

void pulse_place(int x, int y) {
	if (canvas) {
		lv_obj_set_pos(canvas, x, y);
	}
}

void pulse_show(bool on) {
	if (!canvas || on == shown) {
		return;
	}
	shown = on;
	lv_obj_set_hidden(canvas, !on);
	if (!on) {
		running = false;
		lv_timer_pause(frame);
		for (int i = 0; i < BARS; i++) {
			height[i] = REST;
		}
		paint();
	}
}

void pulse_colour(lv_color_t colour) {
	static uint16_t had;
	static bool any;
	uint16_t c = lv_color_to_u16(colour);
	if (!canvas || (any && c == had)) {
		return;
	}
	any = true;
	had = c;
	uint16_t *p = (uint16_t *)pixels;
	for (int i = 0; i < PULSE_W * PULSE_H; i++) {
		p[i] = c;
	}
	lv_obj_invalidate(canvas);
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
