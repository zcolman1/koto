#include "src/decoders/decoder.h"
#include "src/decoders/tags.h"
#include "test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FIX "build/fixtures/"

/* The fixtures (tests/fixtures/make_fixtures.sh): 0.5 s of 1 kHz at -6 dBFS
 * from dsd_enc, the left channel a sine, the right a cosine. */
#define TONE_HZ 1000.0
#define OUT_RATE 176400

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
	char err[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(name, &fmt, err, sizeof err);
	if (!d) {
		fprintf(stderr, "%s: %s\n", name, err);
		return (pcm_t){0};
	}
	pcm_t r = drain(d, fmt);
	decoder_close(d);
	return r;
}

/* Channel c of n stereo frames, as a fraction of full scale. */
static void channel(const int32_t *pcm, long n, int c, double *x) {
	for (long i = 0; i < n; i++)
		x[i] = pcm[i * 2 + c] / 2147483648.0;
}

/* The level of the f Hz component of x[0..n) in dBFS (a sine of amplitude 1
 * is 0 dBFS), by Goertzel. */
static double goertzel_dbfs(const double *x, long n, double f) {
	double w = 2.0 * M_PI * f / OUT_RATE, k = 2.0 * cos(w), s1 = 0, s2 = 0;
	for (long i = 0; i < n; i++) {
		double s0 = x[i] + k * s1 - s2;
		s2 = s1;
		s1 = s0;
	}
	double re = s1 - s2 * cos(w), im = s2 * sin(w);
	return 20.0 * log10(2.0 * sqrt(re * re + im * im) / n);
}

/* Remove the f Hz tone from x by a least-squares fit of a sine, a cosine and
 * DC; returns the tone's power (its amplitude squared over 2) and its phase
 * at x[0] (sin(wt + phase)). Over a window that is not a whole number of
 * cycles a DFT would leak the tone far past +-50 Hz; the fit removes it
 * whole. */
static double remove_tone(double *x, long n, double f, double *phase) {
	double w = 2.0 * M_PI * f / OUT_RATE;
	double m[3][4] = {{0}}; /* the normal equations over (sin, cos, 1) | x */
	for (long i = 0; i < n; i++) {
		double b[3] = {sin(w * i), cos(w * i), 1.0};
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++)
				m[r][c] += b[r] * b[c];
			m[r][3] += b[r] * x[i];
		}
	}
	for (int p = 0; p < 3; p++) /* Gauss-Jordan (the system is well conditioned) */
		for (int r = 0; r < 3; r++)
			if (r != p) {
				double q = m[r][p] / m[p][p];
				for (int c = 0; c < 4; c++)
					m[r][c] -= q * m[p][c];
			}
	double a = m[0][3] / m[0][0], b = m[1][3] / m[1][1], dc = m[2][3] / m[2][2];
	for (long i = 0; i < n; i++)
		x[i] -= a * sin(w * i) + b * cos(w * i) + dc;
	*phase = atan2(b, a);
	return (a * a + b * b) / 2.0;
}

/* The power of x[0..n) in [lo, hi] Hz less (ex_lo, ex_hi), by a naive DFT of
 * the Hann-windowed signal, normalised so a sine's power is its amplitude
 * squared over 2. */
static double band_energy(const double *x, long n, double lo, double hi, double ex_lo, double ex_hi) {
	double wsum2 = 0, total = 0;
	for (long i = 0; i < n; i++) {
		double h = 0.5 - 0.5 * cos(2.0 * M_PI * i / n);
		wsum2 += h * h;
	}
	for (long k = (long)ceil(lo * n / OUT_RATE); k <= (long)(hi * n / OUT_RATE); k++) {
		double f = (double)k * OUT_RATE / n;
		if (f > ex_lo && f < ex_hi)
			continue;
		/* a phasor turned by one bin step each sample */
		double cr = 1, ci = 0, sr = cos(2.0 * M_PI * k / n), si = -sin(2.0 * M_PI * k / n), re = 0, im = 0;
		for (long i = 0; i < n; i++) {
			double v = x[i] * (0.5 - 0.5 * cos(2.0 * M_PI * i / n));
			re += v * cr;
			im += v * ci;
			double t = cr * sr - ci * si;
			ci = cr * si + ci * sr;
			cr = t;
		}
		total += 2.0 * (re * re + im * im) / ((double)n * wsum2);
	}
	return total;
}

/* The analysis window: 8192 frames from 0.1 s, clear of the start. */
#define AN_AT 17640
#define AN_N 8192

static void check_level(const pcm_t *p, double hz) {
	double *x = malloc(AN_N * sizeof *x);
	for (int c = 0; c < 2; c++) {
		channel(p->pcm + AN_AT * 2, AN_N, c, x);
		double db = goertzel_dbfs(x, AN_N, hz);
		if (fabs(db - -6.02) >= 0.3)
			fprintf(stderr, "channel %d: %.0f Hz at %.2f dBFS\n", c, hz, db);
		CHECK(fabs(db - -6.02) < 0.3);
	}
	free(x);
}

static void test_dsd_dsf_tone(void) {
	pcm_t p = decode_file(FIX "dsd64_1k.dsf");
	CHECK(p.ok);
	CHECK(p.fmt.rate == 176400 && p.fmt.channels == 2 && p.fmt.bits == 24);
	CHECK(p.fmt.total_frames == 1411200 / 16);
	CHECK(p.frames == (long)p.fmt.total_frames);
	CHECK(p.errors == 0 && p.tail_nonzero == 0);
	if (p.ok && p.frames >= AN_AT + AN_N) {
		check_level(&p, TONE_HZ);
		/* 24-bit: the low byte is always 0 */
		bool low_zero = true;
		for (long i = 0; i < p.frames * 2; i++)
			low_zero = low_zero && (p.pcm[i] & 0xff) == 0;
		CHECK(low_zero);
		double *x = malloc(AN_N * sizeof *x), phase[2];
		for (int c = 0; c < 2; c++) {
			channel(p.pcm + AN_AT * 2, AN_N, c, x);
			double tone = remove_tone(x, AN_N, TONE_HZ, &phase[c]);
			double noise = band_energy(x, AN_N, 100, 20000, TONE_HZ - 50, TONE_HZ + 50);
			double rel = 10.0 * log10(noise / tone);
			if (rel >= -60)
				fprintf(stderr, "channel %d: noise %.1f dB under the tone\n", c, rel);
			CHECK(rel < -60);
		}
		/* The channels in order: the right (a cosine) leads the left by a
		 * quarter cycle; swapped, it would lag. */
		double lead = remainder(phase[1] - phase[0], 2.0 * M_PI);
		CHECK(fabs(lead - M_PI / 2) < 0.05);
		free(x);
	}
	free(p.pcm);
}

static void test_dsd_dff_equals_dsf(void) {
	pcm_t s = decode_file(FIX "dsd64_1k.dsf"), f = decode_file(FIX "dsd64_1k.dff");
	CHECK(s.ok && f.ok);
	CHECK(f.fmt.rate == s.fmt.rate && f.fmt.channels == s.fmt.channels && f.fmt.bits == s.fmt.bits);
	CHECK(f.fmt.total_frames == s.fmt.total_frames);
	CHECK(f.frames == s.frames && f.errors == 0);
	if (s.ok && f.ok && f.frames == s.frames)
		CHECK(memcmp(s.pcm, f.pcm, (size_t)s.frames * 2 * sizeof(int32_t)) == 0);
	free(s.pcm);
	free(f.pcm);
}

static void test_dsd128_rate_and_level(void) {
	pcm_t p = decode_file(FIX "dsd128_1k.dsf");
	CHECK(p.ok);
	CHECK(p.fmt.rate == 176400 && p.fmt.channels == 2 && p.fmt.bits == 24);
	CHECK(p.fmt.total_frames == 2822400 / 32);
	CHECK(p.frames == (long)p.fmt.total_frames && p.errors == 0);
	if (p.ok && p.frames >= AN_AT + AN_N)
		check_level(&p, TONE_HZ);
	free(p.pcm);
}

/* The passband is flat to 20 kHz: an 18 kHz tone keeps its level. */
static void test_dsd_passband_flat(void) {
	pcm_t p = decode_file(FIX "dsd64_18k.dsf");
	CHECK(p.ok && p.frames >= AN_AT + AN_N);
	if (p.ok && p.frames >= AN_AT + AN_N)
		check_level(&p, 18000.0);
	free(p.pcm);
}

static void test_dsd_seek_exact(void) {
	const char *names[] = {FIX "dsd64_1k.dsf", FIX "dsd64_1k.dff", FIX "dsd128_1k.dsf"};
	for (size_t k = 0; k < sizeof names / sizeof *names; k++) {
		pcm_t whole = decode_file(names[k]);
		CHECK(whole.ok && whole.frames > 30000);
		char err[128];
		audio_format_t fmt;
		decoder_t *d = decoder_open(names[k], &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (!d || !whole.ok || whole.frames <= 30000) {
			free(whole.pcm);
			continue;
		}
		/* a read first, so the seek leaves a window behind */
		int32_t *buf = malloc((size_t)whole.frames * 2 * sizeof *buf);
		CHECK(decoder_read(d, buf, 5000) == 5000);
		CHECK(decoder_seek(d, 30000));
		pcm_t rest = drain(d, fmt);
		CHECK(rest.frames == whole.frames - 30000);
		if (rest.frames == whole.frames - 30000)
			CHECK(memcmp(rest.pcm, whole.pcm + 30000 * 2, (size_t)rest.frames * 2 * sizeof(int32_t)) == 0);
		/* back to the start, where the filter reaches before the first bit */
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 3000) == 3000);
		CHECK(memcmp(buf, whole.pcm, 3000 * 2 * sizeof(int32_t)) == 0);
		/* and to the end */
		CHECK(decoder_seek(d, (uint64_t)whole.frames));
		CHECK(decoder_read(d, buf, 10) == 0);
		CHECK(!decoder_seek(d, (uint64_t)whole.frames + 1));
		free(buf);
		free(rest.pcm);
		free(whole.pcm);
		decoder_close(d);
	}
}

static void test_dsd_odd_length_end(void) {
	/* 846727 samples a channel */
	pcm_t p = decode_file(FIX "dsd64_odd.dsf");
	CHECK(p.ok);
	CHECK(p.fmt.total_frames == 846727 / 16);
	CHECK(p.frames == 846727 / 16);
	CHECK(p.errors == 0 && p.tail_nonzero == 0);
	free(p.pcm);
}

static void test_dsd_dst_rejected(void) {
	char err[128] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "dsd_dst.dff", &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(strcmp(err, "unsupported: DST-compressed DFF") == 0);
	if (d)
		decoder_close(d);
	media_tags_t t;
	CHECK(!tags_read(FIX "dsd_dst.dff", &t, err, sizeof err));
}

/* A copy of dsd64_1k.dsf with its rate (fmt + 28) set to DSD64 x 3. */
static void test_dsd_other_rate_rejected(void) {
	FILE *f = fopen(FIX "dsd64_1k.dsf", "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	uint8_t b[256];
	size_t n = fread(b, 1, sizeof b, f);
	fclose(f);
	CHECK(n == sizeof b);
	uint32_t rate = 2822400 * 3;
	for (int i = 0; i < 4; i++)
		b[28 + 28 + i] = (uint8_t)(rate >> (8 * i));
	char path[] = "/tmp/r1dsdXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK(write(fd, b, sizeof b) == (ssize_t)sizeof b);
	close(fd);
	char err[128] = "";
	audio_format_t fmt;
	FILE *s = fopen(path, "rb");
	CHECK(s != NULL);
	decoder_t *d = s ? decoder_open_stream(s, "x.dsf", &fmt, err, sizeof err) : NULL;
	CHECK(d == NULL);
	CHECK(strcmp(err, "unsupported DSD rate") == 0);
	if (d)
		decoder_close(d);
	unlink(path);
}

/* dsd64_1k.dsf's first 60% (216324 bytes): after the 92 bytes of headers,
 * 26 whole block groups and a 27th cut inside channel 0's block, so 26 x 4096
 * bytes a channel: 26 x 4096 x 8 / 16 = 53248 frames. */
#define TRUNC_FRAMES 53248

static void test_dsd_truncated(void) {
	pcm_t p = decode_file(FIX "dsd_truncated.dsf"), whole = decode_file(FIX "dsd64_1k.dsf");
	CHECK(p.ok && whole.ok);
	CHECK(p.fmt.total_frames == TRUNC_FRAMES);
	CHECK(p.frames == TRUNC_FRAMES);
	CHECK(p.errors == 0);
	CHECK(p.tail_nonzero == 0);
	/* the same audio as the whole file's, up to the frames whose filter
	 * reaches past the cut (16 bytes, 8 frames, before it) */
	long same = TRUNC_FRAMES - 8;
	if (p.ok && whole.ok && p.frames == TRUNC_FRAMES && whole.frames > same)
		CHECK(memcmp(p.pcm, whole.pcm, (size_t)same * 2 * sizeof(int32_t)) == 0);
	free(p.pcm);
	free(whole.pcm);
}

static void test_media_kind_dsd(void) {
	CHECK(media_kind_of("/nonexistent/a.dsf") == MEDIA_DSF);
	CHECK(media_kind_of("/nonexistent/a.DFF") == MEDIA_DFF);
	CHECK(decoder_supported_path("a.Dsf") && decoder_supported_path("b.dff"));
	/* without an extension, by the first bytes */
	const char *src[] = {FIX "dsd64_1k.dsf", FIX "dsd64_1k.dff"};
	media_kind_t want[] = {MEDIA_DSF, MEDIA_DFF};
	for (int k = 0; k < 2; k++) {
		uint8_t b[64] = {0};
		FILE *f = fopen(src[k], "rb");
		CHECK(f != NULL && fread(b, 1, sizeof b, f) == sizeof b);
		if (f)
			fclose(f);
		char path[] = "/tmp/r1dsdXXXXXX";
		int fd = mkstemp(path);
		CHECK(fd >= 0);
		if (fd < 0)
			continue;
		CHECK(write(fd, b, sizeof b) == (ssize_t)sizeof b);
		close(fd);
		CHECK(media_kind_of(path) == want[k]);
		unlink(path);
	}
}

static void check_gain(const media_gain_t *g) {
	CHECK(fabsf(g->track_db - -6.02f) < 0.005f);
	CHECK(fabsf(g->track_peak - 0.5f) < 0.005f);
	CHECK(fabsf(g->album_db - -3.50f) < 0.005f);
	CHECK(fabsf(g->album_peak - 0.75f) < 0.005f);
}

static void test_tags_dsf_id3(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "tagged.dsf", &t, err, sizeof err));
	CHECK(strcmp(t.title, "DSD Tone") == 0 && !t.title_from_name);
	CHECK(strcmp(t.artist, "Sigma Delta") == 0);
	CHECK(strcmp(t.codec, "DSD") == 0);
	CHECK(t.rate == 2822400 && t.bits == 1 && t.channels == 2);
	CHECK(t.duration_ms == 500 && t.kbps == 0);
	check_gain(&t.gain);
	media_gain_t g;
	CHECK(tags_read_gain(FIX "tagged.dsf", &g));
	check_gain(&g);
	CHECK(g.track_db == t.gain.track_db && g.track_peak == t.gain.track_peak);
	CHECK(g.album_db == t.gain.album_db && g.album_peak == t.gain.album_peak);
	/* the audio is the same as without the tag */
	pcm_t a = decode_file(FIX "tagged.dsf"), b = decode_file(FIX "dsd64_1k.dsf");
	CHECK(a.ok && b.ok && a.frames == b.frames);
	if (a.ok && b.ok && a.frames == b.frames)
		CHECK(memcmp(a.pcm, b.pcm, (size_t)a.frames * 2 * sizeof(int32_t)) == 0);
	free(a.pcm);
	free(b.pcm);
}

/* tagged.dsf with its last byte cut: the ID3 tag (the file's tail) runs past
 * the end. Its text frames that are whole still count, but its gain is not
 * trusted, by tags_read and tags_read_gain alike. */
static void test_tags_dsf_cut_tag(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "tagged_cut.dsf", &t, err, sizeof err));
	CHECK(strcmp(t.title, "DSD Tone") == 0);
	CHECK(isnan(t.gain.track_db) && isnan(t.gain.track_peak) && isnan(t.gain.album_db) &&
		  isnan(t.gain.album_peak));
	media_gain_t g = {0};
	CHECK(!tags_read_gain(FIX "tagged_cut.dsf", &g));
	CHECK(isnan(g.track_db) && isnan(g.track_peak) && isnan(g.album_db) && isnan(g.album_peak));
}

static void test_tags_dsd_facts(void) {
	/* DSD128 DSF without a tag; DFF, whose tags are not read (D5) */
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "dsd128_1k.dsf", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "DSD") == 0 && t.rate == 5644800 && t.bits == 1 && t.duration_ms == 500);
	CHECK(t.title_from_name && strcmp(t.title, "dsd128_1k") == 0);
	CHECK(tags_read(FIX "dsd64_1k.dff", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "DSD") == 0 && t.rate == 2822400 && t.bits == 1 && t.channels == 2);
	CHECK(t.duration_ms == 500 && t.title_from_name);
	CHECK(isnan(t.gain.track_db) && isnan(t.gain.album_db));
	media_gain_t g;
	CHECK(tags_read_gain(FIX "dsd64_1k.dff", &g));
	CHECK(isnan(g.track_db) && isnan(g.track_peak) && isnan(g.album_db) && isnan(g.album_peak));
	CHECK(tags_read_gain(FIX "dsd64_1k.dsf", &g));
	CHECK(isnan(g.track_db) && isnan(g.album_db));
}

/* --- DoP ------------------------------------------------------------------- */

/* A DFF's sound data (its 'DSD ' chunk: a byte of each channel in turn, MSB
 * first), found by walking its chunks; NULL when it cannot be read. */
static uint8_t *dff_sound(const char *name, size_t *len) {
	FILE *f = fopen(name, "rb");
	if (!f)
		return NULL;
	uint8_t *data = NULL, h[12];
	if (fseek(f, 16, SEEK_SET) == 0)
		while (fread(h, 1, sizeof h, f) == sizeof h) {
			uint64_t size = 0;
			for (int i = 4; i < 12; i++)
				size = size << 8 | h[i];
			if (!memcmp(h, "DSD ", 4)) {
				data = malloc(size);
				if (data && fread(data, 1, size, f) != size) {
					free(data);
					data = NULL;
				}
				*len = size;
				break;
			}
			if (fseek(f, (long)(size + (size & 1)), SEEK_CUR) != 0)
				break;
		}
	fclose(f);
	return data;
}

static decoder_t *open_dop(const char *name, audio_format_t *fmt) {
	char err[128];
	decoder_t *d = decoder_open(name, fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d)
		CHECK(decoder_set_dsd_output(d, DSD_OUT_DOP, fmt));
	return d;
}

static pcm_t decode_dop(const char *name) {
	audio_format_t fmt = {0};
	decoder_t *d = open_dop(name, &fmt);
	if (!d)
		return (pcm_t){0};
	pcm_t r = drain(d, fmt);
	decoder_close(d);
	return r;
}

/* The DoP words are the DFF's bytes in order, two a frame, the earlier in the
 * higher byte, with the marker byte 0 for the engine (D12): from the DFF and
 * from the DSF (LSB first) alike. */
static void test_dop_words(void) {
	size_t len = 0;
	uint8_t *raw = dff_sound(FIX "dsd64_1k.dff", &len);
	CHECK(raw != NULL && len == 2 * 1411200 / 8);
	const char *names[] = {FIX "dsd64_1k.dsf", FIX "dsd64_1k.dff"};
	for (size_t k = 0; k < 2; k++) {
		pcm_t p = decode_dop(names[k]);
		CHECK(p.ok && p.fmt.dop && p.fmt.rate == 176400 && p.fmt.channels == 2 && p.fmt.bits == 24);
		CHECK(p.fmt.total_frames == 1411200 / 16);
		CHECK(p.frames == (long)p.fmt.total_frames && p.errors == 0 && p.tail_nonzero == 0);
		if (raw && (size_t)p.frames * 4 == len) {
			bool same = true;
			for (long i = 0; i < p.frames; i++)
				for (int c = 0; c < 2; c++) {
					uint32_t b0 = raw[(2 * i) * 2 + c], b1 = raw[(2 * i + 1) * 2 + c];
					same = same && p.pcm[i * 2 + c] == (int32_t)(b0 << 16 | b1 << 8);
				}
			CHECK(same);
		}
		free(p.pcm);
	}
	free(raw);
	/* DSD128: 16 bits a frame too, so twice the rate. */
	pcm_t p = decode_dop(FIX "dsd128_1k.dsf");
	CHECK(p.ok && p.fmt.dop && p.fmt.rate == 352800 && p.fmt.total_frames == 2822400 / 16);
	CHECK(p.frames == (long)p.fmt.total_frames && p.errors == 0);
	free(p.pcm);
	/* Not DSD: refused, the format untouched. */
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "s16_48k.flac", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		audio_format_t before = fmt;
		CHECK(!decoder_set_dsd_output(d, DSD_OUT_DOP, &fmt));
		CHECK(fmt.rate == before.rate && fmt.bits == before.bits && !fmt.dop);
		decoder_close(d);
	}
}

/* Review Focus 1 on the default path: a cut-off DSF as DoP gives the words up
 * to the cut, the whole file's, and ends cleanly. */
static void test_dop_truncated(void) {
	pcm_t p = decode_dop(FIX "dsd_truncated.dsf"), whole = decode_dop(FIX "dsd64_1k.dsf");
	CHECK(p.ok && whole.ok && p.fmt.dop);
	CHECK(p.fmt.total_frames == TRUNC_FRAMES && p.frames == TRUNC_FRAMES);
	CHECK(p.errors == 0 && p.tail_nonzero == 0);
	if (p.ok && whole.ok && p.frames == TRUNC_FRAMES && whole.frames > TRUNC_FRAMES)
		CHECK(memcmp(p.pcm, whole.pcm, (size_t)TRUNC_FRAMES * 2 * sizeof(int32_t)) == 0);
	free(p.pcm);
	free(whole.pcm);
}

/* A seek in DoP lands on the frame (an odd one here), and a switch back to
 * PCM keeps the point: the same frame at DSD64, half of it (rounded down) at
 * DSD128, whose DoP frames are twice its PCM ones. */
static void test_dop_seek_and_switch(void) {
	const char *names[] = {FIX "dsd64_1k.dsf", FIX "dsd128_1k.dsf"};
	const uint64_t pcm_at[] = {30001, 15000};
	for (size_t k = 0; k < 2; k++) {
		pcm_t words = decode_dop(names[k]), pcm = decode_file(names[k]);
		audio_format_t fmt;
		decoder_t *d = open_dop(names[k], &fmt);
		CHECK(words.ok && pcm.ok && d != NULL && words.frames > 40000);
		if (!d || !words.ok || !pcm.ok || words.frames <= 40000) {
			free(words.pcm);
			free(pcm.pcm);
			if (d)
				decoder_close(d);
			continue;
		}
		int32_t *buf = malloc(5000 * 2 * sizeof *buf);
		CHECK(decoder_read(d, buf, 5000) == 5000);
		CHECK(decoder_seek(d, 30001));
		CHECK(decoder_read(d, buf, 5000) == 5000);
		CHECK(memcmp(buf, words.pcm + 30001 * 2, 5000 * 2 * sizeof *buf) == 0);
		CHECK(decoder_seek(d, 30001));
		CHECK(decoder_set_dsd_output(d, DSD_OUT_PCM, &fmt));
		CHECK(!fmt.dop && fmt.rate == 176400 && fmt.total_frames == pcm.fmt.total_frames);
		CHECK(decoder_read(d, buf, 5000) == 5000);
		CHECK(memcmp(buf, pcm.pcm + pcm_at[k] * 2, 5000 * 2 * sizeof *buf) == 0);
		free(buf);
		free(words.pcm);
		free(pcm.pcm);
		decoder_close(d);
	}
}

void run_dsd_tests(void) {
	RUN(test_dsd_dsf_tone);
	RUN(test_dsd_dff_equals_dsf);
	RUN(test_dsd128_rate_and_level);
	RUN(test_dsd_passband_flat);
	RUN(test_dsd_seek_exact);
	RUN(test_dsd_odd_length_end);
	RUN(test_dsd_dst_rejected);
	RUN(test_dsd_other_rate_rejected);
	RUN(test_dsd_truncated);
	RUN(test_media_kind_dsd);
	RUN(test_tags_dsf_id3);
	RUN(test_tags_dsf_cut_tag);
	RUN(test_tags_dsd_facts);
	RUN(test_dop_words);
	RUN(test_dop_truncated);
	RUN(test_dop_seek_and_switch);
}
