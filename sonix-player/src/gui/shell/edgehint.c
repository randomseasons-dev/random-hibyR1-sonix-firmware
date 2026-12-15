// R1 fork 1.5.5-beta2: the sliding arrow (see edgehint.h).
#include "src/gui/shell/edgehint.h"

#include <stdint.h>

#include "src/gui/shell/icons.h"
#include "src/gui/shell/theme.h"

#define HINT_DELAY_MS 150 // long enough for the page to be seen first
#define HINT_MS 450
#define DISC_PAD 8

static void fade(lv_obj_t *hint, int32_t moved) {
	int32_t left = EDGEHINT_TRAVEL - moved;
	lv_obj_set_style_image_opa(hint, (lv_opa_t)(left * LV_OPA_COVER / EDGEHINT_TRAVEL), 0);
	// Nothing to fade without a disc: its radius is set only with one.
	if (lv_obj_get_style_radius(hint, 0) != 0) {
		lv_obj_set_style_bg_opa(hint, (lv_opa_t)(left * LV_OPA_40 / EDGEHINT_TRAVEL), 0);
	}
}

static void exec_cb(void *obj, int32_t moved) {
	lv_obj_t *hint = obj;
	switch ((edgehint_way_t)(intptr_t)lv_obj_get_user_data(hint)) {
	case EDGEHINT_UP:
		lv_obj_set_style_translate_y(hint, -moved, 0);
		break;
	case EDGEHINT_RIGHT:
		lv_obj_set_style_translate_x(hint, moved, 0);
		break;
	default:
		lv_obj_set_style_translate_y(hint, moved, 0);
		break;
	}
	fade(hint, moved);
}

static void done_cb(lv_anim_t *a) { lv_obj_set_hidden((lv_obj_t *)a->var, true); }

lv_obj_t *edgehint_create(lv_obj_t *parent, edgehint_way_t way) {
	lv_obj_t *hint = lv_image_create(parent);
	lv_image_set_src(hint, way == EDGEHINT_UP      ? &icon_chevron_up
						   : way == EDGEHINT_RIGHT ? &icon_chevron_right
												   : &icon_chevron_down);
	lv_obj_set_user_data(hint, (void *)(intptr_t)way);
	lv_obj_add_style(hint, &theme_style_icon, 0);
	lv_obj_set_clickable(hint, false);
	// Floating: on its way out it leaves the screen, and a child past the edge
	// would make the page itself scrollable for the length of the slide.
	lv_obj_set_floating(hint, true);
	lv_obj_set_hidden(hint, true);
	return hint;
}

lv_obj_t *edgehint_create_over_cover(lv_obj_t *parent, edgehint_way_t way) {
	lv_obj_t *hint = edgehint_create(parent, way);
	lv_obj_set_style_image_recolor(hint, lv_color_white(), 0);
	lv_obj_set_style_bg_color(hint, lv_color_black(), 0);
	lv_obj_set_style_radius(hint, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_pad_all(hint, DISC_PAD, 0);
	return hint;
}

void edgehint_stop(lv_obj_t *hint) {
	if (hint) {
		lv_anim_delete(hint, exec_cb);
		lv_obj_set_hidden(hint, true);
	}
}

void edgehint_play(lv_obj_t *hint) {
	if (!hint) {
		return;
	}
	lv_anim_delete(hint, exec_cb);
	exec_cb(hint, 0);
	lv_obj_set_hidden(hint, false);
	lv_obj_move_foreground(hint);

	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, hint);
	lv_anim_set_exec_cb(&a, exec_cb);
	lv_anim_set_values(&a, 0, EDGEHINT_TRAVEL);
	lv_anim_set_delay(&a, HINT_DELAY_MS);
	lv_anim_set_duration(&a, HINT_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_set_completed_cb(&a, done_cb);
	lv_anim_start(&a);
}
