#ifndef PULSE_H
#define PULSE_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.7: the waveform that fills the now-playing page in the Waveform
// arrangement: one jagged shape, the same above and below its middle line, that
// moves with the song. The bass is in the middle, the voices beside it, the
// treble at the two ends.
//
// Twenty pictures a second while the song plays and the shape can be seen, none
// otherwise, and of each only the part that moved is drawn again. UI thread
// only.

#define PULSE_W 450
#define PULSE_H_MAX 424
#define PULSE_H_MIN 64

// Takes the parent the shape is built in, the first time it is shown.
void pulse_init(lv_obj_t *parent);
// Where it goes and how tall it is, PULSE_H_MIN..PULSE_H_MAX.
void pulse_place(int x, int y, int height);
void pulse_show(bool on);
void pulse_colour(lv_color_t colour);

// Whether it should be moving, and from where in the song: `seconds` at the
// moment `tick` (lv_tick_get()). Asked on every poll. When told to stop it
// sinks to a thin line and then nothing runs.
void pulse_run(bool on, double seconds, uint32_t tick);

lv_obj_t *pulse_object(void);

#endif
