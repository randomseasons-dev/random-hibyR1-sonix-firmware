#ifndef GUI_UTILS_H
#define GUI_UTILS_H

#include "lvgl/lvgl.h"
#include "src/gui/shell/gui.h"

void switch_screen(lv_obj_t *target_screen);
void screen_history_reset(void); // forget the back-stack (back goes to the menu)
void switch_screen_no_history(lv_obj_t *target_screen); // load without recording
void switch_screen_return_to(lv_obj_t *target_screen); // discard newer history and load

// Attach the iOS-style interactive swipe-back to a page surface (a screen or
// a scrollable list/container that swallows presses): the page follows the
// finger rightward, showing the previous page underneath.
void switcher_attach_back_gesture(lv_obj_t *screen);

// True during (and for the tap at the end of) a swipe-back drag. Click
// handlers check it, so the release of a drag doesn't also activate the row
// or button it happens to land on -- the same contract as
// player_sheet_drag_active().
bool switcher_back_drag_active(void);
void back_btn_cb(lv_event_t *e);
void switch_screen_cb(lv_event_t *e);
void back_btn_init(gui_config_t *cfg);

// Lets one page take the back chevron for itself. While `screen` is the active
// one, `handler` runs before the chevron does anything: returning true means it
// dealt with the press (put up a question, say) and the page stays; returning
// false lets the chevron leave as usual.
//
// Set once at page construction, one per screen. Registering the same screen
// again replaces its guard.
void switcher_set_back_guard(lv_obj_t *screen, bool (*handler)(void));

// The guard's preview: answers "would going back stay on this page?" without
// changing anything. The swipe-back uses it to choose what to draw underneath
// the dragged page.
void switcher_set_back_guard_peek(lv_obj_t *screen, bool (*peek)(void));

// True while the player sheet is open: parks the chevron higher, in the
// artwork's corner, instead of on the (hidden) title row.
void back_btn_player_mode(bool in_player);

// True while the status bar stays up over the player as well: the chevron
// there goes under the bar, as on every other page, and back_btn_centre_y()
// says so to whatever lines up with it.
void back_btn_player_below_bar(bool below);

// True while the open player shows a loaded cover: the chevron sits on the
// artwork there, in `ink`, which the player picks to read on it.
void back_btn_over_cover(bool over_cover, lv_color_t ink);

// The chevron in `color` while `screen` is the page on screen, for a page that
// paints itself in a colour of its own and needs the arrow to stay readable on
// it. Pass false with the same screen to give the chevron back its theme
// colour; a call naming another screen than the one recorded changes nothing.
void back_btn_tint_on_screen(lv_obj_t *screen, bool on, lv_color_t color);

// Horizontal offset for the chevron, so it can ride whatever is being
// dragged (the player sheet's slide uses it; the page swipe-back does its
// own). 0 puts it back in place.
void back_btn_translate(int32_t x);

// Where the chevron's middle sits while the player is open, from the top of the
// screen. For a page that wants to put something of its own on the same line as
// the way back -- the player's Studio arrangement puts the ellipsis there.
int back_btn_centre_y(void);
int back_btn_centre_x(void);

// Re-asserts the chevron's visibility against the page actually on screen:
// hidden on the main menu and the scan pages, shown everywhere else. Cheap and
// idempotent, and called from every animation-completion path, since otherwise
// an unlucky ordering can paint the chevron on the main menu for a frame.
void back_btn_sync_visibility(void);

// Removes the chevron entirely until it is put back. For a page where touch
// does not belong to LVGL -- Gearboy while a game runs: the arrow would only be
// drawn, since the screen belongs to the emulator at that moment.
void back_btn_force_hidden(bool hidden);

// Hides the chevron while `screen` is the page on screen, for a page that puts
// up a full-screen dialog with its own close button: two ways out drawn side by
// side, one of them leaving the page rather than the dialog. Scoped to the
// page, so the player sheet slid over it and every other page still show the
// chevron. Pass false with the same screen to put it back; a call naming a
// different screen than the one recorded leaves the record alone.
void back_btn_hide_on_screen(lv_obj_t *screen, bool hidden);

// Suspends the drag-to-go-back gesture. For a page that owns the whole panel
// and needs horizontal touch for itself: a Lua app running full screen, where
// a sideways drag is the app's input, not a request to leave.
void back_gesture_blocked(bool blocked);

// Marks `screen` as having been opened from the player's own menu: backing
// out of it reopens the player instead of just popping the history. Cleared
// automatically once consumed, on any jump to the main menu, and by
// screen_history_reset(); pass NULL to clear by hand.
void switcher_set_player_return(lv_obj_t *screen);

// R1 fork 1.4.2: swipe up from the bottom edge to go home (the main menu).
// The strip, in pixels from the bottom of the panel, where the swipe starts.
// The games keep their own touch out of it.
// R1 fork 1.4.4: 36 (was 24) -- the panel often reports the first contact a
// little above where the finger really is, and a press counted just outside
// the strip was a swipe silently ignored. Only an upward swipe uses it; a tap
// here still reaches the page.
#define SWITCHER_HOME_EDGE_PX 36
// An object carrying this flag, and everything inside it, never starts the
// swipe: the on-screen keyboard's tray.
#define SWITCHER_NO_HOME_FLAG LV_OBJ_FLAG_USER_1
// Hooks the swipe onto the touch input. Once, at startup.
void switcher_attach_home_swipe(lv_indev_t *indev);
// Goes home now, as the swipe does: closes the player sheet, asks first on a
// page that asks before leaving (see switcher_back_guard_asks), does nothing
// on the main menu or a page without a chevron. UI thread only.
void switcher_go_home(void);
// True while a page's guard is being asked by the way home, so that a page that
// is left after its question knows where to (R1 fork 1.5.7).
bool switcher_is_going_home(void);
// Marks `screen` as a page whose back guard asks before a mode is taken down;
// the swipe home runs that guard instead of leaving past it.
void switcher_back_guard_asks(lv_obj_t *screen);

#endif
