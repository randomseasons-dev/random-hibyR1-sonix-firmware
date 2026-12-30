#include "player.h"

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "src/gui/ebook/ebookreader.h"
#include "src/gui/library/browser.h"
#include "src/gui/library/audiobookextras.h"
#include "src/gui/nowplaying/chapters.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/coverflow.h"
#include "src/gui/nowplaying/coverloader.h"
#include "src/gui/nowplaying/pulse.h"
#include "src/system/audio/chords.h"
#include "src/system/audio/envelope.h"
#include "src/gui/ebook/bookicons.h"
#include "src/gui/nowplaying/lyricsearch.h"
#include "src/gui/library/medialist.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/edgehint.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/quickpanel.h"
#include "src/gui/shell/scrolltext.h"
#include "src/gui/nowplaying/trackmenu.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/gui/shell/topbar.h"
#include "src/system/device/power.h"
#include "src/system/playback/sleeptimer.h"
#include "src/system/gearboy/gearboy.h"
#include "src/system/streaming/radio.h"
#include "src/system/audio/audio.h"
#include "src/system/audio/readahead.h"
#include "src/system/playback/audiobook.h"
#include "src/system/playback/device_state.h"
#include "src/system/remote/airplay.h"
#include "src/system/remote/dlna.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/bluetooth/btreceiver.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/library/library.h"
#include "src/system/library/lrclib.h"
#include "src/system/library/lyrics.h"
#include "src/system/device/led.h"
#include "src/system/playback/playlist.h"
#include "src/system/streaming/podcast.h"
#include "src/system/streaming/podcastcache.h"
#include "src/system/streaming/podcastsubs.h"
#include "src/system/streaming/podcaststate.h"
#include "src/system/streaming/qobuzcache.h"
#include "src/system/streaming/qobuzsync.h"
#include "src/system/streaming/tidalcache.h"
#include "src/system/streaming/tidalsync.h"
#include "src/system/core/utils.h"
#include "src/system/net/wifi.h"

#include "lvgl/src/core/lv_obj_event_private.h"
#include "lvgl/lvgl.h"

lv_obj_t *player_screen;

static lv_obj_t *player_menu;
static lv_obj_t *play_btn;
static lv_obj_t *play_btn_icon;
static lv_obj_t *song_title_label;
static lv_obj_t *song_artist_label;
static lv_obj_t *format_label; // "16/44.1 FLAC", right of the artist line
static lv_obj_t *fav_btn_obj;  // the button it sits on, hidden on a book
static lv_obj_t *controls_row; // transport row: where the ellipsis lives, and the star in Waveform
static lv_obj_t *fav_btn_icon; // the star above it

static void update_fav_button(void);
static void update_speed_button(void);
static void update_format_label(const device_state_t *state);
static void update_repeat_button(void);

// The colour the chrome on this page is drawn in: the theme's accent, or the
// sleeve's own when the setting asks for it.
static lv_color_t chrome_accent(void);
static lv_color_t accent_raw(void);
static lv_color_t lyrics_page(void);
static void paint_play_button(void);
static lv_obj_t *progress_slider;
static lv_obj_t *elapsed_label; // start of the track, under the left end of the bar
static lv_obj_t *remaining_label; // end of the track, under the right end
// Where this track sits in the queue, between the two clocks: the row under the
// bar had an empty middle and the question -- how much of this is left -- is the
// same one the clocks answer.
static lv_obj_t *queue_position_label;
static lv_obj_t *repeat_btn_icon;
static lv_obj_t *prev_icon; // static so the over-cover recolor can reach them
static lv_obj_t *next_icon;
static lv_timer_t *progress_slider_timer;

// Runs only while a sleep timer is counting, which is the only time there is
// anything to ask. Paused otherwise, so an option nobody switched on does not
// wake the main loop once a second all night.
static lv_timer_t *sleep_timer;

// Where playback was when the poll last asked, and when that was. The tick is
// lv_tick_get()'s, which is the same clock the timer is driven by.
static lv_timer_t *smooth_timer;
static bool sheet_open; // the player panel is the page on show

// "Always show the status bar" (Settings > Appearance): the bar stays up over
// the player too. Over the picture that runs to the top edge -- Standard and
// Waveform -- it blurs and dims what lies under it as it is drawn, like the
// block behind the controls; Waveform, whose whole background is that blurred
// picture already, moves down under it instead, the chevron and the heading
// with it (back_btn_player_below_bar).
static bool bar_always;
static int bar_height; // the status bar's, from the config
static void bar_over_player_update(void);
static void pulse_sync(void);
static double progress_anchor_secs;
static uint32_t progress_anchor_tick;
static bool progress_running;

// The smoothing runs only while there is a bar moving on a sheet that can be
// seen: sixteen wake-ups a second for a panel that is closed or dark are pure
// drain. Asked again by every poll, which is how it comes back after a wake,
// and at every opening and closing of the sheet.
static void smooth_timer_sync(void) {
	if (!smooth_timer) {
		return;
	}
	pulse_sync();
	if (progress_running && sheet_open && power_screen_is_on()) {
		lv_timer_resume(smooth_timer);
	} else {
		lv_timer_pause(smooth_timer);
	}
}

// How often the UI reconciles itself against the playback thread. It polls
// slowly rather than not at all while stopped: the audio thread can report
// STOPPED for a moment in the middle of a track change, and a UI that stopped
// polling on that reading would stay frozen until the next touch.
#define POLL_PERIOD_PLAYING_MS 500
#define POLL_PERIOD_IDLE_MS 2000

// How far past their 56 px the buttons at the two ends of the transport row
// take a tap. Upwards and downwards the 84 px row still clips it; sideways the
// previous and next buttons start about 50 px further in, so 20 reaches
// neither.
#define CORNER_BTN_EXT_CLICK 20

// How often the progress display is carried forward between polls.
//
// The poll asks the playback thread where it is, and half a second is as often
// as that is worth asking. But half a second is also how long the bar and the
// shape of the track stood still before jumping, and a bar that moves twice a
// second reads as a bar that is broken.
//
// So the position between polls is worked out from the clock instead of being
// asked for -- playback runs in real time, so the arithmetic is exact -- and
// the drawing happens only when it would actually differ by a pixel. On a
// four-minute track that is about twice a second for each of the two, out of
// sixteen chances; the rest of the ticks cost a subtraction and a comparison.
#define SMOOTH_PERIOD_MS 60

// How many fast polls to keep running after playback stops, so the queue gets
// its chance to start the next track before the timer relaxes.
#define POLLS_FAST_AFTER_STOP 4

static int polls_since_stop = POLLS_FAST_AFTER_STOP;

// Height the controls block needs for its two lines of text, the bar, the
// clocks and the buttons. Only used as a floor on screens too short to fit a
// full-width square cover on top of it.
#define PLAYER_MENU_MIN_HEIGHT 210

// The controls block on a 720-tall panel, 720 - 480. The R1's 800-tall panel
// spreads what it has over the rows rather than leaving it empty
// above and below them: a fifth to each end and a fifth to each of the three
// gaps between the four rows.
#define PLAYER_MENU_REF_HEIGHT 240
#define PLAYER_MENU_PAD_VER 10
#define PLAYER_MENU_GAP 12

// Waveform keeps only the bar, the clocks and the transport in the controls
// block, pushed to the bottom, with the gaps between them the standard
// arrangement has; the panel with the sleeve takes the rest of the screen
// above them. This is their height at PLAYER_MENU_GAP; a taller panel adds
// what its wider gaps take.
#define STUDIO_CONTROLS_H 172

// Album art: an image on top of a placeholder panel. The panel is always
// there, so the layout doesn't jump between a track that has a cover and one
// that doesn't -- the image is simply hidden in the latter case.
static lv_obj_t *cover_panel;
static lv_obj_t *cover_img;
static lv_obj_t *cover_placeholder_icon;

// Live mode (internet radio). A stream is not a track: it cannot be paused,
// skipped or seeked, and it has no position and no length. Rather than leave
// controls on screen that would do nothing, the ones that make no sense are
// hidden and the play button becomes a stop button. These are kept so
// apply_live_mode() can reach them.
static lv_obj_t *prev_btn_obj;
static lv_obj_t *next_btn_obj;
static lv_obj_t *more_btn_obj;
static lv_obj_t *more_btn_icon; // ellipsis on a track, chapters on a book
static lv_obj_t *repeat_btn_obj;
static lv_obj_t *speed_btn_obj;	 // stands in the repeat button's place on a book
static lv_obj_t *speed_btn_icon;
static lv_obj_t *below_slider_obj; // the two clocks under the bar
// How far the four source marks keep from the corner of the artwork they
// share. One number, because they replace each other in that corner and a
// difference between them would read as the mark jumping.
#define BADGE_INSET 14

// Where the marks sit over the artwork: in its corner, under the status bar
// when the bar stays up.
static int badge_top(void) { return BADGE_INSET + (bar_always ? bar_height : 0); }

static lv_obj_t *live_badge;	   // live indicator, top right over the artwork
static lv_obj_t *qobuz_badge;	   // the Qobuz mark, in the same corner
static lv_obj_t *tidal_badge;	   // and the Tidal one, over it: only one ever shows
static lv_obj_t *podcast_badge;	   // and the podcast one, third in the same place
static bool live_mode;

// ---------------------------------------------------------------------------
// R1 fork 1.5.8: the song a phone or a computer plays through this player
//
// While the Bluetooth DAC runs, the page is about that song and not about the
// track last played here. now_state_get() is device_state_get() with the
// sender's title, artist, album, length and position put in its place, so
// everything on the page that reads the state follows it.
//
// A song from a phone has no file on the card. For its words it gets a name to
// go by: <card>/Bluetooth lyrics/<artist> - <title>, with the .lrc beside it
// where that file would be. The extension is there only because the name of the
// .lrc is the file's without its extension, and a title can hold a full stop.
// ---------------------------------------------------------------------------

#define BT_LYRICS_DIR "Bluetooth lyrics"
#define BT_SONG_EXT ".bt"
#define BT_POSITION_MS 3000

static bool bt_song(void) { return btreceiver_is_active(); }

// `in` as part of a file name the card's file system takes, cut to `max` bytes
// between two characters.
static void bt_name_part(const char *in, char *out, size_t max) {
	size_t n = 0;
	for (const unsigned char *c = (const unsigned char *)in; *c && n + 1 < max; c++) {
		out[n++] = (char)(*c < 0x20 || strchr("\\/:*?\"<>|", *c) ? '_' : *c);
	}
	if (in[n]) {
		while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) {
			n--; // the cut was inside a character
		}
	}
	while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '.')) {
		n--;
	}
	out[n] = '\0';
}

static void bt_song_path(const bt_track_t *track, char *out, size_t size) {
	out[0] = '\0';
	const char *root = playlist_card_root();
	if (!root || !root[0] || !track->title[0]) {
		return;
	}
	char title[101];
	char artist[101];
	bt_name_part(track->title, title, sizeof(title));
	bt_name_part(track->artist, artist, sizeof(artist));
	snprintf(out, size, "%s/%s/%s%s%s%s", root, BT_LYRICS_DIR, artist, artist[0] ? " - " : "", title, BT_SONG_EXT);
}

// The folder those .lrc files go in, made when something is about to be looked
// up and not before.
static void bt_lyrics_folder(void) {
	const char *root = playlist_card_root();
	if (!bt_song() || !root || !root[0]) {
		return;
	}
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/%s", root, BT_LYRICS_DIR);
	mkdir(dir, 0755);
}

static void now_state_get(device_state_t *out) {
	device_state_get(out);
	if (!bt_song()) {
		return;
	}
	btreceiver_state_t rx;
	btreceiver_get_state(&rx);
	bt_track_t track;
	bool named = bluetooth_receiver_track(&track) && track.title[0];

	out->live = false;
	out->live_cover[0] = '\0';
	out->status = bluetooth_receiver_playing() || (!named && rx.streaming) ? AUDIO_STATUS_PLAYING : AUDIO_STATUS_PAUSED;
	out->stream_sample_rate = (int)rx.sample_rate;
	out->stream_channels = (int)rx.channels;
	out->current_file[0] = '\0';
	out->progress_current_secs = 0;
	out->progress_total_secs = 0;
	memset(&out->metadata, 0, sizeof(out->metadata));
	if (!named) {
		snprintf(out->metadata.title, sizeof(out->metadata.title), "%s", rx.device);
		snprintf(out->metadata.artist, sizeof(out->metadata.artist), "%s", tr("btreceiver_audio"));
		return;
	}
	snprintf(out->metadata.title, sizeof(out->metadata.title), "%s", track.title);
	snprintf(out->metadata.artist, sizeof(out->metadata.artist), "%s", track.artist);
	snprintf(out->metadata.album, sizeof(out->metadata.album), "%s", track.album);
	out->metadata.has_tags = true;
	bt_song_path(&track, out->current_file, sizeof(out->current_file));
	out->progress_current_secs = bluetooth_receiver_position();
	if (track.duration_ms > 0) {
		out->progress_total_secs = track.duration_ms / 1000.0;
		if (out->progress_current_secs > out->progress_total_secs) {
			out->progress_current_secs = out->progress_total_secs;
		}
	}
}
static bool live_transport_hidden; // prev/next taken away on a stream
static bool live_custom_nav;	   // on a station from a list, where they change station

// Audiobook mode. A book is one long file, not a queue of songs: previous and
// next have nothing to move to, and what a listener wants from those two
// buttons is to go back ten seconds because they missed a sentence. So the
// transport becomes a pair of ten-second jumps, the overflow menu becomes the
// chapter list, and the star and the repeat mode -- both of which belong to
// the music library and its queue -- go away rather than sit there doing
// something invisible to a book.
static bool audiobook_mode;
// A podcast is not an audiobook, but the two skip buttons are the same. See
// apply_audiobook_mode(): the rest of the book dressing -- chapters, speed,
// book icon -- stays with books only.
static bool podcast_mode;
static bool audiobook_has_chapters;		 // whether the loaded book is marked up
static int audiobook_skip_shown_back;	 // the two jump sizes the buttons are drawn
static int audiobook_skip_shown_forward; // for, so changing the setting repaints
static bool audiobook_mode_valid;   // false until the first apply, so it paints once

static cover_image_t current_cover;	   // pixels currently referenced by cover_img
// R1 fork 1.4.2: bumped whenever current_cover changes, so the control centre
// knows when its blurred copy is stale.
static unsigned current_cover_generation;
static cover_image_t current_backdrop; // upside-down blurred copy behind the controls
static int cover_box_w, cover_box_h;   // the artwork spans the full screen width

// ---------------------------------------------------------------------------
// The two arrangements
//
// Standard is sleeve on top, and under it a block with the title, the star, the
// format, a bar and the transport.
//
// Waveform has no sleeve: a shape that moves with the song fills the page over
// the blurred artwork, with the names under it (pulse.c).
//
// One set of widgets, moved between parents, and not two pages: the title, the
// star and the transport all have behaviour behind them, and a second copy of
// each would be a second place for that behaviour to be wrong.
// ---------------------------------------------------------------------------

// The progress bar: a thin track, and a knob that is a white ring around a
// smaller circle of the accent colour. The ring is a wide white border over an
// accent-coloured body rather than a second object, so it costs nothing and
// follows the knob on its own.
#define PROGRESS_TRACK_HEIGHT 10 // as thick as every other slider
#define PROGRESS_KNOB_GROW 9	 // how far the knob grows past the track
#define PROGRESS_KNOB_RING 5

#define FAV_BTN_W 48
#define FAV_BTN_H 44

// What the sleeve's colour becomes once it has to be painted rather than
// thrown: album_tone is stretched to full strength (cover_tone_stretched), so
// the hue is kept and its strength and brightness are set here.
#define TONE_SAT 72		   // per cent of the distance from grey kept
#define TONE_LUMA_DARK 196 // how light it is on a dark page
#define TONE_LUMA_LIGHT 88 // and on a light one

// The setting, and whether it is in force right now.
//
// They are two different things because the Waveform arrangement is built
// around a file on the card: what it draws comes from decoding the file. A
// radio station or a stream from a phone has no file to read ahead of, and a
// Qobuz track is a cache entry that will be gone tomorrow. So the setting says
// what the user wants for their music, and `layout_studio_now` says whether
// what is playing is music of that kind. Everything that draws asks the second.
//
// The widgets of that arrangement are called studio_ for the one they were
// built for, which is gone: the blurred sleeve behind the whole screen and the
// names at the foot of the panel (R1 fork 1.5.7).
static player_layout_t layout_choice; // the setting, saved in the config
static bool layout_studio_now; // Waveform, and the current source can use it
static void pulse_sync(void);

static uint32_t album_tone; // the sleeve's colour, 0 when there is no sleeve
// The setting that has the page wear the sleeve's colour as its accent.
static bool cover_accent;

static lv_obj_t *song_text_obj; // the title and artist, wherever they live now
static lv_obj_t *song_side_obj; // the star and the format, likewise
static void align_title_with_star(void);
static lv_obj_t *studio_box; // what the Waveform arrangement is laid out on
static int backdrop_w, backdrop_h;	   // size of the controls block it sits behind
// Waveform shows the same blurred copy behind the whole screen, so there it is
// asked for at that shape instead: a picture made for the block behind the
// controls is a third of the height and stretching it up is both distorted and
// coarse. `backdrop_is_studio` is the shape the picture on hand was made at.
static int backdrop_studio_h;
static cover_image_t held_backdrop; // the last song's, up until the new one's is made
static void held_backdrop_drop(void);
static bool backdrop_is_studio;

static double current_total_length = 0; // cached from the last device_state snapshot, so slider math works between polls
static char progress_label_text[32];

// The stretch of the file the progress bar and its two clocks stand for. The
// whole file, except on a book with chapters when Audiobooks -> Show duration
// is set to the chapter: then only the chapter being listened to, so the bar
// starts empty at every chapter and the right clock is the chapter's length.
// `view_length` is 0 while the length of the file is not known.
static double view_start;
static double view_length;

// True while the controls sit on a loaded cover's dark backdrop. The play
// button wears its white disc there (it has to stand out against artwork);
// on the plain no-cover panel it is flat, like prev and next.
static bool chrome_over_cover;

// While a station connects, stop, previous and next are greyed out and do
// nothing: the connection is on its way, and pulling it down or starting the
// next one in the middle of it is a tap that only makes the wait longer. The
// side keys and the control centre ask radio_is_connecting() themselves.
static bool connecting_shown;

static void apply_connecting(void) {
	bool connecting = radio_is_connecting();
	if (connecting == connecting_shown) {
		return;
	}
	connecting_shown = connecting;
	lv_obj_t *const buttons[] = {play_btn, prev_btn_obj, next_btn_obj};
	for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
		if (!buttons[i]) {
			continue;
		}
		if (connecting) {
			lv_obj_add_state(buttons[i], LV_STATE_DISABLED);
		} else {
			lv_obj_remove_state(buttons[i], LV_STATE_DISABLED);
		}
	}
}

// Switches the transport between a track and a live stream. Cheap and
// idempotent: called from every now-playing refresh, and does nothing at all
// unless the mode actually changed.
static void apply_live_mode(bool live) {
	// Previous and next go away on a stream, playing or stopped: they would
	// start a local track in place of the station. On a station started from a
	// list -- radio.txt, a country, a search, the starred -- they stay and move
	// along that list, and the bearing under the bar says where in it the
	// station is (see update_queue_position()).
	bool custom_nav = live && radio_can_step();
	bool transport_hidden = live && !custom_nav;

	if (live == live_mode && transport_hidden == live_transport_hidden && custom_nav == live_custom_nav &&
		cover_placeholder_icon) {
		return;
	}
	live_mode = live;
	live_transport_hidden = transport_hidden;
	live_custom_nav = custom_nav;

	// A stream has no queue to look at, no length to scrub and no repeat mode
	// that means anything.
	//
	// Repeat/shuffle goes for a reason worth stating: it is not merely useless
	// on a stream, it is misleading. The mode it cycles belongs to the track
	// queue, so a tap there would silently change what happens to the music
	// the radio interrupted.
	lv_obj_t *const hidden_when_live[] = {more_btn_obj, repeat_btn_obj, progress_slider, elapsed_label,
										  remaining_label};
	for (size_t i = 0; i < sizeof(hidden_when_live) / sizeof(hidden_when_live[0]); i++) {
		if (!hidden_when_live[i]) {
			continue;
		}
		if (live) {
			lv_obj_set_hidden(hidden_when_live[i], true);
		} else {
			lv_obj_set_hidden(hidden_when_live[i], false);
		}
	}
	// The row under the bar stays for a station from a list, for its place in
	// the list and nothing else.
	if (below_slider_obj) {
		if (live && !custom_nav) {
			lv_obj_set_hidden(below_slider_obj, true);
		} else {
			lv_obj_set_hidden(below_slider_obj, false);
		}
	}

	lv_obj_t *const transport[] = {prev_btn_obj, next_btn_obj};
	for (size_t i = 0; i < sizeof(transport) / sizeof(transport[0]); i++) {
		if (!transport[i]) {
			continue;
		}
		if (transport_hidden) {
			lv_obj_set_hidden(transport[i], true);
		} else {
			lv_obj_set_hidden(transport[i], false);
		}
	}

	if (live_badge) {
		if (live) {
			lv_obj_set_hidden(live_badge, false);
			lv_obj_move_foreground(live_badge);
		} else {
			lv_obj_set_hidden(live_badge, true);
		}
	}
	// The marks share one corner and can never go there together: a live
	// stream does not come from Qobuz.
	if (tidal_badge && live) {
		lv_obj_set_hidden(tidal_badge, true);
	}
	if (podcast_badge && live) {
		lv_obj_set_hidden(podcast_badge, true);
	}
	if (qobuz_badge && live) {
		lv_obj_set_hidden(qobuz_badge, true);
	}

	// A note means "track", a book means a book, and a station with no artwork
	// gets the radio. Coming back off a stream has to restore whichever of the
	// first two is right, not assume the note.
	if (cover_placeholder_icon) {
		lv_image_set_src(cover_placeholder_icon, live ? &icon_radio_player
									: (audiobook_mode ? &icon_book_headphones : &icon_music_note));
	}
}

// R1 fork 1.5.8: what a phone's song has no use for: the star, the menu and the
// playing order belong to files and to the queue here. The bar and the clocks
// stay when the phone gives the length, to be read and not dragged.
//
// Called on both sides of the modes above and below: `after` false hands
// everything back when the phone's song is over, before those decide what they
// want; true takes it away again after they have.
static void apply_bt_song(bool after) {
	static bool masked;
	bool bt = bt_song();
	if (!after) {
		if (masked && !bt) {
			masked = false;
			lv_obj_t *const all[] = {fav_btn_obj, more_btn_obj, repeat_btn_obj, progress_slider, elapsed_label, remaining_label};
			for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
				if (all[i]) {
					lv_obj_set_hidden(all[i], false);
				}
			}
			lv_obj_set_clickable(progress_slider, true);
			audiobook_mode_valid = false;
		}
		return;
	}
	if (!bt || !progress_slider) {
		return;
	}
	bt_track_t track;
	bool timed = bluetooth_receiver_track(&track) && track.duration_ms > 0;
	lv_obj_t *const all[] = {fav_btn_obj, more_btn_obj, repeat_btn_obj, progress_slider, elapsed_label, remaining_label};
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		bool hide = i < 3 || !timed;
		if (all[i] && lv_obj_is_hidden(all[i]) != hide) {
			lv_obj_set_hidden(all[i], hide);
		}
	}
	if (!masked) {
		masked = true;
		lv_obj_set_clickable(progress_slider, false);
	}
}

// Dresses the player for a book or for a track. Cheap and idempotent, like
// apply_live_mode(): called from every now-playing refresh and from the poll,
// and does nothing at all unless the answer changed.
static void apply_audiobook_mode(bool book, bool podcast) {
	// Whether this book is marked up decides what the chapter button does, not
	// whether it is there. A folder book's files are its chapters.
	bool chapters = book && (audiobook_chapter_count() > 0 || audiobook_part_count() > 1);

	// Books and podcasts both get the second-jump buttons, but not the same
	// pair of sizes: a book's forward jump steps over a pause, a podcast's
	// over a half-minute sponsor read. They are two separate settings on two
	// separate pages (podcast settings, and Audiobooks -> change controls).
	//
	// Speed carries over too, as a setting of its own. Nothing else does: a
	// podcast has no chapters, is not a single file, and sits in a real queue
	// of episodes. Chapters and the book icon stay with books.
	bool skips = book || podcast;
	int back = podcast && !book ? podcast_skip_back() : audiobook_skip_back();
	int forward = podcast && !book ? podcast_skip_forward() : audiobook_skip_forward();

	if (audiobook_mode_valid && book == audiobook_mode && podcast == podcast_mode &&
		chapters == audiobook_has_chapters && back == audiobook_skip_shown_back &&
		forward == audiobook_skip_shown_forward) {
		return;
	}
	audiobook_mode = book;
	podcast_mode = podcast;
	audiobook_has_chapters = chapters;
	audiobook_skip_shown_back = back;
	audiobook_skip_shown_forward = forward;
	audiobook_mode_valid = true;

	if (prev_icon) {
		lv_image_set_src(prev_icon, !skips                            ? &icon_skip_back
									: back == AUDIOBOOK_SKIP_HUGE ? &icon_prev_60
									: back == AUDIOBOOK_SKIP_LONG ? &icon_prev_30
																  : &icon_prev_10);
	}
	if (next_icon) {
		lv_image_set_src(next_icon, !skips                               ? &icon_skip_forward
									: forward == AUDIOBOOK_SKIP_HUGE ? &icon_next_60
									: forward == AUDIOBOOK_SKIP_LONG ? &icon_next_30
																	 : &icon_next_10);
	}
	// A book has a menu of its own behind the usual glyph: chapters,
	// bookmarks, summary. On a podcast the same button goes straight to the
	// episodes, the only thing wanted from it, rather than to a menu whose one
	// useful entry would always be picked.
	if (more_btn_icon) {
		lv_image_set_src(more_btn_icon, podcast && !book ? &icon_podcast_episodes : &icon_ellipsis_vertical);
	}

	// The star and the repeat mode are about the music library and its queue.
	// On a book they are not merely useless: starring would write a row into
	// the music favourites for a file the music library does not index, and
	// the repeat mode would silently change what happens to the queue the book
	// interrupted.
	//
	// On a podcast the star stays but means something else: it follows the
	// podcast, putting it under the subscribed feeds -- the same promise the
	// star makes everywhere, "find this again without searching". Repeat still
	// goes: a queue of episodes is not an album, and looping the last twenty
	// instalments is nothing anybody asks for.
	if (fav_btn_obj) {
		if (book) {
			lv_obj_set_hidden(fav_btn_obj, true);
		} else {
			lv_obj_set_hidden(fav_btn_obj, false);
		}
	}
	if (repeat_btn_obj) {
		if (book || podcast) {
			lv_obj_set_hidden(repeat_btn_obj, true);
		} else {
			lv_obj_set_hidden(repeat_btn_obj, false);
		}
	}

	if (speed_btn_obj) {
		if (book || podcast) {
			lv_obj_set_hidden(speed_btn_obj, false);
			update_speed_button();
		} else {
			lv_obj_set_hidden(speed_btn_obj, true);
		}
	}

	// A book with no artwork gets the book and an episode the microphone, not
	// a musical note -- each the glyph its own page uses, drawn at the size
	// this one is, which is why the podcast row's 40 px copy is not the one
	// named here. Only touched when a station is not up: live mode owns this
	// icon while it is on.
	if (cover_placeholder_icon && !live_mode) {
		const lv_image_dsc_t *mark = book ? &icon_book_headphones : podcast ? &icon_podcast_cover : &icon_music_note;
		lv_image_set_src(cover_placeholder_icon, mark);
	}
}

// ---------------------------------------------------------------------------
// Stopping on its own: at the end of a chapter, or after a while
//
// Both live here, in the poll that already runs twice a second, because both
// are questions about where playback has got to -- and neither wants a timer
// of its own that could fire while the book is paused, or after it has been
// swapped for a song.
// ---------------------------------------------------------------------------

// Where the chapter being listened to ends, or 0 when the book has no chapters
// or is on its last one. Worked out per poll rather than remembered, so a jump
// to another chapter is picked up without anything having to be told.
static double current_chapter_end(double position) {
	int index = audiobook_chapter_at(position);
	if (index < 0) {
		return 0;
	}
	double start = 0;
	if (!audiobook_chapter(index + 1, NULL, 0, &start)) {
		return 0; // the last chapter ends where the file does
	}
	return start;
}

static void pause_book_at(double seconds) {
	device_state_seek(seconds);
	if (audio_get_status() == AUDIO_STATUS_PLAYING) {
		audiobook_suppress_rewind_once();
		device_state_toggle_play_pause();
	}
	// Written through: stopping on purpose is exactly the moment somebody puts
	// the player down.
	audiobook_note_position(seconds, 0, true);
}

// Runs on every poll while a book is loaded.
//
// Only the chapter boundary: the sleep timers live in sleeptimer.c, where all
// three behave the same way.
static bool audiobook_auto_stop(const device_state_t *state) {
	if (state->status != AUDIO_STATUS_PLAYING || !audiobook_stop_at_chapter_end()) {
		return false;
	}
	double end = current_chapter_end(state->progress_current_secs);
	if (end > 0 && state->progress_current_secs >= end - 0.5) {
		pause_book_at(end);
		return true;
	}
	return false;
}

// The jump both the on-screen buttons and the side keys make. Clamped at both
// ends: asking for -10 s in the first second means the beginning, and running
// off the end of the file would stop the book instead of moving in it.
static void audiobook_seek_by(double delta, const device_state_t *state) {
	double target = state->progress_current_secs + delta;
	if (target < 0) {
		target = 0;
	}
	double length = state->progress_total_secs > 0 ? state->progress_total_secs : current_total_length;
	if (length > 1.0 && target > length - 1.0) {
		target = length - 1.0;
	}

	device_state_seek(target);
	// Written through immediately: a jump is a deliberate move, and the ten
	// second throttle would lose it if the player were switched off next.
	audiobook_note_position(target, length, true);
}

// Applies a playback status to the play/pause button and the progress timer.
// Called both optimistically (right after a button press, before the audio
// thread has caught up) and from update_progress() every poll, which is what
// keeps the UI from going stale if the track stops on its own.
// Which sleep timer, if any, owns what is playing.
//
// Books and podcasts have their own because they are listened to differently: a
// stretch that is right for falling asleep to music is not the one somebody
// chose for a chapter, and a podcast timer set at bedtime should not be counting
// down over an album the next morning. Everything else the transport plays --
// the card, Tidal, Qobuz -- is one thing and gets one timer.
//
// Three sources are none of them, and for the same reason: they do not go
// through the player's transport at all. The radio, the Game Boy and the
// Bluetooth receiver push their sound out through the external path, and there
// is no pause to give them -- stopping a station is a disconnection, stopping
// the emulator is stopping the game, and stopping the receiver is silence in a
// room where somebody else's phone is still playing. Only the radio ever
// reports playing here; the other two are written down so that it stays true if
// they ever start to.
static sleeptimer_kind_t sleeptimer_kind_playing(void) {
	if (radio_is_active() || gearboy_running() || btreceiver_is_active()) {
		return SLEEPTIMER_COUNT;
	}
	if (audiobook_is_playing()) {
		return SLEEPTIMER_AUDIOBOOK;
	}
	char path[512];
	audio_get_current_file(path, sizeof(path));
	if (podcastcache_is_episode(path)) {
		return SLEEPTIMER_PODCAST;
	}
	return SLEEPTIMER_MUSIC;
}

static void apply_playback_status(audio_status_t status) {
	bool playing = (status == AUDIO_STATUS_PLAYING);

	// The glyph is the accent colour, always: play and pause are the same
	// control in two states. Only the disc under it changes (see
	// set_over_cover): white over artwork and in the dark theme, dark in the
	// light theme when there is no cover to stand out against.
	//
	// On a live stream there is no pause -- stopping and starting again does
	// not resume, it reconnects -- so the button says stop while it is on.
	// Stopped, it goes back to play: the station stays loaded, and pressing
	// it opens a fresh connection to the same one.
	lv_image_set_src(play_btn_icon,
					 live_mode ? (playing ? &icon_stop : &icon_play) : (playing ? &icon_pause : &icon_play));
	paint_play_button();

	// Keep polling either way, just less often when nothing is playing. The
	// timer must never be paused here: a track change is briefly reported as
	// STOPPED, and a timer paused on that reading leaves nothing running to
	// correct the progress bar and the play/pause icon.
	//
	// Dropping straight to the slow period on STOPPED is wrong too: the end of
	// a track is reported as STOPPED and the queue only advances on the next
	// poll, so the gap between two tracks would become the slow period, seconds
	// of silence reading as a player that stopped instead of going on. Stay on
	// the fast period for a moment after playback stops, which is exactly the
	// window the handover needs.
	if (playing) {
		polls_since_stop = 0;
	} else if (polls_since_stop < POLLS_FAST_AFTER_STOP) {
		polls_since_stop++;
	}

	bool settling = polls_since_stop < POLLS_FAST_AFTER_STOP;
	lv_timer_set_period(progress_slider_timer, (playing || settling) ? POLL_PERIOD_PLAYING_MS : POLL_PERIOD_IDLE_MS);
	lv_timer_resume(progress_slider_timer);

	// The status bar shows the same state, and told here rather than left to
	// wait for its own five-second poll.
	topbar_refresh_playback();

	// Every route into and out of playing comes through here -- the button, the
	// side keys, the end of a track, a remote, the poll putting the screen back
	// in step with the engine -- so it is the one place the sleep timers can be
	// told without being told twice. It is also the one place that knows what
	// is playing well enough to say which of the three it belongs to.
	sleeptimer_note_playing(playing ? sleeptimer_kind_playing() : SLEEPTIMER_COUNT);
	if (sleep_timer) {
		if (sleeptimer_any_running()) {
			lv_timer_resume(sleep_timer);
		} else {
			lv_timer_pause(sleep_timer);
		}
	}
}

// "3/24": which track of the queue is playing.
//
// It reads the queue itself, so it says the same thing whatever filled it --
// tracks off the card, a podcast's episodes, a Tidal or Qobuz album.
//
// The number is the track's place in the LIST, not in the dealt order: under
// shuffle those are two different things, and the list is the one that means
// something. Counting the deal gives a number that climbs by one at every
// track, which reads as a position in an album but is not one, since the
// tracks are picked at random from all over the card. Outside shuffle the two
// orders are the same array and the reading is identical.
//
// Blank rather than "1/1" when there is nothing to be lost in: a single track,
// a book (one long file), a stream (no queue at all), or playback that belongs
// to a phone over DLNA.
bool player_queue_position(int *position, int *count) {
	*position = 0;
	*count = 0;
	if (bt_song()) {
		return false; // the queue is the phone's
	}
	if (live_mode) {
		int index;
		int total;
		if (live_custom_nav && radio_list_position(&index, &total)) {
			*position = index + 1;
			*count = total;
			return true;
		}
		return false;
	}
	int total = playlist_count();
	int index = playlist_current_index();
	if (total <= 1 || index < 0 || audiobook_mode || dlna_owns_playback()) {
		return false;
	}
	*position = (int)playlist_current_entry() + 1;
	*count = total;
	return true;
}

static void update_queue_position(void) {
	if (!queue_position_label) {
		return;
	}

	if (live_mode) {
		int index;
		int count;
		if (live_custom_nav && radio_list_position(&index, &count)) {
			lv_label_set_text_fmt(queue_position_label, "%d/%d", index + 1, count);
		} else {
			lv_label_set_text(queue_position_label, "");
		}
		return;
	}

	int count = playlist_count();
	int index = playlist_current_index();
	bool worth_saying = count > 1 && index >= 0 && !audiobook_mode && !dlna_owns_playback() && !bt_song();

	if (!worth_saying) {
		lv_label_set_text(queue_position_label, "");
		return;
	}
	lv_label_set_text_fmt(queue_position_label, "%d/%d", (int)playlist_current_entry() + 1, count);
}

// Works out view_start and view_length for playback at `position` in a file
// `total` seconds long. Asked on every poll rather than at a chapter change:
// a seek, a skip or the book simply playing on moves into another chapter, and
// nothing has to be told.
static void view_update(double position, double total) {
	view_start = 0;
	view_length = total > 0 ? total : 0;
	if (view_length <= 0 || !audiobook_mode || !audiobook_has_chapters || !audiobook_duration_per_chapter()) {
		return;
	}
	int index = audiobook_chapter_at(position);
	double start = 0;
	if (index < 0 || !audiobook_chapter(index, NULL, 0, &start)) {
		return;
	}
	double end = total;
	if (!audiobook_chapter(index + 1, NULL, 0, &end) || end > total) {
		end = total; // the last chapter ends where the file does
	}
	if (start < 0 || end - start < 1.0) {
		return; // a mark with nothing after it: the whole file is the better answer
	}
	view_start = start;
	view_length = end - start;
}

// Where `position` sits along the bar, 0 to 1000, the slider's range.
static int view_value(double position) {
	if (view_length <= 0) {
		return 0;
	}
	double fraction = (position - view_start) / view_length;
	if (fraction < 0) {
		fraction = 0;
	}
	if (fraction > 1) {
		fraction = 1;
	}
	return (int)(fraction * 1000);
}

// The other way round: the second of the file that slider value `value` is.
static double view_seconds(int value) { return view_start + view_length * value / 1000.0; }

// Writes the two clocks that sit under the ends of the progress bar: elapsed
// on the left, total length on the right -- both of the file, or both of the
// chapter (see view_start).
static void set_progress_label(double current_secs, double total_secs) {
	view_update(current_secs, total_secs);
	double shown = 0;
	if (view_length > 0) {
		lv_slider_set_value(progress_slider, view_value(current_secs), LV_ANIM_OFF);
		shown = current_secs - view_start;
		if (shown < 0) {
			shown = 0;
		}
	}

	formatDoubleSeconds(shown, progress_label_text, sizeof(progress_label_text));
	lv_label_set_text(elapsed_label, progress_label_text);

	formatDoubleSeconds(view_length, progress_label_text, sizeof(progress_label_text));
	lv_label_set_text(remaining_label, progress_label_text);

	// Written from here because this is the one place that runs on every poll
	// and on every track change, which is exactly when the answer can move.
	update_queue_position();
}

// True while a decode is in flight at the worker.
static bool cover_request_outstanding;

// What the artwork on screen IS, as cover_source_id() reports it, so the next
// track can be asked "the same picture?" before anything is thrown away. 0 when
// it is not known -- the answer has not come back yet, or there is no artwork.
static uint64_t cover_shown_id;

// The id of the picture now being decoded, when it was already known before the
// decode was asked for. Saves hashing the same file twice.
static uint64_t cover_incoming_id;

// Hashing never happens on this thread: it reads the picture out of the file,
// which is the work the loader exists to keep off the interface. So there is a
// question outstanding, and two reasons to have asked it.
static enum {
	COVER_ID_IDLE,
	COVER_ID_NEW_TRACK, // is the next track's picture the one already up?
	COVER_ID_MEASURE,   // what is the picture that just went up?
} cover_id_state;

// How often the loader's answers are looked for while one is outstanding. The
// progress poll comes round only every half second (two seconds when paused),
// and a track change asks twice -- what the picture is, then the picture -- so
// waiting for it added up to a second, or four, on top of the work itself.
// This timer runs only while a question is out and stops itself after.
#define COVER_POLL_MS 30
static lv_timer_t *cover_poll_timer;
static void cover_poll_start(void);
static void prefetch_next_cover(void);

// With artwork loaded the controls sit on the always-dark blurred backdrop,
// so the chrome -- titles, clocks, transport glyphs, the chevron -- must be
// light in both themes. Local style props are laid over the theme styles
// while the cover is up, and removed again when it goes, so the plain
// no-cover panel keeps following the theme.
// The picture at the width of the screen, and the note that stands in for it.
//
// One place, because Waveform hides both and the artwork arrives on a worker, so
// whatever the arrangement did when it was set up would be undone the moment a
// cover landed.
static void cover_show(bool have_cover) {
	if (!cover_img) {
		return;
	}
	bool studio = layout_studio_now;
	if (have_cover && !studio) {
		lv_obj_set_hidden(cover_img, false);
	} else {
		lv_obj_set_hidden(cover_img, true);
	}
	if (!cover_placeholder_icon) {
		return;
	}
	if (!have_cover && !studio) {
		lv_obj_set_hidden(cover_placeholder_icon, false);
	} else {
		lv_obj_set_hidden(cover_placeholder_icon, true);
	}
}

// R1 fork 1.5.5-beta1: in a light theme the blurred sleeve is washed towards
// white (cover_set_backdrop_light), so what sits on it is the theme's own dark
// ink; in a dark theme it stays the white it always was.
static lv_color_t over_ink(void) { return theme()->dark ? lv_color_white() : theme()->text_primary; }

// Where type is hardest to read on the blurred sleeve behind the controls,
// measured when the sleeve arrives, and what the same question answers without
// one (R1 fork 1.5.7).
static lv_color_t backdrop_hardest;
static lv_color_t lyrics_hardest;

static lv_color_t chrome_page(void) { return chrome_over_cover ? backdrop_hardest : theme()->panel; }

static lv_color_t over_dim(void) {
	lv_color_t dim = theme()->dark ? lv_color_make(200, 200, 200) : theme()->text_secondary;
	return theme_readable(dim, chrome_page(), THEME_READ_TEXT);
}

// The play disc and the mark on it, always together: painted apart, one of them
// was left in the other's colour and the mark vanished (1.5.5-beta1).
//
// White over artwork and in the dark theme, where white reads as the brightest
// thing on screen, the mark in the accent. In a light theme with no cover a
// white disc is lost on a near-white panel, so it goes grey; over a cover, which
// is washed light there, the disc is the accent and the mark is cut out of it.
static void paint_play_button(void) {
	if (!play_btn || !play_btn_icon) {
		return;
	}
	lv_color_t accent = chrome_accent();
	lv_color_t disc = lv_color_white();
	lv_color_t mark = theme_readable(accent_raw(), disc, THEME_READ_ICON);
	if (!theme()->dark) {
		disc = theme()->surface_pressed;
		mark = theme_readable(accent_raw(), disc, THEME_READ_ICON);
		if (chrome_over_cover) {
			disc = accent;
			// The accent can be the sleeve's own colour, which can be pale.
			mark = theme_ink_on(disc);
		}
	}
	lv_obj_set_style_bg_color(play_btn, disc, 0);
	lv_obj_set_style_bg_opa(play_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_image_recolor(play_btn_icon, mark, 0);
	lv_obj_set_style_image_recolor_opa(play_btn_icon, LV_OPA_COVER, 0);
}

#define LYRICS_FULL 1000 // lyrics_progress with the page all the way in
static int32_t lyrics_progress; // 0 the sleeve, LYRICS_FULL the words

// The chevron. On the blurred page it takes the type's colour; in the standard
// arrangement it sits on the sleeve itself, which can be any colour in any
// theme, so it goes by that corner until the words have pushed the sleeve off
// (R1 fork 1.5.7: it was lost on a white sleeve in Dark and a black one in Sepia).
static void paint_chevron(void) {
	lv_color_t ink = over_ink();
	lv_color_t under;
	if (chrome_over_cover && !layout_studio_now && lyrics_progress < LYRICS_FULL / 2 && current_cover.pixels) {
		int y = back_btn_centre_y() - (cover_box_h - (int)current_cover.dsc.header.h) / 2;
		int x = back_btn_centre_x() - (cover_box_w - (int)current_cover.dsc.header.w) / 2;
		if (cover_spot_colour(&current_cover.dsc, x, y, 14, &under)) {
			ink = theme_ink_on(under);
		}
	}
	back_btn_over_cover(chrome_over_cover, ink);
}

static void set_over_cover(bool on) {
	chrome_over_cover = on;

	lv_obj_t *const text_objs[] = {song_title_label, elapsed_label, remaining_label};
	lv_obj_t *const dim_objs[] = {song_artist_label, format_label, queue_position_label};
	lv_obj_t *const icon_objs[] = {prev_icon, next_icon};

	for (size_t i = 0; i < sizeof(text_objs) / sizeof(text_objs[0]); i++) {
		if (!text_objs[i]) {
			continue;
		}
		if (on) {
			lv_obj_set_style_text_color(text_objs[i], over_ink(), 0);
		} else {
			lv_obj_remove_local_style_prop(text_objs[i], LV_STYLE_TEXT_COLOR, 0);
		}
	}
	for (size_t i = 0; i < sizeof(dim_objs) / sizeof(dim_objs[0]); i++) {
		if (!dim_objs[i]) {
			continue;
		}
		if (on) {
			lv_obj_set_style_text_color(dim_objs[i], over_dim(), 0);
		} else {
			lv_obj_remove_local_style_prop(dim_objs[i], LV_STYLE_TEXT_COLOR, 0);
		}
	}
	for (size_t i = 0; i < sizeof(icon_objs) / sizeof(icon_objs[0]); i++) {
		if (!icon_objs[i]) {
			continue;
		}
		if (on) {
			lv_obj_set_style_image_recolor(icon_objs[i], over_ink(), 0);
			lv_obj_set_style_image_recolor_opa(icon_objs[i], LV_OPA_COVER, 0);
		} else {
			lv_obj_remove_local_style_prop(icon_objs[i], LV_STYLE_IMAGE_RECOLOR, 0);
			lv_obj_remove_local_style_prop(icon_objs[i], LV_STYLE_IMAGE_RECOLOR_OPA, 0);
		}
	}

	paint_play_button();

	// The bar's unfilled part: white at 30% reads on a dark page, the
	// theme's ink on a light one (R1 fork 1.5.5-beta1).
	if (progress_slider) {
		lv_obj_set_style_bg_color(progress_slider, over_ink(), LV_PART_MAIN);
	}

	// The floating chevron parks over the artwork's top-left corner.
	paint_chevron();
}

// Told before the loaded track's artwork is freed. The screensaver borrows
// those pixels and can still be up behind a blanked panel when a track
// changes, so it has to let go first.
static void (*cover_release_cb)(void);

void player_set_cover_release_cb(void (*cb)(void)) { cover_release_cb = cb; }

void player_cover_box(int *w, int *h) {
	if (w) {
		*w = cover_box_w;
	}
	if (h) {
		*h = cover_box_h;
	}
}

bool player_cover_copy(int size, cover_image_t *out, uint64_t *id) {
	*id = 0;
	// Only a settled cover: while one is coming, or a track change is still
	// asking whether its picture is the same, what is up may be the last
	// track's.
	if (!current_cover.pixels || cover_request_outstanding || cover_id_state != COVER_ID_IDLE) {
		return false;
	}
	if (!cover_scaled_copy(&current_cover, size, out)) {
		return false;
	}
	*id = cover_shown_id;
	return true;
}

// The path whose artwork is currently up. A live stream refreshes its text
// several times a minute (every new on-air title), and re-decoding the same
// station icon each time would be pointless work on the UI thread.
static char cover_shown_path[512];

static void reload_cover(const char *filepath);

// Shows the placeholder and asks the worker for the album art of `filepath`.
// Nothing is read or decoded here: on the X1600E that work is seconds long,
// and doing it on this thread at every track change -- including the automatic
// one when a song ends -- froze whatever the user was doing at that moment,
// the file browser most of all. The finished pictures are collected by
// apply_cover_result(), from cover_poll_cb() and the progress timer tick.
// Rec. 601 luma, which is what "how bright does this look" means to an eye and
// not to a sum of three channels.
static int luma_of(int r, int g, int b) { return (r * 299 + g * 587 + b * 114) / 1000; }

// The sleeve's colour with its strength cut to `sat` per cent of the distance
// from grey and its brightness moved to `want`. Darkening is a plain ratio, so
// no channel can clip; brightening walks each channel the same fraction of the
// way to white, which keeps the hue where it was.
static lv_color_t tone_shaped(int sat, int want) {
	uint32_t raw = album_tone;
	if (!raw) {
		lv_color_t accent = theme()->accent;
		raw = ((uint32_t)accent.red << 16) | ((uint32_t)accent.green << 8) | accent.blue;
	}
	int r = (int)((raw >> 16) & 0xFF), g = (int)((raw >> 8) & 0xFF), b = (int)(raw & 0xFF);

	int grey = luma_of(r, g, b);
	r = grey + (r - grey) * sat / 100;
	g = grey + (g - grey) * sat / 100;
	b = grey + (b - grey) * sat / 100;

	int luma = luma_of(r, g, b);
	if (luma > want && luma > 0) {
		r = r * want / luma;
		g = g * want / luma;
		b = b * want / luma;
	} else if (luma < want && luma < 255) {
		int step = (want - luma) * 255 / (255 - luma);
		r += (255 - r) * step / 255;
		g += (255 - g) * step / 255;
		b += (255 - b) * step / 255;
	}
	return lv_color_make((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

// The accent before anything is asked of it: the theme's, or the sleeve's own
// colour when the setting asks for it and there is a sleeve to take it from,
// light on a dark page and dark on a light one.
static lv_color_t accent_raw(void) {
	if (cover_accent && album_tone) {
		return tone_shaped(TONE_SAT, theme()->dark ? TONE_LUMA_DARK : TONE_LUMA_LIGHT);
	}
	return theme()->accent;
}

// The accent the transport, the progress bar and the waveform wear, moved as
// far from the page as seeing it takes.
static lv_color_t chrome_accent(void) { return theme_readable(accent_raw(), chrome_page(), THEME_READ_ICON); }

// The line being sung is read, not just seen.
static lv_color_t lyrics_accent(void) { return theme_readable(accent_raw(), lyrics_page(), THEME_READ_TEXT); }

// The controls that are there but off: an empty star, repeat with nothing to
// repeat, the ellipsis.
static lv_color_t chrome_quiet(void) { return theme_readable(lv_color_make(130, 130, 130), chrome_page(), THEME_READ_ICON); }

static void lyrics_repaint_lit(void);

// The two glyphs that wear the accent, repainted whenever the accent of the
// moment can have moved: the play/pause disc and the repeat/shuffle mode.
static void paint_transport_tint(void) {
	paint_play_button();
	if (repeat_btn_icon) {
		update_repeat_button();
	}
	update_speed_button();
	if (progress_slider) {
		lv_obj_set_style_bg_color(progress_slider, chrome_accent(), LV_PART_INDICATOR);
		lv_obj_set_style_bg_color(progress_slider, chrome_accent(), LV_PART_KNOB);
	}
	lyrics_repaint_lit(); // the sung line wears it too
}

// Puts the accent of the moment, and the colours that go with or without artwork
// behind them, on everything that wears them.
static void paint_tint(void) {
	if (!studio_box) {
		return; // still being built
	}
	set_over_cover(chrome_over_cover);
	update_fav_button(); // which owns the star's colour
	if (more_btn_icon) {
		lv_obj_set_style_image_recolor(more_btn_icon, chrome_quiet(), 0);
	}
	paint_transport_tint();
	pulse_sync(); // the waveform, which may be standing still
}

// Whether what is playing is an ordinary file on the card.
//
// Asked of the state and the caches rather than of a flag raised at the start,
// for the reason written at apply_audiobook_mode(): a flag has to be cleared on
// every route by which the track can change, and the first route forgotten
// leaves the player dressed as the wrong thing.
//
// Everything that is not a file on the card is somebody else's audio passing
// through: the radio has no length, Qobuz, Tidal, a podcast and a phone pushing
// over DLNA all play out of a cache folder that is emptied behind them, and
// AirPlay does not go through the decoder at all -- during an AirPlay session
// `current_file` still names whatever local track was loaded last, so it has to
// be asked separately rather than inferred from the path.
//
// An audiobook is the one exception that IS a file on the card. It is left out
// anyway: the page is already dressed as a book -- chapters instead of a queue,
// skips instead of tracks, no star -- and none of what the alternative
// arrangement adds means anything to one. A shape drawn across nine hours of
// speech is a flat stripe, and the nine hours would have to be decoded to find
// that out.
static bool playing_local_file(const device_state_t *state) {
	if (bt_song()) {
		return state->current_file[0] != '\0'; // its words are kept like a song's own
	}
	if (state->live || !state->current_file[0] || audiobook_is_playing()) {
		return false;
	}
	airplay_state_t air;
	airplay_get_state(&air);
	if (air.playing) {
		return false;
	}
	const char *f = state->current_file;
	return !qobuzcache_owns(f) && !tidalcache_owns(f) && !podcastcache_is_episode(f) && !dlna_owns_path(f) &&
		   !dlna_owns_playback();
}

// ---------------------------------------------------------------------------
// The Waveform arrangement: the moving shape over the blurred artwork behind
// the whole screen, the names and the format line at the foot of the panel.
//
// The shape is pulse.c's, and the background is the blurred copy the page
// already makes for behind the controls, asked for at the size of the whole
// screen instead. What this section owns is where they go and when.
// ---------------------------------------------------------------------------

#define STUDIO_MARGIN 14	  // what the sleeve keeps to the side edges
#define STUDIO_BADGE_TOP 45	  // from the middle of the chevron down to the source mark
#define STUDIO_QUALITY_H 30
#define STUDIO_NAMES_H 74	  // the title and the artist
#define STUDIO_WAVE_GAP 8	  // between the shape and the names
#define STUDIO_WAVE_TOP 22	  // from the middle of the chevron down to the shape

static lv_obj_t *studio_bg;		  // the blurred sleeve, the size of the screen
static lv_obj_t *studio_head;	  // title and artist under the shape
static lv_obj_t *studio_text_col; // the two of them, stacked and centred
static lv_obj_t *studio_quality;	  // the icon and the format line under the sleeve
static lv_obj_t *studio_quality_icon;
static bool studio_up;
static int studio_box_w, studio_box_h; // the panel this arrangement is laid out on
static int menu_pad_ver = PLAYER_MENU_PAD_VER; // the controls block's spacing, see PLAYER_MENU_REF_HEIGHT
static int menu_gap = PLAYER_MENU_GAP;

// ---------------------------------------------------------------------------
// Lyrics
//
// For a file on the card, a page of words beside the sleeve: a finger
// drawing the artwork from right to left pulls the words in as the sleeve
// goes out, and drawing them back from left to right brings the sleeve back.
// The bar and the buttons stay exactly where they are. Everything else turns
// into Waveform's look as the words come in: the blurred sleeve behind the whole
// screen, and the title and artist at the top. That blur is made in the
// background as soon as the artwork arrives, so it is there before the first
// swipe; Waveform already has it, and there the words only take the sleeve's
// place.
//
// Timed lyrics follow the music, the line being sung lit in the accent colour
// and held in the middle of the column, the words moving up under it one line
// at a time; a finger scrolling them takes over for a few seconds, and a tap
// on a line plays from there. The column fades out at its top and bottom
// edges the way a scrolling title does at its ends.
//
// The swipe is there on every file, words or not. On one without, it asks
// whether to look for them on LRCLIB (lrclib.h); what is found is listed to
// pick from (lyricsearch.h), the one picked is saved beside the file, and the
// page comes in with it.
// ---------------------------------------------------------------------------

#define LYRICS_FADE_PX 56

static int studio_names_top(void) { return studio_box_h - STUDIO_NAMES_H - STUDIO_QUALITY_H; }
#define LYRICS_LINE_GAP 16
// The lines not being sung, over the ink of the page. More of it on a light
// page, where dark type fades into the paper sooner (R1 fork 1.5.7: was 40).
#define LYRICS_DIM_OPA (theme()->dark ? LV_OPA_60 : 191)
#define LYRICS_USER_HOLD_MS 4000
#define LYRICS_STEP_MS 320 // one line moving up into the middle
#define LYRICS_SLIDE_MS 220
// The page comes or goes once the finger has carried it this fraction of the
// way; short of it, it goes back.
#define LYRICS_COMMIT_FRACTION 4
#define LYRICS_DRAG_PX 10 // sideways past this, a swipe and not a tap

static bool lyrics_wanted;  // pulled in by a swipe
static bool lyrics_allowed; // wanted, and a file on the card playing
static bool lyrics_now;		// on screen: allowed, and the file has words
static lv_obj_t *lyrics_pane; // the page: the column and the note
static cover_image_t lyrics_screen_pic; // the blurred sleeve at the shape of the screen
static unsigned lyrics_bg_generation;
// A line tapped: where it plays from, and until when the column waits for the
// player to get there rather than follow the position from before the jump.
static int32_t lyrics_tap_ms = -1;
static uint32_t lyrics_tap_until;
#define LYRICS_TAP_WAIT_MS 2000
static int lyrics_pane_x;		// where the page rests
static lv_obj_t *lyrics_view;
static lv_obj_t *lyrics_note; // "no lyrics", in the middle of the column
// R1 fork: the file whose words are being looked for on LRCLIB by themselves.
static char lyrics_auto_path[1024];
static lyrics_t lyrics_cur;
static bool lyrics_loaded;		   // lyrics_cur belongs to lyrics_path, found or not
static char lyrics_path[1024];	   // the file the view is for
static unsigned lyrics_generation; // stale answers from the loader are dropped
static int lyrics_lit = -1;		   // the line drawn as being sung
static uint32_t lyrics_user_until; // no following until then: a finger is reading
static bool lyrics_centred;		   // the lit line is where it belongs
static lv_image_dsc_t lyrics_mask;
static uint8_t *lyrics_mask_pixels;
static int lyrics_view_h;
static int lyrics_col_w; // what a line of words has across

// R1 fork 1.5.10: the chords, with the words or instead of them.
//
// Off to begin with. From a chord sheet beside the file where there is one
// (lyrics_load_chords()), and otherwise worked out from the sound (chords.h).
// The lines on show are then not those of the words: lyrics_shown() is what the
// column is made of, which with the chords off is the words themselves.
//
//   chords with words   in the words where they are played, "down (Am) the
//                       road", always in front of a whole word (1.6.0); what is
//                       played while nobody sings has lines of its own. See
//                       chords_time_line() for how the word is found
//   chords alone        four to a line, following the song
//   words without times cannot be told which chord goes where: they stay as
//                       they are, with the chord of the moment and the next few
//                       in a bar over the column
typedef enum { CHORD_VIEW_OFF = 0, CHORD_VIEW_WITH, CHORD_VIEW_ONLY } chord_view_t;

typedef struct {
	int line;
	int at;		// the character it stands at, -1 for a row of its own
	int32_t ms; // when it is played, -1 when that is not known
	char name[16];
	lv_obj_t *label;
} chord_mark_t;

#define CHORD_PAD 6
#define CHORD_PAD_IN 3		 // among the words
#define CHORD_AT_END INT_MAX // after the last word
#define CHORD_PAUSE_MS 2500	 // this long after the last word, a line of its own
#define CHORD_WORDS_MAX 80
#define CHORD_GAP 14
#define CHORD_BAR_H 44
#define CHORD_LINE_MARKS 24

static chord_view_t chord_view;
static bool chord_view_read;
static lyrics_t chord_lines; // the lines made for the chords; the words are lyrics_cur's
static bool chord_lines_on;
static char *chord_words; // the text of those lines that have chords in them
static chord_mark_t *chord_marks;
static int chord_mark_n;
static int chord_lit = -1;
static bool chord_place_due;
static chord_t chord_list[CHORDS_MAX];
static int chord_list_n;
static bool chord_flats;
static chords_state_t chord_state;
static unsigned chord_seen;
static char chord_asked[1024];
static lv_obj_t *chord_bar;
static bool chord_bar_on;
static int chord_bar_lit = -2;
static int lyrics_box_x, lyrics_box_y, lyrics_box_w, lyrics_box_h;

static const lyrics_t *lyrics_shown(void) { return chord_lines_on ? &chord_lines : &lyrics_cur; }

// Timed lines have room above the first and below the last, so either can be
// brought to the middle; untimed ones read from the top.
static void lyrics_pad(void) {
	int around = lyrics_shown()->synced ? lyrics_view_h / 2 - 20 : LYRICS_FADE_PX / 2;
	lv_obj_set_style_pad_top(lyrics_view, around, 0);
	lv_obj_set_style_pad_bottom(lyrics_view, lyrics_shown()->synced ? around : LYRICS_FADE_PX, 0);
}

// An A8 mask the size of the column, opaque but for a ramp at the top and at
// the bottom. Built again only when the size changes.
static void lyrics_mask_build(int w, int h) {
	if (lyrics_mask_pixels && (int)lyrics_mask.header.w == w && (int)lyrics_mask.header.h == h) {
		return;
	}
	if (lyrics_view) {
		lv_obj_set_style_bitmap_mask_src(lyrics_view, NULL, 0);
	}
	free(lyrics_mask_pixels);
	lyrics_mask_pixels = NULL;
	if (w <= 0 || h <= 2 * LYRICS_FADE_PX) {
		return;
	}
	lyrics_mask_pixels = malloc((size_t)w * (size_t)h);
	if (!lyrics_mask_pixels) {
		return;
	}
	for (int y = 0; y < h; y++) {
		int edge = y < h - 1 - y ? y : h - 1 - y;
		uint8_t a = edge >= LYRICS_FADE_PX ? 255 : (uint8_t)(edge * 255 / LYRICS_FADE_PX);
		memset(lyrics_mask_pixels + (size_t)y * (size_t)w, a, (size_t)w);
	}
	memset(&lyrics_mask, 0, sizeof(lyrics_mask));
	lyrics_mask.header.magic = LV_IMAGE_HEADER_MAGIC;
	lyrics_mask.header.cf = LV_COLOR_FORMAT_A8;
	lyrics_mask.header.w = (uint32_t)w;
	lyrics_mask.header.h = (uint32_t)h;
	lyrics_mask.header.stride = (uint32_t)w;
	lyrics_mask.data = lyrics_mask_pixels;
	lyrics_mask.data_size = (uint32_t)((size_t)w * (size_t)h);
	lv_obj_set_style_bitmap_mask_src(lyrics_view, &lyrics_mask, 0);
}

static void lyrics_note_show(const char *tag) {
	if (!lyrics_note) {
		return;
	}
	if (tag) {
		lv_label_set_text(lyrics_note, tr(tag));
		lv_obj_set_hidden(lyrics_note, false);
	} else {
		lv_obj_set_hidden(lyrics_note, true);
	}
}

// The column's scroll position, for its step animation.
static void lyrics_scroll_exec(void *obj, int32_t y) { lv_obj_scroll_to_y(obj, y, LV_ANIM_OFF); }

// ---------------------------------------------------------------------------
// The chords on the page
// ---------------------------------------------------------------------------

static chord_view_t chords_view(void) {
	if (!chord_view_read) {
		chord_view_read = true;
		long v = config_get_int("player", "lyrics_chords", CHORD_VIEW_OFF);
		chord_view = v == CHORD_VIEW_WITH || v == CHORD_VIEW_ONLY ? (chord_view_t)v : CHORD_VIEW_OFF;
	}
	return chord_view;
}

static void chord_mark_add(int line, int at, int32_t ms, const char *name) {
	static int room;
	if (!chord_marks) {
		room = 0;
	}
	if (chord_mark_n == room) {
		int more = room ? room * 2 : 256;
		chord_mark_t *grown = more <= 16384 ? realloc(chord_marks, (size_t)more * sizeof(*grown)) : NULL;
		if (!grown) {
			return;
		}
		chord_marks = grown;
		room = more;
	}
	chord_mark_t *m = &chord_marks[chord_mark_n++];
	m->line = line;
	m->at = at;
	m->ms = ms;
	snprintf(m->name, sizeof(m->name), chord_view == CHORD_VIEW_WITH ? "(%.12s)" : "%.12s", name);
	m->label = NULL;
}

// The chord being played at `ms`, as an index into the list, or -1.
static int chord_at(int32_t ms) {
	int found = -1;
	for (int i = 0; i < chord_list_n && (int32_t)chord_list[i].ms <= ms; i++) {
		found = i;
	}
	return found;
}

// The next character of `text`, and how many bytes it takes; 0 at the end.
static uint32_t next_char(const char *text, int *bytes) {
	const unsigned char *p = (const unsigned char *)text;
	int n = p[0] == 0 ? 0 : p[0] < 0xC0 ? 1 : p[0] < 0xE0 ? 2 : p[0] < 0xF0 ? 3 : 4;
	uint32_t c = n < 2 ? p[0] : p[0] & (0x7F >> n);
	for (int i = 1; i < n; i++) {
		if ((p[i] & 0xC0) != 0x80) {
			n = i;
			break;
		}
		c = (c << 6) | (p[i] & 0x3F);
	}
	*bytes = n;
	return c;
}

// The words of a line: where each one starts, and how long it takes to sing next
// to the others -- its letters, and a little for being a word at all. Chinese
// and Japanese are written without spaces: there every character is one.
typedef struct {
	int at;
	int weight;
	int32_t ms; // from the start of the line
} sung_word_t;

static int sung_words(const char *text, sung_word_t *out, int max) {
	int n = 0, at = 0;
	bool in_word = false;
	int bytes;
	for (uint32_t c; (c = next_char(text, &bytes)) != 0; text += bytes) {
		bool space = c == ' ' || c == '\t' || c == 0xA0 || c == 0x3000;
		bool own = (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x9FFF);
		if (space) {
			in_word = false;
		} else {
			if ((!in_word || own) && n < max) {
				out[n++] = (sung_word_t){.at = at, .weight = 2};
			}
			if (n > 0) {
				out[n - 1].weight++;
			}
			in_word = !own;
		}
		at++;
	}
	return n;
}

static int by_int(const void *a, const void *b) {
	int x = *(const int *)a, y = *(const int *)b;
	return x < y ? -1 : x > y;
}

// How long one unit of weight takes in this song: the middle one of what its
// lines take, which the few with a long pause after them do not move.
static int sung_pace(void) {
	static int pace[256];
	int n = 0;
	for (int i = 0; i + 1 < lyrics_cur.count && n < (int)(sizeof(pace) / sizeof(pace[0])); i++) {
		sung_word_t word[CHORD_WORDS_MAX];
		int words = sung_words(lyrics_cur.lines[i].text, word, CHORD_WORDS_MAX);
		int weight = 0;
		for (int k = 0; k < words; k++) {
			weight += word[k].weight;
		}
		int32_t slot = lyrics_cur.lines[i + 1].ms - lyrics_cur.lines[i].ms;
		if (weight > 0 && slot > 0) {
			pace[n++] = (int)(slot / weight);
		}
	}
	if (n < 4) {
		return 70;
	}
	qsort(pace, (size_t)n, sizeof(pace[0]), by_int);
	return LV_CLAMP(25, pace[n / 2], 250);
}

// When each word of line `i` is sung, and when the last one is over. From the
// file's own times where it has them; otherwise the file only says when the
// line begins, and the words are spread over it at the pace of the song.
static int chords_time_line(int i, int32_t to, int pace, sung_word_t *word, int32_t *over) {
	const char *text = lyrics_cur.lines[i].text;
	int32_t from = lyrics_cur.lines[i].ms;
	int n = sung_words(text, word, CHORD_WORDS_MAX);
	*over = 0;
	if (n == 0) {
		return 0;
	}

	int first = 0, last = lyrics_cur.word_count;
	while (first < last) { // they are in the order of the lines
		int mid = (first + last) / 2;
		if (lyrics_cur.words[mid].line < i) {
			first = mid + 1;
		} else {
			last = mid;
		}
	}
	last = first;
	while (last < lyrics_cur.word_count && lyrics_cur.words[last].line == i) {
		last++;
	}
	if (last - first >= 2) {
		int s = first;
		for (int k = 0; k < n; k++) {
			while (s + 1 < last && lyrics_cur.words[s + 1].at <= word[k].at) {
				s++;
			}
			word[k].ms = lyrics_cur.words[s].ms - from;
		}
		const lyrics_word_t *end = &lyrics_cur.words[last - 1];
		*over = end->at > word[n - 1].at ? end->ms - from : word[n - 1].ms + 500;
		return n;
	}

	int64_t weight = 0;
	for (int k = 0; k < n; k++) {
		weight += word[k].weight;
	}
	int64_t length = weight * pace;
	int64_t slot = ((int64_t)to - from) * 9 / 10;
	if (length > slot) {
		length = slot;
	}
	int64_t before = 0;
	for (int k = 0; k < n; k++) {
		word[k].ms = (int32_t)(length * before / weight);
		before += word[k].weight;
	}
	*over = (int32_t)length;
	return n;
}

// The chords played from `from` to `to`, during line `i` of the words (-1 before
// the first): the one that sounds as it begins, and every change until the next.
// A change just after a line begins, or just before the next one does, is that
// line's own. They go into the column's last line, each in front of the word
// that is sung nearest to it; the ones after the words stand behind them, or
// after a pause in a line of their own, which is added.
static void chords_of_line(int i, int32_t from, int32_t to, int pace) {
	sung_word_t word[CHORD_WORDS_MAX];
	int32_t over = 0;
	int words = i >= 0 ? chords_time_line(i, to, pace, word, &over) : 0;
	int line = chord_lines.count - 1;
	bool pause = words == 0;
	int n = 0;
	int k = 0;
	int c = chord_at(from + 300);
	if (c < 0) {
		c = 0;
	}
	for (; c < chord_list_n && n < CHORD_LINE_MARKS; c++) {
		int32_t ms = (int32_t)chord_list[c].ms;
		if (ms > to || (n > 0 && ms > to - 200)) {
			break;
		}
		if (chord_list[c].chord == CHORD_NONE) {
			continue;
		}
		int32_t in = ms > from ? ms - from : 0;
		if (!pause && in > over + CHORD_PAUSE_MS && to - ms > 1500) {
			pause = true;
			chord_lines.lines[chord_lines.count].ms = ms;
			chord_lines.lines[chord_lines.count].text = "";
			line = chord_lines.count++;
		}
		int at = -1;
		if (!pause) {
			for (int next = k + 1; next < words; next++) {
				if (LV_ABS(word[next].ms - in) < LV_ABS(word[k].ms - in)) {
					k = next;
				}
			}
			// Nearer to the end of the last word than to its beginning.
			at = in - word[k].ms > over - in && k == words - 1 ? CHORD_AT_END : word[k].at;
		}
		chord_mark_add(line, at, ms, chords_name(chord_list[c].chord, chord_flats));
		n++;
	}
}

static int chord_width(const char *name, const lv_font_t *font, int pad) {
	lv_point_t size;
	lv_text_get_size(&size, name, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	return size.x + 2 * pad;
}

// How many no-break spaces, each `blank` wide, leave room for `width`.
static int chord_blanks(int width, int blank) { return (width + blank - 1) / blank; }

static int chord_blank(void) {
	int blank = lv_font_get_glyph_width(&font_ui_26, 0xA0, 0xA0);
	return blank < 2 ? 2 : blank;
}

// The word a chord goes in front of: the one it stands in, or the next one.
static int chord_word(int at, const sung_word_t *word, int words) {
	for (int i = 0; i < words; i++) {
		if (at < word[i].at + word[i].weight - 2) {
			return word[i].at;
		}
	}
	return CHORD_AT_END;
}

// Makes room for the chords in the words of their lines: as many no-break
// spaces as a chord is wide, where its label is put once the words are laid out
// (chords_place()). No-break, so that no chord is torn apart and none is left
// behind at the end of a row by the word it belongs to.
static void chords_weave(void) {
	const lv_font_t *font = &font_ui_26;
	int blank = chord_blank();
	size_t size = 1;
	for (int m = 0; m < chord_mark_n; m++) {
		if (chord_marks[m].at < 0) {
			continue;
		}
		if (m == 0 || chord_marks[m - 1].line != chord_marks[m].line) {
			size += strlen(chord_lines.lines[chord_marks[m].line].text) + 1;
		}
		size += 2 * (size_t)chord_blanks(chord_width(chord_marks[m].name, font, CHORD_PAD_IN), blank) + 4;
	}
	if (size == 1) {
		return;
	}
	chord_words = malloc(size);
	if (!chord_words) {
		for (int m = 0; m < chord_mark_n; m++) {
			chord_marks[m].at = -1; // in a row over the words, then
		}
		return;
	}

	char *w = chord_words;
	for (int m = 0; m < chord_mark_n;) {
		int line = chord_marks[m].line;
		int end = m;
		while (end < chord_mark_n && chord_marks[end].line == line) {
			end++;
		}
		if (chord_marks[m].at < 0) {
			m = end;
			continue;
		}
		const char *text = chord_lines.lines[line].text;
		sung_word_t word[CHORD_WORDS_MAX];
		int words = sung_words(text, word, CHORD_WORDS_MAX);
		const char *made = w;
		for (int i = m; i < end; i++) {
			chord_marks[i].at = chord_word(chord_marks[i].at, word, words);
		}
		int put = 0; // characters written
		for (int at = 0;; at++) {
			int bytes;
			bool over = next_char(text, &bytes) == 0;
			for (; m < end && (over || chord_marks[m].at <= at); m++) {
				if (over) {
					*w++ = ' ';
					put++;
				}
				int blanks = chord_blanks(chord_width(chord_marks[m].name, font, CHORD_PAD_IN), blank);
				chord_marks[m].at = put;
				put += blanks;
				for (; blanks > 0; blanks--) {
					*w++ = '\xC2';
					*w++ = '\xA0';
				}
				if (!over && m + 1 < end && chord_marks[m + 1].at <= at) {
					*w++ = ' '; // a row may end between two chords
					put++;
				} else if (!over) {
					*w++ = '\xC2'; // but not between a chord and its word
					*w++ = '\xA0';
					put++;
				}
			}
			if (over) {
				break;
			}
			memcpy(w, text, (size_t)bytes);
			w += bytes;
			text += bytes;
			put++;
		}
		*w++ = '\0';
		chord_lines.lines[line].text = made;
	}
}

// Works out what the column shows, from the words, the chord sheet or the
// chords heard, and the choice made.
static void chords_compose(void) {
	free(chord_lines.lines);
	free(chord_words);
	chord_words = NULL;
	memset(&chord_lines, 0, sizeof(chord_lines));
	chord_lines_on = false;
	chord_mark_n = 0;
	chord_lit = -1;
	chord_bar_lit = -2;
	chord_place_due = false; // for the words to be laid out
	chord_bar_on = false;
	chord_list_n = 0;
	chord_state = CHORDS_IDLE;

	chord_view_t view = chords_view();
	if (view == CHORD_VIEW_OFF || !lyrics_loaded) {
		return;
	}
	if (lyrics_cur.mark_count == 0) {
		chord_state = chords_get(lyrics_path, chord_list, CHORDS_MAX, &chord_list_n);
		chord_flats = chords_in_flats(chord_list, chord_list_n);
	}
	int words = lyrics_cur.count;
	bool only = view == CHORD_VIEW_ONLY || words == 0;

	if (lyrics_cur.mark_count == 0 && chord_list_n == 0) {
		chord_lines_on = only; // nothing yet, or nothing at all: the note says which
		return;
	}
	if (lyrics_cur.mark_count == 0 && !only && !lyrics_cur.synced) {
		chord_bar_on = true;
		return;
	}

	// Of timed words every line may have one more after it, for a pause.
	int room = (lyrics_cur.mark_count > 0 ? words : !only ? 2 * words : chord_list_n / 4) + 2;
	chord_lines.lines = calloc((size_t)room, sizeof(*chord_lines.lines));
	if (!chord_lines.lines) {
		return;
	}
	chord_lines_on = true;

	if (lyrics_cur.mark_count > 0) {
		chord_lines.synced = lyrics_cur.synced;
		int m = 0;
		for (int i = 0; i < words; i++) {
			while (m < lyrics_cur.mark_count && lyrics_cur.marks[m].line < i) {
				m++;
			}
			bool has = m < lyrics_cur.mark_count && lyrics_cur.marks[m].line == i;
			if (only && !has) {
				continue;
			}
			int line = chord_lines.count++;
			chord_lines.lines[line].ms = lyrics_cur.lines[i].ms;
			chord_lines.lines[line].text = only ? "" : lyrics_cur.lines[i].text;
			bool bare = !chord_lines.lines[line].text[strspn(chord_lines.lines[line].text, " ")];
			for (; m < lyrics_cur.mark_count && lyrics_cur.marks[m].line == i; m++) {
				chord_mark_add(line, bare ? -1 : lyrics_cur.marks[m].at, -1, lyrics_cur.marks[m].name);
			}
		}
		chords_weave();
		return;
	}

	chord_lines.synced = true;
	if (only) {
		int in_line = 0;
		for (int i = 0; i < chord_list_n; i++) {
			if (chord_list[i].chord == CHORD_NONE) {
				continue;
			}
			if (in_line == 0) {
				if (chord_lines.count == room) {
					break;
				}
				chord_lines.lines[chord_lines.count].ms = (int32_t)chord_list[i].ms;
				chord_lines.lines[chord_lines.count++].text = "";
			}
			chord_mark_add(chord_lines.count - 1, -1, (int32_t)chord_list[i].ms,
						   chords_name(chord_list[i].chord, chord_flats));
			in_line = (in_line + 1) % 4;
		}
		return;
	}
	int32_t first = lyrics_cur.lines[0].ms;
	if (first > 2500) {
		chord_lines.lines[0].ms = 0;
		chord_lines.lines[0].text = "";
		chord_lines.count = 1;
		chords_of_line(-1, 0, first, 0);
		if (chord_mark_n == 0) {
			chord_lines.count = 0; // nothing is played before the words
		}
	}
	int pace = sung_pace();
	for (int i = 0; i < words; i++) {
		chord_lines.lines[chord_lines.count++] = lyrics_cur.lines[i];
		int32_t to = i + 1 < words ? lyrics_cur.lines[i + 1].ms : INT32_MAX;
		if (to > lyrics_cur.lines[i].ms) {
			chords_of_line(i, lyrics_cur.lines[i].ms, to, pace);
		}
	}
	chords_weave();
}

static const lv_font_t *chord_font(void) { return chords_view() == CHORD_VIEW_ONLY ? &font_ui_28 : &font_ui_26; }

static void chord_paint(int index, bool lit) {
	if (index < 0 || index >= chord_mark_n || !chord_marks[index].label) {
		return;
	}
	lv_obj_t *label = chord_marks[index].label;
	lv_color_t accent = lyrics_accent();
	if (lit) {
		lv_obj_set_style_bg_color(label, accent, 0);
		lv_obj_set_style_bg_opa(label, LV_OPA_COVER, 0);
		lv_obj_set_style_text_color(label, lv_color_luminance(accent) > 140 ? lv_color_black() : lv_color_white(), 0);
		lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
	} else {
		lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
		lv_obj_set_style_text_color(label, accent, 0);
		lv_obj_remove_local_style_prop(label, LV_STYLE_TEXT_OPA, 0); // the line's
	}
}

static void chords_repaint(void) {
	for (int i = 0; i < chord_mark_n; i++) {
		chord_paint(i, i == chord_lit);
	}
	if (chord_bar) {
		lv_obj_set_style_text_color(chord_bar, lyrics_accent(), 0);
	}
}

// The labels of one line's chords, marks[from..to), over `line`. Those in a row
// are placed at once, in the middle and in as many rows as they need; those among
// the words wait for the words to be laid out (chords_place()).
static void chords_build_line(lv_obj_t *line, bool bare, int from, int to) {
	const lv_font_t *font = chord_font();
	int hor = chord_marks[from].at >= 0 ? CHORD_PAD_IN : CHORD_PAD;
	int width[CHORD_LINE_MARKS * 2];
	int n = 0;
	for (int i = from; i < to && n < (int)(sizeof(width) / sizeof(width[0])); i++, n++) {
		width[n] = chord_width(chord_marks[i].name, font, hor);
		lv_obj_t *label = lv_label_create(line);
		lv_label_set_text(label, chord_marks[i].name);
		lv_obj_set_ignore_layout(label, true);
		lv_obj_set_style_text_font(label, font, 0);
		lv_obj_set_style_pad_hor(label, hor, 0);
		lv_obj_set_style_radius(label, 8, 0);
		lv_obj_set_size(label, width[n], lv_font_get_line_height(font));
		lv_obj_set_clickable(label, false);
		lv_obj_set_event_bubble(label, true);
		chord_marks[i].label = label;
		chord_paint(i, false);
	}
	if (n == 0) {
		return;
	}
	if (chord_marks[from].at >= 0) {
		chord_place_due = true;
		return;
	}

	int row_h = lv_font_get_line_height(font) + 6;
	int rows = 0;
	for (int i = 0; i < n;) {
		int j = i, across = 0;
		while (j < n && (j == i || across + CHORD_GAP + width[j] <= lyrics_col_w)) {
			across += (j > i ? CHORD_GAP : 0) + width[j];
			j++;
		}
		int x = (lyrics_col_w - across) / 2;
		for (; i < j; i++) {
			lv_obj_set_pos(chord_marks[from + i].label, x, rows * row_h);
			x += width[i] + CHORD_GAP;
		}
		rows++;
	}
	// The words, or the one empty line of a line without any, come under them.
	int over = rows * row_h;
	int own = bare ? lv_font_get_line_height(&font_ui_26) : 0;
	int pad = over > own ? over - own : 0;
	lv_obj_set_style_pad_top(line, pad, 0);
	for (int i = from; i < from + n; i++) {
		lv_obj_set_y(chord_marks[i].label, lv_obj_get_style_y(chord_marks[i].label, 0) - pad);
	}
}

// Puts the chords into the room made for them among the words. Needs the words
// laid out, which a hidden page is not.
static void chords_place(void) {
	if (!chord_place_due || !lyrics_view || !lyrics_pane || lv_obj_is_hidden(lyrics_pane)) {
		return;
	}
	chord_place_due = false;
	lv_obj_update_layout(lyrics_view);
	int blank = chord_blank();
	for (int i = 0; i < chord_mark_n; i++) {
		chord_mark_t *m = &chord_marks[i];
		if (!m->label || m->at < 0) {
			continue;
		}
		lv_point_t at;
		lv_label_get_letter_pos(lv_obj_get_parent(m->label), (uint32_t)m->at, &at);
		int w = lv_obj_get_style_width(m->label, 0);
		int x = at.x + (chord_blanks(w, blank) * blank - w) / 2; // in the middle of its room
		if (x + w > lyrics_col_w) {
			x = lyrics_col_w - w;
		}
		lv_obj_set_pos(m->label, x < 0 ? 0 : x, at.y);
	}
}

// The bar over words without times takes its height from the column.
static void chords_bar_fit(void) {
	if (!chord_bar || lyrics_box_h <= 0) {
		return;
	}
	int bar = chord_bar_on ? CHORD_BAR_H : 0;
	lv_obj_set_hidden(chord_bar, !chord_bar_on);
	if (lyrics_view_h == lyrics_box_h - bar) {
		return;
	}
	lv_obj_set_pos(lyrics_view, lyrics_box_x, lyrics_box_y + bar);
	lv_obj_set_size(lyrics_view, lyrics_box_w, lyrics_box_h - bar);
	lyrics_view_h = lyrics_box_h - bar;
	lyrics_mask_build(lyrics_box_w, lyrics_view_h);
}

// The chord being played, lit where it stands, and in the bar with the next few.
static void chords_follow(int32_t ms) {
	if (chord_bar_on) {
		int i = chord_at(ms);
		if (i != chord_bar_lit) {
			chord_bar_lit = i;
			char text[96];
			size_t n = 0;
			int shown = 0;
			text[0] = '\0';
			for (int k = i < 0 ? 0 : i; k < chord_list_n && shown < 4; k++) {
				const char *name = chords_name(chord_list[k].chord, chord_flats);
				if (!name[0]) {
					continue;
				}
				int put = snprintf(text + n, sizeof(text) - n, "%s%s", shown ? "   " : "", name);
				if (put < 0 || (size_t)put >= sizeof(text) - n) {
					break;
				}
				n += (size_t)put;
				shown++;
			}
			lv_label_set_text(chord_bar, text);
		}
		return;
	}
	if (chord_list_n == 0) {
		return;
	}
	int lit = -1;
	for (int i = 0; i < chord_mark_n; i++) {
		// The chord a line begins with stands there with its own time, which is
		// before the line's: it is that one only once the line is sung.
		int32_t from = chord_marks[i].ms;
		int32_t line = chord_lines.lines[chord_marks[i].line].ms;
		if ((from > line ? from : line) <= ms) {
			lit = i;
		} else if (line > ms) {
			break;
		}
	}
	// Nothing while nothing is played.
	int now = chord_at(ms);
	if (now < 0 || chord_list[now].chord == CHORD_NONE) {
		lit = -1;
	}
	if (lit != chord_lit) {
		chord_paint(chord_lit, false);
		chord_lit = lit;
		chord_paint(lit, true);
	}
}

// The column's lines, one label each, from lyrics_cur.
static void lyrics_fill(void) {
	if (!lyrics_view) {
		return;
	}
	lv_obj_clean(lyrics_view);
	chords_compose();
	chords_bar_fit();
	lyrics_pad();
	lyrics_lit = -1;
	lyrics_user_until = 0;
	lyrics_centred = false;
	lv_anim_delete(lyrics_view, lyrics_scroll_exec);
	lv_obj_scroll_to_y(lyrics_view, 0, LV_ANIM_OFF);

	if (!lyrics_loaded) {
		lyrics_note_show(NULL); // still being read
		return;
	}
	if (chord_lines_on && chord_lines.count == 0) {
		lyrics_note_show(bt_song()						  ? "chords_no_bt"
						 : chord_state == CHORDS_DONE	  ? "chords_none"
						 : chord_state == CHORDS_CANNOT ? "chords_cannot"
														: "chords_searching");
		return;
	}
	const lyrics_t *shown = lyrics_shown();
	if (shown->count == 0) {
		lyrics_note_show(lyrics_auto_path[0] && strcmp(lyrics_auto_path, lyrics_path) == 0 ? "lyrics_searching"
																						   : "lyrics_none");
		return;
	}
	lyrics_note_show(NULL);

	int mark = 0;
	for (int i = 0; i < shown->count; i++) {
		lv_obj_t *line = lv_label_create(lyrics_view);
		lv_label_set_text(line, shown->lines[i].text[0] ? shown->lines[i].text : " ");
		lv_label_set_long_mode(line, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(line, lv_pct(100));
		lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_font(line, &font_ui_26, 0);
		lv_obj_set_style_text_opa(line, shown->synced ? LYRICS_DIM_OPA : LV_OPA_COVER, 0);
		lv_obj_set_event_bubble(line, true);
		lv_obj_set_clickable(line, false);
		int from = mark;
		while (chord_lines_on && mark < chord_mark_n && chord_marks[mark].line == i) {
			mark++;
		}
		if (mark > from) {
			chords_build_line(line, !shown->lines[i].text[0], from, mark);
		}
	}
	chords_place();
}

typedef struct {
	unsigned generation;
	char path[1024];
	char title[256];
	bool chords; // a chord sheet first
	lyrics_t lyrics;
	bool found;
} lyrics_job_t;

static void lyrics_settle(void);

static void lyrics_auto_maybe(const char *path);
static void lyrics_hint_try(void);

static void lyrics_arrived(void *user) {
	lyrics_job_t *job = user;
	if (job->generation == lyrics_generation && strcmp(job->path, lyrics_path) == 0) {
		lyrics_free(&lyrics_cur);
		lyrics_cur = job->lyrics; // handed over, found or empty
		lyrics_loaded = true;
		lyrics_fill();
		lyrics_settle();
		lyrics_hint_try(); // the player may have opened before they were read
		// R1 fork: a track with no words: look for them, if that is switched on.
		if (lyrics_cur.count == 0) {
			lyrics_auto_maybe(job->path);
		}
	} else {
		lyrics_free(&job->lyrics);
	}
	free(job);
}

static void *lyrics_worker(void *arg) {
	lyrics_job_t *job = arg;
	job->found = (job->chords && lyrics_load_chords(job->path, job->title, &job->lyrics)) ||
				 lyrics_load(job->path, job->title, &job->lyrics);
	if (!gui_post(lyrics_arrived, job)) {
		lyrics_free(&job->lyrics);
		free(job);
	}
	return NULL;
}

// Only a file on the card has words to show.
static bool lyrics_available(void) {
	device_state_t state;
	now_state_get(&state);
	return playing_local_file(&state);
}

// The page is up, or on its way in or out under a finger.
static bool lyrics_on_screen(void) { return lyrics_pane && !lv_obj_is_hidden(lyrics_pane); }

// Words being read are not an idle screen: while the lyrics are up on an open
// player, the idle timer does not blank the panel under them. Asked again
// wherever either half changes; the hold itself ignores a call that changes
// nothing.
static void lyrics_screen_hold_update(void) { power_hold_screen_for_view(sheet_open && lyrics_on_screen()); }

// The lyrics of the file playing, read on a thread of their own as soon as it
// starts: the tags of a FLAC are read whole, pictures included, and that is
// not the interface's to wait for. Asked again only when the file changes.
static void lyrics_request(const device_state_t *state) {
	if (!state->current_file[0] || !playing_local_file(state)) {
		return;
	}
	if (strcmp(state->current_file, lyrics_path) == 0) {
		return;
	}
	snprintf(lyrics_path, sizeof(lyrics_path), "%s", state->current_file);
	lyrics_free(&lyrics_cur);
	lyrics_loaded = false;
	lyrics_generation++;
	lyrics_fill();

	lyrics_job_t *job = calloc(1, sizeof(*job));
	if (!job) {
		return;
	}
	job->generation = lyrics_generation;
	job->chords = chords_view() != CHORD_VIEW_OFF;
	snprintf(job->path, sizeof(job->path), "%s", state->current_file);
	snprintf(job->title, sizeof(job->title), "%s", state->metadata.title);
	pthread_t thread;
	if (pthread_create(&thread, NULL, lyrics_worker, job) == 0) {
		pthread_detach(thread);
	} else {
		free(job);
	}
}

// Brings `label` to the middle of the column, always in the same short time
// whatever the distance, so the words step up like a typewriter's paper.
static void lyrics_centre(lv_obj_t *label) {
	lv_obj_update_layout(lyrics_view);
	lv_area_t line_area;
	lv_area_t view_area;
	lv_obj_get_coords(label, &line_area);
	lv_obj_get_coords(lyrics_view, &view_area);
	int32_t from = lv_obj_get_scroll_y(lyrics_view);
	int32_t to = from + (line_area.y1 + line_area.y2) / 2 - (view_area.y1 + view_area.y2) / 2;
	if (to < 0) {
		to = 0;
	}

	lv_anim_delete(lyrics_view, lyrics_scroll_exec);
	if (to == from) {
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, lyrics_view);
	lv_anim_set_exec_cb(&a, lyrics_scroll_exec);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, LYRICS_STEP_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

static void lyrics_paint_line(int index, bool lit) {
	if (!lyrics_view || index < 0 || index >= (int)lv_obj_get_child_count(lyrics_view)) {
		return;
	}
	lv_obj_t *label = lv_obj_get_child(lyrics_view, index);
	// Unlit, the line wears the column's colour (see lyrics_look()).
	if (lit) {
		lv_obj_set_style_text_color(label, lyrics_accent(), 0);
	} else {
		lv_obj_remove_local_style_prop(label, LV_STYLE_TEXT_COLOR, 0);
	}
	lv_obj_set_style_text_opa(label, lit ? LV_OPA_COVER : LYRICS_DIM_OPA, 0);
}

static void lyrics_repaint_lit(void) {
	lyrics_paint_line(lyrics_lit, true);
	chords_repaint();
}

// The line being sung, lit and held in the middle of the column. Once a
// finger has scrolled the words, the column comes back to it a few seconds
// after the finger stops -- or, with the music paused, once it plays again:
// until then the words stay where the finger left them.
static bool lyrics_playing(void) {
	return bt_song() ? bluetooth_receiver_playing() : audio_get_status() == AUDIO_STATUS_PLAYING;
}

static void lyrics_follow(double seconds) {
	if (!lyrics_on_screen() || !lyrics_view) {
		return;
	}
	int32_t ms = (int32_t)(seconds * 1000.0);
	const lyrics_t *shown = lyrics_shown();
	if (!shown->synced || shown->count == 0) {
		chords_follow(ms);
		return;
	}
	if (lyrics_tap_ms >= 0) {
		// Until the player reports a position near the tapped line, the one
		// it reports is from before the jump: following it would send the
		// column back there and then forward again.
		if ((int32_t)(lv_tick_get() - lyrics_tap_until) < 0 && LV_ABS(ms - lyrics_tap_ms) > 1500) {
			return;
		}
		lyrics_tap_ms = -1;
	}
	chords_follow(ms);
	int line = lyrics_line_at(shown, ms);
	if (line != lyrics_lit) {
		lyrics_paint_line(lyrics_lit, false);
		lyrics_lit = line;
		lyrics_paint_line(line, true);
		lyrics_centred = false;
	}

	if (lyrics_centred) {
		return;
	}
	if (lyrics_user_until &&
		((int32_t)(lv_tick_get() - lyrics_user_until) < 0 || !lyrics_playing())) {
		return;
	}
	lyrics_user_until = 0;
	lyrics_centred = true;
	if (line >= 0 && line < (int)lv_obj_get_child_count(lyrics_view)) {
		lyrics_centre(lv_obj_get_child(lyrics_view, line));
	} else {
		lyrics_centre(lv_obj_get_child(lyrics_view, 0));
	}
}

static void lyrics_scroll_cb(lv_event_t *e) {
	(void)e;
	// A finger, not the column following the music: that scrolls from a timer.
	if (lv_indev_active()) {
		lv_anim_delete(lyrics_view, lyrics_scroll_exec);
		lyrics_user_until = lv_tick_get() + LYRICS_USER_HOLD_MS;
		lyrics_centred = false;
	}
}

// The blurred sleeve the words sit on: Waveform's own, or the one made for the
// other two arrangements. NULL while there is none.
static const lv_image_dsc_t *lyrics_backdrop(void) {
	if (layout_studio_now) {
		return current_backdrop.pixels ? &current_backdrop.dsc : NULL;
	}
	return lyrics_screen_pic.pixels ? &lyrics_screen_pic.dsc : NULL;
}

static lv_color_t lyrics_page(void) {
	if (!lyrics_backdrop()) {
		return theme()->screen_bg;
	}
	return layout_studio_now ? backdrop_hardest : lyrics_hardest;
}

// Waveform's look for the arrangements that are not Waveform: its blurred
// sleeve behind the whole screen, and the surfaces that would cover it --
// the sleeve's panel and the controls' own blurred block -- made clear. Put on
// in one step when the words start to come in, not faded with the finger: a
// screen-sized blend redrawn on every frame of the swipe is what this
// processor cannot keep up with. Only with a picture to show; without one the
// page keeps its own background, whole, and the words take the theme's
// colours.
static bool lyrics_look_on;

static void lyrics_look(bool on) {
	if (layout_studio_now) {
		on = false; // Waveform is the look already
	}
	const lv_image_dsc_t *backdrop = lyrics_backdrop();
	if (on && !backdrop) {
		on = false;
	}
	if (on) {
		lv_image_set_src(studio_bg, backdrop);
		lv_obj_set_hidden(studio_bg, false);
		lv_obj_move_background(studio_bg);
		lv_obj_set_style_bg_opa(cover_panel, LV_OPA_TRANSP, 0);
		lv_obj_set_style_bg_opa(player_menu, LV_OPA_TRANSP, 0);
		lv_obj_set_style_bg_image_opa(player_menu, LV_OPA_TRANSP, 0);
	} else if (lyrics_look_on && !layout_studio_now) {
		lv_obj_set_hidden(studio_bg, true);
		lv_obj_remove_local_style_prop(cover_panel, LV_STYLE_BG_OPA, 0);
		lv_obj_remove_local_style_prop(player_menu, LV_STYLE_BG_OPA, 0);
		lv_obj_remove_local_style_prop(player_menu, LV_STYLE_BG_IMAGE_OPA, 0);
	}
	lyrics_look_on = on;
	// The words are white over a blurred sleeve, and in the theme's own
	// colour over the page's own background where there is no picture.
	lv_color_t ink = lyrics_backdrop() ? over_ink() : theme()->text_primary;
	lv_obj_set_style_text_color(lyrics_view, ink, 0);
	lv_obj_set_style_text_color(lyrics_note, ink, 0);
	lyrics_repaint_lit(); // against the page it is on now
}

// What travels with the sleeve: it goes out to the left as the words come in.
static void lyrics_shift(lv_obj_t *obj, int32_t x) {
	if (!obj) {
		return;
	}
	if (x == 0) {
		lv_obj_remove_local_style_prop(obj, LV_STYLE_TRANSLATE_X, 0);
	} else {
		lv_obj_set_style_translate_x(obj, x, 0);
	}
}

// The button at the top right while the words are all the way in: it looks them
// up on LRCLIB again, to pick others in their place. Beside the star or the
// ellipsis where an arrangement keeps one up there, in the corner otherwise.
#define LYRICS_FIND_BTN 56
static lv_obj_t *lyrics_find_btn;
static lv_obj_t *lyrics_find_icon;
static lv_obj_t *chords_btn;
static lv_obj_t *chords_icon;

static void lyrics_find_sync(bool full) {
	if (!lyrics_find_btn) {
		return;
	}
	bool show = full && lyrics_now;
	if (!show) {
		lv_obj_set_hidden(lyrics_find_btn, true);
		lv_obj_set_hidden(chords_btn, true);
		return;
	}
	int width = layout_studio_now ? studio_box_w : cover_box_w;
	int beside = 0;
	if (layout_studio_now && more_btn_obj) {
		beside = lv_obj_get_width(more_btn_obj);
	}
	lv_obj_set_pos(lyrics_find_btn, width - STUDIO_MARGIN - beside - LYRICS_FIND_BTN, back_btn_centre_y() - LYRICS_FIND_BTN / 2);
	// The ink of the names beside it: white over the blurred sleeve, the
	// theme's own over the page's background.
	lv_obj_set_style_image_recolor(lyrics_find_icon, lyrics_backdrop() ? over_ink() : theme()->text_primary, 0);
	lv_obj_set_hidden(lyrics_find_btn, false);
	lv_obj_move_foreground(lyrics_find_btn);

	// The chords' own, left of it, in the accent while they are on.
	lv_obj_set_pos(chords_btn, width - STUDIO_MARGIN - beside - 2 * LYRICS_FIND_BTN - 8,
				   back_btn_centre_y() - LYRICS_FIND_BTN / 2);
	lv_obj_set_style_image_recolor(chords_icon,
								   chords_view() != CHORD_VIEW_OFF ? lyrics_accent()
								   : lyrics_backdrop()			   ? over_ink()
																   : theme()->text_primary,
								   0);
	lv_obj_set_hidden(chords_btn, false);
	lv_obj_move_foreground(chords_btn);
}

// Everything the swipe moves, at `progress` of the way from the sleeve (0)
// to the words (LYRICS_FULL). Only positions change from one frame to the
// next; at 0 every style touched is handed back, so the arrangement is
// exactly what it was before the first swipe.
static void lyrics_progress_apply(int32_t progress) {
	if (!lyrics_pane) {
		return;
	}
	if (progress < 0) {
		progress = 0;
	}
	if (progress > LYRICS_FULL) {
		progress = LYRICS_FULL;
	}
	bool words_before = lyrics_progress >= LYRICS_FULL / 2;
	lyrics_progress = progress;
	if (words_before != (progress >= LYRICS_FULL / 2)) {
		paint_chevron(); // what is under it has changed
	}
	lyrics_find_sync(progress == LYRICS_FULL);
	bool rest = progress == 0;
	int32_t travel = cover_box_w - lyrics_pane_x;

	if (rest) {
		lv_obj_set_hidden(lyrics_pane, true);
	} else if (lv_obj_is_hidden(lyrics_pane)) {
		lv_obj_set_hidden(lyrics_pane, false);
		chords_place();
		lv_obj_move_foreground(lyrics_pane);
	}
	lyrics_screen_hold_update();
	lv_obj_set_x(lyrics_pane, lyrics_pane_x + travel * (LYRICS_FULL - progress) / LYRICS_FULL);
	if (rest || !lyrics_look_on) {
		lyrics_look(!rest);
	}

	int32_t away = -(int32_t)cover_box_w * progress / LYRICS_FULL;
	if (layout_studio_now) {
		lyrics_shift(studio_quality, away);
		lyrics_shift(pulse_object(), away);
		return;
	}
	lyrics_shift(cover_img, away);
	lyrics_shift(cover_placeholder_icon, away);
	// The names stay in their row below the sleeve.
}

// While the page moves, the fade at its edges is left off: it is drawn by
// rendering the column into a layer of its own and masking it, which is fine
// once a scroll step and far too much for every frame of a swipe.
static void lyrics_fade(bool on) {
	if (lyrics_view && lyrics_mask_pixels) {
		lv_obj_set_style_bitmap_mask_src(lyrics_view, on ? &lyrics_mask : NULL, 0);
	}
}

static void lyrics_progress_exec(void *obj, int32_t value) {
	(void)obj;
	lyrics_progress_apply(value);
}

static void lyrics_slid_cb(lv_anim_t *a) {
	(void)a;
	lyrics_fade(true);
}

static void lyrics_slide_to(int32_t progress) {
	lv_anim_delete(lyrics_pane, lyrics_progress_exec);
	if (lyrics_progress == progress) {
		lyrics_progress_apply(progress);
		lyrics_fade(true);
		return;
	}
	lyrics_fade(false);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, lyrics_pane);
	lv_anim_set_exec_cb(&a, lyrics_progress_exec);
	lv_anim_set_values(&a, lyrics_progress, progress);
	lv_anim_set_duration(&a, LYRICS_SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, lyrics_slid_cb);
	lv_anim_start(&a);
}

// Where the page goes in the arrangement on show, from under the chevron: with
// the waveform down to the names, over the shape; in the standard one over the
// whole square of the sleeve.
static void lyrics_layout(void) {
	if (!lyrics_pane) {
		return;
	}
	int top = back_btn_centre_y() + 28;
	int pane_y = 0;
	int x = 0, w = cover_box_w, h = cover_box_h - top;
	if (layout_studio_now) {
		top = back_btn_centre_y() + 34;
		pane_y = top;
		x = STUDIO_MARGIN;
		w = studio_box_w - 2 * STUDIO_MARGIN;
		h = studio_names_top() - top;
	}
	lyrics_pane_x = x;
	int view_x = layout_studio_now ? 0 : STUDIO_MARGIN;
	int view_y = top - pane_y;
	int view_w = w - 2 * view_x;

	// Into the new arrangement with the styles of the old one handed back.
	lv_anim_delete(lyrics_pane, lyrics_progress_exec);
	lyrics_progress_apply(0);

	lv_obj_set_y(lyrics_pane, pane_y);
	lv_obj_set_size(lyrics_pane, w, h + view_y);
	lyrics_box_x = view_x;
	lyrics_box_y = view_y;
	lyrics_box_w = view_w;
	lyrics_box_h = h;
	int bar = chord_bar_on ? CHORD_BAR_H : 0;
	lv_obj_set_pos(lyrics_view, view_x, view_y + bar);
	lv_obj_set_size(lyrics_view, view_w, h - bar);
	lyrics_view_h = h - bar;
	lyrics_pad();
	lyrics_mask_build(view_w, h - bar);
	lv_obj_set_pos(chord_bar, view_x, view_y);
	lv_obj_set_width(chord_bar, view_w);
	if (lyrics_col_w != view_w - 16) {
		lyrics_col_w = view_w - 16;
		lyrics_fill(); // the chords are placed by the width
	}
	lv_obj_set_size(lyrics_note, view_w, LV_SIZE_CONTENT);
	lv_obj_set_pos(lyrics_note, view_x, view_y + h / 2 - 20);

	lyrics_progress_apply(lyrics_now ? LYRICS_FULL : 0);
}

// Brings the page up, or puts it away, and remembers it either way: it stays
// up from one track to the next.
static void lyrics_commit(bool on) {
	lyrics_wanted = on;
	device_state_t state;
	now_state_get(&state);
	lyrics_allowed = on && playing_local_file(&state);
	lyrics_now = lyrics_allowed && lyrics_loaded;
	if (lyrics_now) {
		lyrics_slide_to(LYRICS_FULL);
		lyrics_request(&state);
		lyrics_follow(state.progress_current_secs);
	} else {
		lyrics_slide_to(0);
	}
}

// The words for the file playing have been read: a page wanted and up stays
// up if there are any and goes if there are none; one wanted and put away for
// a track without words comes back on the first track that has some.
static void lyrics_settle(void) {
	bool now = lyrics_allowed && lyrics_loaded;
	if (now == lyrics_now || !lyrics_pane) {
		return;
	}
	lyrics_now = now;
	lyrics_slide_to(now ? LYRICS_FULL : 0);
	if (now) {
		device_state_t state;
		now_state_get(&state);
		lyrics_follow(state.progress_current_secs);
	}
}

// ---------------------------------------------------------------------------
// Words from LRCLIB, for a file with none
// ---------------------------------------------------------------------------

typedef struct {
	char path[1024];
	char title[256];
	char artist[256];
	char album[256];
	int duration;
	lrclib_result_t result;
	lrclib_record_t *records;
	int count;
} lyrics_fetch_t;

static bool lyrics_fetching; // one search at a time

void player_lyrics_reload(const char *path) {
	device_state_t state;
	now_state_get(&state);
	if (!path || strcmp(state.current_file, path) != 0) {
		return;
	}
	// Read again, from the .lrc now beside the file. Words that were up stay up
	// and change in place; otherwise the page is wanted, and comes in when the
	// words arrive (lyrics_settle()).
	bool up = lyrics_now;
	lyrics_path[0] = '\0';
	lyrics_request(&state);
	if (!up) {
		lyrics_commit(true);
	}
}

static void lyrics_fetched(void *user) {
	lyrics_fetch_t *job = user;
	lyrics_fetching = false;
	toast_busy_end();

	switch (job->result) {
	case LRCLIB_OK: {
		// The list is for the track it was asked about, over the player it was
		// asked from; with either gone it is no longer wanted.
		device_state_t state;
		now_state_get(&state);
		if (sheet_open && strcmp(state.current_file, job->path) == 0) {
			lyricsearch_open(job->path, job->records, job->count);
			job->records = NULL;
		}
		break;
	}
	case LRCLIB_INSTRUMENTAL:
		toast_plain("lyrics_instrumental");
		break;
	case LRCLIB_NOT_FOUND:
		toast_plain("lyrics_not_found");
		break;
	case LRCLIB_NO_TAGS:
		toast_error("lyrics_no_tags");
		break;
	default:
		toast_error("lyrics_download_failed");
		break;
	}
	lrclib_free(job->records, job->count);
	free(job);
}

static void *lyrics_fetch_worker(void *arg) {
	lyrics_fetch_t *job = arg;
	job->result = lrclib_search(job->title, job->artist, job->album, job->duration, &job->records, &job->count);
	if (!gui_post(lyrics_fetched, job)) {
		lrclib_free(job->records, job->count);
		free(job);
	}
	return NULL;
}

static void lyrics_search_run(void);

// ---------------------------------------------------------------------------
// Wi-Fi switched on for a search
//
// With Wi-Fi off the question offers to switch it on instead of searching; the
// search then starts by itself once the link has an address, for the file that
// was playing when the question was answered.
// ---------------------------------------------------------------------------

#define LYRICS_WIFI_POLL_MS 500
#define LYRICS_WIFI_WAIT_MS 30000

static lv_timer_t *lyrics_wifi_timer;
static uint32_t lyrics_wifi_since;
static char lyrics_wifi_path[1024];

static bool lyrics_wifi_online(void) {
	wifi_status_t wifi;
	wifi_get_status(&wifi);
	return wifi.state == WIFI_STATE_CONNECTED && wifi.ip[0] != '\0';
}

static void lyrics_wifi_wait_end(void) {
	if (lyrics_wifi_timer) {
		lv_timer_delete(lyrics_wifi_timer);
		lyrics_wifi_timer = NULL;
	}
}

static void lyrics_wifi_tick_cb(lv_timer_t *t) {
	(void)t;
	device_state_t state;
	now_state_get(&state);
	// Another track, or Wi-Fi switched off again: the search is no longer wanted.
	if (!wifi_get_enabled() || strcmp(state.current_file, lyrics_wifi_path) != 0) {
		lyrics_wifi_wait_end();
		toast_busy_end();
		return;
	}
	if (lyrics_wifi_online()) {
		lyrics_wifi_wait_end();
		toast_busy_end();
		lyrics_search_run();
		return;
	}
	if (lv_tick_elaps(lyrics_wifi_since) >= LYRICS_WIFI_WAIT_MS) {
		lyrics_wifi_wait_end();
		toast_busy_end();
		toast_error("lyrics_wifi_failed");
	}
}

static void lyrics_enable_wifi_cb(void *user) {
	(void)user;
	device_state_t state;
	now_state_get(&state);
	if (!state.current_file[0] || !playing_local_file(&state)) {
		return;
	}
	snprintf(lyrics_wifi_path, sizeof(lyrics_wifi_path), "%s", state.current_file);
	wifi_set_enabled(true);
	lyrics_wifi_since = lv_tick_get();
	if (!lyrics_wifi_timer) {
		lyrics_wifi_timer = lv_timer_create(lyrics_wifi_tick_cb, LYRICS_WIFI_POLL_MS, NULL);
	}
	toast_busy_dismissable("lyrics_wifi_connecting");
}

// Wi-Fi is off and can be switched on: the question offers that in place of
// the search.
static bool lyrics_offer_wifi(void) {
	if (lyrics_wifi_timer) {
		toast_busy_dismissable("lyrics_wifi_connecting");
		return true;
	}
	if (wifi_get_enabled() || !wifi_available()) {
		return false;
	}
	confirm_show("lyrics_download_title", "lyrics_wifi_off_note", "lyrics_enable_wifi", lyrics_enable_wifi_cb, NULL);
	return true;
}

// The file playing looked up on LRCLIB, on a thread of its own; what is found
// is listed to pick from.
static void lyrics_search_start(void) {
	if (!lyrics_fetching && lyrics_offer_wifi()) {
		return;
	}
	lyrics_search_run();
}

static void lyrics_search_run(void) {
	if (lyrics_fetching) {
		toast_busy_dismissable("lyrics_downloading");
		return;
	}
	wifi_status_t wifi;
	wifi_get_status(&wifi);
	if (wifi.state != WIFI_STATE_CONNECTED) {
		toast_error("lyrics_no_wifi");
		return;
	}
	device_state_t state;
	now_state_get(&state);
	if (!state.current_file[0] || !playing_local_file(&state)) {
		return;
	}

	lyrics_fetch_t *job = calloc(1, sizeof(*job));
	if (!job) {
		return;
	}
	snprintf(job->path, sizeof(job->path), "%s", state.current_file);
	snprintf(job->title, sizeof(job->title), "%s", state.metadata.title);
	// The track's own performer is who LRCLIB files it under; the album's
	// artist only when the track names none.
	snprintf(job->artist, sizeof(job->artist), "%s", state.metadata.artist[0] ? state.metadata.artist : state.metadata.album_artist);
	snprintf(job->album, sizeof(job->album), "%s", state.metadata.album);
	job->duration = (int)(state.progress_total_secs + 0.5);
	bt_lyrics_folder();
	// R1 fork: no title or artist in the tags: "Artist - Title" from the name.
	if (!job->title[0] || !job->artist[0]) {
		lrclib_names_from_path(job->path, job->title, sizeof(job->title), job->artist, sizeof(job->artist));
	}

	pthread_t thread;
	if (pthread_create(&thread, NULL, lyrics_fetch_worker, job) != 0) {
		free(job);
		return;
	}
	pthread_detach(thread);
	lyrics_fetching = true;
	// A tap puts the spinner away while LRCLIB is asked again after a failure;
	// the list still opens when the answer comes.
	toast_busy_dismissable("lyrics_downloading");
}

// ---------------------------------------------------------------------------
// R1 fork: lyrics looked for by themselves
//
// Always on. A local track found to have no words is looked up on LRCLIB in
// the background, with no question and no toast, while Wi-Fi is already
// connected (it is never switched on for this). A record is saved only when
// its length matches the track's within two seconds (lrclib_confident); then
// the words are read again in place.
//
// Each track is looked up once: when LRCLIB answers and nothing fits, the
// file's path goes into a list on the card (one 64-bit hash per line) and it
// is never looked up by itself again. A failed request (no answer, Wi-Fi gone)
// is not written down, so the next play tries again. The button on the lyrics
// page searches any track, listed or not.
// ---------------------------------------------------------------------------

#define LYRICS_TRIED_FILE ".sonix_lyrics_tried"
#define LYRICS_TRIED_MAX 100000

typedef enum {
	LYRICS_AUTO_FAILED = 0, // no answer: not written down
	LYRICS_AUTO_NONE,		// answered, nothing fits: written down
	LYRICS_AUTO_SAVED,
} lyrics_auto_outcome_t;

static bool lyrics_auto_busy;
static uint64_t *lyrics_tried;
static int lyrics_tried_n, lyrics_tried_cap;
static bool lyrics_tried_read;

typedef struct {
	char path[1024];
	char title[256];
	char artist[256];
	char album[256];
	int duration;
	lyrics_auto_outcome_t outcome;
} lyrics_auto_t;

static uint64_t lyrics_tried_hash(const char *s) {
	uint64_t h = 14695981039346656037ull;
	for (; *s; s++) {
		h ^= (uint8_t)*s;
		h *= 1099511628211ull;
	}
	return h;
}

static bool lyrics_tried_file(char *out, size_t size) {
	const char *root = playlist_card_root();
	if (!root || !root[0]) {
		return false;
	}
	int n = snprintf(out, size, "%s/%s", root, LYRICS_TRIED_FILE);
	return n > 0 && (size_t)n < size;
}

static void lyrics_tried_add(uint64_t h) {
	if (lyrics_tried_n >= LYRICS_TRIED_MAX) {
		return;
	}
	if (lyrics_tried_n == lyrics_tried_cap) {
		int cap = lyrics_tried_cap ? lyrics_tried_cap * 2 : 256;
		uint64_t *grown = realloc(lyrics_tried, (size_t)cap * sizeof(*grown));
		if (!grown) {
			return;
		}
		lyrics_tried = grown;
		lyrics_tried_cap = cap;
	}
	lyrics_tried[lyrics_tried_n++] = h;
}

// Read once, the first time it is asked; a line that is not a hash is skipped.
static void lyrics_tried_load(void) {
	if (lyrics_tried_read) {
		return;
	}
	char path[600];
	if (!lyrics_tried_file(path, sizeof(path))) {
		return; // no card yet: asked again next time
	}
	lyrics_tried_read = true;
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[64];
	while (fgets(line, sizeof(line), f)) {
		char *end = NULL;
		unsigned long long h = strtoull(line, &end, 16);
		if (end != line && (*end == '\n' || *end == '\r' || *end == '\0')) {
			lyrics_tried_add((uint64_t)h);
		}
	}
	fclose(f);
}

static bool lyrics_tried_has(const char *track) {
	lyrics_tried_load();
	uint64_t h = lyrics_tried_hash(track);
	for (int i = 0; i < lyrics_tried_n; i++) {
		if (lyrics_tried[i] == h) {
			return true;
		}
	}
	return false;
}

static void lyrics_tried_mark(const char *track) {
	if (lyrics_tried_has(track)) {
		return;
	}
	uint64_t h = lyrics_tried_hash(track);
	lyrics_tried_add(h);
	char path[600];
	if (!lyrics_tried_file(path, sizeof(path))) {
		return;
	}
	FILE *f = fopen(path, "a");
	if (!f) {
		return;
	}
	fprintf(f, "%016llx\n", (unsigned long long)h);
	fclose(f);
}

static void lyrics_auto_done(void *user) {
	lyrics_auto_t *job = user;
	lyrics_auto_busy = false;
	lyrics_auto_path[0] = '\0';
	if (job->outcome == LYRICS_AUTO_NONE) {
		lyrics_tried_mark(job->path);
	}
	device_state_t state;
	now_state_get(&state);
	if (strcmp(state.current_file, job->path) == 0) {
		if (job->outcome == LYRICS_AUTO_SAVED) {
			lyrics_path[0] = '\0'; // read again, from the .lrc now beside the file
			lyrics_request(&state);
		} else if (strcmp(lyrics_path, job->path) == 0 && lyrics_loaded && lyrics_cur.count == 0) {
			lyrics_fill(); // "looking" becomes "none"
		}
	}
	free(job);
}

static void *lyrics_auto_worker(void *arg) {
	lyrics_auto_t *job = arg;
	lrclib_record_t *records = NULL;
	int count = 0;
	lrclib_result_t result = lrclib_search_strict(job->title, job->artist, job->album, job->duration, &records, &count);
	if (result == LRCLIB_OK) {
		int pick = lrclib_confident(records, count, job->duration);
		if (pick < 0) {
			job->outcome = LYRICS_AUTO_NONE;
		} else if (lrclib_save(job->path, records[pick].text)) {
			job->outcome = LYRICS_AUTO_SAVED;
		}
	} else if (result == LRCLIB_NOT_FOUND || result == LRCLIB_INSTRUMENTAL) {
		job->outcome = LYRICS_AUTO_NONE;
	}
	lrclib_free(records, count);
	if (!gui_post(lyrics_auto_done, job)) {
		free(job);
		lyrics_auto_busy = false;
	}
	return NULL;
}

static void lyrics_auto_maybe(const char *path) {
	if (!path || !path[0] || lyrics_auto_busy || lyrics_fetching || !lyrics_wifi_online()) {
		return;
	}
	device_state_t state;
	now_state_get(&state);
	if (strcmp(state.current_file, path) != 0 || !playing_local_file(&state) || lyrics_tried_has(path)) {
		return;
	}

	lyrics_auto_t *job = calloc(1, sizeof(*job));
	if (!job) {
		return;
	}
	snprintf(job->path, sizeof(job->path), "%s", path);
	snprintf(job->title, sizeof(job->title), "%s", state.metadata.title);
	snprintf(job->artist, sizeof(job->artist), "%s",
			 state.metadata.artist[0] ? state.metadata.artist : state.metadata.album_artist);
	snprintf(job->album, sizeof(job->album), "%s", state.metadata.album);
	if (!job->title[0] || !job->artist[0]) {
		lrclib_names_from_path(path, job->title, sizeof(job->title), job->artist, sizeof(job->artist));
	}
	job->duration = (int)(state.progress_total_secs + 0.5);
	if (job->duration <= 0) {
		long indexed = library_track_duration(path);
		job->duration = indexed > 0 ? (int)indexed : 0;
	}
	if (!job->title[0] || !job->artist[0] || job->duration <= 0) {
		free(job); // nothing to search with, or no length to trust a match by
		return;
	}
	bt_lyrics_folder();

	pthread_t thread;
	if (pthread_create(&thread, NULL, lyrics_auto_worker, job) != 0) {
		free(job);
		return;
	}
	pthread_detach(thread);
	lyrics_auto_busy = true;
	snprintf(lyrics_auto_path, sizeof(lyrics_auto_path), "%s", job->path);
	if (strcmp(lyrics_path, job->path) == 0 && lyrics_loaded && lyrics_cur.count == 0) {
		lyrics_fill(); // "none" becomes "looking"
	}
}

// The button over the words: other words for the same file, in their place.
static void lyrics_find_cb(lv_event_t *e) {
	(void)e;
	if (player_sheet_drag_active()) {
		return;
	}
	lyrics_search_start();
}

// The swipe that pulls the page in (on the sleeve, right to left) or pushes it
// out (on the words, left to right). `opening` is the user data. Sideways
// only: a movement that reads as vertical is the column being scrolled, and
// a swipe the other way on the sleeve is the player being put away.
// The same sleeve answers three ways: left for the words, right to put the
// player away, up for Cover Flow. Not while the words are up, where up and down
// scroll them, nor once the finger has become one of the other two.
static bool coverflow_may_open(void) {
	return sheet_open && !lyrics_now && lyrics_progress == 0 && !player_sheet_drag_active() && !quickpanel_is_open();
}

// Cover Flow has the clock and the battery at its top, and the player hides
// them: they come up with it and go when it goes.
static void coverflow_shown(bool up) {
	static bool raised;
	if (up && sheet_open && topbar_is_hidden()) {
		raised = true;
		topbar_set_hidden(false);
	} else if (!up && raised) {
		raised = false;
		if (sheet_open && !bar_always) {
			topbar_set_hidden(true);
		}
	}
	topbar_tint_hold(up);
	pulse_sync();
}

static bool lyrics_swiped; // the release that ends a swipe is not a tap on a line

static void lyrics_swiped_clear_cb(void *unused) {
	(void)unused;
	lyrics_swiped = false;
}

static void lyrics_drag_cb(lv_event_t *e) {
	static lv_point_t start;
	static bool tracking;
	static bool engaged;

	bool opening = (bool)(uintptr_t)lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *indev = lv_indev_active();
	if (!indev || !lyrics_pane) {
		return;
	}

	if (code == LV_EVENT_PRESSED) {
		tracking = opening ? !lyrics_now && lyrics_available() && lyrics_loaded : lyrics_now;
		engaged = false;
		lv_indev_get_point(indev, &start);
		return;
	}
	if (!tracking) {
		return;
	}

	lv_point_t p;
	lv_indev_get_point(indev, &p);
	int dx = p.x - start.x;
	int dy = p.y - start.y;

	if (code == LV_EVENT_PRESSING) {
		if (!engaged) {
			if (lv_indev_get_scroll_obj(indev) || coverflow_drag_active()) {
				tracking = false; // the column is being scrolled, or the sheet pulled up
				return;
			}
			if (LV_ABS(dy) >= LYRICS_DRAG_PX && LV_ABS(dy) > LV_ABS(dx)) {
				tracking = false;
				return;
			}
			if (LV_ABS(dx) < LYRICS_DRAG_PX || LV_ABS(dx) < 2 * LV_ABS(dy)) {
				return;
			}
			if ((opening && dx > 0) || (!opening && dx < 0)) {
				tracking = false; // the other way: not this gesture
				return;
			}
			engaged = true;
			lyrics_swiped = true;
			lv_anim_delete(lyrics_pane, lyrics_progress_exec);
			lyrics_fade(false);
			if (opening) {
				lyrics_progress_apply(1); // up, so the request below finds it on screen
				device_state_t state;
				now_state_get(&state);
				lyrics_request(&state);
				lyrics_follow(state.progress_current_secs);
				// R1 fork: no words for this file: looked for now, once per file.
				if (lyrics_loaded && lyrics_cur.count == 0) {
					lyrics_auto_maybe(lyrics_path);
				}
			}
		}
		int32_t moved = (int32_t)dx * LYRICS_FULL / cover_box_w;
		lyrics_progress_apply(opening ? -moved : LYRICS_FULL - moved);
		return;
	}

	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		tracking = false;
		if (!engaged) {
			return;
		}
		engaged = false;
		bool far = LV_ABS(dx) > cover_box_w / LYRICS_COMMIT_FRACTION;
		lyrics_commit(opening ? far : !far);
		// Cleared after this gesture's CLICKED has been seen, as for the sheet.
		lv_async_call(lyrics_swiped_clear_cb, NULL);
	}
}

// A tap on a timed line plays from where it is sung.
static void lyrics_tap_cb(lv_event_t *e) {
	(void)e;
	if (lyrics_swiped || !lyrics_shown()->synced || !lyrics_view || bt_song()) { // a phone cannot be sent to a line
		return;
	}
	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}
	lv_point_t p;
	lv_indev_get_point(indev, &p);
	uint32_t count = lv_obj_get_child_count(lyrics_view);
	for (uint32_t i = 0; i < count && i < (uint32_t)lyrics_shown()->count; i++) {
		lv_area_t area;
		lv_obj_get_coords(lv_obj_get_child(lyrics_view, i), &area);
		// The gap between two lines belongs to the one above it.
		if (p.y >= area.y1 && p.y <= area.y2 + LYRICS_LINE_GAP) {
			int32_t ms = lyrics_shown()->lines[i].ms;
			if (ms < 0) {
				return;
			}
			device_state_seek((double)ms / 1000.0);
			// Back to following at once: the finger chose this line.
			lyrics_user_until = 0;
			lyrics_centred = false;
			lyrics_follow((double)ms / 1000.0);
			lyrics_tap_ms = ms;
			lyrics_tap_until = lv_tick_get() + LYRICS_TAP_WAIT_MS;
			return;
		}
	}
}

// ---------------------------------------------------------------------------
// The chords, chosen and asked for
// ---------------------------------------------------------------------------

// Fills the column again where it is, for chords that have just been found.
static void chords_refill(void) {
	int32_t y = lv_obj_get_scroll_y(lyrics_view);
	uint32_t hold = lyrics_user_until;
	lyrics_fill();
	if (lyrics_on_screen()) {
		lv_obj_update_layout(lyrics_view);
		lv_obj_scroll_to_y(lyrics_view, y, LV_ANIM_OFF);
	}
	lyrics_user_until = hold;
}

// Twice a second with the rest of the page. The chords are listened for once
// the page is up with them on, and then for as long as that file plays, page or
// no page: stopped half way it would all be to do again.
static void chords_poll(const device_state_t *state) {
	bool could = chords_view() != CHORD_VIEW_OFF && lyrics_loaded && lyrics_cur.mark_count == 0 && !bt_song() &&
				 playing_local_file(state) && strcmp(state->current_file, lyrics_path) == 0;
	bool page = sheet_open && lyrics_now && power_screen_is_on();
	bool want = could && (page || strcmp(chord_asked, lyrics_path) == 0);
	const char *path = want ? lyrics_path : "";
	if (strcmp(chord_asked, path) != 0) {
		snprintf(chord_asked, sizeof(chord_asked), "%s", path);
		chords_want(path);
	}
	unsigned seen = chords_serial();
	if (seen == chord_seen) {
		return;
	}
	chord_seen = seen;
	if (!could) {
		return;
	}
	chords_state_t before = chord_state;
	chords_refill();
	// Over words, or beside them, nothing else says that there are none.
	if (page && before != chord_state && !chord_lines_on && chord_list_n == 0) {
		if (chord_state == CHORDS_DONE) {
			toast_plain("chords_none");
		} else if (chord_state == CHORDS_CANNOT) {
			toast_plain("chords_cannot");
		}
	}
}

static void chords_pick_cb(void *user) {
	chord_view_t picked = (chord_view_t)(intptr_t)user;
	if (picked == chords_view()) {
		return;
	}
	bool was_off = chord_view == CHORD_VIEW_OFF;
	chord_view = picked;
	config_set_int("player", "lyrics_chords", (long)picked);
	config_save();

	device_state_t state;
	now_state_get(&state);
	if (was_off || picked == CHORD_VIEW_OFF) {
		// A chord sheet beside the file takes the place of the words, and gives
		// it back.
		lyrics_path[0] = '\0';
		lyrics_request(&state);
	} else {
		lyrics_fill();
	}
	lyrics_find_sync(lyrics_progress == LYRICS_FULL);
	lyrics_follow(state.progress_current_secs);
}

static void chords_btn_cb(lv_event_t *e) {
	if (player_sheet_drag_active()) {
		return;
	}
	chord_view_t view = chords_view();
	popover_item_t items[3] = {
		{"chords_off", chords_pick_cb, (void *)(intptr_t)CHORD_VIEW_OFF, view == CHORD_VIEW_OFF},
		{"chords_with", chords_pick_cb, (void *)(intptr_t)CHORD_VIEW_WITH, view == CHORD_VIEW_WITH},
		{"chords_only", chords_pick_cb, (void *)(intptr_t)CHORD_VIEW_ONLY, view == CHORD_VIEW_ONLY},
	};
	popover_show(lv_event_get_current_target(e), items, 3);
}

static void lyrics_build(void) {
	lyrics_pane = lv_obj_create(cover_panel);
	lv_obj_remove_style_all(lyrics_pane);
	lv_obj_set_ignore_layout(lyrics_pane, true);
	lv_obj_set_scrollable(lyrics_pane, false);
	// Presses on the page outside the column go to the sleeve under it.
	lv_obj_set_clickable(lyrics_pane, false);
	lv_obj_set_hidden(lyrics_pane, true);

	lyrics_view = lv_obj_create(lyrics_pane);
	lv_obj_remove_style_all(lyrics_view);
	lv_obj_set_ignore_layout(lyrics_view, true);
	lv_obj_set_flex_flow(lyrics_view, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(lyrics_view, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(lyrics_view, LYRICS_LINE_GAP, 0);
	lv_obj_set_style_pad_hor(lyrics_view, 8, 0);
	lv_obj_set_scroll_dir(lyrics_view, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(lyrics_view, LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_event_cb(lyrics_view, lyrics_scroll_cb, LV_EVENT_SCROLL_BEGIN, NULL);
	lv_obj_add_event_cb(lyrics_view, lyrics_tap_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(lyrics_view, lyrics_drag_cb, LV_EVENT_PRESSED, (void *)(uintptr_t) false);
	lv_obj_add_event_cb(lyrics_view, lyrics_drag_cb, LV_EVENT_PRESSING, (void *)(uintptr_t) false);
	lv_obj_add_event_cb(lyrics_view, lyrics_drag_cb, LV_EVENT_RELEASED, (void *)(uintptr_t) false);
	lv_obj_add_event_cb(lyrics_view, lyrics_drag_cb, LV_EVENT_PRESS_LOST, (void *)(uintptr_t) false);

	chord_bar = lv_label_create(lyrics_pane);
	lv_obj_set_ignore_layout(chord_bar, true);
	lv_label_set_long_mode(chord_bar, LV_LABEL_LONG_CLIP);
	lv_obj_set_height(chord_bar, lv_font_get_line_height(&font_ui_28));
	lv_obj_set_style_text_align(chord_bar, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(chord_bar, &font_ui_28, 0);
	lv_label_set_text(chord_bar, "");
	lv_obj_set_hidden(chord_bar, true);

	lyrics_note = lv_label_create(lyrics_pane);
	lv_obj_set_ignore_layout(lyrics_note, true);
	lv_label_set_long_mode(lyrics_note, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_align(lyrics_note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(lyrics_note, &font_ui_24, 0);
	lv_obj_set_style_text_color(lyrics_note, theme()->text_primary, 0);
	lv_obj_set_hidden(lyrics_note, true);

	lyrics_find_btn = lv_btn_create(player_screen);
	lv_obj_set_ignore_layout(lyrics_find_btn, true);
	lv_obj_set_size(lyrics_find_btn, LYRICS_FIND_BTN, LYRICS_FIND_BTN);
	lv_obj_set_style_bg_opa(lyrics_find_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_shadow_width(lyrics_find_btn, 0, 0);
	lv_obj_set_style_border_width(lyrics_find_btn, 0, 0);
	lv_obj_set_ext_click_area(lyrics_find_btn, CORNER_BTN_EXT_CLICK);
	lv_obj_add_event_cb(lyrics_find_btn, lyrics_find_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_hidden(lyrics_find_btn, true);
	lyrics_find_icon = lv_image_create(lyrics_find_btn);
	lv_image_set_src(lyrics_find_icon, &icon_lyrics_search);
	lv_obj_add_style(lyrics_find_icon, &theme_style_icon, 0);
	lv_obj_set_style_image_recolor_opa(lyrics_find_icon, LV_OPA_COVER, 0);
	lv_obj_center(lyrics_find_icon);

	chords_btn = lv_btn_create(player_screen);
	lv_obj_set_ignore_layout(chords_btn, true);
	lv_obj_set_size(chords_btn, LYRICS_FIND_BTN, LYRICS_FIND_BTN);
	lv_obj_set_style_bg_opa(chords_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_shadow_width(chords_btn, 0, 0);
	lv_obj_set_style_border_width(chords_btn, 0, 0);
	lv_obj_set_ext_click_area(chords_btn, 4);
	lv_obj_add_event_cb(chords_btn, chords_btn_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_hidden(chords_btn, true);
	chords_icon = lv_image_create(chords_btn);
	lv_image_set_src(chords_icon, &icon_chords);
	lv_obj_add_style(chords_icon, &theme_style_icon, 0);
	lv_obj_set_style_image_recolor_opa(chords_icon, LV_OPA_COVER, 0);
	lv_obj_center(chords_icon);

	// Upwards from the middle of the page: Cover Flow.
	coverflow_attach_pull(cover_panel, coverflow_may_open);
	coverflow_set_shown_cb(coverflow_shown);

	// The sleeve is where the page is pulled in from.
	lv_obj_add_event_cb(cover_panel, lyrics_drag_cb, LV_EVENT_PRESSED, (void *)(uintptr_t) true);
	lv_obj_add_event_cb(cover_panel, lyrics_drag_cb, LV_EVENT_PRESSING, (void *)(uintptr_t) true);
	lv_obj_add_event_cb(cover_panel, lyrics_drag_cb, LV_EVENT_RELEASED, (void *)(uintptr_t) true);
	lv_obj_add_event_cb(cover_panel, lyrics_drag_cb, LV_EVENT_PRESS_LOST, (void *)(uintptr_t) true);
}

// Waveform's background for the other two arrangements -- the sleeve blurred at
// the shape of the screen, the right way up -- made off the interface thread
// from a copy of the sleeve on screen: a few hundred milliseconds of this
// processor, and it has to be ready before the words are first pulled in.
typedef struct {
	unsigned generation;
	int w, h; // the screen
	cover_image_t src;
	cover_image_t out;
} lyrics_bg_job_t;

static void lyrics_bg_arrived(void *user) {
	lyrics_bg_job_t *job = user;
	if (job->generation == lyrics_bg_generation && job->out.pixels) {
		cover_free(&lyrics_screen_pic);
		lyrics_screen_pic = job->out;
		lyrics_screen_pic.dsc.data = lyrics_screen_pic.pixels; // struct moved, buffer didn't
		lyrics_hardest = cover_backdrop_hardest(&lyrics_screen_pic.dsc, NULL);
		if (lyrics_progress > 0) {
			lyrics_look(true);
		}
	} else {
		cover_free(&job->out);
	}
	free(job);
}

static void *lyrics_bg_worker(void *arg) {
	lyrics_bg_job_t *job = arg;
	cover_blur_fill(&job->src, job->w, job->h, &job->out);
	cover_free(&job->src);
	if (!gui_post(lyrics_bg_arrived, job)) {
		cover_free(&job->out);
		free(job);
	}
	return NULL;
}

// Drops the blur that belongs to the sleeve going away, and Waveform's look
// with it while the words are up.
static void lyrics_bg_forget(void) {
	lyrics_bg_generation++;
	if (lyrics_look_on && !layout_studio_now) {
		lyrics_look(false);
	}
	if (!layout_studio_now && studio_bg && lv_image_get_src(studio_bg) == &lyrics_screen_pic.dsc) {
		lv_image_set_src(studio_bg, NULL);
	}
	cover_free(&lyrics_screen_pic);
}

// Starts the blur of the sleeve just put up. Not in Waveform, which has its own
// blurred copy behind the whole screen already.
static void lyrics_bg_prepare(void) {
	if (layout_studio_now || !current_cover.pixels) {
		return;
	}
	lyrics_bg_job_t *job = calloc(1, sizeof(*job));
	if (!job) {
		return;
	}
	size_t size = current_cover.dsc.data_size;
	job->src = current_cover;
	job->src.pixels = malloc(size);
	if (!job->src.pixels) {
		free(job);
		return;
	}
	memcpy(job->src.pixels, current_cover.pixels, size);
	job->src.dsc.data = job->src.pixels;
	job->generation = lyrics_bg_generation;
	job->w = (int)lv_obj_get_width(player_screen);
	job->h = (int)lv_obj_get_height(player_screen);

	pthread_t thread;
	if (pthread_create(&thread, NULL, lyrics_bg_worker, job) == 0) {
		pthread_detach(thread);
	} else {
		cover_free(&job->src);
		free(job);
	}
}

// Which of the four quality marks belongs to what is playing.
//
// Asked of the stream and not of the library, so a radio station and a track
// still downloading are answered as well as a file that has been indexed.
//
// A podcast gets none of them. The marks rank an encoding against what music
// needs, and an episode is speech at whatever bitrate the publisher chose:
// "lossy" beside it is true and says nothing anyone would act on.
static const lv_image_dsc_t *studio_quality_mark(const device_state_t *state) {
	if (!state->live && podcastcache_is_episode(state->current_file)) {
		return NULL;
	}
	if (audio_get_dsd_multiple() > 0) {
		return &icon_quality_dsd;
	}
	if (state->live || audio_stream_is_lossy()) {
		return &icon_quality_lossy;
	}
	int rate = 0, channels = 0;
	audio_get_stream_info(&rate, &channels);
	int bits = audio_get_stream_bits();
	// CD is 16 bit at 44.1 kHz or below, as in the library lists
	// (library_track_quality); 48 kHz and up is Hi-Res.
	if (rate > 44100 || bits > 16) {
		return &icon_quality_hifi;
	}
	if (rate > 0) {
		return &icon_quality_cd;
	}
	return NULL;
}

// The four marks that say where a track comes from -- Qobuz, Tidal, podcast,
// and the red one for a live stream -- share the top right corner of the
// artwork, which in this arrangement is where the ellipsis went. They move
// down under it and keep its right edge, so the two read as one column.
//
// `parent` of NULL leaves them where they are and only re-places them, which
// is what studio_place() wants on a relayout.
static void studio_badges_move(lv_obj_t *parent, int y) {
	lv_obj_t *const marks[] = {live_badge, qobuz_badge, tidal_badge, podcast_badge};
	for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
		if (!marks[i]) {
			continue;
		}
		if (parent) {
			lv_obj_set_parent(marks[i], parent);
		}
		lv_obj_align(marks[i], LV_ALIGN_TOP_RIGHT, -STUDIO_MARGIN, y);
	}
}

// Where everything goes.
static void studio_place(void) {
	if (!studio_box) {
		return;
	}
	int names = studio_names_top();
	int middle = back_btn_centre_y();
	lv_obj_set_pos(studio_head, STUDIO_MARGIN, names);
	lv_obj_set_size(studio_head, studio_box_w - 2 * STUDIO_MARGIN, STUDIO_NAMES_H);
	lv_obj_set_width(studio_text_col, studio_box_w - 4 * STUDIO_MARGIN);
	if (more_btn_obj) {
		lv_obj_align(more_btn_obj, LV_ALIGN_TOP_RIGHT, -STUDIO_MARGIN, middle - 28);
	}

	// The whole room between the top row and the names, the shape in its middle
	// where there is more of it than it can use.
	int top = middle + STUDIO_WAVE_TOP;
	int room = names - STUDIO_WAVE_GAP - top;
	int tall = LV_MIN(room, PULSE_H_MAX);
	pulse_place((studio_box_w - PULSE_W) / 2, top + (room - tall) / 2, tall);

	studio_badges_move(NULL, middle + STUDIO_BADGE_TOP);

	lv_obj_set_size(studio_quality, studio_box_w, STUDIO_QUALITY_H);
	lv_obj_set_pos(studio_quality, 0, names + STUDIO_NAMES_H);

	lyrics_layout();
}

// Points the background at the picture the page already holds.
static void studio_refresh_cover(void) {
	if (!studio_bg) {
		return;
	}
	if (held_backdrop.pixels && !current_backdrop.pixels) {
		return; // the last one stays up until this song's is made
	}
	lv_image_set_src(studio_bg, current_backdrop.pixels ? &current_backdrop.dsc : NULL);
	lv_obj_set_hidden(studio_bg, !current_backdrop.pixels);
}

// In the standard arrangement the title is lowered until the middle of its
// capitals meets the middle of the star beside it. Only the title moves: the
// star, the format under it and the artist stay where the row puts them, and a
// translation is not layout, so nothing else on the page moves either. The
// middle of the capitals is read from the font, so it holds at either text
// size. With the waveform, and beside no star (a book), the title is not
// moved.
static void align_title_with_star(void) {
	if (!song_title_label) {
		return;
	}
	int32_t shift = 0;
	if (song_text_obj && song_side_obj && fav_btn_obj && lv_obj_get_parent(song_title_label) == song_text_obj &&
		lv_obj_get_parent(fav_btn_obj) == song_side_obj && !lv_obj_is_hidden(fav_btn_obj) &&
		!lv_obj_is_hidden(song_side_obj)) {
		const lv_font_t *font = lv_obj_get_style_text_font(song_title_label, 0);
		int32_t line = lv_font_get_line_height(font);
		int32_t title_mid = line / 2;
		lv_font_glyph_dsc_t g;
		if (lv_font_get_glyph_dsc(font, &g, 'H', 0) && g.box_h > 0) {
			// A glyph's box is placed box_h + ofs_y above the baseline, which is
			// base_line up from the bottom of the line.
			int32_t cap_top = line - font->base_line - g.box_h - g.ofs_y;
			title_mid = cap_top + g.box_h / 2;
		}
		// Where the row put the title, without the shift already on it.
		lv_area_t title, star;
		lv_obj_get_coords(song_title_label, &title);
		lv_obj_get_coords(fav_btn_obj, &star);
		int32_t title_top = title.y1 - lv_obj_get_style_translate_y(song_title_label, 0) +
							lv_obj_get_style_pad_top(song_title_label, 0);
		shift = (star.y1 + star.y2) / 2 - (title_top + title_mid);
	}
	// Only when it changes: a new translation lays the column out again, and
	// that comes back here.
	if (lv_obj_get_style_translate_y(song_title_label, 0) != shift) {
		lv_obj_set_style_translate_y(song_title_label, shift, 0);
	}
}

static void song_info_layout_cb(lv_event_t *e) {
	(void)e;
	align_title_with_star();
}

// Puts the ellipsis and the star back where every other arrangement keeps them,
// and takes the panel down. Called before each arrangement is laid out, so the
// two that know nothing about Waveform find the page as they left it.
static void studio_take_back(void) {
	if (!studio_box) {
		return;
	}
	pulse_show(layout_studio_now);
	lv_obj_set_hidden(studio_box, true);
	if (studio_bg) {
		lv_obj_set_hidden(studio_bg, true);
	}

	// The surfaces this arrangement made transparent, and the light chrome that
	// goes with the blurred sleeve. Only put back by the arrangement that took
	// them away: every other path leaves the cover to decide, as it always has.
	if (studio_up) {
		studio_up = false;
		lv_obj_remove_local_style_prop(cover_panel, LV_STYLE_BG_OPA, 0);
		lv_obj_set_height(cover_panel, cover_box_h);
		if (player_menu) {
			lv_obj_remove_local_style_prop(player_menu, LV_STYLE_BG_OPA, 0);
			lv_obj_remove_local_style_prop(player_menu, LV_STYLE_BG_IMAGE_OPA, 0);
			lv_obj_set_flex_align(player_menu, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
			lv_obj_set_style_pad_ver(player_menu, menu_pad_ver, 0);
			lv_obj_set_style_pad_gap(player_menu, menu_gap, 0);
		}
		// The picture at full width comes back, and the note with it when there
		// is no picture. studio_up is already down, so cover_show() agrees.
		cover_show(current_cover.pixels != NULL);
		if (format_label && song_side_obj) {
			lv_obj_set_parent(format_label, song_side_obj);
			lv_obj_set_style_text_align(format_label, LV_TEXT_ALIGN_RIGHT, 0);
		}
		// The marks go back to the corner of the artwork they share with every
		// other arrangement.
		lv_obj_t *const marks[] = {live_badge, qobuz_badge, tidal_badge, podcast_badge};
		for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
			if (marks[i]) {
				lv_obj_set_parent(marks[i], cover_panel);
				lv_obj_align(marks[i], LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
			}
		}
		set_over_cover(current_cover.pixels != NULL);
	}

	if (more_btn_obj && controls_row) {
		lv_obj_set_parent(more_btn_obj, controls_row);
		lv_obj_set_ignore_layout(more_btn_obj, true);
		lv_obj_align(more_btn_obj, LV_ALIGN_RIGHT_MID, 0, 0);
	}
	if (fav_btn_obj) {
		// Laid out by its row again: the next step decides which row that is.
		lv_obj_set_ignore_layout(fav_btn_obj, false);
	}
}

static void studio_put(void) {
	if (!studio_box) {
		return;
	}

	if (song_title_label) {
		lv_obj_set_parent(song_title_label, studio_text_col);
		lv_obj_move_to_index(song_title_label, 0);
		lv_obj_set_width(song_title_label, lv_pct(100));
		lv_obj_set_style_max_width(song_title_label, LV_COORD_MAX, 0);
	}
	if (song_artist_label) {
		lv_obj_set_parent(song_artist_label, studio_text_col);
		lv_obj_move_to_index(song_artist_label, 1);
		lv_obj_set_width(song_artist_label, lv_pct(100));
		lv_obj_set_style_max_width(song_artist_label, LV_COORD_MAX, 0);
	}
	lv_obj_set_hidden(song_text_obj, true);
	if (song_side_obj) {
		lv_obj_set_hidden(song_side_obj, true);
	}

	// The line under the sleeve is the same label the standard arrangement
	// keeps beside the artist -- it already knows how to say "16/44.1 FLAC",
	// "320 kbps MP3" and "DSD256", a station included. Moved, not copied.
	if (format_label) {
		lv_obj_set_parent(format_label, studio_quality);
		lv_obj_set_hidden(format_label, false);
		lv_obj_set_width(format_label, LV_SIZE_CONTENT);
		lv_obj_set_style_text_align(format_label, LV_TEXT_ALIGN_LEFT, 0);
	}

	// The two buttons change places: the ellipsis belongs beside the title it
	// is about, and the star takes the corner of the transport row it left.
	if (more_btn_obj && studio_head) {
		// Under the names there is no room beside them: the corner, then
		// (studio_place()).
		lv_obj_set_parent(more_btn_obj, studio_box);
		lv_obj_set_ignore_layout(more_btn_obj, true);
		lv_obj_align(more_btn_obj, LV_ALIGN_RIGHT_MID, 0, 0);
	}
	if (fav_btn_obj && controls_row) {
		lv_obj_set_parent(fav_btn_obj, controls_row);
		lv_obj_set_ignore_layout(fav_btn_obj, true);
		lv_obj_align(fav_btn_obj, LV_ALIGN_RIGHT_MID, 0, 0);
	}

	// Onto the panel, so they draw over the sleeve rather than under it, and
	// below the ellipsis. studio_place() settles where.
	studio_badges_move(studio_box, 0);

	// The blurred sleeve is the whole background here, so everything that would
	// otherwise cover it gets out of the way: the two panels' own fills, the
	// picture at full width, and the note that stands in for it.
	studio_up = true;
	lv_obj_set_style_bg_opa(cover_panel, LV_OPA_TRANSP, 0);
	// The panel with the sleeve reaches down over the top of the controls
	// block, which in this arrangement holds its rows at the bottom. Grown
	// rather than left to overflow: a band of the screen redrawn below the
	// panel's own area would skip it and cut the sleeve off.
	lv_obj_set_height(cover_panel, studio_box_h);
	if (player_menu) {
		lv_obj_set_flex_align(player_menu, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_ver(player_menu, PLAYER_MENU_PAD_VER, 0);
		lv_obj_set_style_pad_gap(player_menu, menu_gap, 0);
		lv_obj_set_style_bg_opa(player_menu, LV_OPA_TRANSP, 0);
		// Its own blurred copy too: it is the same picture at a different crop,
		// and two of them meeting at the controls is a seam across the screen.
		lv_obj_set_style_bg_image_opa(player_menu, LV_OPA_TRANSP, 0);
	}
	cover_show(current_cover.pixels != NULL);

	lv_obj_set_hidden(studio_box, false);
	lv_obj_move_foreground(studio_box);
	if (studio_bg) {
		lv_obj_move_background(studio_bg);
	}
	studio_place();
	studio_refresh_cover();
}

// Moves the pieces between the two arrangements.
//
// Reparenting and not rebuilding: the title label carries its scrolling, the
// star carries what it does when pressed, and copying either of them would be
// copying behaviour.
static void apply_layout(void) {
	if (!studio_box || !song_text_obj) {
		return;
	}

	// Always first: the standard arrangement knows nothing about the other, so
	// it has to find the ellipsis and the star where it left them.
	studio_take_back();

	if (song_title_label) {
		lv_obj_set_parent(song_title_label, song_text_obj);
		lv_obj_move_to_index(song_title_label, 0);
		lv_obj_set_width(song_title_label, lv_pct(100));
		lv_obj_set_style_max_width(song_title_label, LV_COORD_MAX, 0);
	}
	if (song_artist_label) {
		lv_obj_set_parent(song_artist_label, song_text_obj);
		lv_obj_move_to_index(song_artist_label, 1);
		lv_obj_set_width(song_artist_label, lv_pct(100));
		lv_obj_set_style_max_width(song_artist_label, LV_COORD_MAX, 0);
	}
	lv_obj_set_hidden(song_text_obj, false);

	if (fav_btn_obj && song_side_obj) {
		lv_obj_set_parent(fav_btn_obj, song_side_obj);
		lv_obj_move_to_index(fav_btn_obj, 0);
	}
	if (format_label) {
		lv_obj_set_hidden(format_label, false);
	}
	if (song_side_obj) {
		lv_obj_set_hidden(song_side_obj, false);
	}

	if (fav_btn_obj) {
		lv_obj_set_size(fav_btn_obj, FAV_BTN_W, FAV_BTN_H);
	}

	if (layout_studio_now) {
		studio_put();
	} else {
		lyrics_layout(); // studio_put() places the page itself
	}
	align_title_with_star(); // the title may have just left its row, or come back to it

	paint_tint();
	bar_over_player_update(); // Waveform's bar blurs nothing of its own
}

// Decides which arrangement the thing now playing gets, and moves the pieces
// only if the answer changed.
//
// Called from every now-playing refresh and from the live-mode watch in the
// poll, which is what makes the arrangement follow the source instead of being
// settled once at startup. It has to run on the way out of a stream as well as
// on the way in, or the ordinary progress bar is left behind on top of the
// waveform: the bar's parent, size and transparency are decided here and
// nowhere else.
static void update_layout(const device_state_t *state) {
	bool local = playing_local_file(state);
	bool lyrics = lyrics_wanted && local;
	// The waveform is drawn from the file, which a phone's song has not got.
	bool studio = layout_choice == PLAYER_LAYOUT_PULSE && local && !bt_song();

	if (studio == layout_studio_now && lyrics == lyrics_allowed) {
		return;
	}
	layout_studio_now = studio;
	lyrics_allowed = lyrics;
	// Up only with words for this very file; while they are still being read,
	// as they were, so a track change does not take the page down and up again.
	bool same_file = strcmp(state->current_file, lyrics_path) == 0;
	if (!lyrics) {
		lyrics_now = false;
	} else if (same_file && lyrics_loaded) {
		lyrics_now = true; // R1 fork: up with or without words
	}
	apply_layout();
	lyrics_request(state);

	// The blurred copy is made at the shape of whatever shows it, so moving in
	// or out of Waveform means the one on hand is the wrong shape and the picture
	// is asked for again. Only on a change of arrangement, which is a setting
	// the user has just touched.
	if (studio != backdrop_is_studio && cover_shown_path[0]) {
		reload_cover(cover_shown_path);
	}
	envelope_want(studio ? state->current_file : NULL);
	pulse_sync();
}

// The next track's cover, made and kept in the cache while this one plays, so
// that skipping to it, or reaching it, finds it ready instead of decoding it
// then. Only with the screen on: with it off nobody sees the cover arrive, and
// the decode would be battery spent on a guess.
static void prefetch_next_cover(void) {
	if (!power_screen_is_on() || live_mode || bt_song()) {
		return;
	}
	char next[512];
	if (!playlist_peek_auto(next, sizeof(next)) || strcmp(next, cover_shown_path) == 0) {
		return;
	}
	coverloader_prefetch_player(next, cover_box_w, cover_box_h);
}

// Throws away what is on screen and asks for the artwork of `filepath`. The
// half of refresh_cover() that runs once it is known that the picture really is
// changing.
static void held_backdrop_drop(void) {
	if (!held_backdrop.pixels) {
		return;
	}
	if (studio_bg && lv_image_get_src(studio_bg) == &held_backdrop.dsc) {
		lv_image_set_src(studio_bg, NULL);
		lv_obj_set_hidden(studio_bg, true);
	}
	cover_free(&held_backdrop);
}

static void reload_cover(const char *filepath) {
	if (cover_release_cb) {
		cover_release_cb();
	}

	// Detach the old pixels before freeing them, so nothing can draw from a
	// buffer that's already gone. The placeholder covers the gap while the
	// worker decodes.
	lv_image_set_src(cover_img, NULL);
	lv_obj_set_style_bg_image_src(player_menu, NULL, 0);
	// The blur of the picture going away goes with it, from behind the words
	// too: until the new one is made they are on a plain dark page.
	lyrics_bg_forget();
	if (layout_studio_now && studio_bg) {
		lv_image_set_src(studio_bg, NULL); // Waveform's points at the backdrop freed below
	}
	cover_free(&current_cover);
	current_cover_generation++;
	// With the waveform the page behind stays as it is until the new song's is
	// ready: the shape is still moving over it.
	bool hold = layout_studio_now && backdrop_is_studio && studio_bg && filepath && filepath[0] &&
				(current_backdrop.pixels || held_backdrop.pixels);
	if (hold && current_backdrop.pixels) {
		cover_image_t old = held_backdrop;
		held_backdrop = current_backdrop;
		held_backdrop.dsc.data = held_backdrop.pixels;
		memset(&current_backdrop, 0, sizeof(current_backdrop));
		cover_free(&old);
	}
	if (hold) {
		lv_image_set_src(studio_bg, &held_backdrop.dsc);
		lv_obj_set_hidden(studio_bg, false);
	} else {
		held_backdrop_drop();
	}
	cover_free(&current_backdrop);
	bar_over_player_update();

	cover_show(false);
	// The waveform's background points at one of those, so it is told in the same
	// breath.
	if (layout_studio_now) {
		studio_refresh_cover();
	}

	// Backdrop gone: the chrome goes back to following the theme.
	if (!hold) {
		set_over_cover(false);
		album_tone = 0;
		paint_tint();
	}

	lv_obj_invalidate(cover_panel);
	lv_obj_invalidate(player_menu);

	if (filepath && filepath[0]) {
		backdrop_is_studio = layout_studio_now;
		cover_set_backdrop_upright(backdrop_is_studio);

		coverloader_request_player(filepath, cover_box_w, cover_box_h, backdrop_w,
								   backdrop_is_studio ? backdrop_studio_h : backdrop_h);
		cover_request_outstanding = true;

		// The collector rides on the progress timer too; make sure it is
		// ticking even when nothing is playing (paused player, theme change).
		lv_timer_resume(progress_slider_timer);
		cover_poll_start();
	} else {
		cover_request_outstanding = false;
	}
}

// A track change.
//
// The next track of a record carries the record's cover, and so does the next
// file in a folder that keeps its picture beside the music. Decoding it again
// is a second of this processor's time for a picture that does not change, and
// the cover blinking out to the placeholder and back is the part the user sees.
//
// So nothing is thrown away yet: the loader is asked what the new track's
// artwork is -- which it answers by reading the picture, not by decoding it --
// and only an answer that differs from what is on screen costs anything. When
// it does differ the old cover stays up for the one poll that takes, which
// still reads better than a placeholder in the gap.
static void refresh_cover(const char *filepath) {
	if (!cover_img)
		return;

	snprintf(cover_shown_path, sizeof(cover_shown_path), "%s", filepath ? filepath : "");

	if (cover_shown_id != 0 && current_cover.pixels && filepath && filepath[0]) {
		cover_id_state = COVER_ID_NEW_TRACK;
		coverloader_request_player_id(filepath);
		lv_timer_resume(progress_slider_timer);
		cover_poll_start();
		return;
	}

	cover_id_state = COVER_ID_IDLE;
	cover_incoming_id = 0;
	reload_cover(filepath);
}

// The answer to whichever question was asked, picked up on the progress poll.
static void apply_cover_id_result(void) {
	if (cover_id_state == COVER_ID_IDLE) {
		return;
	}
	uint64_t id = 0;
	bool finished = false;
	coverloader_take_player_id(&id, &finished);
	if (!finished) {
		return;
	}

	if (cover_id_state == COVER_ID_MEASURE) {
		cover_id_state = COVER_ID_IDLE;
		cover_shown_id = id;
		return;
	}

	cover_id_state = COVER_ID_IDLE;

	// The same picture: the cover, the backdrop, the sleeve colour and the
	// chrome all stay exactly as they are. This is the whole point.
	if (id != 0 && id == cover_shown_id) {
		return;
	}

	// Different, and its id is already known: the decode does not have to be
	// asked what it produced.
	cover_incoming_id = id;
	reload_cover(cover_shown_path);
}

// Picks up the worker's finished artwork, if any. Runs on the UI thread from
// the progress timer, so touching widgets here is allowed.
static void apply_cover_result(void) {
	if (!cover_request_outstanding) {
		return;
	}

	cover_image_t new_cover, new_backdrop;
	bool finished = false;
	bool has_cover = coverloader_take_player(&new_cover, &new_backdrop, &finished);

	if (!finished) {
		return; // still decoding; the placeholder stays up
	}
	cover_request_outstanding = false;

	if (has_cover) {
		// What is now on screen, so the next track can be asked whether its
		// artwork is this same picture. Usually known already; when it is not
		// -- the first cover after the player opens, a station's icon -- the
		// loader is asked, because working the id out reads the file and this
		// is the interface thread.
		cover_shown_id = cover_incoming_id;
		if (cover_shown_id == 0 && cover_shown_path[0]) {
			cover_id_state = COVER_ID_MEASURE;
			coverloader_request_player_id(cover_shown_path);
			cover_poll_start();
		}

		current_cover = new_cover;
		current_cover.dsc.data = current_cover.pixels; // struct moved, buffer didn't
		current_cover_generation++;

		lv_image_set_src(cover_img, &current_cover.dsc);
		lv_obj_set_size(cover_img, current_cover.dsc.header.w, current_cover.dsc.header.h);
		lv_obj_center(cover_img);

		cover_show(true);

		if (new_backdrop.pixels) {
			current_backdrop = new_backdrop;
			current_backdrop.dsc.data = current_backdrop.pixels;
			lv_obj_set_style_bg_image_src(player_menu, &current_backdrop.dsc, 0);
			backdrop_hardest = cover_backdrop_hardest(&current_backdrop.dsc, NULL);
		} else {
			backdrop_hardest = theme()->panel;
		}

		// The backdrop is up: the chrome takes its colours from it.
		set_over_cover(true);

		// And the sleeve's own colour, which is what the alternative layout is
		// drawn in: the one an album's page is painted in (cover_page_tone),
		// so the record looks the same colour on both. Kept with the picture by
		// the loader, so a cover seen before is not worked out again, and taken
		// to full strength here for marks drawn over a dark backdrop.
		uint32_t tone = 0;
		int luma = 0;
		bool light = false;
		if (current_cover.has_tone) {
			tone = current_cover.tone;
		} else if (!cover_page_tone(&current_cover, COVER_PAGE_LIGHT_FROM, &tone, &luma, &light)) {
			tone = 0;
		}
		album_tone = tone ? cover_tone_stretched(tone) : 0;
		paint_tint();

		// The words' background, ready before they are pulled in.
		lyrics_bg_prepare();

		lv_obj_invalidate(cover_panel);
		lv_obj_invalidate(player_menu);
	}
	if (!has_cover) {
		cover_shown_id = 0; // nothing to compare the next track against
		lyrics_bg_forget(); // no picture, nothing to blur
		if (held_backdrop.pixels) {
			// The last song's page was waiting for one that is not coming.
			held_backdrop_drop();
			set_over_cover(false);
			album_tone = 0;
			paint_tint();
		}
	}
	bar_over_player_update();
	if (lyrics_progress > 0) {
		lyrics_look(true); // Waveform's backdrop has arrived, or there is none
	}
	cover_incoming_id = 0;

	// With the waveform the blurred copy goes across the whole screen: told here,
	// where it lands, rather than asked on a timer.
	if (layout_studio_now) {
		studio_refresh_cover();
	}
	if (current_backdrop.pixels) {
		held_backdrop_drop();
	}
	// No artwork: the placeholder is already showing.

	prefetch_next_cover();
}

// Collects whatever the loader has answered, quickly, for as long as anything
// is outstanding; then the timer stops until the next question.
static void cover_poll_cb(lv_timer_t *timer) {
	apply_cover_id_result();
	apply_cover_result();
	if (!cover_request_outstanding && cover_id_state == COVER_ID_IDLE) {
		lv_timer_pause(timer);
	}
}

static void cover_poll_start(void) {
	if (!cover_poll_timer) {
		cover_poll_timer = lv_timer_create(cover_poll_cb, COVER_POLL_MS, NULL);
	}
	lv_timer_resume(cover_poll_timer);
}

// The artwork the player has already decoded for the loaded track, lent to
// anything else that wants to draw it (the screensaver). NULL while a track
// has no cover or its decode is still in flight -- never a stale pointer:
// refresh_cover() zeroes both before the buffers are freed.
const lv_image_dsc_t *player_cover_image(void) { return current_cover.pixels ? &current_cover.dsc : NULL; }

const lv_image_dsc_t *player_backdrop_image(void) {
	return current_backdrop.pixels ? &current_backdrop.dsc : NULL;
}

static void update_repeat_button(void);

// Repaints the bits that are coloured by hand, and rebuilds the blurred
// artwork behind the controls -- it is dimmed towards the page background, so
// it has to be regenerated when that background changes.
static bool theme_seen; // the side below is known

static void player_refresh_theme(void) {
	if (!cover_panel)
		return;

	if (studio_box) {
		lv_obj_set_style_bg_color(studio_box, theme()->screen_bg, 0);
	}

	lv_obj_set_style_bg_color(cover_panel, theme()->cover_bg, 0);
	lv_obj_set_style_image_recolor(cover_placeholder_icon, theme()->text_secondary, 0);
	// R1 fork 1.5.5-beta1: the backdrop follows the theme -- washed towards
	// white in a light one, darkened in a dark one.
	static bool light_side;
	bool light = !theme()->dark;
	bool side_changed = !theme_seen || light != light_side;
	theme_seen = true;
	light_side = light;
	cover_set_backdrop_light(light);

	// Between light and dark the blurred copies on hand are in the wrong shade
	// for the type that goes on them, and asking whether the picture is still
	// the same one -- which is all refresh_cover() does -- says yes and leaves
	// them up: white words on a page washed for dark ones (R1 fork 1.5.7). So
	// they go at once, and the same artwork is asked for again.
	if (side_changed && cover_shown_path[0] && (current_cover.pixels || cover_request_outstanding)) {
		cover_id_state = COVER_ID_IDLE;
		cover_incoming_id = 0;
		backdrop_is_studio = false; // nothing is held over: it is the old shade
		reload_cover(cover_shown_path);
	}
	paint_tint();

	if (lyrics_pane) {
		lyrics_look(lyrics_look_on); // the words in the new theme's colours
		if (lyrics_shown()->synced) {
			uint32_t lines = lv_obj_get_child_count(lyrics_view);
			for (uint32_t i = 0; i < lines; i++) {
				if ((int)i != lyrics_lit) {
					lv_obj_set_style_text_opa(lv_obj_get_child(lyrics_view, (int32_t)i), LYRICS_DIM_OPA, 0);
				}
			}
		}
	}
	bar_over_player_update();
}

static void update_qobuz_badge(void);

// Refreshes the now-playing info (title + artist) from the current
// device state and resets the per-track length cache. Used both when the user
// picks a file and when playback auto-advances to a new track.
static void refresh_now_playing(void) {
	current_total_length = 0; // unknown until the playback thread reports it

	// The library lists carry an accent mark on the playing track (and on the
	// album and artist it belongs to). This is the one place every track
	// change goes through, so it is where they are told.
	medialist_notify_now_playing();
	browser_notify_now_playing();
	trackmenu_notify_now_playing();

	// Wind the progress display back to the start straight away, so the bar
	// never sits at the previous track's position while the new one loads.
	lv_slider_set_value(progress_slider, 0, LV_ANIM_OFF);
	set_progress_label(0, 0);

	device_state_t state;
	now_state_get(&state);

	apply_bt_song(false);
	apply_live_mode(state.live);
	apply_connecting();
	// Before anything is drawn: which arrangement this source gets decides
	// where the title goes and what colour everything is.
	update_layout(&state);
	// Decided from the path every time, as for books: a flag raised at start
	// would have to be cleared on every route by which the track can change,
	// and the first one forgotten leaves the player dressed as a podcast over
	// a song.
	apply_audiobook_mode(!state.live && !bt_song() && audiobook_is_playing(),
						 !state.live && podcastcache_is_episode(state.current_file));
	apply_bt_song(true);

	if (state.live) {
		// The station on top, what it says is on air underneath -- the same
		// two lines as a track, carrying the two things a radio knows.
		scrolltext_set(song_title_label, state.metadata.title);
		scrolltext_set(song_artist_label, state.metadata.artist);
		update_fav_button();
		update_format_label(&state);

		// The artwork is the station's own icon, downloaded when it started.
		// An empty path simply leaves the radio placeholder up.
		refresh_cover(state.live_cover);
		return;
	}

	const char *file = state.current_file;
	const char *slash = strrchr(file, '/');
	scrolltext_set(song_title_label, state.metadata.title[0] ? state.metadata.title : (slash ? slash + 1 : file));

	// Whose name goes under the title: see metadata_shown_artist().
	const char *artist = metadata_shown_artist(&state.metadata);
	scrolltext_set(song_artist_label, artist);

	update_fav_button();
	update_format_label(&state);
	update_qobuz_badge();

	lyrics_request(&state);

	// The phone does not send its cover: the plain note.
	refresh_cover(bt_song() ? "" : file);
	if (layout_studio_now) {
		envelope_want(file);
	}
}

// The parts of the now-playing display a live stream changes while it runs:
// the station name (the stream's own name arrives with the connection), what
// is on air (an ICY title, every few minutes), the bitrate, and the artwork
// once the icon has been downloaded. Deliberately not a full
// refresh_now_playing(): that throws the decoded cover away and asks for it
// again, which for a station whose icon has not changed is work for nothing.
static void refresh_live_texts(const device_state_t *state) {
	scrolltext_set(song_title_label, state->metadata.title);
	scrolltext_set(song_artist_label, state->metadata.artist);
	update_fav_button();
	update_format_label(state);

	if (strcmp(cover_shown_path, state->live_cover) != 0) {
		refresh_cover(state->live_cover);
	}
}

// The mirror of the Qobuz favourites has arrived, so the star may need to
// change face. It comes from the qobuzsync worker, hence the bounce onto the
// UI thread.
static void update_fav_button(void);

static void fav_refresh_async(void *user) {
	(void)user;
	update_fav_button();
}

static void qobuz_favorites_changed(void) { gui_post(fav_refresh_async, NULL); }
static void tidal_favorites_changed(void) { gui_post(fav_refresh_async, NULL); }

// The Qobuz id of the loaded track, 0 when what is playing does not come from
// Qobuz. This is the question that splits the star and "add to playlist" in
// two: a user's own file is written to the local database, a Qobuz track to
// the account.
static long current_qobuz_track(void) {
	device_state_t state;
	now_state_get(&state);
	return state.current_file[0] ? qobuzcache_track_id(state.current_file) : 0;
}

// The podcast the playing episode belongs to, plus what following it needs:
// title, author and cover. All from the sidecar written when the episode was
// downloaded -- no network, which listening to an already cached episode may
// well not have.
static bool podcast_current_feed(long long *id_out, podcast_feed_t *feed_out) {
	device_state_t state;
	now_state_get(&state);
	if (state.live || !state.current_file[0]) {
		return false;
	}
	long long id = 0;
	if (!podcastcache_feed_id(state.current_file, &id) || id <= 0) {
		return false;
	}
	if (id_out) {
		*id_out = id;
	}
	if (feed_out) {
		memset(feed_out, 0, sizeof(*feed_out));
		feed_out->id = id;
		// The podcast name is also the episode's album tag: see
		// podcastcache_write_sidecars(), which writes it to both places on
		// purpose.
		snprintf(feed_out->title, sizeof(feed_out->title), "%.*s", (int)sizeof(feed_out->title) - 1,
				 state.metadata.album);
		podcastcache_tag(state.current_file, "feed_author", feed_out->author, sizeof(feed_out->author));
		podcastcache_tag(state.current_file, "feed_image", feed_out->image, sizeof(feed_out->image));
	}
	return true;
}

static bool current_podcast_episode(void) {
	device_state_t state;
	now_state_get(&state);
	return state.current_file[0] && podcastcache_is_episode(state.current_file);
}

// The playing episode's podcast, for callers outside the player (the control
// centre): the same lookup the player uses for its own star, exposed so both
// stars say the same thing.
bool player_current_podcast_feed(long long *id_out, podcast_feed_t *feed_out) {
	return podcast_current_feed(id_out, feed_out);
}

// The same for Tidal. Two separate questions rather than one returning "which
// service": the two caches live in different directories, so a path can answer
// yes to at most one, which makes it impossible by construction for the player
// to believe a track comes from both.
static long current_tidal_track(void) {
	device_state_t state;
	now_state_get(&state);
	return state.current_file[0] ? tidalcache_track_id(state.current_file) : 0;
}

// The Qobuz mark, top right, when what is playing comes from there. Same place
// and same purpose as the live badge for radio: say where the music comes from
// without taking space from anything else.
//
// The question is the star's own -- is the file in the Qobuz cache? -- so
// there is no extra state to keep in step.
static void update_qobuz_badge(void) {
	// The marks share one corner and can never appear together: a track comes
	// from one service only. So which one shows is decided here, rather than
	// leaving each badge to hide itself -- which is how they would eventually
	// have overlapped.
	bool from_qobuz = !live_mode && current_qobuz_track() != 0;
	bool from_tidal = !live_mode && !from_qobuz && current_tidal_track() != 0;
	bool from_podcast = !live_mode && !from_qobuz && !from_tidal && current_podcast_episode();

	if (qobuz_badge) {
		if (from_qobuz) {
			lv_obj_set_hidden(qobuz_badge, false);
			lv_obj_move_foreground(qobuz_badge);
		} else {
			lv_obj_set_hidden(qobuz_badge, true);
		}
	}
	if (tidal_badge) {
		if (from_tidal) {
			lv_obj_set_hidden(tidal_badge, false);
			lv_obj_move_foreground(tidal_badge);
		} else {
			lv_obj_set_hidden(tidal_badge, true);
		}
	}
	if (podcast_badge) {
		if (from_podcast) {
			lv_obj_set_hidden(podcast_badge, false);
			lv_obj_move_foreground(podcast_badge);
		} else {
			lv_obj_set_hidden(podcast_badge, true);
		}
	}
}

// Repaints the star from the database: filled yellow when the loaded track
// is a favourite, quiet outline otherwise.
static void update_fav_button(void) {
	if (!fav_btn_icon) {
		return;
	}

	// A station is starred in the radio favourites, not the music library:
	// there is no file to put in the database, and the list the star feeds is
	// the one on the Radio page.
	radio_station_t station;
	bool starred = false;
	long qobuz_id = 0;
	long tidal_id = 0;
	long long feed_id = 0;
	if (radio_current_station(&station)) {
		starred = radio_fav_contains(station.uuid);
	} else if (podcast_current_feed(&feed_id, NULL)) {
		// On a podcast the star does not mark a liked track: it follows the
		// podcast, so it turns up in the followed list without searching. The
		// list is on the card, so the answer is immediate and nothing has to
		// be asked of the network.
		starred = podcastsubs_is_followed(feed_id);
	} else if ((qobuz_id = current_qobuz_track()) > 0) {
		// A Qobuz track: the star reports what is on the account, not what is
		// in the local database. Until the mirror arrives it is drawn empty
		// and asked for -- one request per session, not one per song.
		starred = qobuzsync_is_favorite(qobuz_id);
		qobuzsync_favorites_refresh(qobuz_favorites_changed);
	} else if ((tidal_id = current_tidal_track()) > 0) {
		starred = tidalsync_is_favorite(tidal_id);
		tidalsync_favorites_refresh(tidal_favorites_changed);
	} else {
		// device_state, not audio_get_current_file(): the star is drawn from
		// one source and toggled from another, and when the two disagreed the
		// star never filled in -- the tap wrote the right track to the
		// database while the drawing looked up a different one.
		device_state_t state;
		now_state_get(&state);
		starred = state.current_file[0] && library_fav_contains(state.current_file);
	}

	// The star's colour is decided here and nowhere else. This function runs
	// last on every track change, so anything that tints the star elsewhere is
	// overwritten.
	//
	// An empty star is drawn in the disc's own ink so that it reads on it; a
	// filled one keeps the yellow, which is the same on every page of the
	// player and is what says "favourite" rather than "here is the album's
	// colour again".
	if (starred) {
		lv_image_set_src(fav_btn_icon, &icon_star_filled);
		// Adwaita yellow, deeper on a light page.
		lv_obj_set_style_image_recolor(fav_btn_icon,
									   theme_readable(lv_color_make(246, 211, 45), chrome_page(), THEME_READ_ICON), 0);
	} else {
		lv_image_set_src(fav_btn_icon, &icon_star);
		lv_obj_set_style_image_recolor(fav_btn_icon, chrome_quiet(), 0);
	}
	lv_obj_set_style_image_recolor_opa(fav_btn_icon, LV_OPA_COVER, 0);
}

// The outcome of a Qobuz star, from the qobuzsync worker. Success says
// nothing -- the filled star already did; failure has to be said, because the
// star had filled in optimistically and is about to empty again.
static char fav_error[192];

static void fav_error_async(void *user) {
	(void)user;
	if (fav_error[0]) {
		gui_notify_popup(fav_error);
	}
	update_fav_button();
}

static void qobuz_fav_done(bool ok, const char *error, void *user) {
	(void)user;
	snprintf(fav_error, sizeof(fav_error), "%s", ok ? "" : (error && error[0] ? error : tr("qobuz_favourites_failed")));
	gui_post(fav_error_async, NULL);
}

static void tidal_fav_done(bool ok, const char *error, void *user) {
	(void)user;
	snprintf(fav_error, sizeof(fav_error), "%s", ok ? "" : (error && error[0] ? error : tr("tidal_favourites_failed")));
	gui_post(fav_error_async, NULL);
}

static void fav_btn_event_cb(lv_event_t *e) {
	(void)e;

	radio_station_t station;
	if (radio_current_station(&station)) {
		if (radio_fav_contains(station.uuid)) {
			radio_fav_remove(station.uuid);
		} else {
			radio_fav_add(&station);
		}
		update_fav_button();
		return;
	}

	// A podcast: the star follows or unfollows it. Written to the card at
	// once, so switching the player off a moment later does not lose it.
	long long feed_id = 0;
	podcast_feed_t feed;
	if (podcast_current_feed(&feed_id, &feed)) {
		if (podcastsubs_is_followed(feed_id)) {
			podcastsubs_unfollow(feed_id);
		} else {
			podcastsubs_follow(&feed);
		}
		update_fav_button();
		return;
	}

	device_state_t state;
	now_state_get(&state);
	if (!state.current_file[0]) {
		return;
	}

	// A Qobuz track goes into the account's favourites. Saving it in the local
	// database would mean keeping the path of a cache file that will be gone
	// twenty tracks from now, and invisible from any other device.
	long qobuz_id = qobuzcache_track_id(state.current_file);
	if (qobuz_id > 0) {
		bool want = !qobuzsync_is_favorite(qobuz_id);
		qobuzsync_favorite_toggle(qobuz_id, want, qobuz_fav_done, NULL);
		update_fav_button(); // the mirror has already flipped: shows at once
		return;
	}

	long tidal_id = tidalcache_track_id(state.current_file);
	if (tidal_id > 0) {
		bool want = !tidalsync_is_favorite(tidal_id);
		tidalsync_favorite_toggle(tidal_id, want, tidal_fav_done, NULL);
		update_fav_button();
		return;
	}

	const char *title = state.metadata.title[0] ? state.metadata.title : strrchr(state.current_file, '/') + 1;
	// No notification popup: the star filling in is the whole feedback.
	library_fav_toggle(state.current_file, title, state.metadata.artist);
	update_fav_button();
}

// The format line, the way the stock player writes it: "16/44.1 FLAC".
static void update_format_label(const device_state_t *state) {
	// The mark beside it in Waveform, which is the same question asked of the
	// stream rather than of the library. Here because this is where the format
	// line is worked out, and the two say one thing between them.
	if (layout_studio_now && studio_quality_icon) {
		const lv_image_dsc_t *mark = studio_quality_mark(state);
		if (mark) {
			lv_image_set_src(studio_quality_icon, mark);
			lv_obj_set_hidden(studio_quality_icon, false);
		} else {
			lv_obj_set_hidden(studio_quality_icon, true);
		}
	}

	if (!format_label) {
		return;
	}

	if (state->live) {
		// A lossy station is quoted by its bitrate, a lossless one by depth and
		// rate like a track from the card ("16/44.1 FLAC"). The codec is the
		// decoder's, not the directory's claim. Nothing at all until the first
		// frame has been decoded.
		radio_now_t now;
		radio_get_now(&now);
		if (now.bits > 0 && now.sample_rate > 0 && now.codec[0]) {
			lv_label_set_text_fmt(format_label, "%d/%g %s", now.bits, now.sample_rate / 1000.0, now.codec);
		} else if (now.bitrate > 0) {
			lv_label_set_text_fmt(format_label, "%d kbps %s", now.bitrate, now.codec[0] ? now.codec : "MP3");
		} else if (now.codec[0]) {
			lv_label_set_text(format_label, now.codec);
		} else {
			lv_label_set_text(format_label, "");
		}
		return;
	}

	if (bt_song()) {
		btreceiver_state_t rx;
		btreceiver_get_state(&rx);
		if (rx.codec[0] && rx.sample_rate > 0) {
			lv_label_set_text_fmt(format_label, "%s %g kHz", rx.codec, rx.sample_rate / 1000.0);
		} else {
			lv_label_set_text(format_label, rx.codec);
		}
		return;
	}

	if (state->stream_sample_rate <= 0 || !state->current_file[0]) {
		lv_label_set_text(format_label, "");
		return;
	}

	// Nothing on a podcast. "16/44.1 MP3" is true and useless: an episode is
	// not chosen for its audio quality, there is no better version to buy, and
	// the number takes the line under the title without saying anything worth
	// knowing.
	if (podcastcache_is_episode(state->current_file)) {
		lv_label_set_text(format_label, "");
		return;
	}

	const char *dot = strrchr(state->current_file, '.');
	char kind[8] = "";
	if (dot) {
		size_t k = 0;
		for (const char *c = dot + 1; *c && k < sizeof(kind) - 1; c++) {
			kind[k++] = (char)((*c >= 'a' && *c <= 'z') ? *c - 32 : *c);
		}
		kind[k] = '\0';
	}

	// A DSD track says what it is rather than what carries it: "24/176.4 DSF"
	// is true of a DSD64 file and of a DSD256 one, and tells the listener
	// nothing. How it gets there is not said: DoP is the only way it does.
	int dsd = audio_get_dsd_multiple();
	if (dsd > 0) {
		lv_label_set_text_fmt(format_label, "DSD%d", dsd);
		return;
	}

	// The codec name comes from the decoder, not the extension: an .m4a holds
	// either AAC or ALAC, and those read as two different things under a
	// cover. When the decoder has no name to give -- the libsndfile formats --
	// the extension still serves.
	char codec[16] = "";
	audio_get_stream_codec(codec, sizeof(codec));
	const char *name = codec[0] ? codec : kind;

	// A lossy format has no bit depth of its own: "16/44.1 MP3" describes the
	// PCM leaving the decoder, not the file, and is equally true of a 96 kbps
	// MP3 and a 320 kbps one. What an MP3, an AAC or an Opus is -- exactly as
	// for a radio station -- is its bitrate.
	if (audio_stream_is_lossy()) {
		// The nominal figure first, the one written in the file. It is the
		// only one showable on a Qobuz or Tidal track: the cache file is still
		// growing while it plays, so the bytes-over-seconds average climbed on
		// screen until the download finished and it settled.
		int kbps = audio_get_stream_bitrate_kbps();

		// When the file does not declare one (a variable-bitrate MP3, a silent
		// AAC) the real average stands in -- but only once the download has
		// finished, for the reason just given.
		struct stat st;
		if (kbps <= 0 && !qobuzcache_owns(state->current_file) && !tidalcache_owns(state->current_file) &&
			state->progress_total_secs > 0.5 && stat(state->current_file, &st) == 0 && st.st_size > 0) {
			kbps = (int)((double)st.st_size * 8.0 / state->progress_total_secs / 1000.0 + 0.5);
		}

		if (kbps > 0) {
			lv_label_set_text_fmt(format_label, "%d kbps %s", kbps, name);
			return;
		}
		// Neither one: the format name alone beats quoting a bit depth the
		// file does not have.
		lv_label_set_text(format_label, name);
		return;
	}

	int bits = audio_get_stream_bits();
	lv_label_set_text_fmt(format_label, "%d/%g %s", bits > 0 ? bits : 16, state->stream_sample_rate / 1000.0, name);
}

// The speed setting of what is playing: an episode has its own, apart from the
// books'.
static bool speed_is_podcast(void) { return podcast_mode && !audiobook_mode; }

static int speed_current_permille(void) {
	return speed_is_podcast() ? podcast_speed_permille() : audiobook_speed_permille();
}

// The gauge wears the accent colour whenever the book or episode is not at
// normal speed, the way the repeat glyph it stands in for marks a mode that is
// on.
static void update_speed_button(void) {
	if (!speed_btn_icon) {
		return;
	}
	bool normal = speed_current_permille() == AUDIOBOOK_SPEED_NORMAL;
	lv_obj_set_style_image_recolor(speed_btn_icon, normal ? chrome_quiet() : chrome_accent(), 0);
	lv_obj_set_style_image_recolor_opa(speed_btn_icon, LV_OPA_COVER, 0);
}

static void speed_pick(void *user) {
	int permille = (int)(intptr_t)user;
	if (speed_is_podcast()) {
		podcast_set_speed_permille(permille);
		permille = podcast_speed_permille();
	} else {
		audiobook_set_speed_permille(permille);
		permille = audiobook_speed_permille();
	}
	// Straight through to the playback thread: it picks the factor up on the
	// next block, so the change is heard within a period rather than at the
	// next track.
	audio_set_speed((double)permille / 1000.0);
	update_speed_button();
}

static void speed_btn_event_cb(lv_event_t *e) {
	static const int CHOICES[] = {500, 750, 1000, 1250, 1500, 1750, 2000};
	static const char *const LABELS[] = {"0.5x", "0.75x", "1.0x", "1.25x", "1.5x", "1.75x", "2.0x"};
	enum { CHOICE_COUNT = sizeof(CHOICES) / sizeof(CHOICES[0]) };

	// Zeroed, not just filled field by field: popover_item_t also has
	// `checked`, and stack garbage in it puts a tick on a random entry -- along
	// with the different row layout a tick brings.
	//
	// The tick belongs here for the same reason it does in the Qobuz quality
	// menu: this is a choice between alternatives, not a list of actions, so
	// the current one has to be visible.
	popover_item_t items[CHOICE_COUNT] = {0};
	int current = speed_current_permille();
	for (int i = 0; i < CHOICE_COUNT; i++) {
		items[i].label = LABELS[i];
		items[i].action = speed_pick;
		items[i].user = (void *)(intptr_t)CHOICES[i];
		items[i].checked = CHOICES[i] == current;
	}
	popover_show(lv_event_get_current_target(e), items, CHOICE_COUNT);
}

// Updates the repeat-mode button's icon and colour to reflect the active mode.
// The icons are the white ARGB bitmaps generated from assets/icons/*.svg;
// recolouring them is what marks the mode as active or not.
static void update_repeat_button(void) {
	// The active mode wears the accent colour of the moment, read each time
	// rather than frozen, so it follows a change of accent.
	lv_color_t active = chrome_accent();
	lv_color_t inactive = chrome_quiet();

	const lv_image_dsc_t *icon;
	lv_color_t color;

	switch (playlist_get_mode()) {
	case PLAYBACK_MODE_REPEAT_ONE:
		icon = &icon_repeat_one;
		color = active;
		break;
	case PLAYBACK_MODE_REPEAT_ALL:
		icon = &icon_repeat_all;
		color = active;
		break;
	case PLAYBACK_MODE_SHUFFLE:
		icon = &icon_shuffle;
		color = active;
		break;
	case PLAYBACK_MODE_SHUFFLE_REPEAT:
		icon = &icon_shuffle_repeat;
		color = active;
		break;
	case PLAYBACK_MODE_NORMAL:
	default:
		icon = &icon_repeat_off;
		color = inactive;
		break;
	}

	lv_image_set_src(repeat_btn_icon, icon);
	lv_obj_set_style_image_recolor(repeat_btn_icon, color, 0);
	lv_obj_set_style_image_recolor_opa(repeat_btn_icon, LV_OPA_COVER, 0);
}

// Called when the current track finished on its own: advances the folder queue
// per the active playback mode. If a next track starts, refresh the UI to it;
// otherwise playback simply stays stopped (end of folder in normal mode).
static void handle_track_finished(void) {
	// What is playing came from DLNA: the queue belongs to the phone, not to
	// the player. Tell it the track finished and wait for the next URL,
	// instead of drawing from a local queue one entry long.
	if (dlna_owns_playback()) {
		dlna_notify_finished();
		return;
	}

	// "Stop at the end of the episode": the queue is left exactly where it is,
	// which is what the player already does when a queue simply runs out. Asked
	// here and not at a boundary inside the file, because for a podcast the end
	// of the episode IS the end of the track -- there is no chapter to watch
	// for, which is what makes this the cheaper half of the audiobook's version.
	char path[512];
	audio_get_current_file(path, sizeof(path));
	if (podcast_stop_at_episode_end() && podcastcache_is_episode(path)) {
		fprintf(stderr, "player: end of the episode; not starting the next\n");
		refresh_now_playing();
		return;
	}

	if (device_state_advance_auto(NULL, 0)) {
		refresh_now_playing();
	} else {
		// The queue ran out: the track it ended on went into the history.
		trackmenu_notify_now_playing();
	}
}

// A track ended on its own: the next one is started now rather than at the
// next poll, while the PCM held for gapless still has its queue to play.
static void track_end_async(void *user) {
	(void)user;
	if (device_state_take_completion()) {
		handle_track_finished();
	}
}

// Playback thread.
static void track_end_hook(void) { gui_post(track_end_async, NULL); }

// Reads the current device state and reconciles the UI against it. This is the
// single point that keeps the play/pause button and the progress bar from
// going stale once a track finishes on its own.
static void update_progress(void) {
	// Auto-advance or loop the folder when the track has played through.
	if (device_state_take_completion()) {
		handle_track_finished();
	}

	device_state_t state;
	now_state_get(&state);

	// The live source moves under the player: the station's own name comes
	// with the connection, the on-air title arrives later and keeps changing,
	// the artwork lands when its download finishes -- and the whole thing
	// ends by itself when a station drops for good. None of that goes through
	// a track change, so it is followed here.
	{
		static bool was_live;
		static unsigned last_serial;
		unsigned serial = radio_now_serial();

		if (state.live != was_live) {
			was_live = state.live;
			last_serial = serial;
			// In or out of live: the whole display changes hands.
			refresh_now_playing();
			now_state_get(&state);
		} else if (state.live && serial != last_serial) {
			last_serial = serial;
			refresh_live_texts(&state);
		}
	}

	// R1 fork 1.5.8: the same for a phone's song: the receiver starting or
	// ending, another song, or its name or length arriving a moment later.
	bool bt = bt_song();
	{
		static bool was_bt;
		static bt_track_t last;
		bt_track_t track;
		memset(&track, 0, sizeof(track));
		if (bt) {
			bluetooth_receiver_track(&track);
		}
		if (bt != was_bt || memcmp(&track, &last, sizeof(track)) != 0) {
			bool had_length = last.duration_ms > 0;
			was_bt = bt;
			last = track;
			refresh_now_playing();
			now_state_get(&state);
			// Looked for before the length was known, and not searched for that
			// reason alone.
			if (bt && !had_length && track.duration_ms > 0 && lyrics_loaded && lyrics_cur.count == 0) {
				lyrics_auto_maybe(lyrics_path);
			}
		}
		static uint32_t asked;
		if (bt && sheet_open && power_screen_is_on() && state.status == AUDIO_STATUS_PLAYING &&
			lv_tick_elaps(asked) >= BT_POSITION_MS) {
			asked = lv_tick_get();
			bluetooth_refresh_receiver_position();
		}
	}

	// Asked on every poll and not only at a track change, for the routes that
	// are not one: a phone claiming the output over AirPlay does not change the
	// track -- it takes the DAC away under the one that is loaded -- and the
	// answer here has to follow it. Two string compares and a struct copy,
	// twice a second.
	update_layout(&state);
	// Likewise the transport: radio.txt can be reloaded under a station, which
	// decides whether previous and next are there for it.
	apply_live_mode(state.live);
	apply_connecting();

	// The bar itself is set by set_progress_label() below, which knows
	// whether it stands for the file or for the chapter.
	if (state.progress_total_secs > 0) {
		current_total_length = state.progress_total_secs;
	}

	// The truth the smoothing works from, and the moment it was true. Taken
	// here and not in the smoothing itself, so the two can never drift: every
	// poll puts the interpolation back on the playback thread's own figure.
	progress_anchor_secs = state.progress_current_secs;
	progress_anchor_tick = lv_tick_get();
	progress_running = state.status == AUDIO_STATUS_PLAYING && state.progress_total_secs > 0;
	smooth_timer_sync();

	set_progress_label(state.progress_current_secs, current_total_length);
	if (state.status == AUDIO_STATUS_PLAYING && !state.live && !bt) {
		device_state_read_ahead(state.progress_current_secs, state.progress_total_secs);
	}
	lyrics_request(&state);
	chords_poll(&state);
	lyrics_follow(state.progress_current_secs);
	apply_playback_status(state.status);
	// Asked every poll rather than only on a track change: the answer comes
	// from the audiobook index, which a scan finishing can change under a
	// track that is already playing. Both answers come from the path every
	// time -- a flag raised at start would have to be cleared on every route
	// by which the track can change, and the first one forgotten leaves the
	// player dressed as a podcast over a song.
	apply_audiobook_mode(!state.live && !bt && audiobook_is_playing(),
						 !state.live && podcastcache_is_episode(state.current_file));
	apply_bt_song(true);
	update_format_label(&state); // the rate/bits settle shortly after the start

	// The status LED follows playback promptly from here (the battery poll
	// only comes round once a minute). Only writes when the colour changes.
	// A podcast lights purple instead of the sample-rate colour.
	led_update_playback((bt ? audio_get_status() : state.status) == AUDIO_STATUS_PLAYING, state.stream_sample_rate,
						!state.live && podcastcache_is_episode(state.current_file),
						!state.live && audio_get_dsd_multiple() > 0);

	// Where the book got to. Not the same thing as "remember track" below and
	// not subject to its switch: that setting is about which track comes back
	// on the next boot, while this is the whole point of a book -- it is
	// remembered per book, it survives listening to something else in between,
	// and turning it off would make the feature meaningless. Throttled inside
	// audiobook_note_position(); forced whenever playback stops or pauses, so
	// a shutdown loses at most a few seconds.
	if (!state.live && audiobook_mode) {
		bool stopped_itself = audiobook_auto_stop(&state);

		static audio_status_t book_last_status = AUDIO_STATUS_STOPPED;
		bool changed = state.status != book_last_status;
		book_last_status = state.status;
		// Not when it has just stopped itself: that path already wrote the
		// position it stopped at, and this snapshot is from before the seek.
		if (!stopped_itself) {
			audiobook_note_position(state.progress_current_secs, state.progress_total_secs,
									changed || state.status != AUDIO_STATUS_PLAYING);
		}
	}

	// Where a podcast episode got to, kept per episode in the same spirit:
	// throttled inside podcaststate_note(), forced when the playback state
	// changes.
	if (!state.live && podcastcache_is_episode(state.current_file)) {
		static audio_status_t episode_last_status = AUDIO_STATUS_STOPPED;
		bool episode_changed = state.status != episode_last_status;
		episode_last_status = state.status;
		podcaststate_note(state.current_file, state.progress_current_secs, state.progress_total_secs,
						  episode_changed);
	}

	// "Remember track". The decision, and the writing, live in device_state.c:
	// the power menu and the automatic shutdown have to do the same thing on
	// their way out, and neither of them comes through here.
	device_state_remember_note();
}

static void play_btn_event_cb(lv_event_t *e) {
	(void)e;
	if (btreceiver_key(BTRECEIVER_PLAY_PAUSE)) {
		apply_playback_status(bluetooth_receiver_playing() ? AUDIO_STATUS_PLAYING : AUDIO_STATUS_PAUSED);
		return;
	}

	// A live stream has no position to come back to, so this is a stop, not a
	// pause: the connection goes, the station stays on screen, and pressing
	// play again reconnects to it. Not while it is still connecting.
	if (radio_is_active()) {
		if (radio_is_connecting()) {
			return;
		}
		if (radio_is_playing()) {
			radio_stop();
		} else {
			radio_resume();
		}
		player_refresh_now_playing();
		return;
	}

	audio_status_t new_status = device_state_toggle_play_pause();
	apply_playback_status(new_status); // optimistic UI update; next poll reconciles against the real status
}

// What the on-screen prev/next buttons do. On a book or a podcast they are
// jumps of seconds; on a track they are previous/next, Spotify style -- within
// the first few seconds of a track prev moves to the previous one, later it
// restarts the current one. Public so the control centre can do exactly this:
// the same buttons cannot mean two different things in the two places. (The
// physical side keys stay episode changes on a podcast: see
// player_key_prev/next.)
// Previous and next on a stream. True when the press was the stream's: it
// changed station along the list the station came from, or there was nowhere
// to go, or the station is still connecting (see apply_connecting()), and it
// did nothing. False when no station is loaded and the press is the queue's.
static bool live_step(int step) {
	if (!radio_is_active()) {
		return false;
	}
	if (radio_is_connecting()) {
		return true;
	}
	if (radio_step(step)) {
		refresh_now_playing();
	}
	return true;
}

void player_screen_prev(void) {
	if (btreceiver_key(BTRECEIVER_PREV)) {
		return;
	}
	if (live_step(-1)) {
		return;
	}

	device_state_t state;
	now_state_get(&state);

	// On a book these two are not "previous chapter" and "next chapter": they
	// are ten seconds back and ten seconds on, which is what somebody who
	// missed a sentence reaches for. Chapters have their own list.
	if (audiobook_mode || podcast_mode) {
		int back = podcast_mode && !audiobook_mode ? podcast_skip_back() : audiobook_skip_back();
		audiobook_seek_by(-(double)back, &state);
		update_progress();
		return;
	}

	// Past the first three seconds, prev restarts the track instead of leaving
	// it: the same rule every player follows, so a double press is what goes
	// back.
	if (state.progress_current_secs > 3.0) {
		device_state_seek(0); // far enough in -> restart current track
	} else if (device_state_prev(NULL, 0)) {
		refresh_now_playing(); // near the start -> go to previous track
	} else {
		device_state_seek(0); // no queue -> just restart
	}

	update_progress();
}

void player_screen_next(void) {
	if (btreceiver_key(BTRECEIVER_NEXT)) {
		return;
	}
	if (live_step(1)) {
		return;
	}

	if (audiobook_mode || podcast_mode) {
		device_state_t state;
		now_state_get(&state);
		int fwd = podcast_mode && !audiobook_mode ? podcast_skip_forward() : audiobook_skip_forward();
		audiobook_seek_by((double)fwd, &state);
		update_progress();
		return;
	}

	if (device_state_next(NULL, 0)) {
		refresh_now_playing();
	}
	update_progress();
}

static void prev_btn_event_cb(lv_event_t *e) {
	(void)e;
	player_screen_prev();
}

static void next_btn_event_cb(lv_event_t *e) {
	(void)e;
	player_screen_next();
}

// --- hardware transport keys ---
//
// They do exactly what the on-screen buttons do, whichever page is showing:
// the player does not have to be open for the keys on the side of the device
// to work.

void player_key_play_pause(void) {
	apply_playback_status(device_state_toggle_play_pause());
}

void player_key_next(void) {
	if (live_step(1)) {
		return;
	}

	// On a track coming from DLNA, "next" is a question for the phone: the
	// queue is its own.
	if (dlna_owns_playback()) {
		dlna_request_next();
		return;
	}

	// The side keys stay previous/next track on a podcast, deliberately. A
	// book is a single file, so "next track" means nothing there and the keys
	// become jumps. A podcast sits in a real queue of episodes: if the side
	// keys also jumped thirty seconds, there would be no way to reach the next
	// episode without opening the queue. This way both exist -- jumps on
	// screen, episode change under the finger.
	if (audiobook_mode) {
		device_state_t state;
		now_state_get(&state);
		audiobook_seek_by((double)audiobook_skip_forward(), &state);
		update_progress();
		return;
	}

	if (device_state_next(NULL, 0)) {
		refresh_now_playing();
	}
	update_progress();
}

void player_key_prev(void) {
	if (live_step(-1)) {
		return;
	}

	device_state_t state;
	now_state_get(&state);

	if (dlna_owns_playback()) {
		// As elsewhere: within the first few seconds go back to the start,
		// later ask for the previous track -- only here the phone is asked.
		if (state.progress_current_secs > 3.0) {
			device_state_seek(0);
		} else {
			dlna_request_prev();
		}
		return;
	}

	if (audiobook_mode) {
		audiobook_seek_by(-(double)audiobook_skip_back(), &state);
		update_progress();
		return;
	}

	if (state.progress_current_secs > 3.0) {
		device_state_seek(0);
	} else if (device_state_prev(NULL, 0)) {
		refresh_now_playing();
	} else {
		device_state_seek(0);
	}
	update_progress();
}

// The book's menu. A book with no chapters still lists them, and says so when
// asked: a plainer answer than an entry that comes and goes between books.
static void book_chapters_action(void *user) {
	(void)user;
	if (audiobook_has_chapters) {
		chapters_open();
	} else {
		gui_notify_popup("player_this_audiobook_has_no_chapters_2");
	}
}

static void book_add_bookmark_action(void *user) {
	(void)user;
	audiobookextras_add_bookmark();
}

static void book_bookmarks_action(void *user) {
	(void)user;
	audiobookextras_open_current_bookmarks();
}

static void book_summary_action(void *user) {
	(void)user;
	audiobookextras_open_current_summary();
}

// The overflow button: the book's menu on a book, the episode queue on a
// podcast, the track menu on anything else.
static void more_btn_event_cb(lv_event_t *e) {
	if (audiobook_mode) {
		static const popover_item_t BOOK_ITEMS[] = {
			{"chapters", book_chapters_action, NULL},
			{"audiobook_add_bookmark", book_add_bookmark_action, NULL},
			{"bookmarks", book_bookmarks_action, NULL},
			{"audiobook_summary", book_summary_action, NULL},
		};
		popover_show(lv_event_get_current_target(e), BOOK_ITEMS, (int)(sizeof(BOOK_ITEMS) / sizeof(BOOK_ITEMS[0])));
		return;
	}
	// A podcast has no chapters: it has episodes, and the episodes are already
	// the queue. The button goes straight there.
	if (podcast_mode) {
		trackmenu_open_queue();
		return;
	}
	trackmenu_open(lv_event_get_current_target(e));
}

// Steps to the next playback mode: normal, loop the queue, loop the track,
// shuffle once through, shuffle round and round.
static void repeat_btn_event_cb(lv_event_t *e) {
	(void)e;
	playlist_cycle_mode();
	update_repeat_button();
}

static void progress_slider_event_cb(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);

	if (code == LV_EVENT_PRESSED) {
		lv_timer_pause(progress_slider_timer); // the poll must not fight the finger
		if (smooth_timer) {
			lv_timer_pause(smooth_timer); // nor the smoothing, which would drag it back
		}
	}

	if (code == LV_EVENT_RELEASED) {
		lv_timer_resume(progress_slider_timer);

		int value = lv_slider_get_value(progress_slider);

		double seconds = view_seconds(value);

		device_state_seek(seconds);

		lv_timer_resume(progress_slider_timer);
	}

	if (code == LV_EVENT_VALUE_CHANGED) {
		// While dragging, the left clock previews where the knob would land.
		int value = lv_slider_get_value(progress_slider);

		double seconds = view_seconds(value);

		formatDoubleSeconds(seconds - view_start, progress_label_text, sizeof(progress_label_text));
		lv_label_set_text(elapsed_label, progress_label_text);
	}
}

// The poll: collects finished artwork and reconciles the UI with playback.
// Carries the bar and the shape of the track forward between polls.
//
// Draws nothing unless the picture would change: the slider is told a value
// only when its own scale says a different one, and the waveform only when the
// playhead has crossed into another pixel. Both are compared against what was
// last drawn rather than against what was last computed, so a tick that changes
// nothing costs nothing.
static void smooth_timer_cb(lv_timer_t *timer) {
	(void)timer;
	if (!progress_running || view_length <= 0.1) {
		return;
	}
	// Nothing is drawn for a screen nobody is looking at, or for a page that is
	// not the one on show. Drawing a dark panel is work this device cannot
	// spare and has paid for before.
	if (!sheet_open || !power_screen_is_on()) {
		return;
	}

	double seconds = progress_anchor_secs + (double)lv_tick_elaps(progress_anchor_tick) / 1000.0;
	if (seconds > view_start + view_length) {
		seconds = view_start + view_length; // the poll will say what happens next
	}

	int value = view_value(seconds);
	if (value != lv_slider_get_value(progress_slider)) {
		lv_slider_set_value(progress_slider, value, LV_ANIM_OFF);
	}
	lyrics_follow(seconds);
}

static void progress_slider_timer_cb(lv_timer_t *timer) {
	(void)timer;
	apply_cover_id_result(); // "is the new track's picture the one already up?"
	apply_cover_result();	 // artwork the worker has finished since last tick
	update_progress();
}

// The boot-time restore: the remembered track, paused at its position.
void player_restore_track(const char *filepath, double position) {
	device_state_restore_file(filepath, position);
	player_refresh_now_playing();
}

// The same, with the queue that was saved alongside it.
void player_restore_index(library_index_t *ix, int start_index, const char *const *extra, const int *extra_slots,
						  int extra_count, const char *filepath, double position) {
	device_state_restore_index(ix, start_index, extra, extra_slots, extra_count, filepath, position);
	player_refresh_now_playing();
}

void player_restore_list(const char *const *list, int count, int start_index, bool custom, const char *filepath,
						 double position) {
	device_state_restore_list(list, count, start_index, custom, filepath, position);
	player_refresh_now_playing();
}

// Loads and starts a new file, updating the now-playing info. Also rebuilds
// the folder queue inside device_state, so playback carries on to the
// following tracks when this one finishes.
void player_play_file(const char *filepath) {
	device_state_play_file(filepath); // builds folder queue, loads metadata, starts playback

	player_refresh_now_playing();
}

// audio_pause() rather than device_state_toggle_play_pause(): this is a pause,
// not a toggle, and the toggle would start a stopped radio station playing
// again. The button glyph is corrected here rather than left to the next poll
// because half a second of a pause button over a paused track reads as a
// control that did not take.
player_layout_t player_layout_get(void) { return layout_choice; }

bool player_cover_accent(void) { return cover_accent; }

void player_cover_accent_set(bool on) {
	if (on == cover_accent) {
		return;
	}
	cover_accent = on;
	config_set_bool("screen", "cover_accent", on);
	config_save();
	paint_transport_tint();
}

void player_layout_set(player_layout_t layout) {
	if (layout == layout_choice) {
		return;
	}
	layout_choice = layout;
	config_set_int("screen", "player_layout_alt", (int)layout);
	config_save();

	// Not apply_layout() directly: choosing Waveform while a radio station is on
	// must not put that arrangement up. What the setting does
	// is change the answer update_layout() will give, so it is asked again.
	device_state_t state;
	now_state_get(&state);
	update_layout(&state);
}

void player_output_unplugged(const char *what) {
	if (audio_get_status() != AUDIO_STATUS_PLAYING) {
		return;
	}
	printf("player: %s unplugged; pausing\n", what ? what : "the output");
	audio_pause();
	apply_playback_status(AUDIO_STATUS_PAUSED);
}

// A pause and not a stop, and for the same reason as the one above: the point
// of falling asleep to something is finding it where it was in the morning.
static void sleep_timer_cb(lv_timer_t *timer) {
	(void)timer;
	bool expired = false;
	for (int i = 0; i < SLEEPTIMER_COUNT; i++) {
		expired = sleeptimer_expired((sleeptimer_kind_t)i) || expired;
	}
	if (!expired || audio_get_status() != AUDIO_STATUS_PLAYING) {
		return;
	}

	// A book being put down has two things to settle that a track does not: the
	// rewind that the next play would otherwise add -- it is for a sentence
	// somebody interrupted, not for one the player stopped on purpose -- and
	// the position, written through rather than left to the ten second throttle.
	if (audiobook_is_playing()) {
		device_state_t state;
		now_state_get(&state);
		audiobook_suppress_rewind_once();
		audio_pause();
		apply_playback_status(AUDIO_STATUS_PAUSED);
		audiobook_note_position(state.progress_current_secs, 0, true);
		return;
	}

	audio_pause();
	apply_playback_status(AUDIO_STATUS_PAUSED);
}

// The artist line again, after "Use track artist" has been switched. Not a
// whole refresh_now_playing(): nothing else on the page has changed, and that
// would decode the cover and ask for the lyrics all over again.
void player_refresh_artist(void) {
	if (!song_artist_label) {
		return;
	}
	device_state_t state;
	now_state_get(&state);
	if (state.live || !state.current_file[0]) {
		return;
	}
	scrolltext_set(song_artist_label, metadata_shown_artist(&state.metadata));
}

// Public face of refresh_now_playing, for callers that started playback
// through device_state themselves (the library lists hand over a whole
// queue rather than a single file).
void player_refresh_now_playing(void) {
	refresh_now_playing();

	// Playback may have been started by something that also set the mode --
	// the favourites shuffle button forces shuffle on its way in -- so the
	// repeat/shuffle glyph is refreshed here too, not only when it is tapped.
	update_repeat_button();

	device_state_t state;
	now_state_get(&state);
	apply_playback_status(state.status);
}


// ---------------------------------------------------------------------------
// the sheet: dragging the player in and out
// ---------------------------------------------------------------------------

// How far across the screen the drag has to get before letting go opens (or
// closes) it rather than snapping back. A third is enough to feel deliberate
// without demanding the whole width.
#define SHEET_COMMIT_FRACTION 3

#define SHEET_ANIM_MS 220

// Sideways movement past this is a drag, not a tap.
#define DRAG_COMMIT_PX 10

static int sheet_width;
static lv_obj_t *sheet_under; // the page the sheet first slid over

// Where the sheet was when the finger went down, and where the finger was.
static int drag_origin_x;
static lv_point_t drag_start_point;
static bool dragging;

// True once a gesture has moved far enough sideways to count as a drag. Read
// by the tap handlers on the pages behind, so that swiping across a menu tile
// does not also select it.
static bool drag_committed;

static void sheet_anim_x_cb(void *obj, int32_t value) {
	lv_obj_set_x((lv_obj_t *)obj, (int)value);
	// The chevron belongs to the sheet while it moves: ride its edge, and
	// snap back into the page's corner once the sheet is fully away.
	back_btn_translate(value >= sheet_width ? 0 : value);
}

// R1 fork 1.5.5-beta2: an arrow at the right edge as the player opens, for the
// lyrics that a swipe brings in from there. Once per opening, when the sheet
// has come to rest, and only where that swipe works: the words are read on a
// thread, so whichever of the two is last sets it off -- but not long after.
#define LYRICS_HINT_LATE_MS 4000
static lv_obj_t *lyrics_hint;
static bool lyrics_hint_due;
static uint32_t lyrics_hint_since;

static void lyrics_hint_try(void) {
	if (!lyrics_hint_due || !sheet_open) {
		return;
	}
	if (lyrics_now || lv_tick_elaps(lyrics_hint_since) > LYRICS_HINT_LATE_MS) {
		lyrics_hint_due = false;
		return;
	}
	if (!lyrics_loaded || !lyrics_available() || lv_obj_get_style_x(player_screen, LV_PART_MAIN) != 0) {
		return;
	}
	lyrics_hint_due = false;
	lv_obj_align(lyrics_hint, LV_ALIGN_TOP_RIGHT, -EDGEHINT_TRAVEL / 2, cover_box_h / 2);
	edgehint_play(lyrics_hint);
}

static void sheet_settled_cb(lv_anim_t *a) {
	(void)a;
	lyrics_hint_try();
}

// Moves the sheet to `x` (0 = fully open, sheet_width = fully out of the way).
static void sheet_move_to(int x, bool animate) {
	if (x < 0) {
		x = 0;
	}
	if (x > sheet_width) {
		x = sheet_width;
	}

	// Never race a slide that is still running. A slide left to finish after a
	// new one has started parks the sheet off screen while everything else
	// believes it is open -- the page underneath showing, no status bar, and no
	// way back to the player.
	lv_anim_delete(player_screen, sheet_anim_x_cb);

	if (!animate) {
		lv_obj_set_x(player_screen, x);
		back_btn_translate(x >= sheet_width ? 0 : x);
		lyrics_hint_try();
		return;
	}

	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, player_screen);
	lv_anim_set_exec_cb(&a, sheet_anim_x_cb);
	lv_anim_set_values(&a, lv_obj_get_x(player_screen), x);
	lv_anim_set_duration(&a, SHEET_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, sheet_settled_cb);
	lv_anim_start(&a);
}

bool player_sheet_is_open(void) { return sheet_open; }

bool player_sheet_drag_active(void) { return drag_committed; }

// R1 fork 1.4.2: see player.h.
const cover_image_t *player_current_cover(unsigned *generation) {
	if (generation) {
		*generation = current_cover_generation;
	}
	return current_cover.pixels ? &current_cover : NULL;
}

// The status bar over the open player, when it stays up there: blurring the
// cover under it, on nothing in Waveform -- the blurred picture behind
// everything is already there -- and in the page's own colours while there is
// no picture at all, where white would be lost on a light theme.
static void bar_over_player_update(void) {
	if (!sheet_open || !bar_always) {
		return;
	}
	topbar_set_hidden(false);
	if (!current_cover.pixels) {
		topbar_set_over_artwork(false, false);
		return;
	}
	topbar_set_over_artwork(true, !layout_studio_now);
}

bool player_statusbar_always(void) { return bar_always; }

void player_set_statusbar_always(bool on) {
	if (on == bar_always) {
		return;
	}
	bar_always = on;
	back_btn_player_below_bar(on);
	paint_chevron();

	// The marks in the artwork's corner, and everything lined up with the
	// chevron, follow it down or back up.
	if (!studio_up) {
		lv_obj_t *const marks[] = {live_badge, qobuz_badge, tidal_badge, podcast_badge};
		for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
			if (marks[i]) {
				lv_obj_align(marks[i], LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
			}
		}
	}
	if (layout_studio_now) {
		studio_place();
	}
	lyrics_layout();

	if (!on) {
		if (sheet_open) {
			topbar_set_over_artwork(false, false);
			topbar_set_hidden(true);
		}
		return;
	}
	bar_over_player_update();
}

void player_sheet_open(bool animate) {
	if (!sheet_open) {
		// Remember the opener: leaving the player must always land back here,
		// whatever the pages under the sheet did in the meantime.
		sheet_under = lv_screen_active();
		lyrics_hint_due = true;
		lyrics_hint_since = lv_tick_get();
	}
	sheet_open = true;
	smooth_timer_sync();
	back_btn_player_mode(true);
	ebookreader_covered(true);
	lyrics_screen_hold_update();

	// Explicitly the bottom-most thing on the top layer: it covers the page it
	// slides over, while the status bar and the floating back button stay drawn
	// above it, exactly where the page underneath put them. Nothing shared is
	// moved or hidden, so nothing shared slides around during the drag.
	lv_obj_set_hidden(player_screen, false);
	lv_obj_move_background(player_screen);

	// Artwork runs to the top edge here, so the bar steps aside. It is hidden
	// rather than moved, which is why nothing slides during the drag. Unless
	// it is to stay up: then it goes over the artwork.
	if (bar_always) {
		bar_over_player_update();
	} else {
		topbar_set_hidden(true);
	}

	sheet_move_to(0, animate);
}

static void sheet_hidden_anim_ready_cb(lv_anim_t *a) {
	(void)a;
	if (!sheet_open) {
		lv_obj_set_hidden(player_screen, true);
	}
	// Whatever page the close landed on, the chevron's visibility is settled
	// once more now that the last animation frame has run -- the fix for the
	// chevron flashing on the main menu for a frame on the way back to it.
	back_btn_sync_visibility();
}

void player_sheet_close(bool animate) {
	bool was_open = sheet_open;
	sheet_open = false;
	lyrics_hint_due = false;
	edgehint_stop(lyrics_hint);
	smooth_timer_sync();
	back_btn_player_mode(false);
	lyrics_screen_hold_update();
	topbar_set_over_artwork(false, false);
	topbar_set_hidden(false);
	// The tab does not travel with the page: coming back to a player with a
	// panel hanging open is not what leaving it looked like.

	// Back where the player was opened from, always: if anything switched the
	// page underneath while the sheet was up, put the opener back.
	if (was_open && sheet_under && lv_screen_active() != sheet_under) {
		switch_screen_no_history(sheet_under);
	}
	ebookreader_covered(false);
	// The page underneath stays loaded while the sheet covers it, so nothing
	// tells it to look at its list again.
	medialist_refresh_visible();

	if (!animate) {
		lv_obj_set_x(player_screen, sheet_width);
		back_btn_translate(0);
		lv_obj_set_hidden(player_screen, true);
		back_btn_sync_visibility();
		return;
	}

	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, player_screen);
	lv_anim_set_exec_cb(&a, sheet_anim_x_cb);
	lv_anim_set_values(&a, lv_obj_get_x(player_screen), sheet_width);
	lv_anim_set_duration(&a, SHEET_ANIM_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, sheet_hidden_anim_ready_cb);
	lv_anim_start(&a);
}

// Runs from lv_async_call, one tick after the gesture's own events (RELEASED,
// then CLICKED) have all been delivered: the suppression the flag exists for
// has happened by then, and nothing later may still be blocked by it.
static void drag_committed_clear_cb(void *unused) {
	(void)unused;
	drag_committed = false;
}

// The finger is gone: the sheet goes all the way to one side or the other.
static void sheet_drag_finish(bool opening, int dx) {
	dragging = false;

	int travelled = opening ? -dx : dx;
	bool commit = travelled > (sheet_width / SHEET_COMMIT_FRACTION);

	if (opening) {
		commit ? player_sheet_open(true) : player_sheet_close(true);
	} else {
		commit ? player_sheet_close(true) : player_sheet_open(true);
	}

	// The flag must not outlive the gesture. Waiting for the next PRESSED on
	// an attached object is not enough -- the browser list is not one, so
	// every tap on a row after a swipe would be discarded as part of a drag.
	// Deferred rather than cleared here, because the CLICKED event of this
	// same gesture still has to see it.
	lv_async_call(drag_committed_clear_cb, NULL);
}

// A release that never reaches the page (another gesture claimed it, the touch
// panel was switched off mid-drag) must not leave the sheet half way. Runs only
// while a drag is going on.
static lv_timer_t *drag_watch;
static lv_indev_t *drag_indev;
static bool drag_opening;

static void drag_watch_cb(lv_timer_t *t) {
	if (dragging && drag_committed) {
		if (lv_indev_get_state(drag_indev) == LV_INDEV_STATE_PRESSED) {
			return;
		}
		sheet_drag_finish(drag_opening, (int)lv_obj_get_style_x(player_screen, LV_PART_MAIN) - drag_origin_x);
	}
	drag_watch = NULL;
	lv_timer_delete(t);
}

// One handler for both directions. `opening` is passed as the user data: true
// when the drag starts on something behind the sheet, false when it starts on
// the sheet itself.
static void sheet_drag_cb(lv_event_t *e) {
	bool opening = (bool)(uintptr_t)lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);

	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}

	if (code == LV_EVENT_PRESSED) {
		if (opening == sheet_open) {
			return; // dragging the wrong way for the current state
		}

		lv_indev_get_point(indev, &drag_start_point);
		drag_origin_x = opening ? sheet_width : 0;
		dragging = true;

		drag_committed = false;

		if (opening) {
			// It has to be on screen to be dragged, even if only by a pixel.
			lv_obj_set_hidden(player_screen, false);
			lv_obj_move_background(player_screen);
			lv_obj_set_x(player_screen, sheet_width);
		}
		return;
	}

	if (!dragging) {
		return;
	}

	lv_point_t point;
	lv_indev_get_point(indev, &point);
	int dx = point.x - drag_start_point.x;

	if (code == LV_EVENT_PRESSING) {
		// Vertical scrolling must still work: the moment LVGL is scrolling
		// something this press is a scroll, and once the movement reads as
		// vertical it stays a scroll -- no more sideways shimmy of the page
		// during a fast flick.
		if (!drag_committed) {
			if (lv_indev_get_scroll_obj(indev) || coverflow_drag_active()) {
				dragging = false;
				return;
			}
			int dy = point.y - drag_start_point.y;
			if (LV_ABS(dy) >= DRAG_COMMIT_PX && LV_ABS(dy) > LV_ABS(dx)) {
				dragging = false;
				return;
			}
			if (LV_ABS(dx) < DRAG_COMMIT_PX || LV_ABS(dx) < 2 * LV_ABS(dy)) {
				return;
			}
			drag_committed = true;
			drag_indev = indev;
			drag_opening = opening;
			if (!drag_watch) {
				drag_watch = lv_timer_create(drag_watch_cb, 100, NULL);
			}
		}

		sheet_move_to(drag_origin_x + dx, false);
		return;
	}

	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		sheet_drag_finish(opening, dx);
	}
}

// The control centre, from the player too.
//
// Every other page pulls it down from the status bar, and this page hides the
// status bar, so there is nothing to pull. This strip stands in for it:
// the same gesture, in the same place, on a piece of the artwork that has
// nothing else to do. The bar comes back for as long as the sheet is up (see
// quickpanel.c), so what the finger lands on afterwards is what it expected.
//
// Vertical dominance is required before it engages: a sideways drag across the
// top of the artwork is somebody putting the player away, not somebody
// reaching for the brightness.
static void panel_edge_drag_cb(lv_event_t *e) {
	static lv_point_t start;
	static bool tracking;
	static bool engaged;

	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}

	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		lv_indev_get_point(indev, &start);
		tracking = !quickpanel_is_open();
		engaged = false;
		return;
	}
	if (!tracking) {
		return;
	}

	lv_point_t p;
	lv_indev_get_point(indev, &p);
	int dy = p.y - start.y;
	int dx = p.x - start.x;

	if (code == LV_EVENT_PRESSING) {
		if (!engaged) {
			int adx = dx < 0 ? -dx : dx;
			if (dy < 8 || dy <= adx) {
				return; // still just a press, or a sideways one
			}
			engaged = true;
			quickpanel_drag_begin();
		}
		quickpanel_drag_update(dy);
		return;
	}

	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		tracking = false;
		if (engaged) {
			engaged = false;
			quickpanel_drag_end();
		}
	}
}

void player_sheet_attach_drag(lv_obj_t *obj, bool opening) {
	if (!obj) {
		return;
	}

	lv_obj_set_clickable(obj, true);
	lv_obj_add_event_cb(obj, sheet_drag_cb, LV_EVENT_PRESSED, (void *)(uintptr_t)opening);
	lv_obj_add_event_cb(obj, sheet_drag_cb, LV_EVENT_PRESSING, (void *)(uintptr_t)opening);
	lv_obj_add_event_cb(obj, sheet_drag_cb, LV_EVENT_RELEASED, (void *)(uintptr_t)opening);
	lv_obj_add_event_cb(obj, sheet_drag_cb, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)opening);
}

// ---------------------------------------------------------------------------
// The waveform
// ---------------------------------------------------------------------------

// It moves while the song does and somebody can see it.
static void pulse_sync(void) {
	if (!layout_studio_now) {
		return;
	}
	pulse_colour(chrome_accent());
	bool seen = sheet_open && power_screen_is_on() && lyrics_progress == 0 && !coverflow_is_up();
	pulse_run(progress_running && seen, progress_anchor_secs, progress_anchor_tick);
}

// Builds the player sheet: artwork, controls and the poll that drives them.
void player_init(gui_config_t *cfg) {
	// The artwork decodes on the shared worker; make sure it exists before
	// the first track can be started. Safe to call more than once.
	coverloader_start();
	// The next track's picture is not read ahead once the cover side has no
	// use for it.
	readahead_set_picture_known(cover_picture_known);

	lv_obj_add_style(player_screen, &theme_style_screen, 0);

	// The player is a panel parked just off the right edge (see player.h).
	sheet_width = (int)cfg->screen_width;
	lv_obj_set_size(player_screen, cfg->screen_width, cfg->screen_height);
	lv_obj_set_style_pad_all(player_screen, 0, 0);
	lv_obj_set_style_border_width(player_screen, 0, 0);
	lv_obj_set_style_radius(player_screen, 0, 0);
	lv_obj_set_scrollable(player_screen, false);
	lv_obj_set_pos(player_screen, sheet_width, 0);
	lv_obj_set_hidden(player_screen, true);


	// Geometry first, because everything else hangs off it: the artwork is a
	// square as wide as the screen, sitting flush at the top (this page hides
	// the status bar), and the controls get whatever height is left. On a panel
	// too short for that, the artwork gives up height rather than the controls.
	int cover_size = (int)cfg->screen_width;
	int menu_height = (int)cfg->screen_height - cover_size;
	if (menu_height < PLAYER_MENU_MIN_HEIGHT) {
		menu_height = PLAYER_MENU_MIN_HEIGHT;
		cover_size = (int)cfg->screen_height - menu_height;
		if (cover_size < 64)
			cover_size = 64;
	}

	cover_box_w = cover_size;
	cover_box_h = cover_size;
	backdrop_w = (int)cfg->screen_width;
	backdrop_h = menu_height;
	backdrop_studio_h = (int)cfg->screen_height;

	// The controls block. Its background is the current track's artwork,
	// flipped and blurred (set per track in refresh_cover); the panel colour is
	// what shows through when there is no artwork.
	player_menu = lv_obj_create(player_screen);
	lv_obj_set_size(player_menu, cfg->screen_width, menu_height);
	lv_obj_align(player_menu, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_add_style(player_menu, &theme_style_panel, 0);
	lv_obj_set_flex_flow(player_menu, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(player_menu, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_border_width(player_menu, 0, 0);
	lv_obj_set_style_radius(player_menu, 0, 0);
	lv_obj_set_style_pad_hor(player_menu, cfg->padding, 0);
	int spare = menu_height - PLAYER_MENU_REF_HEIGHT;
	if (spare > 0) {
		menu_pad_ver = PLAYER_MENU_PAD_VER + spare / 5;
		menu_gap = PLAYER_MENU_GAP + spare / 5;
	}
	lv_obj_set_style_pad_ver(player_menu, menu_pad_ver, 0);
	lv_obj_set_style_pad_gap(player_menu, menu_gap, 0);
	lv_obj_set_scrollable(player_menu, false);

	// Track info: the text on the left, the star and the format on the right.
	lv_obj_t *song_info = lv_obj_create(player_menu);
	lv_obj_set_size(song_info, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(song_info, 0, 0);
	lv_obj_set_style_border_width(song_info, 0, 0);
	lv_obj_set_style_radius(song_info, 0, 0);
	lv_obj_set_style_pad_all(song_info, 0, 0);
	lv_obj_set_style_pad_column(song_info, 10, 0);
	lv_obj_set_flex_flow(song_info, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(song_info, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(song_info, false);
	// Every time the row is laid out (a new text size, the star shown or
	// hidden, the row coming back from another arrangement) the title is lined
	// up with the star again.
	lv_obj_add_event_cb(song_info, song_info_layout_cb, LV_EVENT_LAYOUT_CHANGED, NULL);

	lv_obj_t *song_text = lv_obj_create(song_info);
	song_text_obj = song_text;
	lv_obj_set_height(song_text, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(song_text, 1);
	lv_obj_set_style_bg_opa(song_text, 0, 0);
	lv_obj_set_style_border_width(song_text, 0, 0);
	lv_obj_set_style_pad_all(song_text, 0, 0);
	lv_obj_set_flex_flow(song_text, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(song_text, false);

	// Long titles scroll rather than end in an ellipsis: on a 480 px panel a
	// good half of real album titles do not fit, and the tail is usually the
	// part that tells them apart.
	song_title_label = lv_label_create(song_text);
	lv_label_set_text(song_title_label, tr("player_no_track_loaded"));
	lv_obj_set_width(song_title_label, lv_pct(100));
	lv_obj_add_style(song_title_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(song_title_label, &font_ui_26, 0);
	scrolltext_apply(song_title_label);

	// The artist line -- see refresh_now_playing().
	song_artist_label = lv_label_create(song_text);
	lv_label_set_text(song_artist_label, "");
	lv_obj_set_width(song_artist_label, lv_pct(100));
	lv_obj_add_style(song_artist_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(song_artist_label, &font_ui_24, 0);
	scrolltext_apply(song_artist_label);

	// Right side: the favourite star over the stream format.
	lv_obj_t *song_side = lv_obj_create(song_info);
	song_side_obj = song_side;
	lv_obj_set_size(song_side, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(song_side, 0, 0);
	lv_obj_set_style_border_width(song_side, 0, 0);
	lv_obj_set_style_pad_all(song_side, 0, 0);
	lv_obj_set_style_pad_gap(song_side, 2, 0);
	lv_obj_set_flex_flow(song_side, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(song_side, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(song_side, false);

	lv_obj_t *fav_btn = lv_btn_create(song_side);
	fav_btn_obj = fav_btn;
	lv_obj_set_size(fav_btn, FAV_BTN_W, FAV_BTN_H);
	lv_obj_set_style_bg_opa(fav_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(fav_btn, 0, 0);
	lv_obj_set_style_shadow_width(fav_btn, 0, 0);
	lv_obj_set_style_pad_all(fav_btn, 0, 0);
	lv_obj_add_event_cb(fav_btn, fav_btn_event_cb, LV_EVENT_CLICKED, NULL);

	fav_btn_icon = lv_image_create(fav_btn);
	lv_obj_center(fav_btn_icon);
	update_fav_button();

	format_label = lv_label_create(song_side);
	lv_label_set_text(format_label, "");
	lv_obj_add_style(format_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(format_label, &font_ui_18, 0);

	// R1 fork 1.5.8: the pull up for Cover Flow starts on the names as well as
	// on the sleeve, the gap between the two included. The star and the bar
	// under the names keep their own presses.
	lv_obj_set_event_bubble(song_text, true);
	lv_obj_set_event_bubble(song_side, true);
	lv_obj_set_ext_click_area(song_info, menu_pad_ver);
	coverflow_attach_pull(song_info, coverflow_may_open);

	// Playback progress, drawn as described at PROGRESS_TRACK_HEIGHT.
	progress_slider = lv_slider_create(player_menu);
	lv_obj_set_width(progress_slider, lv_pct(100));
	lv_obj_set_height(progress_slider, PROGRESS_TRACK_HEIGHT);
	lv_slider_set_range(progress_slider, 0, 1000);

	lv_obj_set_style_radius(progress_slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
	lv_obj_set_style_bg_color(progress_slider, lv_color_make(255, 255, 255), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(progress_slider, LV_OPA_30, LV_PART_MAIN);

	lv_obj_set_style_radius(progress_slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(progress_slider, theme()->fill, LV_PART_INDICATOR);

	lv_obj_set_style_radius(progress_slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
	lv_obj_set_style_bg_color(progress_slider, theme()->fill, LV_PART_KNOB);
	lv_obj_set_style_border_color(progress_slider, lv_color_white(), LV_PART_KNOB);
	lv_obj_set_style_border_opa(progress_slider, LV_OPA_COVER, LV_PART_KNOB);
	lv_obj_set_style_border_width(progress_slider, PROGRESS_KNOB_RING, LV_PART_KNOB);
	lv_obj_set_style_pad_all(progress_slider, PROGRESS_KNOB_GROW, LV_PART_KNOB);
	lv_obj_set_style_shadow_width(progress_slider, 8, LV_PART_KNOB);
	lv_obj_set_style_shadow_opa(progress_slider, LV_OPA_40, LV_PART_KNOB);
	lv_obj_set_style_shadow_color(progress_slider, lv_color_black(), LV_PART_KNOB);
	lv_obj_set_style_shadow_offset_y(progress_slider, 1, LV_PART_KNOB);

	lv_obj_add_event_cb(progress_slider, progress_slider_event_cb, LV_EVENT_ALL, NULL);

	// Polls playback to keep the slider, the clock and the play/pause icon in
	// sync. It runs from here on, slowing down rather than stopping when
	// nothing is playing (see apply_playback_status).
	smooth_timer = lv_timer_create(smooth_timer_cb, SMOOTH_PERIOD_MS, NULL);
	lv_timer_pause(smooth_timer); // the poll starts it when something is playing

	progress_slider_timer = lv_timer_create(progress_slider_timer_cb, POLL_PERIOD_IDLE_MS, NULL);
	audio_set_completion_hook(track_end_hook);
	// Slowed in standby, never stopped: this timer does more than paint --
	// update_progress() calls device_state_take_completion(), the engine that
	// advances the queue when a track ends on its own. Stopping it when the
	// screen goes off (on the grounds that nobody can see the slider) meant no
	// next track ever started with the screen dark, local files included,
	// until the screen came back on and consumed the completion left waiting.
	// The period is still apply_playback_status's to decide (fast while
	// playing, slow when stopped), in the dark too.
	power_slow_in_standby(progress_slider_timer, POLL_PERIOD_PLAYING_MS);

	// The sleep timer's own tick. Slowed in standby and not stopped, because
	// the screen being dark is the normal case for it -- and slowing it costs
	// nothing in accuracy: the countdown is against the clock, so a late tick
	// stops the music late by however late it was, not by a tick.
	sleep_timer = lv_timer_create(sleep_timer_cb, 1000, NULL);
	lv_timer_pause(sleep_timer); // apply_playback_status starts it when there is a stretch to count
	power_slow_in_standby(sleep_timer, 5000);

	lv_obj_t *below_slider_group = lv_obj_create(player_menu);
	below_slider_obj = below_slider_group;
	lv_obj_set_size(below_slider_group, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(below_slider_group, 0, 0);
	lv_obj_set_style_border_width(below_slider_group, 0, 0);
	lv_obj_set_style_radius(below_slider_group, 0, 0);
	lv_obj_set_style_pad_all(below_slider_group, 0, 0);
	lv_obj_set_scrollable(below_slider_group, false);

	// Elapsed and total time, tucked under the two ends of the bar.
	elapsed_label = lv_label_create(below_slider_group);
	lv_label_set_text(elapsed_label, "0:00");
	lv_obj_add_style(elapsed_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(elapsed_label, &font_ui_22, 0);
	lv_obj_set_align(elapsed_label, LV_ALIGN_LEFT_MID);

	remaining_label = lv_label_create(below_slider_group);
	lv_label_set_text(remaining_label, "0:00");
	lv_obj_add_style(remaining_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(remaining_label, &font_ui_22, 0);
	lv_obj_set_align(remaining_label, LV_ALIGN_RIGHT_MID);

	// Between them, in the middle the two clocks left empty. Dimmer than they
	// are: it is a bearing, not a reading.
	queue_position_label = lv_label_create(below_slider_group);
	lv_label_set_text(queue_position_label, "");
	lv_obj_add_style(queue_position_label, &theme_style_text_dim, 0);
	// A step below the clocks either side of it, as well as dimmer: it is a
	// bearing and they are the reading, and at the same size the three read as
	// one row of equals.
	lv_obj_set_style_text_font(queue_position_label, &font_ui_18, 0);
	lv_obj_set_align(queue_position_label, LV_ALIGN_CENTER);

	// Transport: prev, play/pause, next -- with the repeat toggle parked on
	// the left, out of the way of the transport controls.
	lv_obj_t *player_controls_buttons = lv_obj_create(player_menu);
	controls_row = player_controls_buttons;
	lv_obj_set_size(player_controls_buttons, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(player_controls_buttons, 0, 0);
	lv_obj_set_style_border_width(player_controls_buttons, 0, 0);
	lv_obj_set_style_radius(player_controls_buttons, 0, 0);
	lv_obj_set_style_pad_all(player_controls_buttons, 0, 0);
	lv_obj_set_flex_flow(player_controls_buttons, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(player_controls_buttons, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	// Lifted a touch off the screen edge.
	lv_obj_set_style_translate_y(player_controls_buttons, -8, 0);

	// The repeat/shuffle button, kept out of the flex row so the transport
	// stays centred on the screen.
	lv_obj_t *repeat_btn = lv_btn_create(player_controls_buttons);
	repeat_btn_obj = repeat_btn;
	lv_obj_set_ignore_layout(repeat_btn, true);
	lv_obj_set_size(repeat_btn, 56, 56);
	lv_obj_set_style_bg_opa(repeat_btn, 0, 0);
	lv_obj_set_style_shadow_width(repeat_btn, 0, 0);
	lv_obj_add_event_cb(repeat_btn, repeat_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_align(repeat_btn, LV_ALIGN_LEFT_MID, 0, 0);
	// The glyph stays 56 px; the area that takes the tap does not, out to the
	// height of the row and short of the previous button.
	lv_obj_set_ext_click_area(repeat_btn, CORNER_BTN_EXT_CLICK);

	repeat_btn_icon = lv_image_create(repeat_btn);
	lv_obj_center(repeat_btn_icon);
	update_repeat_button(); // the icon for the mode already in force

	// The playback-speed gauge, in exactly the same corner: on a book the
	// repeat mode is meaningless and the speed is the thing worth reaching,
	// so one hides and the other appears in its place.
	lv_obj_t *speed_btn = lv_btn_create(player_controls_buttons);
	speed_btn_obj = speed_btn;
	lv_obj_set_ignore_layout(speed_btn, true);
	lv_obj_set_size(speed_btn, 56, 56);
	lv_obj_set_style_bg_opa(speed_btn, 0, 0);
	lv_obj_set_style_shadow_width(speed_btn, 0, 0);
	lv_obj_add_event_cb(speed_btn, speed_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_align(speed_btn, LV_ALIGN_LEFT_MID, 0, 0);
	lv_obj_set_ext_click_area(speed_btn, CORNER_BTN_EXT_CLICK);
	lv_obj_set_hidden(speed_btn, true);

	speed_btn_icon = lv_image_create(speed_btn);
	lv_image_set_src(speed_btn_icon, &icon_play_speed);
	lv_obj_add_style(speed_btn_icon, &theme_style_icon, 0);
	lv_obj_center(speed_btn_icon);
	update_speed_button();

	// The overflow menu, mirroring the repeat button on the right: queue and
	// details in an iOS-style popover next to the button.
	lv_obj_t *more_btn = lv_btn_create(player_controls_buttons);
	more_btn_obj = more_btn;
	lv_obj_set_ignore_layout(more_btn, true);
	lv_obj_set_size(more_btn, 56, 56);
	lv_obj_set_style_bg_opa(more_btn, 0, 0);
	lv_obj_set_style_shadow_width(more_btn, 0, 0);
	lv_obj_add_event_cb(more_btn, more_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_align(more_btn, LV_ALIGN_RIGHT_MID, 0, 0);
	lv_obj_set_ext_click_area(more_btn, CORNER_BTN_EXT_CLICK);

	lv_obj_t *more_icon = lv_image_create(more_btn);
	more_btn_icon = more_icon;
	lv_image_set_src(more_icon, &icon_ellipsis_vertical);
	lv_obj_add_style(more_icon, &theme_style_icon, 0);
	lv_obj_set_style_image_recolor(more_icon, lv_color_make(150, 150, 150), 0);
	lv_obj_set_style_image_recolor_opa(more_icon, LV_OPA_COVER, 0);
	lv_obj_center(more_icon);

	// No button chrome on prev/next: they sit on top of the blurred artwork,
	// and plain glyphs read better there than filled boxes.
	lv_obj_t *prev_btn = lv_btn_create(player_controls_buttons);
	prev_btn_obj = prev_btn;
	lv_obj_set_size(prev_btn, 76, 76);
	lv_obj_set_style_bg_opa(prev_btn, 0, 0);
	lv_obj_set_style_shadow_width(prev_btn, 0, 0);
	prev_icon = lv_image_create(prev_btn);
	lv_image_set_src(prev_icon, &icon_skip_back);
	lv_obj_add_style(prev_icon, &theme_style_icon, 0);
	lv_obj_center(prev_icon);

	lv_obj_add_event_cb(prev_btn, prev_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_style_opa(prev_btn, LV_OPA_40, LV_STATE_DISABLED); // see apply_connecting()

	// Play/pause: a white disc, with the glyph carrying the colour.
	play_btn = lv_btn_create(player_controls_buttons);
	lv_obj_set_size(play_btn, 84, 84);
	lv_obj_set_style_radius(play_btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(play_btn, lv_color_white(), 0); // repainted by set_over_cover
	lv_obj_set_style_bg_opa(play_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_shadow_width(play_btn, 0, 0);
	lv_obj_add_event_cb(play_btn, play_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_style_opa(play_btn, LV_OPA_40, LV_STATE_DISABLED);

	play_btn_icon = lv_image_create(play_btn);
	lv_obj_center(play_btn_icon);
	apply_playback_status(AUDIO_STATUS_STOPPED); // start on the play glyph

	lv_obj_t *next_btn = lv_btn_create(player_controls_buttons);
	next_btn_obj = next_btn;
	lv_obj_set_size(next_btn, 76, 76);
	lv_obj_set_style_bg_opa(next_btn, 0, 0);
	lv_obj_set_style_shadow_width(next_btn, 0, 0);
	next_icon = lv_image_create(next_btn);
	lv_image_set_src(next_icon, &icon_skip_forward);
	lv_obj_add_style(next_icon, &theme_style_icon, 0);
	lv_obj_center(next_icon);

	lv_obj_add_event_cb(next_btn, next_btn_event_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_style_opa(next_btn, LV_OPA_40, LV_STATE_DISABLED);

	// Album art: a square as wide as the screen, flush against the top edge
	// (this page hides the status bar, see switch_screen). The picture is
	// centre-cropped to fill it rather than letterboxed. Sizes were worked out
	// at the top of this function, before the controls were laid out.
	cover_panel = lv_obj_create(player_screen);
	// Dragging the artwork to the right pushes the player back off screen.
	player_sheet_attach_drag(cover_panel, false);
	// Waveform stretches the panel down over the top of the controls, where the
	// taller shape of the track can reach: presses there go to the slider.
	lv_obj_set_adv_hittest(cover_panel, true);
	lv_obj_set_size(cover_panel, cover_size, cover_size);
	lv_obj_align(cover_panel, LV_ALIGN_TOP_MID, 0, 0);
	lv_obj_set_style_bg_color(cover_panel, theme()->cover_bg, 0);
	lv_obj_set_style_border_width(cover_panel, 0, 0);
	lv_obj_set_style_radius(cover_panel, 0, 0);
	lv_obj_set_style_pad_all(cover_panel, 0, 0);
	lv_obj_set_scrollable(cover_panel, false);

	// The live badge, top right over the artwork: the one thing that has to be
	// legible at a glance is that this is not a file being played but a
	// broadcast going past. Red because that is what a live indicator is, and
	// deliberately not the accent colour -- it says something about the
	// stream, not about the theme.
	live_badge = lv_label_create(cover_panel);
	lv_label_set_text(live_badge, tr("player_live"));
	lv_obj_set_style_text_font(live_badge, &font_ui_18, 0);
	lv_obj_set_style_text_color(live_badge, lv_color_white(), 0);
	lv_obj_set_style_bg_color(live_badge, lv_color_make(224, 27, 36), 0); // Adwaita red
	lv_obj_set_style_bg_opa(live_badge, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(live_badge, 6, 0);
	lv_obj_set_style_pad_hor(live_badge, 10, 0);
	lv_obj_set_style_pad_ver(live_badge, 5, 0);
	lv_obj_align(live_badge, LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
	lv_obj_set_hidden(live_badge, true);

	// The Qobuz mark, in the same corner and for the same reason: say where
	// what is playing comes from. It is the white-outlined image, legible even
	// over a black cover, and is not recoloured (theme_style_icon would turn
	// it into a solid square).
	qobuz_badge = lv_image_create(cover_panel);
	lv_image_set_src(qobuz_badge, &icon_qobuz_badge);
	lv_obj_align(qobuz_badge, LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
	lv_obj_set_hidden(qobuz_badge, true);

	// Same corner, same size: the marks replace each other instead of sitting
	// side by side, and update_qobuz_badge() decides which.
	tidal_badge = lv_image_create(cover_panel);
	lv_image_set_src(tidal_badge, &icon_tidal_badge);
	lv_obj_align(tidal_badge, LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
	lv_obj_set_hidden(tidal_badge, true);

	// And the third, same corner and same size as the other two.
	podcast_badge = lv_image_create(cover_panel);
	lv_image_set_src(podcast_badge, &icon_podcast_badge);
	lv_obj_align(podcast_badge, LV_ALIGN_TOP_RIGHT, -BADGE_INSET, badge_top());
	lv_obj_set_hidden(podcast_badge, true);

	// Shown while there is no artwork for the current track.
	cover_placeholder_icon = lv_image_create(cover_panel);
	lv_image_set_src(cover_placeholder_icon, &icon_music_note);
	lv_obj_add_style(cover_placeholder_icon, &theme_style_text_dim, 0);
	lv_obj_set_style_image_recolor(cover_placeholder_icon, theme()->text_secondary, 0);
	lv_obj_set_style_image_recolor_opa(cover_placeholder_icon, LV_OPA_COVER, 0);
	lv_obj_center(cover_placeholder_icon);

	cover_img = lv_image_create(cover_panel);
	lv_obj_center(cover_img);
	lv_obj_set_hidden(cover_img, true);

	// ---------------------------------------------------------------------
	// Waveform: the blurred sleeve behind the whole screen, and everything else
	// laid out over it.
	//
	// The background is a child of the page rather than of the artwork, so it
	// reaches under the controls as well; the panel that carries the rest is a
	// child of the artwork, so it travels with the sheet. Nothing on either
	// takes a press: the surface under them is what the player is pushed shut
	// by, and the buttons that do take presses are moved here from elsewhere.
	// ---------------------------------------------------------------------
	studio_bg = lv_image_create(player_screen);
	lv_obj_set_ignore_layout(studio_bg, true);
	lv_obj_set_size(studio_bg, cfg->screen_width, cfg->screen_height);
	lv_obj_set_pos(studio_bg, 0, 0);
	// COVER and not STRETCH: the blurred copy is asked for at the shape of the
	// screen, but between a change of arrangement and the picture that follows
	// it the one on hand is still the old shape, and stretching that is a
	// visibly squashed sleeve.
	lv_image_set_inner_align(studio_bg, LV_IMAGE_ALIGN_COVER);
	lv_obj_set_clickable(studio_bg, false);
	lv_obj_set_hidden(studio_bg, true);
	lv_obj_move_background(studio_bg);

	studio_box_w = cover_size;
	studio_box_h = (int)cfg->screen_height - STUDIO_CONTROLS_H - 2 * (menu_gap - PLAYER_MENU_GAP);
	if (studio_box_h < cover_size) {
		studio_box_h = cover_size;
	}
	studio_box = lv_obj_create(cover_panel);
	lv_obj_remove_style_all(studio_box);
	lv_obj_set_size(studio_box, studio_box_w, studio_box_h);
	lv_obj_set_pos(studio_box, 0, 0);
	lv_obj_set_scrollable(studio_box, false);
	lv_obj_set_clickable(studio_box, false);
	lv_obj_set_hidden(studio_box, true);

	studio_head = lv_obj_create(studio_box);
	lv_obj_remove_style_all(studio_head);
	lv_obj_set_size(studio_head, cover_size - 2 * STUDIO_MARGIN, STUDIO_NAMES_H);
	lv_obj_set_scrollable(studio_head, false);
	lv_obj_set_clickable(studio_head, false);

	studio_text_col = lv_obj_create(studio_head);
	lv_obj_remove_style_all(studio_text_col);
	lv_obj_set_size(studio_text_col, cover_size - 4 * STUDIO_MARGIN, LV_SIZE_CONTENT);
	lv_obj_align(studio_text_col, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_flex_flow(studio_text_col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(studio_text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(studio_text_col, 4, 0);
	lv_obj_set_style_text_align(studio_text_col, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_scrollable(studio_text_col, false);
	lv_obj_set_clickable(studio_text_col, false);

	pulse_init(studio_box);

	studio_quality = lv_obj_create(studio_box);
	lv_obj_remove_style_all(studio_quality);
	lv_obj_set_flex_flow(studio_quality, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(studio_quality, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(studio_quality, 8, 0);
	lv_obj_set_scrollable(studio_quality, false);
	lv_obj_set_clickable(studio_quality, false);

	// No theme_style_icon here: the four quality marks carry their own colours,
	// which is how the track lists draw them, and a recolour to the text colour
	// flattens all four into the same grey glyph.
	studio_quality_icon = lv_image_create(studio_quality);

	lyrics_build();

	// Last, so it is above the artwork: an invisible strip exactly where the
	// status bar would be, owning the pull-down that opens the control centre.
	lv_obj_t *panel_edge = lv_obj_create(player_screen);
	lv_obj_remove_style_all(panel_edge);
	lv_obj_set_size(panel_edge, cfg->screen_width, cfg->top_bar_height);
	lv_obj_set_pos(panel_edge, 0, 0);
	lv_obj_set_scrollable(panel_edge, false);
	lv_obj_set_clickable(panel_edge, true);
	lv_obj_add_event_cb(panel_edge, panel_edge_drag_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(panel_edge, panel_edge_drag_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(panel_edge, panel_edge_drag_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(panel_edge, panel_edge_drag_cb, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_move_foreground(panel_edge);

	lyrics_hint = edgehint_create_over_cover(player_screen, EDGEHINT_RIGHT);

	// R1 fork 1.5.5-beta1: the backdrop follows the theme -- washed towards
	// white in a light one, darkened in a dark one.
	cover_set_backdrop_light(!theme()->dark);

	// The status bar over the player, as it was left.
	bar_height = (int)cfg->top_bar_height;
	player_set_statusbar_always(config_get_int("screen", "statusbar_always", 0) != 0);

	// Whichever arrangement was left selected, now that every widget it moves
	// exists.
	int saved = (int)config_get_int("screen", "player_layout_alt", 0);
	// Any other number is an arrangement that is gone (R1 fork 1.5.7).
	layout_choice = saved == (int)PLAYER_LAYOUT_PULSE ? PLAYER_LAYOUT_PULSE : PLAYER_LAYOUT_STANDARD;
	cover_accent = config_get_bool("screen", "cover_accent", false);
	layout_studio_now = false; // apply_layout() below puts the standard one up first
	apply_layout();

	theme_register_refresh(player_refresh_theme);
}


