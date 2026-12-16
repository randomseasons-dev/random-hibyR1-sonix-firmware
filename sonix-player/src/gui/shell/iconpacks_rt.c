// R1 fork 1.5.4: applying the tile icon packs (see iconpacks.h).
#include "src/gui/shell/iconpacks.h"

#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"

#define MAX_GRIDS 24
#define MAX_REFRESH 8

static int current = -1;
static lv_obj_t *grids[MAX_GRIDS];
static int grid_count;
static iconpacks_refresh_cb_t refresh_cbs[MAX_REFRESH];
static int refresh_count;
static bool theme_hooked;
static void (*grid_painted)(lv_obj_t *grid);

int iconpacks_current(void) {
	if (current < 0) {
		current = (int)config_get_int("ui", "icon_pack", ICONPACK_MINIMAL);
		if (current < ICONPACK_MINIMAL || current >= ICONPACK_COUNT) {
			current = ICONPACK_MINIMAL; // the removed Line set among them
		}
	}
	return current;
}

void iconpacks_apply(lv_obj_t *icon, const lv_image_dsc_t *line, uint32_t scale) {
	if (!icon || !line) {
		return;
	}
	lv_obj_set_user_data(icon, (void *)line);

	const lv_image_dsc_t *main_dsc = line;
	const lv_image_dsc_t *accent_dsc = NULL;
	int pack = iconpacks_current();
	bool drawn = iconpacks_lookup(line, pack, &main_dsc, &accent_dsc);

	lv_image_set_src(icon, main_dsc);
	// The picture drawn gives the box, the key being a single pixel.
	if (scale == LV_SCALE_NONE) {
		lv_obj_set_size(icon, (int32_t)main_dsc->header.w, (int32_t)main_dsc->header.h);
		lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CENTER);
	}
	lv_image_set_scale(icon, scale);

	bool minimal = drawn && pack == ICONPACK_MINIMAL;
	if (minimal) {
		lv_obj_set_style_image_recolor(icon, theme()->text_primary, 0);
		lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
	} else {
		lv_obj_set_style_image_recolor_opa(icon, LV_OPA_TRANSP, 0);
	}

	lv_obj_t *accent = lv_obj_get_child_count(icon) > 0 ? lv_obj_get_child(icon, 0) : NULL;
	if (minimal && accent_dsc) {
		if (!accent) {
			accent = lv_image_create(icon);
			lv_obj_set_clickable(accent, false);
			lv_obj_set_event_bubble(accent, true);
		}
		lv_image_set_src(accent, accent_dsc);
		lv_image_set_scale(accent, scale);
		lv_obj_set_style_image_recolor(accent, theme()->accent, 0);
		lv_obj_set_style_image_recolor_opa(accent, LV_OPA_COVER, 0);
		lv_obj_center(accent);
		lv_obj_set_hidden(accent, false);
	} else if (accent) {
		lv_obj_set_hidden(accent, true);
	}
}

static void repaint_all(void) {
	for (int g = 0; g < grid_count; g++) {
		lv_obj_t *grid = grids[g];
		uint32_t n = lv_obj_get_child_count(grid);
		for (uint32_t i = 0; i < n; i++) {
			lv_obj_t *tile = lv_obj_get_child(grid, (int32_t)i);
			lv_obj_t *icon = tile && lv_obj_get_child_count(tile) > 0 ? lv_obj_get_child(tile, 0) : NULL;
			const lv_image_dsc_t *line = icon ? lv_obj_get_user_data(icon) : NULL;
			if (line && lv_obj_check_type(icon, &lv_image_class)) {
				iconpacks_apply(icon, line, LV_SCALE_NONE);
			}
		}
		if (grid_painted) {
			grid_painted(grid);
		}
	}
	for (int i = 0; i < refresh_count; i++) {
		refresh_cbs[i]();
	}
}

// The Minimal pack takes its colours from the theme, so a theme change repaints.
static void theme_changed(void) {
	if (iconpacks_current() == ICONPACK_MINIMAL) {
		repaint_all();
	}
}

static void grid_deleted_cb(lv_event_t *e) {
	lv_obj_t *grid = lv_event_get_target(e);
	for (int i = 0; i < grid_count; i++) {
		if (grids[i] == grid) {
			grids[i] = grids[--grid_count];
			return;
		}
	}
}

void iconpacks_register_grid(lv_obj_t *grid) {
	if (!grid || grid_count >= MAX_GRIDS) {
		return;
	}
	for (int i = 0; i < grid_count; i++) {
		if (grids[i] == grid) {
			return;
		}
	}
	grids[grid_count++] = grid;
	lv_obj_add_event_cb(grid, grid_deleted_cb, LV_EVENT_DELETE, NULL);
	if (!theme_hooked) {
		theme_hooked = true;
		theme_register_refresh(theme_changed);
	}
}

void iconpacks_on_grid_painted(void (*cb)(lv_obj_t *grid)) { grid_painted = cb; }

void iconpacks_register_refresh(iconpacks_refresh_cb_t cb) {
	if (cb && refresh_count < MAX_REFRESH) {
		refresh_cbs[refresh_count++] = cb;
	}
}

void iconpacks_set(int pack) {
	if (pack < ICONPACK_MINIMAL || pack >= ICONPACK_COUNT || pack == iconpacks_current()) {
		return;
	}
	current = pack;
	config_set_int("ui", "icon_pack", pack);
	config_save();
	repaint_all();
}
