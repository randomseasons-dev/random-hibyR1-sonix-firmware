#include "btreceiverpage.h"

#include <stdio.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/iconpacks.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/bluetooth/btreceiver.h"
#include "src/system/core/lang.h"

// R1 fork 1.4.4: the receiver is the Receiver tab of the Bluetooth page.
#define POLL_MS 500

static lv_obj_t *big_icon;
static lv_obj_t *format_label;
static lv_obj_t *device_label;
static lv_obj_t *status_label;
static lv_obj_t *title_label;
static lv_obj_t *codec_label;
// R1 fork 1.4.5: the receiver's own switch, and Disconnect for the phone.
static lv_obj_t *rx_switch;
static lv_obj_t *disconnect_btn;
static lv_timer_t *poll_timer;
static unsigned last_serial = (unsigned)-1;
static lv_color_t status_normal_color;
static bool shown;

// R1 fork 1.5.8: asked for while the radio was off or still starting. The
// switch stays on, the page says Bluetooth is starting, and the DAC follows by
// itself once the radio is up.
#define WAIT_FOR_RADIO_MS 30000
static bool waiting;
static uint32_t waiting_since;

// A line with nothing to say takes no room, so the words sit under the icon.
static void set_line(lv_obj_t *label, const char *text) {
	lv_label_set_text(label, text);
	lv_obj_set_hidden(label, !text[0]);
}

// ---------------------------------------------------------------------------

// "44100" -> "44,1 kHz". The rates that divide evenly lose the decimal: 48 kHz
// written as 48,0 reads like a measurement rather than a number everyone knows.
static void format_rate(unsigned rate, char *out, size_t size) {
	if (rate == 0) {
		snprintf(out, size, "--");
	} else if (rate % 1000 == 0) {
		snprintf(out, size, "%u kHz", rate / 1000);
	} else {
		snprintf(out, size, "%.1f kHz", rate / 1000.0);
	}
}

static void refresh(void) {
	btreceiver_state_t st;
	btreceiver_get_state(&st);

	// R1 fork 1.4.5: the switch shows whether the receiver is on, and
	// Disconnect shows while a phone is connected to it.
	bool on = bluetooth_receiver_profile_on();
	if (on || waiting) {
		lv_obj_add_state(rx_switch, LV_STATE_CHECKED);
	} else {
		lv_obj_remove_state(rx_switch, LV_STATE_CHECKED);
	}
	lv_obj_set_hidden(disconnect_btn, !(on && bluetooth_receiver_device(NULL, 0, NULL, 0)));
	if (!on) {
		lv_label_set_text_fmt(codec_label, tr("btreceiver_codec_button"), "\xE2\x80\x94");
		lv_obj_set_style_text_color(status_label, status_normal_color, 0);
		lv_obj_set_hidden(title_label, true);
		set_line(device_label, "");
		set_line(format_label, "");
		lv_label_set_text(status_label, tr(waiting ? "btreceiver_radio_starting" : "btreceiver_off_note"));
		return;
	}

	// R1 fork 1.4.4: the codec in words on its own button.
	lv_label_set_text_fmt(codec_label, tr("btreceiver_codec_button"),
						  st.active && st.codec[0] ? st.codec : "\xE2\x80\x94");

	lv_obj_set_style_text_color(status_label, status_normal_color, 0);

	lv_obj_set_hidden(title_label, true);

	if (st.error[0]) {
		set_line(device_label, st.device);
		set_line(format_label, "");
		lv_label_set_text(status_label, st.error);
		lv_obj_set_style_text_color(status_label, lv_color_make(224, 27, 36), 0);
		return;
	}

	if (!st.active) {
		// Asked now, not remembered. The name the mode last ran with belongs to
		// the mode: with nothing streaming here it is the name of a phone that
		// has gone, and showing it would read as one that is arriving.
		char name[BT_NAME_MAX];
		bool source = bluetooth_receiver_device(NULL, 0, name, sizeof(name));
		set_line(device_label, source ? name : "");
		set_line(format_label, "");
		// R1 fork 1.4.6: held back while this player plays its own music.
		if (!source) {
			// R1 fork 1.4.12: the name to look for, which is the whole of what
			// someone at a computer needs to know.
			lv_label_set_text_fmt(status_label, tr("btreceiver_look_for"), bluetooth_local_name());
		} else {
			lv_label_set_text(status_label, btreceiver_held() ? tr("btreceiver_held_note") : tr("btreceiver_connecting"));
		}
		return;
	}

	set_line(device_label, st.device);

	// The codec and the rate, which is the whole of what this page is for: the
	// sender chose both and this is the only place the choice is visible.
	char rate[24];
	format_rate(st.sample_rate, rate, sizeof(rate));
	char text[64];
	if (st.codec[0]) {
		snprintf(text, sizeof(text), "%s  %s", st.codec, rate);
	} else {
		snprintf(text, sizeof(text), "%s", rate);
	}
	set_line(format_label, text);

	// What the sender says it is playing, when it says anything. A phone
	// streaming from a music app names the track over AVRCP; a laptop sending
	// system audio usually names nothing, and then the line goes back to saying
	// what the stream is doing.
	bt_track_t track;
	if (st.streaming && bluetooth_receiver_track(&track) && track.title[0]) {
		lv_label_set_text(title_label, track.title);
		lv_obj_set_hidden(title_label, false);

		// Artist and album on one line, with whichever of them there is.
		char line[sizeof(track.artist) + sizeof(track.album) + 8];
		if (track.artist[0] && track.album[0]) {
			snprintf(line, sizeof(line), "%s  --  %s", track.artist, track.album);
		} else {
			snprintf(line, sizeof(line), "%s", track.artist[0] ? track.artist : track.album);
		}
		lv_label_set_text(status_label, line);
		return;
	}

	lv_obj_set_hidden(title_label, true);
	lv_label_set_text(status_label, st.streaming ? tr("btreceiver_playing") : tr("btreceiver_waiting"));
}

// The device the mode was last started for from here. A start that ended in
// an error is not tried again for the same device until it has gone away:
// otherwise the page would restart a failing stream every half second.
static char started_for[24];

// Starts the mode when a sender is connected and the mode is not running --
// on arrival, and for a phone or a computer that connects while the page is
// open, which is when a sender usually turns up.
static void start_if_sender(void) {
	// R1 fork 1.4.5: while the receiver's switch is on, shown or not.
	// R1 fork 1.4.6: and not while this player's own music holds the output.
	if (!bluetooth_receiver_profile_on() || btreceiver_is_active() || btreceiver_held()) {
		return;
	}
	char mac[sizeof(started_for)];
	if (!bluetooth_receiver_device(mac, sizeof(mac), NULL, 0)) {
		started_for[0] = '\0';
		return;
	}
	btreceiver_state_t st;
	btreceiver_get_state(&st);
	if (st.error[0] && strcmp(mac, started_for) == 0) {
		return;
	}
	snprintf(started_for, sizeof(started_for), "%s", mac);
	btreceiver_start();
}

static void receiver_off(void);
static void receiver_on(void);

static void wait_end(void) {
	waiting = false;
	bluetooth_expect_receiver(false);
	last_serial = (unsigned)-1;
}

// The radio the DAC waits for: up, it starts; off again, or not up in time, the
// switch goes back.
static void wait_check(void) {
	if (!bluetooth_get_enabled()) {
		wait_end();
		return;
	}
	bool timed_out = lv_tick_elaps(waiting_since) >= WAIT_FOR_RADIO_MS;
	if (bluetooth_busy() && !timed_out) {
		return;
	}
	bool up = !bluetooth_busy() && bluetooth_get_state() != BT_STATE_OFF;
	wait_end();
	if (!up) {
		gui_notify_popup("btreceiver_radio_failed");
	} else if (bluetooth_audio_active()) {
		gui_notify_popup("bt_disconnect_headphones_first");
	} else {
		receiver_on();
	}
}

static void wait_begin(void) {
	waiting = true;
	waiting_since = lv_tick_get();
	bluetooth_expect_receiver(true);
	last_serial = (unsigned)-1;
	lv_timer_resume(poll_timer);
}

static void poll_cb(lv_timer_t *timer) {
	(void)timer;
	// R1 fork 1.4.5: this poll also runs with the tab hidden while the
	// receiver is on, so a phone that connects later still starts streaming.
	if (waiting) {
		wait_check();
	}
	bool on = bluetooth_receiver_profile_on();
	if (on && !bluetooth_get_enabled()) {
		// The Bluetooth switch went off (the control centre, the power menu):
		// the receiver goes with it, and does not come back on its own.
		receiver_off();
		on = false;
	}
	if (!on && !shown && !waiting) {
		lv_timer_pause(poll_timer);
		return;
	}
	start_if_sender();
	if (!shown) {
		return;
	}
	// The codec can be renegotiated mid-stream and the Bluetooth serial moves
	// when it is, so both serials count. The stream falling silent counts too
	// and has no serial of its own: nothing runs when frames stop arriving, so
	// there is nobody to bump one. It is read here instead.
	btreceiver_state_t st;
	btreceiver_get_state(&st);
	// The metadata has its own counter, bumped by the sender's announcement
	// rather than by anything here, and it is carried in the receiver's stream
	// serial: without it a track change on the phone would not redraw the page.
	unsigned now = btreceiver_serial() + bluetooth_devices_serial() + bluetooth_receiver_stream_serial() +
				   (st.streaming ? 1u : 0u) + (on ? 2u : 0u) + (bluetooth_get_enabled() ? 4u : 0u) + (waiting ? 8u : 0u);
	if (now == last_serial) {
		return;
	}
	last_serial = now;
	refresh();
}

// ---------------------------------------------------------------------------
// Choosing the codec
//
// The sending device picks the codec when the link comes up, and on a phone
// that choice is buried in the developer options or not offered at all. What
// bluealsa exposes on the sink PCM is the same SelectCodec the headphone side
// uses, so the player can move the link itself.
//
// The list is whatever the two ends have in common on the link that is up.
// Nothing is remembered: the next connection negotiates again.
// ---------------------------------------------------------------------------

#define CODEC_MENU_MAX 6

static popover_item_t codec_items[CODEC_MENU_MAX];
static char codec_labels[CODEC_MENU_MAX][BT_CODEC_MAX];

static void codec_chosen(void *user) {
	const char *codec = user;
	if (codec && codec[0]) {
		bluetooth_receiver_set_codec(codec);
	}
}

static void codec_btn_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}

	char offered[BT_MAX_CODECS][BT_CODEC_MAX];
	char selected[BT_CODEC_MAX] = "";
	int count = bluetooth_receiver_codecs(offered, BT_MAX_CODECS, selected, sizeof(selected));
	if (count <= 0) {
		gui_notify_popup("btreceiver_no_codecs");
		return;
	}

	if (count > CODEC_MENU_MAX) {
		count = CODEC_MENU_MAX;
	}
	for (int i = 0; i < count; i++) {
		// Copied: the popover calls back after it has closed, so the strings it
		// was given have to still be there.
		memcpy(codec_labels[i], offered[i], sizeof(codec_labels[i]));
		codec_labels[i][sizeof(codec_labels[i]) - 1] = '\0';
		codec_items[i].label = codec_labels[i];
		codec_items[i].action = codec_chosen;
		codec_items[i].user = codec_labels[i];
		codec_items[i].checked = selected[0] && strcasecmp(selected, codec_labels[i]) == 0;
	}

	popover_show(lv_event_get_current_target(e), codec_items, count);
}

// ---------------------------------------------------------------------------

// R1 fork 1.4.5: the receiver is on while its switch is, whatever page is in
// front. On: the A2DP sink comes up (bluetooth.h) and a connected phone is
// asked to stream. Off: the stream stops, the phone is told to pause, and the
// sink goes away.
static void receiver_on(void) {
	btreceiver_release_hold();
	bluetooth_set_receiver_profile(true);
	started_for[0] = '\0';
	start_if_sender();
	last_serial = (unsigned)-1;
	lv_timer_resume(poll_timer);
}

static void receiver_off(void) {
	btreceiver_release_hold();
	btreceiver_stop();
	bluetooth_set_receiver_profile(false);
	started_for[0] = '\0';
	last_serial = (unsigned)-1;
}

static void turn_on_radio_cb(void *user) {
	(void)user;
	if (!bluetooth_get_enabled()) {
		bluetooth_expect_receiver(true); // before the radio starts, which reads it
		bluetooth_set_enabled(true);
	}
	wait_begin();
	refresh();
}

static void switch_cb(lv_event_t *e) {
	(void)e;
	bool want = lv_obj_has_state(rx_switch, LV_STATE_CHECKED);
	if (!want && waiting) {
		wait_end();
		refresh();
		return;
	}
	if (want == bluetooth_receiver_profile_on()) {
		return;
	}
	if (want) {
		if (!bluetooth_available()) {
			lv_obj_remove_state(rx_switch, LV_STATE_CHECKED);
			gui_notify_popup("bt_bluetooth_not_available");
			return;
		}
		// R1 fork 1.5.8: with the radio off, the question is whether to turn it
		// on; the switch goes on with the answer. While it is still starting
		// there is nothing to ask: the DAC waits for it.
		if (!bluetooth_get_enabled()) {
			lv_obj_remove_state(rx_switch, LV_STATE_CHECKED);
			confirm_show("btreceiver_ask_radio", "btreceiver_ask_radio_note", "btreceiver_ask_radio_ok",
						 turn_on_radio_cb, NULL);
			return;
		}
		if (bluetooth_busy()) {
			wait_begin();
			refresh();
			return;
		}
		// Not with headphones on the other end: then this device is the source,
		// the opposite arrangement, and there is nothing for a phone to stream
		// into.
		if (bluetooth_audio_active()) {
			lv_obj_remove_state(rx_switch, LV_STATE_CHECKED);
			gui_notify_popup("bt_disconnect_headphones_first");
			return;
		}
		if (bluetooth_scan_running()) {
			bluetooth_scan_stop();
		}
		receiver_on();
	} else {
		receiver_off();
	}
	refresh();
}

// Drops the phone and leaves the receiver on, ready for it or another one.
static void disconnect_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	char mac[24];
	if (!bluetooth_receiver_device(mac, sizeof(mac), NULL, 0) || !mac[0]) {
		return;
	}
	btreceiver_release_hold();
	btreceiver_stop();
	bluetooth_disconnect(mac);
	started_for[0] = '\0';
	last_serial = (unsigned)-1;
}

void btreceiverpanel_enter(void) {
	if (shown) {
		return;
	}
	shown = true;
	last_serial = (unsigned)-1;
	refresh();
	lv_timer_resume(poll_timer);
}

void btreceiverpanel_exit(void) {
	// R1 fork 1.4.5: hiding the tab stops nothing. The poll goes on while the
	// receiver is on, so a phone that connects later still starts streaming.
	shown = false;
	last_serial = (unsigned)-1;
	if (!bluetooth_receiver_profile_on() && !waiting) {
		lv_timer_pause(poll_timer);
	}
}

bool btreceiverpanel_on(void) { return bluetooth_receiver_profile_on() || waiting; }

bool btreceiverpanel_turn_off(void) {
	if (waiting) {
		wait_end();
		if (rx_switch) {
			refresh();
		}
		return true;
	}
	if (!bluetooth_receiver_profile_on()) {
		return false;
	}
	receiver_off();
	if (rx_switch) {
		refresh();
	}
	return true;
}

// The Bluetooth picture of the icon set in use, as on the Wireless page.
static void big_icon_refresh(void) { iconpacks_apply(big_icon, &icon_menu_bluetooth, LV_SCALE_NONE); }

void btreceiverpanel_build(lv_obj_t *parent, gui_config_t *cfg) {
	(void)cfg;
	// R1 fork 1.4.5: the receiver's own On/Off switch, at the top.
	settingsrow_toggle(parent, "btreceiver_switch", &rx_switch, switch_cb);

	// Straight into the flex flow with no alignment of its own: the parent
	// centres its children, and an object positioned by alignment leaves the
	// flow and is measured as taking no space.
	big_icon = lv_image_create(parent);
	big_icon_refresh();
	iconpacks_register_refresh(big_icon_refresh);
	lv_obj_set_style_margin_top(big_icon, 8, 0);

	format_label = lv_label_create(parent);
	lv_obj_set_width(format_label, lv_pct(100));
	lv_label_set_long_mode(format_label, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(format_label, &theme_style_text, 0);
	lv_obj_set_style_text_align(format_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(format_label, &font_ui_24_bold, 0);
	lv_obj_set_style_margin_top(format_label, 10, 0);
	set_line(format_label, "");

	device_label = lv_label_create(parent);
	lv_obj_set_width(device_label, lv_pct(100));
	lv_label_set_long_mode(device_label, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_align(device_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(device_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(device_label, &font_ui_24, 0);
	lv_obj_set_style_margin_top(device_label, 6, 0);
	set_line(device_label, "");

	// The track the sender names, under the device it comes from. Hidden when
	// there is nothing to name, so a laptop's system audio does not leave an
	// empty row.
	title_label = lv_label_create(parent);
	lv_obj_set_width(title_label, lv_pct(100));
	lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_align(title_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(title_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(title_label, &font_ui_24, 0);
	lv_obj_set_style_margin_top(title_label, 10, 0);
	lv_label_set_text(title_label, "");
	lv_obj_set_hidden(title_label, true);

	status_label = lv_label_create(parent);
	lv_obj_set_width(status_label, lv_pct(100));
	lv_label_set_long_mode(status_label, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(status_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(status_label, &font_ui_24, 0);
	lv_obj_set_style_margin_top(status_label, 10, 0);
	lv_label_set_text(status_label, "");
	status_normal_color = lv_obj_get_style_text_color(status_label, LV_PART_MAIN);

	// R1 fork 1.4.4: the codec as a labelled button ("Codec: LDAC") instead of
	// a corner glyph whose meaning was hard to guess. Tapping it lists the
	// codecs both ends have in common.
	lv_obj_t *codec_btn = lv_btn_create(parent);
	lv_obj_set_width(codec_btn, lv_pct(100));
	lv_obj_set_height(codec_btn, 64);
	lv_obj_add_style(codec_btn, &theme_style_card, 0);
	lv_obj_add_style(codec_btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_shadow_width(codec_btn, 0, 0);
	lv_obj_set_style_margin_top(codec_btn, 16, 0);
	lv_obj_add_event_cb(codec_btn, codec_btn_cb, LV_EVENT_CLICKED, NULL);

	codec_label = lv_label_create(codec_btn);
	lv_obj_add_style(codec_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(codec_label, &font_ui_24, 0);
	lv_label_set_text_fmt(codec_label, tr("btreceiver_codec_button"), "\xE2\x80\x94");
	lv_obj_center(codec_label);

	// R1 fork 1.4.5: Disconnect, shown while a phone is connected.
	disconnect_btn = lv_btn_create(parent);
	lv_obj_set_width(disconnect_btn, lv_pct(100));
	lv_obj_set_height(disconnect_btn, 64);
	lv_obj_add_style(disconnect_btn, &theme_style_card, 0);
	lv_obj_add_style(disconnect_btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_shadow_width(disconnect_btn, 0, 0);
	lv_obj_set_style_margin_top(disconnect_btn, 10, 0);
	lv_obj_add_event_cb(disconnect_btn, disconnect_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *disconnect_label = lv_label_create(disconnect_btn);
	lv_obj_add_style(disconnect_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(disconnect_label, &font_ui_24, 0);
	lv_label_set_text(disconnect_label, tr("btreceiver_disconnect"));
	lv_obj_center(disconnect_label);
	lv_obj_set_hidden(disconnect_btn, true);

	poll_timer = lv_timer_create(poll_cb, POLL_MS, NULL);
	lv_timer_pause(poll_timer);
}
