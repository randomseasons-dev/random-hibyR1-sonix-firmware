#include "envelope.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/audio/audio.h"
#include "src/system/core/utils.h"
#include "src/system/decode/decode.h"
#include "src/system/decode/sndfile.h"

#define CHUNK_FRAMES 4096
// As in waveform.c, where the reasons are.
#define QUIET_MS 3000
#define QUIET_POLL_US (250 * 1000)
#define DROP_STEP (1024L * 1024L)
#define DROP_MARGIN (256L * 1024L)

// One reading every 50 ms. A track too long for the room takes them further
// apart: past about nine minutes.
#define STEP_US 50000u
#define MAX_POINTS 10880

// The file on the card: a table of who is where, then places of one size, used
// round and round, the oldest going first.
#define PULSE_MAGIC 0x53504E53u // "SNPS"
#define PULSE_VERSION 1
#define PLACES 200
#define PLACE_BYTES 32768 // MAX_POINTS * 3 and a little

typedef struct {
	uint64_t key;
	uint32_t points;
	uint32_t step_us;
	uint32_t top[ENVELOPE_BANDS]; // the loudest of each band
	uint32_t sum;				  // of the readings, against a half-written place
} place_t;

typedef struct {
	uint32_t magic, version, places, next;
} head_t;

typedef struct {
	char path[1024];
	uint32_t points; // ready, from the start
	uint32_t step_us;
	uint32_t top[ENVELOPE_BANDS];
	uint8_t *levels; // MAX_POINTS * 3, or NULL
} envelope_t;

static char cache_path[512];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static bool worker_running;
static char wanted[1024];
static char settled[1024]; // the track whose question is done with, either way
static envelope_t now;

static uint64_t fnv(uint64_t h, const void *data, size_t len) {
	const unsigned char *p = data;
	for (size_t i = 0; i < len; i++) {
		h ^= p[i];
		h *= 1099511628211ull;
	}
	return h;
}

// What the track is called, how big it is and when it was written, so a file
// replaced by another is read again. Never 0, which marks an empty place.
static uint64_t path_key(const char *path) {
	uint64_t h = fnv(1469598103934665603ull, path, strlen(path));
	struct stat st;
	if (stat(path, &st) == 0) {
		uint64_t size = (uint64_t)st.st_size, when = (uint64_t)st.st_mtime;
		h = fnv(h, &size, sizeof(size));
		h = fnv(h, &when, sizeof(when));
	}
	return h ? h : 1;
}

static uint32_t sum_of(const uint8_t *data, size_t len) {
	uint32_t s = 2166136261u;
	for (size_t i = 0; i < len; i++) {
		s = (s ^ data[i]) * 16777619u;
	}
	return s;
}

static long place_at(int i) { return (long)(sizeof(head_t) + sizeof(place_t) * PLACES) + (long)i * PLACE_BYTES; }

static bool head_good(const head_t *h) {
	return h->magic == PULSE_MAGIC && h->version == PULSE_VERSION && h->places == PLACES && h->next < PLACES;
}

static bool cache_load(uint64_t key, uint8_t *levels, place_t *out) {
	FILE *f = cache_path[0] ? fopen(cache_path, "rb") : NULL;
	if (!f) {
		return false;
	}
	bool found = false;
	head_t head;
	if (fread(&head, sizeof(head), 1, f) == 1 && head_good(&head)) {
		for (int i = 0; i < PLACES && !found; i++) {
			place_t p;
			if (fread(&p, sizeof(p), 1, f) != 1) {
				break;
			}
			if (p.key != key || p.points == 0 || p.points > MAX_POINTS || p.step_us == 0) {
				continue;
			}
			size_t bytes = (size_t)p.points * ENVELOPE_BANDS;
			if (fseek(f, place_at(i), SEEK_SET) != 0 || fread(levels, 1, bytes, f) != bytes ||
				sum_of(levels, bytes) != p.sum) {
				break;
			}
			*out = p;
			found = true;
		}
	}
	fclose(f);
	return found;
}

static void cache_store(const place_t *place, const uint8_t *levels) {
	if (!cache_path[0]) {
		return;
	}
	head_t head;
	FILE *f = fopen(cache_path, "r+b");
	if (f && (fread(&head, sizeof(head), 1, f) != 1 || !head_good(&head))) {
		fclose(f);
		f = NULL;
	}
	if (!f) {
		f = fopen(cache_path, "w+b");
		if (!f) {
			return;
		}
		head = (head_t){PULSE_MAGIC, PULSE_VERSION, PLACES, 0};
		place_t empty;
		memset(&empty, 0, sizeof(empty));
		bool ok = fwrite(&head, sizeof(head), 1, f) == 1;
		for (int i = 0; i < PLACES && ok; i++) {
			ok = fwrite(&empty, sizeof(empty), 1, f) == 1;
		}
		if (!ok) {
			fclose(f);
			unlink(cache_path);
			return;
		}
	}
	// The readings first and the row that points at them last.
	int i = (int)head.next;
	size_t bytes = (size_t)place->points * ENVELOPE_BANDS;
	if (fseek(f, place_at(i), SEEK_SET) == 0 && fwrite(levels, 1, bytes, f) == bytes && fflush(f) == 0 &&
		fseek(f, (long)(sizeof(head_t) + sizeof(place_t) * (size_t)i), SEEK_SET) == 0 &&
		fwrite(place, sizeof(*place), 1, f) == 1) {
		head.next = (uint32_t)((i + 1) % PLACES);
		if (fseek(f, 0, SEEK_SET) == 0) {
			fwrite(&head, sizeof(head), 1, f);
		}
	}
	fclose(f);
}

static bool still_wanted(const char *path) {
	pthread_mutex_lock(&lock);
	bool same = strcmp(wanted, path) == 0;
	pthread_mutex_unlock(&lock);
	return same;
}

static bool wait_for_quiet(const char *path) {
	for (;;) {
		if (!still_wanted(path)) {
			return false;
		}
		if (audio_quiet_ms() >= QUIET_MS) {
			return true;
		}
		usleep(QUIET_POLL_US);
	}
}

// One reading: an amplitude, 0..32767, as its square root, which leaves the
// quiet passages most of the steps.
static uint8_t pack_level(uint64_t power, uint32_t count) {
	uint32_t rms = count ? (uint32_t)utils_isqrt64(power / count) : 0;
	uint32_t v = utils_isqrt32(rms * 4); // the samples below are halved
	return (uint8_t)(v > 255 ? 255 : v);
}

// 1: read to the end. 0: nothing to read here, ever. -1: the question changed or
// the audio side wanted the card.
static int build(const char *path, uint8_t *levels, place_t *out) {
	decode_format_t format = decode_detect_format(path);
	if (format == DECODE_FORMAT_UNKNOWN && sndfile_available()) {
		format = DECODE_FORMAT_SNDFILE; // a plain WAV, as in waveform.c
	}
	decoder_t *dec = format == DECODE_FORMAT_UNKNOWN ? NULL : decoder_open(path, format);
	if (!dec) {
		return 0;
	}
	uint64_t total = decoder_total_pcm_frames(dec);
	int channels = decoder_channels(dec);
	int rate = decoder_sample_rate(dec);
	if (decoder_passthrough(dec) || total == 0 || channels <= 0 || rate < 4000) {
		decoder_close(dec);
		return 0;
	}
	short *buffer = malloc((size_t)CHUNK_FRAMES * (size_t)channels * sizeof(short));
	if (!buffer) {
		decoder_close(dec);
		return 0;
	}

	// Every sample is not needed to tell how loud it is: a hi-res file is read
	// two, four or eight frames apart.
	uint32_t skip = 1;
	while (rate / (int)skip > 50000) {
		skip *= 2;
	}

	uint64_t step = (uint64_t)rate * STEP_US / 1000000u;
	if (total / step >= MAX_POINTS) {
		step = total / MAX_POINTS + 1;
	}
	out->step_us = (uint32_t)(step * 1000000u / (uint64_t)rate);
	memset(out->top, 0, sizeof(out->top));

	// The file's pages are handed back behind the read (see waveform.c).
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

	uint64_t power[ENVELOPE_BANDS] = {0, 0, 0};
	uint32_t counted = 0, points = 0;
	uint64_t done = 0, edge = step;
	// Two simple low-pass filters, at about 220 and 2000 Hz: under the first is
	// the low band, between them the middle, over the second the high one.
	// Their memories carry eight bits below the point.
	int32_t low = 0, mid = 0;
	uint32_t phase = 0;
	int result = 1;

	while (done < total && points < MAX_POINTS) {
		if (!still_wanted(path) || audio_quiet_ms() < 0) {
			result = -1;
			break;
		}
		uint64_t got = decoder_read_pcm_frames_s16(dec, CHUNK_FRAMES, buffer);
		if (got == 0) {
			break;
		}
		uint32_t frames = (uint32_t)got;
		uint32_t before = points;
		uint32_t f = phase;
		for (; f < frames; f += skip) {
			const short *q = buffer + (size_t)f * (size_t)channels;
			int32_t x = channels > 1 ? ((int32_t)q[0] + q[1]) / 2 : q[0];
			low += ((x * 256) - low) / 32;
			mid += ((x * 256) - mid) / 4;
			int32_t l = low / 512, m = (mid - low) / 512, h = (x * 256 - mid) / 512;
			power[ENVELOPE_LOW] += (uint64_t)((int64_t)l * l);
			power[ENVELOPE_MID] += (uint64_t)((int64_t)m * m);
			power[ENVELOPE_HIGH] += (uint64_t)((int64_t)h * h);
			counted++;
			if (done + f + skip >= edge && points < MAX_POINTS) {
				for (int b = 0; b < ENVELOPE_BANDS; b++) {
					uint8_t v = pack_level(power[b], counted);
					levels[points * ENVELOPE_BANDS + (uint32_t)b] = v;
					if (v > out->top[b]) {
						out->top[b] = v;
					}
					power[b] = 0;
				}
				counted = 0;
				points++;
				edge += step;
			}
		}
		// Where the next chunk's first frame to look at is.
		phase = f - frames;
		done += got;

		if (fd >= 0 && span > 0) {
			off_t upto = span_at + (off_t)((double)done / (double)total * (double)span) - DROP_MARGIN;
			if (upto - given >= DROP_STEP) {
				posix_fadvise(fd, span_at, upto - span_at, POSIX_FADV_DONTNEED);
				given = upto;
			}
		}

		// What is ready can be used at once.
		if (points > before) {
			pthread_mutex_lock(&lock);
			if (strcmp(now.path, path) == 0 && now.levels == levels) {
				now.points = points;
				now.step_us = out->step_us;
				memcpy(now.top, out->top, sizeof(now.top));
			}
			pthread_mutex_unlock(&lock);
		}
	}

	if (fd >= 0) {
		if (span > 0) {
			posix_fadvise(fd, span_at, span, POSIX_FADV_DONTNEED);
		}
		close(fd);
	}
	free(buffer);
	decoder_close(dec);
	out->points = points;
	return result < 0 ? -1 : points > 0 ? 1 : 0;
}

static void *worker_main(void *arg) {
	(void)arg;
	thread_be_background("envelope");

	for (;;) {
		char path[sizeof(wanted)];
		pthread_mutex_lock(&lock);
		while (strcmp(wanted, settled) == 0) {
			pthread_cond_wait(&wake, &lock);
		}
		snprintf(path, sizeof(path), "%s", wanted);
		// Not settled any more, whatever it was: turned away from this one and back
		// to the last, the last has to be fetched again.
		settled[0] = '\0';
		// Only this thread replaces the readings, and only under the lock; the
		// page reads them under it too.
		now.path[0] = '\0';
		now.points = 0;
		if (!path[0]) {
			free(now.levels);
			now.levels = NULL;
			settled[0] = '\0';
			pthread_mutex_unlock(&lock);
			continue;
		}
		if (!now.levels) {
			now.levels = malloc((size_t)MAX_POINTS * ENVELOPE_BANDS);
		}
		uint8_t *levels = now.levels;
		if (levels) {
			snprintf(now.path, sizeof(now.path), "%s", path);
		}
		pthread_mutex_unlock(&lock);

		int outcome = 0;
		if (levels) {
			place_t place;
			memset(&place, 0, sizeof(place));
			uint64_t key = path_key(path);
			if (cache_load(key, levels, &place)) {
				outcome = 1;
			} else if (!wait_for_quiet(path)) {
				outcome = -1;
			} else {
				outcome = build(path, levels, &place);
				if (outcome == 1) {
					place.key = key;
					place.sum = sum_of(levels, (size_t)place.points * ENVELOPE_BANDS);
					cache_store(&place, levels);
				}
			}
			if (outcome == 1) {
				pthread_mutex_lock(&lock);
				now.points = place.points;
				now.step_us = place.step_us;
				memcpy(now.top, place.top, sizeof(now.top));
				pthread_mutex_unlock(&lock);
			}
		}
		if (outcome < 0) {
			continue; // asked again from the top: the same track, or another
		}
		pthread_mutex_lock(&lock);
		snprintf(settled, sizeof(settled), "%s", path);
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

void envelope_set_cache_dir(const char *sd_root) {
	cache_path[0] = '\0';
	if (!sd_root || !sd_root[0]) {
		return;
	}
	char dir[480];
	snprintf(dir, sizeof(dir), "%s/.local", sd_root);
	mkdir(dir, 0777);
	snprintf(cache_path, sizeof(cache_path), "%s/pulse.dat", dir);
}

void envelope_want(const char *path) {
	if (!path) {
		path = "";
	}
	pthread_mutex_lock(&lock);
	if (strcmp(wanted, path) != 0) {
		snprintf(wanted, sizeof(wanted), "%s", path);
		if (!worker_running) {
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

bool envelope_at(double seconds, uint8_t out[ENVELOPE_BANDS]) {
	memset(out, 0, ENVELOPE_BANDS);
	if (seconds < 0) {
		return false;
	}
	bool known = false;
	pthread_mutex_lock(&lock);
	if (now.levels && now.points > 0 && now.step_us > 0 && strcmp(now.path, wanted) == 0) {
		uint32_t i = (uint32_t)(seconds * 1000000.0 / now.step_us);
		if (i < now.points) {
			const uint8_t *v = now.levels + (size_t)i * ENVELOPE_BANDS;
			for (int b = 0; b < ENVELOPE_BANDS; b++) {
				// A band with next to nothing in it is not blown up to full height.
				uint32_t top = now.top[b] < 24 ? 24 : now.top[b];
				uint32_t n = (uint32_t)v[b] * 255u / top;
				out[b] = (uint8_t)(n > 255 ? 255 : n);
			}
			known = true;
		}
	}
	pthread_mutex_unlock(&lock);
	return known;
}
