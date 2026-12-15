#ifndef ICONPACKS_H
#define ICONPACKS_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.4: the tile icon packs. Line is the original artwork; Minimal is
// two masks coloured with the theme's text and accent colours; Tiles is a
// pre-rendered rounded tile. Every tile picture goes through iconpacks_apply(),
// so changing the pack repaints every tile page at once.
enum { ICONPACK_LINE = 0, ICONPACK_MINIMAL, ICONPACK_TILES, ICONPACK_COUNT };

// Generated (iconpacks.c): the pack's pictures for a Line icon. False, with the
// Line icon itself in *main_out, when the pack has no drawing of it (brand
// logos) or the pack is Line.
bool iconpacks_lookup(const lv_image_dsc_t *line, int pack, const lv_image_dsc_t **main_out,
					  const lv_image_dsc_t **accent_out);

int iconpacks_current(void);
// Saves the choice and repaints every registered tile page.
void iconpacks_set(int pack);

// Shows `line` on `icon` in the current pack. `scale` is LV_SCALE_NONE for the
// tile pages; the rearrange lists pass their own. The icon remembers `line`.
void iconpacks_apply(lv_obj_t *icon, const lv_image_dsc_t *line, uint32_t scale);

// A tile page whose tiles' first child is the icon: repainted on a pack or
// theme change.
void iconpacks_register_grid(lv_obj_t *grid);

// For pages that hold their own icons (the rearrange lists).
typedef void (*iconpacks_refresh_cb_t)(void);
void iconpacks_register_refresh(iconpacks_refresh_cb_t cb);

#endif
