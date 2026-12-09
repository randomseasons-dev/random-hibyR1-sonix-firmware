#ifndef CLOCKAPPS_H
#define CLOCKAPPS_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// R1 fork 1.4.2: two clock pages, from the More page or the home page.
//
// Countdown: hours, minutes and seconds on three wheels, then a ring that
// empties as the time runs out. It keeps counting with its page closed and the
// screen dark (countdown.h); the status bar shows a small ring while it runs,
// and a tap on that ring opens this page. When the time is up the screen comes
// on, a card says so, the blue LED blinks and short beeps play through the
// headphones or Bluetooth (a track that is playing is paused for them). The
// beeps stop after a minute or at Stop; the card stays until Stop.
//
// Stopwatch: one big button, tap to start, tap to stop. The screen stays on
// while the page is open, and leaving the page stops the count. Every result
// goes into a history on the card (<card>/.local/stopwatch-history.txt, the
// latest 50).

extern lv_obj_t *countdownpage_screen;
extern lv_obj_t *stopwatchpage_screen;

void clockapps_init(gui_config_t *cfg);

// The status bar's poll (every 250 ms with the screen on, every 2 s with it
// off): sounds the alarm when the countdown runs out, and silences it after a
// minute.
void clockapps_tick(void);

// A side key, before anything else gets it. True when it was taken: while the
// alarm is up, any key stops it.
bool clockapps_key(gui_key_t key);

// Opens the countdown page (the status bar ring, the control centre).
void clockapps_open_countdown(void);

// The control centre's button: starts a countdown of the default length.
void clockapps_quick_start(void);

// The default length of a quick countdown, in minutes (5 .. 60).
int clockapps_default_minutes(void);
void clockapps_set_default_minutes(int minutes);

#endif /* CLOCKAPPS_H */
