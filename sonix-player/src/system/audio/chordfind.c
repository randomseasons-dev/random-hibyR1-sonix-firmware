#include "chordfind.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// How it goes, in the order it happens:
//
//   1. the sound is mixed to one channel and brought down to about 5.5 kHz,
//      which keeps everything up to the top of a guitar's neck;
//   2. every 0.19 s, a spectrum of the last 0.74 s, read in thirds of a
//      semitone over six octaves;
//   3. what stands out from its surroundings, at the pitch the recording is
//      tuned to, explained as notes that each bring their overtones;
//   4. the notes folded into two sets of twelve, the bass and the rest, and
//      compared with the 24 chords;
//   5. the most likely run of chords over the whole song, where changing costs
//      something, so a passing note does not make a chord.

#define FFT_N 4096
#define FFT_HALF (FFT_N / 2)
#define HOP 1024
#define SEMITONES 72
#define BANDS (SEMITONES * 3)
#define LOW_NOTE 28 // the lowest string of a bass
#define NOTES 56
#define PARTIALS 8
#define PARTIAL_FALL 0.45f
#define NOTE_STEPS 6
#define AROUND 20		// bands either side a peak is measured against
#define TUNE_FRAMES 110 // about 20 s, before the first is read for its notes
#define BASS_WEIGHT 0.5f
#define NONE_SCORE 0.97f
#define CHANGE_COST 6.0f
#define SCORE_GAIN 12.0f
#define SCORE_STEP 150.0f // a score as a byte
#define STATES (CHORD_NONE + 1)
#define SILENCE 0.004f // of the loudest spectrum so far
#define FRAMES_MAX 12000 // some 35 minutes

#define PI_F 3.14159265358979f

struct chordfind {
	int channels, step, taps;
	float rate; // after the step down
	float *fir;
	float *line; // the filter's memory, taps long, written twice over
	int line_at, until_next;

	float ring[FFT_N]; // the last FFT_N samples
	int ring_at, until_frame;

	float window[FFT_N];
	float cs[FFT_HALF], sn[FFT_HALF]; // e^(-2 pi i k / FFT_N)
	float re[FFT_HALF], im[FFT_HALF], mag[FFT_HALF + 1];

	int first[BANDS], count[BANDS]; // the lines of the spectrum in each band
	float *weight[BANDS];
	float *weights;

	float atoms[SEMITONES][NOTES];
	float gram[NOTES][NOTES];

	float *held; // the first TUNE_FRAMES spectra
	int held_count;
	float tune_re, tune_im;
	float top; // the loudest band so far

	uint8_t *scores; // STATES a frame
	int frames, room;
};

// Nothing, full, full, nothing.
static float trapezoid(const float *t, float v) {
	if (v <= t[0] || v >= t[3]) {
		return 0.0f;
	}
	if (v < t[1]) {
		return (v - t[0]) / (t[1] - t[0]);
	}
	return v <= t[2] ? 1.0f : (t[3] - v) / (t[3] - t[2]);
}

static void make_atoms(chordfind_t *cf) {
	for (int n = 0; n < NOTES; n++) {
		float g = 1.0f;
		for (int h = 1; h <= PARTIALS; h++, g *= PARTIAL_FALL) {
			float p = (float)n + 12.0f * log2f((float)h);
			int i = (int)p;
			float f = p - (float)i;
			if (i + 1 < SEMITONES) {
				cf->atoms[i][n] += (1.0f - f) * g;
				cf->atoms[i + 1][n] += f * g;
			}
		}
		float sum = 0.0f;
		for (int i = 0; i < SEMITONES; i++) {
			sum += cf->atoms[i][n] * cf->atoms[i][n];
		}
		sum = 1.0f / sqrtf(sum);
		for (int i = 0; i < SEMITONES; i++) {
			cf->atoms[i][n] *= sum;
		}
	}
	for (int a = 0; a < NOTES; a++) {
		for (int b = 0; b < NOTES; b++) {
			float sum = 0.0f;
			for (int i = 0; i < SEMITONES; i++) {
				sum += cf->atoms[i][a] * cf->atoms[i][b];
			}
			cf->gram[a][b] = sum;
		}
	}
}

// Each band is a triangle around its pitch, a third of a semitone to either
// side or one line of the spectrum, whichever is wider.
static bool make_bands(chordfind_t *cf) {
	float line = cf->rate / (float)FFT_N;
	for (int pass = 0; pass < 2; pass++) {
		int used = 0;
		for (int b = 0; b < BANDS; b++) {
			float note = (float)LOW_NOTE + ((float)b - 1.0f) / 3.0f;
			float centre = 440.0f * powf(2.0f, (note - 69.0f) / 12.0f);
			float wide = centre * (powf(2.0f, 1.0f / 36.0f) - 1.0f) * 2.0f;
			if (wide < line) {
				wide = line;
			}
			int from = (int)((centre - wide) / line) + 1;
			int to = (int)((centre + wide) / line);
			if (from < 0) {
				from = 0;
			}
			if (to > FFT_HALF) {
				to = FFT_HALF;
			}
			int n = to >= from ? to - from + 1 : 0;
			if (pass == 1) {
				cf->first[b] = from;
				cf->count[b] = n;
				cf->weight[b] = cf->weights + used;
				float sum = 0.0f;
				for (int k = 0; k < n; k++) {
					float d = 1.0f - fabsf((float)(from + k) * line - centre) / wide;
					cf->weight[b][k] = d > 0.0f ? d : 0.0f;
					sum += cf->weight[b][k];
				}
				for (int k = 0; k < n && sum > 0.0f; k++) {
					cf->weight[b][k] /= sum;
				}
			}
			used += n;
		}
		if (pass == 0) {
			cf->weights = malloc((size_t)(used + 1) * sizeof(float));
			if (!cf->weights) {
				return false;
			}
		}
	}
	return true;
}

chordfind_t *chordfind_new(int rate, int channels) {
	if (rate < 5000 || rate > 800000 || channels < 1 || channels > 32) {
		return NULL;
	}
	chordfind_t *cf = calloc(1, sizeof(*cf));
	if (!cf) {
		return NULL;
	}
	cf->channels = channels;
	cf->step = rate / 5500;
	if (cf->step < 1) {
		cf->step = 1;
	}
	cf->rate = (float)rate / (float)cf->step;
	cf->taps = cf->step * 12;
	cf->fir = malloc((size_t)cf->taps * sizeof(float));
	cf->line = calloc((size_t)cf->taps * 2, sizeof(float));
	cf->held = malloc((size_t)TUNE_FRAMES * BANDS * sizeof(float));
	if (!cf->fir || !cf->line || !cf->held || !make_bands(cf)) {
		chordfind_free(cf);
		return NULL;
	}

	// The low pass before the step down: a windowed sinc at 2300 Hz.
	float cut = 2300.0f / (float)rate;
	float sum = 0.0f;
	for (int i = 0; i < cf->taps; i++) {
		float x = (float)i - (float)(cf->taps - 1) / 2.0f;
		float s = fabsf(x) < 1e-4f ? 2.0f * cut : sinf(2.0f * PI_F * cut * x) / (PI_F * x);
		cf->fir[i] = s * (0.54f - 0.46f * cosf(2.0f * PI_F * (float)i / (float)(cf->taps - 1)));
		sum += cf->fir[i];
	}
	for (int i = 0; i < cf->taps; i++) {
		cf->fir[i] /= sum * 32768.0f;
	}
	cf->until_next = 1;
	// The first spectrum is centred on the first sample: half of it is the
	// silence before.
	cf->until_frame = FFT_HALF;

	for (int i = 0; i < FFT_N; i++) {
		cf->window[i] = 0.5f - 0.5f * cosf(2.0f * PI_F * (float)i / (float)(FFT_N - 1));
	}
	for (int i = 0; i < FFT_HALF; i++) {
		cf->cs[i] = cosf(2.0f * PI_F * (float)i / (float)FFT_N);
		cf->sn[i] = -sinf(2.0f * PI_F * (float)i / (float)FFT_N);
	}
	make_atoms(cf);
	return cf;
}

void chordfind_free(chordfind_t *cf) {
	if (!cf) {
		return;
	}
	free(cf->fir);
	free(cf->line);
	free(cf->held);
	free(cf->weights);
	free(cf->scores);
	free(cf);
}

// The magnitudes of the last FFT_N samples, by a complex transform of half the
// length.
static void spectrum(chordfind_t *cf) {
	float *re = cf->re, *im = cf->im;
	int bits = 0;
	while ((1 << bits) < FFT_HALF) {
		bits++;
	}
	for (int i = 0; i < FFT_HALF; i++) {
		int j = 0;
		for (int b = 0; b < bits; b++) {
			j |= ((i >> b) & 1) << (bits - 1 - b);
		}
		int a = 2 * i;
		re[j] = cf->ring[(cf->ring_at + a) % FFT_N] * cf->window[a];
		im[j] = cf->ring[(cf->ring_at + a + 1) % FFT_N] * cf->window[a + 1];
	}
	for (int len = 2; len <= FFT_HALF; len *= 2) {
		int half = len / 2;
		int stride = FFT_N / len;
		for (int k = 0; k < half; k++) {
			float wr = cf->cs[k * stride], wi = cf->sn[k * stride];
			for (int i = k; i < FFT_HALF; i += len) {
				int j = i + half;
				float tr = re[j] * wr - im[j] * wi;
				float ti = re[j] * wi + im[j] * wr;
				re[j] = re[i] - tr;
				im[j] = im[i] - ti;
				re[i] += tr;
				im[i] += ti;
			}
		}
	}
	cf->mag[0] = fabsf(re[0] + im[0]);
	cf->mag[FFT_HALF] = fabsf(re[0] - im[0]);
	for (int k = 1; k < FFT_HALF; k++) {
		int m = FFT_HALF - k;
		float er = 0.5f * (re[k] + re[m]), ei = 0.5f * (im[k] - im[m]);
		float or_ = 0.5f * (im[k] + im[m]), oi = -0.5f * (re[k] - re[m]);
		float x = er + or_ * cf->cs[k] - oi * cf->sn[k];
		float y = ei + or_ * cf->sn[k] + oi * cf->cs[k];
		cf->mag[k] = sqrtf(x * x + y * y);
	}
}

// The scores of the 24 chords and of none, for one spectrum.
static void score_frame(chordfind_t *cf, const float *bands, uint8_t *out) {
	float loud = 0.0f;
	for (int b = 0; b < BANDS; b++) {
		loud = bands[b] > loud ? bands[b] : loud;
	}
	if (loud <= 0.0f || loud < cf->top * SILENCE) {
		memset(out, 0, STATES);
		out[CHORD_NONE] = (uint8_t)(1.4f * SCORE_STEP);
		return;
	}

	// At the pitch of the recording, and over what surrounds it.
	float shift = cf->tune_re != 0.0f || cf->tune_im != 0.0f ? atan2f(cf->tune_im, cf->tune_re) * 3.0f / (2.0f * PI_F) : 0.0f;
	float at[BANDS];
	for (int b = 0; b < BANDS; b++) {
		float p = (float)b + shift;
		if (p <= 0.0f) {
			at[b] = bands[0];
		} else if (p >= (float)(BANDS - 1)) {
			at[b] = bands[BANDS - 1];
		} else {
			int i = (int)p;
			at[b] = bands[i] + (bands[i + 1] - bands[i]) * (p - (float)i);
		}
	}
	float peak[SEMITONES];
	memset(peak, 0, sizeof(peak));
	for (int b = 0; b < BANDS; b++) {
		float sum = 0.0f, squares = 0.0f;
		for (int d = -AROUND; d <= AROUND; d++) {
			int i = b + d;
			if (i < 0) {
				i = -i;
			}
			if (i >= BANDS) {
				i = 2 * (BANDS - 1) - i;
			}
			sum += at[i];
			squares += at[i] * at[i];
		}
		float mean = sum / (float)(2 * AROUND + 1);
		if (at[b] <= mean) {
			continue;
		}
		float var = squares / (float)(2 * AROUND + 1) - mean * mean;
		float spread = sqrtf(var > 0.0f ? var : 0.0f) + cf->top * 1e-4f;
		peak[b / 3] += (at[b] - mean) / spread * (b % 3 == 1 ? 1.0f : 0.5f);
	}

	// The notes that explain the peaks.
	float want[NOTES], note[NOTES];
	for (int n = 0; n < NOTES; n++) {
		float sum = 0.0f;
		for (int i = 0; i < SEMITONES; i++) {
			sum += peak[i] * cf->atoms[i][n];
		}
		want[n] = sum;
		note[n] = sum + 1e-9f;
	}
	for (int s = 0; s < NOTE_STEPS; s++) {
		float next[NOTES];
		for (int n = 0; n < NOTES; n++) {
			float sum = 1e-9f;
			for (int m = 0; m < NOTES; m++) {
				sum += note[m] * cf->gram[m][n];
			}
			next[n] = note[n] * want[n] / sum;
		}
		memcpy(note, next, sizeof(note));
	}

	static const float BASS[4] = {0.0f, 8.0f, 20.0f, 28.0f};
	static const float REST[4] = {14.0f, 22.0f, 44.0f, 54.0f};
	float low[12], high[12];
	memset(low, 0, sizeof(low));
	memset(high, 0, sizeof(high));
	for (int n = 0; n < NOTES; n++) {
		low[(n + LOW_NOTE) % 12] += note[n] * trapezoid(BASS, (float)n);
		high[(n + LOW_NOTE) % 12] += note[n] * trapezoid(REST, (float)n);
	}
	float ls = 1e-9f, hs = 1e-9f;
	for (int i = 0; i < 12; i++) {
		// The square root, so one loud note does not speak for the chord;
		// scaled to length one, which is the square root of the plain sum.
		ls += low[i];
		hs += high[i];
	}
	for (int i = 0; i < 12; i++) {
		low[i] = sqrtf(low[i] / ls);
		high[i] = sqrtf(high[i] / hs);
	}
	for (int c = 0; c < CHORD_NONE; c++) {
		int root = c % 12;
		float s = (high[root] + high[(root + (c < 12 ? 4 : 3)) % 12] + high[(root + 7) % 12]) * 0.57735f;
		s += BASS_WEIGHT * (low[root] + 0.35f * low[(root + 7) % 12]);
		float v = s * SCORE_STEP + 0.5f;
		out[c] = (uint8_t)(v > 255.0f ? 255.0f : v);
	}
	out[CHORD_NONE] = (uint8_t)(NONE_SCORE * SCORE_STEP);
}

static uint8_t *score_room(chordfind_t *cf) {
	if (cf->frames >= FRAMES_MAX) {
		return NULL;
	}
	if (cf->frames == cf->room) {
		int room = cf->room ? cf->room * 2 : 1024;
		uint8_t *more = realloc(cf->scores, (size_t)room * STATES);
		if (!more) {
			return NULL;
		}
		cf->scores = more;
		cf->room = room;
	}
	return cf->scores + (size_t)cf->frames * STATES;
}

static bool held_release(chordfind_t *cf) {
	for (int i = 0; i < cf->held_count; i++) {
		uint8_t *to = score_room(cf);
		if (!to) {
			return false;
		}
		score_frame(cf, cf->held + (size_t)i * BANDS, to);
		cf->frames++;
	}
	cf->held_count = 0;
	return true;
}

static bool frame_done(chordfind_t *cf) {
	spectrum(cf);
	float bands[BANDS];
	float third[3] = {0.0f, 0.0f, 0.0f};
	for (int b = 0; b < BANDS; b++) {
		float sum = 0.0f;
		const float *mag = cf->mag + cf->first[b];
		for (int k = 0; k < cf->count[b]; k++) {
			sum += mag[k] * cf->weight[b][k];
		}
		bands[b] = sum;
		third[b % 3] += sum;
		cf->top = sum > cf->top ? sum : cf->top;
	}
	// Which third of a semitone the notes sit on, over all of it so far: a song
	// is not always tuned to 440 Hz.
	cf->tune_re += third[1] - 0.5f * (third[0] + third[2]);
	cf->tune_im += 0.8660254f * (third[2] - third[0]);

	if (cf->held) {
		memcpy(cf->held + (size_t)cf->held_count * BANDS, bands, sizeof(bands));
		if (++cf->held_count < TUNE_FRAMES) {
			return true;
		}
		bool ok = held_release(cf);
		free(cf->held);
		cf->held = NULL;
		return ok;
	}
	uint8_t *to = score_room(cf);
	if (!to) {
		return false;
	}
	score_frame(cf, bands, to);
	cf->frames++;
	return true;
}

bool chordfind_feed(chordfind_t *cf, const short *samples, uint32_t frames) {
	for (uint32_t f = 0; f < frames; f++) {
		const short *q = samples + (size_t)f * (size_t)cf->channels;
		float x = cf->channels > 1 ? 0.5f * (float)((int)q[0] + q[1]) : (float)q[0];
		cf->line[cf->line_at] = x;
		cf->line[cf->line_at + cf->taps] = x;
		if (++cf->line_at == cf->taps) {
			cf->line_at = 0;
		}
		if (--cf->until_next > 0) {
			continue;
		}
		cf->until_next = cf->step;
		const float *in = cf->line + cf->line_at;
		float sum = 0.0f;
		for (int i = 0; i < cf->taps; i++) {
			sum += in[i] * cf->fir[i];
		}
		cf->ring[cf->ring_at] = sum;
		cf->ring_at = (cf->ring_at + 1) % FFT_N;
		if (--cf->until_frame == 0) {
			cf->until_frame = HOP;
			if (!frame_done(cf)) {
				return false;
			}
		}
	}
	return true;
}

uint32_t chordfind_seconds(const chordfind_t *cf) {
	return (uint32_t)((float)(cf->frames + cf->held_count) * (float)HOP / cf->rate);
}

int chordfind_result(chordfind_t *cf, chord_t *out, int max, bool last) {
	if (last && cf->held_count > 0 && !held_release(cf)) {
		return 0;
	}
	int n = cf->frames;
	if (n < 2 || max < 1) {
		return 0;
	}
	uint8_t *from = malloc((size_t)n * STATES);
	uint8_t *path = malloc((size_t)n);
	if (!from || !path) {
		free(from);
		free(path);
		return 0;
	}
	const float gain = SCORE_GAIN / SCORE_STEP;
	float sum[STATES];
	for (int s = 0; s < STATES; s++) {
		sum[s] = gain * (float)cf->scores[s];
	}
	for (int i = 1; i < n; i++) {
		int best = 0;
		for (int s = 1; s < STATES; s++) {
			best = sum[s] > sum[best] ? s : best;
		}
		float moved = sum[best] - CHANGE_COST;
		const uint8_t *score = cf->scores + (size_t)i * STATES;
		for (int s = 0; s < STATES; s++) {
			bool stay = sum[s] >= moved;
			from[(size_t)i * STATES + (size_t)s] = (uint8_t)(stay ? s : best);
			// Counted from the best, so that the sums stay small.
			sum[s] = (stay ? sum[s] : moved) - moved + gain * (float)score[s];
		}
	}
	int at = 0;
	for (int s = 1; s < STATES; s++) {
		at = sum[s] > sum[at] ? s : at;
	}
	for (int i = n - 1; i >= 0; i--) {
		path[i] = (uint8_t)at;
		if (i > 0) {
			at = from[(size_t)i * STATES + (size_t)at];
		}
	}
	free(from);

	int count = 0;
	for (int i = 0; i < n;) {
		int j = i + 1;
		while (j < n && path[j] == path[i]) {
			j++;
		}
		// One reading alone belongs to what was there before it.
		if ((j - i > 1 || count == 0) && (count == 0 || out[count - 1].chord != path[i])) {
			if (count == max) {
				break;
			}
			float ms = ((float)i - 0.5f) * (float)HOP * 1000.0f / cf->rate;
			out[count].ms = ms > 0.0f ? (uint32_t)ms : 0;
			out[count].chord = path[i];
			count++;
		}
		i = j;
	}
	free(path);
	return count;
}
