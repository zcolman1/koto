#include "src/library/plfile.h"
#include "test.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
	char root[64];
} env_t;

static void env_init(env_t *e) {
	strcpy(e->root, "/tmp/r1plfXXXXXX");
	CHECK(mkdtemp(e->root) != NULL);
}

static void env_free(env_t *e) {
	char cmd[256];
	snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s'; rm -rf '%s'", e->root, e->root);
	CHECK(system(cmd) == 0);
}

static char *read_all(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	char *buf = calloc(1, 1 << 16);
	size_t n = buf ? fread(buf, 1, (1 << 16) - 1, f) : 0;
	if (buf)
		buf[n] = '\0';
	fclose(f);
	return buf;
}

static bool exists(const char *path) {
	struct stat st;
	return lstat(path, &st) == 0;
}

static void test_plfile_names(void) {
	CHECK(plname_check("Run / Walk") == PL_BAD_NAME);
	CHECK(plname_check("  ") == PL_BAD_NAME);
	CHECK(plname_check("") == PL_BAD_NAME);
	CHECK(plname_check(NULL) == PL_BAD_NAME);
	CHECK(plname_check("a\nb") == PL_BAD_NAME);
	CHECK(plname_check("what?") == PL_BAD_NAME);
	CHECK(plname_check("\xff\xfe") == PL_BAD_NAME); /* not UTF-8 */
	CHECK(plname_check("\xc2\x85x") == PL_BAD_NAME); /* a C1 control */
	CHECK(plname_check("\xc3\x89t\xc3\xa9 2026") == PL_OK);
	CHECK(plname_check("  Run  ") == PL_OK);
	char hundred[102];
	memset(hundred, 'a', 100);
	hundred[100] = '\0';
	CHECK(plname_check(hundred) == PL_OK);
	hundred[100] = 'a';
	hundred[101] = '\0';
	CHECK(plname_check(hundred) == PL_BAD_NAME);
	CHECK(!plname_char_ok('?') && !plname_char_ok(0x1F) && !plname_char_ok(0x7F) && !plname_char_ok(0x85));
	CHECK(!plname_char_ok('/') && !plname_char_ok('\\') && !plname_char_ok('|') && !plname_char_ok('"'));
	CHECK(plname_char_ok(0xE9) && plname_char_ok('a') && plname_char_ok(' ') && plname_char_ok(0x4E2D));
}

static void test_plfile_create_rename_delete(void) {
	env_t e;
	env_init(&e);
	char path[200], want[200], other[200];
	CHECK(plfile_create(e.root, "Run", path, sizeof path) == PL_OK);
	snprintf(want, sizeof want, "%s/Playlists/Run.m3u8", e.root);
	CHECK(strcmp(path, want) == 0);
	char *text = read_all(path);
	CHECK(text && strcmp(text, "#EXTM3U\n") == 0);
	free(text);
	CHECK(plfile_create(e.root, "run", other, sizeof other) == PL_EXISTS);
	CHECK(plfile_create(e.root, " RUN ", other, sizeof other) == PL_EXISTS);
	CHECK(plfile_create(e.root, "a/b", other, sizeof other) == PL_BAD_NAME);
	CHECK(plfile_create(e.root, "Tiny", other, 10) == PL_IO);
	CHECK(exists(want));
	char tmp[210];
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	CHECK(!exists(tmp));

	/* An existing playlist is never touched by a create or a rename that collides with it. */
	plfile_t held;
	char dup[80];
	CHECK(plfile_load(path, e.root, &held) == PL_OK);
	char entry[100];
	snprintf(entry, sizeof entry, "%s/x.flac", e.root);
	const char *one[] = {entry};
	CHECK(plfile_add(&held, one, 1, NULL, NULL) == 1 && plfile_save(&held, e.root, NULL, NULL) == PL_OK);
	plfile_free(&held);
	char *before = read_all(path);
	CHECK(plfile_create(e.root, "Run", dup, sizeof dup) == PL_EXISTS);
	char *after = read_all(path);
	CHECK(before && after && strcmp(before, after) == 0 && strstr(after, "x.flac"));
	free(before);
	free(after);

	/* A .m3u of the same name collides too. */
	snprintf(other, sizeof other, "%s/Playlists/Walk.m3u", e.root);
	FILE *f = fopen(other, "w");
	CHECK(f != NULL);
	if (f)
		fclose(f);
	char out[200];
	CHECK(plfile_create(e.root, "walk", out, sizeof out) == PL_EXISTS);

	/* rename */
	CHECK(plfile_rename(path, "walk", out, sizeof out) == PL_EXISTS);
	CHECK(plfile_rename(path, "bad|name", out, sizeof out) == PL_BAD_NAME);
	CHECK(exists(path));
	CHECK(plfile_rename(path, "Jog", out, sizeof out) == PL_OK);
	snprintf(want, sizeof want, "%s/Playlists/Jog.m3u8", e.root);
	CHECK(strcmp(out, want) == 0 && exists(want) && !exists(path));
	CHECK(plfile_rename(want, "JOG", out, sizeof out) == PL_OK); /* only the case differs */
	snprintf(want, sizeof want, "%s/Playlists/JOG.m3u8", e.root);
	CHECK(strcmp(out, want) == 0 && exists(want));
	CHECK(plfile_rename(other, "Stroll", out, sizeof out) == PL_OK); /* keeps .m3u */
	snprintf(want, sizeof want, "%s/Playlists/Stroll.m3u", e.root);
	CHECK(strcmp(out, want) == 0 && exists(want) && !exists(other));

	/* delete */
	CHECK(plfile_delete(want) == PL_OK && !exists(want));
	CHECK(plfile_delete(want) == PL_IO);
	env_free(&e);
}

static void test_plfile_edit(void) {
	env_t e;
	env_init(&e);
	char path[200];
	CHECK(plfile_create(e.root, "Edit", path, sizeof path) == PL_OK);
	plfile_t p;
	CHECK(plfile_load(path, e.root, &p) == PL_OK && p.n == 0);
	char a[100], b[100], c[100];
	snprintf(a, sizeof a, "%s/A/1.flac", e.root);
	snprintf(b, sizeof b, "%s/A/2.flac", e.root);
	snprintf(c, sizeof c, "%s/B/3.flac", e.root);
	const char *three[] = {a, b, c};
	size_t skipped = 9;
	pl_err_t err = PL_IO;
	CHECK(plfile_add(&p, three, 3, &skipped, &err) == 3 && skipped == 0 && err == PL_OK && p.n == 3);
	CHECK(plfile_add(&p, three, 3, &skipped, &err) == 0 && skipped == 3 && err == PL_OK && p.n == 3);
	const char *twice[] = {b, b};
	CHECK(plfile_add(&p, twice, 2, &skipped, NULL) == 0 && skipped == 2);

	/* remove_at and move keep the others' order */
	CHECK(!plfile_remove_at(&p, 3) && !plfile_move(&p, 0, 3) && !plfile_move(&p, 3, 0) && p.n == 3);
	CHECK(plfile_move(&p, 0, 2)); /* b c a */
	CHECK(strcmp(p.entries[0], b) == 0 && strcmp(p.entries[1], c) == 0 && strcmp(p.entries[2], a) == 0);
	CHECK(plfile_move(&p, 2, 0)); /* a b c */
	CHECK(strcmp(p.entries[0], a) == 0 && strcmp(p.entries[1], b) == 0 && strcmp(p.entries[2], c) == 0);
	CHECK(plfile_move(&p, 1, 1) && strcmp(p.entries[1], b) == 0);
	CHECK(plfile_remove_at(&p, 1)); /* a c */
	CHECK(p.n == 2 && strcmp(p.entries[0], a) == 0 && strcmp(p.entries[1], c) == 0);
	plfile_free(&p);

	/* The cap */
	CHECK(plfile_load(path, e.root, &p) == PL_OK);
	char (*many)[40] = malloc(PL_MAX_ENTRIES * sizeof *many);
	const char **ptrs = malloc((PL_MAX_ENTRIES + 1) * sizeof *ptrs);
	CHECK(many && ptrs);
	if (many && ptrs) {
		for (size_t i = 0; i < PL_MAX_ENTRIES; i++) {
			snprintf(many[i], sizeof many[i], "/tmp/r1plf/%05zu.flac", i);
			ptrs[i] = many[i];
		}
		ptrs[PL_MAX_ENTRIES] = "/tmp/r1plf/extra.flac";
		CHECK(plfile_add(&p, ptrs, PL_MAX_ENTRIES + 1, &skipped, &err) == 0 && err == PL_FULL && p.n == 0);
		CHECK(plfile_add(&p, ptrs, PL_MAX_ENTRIES, &skipped, &err) == PL_MAX_ENTRIES && err == PL_OK);
		CHECK(plfile_add(&p, &ptrs[PL_MAX_ENTRIES], 1, &skipped, &err) == 0 && err == PL_FULL && p.n == PL_MAX_ENTRIES);
	}
	free(many);
	free(ptrs);
	plfile_free(&p);
	env_free(&e);
}

static bool fake_info(void *ud, const char *abs, char *out, size_t cap) {
	(void)ud;
	if (!strstr(abs, "known"))
		return false;
	snprintf(out, cap, "7,Art\nist - Ti\rtle");
	return true;
}

static void test_plfile_save(void) {
	env_t e;
	env_init(&e);
	char path[200], tmp[210];
	CHECK(plfile_create(e.root, "Save", path, sizeof path) == PL_OK);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	plfile_t p;
	CHECK(plfile_load(path, e.root, &p) == PL_OK);
	char a[100], b[100];
	snprintf(a, sizeof a, "%s/Music/known.flac", e.root);
	snprintf(b, sizeof b, "%s/Music/Odd Name.flac", e.root);
	const char *two[] = {a, b};
	CHECK(plfile_add(&p, two, 2, NULL, NULL) == 2);

	/* Without a source of tags: -1 and the file name. */
	CHECK(plfile_save(&p, e.root, NULL, NULL) == PL_OK);
	char *text = read_all(path);
	CHECK(text && strstr(text, "#EXTINF:-1,Odd Name.flac\n../Music/Odd Name.flac\n"));
	CHECK(text && strstr(text, "#EXTINF:-1,known.flac\n"));
	free(text);
	CHECK(!exists(tmp));

	/* With one; the lines it returns cannot be split. */
	CHECK(plfile_save(&p, e.root, fake_info, NULL) == PL_OK);
	text = read_all(path);
	CHECK(text && strstr(text, "#EXTINF:7,Art ist - Ti tle\n../Music/known.flac\n"));
	CHECK(text && strstr(text, "#EXTINF:-1,Odd Name.flac\n"));
	free(text);

	plfile_t q;
	CHECK(plfile_load(path, e.root, &q) == PL_OK && q.n == 2);
	CHECK(q.n == 2 && strcmp(q.entries[0], a) == 0 && strcmp(q.entries[1], b) == 0);
	CHECK(strcmp(q.dir + strlen(e.root), "/Playlists") == 0 && !q.truncated);
	plfile_free(&q);
	/* Its first entry alone: a playlist read in part is never saved over (its tail would go). */
	CHECK(plfile_load_head(path, e.root, 1, &q) == PL_OK && q.n == 1 && q.truncated && strcmp(q.entries[0], a) == 0);
	CHECK(plfile_save(&q, e.root, NULL, NULL) == PL_FULL);
	plfile_free(&q);

	/* A folder that cannot be written: the playlist stays as it was. */
	if (geteuid() != 0) {
		char *before = read_all(path);
		char dir[200];
		snprintf(dir, sizeof dir, "%s/Playlists", e.root);
		CHECK(plfile_remove_at(&p, 0));
		CHECK(chmod(dir, 0555) == 0);
		CHECK(plfile_save(&p, e.root, NULL, NULL) == PL_IO);
		chmod(dir, 0755);
		char *after = read_all(path);
		CHECK(before && after && strcmp(before, after) == 0);
		CHECK(!exists(tmp));
		free(before);
		free(after);
	}
	plfile_free(&p);
	CHECK(plfile_load("/nonexistent/x.m3u8", e.root, &p) == PL_IO && p.n == 0);
	plfile_free(&p);
	env_free(&e);
}

static void put(const char *path, const char *text, size_t len) {
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f) {
		CHECK(fwrite(text, 1, len, f) == len);
		fclose(f);
	}
}

/* The first entry's file name ("" when none), as plfile_load reads path. */
static const char *first_name(const char *path, const char *root, char *out, size_t cap) {
	plfile_t p;
	out[0] = '\0';
	if (plfile_load(path, root, &p) == PL_OK && p.n) {
		const char *slash = strrchr(p.entries[0], '/');
		snprintf(out, cap, "%s", slash ? slash + 1 : p.entries[0]);
	}
	plfile_free(&p);
	return out;
}

/* A save keeps the old file as a backup until the new one is in; whatever a power cut left, a load finds the old
 * playlist or the new one, and no backup or .tmp stays. */
static void test_plfile_save_cut_short(void) {
	env_t e;
	env_init(&e);
	char path[200], tmp[220], bak[220], name[64];
	CHECK(plfile_create(e.root, "Cut", path, sizeof path) == PL_OK);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	snprintf(bak, sizeof bak, "%s" PL_BACKUP_SUFFIX, path);
	const char *old_text = "#EXTM3U\nold.flac\n", *new_text = "#EXTM3U\nnew.flac\n";

	/* Cut after the old file became the backup: the old one is back. */
	put(bak, old_text, strlen(old_text));
	CHECK(unlink(path) == 0);
	put(tmp, new_text, strlen(new_text));
	CHECK(strcmp(first_name(path, e.root, name, sizeof name), "old.flac") == 0);
	CHECK(exists(path) && !exists(bak) && !exists(tmp));

	/* Cut after the new one was renamed in: the new one, the backup gone. */
	put(path, new_text, strlen(new_text));
	put(bak, old_text, strlen(old_text));
	CHECK(strcmp(first_name(path, e.root, name, sizeof name), "new.flac") == 0);
	CHECK(!exists(bak));

	/* Cut while the .tmp was written: the file as it was. */
	put(path, old_text, strlen(old_text));
	put(tmp, "#EXTM3U\nhal", 11);
	CHECK(strcmp(first_name(path, e.root, name, sizeof name), "old.flac") == 0);
	CHECK(!exists(tmp));

	/* A save over a backup an earlier cut left: the backup is the playlist again, saved over as asked. */
	plfile_t p;
	CHECK(plfile_load(path, e.root, &p) == PL_OK && p.n == 1);
	CHECK(rename(path, bak) == 0);
	char extra[200];
	snprintf(extra, sizeof extra, "%s/Playlists/two.flac", e.root);
	const char *one[] = {extra};
	CHECK(plfile_add(&p, one, 1, NULL, NULL) == 1);
	CHECK(plfile_save(&p, e.root, NULL, NULL) == PL_OK);
	plfile_free(&p);
	CHECK(exists(path) && !exists(bak) && !exists(tmp));
	CHECK(plfile_load(path, e.root, &p) == PL_OK && p.n == 2);
	plfile_free(&p);

	/* Nothing to recover; a delete takes a backup with it (no scan brings the playlist back). */
	CHECK(plfile_recover(path) && !plfile_recover(tmp) && !plfile_recover(NULL));
	put(bak, old_text, strlen(old_text));
	CHECK(plfile_delete(path) == PL_OK && !exists(path) && !exists(bak));
	CHECK(!plfile_recover(path));
	env_free(&e);
}

/* A playlist with lines that cannot be read (a NUL, broken UTF-16), or whose lines give no entry, is not
 * saved over: one "Add to playlist" would replace it with one track. */
static void test_plfile_unreadable_not_saved(void) {
	env_t e;
	env_init(&e);
	char dir[100], path[200], add[200];
	snprintf(dir, sizeof dir, "%s/Playlists", e.root);
	CHECK(mkdir(dir, 0755) == 0);
	snprintf(path, sizeof path, "%s/Old.m3u", dir);
	snprintf(add, sizeof add, "%s/Music/new.flac", e.root);
	const char *one[] = {add};
	static const char nul[] = "#EXTM3U\nok.mp3\nbad\0line.mp3\n";
	static const char no_mark[] = "#\0E\0X\0T\0M\0\x33\0U\0\r\0\n\0a\0.\0m\0p\0\x33\0\r\0\n\0";
	struct {
		const char *text;
		size_t len;
		bool unreadable;
	} cases[] = {
		{no_mark, sizeof no_mark - 1, true}, /* UTF-16 without its byte order mark */
		{"\xff\xfe" "a\0\n\0b\0\n\0c", 11, true}, /* an odd last byte */
		{"\xfe\xff\0a\0\n\xd8\x3c\0b", 10, true}, /* a high surrogate alone */
		{"\xfe\xff\0a\0\n\xdf\xb5\0b", 10, true}, /* a low one */
		{"\xff\xfe" "a\0\n\0\x3c\xd8", 8, true}, /* a high one at the very end */
		{"\xff\xfe" "a\0\n\0\0\0b\0", 10, true}, /* a NUL */
		{"\xff\xfe\0\0a\0\0\0", 8, true}, /* UTF-32 */
		{"\xff\xfe", 2, false}, /* the mark alone: empty */
		{"#EXTM3U\nhttp://radio.example/a\nhttps://radio.example/b\n", 0, true},
		{"#EXTM3U\n../../../outside.mp3\n", 0, true},
		{nul, sizeof nul - 1, true},
		{"\xEF\xBB\xBF#EXTM3U\n#EXTINF:1,x\n\n", 0, false}, /* empty, with a BOM */
		{"#EXTM3U\nhttp://radio.example/a\nok.mp3\n", 0, false}, /* a URL among entries goes (spec) */
		{"", 0, false},
	};
	for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
		size_t len = cases[i].len ? cases[i].len : strlen(cases[i].text);
		put(path, cases[i].text, len);
		plfile_t p;
		CHECK(plfile_load(path, e.root, &p) == PL_OK);
		CHECK(p.unreadable == cases[i].unreadable);
		CHECK(plfile_add(&p, one, 1, NULL, NULL) == 1);
		CHECK(plfile_save(&p, e.root, NULL, NULL) == (cases[i].unreadable ? PL_UNREADABLE : PL_OK));
		plfile_free(&p);
		if (cases[i].unreadable) {
			FILE *f = fopen(path, "rb");
			char got[128];
			size_t n = f ? fread(got, 1, sizeof got, f) : 0;
			if (f)
				fclose(f);
			CHECK(n == len && memcmp(got, cases[i].text, len) == 0);
		}
	}
	env_free(&e);
}

/* "<root>/Old/..." is now "<root>/#New/..."; "Music/a.mp3" is "Rock/\xc3\xa9.mp3". */
static bool moved_for_test(void *ud, const char *abs, char **now) {
	const char *root = ud, *rel = abs + strlen(root) + 1, *to = NULL;
	if (strcmp(rel, "Old/x.mp3") == 0) to = "#New/x.mp3";
	if (strcmp(rel, "Music/a.mp3") == 0) to = "Rock/\xc3\xa9.mp3";
	if (!to) return true;
	if (!(*now = malloc(strlen(root) + strlen(to) + 2))) return false;
	sprintf(*now, "%s/%s", root, to);
	return true;
}

/* Only the moved files' lines change, each in its own form; all else stays byte for byte. */
static void follow_case(const env_t *e, const char *name, const char *before, const char *after, size_t want) {
	char path[200];
	snprintf(path, sizeof path, "%s/%s", e->root, name);
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (!f) return;
	fputs(before, f);
	fclose(f);
	size_t changed = 99;
	CHECK(plfile_follow(path, e->root, moved_for_test, (void *)e->root, &changed) == PL_OK);
	CHECK(changed == want);
	char *text = read_all(path);
	CHECK(text && strcmp(text, after) == 0);
	if (text && strcmp(text, after) != 0) fprintf(stderr, "got: %s\n", text);
	free(text);
}

static bool moved_to_ud(void *ud, const char *abs, char **now) {
	(void)abs;
	return (*now = strdup(ud)) != NULL;
}

static bool cannot_tell(void *ud, const char *abs, char **now) {
	if (strstr(abs, "b.mp3")) return false;
	return moved_for_test(ud, abs, now);
}

extern unsigned test_alloc_fail_at;

static void test_plfile_follow(void) {
	env_t e;
	env_init(&e);
	char dir[200];
	snprintf(dir, sizeof dir, "%s/Playlists", e.root);
	CHECK(mkdir(dir, 0755) == 0);
	follow_case(&e, "Playlists/mixed.m3u8",
				"\xEF\xBB\xBF#EXTM3U\r\n#PLAYLIST:Mine\r\n#EXTINF:12,A - B\r\n../Music/a.mp3\r\nhttp://x.y/z\r\n"
				"../../outside.mp3\r\n\r\n  ../Music/a.mp3 \r\n../Music/b.mp3",
				"\xEF\xBB\xBF#EXTM3U\r\n#PLAYLIST:Mine\r\n#EXTINF:12,A - B\r\n../Rock/\xc3\xa9.mp3\r\nhttp://x.y/z\r\n"
				"../../outside.mp3\r\n\r\n  ../Rock/\xc3\xa9.mp3 \r\n../Music/b.mp3", 2);
	follow_case(&e, "Playlists/forms.m3u",
				"D:\\Music\\a.mp3\n/Music/a.mp3\n/sdcard/Music/a.mp3\n..\\Music\\a.mp3\n../Old/../Music/a.mp3\nD:\\Old\\x.mp3\n",
				"D:\\Rock\\\xc3\xa9.mp3\n/Rock/\xc3\xa9.mp3\n/sdcard/Rock/\xc3\xa9.mp3\n..\\Rock\\\xc3\xa9.mp3\n../Rock/\xc3\xa9.mp3\nD:\\#New\\x.mp3\n",
				6);
	/* A folder whose name would make the line a comment. A line that is not UTF-8 stays as it is. */
	follow_case(&e, "root.m3u", "Old/x.mp3\nMusic/\xe9.mp3", "./#New/x.mp3\nMusic/\xe9.mp3", 1);
	/* An entry that listed the new place already goes, with its #EXTINF line but no other comment. */
	follow_case(&e, "no.m3u", "#EXTM3U\r\n#EXTINF:1,no\r\n#mine\r\nRock/\xc3\xa9.mp3\r\n#EXTINF:1,a\r\nMusic/a.mp3\r\n",
				"#EXTM3U\r\n#mine\r\n#EXTINF:1,a\r\nRock/\xc3\xa9.mp3\r\n", 1);
	follow_case(&e, "no2.m3u", "# mine\nMusic/a.mp3\n#EXTINF:1,b\nMusic/b.mp3\nRock/\xc3\xa9.mp3\nMusic/a.mp3\n#EXTINF:1,no\n/Rock/\xc3\xa9.mp3",
				"# mine\nRock/\xc3\xa9.mp3\n#EXTINF:1,b\nMusic/b.mp3\nRock/\xc3\xa9.mp3\n", 2);
	follow_case(&e, "no3.m3u", "Rock/\xc3\xa9.mp3\nRock/\xc3\xa9.mp3\n", "Rock/\xc3\xa9.mp3\nRock/\xc3\xa9.mp3\n", 0);
	follow_case(&e, "none.m3u", "Music/b.mp3\n", "Music/b.mp3\n", 0);
	follow_case(&e, "empty.m3u", "", "", 0);

	/* UTF-16: refused. */
	char path[200];
	snprintf(path, sizeof path, "%s/u16.m3u", e.root);
	FILE *f = fopen(path, "wb");
	CHECK(f && fwrite("a\0b\0\n\0", 1, 6, f) == 6);
	if (f) fclose(f);
	CHECK(plfile_follow(path, e.root, moved_for_test, e.root, NULL) == PL_UNREADABLE);
	snprintf(path, sizeof path, "%s/missing.m3u", e.root);
	CHECK(plfile_follow(path, e.root, moved_for_test, e.root, NULL) == PL_IO);

	/* One that would grow past what can be read again, or whose write is refused, stays as it was. */
	snprintf(path, sizeof path, "%s/big.m3u", e.root);
	f = fopen(path, "wb");
	CHECK(f != NULL);
	for (int i = 0; f && i < 60000; i++) fputs("Music/a.mp3\n", f);
	if (f) fclose(f);
	char longer[400];
	snprintf(longer, sizeof longer, "%s/%0200d.mp3", e.root, 1);
	size_t changed = 99;
	CHECK(plfile_follow(path, e.root, moved_to_ud, longer, &changed) == PL_FULL && changed == 0);
	/* Nor is one too long to be read tried again. */
	f = fopen(path, "ab");
	CHECK(f && fseek(f, 0, SEEK_END) == 0);
	for (int i = 0; f && i < 800000; i++) fputs("Music/b.mp3\n", f);
	if (f) fclose(f);
	CHECK(plfile_follow(path, e.root, moved_for_test, e.root, &changed) == PL_FULL && changed == 0);

	/* Memory runs out at each point in turn, or a file cannot be told: all or nothing. */
	static const char before[] = "Music/a.mp3\nMusic/b.mp3\nOld/x.mp3\nRock/\xc3\xa9.mp3\n",
					  after[] = "Rock/\xc3\xa9.mp3\nMusic/b.mp3\n./#New/x.mp3\n";
	follow_case(&e, "oom.m3u", before, after, 2);
	snprintf(path, sizeof path, "%s/oom.m3u", e.root);
	unsigned at = 0;
	pl_err_t rc = PL_IO;
	while (rc != PL_OK && at < 1000) {
		f = fopen(path, "wb");
		CHECK(f && fputs(before, f) >= 0);
		if (f) fclose(f);
		test_alloc_fail_at = ++at;
		rc = plfile_follow(path, e.root, moved_for_test, e.root, &changed);
		bool ran_out = test_alloc_fail_at == 0;
		test_alloc_fail_at = 0;
		char *text = read_all(path);
		/* ("./" before a path is left when there is no memory to see that it can go) */
		CHECK(text && strcmp(text + (rc == PL_OK && strncmp(text, "./Rock", 6) == 0 ? 2 : 0), rc == PL_OK ? after : before) == 0);
		CHECK(changed == (rc == PL_OK ? 2 : 0));
		free(text);
		if (rc == PL_OK && ran_out) rc = PL_IO; /* one it could do without */
	}
	CHECK(at > 10 && at < 1000);
	f = fopen(path, "wb");
	CHECK(f && fputs(before, f) >= 0);
	if (f) fclose(f);
	CHECK(plfile_follow(path, e.root, cannot_tell, e.root, &changed) == PL_IO && changed == 0);
	char *text = read_all(path);
	CHECK(text && strcmp(text, before) == 0);
	free(text);
	env_free(&e);
}

/* text (valid UTF-8) as UTF-16 after its byte order mark; its length. */
static size_t to_utf16(const char *text, bool le, char *out) {
	size_t n = 0;
	uint32_t units[2] = {0xFEFF, 0};
	int k = 1;
	for (const unsigned char *p = (const unsigned char *)text;;) {
		for (int i = 0; i < k; i++) {
			out[n++] = (char)(le ? units[i] & 0xFF : units[i] >> 8);
			out[n++] = (char)(le ? units[i] >> 8 : units[i] & 0xFF);
		}
		if (!*p)
			return n;
		int extra = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : 0;
		uint32_t cp = extra ? *p & (0x3Fu >> extra) : *p;
		for (p++; extra > 0; extra--)
			cp = cp << 6 | (*p++ & 0x3F);
		k = cp >= 0x10000 ? 2 : 1;
		units[0] = cp >= 0x10000 ? 0xD800 + ((cp - 0x10000) >> 10) : cp;
		units[1] = 0xDC00 + ((cp - 0x10000) & 0x3FF);
	}
}

/* A UTF-16 playlist of either order is read, edited and saved as UTF-8 with its byte order mark, which the next save
 * keeps. Names stay as they are spelt: a decomposed e-acute is not composed (it would be another file). */
static void test_plfile_utf16(void) {
#define NFD "Cafe\xCC\x81.mp3"
#define CJK "\xE4\xB8\x8A\xE0\xA8\x8D.flac" /* U+4E0A, U+0A0D: bytes of line ends inside a character */
#define PAIR "\xF0\x9F\x8E\xB5 \xF4\x8F\xBF\xBF.mp3"
	env_t e;
	env_init(&e);
	char path[200], paths[4][200], u16[512];
	snprintf(path, sizeof path, "%s/W.m3u", e.root);
	snprintf(paths[0], sizeof paths[0], "%s/A/" NFD, e.root);
	snprintf(paths[1], sizeof paths[1], "%s/" CJK, e.root);
	snprintf(paths[2], sizeof paths[2], "%s/" PAIR, e.root);
	snprintf(paths[3], sizeof paths[3], "%s/new.mp3", e.root);
	const char *add = paths[3];
	for (int le = 0; le < 2; le++) {
		size_t len = to_utf16("#EXTM3U\r\n#EXTINF:1,x\r\nA\\" NFD "\r\n" CJK "\r\n\r\n" PAIR, le, u16);
		put(path, u16, len);
		plfile_t p;
		CHECK(plfile_load(path, e.root, &p) == PL_OK);
		CHECK(!p.unreadable && !p.truncated && p.n == 3);
		for (size_t i = 0; i < p.n && i < 3; i++)
			CHECK(strcmp(p.entries[i], paths[i]) == 0);
		CHECK(plfile_add(&p, &add, 1, NULL, NULL) == 1);
		CHECK(plfile_remove_at(&p, 1));
		CHECK(plfile_save(&p, e.root, NULL, NULL) == PL_OK);
		plfile_free(&p);
		static const char want[] = "\xEF\xBB\xBF#EXTM3U\n#EXTINF:-1," NFD "\nA/" NFD "\n#EXTINF:-1," PAIR "\n" PAIR
								   "\n#EXTINF:-1,new.mp3\nnew.mp3\n";
		char *text = read_all(path);
		CHECK(text && strcmp(text, want) == 0);
		free(text);
		CHECK(plfile_load(path, e.root, &p) == PL_OK && p.n == 3 && !p.unreadable);
		CHECK(plfile_save(&p, e.root, NULL, NULL) == PL_OK);
		plfile_free(&p);
		text = read_all(path);
		CHECK(text && strcmp(text, want) == 0);
		free(text);
		/* The look at its start reads it too. */
		put(path, u16, len);
		CHECK(plfile_load_head(path, e.root, 2, &p) == PL_OK && p.n == 2);
		plfile_free(&p);
	}
	env_free(&e);
#undef NFD
#undef CJK
#undef PAIR
}

/* A UTF-16 file whose text as UTF-8 passes PL_FILE_MAX is not read, and stays. */
static void test_plfile_utf16_too_large(void) {
	env_t e;
	env_init(&e);
	char path[200];
	snprintf(path, sizeof path, "%s/W.m3u", e.root);
	size_t len = PL_FILE_MAX - PL_FILE_MAX / 4; /* 1.5 times this, as every character takes three bytes */
	char *big = malloc(len);
	CHECK(big != NULL);
	if (big) {
		memset(big, 0x4E, len);
		memcpy(big, "\xFF\xFE", 2);
		put(path, big, len);
		plfile_t p;
		CHECK(plfile_load(path, e.root, &p) == PL_IO && !p.path && !p.entries);
		struct stat st;
		CHECK(stat(path, &st) == 0 && (size_t)st.st_size == len);
	}
	free(big);
	env_free(&e);
}

void run_plfile_tests(void) {
	RUN(test_plfile_utf16);
	RUN(test_plfile_utf16_too_large);
	RUN(test_plfile_save_cut_short);
	RUN(test_plfile_unreadable_not_saved);
	RUN(test_plfile_names);
	RUN(test_plfile_create_rename_delete);
	RUN(test_plfile_edit);
	RUN(test_plfile_save);
	RUN(test_plfile_follow);
}
