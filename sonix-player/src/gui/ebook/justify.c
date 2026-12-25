#include "src/gui/ebook/justify.h"

#include <stdlib.h>
#include <string.h>

// Marks the objects made here. No other object on a page uses it.
#define IS_JUSTIFIED LV_OBJ_FLAG_USER_4

// A piece of a word in one font. Most words are one piece.
typedef struct {
	uint32_t at; // in the text
	uint16_t len;
	uint16_t run; // which font
	int16_t x;
	uint16_t width;
	uint16_t line;
	uint16_t gap; // how many spaces stand before it on its line
} piece_t;

typedef struct {
	int32_t y;
	int32_t base; // from y down to where the letters stand
} line_t;

typedef struct {
	char *text;
	const lv_font_t **fonts; // one a run
	piece_t *pieces;
	uint32_t piece_count, piece_cap;
	line_t *lines;
	uint32_t line_count, line_cap;
	lv_color_t colour;
	int32_t height;
} para_t;

static uint32_t letter_at(const char *text, uint32_t end, uint32_t *at) {
	const unsigned char *s = (const unsigned char *)text + *at;
	uint32_t left = end - *at, cp = s[0], n = 1;
	if (cp >= 0xF0 && left >= 4) {
		cp = (cp & 7u) << 18 | (s[1] & 63u) << 12 | (s[2] & 63u) << 6 | (s[3] & 63u);
		n = 4;
	} else if (cp >= 0xE0 && left >= 3) {
		cp = (cp & 15u) << 12 | (s[1] & 63u) << 6 | (s[2] & 63u);
		n = 3;
	} else if (cp >= 0xC0 && left >= 2) {
		cp = (cp & 31u) << 6 | (s[1] & 63u);
		n = 2;
	}
	*at += n;
	return cp;
}

bool justify_can(const char *text, uint32_t length) {
	for (uint32_t i = 0; i < length;) {
		uint32_t cp = letter_at(text, length, &i);
		if (cp != 0xFEFF && cp != 0xFFFD &&
			((cp >= 0x0590 && cp < 0x1E00) || (cp >= 0x2E80 && cp < 0xFB00) || cp >= 0xFB07)) {
			return false;
		}
	}
	return true;
}

static void para_free(para_t *p) {
	if (p) {
		free(p->text);
		free(p->fonts);
		free(p->pieces);
		free(p->lines);
		free(p);
	}
}

static bool grow(void **list, uint32_t *cap, uint32_t count, size_t size) {
	if (count < *cap) {
		return true;
	}
	uint32_t want = *cap ? *cap * 2 : 32;
	void *more = realloc(*list, want * size);
	if (!more) {
		return false;
	}
	*list = more;
	*cap = want;
	return true;
}

static bool line_break_after(uint32_t cp) {
	return cp == '-' || cp == '/' || cp == 0x2010 || (cp >= 0x2012 && cp <= 0x2015);
}

// Ends the line that began at piece `from`: its height, and its words moved
// apart to reach the right edge when `stretch`.
static bool line_close(para_t *p, uint32_t from, int32_t used, int32_t width, int32_t line_space, bool stretch,
					   const lv_font_t *empty) {
	if (!grow((void **)&p->lines, &p->line_cap, p->line_count, sizeof(*p->lines))) {
		return false;
	}
	int32_t tall = lv_font_get_line_height(empty), base = empty->base_line;
	uint32_t gaps = 0;
	for (uint32_t i = from; i < p->piece_count; i++) {
		const lv_font_t *f = p->fonts[p->pieces[i].run];
		if (i == from || lv_font_get_line_height(f) > tall) {
			tall = lv_font_get_line_height(f);
			base = f->base_line;
		}
		p->pieces[i].line = (uint16_t)p->line_count;
		gaps = p->pieces[i].gap;
	}
	p->lines[p->line_count].y = p->height;
	p->lines[p->line_count].base = tall - base;
	p->line_count++;
	p->height += tall + line_space;

	int32_t spare = width - used;
	// Not when it would tear holes: big letters on a narrow page leave lines of
	// two or three words, and those read better short of the edge.
	if (stretch && gaps && spare > 0 && spare / (int32_t)gaps <= tall) {
		for (uint32_t i = from; i < p->piece_count; i++) {
			p->pieces[i].x = (int16_t)(p->pieces[i].x + spare * p->pieces[i].gap / (int32_t)gaps);
		}
	}
	return true;
}

static bool add_piece(para_t *p, uint32_t at, uint32_t len, uint32_t run, int32_t x, int32_t width, uint32_t gap) {
	if (!grow((void **)&p->pieces, &p->piece_cap, p->piece_count, sizeof(*p->pieces))) {
		return false;
	}
	piece_t *k = &p->pieces[p->piece_count++];
	k->at = at;
	k->len = (uint16_t)len;
	k->run = (uint16_t)run;
	k->x = (int16_t)x;
	k->width = (uint16_t)width;
	k->line = 0;
	k->gap = (uint16_t)gap;
	return true;
}

static int32_t glyph_width(const lv_font_t *font, uint32_t cp, const char *text, uint32_t at, uint32_t end) {
	uint32_t peek = at;
	return lv_font_get_glyph_width(font, cp, at < end ? letter_at(text, end, &peek) : 0);
}

static bool lay_out(para_t *p, const uint32_t *run_end, uint32_t runs, int32_t width, int32_t line_space, bool ends) {
	uint32_t total = runs ? run_end[runs - 1] : 0;
	uint32_t at = 0, run = 0;
	uint32_t from = 0;	// the line's first piece
	int32_t x = 0;		// where the line has got to, spaces included
	int32_t edge = 0;	// and where its last word ends
	uint32_t gap = 0;	// spaces on the line so far
	bool spaced = false; // a space since the last word

	while (at < total) {
		while (run + 1 < runs && at >= run_end[run]) {
			run++;
		}
		char c = p->text[at];
		if (c == '\n') {
			if (!line_close(p, from, edge, width, line_space, false, p->fonts[run])) {
				return false;
			}
			from = p->piece_count;
			x = edge = 0;
			gap = 0;
			spaced = false;
			at++;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r') {
			if (p->piece_count > from) { // none at the head of a line
				x += lv_font_get_glyph_width(p->fonts[run], ' ', 0);
				spaced = true;
			}
			at++;
			continue;
		}

		// The word, or up to a dash it may be broken after, piece by piece.
		uint32_t first = p->piece_count;
		if (spaced) {
			gap++;
			spaced = false;
		}
		uint32_t word_at = at, word_run = run;
		int32_t word_x = x, word = 0;
		bool over = false, done = false;
		while (at < total && !done) {
			while (run + 1 < runs && at >= run_end[run]) {
				run++;
			}
			uint32_t piece_at = at;
			int32_t piece = 0;
			while (at < run_end[run]) {
				c = p->text[at];
				if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
					done = true;
					break;
				}
				uint32_t next = at;
				uint32_t cp = letter_at(p->text, run_end[run], &next);
				int32_t w = glyph_width(p->fonts[run], cp, p->text, next, run_end[run]);
				// Wider than a whole line: broken where the line ends.
				if (first == from && word + piece + w > width && word + piece > 0) {
					done = over = true;
					break;
				}
				piece += w;
				at = next;
				if (line_break_after(cp)) {
					done = true;
					break;
				}
			}
			if (at > piece_at) {
				if (!add_piece(p, piece_at, at - piece_at, run, x + word, piece, gap)) {
					return false;
				}
				word += piece;
			}
		}
		if (word_x + word > width && first > from) {
			// It does not fit: the line ends before it, and it is read again at
			// the head of the next.
			p->piece_count = first;
			if (!line_close(p, from, edge, width, line_space, true, p->fonts[word_run])) {
				return false;
			}
			from = p->piece_count;
			x = edge = 0;
			gap = 0;
			at = word_at;
			run = word_run;
			continue;
		}
		x += word;
		edge = x;
		if (over) {
			if (!line_close(p, from, edge, width, line_space, false, p->fonts[run])) {
				return false;
			}
			from = p->piece_count;
			x = edge = 0;
			gap = 0;
		}
	}
	if (p->piece_count > from || !p->line_count) {
		// Cut by the end of a page, the last line is as full as any other.
		if (!line_close(p, from, edge, width, line_space, !ends, p->fonts[runs ? runs - 1 : 0])) {
			return false;
		}
	}
	p->height -= line_space;
	return true;
}

static void draw_cb(lv_event_t *e) {
	const para_t *p = lv_event_get_user_data(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	if (!p || !layer) {
		return;
	}
	lv_area_t area;
	lv_obj_get_coords(lv_event_get_current_target(e), &area);
	lv_draw_label_dsc_t dsc;
	lv_draw_label_dsc_init(&dsc);
	dsc.color = p->colour;
	dsc.flag = LV_TEXT_FLAG_EXPAND; // each piece is one line already
	for (uint32_t i = 0; i < p->piece_count; i++) {
		const piece_t *k = &p->pieces[i];
		const lv_font_t *font = p->fonts[k->run];
		int32_t tall = lv_font_get_line_height(font);
		lv_area_t a;
		a.x1 = area.x1 + k->x;
		a.y1 = area.y1 + p->lines[k->line].y + p->lines[k->line].base - (tall - font->base_line);
		a.x2 = a.x1 + k->width + tall / 2;
		a.y2 = a.y1 + tall - 1;
		dsc.font = font;
		dsc.text = p->text + k->at;
		dsc.text_length = k->len;
		lv_draw_label(layer, &dsc, &a);
	}
}

static void deleted_cb(lv_event_t *e) { para_free(lv_event_get_user_data(e)); }

lv_obj_t *justify_create(lv_obj_t *parent, const justify_run_t *runs, uint32_t count, int32_t width, int32_t line_space,
						 lv_color_t colour, bool ends) {
	uint32_t total = 0;
	for (uint32_t i = 0; i < count; i++) {
		total += runs[i].length;
	}
	if (!count || !total || count > 60000 || width < 1) {
		return NULL;
	}
	para_t *p = calloc(1, sizeof(*p));
	uint32_t *run_end = malloc(count * sizeof(*run_end));
	if (p) {
		p->text = malloc(total + 1u);
		p->fonts = malloc(count * sizeof(*p->fonts));
		p->colour = colour;
	}
	bool ok = p && run_end && p->text && p->fonts;
	uint32_t at = 0;
	for (uint32_t i = 0; ok && i < count; i++) {
		memcpy(p->text + at, runs[i].text, runs[i].length);
		at += runs[i].length;
		run_end[i] = at;
		p->fonts[i] = runs[i].font;
	}
	if (ok) {
		p->text[total] = '\0';
		ok = lay_out(p, run_end, count, width, line_space, ends);
	}
	free(run_end);
	lv_obj_t *obj = ok ? lv_obj_create(parent) : NULL;
	if (!obj) {
		para_free(p);
		return NULL;
	}
	lv_obj_remove_style_all(obj);
	lv_obj_set_size(obj, width, p->height);
	lv_obj_set_clickable(obj, false);
	lv_obj_set_scrollable(obj, false);
	lv_obj_add_flag(obj, IS_JUSTIFIED);
	lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, p);
	lv_obj_add_event_cb(obj, deleted_cb, LV_EVENT_DELETE, p);
	return obj;
}

bool justify_is(const lv_obj_t *obj) { return lv_obj_has_flag(obj, IS_JUSTIFIED); }

int32_t justify_height(const lv_obj_t *obj) { return lv_obj_get_style_height(obj, LV_PART_MAIN); }
