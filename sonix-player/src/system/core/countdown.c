#include "countdown.h"

#include <stdio.h>
#include <time.h>

static bool g_active;
static bool g_paused;
static int64_t g_end_ms;		  // when it runs out, while counting
static int64_t g_left_ms;		  // what was left at the pause, while paused
static int64_t g_total_ms;

static int64_t boot_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void countdown_start(int seconds) {
	if (seconds < 1) {
		seconds = 1;
	}
	if (seconds > COUNTDOWN_MAX_SECONDS) {
		seconds = COUNTDOWN_MAX_SECONDS;
	}
	g_total_ms = (int64_t)seconds * 1000;
	g_end_ms = boot_ms() + g_total_ms;
	g_left_ms = g_total_ms;
	g_paused = false;
	g_active = true;
	printf("countdown: started, %d s\n", seconds);
}

void countdown_pause(void) {
	if (!g_active || g_paused) {
		return;
	}
	g_left_ms = g_end_ms - boot_ms();
	if (g_left_ms < 0) {
		g_left_ms = 0;
	}
	g_paused = true;
	printf("countdown: paused, %lld ms left\n", (long long)g_left_ms);
}

void countdown_resume(void) {
	if (!g_active || !g_paused) {
		return;
	}
	g_end_ms = boot_ms() + g_left_ms;
	g_paused = false;
	printf("countdown: resumed\n");
}

void countdown_reset(void) {
	if (g_active) {
		printf("countdown: reset\n");
	}
	g_active = false;
	g_paused = false;
}

bool countdown_active(void) { return g_active; }

bool countdown_running(void) { return g_active && !g_paused; }

bool countdown_paused(void) { return g_active && g_paused; }

int64_t countdown_remaining_ms(void) {
	if (!g_active) {
		return 0;
	}
	if (g_paused) {
		return g_left_ms;
	}
	int64_t left = g_end_ms - boot_ms();
	return left > 0 ? left : 0;
}

int64_t countdown_total_ms(void) { return g_total_ms; }

bool countdown_take_finished(void) {
	if (!g_active || g_paused || boot_ms() < g_end_ms) {
		return false;
	}
	g_active = false;
	printf("countdown: time is up\n");
	return true;
}
