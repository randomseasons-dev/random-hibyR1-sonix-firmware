#ifndef EBOOK_BOOKSRC_H
#define EBOOK_BOOKSRC_H

#include <stdbool.h>
#include <stdint.h>

#include "src/system/ebook/epub_arena.h"

// ---------------------------------------------------------------------------
// The books that are not EPUBs (R1 fork 1.5.9): TXT, HTML, FB2 (also zipped)
// and the Kindle files MOBI, PRC, AZW and AZW3 without copy protection.
//
// None of them comes in chapters the way an EPUB does, so opening one reads it
// through once, in pieces, and writes down where it can be cut: at a chapter
// heading, at a page break, at an entry of the book's own contents, and after a
// long stretch without any of these. What is kept is the byte range of each
// part. A part is read, turned into UTF-8 XHTML and handed to the same parser
// the EPUB chapters go through, so everything after that point is shared.
//
// The book itself is never in memory whole, with one exception: an FB2 inside a
// ZIP cannot be read from the middle, and is refused when it is large.
// ---------------------------------------------------------------------------

struct ebook;
typedef struct booksrc booksrc_t;

// True for a file name that ends like a book this player opens.
bool booksrc_is_book_name(const char *name);
// The length of `name` without its book extension.
int booksrc_stem_len(const char *name);

// Opens `path` into `book` (spine, contents, title, author, cover_path).
// False when it is none of the formats above, or damaged. `*locked` is set
// when it is a Kindle book under copy protection.
bool booksrc_open(struct ebook *book, const char *path, bool *locked);
// An FB2 that was packed in a ZIP; `data` lives in the book's arena.
bool booksrc_open_fb2_memory(struct ebook *book, const char *data, uint32_t size);
void booksrc_close(struct ebook *book);

// One member by the name the spine, a picture or a stylesheet gives it.
// NUL-terminated, in `arena`; NULL when there is none or it is over `limit`.
void *booksrc_read(struct ebook *book, const char *name, epub_arena_t *arena, uint32_t limit, uint32_t *size_out);
uint32_t booksrc_size(struct ebook *book, const char *name);

#endif /* EBOOK_BOOKSRC_H */
