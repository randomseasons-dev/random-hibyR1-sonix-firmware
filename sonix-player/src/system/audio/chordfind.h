#ifndef CHORDFIND_H
#define CHORDFIND_H

#include <stdbool.h>
#include <stdint.h>

// R1 fork 1.5.10: the chords of a recording, worked out from its sound.
//
// The major and the minor chords, 0..11 (C to B) and 12..23 (C minor to B
// minor), and CHORD_NONE where nothing fits: silence, drums, speech. A seventh
// or a suspended chord comes out as the plain chord nearest to it.
//
// Samples go in as they are decoded, whatever their rate; the answer can be
// asked for at any time and is about what has gone in so far. It touches no
// file and no thread: see chords.h for the part that does.

#define CHORD_NONE 24

typedef struct {
	uint32_t ms;   // where it begins; it holds until the next one
	uint8_t chord; // 0..23, or CHORD_NONE
} chord_t;

typedef struct chordfind chordfind_t;

chordfind_t *chordfind_new(int rate, int channels);
void chordfind_free(chordfind_t *cf);

// False when there was no memory for them, or the recording is too long.
bool chordfind_feed(chordfind_t *cf, const short *samples, uint32_t frames);

// Seconds of sound looked at so far.
uint32_t chordfind_seconds(const chordfind_t *cf);

// The chords so far, into `out`. `last` when no more samples are coming.
int chordfind_result(chordfind_t *cf, chord_t *out, int max, bool last);

#endif /* CHORDFIND_H */
