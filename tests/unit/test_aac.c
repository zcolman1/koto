#define _GNU_SOURCE /* memmem */
#include "src/decoders/decoder.h"
#include "src/decoders/mp4.h"
#include "test.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FIX "build/fixtures/"

typedef struct {
	int32_t *pcm;
	long frames;
	int errors;       /* number of -1 returns */
	int tail_nonzero; /* reads after the end that did not return 0 */
	audio_format_t fmt;
	bool ok;
} pcm_t;

/* Decode all of an open decoder, looping decoder_read until it returns 0. */
static pcm_t drain(decoder_t *d, audio_format_t fmt) {
	pcm_t r = {.fmt = fmt, .ok = true};
	long cap = 0;
	for (;;) {
		if (r.frames + 4096 > cap) {
			cap = cap ? cap * 2 : 65536;
			r.pcm = realloc(r.pcm, (size_t)cap * fmt.channels * sizeof(int32_t));
		}
		long n = decoder_read(d, r.pcm + r.frames * fmt.channels, 4096);
		if (n == 0)
			break;
		if (n < 0) {
			if (++r.errors > 100)
				break;
			continue;
		}
		r.frames += n;
	}
	int32_t scratch[8];
	for (int i = 0; i < 3; i++)
		if (decoder_read(d, scratch, 1) != 0)
			r.tail_nonzero++;
	return r;
}

static pcm_t decode_file(const char *name) {
	char path[256], err[128];
	snprintf(path, sizeof path, FIX "%s", name);
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	if (!d) {
		fprintf(stderr, "%s: %s\n", name, err);
		return (pcm_t){0};
	}
	pcm_t r = drain(d, fmt);
	decoder_close(d);
	return r;
}

/* RMS of a - b over `frames` stereo frames, as a fraction of full scale. */
static double rms_diff(const int32_t *a, const int32_t *b, long frames) {
	double sum = 0;
	for (long i = 0; i < frames * 2; i++) {
		double e = ((double)a[i] - (double)b[i]) / 2147483648.0;
		sum += e * e;
	}
	return frames > 0 ? sqrt(sum / (double)(frames * 2)) : 1.0;
}

static void test_aac_lc_matches_reference(void) {
	pcm_t a = decode_file("aac_44k.m4a"), r = decode_file("aac_44k_ref.wav");
	CHECK(a.ok && r.ok);
	CHECK(a.fmt.rate == 44100 && a.fmt.channels == 2 && a.fmt.bits == 16);
	CHECK(a.fmt.total_frames == 88200);
	CHECK(r.frames == 88200);
	CHECK(a.frames == r.frames);
	CHECK(a.errors == 0 && a.tail_nonzero == 0);
	if (a.pcm && r.pcm && a.frames == r.frames) {
		double e = rms_diff(a.pcm, r.pcm, a.frames);
		if (e >= 1e-3)
			fprintf(stderr, "aac_44k: rms diff %g\n", e);
		CHECK(e < 1e-3);
		CHECK((a.pcm[5000] & 0xffff) == 0); /* left-justified 16-bit */
	}
	free(a.pcm);
	free(r.pcm);
}

static void test_aac_22k_rate_and_chapters(void) {
	char err[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(FIX "aac_22k.m4b", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (!d)
		return;
	CHECK(fmt.rate == 22050 && fmt.channels == 2 && fmt.bits == 16);
	uint64_t starts[4] = {0};
	char titles[4][128] = {{0}};
	size_t n = decoder_chapters(d, starts, titles, 4);
	CHECK(n == 3);
	const uint64_t want[3] = {0, 44100, 88200};
	for (size_t i = 0; i < 3 && i < n; i++) {
		uint64_t diff = starts[i] > want[i] ? starts[i] - want[i] : want[i] - starts[i];
		CHECK(diff <= 1024);
	}
	CHECK(n < 3 || (strcmp(titles[0], "One") == 0 && strcmp(titles[1], "Two") == 0 && strcmp(titles[2], "Three") == 0));
	/* cap limits what is written, not the count. */
	uint64_t one[1];
	char one_title[1][128];
	CHECK(decoder_chapters(d, one, one_title, 1) == 3);
	pcm_t p = drain(d, fmt);
	CHECK(p.frames == 6 * 22050);
	free(p.pcm);
	decoder_close(d);

	/* Formats without chapters report none. */
	d = decoder_open(FIX "s16_48k.flac", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		CHECK(decoder_chapters(d, starts, titles, 4) == 0);
		decoder_close(d);
	}
}

/* The sampling rate an AAC-LC AudioSpecificConfig gives (0 otherwise). */
static unsigned asc_rate(const char *name) {
	static const unsigned rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
	char path[256], err[128];
	snprintf(path, sizeof path, FIX "%s", name);
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	unsigned rate = 0;
	mp4_t *m = mp4_open(f, err, sizeof err);
	if (m) {
		size_t len = 0;
		const uint8_t *asc = mp4_asc(m, &len);
		unsigned idx = len >= 2 ? (unsigned)((asc[0] & 7) << 1 | asc[1] >> 7) : 15;
		if (len >= 2 && asc[0] >> 3 == 2 && idx < 13)
			rate = rates[idx];
		mp4_close(m);
	}
	fclose(f);
	return rate;
}

/* A fixture's gapless trim, in its timescale (44,100 Hz for he_aac.m4a). */
static mp4_trim_t file_trim(const char *name) {
	char path[256], err[128];
	snprintf(path, sizeof path, FIX "%s", name);
	mp4_trim_t t = {0, 0};
	FILE *f = fopen(path, "rb");
	if (!f)
		return t;
	mp4_t *m = mp4_open(f, err, sizeof err);
	if (m) {
		t = mp4_trim(m);
		mp4_close(m);
	}
	fclose(f);
	return t;
}

static void test_aac_he_reports_output_rate(void) {
	CHECK(asc_rate("he_aac.m4a") == 22050);
	pcm_t h = decode_file("he_aac.m4a");
	CHECK(h.ok);
	CHECK(h.fmt.rate == 44100 && h.fmt.channels == 2 && h.fmt.bits == 16);
	CHECK(h.errors == 0);
	CHECK(labs(h.frames - 88200) <= 2048);
	if (labs(h.frames - 88200) > 2048)
		fprintf(stderr, "he_aac: %ld frames\n", h.frames);
	/* Trimmed exactly, and in line with ffmpeg's untrimmed decode shifted by
	 * the priming: fdk adds no delay of its own beyond what priming counts. */
	mp4_trim_t t = file_trim("he_aac.m4a");
	CHECK(t.priming > 4096 && t.valid == 88200);
	CHECK(h.frames == 88200 && h.fmt.total_frames == 88200);
	pcm_t r = decode_file("he_aac_ref.wav");
	CHECK(r.frames >= (long)t.priming + 88200);
	if (h.frames == 88200 && r.frames >= (long)t.priming + 88200) {
		double e = rms_diff(h.pcm, r.pcm + t.priming * 2, 88200);
		if (e >= 1e-3)
			fprintf(stderr, "he_aac: rms diff %g\n", e);
		CHECK(e < 1e-3);
	}
	free(h.pcm);
	free(r.pcm);
}

/* Seeking HE-AAC: the target's first frames come out of the previous unit
 * (SBR's delay), so the pre-roll has to reach further back. */
static void test_aac_he_seek_lands(void) {
	pcm_t r = decode_file("he_aac_ref.wav");
	mp4_trim_t t = file_trim("he_aac.m4a");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "he_aac.m4a", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d && r.frames >= (long)t.priming + 88200) {
		static int32_t buf[4096 * 2];
		const uint64_t targets[] = {44100, 1000, 0, 88200 - 4096};
		for (size_t i = 0; i < 4; i++) {
			CHECK(decoder_seek(d, targets[i]));
			CHECK(decoder_read(d, buf, 4096) == 4096);
			double e = rms_diff(buf, r.pcm + (t.priming + targets[i]) * 2, 4096);
			if (e >= 1e-3)
				fprintf(stderr, "he_aac seek %llu: rms diff %g\n", (unsigned long long)targets[i], e);
			CHECK(e < 1e-3);
		}
		CHECK(decoder_read(d, buf, 4096) == 0);
	}
	if (d)
		decoder_close(d);
	free(r.pcm);
}

/* Replace the first `n` bytes equal to `from` in buf with `to`. */
static bool patch(uint8_t *buf, size_t size, const void *from, const void *to, size_t n) {
	uint8_t *at = memmem(buf, size, from, n);
	if (at)
		memcpy(at, to, n);
	return at != NULL;
}

/* An HE-AAC track muxed with the core rate as its timescale (22,050 Hz,
 * 1024 per sample) while fdk outputs 44,100 Hz: trim and seek positions are
 * converted between the two clocks. Made from he_aac.m4a by halving its
 * timescale, sample durations and iTunSMPB values; it must decode the same. */
static void test_aac_he_core_rate_timescale(void) {
	FILE *src = fopen(FIX "he_aac.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	static uint8_t file[1 << 16];
	size_t size = fread(file, 1, sizeof file, src);
	fclose(src);
	CHECK(size > 0 && size < sizeof file);
	/* mdhd v0: version/flags, created, modified, timescale, duration. */
	uint8_t *mdhd = memmem(file, size, "mdhd", 4);
	CHECK(mdhd != NULL && mdhd[4] == 0);
	if (!mdhd)
		return;
	uint8_t *ts = mdhd + 4 + 12;
	CHECK(ts[0] == 0 && ts[1] == 0 && ts[2] == 0xac && ts[3] == 0x44); /* 44100 */
	ts[2] = 0x56, ts[3] = 0x22;                                       /* 22050 */
	uint32_t dur = (uint32_t)ts[4] << 24 | (uint32_t)ts[5] << 16 | (uint32_t)ts[6] << 8 | ts[7];
	dur /= 2;
	ts[4] = (uint8_t)(dur >> 24), ts[5] = (uint8_t)(dur >> 16), ts[6] = (uint8_t)(dur >> 8), ts[7] = (uint8_t)dur;
	/* stts: one run of 2048-tick samples becomes 1024. */
	uint8_t *stts = memmem(file, size, "stts", 4);
	CHECK(stts != NULL && stts[11] == 1);
	if (!stts)
		return;
	CHECK(stts[16] == 0 && stts[17] == 0 && stts[18] == 0x08 && stts[19] == 0);
	stts[18] = 0x04;
	/* iTunSMPB in timescale units: priming 5058 -> 2529, padding 950 -> 475,
	 * valid 88200 -> 44100. */
	CHECK(patch(file, size, "000013C2 000003B6 0000000000015888", "000009E1 000001DB 000000000000AC44", 34));

	pcm_t whole = decode_file("he_aac.m4a");
	FILE *f = fmemopen(file, size, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	char err[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open_stream(f, "core.m4a", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (!d) {
		fprintf(stderr, "core-rate HE-AAC: %s\n", err);
		free(whole.pcm);
		return;
	}
	CHECK(fmt.rate == 44100 && fmt.total_frames == 88200);
	pcm_t p = drain(d, fmt);
	CHECK(p.frames == 88200 && whole.frames == 88200);
	CHECK(p.pcm && whole.pcm && p.frames == whole.frames &&
	      memcmp(p.pcm, whole.pcm, (size_t)p.frames * 2 * sizeof(int32_t)) == 0);
	static int32_t buf[4096 * 2];
	CHECK(decoder_seek(d, 44101)); /* odd: half a timescale tick */
	CHECK(decoder_read(d, buf, 4096) == 4096);
	CHECK(whole.pcm && rms_diff(buf, whole.pcm + 44101 * 2, 4096) < 1e-3);
	free(p.pcm);
	free(whole.pcm);
	decoder_close(d);
}

static void test_aac_mono(void) {
	pcm_t a = decode_file("aac_mono.m4a"), r = decode_file("aac_mono_ref.wav");
	CHECK(a.ok && r.ok);
	CHECK(a.fmt.channels == 1 && a.fmt.rate == 44100 && a.fmt.bits == 16);
	CHECK(a.frames == 22050 && r.frames == 22050);
	if (a.frames == 22050 && r.frames == 22050) {
		/* rms_diff counts stereo frames: 22050 mono frames are 11025 of them. */
		CHECK(rms_diff(a.pcm, r.pcm, 22050 / 2) < 1e-3);
	}
	free(a.pcm);
	free(r.pcm);
}

static void test_aac_more_than_stereo_refused(void) {
	char err[128] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "aac_51.m4a", &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(strstr(err, "6-channel") != NULL);
	if (d)
		decoder_close(d);
}

static void test_aac_seek_lands(void) {
	pcm_t r = decode_file("aac_44k_ref.wav");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "aac_44k.m4a", &fmt, err, sizeof err);
	CHECK(d != NULL && r.frames == 88200);
	if (d && r.frames == 88200) {
		static int32_t buf[4096 * 2];
		CHECK(decoder_seek(d, 44100));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		double e = rms_diff(buf, r.pcm + 44100 * 2, 4096);
		if (e >= 1e-3)
			fprintf(stderr, "aac seek: rms diff %g\n", e);
		CHECK(e < 1e-3);
		/* The pre-roll restores the decoder's state: the same as a straight
		 * decode but for fdk's fixed-point rounding (a few LSBs). */
		pcm_t whole = decode_file("aac_44k.m4a");
		CHECK(whole.frames == 88200 && rms_diff(buf, whole.pcm + 44100 * 2, 4096) < 1e-4);
		free(whole.pcm);
		/* Back to the start, and to the last frames. */
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(rms_diff(buf, r.pcm, 4096) < 1e-3);
		CHECK(decoder_seek(d, 88200 - 100));
		CHECK(decoder_read(d, buf, 4096) == 100);
		CHECK(rms_diff(buf, r.pcm + (88200 - 100) * 2, 100) < 1e-3);
		CHECK(decoder_read(d, buf, 4096) == 0);
		CHECK(!decoder_seek(d, 88201));
	}
	if (d)
		decoder_close(d);
	free(r.pcm);
}

static void test_aac_gapless_album(void) {
	pcm_t a[3], r[3];
	long total = 0, ref_total = 0;
	for (int i = 0; i < 3; i++) {
		char name[64];
		snprintf(name, sizeof name, "album_aac_%d.m4a", i + 1);
		a[i] = decode_file(name);
		snprintf(name, sizeof name, "album_aac_%d_ref.wav", i + 1);
		r[i] = decode_file(name);
		CHECK(a[i].ok && r[i].ok && a[i].errors == 0);
		CHECK(a[i].frames == r[i].frames);
		CHECK(a[i].fmt.total_frames == (uint64_t)r[i].frames);
		total += a[i].frames;
		ref_total += r[i].frames;
	}
	CHECK(ref_total == 3 * 44100);
	CHECK(total == ref_total);
	if (total == ref_total) {
		int32_t *cat = malloc((size_t)total * 2 * sizeof *cat), *ref = malloc((size_t)total * 2 * sizeof *ref);
		long pos = 0;
		long joins[2];
		for (int i = 0; i < 3; i++) {
			memcpy(cat + pos * 2, a[i].pcm, (size_t)a[i].frames * 2 * sizeof *cat);
			memcpy(ref + pos * 2, r[i].pcm, (size_t)r[i].frames * 2 * sizeof *ref);
			pos += a[i].frames;
			if (i < 2)
				joins[i] = pos;
		}
		/* No spike at a join: the error against ffmpeg's decode stays below
		 * -40 dBFS within 512 frames either side. */
		for (int j = 0; j < 2; j++) {
			double peak = 0;
			for (long k = joins[j] - 512; k < joins[j] + 512; k++)
				for (int c = 0; c < 2; c++) {
					double e = fabs(((double)cat[k * 2 + c] - (double)ref[k * 2 + c]) / 2147483648.0);
					peak = e > peak ? e : peak;
				}
			if (peak >= 0.01)
				fprintf(stderr, "album join %d: peak error %g\n", j, peak);
			CHECK(peak < 0.01);
		}
		free(cat);
		free(ref);
	}
	for (int i = 0; i < 3; i++) {
		free(a[i].pcm);
		free(r[i].pcm);
	}
}

static void test_aac_supported_paths(void) {
	CHECK(decoder_supported_path("a.m4a"));
	CHECK(decoder_supported_path("/x/Book.M4B"));
	CHECK(decoder_supported_path("a.M4a"));
	CHECK(!decoder_supported_path("a.mp4"));
	CHECK(decoder_supported_path("a.aac")); /* by its name raw AAC (test_adts.c) */
}

/* A truncated download: the sample data stops early. That is the end of the
 * track, not an error. */
static void test_aac_truncated_ends_early(void) {
	pcm_t t = decode_file("aac_truncated.m4a");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 88200);
	CHECK(t.errors == 0 && t.tail_nonzero == 0);
	free(t.pcm);
}

/* aac_44k.m4a, in memory, with access units [first, first + n) overwritten
 * with 0xff (found by reading each and searching the file for its bytes),
 * opened as a decoder. NULL on failure. */
static uint8_t corrupt_file[1 << 20];
static decoder_t *open_corrupt(uint32_t first, uint32_t n, audio_format_t *fmt) {
	FILE *src = fopen(FIX "aac_44k.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return NULL;
	size_t size = fread(corrupt_file, 1, sizeof corrupt_file, src);
	rewind(src);
	char err[128];
	mp4_t *m = mp4_open(src, err, sizeof err);
	CHECK(m != NULL);
	bool ok = m != NULL;
	for (uint32_t i = first; ok && i < first + n; i++) {
		static uint8_t au[8192];
		size_t au_len = 0;
		ok = mp4_read_sample(m, i, au, sizeof au, &au_len);
		uint8_t *at = ok && au_len >= 16 ? memmem(corrupt_file, size, au, au_len) : NULL;
		if (at)
			memset(at, 0xff, au_len);
		ok = at != NULL;
	}
	mp4_close(m);
	fclose(src);
	CHECK(ok);
	FILE *f = ok ? fmemopen(corrupt_file, size, "rb") : NULL;
	CHECK(!ok || f != NULL);
	if (!f)
		return NULL;
	decoder_t *d = decoder_open_stream(f, "corrupt.m4a", fmt, err, sizeof err);
	CHECK(d != NULL);
	return d;
}

/* Reads until 0 or an error: the frames before it, and -1s and non-zero
 * reads after it. */
static long read_until_error(decoder_t *d, int32_t *out, long cap, int *errors, int *post_nonzero) {
	static int32_t buf[1024 * 2];
	long frames = 0;
	*errors = *post_nonzero = 0;
	for (int i = 0; i < 400; i++) {
		long n = decoder_read(d, buf, 1024);
		if (*errors) {
			*post_nonzero += n != 0;
		} else if (n < 0) {
			(*errors)++;
		} else if (n == 0) {
			break;
		} else {
			if (out && frames + n <= cap)
				memcpy(out + frames * 2, buf, (size_t)n * 2 * sizeof *buf);
			frames += n;
		}
	}
	return frames;
}

/* One access unit fdk cannot decode, in the middle: concealed, and the track
 * plays on to its full length, as decoded cleanly away from the bad unit. */
static void test_aac_corrupt_unit_is_concealed(void) {
	pcm_t whole = decode_file("aac_44k.m4a");
	audio_format_t fmt;
	decoder_t *d = open_corrupt(40, 1, &fmt);
	if (!d || !whole.ok) {
		free(whole.pcm);
		decoder_close(d);
		return;
	}
	static int32_t pcm[88200 * 2];
	int errors, post_nonzero;
	long frames = read_until_error(d, pcm, 88200, &errors, &post_nonzero);
	CHECK(errors == 0 && post_nonzero == 0);
	CHECK(frames == 88200 && whole.frames == 88200);
	/* Untouched before unit 39 (its output overlaps unit 40's), and back to
	 * the clean decode a few units after it. */
	long bad = 39 * 1024 - 1024; /* unit 39's first trimmed frame (priming 1024) */
	CHECK(memcmp(pcm, whole.pcm, (size_t)bad * 2 * sizeof *pcm) == 0);
	CHECK(rms_diff(pcm + 44 * 1024 * 2, whole.pcm + 44 * 1024 * 2, 88200 - 44 * 1024) < 1e-3);
	decoder_close(d);
	free(whole.pcm);
}

/* Fewer bad units in a row than the decoder gives up at (8) are all
 * concealed; the track still plays to its end. */
static void test_aac_short_run_of_corrupt_units_is_concealed(void) {
	audio_format_t fmt;
	decoder_t *d = open_corrupt(40, 7, &fmt);
	if (!d)
		return;
	int errors, post_nonzero;
	long frames = read_until_error(d, NULL, 0, &errors, &post_nonzero);
	CHECK(errors == 0 && post_nonzero == 0);
	CHECK(frames == 88200);
	decoder_close(d);
}

/* Eight bad units in a row: the stream is broken. -1 once (after the
 * concealed frames of the first seven), then only 0 until a seek. */
static void test_aac_long_run_of_corrupt_units_reports_error_once(void) {
	audio_format_t fmt;
	decoder_t *d = open_corrupt(40, 8, &fmt);
	if (!d)
		return;
	static int32_t buf[1024 * 2];
	int errors, post_nonzero;
	long frames = read_until_error(d, NULL, 0, &errors, &post_nonzero);
	CHECK(errors == 1 && post_nonzero == 0);
	/* Units 0..46 decoded or concealed, less the 1024 frames of priming. */
	CHECK(frames == 47 * 1024 - 1024);
	/* A seek clears the error. */
	CHECK(decoder_seek(d, 0));
	CHECK(decoder_read(d, buf, 1024) == 1024);
	decoder_close(d);
}

/* The files with a malformed tag item or a malformed other track play as the
 * file without it. */
static void test_aac_bad_box_outside_audio_plays(void) {
	pcm_t ref = decode_file("aac_44k.m4a");
	const char *names[] = {"aac_bad_ilst.m4a", "aac_bad_trak.m4a"};
	for (size_t k = 0; k < 2; k++) {
		pcm_t p = decode_file(names[k]);
		CHECK(p.ok && p.errors == 0 && p.frames == 88200);
		CHECK(ref.ok && p.frames == ref.frames &&
		      memcmp(p.pcm, ref.pcm, (size_t)p.frames * 2 * sizeof *p.pcm) == 0);
		free(p.pcm);
	}
	free(ref.pcm);
}

/* A stream over a copy of a file whose reads fail (EIO) on the bytes
 * [bad, bad_end), like a card that went away. */
typedef struct {
	const uint8_t *data;
	size_t size, pos, bad, bad_end;
} eio_t;

static ssize_t eio_read(void *cookie, char *buf, size_t n) {
	eio_t *s = cookie;
	if (s->pos >= s->bad && s->pos < s->bad_end) {
		errno = EIO;
		return -1;
	}
	size_t end = s->pos + n;
	if (s->pos < s->bad && end > s->bad)
		end = s->bad;
	if (end > s->size)
		end = s->size;
	size_t got = end > s->pos ? end - s->pos : 0;
	memcpy(buf, s->data + s->pos, got);
	s->pos += got;
	return (ssize_t)got;
}

static int eio_seek(void *cookie, off64_t *off, int whence) {
	eio_t *s = cookie;
	off64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (off64_t)s->pos : (off64_t)s->size;
	if (base + *off < 0)
		return -1;
	s->pos = (size_t)(base + *off);
	*off = (off64_t)s->pos;
	return 0;
}

static uint8_t eio_file[1 << 20];

/* aac_44k.m4a as an eio_t stream failing at the given bytes, opened. */
static decoder_t *open_eio(eio_t *s, size_t bad, size_t bad_end, audio_format_t *fmt) {
	*s = (eio_t){.data = eio_file, .bad = bad, .bad_end = bad_end};
	FILE *src = fopen(FIX "aac_44k.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return NULL;
	s->size = fread(eio_file, 1, sizeof eio_file, src);
	fclose(src);
	FILE *f = fopencookie(s, "rb", (cookie_io_functions_t){.read = eio_read, .seek = eio_seek});
	CHECK(f != NULL);
	if (!f)
		return NULL;
	char err[128];
	decoder_t *d = decoder_open_stream(f, "eio.m4a", fmt, err, sizeof err);
	if (!d)
		fprintf(stderr, "eio.m4a: %s\n", err);
	return d;
}

/* Where access unit i's bytes are in aac_44k.m4a; 0 if not found. */
static size_t unit_offset(uint32_t i) {
	FILE *src = fopen(FIX "aac_44k.m4a", "rb");
	if (!src)
		return 0;
	size_t size = fread(eio_file, 1, sizeof eio_file, src);
	rewind(src);
	char err[128];
	mp4_t *m = mp4_open(src, err, sizeof err);
	static uint8_t au[8192];
	size_t len = 0;
	bool ok = m && mp4_read_sample(m, i, au, sizeof au, &len) && len >= 16;
	mp4_close(m);
	fclose(src);
	uint8_t *at = ok ? memmem(eio_file, size, au, len) : NULL;
	return at ? (size_t)(at - eio_file) : 0;
}

/* A read error in the middle of the audio (the card went away) is an error,
 * reported once after the frames before it, not the end of the track. */
static void test_aac_read_error_is_reported(void) {
	size_t at = unit_offset(40);
	CHECK(at > 0);
	eio_t s;
	audio_format_t fmt;
	decoder_t *d = at ? open_eio(&s, at, at + 16, &fmt) : NULL;
	CHECK(d != NULL);
	if (!d)
		return;
	int errors, post_nonzero;
	long frames = read_until_error(d, NULL, 0, &errors, &post_nonzero);
	CHECK(errors == 1 && post_nonzero == 0);
	CHECK(frames == 40 * 1024 - 1024); /* units 0..39, less the priming */
	decoder_close(d);
}

/* A read error in a box the audio does not need (the tags) does not fail the
 * open, and leaves nothing behind: the track plays to its end without an
 * error. */
static void test_aac_read_error_in_tags_is_not_fatal(void) {
	FILE *src = fopen(FIX "aac_44k.m4a", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	size_t size = fread(eio_file, 1, sizeof eio_file, src);
	fclose(src);
	uint8_t *udta = memmem(eio_file, size, "udta", 4);
	CHECK(udta != NULL);
	if (!udta)
		return;
	size_t meta = (size_t)(udta - eio_file) - 4 + 8; /* udta's first child */
	eio_t s;
	audio_format_t fmt;
	decoder_t *d = open_eio(&s, meta, meta + 8, &fmt);
	CHECK(d != NULL);
	if (!d)
		return;
	int errors, post_nonzero;
	long frames = read_until_error(d, NULL, 0, &errors, &post_nonzero);
	CHECK(errors == 0 && frames == 88200);
	decoder_close(d);
}

/* Read `frames` frames at `at` after a seek, into buf. */
static long read_at(decoder_t *d, uint64_t at, int32_t *buf, long frames) {
	if (!decoder_seek(d, at))
		return -2;
	long got = 0;
	while (got < frames) {
		long n = decoder_read(d, buf + got * 2, frames - got);
		if (n <= 0)
			break;
		got += n;
	}
	return got;
}

/* A seek whose pre-roll reaches back to the first unit must decode it from
 * the same clean state as at open: identical to a straight decode, whether
 * the decoder was just opened or had been playing elsewhere. */
static void check_seek_near_start(const char *name, const uint64_t *targets, size_t n_targets) {
	pcm_t whole = decode_file(name);
	CHECK(whole.ok && whole.frames > 44100 + 4096);
	char path[256], err[128];
	snprintf(path, sizeof path, FIX "%s", name);
	for (int played = 0; played < 2; played++) {
		for (size_t t = 0; t < n_targets; t++) {
			audio_format_t fmt;
			decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
			CHECK(d != NULL);
			if (!d || !whole.ok)
				continue;
			static int32_t buf[44100 * 2];
			if (played)
				CHECK(read_at(d, 0, buf, 44100) == 44100);
			CHECK(read_at(d, targets[t], buf, 4096) == 4096);
			bool same = whole.frames >= (long)targets[t] + 4096 &&
			            memcmp(buf, whole.pcm + targets[t] * 2, 4096 * 2 * sizeof(int32_t)) == 0;
			if (!same)
				fprintf(stderr, "%s: seek to %llu (%s): rms diff %g\n", name, (unsigned long long)targets[t],
				        played ? "after playing" : "just opened", rms_diff(buf, whole.pcm + targets[t] * 2, 4096));
			CHECK(same);
			decoder_close(d);
		}
	}
	free(whole.pcm);
}

static void test_aac_seek_near_start_untrimmed(void) {
	check_seek_near_start("aac_notrim.m4a", (const uint64_t[]){0, 500}, 2);
}

static void test_aac_he_seek_near_start_short_priming(void) {
	check_seek_near_start("he_aac_p2112.m4a", (const uint64_t[]){0, 500}, 2);
}

void run_aac_tests(void) {
	RUN(test_aac_seek_near_start_untrimmed);
	RUN(test_aac_he_seek_near_start_short_priming);
	RUN(test_aac_lc_matches_reference);
	RUN(test_aac_22k_rate_and_chapters);
	RUN(test_aac_he_reports_output_rate);
	RUN(test_aac_he_seek_lands);
	RUN(test_aac_he_core_rate_timescale);
	RUN(test_aac_mono);
	RUN(test_aac_more_than_stereo_refused);
	RUN(test_aac_seek_lands);
	RUN(test_aac_gapless_album);
	RUN(test_aac_supported_paths);
	RUN(test_aac_truncated_ends_early);
	RUN(test_aac_corrupt_unit_is_concealed);
	RUN(test_aac_short_run_of_corrupt_units_is_concealed);
	RUN(test_aac_long_run_of_corrupt_units_reports_error_once);
	RUN(test_aac_bad_box_outside_audio_plays);
	RUN(test_aac_read_error_is_reported);
	RUN(test_aac_read_error_in_tags_is_not_fatal);
}
