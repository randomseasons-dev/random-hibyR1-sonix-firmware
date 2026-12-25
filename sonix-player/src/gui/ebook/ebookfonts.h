#ifndef EBOOKFONTS_H
#define EBOOKFONTS_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// ---------------------------------------------------------------------------
// The four faces a book is set in, loaded from the card and only while reading
//
// Bookerly, in the four real styles rather than one face slanted and
// emboldened by the renderer. The firmware ships them in
// usr/resource/sonix/fonts/ebook; a set in `.local/fonts/` on the card is used
// when that folder has none.
//
// So: nothing is loaded until the reader opens, the regular face is loaded
// then, and the other three only when a book actually uses them -- a novel
// with no bold never pays for the bold face. Closing the reader destroys all
// four and the glyph cache with them.
//
// The one rule that cannot be broken: no LVGL object may still point at one of
// these fonts when it is destroyed. ebookfonts_close() is therefore called
// after the reader's objects are deleted, never before.
// ---------------------------------------------------------------------------

// Opens the regular face at `size` pixels. False when neither folder has
// Bookerly -- the reader then falls back to the interface font, which is
// a worse book but still a book.
//
// `japanese` sets the book in the interface's Japanese faces (Rodin, regular
// and bold, from the firmware's fonts folder or the card's .local/fonts)
// instead: Bookerly has no kana or kanji.
//
// `family` is the reader's choice (R1 fork 1.5.8). One whose files are missing
// falls back to Bookerly.
typedef enum {
	EBOOKFONT_BOOKERLY = 0,
	EBOOKFONT_LITERATA,
	EBOOKFONT_SANS,	  // the interface's own, upright only
	EBOOKFONT_CUSTOM, // the reader's, from the card: see ebookfonts_custom_present()
	EBOOKFONT_COUNT,
} ebookfont_t;
bool ebookfonts_open(const char *sd_root, int size, bool japanese, ebookfont_t family);

// Wider gaps between words: `steps` fifths of the text size added to every
// space. The pages have to be laid out again after it.
void ebookfonts_set_word_space(int steps);

// A .ttf or .otf in the Fonts folder at the root of the card. Its italic and
// bold are the files beside it whose names begin the same and say so
// ("Name-Regular.ttf", "Name-Italic.ttf", "Name-Bold.ttf").
bool ebookfonts_custom_present(const char *sd_root);

// One size of a family's regular face, for the "Aa" on the settings panel. NULL
// when it cannot be opened. Kept until ebookfonts_samples_close(), which comes
// after the labels that use them are gone.
const lv_font_t *ebookfonts_sample(const char *sd_root, ebookfont_t family, int size);
void ebookfonts_samples_close(void);

// Everything above, undone. Safe when nothing was opened.
void ebookfonts_close(void);

// Re-opens every face that is currently loaded at a new size. What the font
// size setting calls.
bool ebookfonts_set_size(int size);
int ebookfonts_size(void);

// The face for a run of text. `bold` and `italic` come from the book; a face
// that is not on the card falls back the way the markdown asks -- bold italic
// to italic to bold to regular -- rather than making the book unreadable.
const lv_font_t *ebookfonts_face(bool bold, bool italic);

// True when Bookerly was found. The settings page says so, because a reader
// that quietly uses the interface font looks like a reader with a bug.
bool ebookfonts_present(void);

#endif /* EBOOKFONTS_H */
