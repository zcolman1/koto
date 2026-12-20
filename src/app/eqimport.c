/* The ParametricEQ importer's parser (step 6b-iii, spec section 4): Equalizer APO's text as AutoEQ and Squiglink
 * write it, e.g. "Filter 1: ON PK Fc 105 Hz Gain 5.5 dB Q 0.70". */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "src/app/eqstore.h"
#include "src/core/lang.h"

typedef struct {
	const char *p;
	size_t n;
} span_t;

static bool span_ieq(span_t s, const char *word) {
	size_t n = strlen(word);
	if (s.n != n) return false;
	for (size_t i = 0; i < n; i++)
		if (tolower((unsigned char)s.p[i]) != word[i]) return false;
	return true;
}

static bool blank(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

/* The next whitespace-separated token of *s (advanced past it); false at the end. */
static bool next_token(span_t *s, span_t *tok) {
	while (s->n && blank(*s->p)) s->p++, s->n--;
	if (!s->n) return false;
	tok->p = s->p;
	while (s->n && !blank(*s->p)) s->p++, s->n--;
	tok->n = (size_t)(s->p - tok->p);
	return true;
}

/* A decimal number at the start of t (an optional sign, digits, an optional point and digits, whatever the locale),
 * scaled by 10^decimals and rounded half away from zero; its magnitude saturates far beyond any range. *used: the
 * bytes it took. False: no digits. */
static bool parse_scaled(span_t t, int decimals, long *out, size_t *used) {
	size_t i = 0;
	bool neg = false;
	if (i < t.n && (t.p[i] == '+' || t.p[i] == '-')) neg = t.p[i++] == '-';
	long v = 0;
	bool digits = false;
	for (; i < t.n && isdigit((unsigned char)t.p[i]); i++) {
		digits = true;
		if (v < 100000000L) v = v * 10 + (t.p[i] - '0');
	}
	int frac = 0;
	bool up = false;
	if (i < t.n && t.p[i] == '.') {
		i++;
		for (; i < t.n && isdigit((unsigned char)t.p[i]); i++) {
			digits = true;
			int d = t.p[i] - '0';
			if (frac < decimals) {
				if (v < 100000000L) v = v * 10 + d;
				frac++;
			} else if (frac == decimals) {
				up = d >= 5; /* the first dropped digit decides: half away from zero */
				frac++;
			}
		}
	}
	if (!digits) return false;
	for (; frac < decimals; frac++)
		if (v < 100000000L) v *= 10;
	if (up) v++;
	*out = neg ? -v : v;
	*used = i;
	return true;
}

/* A token that is a number, optionally followed by its unit (any case), e.g. "105" or "105Hz". */
static bool number_token(span_t t, int decimals, const char *unit, long *out) {
	size_t used;
	if (!parse_scaled(t, decimals, out, &used)) return false;
	span_t rest = {t.p + used, t.n - used};
	return rest.n == 0 || span_ieq(rest, unit);
}

#define SAY(...)                                    \
	do {                                            \
		if (n > 0) snprintf(why, n, __VA_ARGS__); \
	} while (0)

/* A "Filter[ <n>]:" line: *rest is what follows the colon; *num the number given, else 0. */
static bool filter_line(span_t line, span_t *rest, long *num) {
	if (line.n < 6 || !span_ieq((span_t){line.p, 6}, "filter")) return false;
	size_t i = 6;
	while (i < line.n && blank(line.p[i])) i++;
	long v = 0;
	bool digits = false;
	for (; i < line.n && isdigit((unsigned char)line.p[i]); i++) {
		digits = true;
		if (v < 100000000L) v = v * 10 + (line.p[i] - '0');
	}
	while (i < line.n && blank(line.p[i])) i++;
	if (i >= line.n || line.p[i] != ':') return false;
	*rest = (span_t){line.p + i + 1, line.n - i - 1};
	*num = digits ? v : 0;
	return true;
}

/* The next line of *s (advanced past its newline), without the newline. False at the end. */
static bool next_line(span_t *s, span_t *line) {
	if (!s->n) return false;
	const char *nl = memchr(s->p, '\n', s->n);
	size_t len = nl ? (size_t)(nl - s->p) : s->n;
	*line = (span_t){s->p, len};
	s->p += nl ? len + 1 : len;
	s->n -= nl ? len + 1 : len;
	while (line->n && blank(*line->p)) line->p++, line->n--;
	return true;
}

/* One filter's text after the colon into *b; false with the reason (named "Filter <label>") in why. */
static bool parse_filter(span_t rest, long label, dsp_eq_band_t *b, char *why, size_t n) {
	span_t tok;
	bool on = true;
	if (!next_token(&rest, &tok)) {
		SAY(tr("Filter %ld: incomplete"), label);
		return false;
	}
	if (span_ieq(tok, "on") || span_ieq(tok, "off")) {
		on = span_ieq(tok, "on");
		if (!next_token(&rest, &tok)) {
			SAY(tr("Filter %ld: incomplete"), label);
			return false;
		}
	}
	dsp_eq_type_t type;
	bool shelf = false;
	if (span_ieq(tok, "pk") || span_ieq(tok, "peq")) {
		type = DSP_EQ_PEAK;
	} else if (span_ieq(tok, "lsc") || span_ieq(tok, "ls")) {
		type = DSP_EQ_LOW_SHELF;
		shelf = true;
	} else if (span_ieq(tok, "hsc") || span_ieq(tok, "hs")) {
		type = DSP_EQ_HIGH_SHELF;
		shelf = true;
	} else {
		char upper[24];
		size_t k = 0;
		for (; k < tok.n && k < sizeof upper - 1; k++) upper[k] = (char)toupper((unsigned char)tok.p[k]);
		upper[k] = '\0';
		SAY(tr("Filter %ld: %s not supported"), label, upper);
		return false;
	}
	bool have_fc = false, have_gain = false, have_q = false, slope = false, first = true;
	long fc = 0, gain = 0, q = 0;
	while (next_token(&rest, &tok)) {
		span_t look = rest, unit;
		bool has_next = next_token(&look, &unit);
		long v;
		if (span_ieq(tok, "fc")) {
			if (has_next && number_token(unit, 0, "hz", &v)) {
				fc = v;
				have_fc = true;
				rest = look;
				span_t u2;
				look = rest;
				if (next_token(&look, &u2) && span_ieq(u2, "hz")) rest = look;
			}
		} else if (span_ieq(tok, "gain")) {
			if (has_next && number_token(unit, 1, "db", &v)) {
				gain = v;
				have_gain = true;
				rest = look;
				span_t u2;
				look = rest;
				if (next_token(&look, &u2) && span_ieq(u2, "db")) rest = look;
			}
		} else if (span_ieq(tok, "q")) {
			if (has_next && number_token(unit, 2, "", &v)) {
				q = v;
				have_q = true;
				rest = look;
			}
		} else if (first && (isdigit((unsigned char)tok.p[0]) || tok.p[0] == '.')) {
			slope = true; /* "LS 12dB ...": a shelf by its slope */
		}
		first = false;
	}
	if (shelf && (slope || !have_q)) {
		SAY(tr("Filter %ld: no Q"), label);
		return false;
	}
	if (!have_fc || !have_gain || !have_q) {
		SAY(tr("Filter %ld: incomplete"), label);
		return false;
	}
	if (fc < 20 || fc > 20000) {
		SAY(tr("Filter %ld: bad frequency"), label);
		return false;
	}
	if (gain < -120 || gain > 120) {
		SAY(tr("Filter %ld: bad gain"), label);
		return false;
	}
	if (q < 10 || q > 1000) {
		SAY(tr("Filter %ld: bad Q"), label);
		return false;
	}
	*b = (dsp_eq_band_t){on, type, (uint16_t)fc, (int16_t)gain, (uint16_t)q};
	return true;
}

bool eqimport_parse(const char *text, size_t len, dsp_eq_settings_t *eq, char *why, size_t n) {
	if (len > EQIMPORT_MAX_BYTES) {
		SAY(tr("Can't read the file"));
		return false;
	}
	span_t all = {text, len};
	if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) all = (span_t){text + 3, len - 3};

	span_t s = all, line, rest;
	long num, count = 0;
	while (next_line(&s, &line))
		if (filter_line(line, &rest, &num)) count++;
	if (count == 0) {
		SAY(tr("No filters found"));
		return false;
	}
	if (count > DSP_EQ_BANDS) {
		SAY(tr("Too many filters"));
		return false;
	}

	dsp_eq_settings_t out = dsp_eq_neutral();
	int slot = 0;
	s = all;
	while (next_line(&s, &line)) {
		if (!filter_line(line, &rest, &num)) continue; /* Preamp:, comments, Channel:, blank, unknown */
		if (!parse_filter(rest, num ? num : slot + 1, &out.bands[slot], why, n)) return false;
		slot++;
	}
	*eq = out;
	return true;
}
