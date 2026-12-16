#ifndef PULSE_H
#define PULSE_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.6-beta1: the bars under the cover in the Waveform arrangement of
// the now-playing page. They move with the song: the bass in the middle, the
// voices beside it, the treble at the two ends.
//
// Twenty pictures a second while the song plays and the bars can be seen, none
// otherwise. UI thread only.

#define PULSE_W 436
#define PULSE_H 112

// Builds the (hidden) bars inside `parent`.
void pulse_init(lv_obj_t *parent);
void pulse_place(int x, int y);
void pulse_show(bool on);
void pulse_colour(lv_color_t colour);

// Whether they should be moving, and from where in the song: `seconds` at the
// moment `tick` (lv_tick_get()). Asked on every poll. When told to stop they
// sink to rest and then nothing runs.
void pulse_run(bool on, double seconds, uint32_t tick);

lv_obj_t *pulse_object(void);

#endif
