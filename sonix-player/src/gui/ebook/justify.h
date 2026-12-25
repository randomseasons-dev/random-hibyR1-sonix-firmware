#ifndef EBOOK_JUSTIFY_H
#define EBOOK_JUSTIFY_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl/lvgl.h"

// A paragraph with both edges straight (R1 fork 1.5.9).
//
// LVGL sets a line left, centred or right and nothing else, so this breaks the
// lines itself and shares what is left of each one out between its words. It is
// one object of a fixed size, measured as soon as it is made, which is what
// cutting a chapter into pages needs.

typedef struct {
	const char *text;
	uint32_t length; // bytes
	const lv_font_t *font;
} justify_run_t;

// Whether this text can be set here: letters that stand one after another from
// left to right. Arabic, Hebrew, Thai, Chinese and the like stay with LVGL.
bool justify_can(const char *text, uint32_t length);

// The runs are copied. `ends` says the text ends its paragraph, so the last
// line is left as it is. NULL without memory.
lv_obj_t *justify_create(lv_obj_t *parent, const justify_run_t *runs, uint32_t count, int32_t width, int32_t line_space,
						 lv_color_t colour, bool ends);
bool justify_is(const lv_obj_t *obj);
int32_t justify_height(const lv_obj_t *obj);

#endif /* EBOOK_JUSTIFY_H */
