#include "src/decoders/mp4.h"
#include "test.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FIX "build/fixtures/"

typedef struct {
	FILE *f;
	mp4_t *m;
	char err[160];
} opened_t;

static opened_t open_fix(const char *name) {
	opened_t o = {0};
	char path[256];
	snprintf(path, sizeof path, FIX "%s", name);
	o.f = fopen(path, "rb");
	CHECK(o.f != NULL);
	if (o.f)
		o.m = mp4_open(o.f, o.err, sizeof o.err);
	return o;
}

static void close_fix(opened_t *o) {
	if (o->m)
		mp4_close(o->m);
	if (o->f)
		fclose(o->f);
}

#define PACKETS_MAX 256

typedef struct {
	uint32_t n;
	unsigned duration[PACKETS_MAX], size[PACKETS_MAX];
} packets_t;

/* A fixture's audio packets as ffprobe reads them, in the track's own time: what an encoder writes changes with
 * ffmpeg's version, so no test has those numbers typed in. */
static bool probe_packets(const char *name, packets_t *p) {
	char cmd[512], line[128];
	snprintf(cmd, sizeof cmd,
			 "ffprobe -v error -ignore_editlist 1 -select_streams a:0 -show_entries packet=duration,size "
			 "-of csv=p=0 " FIX "%s", name);
	p->n = 0;
	FILE *f = popen(cmd, "r");
	if (!f)
		return false;
	bool ok = true;
	while (fgets(line, sizeof line, f)) {
		if (p->n < PACKETS_MAX && sscanf(line, "%u,%u", &p->duration[p->n], &p->size[p->n]) == 2)
			p->n++;
		else
			ok = false;
	}
	return pclose(f) == 0 && ok && p->n > 0;
}

/* aac_44k.m4a's sample count, for the files made from it. */
static uint32_t whole_count(void) {
	opened_t o = open_fix("aac_44k.m4a");
	uint32_t n = o.m ? mp4_sample_count(o.m) : 0;
	close_fix(&o);
	return n;
}

static uint64_t udiff(uint64_t a, uint64_t b) {
	return a > b ? a - b : b - a;
}

static void test_mp4_parses_aac(void) {
	opened_t o = open_fix("aac_44k.m4a");
	CHECK(o.m != NULL);
	if (!o.m) {
		fprintf(stderr, "mp4_open: %s\n", o.err);
		close_fix(&o);
		return;
	}
	CHECK(mp4_timescale(o.m) == 44100);
	CHECK(mp4_channels(o.m) == 2);
	size_t asc_len = 0;
	const uint8_t *asc = mp4_asc(o.m, &asc_len);
	CHECK(asc != NULL && asc_len >= 2);
	if (asc && asc_len >= 2)
		CHECK(asc[0] == 0x12 && asc[1] == 0x10); /* AAC-LC, 44100 Hz, stereo */
	uint32_t n = mp4_sample_count(o.m);
	CHECK(n > 80);
	packets_t want;
	bool probed = probe_packets("aac_44k.m4a", &want);
	CHECK(probed);
	if (!probed) {
		close_fix(&o);
		return;
	}
	CHECK(n == want.n);
	uint64_t time = 0, bytes = 0;
	bool durations = true, times = true;
	for (uint32_t i = 0; i < want.n; i++) {
		durations = durations && mp4_sample_duration(o.m, i) == want.duration[i];
		times = times && mp4_sample_time(o.m, i) == time;
		time += want.duration[i];
		bytes += want.size[i];
	}
	CHECK(durations);
	CHECK(times);
	CHECK(mp4_sample_duration(o.m, n) == 0);
	CHECK(mp4_sample_time(o.m, n) == time);

	/* The first sample's size from stsz; too small a buffer fails and
	 * reports the size. */
	uint8_t buf[2048];
	size_t len = 0;
	CHECK(!mp4_read_sample(o.m, 0, buf, 100, &len) && len == want.size[0]);
	CHECK(mp4_read_sample(o.m, 0, buf, sizeof buf, &len) && len == want.size[0]);
	CHECK(!mp4_read_sample(o.m, n, buf, sizeof buf, &len));
	/* Every sample reads, in order and backwards, and the sizes add up to
	 * the mdat payload (one chunk right after the mdat header at 36). */
	uint64_t total = 0;
	uint32_t largest = 0;
	bool all = true, sizes = true;
	for (uint32_t i = 0; i < n && i < want.n; i++) {
		all = all && mp4_read_sample(o.m, i, buf, sizeof buf, &len);
		sizes = sizes && len == want.size[i];
		if (want.size[i] > largest)
			largest = want.size[i];
		total += len;
	}
	CHECK(all);
	CHECK(sizes);
	CHECK(total == bytes);
	CHECK(mp4_max_sample_size(o.m) >= largest && mp4_max_sample_size(o.m) <= sizeof buf);
	uint8_t first[2048];
	size_t first_len = 0;
	CHECK(mp4_read_sample(o.m, 0, first, sizeof first, &first_len));
	CHECK(mp4_read_sample(o.m, n - 1, buf, sizeof buf, &len));
	CHECK(mp4_read_sample(o.m, 0, buf, sizeof buf, &len) && len == first_len && memcmp(buf, first, len) == 0);
	close_fix(&o);
}

static void test_mp4_trim_from_elst(void) {
	opened_t o = open_fix("aac_44k.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		mp4_trim_t t = mp4_trim(o.m);
		CHECK(t.priming == 1024); /* the edit list's media_time */
		CHECK(udiff(t.valid, 88200) <= 1024);
		CHECK(t.valid == 88200);
	}
	close_fix(&o);

	/* A version 1 edit list whose duration is in a 1000 Hz movie timescale:
	 * 1000 units are 44100 frames. */
	o = open_fix("varied.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		mp4_trim_t t = mp4_trim(o.m);
		CHECK(t.priming == 1024 && t.valid == 44100);
	}
	close_fix(&o);

	/* The album split: each part trims to exactly its cut length. */
	const char *names[] = {"album_aac_1.m4a", "album_aac_2.m4a", "album_aac_3.m4a"};
	const uint64_t lens[] = {41322, 88685 - 41322, 132300 - 88685};
	for (int k = 0; k < 3; k++) {
		o = open_fix(names[k]);
		CHECK(o.m != NULL);
		if (o.m) {
			mp4_trim_t t = mp4_trim(o.m);
			CHECK(t.priming == 1024 && t.valid == lens[k]);
			CHECK(mp4_sample_time(o.m, mp4_sample_count(o.m)) >= t.priming + t.valid);
		}
		close_fix(&o);
	}
}

static void test_mp4_trim_from_itunsmpb(void) {
	opened_t o = open_fix("aac_smpb.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		mp4_trim_t t = mp4_trim(o.m);
		CHECK(t.priming == 2112 && t.valid == 85000);
	}
	close_fix(&o);
}

static void test_mp4_itunsmpb_other_mean_ignored(void) {
	opened_t o = open_fix("aac_smpb_alt.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		mp4_trim_t t = mp4_trim(o.m);
		CHECK(t.priming == 0 && t.valid == 0);
	}
	close_fix(&o);
}

static void test_mp4_no_trim_info(void) {
	opened_t o = open_fix("aac_notrim.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		mp4_trim_t t = mp4_trim(o.m);
		CHECK(t.priming == 0 && t.valid == 0);
		CHECK(mp4_sample_count(o.m) == whole_count());
	}
	close_fix(&o);
}

static void check_chapters(const char *name, const char *const titles[3], const uint64_t starts[3]) {
	opened_t o = open_fix(name);
	CHECK(o.m != NULL);
	if (!o.m) {
		fprintf(stderr, "%s: %s\n", name, o.err);
		close_fix(&o);
		return;
	}
	const mp4_chapter_t *ch = NULL;
	size_t n = mp4_chapters(o.m, &ch);
	CHECK(n == 3 && ch != NULL);
	for (size_t i = 0; i < n && i < 3; i++) {
		CHECK(udiff(ch[i].start_ms, starts[i]) <= 25);
		if (strcmp(ch[i].title, titles[i]) != 0) {
			fprintf(stderr, "%s: chapter %zu title '%s', want '%s'\n", name, i, ch[i].title, titles[i]);
			CHECK(!"chapter title");
		}
	}
	close_fix(&o);
}

static const char *const one_two_three[3] = {"One", "Two", "Three"};
static const uint64_t book_starts[3] = {0, 2000, 4000};
static const uint64_t varied_starts[3] = {0, 20000, 35000};

static void test_mp4_chapters_chpl(void) {
	check_chapters("aac_22k.m4b", one_two_three, book_starts);
	/* chpl agrees with the track in count, so its own titles win. */
	check_chapters("varied_chpl.m4a", (const char *const[3]){"Alpha", "Beta", "Gamma"}, varied_starts);
}

static void test_mp4_chapters_qt_track(void) {
	check_chapters("aac_22k_qtchap.m4b", one_two_three, book_starts);
	/* chpl (2 entries) disagrees with the track (3): the track wins; its
	 * second title is UTF-16 with a byte order mark. */
	check_chapters("varied.m4a", (const char *const[3]){"Intro", "Middle", "\xc3\x9cnd"}, varied_starts);

	opened_t o = open_fix("aac_44k.m4a");
	const mp4_chapter_t *ch = NULL;
	CHECK(o.m && mp4_chapters(o.m, &ch) == 0);
	close_fix(&o);
}

static void test_mp4_sample_at_time(void) {
	/* Constant stts: 1,600,000 x 1024. */
	opened_t o = open_fix("big.m4b");
	CHECK(o.m != NULL);
	if (o.m) {
		CHECK(mp4_sample_at_time(o.m, 0) == 0);
		CHECK(mp4_sample_at_time(o.m, 1023) == 0);
		CHECK(mp4_sample_at_time(o.m, 1024) == 1);
		CHECK(mp4_sample_at_time(o.m, 1024ull * 1234567 + 77) == 1234567);
		CHECK(mp4_sample_at_time(o.m, 1024ull * 1599999 + 1023) == 1599999);
		CHECK(mp4_sample_at_time(o.m, 1024ull * 1600000) == 1600000);
		CHECK(mp4_sample_at_time(o.m, UINT64_MAX) == 1600000);
		CHECK(mp4_sample_time(o.m, 1234567) == 1024ull * 1234567);
		CHECK(mp4_sample_duration(o.m, 1599999) == 1024);
	}
	close_fix(&o);

	/* Varied stts: 10 x 1024, 5 x 2048, 3 x 512, 23 x 1024. */
	o = open_fix("varied.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		CHECK(mp4_sample_count(o.m) == 41);
		const struct {
			uint64_t t;
			uint32_t i;
		} cases[] = {{0, 0}, {10239, 9}, {10240, 10}, {12287, 10}, {12288, 11}, {20479, 14}, {20480, 15},
					 {22015, 17}, {22016, 18}, {44543, 39}, {44544, 40}, {45567, 40}, {45568, 41}};
		for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++)
			if (mp4_sample_at_time(o.m, cases[k].t) != cases[k].i) {
				fprintf(stderr, "sample_at_time(%llu) = %u, want %u\n", (unsigned long long)cases[k].t,
						mp4_sample_at_time(o.m, cases[k].t), cases[k].i);
				CHECK(!"sample_at_time");
			}
		CHECK(mp4_sample_duration(o.m, 9) == 1024 && mp4_sample_duration(o.m, 10) == 2048);
		CHECK(mp4_sample_duration(o.m, 17) == 512 && mp4_sample_duration(o.m, 18) == 1024);
		CHECK(mp4_sample_time(o.m, 15) == 20480 && mp4_sample_time(o.m, 18) == 22016);
		CHECK(mp4_sample_time(o.m, 41) == 45568);
	}
	close_fix(&o);
}

/* varied.m4a's chunks are out of order with junk between them, over three
 * stsc runs: every sample must still come from the right bytes. */
static void test_mp4_scattered_chunks(void) {
	opened_t o = open_fix("varied.m4a");
	CHECK(o.m != NULL);
	if (!o.m) {
		close_fix(&o);
		return;
	}
	uint8_t buf[128];
	bool ok = true;
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t k = 0; k < 41; k++) {
			uint32_t i = pass ? 40 - k : k;
			size_t len = 0;
			size_t want = 10 + (i * 37) % 50;
			if (!mp4_read_sample(o.m, i, buf, sizeof buf, &len) || len != want) {
				ok = false;
				continue;
			}
			for (size_t b = 0; b < len; b++)
				ok = ok && buf[b] == i;
		}
	CHECK(ok);
	close_fix(&o);
}

static void test_mp4_truncated(void) {
	opened_t o = open_fix("aac_truncated.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		uint8_t buf[2048];
		size_t len;
		uint32_t n = mp4_sample_count(o.m);
		CHECK(n == whole_count());
		CHECK(mp4_read_sample(o.m, 0, buf, sizeof buf, &len));
		CHECK(!mp4_read_sample(o.m, n - 1, buf, sizeof buf, &len));
		/* A failed read leaves the stream usable. */
		CHECK(mp4_read_sample(o.m, 1, buf, sizeof buf, &len));
	} else {
		fprintf(stderr, "aac_truncated.m4a: %s\n", o.err);
	}
	close_fix(&o);
}

/* The samples of `name` (count of them, or all of aac_44k.m4a's when 0) are
 * aac_44k.m4a's: the same sizes, bytes and times. */
static void check_same_samples(const char *name, uint32_t count) {
	opened_t ref = open_fix("aac_44k.m4a"), o = open_fix(name);
	CHECK(ref.m != NULL && o.m != NULL);
	if (!ref.m || !o.m) {
		fprintf(stderr, "%s: %s\n", name, o.err);
		close_fix(&o);
		close_fix(&ref);
		return;
	}
	uint32_t n = count ? count : mp4_sample_count(ref.m);
	CHECK(mp4_sample_count(o.m) == n);
	bool same = true;
	for (uint32_t i = 0; i < n; i++) {
		uint8_t a[2048], b[2048];
		size_t la = 0, lb = 0;
		same = same && mp4_read_sample(ref.m, i, a, sizeof a, &la) && mp4_read_sample(o.m, i, b, sizeof b, &lb) &&
			   la == lb && memcmp(a, b, la) == 0 && mp4_sample_time(o.m, i) == mp4_sample_time(ref.m, i) &&
			   mp4_sample_duration(o.m, i) == mp4_sample_duration(ref.m, i);
	}
	CHECK(same);
	if (!count)
		CHECK(mp4_sample_time(o.m, n) == mp4_sample_time(ref.m, n));
	CHECK(mp4_max_sample_size(o.m) == mp4_max_sample_size(ref.m));
	close_fix(&o);
	close_fix(&ref);
}

/* A fragmented file plays its moofs' samples, after any in the moov. */
static void test_mp4_fragmented(void) {
	check_same_samples("aac_frag.m4a", 0);
	check_same_samples("aac_frag_base.m4a", 0);
	check_same_samples("aac_frag_moov.m4a", 0);
	check_same_samples("aac_frag_junk.m4a", 0); /* trailing junk ends the fragments */
}

/* A fragmented download cut inside an mdat keeps the samples of its whole
 * moofs, and those cut short fail to read. */
static void test_mp4_fragmented_truncated(void) {
	opened_t o = open_fix("aac_frag_truncated.m4a");
	CHECK(o.m != NULL);
	if (o.m) {
		uint8_t buf[2048];
		size_t len;
		uint32_t n = mp4_sample_count(o.m);
		CHECK(n > 0 && n < whole_count());
		CHECK(mp4_read_sample(o.m, 0, buf, sizeof buf, &len));
		CHECK(!mp4_read_sample(o.m, n - 1, buf, sizeof buf, &len));
	} else {
		fprintf(stderr, "aac_frag_truncated.m4a: %s\n", o.err);
	}
	close_fix(&o);
}

static void put_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* A trun of default-size samples whose count no box bounds (aac_frag.m4a's
 * first, made 4.19 M samples with no per-sample fields, the rest of it a free
 * box) holds only as many as the file has room for: the tables stay small. */
static void test_mp4_trun_count_bounded(void) {
	FILE *src = fopen(FIX "aac_frag.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	static uint8_t file[1 << 17];
	size_t n = fread(file, 1, sizeof file, src);
	fclose(src);
	uint8_t *trun = NULL;
	for (size_t k = 4; !trun && k + 16 <= n; k++)
		if (memcmp(file + k, "trun", 4) == 0)
			trun = file + k - 4;
	uint32_t len = trun ? (uint32_t)trun[0] << 24 | (uint32_t)trun[1] << 16 | (uint32_t)trun[2] << 8 | trun[3] : 0;
	CHECK(trun && n < sizeof file && len > 28 && (trun[11] & 1)); /* a data offset */
	if (!trun || len <= 28)
		return;
	put_be32(trun, 20);
	put_be32(trun + 8, 0x000001);  /* the data offset alone */
	put_be32(trun + 12, 0x3fef30); /* samples */
	put_be32(trun + 20, len - 20);
	memcpy(trun + 24, "free", 4);
	FILE *f = fmemopen(file, n, "rb");
	char err[160] = "";
	mp4_t *m = f ? mp4_open(f, err, sizeof err) : NULL;
	CHECK(m != NULL);
	if (m) {
		CHECK(mp4_sample_count(m) < 1000);
		CHECK(mp4_bytes_allocated(m) < 64 * 1024);
		mp4_close(m);
	} else {
		fprintf(stderr, "trun: %s\n", err);
	}
	if (f)
		fclose(f);
}

/* A fragmented file past 2 M samples, where doubling its size table would pass
 * the 8 MiB cap: aac_frag.m4a with its first trun made 3.5 M one-byte samples
 * of the default size (the tfhd's), the file grown with a free box to hold
 * them. It opens, every sample there, under the cap. */
static void test_mp4_fragmented_past_doubling(void) {
	enum { N = 3500000 };
	FILE *src = fopen(FIX "aac_frag.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	size_t cap = (1 << 17) + 8 + N;
	uint8_t *file = calloc(1, cap);
	size_t n = file ? fread(file, 1, 1 << 17, src) : 0;
	fclose(src);
	uint8_t *trun = NULL, *tfhd = NULL;
	for (size_t k = 4; file && !trun && k + 32 <= n; k++) {
		if (!tfhd && memcmp(file + k, "tfhd", 4) == 0)
			tfhd = file + k - 4;
		if (memcmp(file + k, "trun", 4) == 0)
			trun = file + k - 4;
	}
	uint32_t len = trun ? (uint32_t)trun[0] << 24 | (uint32_t)trun[1] << 16 | (uint32_t)trun[2] << 8 | trun[3] : 0;
	/* the tfhd: version and flags (a default duration and size), track, duration, size */
	CHECK(tfhd && trun && n < (1 << 17) && len > 28 && (trun[11] & 1) && tfhd[11] == 0x38);
	if (!tfhd || !trun || len <= 28 || tfhd[11] != 0x38) {
		free(file);
		return;
	}
	put_be32(tfhd + 20, 1);       /* default size: 1 byte */
	put_be32(trun, 20);
	put_be32(trun + 8, 0x000001); /* the data offset alone */
	put_be32(trun + 12, N);
	put_be32(trun + 20, len - 20);
	memcpy(trun + 24, "free", 4);
	put_be32(file + n, 8 + N); /* room for the samples' bytes */
	memcpy(file + n + 4, "free", 4);
	FILE *f = fmemopen(file, n + 8 + N, "rb");
	char err[160] = "";
	mp4_t *m = f ? mp4_open(f, err, sizeof err) : NULL;
	CHECK(m != NULL);
	if (m) {
		uint32_t total = mp4_sample_count(m);
		CHECK(total > N && total < N + 100); /* and the other fragments' few */
		CHECK(mp4_bytes_allocated(m) <= 8u << 20);
		uint8_t s[1024];
		size_t got = 0;
		CHECK(mp4_read_sample(m, N - 1, s, sizeof s, &got) && got == 1);
		CHECK(mp4_sample_time(m, N) == 1024ull * N);
		mp4_close(m);
	} else {
		fprintf(stderr, "fragmented: %s\n", err);
	}
	if (f)
		fclose(f);
	free(file);
}

static void test_mp4_no_moov(void) {
	opened_t o = open_fix("aac_nomoov.m4a");
	CHECK(o.m == NULL);
	CHECK(strstr(o.err, "moov") != NULL);
	close_fix(&o);
}

/* A malformed box outside the audio track (a tag item, a track of another
 * kind, here placed before the audio track) is not the audio's problem: the
 * file opens as it does without that box. */
static void test_mp4_bad_box_outside_audio_ignored(void) {
	opened_t ref = open_fix("aac_44k.m4a");
	CHECK(ref.m != NULL);
	const char *names[] = {"aac_bad_ilst.m4a", "aac_bad_trak.m4a"};
	for (size_t k = 0; k < 2; k++) {
		opened_t o = open_fix(names[k]);
		CHECK(o.m != NULL);
		if (!o.m)
			fprintf(stderr, "%s: %s\n", names[k], o.err);
		if (o.m && ref.m) {
			CHECK(mp4_sample_count(o.m) == mp4_sample_count(ref.m));
			CHECK(mp4_timescale(o.m) == mp4_timescale(ref.m));
			mp4_trim_t a = mp4_trim(o.m), b = mp4_trim(ref.m);
			CHECK(a.priming == b.priming && a.valid == b.valid);
			const mp4_chapter_t *ch;
			CHECK(mp4_chapters(o.m, &ch) == 0);
		}
		close_fix(&o);
	}
	close_fix(&ref);
}

/* In the audio track's own tables it is fatal, with the reason. */
static void test_mp4_bad_audio_stsz_fails(void) {
	opened_t o = open_fix("aac_bad_stsz.m4a");
	CHECK(o.m == NULL);
	CHECK(strstr(o.err, "sample size table") != NULL);
	close_fix(&o);
}

static void test_mp4_rejects_other_files(void) {
	const char *names[] = {"s16_48k.wav", "tone.mp3", "s16_48k.flac"};
	for (size_t k = 0; k < 3; k++) {
		opened_t o = open_fix(names[k]);
		CHECK(o.m == NULL && o.err[0] != '\0');
		close_fix(&o);
	}
}

/* One mp4_open gives what the tag readers find on walks of their own: the
 * codec, and the gain of mp4_read_gain, a file whose tags are cut short or
 * malformed included (no gain from either). f itself is not read. */
static void test_mp4_open_gives_gain(void) {
	static const char *const files[] = {"aac_44k.m4a", "rg_tagged.m4a", "rg_hydrogen.m4a", "alac_rg.m4a",
										"tagged.m4a", "aac_bad_ilst.m4a", "badutf8.m4a", "layout.m4a"};
	int gains = 0;
	for (size_t k = 0; k < sizeof files / sizeof *files; k++) {
		opened_t o = open_fix(files[k]);
		CHECK(o.m != NULL);
		if (!o.m) {
			close_fix(&o);
			continue;
		}
		CHECK(ftello(o.f) == 0);
		CHECK(mp4_codec(o.m) == (strncmp(files[k], "alac", 4) == 0 ? MP4_CODEC_ALAC : MP4_CODEC_AAC));
		media_gain_t got = mp4_gain(o.m), want;
		mp4_read_gain(o.f, &want);
		CHECK(memcmp(&got, &want, sizeof got) == 0);
		gains += !isnan(got.track_db);
		close_fix(&o);
	}
	CHECK(gains >= 3);
}

static void test_mp4_alac_track(void) {
	opened_t o = open_fix("alac_s24_96k.m4a");
	CHECK(o.m != NULL);
	if (!o.m) {
		fprintf(stderr, "mp4_open: %s\n", o.err);
		close_fix(&o);
		return;
	}
	CHECK(mp4_codec(o.m) == MP4_CODEC_ALAC);
	CHECK(mp4_timescale(o.m) == 96000 && mp4_channels(o.m) == 2);
	size_t len = 0;
	const uint8_t *c = mp4_alac_cookie(o.m, &len);
	CHECK(c != NULL && len >= 24);
	if (c && len >= 24) /* frameLength 4096, bitDepth 24, numChannels 2 */
		CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0x10 && c[3] == 0 && c[5] == 24 && c[9] == 2);
	mp4_asc(o.m, &len);
	CHECK(len == 0);
	CHECK(mp4_sample_time(o.m, mp4_sample_count(o.m)) == 96000);
	close_fix(&o);

	o = open_fix("aac_44k.m4a");
	CHECK(o.m != NULL && mp4_codec(o.m) == MP4_CODEC_AAC);
	if (o.m) {
		mp4_alac_cookie(o.m, &len);
		CHECK(len == 0);
	}
	close_fix(&o);
}

/* Sample sizes are kept as 16 bits: a larger one is refused at open. */
static void test_mp4_sample_too_large(void) {
	opened_t o = open_fix("alac_big_sample.m4a");
	CHECK(o.m == NULL);
	CHECK(strstr(o.err, "sample too large") != NULL);
	close_fix(&o);
}

static double now_s(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* A big.m4b-layout book (make_big_mp4.py): opens fast, under 4 MB, with the
 * generator's sizes, times and end marker. */
static size_t check_big(const char *name) {
	double t0 = now_s();
	opened_t o = open_fix(name);
	double dt = now_s() - t0;
	CHECK(o.m != NULL);
	if (!o.m) {
		fprintf(stderr, "%s: %s\n", name, o.err);
		close_fix(&o);
		return SIZE_MAX;
	}
	size_t peak = mp4_bytes_allocated(o.m);
	printf("mp4: %s opened in %.3f s, peak %zu bytes\n", name, dt, mp4_bytes_allocated(o.m));
	CHECK(dt < 1.5);
	CHECK(mp4_sample_count(o.m) == 1600000);
	CHECK(mp4_timescale(o.m) == 22050);
	CHECK(mp4_bytes_allocated(o.m) < 4u * 1024 * 1024);
	/* The generator's size, and its marker byte at the very end of the file:
	 * the last sample's offset accounts for every chunk and gap before it. */
	uint32_t last = 1600000 - 1;
	size_t want = 100 + (size_t)((uint64_t)last * 7919 % 301);
	uint8_t buf[512];
	size_t len = 0;
	CHECK(mp4_read_sample(o.m, last, buf, sizeof buf, &len));
	CHECK(len == want);
	CHECK(len > 0 && buf[len - 1] == 0xab);
	CHECK(mp4_max_sample_size(o.m) == UINT16_MAX); /* a long track's sizes are not read at open */
	CHECK(mp4_read_sample(o.m, 800000, buf, sizeof buf, &len) && len == 100 + (size_t)(800000ull * 7919 % 301));
	CHECK(mp4_sample_time(o.m, last) == 1024ull * last);
	CHECK(mp4_sample_duration(o.m, last) == 1024);
	CHECK(mp4_sample_at_time(o.m, 1024ull * last + 5) == last);
	CHECK(mp4_sample_time(o.m, 1600000) == 1024ull * 1600000);
	close_fix(&o);
	return peak;
}

static size_t big_peak = SIZE_MAX;

static void test_mp4_large_sample_table(void) {
	big_peak = check_big("big.m4b");
}

/* Memory follows the distinct runs, not the raw entries: one stts entry per
 * sample, or one stsc entry per chunk, costs no more than big.m4b's merged
 * tables (within 16 KB). */
static void test_mp4_unmerged_stts(void) {
	size_t peak = check_big("big_unmerged_stts.m4b");
	CHECK(big_peak != SIZE_MAX && peak <= big_peak + 16384);
}

static void test_mp4_unmerged_stsc(void) {
	size_t peak = check_big("big_unmerged_stsc.m4b");
	CHECK(big_peak != SIZE_MAX && peak <= big_peak + 16384);
}

/* --- a 100-hour book, written here --------------------------------------- */

/* Boxes written to f, each size filled in as it closes. */
typedef struct {
	FILE *f;
	off_t open[8];
	int depth;
} boxw_t;

static void bw_bytes(boxw_t *w, const void *p, size_t n) {
	fwrite(p, 1, n, w->f);
}

static void bw_u32(boxw_t *w, uint32_t v) {
	uint8_t b[4];
	put_be32(b, v);
	bw_bytes(w, b, 4);
}

static void bw_open(boxw_t *w, const char *type) {
	w->open[w->depth++] = ftello(w->f);
	bw_u32(w, 0);
	bw_bytes(w, type, 4);
}

static void bw_full(boxw_t *w, const char *type) {
	bw_open(w, type);
	bw_u32(w, 0); /* version 0, no flags */
}

static void bw_close(boxw_t *w) {
	off_t at = w->open[--w->depth], end = ftello(w->f);
	fseeko(w->f, at, SEEK_SET);
	bw_u32(w, (uint32_t)(end - at));
	fseeko(w->f, end, SEEK_SET);
}

static void bw_zeros(boxw_t *w, size_t n) {
	static const uint8_t z[128];
	bw_bytes(w, z, n);
}

#define BOOK_SAMPLES 15503906u /* 100 hours of 1024-frame AAC at 44.1 kHz */
#define BOOK_PER_CHUNK 43
#define BOOK_MDAT 28 /* the samples' start: after the ftyp (20) and the mdat's header */

static uint32_t book_size(uint32_t i) {
	return 4 + i % 7;
}

static uint64_t book_offset(uint32_t i) { /* sum of book_size over [0, i) */
	uint64_t r = i % 7;
	return BOOK_MDAT + 4ull * i + 21ull * (i / 7) + r * (r - 1) / 2;
}

/* ftyp | mdat (sparse but for sample i's first 4 bytes, i itself, for the
 * samples marked) | moov, as a non-faststart M4B: one AAC-LC track of
 * samples (BOOK_SAMPLES: 62 MB of 32-bit stsz) and chunks of BOOK_PER_CHUNK.
 * Without tables, the stsz and stco are holes (zeros). */
static bool write_book_of(const char *path, uint32_t samples, bool tables) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return false;
	boxw_t w = {f, {0}, 0};
	bw_open(&w, "ftyp");
	bw_bytes(&w, "M4B \0\0\0\0isom", 12);
	bw_close(&w);
	uint64_t data = book_offset(samples) - BOOK_MDAT;
	bw_u32(&w, (uint32_t)(8 + data));
	bw_bytes(&w, "mdat", 4);
	for (uint32_t i = 13; i < samples; i += 77777) {
		uint8_t mark[4] = {(uint8_t)i, (uint8_t)(i >> 8), (uint8_t)(i >> 16), (uint8_t)(i >> 24)};
		fseeko(f, (off_t)book_offset(i), SEEK_SET);
		bw_bytes(&w, mark, 4);
	}
	fseeko(f, (off_t)(BOOK_MDAT + data), SEEK_SET);
	bw_open(&w, "moov");
	bw_full(&w, "mvhd");
	bw_u32(&w, 0), bw_u32(&w, 0), bw_u32(&w, 44100), bw_u32(&w, 0);
	bw_zeros(&w, 80);
	bw_close(&w);
	bw_open(&w, "trak");
	bw_full(&w, "tkhd");
	bw_u32(&w, 0), bw_u32(&w, 0), bw_u32(&w, 1), bw_u32(&w, 0);
	bw_zeros(&w, 64);
	bw_close(&w);
	bw_open(&w, "mdia");
	bw_full(&w, "mdhd");
	bw_u32(&w, 0), bw_u32(&w, 0), bw_u32(&w, 44100), bw_u32(&w, 0), bw_u32(&w, 0x55c40000);
	bw_close(&w);
	bw_full(&w, "hdlr");
	bw_u32(&w, 0);
	bw_bytes(&w, "soun", 4);
	bw_zeros(&w, 13);
	bw_close(&w);
	bw_open(&w, "minf");
	bw_full(&w, "smhd");
	bw_u32(&w, 0);
	bw_close(&w);
	bw_open(&w, "stbl");
	bw_full(&w, "stsd");
	bw_u32(&w, 1);
	bw_open(&w, "mp4a");
	static const uint8_t entry[28] = {0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 16, 0, 0, 0, 0, 0xac, 0x44, 0, 0};
	bw_bytes(&w, entry, sizeof entry);
	bw_full(&w, "esds");
	static const uint8_t es[] = {3, 0x80, 0x80, 0x80, 34, 0, 1, 0,								/* ES */
								 4, 0x80, 0x80, 0x80, 20, 0x40, 0x15, 0, 0, 0, 0, 1, 0xf4, 0, 0, 1, 0xf4, 0, /* config */
								 5, 0x80, 0x80, 0x80, 2, 0x12, 0x10,							/* AAC-LC, 44.1 kHz, stereo */
								 6, 0x80, 0x80, 0x80, 1, 2};
	bw_bytes(&w, es, sizeof es);
	bw_close(&w);
	bw_close(&w); /* mp4a */
	bw_close(&w); /* stsd */
	bw_full(&w, "stts");
	bw_u32(&w, 1), bw_u32(&w, samples), bw_u32(&w, 1024);
	bw_close(&w);
	bw_full(&w, "stsc");
	bw_u32(&w, 1), bw_u32(&w, 1), bw_u32(&w, BOOK_PER_CHUNK), bw_u32(&w, 1);
	bw_close(&w);
	static uint8_t buf[4 * 65536];
	bw_full(&w, "stsz");
	bw_u32(&w, 0), bw_u32(&w, samples);
	if (!tables) /* a hole, but for its last entry (which a hole at the end would not write) */
		fseeko(f, 4 * (off_t)samples - 4, SEEK_CUR), bw_zeros(&w, 4);
	for (uint32_t i = 0; tables && i < samples;) {
		size_t k = 0;
		for (; k < 65536 && i < samples; k++, i++)
			put_be32(buf + 4 * k, book_size(i));
		bw_bytes(&w, buf, 4 * k);
	}
	bw_close(&w);
	uint32_t chunks = (samples + BOOK_PER_CHUNK - 1) / BOOK_PER_CHUNK;
	bw_full(&w, "stco");
	bw_u32(&w, chunks);
	if (!tables) /* a hole, but for its last entry (which a hole at the end would not write) */
		fseeko(f, 4 * (off_t)chunks - 4, SEEK_CUR), bw_zeros(&w, 4);
	for (uint32_t c = 0; tables && c < chunks;) {
		size_t k = 0;
		for (; k < 65536 && c < chunks; k++, c++)
			put_be32(buf + 4 * k, (uint32_t)book_offset(c * BOOK_PER_CHUNK));
		bw_bytes(&w, buf, 4 * k);
	}
	bw_close(&w);
	while (w.depth)
		bw_close(&w); /* stbl, minf, mdia, trak, moov */
	return fclose(f) == 0;
}

static bool write_book(const char *path) {
	return write_book_of(path, BOOK_SAMPLES, true);
}

/* A 100-hour book's sample tables hold well under 1 MB (its sizes stay on
 * disk), and a seek anywhere in it reads the right sample at once. */
static void test_mp4_100_hour_book(void) {
	char path[] = "/tmp/r1bookXXXXXX.m4b";
	int fd = mkstemps(path, 4);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);
	CHECK(write_book(path));
	double t0 = now_s();
	FILE *f = fopen(path, "rb");
	char err[160] = "";
	mp4_t *m = f ? mp4_open(f, err, sizeof err) : NULL;
	double opened = now_s() - t0;
	CHECK(m != NULL);
	if (!m) {
		fprintf(stderr, "book: %s\n", err);
	} else {
		CHECK(mp4_sample_count(m) == BOOK_SAMPLES && mp4_max_sample_size(m) == UINT16_MAX);
		CHECK(mp4_bytes_allocated(m) < 256 * 1024);
		uint8_t s[16];
		size_t len = 0;
		bool same = true;
		t0 = now_s();
		int seeks = 0;
		for (uint32_t k = 0; k < 200; k++, seeks++) { /* all over the book, out of order */
			uint32_t i = 13 + (k * 37 % 200) * 77777u;
			uint32_t at = mp4_sample_at_time(m, mp4_sample_time(m, i) + 5);
			uint32_t mark = 0;
			same = same && at == i && mp4_read_sample(m, at, s, sizeof s, &len) && len == book_size(i);
			memcpy(&mark, s, 4);
			same = same && mark == i;
		}
		double seek = (now_s() - t0) / seeks;
		for (uint32_t i = BOOK_SAMPLES - 5000; same && i < BOOK_SAMPLES; i++) /* on to the end */
			same = mp4_read_sample(m, i, s, sizeof s, &len) && len == book_size(i);
		CHECK(same);
		printf("mp4: 100-hour book opened in %.3f s, peak %zu bytes; a seek and read %.3f ms\n", opened,
			   mp4_bytes_allocated(m), seek * 1000);
		mp4_close(m);
	}
	if (f)
		fclose(f);
	unlink(path);
}

/* The n bytes at `at` of path, replaced. */
static void patch_file(const char *path, long at, const void *p, size_t n) {
	FILE *f = fopen(path, "r+b");
	CHECK(f && fseek(f, at, SEEK_SET) == 0 && fwrite(p, 1, n, f) == n);
	if (f)
		fclose(f);
}

/* The chapter track is looked for among as many of a chap box's ids as a file
 * may have tracks, not all of them: each could name a track whose large tables
 * are read again. n_bad ids of no track are put ahead of the real one, the
 * boxes around grown to hold them (the moov is the file's end, so no chunk
 * moves). The chapters found. */
static size_t chapters_after_ids(uint32_t n_bad) {
	static uint8_t b[256 << 10];
	char path[] = "/tmp/r1chapXXXXXX.m4b";
	FILE *f = fopen("build/fixtures/aac_22k_qtchap.m4b", "rb");
	size_t n = f ? fread(b, 1, sizeof b - 4 * n_bad, f) : 0, chap = 0;
	if (f)
		fclose(f);
	for (size_t k = 0; k + 12 <= n && !chap; k++)
		if (memcmp(b + k, "\0\0\0\x0c" "chap", 8) == 0)
			chap = k;
	CHECK(chap);
	int fd = chap ? mkstemps(path, 4) : -1;
	CHECK(fd >= 0);
	if (fd < 0)
		return 0;
	for (size_t at = 0; at <= chap;) { /* down to the chap: moov, trak, tref */
		uint32_t size = (uint32_t)b[at] << 24 | (uint32_t)b[at + 1] << 16 | (uint32_t)b[at + 2] << 8 | b[at + 3];
		if (size < 8)
			break;
		if (chap < at + size) {
			put_be32(b + at, size + 4 * n_bad);
			at += 8;
		} else {
			at += size;
		}
	}
	memmove(b + chap + 8 + 4 * n_bad, b + chap + 8, n - chap - 8);
	memset(b + chap + 8, 0x7f, 4 * n_bad);
	n += 4 * n_bad;
	CHECK(write(fd, b, n) == (ssize_t)n);
	close(fd);
	f = fopen(path, "rb");
	mp4_t *m = f ? mp4_open(f, NULL, 0) : NULL;
	CHECK(m != NULL);
	const mp4_chapter_t *ch;
	size_t found = m ? mp4_chapters(m, &ch) : 0;
	mp4_close(m);
	if (f)
		fclose(f);
	unlink(path);
	return found;
}

static void test_mp4_chap_ids_bounded(void) {
	CHECK(chapters_after_ids(3) == 3);
	CHECK(chapters_after_ids(40) == 0);
}

/* A long track (its sizes not read at open) with a size over 65535 in its
 * table: it opens, that sample cannot be read, those ahead of it in its chunk
 * and those of the other chunks can. One whose chunks hold too many samples to
 * count through is read at open, and refused there. */
static void test_mp4_long_track_bad_size(void) {
	enum { N = 40000, BAD = 20000 };
	char path[] = "/tmp/r1longXXXXXX.m4b";
	int fd = mkstemps(path, 4);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);
	CHECK(write_book_of(path, N, true));
	static uint8_t head[64 << 10]; /* the moov, at the end: its stsz's and stsc's place */
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	long moov = (long)book_offset(N), stsz = 0, stsc = 0;
	fseek(f, moov, SEEK_SET);
	size_t n = fread(head, 1, sizeof head, f);
	for (size_t k = 0; k + 4 <= n; k++) {
		if (!stsz && memcmp(head + k, "stsz", 4) == 0)
			stsz = moov + (long)k;
		if (!stsc && memcmp(head + k, "stsc", 4) == 0)
			stsc = moov + (long)k;
	}
	fclose(f);
	CHECK(stsz && stsc);
	uint8_t big[4];
	put_be32(big, 70000);
	patch_file(path, stsz + 16 + 4 * BAD, big, 4);
	char err[160] = "";
	f = fopen(path, "rb");
	mp4_t *m = f ? mp4_open(f, err, sizeof err) : NULL;
	CHECK(m != NULL);
	if (m) {
		CHECK(mp4_sample_count(m) == N);
		uint8_t s[16];
		size_t len;
		const uint32_t chunk = BAD / BOOK_PER_CHUNK * BOOK_PER_CHUNK;
		for (uint32_t i = chunk; i < BAD; i++)
			CHECK(mp4_read_sample(m, i, s, sizeof s, &len) && len == book_size(i));
		CHECK(!mp4_read_sample(m, BAD, s, sizeof s, &len));
		CHECK(!mp4_read_sample(m, BAD + 1, s, sizeof s, &len));
		CHECK(!ferror(f));
		CHECK(mp4_read_sample(m, chunk + BOOK_PER_CHUNK, s, sizeof s, &len) && len == book_size(chunk + BOOK_PER_CHUNK));
		CHECK(mp4_read_sample(m, 13, s, sizeof s, &len) && memcmp(s, "\x0d\0\0\0", 4) == 0);
		mp4_close(m);
	}
	if (f)
		fclose(f);
	put_be32(big, N); /* one chunk of every sample */
	patch_file(path, stsc + 16, big, 4);
	f = fopen(path, "rb");
	m = f ? mp4_open(f, err, sizeof err) : NULL;
	CHECK(m == NULL && strstr(err, "sample too large") != NULL);
	if (m)
		mp4_close(m);
	if (f)
		fclose(f);
	unlink(path);
}

/* A moov of more samples than MP4_MAX_SAMPLES (64 M), its stsz really that
 * long (holes in a 260 MB table): refused at once, its table not read. */
static void test_mp4_too_many_samples(void) {
	char path[] = "/tmp/r1hugeXXXXXX.m4b";
	int fd = mkstemps(path, 4);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);
	CHECK(write_book_of(path, (64u << 20) + 1, false));
	double t0 = now_s();
	FILE *f = fopen(path, "rb");
	char err[160] = "";
	mp4_t *m = f ? mp4_open(f, err, sizeof err) : NULL;
	double dt = now_s() - t0;
	CHECK(m == NULL);
	CHECK(strstr(err, "too many samples") != NULL);
	if (!strstr(err, "too many samples"))
		fprintf(stderr, "huge: %s\n", err);
	CHECK(dt < 0.5);
	if (m)
		mp4_close(m);
	if (f)
		fclose(f);
	unlink(path);
}

void run_mp4_tests(void) {
	RUN(test_mp4_parses_aac);
	RUN(test_mp4_trim_from_elst);
	RUN(test_mp4_trim_from_itunsmpb);
	RUN(test_mp4_itunsmpb_other_mean_ignored);
	RUN(test_mp4_no_trim_info);
	RUN(test_mp4_chapters_chpl);
	RUN(test_mp4_chapters_qt_track);
	RUN(test_mp4_chap_ids_bounded);
	RUN(test_mp4_sample_at_time);
	RUN(test_mp4_scattered_chunks);
	RUN(test_mp4_truncated);
	RUN(test_mp4_fragmented);
	RUN(test_mp4_fragmented_truncated);
	RUN(test_mp4_trun_count_bounded);
	RUN(test_mp4_fragmented_past_doubling);
	RUN(test_mp4_100_hour_book);
	RUN(test_mp4_long_track_bad_size);
	RUN(test_mp4_too_many_samples);
	RUN(test_mp4_no_moov);
	RUN(test_mp4_rejects_other_files);
	RUN(test_mp4_bad_box_outside_audio_ignored);
	RUN(test_mp4_bad_audio_stsz_fails);
	RUN(test_mp4_open_gives_gain);
	RUN(test_mp4_alac_track);
	RUN(test_mp4_sample_too_large);
	RUN(test_mp4_large_sample_table);
	RUN(test_mp4_unmerged_stts);
	RUN(test_mp4_unmerged_stsc);
}
