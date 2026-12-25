#ifndef EBOOK_TEXTCONV_H
#define EBOOK_TEXTCONV_H

#include <stddef.h>
#include <stdint.h>

// The encodings a book that is not an EPUB may be written in, and the way from
// each of them to UTF-8.
typedef enum {
	TEXT_UTF8 = 0,
	TEXT_CP1252, // western
	TEXT_CP1251, // Cyrillic
	TEXT_CP1258, // Vietnamese, with its loose tone marks joined to their letters
	TEXT_UTF16LE,
	TEXT_UTF16BE,
} text_enc_t;

// The encoding a file seems to be in, from its first bytes. `bom` gets how many
// bytes a byte-order mark takes.
text_enc_t text_guess(const uint8_t *data, size_t len, uint32_t *bom);
// By the name a document declares, or -1.
int text_by_name(const char *name, size_t len);

// How many bytes `out` must hold for `len` bytes in, the final NUL included.
size_t text_room(size_t len);
// Returns the length written. Bytes that are not valid UTF-8 are read as
// Windows-1252, a NUL as a space. Always NUL-terminated.
size_t text_to_utf8(text_enc_t enc, const uint8_t *in, size_t len, char *out);

#endif /* EBOOK_TEXTCONV_H */
