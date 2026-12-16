#ifndef ENVELOPE_H
#define ENVELOPE_H

#include <stdbool.h>
#include <stdint.h>

// R1 fork 1.5.6-beta1: how loud a track is from moment to moment, in three
// bands, for the bars of the now-playing page (pulse.c) to move with.
//
// Read from the file ahead of time and never from what is being played: the
// path the sound takes to the output is not touched. A worker of the lowest
// priority decodes the file once, the way waveform.c does and under the same
// rules -- only once the audio side has been left alone for a few seconds,
// stopping when a track starts or a PCM opens, handing its pages back behind
// itself -- and the answer is kept on the card (.local/pulse.dat, at most
// 200 tracks, 6.4 MB), so a track played again is not read again.

enum { ENVELOPE_LOW, ENVELOPE_MID, ENVELOPE_HIGH, ENVELOPE_BANDS };

void envelope_set_cache_dir(const char *sd_root);

// The track to have ready. NULL, or an empty path, stops whatever is being worked
// out and lets go of the memory. Cheap to call again with the same one.
void envelope_want(const char *path);

// The three levels at `seconds` into the track, 0..255 against the loudest
// moment known so far. False, with three zeroes, while that moment has not been
// read yet, and always for a file with nothing to read (DSD).
bool envelope_at(double seconds, uint8_t out[ENVELOPE_BANDS]);

#endif
