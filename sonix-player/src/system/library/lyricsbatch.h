#ifndef LYRICSBATCH_H
#define LYRICSBATCH_H

#include <stdbool.h>

// R1 fork: lyrics for the whole library from LRCLIB, on a thread of its own.
//
// Every track of the index is gone through once. One that already has timed
// lyrics is skipped. One with none, or with plain lyrics only, is looked up
// (lrclib_search), and the record is saved as "<file name>.lrc" beside it only
// when its length matches the track's within two seconds (lrclib_confident);
// for a track that already has plain lyrics, only a timed record is saved.
// Nothing is ever deleted or overwritten but an .lrc.
//
// One request a second at most, to be gentle with LRCLIB. The place reached is
// kept in the settings, so a run that was stopped -- by the button, by Wi-Fi
// going away, by a restart -- carries on from there next time, as long as the
// library has the same number of tracks.

typedef struct {
	bool running;
	bool no_wifi; // the last run stopped because Wi-Fi went away
	int total;	  // tracks in this run
	int done;	  // gone through, the skipped ones included
	int saved;	  // .lrc files written
	int not_found;
} lyricsbatch_status_t;

// Starts a run; false when one is already running or Wi-Fi is not connected.
bool lyricsbatch_start(void);

// Asks the running one to stop after the track it is on.
void lyricsbatch_stop(void);

void lyricsbatch_get(lyricsbatch_status_t *out);

#endif /* LYRICSBATCH_H */
