#include "src/engine/xfade.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TAB_BITS 10
#define TAB (1 << TAB_BITS) /* quarter-sine steps; the table has TAB + 1 entries */

/* The phase of a fade is a quarter turn (pi/2) in Q63: frame k of n is at k x floor(2^63 / n), so one division
 * gives every frame's phase (xfade_mix adds the step per frame), and frame k's is the same whichever way it was
 * reached. It falls short of the exact (pi/2) k/n by at most k units of 2^-63 of the quarter turn (2^-40 of it
 * for a 12 s fade at 384 kHz). The table index is its top TAB_BITS bits, the Q16 fraction between two entries
 * the 16 below them. */
#define QUARTER (UINT64_C(1) << 63)
#define FRAC_SHIFT (63 - TAB_BITS - 16)

static int32_t sine_q31[TAB + 1];
static bool sine_ready;

/* Built once with sin(); the per-frame path below is integer only. (Two threads racing here write the same
 * values.) */
static void build_table(void) {
	if (sine_ready) return;
	for (int j = 0; j <= TAB; j++) {
		double s = sin(1.57079632679489661923 * j / TAB);
		sine_q31[j] = j == TAB ? INT32_MAX : (int32_t)(s * 2147483647.0 + 0.5);
	}
	sine_ready = true;
}

/* sin of phase phi (QUARTER: pi/2) in Q31, by linear interpolation in the table. phi <= QUARTER. The table rises,
 * so an entry's step to the next fits an int32 (at most 2^31 sin(pi/2048), 3.3e6): one 32 x 32 multiply. */
static int32_t sine_at(uint64_t phi) {
	uint64_t j = phi >> (63 - TAB_BITS);
	if (j >= TAB) return INT32_MAX;
	int32_t frac = (int32_t)((phi >> FRAC_SHIFT) & 0xFFFF);
	int32_t d = sine_q31[j + 1] - sine_q31[j];
	return sine_q31[j] + (int32_t)(((int64_t)d * frac) >> 16);
}

/* The number a file's name starts with ("03 - Title.m4a"), false for none. */
static bool name_number(const char *name, unsigned long *n) {
	if (*name < '0' || *name > '9') return false;
	*n = strtoul(name, NULL, 10);
	return true;
}

uint64_t xfade_frames(const xfade_ask_t *a) {
	if (a->setting_ms == 0 || a->speed_x100 != 100 || a->repeat_one || a->out_dsd || a->out_frames == 0 ||
	    a->out_rate == 0)
		return 0;
	/* Automatic album order plays on gaplessly: the same folder, unshuffled, and the next track number. Names
	 * without a number can't say they are out of order, so they count as in order. */
	if (!a->shuffle && a->out_path && a->in_path) {
		const char *o = strrchr(a->out_path, '/'), *i = strrchr(a->in_path, '/');
		size_t on = o ? (size_t)(o - a->out_path) : 0, in = i ? (size_t)(i - a->in_path) : 0;
		if (on == in && memcmp(a->out_path, a->in_path, on) == 0) {
			unsigned long no, ni;
			if (!name_number(o ? o + 1 : a->out_path, &no) || !name_number(i ? i + 1 : a->in_path, &ni) || ni == no + 1)
				return 0;
		}
	}
	if (a->in_rate) {
		if (a->in_dsd || a->in_rate != a->out_rate || a->in_channels != a->out_channels || a->out_channels != 2)
			return 0;
	}
	uint32_t ms = a->setting_ms > XFADE_MAX_MS ? XFADE_MAX_MS : a->setting_ms;
	uint64_t n = (uint64_t)ms * a->out_rate / 1000;
	if (n > a->out_frames / 2) n = a->out_frames / 2;
	if (a->in_rate && a->in_frames && n > a->in_frames / 2) n = a->in_frames / 2;
	return n < (uint64_t)XFADE_MIN_MS * a->out_rate / 1000 ? 0 : n;
}

void xfade_gains(uint64_t k, uint64_t n, int32_t *fading_g, int32_t *incoming_g) {
	build_table();
	if (n == 0 || k >= n) {
		*fading_g = 0;
		*incoming_g = INT32_MAX;
		return;
	}
	uint64_t phi = k * (QUARTER / n); /* k < n: at most QUARTER */
	*incoming_g = sine_at(phi);
	*fading_g = sine_at(QUARTER - phi); /* cos x = sin (pi/2 - x) */
}

static int32_t sat32(int64_t v) {
	return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* One division per call, for the step: frame k0 + i's phase is k0's plus i steps, which is exactly what
 * xfade_gains computes for it. Frames from total on take (0, INT32_MAX), as xfade_gains gives them. */
void xfade_mix(int32_t *dst, const int32_t *fading, long n, uint64_t k0, uint64_t total) {
	build_table();
	long ramp = k0 >= total ? 0 : total - k0 < (uint64_t)n ? (long)(total - k0) : n;
	uint64_t step = ramp ? QUARTER / total : 0, phi = k0 * step; /* k0 < total: at most QUARTER */
	for (long i = 0; i < n; i++) {
		int32_t gf = 0, gi = INT32_MAX;
		if (i < ramp) {
			gi = sine_at(phi);
			gf = sine_at(QUARTER - phi);
			phi += step;
		}
		for (int c = 0; c < 2; c++) {
			long s = 2 * i + c;
			dst[s] = sat32(((int64_t)fading[s] * gf + (int64_t)dst[s] * gi) >> 31);
		}
	}
}
