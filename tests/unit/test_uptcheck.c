#include "src/core/md5.h"
#include "src/core/sha256.h"
#include "src/core/unlzo.h"
#include "src/core/uptcheck.h"
#include "test.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The images are made by tests/fixtures/make_upt.py (mksquashfs, mkisofs) in a directory of the suite's own. */
static char dir[64];
static bool made;

static void path_of(const char *name, char *out, size_t cap) {
	snprintf(out, cap, "%s/%s", dir, name);
}

static bool make(const char *name, const char *args) {
	char cmd[400], p[128];
	path_of(name, p, sizeof p);
	snprintf(cmd, sizeof cmd, "python3 tests/fixtures/make_upt.py '%s' %s", p, args);
	return system(cmd) == 0;
}

static upt_result_t check(const char *name, char *detail, size_t cap, char *seen, size_t seen_cap) {
	char p[128];
	path_of(name, p, sizeof p);
	return upt_check(p, "R1", NULL, detail, cap, seen, seen_cap);
}

static upt_result_t check_simple(const char *name) {
	char d[200], s[32];
	upt_result_t r = check(name, d, sizeof d, s, sizeof s);
	if (r != UPT_OK) printf("  %s: %s\n", name, d);
	return r;
}

/* A copy of good.upt as name, then pos's byte xor 0x01, or the file cut to len (-1: neither). */
static void damaged(const char *name, long pos, long len) {
	char from[128], to[128], cmd[300];
	path_of("good.upt", from, sizeof from);
	path_of(name, to, sizeof to);
	snprintf(cmd, sizeof cmd, "cp '%s' '%s'", from, to);
	CHECK(system(cmd) == 0);
	FILE *f = fopen(to, "r+b");
	CHECK(f != NULL);
	if (!f) return;
	if (pos >= 0) {
		fseek(f, pos, SEEK_SET);
		int c = fgetc(f);
		fseek(f, pos, SEEK_SET);
		fputc(c ^ 1, f);
	}
	fclose(f);
	if (len >= 0) CHECK(truncate(to, len) == 0);
}

/* Where good.upt.map puts the ota_v0/ file whose name starts with prefix: its offset and size. */
static bool mapped(const char *prefix, long *at, long *size) {
	char p[128], line[256], name[160];
	path_of("good.upt.map", p, sizeof p);
	FILE *f = fopen(p, "r");
	if (!f) return false;
	bool found = false;
	while (!found && fgets(line, sizeof line, f))
		found = sscanf(line, "%ld %ld %159s", at, size, name) == 3 && strncmp(name, prefix, strlen(prefix)) == 0;
	fclose(f);
	return found;
}

static void test_md5_vectors(void) {
	static const struct {
		const char *in, *out;
	} v[] = {{"", "d41d8cd98f00b204e9800998ecf8427e"}, {"abc", "900150983cd24fb0d6963f7d28e17f72"},
		{"message digest", "f96b697d7cb7938d525a2f31aaf161d0"},
		{"12345678901234567890123456789012345678901234567890123456789012345678901234567890",
			"57edf4a22be3c955ac49da2e2107b67a"}};
	for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
		md5_t m;
		uint8_t sum[16];
		char hex[33];
		md5_init(&m);
		/* fed a byte at a time and in one call: the same */
		for (const char *p = v[i].in; *p; p++) md5_update(&m, p, 1);
		md5_final(&m, sum);
		md5_hex(sum, hex);
		CHECK(strcmp(hex, v[i].out) == 0);
		md5_init(&m);
		md5_update(&m, v[i].in, strlen(v[i].in));
		md5_final(&m, sum);
		md5_hex(sum, hex);
		CHECK(strcmp(hex, v[i].out) == 0);
	}
}

static void test_sha256_vectors(void) {
	static const struct {
		const char *in, *out;
	} v[] = {{"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
		{"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
		{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
			"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}};
	for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
		sha256_t m;
		char hex[65];
		sha256_init(&m);
		for (const char *p = v[i].in; *p; p++) sha256_update(&m, p, 1);
		sha256_final_hex(&m, hex);
		CHECK(strcmp(hex, v[i].out) == 0);
		sha256_init(&m);
		sha256_update(&m, v[i].in, strlen(v[i].in));
		sha256_final_hex(&m, hex);
		CHECK(strcmp(hex, v[i].out) == 0);
	}
}

/* A literal run, a match back over it (overlapping), the end marker. */
static void test_unlzo_stream(void) {
	/* 21: 4 literals "abcd"; 0x6c 0: M2, 4 bytes from 4 back ("abcd"); 0x11 0 0: the end. */
	static const uint8_t s[] = {21, 'a', 'b', 'c', 'd', 0x6c, 0x00, 0x11, 0x00, 0x00};
	uint8_t out[32];
	size_t got;
	CHECK(unlzo(s, sizeof s, out, sizeof out, &got));
	CHECK(got == 8 && memcmp(out, "abcdabcd", 8) == 0);
	CHECK(!unlzo(s, sizeof s, out, 6, &got));              /* does not fit */
	CHECK(!unlzo(s, sizeof s - 1, out, sizeof out, &got)); /* cut short */
	static const uint8_t back[] = {18, 'a', 0x7c, 0x10, 0x11, 0x00, 0x00}; /* a match from before the start */
	CHECK(!unlzo(back, sizeof back, out, sizeof out, &got));
}

/* Damaged streams (every byte of a real block changed in turn, then random ones) fail or decode, never more. */
static void test_unlzo_never_overruns(void) {
	static const uint8_t s[] = {21, 'a', 'b', 'c', 'd', 0x6c, 0x00, 0x11, 0x00, 0x00};
	uint8_t in[sizeof s], out[64];
	size_t got;
	for (size_t i = 0; i < sizeof s; i++)
		for (int b = 0; b < 256; b++) {
			memcpy(in, s, sizeof s);
			in[i] = (uint8_t)b;
			if (unlzo(in, sizeof in, out, sizeof out, &got)) CHECK(got <= sizeof out);
		}
	srand(7);
	uint8_t r[256];
	for (int k = 0; k < 20000; k++) {
		size_t n = 1 + (size_t)rand() % sizeof r;
		for (size_t i = 0; i < n; i++) r[i] = (uint8_t)rand();
		if (unlzo(r, n, out, sizeof out, &got)) CHECK(got <= sizeof out);
	}
}

static void test_good_image(void) {
	char d[200], seen[32];
	upt_watch_t w;
	atomic_init(&w.permille, 0);
	atomic_init(&w.cancel, false);
	char p[128];
	path_of("good.upt", p, sizeof p);
	CHECK(upt_check(p, "R1", &w, d, sizeof d, seen, sizeof seen) == UPT_OK);
	CHECK(strcmp(seen, "R1") == 0);
	CHECK(atomic_load(&w.permille) == 1000);
	/* asked for another player: refused, its own name read */
	CHECK(upt_check(p, "R3", NULL, d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(strcmp(seen, "R1") == 0);
}

static void test_cut_short(void) {
	char p[128];
	struct stat st;
	path_of("good.upt", p, sizeof p);
	CHECK(stat(p, &st) == 0);
	damaged("cut-end.upt", -1, st.st_size - 2048);
	CHECK(check_simple("cut-end.upt") == UPT_DAMAGED);
	damaged("cut-half.upt", -1, st.st_size / 2);
	CHECK(check_simple("cut-half.upt") == UPT_DAMAGED);
	damaged("cut-head.upt", -1, 20000); /* not even its directories */
	CHECK(check_simple("cut-head.upt") != UPT_OK);
	damaged("empty.upt", -1, 0);
	CHECK(check_simple("empty.upt") == UPT_NOT_FIRMWARE);
}

/* A byte changed in each chunk (its first, middle and last byte), in an md5 list, in ota_update.in's numbers. */
static void test_flipped_byte(void) {
	static const char *const parts[] = {"xImage.0000.", "xImage.0001.", "rootfs.squashfs.0000.", "rootfs.squashfs.0001."};
	for (size_t i = 0; i < 4; i++) {
		long at, size;
		CHECK(mapped(parts[i], &at, &size));
		long where[] = {at, at + size / 2, at + size - 1};
		for (int k = 0; k < 3; k++) {
			damaged("flip.upt", where[k], -1);
			CHECK(check_simple("flip.upt") == UPT_DAMAGED);
		}
	}
	long at, size;
	CHECK(mapped("ota_md5_rootfs.squashfs.", &at, &size));
	damaged("flip.upt", at + 40, -1); /* the second chunk's md5 */
	CHECK(check_simple("flip.upt") == UPT_DAMAGED);
	CHECK(mapped("ota_update.in", &at, &size));
	char p[128], text[256];
	path_of("good.upt", p, sizeof p);
	FILE *f = fopen(p, "rb");
	CHECK(f && size < (long)sizeof text);
	if (!f) return;
	fseek(f, at, SEEK_SET);
	CHECK(fread(text, 1, (size_t)size, f) == (size_t)size);
	fclose(f);
	text[size] = '\0';
	const char *sz = strstr(text, "img_size=");
	CHECK(sz != NULL);
	if (!sz) return;
	damaged("flip.upt", at + (sz - text) + 9, -1); /* the kernel's size: the first digit off by one */
	CHECK(check_simple("flip.upt") != UPT_OK);
}

static void test_other_player(void) {
	char d[200], seen[32];
	CHECK(check("r3.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(strcmp(seen, "R3PROII") == 0);
	/* gzip needs an explicit R1 marker */
	CHECK(check("gzip.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(seen[0] == '\0');
}

static void test_compatibility(void) {
	char d[200], seen[32];
	const char *marked = "--gzip --no-config --compat hiby_r1_x1600_auto_rf_auto";
	CHECK(make("custom.upt", marked));
	CHECK(check("custom.upt", d, sizeof d, seen, sizeof seen) == UPT_OK);
	CHECK(strcmp(seen, "R1") == 0);
	CHECK(make("custom.upt", "--gzip --device R3 --compat hiby_r1_x1600_auto_rf_auto"));
	CHECK(check("custom.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(strcmp(seen, "R3") == 0);
	CHECK(make("custom.upt", "--compat hiby_r1_x1600_auto_rf_auto_extra"));
	CHECK(check("custom.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(make("custom.upt", "--no-config"));
	CHECK(check("custom.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
}

/* A directory entry in the rootfs whose name is longer than any name may be. */
static void test_long_name(void) {
	char d[200], seen[32];
	CHECK(make("long.upt", "--long-name"));
	CHECK(check("long.upt", d, sizeof d, seen, sizeof seen) == UPT_FOREIGN);
	CHECK(seen[0] == '\0');
}

static void test_not_an_r1_image(void) {
	/* a part this check does not know (a boot loader) */
	CHECK(check_simple("extra.upt") == UPT_NOT_FIRMWARE);
	/* zeros, as the host checks' old R1.UPT; text; an ISO without ota_v0/ */
	char p[128], cmd[400];
	path_of("zeros.upt", p, sizeof p);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (f) {
		static const char z[4096];
		for (int i = 0; i < 900; i++) fwrite(z, 1, sizeof z, f);
		fclose(f);
	}
	CHECK(check_simple("zeros.upt") == UPT_NOT_FIRMWARE);
	path_of("text.upt", p, sizeof p);
	f = fopen(p, "w");
	if (f) {
		fputs("not a firmware image\n", f);
		fclose(f);
	}
	CHECK(check_simple("text.upt") == UPT_NOT_FIRMWARE);
	snprintf(cmd, sizeof cmd, "mkdir -p '%s/plain' && echo x >'%s/plain/a.txt' && mkisofs -quiet -J -r -o '%s/plain.upt' '%s/plain'",
		dir, dir, dir, dir);
	CHECK(system(cmd) == 0);
	CHECK(check_simple("plain.upt") == UPT_NOT_FIRMWARE);
	CHECK(check_simple("missing.upt") == UPT_UNREADABLE);
}

/* An image that passes upt_check is still not the signed one unless every byte is. */
static void test_signed(void) {
	char p[128], cmd[200], sum[65] = "", d[200];
	path_of("good.upt", p, sizeof p);
	snprintf(cmd, sizeof cmd, "sha256sum '%s'", p);
	FILE *f = popen(cmd, "r");
	CHECK(f && fscanf(f, "%64s", sum) == 1);
	if (f) pclose(f);
	CHECK(upt_signed(p, sum, NULL, d, sizeof d) == UPT_OK);
	path_of("r3.upt", p, sizeof p);
	CHECK(upt_signed(p, sum, NULL, d, sizeof d) == UPT_DAMAGED);
	path_of("missing.upt", p, sizeof p);
	CHECK(upt_signed(p, sum, NULL, d, sizeof d) == UPT_UNREADABLE);
}

static void test_cancel(void) {
	upt_watch_t w;
	atomic_init(&w.permille, 0);
	atomic_init(&w.cancel, true);
	char p[128];
	path_of("good.upt", p, sizeof p);
	CHECK(upt_check(p, "R1", &w, NULL, 0, NULL, 0) == UPT_CANCELLED);
}

void run_uptcheck_tests(void) {
	RUN(test_md5_vectors);
	RUN(test_sha256_vectors);
	RUN(test_unlzo_stream);
	RUN(test_unlzo_never_overruns);
	snprintf(dir, sizeof dir, "/tmp/r1uptXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
	made = make("good.upt", "") && make("r3.upt", "--device R3PROII") && make("extra.upt", "--extra-part uboot") &&
		make("gzip.upt", "--gzip");
	CHECK(made); /* needs python3, mksquashfs and mkisofs */
	if (made) {
		RUN(test_good_image);
		RUN(test_cut_short);
		RUN(test_flipped_byte);
		RUN(test_other_player);
		RUN(test_compatibility);
		RUN(test_long_name);
		RUN(test_not_an_r1_image);
		RUN(test_signed);
		RUN(test_cancel);
	}
	char cmd[128];
	if (strncmp(dir, "/tmp/r1upt", 10) == 0) {
		snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
		CHECK(system(cmd) == 0);
	}
}
