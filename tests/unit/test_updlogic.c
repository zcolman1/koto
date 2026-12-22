#include "src/app/updlogic.h"

#include <string.h>

#include "test.h"

static void test_upd_newer(void) {
	CHECK(upd_newer("0.10.0", "0.9.0")); /* numbers, not text */
	CHECK(upd_newer("1.0.0", "0.99.99"));
	CHECK(upd_newer("0.9.1", "0.9.0"));
	CHECK(!upd_newer("0.9.0", "0.9.0"));
	CHECK(!upd_newer("0.9.0", "0.10.0"));
	/* a build past a release is newer than it, and older than the next */
	CHECK(!upd_newer("0.9.0", "0.9.0-34-gad0862c1"));
	CHECK(!upd_newer("0.9.0", "0.9.0-34-gad0862c1-dirty"));
	CHECK(upd_newer("0.9.1", "0.9.0-34-gad0862c1"));
	/* a build without a version */
	CHECK(upd_newer("0.9.0", "ad0862c1"));
	CHECK(upd_newer("0.9.0", "12345678"));
	CHECK(upd_newer("0.9.0", "unknown"));
	CHECK(upd_newer("0.9.0", NULL));
	/* not a release */
	CHECK(!upd_newer("", "0.9.0"));
	CHECK(!upd_newer(NULL, "0.9.0"));
	CHECK(!upd_newer("1.0", "0.9.0"));
	CHECK(!upd_newer("1.0.0-rc1", "0.9.0"));
	CHECK(!upd_newer("1.0.123456", "0.9.0"));
}

#define SUM "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static void test_upd_parse(void) {
	upd_release_t r;
	char text[160];
	CHECK(upd_parse("0.10.0 48068608 " SUM, &r));
	CHECK(strcmp(r.version, "0.10.0") == 0 && r.size == 48068608 && strcmp(r.sha256, SUM) == 0);
	upd_text(&r, text, sizeof text);
	CHECK(strcmp(text, "0.10.0 48068608 " SUM) == 0);
	static const char *const bad[] = {"", "0.10.0", "0.10.0 5", "0.10.0 0 " SUM, "0.10.0 5 " SUM "0", "0.10.0 5 abc",
		"0.10 5 " SUM, "../../x 5 " SUM, "0.10.0-rc1 5 " SUM, "0.10.0 x " SUM};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!upd_parse(bad[i], &r) && !r.version[0]);
	CHECK(!upd_parse(NULL, &r));
}

static void test_upd_check_due(void) {
	CHECK(upd_check_due(0, 1700000000));
	CHECK(!upd_check_due(1700000000, 1700000000 + 86399));
	CHECK(upd_check_due(1700000000, 1700000000 + 86400));
	CHECK(upd_check_due(1700000000, 1600000000)); /* the clock went back: never stuck until then */
}

void run_updlogic_tests(void) {
	RUN(test_upd_newer);
	RUN(test_upd_parse);
	RUN(test_upd_check_due);
}
