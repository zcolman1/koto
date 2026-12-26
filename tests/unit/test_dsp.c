#include "src/engine/dsp.h"
#include "src/engine/dsp_fixed.h"
#include "test.h"
#include "third_party/sonic/sonic.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Wrappers (see the unit_tests link line in the Makefile) that count
 * allocations while watch_alloc is set, and make the next sonic write or flush
 * report failure. They inject only errors sonic reports, not the ones it
 * swallows. The counters and flags are plain globals: safe because the DSP
 * tests run single-threaded, with no other test thread allocating while they
 * watch. */
static bool watch_alloc;
static unsigned alloc_calls;
static bool fail_write, fail_flush;
static unsigned fail_realloc_after;
unsigned test_alloc_fail_at; /* the so-manieth malloc, calloc or realloc from now fails (0: none); for other tests too */
static bool alloc_fails(void) {
	if (!test_alloc_fail_at || --test_alloc_fail_at) return false;
	errno = ENOMEM;
	return true;
}
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
int __real_sonicWriteShortToStream(sonicStream st, const short *in, int n);
int __real_sonicFlushStream(sonicStream st);
void *__wrap_malloc(size_t n) {
	if (watch_alloc) alloc_calls++;
	return alloc_fails() ? NULL : __real_malloc(n);
}
void *__wrap_calloc(size_t n, size_t size) {
	if (watch_alloc) alloc_calls++;
	return alloc_fails() ? NULL : __real_calloc(n, size);
}
void *__wrap_realloc(void *p, size_t n) {
	if (watch_alloc) alloc_calls++;
	if (fail_realloc_after && --fail_realloc_after == 0) return NULL;
	return alloc_fails() ? NULL : __real_realloc(p, n);
}
void __wrap_free(void *p) {
	if (watch_alloc) alloc_calls++;
	__real_free(p);
}
int __wrap_sonicWriteShortToStream(sonicStream st, const short *in, int n) {
	if (fail_write) { fail_write = false; return 0; }
	return __real_sonicWriteShortToStream(st, in, n);
}
int __wrap_sonicFlushStream(sonicStream st) {
	if (fail_flush) { fail_flush = false; return 0; }
	return __real_sonicFlushStream(st);
}

static bool same_eq(const dsp_eq_settings_t *a, const dsp_eq_settings_t *b) {
	if (a->enabled != b->enabled) return false;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *x = &a->bands[i], *y = &b->bands[i];
		if (x->enabled != y->enabled || x->type != y->type || x->hz != y->hz ||
			x->gain_tdb != y->gain_tdb || x->q_x100 != y->q_x100)
			return false;
	}
	return true;
}

static bool same_settings(const dsp_settings_t *a, const dsp_settings_t *b) {
	return a->rg == b->rg && a->preamp_tdb == b->preamp_tdb &&
		   a->balance_db == b->balance_db && a->speed_x100 == b->speed_x100 && a->eq_headroom == b->eq_headroom &&
		   same_eq(&a->eq, &b->eq);
}

/* Parses text into a fresh settings; true when accepted. */
static bool parse_ok(const char *text, dsp_settings_t *out) {
	*out = dsp_settings_neutral();
	return dsp_settings_parse(text, out);
}

/* Text must be rejected and leave a non-neutral destination untouched. */
static bool rejected(const char *text) {
	dsp_settings_t s = dsp_settings_neutral();
	s.rg = RG_ALBUM;
	s.balance_db = 3;
	s.eq.bands[4].hz = 777;
	dsp_settings_t before = s;
	return !dsp_settings_parse(text, &s) && same_settings(&s, &before);
}

static void test_dsp_neutral_defaults(void) {
	static const uint16_t hz[DSP_EQ_BANDS] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
	dsp_settings_t s = dsp_settings_neutral();
	CHECK(dsp_settings_valid(&s));
	CHECK(s.rg == RG_OFF && s.preamp_tdb == 0 && s.balance_db == 0 && s.speed_x100 == 100);
	CHECK(!s.eq.enabled);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		CHECK(!s.eq.bands[i].enabled && s.eq.bands[i].type == DSP_EQ_PEAK);
		CHECK(s.eq.bands[i].hz == hz[i] && s.eq.bands[i].gain_tdb == 0 && s.eq.bands[i].q_x100 == 141);
	}
}

static void test_dsp_settings_valid_ranges(void) {
	dsp_settings_t s = dsp_settings_neutral();
	s.preamp_tdb = 120; CHECK(dsp_settings_valid(&s));
	s.preamp_tdb = 121; CHECK(!dsp_settings_valid(&s));
	s.preamp_tdb = -121; CHECK(!dsp_settings_valid(&s));
	s = dsp_settings_neutral();
	s.balance_db = 21; CHECK(!dsp_settings_valid(&s));
	s = dsp_settings_neutral();
	s.speed_x100 = 52; CHECK(!dsp_settings_valid(&s));
	s.speed_x100 = 45; CHECK(!dsp_settings_valid(&s));
	s.speed_x100 = 300; CHECK(dsp_settings_valid(&s));
	s = dsp_settings_neutral();
	s.rg = (rg_mode_t)3; CHECK(!dsp_settings_valid(&s));
	s = dsp_settings_neutral();
	s.eq.bands[9].hz = 19; CHECK(!dsp_settings_valid(&s)); /* disabled slot too */
	s.eq.bands[9].hz = 20000; CHECK(dsp_settings_valid(&s));
	s.eq.bands[9].gain_tdb = 121; CHECK(!dsp_settings_valid(&s));
	s.eq.bands[9].gain_tdb = -120; CHECK(dsp_settings_valid(&s));
	s.eq.bands[9].q_x100 = 9; CHECK(!dsp_settings_valid(&s));
	s.eq.bands[9].q_x100 = 1001; CHECK(!dsp_settings_valid(&s));
	s.eq.bands[9].q_x100 = 1000; CHECK(dsp_settings_valid(&s));
	s.eq.bands[9].type = (dsp_eq_type_t)3; CHECK(!dsp_settings_valid(&s));
}

static void test_dsp_settings_parse(void) {
	dsp_settings_t s, t;
	char buf[512];

	/* A named preset with the other keys round-trips. */
	CHECK(parse_ok("rg=album preamp=-3.5 eq=quiet balance=2 speed=1.25", &s));
	CHECK(s.rg == RG_ALBUM && s.preamp_tdb == -35 && s.balance_db == 2 && s.speed_x100 == 125);
	CHECK(s.eq.enabled && s.eq.bands[0].gain_tdb == 60);
	CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0);
	CHECK(strcmp(buf, "rg=album preamp=-3.5 eq=quiet balance=2 speed=1.25") == 0);
	CHECK(parse_ok(buf, &t) && same_settings(&s, &t));

	/* The two-filter example fills slots 0 and 1; the rest stay neutral. */
	CHECK(parse_ok("eq=custom peq=1:ls:100:3.0:0.71;1:peak:2800:-4.5:2.00", &s));
	dsp_settings_t n = dsp_settings_neutral();
	CHECK(s.eq.enabled);
	CHECK(s.eq.bands[0].enabled && s.eq.bands[0].type == DSP_EQ_LOW_SHELF && s.eq.bands[0].hz == 100 &&
		  s.eq.bands[0].gain_tdb == 30 && s.eq.bands[0].q_x100 == 71);
	CHECK(s.eq.bands[1].enabled && s.eq.bands[1].type == DSP_EQ_PEAK && s.eq.bands[1].hz == 2800 &&
		  s.eq.bands[1].gain_tdb == -45 && s.eq.bands[1].q_x100 == 200);
	for (int i = 2; i < DSP_EQ_BANDS; i++)
		CHECK(!s.eq.bands[i].enabled && s.eq.bands[i].type == DSP_EQ_PEAK &&
			  s.eq.bands[i].hz == n.eq.bands[i].hz && s.eq.bands[i].gain_tdb == 0 &&
			  s.eq.bands[i].q_x100 == 141);

	/* peq alone means custom; key order is free. */
	CHECK(parse_ok("peq=1:ls:100:3.0:0.71;1:peak:2800:-4.5:2.00", &t));
	CHECK(same_settings(&s, &t));
	CHECK(parse_ok("speed=0.5 peq=1:ls:100:3.0:0.71;1:peak:2800:-4.5:2.00 eq=custom balance=-20", &t));
	CHECK(t.speed_x100 == 50 && t.balance_db == -20 && same_eq(&s.eq, &t.eq));

	/* eq=off keeps the filters with the master bypassed; alone it is neutral. */
	CHECK(parse_ok("eq=off peq=1:hs:8000:-6.0:0.71", &t));
	CHECK(!t.eq.enabled && t.eq.bands[0].enabled && t.eq.bands[0].type == DSP_EQ_HIGH_SHELF);
	CHECK(parse_ok("eq=off", &t) && same_settings(&t, &n));
	CHECK(parse_ok("", &t) && same_settings(&t, &n));
	CHECK(parse_ok("  rg=track   preamp=0.5 ", &t) && t.rg == RG_TRACK && t.preamp_tdb == 5);
	CHECK(parse_ok("preamp=-3.1", &t) && t.preamp_tdb == -31);

	/* Ten custom slots covering each type, disabled and fractional values,
	 * overlapping frequencies and a bypassed master round-trip. */
	s = dsp_settings_neutral();
	s.eq.enabled = false;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		s.eq.bands[i].enabled = i % 3 != 1;
		s.eq.bands[i].type = (dsp_eq_type_t)(i % 3);
		s.eq.bands[i].hz = (uint16_t)(i < 4 ? 1000 : 20 + 2218 * i);
		s.eq.bands[i].gain_tdb = (int16_t)(i * 25 - 120);
		s.eq.bands[i].q_x100 = (uint16_t)(10 + i * 110);
	}
	CHECK(dsp_settings_valid(&s));
	CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0);
	CHECK(strncmp(buf, "rg=off preamp=0.0 eq=off peq=", 29) == 0);
	CHECK(parse_ok(buf, &t) && same_settings(&s, &t));
	s.eq.enabled = true;
	CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "eq=custom peq=") != NULL);
	CHECK(parse_ok(buf, &t) && same_settings(&s, &t));

	/* Rejections leave the destination untouched. */
	static const char *const bad[] = {
		"peq=1:peak:19:0.0:1.41", "peq=1:peak:20001:0.0:1.41",
		"peq=1:peak:1000:12.1:1.41", "peq=1:peak:1000:-12.1:1.41",
		"peq=1:peak:1000:0.0:0.09", "peq=1:peak:1000:0.0:10.01",
		"peq=1:peak:1000:nan:1.41", "peq=1:peak:1000:inf:1.41", "peq=1:peak:1000:0.0:-inf",
		"peq=1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;"
		"1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;"
		"1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41;1:peak:1000:0.0:1.41",
		"peq=1:notch:1000:0.0:1.41", "peq=2:peak:1000:0.0:1.41",
		"peq=", "peq=1:peak:1000:0.0", "peq=1:peak:1000:0.0:1.41:7", "peq=;", "peq=::::",
		"peq=1:peak:1000:0.05:1.41", "peq=1:peak:1000:0.0:1.001",
		"peq=1:peak:1000:0.0:1.41x", "peq=1:peak:1000:0.0:1.41;", "peq=1:peak:1000:0.0:1.41;;1:peak:1000:0.0:1.41",
		"peq=1:peak:1000.5:0.0:1.41", "peq=1:peak:1e3:0.0:1.41", "peq=1:peak:1000:0,0:1.41",
		"eq=custom", "eq=bass peq=1:peak:1000:0.0:1.41", "eq=nosuch",
		"eq=off eq=off", "rg=off rg=track", "balance=1 balance=1",
		"eq=1,2,3,4,5,6,7,8,9,10", "speed=0.52", "speed=3.05", "speed=0.45", "balance=21", "balance=-21",
		"preamp=12.5", "preamp=-12.5", "preamp=0.35", "foo=1", "rg", "rg=", "rg=loud", "=1",
	};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		if (!rejected(bad[i])) fprintf(stderr, "not rejected: %s\n", bad[i]);
		CHECK(rejected(bad[i]));
	}
}

/* The ten filters as peq= text, and back. */
static void test_dsp_filters_text(void) {
	char buf[400];
	dsp_eq_settings_t n = dsp_eq_neutral();
	const char *want = "0:peak:31:0.0:1.41;0:peak:62:0.0:1.41;0:peak:125:0.0:1.41;0:peak:250:0.0:1.41;"
		"0:peak:500:0.0:1.41;0:peak:1000:0.0:1.41;0:peak:2000:0.0:1.41;0:peak:4000:0.0:1.41;"
		"0:peak:8000:0.0:1.41;0:peak:16000:0.0:1.41";
	int len = dsp_eq_format_filters(&n, buf, sizeof buf);
	CHECK(len == (int)strlen(want));
	CHECK(strcmp(buf, want) == 0);
	CHECK(dsp_eq_format_filters(&n, NULL, 0) == (int)strlen(want));
	dsp_eq_settings_t back = dsp_eq_neutral();
	back.bands[3].enabled = true;
	back.bands[3].gain_tdb = 50;
	CHECK(dsp_eq_parse_filters(want, &back));
	CHECK(memcmp(back.bands, n.bands, sizeof n.bands) == 0);

	dsp_eq_settings_t e = dsp_eq_neutral();
	e.enabled = true;
	CHECK(dsp_eq_parse_filters("1:hs:8000:-2.5:0.70", &e));
	CHECK(e.enabled); /* untouched */
	CHECK(e.bands[0].enabled && e.bands[0].type == DSP_EQ_HIGH_SHELF && e.bands[0].hz == 8000 &&
		e.bands[0].gain_tdb == -25 && e.bands[0].q_x100 == 70);
	for (int i = 1; i < DSP_EQ_BANDS; i++)
		CHECK(memcmp(&e.bands[i], &n.bands[i], sizeof n.bands[i]) == 0);

	dsp_eq_settings_t keep = e;
	CHECK(!dsp_eq_parse_filters("1:lp:8000:0:1", &e));
	CHECK(memcmp(&e, &keep, sizeof e) == 0);
	const char *eleven = "0:peak:31:0.0:1.41;0:peak:62:0.0:1.41;0:peak:125:0.0:1.41;0:peak:250:0.0:1.41;"
		"0:peak:500:0.0:1.41;0:peak:1000:0.0:1.41;0:peak:2000:0.0:1.41;0:peak:4000:0.0:1.41;"
		"0:peak:8000:0.0:1.41;0:peak:16000:0.0:1.41;0:peak:20:0.0:1.41";
	CHECK(!dsp_eq_parse_filters(eleven, &e));
	CHECK(memcmp(&e, &keep, sizeof e) == 0);
}

static void test_dsp_presets(void) {
	static const int gains[][DSP_EQ_BANDS] = {
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{6, 5, 4, 2, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0, 0, 2, 4, 5, 6},
		{-2, -2, -1, 0, 2, 3, 3, 2, 0, -1},
		{-6, -4, -2, 0, 2, 3, 3, 2, 0, -2},
		{6, 4, 2, 0, 0, 0, 0, 0, 2, 4},
	};
	static const char *const names[] = {"flat", "bass", "treble", "vocal", "spoken", "quiet"};
	CHECK(dsp_preset_count == 6);
	for (size_t p = 0; p < dsp_preset_count && p < 6; p++) {
		CHECK(strcmp(dsp_presets[p].name, names[p]) == 0);
		dsp_eq_settings_t want = dsp_eq_neutral();
		want.enabled = true;
		for (int i = 0; i < DSP_EQ_BANDS; i++) {
			want.bands[i].gain_tdb = (int16_t)(gains[p][i] * 10);
			want.bands[i].enabled = gains[p][i] != 0;
		}
		CHECK(same_eq(&dsp_presets[p].eq, &want));

		dsp_settings_t s = dsp_settings_neutral(), t;
		s.eq = dsp_presets[p].eq;
		CHECK(dsp_settings_valid(&s));
		char buf[256], expect[64];
		CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0);
		snprintf(expect, sizeof expect, "rg=off preamp=0.0 eq=%s balance=0 speed=1.00", names[p]);
		CHECK(strcmp(buf, expect) == 0);
		CHECK(parse_ok(buf, &t) && same_settings(&s, &t));

		/* Editing anything but the gains, or a gain, leaves the preset. */
		dsp_settings_t e = s;
		e.eq.bands[5].hz = 1001;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0 && strstr(buf, "eq=custom peq=") != NULL);
		e = s; e.eq.bands[5].type = DSP_EQ_LOW_SHELF;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0 && strstr(buf, "eq=custom peq=") != NULL);
		e = s; e.eq.bands[5].q_x100 = 142;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0 && strstr(buf, "eq=custom peq=") != NULL);
		e = s; e.eq.bands[5].enabled = !e.eq.bands[5].enabled;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0 && strstr(buf, "eq=custom peq=") != NULL);
		e = s; e.eq.bands[9].gain_tdb += 5;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0 && strstr(buf, "eq=custom peq=") != NULL);
		e = s; e.eq.enabled = false;
		CHECK(dsp_settings_format(&e, buf, sizeof buf) > 0);
		CHECK((strstr(buf, "eq=off peq=") != NULL) == (p != 0)); /* flat bypassed is neutral */
	}
	dsp_settings_t n = dsp_settings_neutral();
	char buf[128];
	CHECK(dsp_settings_format(&n, buf, sizeof buf) > 0);
	CHECK(strcmp(buf, "rg=off preamp=0.0 eq=off balance=0 speed=1.00") == 0);

	/* flat changes nothing, so it leaves the chain inactive; the others not. */
	dsp_t *d = dsp_create();
	for (size_t p = 0; p < dsp_preset_count; p++) {
		dsp_settings_t s = dsp_settings_neutral();
		s.eq = dsp_presets[p].eq;
		CHECK(dsp_configure(d, 44100, &s));
		CHECK(dsp_active(d) == (p != 0));
	}
	dsp_destroy(d);
}

static void test_dsp_settings_format_bounds(void) {
	dsp_settings_t s = dsp_settings_neutral(), t;
	s.eq.enabled = true;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		s.eq.bands[i].enabled = true;
		s.eq.bands[i].type = (dsp_eq_type_t)(i % 3);
		s.eq.bands[i].gain_tdb = (int16_t)(i * 10 - 45);
	}
	char full[512];
	int need = dsp_settings_format(&s, full, sizeof full);
	CHECK(need > 100 && (size_t)need == strlen(full));
	CHECK(parse_ok(full, &t) && same_settings(&s, &t));

	/* Capacities 0, 1, need and need + 1, between guard bytes. */
	static const size_t caps[] = {0, 1, 0, 0};
	for (int k = 0; k < 4; k++) {
		size_t cap = k == 2 ? (size_t)need : k == 3 ? (size_t)need + 1 : caps[k];
		char guarded[600];
		memset(guarded, 0x5a, sizeof guarded);
		char *buf = guarded + 16;
		CHECK(dsp_settings_format(&s, buf, cap) == need);
		for (int i = 0; i < 16; i++) CHECK(guarded[i] == 0x5a);
		for (size_t i = cap; i < cap + 16; i++)
			CHECK(buf[i] == 0x5a);
		if (cap > 0) {
			CHECK(buf[cap < (size_t)need + 1 ? cap - 1 : (size_t)need] == '\0');
			CHECK(strncmp(buf, full, cap - 1) == 0);
		}
		if (k == 3) CHECK(strcmp(buf, full) == 0 && parse_ok(buf, &t) && same_settings(&s, &t));
	}

	s.speed_x100 = 52;
	CHECK(dsp_settings_format(&s, full, sizeof full) == -1);
	CHECK(dsp_settings_format(&s, NULL, 0) == -1);
}

/* --- the chain: references and helpers ---------------------------------- */

#define RATE 44100
#define FADE 882 /* ceil(0.020 x 44100) frames */
#define S32 2147483648.0
/* Reference comparisons allow float rounding and the float dB that
 * dsp_gain_db reports: 1024 of 2^31 is -126 dBFS. */
#define REF_TOL 1024

/* An RBJ Audio EQ Cookbook biquad, normalized by a0, written independently
 * of dsp.c. */
typedef struct {
	double b0, b1, b2, a1, a2;
} ref_coef_t;

static ref_coef_t ref_design(dsp_eq_type_t type, double f0, double gain_db, double q, double rate) {
	double A = pow(10, gain_db / 40), w0 = 2 * M_PI * f0 / rate;
	double cw = cos(w0), alpha = sin(w0) / (2 * q), sa = 2 * sqrt(A) * alpha;
	double b0, b1, b2, a0, a1, a2;
	if (type == DSP_EQ_PEAK) {
		b0 = 1 + alpha * A, b1 = -2 * cw, b2 = 1 - alpha * A;
		a0 = 1 + alpha / A, a1 = -2 * cw, a2 = 1 - alpha / A;
	} else if (type == DSP_EQ_LOW_SHELF) {
		b0 = A * ((A + 1) - (A - 1) * cw + sa), b1 = 2 * A * ((A - 1) - (A + 1) * cw);
		b2 = A * ((A + 1) - (A - 1) * cw - sa);
		a0 = (A + 1) + (A - 1) * cw + sa, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sa;
	} else {
		b0 = A * ((A + 1) + (A - 1) * cw + sa), b1 = -2 * A * ((A - 1) + (A + 1) * cw);
		b2 = A * ((A + 1) + (A - 1) * cw - sa);
		a0 = (A + 1) - (A - 1) * cw + sa, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sa;
	}
	return (ref_coef_t){b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

/* |H| in dB at f Hz, by evaluating the transfer function at e^jw. */
static double ref_coef_db(const ref_coef_t *c, double f, double rate) {
	double w = 2 * M_PI * f / rate, c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
	double nr = c->b0 + c->b1 * c1 + c->b2 * c2, ni = -(c->b1 * s1 + c->b2 * s2);
	double dr = 1 + c->a1 * c1 + c->a2 * c2, di = -(c->a1 * s1 + c->a2 * s2);
	return 10 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
}

/* The slowest pole's time constant, in frames. */
static double ref_pole_tau(const ref_coef_t *c) {
	double disc = c->a1 * c->a1 - 4 * c->a2, r;
	if (disc < 0) {
		r = sqrt(c->a2);
	} else {
		double s = sqrt(disc);
		r = fmax(fabs(-c->a1 + s), fabs(-c->a1 - s)) / 2;
	}
	return -1 / log(r);
}

static bool ref_effective(const dsp_eq_settings_t *eq, int i, uint32_t rate) {
	const dsp_eq_band_t *b = &eq->bands[i];
	return eq->enabled && b->enabled && b->gain_tdb != 0 && b->hz * 100L < rate * 45L;
}

/* A reference EQ: the effective slots in order, each with its own DF1
 * history per channel, then the headroom. */
typedef struct {
	int n, idx[DSP_EQ_BANDS];
	bool on[DSP_EQ_BANDS];
	dsp_eq_type_t type[DSP_EQ_BANDS];
	ref_coef_t c[DSP_EQ_BANDS];
	double h[DSP_EQ_BANDS][2][4]; /* x1 x2 y1 y2 */
	double gain;
} ref_bank_t;

static void ref_bank_init(ref_bank_t *b, const dsp_eq_settings_t *eq, uint32_t rate, double headroom_db) {
	memset(b, 0, sizeof *b);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *x = &eq->bands[i];
		b->type[i] = x->type;
		if (!ref_effective(eq, i, rate)) continue;
		b->on[i] = true;
		b->c[i] = ref_design(x->type, x->hz, x->gain_tdb / 10.0, x->q_x100 / 100.0, rate);
		b->idx[b->n++] = i;
	}
	b->gain = pow(10, headroom_db / 20);
}

/* Copies the histories of the slots keep[] names from one bank to another;
 * the rest start from silence. */
static void ref_bank_seed(ref_bank_t *to, const ref_bank_t *from, const bool keep[DSP_EQ_BANDS]) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		if (keep[i]) memcpy(to->h[i], from->h[i], sizeof to->h[i]);
		else memset(to->h[i], 0, sizeof to->h[i]);
	}
}

/* D7's rule: effective before and after, with the same type. */
static void ref_bank_seed_rule(ref_bank_t *to, const ref_bank_t *from) {
	bool keep[DSP_EQ_BANDS];
	for (int i = 0; i < DSP_EQ_BANDS; i++) keep[i] = from->on[i] && to->on[i] && from->type[i] == to->type[i];
	ref_bank_seed(to, from, keep);
}

static double ref_bank_run(ref_bank_t *b, int ch, double x) {
	if (!b->n) return x;
	for (int k = 0; k < b->n; k++) {
		const ref_coef_t *c = &b->c[b->idx[k]];
		double *h = b->h[b->idx[k]][ch];
		double y = c->b0 * x + c->b1 * h[0] + c->b2 * h[1] - c->a1 * h[2] - c->a2 * h[3];
		h[1] = h[0], h[0] = x, h[3] = h[2], h[2] = y;
		x = y;
	}
	return x * b->gain;
}

static double ref_bank_db(const ref_bank_t *b, double f, double rate) {
	double db = 0;
	for (int k = 0; k < b->n; k++) db += ref_coef_db(&b->c[b->idx[k]], f, rate);
	return db;
}

/* The reference response of s's EQ at f Hz, in dB, without headroom. */
static double ref_db(const dsp_settings_t *s, uint32_t rate, double f) {
	ref_bank_t b;
	ref_bank_init(&b, &s->eq, rate, 0);
	return ref_bank_db(&b, f, rate);
}

/* The headroom dsp.c gives an EQ at rate, in dB. */
static double headroom_of(const dsp_eq_settings_t *eq, uint32_t rate) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = dsp_settings_neutral();
	s.eq = *eq;
	CHECK(dsp_configure(d, rate, &s));
	double db = dsp_gain_db(d);
	dsp_destroy(d);
	return db;
}

/* The chain's float stage and its s32 conversion, for references. */
static double ref_in(int32_t s) {
	return (float)s * (1.0f / 2147483648.0f);
}

static int32_t ref_out(double v) {
	double s = (double)(float)v * S32;
	if (s >= 2147483647.0) return INT32_MAX;
	if (s <= -S32) return INT32_MIN;
	return (int32_t)lrint(s);
}

static long max_diff(const int32_t *a, const int32_t *b, long samples) {
	long m = 0;
	for (long i = 0; i < samples; i++) {
		long d = labs((long)a[i] - (long)b[i]);
		if (d > m) m = d;
	}
	return m;
}

static uint32_t noise_rng(uint32_t *s) {
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

/* Independent uniform noise on both channels, |v| < amp of full scale. */
static void fill_noise(int32_t *buf, long frames, uint32_t seed, double amp) {
	for (long i = 0; i < 2 * frames; i++)
		buf[i] = (int32_t)lrint((noise_rng(&seed) / 4294967296.0 * 2 - 1) * amp * S32);
}

/* A settings value with one EQ slot (slot 0) and the master on. */
static dsp_settings_t eq_one(dsp_eq_type_t type, int hz, int gain_tdb, int q_x100) {
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	s.eq.bands[0] = (dsp_eq_band_t){true, type, (uint16_t)hz, (int16_t)gain_tdb, (uint16_t)q_x100};
	return s;
}

/* Frames to settle s's effective filters: at least 4096, 10 x Q / (pi f0)
 * seconds, and 10 time constants of the slowest pole (which is far slower
 * than Q / (pi f0) for a low Q). */
static long settle_for(const dsp_settings_t *s, uint32_t rate) {
	double frames = 4096;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		if (!ref_effective(&s->eq, i, rate)) continue;
		const dsp_eq_band_t *b = &s->eq.bands[i];
		double q = b->q_x100 / 100.0;
		ref_coef_t c = ref_design(b->type, b->hz, b->gain_tdb / 10.0, q, rate);
		frames = fmax(frames, 10 * q * rate / (M_PI * b->hz));
		frames = fmax(frames, 10 * ref_pole_tau(&c));
	}
	return (long)ceil(frames);
}

typedef struct {
	double db;                 /* output / input, RMS */
	double peak_in, peak_out;  /* of full scale */
	bool clipped;              /* an output sample at INT32_MIN or INT32_MAX */
} tone_t;

/* Measured frames for a tone: a whole number of periods, at least 10 and
 * 8192 frames (8192 for DC and Nyquist). */
static long tone_window(double f, uint32_t rate) {
	if (f == 0 || 2 * f == rate) return 8192;
	long k = (long)ceil(8192 * f / rate);
	if (k < 10) k = 10;
	return lround(k * rate / f);
}

static double tone_sample(double f, uint32_t rate, double amp, long n) {
	if (f == 0) return amp;
	if (2 * f == rate) return n & 1 ? -amp : amp;
	return amp * sin(2 * M_PI * fmod(f * n, rate) / rate);
}

/* Plays tones at fl and fr Hz (0: a constant, rate / 2: alternating +-amp)
 * on the left and right channels through d, and measures each after settle
 * frames over its tone_window. */
static void tone2(dsp_t *d, uint32_t rate, double fl, double fr, double amp, long settle, tone_t t[2]) {
	enum { BLK = 4096 };
	static int32_t in[2 * BLK], out[2 * BLK];
	double f[2] = {fl, fr}, ss_in[2] = {0, 0}, ss_out[2] = {0, 0};
	long win[2] = {tone_window(fl, rate), tone_window(fr, rate)};
	long total = settle + (win[0] > win[1] ? win[0] : win[1]);
	memset(t, 0, 2 * sizeof *t);
	for (long n0 = 0; n0 < total; n0 += BLK) {
		long len = total - n0 < BLK ? total - n0 : BLK;
		for (long i = 0; i < len; i++)
			for (int ch = 0; ch < 2; ch++) in[2 * i + ch] = (int32_t)lrint(tone_sample(f[ch], rate, amp, n0 + i) * S32);
		CHECK(dsp_process(d, in, len, out, len) == len);
		for (long i = 0; i < len; i++)
			for (int ch = 0; ch < 2; ch++) {
				long n = n0 + i;
				if (n < settle || n >= settle + win[ch]) continue;
				double x = in[2 * i + ch] / S32, y = out[2 * i + ch] / S32;
				ss_in[ch] += x * x;
				ss_out[ch] += y * y;
				t[ch].peak_in = fmax(t[ch].peak_in, fabs(x));
				t[ch].peak_out = fmax(t[ch].peak_out, fabs(y));
				if (out[2 * i + ch] == INT32_MAX || out[2 * i + ch] == INT32_MIN) t[ch].clipped = true;
			}
	}
	for (int ch = 0; ch < 2; ch++) t[ch].db = 10 * log10(ss_out[ch] / ss_in[ch]);
}

static tone_t tone(dsp_t *d, uint32_t rate, double f, double amp, long settle) {
	tone_t t[2];
	tone2(d, rate, f, f, amp, settle, t);
	return t[0];
}

/* Measures d, configured with s at rate (ReplayGain off), at fl and fr from a
 * reset, takes its headroom out, and checks both against the reference within
 * tol dB. */
static void check_eq_at(dsp_t *d, const dsp_settings_t *s, uint32_t rate, double fl, double fr, double tol) {
	tone_t t[2];
	double f[2] = {fl, fr};
	dsp_reset(d);
	tone2(d, rate, fl, fr, 0.1, settle_for(s, rate), t);
	double hr = dsp_gain_db(d);
	for (int ch = 0; ch < 2; ch++) {
		double want = ref_db(s, rate, f[ch]), got = t[ch].db - hr;
		if (!(fabs(got - want) <= tol))
			fprintf(stderr, "eq at %.2f Hz (rate %u): %.3f dB, reference %.3f\n", f[ch], rate, got, want);
		CHECK(fabs(got - want) <= tol);
		CHECK(!t[ch].clipped);
	}
}

/* The gain of d at f Hz in dB, headroom included, after s's settling. */
static double gain_at(dsp_t *d, const dsp_settings_t *s, uint32_t rate, double f) {
	dsp_reset(d);
	return tone(d, rate, f, 0.1, settle_for(s, rate)).db;
}

/* A ReplayGain-only chain at RATE. */
static dsp_t *rg_chain(rg_mode_t mode, int preamp_hdb, float track_db, float track_peak, float album_db,
					   float album_peak) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = dsp_settings_neutral();
	s.rg = mode;
	s.preamp_tdb = (int16_t)(preamp_hdb * 5);
	CHECK(dsp_configure(d, RATE, &s));
	media_gain_t g = {track_db, track_peak, album_db, album_peak};
	dsp_set_gain(d, &g);
	return d;
}

/* --- the chain: tests --------------------------------------------------- */

static void test_dsp_neutral_inactive(void) {
	static const int32_t in[8] = {INT32_MAX, INT32_MIN, 1, -1, 123456789, -987654321, 0x7fffff01, 3};
	int32_t out[8], same[8];
	dsp_t *d = dsp_create();
	CHECK(d != NULL);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	dsp_settings_t s = dsp_settings_neutral();
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);

	/* ReplayGain on: an untagged track, and one tagged 0 dB within its peak. */
	s.rg = RG_TRACK;
	CHECK(dsp_configure(d, RATE, &s));
	dsp_set_gain(d, NULL);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	media_gain_t g = media_gain_unknown();
	g.track_db = 0.0f;
	g.track_peak = 0.5f;
	dsp_set_gain(d, &g);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);

	/* A speed other than 1 is active on its own; back at 1 it is not. */
	s.speed_x100 = 150;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d));
	s.speed_x100 = 100;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(!dsp_active(d));
	CHECK(dsp_max_out(d, 100) == 100);

	/* An inactive chain copies, in place too. */
	CHECK(dsp_process(d, in, 4, out, 4) == 4);
	CHECK(memcmp(in, out, sizeof in) == 0);
	memcpy(same, in, sizeof in);
	CHECK(dsp_process(d, same, 4, same, 4) == 4);
	CHECK(memcmp(in, same, sizeof in) == 0);
	CHECK(dsp_process(d, in, 4, out, 3) == -1);
	CHECK(dsp_process(d, in, 0, out, 0) == 0);
	CHECK(dsp_flush(d, out, 4) == 0);
	dsp_destroy(d);
	dsp_destroy(NULL);
}

static void test_dsp_rg_track_gain(void) {
	dsp_t *d = rg_chain(RG_TRACK, 0, -6.02f, NAN, NAN, NAN);
	CHECK(dsp_active(d));
	CHECK(fabs(dsp_gain_db(d) - -6.02) <= 0.01);
	tone_t t = tone(d, RATE, 1000, 0.5, 4096);
	CHECK(fabs(pow(10, t.db / 20) - 0.5) <= 0.002);

	/* In place gives the same as out of place. */
	int32_t a[2 * 64], b[2 * 64];
	fill_noise(a, 64, 7, 0.5);
	CHECK(dsp_process(d, a, 64, b, 64) == 64);
	CHECK(dsp_process(d, a, 64, a, 64) == 64);
	CHECK(memcmp(a, b, sizeof a) == 0);
	dsp_destroy(d);
}

static void test_dsp_rg_album_and_fallback(void) {
	dsp_t *d = rg_chain(RG_ALBUM, 0, -8, NAN, -3, NAN);
	CHECK(fabs(dsp_gain_db(d) - -3.0) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - -3.0) <= 0.01);
	dsp_destroy(d);
	/* Album mode without an album gain uses the track's, and the reverse. */
	d = rg_chain(RG_ALBUM, 0, -8, NAN, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - -8.0) <= 0.01);
	dsp_destroy(d);
	d = rg_chain(RG_TRACK, 0, NAN, NAN, -3, NAN);
	CHECK(fabs(dsp_gain_db(d) - -3.0) <= 0.01);
	dsp_destroy(d);
	d = rg_chain(RG_TRACK, 0, -8, NAN, -3, NAN);
	CHECK(fabs(dsp_gain_db(d) - -8.0) <= 0.01);
	dsp_destroy(d);
}

static void test_dsp_rg_clip_prevention(void) {
	dsp_t *d = rg_chain(RG_TRACK, 0, 6, 0.9f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 0.915) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - 0.915) <= 0.01);
	dsp_destroy(d);
	/* No peak, no prevention up to +6 dB: the s32 conversion saturates instead. */
	d = rg_chain(RG_TRACK, 0, 6, NAN, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 6.0) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.25, 4096).db - 6.0) <= 0.01);
	tone_t t = tone(d, RATE, 1000, 0.9, 4096);
	CHECK(t.clipped);
	dsp_destroy(d);
	/* The album peak goes with the album gain. */
	d = rg_chain(RG_ALBUM, 0, 6, NAN, 6, 0.9f);
	CHECK(fabs(dsp_gain_db(d) - 0.915) <= 0.01);
	dsp_destroy(d);
}

static void test_dsp_preamp_positive(void) {
	dsp_t *d = rg_chain(RG_TRACK, 12, -10, 0.2f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - -4.0) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - -4.0) <= 0.01);
	dsp_destroy(d);
	d = rg_chain(RG_TRACK, 12, 0, 0.9f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 0.915) <= 0.01);
	dsp_destroy(d);
}

/* ReplayGain +15 dB with a peak of 0.01 (40 dB of room) and a +12 dB preamp:
 * the gain stops at +24 dB, and dsp_gain_db reports what is applied. */
static void test_dsp_gain_report_clamped(void) {
	dsp_t *d = rg_chain(RG_TRACK, 24, 15, 0.01f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 24.0) <= 1e-6);
	CHECK(fabs(tone(d, RATE, 1000, 0.01, 4096).db - 24.0) <= 0.01);
	dsp_destroy(d);
	/* With no peak (every Opus R128 gain) it stops at +6 dB, preamp included. */
	d = rg_chain(RG_TRACK, 24, 15, NAN, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 6.0) <= 1e-6);
	dsp_destroy(d);
	/* A gain outside -30..+20 dB is none: untagged, or the other mode's. */
	d = rg_chain(RG_TRACK, 0, 40, 0.01f, NAN, NAN);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	dsp_destroy(d);
	d = rg_chain(RG_TRACK, 0, -31, NAN, -3, NAN);
	CHECK(fabs(dsp_gain_db(d) - -3.0) <= 0.01);
	dsp_destroy(d);
}

/* A cut applies to every track, ReplayGain or not; a boost only on top of a
 * track's ReplayGain. */
static void test_dsp_preamp_cut_always(void) {
	const rg_mode_t modes[2] = {RG_OFF, RG_TRACK};
	for (int m = 0; m < 2; m++) {
		dsp_t *d = rg_chain(modes[m], -12, NAN, NAN, NAN, NAN);
		CHECK(dsp_active(d));
		CHECK(fabs(dsp_gain_db(d) - -6.0) <= 0.01);
		CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - -6.0) <= 0.01);
		dsp_destroy(d);
		d = rg_chain(modes[m], 12, NAN, NAN, NAN, NAN);
		CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
		dsp_destroy(d);
	}
	dsp_t *d = rg_chain(RG_OFF, 12, 0, 0.5f, NAN, NAN);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	dsp_destroy(d);
	d = rg_chain(RG_TRACK, -12, 0, NAN, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - -6.0) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - -6.0) <= 0.01);
	dsp_destroy(d);
	/* The cut comes after the peak's cap: +6 dB capped at +0.915, then -6. */
	d = rg_chain(RG_TRACK, -12, 6, 0.9f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - (0.915 - 6.0)) <= 0.01);
	CHECK(fabs(tone(d, RATE, 1000, 0.5, 4096).db - (0.915 - 6.0)) <= 0.01);
	dsp_destroy(d);
}

/* The preamp's cut and the EQ's headroom are one: the larger of the two
 * applies, never both. Under a cut deeper than every EQ needs, switching EQs
 * keeps the gain where it is. */
static void test_dsp_preamp_shares_eq_headroom(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t off = dsp_settings_neutral();
	dsp_settings_t eq3 = eq_one(DSP_EQ_PEAK, 1000, 30, 100), eq6 = eq_one(DSP_EQ_PEAK, 1000, 60, 100);
	dsp_settings_t *all[3] = {&off, &eq3, &eq6};
	for (int i = 0; i < 3; i++) {
		all[i]->preamp_tdb = -80; /* -8 dB */
		CHECK(dsp_configure(d, RATE, all[i]));
		CHECK(dsp_active(d));
		CHECK(fabs(dsp_gain_db(d) - -8.0) <= 1e-6);
		/* Far from the peak, the EQ is flat: the cut alone. */
		CHECK(fabs(gain_at(d, all[i], RATE, 40) - -8.0) <= 0.05);
	}
	/* At the peak, the boost on top of the cut, unclipped at full scale. */
	CHECK(fabs(gain_at(d, &eq6, RATE, 1000) - -2.0) <= 0.05);
	dsp_reset(d);
	CHECK(!tone(d, RATE, 1000, 0.99, settle_for(&eq6, RATE)).clipped);
	/* A cut smaller than the EQ needs: the EQ's headroom, alone. */
	eq6.preamp_tdb = -40; /* -4 dB */
	CHECK(dsp_configure(d, RATE, &eq6));
	double h = dsp_eq_headroom_db(&eq6.eq, RATE);
	CHECK(h < -6 && h > -6.3);
	CHECK(fabs(dsp_gain_db(d) - h) <= 1e-5);
	CHECK(fabs(gain_at(d, &eq6, RATE, 40) - h) <= 0.05);
	eq6.preamp_tdb = 0;
	CHECK(dsp_configure(d, RATE, &eq6));
	CHECK(fabs(dsp_gain_db(d) - h) <= 1e-5);
	/* A boost (ReplayGain's) stays before the EQ, and the headroom is the EQ's. */
	eq6.rg = RG_TRACK;
	eq6.preamp_tdb = 30;
	CHECK(dsp_configure(d, RATE, &eq6));
	media_gain_t g = {-6, NAN, NAN, NAN};
	dsp_set_gain(d, &g);
	CHECK(fabs(dsp_gain_db(d) - (-3 + h)) <= 1e-5);
	dsp_destroy(d);
}

/* eq_headroom off (the app's): the EQ stage's gain is the preamp's cut alone, the EQ's headroom never deeper, so a
 * boost plays as designed and a full-scale tone at it clips; the flag round-trips as text, and changing it rebuilds
 * the bank. */
static void test_dsp_eq_headroom_off(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1000, 60, 100);
	s.eq_headroom = false;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d) && dsp_gain_db(d) == 0);
	CHECK(fabs(gain_at(d, &s, RATE, 1000) - 6.0) <= 0.05);
	dsp_reset(d);
	CHECK(tone(d, RATE, 1000, 0.99, settle_for(&s, RATE)).clipped);
	s.preamp_tdb = -31; /* shallower than the -6.1 dB the EQ needs: still the cut alone */
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(fabs(dsp_gain_db(d) - -3.1) <= 1e-5);
	CHECK(fabs(gain_at(d, &s, RATE, 40) - -3.1) <= 0.05);
	CHECK(fabs(gain_at(d, &s, RATE, 1000) - 2.9) <= 0.05);
	s.eq_headroom = true; /* the same EQ and cut with the headroom: deeper */
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_gain_db(d) < -6);

	char buf[512];
	s.eq_headroom = false;
	CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0);
	CHECK(strstr(buf, " headroom=off") && strcmp(strstr(buf, " headroom=off"), " headroom=off") == 0);
	dsp_settings_t t;
	CHECK(parse_ok(buf, &t) && !t.eq_headroom && same_settings(&s, &t));
	CHECK(parse_ok("headroom=on", &t) && t.eq_headroom && parse_ok("rg=off", &t) && t.eq_headroom);
	CHECK(!parse_ok("headroom=no", &t) && !parse_ok("headroom=off headroom=off", &t));
	s.eq_headroom = true;
	CHECK(dsp_settings_format(&s, buf, sizeof buf) > 0 && !strstr(buf, "headroom"));
	dsp_destroy(d);
}

/* A preamp change under an EQ that needs more headroom than either cut: the
 * level holds through the change, with no bulge while the gains move. */
static void test_dsp_preamp_under_eq_holds(void) {
	enum { P = 4000, N = P + FADE + 2000 };
	static int32_t in[2 * N], out[2 * N];
	const double amp = 0.25;
	for (long i = 0; i < N; i++)
		for (int ch = 0; ch < 2; ch++) in[2 * i + ch] = (int32_t)lrint(tone_sample(50, RATE, amp, i) * S32);
	dsp_settings_t s0 = eq_one(DSP_EQ_PEAK, 4000, 120, 200), s1 = s0; /* +12 dB: -12.1 dB of headroom */
	s0.preamp_tdb = -120;
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s0));
	double h = dsp_gain_db(d);
	CHECK(h < -12);
	CHECK(dsp_process(d, in, P, out, P) == P);
	CHECK(dsp_configure(d, RATE, &s1));
	CHECK(fabs(dsp_gain_db(d) - h) <= 1e-6);
	CHECK(dsp_process(d, in + 2 * P, N - P, out + 2 * P, N - P) == N - P);
	/* 50 Hz is far below the peak: the output is the input times the headroom. */
	double worst = 0;
	for (long n = P / 2; n < N; n++)
		for (int ch = 0; ch < 2; ch++) {
			double want = in[2 * n + ch] * pow(10, h / 20);
			worst = fmax(worst, fabs(out[2 * n + ch] - want) / (amp * S32));
		}
	CHECK(worst < 0.01); /* within 1% of the tone's amplitude throughout */
	dsp_destroy(d);
}

static void test_dsp_eq_peak_frequency_gain_q(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1379, 63, 237);
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d));
	check_eq_at(d, &s, RATE, 1379, 1379 / 2.0, 0.1);
	check_eq_at(d, &s, RATE, 2 * 1379, 2 * 1379, 0.1);
	/* The measured centre is the boost itself. */
	CHECK(fabs(gain_at(d, &s, RATE, 1379) - dsp_gain_db(d) - 6.3) <= 0.1);

	/* Moved and widened, live. */
	s = eq_one(DSP_EQ_PEAK, 2357, 63, 71);
	CHECK(dsp_configure(d, RATE, &s));
	check_eq_at(d, &s, RATE, 2357, 2357 / 2.0, 0.1);
	check_eq_at(d, &s, RATE, 2 * 2357, 2 * 2357, 0.1);
	CHECK(fabs(gain_at(d, &s, RATE, 2357) - dsp_gain_db(d) - 6.3) <= 0.1);

	/* Cuts. */
	s = eq_one(DSP_EQ_PEAK, 2357, -45, 71);
	CHECK(dsp_configure(d, RATE, &s));
	check_eq_at(d, &s, RATE, 2357, 2357 / 2.0, 0.1);
	check_eq_at(d, &s, RATE, 2 * 2357, 2 * 2357, 0.1);
	CHECK(dsp_gain_db(d) == 0);
	s = eq_one(DSP_EQ_PEAK, 1379, -45, 237);
	CHECK(dsp_configure(d, RATE, &s));
	check_eq_at(d, &s, RATE, 1379, 1379 / 2.0, 0.1);
	check_eq_at(d, &s, RATE, 2 * 1379, 2 * 1379, 0.1);
	CHECK(fabs(gain_at(d, &s, RATE, 1379) - -4.5) <= 0.1);
	dsp_destroy(d);
}

/* Where the reference response of s is highest and lowest, 10 Hz..20 kHz. */
static void ref_extremes(const dsp_settings_t *s, uint32_t rate, double *fmax_hz, double *fmin_hz) {
	double hi = -1e9, lo = 1e9;
	for (int k = 0; k <= 2000; k++) {
		double f = 10 * pow(2000, k / 2000.0), db = ref_db(s, rate, f);
		if (db > hi) hi = db, *fmax_hz = f;
		if (db < lo) lo = db, *fmin_hz = f;
	}
}

static void test_dsp_eq_shelves(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = eq_one(DSP_EQ_LOW_SHELF, 100, 60, 71);
	CHECK(dsp_configure(d, RATE, &s));
	tone_t t[2];
	tone2(d, RATE, 20, 10000, 0.1, settle_for(&s, RATE), t);
	CHECK(fabs(t[0].db - t[1].db - 6) <= 0.2);

	s = eq_one(DSP_EQ_HIGH_SHELF, 4000, -60, 71);
	CHECK(dsp_configure(d, RATE, &s));
	dsp_reset(d);
	tone2(d, RATE, 20000, 100, 0.1, settle_for(&s, RATE), t);
	CHECK(fabs(t[0].db - t[1].db - -6) <= 0.3);

	/* Resonant shelves: the overshoot and the dip follow the reference. */
	static const dsp_eq_type_t types[] = {DSP_EQ_LOW_SHELF, DSP_EQ_LOW_SHELF, DSP_EQ_HIGH_SHELF, DSP_EQ_HIGH_SHELF};
	static const int hz[] = {100, 100, 4000, 4000}, gain[] = {60, -60, 60, -60};
	for (int k = 0; k < 4; k++) {
		s = eq_one(types[k], hz[k], gain[k], 200);
		CHECK(dsp_configure(d, RATE, &s));
		double hi, lo;
		ref_extremes(&s, RATE, &hi, &lo);
		CHECK(ref_db(&s, RATE, hi) > fmax(0, gain[k] / 10.0) + 1); /* there is an overshoot */
		check_eq_at(d, &s, RATE, hi, lo, 0.1);
		check_eq_at(d, &s, RATE, 20, hz[k], 0.1);
		check_eq_at(d, &s, RATE, 10000, 20000, 0.1);
	}
	dsp_destroy(d);
}

static void test_dsp_eq_low_band_192k(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 31, 120, 141);
	CHECK(dsp_configure(d, 192000, &s));
	tone_t t[2];
	tone2(d, 192000, 31, 1000, 0.1, settle_for(&s, 192000), t);
	CHECK(fabs(t[0].db - t[1].db - 12) <= 0.5);
	dsp_destroy(d);
}

static void test_dsp_eq_bypass(void) {
	dsp_t *d = dsp_create();
	/* Master off with filters set: inactive, and the filters kept. */
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1000, 60, 141);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 100, -60, 71};
	s.eq.enabled = false;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);

	/* Master on with only disabled or zero-gain slots: inactive. */
	dsp_settings_t z = dsp_settings_neutral();
	z.eq.enabled = true;
	z.eq.bands[0] = (dsp_eq_band_t){false, DSP_EQ_PEAK, 1000, 60, 141};
	z.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 5000, 0, 200};
	CHECK(dsp_configure(d, RATE, &z));
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);

	/* The master on again brings back exactly the kept filters. */
	s.eq.enabled = true;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d));
	check_eq_at(d, &s, RATE, 1000, 30, 0.1);

	/* Per-slot bypass: slot 1 off, then on again. */
	dsp_settings_t one = s;
	one.eq.bands[1].enabled = false;
	CHECK(dsp_configure(d, RATE, &one));
	check_eq_at(d, &one, RATE, 1000, 30, 0.1);
	CHECK(fabs(ref_db(&one, RATE, 30) - ref_db(&s, RATE, 30)) > 3);
	CHECK(dsp_configure(d, RATE, &s));
	check_eq_at(d, &s, RATE, 1000, 30, 0.1);
	dsp_destroy(d);
}

static void test_dsp_eq_headroom(void) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	for (int i = 0; i < DSP_EQ_BANDS; i++) s.eq.bands[i].enabled = true, s.eq.bands[i].gain_tdb = 120;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_gain_db(d) < -12.1);
	static const double fs[] = {31, 1000, 16000};
	double amp = pow(10, -0.1 / 20);
	for (int k = 0; k < 3; k++) {
		dsp_reset(d);
		tone_t t = tone(d, RATE, fs[k], amp, settle_for(&s, RATE));
		CHECK(t.peak_out <= t.peak_in);
		CHECK(!t.clipped);
	}

	/* One +6 dB peak: -6.1 dB. */
	s = eq_one(DSP_EQ_PEAK, 1000, 60, 141);
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(fabs(dsp_gain_db(d) - -6.1) <= 0.02);

	/* Cuts never exceed unity: no headroom. */
	s = dsp_settings_neutral();
	s.eq.enabled = true;
	for (int i = 0; i < DSP_EQ_BANDS; i++)
		s.eq.bands[i].enabled = true, s.eq.bands[i].gain_tdb = -120, s.eq.bands[i].q_x100 = (uint16_t)(10 + 110 * i);
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d));
	CHECK(dsp_gain_db(d) == 0);
	s = eq_one(DSP_EQ_LOW_SHELF, 300, -120, 50);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 3000, -60, 50};
	CHECK(dsp_configure(d, 192000, &s));
	CHECK(dsp_gain_db(d) == 0);
	dsp_destroy(d);
}

/* The reference's maximum over DC..Nyquist in dB: a 65536-point log sweep
 * from 1 Hz with DC, Nyquist and the centres, each local maximum within 1 dB
 * of the best refined by zooming 8 times on 33 points between its
 * neighbours. */
static double ref_peak_db(const dsp_settings_t *s, uint32_t rate) {
	enum { N = 4096 };
	static double f[N + 2 + DSP_EQ_BANDS], v[N + 2 + DSP_EQ_BANDS];
	ref_bank_t b;
	ref_bank_init(&b, &s->eq, rate, 0);
	double nyq = rate / 2.0, best = -1e9;
	int n = 0;
	f[n++] = 0;
	f[n++] = nyq;
	for (int k = 0; k < N; k++) f[n++] = pow(nyq, k / (double)(N - 1));
	for (int k = 0; k < b.n; k++) f[n++] = s->eq.bands[b.idx[k]].hz;
	/* Sort (insertion: nearly sorted already) and drop duplicates. */
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && f[j - 1] > f[j]; j--) {
			double x = f[j];
			f[j] = f[j - 1], f[j - 1] = x;
		}
	int m = 0;
	for (int i = 0; i < n; i++)
		if (!m || f[i] != f[m - 1]) f[m++] = f[i];
	for (int i = 0; i < m; i++) best = fmax(best, v[i] = ref_bank_db(&b, f[i], rate));
	for (int i = 0; i < m; i++) {
		bool left = i == 0 || v[i] > v[i - 1], right = i == m - 1 || v[i] >= v[i + 1];
		if (!left || !right || v[i] < best - 1) continue;
		double lo = f[i ? i - 1 : 0], hi = f[i < m - 1 ? i + 1 : m - 1];
		for (int round = 0; round < 8; round++) {
			double step = (hi - lo) / 32, top = -1e9;
			int at = 0;
			for (int j = 0; j <= 32; j++) {
				double x = ref_bank_db(&b, lo + j * step, rate);
				if (x > top) top = x, at = j;
			}
			best = fmax(best, top);
			double base = lo;
			lo = base + (at ? at - 1 : 0) * step;
			hi = base + (at < 32 ? at + 1 : 32) * step;
		}
	}
	return best;
}

/* dsp.c's headroom for s against the reference's maximum. */
static void check_headroom(const dsp_settings_t *s, uint32_t rate) {
	double hr = headroom_of(&s->eq, rate), peak = ref_peak_db(s, rate);
	double need = peak > 0 ? -(peak + 0.1) : 0;
	if (!(peak + hr <= 0.01 && fabs(hr - need) <= 0.15))
		fprintf(stderr, "headroom %.4f dB, reference peak %.4f dB (rate %u)\n", hr, peak, rate);
	CHECK(peak + hr <= 0.01);
	CHECK(fabs(hr - need) <= 0.15);
}

static void test_dsp_eq_headroom_narrow_overlap(void) {
	/* Two narrow boosts close together, with a resonant shelf. */
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1379, 120, 1000);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1411, 120, 1000};
	s.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 8000, 60, 200};
	check_headroom(&s, RATE);
	/* The maximum is between the centres, well above either. */
	CHECK(ref_peak_db(&s, RATE) > fmax(ref_db(&s, RATE, 1379), ref_db(&s, RATE, 1411)) + 0.5);
	check_headroom(&s, 48000);

	/* The same just below 0.45 x the rate. */
	s.eq.bands[0].hz = 19800;
	s.eq.bands[1].hz = 19844;
	check_headroom(&s, RATE);
	s.eq.bands[0].hz = 14350;
	s.eq.bands[1].hz = 14399;
	check_headroom(&s, 32000);

	/* Overlapping boosts and cuts. */
	s = eq_one(DSP_EQ_PEAK, 1000, 120, 200);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1100, -120, 400};
	s.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1200, 90, 600};
	s.eq.bands[3] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 900, -60, 100};
	s.eq.bands[4] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 1300, 60, 200};
	s.eq.bands[5] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1250, -30, 1000};
	check_headroom(&s, RATE);
	check_headroom(&s, 192000);
	s = eq_one(DSP_EQ_LOW_SHELF, 60, 120, 1000);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 55, -120, 300};
	s.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 12000, -60, 1000};
	check_headroom(&s, 8000 * 4);
	check_headroom(&s, 192000);
}

/* A maximum off both centres and between search grid points, on a response
 * that is not unimodal: a narrow +6.5 dB peak on the skirt of a wider +10 dB
 * one. The maximum, near 1763 Hz, is 0.17 dB above the 1740 Hz centre; the
 * response dips near 1885 Hz and rises again before 2050 Hz. A 64-point grid
 * misses it (it reports the 1740 Hz centre's value). */
static void test_dsp_eq_headroom_off_grid(void) {
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1740, 65, 650);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 2050, 100, 300};
	double peak = ref_peak_db(&s, RATE), dip = ref_db(&s, RATE, 1885);
	CHECK(peak > fmax(ref_db(&s, RATE, 1740), ref_db(&s, RATE, 2050)) + 0.1);
	CHECK(dip + 0.3 < fmin(peak, ref_db(&s, RATE, 2016)));
	check_headroom(&s, RATE);
}

static void test_dsp_eq_headroom_coincident_peaks(void) {
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1379, 60, 237);
	s.eq.bands[1] = s.eq.bands[0];
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(fabs(dsp_gain_db(d) - -12.1) <= 0.02);
	CHECK(fabs(gain_at(d, &s, RATE, 1379) - -0.1) <= 0.02);
	dsp_destroy(d);
}

/* Two chains configured with a, fed the same, then one is offered invalid
 * changes: both must still give the same output and report the same. */
static void check_rejections_intact(const dsp_settings_t *a, uint32_t rate) {
	enum { N = 3000 };
	static int32_t in[2 * N], o1[2 * N], o2[2 * N];
	dsp_t *d1 = dsp_create(), *d2 = dsp_create();
	CHECK(dsp_configure(d1, rate, a) && dsp_configure(d2, rate, a));
	media_gain_t g = media_gain_unknown();
	g.track_db = -2;
	dsp_set_gain(d1, &g);
	dsp_set_gain(d2, &g);
	fill_noise(in, N, 11, 0.25);
	CHECK(dsp_process(d1, in, N, o1, N) == N && dsp_process(d2, in, N, o2, N) == N);
	/* A valid live change to fade from, then the invalid ones mid-fade. */
	dsp_settings_t b = *a;
	b.eq.bands[0].gain_tdb = (int16_t)(b.eq.bands[0].gain_tdb > 0 ? -60 : 60);
	CHECK(dsp_configure(d1, rate, &b) && dsp_configure(d2, rate, &b));
	CHECK(dsp_process(d1, in, 100, o1, 100) == 100 && dsp_process(d2, in, 100, o2, 100) == 100);
	dsp_settings_t bad[8];
	for (int k = 0; k < 8; k++) bad[k] = *a;
	bad[0].eq.bands[3].gain_tdb = 121;
	bad[1].eq.bands[9].hz = 19;
	bad[2].eq.bands[0].q_x100 = 1001;
	bad[3].eq.bands[5].type = (dsp_eq_type_t)3;
	bad[4].speed_x100 = 52;
	bad[5].rg = (rg_mode_t)3;
	bad[6].balance_db = 21;
	bad[7].preamp_tdb = 121;
	for (int k = 0; k < 8; k++) CHECK(!dsp_configure(d1, rate, &bad[k]));
	CHECK(!dsp_configure(d1, 0, a));
	CHECK(!dsp_configure(d1, rate, NULL));
	CHECK(dsp_gain_db(d1) == dsp_gain_db(d2) && dsp_active(d1) == dsp_active(d2));
	CHECK(dsp_process(d1, in, N, o1, N) == N && dsp_process(d2, in, N, o2, N) == N);
	CHECK(memcmp(o1, o2, sizeof o1) == 0);
	/* And the same settings are still the configured ones: no new fade. */
	CHECK(dsp_configure(d1, rate, &b));
	CHECK(dsp_process(d1, in, N, o1, N) == N && dsp_process(d2, in, N, o2, N) == N);
	CHECK(memcmp(o1, o2, sizeof o1) == 0);
	dsp_destroy(d1);
	dsp_destroy(d2);
}

static void test_dsp_eq_extreme_parameters(void) {
	static const uint32_t rates[] = {8000, 44100, 192000};
	static const dsp_eq_type_t types[] = {DSP_EQ_PEAK, DSP_EQ_LOW_SHELF, DSP_EQ_HIGH_SHELF};
	static const int hzs[] = {20, 1379, 20000}, gains[] = {-120, 120}, qs[] = {10, 1000};
	enum { N = 1000 };
	static int32_t in[2 * N], out[2 * N];
	fill_noise(in, N, 5, 0.5);
	dsp_t *d = dsp_create();
	for (int r = 0; r < 3; r++)
		for (int ty = 0; ty < 3; ty++)
			for (int h = 0; h < 3; h++)
				for (int g = 0; g < 2; g++)
					for (int q = 0; q < 2; q++) {
						uint32_t rate = rates[r];
						dsp_settings_t s = eq_one(types[ty], hzs[h], gains[g], qs[q]);
						CHECK(dsp_configure(d, rate, &s));
						if (!ref_effective(&s.eq, 0, rate)) {
							/* After the fade from the previous filter. */
							CHECK(dsp_gain_db(d) == 0);
							dsp_reset(d);
							CHECK(!dsp_active(d));
							CHECK(dsp_process(d, in, N, out, N) == N);
							CHECK(memcmp(in, out, sizeof in) == 0);
							continue;
						}
						ref_coef_t c = ref_design(types[ty], hzs[h], gains[g] / 10.0, qs[q] / 100.0, rate);
						CHECK(isfinite(c.b0) && isfinite(c.b1) && isfinite(c.b2) && isfinite(c.a1) && isfinite(c.a2));
						CHECK(fabs(c.a2) < 1 && fabs(c.a1) < 1 + c.a2);
						CHECK(isfinite(dsp_gain_db(d)) && dsp_gain_db(d) <= 0);
						double f0 = hzs[h];
						check_eq_at(d, &s, rate, 0, rate / 2.0, 0.5);
						check_eq_at(d, &s, rate, f0, f0 / 2, 0.5);
						if (2 * f0 < rate / 2.0) check_eq_at(d, &s, rate, 2 * f0, 2 * f0, 0.5);
					}
	dsp_destroy(d);

	dsp_settings_t a = eq_one(DSP_EQ_LOW_SHELF, 20, 120, 1000);
	a.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1379, -120, 10};
	check_rejections_intact(&a, RATE);
	check_rejections_intact(&a, 192000);
}

static void test_dsp_eq_bands_above_rate_limit_bypassed(void) {
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	static const int hz[] = {3600, 4000, 8000, 16000};
	for (int i = 0; i < 4; i++) s.eq.bands[6 + i] = (dsp_eq_band_t){true, DSP_EQ_PEAK, (uint16_t)hz[i], 60, 141};
	dsp_settings_t keep = s;
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, 8000, &s));
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	/* The same settings at 44.1 kHz: all four work. */
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(same_settings(&s, &keep));
	CHECK(dsp_active(d) && dsp_gain_db(d) < -6);
	check_eq_at(d, &s, RATE, 3600, 4000, 0.1);
	check_eq_at(d, &s, RATE, 8000, 16000, 0.1);
	/* And back: bypassed again. */
	CHECK(dsp_configure(d, 8000, &s));
	CHECK(!dsp_active(d));
	/* Just below 0.45 x 8000 works. */
	s.eq.bands[6].hz = 3599;
	CHECK(dsp_configure(d, 8000, &s));
	CHECK(dsp_active(d));
	check_eq_at(d, &s, 8000, 3599, 1000, 0.1);
	dsp_destroy(d);
}

static void test_dsp_balance(void) {
	enum { N = 8192 };
	static int32_t in[2 * N], ref[2 * N], out[2 * N];
	fill_noise(in, N, 3, 0.5);
	media_gain_t g = media_gain_unknown();
	g.track_db = -3;
	for (int sign = -1; sign <= 1; sign += 2) {
		dsp_settings_t s = dsp_settings_neutral();
		s.rg = RG_TRACK;
		dsp_t *r = dsp_create(), *d = dsp_create();
		CHECK(dsp_configure(r, RATE, &s));
		s.balance_db = (int8_t)(6 * sign);
		CHECK(dsp_configure(d, RATE, &s));
		dsp_set_gain(r, &g);
		dsp_set_gain(d, &g);
		CHECK(dsp_process(r, in, N, ref, N) == N && dsp_process(d, in, N, out, N) == N);
		/* +6 attenuates the left, -6 the right; the other side is untouched. */
		int cut = sign > 0 ? 0 : 1, kept = 1 - cut;
		double a = 0, b = 0;
		for (long i = 0; i < N; i++) {
			a += (double)out[2 * i + cut] * out[2 * i + cut];
			b += (double)ref[2 * i + cut] * ref[2 * i + cut];
			CHECK(out[2 * i + kept] == ref[2 * i + kept]);
		}
		CHECK(fabs(10 * log10(a / b) - -6.02) <= 0.05);
		dsp_destroy(r);
		dsp_destroy(d);
	}
	/* Balance alone on 24-bit samples: the kept side is the input exactly. */
	for (long i = 0; i < 2 * N; i++) in[i] &= ~0xff;
	dsp_settings_t s = dsp_settings_neutral();
	s.balance_db = 6;
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d) && dsp_gain_db(d) == 0);
	CHECK(dsp_process(d, in, N, out, N) == N);
	for (long i = 0; i < N; i++) CHECK(out[2 * i + 1] == in[2 * i + 1]);
	dsp_destroy(d);
}

static void test_dsp_reconfigure_keeps_state(void) {
	enum { N = 10000, AT = 5000 };
	static int32_t in[2 * N], o1[2 * N], o2[2 * N];
	fill_noise(in, N, 9, 0.3);
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1000, 60, 300);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 100, 30, 71};
	s.eq.bands[2] = (dsp_eq_band_t){false, DSP_EQ_HIGH_SHELF, 9000, -50, 71};
	s.rg = RG_TRACK;
	s.balance_db = 2;
	media_gain_t g = media_gain_unknown();
	g.track_db = -3;
	g.track_peak = 0.8f;
	dsp_t *d1 = dsp_create(), *d2 = dsp_create();
	CHECK(dsp_configure(d1, RATE, &s) && dsp_configure(d2, RATE, &s));
	dsp_set_gain(d1, &g);
	dsp_set_gain(d2, &g);
	CHECK(dsp_process(d1, in, N, o1, N) == N);
	CHECK(dsp_process(d2, in, AT, o2, AT) == AT);
	/* A gapless switch to a track with the same settings and gain. */
	dsp_settings_t again = s;
	CHECK(dsp_configure(d2, RATE, &again));
	dsp_set_gain(d2, &g);
	CHECK(dsp_process(d2, in + 2 * AT, N - AT, o2 + 2 * AT, N - AT) == N - AT);
	CHECK(memcmp(o1, o2, sizeof o1) == 0);
	CHECK(dsp_gain_db(d1) == dsp_gain_db(d2));
	dsp_destroy(d1);
	dsp_destroy(d2);
}

/* A configure (or, with reset set, a dsp_reset) before frame at. */
typedef struct {
	long at;
	bool reset;
	uint32_t rate;
	dsp_settings_t s;
} event_t;

/* Runs frames of in through d in chunks of at most chunk frames, applying
 * each event before its frame. active[e] is dsp_active after each chunk
 * ending with frame e, -1 for other frames. */
static void run_events(dsp_t *d, const int32_t *in, int32_t *out, long frames, long chunk, const event_t *ev, int nev,
					   signed char *active) {
	long n = 0;
	int e = 0;
	while (n < frames) {
		for (; e < nev && ev[e].at == n; e++) {
			if (ev[e].reset) dsp_reset(d);
			else CHECK(dsp_configure(d, ev[e].rate, &ev[e].s));
		}
		long stop = e < nev ? ev[e].at : frames, len = stop - n < chunk ? stop - n : chunk;
		CHECK(dsp_process(d, in + 2 * n, len, out + 2 * n, len) == len);
		if (active) {
			memset(active + n, -1, (size_t)len);
			active[n + len - 1] = dsp_active(d);
		}
		n += len;
	}
}

/* The expected output for frames [from, to): bank a alone when b is NULL;
 * otherwise the fade from a to b that started at frame start, then b. */
static void ref_span(ref_bank_t *a, ref_bank_t *b, const int32_t *in, int32_t *want, long from, long to, long start) {
	for (long n = from; n < to; n++)
		for (int ch = 0; ch < 2; ch++) {
			double x = ref_in(in[2 * n + ch]), y;
			long k = n - start;
			if (!b) {
				y = ref_bank_run(a, ch, x);
			} else if (k < FADE) {
				double t = (double)(k + 1) / FADE;
				y = (1 - t) * ref_bank_run(a, ch, x) + t * ref_bank_run(b, ch, x);
			} else {
				y = ref_bank_run(b, ch, x);
			}
			want[2 * n + ch] = ref_out(y);
		}
}

static void test_dsp_eq_reconfigure_slots(void) {
	enum { P = 3000, Q = 6000, N = 9000 };
	static int32_t in[2 * N], want[2 * N], cleared[2 * N], out[2 * N];
	fill_noise(in, N, 13, 0.25);
	dsp_settings_t a = dsp_settings_neutral();
	a.eq.enabled = true;
	a.eq.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 300, 60, 141};
	a.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1200, -40, 200};
	a.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 150, 50, 71};
	a.eq.bands[3] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 5000, 30, 71};
	a.eq.bands[4] = (dsp_eq_band_t){false, DSP_EQ_PEAK, 2500, 60, 300};
	a.eq.bands[5] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 700, 20, 100};
	dsp_settings_t b = a;
	b.eq.bands[0].hz = 350;                 /* frequency: kept */
	b.eq.bands[1].gain_tdb = 50;            /* gain: kept */
	b.eq.bands[5].q_x100 = 400;             /* Q: kept */
	b.eq.bands[2].type = DSP_EQ_HIGH_SHELF; /* type: cleared */
	b.eq.bands[3].enabled = false;          /* now off */
	b.eq.bands[4].enabled = true;           /* now on: cleared */
	static const bool keep[DSP_EQ_BANDS] = {true, true, false, false, false, true};

	ref_bank_t ra, rb, rc;
	ref_bank_init(&ra, &a.eq, RATE, headroom_of(&a.eq, RATE));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_seed(&rb, &ra, keep);
	memcpy(cleared, want, sizeof want);
	ref_bank_t ra2 = ra, rb2 = rb;
	memset(rb2.h, 0, sizeof rb2.h);
	ref_span(&ra, &rb, in, want, P, Q, P);
	ref_span(&ra2, &rb2, in, cleared, P, Q, P);
	/* A rate change: every slot from silence, no fade. */
	ref_bank_init(&rc, &b.eq, 48000, headroom_of(&b.eq, 48000));
	ref_span(&rc, NULL, in, want, Q, N, 0);

	dsp_t *d = dsp_create();
	event_t ev[3] = {{0, false, RATE, a}, {P, false, RATE, b}, {Q, false, 48000, b}};
	run_events(d, in, out, N, 512, ev, 3, NULL);
	long diff = max_diff(out, want, 2 * N);
	if (diff > REF_TOL) fprintf(stderr, "reconfigure slots: off by %ld\n", diff);
	CHECK(diff <= REF_TOL);
	/* The kept histories matter: clearing them all would differ. */
	CHECK(max_diff(out + 2 * P, cleared + 2 * P, 2 * (Q - P)) > 1000 * REF_TOL);

	/* Moving a slot to 0.45 x the rate bypasses it; back below, it starts
	 * from silence. */
	dsp_settings_t up = b, down = b;
	up.eq.bands[0].hz = 19845;
	down.eq.bands[0].hz = 340;
	ref_bank_t r1, r2, r3;
	ref_bank_init(&r1, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_span(&r1, NULL, in, want, 0, P, 0);
	ref_bank_init(&r2, &up.eq, RATE, headroom_of(&up.eq, RATE));
	ref_bank_seed_rule(&r2, &r1);
	CHECK(r1.on[0] && !r2.on[0]);
	ref_span(&r1, &r2, in, want, P, Q, P);
	ref_bank_init(&r3, &down.eq, RATE, headroom_of(&down.eq, RATE));
	ref_bank_seed_rule(&r3, &r2);
	CHECK(r3.on[0]);
	ref_span(&r2, &r3, in, want, Q, N, Q);
	dsp_destroy(d);
	d = dsp_create();
	event_t ev2[3] = {{0, false, RATE, b}, {P, false, RATE, up}, {Q, false, RATE, down}};
	run_events(d, in, out, N, 512, ev2, 3, NULL);
	CHECK(max_diff(out, want, 2 * N) <= REF_TOL);
	dsp_destroy(d);
}

/* a from frame 0 then b from frame P at RATE, in chunks of 1, 127 and 4096
 * frames: each must match the reference banks (b seeded by D7's rule) and
 * the others exactly, and a fade to neutral must end in the exact bypass. */
static void check_fade(const dsp_settings_t *a, const dsp_settings_t *b) {
	enum { P = 3000, N = P + FADE + 1500 };
	static int32_t in[2 * N], want[2 * N], out[3][2 * N];
	static signed char act[N];
	static const long chunks[3] = {1, 127, 4096};
	fill_noise(in, N, 17, 0.25);
	ref_bank_t ra, rb;
	ref_bank_init(&ra, &a->eq, RATE, headroom_of(&a->eq, RATE));
	ref_bank_init(&rb, &b->eq, RATE, headroom_of(&b->eq, RATE));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, N, P);
	bool to_neutral = rb.n == 0;
	for (int k = 0; k < 3; k++) {
		dsp_t *d = dsp_create();
		event_t ev[2] = {{0, false, RATE, *a}, {P, false, RATE, *b}};
		run_events(d, in, out[k], N, chunks[k], ev, 2, act);
		long diff = max_diff(out[k], want, 2 * N);
		if (diff > REF_TOL) fprintf(stderr, "fade (chunk %ld): off by %ld\n", chunks[k], diff);
		CHECK(diff <= REF_TOL);
		/* Active from the start unless a is neutral; through the fade; after
		 * it unless b is. */
		for (long e = 0; e < N; e++)
			if (act[e] >= 0) CHECK(act[e] == (e < P ? ra.n > 0 : e < P + FADE - 1 || !to_neutral));
		if (to_neutral) {
			long from = 2 * (P + FADE);
			CHECK(memcmp(out[k] + from, in + from, sizeof(int32_t) * (size_t)(2 * N - from)) == 0);
		}
		CHECK(fabs(dsp_gain_db(d) - headroom_of(&b->eq, RATE)) < 1e-6);
		dsp_destroy(d);
	}
	CHECK(memcmp(out[0], out[1], sizeof out[0]) == 0);
	CHECK(memcmp(out[0], out[2], sizeof out[0]) == 0);
}

static void test_dsp_eq_live_transition(void) {
	CHECK((RATE * 20 + 999) / 1000 == FADE);
	dsp_settings_t base = dsp_settings_neutral();
	base.eq.enabled = true;
	base.eq.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 60, 100};
	base.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 200, 40, 71};
	base.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 6000, -30, 71};
	base.eq.bands[3] = (dsp_eq_band_t){false, DSP_EQ_PEAK, 3000, 50, 200};
	dsp_settings_t e;

	e = base, e.eq.bands[0].gain_tdb = -60; /* boost to cut */
	check_fade(&base, &e);
	check_fade(&e, &base);
	e = base, e.eq.bands[0].hz = 2500, e.eq.bands[0].q_x100 = 400; /* frequency and Q */
	check_fade(&base, &e);
	e = base, e.eq.bands[1].type = DSP_EQ_PEAK; /* type */
	check_fade(&base, &e);
	e = base, e.eq.bands[2].enabled = false, e.eq.bands[3].enabled = true; /* per-band enable */
	check_fade(&base, &e);
	e = base, e.eq.enabled = false; /* master off: to neutral, then the exact bypass */
	check_fade(&base, &e);
	check_fade(&e, &base); /* and on again, from neutral */

	enum { P = 3000, N = P + 3 * FADE + 1000 };
	static int32_t in[2 * N], want[2 * N], out[2 * N];
	fill_noise(in, N, 19, 0.25);
	dsp_settings_t b = base, c = base, dd = base;
	b.eq.bands[0].gain_tdb = -60;
	c.eq.bands[1].hz = 400;
	dd.eq.bands[0].hz = 1500, dd.eq.bands[2].type = DSP_EQ_PEAK;
	ref_bank_t ra, rb, rd;
	ref_bank_init(&ra, &base.eq, RATE, headroom_of(&base.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_init(&rd, &dd.eq, RATE, headroom_of(&dd.eq, RATE));

	/* Rapid edits: b fades in; c, then dd, arrive during that fade. Only dd
	 * is kept, and its fade starts when b's ends. */
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, P + FADE, P);
	ref_bank_seed_rule(&rd, &rb);
	ref_span(&rb, &rd, in, want, P + FADE, N, P + FADE);
	dsp_t *d = dsp_create();
	event_t ev[4] = {{0, false, RATE, base}, {P, false, RATE, b}, {P + 300, false, RATE, c}, {P + 500, false, RATE, dd}};
	run_events(d, in, out, P + 600, 127, ev, 4, NULL);
	CHECK(fabs(dsp_gain_db(d) - headroom_of(&dd.eq, RATE)) < 1e-6); /* the target */
	run_events(d, in + 2 * (P + 600), out + 2 * (P + 600), N - P - 600, 127, NULL, 0, NULL);
	CHECK(max_diff(out, want, 2 * N) <= REF_TOL);
	dsp_destroy(d);

	/* A rate change mid-fade installs the latest directly, from silence. */
	ref_bank_t r48;
	ref_bank_init(&ra, &base.eq, RATE, headroom_of(&base.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_init(&r48, &dd.eq, 48000, headroom_of(&dd.eq, 48000));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, P + 400, P);
	ref_span(&r48, NULL, in, want, P + 400, N, 0);
	d = dsp_create();
	event_t ev2[3] = {{0, false, RATE, base}, {P, false, RATE, b}, {P + 400, false, 48000, dd}};
	run_events(d, in, out, N, 127, ev2, 3, NULL);
	CHECK(max_diff(out, want, 2 * N) <= REF_TOL);
	dsp_destroy(d);

	/* dsp_reset mid-fade, with one waiting: the waiting one, from silence. */
	ref_bank_init(&ra, &base.eq, RATE, headroom_of(&base.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_init(&rd, &dd.eq, RATE, headroom_of(&dd.eq, RATE));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, P + 400, P);
	ref_span(&rd, NULL, in, want, P + 400, N, 0);
	d = dsp_create();
	event_t ev3[4] = {{0, false, RATE, base}, {P, false, RATE, b}, {P + 200, false, RATE, dd}, {P + 400, true, 0, base}};
	run_events(d, in, out, N, 127, ev3, 4, NULL);
	CHECK(max_diff(out, want, 2 * N) <= REF_TOL);
	dsp_destroy(d);
	/* And without one waiting: the fade's target. */
	ref_bank_init(&ra, &base.eq, RATE, headroom_of(&base.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_t rb0 = rb;
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, P + 400, P);
	ref_span(&rb0, NULL, in, want, P + 400, N, 0);
	d = dsp_create();
	event_t ev4[3] = {{0, false, RATE, base}, {P, false, RATE, b}, {P + 400, true, 0, base}};
	run_events(d, in, out, N, 127, ev4, 3, NULL);
	CHECK(max_diff(out, want, 2 * N) <= REF_TOL);
	dsp_destroy(d);

	/* A settled -0.1 dBFS sine between a boost and a cut, both ways: within
	 * the louder branch's peak + 0.01 dB, never saturated. */
	dsp_settings_t up = eq_one(DSP_EQ_PEAK, 1000, 120, 141), down = eq_one(DSP_EQ_PEAK, 1000, -120, 141);
	static const double fs[2] = {1000, 1300};
	for (int k = 0; k < 4; k++) {
		const dsp_settings_t *from = k & 1 ? &down : &up, *to = k & 1 ? &up : &down;
		double f = fs[k / 2], amp = pow(10, -0.1 / 20);
		dsp_t *x = dsp_create(), *y = dsp_create();
		CHECK(dsp_configure(x, RATE, from) && dsp_configure(y, RATE, to));
		double branch = fmax(tone(x, RATE, f, amp, 8192).peak_out, tone(y, RATE, f, amp, 8192).peak_out);
		dsp_destroy(x);
		dsp_destroy(y);
		dsp_t *z = dsp_create();
		CHECK(dsp_configure(z, RATE, from));
		tone_t t[2];
		tone2(z, RATE, f, f, amp, 8192, t); /* settled; the sine goes on from total */
		long total = tone_window(f, RATE) + 8192;
		CHECK(dsp_configure(z, RATE, to));
		double peak = 0;
		bool clipped = false;
		for (long n = 0; n < 2 * FADE; n++) {
			int32_t s[2], o[2];
			s[0] = s[1] = (int32_t)lrint(tone_sample(f, RATE, amp, total + n) * S32);
			CHECK(dsp_process(z, s, 1, o, 1) == 1);
			peak = fmax(peak, fabs(o[0] / S32));
			clipped |= o[0] == INT32_MAX || o[0] == INT32_MIN;
		}
		CHECK(peak <= branch * pow(10, 0.01 / 20));
		CHECK(!clipped);
		dsp_destroy(z);
	}
}

/* The EQ the pending-edit tests start from. */
static dsp_settings_t edit_base(void) {
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	s.eq.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 60, 100};
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 200, 40, 71};
	s.eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 6000, -30, 71};
	return s;
}

/* An edit back to the bank fading in, while another waits: the waiting one
 * is dropped and the fade runs on to its end, with no second fade. */
static void test_dsp_edit_back_to_fading_bank(void) {
	enum { P = 3000, N = P + 2 * FADE + 1000 };
	static int32_t in[2 * N], want[2 * N], out[2 * N];
	fill_noise(in, N, 23, 0.25);
	dsp_settings_t a = edit_base(), b = a, c = a;
	b.eq.bands[0].gain_tdb = -60;
	c.eq.bands[1].hz = 400;
	ref_bank_t ra, rb;
	ref_bank_init(&ra, &a.eq, RATE, headroom_of(&a.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, N, P);
	dsp_t *d = dsp_create();
	event_t ev[4] = {{0, false, RATE, a}, {P, false, RATE, b}, {P + 200, false, RATE, c}, {P + 400, false, RATE, b}};
	run_events(d, in, out, P + 500, 127, ev, 4, NULL);
	CHECK(fabs(dsp_gain_db(d) - headroom_of(&b.eq, RATE)) < 1e-6);
	run_events(d, in + 2 * (P + 500), out + 2 * (P + 500), N - P - 500, 127, NULL, 0, NULL);
	long diff = max_diff(out, want, 2 * N);
	if (diff > REF_TOL) fprintf(stderr, "edit back to the fading bank: off by %ld\n", diff);
	CHECK(diff <= REF_TOL);
	dsp_destroy(d);
}

/* Back to the old EQ mid-fade: the fade to the new one ends, then the old
 * one fades in again from it (seeded by D7's rule). */
static void test_dsp_edit_back_mid_fade(void) {
	enum { P = 3000, N = P + 2 * FADE + 1000 };
	static int32_t in[2 * N], want[2 * N], out[2 * N];
	fill_noise(in, N, 29, 0.25);
	dsp_settings_t a = edit_base(), b = a;
	b.eq.bands[0].hz = 2500, b.eq.bands[2].type = DSP_EQ_PEAK;
	ref_bank_t ra, rb, ra2;
	ref_bank_init(&ra, &a.eq, RATE, headroom_of(&a.eq, RATE));
	ref_bank_init(&rb, &b.eq, RATE, headroom_of(&b.eq, RATE));
	ref_bank_init(&ra2, &a.eq, RATE, headroom_of(&a.eq, RATE));
	ref_span(&ra, NULL, in, want, 0, P, 0);
	ref_bank_seed_rule(&rb, &ra);
	ref_span(&ra, &rb, in, want, P, P + FADE, P);
	ref_bank_seed_rule(&ra2, &rb);
	ref_span(&rb, &ra2, in, want, P + FADE, N, P + FADE);
	dsp_t *d = dsp_create();
	event_t ev[3] = {{0, false, RATE, a}, {P, false, RATE, b}, {P + 300, false, RATE, a}};
	run_events(d, in, out, P + 400, 127, ev, 3, NULL);
	CHECK(fabs(dsp_gain_db(d) - headroom_of(&a.eq, RATE)) < 1e-6); /* the target */
	run_events(d, in + 2 * (P + 400), out + 2 * (P + 400), N - P - 400, 127, NULL, 0, NULL);
	long diff = max_diff(out, want, 2 * N);
	if (diff > REF_TOL) fprintf(stderr, "edit back mid-fade: off by %ld\n", diff);
	CHECK(diff <= REF_TOL);
	dsp_destroy(d);
}

/* Constant input: each frame of both channels is `level` of full scale. */
static void fill_level(int32_t *buf, long frames, double level) {
	for (long i = 0; i < 2 * frames; i++) buf[i] = (int32_t)lrint(level * S32);
}

/* On a constant input, channel ch of out[0, frames) goes from level a (before
 * frame at) to level b linearly over the FADE frames from at: no step between
 * neighbouring frames beyond the ramp's slope, half way at its middle, and b
 * from its last frame on. Levels are of full scale; float rounding is
 * allowed. */
static void check_ramp(const int32_t *out, long frames, int ch, long at, double a, double b) {
	const double tol = 256, slope = fabs(b - a) * S32 / FADE;
	double worst = 0;
	for (long n = 1; n < frames; n++) worst = fmax(worst, fabs((double)out[2 * n + ch] - out[2 * (n - 1) + ch]));
	if (!(worst <= slope + tol)) fprintf(stderr, "ramp: a step of %.0f, the slope %.0f\n", worst, slope);
	CHECK(worst <= slope + tol);
	CHECK(fabs(out[2 * (at - 1) + ch] - a * S32) <= tol);
	CHECK(fabs(out[2 * (at + FADE / 2 - 1) + ch] - (a + b) / 2 * S32) <= tol);
	for (long n = at + FADE - 1; n < frames; n++) CHECK(fabs(out[2 * n + ch] - b * S32) <= tol);
}

/* A preamp change ramps the gain over FADE frames (in chunks of 1, 127 and
 * 4096 frames alike), reporting the target at once. */
static void test_dsp_ramp_steps(void) {
	enum { P = 2000, N = P + FADE + 1000 };
	static int32_t in[2 * N], out[3][2 * N];
	static const long chunks[3] = {1, 127, 4096};
	const double amp = 0.25, a = amp * pow(10, -6 / 20.0), b = amp * pow(10, -3 / 20.0);
	fill_level(in, N, amp);
	dsp_settings_t s1 = dsp_settings_neutral();
	s1.rg = RG_TRACK;
	s1.preamp_tdb = 30;
	for (int k = 0; k < 3; k++) {
		dsp_t *d = rg_chain(RG_TRACK, 0, -6, NAN, NAN, NAN);
		run_events(d, in, out[k], P, chunks[k], NULL, 0, NULL);
		CHECK(dsp_configure(d, RATE, &s1));
		CHECK(fabs(dsp_gain_db(d) - -3.0) <= 0.01);
		run_events(d, in + 2 * P, out[k] + 2 * P, N - P, chunks[k], NULL, 0, NULL);
		for (int ch = 0; ch < 2; ch++) check_ramp(out[k], N, ch, P, a, b);
		CHECK(dsp_active(d));
		dsp_destroy(d);
	}
	CHECK(memcmp(out[0], out[1], sizeof out[0]) == 0);
	CHECK(memcmp(out[0], out[2], sizeof out[0]) == 0);
}

/* Balance back to the centre with ReplayGain off: the cut side ramps up,
 * dsp_active stays true through the ramp, and the exact input follows it. */
static void test_dsp_ramp_to_identity(void) {
	enum { P = 2000, N = P + FADE + 1000 };
	static int32_t in[2 * N], out[2 * N];
	static signed char act[N];
	const double amp = 0.25;
	fill_level(in, P + FADE, amp); /* 24-bit samples: the kept side is exact */
	fill_noise(in + 2 * (P + FADE), N - P - FADE, 31, 0.5);
	dsp_settings_t s0 = dsp_settings_neutral(), s1 = s0;
	s0.balance_db = 6;
	dsp_t *d = dsp_create();
	event_t ev[2] = {{0, false, RATE, s0}, {P, false, RATE, s1}};
	run_events(d, in, out, N, 127, ev, 2, act);
	check_ramp(out, P + FADE, 0, P, amp * pow(10, -6 / 20.0), amp);
	for (long n = 0; n < P + FADE; n++) CHECK(out[2 * n + 1] == in[2 * n + 1]);
	for (long e = 0; e < N; e++)
		if (act[e] >= 0) CHECK(act[e] == (e < P + FADE - 1));
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	long from = 2 * (P + FADE);
	CHECK(memcmp(out + from, in + from, sizeof(int32_t) * (size_t)(2 * N - from)) == 0);
	dsp_destroy(d);
}

/* dsp_reset mid-ramp installs the target at once: from it on, the output is
 * a chain configured with the target from the start. */
static void test_dsp_ramp_reset(void) {
	enum { P = 2000, R = P + 300, N = R + 2000 };
	static int32_t in[2 * N], out[2 * N], want[2 * N];
	fill_level(in, R, 0.25);
	fill_noise(in + 2 * R, N - R, 37, 0.25);
	dsp_settings_t s1 = dsp_settings_neutral();
	s1.rg = RG_TRACK;
	s1.preamp_tdb = 30;
	dsp_t *d = rg_chain(RG_TRACK, 0, -6, NAN, NAN, NAN), *r = rg_chain(RG_TRACK, 6, -6, NAN, NAN, NAN);
	CHECK(dsp_process(d, in, P, out, P) == P);
	CHECK(dsp_configure(d, RATE, &s1));
	CHECK(dsp_process(d, in + 2 * P, R - P, out + 2 * P, R - P) == R - P);
	dsp_reset(d);
	CHECK(dsp_process(d, in + 2 * R, N - R, out + 2 * R, N - R) == N - R);
	CHECK(dsp_process(r, in + 2 * R, N - R, want + 2 * R, N - R) == N - R);
	CHECK(memcmp(out + 2 * R, want + 2 * R, sizeof(int32_t) * 2 * (N - R)) == 0);
	dsp_destroy(d);
	dsp_destroy(r);
}

/* ReplayGain turned on mid-track, as the engine does it: the tags are read
 * while it is still off (nothing changes), then the settings ramp to the
 * track's gain. */
static void test_dsp_rg_on_mid_track(void) {
	enum { P = 2000, N = P + FADE + 1000 };
	static int32_t in[2 * N], out[2 * N];
	const double amp = 0.25;
	fill_level(in, N, amp);
	dsp_t *d = dsp_create();
	dsp_settings_t s = dsp_settings_neutral();
	CHECK(dsp_configure(d, RATE, &s));
	dsp_set_gain(d, NULL);
	CHECK(dsp_process(d, in, P, out, P) == P);
	CHECK(!dsp_active(d) && memcmp(out, in, sizeof(int32_t) * 2 * P) == 0);
	media_gain_t g = media_gain_unknown();
	g.track_db = -6;
	dsp_set_gain(d, &g);
	CHECK(!dsp_active(d) && dsp_gain_db(d) == 0);
	s.rg = RG_TRACK;
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d) && fabs(dsp_gain_db(d) - -6.0) <= 0.01);
	run_events(d, in + 2 * P, out + 2 * P, N - P, 127, NULL, 0, NULL);
	for (int ch = 0; ch < 2; ch++) check_ramp(out, N, ch, P, amp, amp * pow(10, -6 / 20.0));
	dsp_destroy(d);
}

/* --- speed ---------------------------------------------------------------- */

/* A voiced, speech-like signal: f0 Hz and five harmonics at 1/k, peaking
 * below amp, the same on both channels. */
static void fill_voice(int32_t *buf, long frames, uint32_t rate, double f0, double amp) {
	for (long n = 0; n < frames; n++) {
		double x = 0;
		for (int k = 1; k <= 6; k++) x += sin(2 * M_PI * fmod(k * f0 * n, rate) / rate) / k;
		buf[2 * n] = buf[2 * n + 1] = (int32_t)lrint(x / 2.45 * amp * S32);
	}
}

static dsp_t *speed_chain(uint32_t rate, int speed_x100) {
	dsp_t *d = dsp_create();
	dsp_settings_t s = dsp_settings_neutral();
	s.speed_x100 = (uint16_t)speed_x100;
	CHECK(dsp_configure(d, rate, &s));
	return d;
}

/* Feeds frames of in through d in chunks, each with exactly dsp_max_out of
 * room, then flushes with dsp_max_out(d, 0) of room. Returns the frames
 * written to out (at most cap). */
static long speed_run(dsp_t *d, const int32_t *in, long frames, long chunk, int32_t *out, long cap) {
	long w = 0;
	for (long n0 = 0; n0 < frames; n0 += chunk) {
		long n = frames - n0 < chunk ? frames - n0 : chunk, room = dsp_max_out(d, n);
		CHECK(w + room <= cap);
		if (w + room > cap) return w;
		long got = dsp_process(d, in + 2 * n0, n, out + 2 * w, room);
		CHECK(got >= 0 && got <= room);
		if (got > 0) w += got;
	}
	long room = dsp_max_out(d, 0);
	CHECK(w + room <= cap);
	if (w + room > cap) return w;
	long got = dsp_flush(d, out + 2 * w, room);
	CHECK(got >= 0 && got <= room);
	return got > 0 ? w + got : w;
}

static void test_dsp_speed_length(void) {
	static const struct {
		int x100;
		double secs, tol;
	} c[] = {{150, 2.00, 0.020}, {50, 6.00, 0.040}, {300, 1.00, 0.020}};
	enum { N = 3 * RATE, CAP = 7 * RATE };
	int32_t *in = malloc(2 * N * sizeof *in), *out = malloc(2 * (size_t)CAP * sizeof *out);
	fill_voice(in, N, RATE, 150, 0.5);
	for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
		dsp_t *d = speed_chain(RATE, c[i].x100);
		CHECK(dsp_active(d));
		double secs = (double)speed_run(d, in, N, 4096, out, CAP) / RATE;
		if (!(fabs(secs - c[i].secs) <= c[i].tol))
			fprintf(stderr, "speed %.2f: %.4f s, want %.2f\n", c[i].x100 / 100.0, secs, c[i].secs);
		CHECK(fabs(secs - c[i].secs) <= c[i].tol);
		dsp_destroy(d);
	}
	free(in);
	free(out);
}

static void test_dsp_speed_pitch_preserved(void) {
	enum { N = 3 * RATE, CAP = 2 * RATE };
	int32_t *in = malloc(2 * N * sizeof *in), *out = malloc(2 * (size_t)CAP * sizeof *out);
	for (long n = 0; n < N; n++) in[2 * n] = in[2 * n + 1] = (int32_t)lrint(tone_sample(1000, RATE, 0.5, n) * S32);
	dsp_t *d = speed_chain(RATE, 200);
	long got = speed_run(d, in, N, 4096, out, CAP);
	/* Zero crossings of the left channel, 0.1 s in from either end. */
	long from = RATE / 10, to = got - RATE / 10, crossings = 0;
	CHECK(to - from > RATE);
	for (long i = from + 1; i < to; i++) crossings += (out[2 * i - 2] < 0) != (out[2 * i] < 0);
	double hz = crossings / 2.0 / ((double)(to - from) / RATE);
	if (!(fabs(hz - 1000) <= 10)) fprintf(stderr, "speed 2.00: a 1 kHz tone comes out at %.2f Hz\n", hz);
	CHECK(fabs(hz - 1000) <= 10);
	dsp_destroy(d);
	free(in);
	free(out);
}

static void test_dsp_speed_reset_forgets(void) {
	enum { N = DSP_MAX_FRAMES };
	static int32_t in[2 * N], out[2 * 4 * N];
	fill_voice(in, N, RATE, 150, 0.5);
	dsp_t *held = speed_chain(RATE, 150), *d = speed_chain(RATE, 150);
	CHECK(dsp_process(held, in, N, out, dsp_max_out(held, N)) >= 0);
	CHECK(dsp_process(d, in, N, out, dsp_max_out(d, N)) >= 0);
	CHECK(dsp_flush(held, out, dsp_max_out(held, 0)) > 0);
	dsp_reset(d);
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) == 0);
	/* A flush leaves nothing behind either. */
	CHECK(dsp_flush(held, out, dsp_max_out(held, 0)) == 0);
	dsp_destroy(held);
	dsp_destroy(d);
}

static void test_dsp_speed_with_eq(void) {
	enum { N = 3 * RATE, CAP = 3 * RATE };
	int32_t *in = malloc(2 * N * sizeof *in), *out = malloc(2 * (size_t)CAP * sizeof *out);
	fill_voice(in, N, RATE, 150, 0.9);
	dsp_settings_t s;
	CHECK(parse_ok("eq=spoken speed=1.5", &s));
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_active(d));
	long got = speed_run(d, in, N, 4096, out, CAP);
	CHECK(fabs((double)got / RATE - 2.00) <= 0.020);
	double pin = 0, pout = 0;
	for (long i = 0; i < 2 * N; i++) pin = fmax(pin, fabs(in[i] / S32));
	for (long i = 0; i < 2 * got; i++) pout = fmax(pout, fabs(out[i] / S32));
	if (!(pout <= pin * pow(10, 0.5 / 20))) fprintf(stderr, "speed with eq: peak %.4f, input %.4f\n", pout, pin);
	CHECK(pout <= pin * pow(10, 0.5 / 20));
	dsp_destroy(d);
	free(in);
	free(out);
}

/* No call writes more than dsp_max_out, whatever the speed, rate, signal and
 * chunking; one frame less room is refused. */
static void test_dsp_speed_max_out(void) {
	static const uint32_t rates[] = {8000, 44100, 192000};
	static const int speeds[] = {50, 55, 95, 105, 150, 195, 200, 205, 300};
	for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
		uint32_t rate = rates[r];
		long frames = rate * 3 / 4;
		int32_t *in = malloc(2 * (size_t)frames * sizeof *in);
		int32_t *out = malloc(2 * (size_t)(3 * frames + 2 * rate) * sizeof *out);
		for (int sig = 0; sig < 3; sig++) {
			if (sig == 0) fill_voice(in, frames, rate, 70, 1.0); /* the longest pitch period sonic looks for */
			else if (sig == 1) fill_noise(in, frames, 5, 1.0);
			else memset(in, 0, 2 * (size_t)frames * sizeof *in);
			for (size_t v = 0; v < sizeof speeds / sizeof speeds[0]; v++) {
				dsp_t *d = speed_chain(rate, speeds[v]);
				uint32_t seed = 11;
				long worst = LONG_MIN;
				for (long n0 = 0; n0 < frames;) {
					long n = (long)(noise_rng(&seed) % DSP_MAX_FRAMES) + 1;
					if (noise_rng(&seed) % 4 == 0) n = 1 + (long)(noise_rng(&seed) % 4);
					if (n > frames - n0) n = frames - n0;
					long room = dsp_max_out(d, n);
					CHECK(room >= (n * 100 + speeds[v] - 1) / speeds[v]);
					CHECK(dsp_process(d, in + 2 * n0, n, out, room - 1) == -1);
					long got = dsp_process(d, in + 2 * n0, n, out, 3 * frames + 2 * rate);
					CHECK(got >= 0 && got <= room);
					if (got - room > worst) worst = got - room;
					n0 += n;
				}
				long got = dsp_flush(d, out, 3 * frames + 2 * rate);
				CHECK(got >= 0 && got <= dsp_max_out(d, 0));
				if (worst > 0 || got > dsp_max_out(d, 0))
					fprintf(stderr, "speed %d at %u Hz, signal %d: %ld over, flush %ld of %ld\n", speeds[v], rate,
							sig, worst, got, dsp_max_out(d, 0));
				dsp_destroy(d);
			}
		}
		free(in);
		free(out);
	}
}

/* Overload saturates at speed too: sonic is fed no float beyond full scale
 * (it would overflow its 16-bit conversion and wrap). */
static void test_dsp_speed_saturates(void) {
	enum { N = 8192 };
	static int32_t in[2 * N], out[2 * 4 * N];
	for (long i = 0; i < 2 * N; i++) in[i] = (int32_t)(0.5 * S32);
	dsp_settings_t s = dsp_settings_neutral();
	s.rg = RG_TRACK;
	s.speed_x100 = 150;
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	media_gain_t g = media_gain_unknown();
	g.track_db = 12; /* a peak that allows it, though wrong: 2x full scale */
	g.track_peak = 0.01f;
	dsp_set_gain(d, &g);
	/* Not the flush: it overlap-adds the end into silence. */
	long got = 0;
	for (long n0 = 0; n0 < N; n0 += 4096) got += dsp_process(d, in + 2 * n0, 4096, out + 2 * got, dsp_max_out(d, 4096));
	CHECK(got > N / 2);
	long low = 0;
	for (long i = 0; i < 2 * got; i++) low += out[i] < INT32_MAX - (1 << 17);
	CHECK(low == 0);
	dsp_destroy(d);
}

/* Speed changes at an unchanged rate leave the EQ alone: its state runs on,
 * without a fade, through 1.5x, 2.0x and back to 1. */
static void test_dsp_speed_change_keeps_eq(void) {
	enum { N = 20000, A = DSP_MAX_FRAMES, B = 2 * DSP_MAX_FRAMES };
	static int32_t in[2 * N], o1[2 * N], o2[2 * 4 * N];
	fill_noise(in, N, 13, 0.3);
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1000, 60, 300);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 100, 30, 71};
	dsp_t *d1 = dsp_create(), *d2 = dsp_create();
	CHECK(dsp_configure(d1, RATE, &s));
	CHECK(dsp_process(d1, in, N, o1, N) == N);
	dsp_settings_t t = s;
	t.speed_x100 = 150;
	CHECK(dsp_configure(d2, RATE, &t));
	CHECK(dsp_process(d2, in, A, o2, dsp_max_out(d2, A)) >= 0);
	t.speed_x100 = 200;
	CHECK(dsp_configure(d2, RATE, &t));
	CHECK(dsp_process(d2, in + 2 * A, B - A, o2, dsp_max_out(d2, B - A)) >= 0);
	CHECK(dsp_configure(d2, RATE, &s));
	CHECK(dsp_gain_db(d2) == dsp_gain_db(d1));
	CHECK(dsp_max_out(d2, N - B) == N - B);
	CHECK(dsp_process(d2, in + 2 * B, N - B, o2, N - B) == N - B);
	CHECK(memcmp(o1 + 2 * B, o2, 2 * (size_t)(N - B) * sizeof *o2) == 0);
	dsp_destroy(d1);
	dsp_destroy(d2);
}

/* The speed stage keeps what it holds through the same settings, a refused
 * change and an EQ change; another speed or rate drops it. */
static void test_dsp_speed_stage_rules(void) {
	enum { N = DSP_MAX_FRAMES };
	static int32_t in[2 * N], out[2 * 4 * N];
	fill_voice(in, N, RATE, 150, 0.5);
	dsp_settings_t s = dsp_settings_neutral();
	s.speed_x100 = 150;
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	CHECK(dsp_process(d, in, N, out, dsp_max_out(d, N)) >= 0);
	CHECK(dsp_configure(d, RATE, &s));
	dsp_settings_t bad = s;
	bad.speed_x100 = 152;
	CHECK(!dsp_configure(d, RATE, &bad));
	CHECK(!dsp_configure(d, 0, &s));
	dsp_settings_t eq = eq_one(DSP_EQ_PEAK, 1000, 60, 300);
	eq.speed_x100 = 150;
	CHECK(dsp_configure(d, RATE, &eq));
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) > 0);

	CHECK(dsp_process(d, in, N, out, dsp_max_out(d, N)) >= 0);
	eq.speed_x100 = 200;
	CHECK(dsp_configure(d, RATE, &eq));
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) == 0);
	CHECK(dsp_process(d, in, N, out, dsp_max_out(d, N)) >= 0);
	CHECK(dsp_configure(d, 48000, &eq));
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) == 0);
	/* Too little room for a flush is refused, and keeps what is held. */
	CHECK(dsp_process(d, in, N, out, dsp_max_out(d, N)) >= 0);
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0) - 1) == -1);
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) > 0);
	dsp_destroy(d);
}

/* Refused calls (bad size, aliased buffers, small cap) must change nothing:
 * a chain that was refused produces the same output as an untouched twin. */
static void test_dsp_speed_refusals_preserve_state(void) {
	enum { MAX = DSP_MAX_FRAMES, CAP = 10000 };
	static int32_t in[2 * (MAX + 1)], saved[2 * (MAX + 1)], a[2 * CAP], b[2 * CAP];
	const long bad[] = {-2, -1, MAX + 1};
	fill_noise(saved, MAX + 1, 71, 0.8);
	dsp_t *d = speed_chain(8000, 50), *ref = speed_chain(8000, 50);
	CHECK(dsp_process(d, saved, 123, a, CAP) >= 0);
	CHECK(dsp_process(ref, saved, 123, b, CAP) >= 0);
	dsp_settings_t s = eq_one(DSP_EQ_PEAK, 1000, 60, 300);
	s.speed_x100 = 50;
	CHECK(dsp_configure(d, 8000, &s));
	CHECK(dsp_configure(ref, 8000, &s));
	const uint32_t low_rates[] = {1, 999, 1000, 7999};
	for (size_t i = 0; i < sizeof low_rates / sizeof low_rates[0]; i++) {
		CHECK(!dsp_configure(d, low_rates[i], &s));
		CHECK(dsp_gain_db(d) == dsp_gain_db(ref));
	}
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		memset(a, 0x5a, sizeof a);
		memcpy(b, a, sizeof b);
		CHECK(dsp_max_out(d, bad[i]) == -1);
		CHECK(dsp_process(d, saved, bad[i], a, CAP) == -1);
		CHECK(memcmp(a, b, sizeof a) == 0);
	}
	CHECK(dsp_max_out(d, LONG_MAX) == -1);
	CHECK(dsp_process(d, saved, LONG_MAX, a, CAP) == -1);
	memcpy(in, saved, sizeof in);
	/* Expansion needs more output room than input, even on a refused call. */
	memcpy(a, saved, sizeof saved);
	CHECK(dsp_process(d, a, MAX, a, CAP) == -1);
	CHECK(memcmp(a, saved, sizeof saved) == 0);
	CHECK(dsp_process(d, in, MAX, a, dsp_max_out(d, MAX) - 1) == -1);
	long n = dsp_process(d, in, MAX, a, dsp_max_out(d, MAX));
	long m = dsp_process(ref, in, MAX, b, dsp_max_out(ref, MAX));
	CHECK(n > 0 && n == m);
	if (n >= 0 && n == m) CHECK(memcmp(a, b, 2 * (size_t)n * sizeof *a) == 0);
	n = dsp_flush(d, a, CAP);
	m = dsp_flush(ref, b, CAP);
	CHECK(n > 0 && n == m);
	if (n >= 0 && n == m) CHECK(memcmp(a, b, 2 * (size_t)n * sizeof *a) == 0);
	dsp_destroy(d);
	dsp_destroy(ref);
	/* Speed 1 retains large, in-place, bit-perfect calls. */
	d = speed_chain(1000, 100);
	CHECK(!dsp_active(d));
	s.speed_x100 = 150;
	CHECK(!dsp_configure(d, 1000, &s));
	CHECK(!dsp_active(d));
	CHECK(dsp_max_out(d, MAX + 1) == MAX + 1);
	CHECK(dsp_max_out(d, -2) == -1);
	CHECK(dsp_process(d, in, MAX + 1, in, MAX + 1) == MAX + 1);
	CHECK(memcmp(in, saved, sizeof in) == 0);
	dsp_destroy(d);
}

/* Runs the largest permitted calls on real sonic across rates and speeds,
 * with exact and generous output capacities. Checks that output never exceeds
 * dsp_max_out and that dsp_process and dsp_flush make no allocator calls. */
static void test_dsp_speed_maximum_no_alloc(void) {
	static const uint32_t rates[] = {8000, 11025, 22050, 44100, 192000, 384000, 500000};
	static const int speeds[] = {50, 55, 95, 105, 150, 195, 200, 205, 300};
	enum { MAX = DSP_MAX_FRAMES, CAP = 80000 };
	static int32_t in[2 * MAX], out[2 * CAP];
	unsigned total_calls = 0;
	long closest = LONG_MAX;
	fill_noise(in, MAX, 101, 1.0);
	for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
		for (size_t s = 0; s < sizeof speeds / sizeof speeds[0]; s++) {
			dsp_t *d = speed_chain(rates[r], speeds[s]);
			long room = dsp_max_out(d, MAX), tail = dsp_max_out(d, 0);
			CHECK(room > 0 && room < CAP && tail > 0 && tail < CAP);
			if (room <= 0 || room >= CAP || tail <= 0 || tail >= CAP) { dsp_destroy(d); continue; }
			alloc_calls = 0;
			int rounds = rates[r] == 8000 && speeds[s] == 50 ? 64 : 8;
			for (int i = 0; i < rounds; i++) {
				out[2 * room] = out[2 * room + 1] = 0x12345678;
				watch_alloc = true;
				long got = dsp_process(d, in, MAX, out, i % 2 ? room : CAP - 1);
				watch_alloc = false;
				CHECK(got >= 0 && got <= room);
				CHECK(out[2 * room] == 0x12345678 && out[2 * room + 1] == 0x12345678);
				if (rates[r] == 8000 && speeds[s] == 50 && room - got < closest) closest = room - got;
				/* Let the worst case build history first; then exercise flush/reset. */
				if (i == rounds - 1) {
					watch_alloc = true;
					long flushed = dsp_flush(d, out, tail);
					dsp_reset(d);
					long empty = dsp_flush(d, out, tail);
					watch_alloc = false;
					CHECK(flushed >= 0 && flushed <= tail);
					CHECK(empty == 0);
				} else if (rounds == 8 && i == 3) {
					watch_alloc = true;
					dsp_reset(d); /* a nonempty stage */
					long empty = dsp_flush(d, out, tail);
					watch_alloc = false;
					CHECK(empty == 0);
				}
			}
			if (alloc_calls) fprintf(stderr, "DSP allocator calls at %u Hz, speed %d: %u\n", rates[r], speeds[s], alloc_calls);
			CHECK(alloc_calls == 0);
			total_calls += alloc_calls;
			dsp_destroy(d);
		}
	}
	fprintf(stderr, "DSP maximum calls: allocator calls %u; 8 kHz/0.5x minimum spare %ld frames\n", total_calls, closest);
}

/* After sonic reports a failure, dsp_process and dsp_flush return -1 and
 * dsp_reset leaves the stage failed, until dsp_configure replaces it. */
static void test_dsp_speed_reported_failure(void) {
	static int32_t in[2 * 256], out[2 * 5000];
	for (int mode = 0; mode < 3; mode++) {
		dsp_t *d = speed_chain(8000, 150);
		if (mode == 0) {
			fail_write = true;
			CHECK(dsp_process(d, in, 256, out, 5000) == -1);
		} else {
			CHECK(dsp_process(d, in, 256, out, 5000) >= 0);
			fail_flush = true;
			if (mode == 1) CHECK(dsp_flush(d, out, 5000) == -1);
			else dsp_reset(d);
		}
		CHECK(dsp_process(d, in, 256, out, 5000) == -1);
		CHECK(dsp_flush(d, out, 5000) == -1);
		CHECK(dsp_max_out(d, 256) == -1);
		dsp_reset(d);
		CHECK(dsp_flush(d, out, 5000) == -1);
		dsp_settings_t settings = dsp_settings_neutral();
		settings.speed_x100 = 150;
		CHECK(dsp_configure(d, 8000, &settings));
		CHECK(dsp_process(d, in, 256, out, 5000) >= 0);
		dsp_destroy(d);
	}
}

/* A realloc failure while the speed stage grows its output must make
 * dsp_configure return false and leave the old chain usable. It runs in a
 * child, because sonic leaks the old pointer on this failure (hence _exit). */
static void test_dsp_speed_configure_output_oom(void) {
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int before = test_failures;
		static int32_t in[2 * 256], a[2 * 5000], b[2 * 5000];
		fill_noise(in, 256, 79, 0.8);
		dsp_t *d = speed_chain(8000, 150), *ref = speed_chain(8000, 150);
		CHECK(dsp_process(d, in, 256, a, 5000) >= 0);
		CHECK(dsp_process(ref, in, 256, b, 5000) >= 0);
		dsp_settings_t s = dsp_settings_neutral();
		s.speed_x100 = 200;
		fail_realloc_after = 2;
		CHECK(!dsp_configure(d, 8000, &s));
		long n = dsp_flush(d, a, 5000), m = dsp_flush(ref, b, 5000);
		CHECK(n > 0 && n == m);
		if (n > 0 && n == m) CHECK(memcmp(a, b, 2 * (size_t)n * sizeof *a) == 0);
		dsp_destroy(d);
		dsp_destroy(ref);
		_exit(test_failures == before ? 0 : 1);
	}
	if (pid > 0) {
		int status = 0;
		CHECK(waitpid(pid, &status, 0) == pid);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
}

/* dsp_pending is the input the speed stage holds without output yet: what was
 * fed less it is the end of the input the output so far was made from. Over a
 * long run that end stays within a pitch period or two of output x speed
 * locally, and 0 at speed 1, after a flush, a reset or a new speed. */
static void test_dsp_speed_pending(void) {
	enum { N = 3 * RATE };
	int32_t *in = malloc(2 * N * sizeof *in), *out = malloc(2 * (size_t)DSP_MAX_FRAMES * 8 * sizeof *out);
	fill_voice(in, N, RATE, 150, 0.5);
	dsp_t *one = speed_chain(RATE, 100);
	CHECK(dsp_process(one, in, 1000, out, 1000) == 1000 && dsp_pending(one) == 0);
	dsp_destroy(one);

	dsp_t *d = speed_chain(RATE, 150);
	long p = RATE / 65; /* sonic's longest pitch period */
	CHECK(dsp_pending(d) == 0);
	CHECK(dsp_process(d, in, 100, out, dsp_max_out(d, 100)) == 0);
	CHECK(dsp_pending(d) == 100); /* nothing out yet: all of it held */
	long fed = 100, made = 0, worst = 0;
	while (fed < N) {
		long n = N - fed < 1536 ? N - fed : 1536;
		long got = dsp_process(d, in + 2 * fed, n, out, dsp_max_out(d, n));
		CHECK(got >= 0);
		fed += n;
		made += got;
		long held = dsp_pending(d);
		CHECK(held >= 0 && held < 2 * p + 1536);
		long off = labs((fed - held) - made * 150 / 100);
		if (off > worst) worst = off;
	}
	CHECK(worst <= 2 * p);
	CHECK(dsp_flush(d, out, dsp_max_out(d, 0)) >= 0 && dsp_pending(d) == 0);
	CHECK(dsp_process(d, in, 300, out, dsp_max_out(d, 300)) >= 0 && dsp_pending(d) > 0);
	dsp_reset(d);
	CHECK(dsp_pending(d) == 0);
	CHECK(dsp_process(d, in, 300, out, dsp_max_out(d, 300)) >= 0 && dsp_pending(d) > 0);
	dsp_settings_t s = dsp_settings_neutral();
	s.speed_x100 = 200;
	CHECK(dsp_configure(d, RATE, &s) && dsp_pending(d) == 0);
	dsp_destroy(d);
	free(in);
	free(out);
}

/* dsp_max_out_any bounds dsp_max_out (and so dsp_flush) at every speed and
 * rate, sonic's clamped maximum and beyond included. */
static void test_dsp_max_out_any(void) {
	static const uint32_t rates[] = {8000, 44100, 192000, 500000, 768000};
	static const int speeds[] = {50, 55, 95, 105, 200, 300};
	CHECK(dsp_max_out_any(-1) == -1 && dsp_max_out_any(DSP_MAX_FRAMES + 1) == -1);
	CHECK(dsp_max_out_any(DSP_MAX_FRAMES) >= 2 * DSP_MAX_FRAMES);
	for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++)
		for (size_t v = 0; v < sizeof speeds / sizeof speeds[0]; v++) {
			dsp_t *d = speed_chain(rates[r], speeds[v]);
			CHECK(dsp_max_out(d, DSP_MAX_FRAMES) <= dsp_max_out_any(DSP_MAX_FRAMES));
			CHECK(dsp_max_out(d, 0) <= dsp_max_out_any(0));
			dsp_destroy(d);
		}
}

/* --- the Equalizer pages' engine calls ------------------------------------ */

/* The setting test_dsp_response_matches plays: a peak, a low and a high
 * shelf, the master on. */
static dsp_eq_settings_t response_eq(void) {
	dsp_eq_settings_t eq = dsp_eq_neutral();
	eq.enabled = true;
	eq.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 60, 100};
	eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 100, -40, 70};
	eq.bands[2] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 8000, 30, 70};
	return eq;
}

/* dsp_eq_response plus dsp_eq_headroom_db is what the chain plays: a 1 s
 * sine through dsp_process, measured once settled, within 0.1 dB. */
static void test_dsp_response_matches(void) {
	static const double hz[] = {50, 100, 1000, 5000, 12000};
	enum { NHZ = sizeof hz / sizeof hz[0] };
	dsp_settings_t s = dsp_settings_neutral();
	s.eq = response_eq();
	double db[NHZ], hr = dsp_eq_headroom_db(&s.eq, RATE);
	dsp_eq_response(&s.eq, RATE, hz, db, NHZ);
	CHECK(hr < 0);
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &s));
	for (int i = 0; i < NHZ; i++) {
		long settle = RATE - tone_window(hz[i], RATE);
		CHECK(settle >= settle_for(&s, RATE));
		dsp_reset(d);
		double got = tone(d, RATE, hz[i], 0.1, settle).db;
		if (!(fabs(got - (db[i] + hr)) <= 0.1))
			fprintf(stderr, "response at %.0f Hz: played %.3f dB, reported %.3f\n", hz[i], got, db[i] + hr);
		CHECK(fabs(got - (db[i] + hr)) <= 0.1);
	}
	dsp_destroy(d);

	/* The peak alone, at its centre: the analytic 6 dB. */
	dsp_eq_settings_t peak = dsp_eq_neutral();
	peak.enabled = true;
	peak.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 60, 100};
	double f = 1000, one;
	dsp_eq_response(&peak, RATE, &f, &one, 1);
	CHECK(fabs(one - 6.0) <= 0.05);

	/* Only effective filters count: a slot off, a 0 dB slot and one at or
	 * above 0.45 x the rate change nothing; the master off is 0 dB. */
	dsp_eq_settings_t more = s.eq;
	more.bands[3] = (dsp_eq_band_t){false, DSP_EQ_PEAK, 3000, 120, 100};
	more.bands[4] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 3000, 0, 100};
	more.bands[5] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 20000, 120, 100};
	double db2[NHZ];
	dsp_eq_response(&more, RATE, hz, db2, NHZ);
	CHECK(memcmp(db, db2, sizeof db) == 0);
	CHECK(dsp_eq_headroom_db(&more, RATE) == hr);
	more.enabled = false;
	dsp_eq_response(&more, RATE, hz, db2, NHZ);
	for (int i = 0; i < NHZ; i++) CHECK(db2[i] == 0);
}

/* dsp_eq_headroom_db is the headroom the chain applies. */
static void test_dsp_headroom_matches(void) {
	dsp_eq_settings_t eq = response_eq();
	CHECK(fabs(dsp_eq_headroom_db(&eq, RATE) - headroom_of(&eq, RATE)) <= 1e-4);
	eq.bands[3] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 60, 120, 300};
	eq.bands[4] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 65, 90, 400};
	CHECK(fabs(dsp_eq_headroom_db(&eq, 48000) - headroom_of(&eq, 48000)) <= 1e-4);
	CHECK(dsp_eq_headroom_db(&eq, 48000) < -12);

	dsp_eq_settings_t cut = dsp_eq_neutral();
	cut.enabled = true;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		cut.bands[i].enabled = true;
		cut.bands[i].gain_tdb = -60;
	}
	CHECK(dsp_eq_headroom_db(&cut, RATE) == 0 && headroom_of(&cut, RATE) == 0);

	dsp_eq_settings_t none = dsp_eq_neutral();
	CHECK(dsp_eq_headroom_db(&none, RATE) == 0);
	none.enabled = true;
	CHECK(dsp_eq_headroom_db(&none, RATE) == 0);
	none.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 20000, 120, 100}; /* above 0.45 x 44100 */
	CHECK(dsp_eq_headroom_db(&none, RATE) == 0);
	eq.enabled = false;
	CHECK(dsp_eq_headroom_db(&eq, RATE) == 0);
}

/* In the test build (DSP_REFERENCE) dsp.c keeps a per-sample front in double,
 * running the coefficients and gains the fixed-point chain runs; this makes d
 * run it. */
void dsp_reference_front(dsp_t *d);
void dsp_front_only(dsp_t *d);

/* --- the fixed-point chain against its double reference ------------------ */

/* The audit bench's ten-filter EQ, and the same with the low shelf moved. */
#define TEN_FILTERS                                                                                              \
	"eq=custom peq=1:ls:80:4.0:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;1:peak:1250:3.0:" \
	"1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"
#define TEN_FILTERS_B                                                                                            \
	"eq=custom peq=1:ls:80:4.5:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;1:peak:1250:3.0:" \
	"1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"

/* The difference between two runs of s32 samples, RMS and peak, in dBFS. */
static void diff_dbfs(const int32_t *a, const int32_t *b, long samples, double *rms_db, double *peak_db) {
	double ss = 0, peak = 0;
	for (long i = 0; i < samples; i++) {
		double e = (double)a[i] - b[i];
		ss += e * e;
		peak = fmax(peak, fabs(e));
	}
	*rms_db = 20 * log10(sqrt(ss / samples) / S32);
	*peak_db = 20 * log10(peak / S32);
}

/* frames of in through two chains with the same tags (g, or none) and
 * events, one running dsp_reference_front (the same coefficients and gains in
 * double), in chunks of chunk frames: the fixed-point chain's error must stay
 * under -120 dBFS RMS and -110 dBFS peak, and it may put a sample at a rail
 * only where the reference does. got, when given, receives the fixed-point
 * output. */
static void check_reference(const char *what, const int32_t *in, long frames, long chunk, const event_t *ev, int nev,
							const media_gain_t *g, int32_t *got) {
	int32_t *want = malloc(2 * sizeof *want * (size_t)frames), *out = got ? got : malloc(2 * sizeof *out * (size_t)frames);
	CHECK(want && out);
	if (!want || !out) return;
	dsp_t *ref = dsp_create(), *d = dsp_create();
	dsp_reference_front(ref);
	dsp_set_gain(ref, g);
	dsp_set_gain(d, g);
	run_events(ref, in, want, frames, chunk, ev, nev, NULL);
	run_events(d, in, out, frames, chunk, ev, nev, NULL);
	double rms, peak;
	diff_dbfs(out, want, 2 * frames, &rms, &peak);
	if (!(rms < -120 && peak < -110))
		fprintf(stderr, "%s (rate %u, chunk %ld): error %.1f dBFS RMS, %.1f dBFS peak\n", what, ev[0].rate, chunk, rms,
				peak);
	CHECK(rms < -120);
	CHECK(peak < -110);
	long rails = 0;
	for (long i = 0; i < 2 * frames; i++)
		rails += (out[i] == INT32_MAX || out[i] == INT32_MIN) && out[i] != want[i];
	if (rails) fprintf(stderr, "%s: %ld samples at a rail the reference does not reach\n", what, rails);
	CHECK(rails == 0);
	dsp_destroy(ref);
	dsp_destroy(d);
	free(want);
	if (!got) free(out);
}

/* The steady state's own path against the general one (front, then the
 * conversion to s32), to the bit: every kind of EQ, gain and balance, at rail,
 * quiet, silent and ordinary input, in place and not, whatever the chunks. */
static void test_dsp_steady_matches_front(void) {
	static const char *const sets[] = {TEN_FILTERS,
									   "eq=quiet",
									   "eq=bass",
									   "balance=6",
									   "balance=-20",
									   "rg=track",
									   "rg=album preamp=12 balance=3",
									   "rg=track eq=custom peq=1:peak:1000:12.0:0.10;1:ls:100:12.0:0.71;1:hs:8000:12.0:0.71",
									   "rg=track eq=custom peq=1:peak:60:-12.0:10.00;1:peak:61:12.0:10.00;1:peak:62:12.0:10.00"};
	static const uint32_t rates[] = {44100, 192000};
	static const float gains[] = {-4.3f, 24.0f, -40.0f};
	static const long chunks[] = {17, 255, 1024, 4096};
	enum { N = 2048 };
	static int32_t in[2 * N], a[2 * N], b[2 * N];
	for (int kind = 0; kind < 4; kind++) {
		if (kind == 0) fill_noise(in, N, 77, 0.9);
		for (int i = 0; kind && i < 2 * N; i++)
			in[i] = kind == 1 ? ((i / 40) % 2 ? INT32_MIN : INT32_MAX) : kind == 2 ? (i % 700 ? 0 : 1 << 30) : (i % 7) - 3;
		for (size_t r = 0; r < sizeof rates / sizeof *rates; r++)
			for (size_t s = 0; s < sizeof sets / sizeof *sets; s++)
				for (size_t k = 0; k < sizeof gains / sizeof *gains; k++) {
					dsp_settings_t set;
					CHECK(parse_ok(sets[s], &set));
					media_gain_t g = media_gain_unknown();
					g.track_db = g.album_db = gains[k];
					dsp_t *fr = dsp_create(), *st = dsp_create();
					dsp_front_only(fr);
					CHECK(dsp_configure(fr, rates[r], &set) && dsp_configure(st, rates[r], &set));
					dsp_set_gain(fr, &g), dsp_set_gain(st, &g);
					long ch = chunks[(s + k) % 4];
					bool in_place = (s + k + r) % 2;
					if (in_place) memcpy(a, in, sizeof a), memcpy(b, in, sizeof b);
					for (long p = 0; p < N; p += ch) {
						long m = N - p < ch ? N - p : ch;
						CHECK(dsp_process(fr, in_place ? a + 2 * p : in + 2 * p, m, a + 2 * p, m) == m);
						CHECK(dsp_process(st, in_place ? b + 2 * p : in + 2 * p, m, b + 2 * p, m) == m);
					}
					CHECK(memcmp(a, b, sizeof a) == 0);
					dsp_destroy(fr), dsp_destroy(st);
				}
	}
}

/* The fixed-point chain against the double reference: the ten-filter EQ, two
 * presets, balance, ReplayGain with tags, and a live EQ change (a fade), at
 * 44.1 and 96 kHz. */
static void test_dsp_fixed_matches_reference(void) {
	static const char *const sets[] = {TEN_FILTERS, "eq=quiet", "eq=bass", "balance=6", "rg=track"};
	static const uint32_t rates[] = {RATE, 96000};
	for (int r = 0; r < 2; r++) {
		long n = rates[r];
		int32_t *in = malloc(2 * sizeof *in * (size_t)n);
		CHECK(in != NULL);
		if (!in) return;
		fill_noise(in, n, 41 + (uint32_t)r, 0.5);
		media_gain_t g = media_gain_unknown();
		g.track_db = -4.3f;
		g.track_peak = 0.95f;
		for (size_t k = 0; k < sizeof sets / sizeof sets[0]; k++) {
			event_t ev = {0, false, rates[r], dsp_settings_neutral()};
			CHECK(parse_ok(sets[k], &ev.s));
			check_reference(sets[k], in, n, 1000, &ev, 1, &g, NULL);
		}
		/* A live change mid-stream: the fade from one ten-filter EQ to the other. */
		event_t ev[2] = {{0, false, rates[r], dsp_settings_neutral()}, {5000, false, rates[r], dsp_settings_neutral()}};
		CHECK(parse_ok(TEN_FILTERS, &ev[0].s) && parse_ok(TEN_FILTERS_B, &ev[1].s));
		check_reference("ten-filter fade", in, n, 1000, ev, 2, NULL, NULL);
		free(in);
	}

	/* Edits mid-stream, one during a fade (the pending bank), a fade to and
	 * from nothing effective, a balance ramp, and a ramp with a fade, at
	 * chunk sizes on both sides of the chain's block: within the bars of the
	 * reference, and the same to the bit whatever the chunks. */
	enum { N = 120000 };
	static const long chunks[] = {17, 255, 256, 257, 4096};
	int32_t *in = malloc(2 * sizeof *in * N), *first = malloc(2 * sizeof *first * N), *got = malloc(2 * sizeof *got * N);
	CHECK(in && first && got);
	if (!in || !first || !got) return;
	fill_noise(in, N, 2026, 0.25);
	event_t ev[7];
	memset(ev, 0, sizeof ev);
	for (int e = 0; e < 7; e++) ev[e].rate = RATE;
	ev[0].s = dsp_settings_neutral();
	ev[0].s.eq = response_eq();
	ev[0].s.eq.bands[5] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 60, 120, 400};
	ev[0].s.eq.bands[6] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 3000, -80, 200};
	ev[1].at = 1000, ev[1].s = ev[0].s; /* a fade: kept, cleared and new slots */
	ev[1].s.eq.bands[0].gain_tdb = 90;
	ev[1].s.eq.bands[1].type = DSP_EQ_HIGH_SHELF;
	ev[1].s.eq.bands[7] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 300, 50, 71};
	ev[2].at = 1100, ev[2].s = ev[1].s; /* mid-fade: waits as the pending bank */
	ev[2].s.eq.bands[6].hz = 4000;
	ev[2].s.eq.bands[2].enabled = false;
	ev[3].at = 70000, ev[3].s = ev[2].s; /* a fade to nothing effective */
	ev[3].s.eq.enabled = false;
	ev[4].at = 80000, ev[4].s = ev[2].s; /* and back */
	ev[5].at = 90000, ev[5].s = ev[4].s; /* a balance ramp */
	ev[5].s.balance_db = 6;
	ev[6].at = 100000, ev[6].s = ev[5].s; /* a ramp and a fade at once */
	ev[6].s.balance_db = -3;
	ev[6].s.eq.bands[0].q_x100 = 300;
	for (size_t c = 0; c < sizeof chunks / sizeof chunks[0]; c++) {
		check_reference("edits", in, N, chunks[c], ev, 7, NULL, c ? got : first);
		if (c && memcmp(first, got, 2 * sizeof *got * N) != 0)
			fprintf(stderr, "edits: chunk %ld differs from chunk 1\n", chunks[c]);
		if (c) CHECK(memcmp(first, got, 2 * sizeof *got * N) == 0);
	}
	free(in);
	free(first);
	free(got);
}

/* A large ReplayGain that a wrong peak does not limit (+10 dB and a +12 dB
 * preamp) on a full-scale sine: the output saturates at full scale, both
 * ways, and never wraps to the other sign. */
static void test_dsp_gain_saturates_high_rg(void) {
	enum { N = 4410 };
	static int32_t in[2 * N], out[2 * N];
	for (long n = 0; n < N; n++) in[2 * n] = in[2 * n + 1] = (int32_t)lrint(tone_sample(1000, RATE, 1, n) * INT32_MAX);
	dsp_t *d = rg_chain(RG_TRACK, 24, 10, 0.01f, NAN, NAN);
	CHECK(fabs(dsp_gain_db(d) - 22.0) <= 0.01);
	CHECK(dsp_process(d, in, N, out, N) == N);
	int32_t hi = 0, lo = 0;
	long wrong = 0;
	for (long i = 0; i < 2 * N; i++) {
		if (in[i] > 0 ? out[i] < 0 : in[i] < 0 ? out[i] > 0 : out[i] != 0) wrong++;
		if (out[i] > hi) hi = out[i];
		if (out[i] < lo) lo = out[i];
	}
	CHECK(wrong == 0);
	CHECK(hi == INT32_MAX && lo == INT32_MIN);
	dsp_destroy(d);
}

/* dsp_reset after loud audio through an EQ: the chain then plays what a new
 * one does, to the bit, and zeros in are exactly zeros out (the filters'
 * histories and error-feedback remainders are cleared). */
static void test_dsp_reset_clears_error_feedback(void) {
	enum { N = 8192 };
	static int32_t loud[2 * N], in[2 * N], out[2 * N], fresh[2 * N];
	static const int32_t zero[2 * N];
	fill_noise(loud, N, 43, 1.0);
	fill_noise(in, N, 44, 0.25);
	dsp_settings_t s;
	CHECK(parse_ok("eq=bass", &s));
	dsp_t *d = dsp_create(), *n = dsp_create();
	CHECK(dsp_configure(d, RATE, &s) && dsp_configure(n, RATE, &s));
	CHECK(dsp_process(d, loud, N, out, N) == N);
	dsp_reset(d);
	CHECK(dsp_process(d, in, N, out, N) == N && dsp_process(n, in, N, fresh, N) == N);
	CHECK(memcmp(out, fresh, sizeof out) == 0);
	CHECK(dsp_process(d, loud, N, out, N) == N);
	dsp_reset(d);
	CHECK(dsp_process(d, zero, N, out, N) == N);
	long nonzero = 0;
	for (long i = 0; i < 2 * N; i++) nonzero += out[i] != 0;
	CHECK(nonzero == 0);
	dsp_destroy(d);
	dsp_destroy(n);
}

/* ReplayGain or balance alone (EQ off) on 24-bit material: the fixed-point
 * gain is within -120 dBFS of the gain in double. */
static void test_dsp_gain_only_precision(void) {
	enum { N = 2 * RATE };
	int32_t *in = malloc(2 * sizeof *in * N);
	CHECK(in != NULL);
	if (!in) return;
	uint32_t seed = 47;
	for (long i = 0; i < 2 * N; i++) in[i] = (int32_t)((noise_rng(&seed) & 0xffffff) << 8);
	media_gain_t g = media_gain_unknown();
	g.track_db = -6.5f;
	event_t rg = {0, false, RATE, dsp_settings_neutral()}, bal = rg;
	rg.s.rg = RG_TRACK;
	bal.s.balance_db = 3;
	check_reference("rg=track", in, N, 4096, &rg, 1, &g, NULL);
	check_reference("balance=3", in, N, 4096, &bal, 1, NULL, NULL);
	free(in);
}

/* A rate change while an EQ fade runs: the new bank is designed and quantized
 * at the new rate, and plays dsp_eq_response's response there. */
static void test_dsp_rate_change_requantizes(void) {
	enum { N = 1000 };
	static int32_t in[2 * N], out[2 * N];
	fill_noise(in, N, 53, 0.25);
	dsp_settings_t a, b;
	CHECK(parse_ok(TEN_FILTERS, &a) && parse_ok(TEN_FILTERS_B, &b));
	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, RATE, &a));
	CHECK(dsp_process(d, in, N, out, N) == N);
	CHECK(dsp_configure(d, RATE, &b)); /* a fade starts */
	CHECK(dsp_process(d, in, 300, out, 300) == 300);
	CHECK(dsp_configure(d, 96000, &b));
	static const double hz[2] = {1000, 10000};
	double db[2], hr = dsp_eq_headroom_db(&b.eq, 96000);
	dsp_eq_response(&b.eq, 96000, hz, db, 2);
	tone_t t[2];
	tone2(d, 96000, hz[0], hz[1], 0.1, settle_for(&b, 96000), t);
	for (int ch = 0; ch < 2; ch++) {
		if (!(fabs(t[ch].db - (db[ch] + hr)) <= 0.05))
			fprintf(stderr, "after the rate change, %.0f Hz: %.4f dB, designed %.4f\n", hz[ch], t[ch].db, db[ch] + hr);
		CHECK(fabs(t[ch].db - (db[ch] + hr)) <= 0.05);
	}
	dsp_destroy(d);
}

/* A bank that mixes a filter the fixed-point kernel takes with one it turns
 * down (the delta form): within the reference's bars, through live edits of
 * the low band too, and after dsp_reset, zeros in are exactly zeros out. */
static void test_dsp_fallback_bank(void) {
	enum { R = 192000, N = R };
	dsp_settings_t s = eq_one(DSP_EQ_LOW_SHELF, 25, 60, 71);
	s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 30, 141};
	/* The premise: the shelf falls back, the peak does not. */
	dsp_fq_t q;
	ref_coef_t ls = ref_design(DSP_EQ_LOW_SHELF, 25, 6, 0.71, R), pk = ref_design(DSP_EQ_PEAK, 1000, 3, 1.41, R);
	CHECK(!dsp_fq_quantize((const double[5]){ls.b0, ls.b1, ls.b2, ls.a1, ls.a2}, R, &q));
	CHECK(dsp_fq_quantize((const double[5]){pk.b0, pk.b1, pk.b2, pk.a1, pk.a2}, R, &q));
	int32_t *in = malloc(2 * sizeof *in * N), *out = malloc(2 * sizeof *out * N);
	CHECK(in && out);
	if (!in || !out) return;
	fill_noise(in, N, 59, 0.5);
	dsp_settings_t b = s;
	b.eq.bands[1].gain_tdb = -30;
	event_t ev[2] = {{0, false, R, s}, {R / 2, false, R, b}};
	check_reference("fallback bank", in, N, 1000, ev, 2, NULL, NULL);
	/* The low band dragged about at 384 kHz: its gain, frequency, Q and type,
	 * one edit landing in the fade of the one before. */
	event_t drag[6];
	memset(drag, 0, sizeof drag);
	for (int e = 0; e < 6; e++) drag[e].rate = 384000, drag[e].s = e ? drag[e - 1].s : s, drag[e].at = e * (N / 6);
	for (int e = 1; e < 6; e++) drag[e].s.eq.bands[0].gain_tdb = (int16_t)(60 - 30 * e);
	drag[1].s.eq.bands[0].hz = 40, drag[2].s.eq.bands[0].hz = 40;
	drag[3].at = drag[2].at + 3000, drag[3].s.eq.bands[0].q_x100 = 400;
	drag[4].s.eq.bands[0].type = DSP_EQ_PEAK;
	drag[5].s.eq.bands[0].type = DSP_EQ_PEAK, drag[5].s.eq.bands[0].gain_tdb = 120;
	check_reference("low band dragged", in, N, 1000, drag, 6, NULL, NULL);

	dsp_t *d = dsp_create();
	CHECK(dsp_configure(d, R, &s));
	CHECK(dsp_process(d, in, N, out, N) == N);
	dsp_reset(d);
	memset(in, 0, 2 * sizeof *in * N);
	CHECK(dsp_process(d, in, N, out, N) == N);
	long nonzero = 0;
	for (long i = 0; i < 2 * N; i++) nonzero += out[i] != 0;
	CHECK(nonzero == 0);
	dsp_destroy(d);
	free(in);
	free(out);
}

/* n peak filters at hz, +-12 dB Q 1.41, as settings: the first ups boosts,
 * the rest cuts. */
static dsp_settings_t peaks_at(int hz, int n, int ups) {
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	for (int i = 0; i < n; i++)
		s.eq.bands[i] = (dsp_eq_band_t){true, DSP_EQ_PEAK, (uint16_t)hz, (int16_t)(i < ups ? 120 : -120), 141};
	return s;
}

/* A sine at f Hz, peak amp of full scale, on both channels. */
static void fill_tone(int32_t *buf, long frames, double f, double amp) {
	for (long n = 0; n < frames; n++)
		buf[2 * n] = buf[2 * n + 1] = (int32_t)lrint(tone_sample(f, RATE, amp, n) * INT32_MAX);
}

/* A deep stack of boosts, five +12 dB peaks at 100 Hz (60 dB): most of the
 * headroom comes after the cascade, so the input's rounding is not raised by
 * all of it, and noise stays within the reference's bars. */
static void test_dsp_deep_boost_precision(void) {
	enum { N = RATE };
	int32_t *in = malloc(2 * sizeof *in * N);
	CHECK(in != NULL);
	if (!in) return;
	fill_noise(in, N, 61, 0.5);
	event_t ev = {0, false, RATE, peaks_at(100, 5, 5)};
	check_reference("five +12 dB peaks", in, N, 1000, &ev, 1, NULL, NULL);
	free(in);
}

/* Partial products of the cascade that rise above its whole: three +12 dB
 * peaks then two -12 dB at 100 Hz (36 dB after the third, 12 at the end),
 * and a +12 dB Q 10 low shelf (29.5 dB at its overshoot) then its cut. A
 * 0 dBFS sine where they peak must not clip inside the cascade: within the
 * reference's bars, and at a rail only where the reference is. */
static void test_dsp_prefix_overshoot(void) {
	enum { N = RATE };
	int32_t *in = malloc(2 * sizeof *in * N);
	CHECK(in != NULL);
	if (!in) return;
	fill_tone(in, N, 100, 1);
	event_t ev = {0, false, RATE, peaks_at(100, 5, 3)};
	check_reference("+12 x3 -12 x2 at 100 Hz", in, N, 1000, &ev, 1, NULL, NULL);

	ref_coef_t ls = ref_design(DSP_EQ_LOW_SHELF, 100, 12, 10, RATE);
	double fpk = 20, best = -1e9;
	for (double f = 20; f < 200; f += 0.01)
		if (ref_coef_db(&ls, f, RATE) > best) best = ref_coef_db(&ls, f, RATE), fpk = f;
	CHECK(best > 29);
	fill_tone(in, N, fpk, 1);
	ev.s = eq_one(DSP_EQ_LOW_SHELF, 100, 120, 1000);
	ev.s.eq.bands[1] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 100, -120, 1000};
	check_reference("+12 dB Q 10 shelf and its cut", in, N, 1000, &ev, 1, NULL, NULL);
	free(in);
}

/* Six +12 dB Q 10 low shelves at 100 Hz (some 177 dB at their overshoot):
 * the chain takes them, reports a finite gain, and fades into them from one
 * such shelf and back out without a sample at a rail. */
static void test_dsp_extreme_stack(void) {
	enum { P = 20000, Q = 60000, N = 100000 };
	dsp_settings_t one = eq_one(DSP_EQ_LOW_SHELF, 100, 120, 1000), six = one;
	for (int i = 1; i < 6; i++) six.eq.bands[i] = six.eq.bands[0];
	double hr = headroom_of(&six.eq, RATE);
	CHECK(isfinite(hr) && hr < -170);
	int32_t *in = malloc(2 * sizeof *in * N), *out = malloc(2 * sizeof *out * N);
	CHECK(in && out);
	if (!in || !out) return;
	fill_noise(in, N, 67, 0.9);
	dsp_t *d = dsp_create();
	event_t ev[3] = {{0, false, RATE, one}, {P, false, RATE, six}, {Q, false, RATE, one}};
	run_events(d, in, out, N, 1000, ev, 3, NULL);
	long rails = 0;
	for (long i = 0; i < 2 * N; i++) rails += out[i] == INT32_MAX || out[i] == INT32_MIN;
	if (rails) fprintf(stderr, "six Q 10 shelves: %ld samples at a rail\n", rails);
	CHECK(rails == 0);
	CHECK(fabs(dsp_gain_db(d) - headroom_of(&one.eq, RATE)) < 1e-6);
	dsp_destroy(d);
	free(in);
	free(out);
}

void run_dsp_tests(void) {
	RUN(test_dsp_neutral_defaults);
	RUN(test_dsp_settings_valid_ranges);
	RUN(test_dsp_settings_parse);
	RUN(test_dsp_filters_text);
	RUN(test_dsp_presets);
	RUN(test_dsp_settings_format_bounds);
	RUN(test_dsp_neutral_inactive);
	RUN(test_dsp_rg_track_gain);
	RUN(test_dsp_rg_album_and_fallback);
	RUN(test_dsp_rg_clip_prevention);
	RUN(test_dsp_preamp_positive);
	RUN(test_dsp_gain_report_clamped);
	RUN(test_dsp_preamp_cut_always);
	RUN(test_dsp_preamp_shares_eq_headroom);
	RUN(test_dsp_preamp_under_eq_holds);
	RUN(test_dsp_eq_headroom_off);
	RUN(test_dsp_eq_peak_frequency_gain_q);
	RUN(test_dsp_eq_shelves);
	RUN(test_dsp_eq_low_band_192k);
	RUN(test_dsp_eq_bypass);
	RUN(test_dsp_eq_headroom);
	RUN(test_dsp_eq_headroom_narrow_overlap);
	RUN(test_dsp_eq_headroom_off_grid);
	RUN(test_dsp_eq_headroom_coincident_peaks);
	RUN(test_dsp_eq_extreme_parameters);
	RUN(test_dsp_eq_bands_above_rate_limit_bypassed);
	RUN(test_dsp_balance);
	RUN(test_dsp_reconfigure_keeps_state);
	RUN(test_dsp_eq_reconfigure_slots);
	RUN(test_dsp_eq_live_transition);
	RUN(test_dsp_edit_back_to_fading_bank);
	RUN(test_dsp_edit_back_mid_fade);
	RUN(test_dsp_ramp_steps);
	RUN(test_dsp_ramp_to_identity);
	RUN(test_dsp_ramp_reset);
	RUN(test_dsp_rg_on_mid_track);
	RUN(test_dsp_speed_length);
	RUN(test_dsp_speed_pitch_preserved);
	RUN(test_dsp_speed_reset_forgets);
	RUN(test_dsp_speed_with_eq);
	RUN(test_dsp_speed_max_out);
	RUN(test_dsp_speed_saturates);
	RUN(test_dsp_speed_change_keeps_eq);
	RUN(test_dsp_speed_stage_rules);
	RUN(test_dsp_speed_refusals_preserve_state);
	RUN(test_dsp_speed_maximum_no_alloc);
	RUN(test_dsp_speed_reported_failure);
	RUN(test_dsp_speed_configure_output_oom);
	RUN(test_dsp_speed_pending);
	RUN(test_dsp_max_out_any);
	RUN(test_dsp_response_matches);
	RUN(test_dsp_headroom_matches);
	RUN(test_dsp_fixed_matches_reference);
	RUN(test_dsp_steady_matches_front);
	RUN(test_dsp_gain_saturates_high_rg);
	RUN(test_dsp_reset_clears_error_feedback);
	RUN(test_dsp_gain_only_precision);
	RUN(test_dsp_rate_change_requantizes);
	RUN(test_dsp_fallback_bank);
	RUN(test_dsp_deep_boost_precision);
	RUN(test_dsp_prefix_overshoot);
	RUN(test_dsp_extreme_stack);
}
