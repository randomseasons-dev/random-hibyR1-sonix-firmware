#ifndef COUNTDOWN_H
#define COUNTDOWN_H

#include <stdbool.h>
#include <stdint.h>

// R1 fork 1.4.2: the countdown, from the More page, the home page or the
// control centre. It keeps counting with its page closed and the screen dark;
// while it counts (not while it is paused) the player does not go into deep
// sleep, so the alarm can sound when it ends (power.c). The status bar shows
// it for as long as it runs or is paused.
//
// Counted on CLOCK_BOOTTIME, so time spent in any sleep still counts. UI
// thread only.

#define COUNTDOWN_MAX_SECONDS (24 * 3600 - 1)

// Starts from `seconds` (1 .. COUNTDOWN_MAX_SECONDS), replacing any countdown.
void countdown_start(int seconds);
void countdown_pause(void);
void countdown_resume(void);
// Ends it without the alarm.
void countdown_reset(void);

// Counting or paused: what the status bar shows.
bool countdown_active(void);
// Counting, not paused: what keeps the player out of deep sleep.
bool countdown_running(void);
bool countdown_paused(void);

// What is left, and what it started from, in milliseconds.
int64_t countdown_remaining_ms(void);
int64_t countdown_total_ms(void);

// True once, on the first call after the time has run out; the countdown is
// then over. Called from the status bar's poll.
bool countdown_take_finished(void);

#endif /* COUNTDOWN_H */
