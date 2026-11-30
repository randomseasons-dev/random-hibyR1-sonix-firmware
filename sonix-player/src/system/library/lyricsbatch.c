#include "lyricsbatch.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/core/utils.h"
#include "src/system/library/library.h"
#include "src/system/library/lrclib.h"
#include "src/system/library/lyrics.h"
#include "src/system/net/wifi.h"
#include "src/system/playback/playlist.h"

// R1 fork. See lyricsbatch.h.

// One request a second at most.
#define BATCH_PAUSE_US 1000000
// How often the place reached is written down.
#define BATCH_SAVE_EVERY 25
// The file the place is kept in, at the root of the card. Not the settings
// file: that one belongs to the interface thread.
#define BATCH_POS_FILE ".sonix_lyrics_fetch"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static lyricsbatch_status_t status;
static volatile bool stop_wanted;

typedef struct {
	char **paths;
	int n, cap;
} path_list_t;

static bool collect_cb(const char *name, const char *path, const char *artist, void *user) {
	(void)name;
	(void)artist;
	path_list_t *l = user;
	if (!path || !path[0]) {
		return true;
	}
	if (l->n == l->cap) {
		int cap = l->cap ? l->cap * 2 : 256;
		char **grown = realloc(l->paths, (size_t)cap * sizeof(*grown));
		if (!grown) {
			return false;
		}
		l->paths = grown;
		l->cap = cap;
	}
	char *copy = strdup(path);
	if (!copy) {
		return false;
	}
	l->paths[l->n++] = copy;
	return true;
}

static void list_free(path_list_t *l) {
	for (int i = 0; i < l->n; i++) {
		free(l->paths[i]);
	}
	free(l->paths);
	l->paths = NULL;
	l->n = l->cap = 0;
}

static bool pos_file(char *out, size_t size) {
	const char *root = playlist_card_root();
	if (!root || !root[0]) {
		return false;
	}
	int n = snprintf(out, size, "%s/%s", root, BATCH_POS_FILE);
	return n > 0 && (size_t)n < size;
}

// "<track count> <index reached>", or nothing when there is no run to carry on.
static int pos_read(int total) {
	char path[600];
	if (!pos_file(path, sizeof(path))) {
		return 0;
	}
	FILE *f = fopen(path, "r");
	if (!f) {
		return 0;
	}
	int saved_total = -1, index = 0;
	if (fscanf(f, "%d %d", &saved_total, &index) != 2) {
		saved_total = -1;
	}
	fclose(f);
	if (saved_total != total || index < 0 || index >= total) {
		return 0; // another library, or the run was finished
	}
	return index;
}

static void pos_write(int total, int index) {
	char path[600], temp[620];
	if (!pos_file(path, sizeof(path))) {
		return;
	}
	snprintf(temp, sizeof(temp), "%s.part", path);
	FILE *f = fopen(temp, "w");
	if (!f) {
		return;
	}
	bool ok = fprintf(f, "%d %d\n", total, index) > 0;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(temp, path) != 0) {
		unlink(temp);
	}
}

static void pos_clear(void) {
	char path[600];
	if (pos_file(path, sizeof(path))) {
		unlink(path);
	}
}

static bool online(void) {
	wifi_status_t wifi;
	wifi_get_status(&wifi);
	return wifi.state == WIFI_STATE_CONNECTED && wifi.ip[0] != '\0';
}

// "<dir>/<file name without its extension>.lrc" exists.
static bool has_lrc(const char *path) {
	char lrc[1100];
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	const char *dot = strrchr(base, '.');
	size_t stem = dot && dot != base ? (size_t)(dot - path) : strlen(path);
	int n = snprintf(lrc, sizeof(lrc), "%.*s.lrc", (int)stem, path);
	if (n <= 0 || (size_t)n >= sizeof(lrc)) {
		return false;
	}
	struct stat st;
	return stat(lrc, &st) == 0;
}

typedef enum { ONE_SKIPPED, ONE_SAVED, ONE_NOT_FOUND, ONE_OFFLINE } one_result_t;

static one_result_t fetch_one(const char *path) {
	if (has_lrc(path)) {
		return ONE_SKIPPED; // an .lrc is what the player reads first: nothing to add
	}

	char title[256] = "", artist[256] = "", album[256] = "";
	library_track_names(path, title, sizeof(title), artist, sizeof(artist));
	library_track_album(path, album, sizeof(album));
	if ((!title[0] || !artist[0]) && !lrclib_names_from_path(path, title, sizeof(title), artist, sizeof(artist))) {
		return ONE_NOT_FOUND; // nothing to search with
	}

	// Lyrics the file already has: timed ones are kept as they are; plain ones
	// are only replaced by timed ones.
	lyrics_t have;
	memset(&have, 0, sizeof(have));
	bool found = lyrics_load(path, title, &have);
	bool synced = found && have.count > 0 && have.synced;
	bool plain = found && have.count > 0 && !have.synced;
	lyrics_free(&have);
	if (synced) {
		return ONE_SKIPPED;
	}

	long duration = library_track_duration(path);
	if (duration <= 0) {
		return ONE_NOT_FOUND; // no length to match a record against
	}

	lrclib_record_t *records = NULL;
	int count = 0;
	lrclib_result_t r = lrclib_search(title, artist, album, (int)duration, &records, &count);
	if (r == LRCLIB_NETWORK) {
		lrclib_free(records, count);
		return online() ? ONE_NOT_FOUND : ONE_OFFLINE;
	}

	one_result_t result = ONE_NOT_FOUND;
	int pick = lrclib_confident(records, count, (int)duration);
	if (pick >= 0 && (!plain || records[pick].synced) && lrclib_save(path, records[pick].text)) {
		result = ONE_SAVED;
	} else if (plain) {
		result = ONE_SKIPPED; // it keeps the plain words it had
	}
	lrclib_free(records, count);
	return result;
}

static void *worker(void *arg) {
	(void)arg;
	thread_be_background("lyrics fetch");

	path_list_t list = {NULL, 0, 0};
	library_for_each(LIBRARY_LIST_TRACKS, LIBRARY_FILTER_NONE, NULL, collect_cb, &list);

	int start = pos_read(list.n);
	pthread_mutex_lock(&lock);
	status.total = list.n;
	status.done = start;
	pthread_mutex_unlock(&lock);
	fprintf(stderr, "lyricsbatch: %d tracks, from %d\n", list.n, start);

	bool finished = true;
	for (int i = start; i < list.n; i++) {
		if (stop_wanted) {
			finished = false;
			pos_write(list.n, i);
			break;
		}
		if (!online()) {
			pthread_mutex_lock(&lock);
			status.no_wifi = true;
			pthread_mutex_unlock(&lock);
			finished = false;
			pos_write(list.n, i);
			break;
		}

		one_result_t r = fetch_one(list.paths[i]);
		if (r == ONE_OFFLINE) {
			pthread_mutex_lock(&lock);
			status.no_wifi = true;
			pthread_mutex_unlock(&lock);
			finished = false;
			pos_write(list.n, i); // this one again next time
			break;
		}

		pthread_mutex_lock(&lock);
		status.done = i + 1;
		if (r == ONE_SAVED) {
			status.saved++;
		} else if (r == ONE_NOT_FOUND) {
			status.not_found++;
		}
		pthread_mutex_unlock(&lock);

		if ((i + 1) % BATCH_SAVE_EVERY == 0) {
			pos_write(list.n, i + 1);
		}
		if (r != ONE_SKIPPED) {
			usleep(BATCH_PAUSE_US); // only after a request went out
		}
	}
	if (finished) {
		pos_clear();
	}

	pthread_mutex_lock(&lock);
	fprintf(stderr, "lyricsbatch: %s, %d saved, %d not found\n", finished ? "done" : "stopped", status.saved,
			status.not_found);
	status.running = false;
	pthread_mutex_unlock(&lock);
	list_free(&list);
	return NULL;
}

bool lyricsbatch_start(void) {
	if (!online()) {
		return false;
	}
	pthread_mutex_lock(&lock);
	if (status.running) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	memset(&status, 0, sizeof(status));
	status.running = true;
	stop_wanted = false;
	pthread_mutex_unlock(&lock);

	pthread_t thread;
	if (pthread_create(&thread, NULL, worker, NULL) != 0) {
		pthread_mutex_lock(&lock);
		status.running = false;
		pthread_mutex_unlock(&lock);
		return false;
	}
	pthread_detach(thread);
	return true;
}

void lyricsbatch_stop(void) { stop_wanted = true; }

void lyricsbatch_get(lyricsbatch_status_t *out) {
	pthread_mutex_lock(&lock);
	*out = status;
	pthread_mutex_unlock(&lock);
}
