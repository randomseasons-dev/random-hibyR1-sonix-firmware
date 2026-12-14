#ifndef LAYOUTFX_H
#define LAYOUTFX_H

// R1 fork 1.5.5: the Vinyl, Cards and Waveform Now Playing layouts.
//
// Each one is a picture laid over the artwork square of the Standard layout;
// everything below it (title, progress, buttons) is the Standard layout's own,
// so seeking, skipping and the menu work exactly as they always have.
//
//  - Vinyl: a record with the sleeve as its label, turning while music plays.
//    The progress bar under it is the track's shape (the player's waveform).
//  - Cards: the sleeve as a card, the songs before and after stacked behind it;
//    swipe up on it for the next song, down for the one before.
//  - Waveform: bars that move with the sound (see audio_levels_want).
//
// Only the layout on screen does any work, and only while the screen is on
// and the player is showing: the record turns and the bars move while music
// plays, and both stop otherwise.

#include <stdbool.h>
#include <stdint.h>

#include "lvgl/lvgl.h"

typedef enum {
	LAYOUTFX_NONE = 0,
	LAYOUTFX_VINYL,
	LAYOUTFX_CARDS,
	LAYOUTFX_WAVE,
} layoutfx_mode_t;

// Builds the (hidden) layers over the artwork square, `size` pixels a side.
void layoutfx_build(lv_obj_t *cover_panel, int size);

// Which layout is up. Cheap when nothing changes: called from every poll.
void layoutfx_set_mode(layoutfx_mode_t mode);

// The sleeve now shown (NULL: none) and its colour (0xRRGGBB, 0: none).
// The picture must stay valid until the next call; the player calls this
// whenever it changes or frees its own.
void layoutfx_set_cover(const lv_image_dsc_t *cover);
void layoutfx_set_tone(uint32_t tone);

void layoutfx_set_playing(bool playing);

// The song changed or the queue did: the cards behind are named again.
void layoutfx_track_changed(void);

#endif
