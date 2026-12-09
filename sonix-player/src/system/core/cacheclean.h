#ifndef SONIX_CACHECLEAN_H
#define SONIX_CACHECLEAN_H

// R1 fork 1.4.12: the throw-away caches on the card are cleared once after a
// firmware update.
//
// Only what the player rebuilds by itself goes: the cover thumbnails, the
// waveform shapes, the Qobuz and podcast cover pictures and the Game Boy game
// index. The music library (library.db, with favourites, play counts and the
// queue), audiobook progress, podcast subscriptions, presets, fonts and logs
// are never touched.
//
// The version is remembered in <card>/.local/cache-version. Call once at
// startup, after sysinfo_load() and before anything opens one of the caches.
void cacheclean_after_update(const char *sd_root);

#endif
