#include "led.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PATTERN_NODE "/sys/class/leds/sgm31324-leds/led_pattern"
#define RED_TRIGGER_NODE "/sys/class/leds/red/trigger"

// The R1's blue LED (leds_pwm_add.ko, PC02, max_brightness 100). Its stock
// player writes 50 for every lit state and 0 for off. R1 fork 1.4.6: 30, a
// dimmer light inside the same 0..100 range the stock player uses.
#define BLUE_BRIGHTNESS_NODE "/sys/class/leds/blue/brightness"
// R1 fork 1.4.2: the lit level is the user's choice (Settings > Power > LED
// brightness), 10 to 50 in steps of 10 -- never above the stock player's 50.
// 30 until the setting is read.
#define BLUE_LEVEL_MIN 10
#define BLUE_LEVEL_MAX 50
static char blue_on[8] = "30";
#define BLUE_ON blue_on

// R1 fork 1.4.5: the blue LED blinks while music is playing and stays steady
// otherwise. The kernel's own "timer" trigger does the blinking when the
// kernel offers it (the standard LED class: delay_on / delay_off appear once
// the trigger is set, and nothing in this process runs per blink). Without it
// the LED is toggled from led_tick(), which rides the status bar's existing
// 250 ms poll, so no timer or wake-up of its own is added.
#define BLUE_TRIGGER_NODE "/sys/class/leds/blue/trigger"
#define BLUE_DELAY_ON_NODE "/sys/class/leds/blue/delay_on"
#define BLUE_DELAY_OFF_NODE "/sys/class/leds/blue/delay_off"
// R1 fork 1.4.2: a little quicker than the 500 ms it was. The poll blink rides
// a 250 ms timer, so there it comes out at 500 all the same.
#define BLINK_HALF_MS 350
#define BLINK_HALF_TEXT "350"

// Pattern numbers, as registered by leds_sgm31324_add.sh and used by the
// stock binary (FUN_0047ce00's logical->pattern table). See led.h for the
// full story.
//
// Pattern 1 is what the stock player writes at startup (logical state 1, the
// power-on aqua). Pattern 6 is what its LED state machine forces -- last,
// overriding even the playback colour -- while the charger flag is set: the
// register block programs the red channel in blink mode with a ramp, i.e.
// the breathing red. Pattern 5 (logical 0, all-zero registers) is "off".
#define PATTERN_IDLE_AQUA 1
#define PATTERN_CHARGING_RED 6
#define PATTERN_PCM_48K 2
#define PATTERN_PCM_192K 3
#define PATTERN_PCM_HI 4
#define PATTERN_DSD_WHITE 11
#define PATTERN_OFF 5 // the logical-0 state: all registers zero
// Podcast purple: pattern 13, added by hand to the driver script by the user,
// like 12 for transfers. (The first attempt used 10, the stock MQA rendering
// pattern, which lit up magenta rather than purple.)
#define PATTERN_PODCAST_PURPLE 13
// Wi-Fi transfer: pattern 12, added by hand to the driver script
// (leds_sgm31324_add.sh, regs="000E7D00686601010706"). Lit while a transfer is
// active, and never turned off by the standby option: with the screen dark it
// is the only sign the transfer server is running.
#define PATTERN_WIFI_TRANSFER 12
// Bluetooth receiver: pattern 14, blue at full brightness, added by hand to the
// driver script like 12 and 13. Lit for as long as the mode is on, screen off
// included -- it is the only sign the player is being used as a pair of
// headphones.
#define PATTERN_BT_RECEIVER 14

// With the "LED off in standby" option on, this long without anything playing
// turns the LED off entirely.
#define IDLE_OFF_SECONDS 20

static bool have_pattern_node;
static bool have_red_node;
static bool have_blue_node; // the R1: no pattern node, a red and a blue LED

static int current_pattern = -1;
static int red_trigger_state = -1; // -1 unknown, 0 "none", 1 "breathing"

// The three inputs the pattern is resolved from. The charger wins over
// everything -- the stock LED state machine applies its charging override
// after the playback colour -- and playback wins over idle.
static bool s_charging;
static bool s_playing;
static int s_rate;
static bool s_podcast;		 // what is playing is a podcast episode
static bool s_dsd;			 // ...or a DSD file, whatever its carrier rate
static bool s_wifi_transfer; // a Wi-Fi transfer is active
static bool s_bt_receiver;	 // Bluetooth receiver mode is on
static bool s_dac_active;	 // DAC mode is on: the gadget is up
static bool s_dac_streaming; // ...and the computer is actually sending audio
static bool s_music_elsewhere; // R1 fork 1.4.5: radio, Bluetooth receiver or AirPlay sound arriving
static int s_dac_rate;
static bool s_alarm; // R1 fork 1.4.2: the countdown's alarm is up

static bool s_led_enabled = true; // the LED master switch
static bool s_idle_off_enabled;
static bool s_standby;		  // screen off (set by power.c)
static time_t s_standby_since; // when the screen went off
static time_t s_last_playing; // when something was last playing
static bool s_on_charger;	  // a cable is supplying, charge finished or not
static time_t s_charger_since; // when that last changed

static void write_str(const char *path, const char *value) {
	FILE *f = fopen(path, "w");
	if (!f) {
		return;
	}
	fputs(value, f);
	fclose(f);
}

// R1 fork 1.4.5: the blue LED's three states, and how blinking is done.
#define BLUE_OFF 0
#define BLUE_STEADY 1
#define BLUE_BLINK 2
static int blue_mode = -1;
static bool have_blue_timer; // the kernel lists the "timer" trigger for blue
static bool sw_lit;			 // software blink: the half it is in
static long long sw_since_ms;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// Whether `word` appears as a whole entry in a trigger list such as
// "none [breathing] timer heartbeat" (the selected one is in brackets).
static bool trigger_listed(const char *list, const char *word) {
	size_t n = strlen(word);
	for (const char *p = list; (p = strstr(p, word)) != NULL; p += n) {
		bool start = p == list || p[-1] == ' ' || p[-1] == '[';
		char end = p[n];
		if (start && (end == '\0' || end == ' ' || end == ']' || end == '\n')) {
			return true;
		}
	}
	return false;
}

// Reads a sysfs text file into `out` (for the log). Empty on failure.
static void read_str(const char *path, char *out, size_t size) {
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	if (!fgets(out, (int)size, f)) {
		out[0] = '\0';
	}
	fclose(f);
	size_t len = strlen(out);
	while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r')) {
		out[--len] = '\0';
	}
}

static void set_blue(int mode, const char *why) {
	if (mode == blue_mode) {
		return;
	}
	// Leaving the kernel's blink first: taking the trigger away is what stops
	// it, and the brightness written next is then the one that stays.
	if (blue_mode == BLUE_BLINK && have_blue_timer) {
		write_str(BLUE_TRIGGER_NODE, "none");
	}
	if (mode == BLUE_OFF) {
		write_str(BLUE_BRIGHTNESS_NODE, "0");
	} else {
		write_str(BLUE_BRIGHTNESS_NODE, BLUE_ON);
		if (mode == BLUE_BLINK) {
			if (have_blue_timer) {
				write_str(BLUE_TRIGGER_NODE, "timer");
				write_str(BLUE_DELAY_ON_NODE, BLINK_HALF_TEXT);
				write_str(BLUE_DELAY_OFF_NODE, BLINK_HALF_TEXT);
				// R1 fork 1.4.6: the blink's lit level is the brightness, written
				// again so it is 30 rather than the maximum. Some kernels stop a
				// blink on a brightness write: the trigger is read back, and if
				// the timer is no longer the selected one the poll blink takes
				// over for good.
				write_str(BLUE_BRIGHTNESS_NODE, BLUE_ON);
				char list[256];
				read_str(BLUE_TRIGGER_NODE, list, sizeof(list));
				if (!strstr(list, "[timer]")) {
					have_blue_timer = false;
					write_str(BLUE_TRIGGER_NODE, "none");
					write_str(BLUE_BRIGHTNESS_NODE, BLUE_ON);
					fprintf(stderr, "led: blue timer blink did not hold (triggers: %s), poll blink from now on\n",
							list[0] ? list : "(none readable)");
				}
			}
			if (!have_blue_timer) {
				sw_lit = true;
				sw_since_ms = now_ms();
			}
		}
	}
	blue_mode = mode;
	// Only on a change, so a few lines an hour at most.
	fprintf(stderr, "led: blue %s (%s)\n",
			mode == BLUE_OFF ? "off" : mode == BLUE_STEADY ? "steady" : have_blue_timer ? "blink, kernel" : "blink, poll",
			why);
}

void led_set_brightness(int level) {
	if (level < BLUE_LEVEL_MIN) {
		level = BLUE_LEVEL_MIN;
	}
	if (level > BLUE_LEVEL_MAX) {
		level = BLUE_LEVEL_MAX;
	}
	char text[8];
	snprintf(text, sizeof(text), "%d", level);
	if (strcmp(text, blue_on) == 0) {
		return;
	}
	snprintf(blue_on, sizeof(blue_on), "%s", text);
	if (!have_blue_node || blue_mode == BLUE_OFF || blue_mode < 0) {
		return; // the next time it is lit, it is lit at this level
	}
	// Lit now: put the same state on again at the new level. A kernel blink is
	// taken off first, the way set_blue() leaves one.
	int mode = blue_mode;
	if (mode == BLUE_BLINK && have_blue_timer) {
		write_str(BLUE_TRIGGER_NODE, "none");
	}
	blue_mode = -1;
	set_blue(mode, "brightness changed");
}

void led_tick(void) {
	if (blue_mode != BLUE_BLINK || have_blue_timer) {
		return;
	}
	long long now = now_ms();
	if (now - sw_since_ms < BLINK_HALF_MS) {
		return;
	}
	sw_since_ms = now;
	sw_lit = !sw_lit;
	write_str(BLUE_BRIGHTNESS_NODE, sw_lit ? BLUE_ON : "0");
}

// On the R1 the pattern only decides whether the blue LED is lit: off and the
// charging red leave it dark, every colour of the RGB LED becomes blue. The
// red is the trigger in apply(). R1 fork 1.4.5: lit and `blink` blinks it.
static void set_pattern(int pattern, bool blink, const char *why) {
	if (have_blue_node) {
		bool blue = pattern != PATTERN_OFF && pattern != PATTERN_CHARGING_RED;
		set_blue(!blue ? BLUE_OFF : blink ? BLUE_BLINK : BLUE_STEADY, why);
		current_pattern = pattern;
		return;
	}
	if (pattern == current_pattern) {
		return;
	}
	if (have_pattern_node) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", pattern);
		write_str(PATTERN_NODE, buf);
	} else {
		return;
	}
	current_pattern = pattern;
}

static int rate_pattern(int sample_rate) {
	// The same rate thresholds the stock player uses. A DSD file is told apart
	// by its own flag (see led_update_playback): over DoP its rate is that of
	// the PCM carrying it. A source at a DSD bit rate is white all the same.
	if (sample_rate >= 2822400) {
		return PATTERN_DSD_WHITE;
	}
	if (sample_rate > 192000) {
		return PATTERN_PCM_HI;
	}
	if (sample_rate > 48000) {
		return PATTERN_PCM_192K;
	}
	return PATTERN_PCM_48K;
}

// When the "off in standby" countdown starts: the latest of the screen going
// dark, the last moment something was playing, and the cable going in or out.
static time_t idle_window_start(void) {
	time_t latest = s_standby_since > s_last_playing ? s_standby_since : s_last_playing;
	return s_charger_since > latest ? s_charger_since : latest;
}

static void apply(void) {
	// s_charging is "a charge is going in", not "a cable is in": the caller
	// takes the battery being full, or held at its limit, out of it, and hands
	// this a settled answer rather than a reading that is still wobbling. See
	// led.h.
	bool charging_now = s_charging;

	// The separate red classdev: the R1's red LED. Breathing while a charge goes
	// in, released otherwise.
	int want_red = charging_now ? 1 : 0;
	if (have_red_node && want_red != red_trigger_state) {
		red_trigger_state = want_red;
		write_str(RED_TRIGGER_NODE, charging_now ? "breathing" : "none");
	}

	// R1 fork 1.4.5: music playing from any source, for the blink and for the
	// standby darkening below (which must not darken music that is playing).
	bool music = (s_playing && s_rate > 0) || (s_dac_streaming && s_dac_rate > 0) || s_music_elsewhere;

	int pattern;
	// R1 fork 1.4.2: time is up -- blue, blinking, whatever else is going on
	// and whatever the LED switch says, until the alarm is dismissed.
	if (s_alarm && have_blue_node) {
		set_pattern(PATTERN_IDLE_AQUA, true, "countdown alarm");
		return;
	}
	if (!s_led_enabled) {
		// The master switch is off: the LED stays dark, except that a charge
		// in progress still shows -- a device that looks dead while it is
		// charging is worse than a lit LED.
		set_pattern(charging_now ? PATTERN_CHARGING_RED : PATTERN_OFF, false, "LED switched off");
		return;
	}
	if (s_playing && s_rate > 0) {
		// Playback always shows its colour (red while actually charging, the
		// stock priority). A podcast has its own colour, purple, whatever the
		// sample rate: it says what is being listened to, not how it is sampled.
		pattern = charging_now ? PATTERN_CHARGING_RED
				  : s_podcast  ? PATTERN_PODCAST_PURPLE
				  : s_dsd	   ? PATTERN_DSD_WHITE
							   : rate_pattern(s_rate);
	} else if (s_dac_streaming && s_dac_rate > 0) {
		// In DAC mode nothing plays through audio.c, so s_playing is false and
		// the LED went dark twenty seconds after the screen did -- with the
		// computer still sending music. The rate the host chose gets the same
		// colour a local track of that rate would.
		pattern = charging_now ? PATTERN_CHARGING_RED : rate_pattern(s_dac_rate);
	} else if (charging_now) {
		// Never darkened by the standby option: a charge in progress stays
		// visible.
		pattern = PATTERN_CHARGING_RED;
	} else if (s_wifi_transfer) {
		// A Wi-Fi transfer is running: its pattern stays lit even with the
		// screen off, since it is the only sign the server is running, and it
		// deliberately overrides the off-in-standby option.
		pattern = PATTERN_WIFI_TRANSFER;
	} else if (s_bt_receiver) {
		// Bluetooth receiver mode, lit whether or not the sender is sending
		// right now: the mode is what the LED reports, the way the transfer
		// above reports its server. Nothing plays through audio.c here, so the
		// branch at the top never fires and without this one the LED went dark
		// twenty seconds after the screen did -- with music still coming out of
		// the jack.
		pattern = PATTERN_BT_RECEIVER;
	} else if (s_dac_active) {
		// The mode is up but the computer is not sending anything yet. Same
		// argument as the transfer above: with the screen dark the LED is the
		// only sign the player is a sound card, so the standby option does not
		// reach it.
		pattern = PATTERN_IDLE_AQUA;
	} else if (s_idle_off_enabled && !music && !s_on_charger && s_standby &&
			   time(NULL) - idle_window_start() >= IDLE_OFF_SECONDS) {
		// LED off in standby: the screen has been off this long with nothing
		// playing and nothing else going on. The window runs from whichever
		// came last -- the screen going dark, playback stopping, the cable
		// going in or out. Counted from the screen alone, a track paused with
		// the screen already off would find the window long since elapsed and
		// put the LED out the instant the music stopped, with no aqua in
		// between. With the screen on the aqua stays: the device is visibly in
		// use.
		//
		// And not on the charger at all, which is the point of s_on_charger: a
		// battery that reaches 100%, or its configured limit, has nothing left
		// to say in red, and a player left plugged in overnight would answer
		// the end of its charge by going dark. On a cable the LED keeps the
		// aqua that says the device is there -- the same exemption the transfer
		// server, the receiver and DAC mode have above.
		pattern = PATTERN_OFF;
	} else {
		pattern = PATTERN_IDLE_AQUA;
	}
	const char *why = pattern == PATTERN_OFF			? "standby, nothing playing"
					  : pattern == PATTERN_CHARGING_RED ? "charging"
					  : music						   ? "music playing"
					  : s_on_charger				   ? "idle, on the cable"
					  : s_bt_receiver				   ? "idle, receiver on"
											   : "idle";
	set_pattern(pattern, music, why);
}

void led_init(void) {
	have_pattern_node = access(PATTERN_NODE, W_OK) == 0;
	have_red_node = access(RED_TRIGGER_NODE, W_OK) == 0;
	have_blue_node = !have_pattern_node && access(BLUE_BRIGHTNESS_NODE, W_OK) == 0;

	if (!have_pattern_node && !have_red_node && !have_blue_node) {
		return; // host build, or firmware without the LED module
	}

	fprintf(stderr, "led: pattern node %s, red trigger %s, blue %s\n", have_pattern_node ? "ok" : "missing",
			have_red_node ? "ok" : "missing", have_blue_node ? "ok" : "missing");

	// R1 fork 1.4.5: what the kernel offers each LED, read only, for the log;
	// "timer" on the blue one means it can blink by itself.
	if (have_blue_node) {
		char list[512];
		read_str(BLUE_TRIGGER_NODE, list, sizeof(list));
		have_blue_timer = trigger_listed(list, "timer");
		fprintf(stderr, "led: blue triggers: %s\n", list[0] ? list : "(none readable)");
		// A blink left running by an earlier run of the player is stopped here,
		// so the state below starts from a known one.
		if (have_blue_timer && strstr(list, "[timer]")) {
			write_str(BLUE_TRIGGER_NODE, "none");
		}
	}
	if (have_red_node) {
		char list[512];
		read_str(RED_TRIGGER_NODE, list, sizeof(list));
		fprintf(stderr, "led: red triggers: %s\n", list[0] ? list : "(none readable)");
	}

	s_last_playing = time(NULL); // the power-on colour holds for the first idle window

	// Exactly the stock startup sequence: red trigger released, pattern 1 (blue
	// on the R1).
	if (have_red_node) {
		write_str(RED_TRIGGER_NODE, "none");
		red_trigger_state = 0;
	}
	set_pattern(PATTERN_IDLE_AQUA, false, "start");
}

void led_set_charging(bool charging) {
	s_charging = charging;
	apply(); // cheap: both writes only happen on a change
}

void led_set_on_charger(bool present) {
	if (present == s_on_charger) {
		return;
	}
	s_on_charger = present;
	// A cable going in or out restarts the idle window, so the aqua gets its
	// twenty seconds after an unplug instead of the LED going dark in the same
	// instant as the cable leaves.
	s_charger_since = time(NULL);
	apply();
}

void led_update_playback(bool playing, int sample_rate, bool podcast, bool dsd) {
	s_playing = playing && sample_rate > 0;
	s_rate = sample_rate;
	s_podcast = podcast;
	s_dsd = dsd;
	if (s_playing) {
		s_last_playing = time(NULL);
	}
	apply();
}

void led_set_dac(bool active, bool streaming, int sample_rate) {
	if (active == s_dac_active && streaming == s_dac_streaming && sample_rate == s_dac_rate) {
		return;
	}
	s_dac_active = active;
	s_dac_streaming = streaming;
	s_dac_rate = sample_rate;
	apply();
}

void led_set_alarm(bool active) {
	if (active == s_alarm) {
		return;
	}
	s_alarm = active;
	apply();
}

void led_set_wifi_transfer(bool active) {
	if (active == s_wifi_transfer) {
		return;
	}
	s_wifi_transfer = active;
	apply();
}

void led_set_music_elsewhere(bool playing) {
	if (playing) {
		s_last_playing = time(NULL);
	}
	if (playing == s_music_elsewhere) {
		return;
	}
	s_music_elsewhere = playing;
	apply();
}

void led_set_bt_receiver(bool active) {
	if (active == s_bt_receiver) {
		return;
	}
	s_bt_receiver = active;
	apply();
}

void led_set_enabled(bool enabled) {
	s_led_enabled = enabled;
	apply();
}

void led_set_idle_off(bool enabled) {
	s_idle_off_enabled = enabled;
	apply();
}

void led_set_standby(bool standby) {
	if (standby && !s_standby) {
		s_standby_since = time(NULL); // the idle window starts here
	}
	s_standby = standby;
	if (!standby) {
		// Waking counts as activity: the aqua shows for a fresh idle window
		// before the option can dim it again.
		s_last_playing = time(NULL);
		s_standby_since = time(NULL);
	}
	apply();
}

