#include "ebookpage.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/system/ebook/booksrc.h"
#include "src/system/ebook/bookmarks.h"
#include "src/system/ebook/booklib.h"
#include "src/system/ebook/ebook.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/ebook/bookicons.h"
#include "src/gui/ebook/bookstats.h"
#include "src/gui/ebook/ebookcovers.h"
#include "src/gui/ebook/ebookmarkspage.h"
#include "src/gui/ebook/ebookreader.h"
#include "src/gui/ebook/ebooksettings.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/icons.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"

lv_obj_t *ebookpage_screen;

// ---------------------------------------------------------------------------
// The shelf (R1 fork 1.5.8: continue card, filters, sorting, covers or list,
// a sheet of actions on a held book)
//
// Every book (see booksrc.h) in the Ebook folder at the root of the card.
//
// What a book is called, who wrote it and how far it has been read come from
// booklib, so the shelf can be put in order without opening anything. A book
// that is not in there yet shows its file name; the worker that fetches the
// covers opens it once, after the covers on screen, and the shelf is put in
// order again when the last of them is in.
//
// The covers come in behind the page, for the books on screen only (see
// ebookcovers.h), and the tiles themselves are built a few screens at a time as
// the page is scrolled.
// ---------------------------------------------------------------------------

#define SHELF_MAX 300
#define COLUMNS 3
#define TILE_GAP 15
#define COVER_RATIO_NUM 3 // covers are drawn 2:3, the shape of a paperback
#define COVER_RATIO_DEN 2
#define LIST_COVER_W 52
#define LIST_COVER_H 78
#define CONT_COVER_W 84
#define CONT_COVER_H 126
#define SHEET_COVER_W 72
#define SHEET_COVER_H 108
#define LINE_H 6 // a progress line

// How many tiles go up at first, and how many more each time the end of what
// is there comes near.
#define BUILD_FIRST 24
#define BUILD_MORE 24

typedef enum { SORT_READ, SORT_TITLE, SORT_AUTHOR, SORT_SERIES, SORT_ADDED, SORT_COUNT } sort_t;
typedef enum { VIEW_COVERS, VIEW_LIST, VIEW_COUNT } view_t;
typedef enum { SHOW_ALL, SHOW_READING, SHOW_TO_READ, SHOW_FINISHED, SHOW_COUNT } filter_t;

typedef struct {
	book_info_t info; // info.title is never empty here: the file name stands in
	bool unknown;	  // booklib has not got it yet, or has another edition
	int32_t spine;	  // where the reading was left, for one it has not got
	bool shown;		  // passes the filter
	lv_obj_t *tile;
	lv_obj_t *image;
	lv_obj_t *label;
	// Its own allocation: LVGL keeps the address, and the shelf moves when it
	// is sorted.
	cover_image_t *cover;
} shelf_entry_t;

static gui_config_t *g_cfg;
static lv_obj_t *page_container; // the scroller: what "on screen" is measured against
static lv_obj_t *cont_holder;	 // the continue card goes in here
static lv_obj_t *filter_row;
static lv_obj_t *filter_pills[SHOW_COUNT];
static lv_obj_t *sort_btn;
static lv_obj_t *grid;
static lv_obj_t *empty_note;

static shelf_entry_t *shelf;
static int shelf_count;
static int shown_count; // the first ones of the shelf, once arranged
static int built;		// of those, the ones that have a tile
static int cover_w, cover_h;
static char shelf_dir[512];
static uint32_t covers_token;

static sort_t sort_by = SORT_READ;
static view_t view = VIEW_COVERS;
static filter_t filter = SHOW_ALL;

// The card at the top, about the book read last.
static lv_obj_t *cont_image;
static char cont_file[256];
static cover_image_t *cont_cover;

// The dimmed layer with the sort menu or a book's sheet on it. The shelf is not
// put in another order while it is up.
static lv_obj_t *veil;
static bool rearrange_later;

static void show_shelf(void);

static void entry_path(const char *file, char *out, size_t size) { snprintf(out, size, "%s/%s", shelf_dir, file); }

static bool dragging(void) { return player_sheet_drag_active() || switcher_back_drag_active(); }

static filter_t entry_state(const book_info_t *info) {
	return info->finished ? SHOW_FINISHED : info->last_read > 0 ? SHOW_READING : SHOW_TO_READ;
}

void book_time_text(long seconds, char *out, size_t size) {
	long h = seconds / 3600, m = seconds / 60 % 60;
	if (h > 0) {
		snprintf(out, size, "%ld h %02ld min", h, m);
	} else {
		snprintf(out, size, "%ld min", m);
	}
}

// ---------------------------------------------------------------------------
// putting them in order
// ---------------------------------------------------------------------------

// The next letter of a name as it is sorted: small, and without the marks of
// the Latin alphabets, so that Vietnamese and French titles fall where a reader
// looks for them and not after Z.
static unsigned next_letter(const char **p) {
	const unsigned char *s = (const unsigned char *)*p;
	unsigned c = s[0];
	int len = 1;
	if (c >= 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
		c = (c & 7u) << 18 | (s[1] & 63u) << 12 | (s[2] & 63u) << 6 | (s[3] & 63u);
		len = 4;
	} else if (c >= 0xE0 && c < 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
		c = (c & 15u) << 12 | (s[1] & 63u) << 6 | (s[2] & 63u);
		len = 3;
	} else if (c >= 0xC0 && c < 0xE0 && (s[1] & 0xC0) == 0x80) {
		c = (c & 31u) << 6 | (s[1] & 63u);
		len = 2;
	}
	*p += c ? len : 0;

	if (c < 0x80) {
		return (unsigned)tolower((int)c);
	}
	if (c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7) {
		unsigned low = c >= 0xE0 ? c - 0x20 : c;
		return low <= 0xC6 ? 'a' : low == 0xC7 ? 'c' : low <= 0xCB ? 'e' : low <= 0xCF ? 'i' : low == 0xD0 ? 'd'
			   : low == 0xD1 ? 'n' : low <= 0xD8 ? 'o' : low <= 0xDC ? 'u' : low == 0xDD || c == 0xFF ? 'y' : 's';
	}
	if (c >= 0x1EA0 && c <= 0x1EF9) {
		return c <= 0x1EB7 ? 'a' : c <= 0x1EC7 ? 'e' : c <= 0x1ECB ? 'i' : c <= 0x1EE3 ? 'o' : c <= 0x1EF1 ? 'u' : 'y';
	}
	switch (c) {
	case 0x102: case 0x103: return 'a';
	case 0x110: case 0x111: return 'd';
	case 0x128: case 0x129: return 'i';
	case 0x168: case 0x169: case 0x1AF: case 0x1B0: return 'u';
	case 0x1A0: case 0x1A1: return 'o';
	default: return c;
	}
}

static int compare_names(const char *a, const char *b) {
	for (;;) {
		unsigned x = next_letter(&a), y = next_letter(&b);
		if (x != y) {
			return x < y ? -1 : 1;
		}
		if (!x) {
			return 0;
		}
	}
}

// A name that is missing goes last.
static int compare_groups(const char *a, const char *b) {
	if (!a[0] || !b[0]) {
		return (a[0] ? 0 : 1) - (b[0] ? 0 : 1);
	}
	return compare_names(a, b);
}

static int compare_series(const book_info_t *a, const book_info_t *b) {
	int c = compare_groups(a->series, b->series);
	return c ? c : a->number < b->number ? -1 : a->number > b->number ? 1 : 0;
}

static int compare_entries(const void *pa, const void *pb) {
	const shelf_entry_t *ea = pa, *eb = pb;
	const book_info_t *a = &ea->info, *b = &eb->info;
	if (ea->shown != eb->shown) {
		return ea->shown ? -1 : 1;
	}
	int c = 0;
	switch (sort_by) {
	case SORT_READ:
		c = a->last_read > b->last_read ? -1 : a->last_read < b->last_read ? 1 : 0;
		break;
	case SORT_ADDED:
		c = a->added > b->added ? -1 : a->added < b->added ? 1 : 0;
		break;
	case SORT_AUTHOR:
		c = compare_groups(a->author, b->author);
		if (!c) {
			c = compare_series(a, b);
		}
		break;
	case SORT_SERIES:
		c = compare_series(a, b);
		break;
	default:
		break;
	}
	if (!c) {
		c = compare_names(a->title, b->title);
	}
	return c ? c : strcmp(a->file, b->file);
}

// ---------------------------------------------------------------------------
// small pieces
// ---------------------------------------------------------------------------

// A plain box for layout that lets every press through to what is under it.
static lv_obj_t *box(lv_obj_t *parent, lv_flex_flow_t flow) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(b, flow);
	lv_obj_set_scrollable(b, false);
	lv_obj_set_clickable(b, false);
	lv_obj_set_event_bubble(b, true);
	return b;
}

// One line of text, cut with dots at the width it is given.
static lv_obj_t *line_label(lv_obj_t *parent, const char *text, const lv_font_t *font, bool dim) {
	lv_obj_t *label = lv_label_create(parent);
	lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
	lv_obj_set_size(label, lv_pct(100), lv_font_get_line_height(font));
	lv_obj_add_style(label, dim ? &theme_style_text_dim : &theme_style_text, 0);
	lv_obj_set_style_text_font(label, font, 0);
	lv_label_set_text(label, text);
	return label;
}

static void progress_line(lv_obj_t *parent, int percent) {
	lv_obj_t *track = lv_obj_create(parent);
	lv_obj_remove_style_all(track);
	lv_obj_set_size(track, lv_pct(100), LINE_H);
	lv_obj_set_style_radius(track, LINE_H / 2, 0);
	lv_obj_set_style_bg_color(track, theme()->text_secondary, 0);
	lv_obj_set_style_bg_opa(track, LV_OPA_20, 0);
	lv_obj_set_clickable(track, false);
	lv_obj_set_scrollable(track, false);
	if (percent > 0) {
		lv_obj_t *fill = lv_obj_create(track);
		lv_obj_remove_style_all(fill);
		lv_obj_set_size(fill, lv_pct(percent > 100 ? 100 : percent < 3 ? 3 : percent), LINE_H);
		lv_obj_set_style_radius(fill, LINE_H / 2, 0);
		lv_obj_add_style(fill, &theme_style_fill_bg, 0);
		lv_obj_set_clickable(fill, false);
	}
}

// Where a cover goes: a card with a book on it until the picture is in, and
// for good when the book has none.
static lv_obj_t *cover_plate(lv_obj_t *parent, int w, int h, const lv_image_dsc_t *glyph, lv_obj_t **image) {
	lv_obj_t *plate = lv_obj_create(parent);
	lv_obj_remove_style_all(plate);
	lv_obj_set_size(plate, w, h);
	lv_obj_set_style_bg_color(plate, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(plate, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(plate, 6, 0);
	lv_obj_set_scrollable(plate, false);
	lv_obj_set_clickable(plate, false);

	lv_obj_t *mark = lv_image_create(plate);
	lv_image_set_src(mark, glyph);
	lv_obj_center(mark);
	lv_obj_set_style_image_recolor(mark, theme()->text_secondary, 0);
	lv_obj_set_style_image_recolor_opa(mark, LV_OPA_COVER, 0);
	lv_obj_set_style_image_opa(mark, LV_OPA_50, 0);

	*image = lv_image_create(plate);
	lv_obj_center(*image);
	lv_obj_set_hidden(*image, true);
	return plate;
}

static void put_cover(lv_obj_t *image, const cover_image_t *cover) {
	if (image && cover) {
		lv_image_set_src(image, &cover->dsc);
		lv_obj_set_hidden(image, false);
	}
}

static void drop_cover(cover_image_t **cover) {
	if (*cover) {
		cover_free(*cover);
		free(*cover);
		*cover = NULL;
	}
}

// "Sherlock Holmes 5", or without the number when the book gives none.
static void series_text(const book_info_t *info, const char *format, char *out, size_t size) {
	if (info->number > 0) {
		char number[24];
		snprintf(number, sizeof(number), "%g", info->number);
		snprintf(out, size, format, info->series, number);
	} else {
		snprintf(out, size, "%s", info->series);
	}
}

static void open_file(const char *file) {
	char path[800];
	entry_path(file, path, sizeof(path));
	ebookreader_open(path);
}

// ---------------------------------------------------------------------------
// the dimmed layer
// ---------------------------------------------------------------------------

static void veil_close(void) {
	if (!veil) {
		return;
	}
	lv_obj_t *gone = veil;
	veil = NULL;
	lv_obj_set_hidden(gone, true);
	lv_obj_delete_async(gone); // often from an event of something on it
	if (rearrange_later) {
		rearrange_later = false;
		show_shelf();
	}
}

static void veil_clicked_cb(lv_event_t *e) {
	if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
		veil_close();
	}
}

static lv_obj_t *veil_open(int width) {
	veil_close();
	veil = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(veil);
	lv_obj_set_size(veil, lv_pct(100), lv_pct(100));
	lv_obj_set_style_bg_color(veil, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(veil, LV_OPA_60, 0);
	lv_obj_set_scrollable(veil, false);
	lv_obj_set_clickable(veil, true);
	lv_obj_add_event_cb(veil, veil_clicked_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *card = lv_obj_create(veil);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, width, LV_SIZE_CONTENT);
	lv_obj_set_style_radius(card, 18, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(card, false);
	return card;
}

// A row of either: an icon, a name, and for the menu a mark on the chosen one.
static void veil_row(lv_obj_t *parent, const lv_image_dsc_t *icon, const char *tag, int height, bool boxed, bool checked,
					 lv_event_cb_t cb, int value) {
	lv_obj_t *row = lv_btn_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), height);
	if (boxed) {
		lv_obj_add_style(row, &theme_style_card, 0);
	}
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_pad_all(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_style_pad_column(row, 16, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, (void *)(intptr_t)value);

	lv_obj_t *glyph = lv_image_create(row);
	lv_image_set_src(glyph, icon);
	lv_obj_add_style(glyph, &theme_style_icon, 0);

	lv_obj_t *label = line_label(row, tr(tag), &font_ui_24, false);
	lv_obj_set_flex_grow(label, 1);

	if (checked) {
		lv_obj_t *mark = lv_image_create(row);
		lv_image_set_src(mark, &icon_check);
		lv_obj_set_style_image_recolor(mark, theme()->accent_text, 0);
		lv_obj_set_style_image_recolor_opa(mark, LV_OPA_COVER, 0);
	}
}

// ---------------------------------------------------------------------------
// the sort menu
// ---------------------------------------------------------------------------

static void sort_chosen_cb(lv_event_t *e) {
	sort_by = (sort_t)(intptr_t)lv_event_get_user_data(e);
	config_store_set_int(config_ebook_store(), "ebook", "shelf_sort", (long)sort_by);
	config_store_save(config_ebook_store());
	rearrange_later = true;
	veil_close();
	lv_obj_scroll_to_y(page_container, 0, LV_ANIM_OFF);
}

static void view_chosen_cb(lv_event_t *e) {
	view_t want = (view_t)(intptr_t)lv_event_get_user_data(e);
	if (want != view) {
		view = want;
		config_store_set_int(config_ebook_store(), "ebook", "shelf_view", (long)view);
		config_store_save(config_ebook_store());
		// The other size.
		lv_obj_clean(grid);
		built = 0;
		for (int i = 0; i < shelf_count; i++) {
			shelf[i].tile = shelf[i].image = shelf[i].label = NULL;
			drop_cover(&shelf[i].cover);
		}
		rearrange_later = true;
	}
	veil_close();
	lv_obj_scroll_to_y(page_container, 0, LV_ANIM_OFF);
}

static void menu_heading(lv_obj_t *card, const char *tag) {
	lv_obj_t *label = line_label(card, tr(tag), &font_ui_20_bold, true);
	lv_obj_set_style_pad_left(label, 16, 0);
	lv_obj_set_style_margin_top(label, 8, 0);
	lv_obj_set_style_margin_bottom(label, 4, 0);
}

static void sort_clicked_cb(lv_event_t *e) {
	if (dragging()) {
		return;
	}
	static const char *const SORT_TAGS[SORT_COUNT] = {
		"books_sort_read", "books_sort_title", "books_sort_author", "books_sort_series", "books_sort_added",
	};
	const lv_image_dsc_t *const icons[SORT_COUNT] = {
		&icon_books_history, &icon_books_title, &icon_books_author, &icon_books_series, &icon_books_added,
	};
	lv_obj_t *anchor = lv_event_get_current_target(e);
	lv_obj_t *card = veil_open(300);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_pad_all(card, 6, 0);
	menu_heading(card, "books_sort_by");
	for (int i = 0; i < SORT_COUNT; i++) {
		veil_row(card, icons[i], SORT_TAGS[i], 52, false, i == (int)sort_by, sort_chosen_cb, i);
	}
	menu_heading(card, "books_view");
	veil_row(card, &icon_books_covers, "books_view_covers", 52, false, view == VIEW_COVERS, view_chosen_cb, VIEW_COVERS);
	veil_row(card, &icon_books_list, "books_view_list", 52, false, view == VIEW_LIST, view_chosen_cb, VIEW_LIST);

	// Under the button, or as low as it goes.
	lv_area_t a;
	lv_obj_get_coords(anchor, &a);
	lv_obj_update_layout(card);
	int y = a.y2 + 8;
	int lowest = (int)g_cfg->screen_height - lv_obj_get_height(card) - 10;
	lv_obj_set_pos(card, a.x2 + 1 - 300, y < lowest ? y : lowest > 10 ? lowest : 10);
}

// ---------------------------------------------------------------------------
// a held book
// ---------------------------------------------------------------------------

typedef enum { ACT_CONTINUE, ACT_FINISHED, ACT_BOOKMARKS, ACT_START_OVER } action_t;

// The book the sheet is about, copied: the shelf may be another one by the
// time something on it is tapped.
static book_info_t held;

static void start_over_confirmed(void *user) {
	(void)user;
	char path[800];
	entry_path(held.file, path, sizeof(path));
	booklib_start_over(held.file);
	ebookreader_open_at(path, 0, 0, 0);
}

static void action_cb(lv_event_t *e) {
	action_t action = (action_t)(intptr_t)lv_event_get_user_data(e);
	char path[800];
	entry_path(held.file, path, sizeof(path));
	switch (action) {
	case ACT_CONTINUE:
		veil_close();
		ebookreader_open(path);
		break;
	case ACT_FINISHED:
		booklib_set_finished(held.file, !held.finished);
		for (int i = 0; i < shelf_count; i++) {
			if (strcmp(shelf[i].info.file, held.file) == 0) {
				shelf[i].info.finished = !held.finished;
			}
		}
		rearrange_later = true;
		veil_close();
		break;
	case ACT_BOOKMARKS:
		veil_close();
		ebookmarkspage_open_book(path, held.title);
		break;
	case ACT_START_OVER:
		veil_close();
		confirm_show("books_start_over_ask", "books_start_over_note", "books_start_over", start_over_confirmed, NULL);
		break;
	}
}

static void open_sheet(const shelf_entry_t *entry) {
	held = entry->info;
	int width = (int)g_cfg->screen_width - 20;
	lv_obj_t *card = veil_open(width);
	lv_obj_add_style(card, &theme_style_screen, 0);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_radius(card, 18, 0);
	lv_obj_set_style_pad_all(card, 12, 0);
	lv_obj_set_style_pad_row(card, 8, 0);
	lv_obj_align(card, LV_ALIGN_BOTTOM_MID, 0, -10);

	lv_obj_t *head = box(card, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(head, 16, 0);
	lv_obj_set_style_pad_bottom(head, 6, 0);
	lv_obj_t *image;
	lv_obj_t *plate = cover_plate(head, SHEET_COVER_W, SHEET_COVER_H, &icon_ebook_cover_small, &image);
	if (entry->cover && entry->cover->dsc.header.w > 0) {
		put_cover(image, entry->cover);
		lv_image_set_scale(image, (uint32_t)(SHEET_COVER_W * LV_SCALE_NONE / (int)entry->cover->dsc.header.w));
	}
	(void)plate;

	lv_obj_t *words = box(head, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_grow(words, 1);
	lv_obj_set_style_pad_row(words, 4, 0);
	line_label(words, held.title, &font_ui_24, false);
	char text[300];
	if (held.author[0]) {
		line_label(words, held.author, &font_ui_20, true);
	}
	if (held.series[0]) {
		series_text(&held, tr("books_series_long"), text, sizeof(text));
		line_label(words, text, &font_ui_20, true);
	}
	long seconds = booklib_book_seconds(held.file);
	size_t n = 0;
	if (held.finished) {
		n = (size_t)snprintf(text, sizeof(text), "%s", tr("books_finished"));
	} else if (held.last_read > 0) {
		n = (size_t)snprintf(text, sizeof(text), "%d%%", held.percent);
	} else {
		n = (size_t)snprintf(text, sizeof(text), "%s", tr("books_new"));
	}
	if (seconds >= 60 && n + 1 < sizeof(text)) {
		char when[32];
		book_time_text(seconds, when, sizeof(when));
		snprintf(text + n, sizeof(text) - n, " \xC2\xB7 ");
		n = strlen(text);
		snprintf(text + n, sizeof(text) - n, tr("books_read_for"), when);
	}
	lv_obj_t *status = line_label(words, text, &font_ui_20, false);
	lv_obj_set_style_text_color(status, theme()->accent_text, 0);

	veil_row(card, &icon_books_open, held.last_read > 0 ? "books_continue" : "books_read", 60, true, false, action_cb,
			 ACT_CONTINUE);
	veil_row(card, &icon_books_done, held.finished ? "books_mark_unfinished" : "books_mark_finished", 60, true, false,
			 action_cb, ACT_FINISHED);
	char path[800];
	entry_path(held.file, path, sizeof(path));
	if (bookmark_count(path) > 0) {
		veil_row(card, &icon_books_mark, "bookmarks", 60, true, false, action_cb, ACT_BOOKMARKS);
	}
	if (held.last_read > 0) {
		veil_row(card, &icon_books_again, "books_start_over", 60, true, false, action_cb, ACT_START_OVER);
	}
}

// ---------------------------------------------------------------------------
// the books
// ---------------------------------------------------------------------------

// From a long press until the release it belongs to: LVGL sends the click all
// the same.
static bool swallow_click;

static void tile_cb(lv_event_t *e) {
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	switch (lv_event_get_code(e)) {
	case LV_EVENT_PRESSED:
		swallow_click = false;
		break;
	case LV_EVENT_LONG_PRESSED:
		if (!dragging() && index < shelf_count) {
			swallow_click = true;
			open_sheet(&shelf[index]);
		}
		break;
	case LV_EVENT_CLICKED:
		if (swallow_click) {
			swallow_click = false;
		} else if (!dragging() && index < shelf_count) {
			open_file(shelf[index].info.file);
		}
		break;
	default:
		break;
	}
}

static void make_tappable(lv_obj_t *tile, int index) {
	lv_obj_set_scrollable(tile, false);
	lv_obj_set_clickable(tile, true);
	// The press has to reach the page as well: the swipe that goes back is
	// watched there.
	lv_obj_set_event_bubble(tile, true);
	lv_obj_add_event_cb(tile, tile_cb, LV_EVENT_PRESSED, (void *)(intptr_t)index);
	lv_obj_add_event_cb(tile, tile_cb, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)index);
	lv_obj_add_event_cb(tile, tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);
}

static void build_cover_tile(int index) {
	shelf_entry_t *entry = &shelf[index];
	lv_obj_t *tile = lv_obj_create(grid);
	lv_obj_remove_style_all(tile);
	lv_obj_set_size(tile, cover_w, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(tile, 6, 0);
	make_tappable(tile, index);
	cover_plate(tile, cover_w, cover_h, &icon_ebook_cover_small, &entry->image);
	entry->label = line_label(tile, entry->info.title, &font_ui_18, false);
	progress_line(tile, entry->info.finished ? 100 : entry->info.last_read > 0 ? entry->info.percent : 0);
	entry->tile = tile;
}

static const char *group_of(const book_info_t *info) {
	return sort_by == SORT_AUTHOR ? (info->author[0] ? info->author : tr("books_no_author"))
								  : (info->series[0] ? info->series : tr("books_no_series"));
}

static void build_list_row(int index) {
	shelf_entry_t *entry = &shelf[index];
	const book_info_t *info = &entry->info;

	if ((sort_by == SORT_AUTHOR || sort_by == SORT_SERIES) &&
		(index == 0 || compare_names(group_of(&shelf[index - 1].info), group_of(info)) != 0)) {
		lv_obj_t *heading = line_label(grid, group_of(info), &font_ui_20_bold, true);
		lv_obj_set_style_pad_left(heading, 4, 0);
		lv_obj_set_style_margin_top(heading, index ? 8 : 0, 0);
	}

	lv_obj_t *row = lv_obj_create(grid);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_pad_all(row, 9, 0);
	lv_obj_set_style_pad_right(row, 16, 0);
	lv_obj_set_style_pad_column(row, 14, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	make_tappable(row, index);
	cover_plate(row, LIST_COVER_W, LIST_COVER_H, &icon_ebook_cover_small, &entry->image);

	lv_obj_t *words = box(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_grow(words, 1);
	lv_obj_set_style_pad_row(words, 4, 0);
	entry->label = line_label(words, info->title, &font_ui_22, false);

	// What the heading over the row does not say already.
	char second[280] = "";
	if (info->series[0] && sort_by != SORT_SERIES && (sort_by == SORT_AUTHOR || !info->author[0])) {
		series_text(info, "%s %s", second, sizeof(second));
	} else if (sort_by == SORT_SERIES && info->series[0] && info->number > 0) {
		char number[24];
		snprintf(number, sizeof(number), "%g", info->number);
		snprintf(second, sizeof(second), tr("books_number"), number);
	} else if (sort_by != SORT_AUTHOR) {
		snprintf(second, sizeof(second), "%s", info->author);
	}
	if (second[0]) {
		line_label(words, second, &font_ui_18, true);
	}
	if (info->finished) {
		lv_obj_t *done = line_label(words, tr("books_finished"), &font_ui_18, false);
		lv_obj_set_style_text_color(done, theme()->accent_text, 0);
	} else if (info->last_read > 0) {
		lv_obj_t *air = box(words, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_top(air, 6, 0);
		progress_line(air, info->percent);
	} else {
		line_label(words, tr("books_new"), &font_ui_18, true);
	}
	entry->tile = row;
}

static void build_more(int how_many) {
	for (; built < shown_count && how_many > 0; built++, how_many--) {
		if (view == VIEW_LIST) {
			build_list_row(built);
		} else {
			build_cover_tile(built);
		}
		put_cover(shelf[built].image, shelf[built].cover);
	}
}

// One screen of margin above and below, so the next screenful is decoded before
// it is scrolled to and the reader never watches a cover appear.
#define COVER_LOOKAHEAD 720

static void want_visible_covers(void) {
	if (!shelf || !shelf_count || !page_container) {
		return;
	}
	lv_obj_t **tiles = calloc((size_t)shelf_count, sizeof(*tiles));
	if (!tiles) {
		return;
	}
	for (int i = 0; i < built; i++) {
		tiles[i] = shelf[i].tile;
	}
	ebookcovers_want_visible(covers_token, page_container, tiles, shelf_count, COVER_LOOKAHEAD);
	free(tiles);
	if (!built) {
		ebookcovers_want(covers_token, 0, 0); // nothing passes the filter; the rest still gets read
	}
}

static void scrolled_cb(lv_event_t *e) {
	(void)e;
	if (built < shown_count && lv_obj_get_scroll_bottom(page_container) < (int32_t)g_cfg->screen_height) {
		build_more(BUILD_MORE);
	}
	want_visible_covers();
}

// ---------------------------------------------------------------------------
// the card at the top
// ---------------------------------------------------------------------------

static void continue_cb(lv_event_t *e) {
	(void)e;
	if (!dragging() && cont_file[0]) {
		open_file(cont_file);
	}
}

static void build_continue(void) {
	lv_obj_clean(cont_holder);
	cont_image = NULL;
	const book_info_t *last = NULL;
	for (int i = 0; i < shelf_count; i++) {
		const book_info_t *info = &shelf[i].info;
		// 1 is "some day, before the player kept count": nothing to go by.
		if (info->last_read > 1 && !info->finished && (!last || info->last_read > last->last_read)) {
			last = info;
		}
	}
	lv_obj_set_hidden(cont_holder, !last);
	if (!last) {
		cont_file[0] = '\0';
		drop_cover(&cont_cover);
		return;
	}
	if (strcmp(cont_file, last->file) != 0) {
		snprintf(cont_file, sizeof(cont_file), "%s", last->file);
		drop_cover(&cont_cover);
	}

	lv_obj_t *card = lv_obj_create(cont_holder);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_add_style(card, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_radius(card, 16, 0);
	lv_obj_set_style_pad_all(card, 12, 0);
	lv_obj_set_style_pad_column(card, 16, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(card, false);
	lv_obj_set_clickable(card, true);
	lv_obj_set_event_bubble(card, true);
	lv_obj_add_event_cb(card, continue_cb, LV_EVENT_CLICKED, NULL);

	cover_plate(card, CONT_COVER_W, CONT_COVER_H, &icon_ebook_cover_small, &cont_image);
	put_cover(cont_image, cont_cover);

	lv_obj_t *words = box(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_grow(words, 1);
	lv_obj_set_style_pad_row(words, 4, 0);
	line_label(words, tr("books_continue_reading"), &font_ui_18, true);
	line_label(words, last->title, &font_ui_24_bold, false);
	if (last->author[0]) {
		line_label(words, last->author, &font_ui_18, true);
	}
	lv_obj_t *air = box(words, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_ver(air, 4, 0);
	progress_line(air, last->percent);

	lv_obj_t *foot = box(words, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	char text[96];
	snprintf(text, sizeof(text), "%d%%", last->percent);
	lv_obj_t *percent = line_label(foot, text, &font_ui_18, true);
	lv_obj_set_width(percent, LV_SIZE_CONTENT);
	if (last->chapter > 0 && last->chapters > 0) {
		snprintf(text, sizeof(text), tr("books_chapter_of"), last->chapter, last->chapters);
		lv_obj_t *chapter = line_label(foot, text, &font_ui_18, true);
		lv_obj_set_width(chapter, LV_SIZE_CONTENT);
	}
}

// ---------------------------------------------------------------------------
// the page put together
// ---------------------------------------------------------------------------

// The covers arrive from ebookcovers.c on the UI thread.
static bool cover_ready(int index, const char *title, const cover_image_t *cover) {
	(void)title; // booklib's, or the file's name
	cover_image_t **place;
	lv_obj_t *image;
	if (index == EBOOKCOVERS_EXTRA) {
		place = &cont_cover;
		image = cont_image;
	} else if (shelf && index >= 0 && index < shelf_count) {
		place = &shelf[index].cover;
		image = shelf[index].image;
	} else {
		return false;
	}
	if (!cover || *place) {
		return false;
	}
	*place = malloc(sizeof(**place));
	if (!*place) {
		return false;
	}
	**place = *cover;
	put_cover(image, *place);
	return true;
}

static void title_from_file(book_info_t *info) {
	if (!info->title[0]) {
		snprintf(info->title, sizeof(info->title), "%.*s", booksrc_stem_len(info->file), info->file);
	}
}

// One more book is in booklib.
static void indexed_cb(int index, int left) {
	if (!shelf || index < 0 || index >= shelf_count) {
		return;
	}
	shelf_entry_t *entry = &shelf[index];
	book_info_t info;
	if (booklib_get(entry->info.file, &info)) {
		title_from_file(&info);
		entry->info = info;
		entry->unknown = false;
		if (entry->label) {
			lv_label_set_text(entry->label, entry->info.title);
		}
	}
	if (left > 0) {
		return;
	}
	// All of them: in order now, unless someone is in the middle of it, who
	// gets it when they come back to the page.
	if (veil) {
		rearrange_later = true;
	} else if (lv_obj_get_scroll_y(page_container) < 40 && !lv_obj_is_scrolling(page_container)) {
		show_shelf();
	}
}

static void worker_begin(void) {
	size_t count = (size_t)shelf_count;
	char(*files)[256] = calloc(count, sizeof(files[0]));
	uint8_t *have = calloc(count, 1);
	uint8_t *unknown = calloc(count, 1);
	int32_t *spines = calloc(count, sizeof(*spines));
	if (files && have && unknown && spines) {
		for (int i = 0; i < shelf_count; i++) {
			memcpy(files[i], shelf[i].info.file, sizeof(files[0]));
			have[i] = shelf[i].cover != NULL;
			unknown[i] = shelf[i].unknown;
			spines[i] = shelf[i].spine;
		}
		covers_token = ebookcovers_start(shelf_dir, (const char(*)[256])files, shelf_count, cover_w, cover_h, cover_ready);
		ebookcovers_plan_t plan = {
			.have = have,
			.unknown = unknown,
			.spines = spines,
			.indexed = indexed_cb,
			.extra = cont_file[0] && !cont_cover ? cont_file : NULL,
			.extra_w = CONT_COVER_W,
			.extra_h = CONT_COVER_H,
		};
		ebookcovers_plan(covers_token, &plan);
		want_visible_covers();
	}
	free(files);
	free(have);
	free(unknown);
	free(spines);
}

static void filter_draw(void) {
	for (int i = 0; i < SHOW_COUNT; i++) {
		bool on = i == (int)filter;
		lv_obj_set_style_bg_color(filter_pills[i], on ? theme()->accent : theme()->surface, 0);
		lv_obj_set_style_text_color(lv_obj_get_child(filter_pills[i], 0), on ? lv_color_white() : theme()->text_primary, 0);
	}
	lv_obj_set_style_bg_color(sort_btn, theme()->surface, 0);
}

// Everything from what is in `shelf`: the order, the tiles, the worker.
static void show_shelf(void) {
	ebookcovers_stop(covers_token);
	lv_obj_clean(grid);
	built = shown_count = 0;
	for (int i = 0; i < shelf_count; i++) {
		shelf[i].tile = shelf[i].image = shelf[i].label = NULL;
		shelf[i].shown = filter == SHOW_ALL || entry_state(&shelf[i].info) == filter;
		shown_count += shelf[i].shown;
	}
	filter_draw();
	lv_obj_set_hidden(filter_row, shelf_count == 0);
	lv_obj_set_hidden(empty_note, shown_count > 0);
	lv_label_set_text(empty_note, tr(shelf_count ? "books_none_here" : "ebook_empty_note"));
	if (!shelf_count) {
		lv_obj_set_hidden(cont_holder, true);
		return;
	}
	qsort(shelf, (size_t)shelf_count, sizeof(shelf_entry_t), compare_entries);

	if (view == VIEW_LIST) {
		cover_w = LIST_COVER_W;
		cover_h = LIST_COVER_H;
		lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_row(grid, 8, 0);
	} else {
		cover_w = ((int)g_cfg->screen_width - 2 * g_cfg->padding - (COLUMNS - 1) * TILE_GAP) / COLUMNS;
		cover_h = cover_w * COVER_RATIO_NUM / COVER_RATIO_DEN;
		lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
		lv_obj_set_style_pad_row(grid, 18, 0);
	}
	build_continue();
	build_more(BUILD_FIRST);
	worker_begin();
}

static void filter_cb(lv_event_t *e) {
	if (dragging()) {
		return;
	}
	filter_t want = (filter_t)(intptr_t)lv_event_get_user_data(e);
	if (want != filter) {
		filter = want;
		show_shelf();
	}
}

static void shelf_free(void) {
	// Told, not waited for: it stops within one book of here, in its own time.
	// Joining it would hold the page being left on screen and unresponsive.
	ebookcovers_stop(covers_token);
	lv_obj_clean(grid);
	lv_obj_clean(cont_holder);
	cont_image = NULL;
	cont_file[0] = '\0';
	drop_cover(&cont_cover);
	for (int i = 0; i < shelf_count; i++) {
		drop_cover(&shelf[i].cover);
	}
	shelf_count = shown_count = built = 0;
	free(shelf);
	shelf = NULL;
}

// What booklib knows, put on the files that are there.
static void known_cb(const book_info_t *info, void *user) {
	(void)user;
	for (int i = 0; i < shelf_count; i++) {
		shelf_entry_t *entry = &shelf[i];
		if (strcmp(entry->info.file, info->file) == 0) {
			long long size = entry->info.size, mtime = entry->info.mtime;
			entry->unknown = info->size != size || info->mtime != mtime;
			entry->info = *info;
			return;
		}
	}
}

static void scan_folder(void) {
	snprintf(shelf_dir, sizeof(shelf_dir), "%s/Ebook", g_cfg->sd_root_path ? g_cfg->sd_root_path : "");

	DIR *d = opendir(shelf_dir);
	if (!d) {
		return;
	}
	// Allocated only for as long as the page is up: a shelf that is never
	// visited costs nothing, and one that is left gives the memory straight back.
	shelf = calloc(SHELF_MAX, sizeof(shelf_entry_t));
	if (!shelf) {
		closedir(d);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d)) != NULL && shelf_count < SHELF_MAX) {
		size_t len = strlen(de->d_name);
		if (len >= sizeof(shelf[0].info.file) || !booksrc_is_book_name(de->d_name)) {
			continue;
		}
		shelf_entry_t *entry = &shelf[shelf_count];
		memcpy(entry->info.file, de->d_name, len + 1);
		char path[800];
		entry_path(entry->info.file, path, sizeof(path));
		struct stat st;
		if (stat(path, &st) == 0) {
			entry->info.size = (long long)st.st_size;
			entry->info.mtime = (long long)st.st_mtime;
			entry->info.added = (long long)(st.st_ctime > st.st_mtime ? st.st_ctime : st.st_mtime);
		}
		entry->unknown = true;
		entry->spine = -1;
		shelf_count++;
	}
	closedir(d);
	if (!shelf_count) {
		return;
	}

	booklib_each(known_cb, NULL);
	for (int i = 0; i < shelf_count; i++) {
		shelf_entry_t *entry = &shelf[i];
		title_from_file(&entry->info);
		if (entry->unknown && !entry->info.last_read) {
			// Read before the player kept count: the place is in the reader's
			// own file.
			char path[800];
			entry_path(entry->info.file, path, sizeof(path));
			uint32_t spine;
			if (ebookreader_saved_place(path, &spine)) {
				entry->spine = (int32_t)spine;
				entry->info.last_read = 1;
			}
		}
	}
}

// The glyphs and the colours set by hand are a snapshot of the theme they were
// built in, so a theme changed from the control centre builds the page again.
static void shelf_theme_refresh(void) {
	if (lv_screen_active() == ebookpage_screen) {
		if (veil) {
			rearrange_later = true;
			veil_close();
		} else {
			show_shelf();
		}
	}
}

// ---------------------------------------------------------------------------
// the corner
// ---------------------------------------------------------------------------

// The same shape the Music page's corner buttons have, so the two pages read
// as the same kind of page.
static void corner_button(gui_config_t *cfg, int slot, const lv_image_dsc_t *glyph, lv_event_cb_t cb) {
	lv_obj_t *button = lv_btn_create(ebookpage_screen);
	lv_obj_set_size(button, 56, 56);
	lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(button, 0, 0);
	lv_obj_set_style_shadow_width(button, 0, 0);
	lv_obj_set_style_pad_all(button, 0, 0);
	lv_obj_align(button, LV_ALIGN_TOP_RIGHT, -cfg->padding - slot * (56 + 6), cfg->padding + cfg->top_bar_height);
	lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *icon = lv_image_create(button);
	lv_image_set_src(icon, glyph);
	// A style and not a recolour: a style follows the theme by itself.
	lv_obj_add_style(icon, &theme_style_icon, 0);
	lv_obj_center(icon);
}

static void settings_cb(lv_event_t *e) {
	(void)e;
	if (!dragging()) {
		switch_screen(ebooksettings_screen);
	}
}

static void bookmarks_cb(lv_event_t *e) {
	(void)e;
	if (!dragging()) {
		ebookmarkspage_open();
	}
}

static void stats_cb(lv_event_t *e) {
	(void)e;
	if (!dragging()) {
		switch_screen(bookstats_screen);
	}
}

void ebookpage_open(void) { switch_screen(ebookpage_screen); }

// The shelf is built on arrival and not in ebookpage_open(), because arriving
// is not only what the More page's tile does: closing a book comes back here
// through the history, and a shelf built only on the way in would be an empty
// page every time a reader put a book down.
static void loaded_cb(lv_event_t *e) {
	(void)e;
	long saved = config_store_get_int(config_ebook_store(), "ebook", "shelf_sort", SORT_READ);
	sort_by = saved >= 0 && saved < SORT_COUNT ? (sort_t)saved : SORT_READ;
	saved = config_store_get_int(config_ebook_store(), "ebook", "shelf_view", VIEW_COVERS);
	view = saved >= 0 && saved < VIEW_COUNT ? (view_t)saved : VIEW_COVERS;
	shelf_free();
	scan_folder();
	show_shelf();
}

// The shelf is not kept while the page is away: the covers are a megabyte or
// two of decoded pixels, and the page is rebuilt in a moment when it comes back.
static void unloaded_cb(lv_event_t *e) {
	(void)e;
	rearrange_later = false;
	veil_close();
	shelf_free();
}

static lv_obj_t *round_button(lv_obj_t *parent, int width) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_remove_style_all(btn);
	lv_obj_set_size(btn, width, 48);
	lv_obj_set_style_radius(btn, 24, 0);
	lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
	lv_obj_set_event_bubble(btn, true);
	return btn;
}

void ebookpage_init(gui_config_t *cfg) {
	g_cfg = cfg;

	ebookpage_screen = lv_obj_create(NULL);
	lv_obj_add_style(ebookpage_screen, &theme_style_screen, 0);

	lv_obj_t *container = settingsrow_page(ebookpage_screen, cfg, "books");
	page_container = container;
	// Both ends of a flick: SCROLL keeps up with a slow drag, SCROLL_END catches
	// where a fast one landed.
	lv_obj_add_event_cb(container, scrolled_cb, LV_EVENT_SCROLL, NULL);
	lv_obj_add_event_cb(container, scrolled_cb, LV_EVENT_SCROLL_END, NULL);
	// The heading has to be told to keep clear of the buttons in the corner --
	// the same arrangement the Music page has.
	settingsrow_title_corner_slots(settingsrow_page_title(ebookpage_screen), cfg, 3);
	corner_button(cfg, 0, &icon_music_settings, settings_cb);
	corner_button(cfg, 1, &icon_bookmark, bookmarks_cb);
	corner_button(cfg, 2, &icon_stats_corner, stats_cb);
	lv_obj_set_style_pad_row(container, 14, 0);

	cont_holder = box(container, LV_FLEX_FLOW_COLUMN);

	filter_row = box(container, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(filter_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(filter_row, 8, 0);
	static const char *const FILTER_TAGS[SHOW_COUNT] = {"books_all", "books_reading", "books_to_read", "books_finished"};
	for (int i = 0; i < SHOW_COUNT; i++) {
		lv_obj_t *pill = round_button(filter_row, LV_SIZE_CONTENT);
		lv_obj_set_style_pad_hor(pill, 14, 0);
		lv_obj_t *label = lv_label_create(pill);
		lv_label_set_text(label, tr(FILTER_TAGS[i]));
		lv_obj_set_style_text_font(label, &font_ui_20, 0);
		lv_obj_center(label);
		lv_obj_add_event_cb(pill, filter_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		filter_pills[i] = pill;
	}
	lv_obj_t *space = box(filter_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_size(space, 0, 1);
	lv_obj_set_flex_grow(space, 1);
	sort_btn = round_button(filter_row, 48);
	lv_obj_t *arrows = lv_image_create(sort_btn);
	lv_image_set_src(arrows, &icon_arrow_down_up);
	lv_obj_add_style(arrows, &theme_style_icon, 0);
	lv_obj_center(arrows);
	lv_obj_add_event_cb(sort_btn, sort_clicked_cb, LV_EVENT_CLICKED, NULL);

	grid = box(container, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_column(grid, TILE_GAP, 0);
	lv_obj_set_style_pad_bottom(grid, 20, 0);

	empty_note = lv_label_create(container);
	lv_label_set_long_mode(empty_note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(empty_note, lv_pct(100));
	lv_obj_add_style(empty_note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(empty_note, &font_ui_20, 0);
	lv_obj_set_style_text_align(empty_note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_hidden(empty_note, true);

	lv_obj_add_event_cb(ebookpage_screen, loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(ebookpage_screen, unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(ebookpage_screen);
	// And on the container too: it is the surface that scrolls, and a press that
	// lands on it rather than on a tile has to start the same gesture.
	switcher_attach_back_gesture(container);
	player_sheet_attach_drag(container, true);
	theme_register_refresh(shelf_theme_refresh);
}
