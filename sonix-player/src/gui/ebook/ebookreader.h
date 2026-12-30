#ifndef EBOOKREADER_H
#define EBOOKREADER_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

extern lv_obj_t *ebookreader_screen;

// How the text is set and how a book behaves, as pages of their own: the same
// rows the menu over a book has.
extern lv_obj_t *ebooktext_screen;
extern lv_obj_t *ebooklook_screen;

void ebookreader_init(gui_config_t *cfg);

// Opens `path` and shows it at wherever it was left off. The book stays open
// for as long as this screen is up and is closed -- arenas, ZIP and fonts --
// the moment it is left.
void ebookreader_open(const char *path);

// The same, but landing at a place somebody named instead of where the reading
// was left: what the bookmarks page opens a book with.
// Whether a place in this book is kept, and the chapter it is in.
bool ebookreader_saved_place(const char *path, uint32_t *spine);

void ebookreader_open_at(const char *path, uint32_t spine, uint32_t block, uint32_t offset);

// The player's sheet is over the page, or has gone from it: the arrow and the
// status bar are the sheet's meanwhile. Nothing happens when no book is open.
void ebookreader_covered(bool covered);

#endif /* EBOOKREADER_H */
