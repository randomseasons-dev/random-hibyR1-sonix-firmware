#include "src/system/ebook/mobi.h"

#include <stdlib.h>
#include <string.h>

#define NONE 0xFFFFFFFFu
#define CACHE_SIZE 65536u // one text record unpacked; they are 4 KB as a rule
#define RECORD_MAX (4u * 1024u * 1024u)
#define TOC_MAX 2048u
#define PHRASE_DEPTH 24

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

// ---------------------------------------------------------------------------
// records
// ---------------------------------------------------------------------------

static uint32_t record_size(const mobi_t *m, uint32_t i) {
	return i < m->record_count && m->records[i + 1] > m->records[i] ? m->records[i + 1] - m->records[i] : 0;
}

static uint8_t *record_read(mobi_t *m, uint32_t i, epub_arena_t *arena, uint32_t limit, uint32_t *size) {
	uint32_t len = record_size(m, i);
	*size = 0;
	if (!len || len > limit) {
		return NULL;
	}
	uint8_t *data = arena_alloc(arena, len + 4u);
	if (!data || fseek(m->file, (long)m->records[i], SEEK_SET) != 0 || fread(data, 1, len, m->file) != len) {
		return NULL;
	}
	memset(data + len, 0, 4);
	*size = len;
	return data;
}

// ---------------------------------------------------------------------------
// the two compressions
// ---------------------------------------------------------------------------

static uint32_t unpack_palm(const uint8_t *in, uint32_t len, uint8_t *out, uint32_t room) {
	uint32_t n = 0;
	for (uint32_t i = 0; i < len;) {
		uint8_t c = in[i++];
		if (c >= 1 && c <= 8) {
			for (; c && i < len && n < room; c--) {
				out[n++] = in[i++];
			}
		} else if (c < 0x80) {
			if (n >= room) {
				break;
			}
			out[n++] = c;
		} else if (c >= 0xC0) {
			if (n + 2 > room) {
				break;
			}
			out[n++] = ' ';
			out[n++] = c ^ 0x80;
		} else {
			if (i >= len) {
				break;
			}
			uint32_t v = ((uint32_t)c << 8 | in[i++]) & 0x3FFF;
			uint32_t back = v >> 3, count = (v & 7) + 3;
			if (!back || back > n) {
				break;
			}
			for (; count && n < room; count--, n++) {
				out[n] = out[n - back];
			}
		}
	}
	return n;
}

static bool huff_load(mobi_t *m, uint32_t first, uint32_t count) {
	uint32_t size = 0;
	const uint8_t *h = count >= 2 ? record_read(m, first, m->arena, RECORD_MAX, &size) : NULL;
	if (!h || size < 24 || memcmp(h, "HUFF", 4) != 0) {
		return false;
	}
	uint32_t a = be32(h + 8), b = be32(h + 12);
	if (a > size || size - a < 1024 || b > size || size - b < 256) {
		return false;
	}
	for (int i = 0; i < 256; i++) {
		m->huff_code[i] = be32(h + a + 4 * i);
		uint32_t len = m->huff_code[i] & 0x1F;
		if (!len || (len <= 8 && !(m->huff_code[i] & 0x80))) {
			return false;
		}
	}
	for (int len = 1; len <= 32; len++) {
		uint64_t lo = be32(h + b + 8 * (len - 1)), hi = be32(h + b + 8 * (len - 1) + 4);
		m->huff_min[len] = (uint32_t)(lo << (32 - len));
		m->huff_max[len] = (uint32_t)(((hi + 1) << (32 - len)) - 1);
	}

	for (uint32_t r = 1; r < count; r++) {
		const uint8_t *c = record_read(m, first + r, m->arena, RECORD_MAX, &size);
		if (!c || size < 16 || memcmp(c, "CDIC", 4) != 0) {
			return false;
		}
		uint32_t total = be32(c + 8), bits = be32(c + 12);
		if (!m->phrases) {
			if (!total || total > 1u << 20) {
				return false;
			}
			m->phrases = arena_calloc(m->arena, total, sizeof(*m->phrases));
			if (!m->phrases) {
				return false;
			}
			m->phrase_count = 0;
		} else {
			total = total > 1u << 20 ? 0 : total;
		}
		uint32_t n = bits < 20 ? 1u << bits : 1u << 20;
		if (total < m->phrase_count) {
			return false;
		}
		if (n > total - m->phrase_count) {
			n = total - m->phrase_count;
		}
		if ((uint64_t)16 + 2ull * n > size) {
			return false;
		}
		for (uint32_t i = 0; i < n; i++) {
			uint32_t at = 16 + be16(c + 16 + 2 * i);
			mobi_phrase_t *p = &m->phrases[m->phrase_count++];
			if (at + 2 > size) {
				continue; // an empty phrase
			}
			uint32_t len = be16(c + at);
			p->plain = (len & 0x8000u) != 0;
			len &= 0x7FFF;
			p->len = len > size - at - 2 ? size - at - 2 : len;
			p->data = c + at + 2;
		}
	}
	return m->phrase_count > 0;
}

static uint32_t bits_at(const uint8_t *in, uint32_t len, uint32_t bit) {
	uint64_t v = 0;
	uint32_t at = bit >> 3;
	for (uint32_t i = 0; i < 5; i++) {
		v = v << 8 | (at + i < len ? in[at + i] : 0);
	}
	return (uint32_t)(v >> (8 - (bit & 7)));
}

// `budget` bounds the work a damaged dictionary can ask for: phrases made of
// phrases grow without adding a byte to `out`.
static uint32_t unpack_huff(const mobi_t *m, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t n, uint32_t room,
							int depth, uint32_t *budget) {
	uint32_t bit = 0, bits = len * 8;
	while (n < room && *budget) {
		(*budget)--;
		uint32_t code = bits_at(in, len, bit);
		uint32_t entry = m->huff_code[code >> 24];
		uint32_t clen = entry & 0x1F;
		uint32_t max;
		if (entry & 0x80) {
			max = (uint32_t)((((uint64_t)(entry >> 8) + 1) << (32 - clen)) - 1);
		} else {
			while (clen < 32 && code < m->huff_min[clen]) {
				clen++;
			}
			max = m->huff_max[clen];
		}
		bit += clen;
		if (bit > bits) {
			break;
		}
		uint32_t index = (max - code) >> (32 - clen);
		if (index >= m->phrase_count) {
			break;
		}
		const mobi_phrase_t *p = &m->phrases[index];
		if (p->plain) {
			uint32_t take = p->len < room - n ? p->len : room - n;
			if (take) {
				memcpy(out + n, p->data, take);
			}
			n += take;
		} else if (depth < PHRASE_DEPTH && p->len) {
			n = unpack_huff(m, p->data, p->len, out, n, room, depth + 1, budget);
		}
	}
	return n;
}

// Text record `i` (counted from zero) into the cache.
static bool text_record(mobi_t *m, uint32_t i) {
	if (m->cache_record == i) {
		return true;
	}
	m->cache_record = NONE;
	epub_arena_t scratch;
	arena_init(&scratch, "record", 16384);
	uint32_t len = 0;
	uint8_t *raw = record_read(m, i + 1, &scratch, CACHE_SIZE * 2, &len);
	if (!raw) {
		arena_destroy(&scratch);
		return false;
	}
	for (uint32_t t = 0; t < m->trailers && len; t++) {
		uint32_t cut = 0;
		for (uint32_t k = len > 4 ? len - 4 : 0; k < len; k++) {
			cut = raw[k] & 0x80 ? raw[k] & 0x7Fu : cut << 7 | raw[k];
		}
		len = cut < len ? len - cut : 0;
	}
	if (m->multibyte && len) {
		uint32_t cut = (raw[len - 1] & 3u) + 1u;
		len = cut < len ? len - cut : 0;
	}
	uint32_t budget = 400000;
	if (m->compression == 1) {
		m->cache_len = len < CACHE_SIZE ? len : CACHE_SIZE;
		memcpy(m->cache, raw, m->cache_len);
	} else if (m->compression == 2) {
		m->cache_len = unpack_palm(raw, len, m->cache, CACHE_SIZE);
	} else {
		m->cache_len = unpack_huff(m, raw, len, m->cache, 0, CACHE_SIZE, 0, &budget);
	}
	arena_destroy(&scratch);
	m->cache_record = i;
	return true;
}

const uint8_t *mobi_record(mobi_t *m, uint32_t i, uint32_t *len) {
	*len = text_record(m, i) ? m->cache_len : 0;
	if (i == 0) {
		m->text_at[0] = 0;
	}
	m->text_at[i + 1] = m->text_len = m->text_at[i] + *len;
	return m->cache;
}

uint32_t mobi_text(mobi_t *m, uint32_t at, uint8_t *out, uint32_t len) {
	uint32_t done = 0;
	uint32_t lo = 0, hi = m->text_records;
	while (hi - lo > 1) { // the record `at` falls in
		uint32_t mid = lo + (hi - lo) / 2;
		if (m->text_at[mid] <= at) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	for (uint32_t i = lo; i < m->text_records && done < len; i++) {
		if (!text_record(m, i)) {
			break;
		}
		uint32_t from = at + done - m->text_at[i];
		if (from >= m->cache_len) {
			continue;
		}
		uint32_t take = m->cache_len - from;
		take = take < len - done ? take : len - done;
		memcpy(out + done, m->cache + from, take);
		done += take;
	}
	return done;
}

void *mobi_image(mobi_t *m, uint32_t index, epub_arena_t *arena, uint32_t limit, uint32_t *size) {
	if (m->first_image == NONE || index >= m->record_count || m->first_image + index >= m->record_count) {
		*size = 0;
		return NULL;
	}
	return record_read(m, m->first_image + index, arena, limit, size);
}

// ---------------------------------------------------------------------------
// the contents (the NCX index)
// ---------------------------------------------------------------------------

static bool varint(const uint8_t *d, uint32_t end, uint32_t *at, uint32_t *out) {
	uint32_t v = 0;
	for (int i = 0; i < 5 && *at < end; i++) {
		uint8_t c = d[(*at)++];
		v = v << 7 | (c & 0x7Fu);
		if (c & 0x80) {
			*out = v;
			return true;
		}
	}
	return false;
}

typedef struct {
	uint8_t tag, values, mask, end;
} tagx_t;

// One entry of the index: where it points, its name's place, its depth.
static bool ncx_entry(const uint8_t *d, uint32_t at, uint32_t end, const tagx_t *tags, uint32_t tag_count,
					  uint32_t controls, uint32_t *pos, uint32_t *label, uint32_t *depth) {
	if (at >= end || end - at < 1u + d[at] + controls) {
		return false;
	}
	at += 1u + d[at];
	uint32_t control = at;
	at += controls;
	*pos = *label = NONE;
	*depth = 0;

	struct {
		uint8_t tag;
		uint32_t values, bytes; // one of the two
	} found[32];
	uint32_t n = 0;
	for (uint32_t t = 0; t < tag_count && n < 32; t++) {
		if (tags[t].end == 1) {
			control++;
			continue;
		}
		if (control >= end) {
			return false;
		}
		uint32_t mask = tags[t].mask, value = d[control] & mask;
		if (!value) {
			continue;
		}
		found[n].tag = tags[t].tag;
		found[n].values = found[n].bytes = 0;
		if (value == mask && (mask & (mask - 1))) {
			if (!varint(d, end, &at, &found[n].bytes)) {
				return false;
			}
		} else {
			while (!(mask & 1)) {
				mask >>= 1;
				value >>= 1;
			}
			found[n].values = value * tags[t].values;
		}
		n++;
	}
	for (uint32_t i = 0; i < n; i++) {
		uint32_t stop = found[i].bytes > end - at ? end : at + found[i].bytes;
		for (uint32_t k = 0; found[i].bytes ? at < stop : k < found[i].values; k++) {
			uint32_t v = 0;
			if (!varint(d, end, &at, &v)) {
				return false;
			}
			if (k == 0) {
				if (found[i].tag == 1) {
					*pos = v;
				} else if (found[i].tag == 3) {
					*label = v;
				} else if (found[i].tag == 4) {
					*depth = v;
				}
			}
		}
	}
	return *pos != NONE && *label != NONE;
}

static void ncx_load(mobi_t *m, uint32_t index) {
	uint32_t size = 0;
	const uint8_t *h = index != NONE ? record_read(m, index, m->arena, RECORD_MAX, &size) : NULL;
	if (!h || size < 56 || memcmp(h, "INDX", 4) != 0) {
		return;
	}
	uint32_t head = be32(h + 4), data_records = be32(h + 24), names = be32(h + 52);
	if (head > size || size - head < 12 || memcmp(h + head, "TAGX", 4) != 0) {
		return;
	}
	uint32_t tagx_len = be32(h + head + 4), controls = be32(h + head + 8);
	if (tagx_len < 12 || tagx_len > size - head || controls > 8 || data_records > 1000 || names > 1000) {
		return;
	}
	const tagx_t *tags = (const tagx_t *)(h + head + 12);
	uint32_t tag_count = (tagx_len - 12) / 4;

	m->toc = arena_calloc(m->arena, TOC_MAX, sizeof(*m->toc));
	if (!m->toc) {
		return;
	}
	// The names are in records of their own after the data; read once each.
	const uint8_t **name_data = arena_calloc(m->arena, names + 1u, sizeof(*name_data));
	uint32_t *name_len = arena_calloc(m->arena, names + 1u, sizeof(*name_len));
	if (!name_data || !name_len) {
		return;
	}
	for (uint32_t i = 0; i < names; i++) {
		name_data[i] = record_read(m, index + data_records + 1 + i, m->arena, RECORD_MAX, &name_len[i]);
	}

	for (uint32_t r = 1; r <= data_records; r++) {
		epub_arena_t scratch;
		arena_init(&scratch, "index", 65536);
		uint32_t len = 0;
		const uint8_t *d = record_read(m, index + r, &scratch, RECORD_MAX, &len);
		if (d && len >= 28 && memcmp(d, "INDX", 4) == 0) {
			uint32_t table = be32(d + 20), count = be32(d + 24);
			if (table <= len && len - table >= 4 && count <= (len - table - 4) / 2) {
				for (uint32_t i = 0; i < count && m->toc_count < TOC_MAX; i++) {
					uint32_t at = be16(d + table + 4 + 2 * i);
					uint32_t end = i + 1 < count ? be16(d + table + 6 + 2 * i) : table;
					uint32_t pos, label, depth;
					if (end > len || !ncx_entry(d, at, end, tags, tag_count, controls, &pos, &label, &depth)) {
						continue;
					}
					uint32_t rec = label >> 16, off = label & 0xFFFF, text = 0;
					if (rec >= names || !name_data[rec] || off >= name_len[rec] ||
						!varint(name_data[rec], name_len[rec], &off, &text) || !text || text > name_len[rec] - off) {
						continue;
					}
					mobi_toc_t *t = &m->toc[m->toc_count];
					t->label = arena_strndup(m->arena, (const char *)name_data[rec] + off, text);
					if (t->label) {
						t->pos = pos;
						t->depth = depth > 6 ? 6 : (uint8_t)depth;
						m->toc_count++;
					}
				}
			}
		}
		arena_destroy(&scratch);
	}
}

// ---------------------------------------------------------------------------
// opening
// ---------------------------------------------------------------------------

static uint32_t field(const uint8_t *h, uint32_t len, uint32_t head_end, uint32_t at, uint32_t otherwise) {
	return at + 4 <= len && at + 4 <= head_end ? be32(h + at) : otherwise;
}

static void exth_load(mobi_t *m, const uint8_t *h, uint32_t len, uint32_t at) {
	if (at + 12 > len || memcmp(h + at, "EXTH", 4) != 0) {
		return;
	}
	uint32_t count = be32(h + at + 8);
	at += 12;
	for (uint32_t i = 0; i < count && at + 8 <= len; i++) {
		uint32_t type = be32(h + at), size = be32(h + at + 4);
		if (size < 8 || size > len - at) {
			return;
		}
		const char *text = (const char *)h + at + 8;
		uint32_t n = size - 8;
		if (type == 100 && n) {
			// Several authors are several records.
			char *joined = m->author ? arena_alloc(m->arena, strlen(m->author) + n + 3) : NULL;
			if (joined) {
				size_t had = strlen(m->author);
				memcpy(joined, m->author, had);
				memcpy(joined + had, ", ", 2);
				memcpy(joined + had + 2, text, n);
				joined[had + 2 + n] = '\0';
				m->author = joined;
			} else if (!m->author) {
				m->author = arena_strndup(m->arena, text, n);
			}
		} else if (type == 503 && n) {
			m->title = arena_strndup(m->arena, text, n);
		} else if (type == 524 && n) {
			m->language = arena_strndup(m->arena, text, n);
		} else if (type == 201 && n >= 4) {
			uint32_t cover = be32(h + at + 8);
			m->cover = cover < 65536 ? (int)cover : -1;
		}
		at += size;
	}
}

bool mobi_open(mobi_t *m, FILE *file, epub_arena_t *arena, bool *locked) {
	memset(m, 0, sizeof(*m));
	m->file = file;
	m->arena = arena;
	m->cover = -1;
	m->cache_record = NONE;

	uint8_t pdb[78];
	if (fseek(file, 0, SEEK_END) != 0) {
		return false;
	}
	long size = ftell(file);
	if (size < 100 || fseek(file, 0, SEEK_SET) != 0 || fread(pdb, 1, sizeof(pdb), file) != sizeof(pdb) ||
		memcmp(pdb + 60, "BOOKMOBI", 8) != 0) {
		return false;
	}
	m->record_count = be16(pdb + 76);
	uint8_t *table = m->record_count ? arena_alloc(arena, m->record_count * 8u) : NULL;
	m->records = arena_alloc(arena, (m->record_count + 1u) * sizeof(*m->records));
	if (!table || !m->records || fread(table, 8, m->record_count, file) != m->record_count) {
		return false;
	}
	for (uint32_t i = 0; i < m->record_count; i++) {
		m->records[i] = be32(table + 8 * i);
		if (m->records[i] > (uint32_t)size) {
			m->records[i] = (uint32_t)size; // cut short: the record reads as empty
		}
	}
	m->records[m->record_count] = (uint32_t)size;

	uint32_t len = 0;
	const uint8_t *h = record_read(m, 0, arena, RECORD_MAX, &len);
	if (!h || len < 132 || memcmp(h + 16, "MOBI", 4) != 0) {
		return false;
	}
	if (be16(h + 12) != 0) {
		*locked = true;
		return false;
	}
	uint32_t head_end = 16 + be32(h + 20);
	m->compression = (uint16_t)be16(h);
	m->text_records = be16(h + 8);
	uint32_t encoding = be32(h + 28), version = be32(h + 36);
	m->utf8 = encoding == 65001;
	m->kf8 = version == 8;
	m->first_image = field(h, len, head_end, 108, NONE);
	if (!m->text_records || m->text_records >= m->record_count ||
		(m->compression != 1 && m->compression != 2 && m->compression != 17480)) {
		return false;
	}
	uint32_t name_at = field(h, len, head_end, 84, 0), name_len = field(h, len, head_end, 88, 0);
	if (name_len && name_at < len && name_len <= len - name_at && name_len < 1024) {
		m->title = arena_strndup(arena, (const char *)h + name_at, name_len);
	}
	if ((field(h, len, head_end, 128, 0) & 0x40) && head_end < len) {
		exth_load(m, h, len, head_end);
	}
	if (head_end >= 16 + 228) {
		uint32_t flags = field(h, len, head_end, 240, 0) & 0xFFFF;
		m->multibyte = flags & 1;
		for (flags >>= 1; flags; flags >>= 1) {
			m->trailers += flags & 1;
		}
	}
	if (m->compression == 17480 &&
		!huff_load(m, field(h, len, head_end, 112, NONE), field(h, len, head_end, 116, 0))) {
		return false;
	}

	if (m->kf8) {
		uint32_t fdst = field(h, len, head_end, 192, NONE), n = 0;
		const uint8_t *f = fdst != NONE ? record_read(m, fdst, arena, RECORD_MAX, &n) : NULL;
		if (f && n >= 12 && memcmp(f, "FDST", 4) == 0) {
			uint32_t count = be32(f + 8);
			if (count && count <= (n - 12) / 8) {
				m->flows = arena_alloc(arena, count * 8u);
				for (uint32_t i = 0; m->flows && i < count * 2; i++) {
					m->flows[i] = be32(f + 12 + 4 * i);
				}
				m->flow_count = m->flows ? count : 0;
			}
		}
	}

	m->cache = malloc(CACHE_SIZE);
	m->text_at = arena_alloc(arena, (m->text_records + 1u) * sizeof(*m->text_at));
	if (!m->cache || !m->text_at) {
		mobi_close(m);
		return false;
	}
	ncx_load(m, field(h, len, head_end, 244, NONE));
	return true;
}

void mobi_close(mobi_t *m) {
	free(m->cache);
	m->cache = NULL;
}
