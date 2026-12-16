// nftw
#define _GNU_SOURCE

#include "src/system/core/cacheclean.h"
#include "src/system/device/sysinfo.h"

#include <errno.h>
#include <stdbool.h>
#include <ftw.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define STAMP_NAME "cache-version"

// Single files under <card>/.local. The thumbnail database is SQLite: its
// journal files go with it, or a stale journal would be replayed into the new
// empty file.
static const char *const CACHE_FILES[] = {
	"thumbnails",
	"thumbnails-journal",
	"thumbnails-wal",
	"thumbnails-shm",
	"waveform.dat",
	"pulse.dat",
};

// Whole folders under <card>/.local, everything in them generated.
static const char *const CACHE_DIRS[] = {
	"qobuz-art",
	"podcast-art",
	"gearboy-cache",
};

static int removed;

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
	(void)ftw;
	if (type == FTW_NS || !(S_ISREG(st->st_mode) || S_ISLNK(st->st_mode) || S_ISDIR(st->st_mode))) {
		return 0;
	}
	if ((type == FTW_DP ? rmdir(path) : unlink(path)) == 0) {
		removed++;
	}
	return 0;
}

static void read_stamp(const char *path, char *out, size_t size) {
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	if (fgets(out, (int)size, f)) {
		out[strcspn(out, "\r\n")] = '\0';
	}
	fclose(f);
}

static bool write_stamp(const char *path, const char *version) {
	FILE *f = fopen(path, "w");
	if (!f) {
		return false;
	}
	bool ok = fprintf(f, "%s\n", version) > 0;
	if (fclose(f) != 0) {
		ok = false;
	}
	return ok;
}

void cacheclean_after_update(const char *sd_root) {
	const char *version = sysinfo_os_version();
	if (!sd_root || !sd_root[0] || !version || !version[0]) {
		return; // no card, or no version to compare with: nothing is decided
	}

	char local[400];
	if (snprintf(local, sizeof(local), "%s/.local", sd_root) >= (int)sizeof(local)) {
		return;
	}
	struct stat st;
	if (stat(local, &st) != 0 || !S_ISDIR(st.st_mode)) {
		// No .local yet: a fresh card, nothing old on it. The stamp is written
		// by the next start, once something has created the folder.
		return;
	}

	char stamp_path[460];
	snprintf(stamp_path, sizeof(stamp_path), "%s/%s", local, STAMP_NAME);
	char was[64];
	read_stamp(stamp_path, was, sizeof(was));
	if (strcmp(was, version) == 0) {
		return;
	}

	removed = 0;
	char path[520];
	for (size_t i = 0; i < sizeof(CACHE_FILES) / sizeof(CACHE_FILES[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", local, CACHE_FILES[i]);
		if (unlink(path) == 0) {
			removed++;
		}
	}
	for (size_t i = 0; i < sizeof(CACHE_DIRS) / sizeof(CACHE_DIRS[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", local, CACHE_DIRS[i]);
		if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
			// FTW_PHYS: links are removed, never followed. FTW_MOUNT: never
			// into another filesystem.
			nftw(path, remove_entry, 8, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
		}
	}

	bool stamped = write_stamp(stamp_path, version);
	fprintf(stderr, "cache: firmware %s (was %s): %d cache entries cleared%s\n", version, was[0] ? was : "unknown",
			removed, stamped ? "" : "; the version could not be written down");
}
