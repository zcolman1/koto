#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/core/zones.h"
#include "tests/unit/test.h"

static char root[64];

static void put(const char *rel, const char *content) {
	char p[200];
	snprintf(p, sizeof p, "%s/%s", root, rel);
	char *s = strrchr(p, '/');
	*s = 0;
	char cmd[300];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s'", p);
	CHECK(system(cmd) == 0);
	*s = '/';
	FILE *f = fopen(p, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(content, f);
	fclose(f);
}

/* The tree of the brief, in a temp dir; the caller removes it. With tabs, zone.tab and zone1970.tab
 * name the zones to list; Australia/ACT and Arctic/Longyearbyen are named in neither. */
static void make_tree(bool tabs) {
	strcpy(root, "/tmp/r1zonesXXXXXX");
	CHECK(mkdtemp(root) != NULL);
	put("Australia/Sydney", "TZif2....");
	put("Australia/Lord_Howe", "TZif2....");
	put("America/Argentina/Buenos_Aires", "TZif2....");
	put("Australia/README", "not a zone");
	put("posix/Australia/Sydney", "TZif2....");
	put("US/Pacific", "TZif2....");
	put("UTC", "TZif2....");
	put("Australia/ACT", "TZif2....");
	put("Arctic/Longyearbyen", "TZif2....");
	if (tabs) {
		put("zone.tab", "# comment\nAU\t-3352+15113\tAustralia/Sydney\tNew South Wales\nAR\t-3436-05827\tAmerica/Argentina/Buenos_Aires\tBuenos Aires\n");
		put("zone1970.tab", "# comment\nAU\t-3133+15905\tAustralia/Lord_Howe\tLord Howe Island\n");
	}
	char link[200];
	snprintf(link, sizeof link, "%s/Australia/Link", root);
	CHECK(symlink(root, link) == 0); /* a link to a directory */
}

static void drop_tree(void) {
	char cmd[100];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
	CHECK(system(cmd) == 0);
}

static void test_zones_regions(void) {
	make_tree(true);
	char r[16][16];
	size_t n = zones_regions(root, r, 16);
	CHECK(n == 3); /* no Arctic: its one file is in neither tab */
	CHECK(n == 3 && strcmp(r[0], "America") == 0 && strcmp(r[1], "Australia") == 0 && strcmp(r[2], "UTC") == 0);
	drop_tree();
}

static void test_zones_list(void) {
	make_tree(true);
	size_t n;
	char **v = zones_list(root, "Australia", &n);
	CHECK(v != NULL && n == 2);
	if (v && n == 2) CHECK(strcmp(v[0], "Australia/Lord_Howe") == 0 && strcmp(v[1], "Australia/Sydney") == 0);
	zones_free(v, n);
	v = zones_list(root, "America", &n);
	CHECK(v != NULL && n == 1);
	if (v && n == 1) CHECK(strcmp(v[0], "America/Argentina/Buenos_Aires") == 0);
	zones_free(v, n);
	v = zones_list(root, "Mars", &n);
	CHECK(v == NULL && n == 0);
	v = zones_list(root, "Arctic", &n);
	CHECK(v != NULL && n == 0); /* a TZif file named in neither tab */
	zones_free(v, n);
	drop_tree();
}

/* With neither tab file, every TZif file is listed and a region is a directory with one. */
static void test_zones_list_no_tabs(void) {
	make_tree(false);
	size_t n;
	char **v = zones_list(root, "Australia", &n);
	CHECK(v != NULL && n == 3);
	if (v && n == 3) CHECK(strcmp(v[0], "Australia/ACT") == 0 && strcmp(v[1], "Australia/Lord_Howe") == 0 && strcmp(v[2], "Australia/Sydney") == 0);
	zones_free(v, n);
	char r[16][16];
	n = zones_regions(root, r, 16);
	CHECK(n == 4 && strcmp(r[1], "Arctic") == 0);
	drop_tree();
}

static void test_zones_shown(void) {
	char b[64];
	zones_shown("Australia/Lord_Howe", b, sizeof b);
	CHECK(strcmp(b, "Lord Howe") == 0);
	zones_shown("America/Argentina/Buenos_Aires", b, sizeof b);
	CHECK(strcmp(b, "Argentina / Buenos Aires") == 0);
}

static void test_zones_valid(void) {
	make_tree(true);
	CHECK(zones_valid(root, "Australia/Sydney"));
	CHECK(zones_valid(root, "Australia/ACT")); /* unlisted, still valid */
	CHECK(!zones_valid(root, "../etc/passwd"));
	CHECK(!zones_valid(root, "/Australia/Sydney"));
	CHECK(!zones_valid(root, "Australia/README"));
	CHECK(!zones_valid(root, "Mars/Base"));
	CHECK(!zones_valid(root, ""));
	drop_tree();
}

static void test_zones_offset(void) {
	char p[1100];
	snprintf(p, sizeof p, "%s/Australia/Sydney", zones_root());
	if (access(p, R_OK) != 0) return; /* no zoneinfo on this host */
	const char *old = getenv("TZ");
	char *saved = old ? strdup(old) : NULL;
	setenv("TZ", "UTC0", 1);
	int off = 0;
	CHECK(zones_offset("Australia/Sydney", 1768435200, &off) && off == 660); /* 2026-01-15 00:00 UTC */
	CHECK(zones_offset("Australia/Sydney", 1784073600, &off) && off == 600); /* 2026-07-15 00:00 UTC */
	CHECK(strcmp(getenv("TZ"), "UTC0") == 0);
	if (saved) setenv("TZ", saved, 1);
	else unsetenv("TZ");
	free(saved);
	tzset();
}

void run_zones_tests(void) {
	RUN(test_zones_regions);
	RUN(test_zones_list);
	RUN(test_zones_list_no_tabs);
	RUN(test_zones_shown);
	RUN(test_zones_valid);
	RUN(test_zones_offset);
}
