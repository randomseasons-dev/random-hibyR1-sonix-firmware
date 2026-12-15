#ifndef EDGEHINT_H
#define EDGEHINT_H

#include "lvgl/lvgl.h"

// R1 fork 1.5.5-beta2: "there is more this way": an arrow that slides off
// towards an edge and fades, once, when a page opens. Born as the Music page's
// "more below" chevron; now any page, any of three ways.
typedef enum { EDGEHINT_DOWN = 0, EDGEHINT_UP, EDGEHINT_RIGHT } edgehint_way_t;

#define EDGEHINT_TRAVEL 40 // how far it slides, in px

// Hidden until played. The caller aligns it where the slide starts. Presses go
// through it.
lv_obj_t *edgehint_create(lv_obj_t *parent, edgehint_way_t way);
// The same over artwork: a white arrow on a faint dark disc, so it reads on any
// picture.
lv_obj_t *edgehint_create_over_cover(lv_obj_t *parent, edgehint_way_t way);

void edgehint_play(lv_obj_t *hint);
void edgehint_stop(lv_obj_t *hint);

#endif
