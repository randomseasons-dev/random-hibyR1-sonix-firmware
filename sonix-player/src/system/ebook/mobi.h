#ifndef EBOOK_MOBI_H
#define EBOOK_MOBI_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "src/system/ebook/epub_arena.h"

// The container of a Kindle book: records in a Palm database, the text cut into
// pieces of four kilobytes that are compressed one by one. That last part is
// what lets a chapter be read without unpacking the book.

typedef struct {
	uint32_t pos; // where in the text
	const char *label; // as the book has it, not converted yet
	uint8_t depth;
} mobi_toc_t;

typedef struct {
	const uint8_t *data;
	uint32_t len;
	bool plain; // no further unpacking needed
} mobi_phrase_t;

typedef struct {
	FILE *file;
	epub_arena_t *arena; // the book's; not owned
	uint32_t *records; // offsets, one more than there are records
	uint32_t record_count;

	uint16_t compression;
	uint32_t text_records;
	uint32_t trailers; // what is appended to every text record
	bool multibyte;
	bool utf8;
	bool kf8;
	uint32_t *text_at; // where each text record's text begins; text_records + 1
	uint32_t text_len;

	uint32_t first_image;
	uint32_t *flows; // KF8: start and end of each; flow 0 is the text
	uint32_t flow_count;

	const char *title, *author, *language; // not converted yet
	int cover; // counted from first_image, or -1

	mobi_toc_t *toc;
	uint32_t toc_count;

	// HUFF/CDIC
	uint32_t huff_code[256], huff_min[33], huff_max[33];
	mobi_phrase_t *phrases;
	uint32_t phrase_count;

	uint8_t *cache; // the last text record unpacked
	uint32_t cache_len;
	uint32_t cache_record;
} mobi_t;

// `file` is taken over only on success.
bool mobi_open(mobi_t *m, FILE *file, epub_arena_t *arena, bool *locked);
void mobi_close(mobi_t *m);
// Text record `i` unpacked, valid until the next call. Read once in order, from
// the first, right after opening: that is what fills in `text_at`.
const uint8_t *mobi_record(mobi_t *m, uint32_t i, uint32_t *len);
// Part of the text. Returns how much was there.
uint32_t mobi_text(mobi_t *m, uint32_t at, uint8_t *out, uint32_t len);
// Picture `index`, counted from the first one.
void *mobi_image(mobi_t *m, uint32_t index, epub_arena_t *arena, uint32_t limit, uint32_t *size);

#endif /* EBOOK_MOBI_H */
