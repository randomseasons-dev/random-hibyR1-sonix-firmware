#ifndef LYRICS_H
#define LYRICS_H

#include <stdbool.h>
#include <stdint.h>

// The words of a track, for the player's lyrics view.
//
// Looked for in this order, the first found wins:
//
//   1. "<file name>.lrc" beside the track, then "<title>.lrc";
//   2. the lyrics the file carries (metadata_read_lyrics());
//   3. "<file name>.txt", then "<title>.txt".
//
// The text may be LRC, with [mm:ss.xx] stamps and an [offset:] tag, in which
// case the lines are timed and sorted by time; otherwise every line is kept as
// it is, untimed. A file on the card may be UTF-8 (with or without a BOM),
// UTF-16 with a BOM, or Latin-1.

typedef struct {
	int32_t ms;		  // when the line is sung, -1 when the lyrics are not timed
	const char *text; // may be empty: a pause between verses
} lyrics_line_t;

// R1 fork 1.5.10: a chord written in the words, "[Am]", taken out of the text
// and kept with the place it was at.
typedef struct {
	int line;
	int at; // the character it stands over
	char name[12];
} lyrics_mark_t;

// R1 fork 1.6.0: when a word of a timed line is sung, from enhanced LRC
// ("<00:12.34>"). A stamp after the last word says when that one ends.
typedef struct {
	int line;
	int at; // the character it stands before
	int32_t ms;
} lyrics_word_t;

typedef struct {
	lyrics_line_t *lines;
	int count;
	bool synced;
	char *arena; // the text every line points into
	lyrics_mark_t *marks; // in the order of the lines, NULL when there are none
	int mark_count;
	lyrics_word_t *words; // in the order of the lines, NULL when there are none
	int word_count;
} lyrics_t;

// Reads the lyrics of `path`. `title` is the track's title, for the files
// named after it; NULL or empty to look only by file name. False, with `out`
// empty, when there are none. Reads the card: not on the interface thread.
bool lyrics_load(const char *path, const char *title, lyrics_t *out);

// The words and chords of a chord sheet beside the track: "<file name>.cho",
// .chordpro, .chopro or .crd, then the same after the title. ChordPro, or plain
// text with the chords on a line of their own over the words; [mm:ss] stamps
// time the lines, as in LRC. False when there is none, or it has no chords.
bool lyrics_load_chords(const char *path, const char *title, lyrics_t *out);

void lyrics_free(lyrics_t *lyrics);

// The line being sung at `ms` into the track: the last one whose time has
// come. -1 before the first line, and for untimed lyrics.
int lyrics_line_at(const lyrics_t *lyrics, int32_t ms);

#endif /* LYRICS_H */
