#ifndef ICONPACKS_H
#define ICONPACKS_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl/lvgl.h"

// R1 fork 1.5.4: the tile icon packs. Minimal is
// two masks coloured with the theme's text and accent colours; Tiles is a
// pre-rendered rounded tile. Every tile picture goes through iconpacks_apply(),
// so changing the pack repaints every tile page at once.
// 0 was Line, the stock set, removed in 1.5.5-beta2: read as Minimal.
enum { ICONPACK_MINIMAL = 1, ICONPACK_TILES, ICONPACK_COUNT };

// Generated (iconpacks.c): the pack's pictures for a tile's icon_menu_* name,
// which is itself only a key, one clear pixel. False, with the picture itself
// in *main_out, for one the packs have no drawing of (brand logos).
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
// Called for each of those pages once its icons are repainted: the packs are not
// of one size. One listener, gridpage.c.
void iconpacks_on_grid_painted(void (*cb)(lv_obj_t *grid));

// For pages that hold their own icons (the rearrange lists).
typedef void (*iconpacks_refresh_cb_t)(void);
void iconpacks_register_refresh(iconpacks_refresh_cb_t cb);

#endif
