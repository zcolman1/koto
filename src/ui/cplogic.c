#include <math.h>
#include <stdio.h>
#include <string.h>
#include "src/ui/cplogic.h"

/* round(num / den) with halves away from zero, den > 0 */
static int64_t round_div(int64_t num, int64_t den) {
	return num >= 0 ? (num + den / 2) / den : -((-num + den / 2) / den);
}

int32_t cp_fill_w(int v, int lo, int hi, int32_t track_w, int32_t min_w) {
	if (v <= lo) return 0;
	if (v >= hi) return track_w;
	return min_w + (int32_t)round_div((int64_t)(track_w - min_w) * (v - lo), hi - lo);
}

int cp_drag_value(int v0, int32_t dx, int lo, int hi, int32_t track_w, int32_t min_w) {
	int64_t v = v0 + round_div((int64_t)dx * (hi - lo), track_w - min_w);
	return v < lo ? lo : v > hi ? hi : (int)v;
}

int32_t cp_drag_fill_w(int v0, int32_t dx, int lo, int hi, int32_t track_w, int32_t min_w) {
	if (min_w > 0 && cp_drag_value(v0, dx, lo, hi, track_w, min_w) <= lo) return 0;
	int64_t w = min_w + round_div((int64_t)(track_w - min_w) * (v0 - lo), hi - lo) + dx;
	return w < min_w ? min_w : w > track_w ? track_w : (int32_t)w;
}

static int clamp_v(int64_t v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : (int)v;
}

static int32_t place(int v, int lo, int hi, int32_t track_w, int32_t min_w) {
	return min_w / 2 + (int32_t)round_div((int64_t)(track_w - min_w) * (v - lo), hi - lo);
}

int cp_value_at(int32_t x, int lo, int hi, int32_t track_w, int32_t min_w) {
	return clamp_v(lo + round_div((int64_t)(x - min_w / 2) * (hi - lo), track_w - min_w), lo, hi);
}

void cp_span(int v, int zero, int lo, int hi, int32_t track_w, int32_t min_w, int32_t *x, int32_t *w) {
	v = clamp_v(v, lo, hi);
	*x = *w = 0;
	if (v == zero) return;
	if (zero <= lo) {
		*w = cp_fill_w(v, lo, hi, track_w, min_w);
		return;
	}
	int32_t z = place(zero, lo, hi, track_w, min_w);
	if (v > zero) {
		int32_t right = place(v, lo, hi, track_w, min_w) + min_w / 2;
		if (right < z + min_w) right = z + min_w;
		*x = z;
		*w = right - z;
	} else {
		int32_t left = place(v, lo, hi, track_w, min_w) - min_w / 2;
		if (left > z - min_w) left = z - min_w;
		*x = left;
		*w = z - left;
	}
}

int cp_value_at_log(int32_t x, int lo, int hi, int32_t track_w, int32_t fill_min) {
	if (lo <= 0) return cp_value_at(x, lo, hi, track_w, fill_min);
	double f = (double)(x - fill_min / 2) / (double)(track_w - fill_min);
	if (f <= 0) return lo;
	if (f >= 1) return hi;
	return clamp_v((int64_t)floor(exp(log((double)lo) + f * (log((double)hi) - log((double)lo))) + 0.5), lo, hi);
}

int32_t cp_pos_log(int v, int lo, int hi, int32_t track_w, int32_t fill_min) {
	if (lo <= 0) return place(v, lo, hi, track_w, fill_min);
	v = clamp_v(v, lo, hi);
	double f = (log((double)v) - log((double)lo)) / (log((double)hi) - log((double)lo));
	return fill_min / 2 + (int32_t)floor(f * (double)(track_w - fill_min) + 0.5);
}

int32_t cp_fill_w_log(int v, int lo, int hi, int32_t track_w, int32_t fill_min) {
	if (v <= lo) return 0;
	return cp_pos_log(v, lo, hi, track_w, fill_min) + fill_min / 2;
}

int sheet_grow_step(uint32_t held_ms, int lo, int hi) {
	int cap = (hi - lo) / 10;
	if (cap < 1) cap = 1;
	int step = 1;
	for (uint32_t t = held_ms / 2000; t > 0 && step < cap; t--) step *= 10;
	return step > cap ? cap : step;
}

#define TYPED_DECIMALS 6
#define TYPED_INT_MAX 1000000000 /* past this the number is out of any range */

sheet_typed_t sheet_typed_value(const char *s, int scale, int lo, int hi, int *out) {
	if (!s || scale < 1) return SHEET_TYPED_BAD;
	while (*s == ' ') s++;
	bool neg = *s == '-';
	if (*s == '-' || *s == '+') s++;
	int64_t ip = 0, frac = 0, den = 1;
	bool digits = false, huge = false;
	for (; *s >= '0' && *s <= '9'; s++, digits = true)
		if ((ip = ip * 10 + (*s - '0')) > TYPED_INT_MAX) {
			huge = true;
			ip = TYPED_INT_MAX;
		}
	if (*s == '.') {
		for (s++; *s >= '0' && *s <= '9'; s++, digits = true) {
			if (den >= 1000000) continue; /* TYPED_DECIMALS: the rest is dropped */
			frac = frac * 10 + (*s - '0');
			den *= 10;
		}
	}
	while (*s == ' ') s++;
	if (!digits || *s) return SHEET_TYPED_BAD;
	int64_t v = round_div((ip * den + frac) * scale, den);
	if (neg) v = -v;
	if (huge || v < lo || v > hi) return SHEET_TYPED_RANGE;
	*out = (int)v;
	return SHEET_TYPED_OK;
}

void sheet_typed_text(int v, int scale, char *buf, size_t n) {
	if (scale < 1) scale = 1;
	int64_t den = 1;
	int d = 0;
	while (den % scale && d < TYPED_DECIMALS) { /* the decimals one unit needs: 2 -> 1, 100 -> 2 */
		den *= 10;
		d++;
	}
	int64_t m = (int64_t)(v < 0 ? -(int64_t)v : v) * den / scale; /* in 1 / den */
	int64_t ip = m / den, fr = m % den;
	while (d > 0 && fr % 10 == 0) {
		fr /= 10;
		d--;
	}
	char f[TYPED_DECIMALS + 2] = ""; /* ".5", "", ... */
	if (d > 0) {
		f[0] = '.';
		for (int i = d; i > 0; i--, fr /= 10) f[i] = (char)('0' + fr % 10);
		f[d + 1] = '\0';
	}
	snprintf(buf, n, "%s%lld%s", v < 0 ? "-" : "", (long long)ip, f);
}

bool cp_settle_open(int32_t shown, int32_t h) {
	return (int64_t)shown * 3 >= h;
}

int32_t cp_panel_h(int rows, bool bar) {
	return 250 + 130 * (rows < 1 ? 1 : rows > 3 ? 3 : rows) + (bar ? CP_BAR_SHIFT : 0);
}

int cp_drop_fit(int rows, bool bar, int wanted, int32_t *h) {
	int32_t base = cp_panel_h(rows, bar), with = base - (CP_TILES_SPACE - CP_WIDGET_SPACE);
	int n = 0;
	while (n < wanted && with + (n + 1) * CP_WIDGET_ROW_H <= CP_DROP_MAX) n++;
	*h = n ? with + n * CP_WIDGET_ROW_H : base;
	return n;
}

void cp_size_text(uint64_t bytes, char *out, size_t cap) {
	if (bytes >= 10000000000ull) snprintf(out, cap, "%llu GB", (unsigned long long)(bytes / 1000000000ull));
	else if (bytes >= 1000000000ull) {
		unsigned long long t = bytes / 100000000ull; /* tenths of a GB */
		snprintf(out, cap, "%llu.%llu GB", t / 10, t % 10);
	} else snprintf(out, cap, "%llu MB", (unsigned long long)(bytes / 1000000ull));
}

void cp_count_text(size_t n, char *out, size_t cap) {
	char d[32], r[48];
	int len = snprintf(d, sizeof d, "%zu", n), k = 0;
	for (int i = 0; i < len; i++) {
		if (i && (len - i) % 3 == 0) r[k++] = ',';
		r[k++] = d[i];
	}
	r[k] = '\0';
	snprintf(out, cap, "%s", r);
}

int32_t cp_bar_h(uint64_t v, uint64_t max, int32_t full) {
	if (v == 0 || max == 0) return 0;
	if (v >= max) return full;
	int32_t h = (int32_t)(v * (uint64_t)full / max);
	return h < 4 ? 4 : h;
}

int cp_widgets_spread(int wanted, int32_t from, int32_t to, int32_t *y, int32_t *cell) {
	int32_t room = to - from;
	int n = 0;
	while (n < wanted && (2 * n + 3) * CP_WIDGET_PAD + (n + 1) * CP_WIDGET_BLOCK <= room) n++;
	*cell = 0;
	if (n == 0) return 0;
	int32_t pad = (room - n * CP_WIDGET_BLOCK) / (2 * n + 1);
	*cell = CP_WIDGET_BLOCK + 2 * pad;
	int32_t top = from + room - n * *cell; /* the pad, and the odd pixels */
	for (int i = 0; i < n; i++) y[i] = top + i * *cell;
	return n;
}

cp_bg_t cp_bg_parse(const char *s) {
	if (s && strcmp(s, "colour") == 0) return CP_BG_COLOUR;
	if (s && strcmp(s, "plain") == 0) return CP_BG_PLAIN;
	return CP_BG_BLUR;
}

const char *cp_bg_name(cp_bg_t t) {
	return t == CP_BG_COLOUR ? "colour" : t == CP_BG_PLAIN ? "plain" : "blur";
}
