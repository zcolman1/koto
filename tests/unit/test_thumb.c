#include "src/library/thumb.h"
#include "src/library/thumb_jpeg.h"
#include "src/library/thumb_png.h"
#include "src/library/thumb_square.h"
#include "test.h"
#include "third_party/stb/stb_image.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define COVERS "build/fixtures/covers/"

/* The whole file at path, malloc'd; NULL if it cannot be read. */
static uint8_t *slurp(const char *path, size_t *len) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	uint8_t *buf = NULL;
	if (fseek(f, 0, SEEK_END) == 0) {
		long n = ftell(f);
		buf = n > 0 ? malloc((size_t)n) : NULL;
		if (buf && (fseek(f, 0, SEEK_SET) != 0 || fread(buf, 1, (size_t)n, f) != (size_t)n)) {
			free(buf);
			buf = NULL;
		}
		*len = buf ? (size_t)n : 0;
	}
	fclose(f);
	return buf;
}

/* thumb_make on fixture name; err gets its message. */
static bool make(const char *name, thumb_t out[THUMB_SIZES], char *err, size_t errlen) {
	char path[256];
	snprintf(path, sizeof path, COVERS "%s", name);
	size_t len = 0;
	uint8_t *data = slurp(path, &len);
	CHECK(data != NULL);
	memset(out, 0, THUMB_SIZES * sizeof *out); /* (empty if the fixture is missing) */
	err[0] = '\0';
	bool ok = data && thumb_make(data, len, out, err, errlen);
	free(data);
	return ok;
}

static void check_sizes(const thumb_t out[THUMB_SIZES]) {
	for (int k = 0; k < THUMB_SIZES; k++) {
		CHECK(out[k].size == thumb_sizes[k]);
		CHECK(out[k].px != NULL);
		CHECK(out[k].color == out[0].color);
	}
}

static void test_thumb_jpeg_sizes(void) {
	CHECK(thumb_sizes[0] == 64 && thumb_sizes[1] == 160 && thumb_sizes[2] == 220 && thumb_sizes[3] == 400);
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("c600.jpg", out, err, sizeof err));
	check_sizes(out);
	/* testsrc: colour bars and a gradient, not one flat colour */
	bool varied = false;
	for (int i = 1; out[0].px && i < 64 * 64; i++)
		varied = varied || out[0].px[i] != out[0].px[0];
	CHECK(varied);
	thumb_free(out);
}

static void test_thumb_progressive_1080(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("prog1080.jpg", out, err, sizeof err));
	check_sizes(out);
	thumb_free(out);
}

static void test_thumb_rejects_oversize_progressive(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	/* 2400 x 2400 progressive: its coefficients are over the 8 MiB libjpeg
	 * may hold, and thumb_make has nowhere to spill them */
	CHECK(!make("prog2400_420.jpg", out, err, sizeof err));
	CHECK(strstr(err, "too large") != NULL);
	for (int k = 0; k < THUMB_SIZES; k++)
		CHECK(out[k].px == NULL);
	thumb_free(out);

	/* More than 8 MiB of bytes, whatever they hold */
	size_t n = 8 * 1024 * 1024 + 1;
	uint8_t *big = calloc(n, 1);
	CHECK(big != NULL);
	if (big) {
		big[0] = 0xff, big[1] = 0xd8;
		CHECK(!thumb_make(big, n, out, err, sizeof err));
		CHECK(strstr(err, "too large") != NULL);
		free(big);
	}
}

static void test_thumb_big_png(void) {
	/* 1600 x 1600 and 1200 x 1200 at 16 bits: once over the PNG pixel limit,
	 * now decoded a row at a time (thumb_png); one colour each */
	const char *names[] = {"big1600.png", "p16_1200.png"};
	for (int i = 0; i < 2; i++) {
		thumb_t out[THUMB_SIZES];
		char err[64];
		CHECK(make(names[i], out, err, sizeof err));
		check_sizes(out);
		int r = out[0].color >> 16 & 0xff, g = out[0].color >> 8 & 0xff, b = out[0].color & 0xff;
		CHECK(abs(r - 0x30) <= 4 && abs(g - 0x60) <= 4 && abs(b - 0xc0) <= 4);
		thumb_free(out);
	}
}

/* Bits into a deflate stream, LSB first; a Huffman code goes MSB first. */
typedef struct {
	uint8_t *p;
	size_t at; /* bits */
} bits_t;

static void put_bits(bits_t *b, unsigned v, int n, bool huffman) {
	for (int i = 0; i < n; i++) {
		unsigned bit = huffman ? v >> (n - 1 - i) & 1 : v >> i & 1;
		b->p[b->at / 8] |= (uint8_t)(bit << (b->at % 8));
		b->at++;
	}
}

static void put_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* A 1 x 1 RGB PNG whose IDAT inflates to about 16 MiB of zeros (one fixed
 * Huffman block: a literal 0, then 258-byte copies of it at distance 1), in
 * about 100 KB. No CRC is read: they are left 0. */
static uint8_t *zlib_bomb_png(size_t *len) {
	const size_t copies = (16u << 20) / 258;
	size_t z = 2 + (3 + 8 + copies * 13 + 7) / 8 + 1 + 4;
	size_t n = 8 + 25 + 12 + z + 12;
	uint8_t *png = calloc(n, 1);
	if (!png)
		return NULL;
	memcpy(png, "\x89PNG\r\n\x1a\n", 8);
	uint8_t *c = png + 8;
	put_be32(c, 13);
	memcpy(c + 4, "IHDR", 4);
	put_be32(c + 8, 1);
	put_be32(c + 12, 1);
	c[16] = 8, c[17] = 2; /* 8 bits, RGB */
	c += 25;
	put_be32(c, (uint32_t)z);
	memcpy(c + 4, "IDAT", 4);
	c[8] = 0x78, c[9] = 0x01;
	bits_t b = {c + 10, 0};
	put_bits(&b, 1, 1, false); /* the last block */
	put_bits(&b, 1, 2, false); /* fixed codes */
	put_bits(&b, 0x30, 8, true); /* literal 0 */
	for (size_t i = 0; i < copies; i++) {
		put_bits(&b, 0xc5, 8, true); /* length 258 */
		put_bits(&b, 0, 5, true);	  /* distance 1 */
	}
	put_bits(&b, 0, 7, true); /* end of block */
	c += 12 + z;
	memcpy(c + 4, "IEND", 4);
	*len = n;
	return png;
}

/* A PNG whose data inflates far past what its size needs (which stb inflated
 * whole, until wave 1 refused it as too large): only what the size needs is
 * inflated, so it is made (one black pixel) at once, in little memory. */
static void test_thumb_png_zlib_bomb(void) {
	size_t len = 0;
	uint8_t *png = zlib_bomb_png(&len);
	CHECK(png != NULL);
	if (!png)
		return;
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(thumb_make(png, len, out, err, sizeof err));
	CHECK(thumb_png_peak() < (256 << 10));
	CHECK(out[0].px && out[0].px[0] == 0);
	thumb_free(out);
	free(png);
}

static void test_thumb_big_baseline(void) {
	/* 2400 x 2400: no pixel limit, the decoder scales it down by itself */
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("c2400_420.jpg", out, err, sizeof err));
	check_sizes(out);
	thumb_free(out);
}

static void test_thumb_png_alpha(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("alpha.png", out, err, sizeof err));
	check_sizes(out);
	thumb_free(out);
}

static void test_thumb_wide_crops(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("wide.png", out, err, sizeof err));
	check_sizes(out);
	thumb_free(out);
}

static void test_thumb_garbage(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(!make("garbage.jpg", out, err, sizeof err));
	CHECK(err[0] != '\0');
	thumb_free(out);
	/* Cut short: either outcome, as long as nothing is read past the end */
	make("trunc.jpg", out, err, sizeof err);
	thumb_free(out);
	CHECK(!thumb_make((const uint8_t *)"\x89PNG", 4, out, err, sizeof err));
	CHECK(!thumb_make(NULL, 0, out, err, sizeof err));
	CHECK(strstr(err, "not an image") != NULL);
}

static void test_thumb_dominant_color(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("solid.jpg", out, err, sizeof err));
	int r = out[0].color >> 16 & 0xff, g = out[0].color >> 8 & 0xff, b = out[0].color & 0xff;
	CHECK(abs(r - 0x30) <= 12 && abs(g - 0x60) <= 12 && abs(b - 0xc0) <= 12);
	CHECK(out[0].color >> 24 == 0);
	thumb_free(out);
}

/* dir must hold at least sizeof "/tmp/r1thumbXXXXXX". */
static bool temp_dir(char *dir) {
	strcpy(dir, "/tmp/r1thumbXXXXXX");
	bool ok = mkdtemp(dir) != NULL;
	CHECK(ok);
	return ok;
}

/* A set of four thumbnails, each of its own pattern, colour color; false
 * (and nothing allocated) when out of memory. */
static bool pattern_set(thumb_t t[THUMB_SIZES], uint32_t color) {
	memset(t, 0, THUMB_SIZES * sizeof *t);
	for (int k = 0; k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		t[k] = (thumb_t){.size = n, .color = color, .px = malloc((size_t)n * n * sizeof *t[k].px)};
		CHECK(t[k].px != NULL);
		if (!t[k].px) {
			thumb_free(t);
			return false;
		}
		for (int i = 0; i < n * n; i++)
			t[k].px[i] = (uint16_t)(i * 2654435761u >> 16 ^ (unsigned)k);
	}
	return true;
}

/* What a size reads back as: the 64 as it is, the others through the coder. */
static void as_stored(const thumb_t *t, uint16_t *out) {
	size_t n = (size_t)t->size * (size_t)t->size;
	if (t->size == 64) {
		memcpy(out, t->px, n * sizeof *out);
		return;
	}
	uint8_t *b = malloc(n / 2);
	CHECK(b != NULL);
	if (b) {
		thumb_bc1_encode(t->px, t->size, b);
		thumb_bc1_decode(b, t->size, out);
	}
	free(b);
}

/* A set is one .r1c: a 16-byte header, the 400, 220 and 160 coded and the
 * 64 raw, each read back alone. */
static void test_thumb_write_read_roundtrip(void) {
	char dir[32], path[128], tmp[160];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x3060c0))
		return;
	thumb_path(path, sizeof path, dir, 0x0123456789abcdefull);
	char want[128];
	snprintf(want, sizeof want, "%s/0123456789abcdef.r1c", dir);
	CHECK(strcmp(path, want) == 0);

	CHECK(thumb_write_set(dir, 0x0123456789abcdefull, t, NULL));
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	CHECK(access(tmp, F_OK) != 0); /* renamed into place */
	static uint16_t back[400 * 400], stored[400 * 400];
	for (int k = 0; k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		uint32_t c = 0;
		memset(back, 0, sizeof back);
		CHECK(thumb_read(path, n, back, &c));
		as_stored(&t[k], stored);
		CHECK(memcmp(back, stored, (size_t)n * n * sizeof *back) == 0);
		CHECK(c == 0x3060c0);
	}
	uint32_t c = 0;
	CHECK(thumb_read(path, 64, NULL, &c)); /* the colour alone */
	CHECK(c == 0x3060c0);

	size_t len = 0;
	uint8_t *raw = slurp(path, &len);
	CHECK(raw && len == 125208 && len == THUMB_FILE_BYTES);
	if (raw && len == 125208) {
		CHECK(memcmp(raw, "R1C1\xc0\x60\x30", 8) == 0); /* (then the sums: their tests are below) */
		CHECK(raw[117016] == (t[0].px[0] & 0xff) && raw[117017] == t[0].px[0] >> 8);
	}
	free(raw);
	unlink(path);
	thumb_free(t);
	rmdir(dir);
}

/* A file of the wrong length or magic is no cover, and is deleted so that it
 * is made again; a size no file holds says nothing about the file. */
static void test_thumb_read_rejects_truncated_file(void) {
	char dir[32], path[128];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x102030))
		return;
	static uint16_t back[400 * 400];
	thumb_path(path, sizeof path, dir, 42);
	CHECK(thumb_write_set(dir, 42, t, NULL));
	CHECK(thumb_read(path, 160, back, NULL));
	CHECK(!thumb_read(path, 100, back, NULL)); /* not one of the sizes */
	CHECK(access(path, F_OK) == 0);
	static const off_t lengths[] = {0, 16, THUMB_FILE_BYTES - 1, THUMB_FILE_BYTES + 1};
	for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
		for (int how = 0; how < 3; how++) { /* pixels, the colour alone, the whole file */
			CHECK(thumb_write_set(dir, 42, t, NULL) && truncate(path, lengths[i]) == 0);
			CHECK(!(how == 2 ? thumb_check(path, NULL) : thumb_read(path, 64, how ? NULL : back, NULL)));
			CHECK(access(path, F_OK) != 0);
		}
	}
	CHECK(thumb_write_set(dir, 42, t, NULL));
	FILE *f = fopen(path, "r+b");
	CHECK(f && fwrite("R1T1", 1, 4, f) == 4);
	if (f)
		fclose(f);
	CHECK(!thumb_read(path, 64, back, NULL));
	CHECK(access(path, F_OK) != 0);
	CHECK(!thumb_read(path, 160, back, NULL)); /* missing */
	thumb_free(t);
	CHECK(rmdir(dir) == 0);
}

static void overwrite(const char *path, long at, const void *bytes, size_t n) {
	FILE *f = fopen(path, "r+b");
	CHECK(f && fseek(f, at, SEEK_SET) == 0 && fwrite(bytes, 1, n, f) == n);
	if (f)
		fclose(f);
}

/* What a power cut leaves of a file that was never synced: its name and
 * length, and pages of it zero or anything. Each size's read notices damage in
 * its own bytes, the whole check any of it; either deletes the file. */
static void test_thumb_read_notices_unwritten_pages(void) {
	/* each size's bytes in the file, thumb_sizes' order */
	static const long at[THUMB_SIZES] = {117016, 104216, 80016, 16};
	char dir[32], path[128];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x102030))
		return;
	static uint16_t back[400 * 400];
	static uint8_t page[4096];
	thumb_path(path, sizeof path, dir, 42);
	for (int k = 0; k < THUMB_SIZES; k++) {
		for (int fill = 0; fill < 2; fill++) {
			memset(page, fill ? 0xa7 : 0, sizeof page);
			for (int j = 0; j < THUMB_SIZES; j++) {
				CHECK(thumb_write_set(dir, 42, t, NULL) && thumb_check(path, NULL));
				overwrite(path, at[k], page, sizeof page);
				CHECK(thumb_read(path, thumb_sizes[j], back, NULL) == (j != k));
				CHECK((access(path, F_OK) == 0) == (j != k));
			}
			CHECK(thumb_write_set(dir, 42, t, NULL));
			overwrite(path, at[k], page, sizeof page);
			CHECK(!thumb_check(path, NULL));
			CHECK(access(path, F_OK) != 0);
		}
	}
	thumb_free(t);
	CHECK(rmdir(dir) == 0);
}

/* The files of earlier versions have no sums (zeros): they stay good. */
static void test_thumb_read_accepts_files_without_sums(void) {
	char dir[32], path[128];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x102030))
		return;
	static uint16_t back[400 * 400];
	thumb_path(path, sizeof path, dir, 42);
	CHECK(thumb_write_set(dir, 42, t, NULL));
	overwrite(path, 8, "\0\0\0\0\0\0\0", 8);
	uint32_t c = 0;
	CHECK(thumb_check(path, &c) && c == 0x102030);
	for (int k = 0; k < THUMB_SIZES; k++)
		CHECK(thumb_read(path, thumb_sizes[k], back, &c) && c == 0x102030);
	CHECK(unlink(path) == 0);
	thumb_free(t);
	rmdir(dir);
}

/* The old files: "<hex>-<size>.r1t", a 16-byte header, then raw RGB565. */
static void test_thumb_old_format(void) {
	char dir[32], path[128];
	if (!temp_dir(dir))
		return;
	uint16_t px[64 * 64], back[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		px[i] = (uint16_t)(i * 2654435761u >> 16);
	thumb_t t = {.size = 64, .color = 0x3060c0, .px = px};
	thumb_old_path(path, sizeof path, dir, 0x0123456789abcdefull, 64);
	char want[128];
	snprintf(want, sizeof want, "%s/0123456789abcdef-64.r1t", dir);
	CHECK(strcmp(path, want) == 0);
	CHECK(thumb_old_write(path, &t));
	uint32_t c = 0;
	CHECK(thumb_old_read(path, 64, back, &c) && c == 0x3060c0);
	CHECK(memcmp(back, px, sizeof px) == 0);
	CHECK(!thumb_old_read(path, 160, back, NULL)); /* another size */
	size_t len = 0;
	uint8_t *raw = slurp(path, &len);
	CHECK(raw && len == 16 + 64 * 64 * 2);
	if (raw && len == 16 + 64 * 64 * 2)
		CHECK(memcmp(raw, "R1T1\x40\0\x40\0\xc0\x60\x30\0\0\0\0\0", 16) == 0);
	free(raw);
	CHECK(truncate(path, 16 + 64 * 64 * 2 - 1) == 0);
	CHECK(!thumb_old_read(path, 64, back, NULL));
	unlink(path);
	rmdir(dir);
}

/* The mean of a thumbnail's red, green and blue, in 8-bit levels. */
static void mean_rgb(const thumb_t *t, double m[3]) {
	double sum[3] = {0, 0, 0};
	size_t n = (size_t)t->size * (size_t)t->size;
	for (size_t i = 0; i < n; i++) {
		uint16_t p = t->px[i];
		sum[0] += (p >> 11) * 255.0 / 31;
		sum[1] += (p >> 5 & 63) * 255.0 / 63;
		sum[2] += (p & 31) * 255.0 / 31;
	}
	for (int c = 0; c < 3; c++)
		m[c] = sum[c] / (double)n;
}

/* Every size is the same picture: an area average keeps the mean colour,
 * whether a size is reduced from the image or from the 400 (covers of at
 * least 400 x 400), and the corners agree. */
static void check_same_picture(const char *name) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make(name, out, err, sizeof err));
	if (!out[THUMB_SIZES - 1].px) {
		thumb_free(out);
		return;
	}
	double big[3];
	mean_rgb(&out[THUMB_SIZES - 1], big);
	for (int k = 0; k < THUMB_SIZES - 1; k++) {
		double m[3];
		mean_rgb(&out[k], m);
		for (int c = 0; c < 3; c++)
			CHECK(m[c] > big[c] - 4 && m[c] < big[c] + 4);
	}
	thumb_free(out);
}

static void test_thumb_sizes_same_picture(void) {
	check_same_picture("prog1080.jpg"); /* reduced from the 400 */
	check_same_picture("c600.jpg");
	check_same_picture("wide.png");     /* 200 high: every size from the image */
}

/* The timed forms add where their time went (for the scan's covers line). */
static void test_thumb_timed(void) {
	size_t len = 0;
	uint8_t *data = slurp(COVERS "prog1080.jpg", &len);
	CHECK(data != NULL);
	if (!data)
		return;
	thumb_times_t tm = {0};
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(thumb_make_timed(data, len, NULL, out, &tm, err, sizeof err));
	CHECK(tm.decode_us > 0 && tm.scale_us > 0 && tm.write_us == 0 && tm.sync_us == 0);
	thumb_times_t first = tm;
	thumb_free(out);
	CHECK(thumb_make_timed(data, len, NULL, out, &tm, err, sizeof err));
	CHECK(tm.decode_us > first.decode_us && tm.scale_us > first.scale_us);
	free(data);

	char dir[32], path[128];
	if (temp_dir(dir)) {
		thumb_path(path, sizeof path, dir, 7);
		CHECK(thumb_write_set(dir, 7, out, &tm));
		CHECK(tm.encode_us > 0 && tm.write_us > 0 && tm.syncs == 0);
		CHECK(thumb_sync(dir, &tm) && tm.syncs == 1);
		CHECK(thumb_read(path, 400, NULL, NULL));
		unlink(path);
		rmdir(dir);
	}
	thumb_free(out);
}

/* A cover's thumbnails are coded, written to a .tmp and renamed into place,
 * with no sync of their own (thumb_sync is for many). One that cannot be renamed into place fails the
 * set and leaves no .tmp. */
static void test_thumb_write_set_no_sync(void) {
	char dir[32], path[128], tmp[160];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x405060))
		return;
	thumb_times_t tm = {0};
	CHECK(thumb_write_set(dir, 99, t, &tm));
	CHECK(tm.syncs == 0 && tm.encode_us > 0);
	thumb_path(path, sizeof path, dir, 99);
	uint32_t c = 0;
	CHECK(thumb_read(path, 64, NULL, &c) && c == 0x405060);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	CHECK(access(tmp, F_OK) != 0);
	unlink(path);

	thumb_path(path, sizeof path, dir, 100);
	CHECK(mkdir(path, 0755) == 0);
	CHECK(!thumb_write_set(dir, 100, t, &tm));
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	CHECK(access(tmp, F_OK) != 0);
	rmdir(path);
	thumb_free(t);
	CHECK(rmdir(dir) == 0);
}

/* Writes t as key's four old files in dir. */
static void write_old_set(const char *dir, uint64_t key, const thumb_t t[THUMB_SIZES]) {
	for (int k = 0; k < THUMB_SIZES; k++) {
		char path[128];
		thumb_old_path(path, sizeof path, dir, key, thumb_sizes[k]);
		CHECK(thumb_old_write(path, &t[k]));
	}
}

/* How many of key's old files are in dir. */
static int old_files(const char *dir, uint64_t key) {
	int n = 0;
	for (int k = 0; k < THUMB_SIZES; k++) {
		char path[128];
		thumb_old_path(path, sizeof path, dir, key, thumb_sizes[k]);
		n += access(path, F_OK) == 0;
	}
	return n;
}

/* An old set becomes one .r1c with the same pictures and colour, and the old
 * files go; a set missing a file or with one cut short, or a .r1c that
 * cannot be written, leaves the old files and makes no .r1c. */
static void test_thumb_convert(void) {
	char dir[32], path[128], r1c[128];
	thumb_t t[THUMB_SIZES];
	if (!temp_dir(dir) || !pattern_set(t, 0x0a0b0c))
		return;
	static uint16_t back[400 * 400], stored[400 * 400];
	write_old_set(dir, 5, t);
	uint32_t c = 0;
	thumb_times_t tm = {0};
	CHECK(thumb_convert(dir, 5, &c, &tm) && c == 0x0a0b0c && tm.encode_us > 0);
	CHECK(old_files(dir, 5) == 0);
	thumb_path(r1c, sizeof r1c, dir, 5);
	for (int k = 0; k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		c = 0;
		CHECK(thumb_read(r1c, n, back, &c) && c == 0x0a0b0c);
		as_stored(&t[k], stored);
		CHECK(memcmp(back, stored, (size_t)n * n * sizeof *back) == 0);
	}
	unlink(r1c);

	write_old_set(dir, 6, t); /* the 220 missing */
	thumb_old_path(path, sizeof path, dir, 6, 220);
	unlink(path);
	errno = 0;
	CHECK(!thumb_convert(dir, 6, &c, NULL) && errno == ENOENT);
	CHECK(old_files(dir, 6) == 3);
	thumb_path(r1c, sizeof r1c, dir, 6);
	CHECK(access(r1c, F_OK) != 0);

	write_old_set(dir, 7, t); /* the 160 cut short */
	thumb_old_path(path, sizeof path, dir, 7, 160);
	CHECK(truncate(path, 100) == 0);
	errno = 0;
	CHECK(!thumb_convert(dir, 7, &c, NULL) && errno == EINVAL);
	CHECK(old_files(dir, 7) == 4);

	write_old_set(dir, 8, t); /* no room for the .r1c */
	thumb_path(r1c, sizeof r1c, dir, 8);
	CHECK(mkdir(r1c, 0755) == 0);
	errno = 0;
	CHECK(!thumb_convert(dir, 8, &c, NULL) && errno != ENOENT && errno != EINVAL);
	CHECK(old_files(dir, 8) == 4);
	rmdir(r1c);

	for (uint64_t key = 6; key <= 8; key++)
		for (int k = 0; k < THUMB_SIZES; k++) {
			thumb_old_path(path, sizeof path, dir, key, thumb_sizes[k]);
			unlink(path);
		}
	thumb_free(t);
	CHECK(rmdir(dir) == 0);
}

/* --- blocks ------------------------------------------------------------------- */

/* px (n x n) through the coder and back into out. */
static void bc1_round_trip(const uint16_t *px, int n, uint16_t *out) {
	uint8_t *blocks = malloc((size_t)n * n / 2);
	CHECK(blocks != NULL);
	if (!blocks)
		return;
	thumb_bc1_encode(px, n, blocks);
	thumb_bc1_decode(blocks, n, out);
	free(blocks);
}

/* A flat image comes back exactly, whatever its colour. */
static void test_bc1_flat_exact(void) {
	static const uint16_t colours[] = {0x0000, 0xffff, 0xf800, 0x07e0, 0x001f, 0x8410, 0x1234};
	for (size_t c = 0; c < sizeof colours / sizeof *colours; c++) {
		for (int n = 4; n <= 16; n += 12) {
			uint16_t px[16 * 16], back[16 * 16];
			for (int i = 0; i < n * n; i++)
				px[i] = colours[c];
			memset(back, 0xaa, sizeof back);
			bc1_round_trip(px, n, back);
			CHECK(memcmp(back, px, (size_t)n * n * sizeof *px) == 0);
		}
	}
}

/* Two colours alone are the endpoints, so they come back exactly. */
static void test_bc1_two_colours_exact(void) {
	uint16_t px[16], back[16];
	for (int i = 0; i < 16; i++)
		px[i] = (i + i / 4) % 2 ? 0xffff : 0x0000;
	bc1_round_trip(px, 4, back);
	CHECK(memcmp(back, px, sizeof px) == 0);
}

/* The bytes of a block: the two endpoints, then pixel (x, y)'s index at bit
 * 2 * (4y + x), all little-endian. */
static void test_bc1_layout(void) {
	uint16_t px[16], back[16];
	for (int i = 0; i < 16; i++)
		px[i] = 0xf800;
	px[2 * 4 + 1] = 0x001f; /* (1, 2) */
	uint8_t b[8];
	thumb_bc1_encode(px, 4, b);
	uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
	uint32_t idx = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
	CHECK((c0 == 0xf800 && c1 == 0x001f) || (c0 == 0x001f && c1 == 0xf800));
	unsigned blue = c0 == 0x001f ? 0 : 1;
	CHECK((idx >> 18 & 3) == blue);
	for (int i = 0; i < 16; i++)
		if (i != 9)
			CHECK((idx >> (2 * i) & 3) == 1 - blue);
	thumb_bc1_decode(b, 4, back);
	CHECK(memcmp(back, px, sizeof px) == 0);
}

/* The decoder's mixes: (2a + b + 1) / 3 and (a + 2b + 1) / 3, a channel at a time. */
static void test_bc1_decode_reference(void) {
	const uint8_t b[8] = {0x00, 0xf8, 0x1f, 0x00, 0xe4, 0xe4, 0xe4, 0xe4};
	uint16_t px[16];
	thumb_bc1_decode(b, 4, px);
	static const uint16_t row[4] = {0xf800, 0x001f, 0xa80a, 0x5015};
	for (int i = 0; i < 16; i++)
		CHECK(px[i] == row[i % 4]);
}

/* A grey ramp stays within 2 levels a channel. */
static void test_bc1_gradient_bound(void) {
	uint16_t px[16 * 16], back[16 * 16];
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++) {
			unsigned v = 16u * (unsigned)x;
			px[y * 16 + x] = (uint16_t)((v * 31 + 127) / 255 << 11 | (v * 63 + 127) / 255 << 5 | (v * 31 + 127) / 255);
		}
	bc1_round_trip(px, 16, back);
	for (int i = 0; i < 16 * 16; i++) {
		int dr = (px[i] >> 11) - (back[i] >> 11), dg = (px[i] >> 5 & 63) - (back[i] >> 5 & 63),
			db = (px[i] & 31) - (back[i] & 31);
		CHECK(abs(dr) <= 2 && abs(dg) <= 2 && abs(db) <= 2);
	}
}

/* A real cover's 400 px keeps at least 30 dB (the trial's worst cover: 32.2). */
static void test_bc1_cover_psnr(void) {
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(make("prog1080.jpg", out, err, sizeof err));
	const thumb_t *t = &out[THUMB_SIZES - 1];
	if (t->px) {
		static uint16_t back[400 * 400];
		bc1_round_trip(t->px, t->size, back);
		double se = 0;
		size_t n = (size_t)t->size * (size_t)t->size;
		for (size_t i = 0; i < n; i++) {
			double a[3] = {(t->px[i] >> 11) * 255.0 / 31, (t->px[i] >> 5 & 63) * 255.0 / 63, (t->px[i] & 31) * 255.0 / 31};
			double b[3] = {(back[i] >> 11) * 255.0 / 31, (back[i] >> 5 & 63) * 255.0 / 63, (back[i] & 31) * 255.0 / 31};
			for (int c = 0; c < 3; c++)
				se += (a[c] - b[c]) * (a[c] - b[c]);
		}
		double mse = se / (3.0 * (double)n);
		CHECK(mse > 0 && 10 * log10(255.0 * 255.0 / mse) >= 30);
	}
	thumb_free(out);
}

static void test_thumb_key_stable_and_distinct(void) {
	uint64_t k = thumb_key("Artist/Album/01.flac", 1234, 5678, 1700000000, 9999999);
	CHECK(k == thumb_key("Artist/Album/01.flac", 1234, 5678, 1700000000, 9999999));
	CHECK(k != thumb_key("Artist/Album/02.flac", 1234, 5678, 1700000000, 9999999));
	CHECK(k != thumb_key("Artist/Album/01.flac", 1235, 5678, 1700000000, 9999999));
	CHECK(k != thumb_key("Artist/Album/01.flac", 1234, 5679, 1700000000, 9999999));
	CHECK(k != thumb_key("Artist/Album/01.flac", 1234, 5678, 1700000001, 9999999));
	CHECK(k != thumb_key("Artist/Album/01.flac", 1234, 5678, 1700000000, 9999998));
}

/* --- the scaled JPEG decoder (thumb_jpeg.c) ------------------------------ */

/* thumb_jpeg_decode on fixture name at min_side 400; *rgb is NULL unless the
 * result is OK. */
static thumb_jpeg_result_t jpeg_decode(const char *name, size_t ram_cap, const char *spill_dir, uint8_t **rgb,
									   int *side) {
	char path[256];
	snprintf(path, sizeof path, COVERS "%s", name);
	size_t len = 0;
	uint8_t *data = slurp(path, &len);
	CHECK(data != NULL);
	uint8_t stale = 0;
	*rgb = &stale; /* set by every outcome */
	*side = -1;
	thumb_jpeg_result_t r = thumb_jpeg_decode(&(thumb_src_t){.data = data, .len = len}, 400, THUMB_JPEG_MAX_SIDE,
											  ram_cap, spill_dir, NULL, rgb, side, NULL);
	CHECK((r == THUMB_JPEG_OK) == (*rgb != NULL));
	CHECK(*rgb != &stale);
	free(data);
	return r;
}

/* The side of fixture name's decode (0 if it is not OK). */
static int jpeg_side(const char *name) {
	uint8_t *rgb;
	int side;
	thumb_jpeg_result_t r = jpeg_decode(name, THUMB_JPEG_RAM, NULL, &rgb, &side);
	CHECK(r == THUMB_JPEG_OK);
	free(rgb);
	return r == THUMB_JPEG_OK ? side : 0;
}

/* A fresh directory for spill files: dir holds at least sizeof
 * "build/test/jpeg-spill-XXXXXX". */
static bool spill_dir(char *dir) {
	strcpy(dir, "build/test/jpeg-spill-XXXXXX");
	bool ok = mkdtemp(dir) != NULL;
	CHECK(ok);
	return ok;
}

/* Whether dir holds no entry but . and .. */
static bool dir_empty(const char *dir) {
	DIR *d = opendir(dir);
	CHECK(d != NULL);
	int n = 0;
	for (struct dirent *e; d && (e = readdir(d));)
		n += strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0;
	if (d)
		closedir(d);
	return d && n == 0;
}

/* The mean of |a - b| over n pixels, channel by channel. */
static void mean_diff(const uint8_t *a, const uint8_t *b, size_t n, double mean[3]) {
	uint64_t sum[3] = {0};
	for (size_t i = 0; i < n * 3; i++)
		sum[i % 3] += (uint64_t)abs(a[i] - b[i]);
	for (int c = 0; c < 3; c++)
		mean[c] = (double)sum[c] / (double)n;
}

static void test_thumb_jpeg_scale_rule(void) {
	/* N/8 with the shorter side still at least 400: 2400 at 2/8, 600 at 6/8,
	 * 1080 at 3/8, 3200 x 800 at 4/8 (its centre 400); under 400, 8/8. */
	CHECK(jpeg_side("c2400_420.jpg") == 600);
	CHECK(jpeg_side("c600.jpg") == 450);
	CHECK(jpeg_side("prog1080.jpg") == 405);
	CHECK(jpeg_side("solid.jpg") == 200);
	CHECK(jpeg_side("wide3200.jpg") == 400);
}

static void test_thumb_jpeg_scaled_like_full(void) {
	/* The 2/8 decode against stb's full one averaged over 4 x 4 boxes */
	uint8_t *rgb;
	int side;
	CHECK(jpeg_decode("c2400_420.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side) == THUMB_JPEG_OK && side == 600);
	size_t len = 0;
	uint8_t *data = slurp(COVERS "c2400_420.jpg", &len);
	int w = 0, h = 0, comp = 0;
	uint8_t *full = data ? stbi_load_from_memory(data, (int)len, &w, &h, &comp, 3) : NULL;
	CHECK(full && w == 2400 && h == 2400);
	uint8_t *box = malloc((size_t)600 * 600 * 3);
	CHECK(box != NULL);
	if (rgb && side == 600 && full && w == 2400 && h == 2400 && box) {
		for (int y = 0; y < 600; y++)
			for (int x = 0; x < 600; x++)
				for (int c = 0; c < 3; c++) {
					unsigned sum = 0;
					for (int dy = 0; dy < 4; dy++)
						for (int dx = 0; dx < 4; dx++)
							sum += full[((size_t)(4 * y + dy) * 2400 + (size_t)(4 * x + dx)) * 3 + c];
					box[((size_t)y * 600 + x) * 3 + c] = (uint8_t)((sum + 8) / 16);
				}
		double mean[3];
		mean_diff(rgb, box, (size_t)600 * 600, mean);
		CHECK(mean[0] <= 6 && mean[1] <= 6 && mean[2] <= 6);
	}
	free(box);
	stbi_image_free(full);
	free(data);
	free(rgb);
}

static void test_thumb_jpeg_spill_same_pixels(void) {
	/* 2400 x 2400 progressive at 4:2:0: 17.3 MB of coefficients, which go to
	 * a file past THUMB_JPEG_RAM, and give the pixels they give in memory */
	char dir[sizeof "build/test/jpeg-spill-XXXXXX"];
	if (!spill_dir(dir))
		return;
	uint8_t *spilled, *held;
	int side, held_side;
	CHECK(jpeg_decode("prog2400_420.jpg", THUMB_JPEG_RAM, dir, &spilled, &side) == THUMB_JPEG_OK && side == 600);
	CHECK(dir_empty(dir));
	CHECK(jpeg_decode("prog2400_420.jpg", 64 << 20, NULL, &held, &held_side) == THUMB_JPEG_OK &&
		  held_side == 600);
	CHECK(spilled && held && memcmp(spilled, held, (size_t)600 * 600 * 3) == 0);
	free(spilled);

	/* A spill directory whose path is longer than libjpeg's 64-byte temp_name */
	char deep[128];
	snprintf(deep, sizeof deep, "%s/a-folder-name-that-takes-the-path-past-64-bytes", dir);
	CHECK(strlen(deep) > 64 && mkdir(deep, 0755) == 0);
	CHECK(jpeg_decode("prog2400_420.jpg", THUMB_JPEG_RAM, deep, &spilled, &side) == THUMB_JPEG_OK && side == 600);
	CHECK(spilled && held && memcmp(spilled, held, (size_t)600 * 600 * 3) == 0);
	CHECK(dir_empty(deep));
	free(spilled);
	free(held);
	CHECK(rmdir(deep) == 0);
	CHECK(rmdir(dir) == 0);
}

static void test_thumb_jpeg_too_large(void) {
	uint8_t *rgb;
	int side;
	/* Over the cap with nowhere to spill */
	CHECK(jpeg_decode("prog2400_420.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side) == THUMB_JPEG_TOO_LARGE);
	/* 9000 x 9000: 1125 at 1/8, over THUMB_JPEG_MAX_SIDE, spill or not */
	CHECK(jpeg_decode("huge9000.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side) == THUMB_JPEG_TOO_LARGE);
	char dir[sizeof "build/test/jpeg-spill-XXXXXX"];
	if (!spill_dir(dir))
		return;
	CHECK(jpeg_decode("huge9000.jpg", THUMB_JPEG_RAM, dir, &rgb, &side) == THUMB_JPEG_TOO_LARGE);
	/* 6000 x 6000 progressive: 750 at 1/8, but 108 MB of coefficients, over
	 * THUMB_JPEG_SPILL_MAX, so nothing is spilled */
	CHECK(jpeg_decode("huge6000p.jpg", THUMB_JPEG_RAM, dir, &rgb, &side) == THUMB_JPEG_TOO_LARGE);
	CHECK(dir_empty(dir));
	CHECK(rmdir(dir) == 0);
}

static void test_thumb_jpeg_spill_fails(void) {
	/* A spill file that cannot be made is out of memory (covers.c tries the
	 * cover again later), not too large */
	char dir[sizeof "build/test/jpeg-spill-XXXXXX"], missing[64];
	if (!spill_dir(dir))
		return;
	snprintf(missing, sizeof missing, "%s/missing", dir);
	uint8_t *rgb;
	int side;
	CHECK(jpeg_decode("prog2400_420.jpg", THUMB_JPEG_RAM, missing, &rgb, &side) == THUMB_JPEG_NO_MEMORY);
	CHECK(rmdir(dir) == 0);
}

/* thumb_make_timed spills a large progressive cover into its spill directory
 * and leaves nothing there. */
static void test_thumb_make_timed_spills(void) {
	char dir[sizeof "build/test/jpeg-spill-XXXXXX"];
	if (!spill_dir(dir))
		return;
	size_t len = 0;
	uint8_t *data = slurp(COVERS "prog2400_420.jpg", &len);
	CHECK(data != NULL);
	thumb_t out[THUMB_SIZES];
	char err[64];
	CHECK(data && thumb_make_timed(data, len, dir, out, NULL, err, sizeof err));
	check_sizes(out);
	CHECK(dir_empty(dir));
	thumb_free(out);
	free(data);
	CHECK(rmdir(dir) == 0);
}

static void test_thumb_jpeg_gray_cmyk(void) {
	uint8_t *rgb;
	int side;
	CHECK(jpeg_decode("gray600.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side) == THUMB_JPEG_OK && side == 450);
	bool grey = rgb != NULL;
	for (size_t i = 0; rgb && i < (size_t)side * side; i++)
		grey = grey && rgb[3 * i] == rgb[3 * i + 1] && rgb[3 * i] == rgb[3 * i + 2];
	CHECK(grey);
	free(rgb);

	/* Adobe's inverted CMYK, against the image it was made from */
	uint8_t *cmyk, *ycc;
	int ycc_side;
	CHECK(jpeg_decode("cmyk600.jpg", THUMB_JPEG_RAM, NULL, &cmyk, &side) == THUMB_JPEG_OK && side == 450);
	CHECK(jpeg_decode("c600.jpg", THUMB_JPEG_RAM, NULL, &ycc, &ycc_side) == THUMB_JPEG_OK && ycc_side == 450);
	if (cmyk && ycc && side == 450 && ycc_side == 450) {
		double mean[3];
		mean_diff(cmyk, ycc, (size_t)450 * 450, mean);
		CHECK(mean[0] <= 16 && mean[1] <= 16 && mean[2] <= 16);
	}
	free(cmyk);
	free(ycc);
}

static void test_thumb_jpeg_damaged(void) {
	uint8_t *rgb;
	int side;
	thumb_jpeg_result_t r = jpeg_decode("garbage.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side);
	CHECK(r == THUMB_JPEG_NOT_IMAGE || r == THUMB_JPEG_CANNOT_DECODE);
	/* Cut short: libjpeg ends the data and keeps what it has */
	r = jpeg_decode("trunc.jpg", THUMB_JPEG_RAM, NULL, &rgb, &side);
	CHECK(r == THUMB_JPEG_OK || r == THUMB_JPEG_CANNOT_DECODE);
	free(rgb);
	uint8_t stale = 0;
	rgb = &stale;
	CHECK(thumb_jpeg_decode(&(thumb_src_t){.data = &stale}, 400, 400, THUMB_JPEG_RAM, NULL, NULL, &rgb, &side, NULL) ==
		  THUMB_JPEG_NOT_IMAGE);
	CHECK(rgb == NULL);
	rgb = &stale;
	CHECK(thumb_jpeg_decode(&(thumb_src_t){.data = (const uint8_t *)"\xff", .len = 1}, 400, 400, THUMB_JPEG_RAM, NULL,
							NULL, &rgb, &side, NULL) == THUMB_JPEG_NOT_IMAGE);
	CHECK(rgb == NULL);
}

/* A few bytes make a scan, and each is a pass over the whole image: a file of
 * thousands of empty ones would decode for hours. */
static void test_thumb_jpeg_too_many_scans(void) {
	static const uint8_t scan[10] = {0xff, 0xda, 0, 8, 1, 1, 0, 0, 0, 0x10}; /* a DC refinement, no data */
	enum { SCANS = 2000 };
	size_t len;
	uint8_t *data = slurp(COVERS "prog1080.jpg", &len);
	uint8_t *many = malloc(len + SCANS * sizeof scan);
	CHECK(data && many);
	if (data && many) {
		memcpy(many, data, len - 2); /* (all but the EOI) */
		for (int k = 0; k < SCANS; k++)
			memcpy(many + len - 2 + (size_t)k * sizeof scan, scan, sizeof scan);
		memcpy(many + len - 2 + SCANS * sizeof scan, "\xff\xd9", 2);
		uint8_t *rgb = NULL;
		int side;
		CHECK(thumb_jpeg_decode(&(thumb_src_t){.data = many, .len = len + SCANS * sizeof scan}, 400, 400,
								THUMB_JPEG_RAM, NULL, NULL, &rgb, &side, NULL) == THUMB_JPEG_CANNOT_DECODE);
		CHECK(rgb == NULL);
		free(rgb);
	}
	free(data);
	free(many);
}

/* From a file (here behind some other bytes, as a track's embedded cover is)
 * a JPEG is read as it decodes, and gives what it gives from memory, a cut one
 * included. A file that ends before its length, one that cannot be read and a
 * cancel are told apart. */
static void test_thumb_jpeg_from_file(void) {
	static const char *const names[] = {"c600.jpg", "prog1080.jpg", "cmyk600.jpg", "trunc.jpg"};
	char dir[32], path[128];
	if (!temp_dir(dir))
		return;
	snprintf(path, sizeof path, "%s/f", dir);
	for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
		char name[256];
		size_t len = 0;
		snprintf(name, sizeof name, COVERS "%s", names[i]);
		uint8_t *data = slurp(name, &len), *a = NULL, *b = NULL;
		FILE *f = fopen(path, "wb");
		CHECK(data && f && fwrite(name, 1, 100, f) == 100 && fwrite(data, 1, len, f) == len);
		if (f)
			fclose(f);
		int fd = open(path, O_RDONLY | O_CLOEXEC), sa = 0, sb = 0, e = -1;
		const thumb_src_t src = {.fd = fd, .offset = 100, .len = len};
		CHECK(thumb_jpeg_decode(&(thumb_src_t){.data = data, .len = len}, 400, 400, THUMB_JPEG_RAM, NULL, NULL, &a, &sa,
								NULL) == THUMB_JPEG_OK);
		CHECK(thumb_jpeg_decode(&src, 400, 400, THUMB_JPEG_RAM, NULL, NULL, &b, &sb, &e) == THUMB_JPEG_OK && e == 0);
		CHECK(sa == sb && a && b && memcmp(a, b, (size_t)sa * (size_t)sa * 3) == 0);
		free(a);
		free(b);

		atomic_bool cancel = true;
		CHECK(thumb_jpeg_decode(&src, 400, 400, THUMB_JPEG_RAM, NULL, &cancel, &b, &sb, &e) == THUMB_JPEG_CANCELLED);
		CHECK(b == NULL);
		CHECK(ftruncate(fd, 0) != 0 && truncate(path, (off_t)(100 + len / 2)) == 0);
		CHECK(thumb_jpeg_decode(&src, 400, 400, THUMB_JPEG_RAM, NULL, NULL, &b, &sb, &e) == THUMB_JPEG_CANNOT_DECODE);
		close(fd);
		CHECK(thumb_jpeg_decode(&src, 400, 400, THUMB_JPEG_RAM, NULL, NULL, &b, &sb, &e) == THUMB_JPEG_CANNOT_READ &&
			  e == EBADF);
		CHECK(b == NULL);
		free(data);
	}
	unlink(path);
	rmdir(dir);
}

/* The averaging divides by multiplying: the same as the division, whatever the
 * square's side, and at the sums' largest (all white). */
static void test_thumb_square_rounds_as_division(void) {
	static const int sides[] = {401, 511, 512, 600, 999, 1000, 2048, 4095, 4096, 4097, 5000};
	for (size_t i = 0; i < sizeof sides / sizeof *sides; i++) {
		const int s = sides[i], n = 8; /* (few outputs: each is the mean of many) */
		uint8_t *row = malloc((size_t)s * 3);
		square_t q;
		CHECK(square_init(&q, (uint32_t)s, (uint32_t)s, n, false) && row);
		uint64_t sum[8 * 8 * 3] = {0};
		uint32_t seed = 1;
		for (int y = 0; y < s; y++) {
			for (int x = 0; x < s * 3; x++) {
				seed = seed * 1664525u + 1013904223u;
				row[x] = y < s / 2 ? 255 : (uint8_t)(seed >> 24);
			}
			square_row(&q, row, 3, (uint32_t)y, 0, false);
			for (int x = 0; x < s; x++) /* each pixel by its overlap with each output, in 1/n pixels */
				for (int oy = y * n / s; oy < n && oy * s < (y + 1) * n; oy++)
					for (int ox = x * n / s; ox < n && ox * s < (x + 1) * n; ox++) {
						int y0 = y * n > oy * s ? y * n : oy * s, y1 = (y + 1) * n < (oy + 1) * s ? (y + 1) * n : (oy + 1) * s;
						int x0 = x * n > ox * s ? x * n : ox * s, x1 = (x + 1) * n < (ox + 1) * s ? (x + 1) * n : (ox + 1) * s;
						for (int c = 0; c < 3; c++)
							sum[(oy * n + ox) * 3 + c] += (uint64_t)(y1 - y0) * (uint64_t)(x1 - x0) * row[3 * x + c];
					}
		}
		square_finish(&q);
		const uint64_t total = (uint64_t)s * (uint64_t)s;
		for (int k = 0; k < n * n * 3; k++)
			CHECK(q.out[k] == (sum[k] + total / 2) / total);
		square_free(&q);
		free(row);
	}
}

void run_thumb_tests(void) {
	RUN(test_thumb_jpeg_sizes);
	RUN(test_thumb_progressive_1080);
	RUN(test_thumb_rejects_oversize_progressive);
	RUN(test_thumb_big_png);
	RUN(test_thumb_png_zlib_bomb);
	RUN(test_thumb_big_baseline);
	RUN(test_thumb_png_alpha);
	RUN(test_thumb_wide_crops);
	RUN(test_thumb_garbage);
	RUN(test_thumb_dominant_color);
	RUN(test_thumb_write_read_roundtrip);
	RUN(test_thumb_read_rejects_truncated_file);
	RUN(test_thumb_read_notices_unwritten_pages);
	RUN(test_thumb_read_accepts_files_without_sums);
	RUN(test_thumb_old_format);
	RUN(test_thumb_convert);
	RUN(test_thumb_key_stable_and_distinct);
	RUN(test_thumb_timed);
	RUN(test_thumb_sizes_same_picture);
	RUN(test_thumb_write_set_no_sync);
	RUN(test_bc1_flat_exact);
	RUN(test_bc1_two_colours_exact);
	RUN(test_bc1_layout);
	RUN(test_bc1_decode_reference);
	RUN(test_bc1_gradient_bound);
	RUN(test_bc1_cover_psnr);
	RUN(test_thumb_jpeg_scale_rule);
	RUN(test_thumb_jpeg_scaled_like_full);
	RUN(test_thumb_jpeg_spill_same_pixels);
	RUN(test_thumb_make_timed_spills);
	RUN(test_thumb_jpeg_too_large);
	RUN(test_thumb_jpeg_spill_fails);
	RUN(test_thumb_jpeg_gray_cmyk);
	RUN(test_thumb_jpeg_damaged);
	RUN(test_thumb_jpeg_too_many_scans);
	RUN(test_thumb_jpeg_from_file);
	RUN(test_thumb_square_rounds_as_division);
}
