#include "lrclib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "src/system/core/json.h"
#include "src/system/net/http.h"

#ifndef LRCLIB_API
#define LRCLIB_API "https://lrclib.net/api"
#endif
// A search can keep the connection quiet for well over ten seconds while
// LRCLIB looks, and the TLS handshake on this CPU takes a few more.
#define LRCLIB_TIMEOUT_SECS 25
// LRCLIB drops a share of requests under load -- no answer, a 5xx or a 429 --
// and the same request a moment later goes through. Tries in all, with a
// growing pause between them.
#define LRCLIB_ATTEMPTS 3
#define LRCLIB_RETRY_PAUSE_SECS 2
// The free-text search after a search by tags that found nothing: one try,
// and shorter. It is the slow one of the two on LRCLIB's side, and the tags
// have already had their answer.
#define LRCLIB_FREE_ATTEMPTS 1
#define LRCLIB_FREE_TIMEOUT_SECS 15
// A search answers with up to twenty records, each with both kinds of lyrics.
#define LRCLIB_MAX_BYTES (1024 * 1024)
// What /api/get itself allows between the length asked for and the record's.
#define LRCLIB_DURATION_SLACK 2

// The query string of a search by tags; false when it does not fit.
static bool build_query(char *out, size_t size, const char *title, const char *artist) {
	char t[768], a[768];
	http_url_encode(title, t, sizeof(t));
	http_url_encode(artist, a, sizeof(a));
	int n = snprintf(out, size, "track_name=%s&artist_name=%s", t, a);
	return n > 0 && (size_t)n < size;
}

// The same two as free text, for a record filed with the tags spelled another
// way.
static bool build_free_query(char *out, size_t size, const char *title, const char *artist) {
	char words[600], q[1800];
	snprintf(words, sizeof(words), "%s %s", title, artist);
	http_url_encode(words, q, sizeof(q));
	int n = snprintf(out, size, "q=%s", q);
	return n > 0 && (size_t)n < size;
}

// ---------------------------------------------------------------------------
// R1 fork: smart names
//
// Tags often carry more than the song's name: "(feat. X)", "[2011 Remaster]",
// " - Live", a track number. LRCLIB files records under the bare name, so
// when a search with the tags as they are finds nothing, it is asked again
// with those taken off -- and with the first artist only.
// ---------------------------------------------------------------------------

static bool word_in(const char *text, size_t len, const char *word) {
	size_t w = strlen(word);
	for (size_t i = 0; i + w <= len; i++) {
		if (strncasecmp(text + i, word, w) == 0) {
			return true;
		}
	}
	return false;
}

// Words that mark a bracket or a " - " tail as an extra rather than the name.
static bool is_extra(const char *text, size_t len) {
	static const char *const extras[] = {
		"feat", "ft.", "featuring", "remaster", "live", "version", "edit", "mono", "stereo", "deluxe",
		"bonus", "explicit", "clean", "radio", "acoustic", "demo", "single", "extended", "instrumental",
	};
	for (size_t i = 0; i < sizeof(extras) / sizeof(extras[0]); i++) {
		if (word_in(text, len, extras[i])) {
			return true;
		}
	}
	return false;
}

static void trim(char *s) {
	size_t len = strlen(s);
	while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '-' || s[len - 1] == '_')) {
		s[--len] = '\0';
	}
	size_t lead = 0;
	while (s[lead] == ' ') {
		lead++;
	}
	if (lead) {
		memmove(s, s + lead, strlen(s + lead) + 1);
	}
}

// A track number in front: "01. Name", "01 - Name", "01-Name". Only with one
// of those marks after the digits, so "1999" or "22 Acacia Avenue" keep theirs.
static void strip_track_number(char *buf) {
	size_t d = 0;
	while (d < 3 && buf[d] >= '0' && buf[d] <= '9') {
		d++;
	}
	if (d == 0) {
		return;
	}
	const char *rest = buf + d;
	size_t skip = 0;
	if (rest[0] == '.' || rest[0] == '-') {
		skip = 1;
	} else if (strncmp(rest, " - ", 3) == 0) {
		skip = 3;
	}
	if (skip && rest[skip]) {
		memmove(buf, rest + skip, strlen(rest + skip) + 1);
		trim(buf);
	}
}

void lrclib_clean_title(const char *in, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	out[0] = '\0';
	if (!in) {
		return;
	}
	char buf[512];
	size_t n = 0;
	// Brackets whose words mark an extra are dropped, the rest kept.
	for (size_t i = 0; in[i] && n + 1 < sizeof(buf); i++) {
		char open = in[i];
		char close = open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}' : 0;
		if (close) {
			const char *end = strchr(in + i + 1, close);
			if (end && is_extra(in + i + 1, (size_t)(end - (in + i + 1)))) {
				i = (size_t)(end - in);
				continue;
			}
		}
		buf[n++] = in[i];
	}
	buf[n] = '\0';

	// " feat. X" with no bracket: everything from there on goes.
	static const char *const feats[] = {" feat. ", " feat ", " ft. ", " featuring "};
	for (size_t i = 0; i < sizeof(feats) / sizeof(feats[0]); i++) {
		for (char *p = buf; *p; p++) {
			if (strncasecmp(p, feats[i], strlen(feats[i])) == 0) {
				*p = '\0';
				break;
			}
		}
	}

	// " - Remastered 2011", " - Live at ...": a tail of extras goes.
	char *dash = strstr(buf, " - ");
	if (dash && is_extra(dash + 3, strlen(dash + 3))) {
		*dash = '\0';
	}

	strip_track_number(buf);
	trim(buf);
	snprintf(out, size, "%s", buf[0] ? buf : in);
}

void lrclib_first_artist(const char *in, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	snprintf(out, size, "%s", in ? in : "");
	static const char *const marks[] = {" & ", ", ", "; ", " / ", " feat. ", " feat ", " ft. ", " featuring ", " x ", " and "};
	for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
		for (char *p = out; *p; p++) {
			if (strncasecmp(p, marks[i], strlen(marks[i])) == 0) {
				*p = '\0';
				break;
			}
		}
	}
	trim(out);
	if (!out[0]) {
		snprintf(out, size, "%s", in ? in : "");
	}
}

bool lrclib_names_from_path(const char *path, char *title, size_t title_size, char *artist, size_t artist_size) {
	if (!path || !title || !artist || title_size == 0 || artist_size == 0) {
		return false;
	}
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	char stem[512];
	snprintf(stem, sizeof(stem), "%s", base);
	char *dot = strrchr(stem, '.');
	if (dot && dot != stem) {
		*dot = '\0';
	}
	// "Artist - Title", after any track number in front. Split first, so a
	// title such as "Live Forever" is not taken for a " - Live" tail.
	strip_track_number(stem);
	char *sep = strstr(stem, " - ");
	if (!sep) {
		return false;
	}
	*sep = '\0';
	snprintf(artist, artist_size, "%s", stem);
	lrclib_clean_title(sep + 3, title, title_size);
	trim(artist);
	trim(title);
	return artist[0] && title[0];
}

int lrclib_confident(const lrclib_record_t *records, int count, int duration_secs) {
	if (!records || count <= 0 || duration_secs <= 0) {
		return -1;
	}
	// The list is ranked: the first within the slack is the one to keep, a
	// timed one before a plain one where both are.
	int plain = -1;
	for (int i = 0; i < count; i++) {
		if (records[i].duration <= 0 || abs(records[i].duration - duration_secs) > LRCLIB_DURATION_SLACK) {
			continue;
		}
		if (records[i].synced) {
			return i;
		}
		if (plain < 0) {
			plain = i;
		}
	}
	return plain;
}

// A string field of a record, copied out whole; NULL when it is missing, null
// or empty.
static char *record_text(const json_doc_t *doc, int record, const char *key) {
	int tok = json_get(doc, record, key);
	if (tok < 0 || doc->toks[tok].type != JSON_STRING) {
		return NULL;
	}
	size_t size = (size_t)(doc->toks[tok].end - doc->toks[tok].start) + 1;
	char *text = malloc(size);
	if (!text) {
		return NULL;
	}
	if (!json_str(doc, tok, text, size) || !text[0]) {
		free(text);
		return NULL;
	}
	return text;
}

// GET with the retries above. A 404 or another 4xx is an answer and is not
// asked again.
static bool api_get(const char *url, int attempts, int timeout_secs, char **body, int *status) {
	for (int attempt = 1; attempt <= attempts; attempt++) {
		*status = 0;
		if (http_get_ex(url, NULL, false, body, NULL, LRCLIB_MAX_BYTES, timeout_secs, status)) {
			return true;
		}
		bool transient = *status <= 0 || *status == 429 || *status >= 500;
		const char *why = http_last_error();
		fprintf(stderr, "lrclib: attempt %d/%d failed (HTTP %d%s%s)\n", attempt, attempts, *status, why ? ": " : "", why ? why : "");
		if (!transient || attempt == attempts) {
			break;
		}
		sleep((unsigned)(LRCLIB_RETRY_PAUSE_SECS * attempt));
	}
	return false;
}

// One search. Appends the records with words to *list; *instrumental notes one
// that says the track has none.
static lrclib_result_t search(const char *query, int attempts, int timeout_secs, lrclib_record_t **list, int *count, bool *instrumental) {
	char url[3200];
	int n = snprintf(url, sizeof(url), LRCLIB_API "/search?%s", query);
	if (n < 0 || (size_t)n >= sizeof(url)) {
		return LRCLIB_NOT_FOUND;
	}

	char *body = NULL;
	int status = 0;
	if (!api_get(url, attempts, timeout_secs, &body, &status)) {
		return status == 404 ? LRCLIB_NOT_FOUND : LRCLIB_NETWORK;
	}

	lrclib_result_t result = LRCLIB_NETWORK;
	json_doc_t doc;
	if (json_parse(body, &doc)) {
		int root = json_root(&doc);
		if (root >= 0 && doc.toks[root].type == JSON_ARRAY) {
			result = LRCLIB_NOT_FOUND;
			int total = json_len(&doc, root);
			lrclib_record_t *grown = total > 0 ? realloc(*list, sizeof(**list) * (size_t)(*count + total)) : NULL;
			if (grown) {
				*list = grown;
			}
			for (int i = 0; grown && i < total; i++) {
				int record = json_at(&doc, root, i);
				if (record < 0 || doc.toks[record].type != JSON_OBJECT) {
					continue;
				}
				lrclib_record_t *r = &(*list)[*count];
				memset(r, 0, sizeof(*r));
				r->text = record_text(&doc, record, "syncedLyrics");
				r->synced = r->text != NULL;
				if (!r->text) {
					r->text = record_text(&doc, record, "plainLyrics");
				}
				if (!r->text) {
					*instrumental |= json_obj_bool(&doc, record, "instrumental", false);
					continue;
				}
				json_obj_str(&doc, record, "trackName", r->track, sizeof(r->track));
				json_obj_str(&doc, record, "artistName", r->artist, sizeof(r->artist));
				json_obj_str(&doc, record, "albumName", r->album, sizeof(r->album));
				r->duration = (int)(json_double(&doc, json_get(&doc, record, "duration"), 0.0) + 0.5);
				(*count)++;
			}
		}
		json_free(&doc);
	}
	free(body);
	return result;
}

// How likely a record is to be the track's: within the slack of its length
// above all, then timed, then from the same album, then the closer length.
static int rank_of(const lrclib_record_t *r, int duration, const char *album) {
	int score = 0;
	if (duration > 0 && r->duration > 0) {
		int off = abs(r->duration - duration);
		if (off <= LRCLIB_DURATION_SLACK) {
			score += 1000;
		}
		score += off < 99 ? 99 - off : 0;
	}
	if (r->synced) {
		score += 200;
	}
	if (album && album[0] && strcasecmp(r->album, album) == 0) {
		score += 100;
	}
	return score;
}

// Best first. An insertion sort, which keeps LRCLIB's own order between equals;
// there are never more than a few dozen.
static void rank(lrclib_record_t *list, int count, int duration, const char *album) {
	for (int i = 1; i < count; i++) {
		lrclib_record_t moving = list[i];
		int score = rank_of(&moving, duration, album);
		int j = i;
		while (j > 0 && rank_of(&list[j - 1], duration, album) < score) {
			list[j] = list[j - 1];
			j--;
		}
		list[j] = moving;
	}
}

static lrclib_result_t search_all(const char *title, const char *artist, const char *album, int duration_secs,
								  lrclib_record_t **records, int *count, bool strict) {
	*records = NULL;
	*count = 0;
	if (!title || !title[0] || !artist || !artist[0]) {
		return LRCLIB_NO_TAGS;
	}

	char query[2400];
	if (!build_query(query, sizeof(query), title, artist)) {
		return LRCLIB_NO_TAGS;
	}
	lrclib_record_t *list = NULL;
	int found = 0;
	bool instrumental = false;
	lrclib_result_t result = search(query, LRCLIB_ATTEMPTS, LRCLIB_TIMEOUT_SECS, &list, &found, &instrumental);
	bool unanswered = false; // a later search got no answer

	// R1 fork: nothing under the tags as they are: the bare name and the first
	// artist, when that is something else.
	char clean_title[512], clean_artist[512];
	lrclib_clean_title(title, clean_title, sizeof(clean_title));
	lrclib_first_artist(artist, clean_artist, sizeof(clean_artist));
	bool cleaner = strcmp(clean_title, title) != 0 || strcmp(clean_artist, artist) != 0;
	if (result == LRCLIB_NOT_FOUND && found == 0 && cleaner &&
		build_query(query, sizeof(query), clean_title, clean_artist)) {
		if (search(query, LRCLIB_FREE_ATTEMPTS, LRCLIB_TIMEOUT_SECS, &list, &found, &instrumental) == LRCLIB_NETWORK) {
			unanswered = true;
		}
	}

	if (result == LRCLIB_NOT_FOUND && found == 0 &&
		build_free_query(query, sizeof(query), clean_title, clean_artist)) {
		// LRCLIB has already said it has nothing under these tags: a free-text
		// search that does not answer leaves that as the answer, rather than
		// reporting LRCLIB as unreachable. What it does find is in `found`.
		if (search(query, LRCLIB_FREE_ATTEMPTS, LRCLIB_FREE_TIMEOUT_SECS, &list, &found, &instrumental) == LRCLIB_NETWORK) {
			unanswered = true;
		}
	}

	if (found == 0) {
		free(list);
		if (result == LRCLIB_NOT_FOUND && instrumental) {
			result = LRCLIB_INSTRUMENTAL;
		}
		// R1 fork: "nothing" only when every search was answered.
		if (strict && unanswered) {
			result = LRCLIB_NETWORK;
		}
		fprintf(stderr, "lrclib: '%s' by '%s': %d\n", title, artist, (int)result);
		return result;
	}

	rank(list, found, duration_secs > 0 && duration_secs <= 3600 ? duration_secs : 0, album);
	fprintf(stderr, "lrclib: '%s' by '%s': %d records\n", title, artist, found);
	*records = list;
	*count = found;
	return LRCLIB_OK;
}

void lrclib_free(lrclib_record_t *records, int count) {
	if (!records) {
		return;
	}
	for (int i = 0; i < count; i++) {
		free(records[i].text);
	}
	free(records);
}

// "<dir>/<file name without its extension>.lrc".
static bool lrc_path_for(const char *path, char *out, size_t size) {
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	const char *dot = strrchr(base, '.');
	size_t stem = dot && dot != base ? (size_t)(dot - path) : strlen(path);
	int n = snprintf(out, size, "%.*s.lrc", (int)stem, path);
	return n > 0 && (size_t)n < size;
}

// Written to a temporary name and renamed, so a card pulled halfway leaves no
// half file for lyrics_load() to find.
bool lrclib_save(const char *path, const char *text) {
	char target[1100], temp[1110];
	if (!path || !text || !lrc_path_for(path, target, sizeof(target))) {
		return false;
	}
	snprintf(temp, sizeof(temp), "%s.part", target);
	FILE *f = fopen(temp, "wb");
	if (!f) {
		return false;
	}
	size_t len = strlen(text);
	bool ok = fwrite(text, 1, len, f) == len;
	if (ok && len > 0 && text[len - 1] != '\n') {
		ok = fputc('\n', f) != EOF;
	}
	ok = fflush(f) == 0 && ok;
	ok = fsync(fileno(f)) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(temp, target) != 0) {
		unlink(temp);
		fprintf(stderr, "lrclib: could not write %s\n", target);
		return false;
	}
	fprintf(stderr, "lrclib: saved %s (%zu bytes)\n", target, len);
	return true;
}

lrclib_result_t lrclib_search(const char *title, const char *artist, const char *album, int duration_secs, lrclib_record_t **records, int *count) {
	return search_all(title, artist, album, duration_secs, records, count, false);
}

lrclib_result_t lrclib_search_strict(const char *title, const char *artist, const char *album, int duration_secs, lrclib_record_t **records, int *count) {
	return search_all(title, artist, album, duration_secs, records, count, true);
}
