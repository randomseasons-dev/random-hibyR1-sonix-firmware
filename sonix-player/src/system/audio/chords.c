#include "chords.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/system/audio/audio.h"
#include "src/system/core/utils.h"
#include "src/system/decode/decode.h"
#include "src/system/decode/sndfile.h"

#define CHUNK_FRAMES 4096
#define QUIET_MS 3000
#define QUIET_POLL_US (250 * 1000)
#define DROP_STEP (1024L * 1024L)
#define DROP_MARGIN (256L * 1024L)
#define SHOW_EVERY_S 30 // of the song: what is known so far is given out
#define HEADER "sonix chords 1"

static char cache_dir[512];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static bool worker_running;
static char wanted[1024];
static char settled[1024];
static unsigned serial;

static struct {
	char path[1024];
	chords_state_t state;
	int count;
	chord_t list[CHORDS_MAX];
} now;

static uint64_t fnv(uint64_t h, const void *data, size_t len) {
	const unsigned char *p = data;
	for (size_t i = 0; i < len; i++) {
		h ^= p[i];
		h *= 1099511628211ull;
	}
	return h;
}

// The file's name, size and time, so that it is known again in another folder.
// What is not a file of its own -- a track inside a larger one -- goes by the
// whole of what it is called.
static bool cache_file(const char *path, char *out, size_t size) {
	if (!cache_dir[0]) {
		return false;
	}
	uint64_t h = 1469598103934665603ull;
	struct stat st;
	if (stat(path, &st) == 0) {
		const char *slash = strrchr(path, '/');
		const char *name = slash ? slash + 1 : path;
		uint64_t bytes = (uint64_t)st.st_size, when = (uint64_t)st.st_mtime;
		h = fnv(h, name, strlen(name));
		h = fnv(h, &bytes, sizeof(bytes));
		h = fnv(h, &when, sizeof(when));
	} else {
		h = fnv(h, path, strlen(path));
	}
	int n = snprintf(out, size, "%s/%016llx.txt", cache_dir, (unsigned long long)h);
	return n > 0 && (size_t)n < size;
}

// "<ms> <chord>" a line between the header and "end"; without the last line it
// was not written whole and does not count.
static bool cache_load(const char *path, chord_t *list, int *count) {
	char file[600];
	FILE *f = cache_file(path, file, sizeof(file)) ? fopen(file, "r") : NULL;
	if (!f) {
		return false;
	}
	char line[64];
	bool whole = false;
	int n = 0;
	if (fgets(line, sizeof(line), f) && strncmp(line, HEADER, strlen(HEADER)) == 0) {
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "end", 3) == 0) {
				whole = true;
				break;
			}
			unsigned ms, chord;
			if (sscanf(line, "%u %u", &ms, &chord) != 2 || chord > CHORD_NONE || n >= CHORDS_MAX ||
				(n > 0 && ms <= list[n - 1].ms)) {
				break;
			}
			list[n].ms = ms;
			list[n].chord = (uint8_t)chord;
			n++;
		}
	}
	fclose(f);
	*count = whole ? n : 0;
	return whole;
}

static void cache_store(const char *path, const chord_t *list, int count) {
	char file[600], part[610];
	if (!cache_file(path, file, sizeof(file))) {
		return;
	}
	mkdir(cache_dir, 0777);
	snprintf(part, sizeof(part), "%s.part", file);
	FILE *f = fopen(part, "w");
	if (!f) {
		return;
	}
	bool ok = fprintf(f, HEADER "\n") > 0;
	for (int i = 0; i < count && ok; i++) {
		ok = fprintf(f, "%u %u %s\n", (unsigned)list[i].ms, (unsigned)list[i].chord, chords_name(list[i].chord, false)) > 0;
	}
	ok = ok && fprintf(f, "end\n") > 0;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(part, file) != 0) {
		unlink(part);
	}
}

static bool still_wanted(const char *path) {
	pthread_mutex_lock(&lock);
	bool same = strcmp(wanted, path) == 0;
	pthread_mutex_unlock(&lock);
	return same;
}

static bool wait_for_quiet(const char *path) {
	while (still_wanted(path)) {
		if (audio_quiet_ms() >= QUIET_MS) {
			return true;
		}
		usleep(QUIET_POLL_US);
	}
	return false;
}

static void give(const char *path, chords_state_t state, const chord_t *list, int count) {
	pthread_mutex_lock(&lock);
	snprintf(now.path, sizeof(now.path), "%s", path);
	now.state = state;
	now.count = count;
	if (count > 0) {
		memcpy(now.list, list, (size_t)count * sizeof(*list));
	}
	serial++;
	pthread_mutex_unlock(&lock);
}

static uint32_t clock_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

// A song with a chord here and there in it has none worth showing.
static int enough(const chord_t *list, int count, uint32_t end_ms) {
	uint64_t held = 0;
	for (int i = 0; i < count; i++) {
		uint32_t to = i + 1 < count ? list[i + 1].ms : end_ms;
		if (list[i].chord != CHORD_NONE && to > list[i].ms) {
			held += to - list[i].ms;
		}
	}
	return held * 4 >= end_ms ? count : 0;
}

// 1: listened to the end. 0: nothing to listen to here, ever. -1: the question
// changed or the music wanted the card.
static int listen(const char *path, chord_t *list, int *count) {
	decode_format_t format = decode_detect_format(path);
	if (format == DECODE_FORMAT_UNKNOWN && sndfile_available()) {
		format = DECODE_FORMAT_SNDFILE; // a plain WAV
	}
	decoder_t *dec = format == DECODE_FORMAT_UNKNOWN ? NULL : decoder_open(path, format);
	if (!dec) {
		return 0;
	}
	uint64_t total = decoder_total_pcm_frames(dec);
	int channels = decoder_channels(dec);
	int rate = decoder_sample_rate(dec);
	bool fit = !decoder_passthrough(dec) && total > 0 && channels > 0 && rate >= 8000 && total / (uint64_t)rate < 30 * 60;
	chordfind_t *cf = fit ? chordfind_new(rate, channels) : NULL;
	short *buffer = cf ? malloc((size_t)CHUNK_FRAMES * (size_t)channels * sizeof(short)) : NULL;
	if (!buffer) {
		chordfind_free(cf);
		decoder_close(dec);
		return 0;
	}

	// The file's pages are handed back behind the read.
	char file[600];
	double begin = 0.0, end = 1.0;
	int fd = -1;
	off_t span_at = 0, span = 0, given = 0;
	if (decoder_source_span(dec, file, sizeof(file), &begin, &end)) {
		struct stat st;
		fd = open(file, O_RDONLY | O_CLOEXEC);
		if (fd >= 0 && fstat(fd, &st) == 0) {
			span_at = (off_t)(begin * (double)st.st_size);
			span = (off_t)((end - begin) * (double)st.st_size);
			given = span_at;
		}
	}

	uint32_t began = clock_ms();
	uint32_t shown = 0;
	uint64_t done = 0;
	int result = 1;
	while (done < total) {
		if (!still_wanted(path) || audio_quiet_ms() < 0) {
			result = -1;
			break;
		}
		uint64_t got = decoder_read_pcm_frames_s16(dec, CHUNK_FRAMES, buffer);
		if (got == 0) {
			break;
		}
		if (!chordfind_feed(cf, buffer, (uint32_t)got)) {
			result = 0;
			break;
		}
		done += got;

		if (fd >= 0 && span > 0) {
			off_t upto = span_at + (off_t)((double)done / (double)total * (double)span) - DROP_MARGIN;
			if (upto - given >= DROP_STEP) {
				posix_fadvise(fd, span_at, upto - span_at, POSIX_FADV_DONTNEED);
				given = upto;
			}
		}
		uint32_t seconds = chordfind_seconds(cf);
		if (seconds >= shown + SHOW_EVERY_S) {
			shown = seconds;
			*count = enough(list, chordfind_result(cf, list, CHORDS_MAX, false), seconds * 1000);
			if (*count > 0 && still_wanted(path)) {
				give(path, CHORDS_BUSY, list, *count);
			}
		}
	}
	if (result == 1) {
		uint32_t length = (uint32_t)(done * 1000u / (uint64_t)rate);
		*count = enough(list, chordfind_result(cf, list, CHORDS_MAX, true), length);
		fprintf(stderr, "chords: %d changes in %u s of music, %u ms\n", *count, length / 1000, clock_ms() - began);
	}

	if (fd >= 0) {
		if (span > 0) {
			posix_fadvise(fd, span_at, span, POSIX_FADV_DONTNEED);
		}
		close(fd);
	}
	free(buffer);
	chordfind_free(cf);
	decoder_close(dec);
	return result;
}

static void *worker_main(void *arg) {
	(void)arg;
	thread_be_background("chords");
	static chord_t list[CHORDS_MAX];

	for (;;) {
		char path[sizeof(wanted)];
		pthread_mutex_lock(&lock);
		while (strcmp(wanted, settled) == 0) {
			pthread_cond_wait(&wake, &lock);
		}
		snprintf(path, sizeof(path), "%s", wanted);
		settled[0] = '\0';
		pthread_mutex_unlock(&lock);
		if (!path[0]) {
			continue; // nothing wanted: what was found last is kept
		}

		int count = 0;
		int outcome = 1;
		if (!cache_load(path, list, &count)) {
			give(path, CHORDS_BUSY, NULL, 0);
			outcome = wait_for_quiet(path) ? listen(path, list, &count) : -1;
			if (outcome == 1) {
				cache_store(path, list, count);
			}
		}
		if (outcome < 0) {
			continue; // asked again from the top: the same file, or another
		}
		give(path, outcome == 1 ? CHORDS_DONE : CHORDS_CANNOT, list, outcome == 1 ? count : 0);
		pthread_mutex_lock(&lock);
		snprintf(settled, sizeof(settled), "%s", path);
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

void chords_set_cache_dir(const char *sd_root) {
	cache_dir[0] = '\0';
	if (!sd_root || !sd_root[0]) {
		return;
	}
	char dir[480];
	snprintf(dir, sizeof(dir), "%s/.local", sd_root);
	mkdir(dir, 0777);
	snprintf(cache_dir, sizeof(cache_dir), "%s/chords", dir);
}

void chords_want(const char *path) {
	if (!path) {
		path = "";
	}
	pthread_mutex_lock(&lock);
	if (strcmp(wanted, path) != 0) {
		snprintf(wanted, sizeof(wanted), "%s", path);
		if (path[0] && !worker_running) {
			pthread_t thread;
			if (pthread_create(&thread, NULL, worker_main, NULL) == 0) {
				pthread_detach(thread);
				worker_running = true;
			}
		}
		pthread_cond_signal(&wake);
	}
	pthread_mutex_unlock(&lock);
}

unsigned chords_serial(void) {
	pthread_mutex_lock(&lock);
	unsigned s = serial;
	pthread_mutex_unlock(&lock);
	return s;
}

chords_state_t chords_get(const char *path, chord_t *out, int max, int *count) {
	chords_state_t state = CHORDS_IDLE;
	*count = 0;
	pthread_mutex_lock(&lock);
	if (path && path[0] && strcmp(now.path, path) == 0) {
		state = now.state;
		*count = now.count < max ? now.count : max;
		memcpy(out, now.list, (size_t)*count * sizeof(*out));
	}
	pthread_mutex_unlock(&lock);
	return state;
}

const char *chords_name(unsigned chord, bool flats) {
	static const char *const SHARP[24] = {"C",	"C#",  "D",	 "D#",	"E",  "F",	"F#",  "G",	 "G#",	"A",  "A#",	 "B",
										  "Cm", "C#m", "Dm", "D#m", "Em", "Fm", "F#m", "Gm", "G#m", "Am", "A#m", "Bm"};
	static const char *const FLAT[24] = {"C",  "Db",  "D",	"Eb",  "E",	 "F",  "Gb",  "G",	"Ab",  "A",	 "Bb",	"B",
										 "Cm", "Dbm", "Dm", "Ebm", "Em", "Fm", "Gbm", "Gm", "Abm", "Am", "Bbm", "Bm"};
	return chord < CHORD_NONE ? (flats ? FLAT : SHARP)[chord] : "";
}

bool chords_in_flats(const chord_t *list, int count) {
	// How many of the changes belong to each major key, by the six chords it is
	// mostly played with.
	static const uint8_t OF_KEY[6] = {0, 5, 7, 12 + 2, 12 + 4, 12 + 9};
	int best = -1, key = 0;
	for (int k = 0; k < 12; k++) {
		int hits = 0;
		for (int i = 0; i < count; i++) {
			if (list[i].chord == CHORD_NONE) {
				continue;
			}
			for (int d = 0; d < 6; d++) {
				int root = (OF_KEY[d] + k) % 12;
				if (list[i].chord == (OF_KEY[d] >= 12 ? 12 + root : root)) {
					hits++;
				}
			}
		}
		if (hits > best) {
			best = hits;
			key = k;
		}
	}
	return key == 5 || key == 10 || key == 3 || key == 8 || key == 1;
}
