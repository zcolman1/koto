#include "src/library/m3u.h"
#include "test.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Not the device's root, so the card prefixes below are not the root itself. */
#define ROOT "/media/card"

static size_t parse(const char *text, const char *dir, char ***paths) {
	return m3u_parse(text, strlen(text), dir, ROOT, paths);
}

/* Entry i is want (an absolute path), else says what it is. */
static bool entry_is(char **paths, size_t n, size_t i, const char *want) {
	if (i < n && strcmp(paths[i], want) == 0)
		return true;
	fprintf(stderr, "entry %zu: %s, want %s\n", i, i < n ? paths[i] : "(none)", want);
	return false;
}

static void test_m3u_basic(void) {
	char **p = NULL;
	size_t n = parse("#EXTM3U\n"
					 "#EXTINF:123,Artist - Title\n"
					 "A/01.flac\n"
					 "#EXTINF:-1,Other\n"
					 "./B//02.mp3\n"
					 "C/./sub/../03.m4a\n",
					 ROOT "/playlists", &p);
	CHECK(n == 3);
	CHECK(entry_is(p, n, 0, ROOT "/playlists/A/01.flac"));
	CHECK(entry_is(p, n, 1, ROOT "/playlists/B/02.mp3"));
	CHECK(entry_is(p, n, 2, ROOT "/playlists/C/03.m4a"));
	m3u_free(p, n);

	/* A playlist at the root; a trailing slash on the folder or the root changes nothing. */
	n = m3u_parse("x.flac\n", 7, ROOT "/", ROOT "/", &p);
	CHECK(n == 1 && entry_is(p, n, 0, ROOT "/x.flac"));
	m3u_free(p, n);

	/* The text ends at len: it need not be NUL-terminated. */
	const char buf[] = {'a', '.', 'f', 'l', 'a', 'c', '\n', 'b', '.', 'f'};
	n = m3u_parse(buf, 6, ROOT, ROOT, &p);
	CHECK(n == 1 && entry_is(p, n, 0, ROOT "/a.flac"));
	m3u_free(p, n);

	/* Empty. */
	p = (char **)1;
	CHECK(m3u_parse("", 0, ROOT, ROOT, &p) == 0 && p == NULL);
	CHECK(parse("#EXTM3U\r\n\r\n", ROOT, &p) == 0 && p == NULL);
}

static void test_m3u_windows(void) {
	char **p = NULL;
	size_t n = parse("C:\\Music\\A\\b.flac\r\n"
					 "d:/Music/x.flac\r\n"
					 "..\\A\\b.flac\r\n"
					 "\\Music\\c.flac\r\n"
					 "Z:\\..\\..\\escape.flac\r\n",
					 ROOT "/Music/X", &p);
	CHECK(n == 4);
	CHECK(entry_is(p, n, 0, ROOT "/Music/A/b.flac"));
	CHECK(entry_is(p, n, 1, ROOT "/Music/x.flac"));
	CHECK(entry_is(p, n, 2, ROOT "/Music/A/b.flac"));
	CHECK(entry_is(p, n, 3, ROOT "/Music/c.flac"));
	m3u_free(p, n);
}

static void test_m3u_prefixes(void) {
	char **p = NULL;
	size_t n = parse("/data/mnt/sd_0/x.flac\n"
					 "/mnt/sd_0/x.flac\n"
					 "/sdcard/x.flac\n"
					 ROOT "/x.flac\n"
					 "/sdcardx/y.flac\n" /* not the prefix: a path from the card's top */
					 "/sdcard/A/../../../x.flac\n"
					 "/sdcard\n",
					 ROOT "/playlists", &p);
	CHECK(n == 5);
	for (size_t i = 0; i < 4; i++)
		CHECK(entry_is(p, n, i, ROOT "/x.flac"));
	CHECK(entry_is(p, n, 4, ROOT "/sdcardx/y.flac"));
	m3u_free(p, n);
}

static void test_m3u_rejects(void) {
	char **p = NULL;
	size_t n = parse("http://example.com/a.mp3\n"
					 "https://example.com/b.flac\n"
					 "rtsp://host/c\n"
					 "file:///media/card/d.flac\n"
					 "../../etc/passwd\n"
					 "..\n"
					 "\n"
					 "   \t \n"
					 "#comment.flac\n"
					 "ok.flac\n"
					 "../up.flac\n",
					 ROOT "/playlists", &p);
	CHECK(n == 2);
	CHECK(entry_is(p, n, 0, ROOT "/playlists/ok.flac"));
	CHECK(entry_is(p, n, 1, ROOT "/up.flac"));
	m3u_free(p, n);

	/* A NUL inside a line: not a path. */
	const char nul[] = "a\0b.flac\nc.flac\n";
	n = m3u_parse(nul, sizeof nul - 1, ROOT, ROOT, &p);
	CHECK(n == 1 && entry_is(p, n, 0, ROOT "/c.flac"));
	m3u_free(p, n);

	/* A playlist outside the root: relative entries cannot be placed; card paths still can. */
	n = parse("a.flac\n/sdcard/b.flac\n", "/elsewhere", &p);
	CHECK(n == 1 && entry_is(p, n, 0, ROOT "/b.flac"));
	m3u_free(p, n);
}

static void test_m3u_bom_crlf(void) {
	char **p = NULL;
	size_t n = parse("\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:1,x\r\na.flac\r\n  b.flac  \r\nc.flac", ROOT, &p);
	CHECK(n == 3);
	CHECK(entry_is(p, n, 0, ROOT "/a.flac"));
	CHECK(entry_is(p, n, 1, ROOT "/b.flac"));
	CHECK(entry_is(p, n, 2, ROOT "/c.flac"));
	m3u_free(p, n);

	/* A BOM before an entry, and CR alone between lines. */
	n = parse("\xEF\xBB\xBF" "a.flac\rb.flac\r", ROOT, &p);
	CHECK(n == 2);
	CHECK(entry_is(p, n, 0, ROOT "/a.flac"));
	CHECK(entry_is(p, n, 1, ROOT "/b.flac"));
	m3u_free(p, n);
}

static void test_m3u_cp1252(void) {
	char **p = NULL;
	size_t n = parse("Caf\xE9/\x80uro \x93q\x94.mp3\n" /* cp1252 */
					 "\xC3\x89t\xC3\xA9/x.flac\n"	   /* UTF-8, as it is */
					 "e\xCC\x81.flac\n"				   /* decomposed UTF-8: not composed */
					 "bad\x81.flac\n",				   /* undefined in cp1252 */
					 ROOT, &p);
	CHECK(n == 4);
	CHECK(entry_is(p, n, 0, ROOT "/Caf\xC3\xA9/\xE2\x82\xAC" "uro \xE2\x80\x9Cq\xE2\x80\x9D.mp3"));
	CHECK(entry_is(p, n, 1, ROOT "/\xC3\x89t\xC3\xA9/x.flac"));
	CHECK(entry_is(p, n, 2, ROOT "/e\xCC\x81.flac"));
	CHECK(entry_is(p, n, 3, ROOT "/bad\xEF\xBF\xBD.flac"));
	m3u_free(p, n);
}

/* 10000 entries are read, and no more; a line no path can be (4096 bytes or more) is skipped. */
static void test_m3u_10000(void) {
	size_t cap = 10002 * 24 + 5000 + 16, len = 0;
	char *text = malloc(cap);
	CHECK(text != NULL);
	if (!text)
		return;
	len += (size_t)snprintf(text, cap, "#EXTM3U\n");
	for (int i = 0; i < 10002; i++) {
		if (i == 2) {
			memset(text + len, 'x', 5000);
			len += 5000;
			text[len++] = '\n';
		}
		len += (size_t)snprintf(text + len, cap - len, "Music/%05d.flac\r\n", i);
	}
	char **p = NULL;
	size_t n = m3u_parse(text, len, ROOT, ROOT, &p);
	CHECK(n == 10000);
	CHECK(entry_is(p, n, 0, ROOT "/Music/00000.flac"));
	CHECK(entry_is(p, n, 2, ROOT "/Music/00002.flac"));
	CHECK(entry_is(p, n, 4321, ROOT "/Music/04321.flac"));
	CHECK(entry_is(p, n, 9999, ROOT "/Music/09999.flac"));
	m3u_free(p, n);
	bool more = false;
	n = m3u_parse_max(text, len, ROOT, ROOT, 3, &more, &p);
	CHECK(n == 3 && more && entry_is(p, n, 2, ROOT "/Music/00002.flac"));
	m3u_free(p, n);
	n = m3u_parse_max(text, len, ROOT, ROOT, 10002, &more, &p);
	CHECK(n == 10002 && !more);
	m3u_free(p, n);
	/* how many the file lists, past the cap */
	size_t listed = 0;
	n = m3u_parse_listed(text, len, ROOT, ROOT, &listed, &p);
	CHECK(n == 10000 && listed == 10002 && entry_is(p, n, 9999, ROOT "/Music/09999.flac"));
	m3u_free(p, n);
	n = m3u_parse_listed("a.flac\n#x\nb.flac\n", 16, ROOT, ROOT, &listed, &p);
	CHECK(n == 2 && listed == 2);
	m3u_free(p, n);
	free(text);
}

static void test_write_round_trip(void) {
	const m3u_entry_t e[] = {
		{"/r/Music/A/01 \xC3\xA9.m4a", "215,A - One"},
		{"/r/Playlists/x.flac", "-1,x.flac"},
		{"/r/Other/deep/b.mp3", "60,B - Deep"},
	};
	size_t len = 0;
	char *text = m3u_write(e, 3, "/r/Playlists", "/r", &len);
	CHECK(text != NULL);
	if (!text)
		return;
	CHECK(len == strlen(text));
	CHECK(strncmp(text, "#EXTM3U\n#EXTINF:215,A - One\n../Music/A/01 \xC3\xA9.m4a\n", 48) == 0);
	CHECK(strstr(text, "\nx.flac\n") != NULL);
	char **p = NULL;
	size_t n = m3u_parse(text, len, "/r/Playlists", "/r", &p);
	CHECK(n == 3);
	for (size_t i = 0; i < 3; i++)
		CHECK(entry_is(p, n, i, e[i].path));
	m3u_free(p, n);
	free(text);
}

static void test_write_no_extinf(void) {
	const m3u_entry_t e[] = {{"/r/a.mp3", NULL}, {"/r/b.mp3", "1,B"}};
	size_t len = 0;
	char *text = m3u_write(e, 2, "/r", "/r", &len);
	CHECK(text != NULL);
	if (!text)
		return;
	CHECK(strcmp(text, "#EXTM3U\na.mp3\n#EXTINF:1,B\nb.mp3\n") == 0);
	free(text);
}

static void test_write_dir_deeper_than_entry(void) {
	const m3u_entry_t e[] = {{"/r/x.mp3", NULL}, {"/r/a/bb/y.mp3", NULL}, {"/r/ab/z.mp3", NULL}};
	size_t len = 0;
	char *text = m3u_write(e, 3, "/r/a/b/c", "/r", &len);
	CHECK(text != NULL);
	if (!text)
		return;
	/* whole folders only: "/r/ab" shares nothing but the root with "/r/a/b/c", "/r/a/bb" only "/r/a" */
	CHECK(strcmp(text, "#EXTM3U\n../../../x.mp3\n../../bb/y.mp3\n../../../ab/z.mp3\n") == 0);
	free(text);
}

static void test_write_windows_source_round_trip(void) {
	const char src[] = "C:\\Music\\A\\01.mp3\r\n..\\Other\\b.mp3\r\n";
	char **a = NULL, **b = NULL;
	size_t na = m3u_parse(src, sizeof src - 1, "/r/Lists", "/r", &a);
	CHECK(na == 2);
	if (na != 2) {
		m3u_free(a, na);
		return;
	}
	m3u_entry_t e[2] = {{a[0], NULL}, {a[1], NULL}};
	size_t len = 0;
	char *text = m3u_write(e, 2, "/r/Lists", "/r", &len);
	CHECK(text != NULL);
	if (text) {
		size_t nb = m3u_parse(text, len, "/r/Lists", "/r", &b);
		CHECK(nb == 2);
		CHECK(entry_is(b, nb, 0, "/r/Music/A/01.mp3"));
		CHECK(entry_is(b, nb, 1, "/r/Other/b.mp3"));
		m3u_free(b, nb);
		free(text);
	}
	m3u_free(a, na);
}

void run_m3u_tests(void) {
	RUN(test_m3u_basic);
	RUN(test_m3u_windows);
	RUN(test_m3u_prefixes);
	RUN(test_m3u_rejects);
	RUN(test_m3u_bom_crlf);
	RUN(test_m3u_cp1252);
	RUN(test_m3u_10000);
	RUN(test_write_round_trip);
	RUN(test_write_no_extinf);
	RUN(test_write_dir_deeper_than_entry);
	RUN(test_write_windows_source_round_trip);
}
