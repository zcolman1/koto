#include "src/engine/dsp.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/engine/dsp_fixed.h"
#include "src/engine/sonic_adapter.h"

static const uint16_t neutral_hz[DSP_EQ_BANDS] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};

dsp_eq_settings_t dsp_eq_neutral(void) {
	dsp_eq_settings_t e;
	memset(&e, 0, sizeof e);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		e.bands[i].type = DSP_EQ_PEAK;
		e.bands[i].hz = neutral_hz[i];
		e.bands[i].q_x100 = 141;
	}
	return e;
}

dsp_settings_t dsp_settings_neutral(void) {
	dsp_settings_t s;
	memset(&s, 0, sizeof s);
	s.rg = RG_OFF;
	s.eq = dsp_eq_neutral();
	s.speed_x100 = 100;
	s.eq_headroom = true;
	return s;
}

bool dsp_settings_valid(const dsp_settings_t *s) {
	if ((unsigned)s->rg > RG_ALBUM) return false;
	if (s->preamp_tdb < -120 || s->preamp_tdb > 120) return false;
	if (s->balance_db < -20 || s->balance_db > 20) return false;
	if (s->speed_x100 < 50 || s->speed_x100 > 300 || s->speed_x100 % 5) return false;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *b = &s->eq.bands[i];
		if ((unsigned)b->type > DSP_EQ_HIGH_SHELF) return false;
		if (b->hz < 20 || b->hz > 20000) return false;
		if (b->gain_tdb < -120 || b->gain_tdb > 120) return false;
		if (b->q_x100 < 10 || b->q_x100 > 1000) return false;
	}
	return true;
}

/* --- presets ----------------------------------------------------------- */

/* A peak slot at hz, enabled when its gain (whole dB) is not zero. */
#define SLOT(hz, g) {(g) != 0, DSP_EQ_PEAK, hz, (g) * 10, 141}
#define PRESET(name, g0, g1, g2, g3, g4, g5, g6, g7, g8, g9)                         \
	{name, {true, {SLOT(31, g0), SLOT(62, g1), SLOT(125, g2), SLOT(250, g3),        \
				   SLOT(500, g4), SLOT(1000, g5), SLOT(2000, g6), SLOT(4000, g7), \
				   SLOT(8000, g8), SLOT(16000, g9)}}}

const dsp_preset_t dsp_presets[] = {
	PRESET("flat", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
	PRESET("bass", 6, 5, 4, 2, 0, 0, 0, 0, 0, 0),
	PRESET("treble", 0, 0, 0, 0, 0, 0, 2, 4, 5, 6),
	PRESET("vocal", -2, -2, -1, 0, 2, 3, 3, 2, 0, -1),
	PRESET("spoken", -6, -4, -2, 0, 2, 3, 3, 2, 0, -2),
	PRESET("quiet", 6, 4, 2, 0, 0, 0, 0, 0, 2, 4),
};
const size_t dsp_preset_count = sizeof dsp_presets / sizeof dsp_presets[0];

/* Field-wise, so struct padding never counts. */
static bool eq_same(const dsp_eq_settings_t *a, const dsp_eq_settings_t *b) {
	if (a->enabled != b->enabled) return false;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *x = &a->bands[i], *y = &b->bands[i];
		if (x->enabled != y->enabled || x->type != y->type || x->hz != y->hz ||
			x->gain_tdb != y->gain_tdb || x->q_x100 != y->q_x100)
			return false;
	}
	return true;
}

/* --- parsing ----------------------------------------------------------- */

typedef struct {
	const char *p;
	size_t len;
} span_t;

static bool span_is(span_t s, const char *lit) {
	return strlen(lit) == s.len && memcmp(s.p, lit, s.len) == 0;
}

/* A decimal "[+-]digits[.digits]" as an integer scaled by 10^decimals. The
 * point is always '.', whatever the locale. Digits past the precision must be
 * zeros; anything else (exponents, nan, inf, spaces) is refused. */
static bool parse_fixed(span_t s, int decimals, long *out) {
	size_t i = 0;
	bool neg = false;
	if (i < s.len && (s.p[i] == '-' || s.p[i] == '+')) neg = s.p[i++] == '-';
	size_t start = i;
	long v = 0;
	for (; i < s.len && s.p[i] >= '0' && s.p[i] <= '9'; i++) {
		if (i - start >= 6) return false;
		v = v * 10 + (s.p[i] - '0');
	}
	if (i == start) return false;
	int seen = 0;
	if (i < s.len && s.p[i] == '.') {
		i++;
		size_t fstart = i;
		for (; i < s.len && s.p[i] >= '0' && s.p[i] <= '9'; i++) {
			int d = s.p[i] - '0';
			if (i - fstart >= 12) return false;
			if (seen < decimals) {
				v = v * 10 + d;
				seen++;
			} else if (d) {
				return false;
			}
		}
		if (i == fstart) return false;
	}
	if (i != s.len) return false;
	for (; seen < decimals; seen++) v *= 10;
	*out = neg ? -v : v;
	return true;
}

static bool parse_filters(span_t v, dsp_eq_settings_t *eq) {
	int n = 0;
	size_t pos = 0;
	for (;;) {
		size_t end = pos;
		while (end < v.len && v.p[end] != ';') end++;
		if (n == DSP_EQ_BANDS) return false;
		span_t f[5];
		size_t fpos = pos;
		for (int k = 0; k < 5; k++) {
			size_t fe = fpos;
			while (fe < end && v.p[fe] != ':') fe++;
			f[k] = (span_t){v.p + fpos, fe - fpos};
			if (k < 4) {
				if (fe == end) return false;
				fpos = fe + 1;
			} else if (fe != end) {
				return false;
			}
		}
		dsp_eq_band_t *b = &eq->bands[n++];
		long hz, gain, q;
		if (span_is(f[0], "1")) b->enabled = true;
		else if (span_is(f[0], "0")) b->enabled = false;
		else return false;
		if (span_is(f[1], "peak")) b->type = DSP_EQ_PEAK;
		else if (span_is(f[1], "ls")) b->type = DSP_EQ_LOW_SHELF;
		else if (span_is(f[1], "hs")) b->type = DSP_EQ_HIGH_SHELF;
		else return false;
		if (!parse_fixed(f[2], 0, &hz) || hz < 20 || hz > 20000) return false;
		if (!parse_fixed(f[3], 1, &gain) || gain < -120 || gain > 120) return false;
		if (!parse_fixed(f[4], 2, &q) || q < 10 || q > 1000) return false;
		b->hz = (uint16_t)hz;
		b->gain_tdb = (int16_t)gain;
		b->q_x100 = (uint16_t)q;
		if (end == v.len) return true;
		pos = end + 1; /* a trailing ';' leaves an empty filter, which fails */
	}
}

bool dsp_settings_parse(const char *text, dsp_settings_t *s) {
	dsp_settings_t t = dsp_settings_neutral();
	dsp_eq_settings_t custom = dsp_eq_neutral();
	bool have_rg = false, have_preamp = false, have_eq = false, have_peq = false;
	bool have_balance = false, have_speed = false, have_headroom = false;
	span_t eq = {NULL, 0};
	const char *p = text;
	for (;;) {
		while (*p == ' ' || *p == '\t' || *p == '\n') p++;
		if (!*p) break;
		const char *e = p;
		while (*e && *e != ' ' && *e != '\t' && *e != '\n') e++;
		const char *eqs = memchr(p, '=', (size_t)(e - p));
		if (!eqs) return false;
		span_t key = {p, (size_t)(eqs - p)};
		span_t val = {eqs + 1, (size_t)(e - eqs - 1)};
		long n;
		if (span_is(key, "rg")) {
			if (have_rg) return false;
			have_rg = true;
			if (span_is(val, "off")) t.rg = RG_OFF;
			else if (span_is(val, "track")) t.rg = RG_TRACK;
			else if (span_is(val, "album")) t.rg = RG_ALBUM;
			else return false;
		} else if (span_is(key, "preamp")) {
			if (have_preamp) return false;
			have_preamp = true;
			if (!parse_fixed(val, 1, &n) || n < -120 || n > 120) return false;
			t.preamp_tdb = (int16_t)n;
		} else if (span_is(key, "balance")) {
			if (have_balance) return false;
			have_balance = true;
			if (!parse_fixed(val, 0, &n) || n < -20 || n > 20) return false;
			t.balance_db = (int8_t)n;
		} else if (span_is(key, "speed")) {
			if (have_speed) return false;
			have_speed = true;
			if (!parse_fixed(val, 2, &n) || n < 50 || n > 300 || n % 5) return false;
			t.speed_x100 = (uint16_t)n;
		} else if (span_is(key, "headroom")) {
			if (have_headroom) return false;
			have_headroom = true;
			if (span_is(val, "on")) t.eq_headroom = true;
			else if (span_is(val, "off")) t.eq_headroom = false;
			else return false;
		} else if (span_is(key, "eq")) {
			if (have_eq) return false;
			have_eq = true;
			eq = val;
		} else if (span_is(key, "peq")) {
			if (have_peq) return false;
			have_peq = true;
			if (!parse_filters(val, &custom)) return false;
		} else {
			return false;
		}
		p = e;
	}
	if (!have_eq) {
		if (have_peq) {
			t.eq = custom;
			t.eq.enabled = true;
		}
	} else if (span_is(eq, "off")) {
		if (have_peq) {
			t.eq = custom;
			t.eq.enabled = false;
		}
	} else if (span_is(eq, "custom")) {
		if (!have_peq) return false;
		t.eq = custom;
		t.eq.enabled = true;
	} else {
		size_t i = 0;
		while (i < dsp_preset_count && !span_is(eq, dsp_presets[i].name)) i++;
		if (i == dsp_preset_count || have_peq) return false;
		t.eq = dsp_presets[i].eq;
	}
	if (!dsp_settings_valid(&t)) return false;
	*s = t;
	return true;
}

/* --- formatting -------------------------------------------------------- */

/* v / 10^decimals with its sign even when the whole part is 0. */
static int put_fixed(char *out, size_t cap, int v, int decimals) {
	int div = decimals == 1 ? 10 : 100;
	int a = v < 0 ? -v : v;
	return snprintf(out, cap, decimals == 1 ? "%s%d.%01d" : "%s%d.%02d", v < 0 ? "-" : "", a / div, a % div);
}

static bool eq_valid(const dsp_eq_settings_t *eq) {
	dsp_settings_t v = dsp_settings_neutral();
	v.eq = *eq;
	return dsp_settings_valid(&v);
}

int dsp_eq_format_filters(const dsp_eq_settings_t *eq, char *buf, size_t n) {
	static const char *const type[] = {"peak", "ls", "hs"};
	if (!eq_valid(eq)) return -1;
	char t[DSP_EQ_BANDS * 40];
	size_t len = 0;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *b = &eq->bands[i];
		char g[16], q[16];
		put_fixed(g, sizeof g, b->gain_tdb, 1);
		put_fixed(q, sizeof q, b->q_x100, 2);
		len += (size_t)snprintf(t + len, sizeof t - len, "%s%d:%s:%u:%s:%s", i ? ";" : "",
								b->enabled, type[b->type], b->hz, g, q);
	}
	if (n > 0) {
		size_t c = len < n - 1 ? len : n - 1;
		memcpy(buf, t, c);
		buf[c] = '\0';
	}
	return (int)len;
}

bool dsp_eq_parse_filters(const char *text, dsp_eq_settings_t *eq) {
	dsp_eq_settings_t tmp = dsp_eq_neutral();
	if (!parse_filters((span_t){text, strlen(text)}, &tmp)) return false;
	memcpy(eq->bands, tmp.bands, sizeof eq->bands);
	return true;
}

int dsp_settings_format(const dsp_settings_t *s, char *buf, size_t n) {
	if (!dsp_settings_valid(s)) return -1;
	char t[640];
	size_t len = 0;
	static const char *const rg[] = {"off", "track", "album"};
	char num[16];

	put_fixed(num, sizeof num, s->preamp_tdb, 1);
	len += (size_t)snprintf(t + len, sizeof t - len, "rg=%s preamp=%s eq=", rg[s->rg], num);
	dsp_eq_settings_t neutral = dsp_eq_neutral();
	size_t named = dsp_preset_count;
	for (size_t i = 0; i < dsp_preset_count; i++)
		if (eq_same(&s->eq, &dsp_presets[i].eq)) named = i;
	if (eq_same(&s->eq, &neutral)) {
		len += (size_t)snprintf(t + len, sizeof t - len, "off");
	} else if (named < dsp_preset_count) {
		len += (size_t)snprintf(t + len, sizeof t - len, "%s", dsp_presets[named].name);
	} else {
		len += (size_t)snprintf(t + len, sizeof t - len, "%s peq=", s->eq.enabled ? "custom" : "off");
		len += (size_t)dsp_eq_format_filters(&s->eq, t + len, sizeof t - len);
	}
	len += (size_t)snprintf(t + len, sizeof t - len, " balance=%d speed=", s->balance_db);
	put_fixed(num, sizeof num, s->speed_x100, 2);
	len += (size_t)snprintf(t + len, sizeof t - len, "%s", num);
	if (!s->eq_headroom) len += (size_t)snprintf(t + len, sizeof t - len, " headroom=off");

	if (n > 0) {
		size_t c = len < n - 1 ? len : n - 1;
		memcpy(buf, t, c);
		buf[c] = '\0';
	}
	return (int)len;
}

/* --- the chain ---------------------------------------------------------- */

#define FADE_MS 20
#define CHUNK 256        /* frames per pass through the fixed-point stage */
#define GRID 4096        /* log-spaced headroom samples, 1 Hz..Nyquist */
#define GRID_FINE 64
#define GOLDEN_STEPS 32
#define GOLDEN 0.61803398874989485
/* A combined response this little above 0 dB is rounding: an all-cut EQ is
 * exactly unity at DC or Nyquist, and needs no headroom. */
#define PEAK_EPS_DB 1e-6
/* The headroom's split around the cascade (bank_split): at most POST_DB of
 * it after the cascade, and before it enough that no partial product of the
 * cascade rises more than PREFIX_DB over full scale (Q27 holds 24.08 dB). */
#define POST_DB 18
#define PREFIX_DB 23
/* The most gain ReplayGain and the preamp apply (Q4.27 holds 24.08 dB). */
#define GAIN_MAX_DB 24
/* A tag's gain outside RG_MIN_DB..RG_MAX_DB is no gain (a typo, or damage):
 * the track counts as untagged. With no peak to limit it (every Opus R128
 * gain), the gain applied stops at RG_NO_PEAK_MAX_DB. */
#define RG_MIN_DB (-30)
#define RG_MAX_DB 20
#define RG_NO_PEAK_MAX_DB 6
typedef struct {
	double b0, b1, b2, a1, a2; /* normalized: a0 = 1 */
} biquad_t;

typedef struct {
	double x1, x2, y1, y2;
} df1_t;

/* One EQ as configured at a rate: its effective slots, their filters and
 * histories, and its headroom, in two parts around the cascade. Slots keep
 * their indices, so a history can pass from one bank to the next. A slot
 * runs as a DF1 (q, f) unless dsp_fq_quantize turned its filter down; then
 * it runs in the delta form (sv, svs), on the same Q27 samples. */
typedef struct {
	bool on[DSP_EQ_BANDS];            /* effective */
	dsp_eq_band_t band[DSP_EQ_BANDS]; /* the parameters, for effective slots */
	int n, idx[DSP_EQ_BANDS];         /* the effective slots, in slot order */
	biquad_t c[DSP_EQ_BANDS];         /* as designed */
	bool delta[DSP_EQ_BANDS];         /* runs in the delta form */
	dsp_sv_t sv[DSP_EQ_BANDS];        /* c quantized, for those slots */
	dsp_fq_t q[DSP_EQ_BANDS];         /* and for the others */
	dsp_fstate_t f[DSP_EQ_BANDS][2];  /* per channel */
	dsp_svstate_t svs[DSP_EQ_BANDS][2];
	int16_t cut_tdb;                  /* the preamp's cut it was built for (<= 0, tenths of a dB) */
	bool headroom;                    /* built with the EQ's headroom (eq_headroom) */
	int32_t pre_q, post_q;            /* the headroom before and after the cascade (Q4.27) */
	float gain_db;                    /* the whole headroom: the EQ's or the cut, whichever cuts more */
#ifdef DSP_REFERENCE
	/* The reference (bank_run): what each slot runs, in double (q or
	 * sv as quantized), and its histories, in Q27 units. */
	biquad_t cq[DSP_EQ_BANDS];
	df1_t h[DSP_EQ_BANDS][2];
#endif
} bank_t;

struct dsp {
	uint32_t rate;      /* 0 until configured */
	dsp_settings_t set; /* the latest, bypassed parameters included */
	media_gain_t tags;
	float rg_db;        /* ReplayGain + preamp after clipping prevention */
	/* The per-channel gain, ReplayGain times balance: the target as worked
	 * out, and in Q4.27 the one applied now (it moves along a ramp), the
	 * target, and the ramp's start. A ramp takes fade_len frames, as a fade
	 * does. */
	float g_to[2];
	int32_t gq[2], gq_to[2], gq_from[2];
	bool ramping;
	long ramp_pos;
	/* The current EQ, the one fading in, and one waiting for that fade to
	 * end; the indices are a permutation of 0..2. */
	bank_t bank[3];
	int cur, next, pend;
	bool fading, pending;
	long fade_pos, fade_len;
	int32_t qbuf[2 * CHUNK]; /* the fixed-point stage's output, Q27 */
	int16_t buf[2 * CHUNK];  /* the speed stage's input and output */
	/* The EQ's work, one channel at a time: the current bank's output and,
	 * in a fade, the next one's; and the fade's weights (Q27). */
	int32_t w[2][CHUNK], fade_t[CHUNK];
	/* The speed stage: NULL at speed 1. extra is what dsp_max_out allows on
	 * top of ceil(n / speed). */
	sonicStream st;
	long extra;
	bool speed_failed; /* a surfaced sonic error; configure replaces the stream */
#ifdef DSP_REFERENCE
	bool reference; /* runs ref_front */
	bool front_only; /* never steady */
#endif
};

static bool settings_same(const dsp_settings_t *a, const dsp_settings_t *b) {
	return a->rg == b->rg && a->preamp_tdb == b->preamp_tdb && a->balance_db == b->balance_db &&
		   a->speed_x100 == b->speed_x100 && a->eq_headroom == b->eq_headroom && eq_same(&a->eq, &b->eq);
}

static bool effective(const dsp_eq_settings_t *eq, int i, uint32_t rate) {
	const dsp_eq_band_t *b = &eq->bands[i];
	return eq->enabled && b->enabled && b->gain_tdb != 0 && (uint64_t)b->hz * 100 < (uint64_t)rate * 45;
}

/* The cookbook's coefficients, with its Q-based alpha for the shelves too.
 * False when they are not finite or the poles are not inside the unit
 * circle. */
static bool design(const dsp_eq_band_t *b, uint32_t rate, biquad_t *c) {
	double A = pow(10, b->gain_tdb / 400.0), w0 = 2 * M_PI * b->hz / rate;
	double cw = cos(w0), alpha = sin(w0) / (2 * (b->q_x100 / 100.0)), sa = 2 * sqrt(A) * alpha;
	double b0, b1, b2, a0, a1, a2;
	switch (b->type) {
	case DSP_EQ_PEAK:
		b0 = 1 + alpha * A, b1 = -2 * cw, b2 = 1 - alpha * A;
		a0 = 1 + alpha / A, a1 = -2 * cw, a2 = 1 - alpha / A;
		break;
	case DSP_EQ_LOW_SHELF:
		b0 = A * ((A + 1) - (A - 1) * cw + sa), b1 = 2 * A * ((A - 1) - (A + 1) * cw);
		b2 = A * ((A + 1) - (A - 1) * cw - sa);
		a0 = (A + 1) + (A - 1) * cw + sa, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sa;
		break;
	default:
		b0 = A * ((A + 1) + (A - 1) * cw + sa), b1 = -2 * A * ((A - 1) + (A + 1) * cw);
		b2 = A * ((A + 1) + (A - 1) * cw - sa);
		a0 = (A + 1) - (A - 1) * cw + sa, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sa;
		break;
	}
	*c = (biquad_t){b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
	return isfinite(c->b0) && isfinite(c->b1) && isfinite(c->b2) && isfinite(c->a1) && isfinite(c->a2) &&
		   fabs(c->a2) < 1 && fabs(c->a1) < 1 + c->a2;
}

/* A cascade's filters as their responses need them. */
typedef struct {
	int n;
	dsp_power_t p[DSP_EQ_BANDS];
} response_t;

static void bank_coefs(const biquad_t *c, double c5[5]) {
	c5[0] = c->b0, c5[1] = c->b1, c5[2] = c->b2, c5[3] = c->a1, c5[4] = c->a2;
}

static response_t bank_response(const bank_t *k) {
	response_t h = {.n = k->n};
	for (int j = 0; j < k->n; j++) {
		double c5[5];
		bank_coefs(&k->c[k->idx[j]], c5);
		h.p[j] = dsp_power_of(c5);
	}
	return h;
}

/* |H|^2 of the cascade at f Hz. With prefix, also raises *prefix to the
 * highest |H|^2 there of the cascade's first 1, 2, ..., n filters. */
static double response_power(const response_t *h, double f, double rate, double *prefix) {
	double s = sin(M_PI * f / rate), phi = s * s, p = 1;
	for (int j = 0; j < h->n; j++) {
		p *= dsp_power_at(&h->p[j], phi);
		if (prefix && p > *prefix) *prefix = p;
	}
	return p;
}

/* The highest power golden-section search finds in [lo, hi]. */
static double golden_max(const response_t *h, double lo, double hi, double rate) {
	double c = hi - GOLDEN * (hi - lo), d = lo + GOLDEN * (hi - lo);
	double pc = response_power(h, c, rate, NULL), pd = response_power(h, d, rate, NULL), best = pc > pd ? pc : pd;
	for (int i = 0; i < GOLDEN_STEPS; i++) {
		if (pc > pd) {
			hi = d, d = c, pd = pc;
			c = hi - GOLDEN * (hi - lo);
			pc = response_power(h, c, rate, NULL);
			if (pc > best) best = pc;
		} else {
			lo = c, c = d, pc = pd;
			d = lo + GOLDEN * (hi - lo);
			pd = response_power(h, d, rate, NULL);
			if (pd > best) best = pd;
		}
	}
	return best;
}

/* The maximum of the cascade's response over DC..Nyquist, in dB (D7): DC,
 * Nyquist, GRID log-spaced points from 1 Hz and each filter's frequency,
 * sorted and without duplicates, each local maximum refined between its
 * neighbours. A local maximum is not below its right neighbour and above its
 * left one, so a flat run is refined once, at its start. Streams the
 * samples, three at a time. With prefix_db, also the highest of the partial
 * products' (the first 1, 2, ..., n filters') responses at those points, in
 * dB, unrefined. */
static double bank_peak_db(const bank_t *k, uint32_t rate, double *prefix_db) {
	const response_t resp = bank_response(k), *h = &resp;
	double sr = rate, nyq = sr / 2, lnyq = log(nyq);
	/* The grid's e^(lnyq g / (GRID - 1)), as a product: its 4096 powers take
	 * 64 + 64 exps. */
	double fine[GRID_FINE], coarse = 1;
	for (int i = 0; i < GRID_FINE; i++) fine[i] = exp(lnyq * i / (GRID - 1));
	double extra[DSP_EQ_BANDS + 2];
	int ne = 0;
	extra[ne++] = 0;
	extra[ne++] = nyq;
	for (int j = 0; j < k->n; j++) extra[ne++] = k->band[k->idx[j]].hz;
	for (int i = 1; i < ne; i++)
		for (int j = i; j > 0 && extra[j - 1] > extra[j]; j--) {
			double t = extra[j];
			extra[j] = extra[j - 1], extra[j - 1] = t;
		}

	double f[2] = {0, 0}, v[2] = {0, 0}, best = 0, prefix = 0;
	int have = 0, g = 0, e = 0;
	double gf = 1; /* the next grid frequency */
	while (g < GRID || e < ne) {
		double x;
		if (g < GRID && (e == ne || gf <= extra[e])) {
			x = gf;
			g++;
			if (g % GRID_FINE == 0) coarse = exp(lnyq * g / (GRID - 1));
			gf = g == GRID - 1 ? nyq : coarse * fine[g % GRID_FINE];
		} else {
			x = extra[e++];
		}
		if (have && x == f[1]) continue;
		double p = response_power(h, x, sr, prefix_db ? &prefix : NULL);
		if (!have || p > best) best = p;
		if (have == 2 && v[1] > v[0] && v[1] >= p) {
			double r = golden_max(h, f[0], x, sr);
			if (r > best) best = r;
		} else if (have == 1 && v[1] >= p) { /* DC */
			double r = golden_max(h, f[1], x, sr);
			if (r > best) best = r;
		}
		f[0] = f[1], v[0] = v[1];
		f[1] = x, v[1] = p;
		if (have < 2) have++;
	}
	if (have == 2 && v[1] > v[0]) { /* Nyquist */
		double r = golden_max(h, f[0], f[1], sr);
		if (r > best) best = r;
	}
	if (prefix_db) *prefix_db = 10 * log10(prefix);
	return 10 * log10(best);
}

/* eq's effective filters at rate, from silence, without the headroom. False
 * for a filter design() turns down. */
static bool bank_filters(bank_t *k, const dsp_eq_settings_t *eq, uint32_t rate) {
	memset(k, 0, sizeof *k);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		if (!effective(eq, i, rate)) continue;
		k->on[i] = true;
		k->band[i] = eq->bands[i];
		if (!design(&eq->bands[i], rate, &k->c[i])) return false;
		k->idx[k->n++] = i;
	}
	return true;
}

/* The headroom of k's filters, in dB: 0 for a response that never rises
 * above 0 dB, NAN when its peak is not finite. With prefix_db, also the peak
 * of its partial products as bank_peak_db gives it (-inf for no filters). */
static double bank_headroom_db(const bank_t *k, uint32_t rate, double *prefix_db) {
	if (prefix_db) *prefix_db = -INFINITY;
	double peak = k->n ? bank_peak_db(k, rate, prefix_db) : 0;
	if (!isfinite(peak)) return NAN;
	return peak > PEAK_EPS_DB ? -(peak + 0.1) : 0;
}

/* Splits k's headroom, db (<= 0), around its cascade. The headroom before it
 * raises the input's rounding to Q27 steps by as much, so only what is needed
 * goes there: enough that no partial product (prefix_db at their highest,
 * plus the headroom's 0.1 dB) rises more than PREFIX_DB over full scale, and
 * that at most POST_DB is left for after the cascade. The rest comes after it, a
 * small boost when a partial product rises higher than the whole. The gain
 * before is at least one step, never nothing; the one after makes up its
 * rounding. */
static void bank_split(bank_t *k, double db, double prefix_db) {
	double pre_db = fmax(0, fmax(-db - POST_DB, prefix_db + 0.1 - PREFIX_DB));
	int32_t g = dsp_gain_q(pow(10, -pre_db / 20));
	k->pre_q = g < 1 ? 1 : g;
	k->post_q = dsp_gain_q(pow(10, db / 20) * (1 << DSP_Q) / k->pre_q);
}

/* The preamp's cut: its negative part, in tenths of a dB (a boost is ReplayGain's). */
static int16_t preamp_cut_tdb(const dsp_settings_t *s) {
	return s->preamp_tdb < 0 ? s->preamp_tdb : 0;
}

/* Builds eq's bank at rate, from silence: each filter quantized, in the delta
 * form where dsp_fq_quantize turns it down. With headroom, its gain is the
 * EQ's headroom or the preamp's cut, cut_tdb, whichever cuts more: the cut
 * stands in for the headroom up to its depth, so the two are never both
 * applied. Without, the cut alone (an EQ that boosts can clip). A bank with no
 * filters is the cut alone. False for a filter design() turns down, a peak that
 * is not finite, or a filter neither form takes (none of the settings' range). */
static bool bank_design(bank_t *k, const dsp_eq_settings_t *eq, uint32_t rate, int16_t cut_tdb, bool headroom) {
	if (!bank_filters(k, eq, rate)) return false;
	double prefix_db, db = bank_headroom_db(k, rate, &prefix_db);
	if (!isfinite(db)) return false;
	if (!headroom || cut_tdb / 10.0 < db) db = cut_tdb / 10.0;
	k->cut_tdb = cut_tdb;
	k->headroom = headroom;
	bank_split(k, db, prefix_db);
	k->gain_db = (float)db;
	double phi[DSP_FQ_POINTS];
	if (k->n) dsp_fq_points(rate, phi);
	for (int j = 0; j < k->n; j++) {
		int i = k->idx[j];
		double c5[5];
		bank_coefs(&k->c[i], c5);
		k->delta[i] = !dsp_fq_quantize_at(c5, phi, &k->q[i]);
		if (k->delta[i] && !dsp_sv_design(c5, &k->sv[i])) return false;
#ifdef DSP_REFERENCE
		const double one = (double)(1 << DSP_CQ);
		const dsp_fq_t *q = &k->q[i];
		k->cq[i] = (biquad_t){q->b0 / one, q->b1 / one, q->b2 / one, q->a1 / one, q->a2 / one};
		if (k->delta[i]) {
			double s5[5];
			dsp_sv_coefs(&k->sv[i], s5);
			k->cq[i] = (biquad_t){s5[0], s5[1], s5[2], s5[3], s5[4]};
		}
#endif
	}
	return true;
}

/* eq's filters at rate (rounded to whole Hz into *r) as dsp_configure would
 * build them: false, and k neutral, for what it refuses, a rate below 1 Hz
 * included. */
static bool public_bank(bank_t *k, const dsp_eq_settings_t *eq, double rate, uint32_t *r) {
	if (rate >= 1 && rate <= UINT32_MAX && eq_valid(eq)) {
		*r = (uint32_t)llround(rate);
		if (bank_filters(k, eq, *r)) return true;
	}
	memset(k, 0, sizeof *k);
	return false;
}

void dsp_eq_response(const dsp_eq_settings_t *eq, double rate, const double *hz, double *db_out, size_t n) {
	bank_t k;
	uint32_t r = 1;
	public_bank(&k, eq, rate, &r);
	const response_t h = bank_response(&k);
	for (size_t i = 0; i < n; i++) db_out[i] = h.n ? 10 * log10(response_power(&h, hz[i], r, NULL)) : 0;
}

double dsp_eq_headroom_db(const dsp_eq_settings_t *eq, double rate) {
	bank_t k;
	uint32_t r = 1;
	if (!public_bank(&k, eq, rate, &r)) return 0;
	double db = bank_headroom_db(&k, r, NULL);
	return isfinite(db) ? db : 0;
}

/* Whether k is eq's bank at its rate under cut_tdb and headroom: the same effective
 * slots, with the same parameters, and the same cut. */
static bool bank_is(const bank_t *k, const dsp_eq_settings_t *eq, uint32_t rate, int16_t cut_tdb, bool headroom) {
	if (k->cut_tdb != cut_tdb || (k->n && k->headroom != headroom)) return false; /* no filters: no headroom */
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		bool on = effective(eq, i, rate);
		if (on != k->on[i]) return false;
		const dsp_eq_band_t *x = &k->band[i], *y = &eq->bands[i];
		if (on && (x->type != y->type || x->hz != y->hz || x->gain_tdb != y->gain_tdb || x->q_x100 != y->q_x100))
			return false;
	}
	return true;
}

/* A slot effective in both banks with the same type, run the same way (DF1
 * or delta form), carries its history over; every other slot starts from
 * silence. A history is of the input times its bank's headroom before the
 * cascade (pre_q): a carried one is scaled to the new bank's, which makes
 * the filter go on as if it had always had the new bank's input (the
 * remainder, under one step, is kept as it is). Should either gain be
 * nothing, every slot starts from silence. It runs once per fade, out of
 * line, so that the per-sample path keeps no double arithmetic. */
__attribute__((noinline)) static void bank_seed(bank_t *to, const bank_t *from) {
	const double r = (double)to->pre_q / from->pre_q;
	const bool carry = to->pre_q != 0 && from->pre_q != 0 && isfinite(r);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		bool keep = carry && to->on[i] && from->on[i] && to->band[i].type == from->band[i].type &&
					to->delta[i] == from->delta[i];
		memset(to->f[i], 0, sizeof to->f[i]);
		memset(to->svs[i], 0, sizeof to->svs[i]);
#ifdef DSP_REFERENCE
		memset(to->h[i], 0, sizeof to->h[i]);
#endif
		if (!keep) continue;
		for (int ch = 0; ch < 2; ch++) {
			const dsp_fstate_t *f = &from->f[i][ch];
			to->f[i][ch] = (dsp_fstate_t){dsp_sat32(dsp_round64(f->x1 * r)), dsp_sat32(dsp_round64(f->x2 * r)),
										  dsp_sat32(dsp_round64(f->y1 * r)), dsp_sat32(dsp_round64(f->y2 * r)), f->e,
										  f->quiet};
			if (to->delta[i]) dsp_sv_carry(&from->sv[i], &from->svs[i][ch], &to->sv[i], r, &to->svs[i][ch]);
#ifdef DSP_REFERENCE
			const df1_t *h = &from->h[i][ch];
			to->h[i][ch] = (df1_t){h->x1 * r, h->x2 * r, h->y1 * r, h->y2 * r};
#endif
		}
	}
}

/* A slot dsp_fq_quantize turned down. Out of line: the usual EQ has none, and
 * its loop need not carry this one. */
__attribute__((noinline)) static void bank_slot_delta(const dsp_sv_t *q, dsp_svstate_t *s, int32_t *x, long n) {
	dsp_sv_block(q, s, x, n);
}

/* w through k's cascade, for one channel: one filter at a time over the block. */
static void bank_cascade(bank_t *k, int ch, int32_t *w, long n) {
	for (int j = 0; j < k->n; j++) {
		int s = k->idx[j];
		if (k->delta[s]) bank_slot_delta(&k->sv[s], &k->svs[s][ch], w, n);
		else dsp_fq_block(&k->q[s], &k->f[s][ch], w, n);
	}
}

/* Whether k does anything: filters, or a gain (the preamp's cut). */
static bool bank_live(const bank_t *k) {
	return k->n > 0 || k->pre_q != 1 << DSP_Q || k->post_q != 1 << DSP_Q;
}

/* One channel of n frames of src (interleaved stereo, Q27) through k's
 * headroom before the cascade, then the cascade, into w. The headroom after
 * it is the caller's (k->post_q). A neutral bank passes the samples through
 * unchanged. */
static void bank_block(bank_t *k, int ch, const int32_t *src, int32_t *w, long n) {
	const int32_t g = k->pre_q;
	if (g == 1 << DSP_Q) {
		for (long i = 0; i < n; i++) w[i] = src[2 * i + ch];
	} else {
		for (long i = 0; i < n; i++) w[i] = dsp_gain_mul(src[2 * i + ch], g);
	}
	if (k->n) bank_cascade(k, ch, w, n);
}

static const bank_t *target(const dsp_t *d) {
	return &d->bank[d->pending ? d->pend : d->fading ? d->next : d->cur];
}

static void start_fade(dsp_t *d) {
	bank_seed(&d->bank[d->next], &d->bank[d->cur]);
	d->fading = true;
	d->fade_pos = 0;
}

/* The fade is over: its target is current, and a waiting EQ starts its own. */
static void fade_done(dsp_t *d) {
	int old = d->cur;
	d->cur = d->next;
	d->next = old;
	d->fading = false;
	if (d->pending) {
		d->next = d->pend;
		d->pend = old;
		d->pending = false;
		start_fade(d);
	}
}

/* The target is in force at once: no ramp. */
static void gains_install(dsp_t *d) {
	d->gq[0] = d->gq_to[0], d->gq[1] = d->gq_to[1];
	d->ramping = false;
}

/* One frame along the ramp: the gain ramp_pos / fade_len of the way. */
static void ramp_step(dsp_t *d) {
	int32_t t = (int32_t)(((int64_t)++d->ramp_pos << DSP_Q) / d->fade_len);
	for (int ch = 0; ch < 2; ch++) d->gq[ch] = dsp_q_mix(d->gq_from[ch], d->gq_to[ch], t);
}

static bool rg_usable(float db) {
	return isfinite(db) && db >= RG_MIN_DB && db <= RG_MAX_DB;
}

/* The target gains from the settings and tags. ReplayGain (D6): the mode's
 * gain, else the other one's, with its own peak (a gain out of range is
 * none); the preamp's boost only for a tagged track (its cut is the EQ
 * bank's, for every track: bank_design); never above 1 / peak, nor
 * without a peak above RG_NO_PEAK_MAX_DB, nor above GAIN_MAX_DB. Then
 * balance. With ramp set, a new target is ramped to from the gain applied now
 * (mid-ramp too); without, it is installed. An unchanged one leaves a running
 * ramp alone. */
static void update_gains(dsp_t *d, bool ramp) {
	const media_gain_t *g = &d->tags;
	double db = 0;
	if (d->set.rg != RG_OFF) {
		bool album = d->set.rg == RG_ALBUM;
		float gain = album ? g->album_db : g->track_db, peak = album ? g->album_peak : g->track_peak;
		if (!rg_usable(gain)) {
			gain = album ? g->track_db : g->album_db;
			peak = album ? g->track_peak : g->album_peak;
		}
		if (rg_usable(gain)) {
			db = gain + (d->set.preamp_tdb > 0 ? d->set.preamp_tdb / 10.0 : 0);
			if (isfinite(peak) && peak > 0) {
				if (db > -20 * log10(peak)) db = -20 * log10(peak);
			} else if (db > RG_NO_PEAK_MAX_DB) {
				db = RG_NO_PEAK_MAX_DB;
			}
		}
	}
	if (db > GAIN_MAX_DB) db = GAIN_MAX_DB;
	d->rg_db = (float)db;
	float rg = db == 0 ? 1.0f : (float)pow(10, db / 20);
	int b = d->set.balance_db;
	float to[2] = {b > 0 ? rg * (float)pow(10, -b / 20.0) : rg, b < 0 ? rg * (float)pow(10, b / 20.0) : rg};
	if (to[0] == d->g_to[0] && to[1] == d->g_to[1]) return;
	d->g_to[0] = to[0], d->g_to[1] = to[1];
	d->gq_to[0] = dsp_gain_q(to[0]), d->gq_to[1] = dsp_gain_q(to[1]);
	if (!ramp) {
		gains_install(d);
		return;
	}
	d->gq_from[0] = d->gq[0], d->gq_from[1] = d->gq[1];
	d->ramping = true;
	d->ramp_pos = 0;
}

dsp_t *dsp_create(void) {
	dsp_t *d = calloc(1, sizeof *d);
	if (!d) return NULL;
	d->set = dsp_settings_neutral();
	d->tags = media_gain_unknown();
	d->next = 1;
	d->pend = 2;
	for (int i = 0; i < 3; i++) d->bank[i].pre_q = d->bank[i].post_q = 1 << DSP_Q;
	d->g_to[0] = d->g_to[1] = 1;
	d->gq_to[0] = d->gq_to[1] = 1 << DSP_Q;
	gains_install(d);
	return d;
}

void dsp_destroy(dsp_t *d) {
	if (d && d->st) sonicDestroyStream(d->st);
	free(d);
}

/* --- the speed stage ------------------------------------------------------ */

/* The rate as sonic clamps it. */
static long sonic_rate(uint32_t rate) {
	return rate < SONIC_MIN_SAMPLE_RATE ? SONIC_MIN_SAMPLE_RATE
		   : rate > SONIC_MAX_SAMPLE_RATE ? SONIC_MAX_SAMPLE_RATE
										  : (long)rate;
}

/* sonic's longest pitch period, p. It needs 2p frames of input before it makes
 * any output, and holds back fewer than 2p between calls. */
static long sonic_period(uint32_t rate) {
	return sonic_rate(rate) / SONIC_MIN_PITCH;
}

/* What a call can write beyond ceil(n / speed): the output of the input
 * sonic held back (under 2p, at 1 / speed), and a period either way of
 * PICOLA's timing. This is only used for calls up to DSP_MAX_FRAMES:
 * sonic's integer rounding can drift beyond this margin on larger calls.
 * Cumulative output duration can still differ from input / speed. */
static long speed_extra(uint32_t rate, uint16_t speed_x100) {
	long p = sonic_period(rate);
	return (2 * p * 100 + speed_x100 - 1) / speed_x100 + 2 * p;
}

static long speed_max_out(long frames, uint16_t speed_x100, long extra) {
	return (long)(((uint64_t)frames * 100 + speed_x100 - 1) / speed_x100) + extra;
}

/* Reads out everything sonic has made, up to cap frames, as s32. */
static long speed_drain(dsp_t *d, int32_t *out, long cap) {
	long w = 0;
	for (;;) {
		int want = cap - w < CHUNK ? (int)(cap - w) : CHUNK;
		int got = want > 0 ? sonicReadShortFromStream(d->st, d->buf, want) : 0;
		if (got <= 0) return w;
		if (out)
			for (long i = 0; i < 2L * got; i++) out[2 * w + i] = dsp_s32_from_sonic(d->buf[i]);
		w += got;
	}
}

/* Grow sonic's buffers during configure; they never shrink.
 * Input: sonic's starts at 2.5p; one write of w = max(6p, CHUNK) grows it to
 * 3.75p + w. A flush needs the held input (under 2p) plus 4p, under 6p; a
 * process call needs the held input plus CHUNK, under 2p + CHUNK. Output:
 * reserve for a whole permitted call, or 6p for flush before sonic cuts its
 * padding back to the due output.
 * Prime at unity: each write copies all input and propagates allocation
 * errors. At other speeds sonic's processStreamInput swallows changeSpeed
 * errors and can dereference a NULL output buffer on the next write.
 * Draining unity output leaves input/play-time/error state empty; only then
 * enable the requested speed. Upstream still loses the old realloc pointer
 * on failure, so failed configure can leak that allocation. */
static sonicStream speed_stage(uint32_t rate, uint16_t speed_x100, long extra) {
	long p = sonic_period(rate), w = 6 * p;
	if (w < CHUNK) w = CHUNK;
	long need = speed_max_out(DSP_MAX_FRAMES, speed_x100, extra);
	if (need < 6 * p) need = 6 * p;
	int16_t *zero = calloc(2 * (size_t)w, sizeof *zero);
	sonicStream st = zero ? sonicCreateStream((int)sonic_rate(rate), 2) : NULL;
	if (!st) {
		free(zero);
		return NULL;
	}
	sonicSetQuality(st, 0); /* newly created streams are at unity speed */
	bool ok = sonicWriteShortToStream(st, zero, (int)w);
	/* Unity writes always add w output frames, so this loop is finite. */
	while (ok && sonicSamplesAvailable(st) < need) ok = sonicWriteShortToStream(st, zero, (int)w);
	if (ok) while (sonicReadShortFromStream(st, zero, (int)w) > 0) continue;
	free(zero);
	if (!ok) {
		sonicDestroyStream(st);
		return NULL;
	}
	sonicSetSpeed(st, speed_x100 / 100.0f);
	return st;
}

/* Empties the speed stage: sonic has no reset, so flush, and drop what that
 * makes. The buffers are already big enough: no allocation. */
static void speed_drop(dsp_t *d) {
	if (!sonicFlushStream(d->st)) {
		d->speed_failed = true;
		return;
	}
	speed_drain(d, NULL, LONG_MAX);
}

bool dsp_configure(dsp_t *d, uint32_t rate, const dsp_settings_t *s) {
	if (!s || rate == 0 || !dsp_settings_valid(s) || (s->speed_x100 != 100 && rate < 8000)) return false;
	if (!d->speed_failed && rate == d->rate && settings_same(s, &d->set)) return true;
	const int16_t cut = preamp_cut_tdb(s);
	bool new_rate = rate != d->rate, new_eq = new_rate || !bank_is(target(d), &s->eq, rate, cut, s->eq_headroom);
	bool new_speed = d->speed_failed || new_rate || s->speed_x100 != d->set.speed_x100;
	bank_t k;
	if (new_eq && !bank_design(&k, &s->eq, rate, cut, s->eq_headroom)) return false;
	sonicStream st = NULL;
	long extra = 0;
	if (new_speed && s->speed_x100 != 100) {
		extra = speed_extra(rate, s->speed_x100);
		st = speed_stage(rate, s->speed_x100, extra);
		if (!st) return false;
	}

	if (new_speed) {
		if (d->st) sonicDestroyStream(d->st);
		d->st = st;
		d->extra = extra;
		d->speed_failed = false;
	}
	d->set = *s;
	update_gains(d, !new_rate);
	if (new_rate) {
		/* The first configuration or another rate: no fade or ramp, from
		 * silence. */
		gains_install(d);
		d->rate = rate;
		d->fade_len = (long)(((uint64_t)rate * FADE_MS + 999) / 1000);
		d->bank[d->cur] = k;
		d->fading = d->pending = false;
	} else if (new_eq) {
		if (!d->fading) {
			d->bank[d->next] = k;
			start_fade(d);
		} else if (bank_is(&d->bank[d->next], &s->eq, rate, cut, s->eq_headroom)) {
			d->pending = false; /* back to what is fading in already */
		} else {
			d->bank[d->pend] = k;
			d->pending = true;
		}
	}
	return true;
}

void dsp_set_gain(dsp_t *d, const media_gain_t *g) {
	d->tags = g ? *g : media_gain_unknown();
	update_gains(d, false);
}

bool dsp_active(const dsp_t *d) {
	/* gq is 1 << DSP_Q exactly when the float gain is 1: the floats nearest
	 * 1 are 8 or more Q27 steps from it. */
	return d->ramping || d->gq[0] != 1 << DSP_Q || d->gq[1] != 1 << DSP_Q || d->fading || bank_live(&d->bank[d->cur]) ||
		   d->st;
}

float dsp_gain_db(const dsp_t *d) {
	return d->rg_db + target(d)->gain_db;
}

long dsp_max_out(const dsp_t *d, long in_frames) {
	if (in_frames < 0 || d->speed_failed || (d->st && in_frames > DSP_MAX_FRAMES)) return -1;
	return d->st ? speed_max_out(in_frames, d->set.speed_x100, d->extra) : in_frames;
}

long dsp_max_out_any(long in_frames) {
	if (in_frames < 0 || in_frames > DSP_MAX_FRAMES) return -1;
	return speed_max_out(in_frames, 50, speed_extra(SONIC_MAX_SAMPLE_RATE, 50));
}

long dsp_pending(const dsp_t *d) {
	return d->st ? sonic_adapter_held_input(d->st) : 0;
}

/* s32 -> Q27, the gain (ReplayGain and balance, along a ramp), the EQ (or
 * the fade between two), for n <= CHUNK frames into d->qbuf. The EQ is
 * linear, so the balance can come before it. A fade or a ramp never ends
 * before the last of them. The gain stage runs frame by frame, then each
 * bank over the block a channel at a time (bank_block), then the fade's
 * mix or copy-out, which applies each bank's headroom after its cascade. */
static void front(dsp_t *d, const int32_t *in, long n) {
	bank_t *a = &d->bank[d->cur], *b = &d->bank[d->next];
	int32_t *q = d->qbuf;
	if (d->ramping) {
		for (long i = 0; i < n; i++) {
			ramp_step(d);
			for (int ch = 0; ch < 2; ch++) q[2 * i + ch] = dsp_gain_mul(dsp_q_from_s32(in[2 * i + ch]), d->gq[ch]);
		}
	} else if (d->gq[0] == 1 << DSP_Q && d->gq[1] == 1 << DSP_Q) {
		for (long i = 0; i < 2 * n; i++) q[i] = dsp_q_from_s32(in[i]);
	} else {
		const int32_t g0 = d->gq[0], g1 = d->gq[1];
		for (long i = 0; i < n; i++) {
			q[2 * i] = dsp_gain_mul(dsp_q_from_s32(in[2 * i]), g0);
			q[2 * i + 1] = dsp_gain_mul(dsp_q_from_s32(in[2 * i + 1]), g1);
		}
	}
	if (d->fading) {
		int32_t *wa = d->w[0], *wb = d->w[1], *t = d->fade_t;
		long p = d->fade_pos;
		for (long i = 0; i < n; i++) t[i] = (int32_t)(((int64_t)(p + i + 1) << DSP_Q) / d->fade_len);
		const int32_t ga = a->post_q, gb = b->post_q;
		for (int ch = 0; ch < 2; ch++) {
			bank_block(a, ch, q, wa, n);
			bank_block(b, ch, q, wb, n);
			for (long i = 0; i < n; i++)
				q[2 * i + ch] = dsp_q_mix(dsp_gain_mul(wa[i], ga), dsp_gain_mul(wb[i], gb), t[i]);
		}
		d->fade_pos = p + n;
	} else if (bank_live(a)) {
		int32_t *wa = d->w[0];
		const int32_t ga = a->post_q;
		for (int ch = 0; ch < 2; ch++) {
			bank_block(a, ch, q, wa, n);
			for (long i = 0; i < n; i++) q[2 * i + ch] = dsp_gain_mul(wa[i], ga);
		}
	}
	if (d->fading && d->fade_pos == d->fade_len) fade_done(d);
	if (d->ramping && d->ramp_pos == d->fade_len) gains_install(d);
}

/* front and the conversion to s32 in one, for the steady state: no fade, no
 * ramp, no speed stage. Each channel goes from in through the gain and the
 * headroom into w, down the cascade, and through the headroom after it into
 * out, so each sample is loaded and stored once per stage that does something.
 * in == out is fine: a channel only writes its own samples. The same samples
 * as front: dsp_gain_mul by unity is the identity, and these gains are in
 * dsp_gain_mul_fit's range (gq is never negative, pre_q at most unity). */
__attribute__((noinline)) static void steady(dsp_t *d, const int32_t *in, long n, int32_t *out) {
	bank_t *a = &d->bank[d->cur];
	int32_t *w = d->w[0], *const w_end = w + n;
	const int32_t unity = 1 << DSP_Q, pre = a->pre_q, post = a->post_q;
	const bool live = bank_live(a);
	for (int ch = 0; ch < 2; ch++) {
		const int32_t g = d->gq[ch];
		const int32_t *s = in + ch;
		int32_t *o = out + ch, *p = w;
		if (g == unity && pre == unity) {
			for (; p != w_end; p++, s += 2) *p = dsp_q_from_s32(*s);
		} else if ((pre == unity || g == unity) && (g == unity ? pre : g) < 1 << 30) {
			const int32_t g2 = (g == unity ? pre : g) * 2;
			for (; p != w_end; p++, s += 2) *p = dsp_gain_from_s32(*s, g2);
		} else if (pre == unity || g == unity) {
			const int32_t g1 = g == unity ? pre : g;
			for (; p != w_end; p++, s += 2) *p = dsp_gain_mul_fit(dsp_q_from_s32(*s), g1);
		} else {
			for (; p != w_end; p++, s += 2) *p = dsp_gain_mul_fit(dsp_gain_mul_fit(dsp_q_from_s32(*s), g), pre);
		}
		p = w;
		if (live) {
			if (a->n) bank_cascade(a, ch, w, n);
			for (; p != w_end; p++, o += 2) *o = dsp_gain_to_s32(*p, post);
		} else {
			for (; p != w_end; p++, o += 2) *o = dsp_q_to_s32(*p);
		}
	}
}

#ifdef DSP_REFERENCE
/* The test build keeps a per-sample front in double, the reference the
 * fixed-point chain is measured against (test_dsp_fixed_matches_reference):
 * the same gains and the same coefficients (as quantized, in either
 * form), without the fixed-point rounding.
 * dsp_reference_front makes d run it. */

/* Added to each cascade's input so that silence never leaves denormal values
 * in the filter state: 1e-20 of full scale. */
#define DENORMAL_GUARD 1e-20

/* One sample of one channel (Q27 units) through the headroom before the
 * cascade, the cascade, and the headroom after it. A neutral bank passes it
 * through unchanged. */
static double bank_run(bank_t *k, int ch, double x) {
	if (!bank_live(k)) return x;
	x = x * k->pre_q / (1 << DSP_Q);
	if (k->n) x += DENORMAL_GUARD * (1 << DSP_Q);
	for (int j = 0; j < k->n; j++) {
		const biquad_t *c = &k->cq[k->idx[j]];
		df1_t *h = &k->h[k->idx[j]][ch];
		double y = c->b0 * x + c->b1 * h->x1 + c->b2 * h->x2 - c->a1 * h->y1 - c->a2 * h->y2;
		h->x2 = h->x1, h->x1 = x;
		h->y2 = h->y1, h->y1 = y;
		x = y;
	}
	return x * k->post_q / (1 << DSP_Q);
}

static void ref_front(dsp_t *d, const int32_t *in, long n) {
	bank_t *a = &d->bank[d->cur], *b = &d->bank[d->next];
	for (long i = 0; i < n; i++) {
		double t = d->fading ? (double)(++d->fade_pos) / d->fade_len : 0;
		if (d->ramping) ramp_step(d);
		for (int ch = 0; ch < 2; ch++) {
			double x = in[2 * i + ch] / (double)(1 << (31 - DSP_Q)) * d->gq[ch] / (1 << DSP_Q);
			if (d->fading) x = (1 - t) * bank_run(a, ch, x) + t * bank_run(b, ch, x);
			else if (bank_live(a)) x = bank_run(a, ch, x);
			d->qbuf[2 * i + ch] = dsp_sat32(dsp_round64(x));
		}
	}
	if (d->fading && d->fade_pos == d->fade_len) fade_done(d);
	if (d->ramping && d->ramp_pos == d->fade_len) gains_install(d);
}

void dsp_reference_front(dsp_t *d);
void dsp_reference_front(dsp_t *d) {
	d->reference = true;
}

/* d runs front in the steady state too: what steady is checked against. */
void dsp_front_only(dsp_t *d);
void dsp_front_only(dsp_t *d) {
	d->front_only = true;
}
#endif

long dsp_process(dsp_t *d, const int32_t *in, long frames, int32_t *out, long cap) {
	long need = dsp_max_out(d, frames);
	if (need < 0 || cap < need || (d->st && in == out)) return -1;
	long done = 0, w = 0;
	while (done < frames) {
		if (!dsp_active(d)) {
			/* The identity, or a fade to it just ended: the exact samples
			 * (never with speed, so w == done). */
			if (out != in) memmove(out + 2 * done, in + 2 * done, (size_t)(frames - done) * 2 * sizeof *in);
			return frames;
		}
		long n = frames - done < CHUNK ? frames - done : CHUNK;
		if (d->fading && n > d->fade_len - d->fade_pos) n = d->fade_len - d->fade_pos;
		if (d->ramping && n > d->fade_len - d->ramp_pos) n = d->fade_len - d->ramp_pos;
		bool direct = !d->st && !d->fading && !d->ramping;
#ifdef DSP_REFERENCE
		direct = direct && !d->reference && !d->front_only;
		if (d->reference) ref_front(d, in + 2 * done, n);
		else
#endif
		if (direct) steady(d, in + 2 * done, n, out + 2 * w);
		else front(d, in + 2 * done, n);
		if (d->st) {
			/* sonic works in 16 bits, and takes them as they are. Priming
			 * and the public frame limit keep buffers large enough on the
			 * supported path. sonic can swallow internal errors, so this
			 * checks surfaced ones only. */
			for (long i = 0; i < 2 * n; i++) d->buf[i] = dsp_q_to_sonic(d->qbuf[i]);
			if (!sonicWriteShortToStream(d->st, d->buf, (int)n)) {
				d->speed_failed = true;
				return -1;
			}
			w += speed_drain(d, out + 2 * w, cap - w);
		} else {
			if (!direct)
				for (long i = 0; i < 2 * n; i++) out[2 * w + i] = dsp_q_to_s32(d->qbuf[i]);
			w += n;
		}
		done += n;
	}
	return w;
}

long dsp_flush(dsp_t *d, int32_t *out, long cap) {
	if (d->speed_failed) return -1;
	if (!d->st) return 0;
	if (cap < dsp_max_out(d, 0)) return -1;
	if (!sonicFlushStream(d->st)) {
		d->speed_failed = true;
		return -1;
	}
	return speed_drain(d, out, cap);
}

void dsp_reset(dsp_t *d) {
	int t = d->pending ? d->pend : d->fading ? d->next : d->cur;
	if (t == d->pend) d->pend = d->cur;
	else if (t == d->next) d->next = d->cur;
	d->cur = t;
	d->fading = d->pending = false;
	bank_t *k = &d->bank[d->cur];
	memset(k->f, 0, sizeof k->f); /* the error-feedback remainders and silence gates too */
	memset(k->svs, 0, sizeof k->svs);
#ifdef DSP_REFERENCE
	memset(k->h, 0, sizeof k->h);
#endif
	gains_install(d);
	if (d->st && !d->speed_failed) speed_drop(d);
}
