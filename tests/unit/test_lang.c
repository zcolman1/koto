/* The string table: lookup, context, plurals, fallbacks and pseudo, against the
 * fixture language xx (tests/fixtures/lang/xx.po, compiled by tools/lang/po2c.py
 * into build/gen/test-lang). */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "tests/unit/test.h"

static void test_english_is_identity(void) {
	CHECK(lang_set("en"));
	CHECK(strcmp(lang_code(), "en") == 0);
	const char *s = "Settings";
	CHECK(tr(s) == s);
	CHECK(strcmp(tr("Settings"), "Settings") == 0);
	CHECK(strcmp(trn("%d track", "%d tracks", 1), "%d track") == 0);
	CHECK(strcmp(trn("%d track", "%d tracks", 0), "%d tracks") == 0);
	CHECK(strcmp(trn("%d track", "%d tracks", 2), "%d tracks") == 0);
	CHECK(strcmp(trc("month", "May"), "May") == 0);
}

static void test_lookup(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	CHECK(strcmp(tr("Settings"), "Nastroyki") == 0);
	CHECK(strcmp(tr("Not in table"), "Not in table") == 0);
	CHECK(strcmp(lang_code(), "xx") == 0);
}

static void test_context(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	CHECK(strcmp(trc("month", "May"), "Mai") == 0);
	CHECK(strcmp(trc("month short", "May"), "Mai.") == 0);
	CHECK(strcmp(tr("May"), "May") == 0);
	CHECK(strcmp(trc(NULL, "Settings"), "Nastroyki") == 0);
	CHECK(strcmp(trc("", "Settings"), "Nastroyki") == 0);
	CHECK(strcmp(trc("nope", "Settings"), "Settings") == 0);
	/* A key longer than trc's buffer: the English msgid. */
	char ctx[300];
	memset(ctx, 'c', sizeof ctx - 1);
	ctx[sizeof ctx - 1] = '\0';
	CHECK(strcmp(trc(ctx, "May"), "May") == 0);
}

static void test_plural_slavic(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	static const struct {
		long n;
		const char *form;
	} cases[] = {
		{0, "%d trekov"},  {1, "%d trek"},     {2, "%d treka"},    {5, "%d trekov"},
		{11, "%d trekov"}, {21, "%d trek"},    {22, "%d treka"},   {25, "%d trekov"},
		{111, "%d trekov"}, {1000000000L, "%d trekov"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		const char *got = trn("%d track", "%d tracks", cases[i].n);
		if (strcmp(got, cases[i].form) != 0) fprintf(stderr, "  n=%ld: \"%s\"\n", cases[i].n, got);
		CHECK(strcmp(got, cases[i].form) == 0);
	}
	/* Not in the table: English's rule. */
	CHECK(strcmp(trn("%d file", "%d files", 1), "%d file") == 0);
	CHECK(strcmp(trn("%d file", "%d files", 5), "%d files") == 0);
}

static void test_fuzzy_and_empty(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	CHECK(strcmp(tr("Fuzzy"), "Fuzzy") == 0);
	CHECK(strcmp(tr("Empty"), "Empty") == 0);
}

static void test_escapes(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	CHECK(strcmp(tr("Line\none"), "Linia\n\"odna\"") == 0);
}

static void test_unknown_code(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("xx"));
	CHECK(!lang_set("zz"));
	CHECK(!lang_set(""));
	CHECK(!lang_set(NULL));
	CHECK(strcmp(lang_code(), "xx") == 0);
	CHECK(strcmp(tr("Settings"), "Nastroyki") == 0);
}

static void test_months_weekdays(void) {
	CHECK(lang_set("en"));
	CHECK(strcmp(lang_month(0, false), "January") == 0);
	CHECK(strcmp(lang_month(4, false), "May") == 0);
	CHECK(strcmp(lang_month(8, true), "Sep") == 0);
	CHECK(strcmp(lang_month(11, true), "Dec") == 0);
	CHECK(strcmp(lang_weekday(0, false), "Sunday") == 0);
	CHECK(strcmp(lang_weekday(3, true), "Wed") == 0);
	CHECK(strcmp(lang_weekday(6, false), "Saturday") == 0);
	CHECK(strcmp(lang_month(-1, false), "") == 0);
	CHECK(strcmp(lang_month(12, true), "") == 0);
	for (int m = 0; m < 12; m++) {
		CHECK(strcmp(lang_month_in_date(m, false), lang_month(m, false)) == 0);
		CHECK(strcmp(lang_month_in_date(m, true), lang_month(m, true)) == 0);
	}
	CHECK(strcmp(lang_month_in_date(-1, false), "") == 0);
	CHECK(strcmp(lang_month_in_date(12, true), "") == 0);
	CHECK(strcmp(lang_weekday(7, false), "") == 0);
	CHECK(lang_set("xx"));
	CHECK(strcmp(lang_month(4, false), "Mai") == 0);
	CHECK(strcmp(lang_month(4, true), "Mai.") == 0);
	CHECK(strcmp(lang_month(8, true), "m9.") == 0);
	/* the month beside a day number resolves on its own context */
	CHECK(strcmp(lang_month_in_date(4, false), "Maia") == 0);
	CHECK(strcmp(lang_month_in_date(4, true), "Maia.") == 0);
	CHECK(strcmp(lang_month_in_date(0, false), "M1") == 0);
	CHECK(strcmp(lang_month(4, false), "Mai") == 0);
	CHECK(strcmp(lang_weekday(3, false), "W4") == 0);
	CHECK(strcmp(lang_weekday(3, true), "w4.") == 0);
}

static void test_pseudo(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("pseudo"));
	CHECK(strcmp(lang_code(), "pseudo") == 0);
	const char *a = tr("Settings");
	CHECK(strcmp(a, "«Šéţţíñğš ~~~»") == 0);
	CHECK(tr("Settings") == a);
	CHECK(strcmp(tr("%zu tracks"), "«%zu ţřáçķš ~~~»") == 0);
	CHECK(strcmp(tr("%1$s · %2$d"), "%1$s · %2$d") == 0);
	const char *digits = "12";
	CHECK(tr(digits) == digits);
	CHECK(strcmp(trn("%d track", "%d tracks", 2), "«%d ţřáçķš ~~~»") == 0);
	CHECK(strcmp(trn("%d track", "%d tracks", 1), "«%d ţřáçķ ~~»") == 0);
	CHECK(strcmp(trc("month", "May"), "«Máý ~~»") == 0);
	/* %% and %n$ are conversions; non-ASCII and control bytes are copied. */
	CHECK(strcmp(tr("100%% done"), "«100%% ďóñé ~~»") == 0);
	CHECK(strcmp(tr("%2$s by %1$s"), "«%2$s bý %1$s ~»") == 0);
	CHECK(strcmp(tr("Café\tbar"), "«Çáfé\tbář ~~~»") == 0);
	CHECK(strcmp(tr("ABCDEGIKLNORSTUYZ"), "«ÁBÇĎÉĞÍĶĽÑÓŘŠŢÚÝŽ ~~~~~~»") == 0);
	CHECK(lang_set("en"));
	CHECK(strcmp(tr("Settings"), "Settings") == 0);
}

#define PSEUDO_ROWS 200
#define PSEUDO_THREADS 4
static char pseudo_rows[PSEUDO_ROWS][16];
static const char *pseudo_got[PSEUDO_THREADS][PSEUDO_ROWS];

static void *pseudo_worker(void *arg) {
	int t = (int)(long)arg;
	for (int k = 0; k < PSEUDO_ROWS; k++) {
		int i = (k + t * 37) % PSEUDO_ROWS; /* each thread in another order */
		pseudo_got[t][i] = tr(pseudo_rows[i]);
	}
	return NULL;
}

static void test_pseudo_threads(void) {
	CHECK(lang_set("en"));
	CHECK(lang_set("pseudo"));
	for (int i = 0; i < PSEUDO_ROWS; i++) snprintf(pseudo_rows[i], sizeof pseudo_rows[i], "Row %d", i);
	pthread_t th[PSEUDO_THREADS];
	for (long t = 0; t < PSEUDO_THREADS; t++) CHECK(pthread_create(&th[t], NULL, pseudo_worker, (void *)t) == 0);
	for (int t = 0; t < PSEUDO_THREADS; t++) pthread_join(th[t], NULL);
	int bad = 0;
	for (int i = 0; i < PSEUDO_ROWS; i++) {
		const char *one = tr(pseudo_rows[i]);
		for (int t = 0; t < PSEUDO_THREADS; t++) {
			const char *s = pseudo_got[t][i];
			size_t n = s ? strlen(s) : 0;
			if (!s || strncmp(s, "«", 2) != 0 || n < 4 || strcmp(s + n - 2, "»") != 0 || strcmp(s, one) != 0) bad++;
		}
	}
	CHECK(bad == 0);
	CHECK(strcmp(tr("Row 0"), "«Řów 0 ~~»") == 0);
	CHECK(lang_set("en"));
}

void run_lang_tests(void) {
	RUN(test_english_is_identity);
	RUN(test_lookup);
	RUN(test_context);
	RUN(test_plural_slavic);
	RUN(test_fuzzy_and_empty);
	RUN(test_escapes);
	RUN(test_unknown_code);
	RUN(test_months_weekdays);
	RUN(test_pseudo);
	RUN(test_pseudo_threads);
	lang_set("en"); /* the suites after this one see English */
}
