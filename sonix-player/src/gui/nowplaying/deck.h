#ifndef DECK_H
#define DECK_H

#include <stdbool.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.6-beta1: the Cards arrangement of the now-playing page.
//
// The song playing is a square card in front, solid but for its top and bottom
// edges, which dissolve. The song before it looks out above and the next one
// below, a little blurred. A finger swiping up brings the next card to the
// front, down the one before.
//
// Everything costly -- the dissolving edges, the shadow, the blur -- is made
// once per cover on a thread, never per frame: a swipe only moves finished
// pictures. Three songs are held at a time.
//
// UI thread only.

// Builds the (hidden) page inside `parent`. `step` is called once a swipe has
// brought another card to the front: +1 for the next song, -1 for the one
// before. It has to change the track and end in deck_track().
void deck_init(lv_obj_t *parent, void (*step)(int direction));

// The front card is `front` px square with its top at `top`; the page is
// `width` x `height` from the top left of the parent.
void deck_place(int width, int height, int front, int top);

// Up or away. Away frees the pictures.
void deck_show(bool on);

// The song playing, asked on every poll: cheap unless the song, the queue or
// the place in it has changed. `animate` slides when the new song is one of the
// two beside, as when a song ends or a button is pressed.
void deck_track(const char *path, bool animate);

// The cards with no artwork are painted in the theme's colours.
void deck_refresh_theme(void);

// One finger, as the artwork's events report it. `allowed` is whether a
// swipe may start now.
void deck_gesture(lv_event_t *e, bool allowed);

// What moves out to the left when the lyrics come in.
lv_obj_t *deck_object(void);

// Geometry shared with the page: how much smaller the cards behind are, and
// where everything sits, for a front card of `front` px.
#define DECK_FRONT_REF 336
#define DECK_BACK_REF 284
#define DECK_BESIDE_REF 95 // from the middle of the front card to the next one's
#define DECK_TOP_REF 85	   // from the top of the page to the front card

#endif
