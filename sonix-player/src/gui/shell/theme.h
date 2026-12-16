#ifndef THEME_H
#define THEME_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// The handful of colours the whole UI is built from. Two presets (dark and
// light) live in theme.c; everything on screen pulls from the active one.
typedef struct {
	lv_color_t screen_bg;	   // page background
	lv_color_t surface;		   // list rows, cards
	lv_color_t surface_pressed; // the same, while a finger is on it
	lv_color_t panel;		   // status bar and the player's control block
	lv_color_t cover_bg;	   // behind the artwork, when a track has none
	lv_color_t text_primary;
	lv_color_t text_secondary;
	lv_color_t accent;		   // the blue used for active things: buttons, chosen pills
	// R1 fork 1.5.2: the other active colours, each its own in a named theme
	// (the standard theme sets all three to the accent).
	lv_color_t fill;   // the filled part of sliders, progress bars and rings; now-playing marks
	lv_color_t toggle; // a switch that is on
	lv_color_t select; // the chosen tab, the chosen search pill
	// The accent as text or a small mark on this theme's pages and cards:
	// moved towards black or white as far as reading it takes (R1 fork 1.5.7).
	lv_color_t accent_text;
	bool dark;
} theme_palette_t;

// `color` moved towards black or white, whichever is away from `bg`, until it
// stands out from it by `tenths`/10 to 1 -- the contrast ratio the web measures
// text by: 45 for text, 30 for icons. Unchanged when it already does.
#define THEME_READ_TEXT 45
#define THEME_READ_ICON 30
lv_color_t theme_readable(lv_color_t color, lv_color_t bg, int tenths);

// The type to set on a filled shape: white, or near-black where white is lost.
lv_color_t theme_ink_on(lv_color_t bg);

// Shared styles. Widgets add these instead of setting colours themselves,
// which is what makes switching themes a one-liner: update the style, LVGL
// repaints everything using it.
extern lv_style_t theme_style_screen;
extern lv_style_t theme_style_panel;
extern lv_style_t theme_style_card;
extern lv_style_t theme_style_card_pressed;
extern lv_style_t theme_style_text;
extern lv_style_t theme_style_text_dim;
extern lv_style_t theme_style_icon;
extern lv_style_t theme_style_switch;
extern lv_style_t theme_style_switch_checked; // image_recolor for monochrome icons

// A plain accent-coloured fill. Anything that has to follow the accent colour
// without the page repainting it adds this instead of setting the colour by
// hand: the sliders' filled part, the pill buttons. A hand-set colour is a
// snapshot -- it keeps whichever accent was live when the page was built, and
// does not follow a later change.
extern lv_style_t theme_style_accent_bg;
extern lv_style_t theme_style_fill_bg; // R1 fork 1.5.2: palette fill, for slider fills and marks

// The unfilled part of a slider's track: the secondary text colour at low
// opacity, which reads as a quiet groove on both palettes.
extern lv_style_t theme_style_slider_track;

// Anything that can't be expressed as a style -- an icon recoloured at runtime,
// the blurred artwork behind the controls -- registers a callback here and gets
// called after every switch.
typedef void (*theme_refresh_cb_t)(void);
void theme_register_refresh(theme_refresh_cb_t cb);

// The ring that tells a slider's knob from what is behind it. In the dark
// theme a hairline of black is plenty; in the light one the cards are nearly
// white too, so a white knob needs a real grey outline not to vanish into
// them. Call it when the slider is built and from the page's theme-refresh
// callback -- the colour depends on the theme in force.
void theme_apply_slider_knob(lv_obj_t *slider);

// Builds the shared styles. Call once, before any screen is created.
void theme_init(void);

// Call with the page about to be put on screen. A theme, accent or tint change
// walks only the page the user is looking at; this is what walks a page that
// was hidden when the palette moved, and does nothing when it was not.
void theme_notify_screen_shown(lv_obj_t *screen);

const theme_palette_t *theme(void);
bool theme_is_dark(void);

// Switches between the two presets and repaints the UI.
void theme_toggle(void);

// The accent colour, chosen from a fixed set of presets (Appearance > Accent
// colour): 0 blue (default), 1 orange, 2 yellow, 3 green, 4 purple, 5 pink.
// Applies to both dark and light palettes, persists in the config.
#define THEME_ACCENT_COUNT 6
lv_color_t theme_accent_preset(int index);
int theme_get_accent(void);
void theme_set_accent(int index);

// Picks a specific theme rather than flipping; no-op when already active.
void theme_set_dark(bool dark);

// R1 fork 1.4.2: whole colour themes. STANDARD is the dark / light pair above;
// the others are fixed palettes of their own, each dark or light, with the
// user's accent. Choosing Dark or Light goes back to STANDARD. Kept in
// [ui] palette.
enum {
	THEME_PALETTE_STANDARD = 0,
	THEME_PALETTE_OLED,
	THEME_PALETTE_MIDNIGHT,
	THEME_PALETTE_FOREST,
	THEME_PALETTE_SEPIA,
	THEME_PALETTE_COUNT,
};
int theme_get_palette(void);
void theme_set_palette(int index);
// The page colour of a theme, for its swatch.
lv_color_t theme_palette_swatch(int index);

// The dynamic tint (Appearance > Dynamic tint): the neutral colours --
// backgrounds, cards, the status bar -- borrow the accent's hue, the way
// Material You colours a system from one seed. Each colour keeps its brightest
// channel, so a tinted surface stays at the level the preset put it at instead
// of drifting towards the accent's own; text and the monochrome icons are left
// alone entirely. Off by default, persists in the config.
bool theme_dynamic_tint(void);
void theme_set_dynamic_tint(bool on);

#endif // THEME_H
