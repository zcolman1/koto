#include "src/decoders/alac_frame.h"
#include "src/decoders/decoder.h"
#include "src/decoders/tags.h"
#include "test.h"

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

/* The ALAC file decodes to exactly the WAV it was encoded from. */
static void check_bit_exact(const char *alac, const char *wav, uint32_t rate, uint8_t bits, long frames) {
	pcm_t a = decode_file(alac), r = decode_file(wav);
	CHECK(a.ok && r.ok);
	CHECK(a.fmt.rate == rate && a.fmt.channels == 2 && a.fmt.bits == bits);
	CHECK(a.fmt.total_frames == (uint64_t)frames);
	CHECK(r.frames == frames && a.frames == frames);
	CHECK(a.errors == 0 && a.tail_nonzero == 0);
	if (a.pcm && r.pcm && a.frames == r.frames)
		CHECK(memcmp(a.pcm, r.pcm, (size_t)a.frames * 2 * sizeof *a.pcm) == 0);
	free(a.pcm);
	free(r.pcm);
}

static void test_alac_s16_bit_exact(void) {
	check_bit_exact("alac_s16_44k.m4a", "s16_44k_4s.wav", 44100, 16, 4 * 44100);
}

static void test_alac_s24_bit_exact(void) {
	check_bit_exact("alac_s24_96k.m4a", "s24_96k.wav", 96000, 24, 96000);
}

/* ALAC packets are independent: a seek decodes the packet holding the frame
 * and drops what comes before it, so the output is exact from there. */
static void test_alac_seek_exact(void) {
	pcm_t r = decode_file("s16_44k_4s.wav");
	const long total = 4 * 44100;
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "alac_s16_44k.m4a", &fmt, err, sizeof err);
	CHECK(d != NULL && r.frames == total);
	if (d && r.frames == total) {
		CHECK(decoder_seek(d, 44117));
		pcm_t p = drain(d, fmt);
		CHECK(p.frames == total - 44117 && p.errors == 0);
		if (p.frames == total - 44117)
			CHECK(memcmp(p.pcm, r.pcm + 44117 * 2, (size_t)p.frames * 2 * sizeof *p.pcm) == 0);
		free(p.pcm);
		/* Back to the start, into the last (short) packet, and the end. */
		static int32_t buf[4096 * 2];
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 4096) == 4096 && memcmp(buf, r.pcm, sizeof buf) == 0);
		CHECK(decoder_seek(d, total - 100));
		CHECK(decoder_read(d, buf, 4096) == 100 && memcmp(buf, r.pcm + (total - 100) * 2, 100 * 2 * sizeof *buf) == 0);
		CHECK(decoder_read(d, buf, 4096) == 0);
		CHECK(decoder_seek(d, total));
		CHECK(decoder_read(d, buf, 4096) == 0);
		CHECK(!decoder_seek(d, total + 1));
	}
	if (d)
		decoder_close(d);
	free(r.pcm);
}

/* The album split, decoded track by track, is the unsplit source. */
static void test_alac_gapless_album_exact(void) {
	pcm_t whole = decode_file("album_whole.wav");
	int32_t *cat = malloc((size_t)(whole.frames + 4096) * 2 * sizeof *cat);
	long pos = 0;
	bool fits = true;
	for (int i = 0; i < 3; i++) {
		char name[64];
		snprintf(name, sizeof name, "album_alac_%d.m4a", i + 1);
		pcm_t a = decode_file(name);
		CHECK(a.ok && a.errors == 0 && a.fmt.bits == 24);
		CHECK(a.fmt.total_frames == (uint64_t)a.frames);
		if (pos + a.frames <= whole.frames + 4096)
			memcpy(cat + pos * 2, a.pcm, (size_t)a.frames * 2 * sizeof *cat);
		else
			fits = false;
		pos += a.frames;
		free(a.pcm);
	}
	CHECK(whole.frames == 3 * 44100);
	CHECK(fits && pos == whole.frames);
	if (fits && pos == whole.frames)
		CHECK(memcmp(cat, whole.pcm, (size_t)pos * 2 * sizeof *cat) == 0);
	free(cat);
	free(whole.pcm);
}

/* An interrupted copy plays what it holds, then ends: at most one error,
 * never a crash. */
static void test_alac_truncated(void) {
	pcm_t t = decode_file("alac_truncated.m4a");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 4 * 44100);
	CHECK(t.errors <= 1 && t.tail_nonzero == 0);
	free(t.pcm);
}

/* A damaged 10th packet (a header the decoder refuses): the nine before it
 * play exactly, then one error and the end. */
static void test_alac_corrupt_packet(void) {
	pcm_t c = decode_file("alac_corrupt.m4a"), r = decode_file("s16_44k_4s.wav");
	CHECK(c.ok);
	CHECK(c.errors == 1 && c.tail_nonzero == 0);
	CHECK(c.frames == 9 * 4096);
	if (c.frames == 9 * 4096 && r.frames >= 9 * 4096)
		CHECK(memcmp(c.pcm, r.pcm, (size_t)9 * 4096 * 2 * sizeof *c.pcm) == 0);
	free(c.pcm);
	free(r.pcm);

	/* A read that reaches the damage after some frames returns those, and
	 * the error on the next read. */
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "alac_corrupt.m4a", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (!d)
		return;
	static int32_t buf[10 * 4096 * 2];
	CHECK(decoder_read(d, buf, 4096) == 4096);
	CHECK(decoder_read(d, buf, 9 * 4096) == 8 * 4096);
	CHECK(decoder_read(d, buf, 4096) == -1);
	CHECK(decoder_read(d, buf, 4096) == 0);
	decoder_close(d);
}

/* An .m4a reaches the decoder for what it holds, by kind (decoder_open) and
 * by name (decoder_open_stream): ALAC is never handed to fdk-aac. */
static void test_alac_routing(void) {
	struct {
		const char *file;
		uint32_t rate;
		uint8_t bits;
	} cases[] = {{"alac_s24_96k.m4a", 96000, 24}, {"aac_44k.m4a", 44100, 16}};
	for (size_t k = 0; k < 2; k++) {
		char path[256], err[128];
		snprintf(path, sizeof path, FIX "%s", cases[k].file);
		audio_format_t fmt = {0};
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		CHECK(d != NULL && fmt.rate == cases[k].rate && fmt.bits == cases[k].bits);
		decoder_close(d);
		FILE *f = fopen(path, "rb");
		CHECK(f != NULL);
		memset(&fmt, 0, sizeof fmt);
		d = f ? decoder_open_stream(f, "x.m4a", &fmt, err, sizeof err) : NULL;
		CHECK(d != NULL && fmt.rate == cases[k].rate && fmt.bits == cases[k].bits);
		if (!d)
			fprintf(stderr, "%s by name: %s\n", cases[k].file, err);
		decoder_close(d);
	}
	/* One the probe cannot place gets the demuxer's reason (here, an
	 * interrupted copy of a file with its moov at the end). */
	char err[128];
	CHECK(decoder_open(FIX "aac_nomoov.m4a", NULL, err, sizeof err) == NULL);
	CHECK(strstr(err, "moov") != NULL);
}

static void test_tags_alac(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "alac_rg.m4a", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "ALAC") == 0);
	CHECK(t.bits == 24 && t.channels == 2 && t.rate == 96000);
	CHECK(t.duration_ms == 1000);
	CHECK(strcmp(t.title, "ALAC 24") == 0);
	CHECK(fabsf(t.gain.track_db - -6.02f) < 0.005f && fabsf(t.gain.album_peak - 0.75f) < 0.005f);
	media_gain_t g;
	CHECK(tags_read_gain(FIX "alac_rg.m4a", &g));
	CHECK(g.track_db == t.gain.track_db && g.track_peak == t.gain.track_peak);
	CHECK(g.album_db == t.gain.album_db && g.album_peak == t.gain.album_peak);
	CHECK(tags_read(FIX "alac_s16_44k.m4a", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "ALAC") == 0 && t.bits == 16 && t.duration_ms == 4000);
}

/* An ALACSpecificConfig: 4096 frames, 24-bit stereo at 96 kHz. */
static void make_config(uint8_t *c, uint32_t frames, uint8_t bits, uint8_t channels) {
	const uint8_t base[24] = {0, 0, 0, 0, 0, 0, 40, 10, 14, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0x77, 0};
	memcpy(c, base, 24);
	c[0] = (uint8_t)(frames >> 24);
	c[1] = (uint8_t)(frames >> 16);
	c[2] = (uint8_t)(frames >> 8);
	c[3] = (uint8_t)frames;
	c[5] = bits;
	c[9] = channels;
}

static bool creates(const uint8_t *cookie, size_t len, uint32_t want_frames) {
	char err[128] = "";
	alac_dec_t *a = alac_dec_create(cookie, len, err, sizeof err);
	bool ok = a && alac_dec_frame_length(a) == want_frames;
	if (!a)
		CHECK(err[0] != '\0');
	alac_dec_destroy(a);
	return ok;
}

static void test_alac_config_checked(void) {
	uint8_t c[48];
	make_config(c, 4096, 24, 2);
	CHECK(creates(c, 24, 4096));
	CHECK(!creates(c, 23, 4096));
	alac_dec_t *a = alac_dec_create(c, 24, NULL, 0);
	CHECK(a && alac_dec_channels(a) == 2 && alac_dec_bit_depth(a) == 24 && alac_dec_sample_rate(a) == 96000);
	alac_dec_destroy(a);
	/* Wrapped in an 'alac' atom, and in 'frma' + 'alac' (older encoders). */
	uint8_t w[60] = {0, 0, 0, 36, 'a', 'l', 'a', 'c', 0, 0, 0, 0};
	memcpy(w + 12, c, 24);
	CHECK(creates(w, 36, 4096));
	uint8_t f[60] = {0, 0, 0, 12, 'f', 'r', 'm', 'a', 'a', 'l', 'a', 'c', 0, 0, 0, 36, 'a', 'l', 'a', 'c', 0, 0, 0, 0};
	memcpy(f + 24, c, 24);
	CHECK(creates(f, 48, 4096));
	CHECK(!creates(f, 47, 4096));
	const uint8_t depths[] = {16, 20, 24, 32};
	for (size_t k = 0; k < 4; k++) {
		make_config(c, 4096, depths[k], 1);
		CHECK(creates(c, 24, 4096));
	}
	make_config(c, 4096, 8, 2);
	CHECK(!creates(c, 24, 4096));
	make_config(c, 4096, 18, 2);
	CHECK(!creates(c, 24, 4096));
	make_config(c, 4096, 16, 0);
	CHECK(!creates(c, 24, 4096));
	make_config(c, 4096, 16, 3);
	CHECK(!creates(c, 24, 4096));
	make_config(c, 1, 16, 2);
	CHECK(creates(c, 24, 1));
	make_config(c, 16384, 16, 2);
	CHECK(creates(c, 24, 16384));
	make_config(c, 0, 16, 2);
	CHECK(!creates(c, 24, 0));
	make_config(c, 16385, 16, 2);
	CHECK(!creates(c, 24, 16385));
	/* kb is a shift count */
	make_config(c, 4096, 16, 2);
	c[8] = 31;
	CHECK(creates(c, 24, 4096));
	c[8] = 32;
	CHECK(!creates(c, 24, 4096));
}

/* A bit writer for hand-made packets (buffer zeroed by the caller). */
typedef struct {
	uint8_t *p;
	size_t bit;
} bits_t;

static void put(bits_t *w, uint32_t v, int n) {
	for (int k = n - 1; k >= 0; k--, w->bit++)
		if (v >> k & 1)
			w->p[w->bit / 8] |= (uint8_t)(0x80 >> (w->bit % 8));
}

/* An uncompressed (escape) 16-bit stereo CPE of `frames` frames, left i * 300
 * - 15000 and right its negation, then END. Returns the packet's length in
 * bytes. */
static size_t escape_packet(uint8_t *p, size_t cap, uint32_t frames) {
	memset(p, 0, cap);
	bits_t w = {p, 0};
	put(&w, 1, 3);  /* ID_CPE */
	put(&w, 0, 4);  /* element instance */
	put(&w, 0, 12); /* unused */
	put(&w, frames != 4096, 1);
	put(&w, 0, 2); /* bytes shifted */
	put(&w, 1, 1); /* escape */
	if (frames != 4096)
		put(&w, frames, 32);
	for (uint32_t i = 0; i < frames; i++) {
		int16_t l = (int16_t)(i * 300 - 15000);
		put(&w, (uint16_t)l, 16);
		put(&w, (uint16_t)-l, 16);
	}
	put(&w, 7, 3); /* ID_END */
	return (w.bit + 7) / 8;
}

/* Packets that are not well-formed ALAC are refused, never decoded past
 * their end. */
static void test_alac_bad_packets(void) {
	uint8_t c[24];
	make_config(c, 4096, 16, 2);
	char err[128];
	alac_dec_t *a = alac_dec_create(c, sizeof c, err, sizeof err);
	CHECK(a != NULL);
	if (!a)
		return;
	static int32_t out[4096 * 2];
	static uint8_t pkt[4096 * 4 + 64];

	/* A well-formed one decodes, left-justified. */
	size_t n = escape_packet(pkt, sizeof pkt, 100);
	CHECK(alac_dec_decode(a, pkt, n, out, 4096) == 100);
	CHECK(out[0] == -15000 * 65536 && out[1] == 15000 * 65536);
	CHECK(out[2 * 99] == (99 * 300 - 15000) * 65536 && out[2 * 99 + 1] == -(99 * 300 - 15000) * 65536);
	n = escape_packet(pkt, sizeof pkt, 4096);
	CHECK(alac_dec_decode(a, pkt, n, out, 4096) == 4096);
	/* More frames than the caller has room for, or than a packet holds. */
	CHECK(alac_dec_decode(a, pkt, n, out, 4095) == -1);
	n = escape_packet(pkt, sizeof pkt, 100);
	pkt[3] = 0x02; /* in the partial count: 100 + 2^24 frames */
	CHECK(alac_dec_decode(a, pkt, n, out, 4096) == -1);
	/* The packet cut short. */
	n = escape_packet(pkt, sizeof pkt, 100);
	CHECK(alac_dec_decode(a, pkt, n / 2, out, 4096) == -1);
	CHECK(alac_dec_decode(a, pkt, n - 10, out, 4096) == -1);

	const uint8_t empty[1] = {0};
	const uint8_t end_only[] = {0xe0};           /* END and no channel */
	const uint8_t cce[] = {0x40, 0, 0, 0};       /* a coupling element */
	const uint8_t cut[] = {0x20, 0x00, 0x00};    /* a compressed CPE's header cut short */
	CHECK(alac_dec_decode(a, empty, 0, out, 4096) == -1);
	CHECK(alac_dec_decode(a, end_only, sizeof end_only, out, 4096) == -1);
	CHECK(alac_dec_decode(a, cce, sizeof cce, out, 4096) == -1);
	CHECK(alac_dec_decode(a, cut, sizeof cut, out, 4096) == -1);

	/* One SCE of two frames, then END: a whole mono packet, but a stereo
	 * one with a channel missing. */
	memset(pkt, 0, sizeof pkt);
	bits_t w = {pkt, 0};
	put(&w, 0, 3 + 4 + 12); /* ID_SCE, instance, unused */
	put(&w, 0x9, 4);        /* partial, escape */
	put(&w, 2, 32);
	put(&w, 0x8000, 16);
	put(&w, 0x7fff, 16);
	put(&w, 7, 3);
	size_t mono = (w.bit + 7) / 8;
	CHECK(alac_dec_decode(a, pkt, mono, out, 4096) == -1);
	alac_dec_destroy(a);

	make_config(c, 4096, 16, 1);
	a = alac_dec_create(c, sizeof c, err, sizeof err);
	CHECK(a != NULL);
	if (!a)
		return;
	CHECK(alac_dec_decode(a, pkt, mono, out, 4096) == 2);
	CHECK(out[0] == INT32_MIN && out[1] == 0x7fff0000);
	/* A CPE is one channel too many. */
	n = escape_packet(pkt, sizeof pkt, 100);
	CHECK(alac_dec_decode(a, pkt, n, out, 4096) == -1);
	alac_dec_destroy(a);
}

void run_alac_tests(void) {
	RUN(test_alac_s16_bit_exact);
	RUN(test_alac_s24_bit_exact);
	RUN(test_alac_seek_exact);
	RUN(test_alac_gapless_album_exact);
	RUN(test_alac_truncated);
	RUN(test_alac_corrupt_packet);
	RUN(test_alac_routing);
	RUN(test_tags_alac);
	RUN(test_alac_config_checked);
	RUN(test_alac_bad_packets);
}
