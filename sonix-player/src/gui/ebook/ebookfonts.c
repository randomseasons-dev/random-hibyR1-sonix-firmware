#include "ebookfonts.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "src/gui/fonts/fonts.h"
#include "src/system/core/respath.h"

// The firmware's own copy, then the card's.
#define EBOOK_FONT_DIR SONIX_RESOURCE_DIR "/fonts/ebook"
// The interface's Japanese faces, which a Japanese book is set in.
#define JAPANESE_FONT_DIR SONIX_RESOURCE_DIR "/fonts" // and the interface's own

// The four files, in the order ebookfonts_face() falls back through.
typedef enum {
	FACE_REGULAR = 0,
	FACE_ITALIC,
	FACE_BOLD,
	FACE_BOLD_ITALIC,
	FACE_COUNT,
} face_t;

static const char *const FACE_FILES[FACE_COUNT] = {
	"Bookerly-Regular.ttf",
	"Bookerly-Italic.ttf",
	"Bookerly-Bold.ttf",
	"Bookerly-BoldItalic.ttf",
};

// Rodin has no italic: the slanted styles come back as missing and fall back
// to the upright ones.
static const char *const JAPANESE_FILES[FACE_COUNT] = {
	"japanese.otf",
	NULL,
	"japanese-bold.otf",
	NULL,
};

static const char *const LITERATA_FILES[FACE_COUNT] = {
	"Literata-Regular.ttf",
	"Literata-Italic.ttf",
	"Literata-Bold.ttf",
	"Literata-BoldItalic.ttf",
};

static const char *const SANS_FILES[FACE_COUNT] = {
	"default.otf",
	NULL,
	"bold.otf",
	NULL,
};

// The reader's own, found by custom_find().
#define CUSTOM_DIR "Fonts"
static char custom_names[FACE_COUNT][256];
static const char *custom_files[FACE_COUNT];

static const char *const *face_files = FACE_FILES;

static bool has_word(const char *name, const char *word) {
	size_t len = strlen(word);
	for (; *name; name++) {
		if (strncasecmp(name, word, len) == 0) {
			return true;
		}
	}
	return false;
}

static face_t face_of(const char *name) {
	bool bold = has_word(name, "bold") && !has_word(name, "semibold") && !has_word(name, "extrabold");
	bool italic = has_word(name, "italic") || has_word(name, "oblique");
	return bold ? (italic ? FACE_BOLD_ITALIC : FACE_BOLD) : italic ? FACE_ITALIC : FACE_REGULAR;
}

// How much of a file's name is the family's: up to the last '-', or to the
// extension when there is none.
static size_t family_length(const char *name) {
	const char *dash = strrchr(name, '-');
	const char *dot = strrchr(name, '.');
	return dash ? (size_t)(dash - name) : dot ? (size_t)(dot - name) : strlen(name);
}

// The first upright face by name, then its relatives. A folder with no upright
// one gives its first file, whatever it is.
static bool custom_find(const char *sd_root) {
	memset(custom_files, 0, sizeof(custom_files));
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/" CUSTOM_DIR, sd_root ? sd_root : "");
	char first[256] = "", regular[256] = "";
	DIR *d = opendir(dir);
	if (!d) {
		return false;
	}
	struct dirent *de;
	for (int pass = 0; pass < 2; pass++) {
		while ((de = readdir(d)) != NULL) {
			const char *name = de->d_name;
			size_t len = strlen(name);
			if (name[0] == '.' || len < 5 || len >= sizeof(first) ||
				(strcasecmp(name + len - 4, ".ttf") != 0 && strcasecmp(name + len - 4, ".otf") != 0)) {
				continue;
			}
			if (pass == 0) {
				if (!first[0] || strcasecmp(name, first) < 0) {
					memcpy(first, name, len + 1);
				}
				if (face_of(name) == FACE_REGULAR && (!regular[0] || strcasecmp(name, regular) < 0)) {
					memcpy(regular, name, len + 1);
				}
				continue;
			}
			face_t which = face_of(name);
			size_t family = family_length(regular);
			if (which != FACE_REGULAR && family_length(name) == family && strncasecmp(name, regular, family) == 0) {
				memcpy(custom_names[which], name, len + 1);
				custom_files[which] = custom_names[which];
			}
		}
		if (pass == 0) {
			if (!first[0]) {
				break;
			}
			memcpy(regular, regular[0] ? regular : first, sizeof(regular));
			memcpy(custom_names[FACE_REGULAR], regular, sizeof(regular));
			custom_files[FACE_REGULAR] = custom_names[FACE_REGULAR];
			rewinddir(d);
		}
	}
	closedir(d);
	return custom_files[FACE_REGULAR] != NULL;
}

bool ebookfonts_custom_present(const char *sd_root) { return custom_find(sd_root); }

static char font_dir[512];
static lv_font_t *faces[FACE_COUNT];
// Which faces have already been looked for and not found, so a book full of
// italics does not try to open a missing file on every paragraph. It must be
// cleared whenever the faces are -- hence a file static rather than a static
// local inside ebookfonts_face(), which close_faces() could not reach.
static bool tried[FACE_COUNT];
static int current_size = 20;
static bool have_regular;

// Wider gaps between words. LVGL styles the space between letters and between
// lines but not between words, so the space itself is made wider, as the font
// tells how wide it is. A line then still breaks after it, with nothing left
// over at the start of the next one.
static int word_space;
static bool (*font_glyph)(const lv_font_t *, lv_font_glyph_dsc_t *, uint32_t, uint32_t);

void ebookfonts_set_word_space(int steps) { word_space = steps; }

static bool spaced_glyph(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next) {
	bool found = font_glyph(font, dsc, letter, next);
	if (found && letter == ' ') {
		dsc->adv_w = (uint16_t)(dsc->adv_w + word_space * current_size / 5);
	}
	return found;
}

static lv_font_t *open_face(face_t which, int size) {
	if (!face_files[which]) {
		return NULL;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/%s", font_dir, face_files[which]);
	if (access(path, R_OK) != 0) {
		return NULL;
	}
	// The style is NORMAL for every face on purpose: the slant and the weight
	// are in the file, which is the whole point of shipping four of them. Asking
	// FreeType to slant Bookerly Regular would produce a fifth thing that is
	// neither the publisher's italic nor the designer's.
	lv_font_t *font = lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, (uint32_t)size,
											  LV_FREETYPE_FONT_STYLE_NORMAL);
	// Rodin's line is two ems tall -- its hhea line gap is a whole em -- which
	// sets a book double-spaced. A line of one and a half ems, the em box (0.12
	// below the baseline to 0.88 above) in the middle of it, is how Japanese
	// prose is usually leaded; the spacing setting adds to it as it does to
	// Bookerly's.
	if (font && face_files == JAPANESE_FILES) {
		font->line_height = size * 3 / 2;
		font->base_line = size * 37 / 100;
	}
	if (font) {
		font_glyph = font->get_glyph_dsc; // the same one for every FreeType font
		font->get_glyph_dsc = spaced_glyph;
	}
	// A font of the reader's may lack letters the book has: those come from the
	// interface's.
	if (font && face_files == custom_files) {
		font->fallback = &font_ui_20;
	}
	return font;
}

static void close_faces(void) {
	for (int i = 0; i < FACE_COUNT; i++) {
		if (faces[i]) {
			lv_freetype_font_delete(faces[i]);
			faces[i] = NULL;
		}
		tried[i] = false;
	}
	have_regular = false;
}

static lv_font_t *samples[EBOOKFONT_COUNT];

const lv_font_t *ebookfonts_sample(const char *sd_root, ebookfont_t family, int size) {
	if (family == EBOOKFONT_SANS || family >= EBOOKFONT_COUNT) {
		return NULL; // the interface has it open already
	}
	if (!samples[family]) {
		char path[900];
		if (family == EBOOKFONT_CUSTOM) {
			if (!custom_find(sd_root)) {
				return NULL;
			}
			snprintf(path, sizeof(path), "%s/" CUSTOM_DIR "/%s", sd_root, custom_files[FACE_REGULAR]);
		} else {
			snprintf(path, sizeof(path), EBOOK_FONT_DIR "/%s",
					 family == EBOOKFONT_LITERATA ? LITERATA_FILES[0] : FACE_FILES[0]);
		}
		if (access(path, R_OK) == 0) {
			samples[family] = lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, (uint32_t)size,
													  LV_FREETYPE_FONT_STYLE_NORMAL);
		}
	}
	return samples[family];
}

void ebookfonts_samples_close(void) {
	for (int i = 0; i < EBOOKFONT_COUNT; i++) {
		if (samples[i]) {
			lv_freetype_font_delete(samples[i]);
			samples[i] = NULL;
		}
	}
}

bool ebookfonts_open(const char *sd_root, int size, bool japanese, ebookfont_t family) {
	ebookfonts_close();

	current_size = size > 0 ? size : 20;
	if (!japanese && family != EBOOKFONT_BOOKERLY) {
		if (family == EBOOKFONT_LITERATA) {
			face_files = LITERATA_FILES;
			snprintf(font_dir, sizeof(font_dir), "%s", EBOOK_FONT_DIR);
		} else if (family == EBOOKFONT_SANS) {
			face_files = SANS_FILES;
			snprintf(font_dir, sizeof(font_dir), "%s", JAPANESE_FONT_DIR);
		} else if (custom_find(sd_root)) {
			face_files = custom_files;
			snprintf(font_dir, sizeof(font_dir), "%s/" CUSTOM_DIR, sd_root);
		}
		if (font_dir[0]) {
			faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
			have_regular = faces[FACE_REGULAR] != NULL;
			if (have_regular) {
				return true;
			}
		}
	}
	face_files = japanese ? JAPANESE_FILES : FACE_FILES;

	snprintf(font_dir, sizeof(font_dir), "%s", japanese ? JAPANESE_FONT_DIR : EBOOK_FONT_DIR);
	faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
	if (!faces[FACE_REGULAR]) {
		snprintf(font_dir, sizeof(font_dir), "%s/.local/fonts", sd_root ? sd_root : "");
		faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
	}
	have_regular = faces[FACE_REGULAR] != NULL;
	if (!have_regular) {
		fprintf(stderr, "ebook: no %s in %s or %s; reading with the interface font\n", face_files[FACE_REGULAR],
				japanese ? JAPANESE_FONT_DIR : EBOOK_FONT_DIR, font_dir);
	}
	return have_regular;
}

void ebookfonts_close(void) {
	close_faces();
	font_dir[0] = '\0';
}

bool ebookfonts_set_size(int size) {
	if (size <= 0 || size == current_size) {
		return have_regular;
	}

	// Which faces were in use, so the same ones come back at the new size and
	// no more: a book with no bold does not acquire the bold face because the
	// reader changed size.
	bool wanted[FACE_COUNT];
	for (int i = 0; i < FACE_COUNT; i++) {
		wanted[i] = faces[i] != NULL;
	}

	close_faces();
	current_size = size;
	for (int i = 0; i < FACE_COUNT; i++) {
		if (wanted[i]) {
			faces[i] = open_face((face_t)i, current_size);
		}
	}
	have_regular = faces[FACE_REGULAR] != NULL;
	return have_regular;
}

int ebookfonts_size(void) { return current_size; }
bool ebookfonts_present(void) { return have_regular; }

// Loads a face the first time the book asks for it. `tried` is what stops a
// missing file being opened again on every paragraph; close_faces() clears it.
static lv_font_t *face_or_load(face_t which) {
	if (faces[which]) {
		return faces[which];
	}
	if (tried[which]) {
		return NULL;
	}
	tried[which] = true;
	faces[which] = open_face(which, current_size);
	return faces[which];
}

const lv_font_t *ebookfonts_face(bool bold, bool italic) {
	if (!have_regular) {
		// No Bookerly at all: the interface font, which has no italic of its
		// own either. A book is still readable; it is simply not set the way
		// its publisher set it.
		return &font_ui_20;
	}

	if (bold && italic) {
		lv_font_t *f = face_or_load(FACE_BOLD_ITALIC);
		if (f) {
			return f;
		}
		// The order the markdown asks for: italic before bold, because losing
		// the slant of a title is more noticeable than losing its weight.
		f = face_or_load(FACE_ITALIC);
		if (f) {
			return f;
		}
		f = face_or_load(FACE_BOLD);
		if (f) {
			return f;
		}
		return faces[FACE_REGULAR];
	}
	if (italic) {
		lv_font_t *f = face_or_load(FACE_ITALIC);
		return f ? f : faces[FACE_REGULAR];
	}
	if (bold) {
		lv_font_t *f = face_or_load(FACE_BOLD);
		return f ? f : faces[FACE_REGULAR];
	}
	return faces[FACE_REGULAR];
}
