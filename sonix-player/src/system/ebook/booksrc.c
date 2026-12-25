#include "src/system/ebook/booksrc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "src/system/ebook/epub_internal.h"
#include "src/system/ebook/epub_xml.h"
#include "src/system/ebook/mobi.h"
#include "src/system/ebook/textconv.h"

#define SAMPLE (256u * 1024u)
#define STEP (64u * 1024u)
// Text without anything to cut at is cut after this much of it.
#define PART_SOFT (96u * 1024u)
#define SIZE_MAX_TEXT (64u * 1024u * 1024u)
#define FB2_IN_ZIP_MAX (8u * 1024u * 1024u)
#define CSS_MAX (64u * 1024u)
#define IMAGES_MAX 2048u
#define LABEL_MAX 240

typedef enum { SRC_TXT = 1, SRC_HTML, SRC_FB2, SRC_MOBI } src_kind_t;

typedef struct {
	uint32_t start, end;
	uint16_t css[2]; // KF8: the stylesheets of the file this part is in
	bool headless;	 // and whether the part begins after that file's head
} part_t;

typedef struct {
	const char *id;
	uint32_t start, end;
} binary_t;

struct booksrc {
	src_kind_t kind;
	text_enc_t enc;
	FILE *file;
	const char *mem; // instead of the file: an FB2 that came out of a ZIP
	uint32_t size;	 // of the text; for a file, of the file
	mobi_t mobi;

	part_t *parts;
	uint32_t part_count, part_cap;

	char *css; // what an HTML file's <style> said, for the parts after the first
	uint32_t css_len;
	binary_t *binaries;
	uint32_t binary_count;

	// TXT
	bool wrapped; // lines broken to a width, paragraphs told by blank lines
	char newline;
};

// ---------------------------------------------------------------------------
// names
// ---------------------------------------------------------------------------

static const char *const EXTENSIONS[] = {".epub", ".fb2.zip", ".fb2",  ".mobi", ".azw3", ".azw",
										 ".prc",  ".txt",	  ".html", ".htm",	".xhtml"};

int booksrc_stem_len(const char *name) {
	size_t len = strlen(name);
	for (size_t i = 0; i < sizeof(EXTENSIONS) / sizeof(EXTENSIONS[0]); i++) {
		size_t n = strlen(EXTENSIONS[i]);
		if (len > n && strcasecmp(name + len - n, EXTENSIONS[i]) == 0) {
			return (int)(len - n);
		}
	}
	return (int)len;
}

bool booksrc_is_book_name(const char *name) {
	return name[0] != '.' && booksrc_stem_len(name) != (int)strlen(name);
}

// ---------------------------------------------------------------------------
// reading
// ---------------------------------------------------------------------------

static uint32_t src_read(booksrc_t *src, uint32_t at, void *out, uint32_t len) {
	if (at >= src->size) {
		return 0;
	}
	len = len < src->size - at ? len : src->size - at;
	if (src->mem) {
		memcpy(out, src->mem + at, len);
		return len;
	}
	if (src->kind == SRC_MOBI) {
		return mobi_text(&src->mobi, at, out, len);
	}
	return fseek(src->file, (long)at, SEEK_SET) == 0 ? (uint32_t)fread(out, 1, len, src->file) : 0;
}

static char *convert(ebook_t *book, text_enc_t enc, const char *text, size_t len) {
	char *out = arena_alloc(&book->book_arena, text_room(len));
	if (!out) {
		return NULL;
	}
	size_t n = text_to_utf8(enc, (const uint8_t *)text, len, out);
	// Without the space around it, and every run of blanks one space.
	size_t w = 0;
	for (size_t i = 0; i < n; i++) {
		if (isspace((unsigned char)out[i])) {
			if (w && out[w - 1] != ' ') {
				out[w++] = ' ';
			}
		} else {
			out[w++] = out[i];
		}
	}
	while (w && out[w - 1] == ' ') {
		w--;
	}
	out[w] = '\0';
	return w ? out : NULL;
}

// The same for text that still has its &amp;s.
static char *convert_xml(ebook_t *book, text_enc_t enc, const char *text, size_t len) {
	char *plain = convert(book, enc, text, len);
	if (plain) {
		size_t n = strlen(plain);
		char *out = arena_alloc(&book->book_arena, n + 1);
		if (out) {
			epub_xml_unescape(out, n + 1, plain, n);
			return out[0] ? out : NULL;
		}
	}
	return plain;
}

// ---------------------------------------------------------------------------
// cutting a book into parts
// ---------------------------------------------------------------------------

typedef struct cutter {
	ebook_t *book;
	booksrc_t *src;
	uint32_t start;	 // of the part being filled
	uint32_t text;	 // letters in it that are not a heading's
	bool pictures;	 // or it has a picture
	bool open;		 // inside the text at all
	bool failed;
	uint16_t css[2]; // KF8, of the file being read
	uint16_t part_css[2];
	bool part_headless;
	uint32_t toc_part_from; // where this part's contents entries begin
} cutter_t;

static bool part_end(cutter_t *c, uint32_t at) {
	booksrc_t *src = c->src;
	if (at <= c->start || src->part_count >= EPUB_MAX_SPINE) {
		return at <= c->start;
	}
	if (src->part_count == src->part_cap) {
		uint32_t cap = src->part_cap ? src->part_cap * 2 : 64;
		part_t *more = realloc(src->parts, cap * sizeof(*more));
		if (!more) {
			c->failed = true;
			return false;
		}
		src->parts = more;
		src->part_cap = cap;
	}
	part_t *p = &src->parts[src->part_count++];
	p->start = c->start;
	p->end = at;
	memcpy(p->css, c->part_css, sizeof(p->css));
	p->headless = c->part_headless;
	return true;
}

// A place the book can be cut at. Nothing happens while the part has nothing in
// it but headings: a part title and its first chapter stay together.
static void cut(cutter_t *c, uint32_t at, bool headless) {
	if (!c->text && !c->pictures) {
		return;
	}
	if (c->src->part_count + 1 >= EPUB_MAX_SPINE) {
		return; // the last part takes all that is left
	}
	part_end(c, at);
	c->start = at;
	c->text = 0;
	c->pictures = false;
	c->toc_part_from = c->book->toc_count;
	memcpy(c->part_css, c->css, sizeof(c->css));
	c->part_headless = headless;
}

// `label` is in the book's arena. Of two headings with nothing between them the
// later one stays, unless it is the lower of the two.
static void toc_add(cutter_t *c, const char *label, int depth) {
	ebook_t *book = c->book;
	if (!label) {
		return;
	}
	if (!book->toc) {
		book->toc = arena_calloc(&book->book_arena, EPUB_MAX_TOC, sizeof(*book->toc));
		if (!book->toc) {
			return;
		}
	}
	if (!c->text && !c->pictures) {
		while (book->toc_count > c->toc_part_from && book->toc[book->toc_count - 1].depth >= depth) {
			book->toc_count--;
		}
	}
	if (book->toc_count >= EPUB_MAX_TOC) {
		return;
	}
	ebook_toc_entry_t *t = &book->toc[book->toc_count++];
	t->label = label;
	t->depth = (uint8_t)(depth > 6 ? 6 : depth);
	t->spine = c->src->part_count; // the one being filled
}

static uint32_t letters(const char *text, size_t len) {
	uint32_t n = 0;
	for (size_t i = 0; i < len; i++) {
		n += (unsigned char)text[i] > ' ';
	}
	return n;
}

// ---------------------------------------------------------------------------
// tags, out of a stream
// ---------------------------------------------------------------------------

typedef struct scan {
	enum { IN_TEXT, IN_TAG, IN_COMMENT } state;
	char tag[1024]; // the tag being read, NUL-terminated and cut if longer
	size_t tag_len;
	uint32_t tag_at;
	uint32_t at; // where the next byte fed comes from
	int dashes;
	cutter_t *c;
	void (*on_tag)(struct scan *s, const epub_xml_t *x, uint32_t start, uint32_t end);
	void (*on_text)(struct scan *s, const char *text, size_t len);

	// what the two callbacks keep
	int skip;		  // inside <script>, <title> ...
	bool in_style;
	bool in_doc_title;
	int heading;	  // its level while inside one
	char label[LABEL_MAX];
	size_t label_len;
	uint32_t next_toc; // MOBI: the contents entry not reached yet
	bool cut_at_headings;

	int section;	  // FB2: depth of <section>
	bool notes;
	bool in_title_info;
	bool in_cover;
	int name_part;	  // 1 title, 2 first name, 3 middle, 4 last, 5 language
	char author[LABEL_MAX];
	size_t author_len;
	binary_t *binary;
} scan_t;

static void scan_feed(scan_t *s, const char *data, uint32_t len) {
	uint32_t i = 0;
	while (i < len) {
		if (s->state == IN_TEXT) {
			const char *lt = memchr(data + i, '<', len - i);
			uint32_t end = lt ? (uint32_t)(lt - data) : len;
			if (end > i) {
				s->on_text(s, data + i, end - i);
			}
			i = end;
			if (lt) {
				s->state = IN_TAG;
				s->tag_at = s->at + i;
				s->tag[0] = '<';
				s->tag_len = 1;
				i++;
			}
			continue;
		}
		char ch = data[i++];
		if (s->state == IN_COMMENT) {
			if (ch == '>' && s->dashes >= 2) {
				s->state = IN_TEXT;
			}
			s->dashes = ch == '-' ? s->dashes + 1 : 0;
			continue;
		}
		if (s->tag_len == 1 && !isalpha((unsigned char)ch) && ch != '/' && ch != '!' && ch != '?') {
			s->state = IN_TEXT; // a '<' in the text
			s->on_text(s, "<", 1);
			i--;
			continue;
		}
		if (ch == '<') { // the one before never ended
			s->tag_at = s->at + i - 1;
			s->tag_len = 1;
			continue;
		}
		if (s->tag_len < sizeof(s->tag) - 2) {
			s->tag[s->tag_len++] = ch ? ch : ' ';
		}
		if (s->tag_len == 4 && memcmp(s->tag, "<!--", 4) == 0) {
			s->state = IN_COMMENT;
			s->dashes = 0;
			continue;
		}
		if (ch != '>') {
			continue;
		}
		s->state = IN_TEXT;
		if (s->tag[s->tag_len - 1] != '>') {
			s->tag[s->tag_len++] = '>';
		}
		s->tag[s->tag_len] = '\0';
		epub_xml_t x;
		epub_xml_init(&x, s->tag);
		if (s->tag[1] != '!' && s->tag[1] != '?' && epub_xml_next(&x) && x.event != EPUB_XML_TEXT) {
			s->on_tag(s, &x, s->tag_at, s->at + i);
		}
	}
	s->at += len;
}

static void label_text(char *buf, size_t *n, const char *text, size_t len) {
	size_t room = LABEL_MAX - 1 - *n;
	len = len < room ? len : room;
	memcpy(buf + *n, text, len);
	*n += len;
}

static bool one_of(const epub_xml_t *x, const char *const *names) {
	for (; *names; names++) {
		if (epub_xml_is(x, *names)) {
			return true;
		}
	}
	return false;
}

static const char *const SKIPPED[] = {"script", "head", "title", "style", NULL};
static const char *const BLOCKS[] = {"p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "table", "ul", "ol", NULL};

static int heading_level(const epub_xml_t *x) {
	return x->name_len == 2 && (x->name[0] | 32) == 'h' && x->name[1] >= '1' && x->name[1] <= '6' ? x->name[1] - '0' : 0;
}

// ---------------------------------------------------------------------------
// HTML, which is also what is inside a Kindle file
// ---------------------------------------------------------------------------

static void html_text(scan_t *s, const char *text, size_t len) {
	booksrc_t *src = s->c->src;
	if (s->in_style && src->kind == SRC_HTML) {
		if (!src->css) {
			src->css = malloc(CSS_MAX + 1);
		}
		if (src->css && len <= CSS_MAX - src->css_len) {
			memcpy(src->css + src->css_len, text, len);
			src->css_len += (uint32_t)len;
		}
		return;
	}
	if (s->in_doc_title || s->heading) {
		label_text(s->label, &s->label_len, text, len);
	} else if (!s->skip) {
		s->c->text += letters(text, len);
	}
}

static void html_tag(scan_t *s, const epub_xml_t *x, uint32_t start, uint32_t end) {
	(void)end;
	cutter_t *c = s->c;
	booksrc_t *src = c->src;
	bool open = x->event == EPUB_XML_OPEN;
	bool kf8 = src->kind == SRC_MOBI && src->mobi.kf8;

	if (epub_xml_is(x, "title") && !x->self_closing) {
		if (open) {
			s->label_len = 0;
		} else if (s->in_doc_title && src->kind == SRC_HTML && !c->book->title) {
			c->book->title = convert_xml(c->book, src->enc, s->label, s->label_len);
		}
		s->in_doc_title = open;
	}
	if (one_of(x, SKIPPED) && !x->self_closing) {
		s->skip = open ? s->skip + 1 : s->skip > 0 ? s->skip - 1 : 0;
		s->in_style = open && epub_xml_is(x, "style");
		return;
	}
	if (epub_xml_is(x, "body") && open) {
		s->skip = 0; // whatever the head left unclosed
	}
	if (epub_xml_is(x, "meta") && src->kind == SRC_HTML && !c->book->author) {
		const char *name = NULL, *value = NULL;
		size_t name_len = 0, value_len = 0;
		if (epub_xml_attr(x, "name", &name, &name_len) && name_len == 6 && strncasecmp(name, "author", 6) == 0 &&
			epub_xml_attr(x, "content", &value, &value_len)) {
			c->book->author = convert_xml(c->book, src->enc, value, value_len);
		}
	}
	if (kf8 && open && epub_xml_is(x, "link")) {
		const char *href = NULL;
		size_t len = 0;
		if (epub_xml_attr(x, "href", &href, &len) && len > 12 && strncmp(href, "kindle:flow:", 12) == 0) {
			c->css[c->css[0] ? 1 : 0] = (uint16_t)strtoul(href + 12, NULL, 32);
		}
	}

	bool ncx = src->kind == SRC_MOBI && src->mobi.toc_count > 0;
	bool reached = false;
	if (open) {
		while (s->next_toc < src->mobi.toc_count && src->mobi.toc[s->next_toc].pos <= start) {
			s->next_toc++;
			reached = true;
		}
	}
	int level = heading_level(x);
	bool block = open && one_of(x, BLOCKS);
	if (kf8 && open && epub_xml_is(x, "html")) {
		cut(c, start, false);
		c->css[0] = c->css[1] = 0;
		if (!c->text && !c->pictures) {
			c->start = start;
			c->part_headless = false;
		}
	} else if (open && epub_xml_is(x, "pagebreak")) {
		cut(c, start, false);
	} else if ((reached && !s->skip) || (block && c->text > PART_SOFT) ||
			   (open && !ncx && s->cut_at_headings && level > 0 && level <= 2)) {
		cut(c, start, kf8);
	}

	if (open && (epub_xml_is(x, "img") || epub_xml_is(x, "image"))) {
		c->pictures = true;
	}
	if (!level || ncx) {
		return;
	}
	if (open && !x->self_closing) {
		s->heading = level;
		s->label_len = 0;
	} else if (!open && s->heading) {
		if (s->heading <= 2) {
			toc_add(c, convert_xml(c->book, src->enc, s->label, s->label_len), s->heading - 1);
		}
		s->heading = 0;
	}
}

// ---------------------------------------------------------------------------
// FB2
// ---------------------------------------------------------------------------

static void fb2_text(scan_t *s, const char *text, size_t len) {
	if (s->binary) {
		return;
	}
	if (s->name_part || s->heading) {
		label_text(s->label, &s->label_len, text, len);
	} else if (s->c->open) {
		s->c->text += letters(text, len);
	}
}

static void fb2_tag(scan_t *s, const epub_xml_t *x, uint32_t start, uint32_t end) {
	cutter_t *c = s->c;
	ebook_t *book = c->book;
	booksrc_t *src = c->src;
	bool open = x->event == EPUB_XML_OPEN;
	const char *v = NULL;
	size_t n = 0;

	if (epub_xml_is(x, "binary")) {
		if (open && !x->self_closing && src->binary_count < IMAGES_MAX && epub_xml_attr(x, "id", &v, &n)) {
			if (!src->binaries) {
				src->binaries = calloc(IMAGES_MAX, sizeof(*src->binaries));
			}
			s->binary = src->binaries ? &src->binaries[src->binary_count] : NULL;
			if (s->binary) {
				s->binary->id = arena_strndup(&book->book_arena, v, n);
				s->binary->start = end;
			}
		} else if (!open && s->binary) {
			s->binary->end = start;
			src->binary_count += s->binary->id != NULL;
			s->binary = NULL;
		}
		return;
	}
	if (epub_xml_is(x, "title-info")) {
		s->in_title_info = open;
	}
	if (s->in_title_info) {
		static const char *const NAMES[] = {"book-title", "first-name", "middle-name", "last-name", "lang", NULL};
		for (int i = 0; NAMES[i]; i++) {
			if (!epub_xml_is(x, NAMES[i]) || x->self_closing) {
				continue;
			}
			if (open) {
				s->name_part = i + 1;
				s->label_len = 0;
			} else if (s->name_part) {
				char *text = convert_xml(book, src->enc, s->label, s->label_len);
				if (i == 0 && !book->title) {
					book->title = text;
				} else if (i == 4 && !book->language) {
					book->language = text;
				} else if (i >= 1 && i <= 3 && text) {
					if (s->author_len) {
						label_text(s->author, &s->author_len, " ", 1);
					}
					label_text(s->author, &s->author_len, text, strlen(text));
				}
				s->name_part = 0;
			}
		}
		if (epub_xml_is(x, "author") && !open && s->author_len) {
			// Several authors, one after the other. A name cut by the buffer may
			// end inside a letter, which the conversion takes care of.
			char *one = convert(book, TEXT_UTF8, s->author, s->author_len);
			char *both = book->author && one ? arena_alloc(&book->book_arena, strlen(book->author) + strlen(one) + 3) : NULL;
			if (both) {
				sprintf(both, "%s, %s", book->author, one);
				book->author = both;
			} else if (!book->author) {
				book->author = one;
			}
			s->author_len = 0;
		}
		if (epub_xml_is(x, "sequence") && open && !book->series && epub_xml_attr(x, "name", &v, &n)) {
			book->series = convert_xml(book, src->enc, v, n);
			book->series_number = epub_xml_attr(x, "number", &v, &n) ? strtod(v, NULL) : 0;
		}
		if (epub_xml_is(x, "coverpage")) {
			s->in_cover = open;
		}
		if (s->in_cover && open && epub_xml_is(x, "image") && !book->cover_path && epub_xml_attr(x, "href", &v, &n) &&
			n > 1 && v[0] == '#') {
			book->cover_path = arena_strndup(&book->book_arena, v + 1, n - 1);
		}
		return;
	}

	if (epub_xml_is(x, "body")) {
		if (open) {
			if (!c->open) {
				c->start = start;
				c->open = true;
			} else {
				cut(c, start, false);
			}
			s->notes = epub_xml_attr(x, "name", &v, &n);
			s->section = 0;
		} else if (c->open) {
			c->toc_part_from = book->toc_count;
			if (c->text || c->pictures) {
				part_end(c, end);
				c->text = 0;
				c->pictures = false;
			}
			c->start = end;
			c->open = false;
		}
		return;
	}
	if (!c->open) {
		return;
	}
	if (epub_xml_is(x, "section")) {
		if (open && !s->notes) {
			cut(c, start, false);
		}
		s->section += open ? 1 : -1;
		return;
	}
	if (epub_xml_is(x, "image") && open) {
		c->pictures = true;
	}
	if (epub_xml_is(x, "title") && !x->self_closing) {
		if (open) {
			s->heading = 1;
			s->label_len = 0;
		} else if (s->heading) {
			if (!s->notes && s->section > 0) {
				toc_add(c, convert_xml(book, src->enc, s->label, s->label_len), s->section - 1);
			}
			s->heading = 0;
		}
		return;
	}
	if (s->heading && epub_xml_is(x, "p") && open && s->label_len) {
		label_text(s->label, &s->label_len, " ", 1); // a title of two lines
	}
	if (open && epub_xml_is(x, "p") && !s->heading && c->text > PART_SOFT) {
		cut(c, start, false);
	}
}

// ---------------------------------------------------------------------------
// plain text
// ---------------------------------------------------------------------------

static bool word_is(const char **p, const char *word) {
	size_t n = strlen(word);
	if (strncasecmp(*p, word, n) != 0) {
		return false;
	}
	*p += n;
	return true;
}

// "Chapter 12", "CHƯƠNG IV: ...", "Part Two", "Epilogue", 第十二章: a line that
// names a chapter. `s` is trimmed UTF-8.
static bool is_heading(const char *s, size_t len) {
	if (len < 3 || len > 160) {
		return false;
	}
	if (len >= 9 && memcmp(s, "\xE7\xAC\xAC", 3) == 0) { // 第
		static const char *const UNITS[] = {"\xE7\xAB\xA0", "\xE5\x9B\x9E", "\xE8\xAF\x9D",
											"\xE8\xA9\xB1", "\xE5\x8D\xB7", "\xE7\xAF\x80"};
		for (size_t i = 6; i + 3 <= len && i <= 24; i += 3) {
			for (size_t k = 0; k < 6; k++) {
				if (memcmp(s + i, UNITS[k], 3) == 0) {
					return true;
				}
			}
		}
		return false;
	}
	static const char *const ALONE[] = {"prologue", "epilogue", "foreword", "preface", "afterword"};
	for (size_t i = 0; i < 5; i++) {
		size_t n = strlen(ALONE[i]);
		if (len >= n && len <= n + 1 && strncasecmp(s, ALONE[i], n) == 0) {
			return true;
		}
	}
	// strncasecmp leaves letters outside ASCII alone, hence the two cases.
	static const char *const WORDS[] = {"chapter", "chương", "chƯƠng", "chuong", "phần", "phẦn", "quyển", "quyỂn",
										"hồi",	   "hỒi",	 "part",   "book",	 "volume"};
	const char *p = s;
	bool word = false;
	for (size_t i = 0; i < sizeof(WORDS) / sizeof(WORDS[0]) && !word; i++) {
		word = word_is(&p, WORDS[i]);
	}
	if (!word || *p != ' ') {
		return false;
	}
	while (*p == ' ') {
		p++;
	}
	size_t n = strspn(p, "0123456789");
	if (!n) {
		n = strspn(p, "IVXLCDM");
	}
	if (!n) {
		static const char *const NUMBERS[] = {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
											  "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen",
											  "seventeen", "eighteen", "nineteen", "twenty", "thirty", "forty", "fifty"};
		for (size_t i = 0; i < sizeof(NUMBERS) / sizeof(NUMBERS[0]); i++) {
			size_t k = strlen(NUMBERS[i]);
			if (strncasecmp(p, NUMBERS[i], k) == 0 && !isalpha((unsigned char)p[k])) {
				n = k;
				break;
			}
		}
	}
	// "Chapter 3 of the book says" is a sentence and no heading: after the
	// number comes the end of the line, a mark, or a name with a capital.
	const char *q = p + n;
	if (!n || isalpha((unsigned char)*q)) {
		return false;
	}
	while (*q == ' ') {
		q++;
	}
	bool english = (*s | 32) == 'b' || (*s | 32) == 'v' || strncasecmp(s, "pa", 2) == 0 || strncasecmp(s, "cha", 3) == 0;
	return !(english && islower((unsigned char)*q)) && len <= 120;
}

typedef struct {
	cutter_t *c;
	bool prev_blank;
	bool want_cut; // the part is long enough: at the next paragraph
} txt_scan_t;

static const char *trim(char *text, size_t *len) {
	while (*len && isspace((unsigned char)text[*len - 1])) {
		(*len)--;
	}
	text[*len] = '\0';
	size_t skip = 0;
	while (skip < *len && isspace((unsigned char)text[skip])) {
		skip++;
	}
	*len -= skip;
	return text + skip;
}

// One line: `head` holds its first bytes, `len` how long all of it is.
static void txt_line(txt_scan_t *t, const uint8_t *head, uint32_t have, uint32_t at, uint32_t len) {
	booksrc_t *src = t->c->src;
	char text[1300];
	size_t n = text_to_utf8(src->enc, head, have, text);
	const char *line = trim(text, &n);
	if (!n && len <= have) {
		t->prev_blank = true;
		return;
	}
	bool begins = t->prev_blank || !src->wrapped;
	if (len <= have && begins && is_heading(line, n)) {
		cut(t->c, at, false);
		char *label = arena_strndup(&t->c->book->book_arena, line, n);
		toc_add(t->c, label, 0);
	} else {
		if (t->c->text > PART_SOFT && begins) {
			cut(t->c, at, false);
		}
		t->c->text += len;
	}
	t->prev_blank = false;
}

// Lines of a width, with empty lines between the paragraphs?
static void txt_shape(booksrc_t *src, const char *text) {
	uint32_t lines = 0, blank = 0, longer = 0;
	size_t total = 0;
	src->newline = strchr(text, '\n') ? '\n' : '\r';
	for (const char *p = text; *p;) {
		const char *e = strchr(p, src->newline);
		size_t len = e ? (size_t)(e - p) : strlen(p);
		size_t used = 0, wide = 0; // letters, not the bytes they take
		for (size_t i = 0; i < len; i++) {
			used += !isspace((unsigned char)p[i]);
			wide += ((unsigned char)p[i] & 0xC0) != 0x80;
		}
		if (used) {
			lines++;
			total += wide;
			longer += wide > 100;
		} else {
			blank++;
		}
		p += len + (e ? 1 : 0);
	}
	src->wrapped = lines > 20 && blank * 20 > lines && blank * 10 < lines * 9 && longer * 50 < lines && total / lines > 35;
}

static bool txt_open(cutter_t *c, const uint8_t *sample, uint32_t have) {
	booksrc_t *src = c->src;
	uint32_t bom = 0;
	src->enc = text_guess(sample, have, &bom);
	bool wide = src->enc == TEXT_UTF16LE || src->enc == TEXT_UTF16BE;
	if (!wide && memchr(sample, 0, have)) {
		return false; // not text
	}
	char *shape = malloc(text_room(have));
	if (!shape) {
		return false;
	}
	text_to_utf8(src->enc, sample + bom, have - bom, shape);
	txt_shape(src, shape);
	free(shape);

	uint8_t *buf = malloc(STEP);
	if (!buf) {
		return false;
	}
	txt_scan_t t = {.c = c, .prev_blank = true};
	c->start = bom;
	uint8_t head[400];
	uint32_t line_at = bom, line_len = 0;
	uint32_t unit = wide ? 2 : 1, low = src->enc == TEXT_UTF16BE ? 1 : 0;
	for (uint32_t at = bom; at < src->size;) {
		uint32_t n = src_read(src, at, buf, STEP) / unit * unit;
		if (!n) {
			break;
		}
		for (uint32_t i = 0; i < n; i += unit) {
			bool end = buf[i + (wide ? low : 0)] == (uint8_t)src->newline && (!wide || buf[i + 1 - low] == 0);
			// A file with no line ends at all is cut between two words.
			end = end || (line_len > PART_SOFT && buf[i + (wide ? low : 0)] == ' ');
			if (end) {
				txt_line(&t, head, line_len < sizeof(head) ? line_len : (uint32_t)sizeof(head), line_at, line_len);
				line_at = at + i + unit;
				line_len = 0;
				continue;
			}
			if (line_len + unit <= sizeof(head)) {
				memcpy(head + line_len, buf + i, unit);
			}
			line_len += unit;
		}
		at += n;
	}
	free(buf);
	if (line_len) {
		txt_line(&t, head, line_len < sizeof(head) ? line_len : (uint32_t)sizeof(head), line_at, line_len);
	}
	return true;
}

// ---------------------------------------------------------------------------
// opening
// ---------------------------------------------------------------------------

static bool holds(const char *text, size_t len, const char *what) {
	size_t n = strlen(what);
	for (size_t i = 0; i + n <= len; i++) {
		if (strncasecmp(text + i, what, n) == 0) {
			return true;
		}
	}
	return false;
}

// `charset=...` of an HTML <meta>, `encoding="..."` of an XML declaration, and
// what the bytes look like when there is neither.
static text_enc_t declared_encoding(const uint8_t *sample, uint32_t len) {
	uint32_t bom = 0;
	text_enc_t guess = text_guess(sample, len, &bom);
	if (bom || guess == TEXT_UTF16LE || guess == TEXT_UTF16BE) {
		return guess;
	}
	static const char *const KEYS[] = {"charset=", "encoding="};
	const char *text = (const char *)sample;
	uint32_t near = len < 4096 ? len : 4096;
	for (int k = 0; k < 2; k++) {
		size_t kn = strlen(KEYS[k]);
		for (size_t i = 0; i + kn < near; i++) {
			if (strncasecmp(text + i, KEYS[k], kn) == 0) {
				size_t from = i + kn;
				while (from < near && (text[from] == '"' || text[from] == '\'')) {
					from++;
				}
				size_t to = from;
				while (to < near && (isalnum((unsigned char)text[to]) || text[to] == '-' || text[to] == '_')) {
					to++;
				}
				int enc = text_by_name(text + from, to - from);
				// Files saved again as UTF-8 often still declare the old one.
				if (enc >= 0 && (enc == TEXT_UTF8 || guess != TEXT_UTF8)) {
					return (text_enc_t)enc;
				}
				return guess;
			}
		}
	}
	return guess;
}

static bool scan_markup(cutter_t *c, bool fb2, bool cut_at_headings) {
	booksrc_t *src = c->src;
	scan_t *s = calloc(1, sizeof(*s));
	char *buf = src->kind == SRC_MOBI ? NULL : malloc(STEP);
	if (!s || (!buf && src->kind != SRC_MOBI)) {
		free(s);
		return false;
	}
	s->c = c;
	s->on_tag = fb2 ? fb2_tag : html_tag;
	s->on_text = fb2 ? fb2_text : html_text;
	s->cut_at_headings = cut_at_headings;
	if (src->kind == SRC_MOBI) {
		uint32_t stop = src->mobi.kf8 && src->mobi.flow_count ? src->mobi.flows[1] : UINT32_MAX;
		for (uint32_t i = 0; i < src->mobi.text_records; i++) {
			uint32_t len = 0;
			const uint8_t *text = mobi_record(&src->mobi, i, &len);
			if (s->at < stop) {
				scan_feed(s, (const char *)text, len < stop - s->at ? len : stop - s->at);
			}
		}
		src->size = src->mobi.text_len;
	} else {
		uint32_t n;
		for (uint32_t at = 0; (n = src_read(src, at, buf, STEP)) > 0; at += n) {
			scan_feed(s, buf, n);
		}
	}
	if (!fb2) {
		c->start = c->start < s->at ? c->start : s->at;
		if (c->text || c->pictures || !src->part_count) {
			part_end(c, s->at);
		}
	} else if (c->open && (c->text || c->pictures)) {
		part_end(c, s->at); // a file cut short
	}
	free(buf);
	free(s);
	return true;
}

static uint32_t part_at(const booksrc_t *src, uint32_t pos) {
	uint32_t lo = 0, hi = src->part_count;
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (src->parts[mid].start <= pos) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return lo;
}

static int by_position(const void *a, const void *b) {
	uint32_t x = ((const mobi_toc_t *)a)->pos, y = ((const mobi_toc_t *)b)->pos;
	if (x == y) {
		return (int)((const mobi_toc_t *)a)->depth - (int)((const mobi_toc_t *)b)->depth;
	}
	return x < y ? -1 : 1;
}

static bool mobi_book(cutter_t *c, bool *locked) {
	ebook_t *book = c->book;
	booksrc_t *src = c->src;
	src->kind = SRC_MOBI;
	if (!mobi_open(&src->mobi, src->file, &book->book_arena, locked)) {
		return false;
	}
	mobi_t *m = &src->mobi;
	src->enc = m->utf8 ? TEXT_UTF8 : TEXT_CP1252;
	if (m->toc_count) {
		// The index lists all the parts first and then all the chapters.
		qsort(m->toc, m->toc_count, sizeof(*m->toc), by_position);
	}
	if (!scan_markup(c, false, true)) {
		return false;
	}
	if (m->toc_count && src->part_count) {
		book->toc = arena_calloc(&book->book_arena, m->toc_count, sizeof(*book->toc));
		for (uint32_t i = 0; book->toc && i < m->toc_count; i++) {
			const char *label = convert_xml(book, src->enc, m->toc[i].label, strlen(m->toc[i].label));
			if (label) {
				ebook_toc_entry_t *t = &book->toc[book->toc_count++];
				t->label = label;
				t->depth = m->toc[i].depth;
				t->spine = part_at(src, m->toc[i].pos);
			}
		}
	}
	if (m->title) {
		book->title = convert_xml(book, src->enc, m->title, strlen(m->title));
	}
	if (m->author) {
		book->author = convert_xml(book, src->enc, m->author, strlen(m->author));
	}
	if (m->language) {
		book->language = convert(book, TEXT_UTF8, m->language, strlen(m->language));
	}
	if (m->cover >= 0) {
		char name[32];
		snprintf(name, sizeof(name), "recindex:%d", m->cover + 1);
		book->cover_path = arena_strdup(&book->book_arena, name);
	}
	return true;
}

// The spine out of the parts: their names are their numbers.
static bool finish(cutter_t *c) {
	ebook_t *book = c->book;
	booksrc_t *src = c->src;
	if (c->failed || !src->part_count) {
		return false;
	}
	book->spine = arena_calloc(&book->book_arena, src->part_count, sizeof(*book->spine));
	char *names = arena_alloc(&book->book_arena, src->part_count * 12u);
	if (!book->spine || !names) {
		return false;
	}
	for (uint32_t i = 0; i < src->part_count; i++) {
		snprintf(names + i * 12, 12, "@%u", (unsigned)i);
		book->spine[i].path = names + i * 12;
	}
	book->spine_count = src->part_count;
	for (uint32_t i = 0; i < book->toc_count; i++) {
		if (book->toc[i].spine >= src->part_count) {
			book->toc[i].spine = src->part_count - 1; // a heading with nothing after it
		}
	}
	book->opf_dir = (char *)"";
	return true;
}

static bool open_any(ebook_t *book, const char *path, bool *locked) {
	cutter_t c = {.book = book, .src = book->source};
	booksrc_t *src = book->source;
	uint32_t want = src->size < SAMPLE ? src->size : SAMPLE;
	uint8_t *sample = malloc(want + 1u);
	if (!sample) {
		return false;
	}
	uint32_t have = src_read(src, 0, sample, want);
	sample[have] = 0;
	const char *text = (const char *)sample;
	size_t len = strlen(path);
	bool ok = false;

	if (have > 78 && memcmp(sample + 60, "BOOKMOBI", 8) == 0) {
		ok = mobi_book(&c, locked);
	} else if (src->size <= SIZE_MAX_TEXT && holds(text, have < 4096 ? have : 4096, "<FictionBook")) {
		src->kind = SRC_FB2;
		src->enc = declared_encoding(sample, have);
		ok = scan_markup(&c, true, false);
	} else if (src->size <= SIZE_MAX_TEXT && len > 4 && strcasecmp(path + len - 4, ".txt") == 0) {
		src->kind = SRC_TXT;
		ok = txt_open(&c, sample, have);
		if (ok && (c.text || !src->part_count)) {
			part_end(&c, src->size);
		}
	} else if (src->size <= SIZE_MAX_TEXT && !memchr(sample, 0, have) &&
			   (holds(text, have, "<html") || holds(text, have, "<body") || holds(text, have, "<p"))) {
		src->kind = SRC_HTML;
		src->enc = declared_encoding(sample, have);
		ok = scan_markup(&c, false, true);
	}
	free(sample);
	return ok && finish(&c);
}

static bool begin(ebook_t *book) {
	book->source = calloc(1, sizeof(*book->source));
	return book->source != NULL;
}

bool booksrc_open(ebook_t *book, const char *path, bool *locked) {
	if (!begin(book)) {
		return false;
	}
	booksrc_t *src = book->source;
	src->file = fopen(path, "rb");
	if (!src->file || fseek(src->file, 0, SEEK_END) != 0) {
		return false;
	}
	long size = ftell(src->file);
	if (size <= 0 || size > 0x40000000L) {
		return false;
	}
	src->size = (uint32_t)size;
	return open_any(book, path, locked);
}

bool booksrc_open_fb2_memory(ebook_t *book, const char *data, uint32_t size) {
	bool locked = false;
	if (!data || !size || size > FB2_IN_ZIP_MAX || !begin(book)) {
		return false;
	}
	book->source->mem = data;
	book->source->size = size;
	return open_any(book, "", &locked) && book->source->kind == SRC_FB2;
}

void booksrc_close(ebook_t *book) {
	booksrc_t *src = book->source;
	if (!src) {
		return;
	}
	mobi_close(&src->mobi);
	if (src->file) {
		fclose(src->file);
	}
	free(src->parts);
	free(src->css);
	free(src->binaries);
	free(src);
	book->source = NULL;
}

// ---------------------------------------------------------------------------
// a part, as XHTML
// ---------------------------------------------------------------------------

typedef struct {
	char *text;
	size_t len, cap;
	bool failed;
} out_t;

static void out_add(out_t *o, const char *text, size_t len) {
	if (o->len + len + 1 > o->cap) {
		size_t cap = o->cap ? o->cap * 2 : 64 * 1024;
		while (cap < o->len + len + 1) {
			cap *= 2;
		}
		char *more = o->failed ? NULL : realloc(o->text, cap);
		if (!more) {
			o->failed = true;
			return;
		}
		o->text = more;
		o->cap = cap;
	}
	memcpy(o->text + o->len, text, len);
	o->len += len;
	o->text[o->len] = '\0';
}

static void out_str(out_t *o, const char *text) { out_add(o, text, strlen(text)); }

static void out_escaped(out_t *o, const char *text, size_t len) {
	size_t from = 0;
	for (size_t i = 0; i < len; i++) {
		const char *e = text[i] == '&' ? "&amp;" : text[i] == '<' ? "&lt;" : text[i] == '>' ? "&gt;" : NULL;
		if (e) {
			out_add(o, text + from, i - from);
			out_str(o, e);
			from = i + 1;
		}
	}
	out_add(o, text + from, len - from);
}

// One paragraph of a text file. One of many pages is given to the reader in
// pieces, which it can lay out a great deal faster.
#define PARAGRAPH_MAX 6000u
static void out_paragraph(out_t *o, const char *line, size_t len) {
	while (len > PARAGRAPH_MAX) {
		size_t n = PARAGRAPH_MAX;
		while (n > PARAGRAPH_MAX / 2 && line[n] != ' ') {
			n--;
		}
		if (line[n] != ' ') {
			break;
		}
		out_escaped(o, line, n);
		out_str(o, "</p>\n<p>");
		line += n + 1;
		len -= n + 1;
	}
	out_escaped(o, line, len);
}

static void txt_write(const booksrc_t *src, out_t *o, char *text) {
	bool in_p = false, prev_blank = true, prev_indented = false;
	out_str(o, "<body>");
	for (char *p = text; *p;) {
		char *e = strchr(p, src->newline);
		size_t len = e ? (size_t)(e - p) : strlen(p);
		char *next = p + len + (e ? 1 : 0);
		bool indented = len > 1 && (p[0] == '\t' || (p[0] == ' ' && p[1] == ' '));
		const char *line = trim(p, &len);
		if (!len) {
			prev_blank = true;
			p = next;
			continue;
		}
		if ((prev_blank || !src->wrapped) && is_heading(line, len)) {
			out_str(o, in_p ? "</p><h2>" : "<h2>");
			out_escaped(o, line, len);
			out_str(o, "</h2>");
			in_p = false;
			prev_blank = true;
			p = next;
			continue;
		}
		if (in_p && src->wrapped && !prev_blank && !(indented && !prev_indented) && !(indented && prev_indented)) {
			out_str(o, " ");
		} else {
			out_str(o, in_p ? "</p>\n<p>" : "<p>");
		}
		in_p = true;
		out_paragraph(o, line, len);
		prev_blank = false;
		prev_indented = indented;
		p = next;
	}
	out_str(o, in_p ? "</p></body>" : "</body>");
}

// Copies HTML and puts right what the parser takes literally: a <br> that is
// never closed, a <p> that ends where the next one begins.
static void html_write(const booksrc_t *src, out_t *o, const char *text, const part_t *part) {
	static const char *const VOID_TAGS[] = {"br", "hr", "img", "image", "meta", "link", "input", "col", "area", "base", "wbr", NULL};
	if (src->kind == SRC_MOBI && src->mobi.kf8) {
		for (int i = 0; part->headless && i < 2; i++) {
			if (part->css[i]) {
				static const char DIGITS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUV";
				char link[96];
				snprintf(link, sizeof(link), "<link rel=\"stylesheet\" href=\"kindle:flow:%c%c\"/>",
						 DIGITS[part->css[i] / 32 % 32], DIGITS[part->css[i] % 32]);
				out_str(o, link);
			}
		}
	} else if (src->css && part != src->parts) {
		out_str(o, "<style>");
		out_add(o, src->css, src->css_len);
		out_str(o, "</style>");
	}
	epub_xml_t x;
	epub_xml_init(&x, text);
	bool in_p = false;
	while (epub_xml_next(&x)) {
		if (x.event == EPUB_XML_TEXT) {
			if (x.text_len == 1 && x.text[0] == '<') {
				out_str(o, "&lt;");
			} else {
				out_add(o, x.text, x.text_len);
			}
			continue;
		}
		bool open = x.event == EPUB_XML_OPEN;
		bool p = epub_xml_is(&x, "p");
		if (epub_xml_is(&x, "pagebreak")) {
			continue;
		}
		if (in_p && open && one_of(&x, BLOCKS)) {
			out_str(o, "</p>");
			in_p = false;
		}
		if (p && !x.self_closing) {
			if (!open && !in_p) {
				continue;
			}
			in_p = open;
		}
		out_str(o, open ? "<" : "</");
		out_add(o, x.name, x.name_len);
		if (open) {
			out_add(o, x.attrs, x.attrs_len);
			out_str(o, x.self_closing || one_of(&x, VOID_TAGS) ? "/>" : ">");
		} else {
			out_str(o, ">");
		}
	}
}

static void fb2_write(out_t *o, const char *text) {
	static const char *const SAME[] = {"p", "strong", "sup", "sub", "table", "tr", "td", "th", NULL};
	epub_xml_t x;
	epub_xml_init(&x, text);
	bool title = false, first = false;
	out_str(o, "<body>");
	while (epub_xml_next(&x)) {
		if (x.event == EPUB_XML_TEXT) {
			out_add(o, x.text, x.text_len);
			continue;
		}
		bool open = x.event == EPUB_XML_OPEN;
		if (epub_xml_is(&x, "title")) {
			if (!x.self_closing) {
				out_str(o, open ? "<h2>" : "</h2>");
				title = first = open;
			}
		} else if (epub_xml_is(&x, "subtitle")) {
			if (!x.self_closing) {
				out_str(o, open ? "<h4>" : "</h4>");
			}
		} else if (title && epub_xml_is(&x, "p")) {
			if (open) {
				out_str(o, first ? "" : "<br/>"); // one heading, however many lines
				first = false;
			}
		} else if (epub_xml_is(&x, "emphasis")) {
			out_str(o, open ? "<i>" : "</i>");
		} else if (epub_xml_is(&x, "epigraph") || epub_xml_is(&x, "cite")) {
			if (!x.self_closing) {
				out_str(o, open ? "<blockquote>" : "</blockquote>");
			}
		} else if (epub_xml_is(&x, "v") || epub_xml_is(&x, "text-author")) {
			if (!x.self_closing) {
				out_str(o, open ? "<p><i>" : "</i></p>");
			}
		} else if (epub_xml_is(&x, "image") && open) {
			const char *href = NULL;
			size_t len = 0;
			if (epub_xml_attr(&x, "href", &href, &len) && len > 1 && href[0] == '#') {
				out_str(o, "<img src=\"");
				out_add(o, href + 1, len - 1);
				out_str(o, "\"/>");
			}
		} else if (one_of(&x, SAME)) {
			if (!(x.self_closing && epub_xml_is(&x, "p"))) {
				out_str(o, open ? "<" : "</");
				out_add(o, x.name, x.name_len);
				out_str(o, x.self_closing ? "/>" : ">");
			}
		}
	}
	out_str(o, "</body>");
}

static char *read_part(booksrc_t *src, uint32_t index, epub_arena_t *arena, uint32_t limit, uint32_t *size) {
	const part_t *part = &src->parts[index];
	uint32_t len = part->end - part->start;
	if (len > limit) {
		len = limit;
	}
	uint8_t *raw = malloc(len + 1u);
	char *text = raw ? malloc(text_room(len)) : NULL;
	out_t o = {0};
	char *result = NULL;
	uint32_t have = text ? src_read(src, part->start, raw, len) : 0;
	if (have) {
		text_to_utf8(src->enc, raw, have, text);
		free(raw);
		raw = NULL;
		if (src->kind == SRC_TXT) {
			txt_write(src, &o, text);
		} else if (src->kind == SRC_FB2) {
			fb2_write(&o, text);
		} else {
			html_write(src, &o, text, part);
		}
		if (!o.failed && o.text) {
			result = arena_strndup(arena, o.text, o.len);
			*size = (uint32_t)o.len;
		}
	}
	free(raw);
	free(text);
	free(o.text);
	return result;
}

// ---------------------------------------------------------------------------
// pictures and stylesheets
// ---------------------------------------------------------------------------

static void *read_binary(booksrc_t *src, const char *id, epub_arena_t *arena, uint32_t limit, uint32_t *size) {
	for (uint32_t i = 0; i < src->binary_count; i++) {
		const binary_t *b = &src->binaries[i];
		if (strcmp(b->id, id) != 0 || b->end <= b->start || (b->end - b->start) / 3 * 2 > limit) {
			continue;
		}
		uint32_t len = b->end - b->start;
		uint8_t *data = arena_alloc(arena, len + 1u);
		if (!data) {
			return NULL;
		}
		len = src_read(src, b->start, data, len);
		// In place: four letters become three bytes.
		uint32_t n = 0, bits = 0, held = 0;
		for (uint32_t k = 0; k < len && data[k] != '='; k++) {
			uint8_t ch = data[k];
			int v = ch >= 'A' && ch <= 'Z'	 ? ch - 'A'
					: ch >= 'a' && ch <= 'z' ? ch - 'a' + 26
					: ch >= '0' && ch <= '9' ? ch - '0' + 52
					: ch == '+'				 ? 62
					: ch == '/'				 ? 63
											 : -1;
			if (v < 0) {
				continue;
			}
			held = held << 6 | (uint32_t)v;
			bits += 6;
			if (bits >= 8) {
				bits -= 8;
				data[n++] = (uint8_t)(held >> bits);
			}
		}
		data[n] = 0;
		*size = n;
		return n ? data : NULL;
	}
	return NULL;
}

void *booksrc_read(ebook_t *book, const char *name, epub_arena_t *arena, uint32_t limit, uint32_t *size_out) {
	booksrc_t *src = book->source;
	uint32_t size = 0;
	void *data = NULL;
	if (name[0] == '@') {
		uint32_t index = (uint32_t)strtoul(name + 1, NULL, 10);
		data = index < src->part_count ? read_part(src, index, arena, limit, &size) : NULL;
	} else if (src->kind == SRC_FB2) {
		data = read_binary(src, name, arena, limit, &size);
	} else if (src->kind == SRC_MOBI) {
		uint32_t n;
		if (strncmp(name, "kindle:flow:", 12) == 0) {
			n = (uint32_t)strtoul(name + 12, NULL, 32);
			if (n && n < src->mobi.flow_count && src->mobi.flows[2 * n + 1] > src->mobi.flows[2 * n] &&
				src->mobi.flows[2 * n + 1] - src->mobi.flows[2 * n] <= limit) {
				uint32_t len = src->mobi.flows[2 * n + 1] - src->mobi.flows[2 * n];
				uint8_t *text = arena_alloc(arena, len + 1u);
				if (text) {
					size = mobi_text(&src->mobi, src->mobi.flows[2 * n], text, len);
					text[size] = 0;
					data = size ? text : NULL;
				}
			}
		} else {
			n = strncmp(name, "kindle:embed:", 13) == 0 ? (uint32_t)strtoul(name + 13, NULL, 32)
				: strncmp(name, "recindex:", 9) == 0	? (uint32_t)strtoul(name + 9, NULL, 10)
														: 0;
			data = n ? mobi_image(&src->mobi, n - 1, arena, limit, &size) : NULL;
		}
	}
	if (size_out) {
		*size_out = data ? size : 0;
	}
	return data;
}

uint32_t booksrc_size(ebook_t *book, const char *name) {
	booksrc_t *src = book->source;
	uint32_t index = name[0] == '@' ? (uint32_t)strtoul(name + 1, NULL, 10) : UINT32_MAX;
	return index < src->part_count ? src->parts[index].end - src->parts[index].start : 0;
}
