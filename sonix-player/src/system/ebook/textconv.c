#include "src/system/ebook/textconv.h"

#include <stdbool.h>
#include <string.h>
#include <strings.h>

static const uint16_t CP1252_HIGH[32] = {
	0x20AC, 0x20,	0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
	0x2039, 0x0152, 0x20,	0x017D, 0x20,	0x20,	0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
	0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x20,	0x017E, 0x0178,
};

static const uint16_t CP1251_HIGH[64] = {
	0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030, 0x0409, 0x2039, 0x040A,
	0x040C, 0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x20,	0x2122,
	0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6,
	0x00A7, 0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407, 0x00B0, 0x00B1, 0x0406, 0x0456,
	0x0491, 0x00B5, 0x00B6, 0x00B7, 0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
};

static uint32_t from_byte(text_enc_t enc, uint8_t c) {
	if (c < 0x80) {
		return c ? c : ' ';
	}
	if (enc == TEXT_CP1251) {
		return c >= 0xC0 ? 0x0410u + (c - 0xC0u) : CP1251_HIGH[c - 0x80];
	}
	if (enc == TEXT_CP1258) {
		switch (c) {
		case 0x8A:
		case 0x8E:
		case 0x9A:
		case 0x9E:
			return ' ';
		case 0xC3:
			return 0x0102;
		case 0xE3:
			return 0x0103;
		case 0xD0:
			return 0x0110;
		case 0xF0:
			return 0x0111;
		case 0xD5:
			return 0x01A0;
		case 0xF5:
			return 0x01A1;
		case 0xDD:
			return 0x01AF;
		case 0xFD:
			return 0x01B0;
		case 0xFE:
			return 0x20AB;
		case 0xCC:
			return 0x0300;
		case 0xEC:
			return 0x0301;
		case 0xD2:
			return 0x0309;
		case 0xDE:
			return 0x0303;
		case 0xF2:
			return 0x0323;
		default:
			break;
		}
	}
	return c < 0xA0 ? CP1252_HIGH[c - 0x80] : c;
}

// A Vietnamese vowel and the mark after it as the one letter they are, or 0.
static uint32_t join_mark(uint32_t base, uint32_t mark) {
	// grave, acute, hook, tilde, dot below; small letters
	static const struct {
		uint16_t small, big, with[5];
	} T[] = {
		{'a', 'A', {0xE0, 0xE1, 0x1EA3, 0xE3, 0x1EA1}},
		{0x103, 0x102, {0x1EB1, 0x1EAF, 0x1EB3, 0x1EB5, 0x1EB7}},
		{0xE2, 0xC2, {0x1EA7, 0x1EA5, 0x1EA9, 0x1EAB, 0x1EAD}},
		{'e', 'E', {0xE8, 0xE9, 0x1EBB, 0x1EBD, 0x1EB9}},
		{0xEA, 0xCA, {0x1EC1, 0x1EBF, 0x1EC3, 0x1EC5, 0x1EC7}},
		{'i', 'I', {0xEC, 0xED, 0x1EC9, 0x129, 0x1ECB}},
		{'o', 'O', {0xF2, 0xF3, 0x1ECF, 0xF5, 0x1ECD}},
		{0xF4, 0xD4, {0x1ED3, 0x1ED1, 0x1ED5, 0x1ED7, 0x1ED9}},
		{0x1A1, 0x1A0, {0x1EDD, 0x1EDB, 0x1EDF, 0x1EE1, 0x1EE3}},
		{'u', 'U', {0xF9, 0xFA, 0x1EE7, 0x169, 0x1EE5}},
		{0x1B0, 0x1AF, {0x1EEB, 0x1EE9, 0x1EED, 0x1EEF, 0x1EF1}},
		{'y', 'Y', {0x1EF3, 0xFD, 0x1EF7, 0x1EF9, 0x1EF5}},
	};
	int m = mark == 0x300 ? 0 : mark == 0x301 ? 1 : mark == 0x309 ? 2 : mark == 0x303 ? 3 : mark == 0x323 ? 4 : -1;
	if (m < 0) {
		return 0;
	}
	for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
		if (base == T[i].small) {
			return T[i].with[m];
		}
		if (base == T[i].big) {
			// Latin-1 keeps its capitals 32 below, the other blocks one below.
			return T[i].with[m] < 0x100 ? T[i].with[m] - 32u : T[i].with[m] - 1u;
		}
	}
	return 0;
}

static size_t put(char *out, uint32_t cp) {
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

// How long the valid UTF-8 sequence at `s` is, or 0.
static size_t utf8_len(const uint8_t *s, size_t left) {
	size_t n = s[0] < 0x80 ? 1 : (s[0] >= 0xC2 && s[0] < 0xE0) ? 2 : (s[0] & 0xF0) == 0xE0 ? 3
			 : (s[0] >= 0xF0 && s[0] < 0xF5)					   ? 4
																   : 0;
	if (!n || n > left) {
		return 0;
	}
	for (size_t i = 1; i < n; i++) {
		if ((s[i] & 0xC0) != 0x80) {
			return 0;
		}
	}
	return n;
}

size_t text_room(size_t len) { return len * 3 + 4; }

size_t text_to_utf8(text_enc_t enc, const uint8_t *in, size_t len, char *out) {
	size_t n = 0;
	if (enc == TEXT_UTF16LE || enc == TEXT_UTF16BE) {
		for (size_t i = 0; i + 1 < len; i += 2) {
			uint32_t u = enc == TEXT_UTF16LE ? in[i] | (uint32_t)in[i + 1] << 8 : in[i + 1] | (uint32_t)in[i] << 8;
			if (u >= 0xD800 && u < 0xDC00 && i + 3 < len) {
				uint32_t v =
					enc == TEXT_UTF16LE ? in[i + 2] | (uint32_t)in[i + 3] << 8 : in[i + 3] | (uint32_t)in[i + 2] << 8;
				if (v >= 0xDC00 && v < 0xE000) {
					u = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00);
					i += 2;
				}
			}
			if (u == 0 || (u >= 0xD800 && u < 0xE000) || u == 0xFEFF) {
				u = ' ';
			}
			n += put(out + n, u);
		}
		out[n] = '\0';
		return n;
	}

	uint32_t last = 0;	// the letter before, for a mark to join
	size_t last_at = 0; // and where it was written
	for (size_t i = 0; i < len;) {
		uint32_t cp;
		if (enc == TEXT_UTF8) {
			size_t took = utf8_len(in + i, len - i);
			if (took > 1) {
				memcpy(out + n, in + i, took);
				n += took;
				i += took;
				continue;
			}
			cp = from_byte(TEXT_CP1252, in[i++]);
		} else {
			cp = from_byte(enc, in[i++]);
		}
		if (enc == TEXT_CP1258 && cp >= 0x300 && cp < 0x370) {
			uint32_t joined = join_mark(last, cp);
			if (joined) {
				n = last_at + put(out + last_at, joined);
				last = 0;
				continue;
			}
		}
		last = cp;
		last_at = n;
		n += put(out + n, cp);
	}
	out[n] = '\0';
	return n;
}

text_enc_t text_guess(const uint8_t *d, size_t len, uint32_t *bom) {
	*bom = 0;
	if (len >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) {
		*bom = 3;
		return TEXT_UTF8;
	}
	if (len >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF))) {
		*bom = 2;
		return d[0] == 0xFF ? TEXT_UTF16LE : TEXT_UTF16BE;
	}
	size_t zero[2] = {0, 0}, bad = 0, good = 0, high = 0, letters = 0, viet = 0;
	for (size_t i = 0; i < len; i++) {
		zero[i & 1] += d[i] == 0;
	}
	if (zero[1] > len / 6 && zero[0] < len / 50) {
		return TEXT_UTF16LE;
	}
	if (zero[0] > len / 6 && zero[1] < len / 50) {
		return TEXT_UTF16BE;
	}
	for (size_t i = 0; i < len;) {
		if (d[i] < 0x80) {
			letters += (d[i] | 32) >= 'a' && (d[i] | 32) <= 'z';
			i++;
			continue;
		}
		size_t took = utf8_len(d + i, len - i);
		if (took) {
			good++;
			i += took;
			continue;
		}
		if (len - i < 4) {
			break; // the sample ended inside a character
		}
		bad++;
		i++;
	}
	if (good >= bad * 8) {
		return TEXT_UTF8;
	}
	for (size_t i = 0; i < len; i++) {
		high += d[i] >= 0xC0;
		// d with a stroke, horned u, the acute and the dot below
		viet += d[i] == 0xF0 || d[i] == 0xFD || d[i] == 0xEC || d[i] == 0xF2;
	}
	if (high > letters) {
		return TEXT_CP1251;
	}
	return viet * 3 > high && high * 12 > letters ? TEXT_CP1258 : TEXT_CP1252;
}

int text_by_name(const char *name, size_t len) {
	static const struct {
		const char *name;
		int enc;
	} N[] = {
		{"utf-8", TEXT_UTF8},		 {"utf8", TEXT_UTF8},		   {"us-ascii", TEXT_UTF8},
		{"iso-8859-1", TEXT_CP1252}, {"latin1", TEXT_CP1252},	   {"windows-1252", TEXT_CP1252},
		{"cp1252", TEXT_CP1252},	 {"windows-1251", TEXT_CP1251}, {"cp1251", TEXT_CP1251},
		{"windows-1258", TEXT_CP1258},
	};
	for (size_t i = 0; i < sizeof(N) / sizeof(N[0]); i++) {
		if (strlen(N[i].name) == len && strncasecmp(N[i].name, name, len) == 0) {
			return N[i].enc;
		}
	}
	return -1;
}
