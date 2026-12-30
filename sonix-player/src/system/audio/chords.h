#ifndef CHORDS_H
#define CHORDS_H

#include <stdbool.h>
#include <stddef.h>

#include "src/system/audio/chordfind.h"

// R1 fork 1.5.10: the chords of the file playing, for the lyrics page.
//
// Worked out once per file, on this player and nowhere else, and written down
// on the card in <card>/.local/chords; "none" is written down too. A file that
// has changed since is listened to again, one that was only moved is not. It
// runs on a thread that gives way to everything else, only while something
// asks for it, and starts once the music's own buffers are full.

#define CHORDS_MAX 2000

typedef enum {
	CHORDS_IDLE,  // nobody asked, or not about this file
	CHORDS_BUSY,  // listening; there may be some already
	CHORDS_DONE,  // all there are, which may be none
	CHORDS_CANNOT // this kind of file cannot be listened to, or it is too long
} chords_state_t;

void chords_set_cache_dir(const char *sd_root);

// The file they are wanted for; NULL for none, which stops the work.
void chords_want(const char *path);

// Goes up whenever the answer changes.
unsigned chords_serial(void);

// Copies what there is for `path` so far.
chords_state_t chords_get(const char *path, chord_t *out, int max, int *count);

// "Am", "F#". `flats` for a song in a key written with flats, which is what
// chords_in_flats() tells of a list. Empty for CHORD_NONE.
const char *chords_name(unsigned chord, bool flats);
bool chords_in_flats(const chord_t *list, int count);

#endif /* CHORDS_H */
