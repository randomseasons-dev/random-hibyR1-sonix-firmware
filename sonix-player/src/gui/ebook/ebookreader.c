#include "ebookreader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "src/system/ebook/booklib.h"
#include "src/system/ebook/bookmarks.h"
#include "src/system/ebook/ebook.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/ebook/ebookbar.h"
#include "src/gui/ebook/bookicons.h"
#include "src/gui/ebook/ebookfonts.h"
#include "src/gui/ebook/justify.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/quickpanel.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/gui/shell/topbar.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/device/power.h"

lv_obj_t *ebookreader_screen;

// ---------------------------------------------------------------------------
// A page of a book
//
// The chapter is in memory as blocks of styled text (see ebook.h); a page is
// however many of those blocks fit on the screen, and the reader keeps only
// the one page. Turning a page lays out the next one and throws the old
// objects away, so a chapter of four hundred paragraphs costs one screenful of
// LVGL objects rather than four hundred.
//
// Where a page ends is found by measuring, not guessed: each block is built as
// a spangroup, asked how tall it would be at the page's width, and added while
// there is room. A block taller than what is left is cut at the last word that
// fits, which is a short binary search over the same measurement -- a handful
// of measurements per page, which is nothing next to drawing it.
//
// What is remembered between pages is a position and not a picture: which
// block, and how far into it. That is twelve bytes, it survives a font-size
// change, and it is what gets written to the config so the book opens where it
// was left.
// ---------------------------------------------------------------------------

#define READER_SIZE_MIN 14
#define READER_SIZE_MAX 50
#define READER_SIZE_USUAL 20
#define READER_SIZE_STEP 2
// Word spacing, in thin spaces added after every space. LVGL styles a line's
// letters and its lines but not its words, so this is done in the text itself:
// see ebookfonts_set_word_space().

// How many page starts are remembered so that going back a page does not mean
// laying the chapter out again from its beginning. Five hundred pages is more
// than any chapter has; at eight bytes each the whole stack is four kilobytes.
#define PAGE_STACK_MAX 512

// The three ways a book can be lit. The publisher's own colours are ignored on
// purpose -- see the markdown: a book should look like the rest of the player,
// not like whichever stylesheet its converter emitted.
typedef enum {
	THEME_LIGHT = 0,
	THEME_SEPIA,
	THEME_DARK,
} reader_theme_t;

// How a page gives way to the next one.
//
//   INSTANT   the new page is simply there: one layout, one redraw.
//   SLIDE     the old page leaves and the new one arrives with it, the way the
//             player's pages do under a swipe -- except in both directions.
//             Two pages are laid out and drawn at once for the length of the
//             animation, which is what it costs.
//   VERTICAL  no pages at all: the whole chapter is one list and it scrolls.
typedef enum {
	TURN_INSTANT = 0,
	TURN_SLIDE,
	TURN_VERTICAL,
} turn_mode_t;

// How long the slide takes. Short enough not to be waited for, long enough to
// say which way the page went.
#define TURN_ANIM_MS 220

static gui_config_t *g_cfg;

static ebook_t *book;
// Two boxes, not one: the slide needs the page it is leaving and the page it is
// arriving at on screen together. `page_box` is always the one being read;
// `page_spare` is the other, empty and parked off-screen between turns. In the
// other two modes the spare is simply never used.
static lv_obj_t *page_box;
static lv_obj_t *page_spare;
static bool turning; // an animation is running: gestures wait for it
static ebookbar_t status_bar; // what the reader chose to see along the bottom

// Where the current page starts, and the trail of the pages before it.
static uint32_t page_block, page_offset;
static struct {
	uint32_t block, offset;
} page_stack[PAGE_STACK_MAX];
static int page_stack_depth;

// Where the page after this one starts. Worked out while laying this one out.
static uint32_t next_block, next_offset;
static bool at_chapter_end;

// Which page of the chapter is on screen, counted from one. Zero means nobody
// knows -- the reader arrived somewhere without walking there, which is what
// restoring a position, following a bookmark or changing the font all do.
//
// A page number cannot be remembered between one visit and the next, for the
// reason load_chapter_at_end() gives about the last page: how the chapter falls
// into pages depends on the font, the spacing and the margins. So it is either
// counted while reading, which is free, or worked out by the count further down,
// which lays the chapter out from its beginning a page at a time and is only
// started when the strip is actually showing the number.
static int page_number;

// And how many pages of the book lie before this chapter, so the strip can show
// the page of the BOOK. See anchor_pages_before(): guessed once on arrival, then
// moved by the pages really counted at every boundary crossed from there.
static int pages_before;

// The settings, read from the config once and written back when they change.
static int opt_size = 20;
static int opt_line = 4;
static int opt_margin = 20;
static int opt_word = 0;
static int opt_para = 1; // how many times the usual gap between paragraphs, 0 to 2
static ebookfont_t opt_family = EBOOKFONT_BOOKERLY;

// Where the lines of an ordinary paragraph stand (R1 fork 1.5.9). A heading, and
// a line the book itself centres or puts on the right, stay as they are.
typedef enum {
	ALIGN_LEFT = 0,
	ALIGN_JUSTIFY,
	ALIGN_CENTRE,
	ALIGN_RIGHT,
	ALIGN_COUNT,
} text_align_t;
static text_align_t opt_align = ALIGN_LEFT;

// The reading log, further down: called before the page changes.
static int32_t log_scrolled; // pixels read down one long chapter
static void log_page(bool forward);
static reader_theme_t opt_theme = THEME_LIGHT;
static turn_mode_t opt_turn = TURN_INSTANT;

// Which gestures turn a page, and whether a book keeps the screen lit
// (R1 fork 1.5.10). Vertical turns no pages, so the first says nothing there.
typedef enum {
	TURN_BY_BOTH = 0,
	TURN_BY_SWIPE,
	TURN_BY_TAP,
	TURN_BY_COUNT,
} turn_by_t;
static turn_by_t opt_turn_by = TURN_BY_BOTH;
static bool opt_keep_on = true;

// How much of the page the strip along the bottom takes, plus the gap that
// keeps the last line off it. Not a constant: the reader chooses what is on the
// strip, and a strip with nothing on it reserves no room.
static int32_t bar_space(void) { return ebookbar_height() + 6; }

static void show_page(void);
static void menu_open(void);
static void update_status(void);
static void ribbon_update(void);
static void position_save(void);
static bool load_chapter(uint32_t spine, uint32_t block, uint32_t offset);
static bool load_chapter_dir(uint32_t spine, uint32_t block, uint32_t offset, int direction);
static bool load_chapter_at_end(uint32_t spine);
static void present(int direction);

// ---------------------------------------------------------------------------
// the look
// ---------------------------------------------------------------------------

static lv_color_t paper_colour(void) {
	switch (opt_theme) {
	case THEME_SEPIA:
		return lv_color_hex(0xF3E9D2);
	case THEME_DARK:
		return lv_color_hex(0x14140F);
	case THEME_LIGHT:
	default:
		return lv_color_hex(0xFBFBF8);
	}
}

static lv_color_t ink_colour(void) {
	switch (opt_theme) {
	case THEME_SEPIA:
		return lv_color_hex(0x40352A);
	case THEME_DARK:
		return lv_color_hex(0xC8C6BE);
	case THEME_LIGHT:
	default:
		return lv_color_hex(0x1A1A18);
	}
}

static void apply_colours(void) {
	if (!ebookreader_screen) {
		return;
	}
	lv_obj_set_style_bg_color(ebookreader_screen, paper_colour(), 0);
	lv_obj_set_style_bg_opa(ebookreader_screen, LV_OPA_COVER, 0);
	update_status();
}

// ---------------------------------------------------------------------------
// where the reading was left
// ---------------------------------------------------------------------------

// A book is remembered by its path, and the path is turned into a key short
// enough to be a config key. Two books with the same hash would share a
// position, which costs a page of scrolling once in several billion books.
static void position_key(const char *path, char *out, size_t size) {
	uint64_t h = 1469598103934665603ull;
	for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
		h ^= *p;
		h *= 1099511628211ull;
	}
	snprintf(out, size, "pos_%08x%08x", (unsigned)(h >> 32), (unsigned)(h & 0xFFFFFFFFu));
}

static void position_save(void) {
	if (!book) {
		return;
	}
	char key[32], value[64];
	position_key(ebook_path(book), key, sizeof(key));
	snprintf(value, sizeof(value), "%u:%u:%u", ebook_chapter_index(book), page_block, page_offset);
	config_store_set(config_ebook_store(), "ebook", key, value);
	config_store_save(config_ebook_store());
}

bool ebookreader_saved_place(const char *path, uint32_t *spine) {
	char key[32];
	position_key(path, key, sizeof(key));
	const char *value = config_store_get(config_ebook_store(), "ebook", key, "");
	unsigned a = 0;
	if (!value || sscanf(value, "%u:", &a) != 1) {
		return false;
	}
	*spine = a;
	return true;
}

static void position_load(const char *path, uint32_t *spine, uint32_t *block, uint32_t *offset) {
	*spine = *block = *offset = 0;
	char key[32];
	position_key(path, key, sizeof(key));
	const char *value = config_store_get(config_ebook_store(), "ebook", key, "");
	if (value && value[0]) {
		unsigned a = 0, b = 0, c = 0;
		if (sscanf(value, "%u:%u:%u", &a, &b, &c) == 3) {
			*spine = a;
			*block = b;
			*offset = c;
		}
	}
}

// ---------------------------------------------------------------------------
// laying a page out
// ---------------------------------------------------------------------------

// A heading is bold and centred, and the same size as the text around it.
//
// Not because that is prettier but because a FreeType face carries its size:
// six heading levels at their own sizes would be six more faces open at once,
// each with its own glyph cache, and the whole point of loading the faces from
// the card is that the reader holds as few of them as it can. Weight and
// centring carry the heading well enough at 480 px.

// The air a block asks for above and below itself. Two functions rather than
// two numbers written twice, because build_block() styles with them and
// render_page() measures with them: if the two drift apart, a page overflows by
// exactly the difference.
static int32_t block_margin_top(const ebook_block_t *b) {
	if (b->type == EBOOK_BLOCK_RULE || b->type == EBOOK_BLOCK_HEADING || b->type == EBOOK_BLOCK_IMAGE) {
		return opt_size / 2;
	}
	return 0;
}

static int32_t block_margin_bottom(const ebook_block_t *b) {
	if (b->type == EBOOK_BLOCK_RULE || b->type == EBOOK_BLOCK_IMAGE) {
		return opt_size / 2;
	}
	// A whole line under a heading, two thirds of one between paragraphs: with
	// only a third they read as one wall of text, with a whole one a page holds
	// noticeably less.
	// The gap between paragraphs is the reader's to change (R1 fork 1.5.8): none
	// of it, this, or twice this.
	return b->type == EBOOK_BLOCK_HEADING ? opt_size : opt_size * 2 / 3 * opt_para;
}

// ---------------------------------------------------------------------------
// pictures
//
// A picture is its own block, so pagination can measure it like any other and a
// page can be the picture alone when that is all that fits.
//
// Decoded straight to the size it is drawn at, which is the same thing the shelf
// does with covers: a 2000 px illustration never exists at 2000 px anywhere in
// this process. What is decoded belongs to the LVGL object that shows it and
// goes when that object does -- hooked to LV_EVENT_DELETE rather than tracked in
// a list here, because the objects of a page are deleted by lv_obj_clean() in
// four different places and a list would have to be right in all of them.
// ---------------------------------------------------------------------------

// How tall a picture is allowed to be, as a fraction of the page. A picture
// taller than the page cannot be paginated around: it would be a page that
// shows nothing but a clipped picture with no way to see the rest of it.
#define IMAGE_MAX_HEIGHT_NUM 3
#define IMAGE_MAX_HEIGHT_DEN 4

static void image_deleted_cb(lv_event_t *e) {
	cover_image_t *img = lv_event_get_user_data(e);
	if (img) {
		cover_free(img);
		free(img);
	}
}

// Builds the picture named by `b`, or NULL when the book does not have it or it
// is not a format the decoder knows.
static lv_obj_t *build_image(lv_obj_t *parent, const ebook_block_t *b, int width) {
	if (!b->span_count) {
		return NULL;
	}
	const ebook_span_t *sp = ebook_span(book, b->first_span);
	const char *pool = ebook_chapter_text(book);

	char path[512];
	uint32_t len = sp->length < sizeof(path) - 1 ? sp->length : (uint32_t)sizeof(path) - 1;
	memcpy(path, pool + sp->offset, len);
	path[len] = '\0';

	uint32_t size = 0;
	void *bytes = ebook_load_image(book, path, &size);
	if (!bytes || !size) {
		free(bytes);
		return NULL;
	}

	cover_image_t *img = calloc(1, sizeof(*img));
	if (!img) {
		free(bytes);
		return NULL;
	}
	int box_h = (int)g_cfg->screen_height * IMAGE_MAX_HEIGHT_NUM / IMAGE_MAX_HEIGHT_DEN;
	// CONTAIN and not COVER: an illustration cropped to fill a box is an
	// illustration with its edges cut off, which for a diagram or a map is the
	// part that mattered.
	bool ok = cover_load_image_memory(bytes, size, width, box_h, COVER_FIT_CONTAIN, img);
	free(bytes);
	if (!ok) {
		free(img);
		return NULL;
	}

	lv_obj_t *obj = lv_image_create(parent);
	lv_image_set_src(obj, &img->dsc);
	lv_obj_set_clickable(obj, false);
	lv_obj_set_style_margin_top(obj, block_margin_top(b), 0);
	lv_obj_set_style_margin_bottom(obj, block_margin_bottom(b), 0);
	lv_obj_add_event_cb(obj, image_deleted_cb, LV_EVENT_DELETE, img);
	return obj;
}

// A copy of `len` bytes with an end to it. The caller frees it.
static char *text_copy(const char *src, size_t len) {
	char *copy = malloc(len + 1u);
	if (copy) {
		memcpy(copy, src, len);
		copy[len] = '\0';
	}
	return copy;
}

static uint32_t block_chars(const ebook_block_t *b);

// The same paragraph with both edges straight, or NULL when it cannot be set
// that way and is left to build_block().
static lv_obj_t *build_justified(lv_obj_t *parent, const ebook_block_t *b, uint32_t from, uint32_t chars, int width) {
	if (!b->span_count) {
		return NULL;
	}
	justify_run_t *runs = malloc(b->span_count * sizeof(*runs));
	if (!runs) {
		return NULL;
	}
	const char *pool = ebook_chapter_text(book);
	uint32_t seen = 0, taken = 0, count = 0;
	bool can = true;
	for (uint32_t s = 0; s < b->span_count && taken < chars && can; s++) {
		const ebook_span_t *sp = ebook_span(book, b->first_span + s);
		uint32_t start = from > seen ? from - seen : 0;
		seen += sp->length;
		if (start >= sp->length) {
			continue;
		}
		uint32_t len = sp->length - start;
		if (len > chars - taken) {
			len = chars - taken;
		}
		taken += len;
		runs[count].text = pool + sp->offset + start;
		runs[count].length = len;
		runs[count].font = ebookfonts_face((sp->style & EBOOK_STYLE_BOLD) != 0,
										   (sp->style & EBOOK_STYLE_ITALIC) || b->type == EBOOK_BLOCK_QUOTE);
		can = justify_can(runs[count].text, len);
		count++;
	}
	bool ends = from + taken >= block_chars(b);
	lv_obj_t *obj = can ? justify_create(parent, runs, count, width, opt_line, ink_colour(), ends) : NULL;
	free(runs);
	return obj;
}

// Builds one block as a spangroup inside `parent`, with `chars` characters of
// its text starting at `from` (UINT32_MAX for all of it). Returns the object,
// or NULL when there was nothing to draw.
static lv_obj_t *build_block(lv_obj_t *parent, const ebook_block_t *b, uint32_t from, uint32_t chars, int width) {
	if (b->type == EBOOK_BLOCK_RULE) {
		lv_obj_t *rule = lv_obj_create(parent);
		lv_obj_remove_style_all(rule);
		lv_obj_set_size(rule, width / 3, 2);
		lv_obj_set_style_bg_color(rule, ink_colour(), 0);
		lv_obj_set_style_bg_opa(rule, LV_OPA_30, 0);
		lv_obj_set_clickable(rule, false);
		lv_obj_set_style_margin_top(rule, block_margin_top(b), 0);
		lv_obj_set_style_margin_bottom(rule, block_margin_bottom(b), 0);
		return rule;
	}

	if (b->type == EBOOK_BLOCK_IMAGE) {
		// The picture ignores `from` and `chars`: it is all there or it is on
		// the next page, and chars_that_fit() never asks it to be cut because
		// lay_out_rows() gives an image block its own branch.
		return build_image(parent, b, width);
	}

	bool as_set = b->type != EBOOK_BLOCK_HEADING && b->align == EBOOK_ALIGN_DEFAULT && !ebook_is_japanese(book);
	if (as_set && opt_align == ALIGN_JUSTIFY) {
		lv_obj_t *para = build_justified(parent, b, from, chars, width - b->indent * opt_size);
		if (para) {
			lv_obj_set_style_margin_left(para, b->indent * opt_size, 0);
			lv_obj_set_style_margin_top(para, block_margin_top(b), 0);
			lv_obj_set_style_margin_bottom(para, block_margin_bottom(b), 0);
			return para;
		}
	}

	lv_obj_t *group = lv_spangroup_create(parent);
	// A spangroup is clickable like any other object, and a page is nothing but
	// spangroups: left that way they take every press themselves and the page
	// underneath -- which is what turns -- never hears a tap at all.
	lv_obj_set_clickable(group, false);
	// A fixed width and the height of the content: the lines wrap at the width.
	lv_spangroup_set_overflow(group, LV_SPAN_OVERFLOW_CLIP);
	lv_obj_set_size(group, width - b->indent * opt_size, LV_SIZE_CONTENT);
	lv_obj_set_style_margin_left(group, b->indent * opt_size, 0);
	lv_obj_set_style_text_line_space(group, opt_line, 0);
	lv_obj_set_style_margin_top(group, block_margin_top(b), 0);
	lv_obj_set_style_margin_bottom(group, block_margin_bottom(b), 0);
	// A heading is centred because that is what a heading looks like; anything
	// else is centred only if the book's stylesheet says so.
	if (b->type == EBOOK_BLOCK_HEADING || b->align == EBOOK_ALIGN_CENTRE ||
		(as_set && opt_align == ALIGN_CENTRE)) {
		lv_obj_set_style_text_align(group, LV_TEXT_ALIGN_CENTER, 0);
	} else if (b->align == EBOOK_ALIGN_RIGHT || (as_set && opt_align == ALIGN_RIGHT)) {
		lv_obj_set_style_text_align(group, LV_TEXT_ALIGN_RIGHT, 0);
	}

	const char *pool = ebook_chapter_text(book);
	uint32_t seen = 0;	 // characters of this block already passed
	uint32_t taken = 0;	 // characters put into the group
	bool any = false;

	for (uint32_t s = 0; s < b->span_count && taken < chars; s++) {
		const ebook_span_t *sp = ebook_span(book, b->first_span + s);
		uint32_t start = 0;
		uint32_t len = sp->length;

		// Skip the part of the block that belongs to the previous page.
		if (seen + len <= from) {
			seen += len;
			continue;
		}
		if (seen < from) {
			start = from - seen;
			len -= start;
		}
		seen += sp->length;
		if (taken + len > chars) {
			len = chars - taken;
		}
		if (!len) {
			continue;
		}
		taken += len;

		lv_span_t *span = lv_spangroup_new_span(group);
		// A copy, because lv_span_set_text_static would point into the chapter
		// arena -- which is unmapped at the next chapter, while this object may
		// still be on screen for a frame.
		char *piece = text_copy(pool + sp->offset + start, len);
		if (!piece) {
			break;
		}
		lv_span_set_text(span, piece);
		free(piece);

		bool bold = (sp->style & EBOOK_STYLE_BOLD) || b->type == EBOOK_BLOCK_HEADING;
		bool italic = (sp->style & EBOOK_STYLE_ITALIC) || b->type == EBOOK_BLOCK_QUOTE;
		lv_style_t *style = lv_span_get_style(span);
		lv_style_set_text_font(style, ebookfonts_face(bold, italic));
		lv_style_set_text_color(style, ink_colour());
		any = true;
	}

	if (!any) {
		lv_obj_delete(group);
		return NULL;
	}
	lv_spangroup_refresh(group);
	return group;
}

static uint32_t block_chars(const ebook_block_t *b) {
	uint32_t total = 0;
	for (uint32_t s = 0; s < b->span_count; s++) {
		total += ebook_span(book, b->first_span + s)->length;
	}
	return total;
}

// How tall `group` wants to be. lv_spangroup answers this without drawing,
// which is the whole reason the page can be measured before it is shown.
static int32_t group_height(lv_obj_t *group, int width) {
	if (lv_obj_check_type(group, &lv_spangroup_class)) {
		return lv_spangroup_get_expand_height(group, width);
	}
	if (lv_obj_check_type(group, &lv_image_class)) {
		// Asked of the decoded picture rather than of the object: an image is
		// LV_SIZE_CONTENT and its height is not resolved until a layout pass,
		// which has not happened yet when a page is being measured.
		const lv_image_dsc_t *dsc = lv_image_get_src(group);
		return dsc ? (int32_t)dsc->header.h : 0;
	}
	if (justify_is(group)) {
		return justify_height(group);
	}
	return lv_obj_get_height(group);
}

// The last word of `b` that still fits in `room`, as a character count.
// Measured by halving, so a paragraph of two thousand characters costs eleven
// measurements rather than two thousand.
static uint32_t chars_that_fit(lv_obj_t *parent, const ebook_block_t *b, uint32_t from, uint32_t available,
							   int width, int32_t room) {
	uint32_t low = 0, high = available;
	while (low < high) {
		uint32_t mid = low + (high - low + 1u) / 2u;
		lv_obj_t *probe = build_block(parent, b, from, mid, width);
		int32_t h = probe ? group_height(probe, width - b->indent * opt_size) : 0;
		if (probe) {
			lv_obj_delete(probe);
		}
		if (h <= room) {
			low = mid;
		} else {
			high = mid - 1u;
		}
	}

	// Back up to a word boundary so a page never ends mid-word.
	if (low > 0 && low < available) {
		const char *pool = ebook_chapter_text(book);
		uint32_t seen = 0;
		uint32_t cut = low;
		for (uint32_t s = 0; s < b->span_count && cut > 0; s++) {
			const ebook_span_t *sp = ebook_span(book, b->first_span + s);
			if (seen + sp->length <= from + low) {
				seen += sp->length;
				continue;
			}
			// The character at the cut, inside this span. A line may also end
			// after any kana or kanji, which have no spaces between them -- and
			// never inside a character's bytes.
			uint32_t within = from + low - seen;
			const unsigned char *t = (const unsigned char *)pool + sp->offset;
			for (uint32_t k = within; k > 0; k--) {
				if (t[k - 1] == ' ' || t[k - 1] == '\n') {
					return low - (within - k);
				}
				if (k < sp->length && (t[k] & 0xC0u) == 0x80u) {
					continue; // inside a character
				}
				uint32_t lead = k - 1;
				while (lead > 0 && (t[lead] & 0xC0u) == 0x80u) {
					lead--;
				}
				if (t[lead] >= 0xE3u) {
					return low - (within - k); // after a CJK character
				}
			}
			// No place to break: at least not inside a character.
			while (within > 0 && within < sp->length && (t[within] & 0xC0u) == 0x80u) {
				within--;
				low--;
			}
			break;
		}
	}
	return low;
}

// Fills `box` with as much of the chapter as fits, starting at `block`/`offset`.
// Writes where the page after it begins into `end_block`/`end_offset`, and sets
// `*ended` when the chapter ran out.
//
// Parameterised rather than working on page_box directly because the slide lays
// the arriving page out in the other box while this one is still being read.
static void lay_out_rows(lv_obj_t *box, uint32_t block, uint32_t offset, uint32_t *end_block, uint32_t *end_offset,
						 bool *ended) {
	lv_obj_clean(box);

	int width = (int)g_cfg->screen_width - 2 * opt_margin;
	int32_t budget = (int32_t)g_cfg->screen_height - 2 * opt_margin - bar_space();
	int32_t used = 0;

	while (block < ebook_block_count(book)) {
		const ebook_block_t *b = ebook_block(book, block);
		uint32_t available = block_chars(b);
		if (offset > available) {
			offset = 0;
		}
		uint32_t remaining = available - offset;

		lv_obj_t *whole = build_block(box, b, offset, remaining ? remaining : 1u, width);
		int32_t h =
			whole ? group_height(whole, width - b->indent * opt_size) + block_margin_top(b) + block_margin_bottom(b)
				  : 0;

		if (b->type == EBOOK_BLOCK_IMAGE) {
			// A picture is all on the page or all on the next one: there is no
			// cutting it at a word, and chars_that_fit() below would be
			// measuring the length of a file path.
			if (!whole) {
				block++; // one the book names but does not have
				offset = 0;
				continue;
			}
			if (used + h <= budget) {
				used += h;
				block++;
				offset = 0;
				continue;
			}
			lv_obj_delete(whole);
			if (used > 0) {
				break; // whole, on the next page
			}
			// An empty page and it still does not fit, which means a picture
			// taller than three quarters of the screen on a page with the
			// margins of this one. Shown anyway and clipped: a page with
			// nothing on it cannot be turned past.
			build_block(box, b, 0, UINT32_MAX, width);
			block++;
			offset = 0;
			break;
		}

		if (whole && used + h <= budget) {
			used += h;
			block++;
			offset = 0;
			continue;
		}

		// It does not fit whole. Either cut it, or -- if this page has nothing
		// on it yet and not even one line fits -- put it on anyway, because a
		// page that shows nothing cannot be turned past.
		if (whole) {
			lv_obj_delete(whole);
		}
		// The bottom margin is not reserved for a block that is being cut: it
		// falls below the last line drawn, where clipping it costs nothing and
		// reserving it would throw away a line of text.
		int32_t room = budget - used - block_margin_top(b);
		uint32_t fits = remaining ? chars_that_fit(box, b, offset, remaining, width, room) : 0;
		if (fits == 0) {
			if (used > 0) {
				break; // it goes on the next page whole
			}
			fits = remaining; // nothing fits anywhere: show it and let it clip
		}
		lv_obj_t *part = build_block(box, b, offset, fits, width);
		(void)part;
		offset += fits;
		// The cut swallowed what was left of the block. Without this the next
		// page would start where this one ended, with nothing after it to draw,
		// and every further turn would show the same empty page.
		if (offset >= available) {
			block++;
			offset = 0;
		}
		break;
	}

	*end_block = block;
	*end_offset = offset;
	*ended = block >= ebook_block_count(book);
}


// ---------------------------------------------------------------------------
// Vertical pages
//
// A Japanese book whose spine runs right to left (ebook_is_vertical) is set the
// way it was printed: in columns read top to bottom, the first column on the
// right, and the pages turned towards the left.
//
// LVGL lays text out in lines only, so a vertical page is one object that
// draws its letters itself, one lv_draw_letter() each, at places worked out
// here. A letter sits upright in a square cell one em tall; what is drawn on
// its side or moved in its cell follows what the font's own vertical forms do:
//
//   - Latin letters, digits and the dashes and dots that run along a line
//     (ー, …, ―, 〜) are turned a quarter clockwise;
//   - brackets use their vertical presentation forms (U+FE35 and on) when the
//     face has them, and are turned when it does not;
//   - 、。，． move to the top right of their cell, small kana a little up and
//     to the right.
//
// The position is the same block and byte offset the horizontal pages keep,
// so bookmarks, the strip and the saved place work unchanged. Offsets always
// fall on the start of a character.
// ---------------------------------------------------------------------------

// The book open is set in vertical columns.
static bool tategaki;

// The way pages are turned, as the reader asked, except that a vertical book
// is never one scrolling list: the columns run sideways.
static turn_mode_t turn_mode(void) { return tategaki && opt_turn == TURN_VERTICAL ? TURN_INSTANT : opt_turn; }

typedef struct {
	int16_t x, y;	  // the middle of the letter's baseline, from the page's top left corner
	int16_t rotation; // 0, or 900 for a letter on its side
	uint8_t bold;
	uint32_t cp;
} vglyph_t;

typedef struct {
	vglyph_t *glyphs;
	int count;
	int capacity;
} vpage_t;

static bool vpage_add(vpage_t *page, int32_t x, int32_t y, int16_t rotation, bool bold, uint32_t cp) {
	if (page->count == page->capacity) {
		int grown = page->capacity ? page->capacity * 2 : 512;
		vglyph_t *more = realloc(page->glyphs, (size_t)grown * sizeof(*more));
		if (!more) {
			return false;
		}
		page->glyphs = more;
		page->capacity = grown;
	}
	vglyph_t *g = &page->glyphs[page->count++];
	g->x = (int16_t)x;
	g->y = (int16_t)y;
	g->rotation = rotation;
	g->bold = bold ? 1 : 0;
	g->cp = cp;
	return true;
}

static void vpage_draw_cb(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_current_target(e);
	vpage_t *page = lv_event_get_user_data(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	if (!page || !layer) {
		return;
	}
	lv_area_t area;
	lv_obj_get_coords(obj, &area);
	lv_color_t ink = ink_colour();
	for (int i = 0; i < page->count; i++) {
		const vglyph_t *g = &page->glyphs[i];
		lv_draw_letter_dsc_t dsc;
		lv_draw_letter_dsc_init(&dsc);
		dsc.font = ebookfonts_face(g->bold != 0, false);
		dsc.color = ink;
		dsc.unicode = g->cp;
		dsc.rotation = g->rotation;
		lv_point_t at = {area.x1 + g->x, area.y1 + g->y};
		lv_draw_letter(layer, &dsc, &at);
	}
}

static void vpage_deleted_cb(lv_event_t *e) {
	vpage_t *page = lv_event_get_user_data(e);
	if (page) {
		free(page->glyphs);
		free(page);
	}
}

// One UTF-8 character of `text` (`len` bytes) at `*at`, which is moved past it.
// A broken sequence reads as one byte, so the walk always moves forward.
static uint32_t utf8_take(const char *text, uint32_t len, uint32_t *at) {
	const unsigned char *s = (const unsigned char *)text + *at;
	uint32_t left = len - *at;
	uint32_t cp = s[0];
	uint32_t n = 1;
	if (cp >= 0xF0 && left >= 4) {
		cp = ((cp & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
		n = 4;
	} else if (cp >= 0xE0 && left >= 3) {
		cp = ((cp & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
		n = 3;
	} else if (cp >= 0xC0 && left >= 2) {
		cp = ((cp & 0x1Fu) << 6) | (s[1] & 0x3Fu);
		n = 2;
	}
	*at += n;
	return cp;
}

// The presentation form a bracket takes in a column, or 0.
static uint32_t vertical_form(uint32_t cp) {
	switch (cp) {
	case 0x300C: // 「
		return 0xFE41;
	case 0x300D: // 」
		return 0xFE42;
	case 0x300E: // 『
		return 0xFE43;
	case 0x300F: // 』
		return 0xFE44;
	case 0xFF08: // （
		return 0xFE35;
	case 0xFF09: // ）
		return 0xFE36;
	case 0xFF5B: // ｛
		return 0xFE37;
	case 0xFF5D: // ｝
		return 0xFE38;
	case 0x3014: // 〔
		return 0xFE39;
	case 0x3015: // 〕
		return 0xFE3A;
	case 0x3010: // 【
		return 0xFE3B;
	case 0x3011: // 】
		return 0xFE3C;
	case 0x300A: // 《
		return 0xFE3D;
	case 0x300B: // 》
		return 0xFE3E;
	case 0x3008: // 〈
		return 0xFE3F;
	case 0x3009: // 〉
		return 0xFE40;
	case 0xFF3B: // ［
		return 0xFE47;
	case 0xFF3D: // ］
		return 0xFE48;
	default:
		return 0;
	}
}

// Drawn on its side: Western text, and the marks that run along a line.
static bool turns_sideways(uint32_t cp) {
	if (cp < 0x2000) {
		return true; // Latin, Greek, Cyrillic, digits, ASCII punctuation
	}
	switch (cp) {
	case 0x2010: // the dashes
	case 0x2011:
	case 0x2012:
	case 0x2013:
	case 0x2014:
	case 0x2015:
	case 0x2025: // ‥
	case 0x2026: // …
	case 0x2E3A: // two- and three-em dash
	case 0x2E3B:
	case 0x301C: // 〜
	case 0x3030: // 〰
	case 0x30FC: // ー
	case 0xFF0D: // －
	case 0xFF1A: // ：
	case 0xFF1B: // ；
	case 0xFF1C: // ＜
	case 0xFF1D: // ＝
	case 0xFF1E: // ＞
	case 0xFF3F: // ＿
	case 0xFF5E: // ～
		return true;
	default:
		return false;
	}
}

// Moved to the top right of the cell, in thousandths of an em, from where the
// horizontal glyph sits. The offsets are Rodin's own vertical forms.
static bool corner_shift(uint32_t cp, int *dx, int *dy) {
	switch (cp) {
	case 0x3001: // 、
	case 0x3002: // 。
		*dx = 650;
		*dy = -680;
		return true;
	case 0xFF0C: // ，
	case 0xFF0E: // ．
		*dx = 760;
		*dy = -690;
		return true;
	case 0x3041: // the small kana
	case 0x3043:
	case 0x3045:
	case 0x3047:
	case 0x3049:
	case 0x3063:
	case 0x3083:
	case 0x3085:
	case 0x3087:
	case 0x308E:
	case 0x3095:
	case 0x3096:
	case 0x30A1:
	case 0x30A3:
	case 0x30A5:
	case 0x30A7:
	case 0x30A9:
	case 0x30C3:
	case 0x30E3:
	case 0x30E5:
	case 0x30E7:
	case 0x30EE:
	case 0x30F5:
	case 0x30F6:
		*dx = 70;
		*dy = -70;
		return true;
	default:
		return false;
	}
}

// Allowed to hang below the last cell of a column rather than start the next
// one: a column never begins with these.
static bool hangs(uint32_t cp) {
	return cp == 0x3001 || cp == 0x3002 || cp == 0xFF0C || cp == 0xFF0E || cp == 0x300D || cp == 0x300F ||
		   cp == 0xFF09;
}

// Never the last letter of a column: an opening bracket goes with what it opens.
static bool opens(uint32_t cp) {
	return cp == 0x300C || cp == 0x300E || cp == 0xFF08 || cp == 0x3010 || cp == 0x3008 || cp == 0x300A ||
		   cp == 0x3014 || cp == 0xFF3B || cp == 0xFF5B;
}

// The space between two columns: half an em plus the line spacing setting.
static int32_t column_pitch(int32_t em) { return em + em / 2 + opt_line; }

// Where a letter goes in its cell, whose top is `y` on the column centred on
// `centre_x`: the point lv_draw_letter() is given -- the middle of the
// letter's baseline, which is also what it turns a letter about -- and how far
// down the column the letter takes.
static void place_letter(const lv_font_t *font, uint32_t cp, int32_t em, int32_t centre_x, int32_t y, bool sideways,
						 int32_t *x_out, int32_t *y_out, int32_t *advance) {
	lv_font_glyph_dsc_t g;
	memset(&g, 0, sizeof(g));
	lv_font_get_glyph_dsc(font, &g, cp, 0);

	if (sideways) {
		// Turned a quarter clockwise, the letter runs down the column as long
		// as it was wide, and the middle of its em box -- 0.38 em above the
		// baseline, the em box spanning 0.12 below to 0.88 above -- comes to
		// the column's centre line.
		int32_t adv = g.adv_w > 0 ? (int32_t)g.adv_w : em / 2;
		*x_out = centre_x - em * 38 / 100;
		*y_out = y + adv / 2;
		*advance = adv;
		return;
	}

	int dx = 0, dy = 0;
	corner_shift(cp, &dx, &dy);
	*x_out = centre_x + em * dx / 1000;
	*y_out = y + em * 88 / 100 + em * dy / 1000;
	*advance = em;
}

static void lay_out_columns(lv_obj_t *box, uint32_t block, uint32_t offset, uint32_t *end_block, uint32_t *end_offset,
							bool *ended) {
	lv_obj_clean(box);

	int32_t width = (int32_t)g_cfg->screen_width - 2 * opt_margin;
	int32_t height = (int32_t)g_cfg->screen_height - 2 * opt_margin - bar_space();
	int32_t em = ebookfonts_size();
	int32_t pitch = column_pitch(em);
	int columns = width >= em ? (int)((width - em) / pitch) + 1 : 1;

	vpage_t *page = calloc(1, sizeof(*page));
	lv_obj_t *obj = page ? lv_obj_create(box) : NULL;
	if (obj) {
		lv_obj_remove_style_all(obj);
		lv_obj_set_size(obj, width, height);
		lv_obj_set_clickable(obj, false);
		lv_obj_add_event_cb(obj, vpage_draw_cb, LV_EVENT_DRAW_MAIN, page);
		lv_obj_add_event_cb(obj, vpage_deleted_cb, LV_EVENT_DELETE, page);
	} else {
		free(page);
		page = NULL;
	}

	const char *pool = ebook_chapter_text(book);
	uint32_t count = ebook_block_count(book);
	uint32_t start_block = block, start_offset = offset;
	int col = 0;
	int32_t y = 0;
	bool col_used = false;
	bool page_used = false;
	bool full = false;

	while (block < count && !full) {
		const ebook_block_t *b = ebook_block(book, block);

		if (b->type == EBOOK_BLOCK_IMAGE) {
			// A picture is a page of its own.
			if (page_used) {
				break;
			}
			if (obj) {
				lv_obj_delete(obj); // frees `page` too
				obj = NULL;
				page = NULL;
			}
			build_image(box, b, (int)width);
			block++;
			offset = 0;
			page_used = true;
			break;
		}
		if (b->type == EBOOK_BLOCK_RULE) {
			block++;
			offset = 0;
			continue;
		}

		// Every block begins a column of its own; a heading sits one em lower.
		int32_t top = b->indent * em + (b->type == EBOOK_BLOCK_HEADING ? em : 0);
		if (col_used) {
			col++;
			col_used = false;
		}
		if (col >= columns) {
			break;
		}
		y = top;

		uint32_t seen = 0;
		bool cut = false;
		for (uint32_t s = 0; s < b->span_count && !cut; s++) {
			const ebook_span_t *sp = ebook_span(book, b->first_span + s);
			const char *text = pool + sp->offset;
			if (seen + sp->length <= offset) {
				seen += sp->length;
				continue;
			}
			uint32_t at = offset > seen ? offset - seen : 0;
			bool bold = (sp->style & EBOOK_STYLE_BOLD) || b->type == EBOOK_BLOCK_HEADING;
			const lv_font_t *font = ebookfonts_face(bold, false);

			while (at < sp->length) {
				uint32_t here = seen + at; // where this letter starts in the block
				uint32_t cp = utf8_take(text, sp->length, &at);

				if (cp == '\n') {
					col++;
					y = top;
					col_used = false;
					if (col >= columns) {
						*end_block = block;
						*end_offset = seen + at;
						full = cut = true;
						break;
					}
					continue;
				}
				if ((cp == ' ' || cp == '\t' || cp == '\r') && !col_used) {
					continue; // no blank at the head of a column
				}

				bool sideways = false;
				uint32_t drawn = cp;
				uint32_t form = vertical_form(cp);
				if (form) {
					lv_font_glyph_dsc_t probe;
					if (lv_font_get_glyph_dsc(font, &probe, form, 0) && probe.adv_w > 0) {
						drawn = form;
					} else {
						sideways = true;
					}
				} else {
					sideways = turns_sideways(cp);
				}

				int32_t centre_x = width - em / 2 - col * pitch;
				int32_t gx = 0, gy = 0, adv = 0;
				place_letter(font, drawn, em, centre_x, y, sideways, &gx, &gy, &adv);

				bool overflows = y + adv > height;
				bool lonely_opener = opens(cp) && col_used && y + adv + em > height;
				if ((overflows && !(hangs(cp) && col_used)) || lonely_opener) {
					col++;
					col_used = false;
					y = b->indent * em;
					if (col >= columns) {
						*end_block = block;
						*end_offset = here;
						full = cut = true;
						break;
					}
					centre_x = width - em / 2 - col * pitch;
					place_letter(font, drawn, em, centre_x, y, sideways, &gx, &gy, &adv);
				}

				if (page) {
					vpage_add(page, gx, gy, sideways ? 900 : 0, bold, drawn);
				}
				y += adv;
				col_used = true;
				page_used = true;
			}
			seen += sp->length;
		}
		if (cut) {
			break;
		}
		block++;
		offset = 0;
	}

	if (!full) {
		*end_block = block;
		*end_offset = 0;
	}
	// A page must move the reading on, or the next turn shows it again.
	if (*end_block == start_block && *end_offset == start_offset && start_block < count) {
		*end_block = start_block + 1;
		*end_offset = 0;
	}
	*ended = *end_block >= count;
}

// The page layout for the book open: lines across, or columns down.
static void lay_out(lv_obj_t *box, uint32_t block, uint32_t offset, uint32_t *end_block, uint32_t *end_offset,
					bool *ended) {
	if (tategaki) {
		lay_out_columns(box, block, offset, end_block, end_offset, ended);
	} else {
		lay_out_rows(box, block, offset, end_block, end_offset, ended);
	}
}

// ---------------------------------------------------------------------------
// Counting the chapter's pages
//
// Where a page begins depends on the font, the spacing and the margins, so the
// only way to know which page of the chapter the reader is on, after arriving
// somewhere without turning the pages to get there, is to lay the chapter out
// from its beginning. That is one layout of every page before this one and
// after it, and near the end of a long chapter it is hundreds: done in one go
// it held the screen for seconds after every change of the text size and every
// chapter picked from the list.
//
// So it is done a page at a time, from a timer, in a box of its own off the
// screen, while the page is already there to be read. The number on the strip
// appears when the count is done. The walk also records where every page
// begins, which is what turning back needs after such an arrival: without it
// the first page back from the middle of a chapter was the end of the chapter
// before.
// ---------------------------------------------------------------------------

// How long one tick of the count may take. A page is often more than this on
// the device, so in practice one page per tick, and a tap waits at most one.
#define COUNT_SLICE_MS 8

static lv_obj_t *count_box;
static lv_timer_t *count_timer;

static struct {
	uint32_t block, offset;
} walk_starts[PAGE_STACK_MAX];
static int walk_pages;				  // pages laid out so far, which is also the starts recorded
static uint32_t walk_block, walk_offset; // where the next one begins
static bool walk_done;				  // the chapter ran out, or the record is full
static bool walk_wanted;			  // the strip is waiting for the number

// -1, 0, 1 as `a` is before, at or after `b`.
static int position_cmp(uint32_t a_block, uint32_t a_offset, uint32_t b_block, uint32_t b_offset) {
	if (a_block != b_block) {
		return a_block < b_block ? -1 : 1;
	}
	return a_offset < b_offset ? -1 : (a_offset > b_offset ? 1 : 0);
}

// Forgets the count. Called whenever what it counted stops being true: another
// chapter, another size, other margins.
static void walk_reset(void) {
	walk_pages = 0;
	walk_block = walk_offset = 0;
	walk_done = false;
	walk_wanted = false;
	if (count_timer) {
		lv_timer_pause(count_timer);
	}
	if (count_box) {
		lv_obj_clean(count_box);
	}
}

// Lays out one more page and records where it began.
static void walk_page(void) {
	if (walk_done) {
		return;
	}
	if (walk_pages >= PAGE_STACK_MAX) {
		walk_done = true;
		return;
	}
	walk_starts[walk_pages].block = walk_block;
	walk_starts[walk_pages].offset = walk_offset;
	walk_pages++;

	uint32_t end_block = 0, end_offset = 0;
	bool ended = false;
	lay_out(count_box, walk_block, walk_offset, &end_block, &end_offset, &ended);
	walk_block = end_block;
	walk_offset = end_offset;
	if (ended) {
		walk_done = true;
	}
}

// How many recorded pages begin before the position (`inclusive`: at or
// before it).
static int walk_starts_before(uint32_t block, uint32_t offset, bool inclusive) {
	int n = 0;
	while (n < walk_pages) {
		int cmp = position_cmp(walk_starts[n].block, walk_starts[n].offset, block, offset);
		if (cmp > 0 || (cmp == 0 && !inclusive)) {
			break;
		}
		n++;
	}
	return n;
}

// Puts the pages the walk found before the first entry of the trail -- or
// before the page on screen, when the trail is empty -- in front of the trail,
// so turning back from where the reader arrived goes through them.
static void walk_fill_trail(void) {
	uint32_t block = page_stack_depth > 0 ? page_stack[0].block : page_block;
	uint32_t offset = page_stack_depth > 0 ? page_stack[0].offset : page_offset;
	int before = walk_starts_before(block, offset, false);
	if (before <= 0) {
		return;
	}
	if (before + page_stack_depth > PAGE_STACK_MAX) {
		before = PAGE_STACK_MAX - page_stack_depth;
	}
	memmove(&page_stack[before], &page_stack[0], (size_t)page_stack_depth * sizeof(page_stack[0]));
	for (int i = 0; i < before; i++) {
		page_stack[i].block = walk_starts[i].block;
		page_stack[i].offset = walk_starts[i].offset;
	}
	page_stack_depth += before;
}

static void anchor_pages_before(int pages_in_chapter);

static void count_timer_cb(lv_timer_t *timer) {
	(void)timer;
	// Not while a page slides: the tick would take its frames.
	if (!book || turning) {
		return;
	}
	uint32_t started = lv_tick_get();
	do {
		walk_page();
	} while (!walk_done && lv_tick_elaps(started) < COUNT_SLICE_MS);
	lv_obj_clean(count_box);
	if (!walk_done) {
		return;
	}

	lv_timer_pause(count_timer);
	walk_fill_trail();
	if (walk_wanted) {
		walk_wanted = false;
		page_number = walk_starts_before(page_block, page_offset, true);
		if (page_number < 1) {
			page_number = 1;
		}
		anchor_pages_before(walk_pages);
		update_status();
	}
}

// The trail behind the page on screen, when there is none: the reader arrived
// here without turning pages and now turns one back. Whatever the count has
// not reached yet is walked now, but only as far as this page.
static void walk_to_page_on_screen(void) {
	while (!walk_done && position_cmp(walk_block, walk_offset, page_block, page_offset) < 0) {
		walk_page();
	}
	lv_obj_clean(count_box);
	walk_fill_trail();
}

// How many pages of the book lie before the chapter on screen, guessed from how
// densely THIS chapter fills its pages and how many bytes the chapters before it
// hold (see ebook_chapter_weight).
//
// A guess, and the only one on the strip: counting for real would mean opening
// and laying out every earlier chapter, and the reader holds one at a time.
//
// It is made once, when the reader arrives somewhere without having read its
// way there. From then on every chapter boundary crossed moves it by the pages
// really counted, so a book read in order stays exact relative to where it was
// opened.
static void anchor_pages_before(int pages_in_chapter) {
	uint32_t chapter = ebook_chapter_index(book);
	uint64_t before = ebook_weight_before(book, chapter);
	uint32_t mine = ebook_chapter_weight(book, chapter);
	pages_before = (mine && pages_in_chapter > 0) ? (int)(before * (uint64_t)pages_in_chapter / mine) : 0;
}

// How far into the whole book this position is.
//
// The chapters are weighed by the size of their files rather than counted, so a
// two-page preface is worth two pages and not a whole chapter -- see
// ebook_chapter_weight(). A book whose chapters cannot be weighed falls back to
// counting them equal, which is the best that is left.
static int book_percent_now(uint32_t chapter, int chapter_percent) {
	uint64_t total = ebook_book_weight(book);
	if (total) {
		uint64_t before = ebook_weight_before(book, chapter);
		uint64_t into = (uint64_t)ebook_chapter_weight(book, chapter) * (uint64_t)chapter_percent / 100u;
		return (int)((before + into) * 100u / total);
	}
	uint32_t chapters = ebook_spine_count(book);
	return chapters ? (int)(((uint64_t)chapter * 100u + (uint64_t)chapter_percent) / chapters) : 0;
}

// The strip along the bottom. What is on it is the reader's choice; see
// ebookbar.h.
static void update_status(void) {
	if (!status_bar.root || !book) {
		return;
	}

	uint32_t blocks = ebook_block_count(book);
	uint32_t chapter = ebook_chapter_index(book);

	ebookbar_state_t state = {
		.chapter = chapter,
		.chapters = ebook_spine_count(book),
		.chapter_percent = blocks ? (int)((uint64_t)page_block * 100u / blocks) : 0,
		.page = 0,
		.ink = ink_colour(),
	};
	state.book_percent = book_percent_now(chapter, state.chapter_percent);
	// The page of the BOOK, which is what a page number means to a reader: the
	// pages before this chapter plus the page within it.
	state.page = page_number > 0 ? pages_before + page_number : 0;

	ebookbar_refresh(&status_bar, &state);
	ribbon_update();
}

// The page number goes unknown: a position restored, a bookmark followed, a
// chapter picked, the text size changed. The count starts again from the top
// of the chapter and puts the number on the strip when it is done; until then
// the strip shows none.
//
// The walk has a box of its own, so a slide that lays the arriving page out in
// the spare box while it runs takes nothing from it.
static void page_number_recount(void) {
	page_number = 0;
	pages_before = 0;
	walk_reset();
	if (!book || !ebookbar_option(EBOOKBAR_PAGE) || turn_mode() == TURN_VERTICAL) {
		return;
	}
	walk_wanted = true;
	lv_timer_resume(count_timer);
}

static void render_page(void) {
	if (!book || !page_box) {
		return;
	}
	lay_out(page_box, page_block, page_offset, &next_block, &next_offset, &at_chapter_end);
	update_status();
	apply_colours();
}

// ---------------------------------------------------------------------------
// the chapter as one scrolling list
//
// Every block at once, and LVGL scrolls it -- the opposite of the paged modes,
// where only one screenful of objects exists. The cost is roughly a kilobyte of
// LVGL objects per block, held for as long as the chapter is open.
//
// A chapter is one file inside the EPUB, so what bounds this is how the book was
// split; even a single-file book of two thousand paragraphs stays within the
// device's memory, so there is no cap here.
//
// The chapter boundary is a button and not a gesture. Scrolling past the end to
// arrive somewhere else is the kind of thing that either fires when it should
// not or refuses to fire when it should, and in a list that already scrolls
// there is nowhere left for a gesture to mean something new.
// ---------------------------------------------------------------------------

#define NOT_A_BLOCK UINT32_MAX

static void chapter_step_cb(lv_event_t *e) {
	int step = (int)(intptr_t)lv_event_get_user_data(e);
	uint32_t index = ebook_chapter_index(book);
	if (step < 0 && index > 0) {
		load_chapter(index - 1u, 0, 0);
	} else if (step > 0 && index + 1u < ebook_spine_count(book)) {
		load_chapter(index + 1u, 0, 0);
	}
}

static void chapter_button(lv_obj_t *parent, const char *tag, int step) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_width(btn, lv_pct(100));
	lv_obj_set_height(btn, 72);
	lv_obj_set_user_data(btn, (void *)(uintptr_t)NOT_A_BLOCK);
	lv_obj_set_style_bg_color(btn, ink_colour(), 0);
	lv_obj_set_style_bg_opa(btn, LV_OPA_10, 0);
	lv_obj_set_style_radius(btn, 12, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_margin_ver(btn, 10, 0);
	lv_obj_add_event_cb(btn, chapter_step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)step);

	lv_obj_t *label = lv_label_create(btn);
	lv_label_set_text(label, tr(tag));
	lv_obj_set_style_text_color(label, ink_colour(), 0);
	lv_obj_set_style_text_font(label, &font_ui_20, 0);
	lv_obj_center(label);
}

static void render_vertical(void) {
	if (!book || !page_box) {
		return;
	}
	lv_obj_clean(page_box);

	int width = (int)g_cfg->screen_width - 2 * opt_margin;
	uint32_t count = ebook_block_count(book);

	if (ebook_chapter_index(book) > 0) {
		chapter_button(page_box, "ebookreader_previous_chapter", -1);
	}
	lv_obj_t *first_wanted = NULL;
	for (uint32_t i = 0; i < count; i++) {
		lv_obj_t *obj = build_block(page_box, ebook_block(book, i), 0, UINT32_MAX, width);
		if (!obj) {
			continue;
		}
		// Which block each object is, so the scroll can be turned back into a
		// reading position and the position back into a scroll.
		lv_obj_set_user_data(obj, (void *)(uintptr_t)i);
		if (i == page_block) {
			first_wanted = obj;
		}
	}
	if (ebook_chapter_index(book) + 1u < ebook_spine_count(book)) {
		chapter_button(page_box, "ebookreader_next_chapter", 1);
	}

	apply_colours();
	// Where the reading was left, which in this mode is a scroll position.
	lv_obj_update_layout(page_box);
	if (first_wanted) {
		// To the TOP of that block, not merely into view. lv_obj_scroll_to_view
		// scrolls the least it can, which puts the block at the BOTTOM of the
		// screen; the topmost visible block would then be an earlier one and the
		// scroll handler would write that back as the reading position.
		int32_t top = lv_obj_get_y(first_wanted);
		lv_obj_scroll_to_y(page_box, top > 0 ? top : 0, LV_ANIM_OFF);
	} else {
		lv_obj_scroll_to_y(page_box, 0, LV_ANIM_OFF);
	}
	update_status();
}

// The topmost block still on screen, which is what the reading position means
// when the chapter is one long list.
static void vertical_scrolled_cb(lv_event_t *e) {
	(void)e;
	if (!book || turn_mode() != TURN_VERTICAL) {
		return;
	}
	int32_t top = lv_obj_get_scroll_y(page_box);
	// A screenful scrolled down is a page.
	static int32_t last_top;
	log_scrolled += top > last_top ? top - last_top : 0;
	last_top = top;
	log_page(log_scrolled >= lv_obj_get_height(page_box));
	if (log_scrolled >= lv_obj_get_height(page_box)) {
		log_scrolled = 0;
	}
	uint32_t count = lv_obj_get_child_count(page_box);
	for (uint32_t i = 0; i < count; i++) {
		lv_obj_t *child = lv_obj_get_child(page_box, i);
		uint32_t index = (uint32_t)(uintptr_t)lv_obj_get_user_data(child);
		if (index == NOT_A_BLOCK) {
			continue;
		}
		if (lv_obj_get_y(child) + lv_obj_get_height(child) > top) {
			page_block = index;
			page_offset = 0;
			break;
		}
	}
	update_status();
	position_save();
}

// ---------------------------------------------------------------------------
// turning the pages
// ---------------------------------------------------------------------------

// The reading log (R1 fork 1.5.8, see booklib.h).
//
// No clock of its own: each time the page changes, the time since the last
// change is added, up to PAGE_TIME_MAX, so a book left open on a table stops
// counting after three minutes. It is written down when a chapter ends, when
// the book is closed, and otherwise every few minutes at a page turn.
#define PAGE_TIME_MAX_MS (3 * 60 * 1000)
#define LOG_EVERY_MS (5 * 60 * 1000)
static uint32_t log_since;	  // when the page on screen came up
static uint32_t log_ms;		  // read and not written down yet
static uint32_t log_pages;
static bool log_running;

static const char *book_file(void) {
	const char *path = ebook_path(book);
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

// Only the shelf's own books: one opened from elsewhere has no place there.
static bool book_on_shelf(void) {
	const char *path = ebook_path(book);
	const char *slash = strrchr(path, '/');
	static const char FOLDER[] = "/Ebook";
	size_t len = sizeof(FOLDER) - 1;
	return slash && (size_t)(slash - path) >= len && strncasecmp(slash - len, FOLDER, len) == 0;
}

static void log_write(void) {
	if (!book || !book_on_shelf()) {
		return;
	}
	booklib_log(book_file(), (long)((log_ms + 500) / 1000), (long)log_pages);
	log_ms = 0;
	log_pages = 0;

	uint32_t chapter = ebook_chapter_index(book);
	uint32_t chapters = ebook_spine_count(book);
	uint32_t blocks = ebook_block_count(book);
	bool list = turn_mode() == TURN_VERTICAL;
	bool chapter_done = list ? lv_obj_get_scroll_bottom(page_box) <= 0 : at_chapter_end;
	int percent = chapter_done ? 100 : blocks ? (int)((uint64_t)page_block * 100u / blocks) : 0;
	booklib_progress(book_file(), ebook_title(book), book_percent_now(chapter, percent), (int)chapter + 1,
					 (int)chapters);
	if (chapter_done && chapter + 1u >= chapters) {
		booklib_set_finished(book_file(), true);
	}
}

// Called before the page changes.
static void log_page(bool forward) {
	if (!log_running) {
		return;
	}
	uint32_t spent = lv_tick_elaps(log_since);
	log_ms += spent > PAGE_TIME_MAX_MS ? PAGE_TIME_MAX_MS : spent;
	log_since = lv_tick_get();
	log_pages += forward ? 1 : 0;
}

static void show_page(void) {
	if (turn_mode() == TURN_VERTICAL) {
		render_vertical();
	} else {
		render_page();
	}
}

// `direction` as in present(): a chapter reached by reading on slides like any
// other page, a chapter picked from the list simply appears.
static bool load_chapter_dir(uint32_t spine, uint32_t block, uint32_t offset, int direction) {
	// Read on into the next chapter: the page being left was the last one of its
	// chapter -- that is why the turn crossed at all -- so its number is how many
	// pages that chapter had, and the sum carries over exactly. Worked out before
	// the chapter is opened, because opening it throws the old one away.
	bool carry = direction > 0 && block == 0 && offset == 0 && page_number > 0;
	int carried = pages_before + page_number;

	walk_reset(); // it was counting the chapter being left
	if (log_running) {
		log_write();
	}
	if (!ebook_open_chapter(book, spine)) {
		return false;
	}
	page_block = block;
	page_offset = offset;
	page_stack_depth = 0;

	if (carry) {
		pages_before = carried;
		page_number = 1;
	} else {
		page_number_recount();
	}
	present(direction);
	position_save();
	return true;
}

static bool load_chapter(uint32_t spine, uint32_t block, uint32_t offset) {
	return load_chapter_dir(spine, block, offset, 0);
}

// Opens `spine` at its last page.
//
// Where a chapter's last page begins cannot be remembered from last time: it
// depends on the font size, the spacing and the margins, all of which the reader
// can change between one visit and the next. So the chapter is laid out page by
// page, in the spare box, until it runs out -- and the trail of page starts is
// kept on the way, which means backing up again after this walks page by page
// instead of jumping to the top.
//
// It costs one layout of one chapter, and it happens only when a reader crosses
// a chapter boundary backwards.
static bool load_chapter_at_end(uint32_t spine) {
	walk_reset();
	if (log_running) {
		log_write();
	}
	if (!ebook_open_chapter(book, spine)) {
		return false;
	}
	page_stack_depth = 0;

	uint32_t block = 0, offset = 0;
	for (;;) {
		uint32_t end_block = 0, end_offset = 0;
		bool ended = false;
		lay_out(page_spare, block, offset, &end_block, &end_offset, &ended);
		if (ended) {
			break; // this page reached the end of the chapter: it is the last one
		}
		if (page_stack_depth < PAGE_STACK_MAX) {
			page_stack[page_stack_depth].block = block;
			page_stack[page_stack_depth].offset = offset;
			page_stack_depth++;
		}
		block = end_block;
		offset = end_offset;
	}
	lv_obj_clean(page_spare);

	// The walk above counted the pages on the way, so the last one's number is
	// already known and costs nothing more. Going back over a boundary, what lies
	// before the chapter just entered is what lay before the one just left, less
	// this chapter -- again a number really counted and not guessed.
	if (ebookbar_option(EBOOKBAR_PAGE) && turn_mode() != TURN_VERTICAL) {
		page_number = page_stack_depth + 1;
		pages_before -= page_number;
		if (pages_before < 0) {
			// Nothing to subtract from: the count had not been anchored in the
			// chapter being left, so it is anchored here instead.
			anchor_pages_before(page_number);
		}
	} else {
		page_number = 0;
		pages_before = 0;
	}

	page_block = block;
	page_offset = offset;
	present(-1);
	position_save();
	return true;
}

// The end of a slide: the page that left is emptied and parked, and the two
// boxes change roles. Emptied and not deleted, because the objects of a page of
// text are the expensive part and the next turn wants a box to build in.
static void slide_done(lv_anim_t *anim) {
	(void)anim;
	lv_obj_clean(page_spare);
	lv_obj_set_x(page_spare, (int32_t)g_cfg->screen_width);
	turning = false;
}

static void slide_in(int direction) {
	// The arriving page is already laid out in the spare; from here it is two
	// objects moving. `direction` is +1 when reading forward, so the new page
	// comes from the right -- from the left in a vertical book, which is read
	// towards the left.
	if (tategaki) {
		direction = -direction;
	}
	int32_t width = (int32_t)g_cfg->screen_width;
	lv_obj_set_x(page_spare, direction > 0 ? width : -width);

	lv_obj_t *leaving = page_box;
	lv_obj_t *arriving = page_spare;
	page_box = arriving;
	page_spare = leaving;
	turning = true;

	lv_anim_t out;
	lv_anim_init(&out);
	lv_anim_set_var(&out, leaving);
	lv_anim_set_exec_cb(&out, (lv_anim_exec_xcb_t)lv_obj_set_x);
	lv_anim_set_values(&out, 0, direction > 0 ? -width : width);
	lv_anim_set_duration(&out, TURN_ANIM_MS);
	lv_anim_set_path_cb(&out, lv_anim_path_ease_out);
	lv_anim_start(&out);

	lv_anim_t in;
	lv_anim_init(&in);
	lv_anim_set_var(&in, arriving);
	lv_anim_set_exec_cb(&in, (lv_anim_exec_xcb_t)lv_obj_set_x);
	lv_anim_set_values(&in, direction > 0 ? width : -width, 0);
	lv_anim_set_duration(&in, TURN_ANIM_MS);
	lv_anim_set_path_cb(&in, lv_anim_path_ease_out);
	// The tidying hangs off the arriving page, which is the one that finishes
	// at a known place; hanging it off both would run it twice.
	lv_anim_set_completed_cb(&in, slide_done);
	lv_anim_start(&in);
}

// Puts whatever is at page_block/page_offset on screen.
//
// `direction` is +1 or -1 when the reader is moving through the book and 0 when
// they have jumped to somewhere unrelated -- a chapter picked from the list, a
// bookmark, the book being opened. Only the slide cares, and only a move has a
// direction to slide in.
static void present(int direction) {
	if (turn_mode() != TURN_SLIDE || direction == 0) {
		show_page();
		return;
	}
	lay_out(page_spare, page_block, page_offset, &next_block, &next_offset, &at_chapter_end);
	apply_colours();
	slide_in(direction);
	update_status();
}

// Moves the reading position to `block`/`offset` and shows it.
static void turn_to(uint32_t block, uint32_t offset, int direction) {
	page_block = block;
	page_offset = offset;
	present(direction);
	position_save();
	// And at once on the last page, where a book may simply be left.
	if (log_running && (log_ms > LOG_EVERY_MS ||
						(at_chapter_end && ebook_chapter_index(book) + 1u >= ebook_spine_count(book)))) {
		log_write();
	}
}

static void page_next(void) {
	if (!book || turning) {
		return;
	}
	if (at_chapter_end) {
		uint32_t next = ebook_chapter_index(book) + 1u;
		if (next < ebook_spine_count(book)) {
			log_page(true);
			load_chapter_dir(next, 0, 0, +1);
		}
		return;
	}
	log_page(true);
	if (page_stack_depth < PAGE_STACK_MAX) {
		page_stack[page_stack_depth].block = page_block;
		page_stack[page_stack_depth].offset = page_offset;
		page_stack_depth++;
	}
	if (page_number > 0) {
		page_number++;
	}
	turn_to(next_block, next_offset, +1);
}

static void page_prev(void) {
	if (!book || turning) {
		return;
	}
	log_page(false);
	if (page_stack_depth == 0 && (page_block > 0 || page_offset > 0)) {
		walk_to_page_on_screen();
	}
	if (page_stack_depth > 0) {
		page_stack_depth--;
		if (page_number > 1) {
			page_number--;
		}
		turn_to(page_stack[page_stack_depth].block, page_stack[page_stack_depth].offset, -1);
		return;
	}
	// The start of the chapter, with nothing behind it: the chapter before, at
	// its LAST page -- which is the page that actually comes before this one.
	uint32_t index = ebook_chapter_index(book);
	if (index > 0) {
		load_chapter_at_end(index - 1u);
	}
}

// ---------------------------------------------------------------------------
// the gestures
// ---------------------------------------------------------------------------

// How long a press has to last to be a press and not a tap.
#define LONG_PRESS_MS 600

// Where a tap turns a page. Left of the first and right of the second, as
// percentages of the width; between them a tap does nothing at all, which is the
// room the long press needs -- a reader holding still in the middle to open the
// menu must not turn a page when the finger comes off.
#define TAP_BACK_UNTIL_PCT 36
#define TAP_NEXT_FROM_PCT 64

// And where a long press opens the menu: the middle half across and the middle
// two thirds down. Wider than the dead band above on purpose, because a hold is
// already told apart by how long it lasts, and the alternative is a reader
// pressing and pressing and nothing happening.
#define CENTRE_FRACTION_W 4
#define CENTRE_FRACTION_H 3

// Where a double tap sets a bookmark or takes it away: the top of the page, across the same
// middle band a single tap does nothing in. It has to be inside that band --
// two taps on the right edge are two page turns, and they must stay two page
// turns.
#define BOOKMARK_ZONE_HEIGHT_PCT 25
// How long after the first tap the second still counts as the same gesture.
#define DOUBLE_TAP_MS 400

static bool in_the_bookmark_zone(const lv_point_t *p) {
	int32_t w = (int32_t)g_cfg->screen_width;
	int32_t h = (int32_t)g_cfg->screen_height;
	return p->y < h * BOOKMARK_ZONE_HEIGHT_PCT / 100 && p->x >= w * TAP_BACK_UNTIL_PCT / 100 &&
		   p->x <= w * TAP_NEXT_FROM_PCT / 100;
}

// The first line of what is on the page, so the list of bookmarks reads as
// places in a book and not as three numbers. Taken from the page's first block
// at the offset the page starts at, which is exactly the text under the
// reader's eye when the finger came down.
static void page_snippet(char *out, size_t out_size) {
	out[0] = '\0';
	if (!book || page_block >= ebook_block_count(book)) {
		return;
	}
	const ebook_block_t *b = ebook_block(book, page_block);
	if (!b->span_count) {
		return;
	}
	const char *pool = ebook_chapter_text(book);
	const ebook_span_t *sp = ebook_span(book, b->first_span);

	// page_offset counts from the start of the block, and the first span starts
	// there too, so a page that begins mid-paragraph begins mid-span.
	uint32_t skip = page_offset < sp->length ? page_offset : 0;
	uint32_t len = sp->length - skip;
	if (len > out_size - 1) {
		len = (uint32_t)out_size - 1;
	}
	memcpy(out, pool + sp->offset + skip, len);
	out[len] = '\0';

	// A snippet with a newline in it would be two lines in a one-line row.
	for (char *c = out; *c; c++) {
		if (*c == '\n' || *c == '\r') {
			*c = ' ';
		}
	}
}

// The marks of the open book, so that every page turned does not read them all
// out of the config again.
static struct {
	uint32_t spine, block, offset;
} marks[BOOKMARK_MAX_PER_BOOK];
static int mark_count;

static void marks_load(void) {
	mark_count = 0;
	int count = book ? bookmark_count(ebook_path(book)) : 0;
	for (int i = 0; i < count && i < BOOKMARK_MAX_PER_BOOK; i++) {
		bookmark_t bm;
		memset(&bm, 0, sizeof(bm));
		bm.spine = UINT32_MAX; // one that cannot be read is on no page
		bookmark_get(ebook_path(book), i, &bm);
		marks[i].spine = bm.spine;
		marks[i].block = bm.block;
		marks[i].offset = bm.offset;
		mark_count = i + 1;
	}
}

// Which mark is on the page on screen, or -1. A page is a stretch of text, and
// after a change of the text size the mark may stand anywhere in it.
static int mark_on_page(void) {
	if (!book) {
		return -1;
	}
	uint32_t spine = ebook_chapter_index(book);
	bool list = turn_mode() == TURN_VERTICAL;
	for (int i = 0; i < mark_count; i++) {
		if (marks[i].spine != spine) {
			continue;
		}
		if (list ? marks[i].block == page_block
				 : position_cmp(marks[i].block, marks[i].offset, page_block, page_offset) >= 0 &&
					   (at_chapter_end ||
						position_cmp(marks[i].block, marks[i].offset, next_block, next_offset) < 0)) {
			return i;
		}
	}
	return -1;
}

// The ribbon in the corner of a marked page.
#define RIBBON_W 16
#define RIBBON_H 30
static lv_obj_t *ribbon;

static void ribbon_draw_cb(lv_event_t *e) {
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_area_t area;
	lv_obj_get_coords(lv_event_get_current_target(e), &area);
	lv_draw_rect_dsc_t rect;
	lv_draw_rect_dsc_init(&rect);
	rect.bg_color = theme()->accent;
	lv_area_t body = area;
	body.y2 = area.y2 - RIBBON_W / 2;
	lv_draw_rect(layer, &rect, &body);
	// Two points at the bottom, with the notch between them.
	for (int side = 0; side < 2; side++) {
		lv_draw_triangle_dsc_t tail;
		lv_draw_triangle_dsc_init(&tail);
		tail.color = theme()->accent;
		tail.p[0].x = area.x1;
		tail.p[1].x = area.x2;
		tail.p[2].x = side ? area.x2 : area.x1;
		tail.p[0].y = tail.p[1].y = body.y2;
		tail.p[2].y = area.y2;
		if (side) {
			tail.p[0].x = area.x1 + RIBBON_W / 2;
		} else {
			tail.p[1].x = area.x1 + RIBBON_W / 2;
		}
		lv_draw_triangle(layer, &tail);
	}
}

static void ribbon_update(void) {
	if (ribbon) {
		lv_obj_set_hidden(ribbon, mark_on_page() < 0);
	}
}

static void toggle_bookmark(void) {
	if (!book) {
		return;
	}
	int on = mark_on_page();
	if (on >= 0) {
		// Every one of them: before 1.5.9 a page could be given several.
		for (; on >= 0; on = mark_on_page()) {
			if (!bookmark_remove(ebook_path(book), on)) {
				break;
			}
			marks_load();
		}
		toast_plain("ebookmarks_bookmark_deleted");
		ribbon_update();
		return;
	}
	if (mark_count >= BOOKMARK_MAX_PER_BOOK) {
		toast_plain("ebookreader_bookmarks_full");
		return;
	}
	char text[BOOKMARK_TEXT_MAX];
	page_snippet(text, sizeof(text));
	if (bookmark_add(ebook_path(book), ebook_chapter_index(book), page_block, page_offset, text)) {
		toast_glyph(&icon_bookmark_check, "ebookreader_bookmark_saved");
	}
	marks_load();
	ribbon_update();
}

static bool in_the_centre(const lv_point_t *p) {
	int32_t w = (int32_t)g_cfg->screen_width;
	int32_t h = (int32_t)g_cfg->screen_height;
	return LV_ABS(p->x - w / 2) < w / CENTRE_FRACTION_W && LV_ABS(p->y - h / 2) < h / CENTRE_FRACTION_H;
}

static void page_pressed_cb(lv_event_t *e) {
	static lv_point_t start;
	static uint32_t pressed_at;
	static bool tracking;
	static bool wandered; // moved off where it came down: no hold any more
	// The tap before this one, for telling a double tap from two taps.
	static uint32_t last_tap_at;
	static lv_point_t last_tap_at_point;

	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}
	lv_event_code_t code = lv_event_get_code(e);

	if (code == LV_EVENT_PRESSED) {
		lv_indev_get_point(indev, &start);
		pressed_at = lv_tick_get();
		tracking = true;
		wandered = false;
		return;
	}
	if (!tracking) {
		return;
	}
	if (code == LV_EVENT_PRESSING) {
		// Held still in the middle: the menu comes up under the finger, and what
		// that finger does from here on is nobody's (R1 fork 1.5.10).
		lv_point_t p;
		lv_indev_get_point(indev, &p);
		if (LV_ABS(p.x - start.x) > 20 || LV_ABS(p.y - start.y) > 20) {
			wandered = true;
		}
		if (!wandered && !turning && lv_tick_elaps(pressed_at) > LONG_PRESS_MS && in_the_centre(&p)) {
			tracking = false;
			last_tap_at = 0;
			menu_open();
			lv_indev_wait_release(indev);
		}
		return;
	}
	if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) {
		return;
	}
	tracking = false;
	if (code == LV_EVENT_PRESS_LOST) {
		return;
	}

	lv_point_t end;
	lv_indev_get_point(indev, &end);
	int dx = end.x - start.x;
	int dy = end.y - start.y;
	bool moved = LV_ABS(dx) > 20 || LV_ABS(dy) > 20;

	// Two quick taps at the top, in the middle: a bookmark. Checked before
	// everything else because the band it lives in is one where a single tap
	// does nothing, so there is nothing for it to take away.
	if (!moved && in_the_bookmark_zone(&end)) {
		bool soon = lv_tick_elaps(last_tap_at) < DOUBLE_TAP_MS;
		bool near = LV_ABS(end.x - last_tap_at_point.x) < 60 && LV_ABS(end.y - last_tap_at_point.y) < 60;
		if (last_tap_at && soon && near) {
			last_tap_at = 0; // a third tap starts a new pair, not a second bookmark
			toggle_bookmark();
			return;
		}
		last_tap_at = lv_tick_get();
		last_tap_at_point = end;
		return;
	}
	last_tap_at = 0;

	// Held still outside the middle, where a hold means nothing. It never turns
	// a page: someone who holds a finger down meant something by it, and turning
	// a page when they give up is the wrong answer.
	if (!moved && lv_tick_elaps(pressed_at) > LONG_PRESS_MS) {
		return;
	}

	// From here on it is about turning pages, which the vertical mode does not
	// do: there a finger that moved was scrolling and a finger that did not was
	// nothing at all.
	if (turn_mode() == TURN_VERTICAL) {
		return;
	}

	// A sideways drag turns the page the way it is dragged. A vertical book is
	// read towards the left, so there the drag to the right is the next page.
	int forward_dx = tategaki ? -dx : dx;
	if (moved && opt_turn_by == TURN_BY_TAP) {
		return;
	}
	if (forward_dx < -40 && LV_ABS(dx) > LV_ABS(dy)) {
		page_next();
		return;
	}
	if (forward_dx > 40 && LV_ABS(dx) > LV_ABS(dy)) {
		page_prev();
		return;
	}
	if (moved || opt_turn_by == TURN_BY_SWIPE) {
		return; // a drag that went nowhere in particular, or a tap that is not asked for
	}

	// A tap: left edge back, right edge forward, and a band down the middle
	// that does nothing. The two edges are more than a third of the width each,
	// so neither has to be aimed at.
	// Mirrored in a vertical book: the next page is on the left.
	int32_t w = (int32_t)g_cfg->screen_width;
	if (end.x < w * TAP_BACK_UNTIL_PCT / 100) {
		if (tategaki) {
			page_next();
		} else {
			page_prev();
		}
	} else if (end.x > w * TAP_NEXT_FROM_PCT / 100) {
		if (tategaki) {
			page_prev();
		} else {
			page_next();
		}
	}
}

// ---------------------------------------------------------------------------
// down from the top edge: the control centre (R1 fork 1.5.9)
//
// Everywhere else the pull starts on the status bar, which a book hides. Here a
// strip nobody sees lies along the top edge instead. All it takes for itself is
// a drag down; anything else that begins on it is the page's.
// ---------------------------------------------------------------------------

#define PULL_STRIP_H 36
#define PULL_START_PX 8
#define PULL_FLICK_PX 24 // a flick over before the touch panel is read twice

static void pull_strip_cb(lv_event_t *e) {
	static lv_point_t start;
	static enum { PULL_NO, PULL_MAYBE, PULL_YES } pull;
	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}
	lv_event_code_t code = lv_event_get_code(e);
	lv_point_t p;
	lv_indev_get_point(indev, &p);
	if (code == LV_EVENT_PRESSED) {
		start = p;
		pull = quickpanel_is_open() || quickpanel_blocked() ? PULL_NO : PULL_MAYBE;
		page_pressed_cb(e);
		return;
	}
	int dy = p.y - start.y;
	int dx = LV_ABS(p.x - start.x);
	if (code == LV_EVENT_PRESSING) {
		if (pull == PULL_MAYBE) {
			if (dy >= PULL_START_PX && dy > dx) {
				pull = PULL_YES;
				quickpanel_drag_begin();
			} else if (dx > 20) {
				pull = PULL_NO; // a page being turned
			}
		}
		if (pull == PULL_YES) {
			quickpanel_drag_update(dy);
		}
		return;
	}
	if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) {
		return;
	}
	if (pull == PULL_YES) {
		quickpanel_drag_end();
	} else if (pull == PULL_MAYBE && dy >= PULL_FLICK_PX && dy > dx) {
		quickpanel_open();
	} else {
		page_pressed_cb(e);
	}
	pull = PULL_NO;
}

// ---------------------------------------------------------------------------
// the menu
//
// A long press in the middle brings up the veil the pop-overs use and a bar
// along the bottom with three things on it. Each of the three opens a card in
// the middle -- the shape Gearboy's in-game menu has -- and the card's chevron
// comes back to the bar. A tap on the veil puts the whole thing away.
// ---------------------------------------------------------------------------

// How far the menu stays off the edges of the screen. A bar that runs to the
// bottom and to both sides reads as a panel that has fallen off the page rather
// than one that has come up.
#define MENU_INSET 16

typedef enum {
	SECTION_CHAPTERS = 0,
	SECTION_FONT,
	SECTION_THEME,
} section_t;

static lv_obj_t *menu_veil;
static lv_obj_t *menu_bar;	 // the three icons and the way out of the book
static lv_obj_t *menu_card;	 // one section at a time, over the bar
static lv_obj_t *menu_heading;
static lv_obj_t *menu_reset; // beside it, on the text panel only
static lv_obj_t *menu_body;
static lv_obj_t *menu_tabs; // Chapters | Bookmarks, in place of the heading
static lv_obj_t *menu_mark; // the icon that says whether this page is marked
static bool tab_marks;		// which of the two is showing
// Which section the card is showing. The panel is shared, so the chapter list's
// scroll handler has to know when the thing being scrolled is not its list.
static section_t menu_section = SECTION_CHAPTERS;

// How much of the chapter list is on the panel; see build_chapters().
static uint32_t chapters_built;	 // entries built so far
static uint32_t chapters_total;	 // entries the book has
static bool chapters_from_toc;	 // its own index, or the spine standing in for one

// The icons that have to be told about a theme change.
//
// An icon drawn from an SVG is stored white and recoloured at draw time, and
// the recolour is a style set when the object is built -- a snapshot of the
// theme at that moment. The menu is built once, at startup, so these have to be
// recoloured by hand when the theme changes.
#define MENU_GLYPH_MAX 6
static lv_obj_t *menu_glyphs[MENU_GLYPH_MAX];
static int menu_glyph_count;

static void remember_glyph(lv_obj_t *glyph) {
	if (menu_glyph_count < MENU_GLYPH_MAX) {
		menu_glyphs[menu_glyph_count++] = glyph;
	}
}

static void menu_mark_refresh(void) {
	if (menu_mark) {
		bool on = mark_on_page() >= 0;
		lv_image_set_src(menu_mark, on ? &icon_books_marked : &icon_books_unmarked);
		lv_obj_set_style_image_recolor(menu_mark, on ? theme()->accent_text : theme()->text_primary, 0);
	}
}

static void menu_tabs_refresh(void) {
	for (int i = 0; menu_tabs && i < 2; i++) {
		lv_obj_t *pill = lv_obj_get_child(menu_tabs, i);
		bool on = (i == 1) == tab_marks;
		lv_obj_set_style_bg_color(pill, theme()->accent, 0);
		lv_obj_set_style_bg_opa(pill, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
		lv_obj_set_style_text_color(lv_obj_get_child(pill, 0), on ? lv_color_white() : theme()->text_primary, 0);
	}
	if (menu_tabs) {
		lv_obj_set_style_bg_color(menu_tabs, theme()->surface_pressed, 0);
	}
}

static void menu_theme_refresh(void) {
	for (int i = 0; i < menu_glyph_count; i++) {
		if (menu_glyphs[i]) {
			lv_obj_set_style_image_recolor(menu_glyphs[i], theme()->text_primary, 0);
		}
	}
	if (menu_reset) {
		lv_obj_set_style_text_color(menu_reset, theme()->accent_text, 0);
	}
	menu_mark_refresh();
	menu_tabs_refresh();
	if (ribbon) {
		lv_obj_invalidate(ribbon);
	}
}

// Empties both pages before their fonts are closed: a label must never outlive
// the face it is drawn in.
static lv_obj_t *sample_paper; // the paragraph the Text page shows, over its rows

static void pages_clear(void) {
	if (sample_paper) {
		lv_obj_clean(sample_paper);
	}
	lv_obj_clean(page_box);
	lv_obj_clean(page_spare);
	walk_reset();
}

static void build_chapters(void);
static void build_font(void);
static void text_panel_forget(void);
static void build_theme(void);
static void look_panel_forget(void);
static void sample_refresh(void);

// Where the Text and Settings rows are put: the card over the book, or a page of
// the player reached from the shelf. One set of rows, so the two cannot differ.
static lv_obj_t *panel_body;

static void menu_close(void) {
	if (menu_veil) {
		lv_obj_set_hidden(menu_veil, true);
	}
	if (menu_body) {
		// The rows of a long chapter list are the one thing in here worth not
		// keeping around while a book is being read.
		lv_obj_clean(menu_body);
		text_panel_forget();
		look_panel_forget();
		chapters_built = 0;
	}
}

// The text panel sits at the bottom and leaves the page above it clear, which
// is what shows what each choice does; the other two are a card in the middle of
// a dimmed page.
static void card_shape(bool panel) {
	int32_t w = (int32_t)g_cfg->screen_width, h = (int32_t)g_cfg->screen_height;
	lv_obj_set_style_bg_opa(menu_veil, panel ? LV_OPA_TRANSP : LV_OPA_60, 0);
	lv_obj_set_style_pad_row(menu_card, panel ? 6 : 10, 0);
	lv_obj_set_flex_grow(menu_body, panel ? 0 : 1);
	lv_obj_set_hidden(menu_reset, !panel);
	if (panel) {
		lv_obj_set_height(menu_body, LV_SIZE_CONTENT);
		lv_obj_set_size(menu_card, w, LV_SIZE_CONTENT);
		lv_obj_align(menu_card, LV_ALIGN_BOTTOM_MID, 0, 18); // the lower corners off the screen
		lv_obj_set_style_pad_bottom(menu_card, 28, 0);
		lv_obj_set_style_pad_top(menu_card, 6, 0);
		lv_obj_set_style_pad_right(menu_body, 0, 0);
	} else {
		lv_obj_set_size(menu_card, w - 2 * MENU_INSET, h * 3 / 4);
		lv_obj_center(menu_card);
		lv_obj_set_style_pad_all(menu_card, 12, 0);
		lv_obj_set_style_pad_right(menu_body, 6, 0);
	}
}

static void menu_open(void) {
	if (!menu_veil || !book) {
		return;
	}
	menu_mark_refresh();
	lv_obj_set_style_bg_opa(menu_veil, LV_OPA_60, 0);
	lv_obj_set_hidden(menu_card, true);
	lv_obj_set_hidden(menu_bar, false);
	lv_obj_set_hidden(menu_veil, false);
	lv_obj_move_foreground(menu_veil);
}

static void menu_veil_cb(lv_event_t *e) {
	(void)e;
	menu_close();
}

static void section_open(lv_event_t *e) {
	section_t which = (section_t)(intptr_t)lv_event_get_user_data(e);
	static const char *const SECTION_TITLES[] = {"chapters", "ebookreader_font_settings", "ebookreader_book_theme"};

	lv_obj_clean(menu_body);
	text_panel_forget();
	look_panel_forget();
	chapters_built = 0;
	panel_body = menu_body;
	menu_section = which;
	card_shape(which == SECTION_FONT);
	lv_label_set_text(menu_heading, tr(SECTION_TITLES[which]));
	tab_marks = false;
	lv_obj_set_hidden(menu_heading, which == SECTION_CHAPTERS);
	lv_obj_set_hidden(menu_tabs, which != SECTION_CHAPTERS);
	menu_tabs_refresh();
	switch (which) {
	case SECTION_CHAPTERS:
		build_chapters();
		break;
	case SECTION_FONT:
		build_font();
		break;
	case SECTION_THEME:
		build_theme();
		break;
	}
	lv_obj_scroll_to_y(menu_body, 0, LV_ANIM_OFF);
	lv_obj_set_hidden(menu_bar, true);
	lv_obj_set_hidden(menu_card, false);
}

static void section_back_cb(lv_event_t *e) {
	(void)e;
	lv_obj_clean(menu_body);
	text_panel_forget();
	look_panel_forget();
	chapters_built = 0;
	lv_obj_set_style_bg_opa(menu_veil, LV_OPA_60, 0);
	lv_obj_set_hidden(menu_card, true);
	lv_obj_set_hidden(menu_bar, false);
}

// The way out of the book. It has to be in here and not on the screen edge: a
// sideways drag turns a page, so the swipe that leaves every other page of this
// player is the one gesture the reader cannot have.
static void close_book_cb(lv_event_t *e) {
	(void)e;
	menu_close();
	back_btn_cb(NULL); // what the chevron would do, which is not drawn here
}

// ---------------------------------------------------------------------------
// the chapter list
// ---------------------------------------------------------------------------

static void chapter_pick_cb(lv_event_t *e) {
	uint32_t spine = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
	menu_close();
	load_chapter(spine, 0, 0);
}

// One entry of the chapter list.
//
// Built here rather than with settingsrow_action() because a settings row is a
// fixed hundred pixels tall and steps its name down a font size when it does not
// fit, which makes a long chapter title unreadably small. Here the row grows and
// the title wraps instead.
static void chapter_entry(const char *title, uint32_t spine, uint8_t depth) {
	lv_obj_t *row = lv_btn_create(menu_body);
	lv_obj_set_width(row, lv_pct(100));
	lv_obj_set_height(row, LV_SIZE_CONTENT);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 20, 0);
	// Enough that a one-line entry still looks like a row and not like a label,
	// and a three-line one has the same air above and below it.
	lv_obj_set_style_pad_ver(row, 22, 0);
	lv_obj_set_style_min_height(row, 88, 0);
	lv_obj_add_event_cb(row, chapter_pick_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)spine);

	lv_obj_t *name = lv_label_create(row);
	lv_label_set_long_mode(name, LV_LABEL_LONG_WRAP);
	lv_label_set_text(name, title);
	lv_obj_add_style(name, &theme_style_text, 0);
	lv_obj_set_style_text_font(name, &font_ui_22, 0);
	// A sub-entry is indented rather than given a smaller font: at this size a
	// smaller font is a font nobody can read.
	lv_obj_set_width(name, lv_pct(100) - depth * 18);
	lv_obj_align(name, LV_ALIGN_LEFT_MID, depth * 18, 0);
}

// ---------------------------------------------------------------------------
// The list is built a screenful at a time
//
// Every entry is a card with a title that wraps, and LVGL has to measure all of
// them before it can draw the first, at a cost that grows faster than the list
// does. All the reader waits on is the first few entries.
//
// So the first batch goes up and the rest follow as the list is scrolled. The
// entries that arrive are appended below the ones already there, which is the
// one place where adding something does not move what is on screen.
// ---------------------------------------------------------------------------

#define CHAPTERS_FIRST 12
#define CHAPTERS_MORE 12

// One entry by its place in the list, whichever of the two the book provides.
static void chapter_entry_at(uint32_t i) {
	if (chapters_from_toc) {
		const ebook_toc_entry_t *entry = ebook_toc(book, i);
		if (entry) {
			chapter_entry(entry->label, entry->spine, entry->depth);
		}
		return;
	}
	// A book with no table of contents still has chapters: the spine is the
	// list, and a numbered entry is better than an empty panel.
	char label[64];
	snprintf(label, sizeof(label), "%s %u", tr("chapter"), i + 1u);
	chapter_entry(label, i, 0);
}

static void chapters_add(uint32_t how_many) {
	uint32_t end = chapters_built + how_many;
	if (end > chapters_total) {
		end = chapters_total;
	}
	for (; chapters_built < end; chapters_built++) {
		chapter_entry_at(chapters_built);
	}
}

// Keeps going until there is something below the fold, so that a panel taller
// than the first batch still has a scroll to ask for the rest with. Bounded
// because a book of one-line chapters on a tall panel could otherwise walk the
// whole list here, which is the thing this is for avoiding.
static void chapters_fill_panel(void) {
	for (int guard = 0; guard < 4 && chapters_built < chapters_total; guard++) {
		lv_obj_update_layout(menu_body);
		if (lv_obj_get_scroll_bottom(menu_body) > 0) {
			return;
		}
		chapters_add(CHAPTERS_MORE);
	}
}

static void chapters_scrolled_cb(lv_event_t *e) {
	(void)e;
	if (menu_section != SECTION_CHAPTERS || tab_marks || chapters_built >= chapters_total) {
		return;
	}
	// Within one panel's worth of the bottom: far enough ahead that the next
	// batch is there before the finger reaches it.
	if (lv_obj_get_scroll_bottom(menu_body) < lv_obj_get_height(menu_body)) {
		chapters_add(CHAPTERS_MORE);
	}
}

static void build_chapters(void) {
	chapters_built = 0;
	chapters_total = ebook_toc_count(book);
	chapters_from_toc = chapters_total > 0;
	if (!chapters_from_toc) {
		chapters_total = ebook_spine_count(book);
	}

	chapters_add(CHAPTERS_FIRST);
	chapters_fill_panel();
}

// ---------------------------------------------------------------------------
// the bookmarks, on the other tab of the same card
// ---------------------------------------------------------------------------

static void build_marks(void);

// LVGL sends the click of a press that was held as well.
static bool mark_was_held;
static int mark_held;

static void mark_pick_cb(lv_event_t *e) {
	if (mark_was_held) {
		mark_was_held = false;
		return;
	}
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i < mark_count && !turning) {
		uint32_t spine = marks[i].spine, block = marks[i].block, offset = marks[i].offset;
		menu_close();
		if (spine < ebook_spine_count(book)) {
			log_page(false);
			load_chapter(spine, block, offset);
		}
	}
}

static void mark_delete_action(void *user) {
	(void)user;
	if (book && bookmark_remove(ebook_path(book), mark_held)) {
		toast_plain("ebookmarks_bookmark_deleted");
		marks_load();
		ribbon_update();
		if (menu_section == SECTION_CHAPTERS && tab_marks && !lv_obj_is_hidden(menu_card)) {
			lv_obj_clean(menu_body);
			build_marks();
		}
	}
}

static void mark_held_cb(lv_event_t *e) {
	mark_held = (int)(intptr_t)lv_event_get_user_data(e);
	mark_was_held = true;
	static const popover_item_t items[] = {{"ebookmarks_delete_bookmark", mark_delete_action, NULL, false}};
	popover_show(lv_event_get_current_target(e), items, 1);
}

static void mark_pressed_cb(lv_event_t *e) {
	(void)e;
	mark_was_held = false;
}

// The contents entry a chapter falls under, or its number.
static void chapter_name(uint32_t spine, char *out, size_t size) {
	const char *label = NULL;
	for (uint32_t i = 0; i < ebook_toc_count(book); i++) {
		const ebook_toc_entry_t *t = ebook_toc(book, i);
		if (t->spine > spine) {
			break;
		}
		label = t->label;
	}
	if (label) {
		snprintf(out, size, "%s", label);
	} else {
		snprintf(out, size, "%s %u", tr("chapter"), spine + 1u);
	}
}

static void build_marks(void) {
	int order[BOOKMARK_MAX_PER_BOOK]; // as they stand in the book
	int count = 0;
	for (int i = 0; i < mark_count; i++) {
		if (marks[i].spine == UINT32_MAX) {
			continue;
		}
		int at = count++;
		for (; at > 0; at--) {
			int before = order[at - 1];
			if (marks[before].spine < marks[i].spine ||
				(marks[before].spine == marks[i].spine &&
				 position_cmp(marks[before].block, marks[before].offset, marks[i].block, marks[i].offset) <= 0)) {
				break;
			}
			order[at] = before;
		}
		order[at] = i;
	}
	if (!count) {
		lv_obj_t *note = lv_label_create(menu_body);
		lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(note, lv_pct(100));
		lv_label_set_text(note, tr("ebookreader_no_bookmarks"));
		lv_obj_add_style(note, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(note, &font_ui_20, 0);
		lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_pad_ver(note, 60, 0);
		lv_obj_set_style_pad_hor(note, 24, 0);
		return;
	}
	for (int k = 0; k < count; k++) {
		int i = order[k];
		bookmark_t bm;
		if (!bookmark_get(ebook_path(book), i, &bm)) {
			continue;
		}
		lv_obj_t *row = lv_btn_create(menu_body);
		lv_obj_set_width(row, lv_pct(100));
		lv_obj_set_height(row, LV_SIZE_CONTENT);
		lv_obj_add_style(row, &theme_style_card, 0);
		lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_radius(row, 12, 0);
		lv_obj_set_style_border_width(row, 0, 0);
		lv_obj_set_style_shadow_width(row, 0, 0);
		lv_obj_set_style_pad_hor(row, 20, 0);
		lv_obj_set_style_pad_ver(row, 16, 0);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_row(row, 6, 0);
		lv_obj_add_event_cb(row, mark_pressed_cb, LV_EVENT_PRESSED, NULL);
		lv_obj_add_event_cb(row, mark_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_add_event_cb(row, mark_held_cb, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);

		if (bm.text[0]) {
			lv_obj_t *text = lv_label_create(row);
			lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
			lv_obj_set_width(text, lv_pct(100));
			lv_label_set_text(text, bm.text);
			lv_obj_add_style(text, &theme_style_text, 0);
			lv_obj_set_style_text_font(text, &font_ui_20, 0);
		}
		char where[160];
		chapter_name(bm.spine, where, sizeof(where));
		lv_obj_t *name = lv_label_create(row);
		lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
		lv_obj_set_size(name, lv_pct(100), lv_font_get_line_height(&font_ui_18));
		lv_label_set_text(name, where);
		lv_obj_add_style(name, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(name, &font_ui_18, 0);
	}
}

static void tab_cb(lv_event_t *e) {
	bool want = lv_event_get_user_data(e) != NULL;
	if (want == tab_marks) {
		return;
	}
	tab_marks = want;
	menu_tabs_refresh();
	lv_obj_clean(menu_body);
	chapters_built = 0;
	if (want) {
		build_marks();
	} else {
		build_chapters();
	}
	lv_obj_scroll_to_y(menu_body, 0, LV_ANIM_OFF);
}

static void bookmark_cb(lv_event_t *e) {
	(void)e;
	menu_close();
	toggle_bookmark();
}

// ---------------------------------------------------------------------------
// how the text is set (R1 fork 1.5.8: a panel at the bottom with a few plain
// choices, the page itself above it as the preview)
// ---------------------------------------------------------------------------

typedef enum {
	OPT_LINE = 0,
	OPT_WORD,
	OPT_MARGIN,
	OPT_PARA,
	OPT_COUNT,
} text_option_t;

#define CHOICES 3

typedef struct {
	const char *key; // in the reader's config file
	int *value;
	int choices[CHOICES];
	int usual; // which of them is the default
} text_option_def_t;

static const text_option_def_t TEXT_OPTIONS[OPT_COUNT] = {
	{"line_space", &opt_line, {0, 4, 10}, 1},
	{"word_space", &opt_word, {0, 1, 2}, 0},
	{"margin", &opt_margin, {10, 20, 36}, 1},
	{"para_space", &opt_para, {0, 1, 2}, 1},
};
static const char *const OPTION_TAGS[OPT_COUNT] = {
	"ebookreader_line_spacing", "ebookreader_word_spacing", "ebookreader_page_margins", "ebookreader_paragraph_gap",
};
static const char *const CHOICE_TAGS[OPT_COUNT][CHOICES] = {
	{"ebookreader_tight", "ebookreader_normal", "ebookreader_wide"},
	{"ebookreader_normal", "ebookreader_wide", "ebookreader_wider"},
	{"ebookreader_small", "ebookreader_medium", "ebookreader_large"},
	{"ebookreader_none", "ebookreader_small", "ebookreader_large"},
};
static const char *const FAMILY_TAGS[EBOOKFONT_COUNT] = {
	"ebookreader_font_bookerly", "ebookreader_font_literata", "ebookreader_font_sans", "ebookreader_font_custom",
};

static lv_obj_t *choice_pills[OPT_COUNT][CHOICES];
static lv_obj_t *family_cards[EBOOKFONT_COUNT];
static lv_obj_t *align_pills[ALIGN_COUNT];
static lv_obj_t *size_value;

// The choice nearest to a number: what an older version saved was any number
// in a range.
static int nearest_choice(const text_option_def_t *def, int value) {
	int best = 0;
	for (int i = 1; i < CHOICES; i++) {
		if (LV_ABS(def->choices[i] - value) < LV_ABS(def->choices[best] - value)) {
			best = i;
		}
	}
	return best;
}

static void text_options_load(void) {
	for (int i = 0; i < OPT_COUNT; i++) {
		const text_option_def_t *def = &TEXT_OPTIONS[i];
		int saved = (int)config_store_get_int(config_ebook_store(), "ebook", def->key, def->choices[def->usual]);
		*def->value = def->choices[nearest_choice(def, saved)];
	}
	opt_size = (int)config_store_get_int(config_ebook_store(), "ebook", "font_size", READER_SIZE_USUAL);
	if (opt_size < READER_SIZE_MIN || opt_size > READER_SIZE_MAX) {
		opt_size = READER_SIZE_USUAL;
	}
	long family = config_store_get_int(config_ebook_store(), "ebook", "font", EBOOKFONT_BOOKERLY);
	opt_family = family >= 0 && family < EBOOKFONT_COUNT ? (ebookfont_t)family : EBOOKFONT_BOOKERLY;
	long align = config_store_get_int(config_ebook_store(), "ebook", "text_align", ALIGN_LEFT);
	opt_align = align >= 0 && align < ALIGN_COUNT ? (text_align_t)align : ALIGN_LEFT;
}

static void text_panel_refresh(void) {
	for (int i = 0; i < OPT_COUNT; i++) {
		int chosen = nearest_choice(&TEXT_OPTIONS[i], *TEXT_OPTIONS[i].value);
		for (int k = 0; k < CHOICES; k++) {
			lv_obj_t *pill = choice_pills[i][k];
			if (pill) {
				bool on = k == chosen;
				lv_obj_set_style_bg_color(pill, theme()->accent, 0);
				lv_obj_set_style_bg_opa(pill, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
				lv_obj_set_style_text_color(lv_obj_get_child(pill, 0), on ? lv_color_white() : theme()->text_primary, 0);
			}
		}
	}
	for (int i = 0; i < EBOOKFONT_COUNT; i++) {
		if (family_cards[i]) {
			lv_obj_set_style_border_opa(family_cards[i], i == (int)opt_family ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
		}
	}
	for (int i = 0; i < ALIGN_COUNT; i++) {
		if (align_pills[i]) {
			bool on = i == (int)opt_align;
			lv_obj_set_style_bg_color(align_pills[i], theme()->accent, 0);
			lv_obj_set_style_bg_opa(align_pills[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
			for (int32_t k = 0; k < (int32_t)lv_obj_get_child_count(align_pills[i]); k++) {
				lv_obj_set_style_bg_color(lv_obj_get_child(align_pills[i], k),
										  on ? lv_color_white() : theme()->text_primary, 0);
			}
		}
	}
	if (size_value) {
		lv_label_set_text_fmt(size_value, "%d", opt_size);
	}
}

// The page again after any of these. The reading position survives them all
// because it is a character offset and not a pixel one: the same word stays at
// the top of the page. The trail of page starts behind it does not, because
// every one of these changes where a page ends -- and neither does the page
// number, for the same reason.
static void text_changed(void) {
	config_store_save(config_ebook_store());
	ebookfonts_set_word_space(opt_word);
	if (book) {
		lv_obj_set_style_pad_all(page_box, opt_margin, 0);
		lv_obj_set_style_pad_all(page_spare, opt_margin, 0);
		page_stack_depth = 0;
		page_number_recount();
		show_page();
	}
	sample_refresh();
	text_panel_refresh();
}

static void choice_cb(lv_event_t *e) {
	int packed = (int)(intptr_t)lv_event_get_user_data(e);
	const text_option_def_t *def = &TEXT_OPTIONS[packed / CHOICES];
	int want = def->choices[packed % CHOICES];
	if (turning || want == *def->value) {
		return;
	}
	*def->value = want;
	config_store_set_int(config_ebook_store(), "ebook", def->key, want);
	text_changed();
}

static void align_cb(lv_event_t *e) {
	text_align_t want = (text_align_t)(intptr_t)lv_event_get_user_data(e);
	if (turning || want == opt_align) {
		return;
	}
	opt_align = want;
	config_store_set_int(config_ebook_store(), "ebook", "text_align", (long)want);
	text_changed();
}

static void size_cb(lv_event_t *e) {
	int want = opt_size + (int)(intptr_t)lv_event_get_user_data(e);
	if (turning || want < READER_SIZE_MIN || want > READER_SIZE_MAX) {
		return;
	}
	opt_size = want;
	config_store_set_int(config_ebook_store(), "ebook", "font_size", want);
	pages_clear();
	ebookfonts_set_size(opt_size);
	text_changed();
}

static void family_open(ebookfont_t family) {
	opt_family = family;
	config_store_set_int(config_ebook_store(), "ebook", "font", (long)family);
	pages_clear();
	ebookfonts_open(g_cfg->sd_root_path, opt_size, book && ebook_is_japanese(book), family);
}

static void family_cb(lv_event_t *e) {
	ebookfont_t want = (ebookfont_t)(intptr_t)lv_event_get_user_data(e);
	if (turning) {
		return;
	}
	if (want == EBOOKFONT_CUSTOM && !ebookfonts_custom_present(g_cfg->sd_root_path)) {
		confirm_notice("ebookreader_font_custom", "ebookreader_font_custom_note");
		return;
	}
	if (want != opt_family) {
		family_open(want);
		text_changed();
	}
}

static void text_reset_cb(lv_event_t *e) {
	(void)e;
	if (turning) {
		return;
	}
	for (int i = 0; i < OPT_COUNT; i++) {
		const text_option_def_t *def = &TEXT_OPTIONS[i];
		*def->value = def->choices[def->usual];
		config_store_set_int(config_ebook_store(), "ebook", def->key, *def->value);
	}
	opt_align = ALIGN_LEFT;
	config_store_set_int(config_ebook_store(), "ebook", "text_align", ALIGN_LEFT);
	opt_size = READER_SIZE_USUAL;
	config_store_set_int(config_ebook_store(), "ebook", "font_size", opt_size);
	family_open(EBOOKFONT_BOOKERLY);
	text_changed();
}

// Its rows are gone; the faces of the "Aa" go after them.
static void text_panel_forget(void) {
	memset(choice_pills, 0, sizeof(choice_pills));
	memset(family_cards, 0, sizeof(family_cards));
	memset(align_pills, 0, sizeof(align_pills));
	size_value = NULL;
	ebookfonts_samples_close();
}

static lv_obj_t *plain_box(lv_obj_t *parent) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_scrollable(b, false);
	return b;
}

// A row of the panel: the name on the left, whatever sets it on the right.
static lv_obj_t *text_row(const char *tag) {
	lv_obj_t *row = plain_box(panel_body);
	lv_obj_set_size(row, lv_pct(100), 56);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_pad_all(row, 0, 0);
	lv_obj_set_style_pad_left(row, 16, 0);
	lv_obj_set_style_pad_right(row, 9, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_t *name = lv_label_create(row);
	lv_obj_add_style(name, &theme_style_text, 0);
	lv_obj_set_style_text_font(name, &font_ui_20, 0);
	lv_label_set_text(name, tr(tag));
	lv_obj_set_flex_grow(name, 1);
	return row;
}

static void size_button(lv_obj_t *parent, const char *glyph, int step) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_size(btn, 48, 48);
	lv_obj_add_style(btn, &theme_style_accent_bg, 0);
	lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_all(btn, 0, 0);
	lv_obj_add_event_cb(btn, size_cb, LV_EVENT_CLICKED, (void *)(intptr_t)step);
	lv_obj_t *label = lv_label_create(btn);
	lv_label_set_text(label, glyph);
	lv_obj_set_style_text_color(label, lv_color_white(), 0);
	lv_obj_set_style_text_font(label, &font_ui_24, 0);
	lv_obj_center(label);
}

static void family_card(lv_obj_t *parent, int which) {
	bool there = which != EBOOKFONT_CUSTOM || ebookfonts_custom_present(g_cfg->sd_root_path);
	lv_obj_t *card = lv_btn_create(parent);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, 0, 80);
	lv_obj_set_flex_grow(card, 1);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_style_radius(card, 12, 0);
	lv_obj_set_style_pad_all(card, 0, 0);
	lv_obj_set_style_border_width(card, 3, 0);
	lv_obj_set_style_border_color(card, theme()->accent, 0);
	lv_obj_set_style_border_opa(card, LV_OPA_TRANSP, 0);
	lv_obj_add_event_cb(card, family_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);

	const lv_font_t *face = there ? ebookfonts_sample(g_cfg->sd_root_path, (ebookfont_t)which, 32) : NULL;
	lv_obj_t *aa = lv_label_create(card);
	lv_label_set_text(aa, "Aa");
	lv_obj_add_style(aa, &theme_style_text, 0);
	lv_obj_set_style_text_font(aa, face ? face : &font_ui_32, 0);
	lv_obj_set_style_text_opa(aa, there ? LV_OPA_COVER : LV_OPA_40, 0);
	lv_obj_align(aa, LV_ALIGN_CENTER, 0, -12);

	lv_obj_t *name = lv_label_create(card);
	lv_label_set_text(name, tr(FAMILY_TAGS[which]));
	lv_obj_add_style(name, there ? &theme_style_text : &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(name, &font_ui_18, 0);
	lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, -6);
	family_cards[which] = card;
}

// The rounded bed a row of choices lies in.
static lv_obj_t *pill_bed(lv_obj_t *parent) {
	lv_obj_t *bed = plain_box(parent);
	lv_obj_set_size(bed, LV_SIZE_CONTENT, 48);
	lv_obj_set_style_radius(bed, 24, 0);
	lv_obj_set_style_bg_color(bed, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(bed, LV_OPA_COVER, 0);
	lv_obj_set_flex_flow(bed, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bed, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_hor(bed, 3, 0);
	return bed;
}

// Four lines of text standing the way the choice sets them, which needs no
// words in any language.
static void align_pill(lv_obj_t *bed, int which) {
	static const uint8_t WIDTHS[4] = {24, 15, 21, 12};
	lv_obj_t *pill = lv_btn_create(bed);
	lv_obj_remove_style_all(pill);
	lv_obj_set_size(pill, 60, 42);
	lv_obj_set_style_radius(pill, 21, 0);
	lv_obj_add_event_cb(pill, align_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
	for (int i = 0; i < 4; i++) {
		int32_t w = which == ALIGN_JUSTIFY && i < 3 ? 24 : WIDTHS[i];
		int32_t x = which == ALIGN_CENTRE ? (60 - w) / 2 : which == ALIGN_RIGHT ? 42 - w : 18;
		lv_obj_t *bar = plain_box(pill);
		lv_obj_set_size(bar, w, 2);
		lv_obj_set_pos(bar, x, 11 + i * 6);
		lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
		lv_obj_set_clickable(bar, false);
	}
	align_pills[which] = pill;
}

static void build_font(void) {
	// A Japanese book is set in the Japanese face whatever is chosen here.
	bool japanese = book && ebook_is_japanese(book);
	if (!japanese) {
		lv_obj_t *cards = plain_box(panel_body);
		lv_obj_set_size(cards, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(cards, LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(cards, 9, 0);
		for (int i = 0; i < EBOOKFONT_COUNT; i++) {
			family_card(cards, i);
		}
	}

	lv_obj_t *row = text_row("ebookreader_text_size");
	size_button(row, "−", -READER_SIZE_STEP);
	size_value = lv_label_create(row);
	lv_obj_add_style(size_value, &theme_style_text, 0);
	lv_obj_set_style_text_font(size_value, &font_ui_22_bold, 0);
	lv_obj_set_style_text_align(size_value, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_width(size_value, 66);
	size_button(row, "+", READER_SIZE_STEP);

	if (!japanese) {
		static const text_align_t ORDER[ALIGN_COUNT] = {ALIGN_JUSTIFY, ALIGN_LEFT, ALIGN_CENTRE, ALIGN_RIGHT};
		row = text_row("ebookreader_alignment");
		lv_obj_t *bed = pill_bed(row);
		for (int i = 0; i < ALIGN_COUNT; i++) {
			align_pill(bed, ORDER[i]);
		}
	}

	for (int i = 0; i < OPT_COUNT; i++) {
		row = text_row(OPTION_TAGS[i]);
		lv_obj_t *bed = pill_bed(row);
		for (int k = 0; k < CHOICES; k++) {
			lv_obj_t *pill = lv_btn_create(bed);
			lv_obj_remove_style_all(pill);
			lv_obj_set_size(pill, LV_SIZE_CONTENT, 42);
			lv_obj_set_style_radius(pill, 21, 0);
			lv_obj_set_style_pad_hor(pill, 13, 0);
			lv_obj_add_event_cb(pill, choice_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(i * CHOICES + k));
			lv_obj_t *label = lv_label_create(pill);
			lv_label_set_text(label, tr(CHOICE_TAGS[i][k]));
			lv_obj_set_style_text_font(label, &font_ui_18, 0);
			lv_obj_center(label);
			choice_pills[i][k] = pill;
		}
	}
	text_panel_refresh();
}

// ---------------------------------------------------------------------------
// how the book looks, and how a page gives way to the next
// ---------------------------------------------------------------------------

static lv_obj_t *theme_pills[3];
static lv_obj_t *turn_rows[3];
static lv_obj_t *turn_ticks[3];
static lv_obj_t *turn_by_card;
static lv_obj_t *turn_by_pills[TURN_BY_COUNT];
static lv_obj_t *keep_on_switch;
static lv_obj_t *strip_switches[EBOOKBAR_COUNT];
static lv_obj_t *strip_scope_row;
static lv_obj_t *strip_scopes[EBOOKBAR_SCOPE_COUNT];

static void look_panel_forget(void) {
	memset(theme_pills, 0, sizeof(theme_pills));
	memset(turn_rows, 0, sizeof(turn_rows));
	memset(turn_ticks, 0, sizeof(turn_ticks));
	turn_by_card = NULL;
	memset(turn_by_pills, 0, sizeof(turn_by_pills));
	keep_on_switch = NULL;
	memset(strip_switches, 0, sizeof(strip_switches));
	strip_scope_row = NULL;
	memset(strip_scopes, 0, sizeof(strip_scopes));
}

static void theme_refresh(void) {
	for (int i = 0; i < 3; i++) {
		if (theme_pills[i]) {
			settingsrow_pill_active(theme_pills[i], i == (int)opt_theme);
		}
	}
}

static void theme_cb(lv_event_t *e) {
	opt_theme = (reader_theme_t)(intptr_t)lv_event_get_user_data(e);
	config_store_set_int(config_ebook_store(), "ebook", "theme", (int)opt_theme);
	config_store_save(config_ebook_store());
	theme_refresh();
	if (book) {
		show_page();
	}
}

static void turn_refresh(void) {
	for (int i = 0; i < 3; i++) {
		if (turn_ticks[i]) {
			lv_obj_set_style_image_opa(turn_ticks[i], i == (int)opt_turn ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
		}
		if (turn_rows[i]) {
			lv_obj_set_style_bg_opa(turn_rows[i], i == (int)opt_turn ? LV_OPA_20 : LV_OPA_TRANSP, 0);
		}
	}
	for (int i = 0; i < TURN_BY_COUNT; i++) {
		if (turn_by_pills[i]) {
			settingsrow_pill_active(turn_by_pills[i], i == (int)opt_turn_by);
		}
	}
	// Vertical scrolls: there is no page for either gesture to turn.
	if (turn_by_card) {
		lv_obj_set_style_opa(turn_by_card, opt_turn == TURN_VERTICAL ? LV_OPA_40 : LV_OPA_COVER, 0);
	}
}

static void turn_by_cb(lv_event_t *e) {
	if (opt_turn == TURN_VERTICAL) {
		return;
	}
	opt_turn_by = (turn_by_t)(intptr_t)lv_event_get_user_data(e);
	config_store_set_int(config_ebook_store(), "ebook", "turn_by", (int)opt_turn_by);
	config_store_save(config_ebook_store());
	turn_refresh();
}

static void keep_on_cb(lv_event_t *e) {
	opt_keep_on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	config_store_set_int(config_ebook_store(), "ebook", "keep_screen_on", opt_keep_on);
	config_store_save(config_ebook_store());
	power_hold_screen_for_book(book && opt_keep_on);
}

// The strip along the bottom, as on its own page: what is on it changes how
// much room the page above has.
static void strip_refresh(void) {
	for (int i = 0; i < EBOOKBAR_SCOPE_COUNT; i++) {
		if (strip_scopes[i]) {
			settingsrow_pill_active(strip_scopes[i], i == (int)ebookbar_scope());
		}
	}
	if (strip_scope_row) {
		lv_obj_set_hidden(strip_scope_row, !ebookbar_option(EBOOKBAR_PROGRESS));
	}
}

static void strip_changed(void) {
	strip_refresh();
	if (!book) {
		return;
	}
	lv_anim_delete(page_box, NULL);
	lv_anim_delete(page_spare, NULL);
	turning = false;
	lv_obj_clean(page_spare);
	lv_obj_set_x(page_box, 0);
	lv_obj_set_x(page_spare, (int32_t)g_cfg->screen_width);
	int32_t box_h = (int32_t)g_cfg->screen_height - bar_space();
	lv_obj_set_height(page_box, box_h);
	lv_obj_set_height(page_spare, box_h);
	page_stack_depth = 0;
	page_number_recount();
	show_page();
}

static void strip_option_cb(lv_event_t *e) {
	lv_obj_t *target = lv_event_get_target(e);
	for (int i = 0; i < EBOOKBAR_COUNT; i++) {
		if (strip_switches[i] == target) {
			ebookbar_set_option((ebookbar_option_t)i, lv_obj_has_state(target, LV_STATE_CHECKED));
			strip_changed();
			return;
		}
	}
}

static void strip_scope_cb(lv_event_t *e) {
	ebookbar_set_scope((ebookbar_scope_t)(intptr_t)lv_event_get_user_data(e));
	strip_refresh();
	if (book) {
		update_status();
	}
}

static void turn_cb(lv_event_t *e) {
	turn_mode_t want = (turn_mode_t)(intptr_t)lv_event_get_user_data(e);
	if (want == opt_turn) {
		return;
	}
	bool was_list = turn_mode() == TURN_VERTICAL;
	opt_turn = want;
	bool now_list = turn_mode() == TURN_VERTICAL;

	config_store_set_int(config_ebook_store(), "ebook", "turn", (int)opt_turn);
	config_store_save(config_ebook_store());
	turn_refresh();
	if (!book) {
		return;
	}

	// Whatever the slide was doing, it is not doing it any more.
	lv_anim_delete(page_box, NULL);
	lv_anim_delete(page_spare, NULL);
	turning = false;
	lv_obj_clean(page_spare);
	lv_obj_set_x(page_box, 0);
	lv_obj_set_x(page_spare, (int32_t)g_cfg->screen_width);

	if (was_list == now_list) {
		// Instant and Slide paginate identically -- they differ only in how the
		// page arrives -- so the page on screen is already the right page and the
		// trail behind it is still true. Re-rendering here would make the book
		// appear to turn a page by itself the moment the mode changed.
		return;
	}

	// Crossing between pages and one long list. The trail means nothing in
	// either direction, and a scroll position is a block rather than a
	// character into one, so the block stays and the offset goes.
	page_stack_depth = 0;
	page_offset = 0;
	if (now_list) {
		lv_obj_set_scrollable(page_box, true);
	} else {
		lv_obj_set_scrollable(page_box, false);
		lv_obj_scroll_to_y(page_box, 0, LV_ANIM_OFF);
	}
	// One long list has no pages; going back to pages means counting again.
	page_number_recount();
	show_page();
}

// One way of turning a page: the icon, its name beside it, and a tick on the
// right for the one in use.
static void turn_row(lv_obj_t *parent, int index, const lv_image_dsc_t *icon, const char *tag) {
	lv_obj_t *row = lv_btn_create(parent);
	lv_obj_set_width(row, lv_pct(100));
	lv_obj_set_height(row, 76);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_bg_color(row, theme()->accent, 0);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 14, 0);
	lv_obj_add_event_cb(row, turn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

	lv_obj_t *glyph = lv_image_create(row);
	lv_image_set_src(glyph, icon);
	lv_obj_set_style_image_recolor(glyph, theme()->text_primary, 0);
	lv_obj_set_style_image_recolor_opa(glyph, LV_OPA_COVER, 0);

	lv_obj_t *name = lv_label_create(row);
	lv_label_set_text(name, tr(tag));
	lv_obj_add_style(name, &theme_style_text, 0);
	lv_obj_set_style_text_font(name, &font_ui_22, 0);
	lv_obj_set_flex_grow(name, 1);

	lv_obj_t *tick = lv_image_create(row);
	lv_image_set_src(tick, &icon_check);
	lv_obj_set_style_image_recolor(tick, theme()->accent_text, 0);
	lv_obj_set_style_image_recolor_opa(tick, LV_OPA_COVER, 0);

	turn_rows[index] = row;
	turn_ticks[index] = tick;
}

static void look_heading(const char *tag) {
	lv_obj_t *heading = lv_label_create(panel_body);
	lv_label_set_text(heading, tr(tag));
	lv_obj_set_width(heading, lv_pct(100));
	lv_obj_add_style(heading, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(heading, &font_ui_20, 0);
	lv_obj_set_style_margin_top(heading, 10, 0);
}

static void build_theme(void) {
	lv_obj_t *pills = NULL;
	settingsrow_pills(panel_body, "ebookreader_reading_theme", &pills);
	theme_pills[0] = settingsrow_pill(pills, "ebookreader_theme_paper", THEME_LIGHT, theme_cb);
	theme_pills[1] = settingsrow_pill(pills, "ebookreader_theme_sepia", THEME_SEPIA, theme_cb);
	theme_pills[2] = settingsrow_pill(pills, "ebookreader_theme_night", THEME_DARK, theme_cb);
	theme_refresh();

	look_heading("ebookreader_page_turn");
	turn_row(panel_body, TURN_INSTANT, &icon_ebook_turn_fast, "ebookreader_turn_instant");
	turn_row(panel_body, TURN_SLIDE, &icon_ebook_turn_slide, "ebookreader_turn_slide");
	turn_row(panel_body, TURN_VERTICAL, &icon_ebook_turn_vertical, "ebookreader_turn_vertical");

	turn_by_card = settingsrow_pills(panel_body, "ebookreader_turn_by", &pills);
	turn_by_pills[TURN_BY_SWIPE] = settingsrow_pill(pills, "ebookreader_turn_by_swipe", TURN_BY_SWIPE, turn_by_cb);
	turn_by_pills[TURN_BY_TAP] = settingsrow_pill(pills, "ebookreader_turn_by_tap", TURN_BY_TAP, turn_by_cb);
	turn_by_pills[TURN_BY_BOTH] = settingsrow_pill(pills, "ebookreader_turn_by_both", TURN_BY_BOTH, turn_by_cb);
	turn_refresh();

	settingsrow_toggle(panel_body, "ebookreader_keep_screen_on", &keep_on_switch, keep_on_cb);
	if (opt_keep_on) {
		lv_obj_add_state(keep_on_switch, LV_STATE_CHECKED);
	}

	// On the shelf's side this has a page of its own, with a preview; over a book
	// the strip itself is the preview.
	if (panel_body != menu_body) {
		return;
	}
	look_heading("ebooksettings_reading_bar");
	for (int i = 0; i < EBOOKBAR_COUNT; i++) {
		const char *tag = ebookbar_option_tag((ebookbar_option_t)i);
		if (i == EBOOKBAR_PROGRESS) {
			settingsrow_toggle_pills(panel_body, tag, strip_option_cb, &strip_switches[i], &strip_scope_row);
			for (int s = 0; s < EBOOKBAR_SCOPE_COUNT; s++) {
				strip_scopes[s] = settingsrow_pill(strip_scope_row, ebookbar_scope_tag((ebookbar_scope_t)s), s, strip_scope_cb);
			}
		} else {
			settingsrow_toggle(panel_body, tag, &strip_switches[i], strip_option_cb);
		}
		if (ebookbar_option((ebookbar_option_t)i)) {
			lv_obj_add_state(strip_switches[i], LV_STATE_CHECKED);
		}
	}
	strip_refresh();
}

// ---------------------------------------------------------------------------
// building the menu
// ---------------------------------------------------------------------------

// One of the things on the bar: the icon above, its name under it.
static lv_obj_t *bar_button(lv_obj_t *parent, const lv_image_dsc_t *icon, const char *tag, lv_event_cb_t cb,
							section_t which) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_size(btn, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(btn, 1);
	lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
	lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(btn, 14, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_ver(btn, 14, 0);
	lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(btn, 8, 0);
	lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);

	lv_obj_t *glyph = lv_image_create(btn);
	lv_image_set_src(glyph, icon);
	lv_obj_set_style_image_recolor(glyph, theme()->text_primary, 0);
	lv_obj_set_style_image_recolor_opa(glyph, LV_OPA_COVER, 0);
	remember_glyph(glyph);

	lv_obj_t *name = lv_label_create(btn);
	lv_label_set_text(name, tr(tag));
	lv_obj_add_style(name, &theme_style_text, 0);
	lv_obj_set_style_text_font(name, &font_ui_18, 0);
	return glyph;
}

static void build_menu(gui_config_t *cfg) {
	// The same veil the pop-overs put over a page, for the same reason: what is
	// underneath stays visible and every tap that misses the menu closes it.
	menu_veil = lv_obj_create(ebookreader_screen);
	lv_obj_remove_style_all(menu_veil);
	lv_obj_set_size(menu_veil, cfg->screen_width, cfg->screen_height);
	lv_obj_set_style_bg_color(menu_veil, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(menu_veil, LV_OPA_60, 0);
	lv_obj_set_clickable(menu_veil, true);
	lv_obj_set_scrollable(menu_veil, false);
	lv_obj_add_event_cb(menu_veil, menu_veil_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_hidden(menu_veil, true);

	// --- the bar along the bottom
	menu_bar = lv_obj_create(menu_veil);
	lv_obj_add_style(menu_bar, &theme_style_panel, 0);
	lv_obj_set_size(menu_bar, cfg->screen_width - 2 * MENU_INSET, LV_SIZE_CONTENT);
	lv_obj_align(menu_bar, LV_ALIGN_BOTTOM_MID, 0, -MENU_INSET);
	lv_obj_set_style_radius(menu_bar, 18, 0);
	lv_obj_set_style_border_width(menu_bar, 0, 0);
	lv_obj_set_style_shadow_width(menu_bar, 0, 0);
	lv_obj_set_style_pad_all(menu_bar, 10, 0);
	lv_obj_set_flex_flow(menu_bar, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(menu_bar, 8, 0);
	lv_obj_set_scrollable(menu_bar, false);

	lv_obj_t *icons = lv_obj_create(menu_bar);
	lv_obj_remove_style_all(icons);
	lv_obj_set_size(icons, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(icons, LV_FLEX_FLOW_ROW);
	lv_obj_set_scrollable(icons, false);
	bar_button(icons, &icon_ebook_chapter, "chapters", section_open, SECTION_CHAPTERS);
	bar_button(icons, &icon_ebook_font, "ebookreader_font_settings", section_open, SECTION_FONT);
	bar_button(icons, &icon_books_settings, "ebookreader_book_theme", section_open, SECTION_THEME);
	menu_mark = bar_button(icons, &icon_books_unmarked, "ebookreader_bookmark", bookmark_cb, SECTION_CHAPTERS);

	// Under the three, separated: leaving is not a fourth thing to look at
	// while reading, but it has to be somewhere and this is the only panel the
	// reader has.
	lv_obj_t *close_row = lv_btn_create(menu_bar);
	lv_obj_set_size(close_row, lv_pct(100), 68);
	// Same reason as the card below: on the light theme a card on a panel is
	// white on white, and the one row that has to be found is the one that is
	// not there.
	lv_obj_add_style(close_row, &theme_style_screen, 0);
	lv_obj_add_style(close_row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(close_row, 12, 0);
	lv_obj_set_style_border_width(close_row, 0, 0);
	lv_obj_set_style_shadow_width(close_row, 0, 0);
	lv_obj_add_event_cb(close_row, close_book_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *close_label = lv_label_create(close_row);
	lv_label_set_text(close_label, tr("ebookreader_close_the_book"));
	lv_obj_add_style(close_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(close_label, &font_ui_22, 0);
	lv_obj_center(close_label);

	// --- the card each of the three opens
	menu_card = lv_obj_create(menu_veil);
	// The background of a page and not of a panel, because what goes inside are
	// setting rows, and a setting row is drawn as a card: on the light theme
	// card and panel are the same white, and the rows vanish into the card they
	// sit on. Every other page in the player has that same relationship --
	// cards on the page colour -- so this is the shape, not a workaround.
	lv_obj_add_style(menu_card, &theme_style_screen, 0);
	lv_obj_set_size(menu_card, cfg->screen_width - 2 * MENU_INSET, cfg->screen_height * 3 / 4);
	lv_obj_center(menu_card);
	lv_obj_set_style_radius(menu_card, 18, 0);
	lv_obj_set_style_border_width(menu_card, 0, 0);
	lv_obj_set_style_shadow_width(menu_card, 0, 0);
	lv_obj_set_style_pad_all(menu_card, 12, 0);
	lv_obj_set_flex_flow(menu_card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(menu_card, 10, 0);
	// Only the body scrolls. Left scrollable the card scrolls too, and the
	// heading -- which carries the way back to the bar -- slides off the top.
	lv_obj_set_scrollable(menu_card, false);
	lv_obj_set_hidden(menu_card, true);

	lv_obj_t *header = lv_obj_create(menu_card);
	lv_obj_remove_style_all(header);
	lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(header, 10, 0);
	lv_obj_set_scrollable(header, false);

	lv_obj_t *back = lv_btn_create(header);
	lv_obj_set_size(back, 56, 56);
	lv_obj_set_style_bg_opa(back, LV_OPA_TRANSP, 0);
	lv_obj_add_style(back, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(back, 0, 0);
	lv_obj_set_style_shadow_width(back, 0, 0);
	lv_obj_add_event_cb(back, section_back_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *chev = lv_image_create(back);
	lv_image_set_src(chev, &icon_chevron_left);
	lv_obj_center(chev);
	lv_obj_set_style_image_recolor(chev, theme()->text_primary, 0);
	lv_obj_set_style_image_recolor_opa(chev, LV_OPA_COVER, 0);
	remember_glyph(chev);

	menu_heading = lv_label_create(header);
	lv_label_set_text(menu_heading, "");
	lv_obj_add_style(menu_heading, &theme_style_text, 0);
	lv_obj_set_style_text_font(menu_heading, &font_ui_24, 0);
	lv_obj_set_flex_grow(menu_heading, 1);

	menu_tabs = pill_bed(header);
	static const char *const TABS[2] = {"chapters", "bookmarks"};
	for (int i = 0; i < 2; i++) {
		lv_obj_t *pill = lv_btn_create(menu_tabs);
		lv_obj_remove_style_all(pill);
		lv_obj_set_size(pill, LV_SIZE_CONTENT, 42);
		lv_obj_set_style_radius(pill, 21, 0);
		lv_obj_set_style_pad_hor(pill, 20, 0);
		lv_obj_add_event_cb(pill, tab_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_t *label = lv_label_create(pill);
		lv_label_set_text(label, tr(TABS[i]));
		lv_obj_set_style_text_font(label, &font_ui_20, 0);
		lv_obj_center(label);
	}
	menu_tabs_refresh();

	menu_reset = lv_btn_create(header);
	lv_obj_remove_style_all(menu_reset);
	lv_obj_set_size(menu_reset, LV_SIZE_CONTENT, 48);
	lv_obj_set_style_pad_hor(menu_reset, 10, 0);
	lv_obj_add_event_cb(menu_reset, text_reset_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *reset = lv_label_create(menu_reset);
	lv_label_set_text(reset, tr("reset"));
	lv_obj_set_style_text_font(reset, &font_ui_22, 0);
	lv_obj_set_style_text_color(menu_reset, theme()->accent_text, 0);
	lv_obj_center(reset);

	menu_body = lv_obj_create(menu_card);
	lv_obj_remove_style_all(menu_body);
	// Whatever the heading leaves, not the whole card: a full height here is a
	// body taller than the room it sits in, which is what makes a card scroll
	// when only its list should.
	lv_obj_set_width(menu_body, lv_pct(100));
	lv_obj_set_flex_grow(menu_body, 1);
	lv_obj_set_flex_flow(menu_body, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(menu_body, 8, 0);
	lv_obj_set_style_pad_right(menu_body, 6, 0);
	// The rest of a long chapter list arrives as it is scrolled to; the handler
	// leaves every other section alone.
	lv_obj_add_event_cb(menu_body, chapters_scrolled_cb, LV_EVENT_SCROLL, NULL);
}

// The page of a book wants the whole panel: the clock and the battery are
// forty-four rows of something else to look at, and the chevron sits exactly
// where the first line of text begins. Both come back when the book is put
// down.
// The path of the book on the page. It outlives the book: a page opened from the
// control centre closes the book, and Back has to find it again.
static char reading_path[800];
static bool open_book(const char *path);

static void leave_empty_page(void *unused) {
	(void)unused;
	if (!book && lv_screen_active() == ebookreader_screen) {
		back_btn_cb(NULL);
	}
}

static void reader_loaded_cb(lv_event_t *e) {
	(void)e;
	if (!book && !(reading_path[0] && open_book(reading_path))) {
		lv_async_call(leave_empty_page, NULL); // the card is gone, or the file
		return;
	}
	topbar_set_hidden(true);
	back_btn_force_hidden(true);
}

// The player's sheet slides over a page without the page being left.
void ebookreader_covered(bool covered) {
	if (book && lv_screen_active() == ebookreader_screen) {
		back_btn_force_hidden(!covered);
		if (!covered) {
			topbar_set_hidden(true);
		}
	}
}

// Before the page that comes next is put up: the shelf reads the log as it
// arrives, and it arrives before this one is told it has gone.
static void reader_leaving_cb(lv_event_t *e) {
	(void)e;
	if (book && log_running) {
		log_page(false);
		log_write();
	}
	log_running = false;
}

static void reader_unloaded_cb(lv_event_t *e) {
	(void)e;
	back_btn_force_hidden(false);
	topbar_set_hidden(false);


	// Everything the book owns goes here, and in this order: the objects that
	// point at the fonts first, then the fonts, then the book. The other way
	// round is a label drawing from a face that has been destroyed.
	lv_anim_delete(page_box, NULL);
	lv_anim_delete(page_spare, NULL);
	turning = false;
	walk_reset();
	if (page_box) {
		lv_obj_clean(page_box);
	}
	if (page_spare) {
		lv_obj_clean(page_spare);
	}
	menu_close();
	ebookfonts_close();
	if (book) {
		position_save();
		ebook_log_memory(book, "before closing");
		ebook_close(book);
		book = NULL;
		ebook_log_memory(NULL, "closed");
	}
	power_hold_screen_for_book(false);
}

// Where the next open should land, when it is not "wherever it was left". Set
// by ebookreader_open_at() and consumed by the open it belongs to: a bookmark
// names a place, and the place has to survive the call that opens the book.
static bool want_position;
static uint32_t want_spine, want_block, want_offset;

void ebookreader_open_at(const char *path, uint32_t spine, uint32_t block, uint32_t offset) {
	want_position = true;
	want_spine = spine;
	want_block = block;
	want_offset = offset;
	ebookreader_open(path);
}

void ebookreader_open(const char *path) {
	if (path && path[0] && open_book(path)) {
		switch_screen(ebookreader_screen);
	}
}

static void look_options_load(void) {
	config_store_t *store = config_ebook_store();
	long theme_saved = config_store_get_int(store, "ebook", "theme", THEME_LIGHT);
	opt_theme = theme_saved >= 0 && theme_saved <= THEME_DARK ? (reader_theme_t)theme_saved : THEME_LIGHT;
	long turn = config_store_get_int(store, "ebook", "turn", TURN_INSTANT);
	opt_turn = turn >= 0 && turn <= TURN_VERTICAL ? (turn_mode_t)turn : TURN_INSTANT;
	long by = config_store_get_int(store, "ebook", "turn_by", TURN_BY_BOTH);
	opt_turn_by = by >= 0 && by < TURN_BY_COUNT ? (turn_by_t)by : TURN_BY_BOTH;
	opt_keep_on = config_store_get_int(store, "ebook", "keep_screen_on", 1) != 0;
}

static bool open_book(const char *path) {
	log_running = false; // until the new book is on its page
	if (book) {
		ebook_close(book);
		book = NULL;
	}

	book = ebook_open(path);
	if (!book) {
		want_position = false; // it was for this open and this open is not happening
		gui_notify_popup(ebook_open_was_locked() ? "ebookreader_open_locked" : "ebookreader_open_failed");
		return false;
	}
	if (path != reading_path) {
		snprintf(reading_path, sizeof(reading_path), "%s", path);
	}
	marks_load();

	text_options_load();
	ebookfonts_set_word_space(opt_word);
	look_options_load();

	tategaki = ebook_is_vertical(book);
	ebookfonts_open(g_cfg->sd_root_path, opt_size, ebook_is_japanese(book), opt_family);

	// The strip may have grown or shrunk since the last book: its options live
	// on their own page, reached from the shelf, so they can change while no
	// book is open.
	int32_t box_h = (int32_t)g_cfg->screen_height - bar_space();
	lv_obj_set_height(page_box, box_h);
	lv_obj_set_height(page_spare, box_h);
	lv_obj_set_style_pad_all(page_box, opt_margin, 0);
	lv_obj_set_style_pad_all(page_spare, opt_margin, 0);
	lv_obj_set_x(page_box, 0);
	lv_obj_set_x(page_spare, (int32_t)g_cfg->screen_width);
	turning = false;
	if (turn_mode() == TURN_VERTICAL) {
		lv_obj_set_scrollable(page_box, true);
	} else {
		lv_obj_set_scrollable(page_box, false);
	}

	uint32_t spine, block, offset;
	if (want_position) {
		spine = want_spine;
		block = want_block;
		offset = want_offset;
	} else {
		position_load(path, &spine, &block, &offset);
	}
	want_position = false;
	if (spine >= ebook_spine_count(book)) {
		spine = 0;
		block = offset = 0;
	}
	if (!load_chapter(spine, block, offset)) {
		load_chapter(0, 0, 0);
	}

	// A page of a book is looked at for minutes without a finger touching the
	// glass, which is exactly what the screen timeout is for -- so it is held
	// off while the reader is up.
	power_hold_screen_for_book(opt_keep_on);
	log_since = lv_tick_get();
	log_ms = log_pages = 0;
	log_scrolled = 0;
	log_running = true;
	log_write(); // it is the book read last from now on
	return true;
}

// The two page boxes are identical and built by the same lines, because the
// slide swaps them and a difference between them would be a difference that
// appears every other turn.
static lv_obj_t *make_page_box(gui_config_t *cfg) {
	lv_obj_t *box = lv_obj_create(ebookreader_screen);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, cfg->screen_width, cfg->screen_height - bar_space());
	lv_obj_set_pos(box, 0, 0);
	lv_obj_set_style_pad_all(box, opt_margin, 0);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_clickable(box, true);
	lv_obj_add_event_cb(box, page_pressed_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(box, page_pressed_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(box, page_pressed_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(box, page_pressed_cb, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_add_event_cb(box, vertical_scrolled_cb, LV_EVENT_SCROLL_END, NULL);
	return box;
}

// ---------------------------------------------------------------------------
// the same Text and Settings, reached from the shelf (R1 fork 1.5.10)
//
// The rows are the ones the menu over a book shows, built by the same code, with
// no book open. Built as the page is shown and taken down as it goes, because
// there is one set of them.
// ---------------------------------------------------------------------------

lv_obj_t *ebooktext_screen;
lv_obj_t *ebooklook_screen;
static lv_obj_t *text_list;
static lv_obj_t *look_list;
static lv_obj_t *outside_reset;

#define SAMPLE_H 210

static void sample_refresh(void) {
	if (!sample_paper) {
		return;
	}
	lv_obj_clean(sample_paper);
	lv_obj_set_style_bg_color(sample_paper, paper_colour(), 0);
	int32_t width = (int32_t)g_cfg->screen_width - 2 * g_cfg->padding - 2 * opt_margin;
	lv_obj_set_style_pad_hor(sample_paper, opt_margin, 0);
	const lv_font_t *face = ebookfonts_face(false, false);
	static const char *const TAGS[2] = {"ebookreader_sample_1", "ebookreader_sample_2"};
	for (int i = 0; i < 2; i++) {
		const char *text = tr(TAGS[i]);
		lv_obj_t *para = NULL;
		if (opt_align == ALIGN_JUSTIFY && justify_can(text, (uint32_t)strlen(text))) {
			justify_run_t run = {.text = text, .length = (uint32_t)strlen(text), .font = face};
			para = justify_create(sample_paper, &run, 1, width, opt_line, ink_colour(), true);
		}
		if (!para) {
			para = lv_label_create(sample_paper);
			lv_obj_set_width(para, width);
			lv_label_set_text(para, text);
			lv_obj_set_style_text_font(para, face, 0);
			lv_obj_set_style_text_color(para, ink_colour(), 0);
			lv_obj_set_style_text_line_space(para, opt_line, 0);
			lv_obj_set_style_text_align(para,
										opt_align == ALIGN_CENTRE  ? LV_TEXT_ALIGN_CENTER
										: opt_align == ALIGN_RIGHT ? LV_TEXT_ALIGN_RIGHT
																   : LV_TEXT_ALIGN_LEFT,
										0);
		}
		lv_obj_set_style_margin_bottom(para, opt_size * 2 / 3 * opt_para, 0);
	}
}

static void text_page_shown_cb(lv_event_t *e) {
	(void)e;
	if (book) {
		return; // not reachable with a book on the page; its panel owns the rows
	}
	text_options_load();
	look_options_load();
	ebookfonts_set_word_space(opt_word);
	ebookfonts_open(g_cfg->sd_root_path, opt_size, false, opt_family);
	lv_obj_clean(text_list);
	text_panel_forget();
	panel_body = text_list;
	lv_obj_set_style_text_color(outside_reset, theme()->accent_text, 0);
	build_font();
	sample_refresh();
	lv_obj_scroll_to_y(text_list, 0, LV_ANIM_OFF);
}

static void text_page_gone_cb(lv_event_t *e) {
	(void)e;
	lv_obj_clean(sample_paper);
	lv_obj_clean(text_list);
	if (!book) {
		text_panel_forget();
		ebookfonts_close();
	}
}

static void look_page_shown_cb(lv_event_t *e) {
	(void)e;
	if (book) {
		return;
	}
	look_options_load();
	lv_obj_clean(look_list);
	look_panel_forget();
	panel_body = look_list;
	build_theme();
	lv_obj_scroll_to_y(look_list, 0, LV_ANIM_OFF);
}

static void look_page_gone_cb(lv_event_t *e) {
	(void)e;
	lv_obj_clean(look_list);
	if (!book) {
		look_panel_forget();
	}
}

static lv_obj_t *page_list(lv_obj_t *screen, gui_config_t *cfg, int32_t top) {
	lv_obj_t *list = lv_obj_create(screen);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list, cfg->screen_width, (int32_t)cfg->screen_height - top);
	lv_obj_set_pos(list, 0, top);
	lv_obj_set_style_pad_hor(list, cfg->padding, 0);
	lv_obj_set_style_pad_top(list, 12, 0);
	lv_obj_set_style_pad_bottom(list, cfg->padding, 0);
	lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list, 8, 0);
	lv_obj_set_scroll_dir(list, LV_DIR_VER);
	switcher_attach_back_gesture(screen);
	switcher_attach_back_gesture(list);
	player_sheet_attach_drag(list, true);
	return list;
}

static void outside_pages_init(gui_config_t *cfg) {
	int32_t top = settingsrow_content_top(cfg);

	ebooktext_screen = lv_obj_create(NULL);
	lv_obj_add_style(ebooktext_screen, &theme_style_screen, 0);
	settingsrow_title_corner_slots(settingsrow_title(ebooktext_screen, cfg, "ebookreader_font_settings"), cfg, 2);
	lv_obj_t *reset_btn = lv_btn_create(ebooktext_screen);
	lv_obj_remove_style_all(reset_btn);
	lv_obj_set_size(reset_btn, LV_SIZE_CONTENT, 56);
	lv_obj_set_style_pad_hor(reset_btn, 10, 0);
	lv_obj_align(reset_btn, LV_ALIGN_TOP_RIGHT, -cfg->padding, cfg->padding + cfg->top_bar_height);
	lv_obj_add_event_cb(reset_btn, text_reset_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *reset = lv_label_create(reset_btn);
	lv_label_set_text(reset, tr("reset"));
	lv_obj_set_style_text_font(reset, &font_ui_22, 0);
	outside_reset = reset;
	lv_obj_center(reset);

	sample_paper = lv_obj_create(ebooktext_screen);
	lv_obj_remove_style_all(sample_paper);
	lv_obj_set_size(sample_paper, (int32_t)cfg->screen_width - 2 * cfg->padding, SAMPLE_H);
	lv_obj_set_pos(sample_paper, cfg->padding, top);
	lv_obj_set_style_bg_opa(sample_paper, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(sample_paper, 12, 0);
	lv_obj_set_style_pad_ver(sample_paper, 14, 0);
	lv_obj_set_scrollable(sample_paper, false);
	lv_obj_set_flex_flow(sample_paper, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_event_bubble(sample_paper, true);
	text_list = page_list(ebooktext_screen, cfg, top + SAMPLE_H);
	lv_obj_add_event_cb(ebooktext_screen, text_page_shown_cb, LV_EVENT_SCREEN_LOAD_START, NULL);
	lv_obj_add_event_cb(ebooktext_screen, text_page_gone_cb, LV_EVENT_SCREEN_UNLOADED, NULL);

	ebooklook_screen = lv_obj_create(NULL);
	lv_obj_add_style(ebooklook_screen, &theme_style_screen, 0);
	settingsrow_title(ebooklook_screen, cfg, "ebookreader_book_theme");
	look_list = page_list(ebooklook_screen, cfg, top);
	lv_obj_add_event_cb(ebooklook_screen, look_page_shown_cb, LV_EVENT_SCREEN_LOAD_START, NULL);
	lv_obj_add_event_cb(ebooklook_screen, look_page_gone_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
}

void ebookreader_init(gui_config_t *cfg) {
	g_cfg = cfg;

	ebookreader_screen = lv_obj_create(NULL);
	lv_obj_remove_style_all(ebookreader_screen);
	lv_obj_set_size(ebookreader_screen, cfg->screen_width, cfg->screen_height);
	lv_obj_set_scrollable(ebookreader_screen, false);

	page_box = make_page_box(cfg);
	page_spare = make_page_box(cfg);
	lv_obj_set_x(page_spare, (int32_t)cfg->screen_width);

	// Where the pages are counted: laid out like the others but never shown,
	// parked a whole screen to the left, past where the slide ever goes.
	count_box = lv_obj_create(ebookreader_screen);
	lv_obj_remove_style_all(count_box);
	lv_obj_set_size(count_box, cfg->screen_width, cfg->screen_height - bar_space());
	lv_obj_set_pos(count_box, -2 * (int32_t)cfg->screen_width, 0);
	lv_obj_set_scrollable(count_box, false);
	lv_obj_set_clickable(count_box, false);
	lv_obj_set_flex_flow(count_box, LV_FLEX_FLOW_COLUMN);
	count_timer = lv_timer_create(count_timer_cb, 1, NULL);
	lv_timer_pause(count_timer);

	ribbon = lv_obj_create(ebookreader_screen);
	lv_obj_remove_style_all(ribbon);
	lv_obj_set_size(ribbon, RIBBON_W, RIBBON_H);
	lv_obj_align(ribbon, LV_ALIGN_TOP_RIGHT, -4, 0);
	lv_obj_set_clickable(ribbon, false);
	lv_obj_add_event_cb(ribbon, ribbon_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	lv_obj_set_hidden(ribbon, true);

	lv_obj_t *strip = lv_obj_create(ebookreader_screen);
	lv_obj_remove_style_all(strip);
	lv_obj_set_size(strip, cfg->screen_width, PULL_STRIP_H);
	lv_obj_set_pos(strip, 0, 0);
	lv_obj_set_scrollable(strip, false);
	lv_obj_set_clickable(strip, true);
	lv_obj_add_event_cb(strip, pull_strip_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(strip, pull_strip_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(strip, pull_strip_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(strip, pull_strip_cb, LV_EVENT_PRESS_LOST, NULL);

	ebookbar_create(&status_bar, ebookreader_screen, cfg->screen_width);
	lv_obj_align(status_bar.root, LV_ALIGN_BOTTOM_MID, 0, -6);

	build_menu(cfg);
	outside_pages_init(cfg);

	// No switcher_attach_back_gesture() here, deliberately: the swipe-back and
	// the page turn are the same gesture, and the page turn is the one a reader
	// makes a thousand times an hour. Leaving is close_book_cb().
	theme_register_refresh(menu_theme_refresh);

	lv_obj_add_event_cb(ebookreader_screen, reader_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(ebookreader_screen, reader_leaving_cb, LV_EVENT_SCREEN_UNLOAD_START, NULL);
	lv_obj_add_event_cb(ebookreader_screen, reader_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
}
