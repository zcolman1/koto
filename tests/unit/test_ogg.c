#include "src/decoders/decoder.h"
#include "src/decoders/ogg.h"
#include "src/decoders/tags.h"
#include "test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FIX "build/fixtures/"

typedef struct {
	int32_t *pcm;
	long frames;
	int errors;       /* -1 returns */
	int tail_nonzero; /* reads after the end that did not return 0 */
	audio_format_t fmt;
	bool ok;
} pcm_t;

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

/* RMS of a - b over `samples` samples, as a fraction of full scale. */
static double rms_diff(const int32_t *a, const int32_t *b, long samples) {
	double sum = 0;
	for (long i = 0; i < samples; i++) {
		double e = ((double)a[i] - (double)b[i]) / 2147483648.0;
		sum += e * e;
	}
	return samples > 0 ? sqrt(sum / (double)samples) : 1.0;
}

/* `frames` is the source's length: the file's last granule, which the decoder
 * trims to. (ffmpeg's decode of a short file can end a block early, so the
 * reference only gives the samples, over the frames it has.) */
static void check_matches_reference(const char *ogg, const char *ref, uint32_t rate, int channels, long frames, double tol) {
	pcm_t a = decode_file(ogg), r = decode_file(ref);
	CHECK(a.ok && r.ok);
	CHECK(a.fmt.rate == rate && a.fmt.channels == channels && a.fmt.bits == 16);
	CHECK(a.frames == frames);
	CHECK(a.fmt.total_frames == (uint64_t)frames);
	CHECK(a.errors == 0 && a.tail_nonzero == 0);
	CHECK(r.frames <= a.frames && r.frames >= a.frames - 256);
	if (a.pcm && r.pcm && r.frames <= a.frames) {
		CHECK(rms_diff(a.pcm, r.pcm, r.frames * channels) < tol);
		CHECK((a.pcm[5000] & 0xffff) == 0); /* 16-bit, left-justified */
	}
	free(a.pcm);
	free(r.pcm);
}

static void test_vorbis_matches_reference(void) {
	check_matches_reference("vorbis_44k.ogg", "vorbis_44k_ref.wav", 44100, 2, 44100 * 4, 1e-3);
}

static void test_vorbis_mono(void) {
	check_matches_reference("vorbis_mono.ogg", "vorbis_mono_ref.wav", 44100, 1, 22050, 1e-3);
}

static void test_vorbis_seek_lands(void) {
	pcm_t r = decode_file("vorbis_44k_ref.wav");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "vorbis_44k.ogg", &fmt, err, sizeof err);
	CHECK(d != NULL && r.ok);
	if (d && r.pcm) {
		static int32_t buf[4096 * 2];
		CHECK(decoder_seek(d, 44100));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(rms_diff(buf, r.pcm + 44100 * 2, 4096 * 2) < 1e-3);
		/* back to the start, then past the end */
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(rms_diff(buf, r.pcm, 4096 * 2) < 1e-3);
		CHECK(!decoder_seek(d, 44100 * 4 + 1));
		/* exactly what a read from the start gives there, wherever in a
		 * block the frame falls, and after a read left part of one unread */
		pcm_t all = decode_file("vorbis_44k.ogg");
		static const long at[] = {0, 1, 1000, 44100, 88200 + 777, 44100 * 4 - 100};
		for (size_t k = 0; all.pcm && k < sizeof at / sizeof *at; k++) {
			long want = 44100 * 4 - at[k] < 4096 ? 44100 * 4 - at[k] : 4096;
			CHECK(decoder_read(d, buf, 333) == 333);
			CHECK(decoder_seek(d, (uint64_t)at[k]));
			CHECK(decoder_read(d, buf, 4096) == want);
			CHECK(memcmp(buf, all.pcm + at[k] * 2, (size_t)want * 2 * sizeof(int32_t)) == 0);
		}
		free(all.pcm);
	}
	if (d)
		decoder_close(d);
	free(r.pcm);
}

/* The three album cuts decode to exactly their lengths (the end granule trims
 * the last block, nothing is added at a start), each matches ffmpeg's decode,
 * and the cuts joined show no spike at the joins.
 *
 * (ffmpeg's decode of a cut ends up to 128 frames early, so its frames only
 * stand for the samples they cover. Those last frames are checked against
 * the unsplit source instead, within what a lossy cut can differ by.) */
static void test_vorbis_gapless_album(void) {
	static const long cut[3] = {41322, 47363, 43615}; /* the cuts of 2a's album, in frames */
	pcm_t a[3], r[3], whole = decode_file("album_whole.wav");
	long total = 0, start[3];
	CHECK(whole.ok && whole.frames == 3 * 44100);
	for (int i = 0; i < 3; i++) {
		char name[64];
		snprintf(name, sizeof name, "album_vorbis_%d.ogg", i + 1);
		a[i] = decode_file(name);
		snprintf(name, sizeof name, "album_vorbis_%d_ref.wav", i + 1);
		r[i] = decode_file(name);
		CHECK(a[i].ok && r[i].ok && a[i].errors == 0);
		CHECK(a[i].frames == cut[i]);
		CHECK(a[i].fmt.total_frames == (uint64_t)cut[i]);
		CHECK(r[i].frames <= a[i].frames && r[i].frames >= a[i].frames - 256);
		start[i] = total;
		total += a[i].frames;
	}
	CHECK(total == whole.frames);
	for (int i = 0; i < 3 && a[i].pcm && r[i].pcm && whole.pcm && total == whole.frames; i++) {
		CHECK(r[i].frames <= a[i].frames);
		CHECK(rms_diff(a[i].pcm, r[i].pcm, r[i].frames * 2) < 1e-3);
		/* around the join before this cut, on both sides: ours against the
		 * reference where there is one (-40 dBFS), else against the source */
		for (int side = 0; side < 2 && (i > 0 || side == 1); side++) {
			int c = side ? i : i - 1; /* the cut the window falls in */
			long from = side ? 0 : a[c].frames - 512, to = side ? 512 : a[c].frames;
			double peak_ref = 0, peak_src = 0;
			for (long k = from; k < to; k++)
				for (int ch = 0; ch < 2; ch++) {
					double v = (double)a[c].pcm[k * 2 + ch];
					if (k < r[c].frames)
						peak_ref = fmax(peak_ref, fabs(v - (double)r[c].pcm[k * 2 + ch]) / 2147483648.0);
					else
						peak_src = fmax(peak_src, fabs(v - (double)whole.pcm[(start[c] + k) * 2 + ch]) / 2147483648.0);
				}
			CHECK(peak_ref < 0.01);
			CHECK(peak_src < 0.1);
		}
	}
	/* Gapless: the cuts decoded track by track and joined equal the joined
	 * per-cut ffmpeg decodes, over the whole length and in a window around
	 * each join. (Not the unsplit source: each cut is its own lossy encode,
	 * so it differs from the source by the codec's own error, about 4e-3 RMS
	 * here, whatever the joins do.) Where ffmpeg's decode of a cut stops
	 * short of its end, those last frames are checked against the source
	 * above instead and taken as equal here. */
	if (total == whole.frames && a[0].pcm && a[1].pcm && a[2].pcm && r[0].pcm && r[1].pcm && r[2].pcm) {
		int32_t *cat = malloc((size_t)total * 2 * sizeof *cat), *ref = malloc((size_t)total * 2 * sizeof *ref);
		long pos = 0;
		for (int i = 0; i < 3; i++) {
			memcpy(cat + pos * 2, a[i].pcm, (size_t)a[i].frames * 2 * sizeof *cat);
			memcpy(ref + pos * 2, a[i].pcm, (size_t)a[i].frames * 2 * sizeof *ref);
			memcpy(ref + pos * 2, r[i].pcm, (size_t)r[i].frames * 2 * sizeof *ref);
			pos += a[i].frames;
		}
		CHECK(rms_diff(cat, ref, total * 2) < 1e-3);
		for (int j = 1; j < 3; j++)
			CHECK(rms_diff(cat + (start[j] - 512) * 2, ref + (start[j] - 512) * 2, 1024 * 2) < 1e-3);
		free(cat);
		free(ref);
	}
	for (int i = 0; i < 3; i++) {
		free(a[i].pcm);
		free(r[i].pcm);
	}
	free(whole.pcm);
}

static void test_vorbis_garbage_and_truncated(void) {
	char err[128] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "garbage.ogg", &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(err[0] != '\0');

	pcm_t t = decode_file("vorbis_truncated.ogg");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 44100 * 4);
	CHECK(t.errors <= 1);
	CHECK(t.tail_nonzero == 0);
	free(t.pcm);
}

/* A damaged copy of a file, opened from memory, read to the end, sought twice
 * and read again. Whatever stb_vorbis makes of the bytes, there is at most one
 * error per read pass, reads after an end return 0, and nothing crashes. */
static uint8_t fuzz_buf[1 << 16];

static void play_damaged(const uint8_t *bad, size_t n, const char *name) {
	FILE *m = fmemopen((void *)bad, n, "rb");
	CHECK(m != NULL);
	if (!m)
		return;
	audio_format_t fmt;
	char err[128];
	decoder_t *d = decoder_open_stream(m, name, &fmt, err, sizeof err);
	if (!d)
		return;
	uint64_t total = fmt.total_frames;
	for (int pass = 0; pass < 3; pass++) {
		if (pass > 0 && !decoder_seek(d, pass == 1 ? total / 2 : total / 5 * 4))
			continue;
		pcm_t p = drain(d, fmt);
		CHECK(p.errors <= 1 && p.tail_nonzero == 0);
		free(p.pcm);
	}
	decoder_close(d);
}

static size_t load_fixture(const char *name) {
	FILE *f = fopen(name, "rb");
	CHECK(f != NULL);
	if (!f)
		return 0;
	size_t n = fread(fuzz_buf, 1, sizeof fuzz_buf, f);
	fclose(f);
	return n;
}

static uint8_t *find_bytes(uint8_t *buf, size_t n, const char *needle, size_t len) {
	for (size_t i = 0; i + len <= n; i++)
		if (memcmp(buf + i, needle, len) == 0)
			return buf + i;
	return NULL;
}

/* The headers are trusted by stb_vorbis's setup: a damaged length, count or
 * codebook must fail the open (or play out), never crash. */
static void test_vorbis_damaged_headers(void) {
	static uint8_t bad[1 << 16];
	size_t n = load_fixture(FIX "vorbis_44k.ogg");
	CHECK(n > 4000 && n < sizeof fuzz_buf);
	uint8_t *com = find_bytes(fuzz_buf, n, "\x03vorbis", 7);
	uint8_t *setup = find_bytes(fuzz_buf, n, "\x05vorbis", 7);
	CHECK(com && setup);
	if (!com || !setup)
		return;
	uint32_t vendor = (uint32_t)com[7] | (uint32_t)com[8] << 8 | (uint32_t)com[9] << 16 | (uint32_t)com[10] << 24;
	static const uint32_t big[] = {0x7fffffffu, 0xffffffffu, 0x40000000u, 0x10000u, 0x1fffffffu};
	for (size_t k = 0; k < sizeof big / sizeof *big; k++) {
		memcpy(bad, fuzz_buf, n);
		uint8_t *v = bad + (com - fuzz_buf) + 7;
		for (int b = 0; b < 4; b++)
			v[b] = (uint8_t)(big[k] >> (8 * b)); /* the vendor length */
		play_damaged(bad, n, "x.ogg");
		memcpy(bad, fuzz_buf, n);
		v = bad + (com - fuzz_buf) + 11 + vendor;
		for (int b = 0; b < 4; b++)
			v[b] = (uint8_t)(big[k] >> (8 * b)); /* the comment count */
		play_damaged(bad, n, "x.ogg");
		memcpy(bad, fuzz_buf, n);
		v = bad + (com - fuzz_buf) + 11 + vendor + 4;
		for (int b = 0; b < 4; b++)
			v[b] = (uint8_t)(big[k] >> (8 * b)); /* the first comment's length */
		play_damaged(bad, n, "x.ogg");
	}
	/* the comment count claiming comments the packet does not hold must fail the open */
	memcpy(bad, fuzz_buf, n);
	bad[(com - fuzz_buf) + 11 + vendor] = 0xff;
	FILE *m = fmemopen(bad, n, "rb");
	audio_format_t fmt;
	char err[128];
	CHECK(m && decoder_open_stream(m, "x.ogg", &fmt, err, sizeof err) == NULL);
	/* the setup header, strided over its first 300 bytes */
	for (size_t off = 7; off < 300 && (size_t)(setup - fuzz_buf) + off < n; off += 11)
		for (int bit = 0; bit < 8; bit += 3) {
			memcpy(bad, fuzz_buf, n);
			bad[(setup - fuzz_buf) + off] ^= (uint8_t)(1 << bit);
			play_damaged(bad, n, "x.ogg");
		}
	/* the identification header */
	for (size_t off = 0; off < 60; off += 3) {
		memcpy(bad, fuzz_buf, n);
		bad[off] ^= 0xff;
		play_damaged(bad, n, "x.ogg");
	}
}

/* Seeking in a damaged file: stb_vorbis asserts on page positions that do not
 * add up (compiled out here), so it must fail or land, not abort or write
 * outside the read's buffer. R1_FUZZ_N raises the count for a long run. */
static void test_vorbis_seek_after_corruption(void) {
	static uint8_t bad[1 << 16];
	size_t n = load_fixture(FIX "vorbis_44k.ogg");
	const char *env = getenv("R1_FUZZ_N");
	unsigned seeds = env ? (unsigned)atoi(env) : 8;
	for (unsigned seed = 1; seed <= seeds; seed++) {
		memcpy(bad, fuzz_buf, n);
		unsigned x = seed * 2654435761u;
		for (int k = 0; k < 6; k++) { /* a page's "OggS" or its header fields */
			x = x * 1664525u + 1013904223u;
			uint8_t *p = find_bytes(bad + (x >> 8) % (n - 100), 100, "OggS", 4);
			if (p)
				p[(x >> 4) % 27] ^= 0x5a;
			bad[(x >> 8) % n] ^= 1;
		}
		play_damaged(bad, n, "x.ogg");
	}
}

/* A bounded, deterministic bit-flip fuzz over the whole file, headers
 * included. R1_FUZZ_N raises the iteration count for a long run. */
static void test_vorbis_fuzz(void) {
	static uint8_t bad[1 << 16];
	const char *names[] = {FIX "vorbis_mono.ogg", FIX "vorbis_44k.ogg"};
	const char *env = getenv("R1_FUZZ_N");
	int iters = env ? atoi(env) : 8;
	for (int k = 0; k < 2; k++) {
		size_t n = load_fixture(names[k]);
		CHECK(n > 1000 && n < sizeof fuzz_buf);
		for (unsigned seed = 1; seed <= 4; seed++) {
			unsigned x = seed * 40503u + (unsigned)k;
			for (int it = 0; it < iters; it++) {
				memcpy(bad, fuzz_buf, n);
				x = x * 1664525u + 1013904223u;
				int flips = 1 + (int)(x >> 28) % 4;
				for (int f = 0; f < flips; f++) {
					x = x * 1664525u + 1013904223u;
					/* a third of the flips land in the first 2 KB (the headers) */
					size_t at = (x >> 4) % 3 == 0 ? (x >> 8) % (n < 2048 ? n : 2048) : (x >> 8) % n;
					bad[at] ^= (uint8_t)(1u << ((x >> 1) & 7));
				}
				play_damaged(bad, n, "x.ogg");
			}
		}
	}
}

static void test_vorbis_supported_paths(void) {
	CHECK(decoder_supported_path("a.ogg"));
	CHECK(decoder_supported_path("/x/A.OGA"));
	CHECK(decoder_supported_path("a.opus"));
	CHECK(decoder_supported_path("/x/A.OPUS"));
	media_tags_t t;
	CHECK(tags_read(FIX "sniff_opus.opus", &t, NULL, 0));
}

static void test_media_kind_ogg_sniff(void) {
	CHECK(media_kind_of(FIX "vorbis_44k.ogg") == MEDIA_VORBIS);
	CHECK(media_kind_of(FIX "tagged.ogg") == MEDIA_VORBIS);
	CHECK(media_kind_of(FIX "noext_vorbis") == MEDIA_VORBIS);
	CHECK(media_kind_of(FIX "sniff_opus.ogg") == MEDIA_OPUS);
	CHECK(media_kind_of(FIX "sniff_opus.opus") == MEDIA_OPUS);
	CHECK(media_kind_of(FIX "noext_opus") == MEDIA_OPUS);
	CHECK(media_kind_of("/nonexistent/a.OPUS") == MEDIA_OPUS);
	/* an .ogg that is neither */
	CHECK(media_kind_of(FIX "garbage.ogg") == MEDIA_NONE);
	CHECK(media_kind_of("tests/fixtures/make_fixtures.sh") == MEDIA_NONE);
	CHECK(media_kind_of("/nonexistent/a.ogg") == MEDIA_NONE);
}

static void test_tags_vorbis(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "tagged.ogg", &t, err, sizeof err));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0 && !t.title_from_name);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album_artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 3 && t.disc == 1 && t.year == 2006);
	CHECK(strcmp(t.codec, "VORBIS") == 0);
	CHECK(t.rate == 44100 && t.channels == 2 && t.bits == 0);
	CHECK(t.cover_length == 0);
	/* the 90 KB picture is not audio: counted, it would add 720 kbps */
	CHECK(t.kbps > 0 && t.kbps < 200);
	CHECK(fabsf(t.gain.track_db - -6.02f) < 0.005f && fabsf(t.gain.track_peak - 0.5f) < 0.005f);
	CHECK(fabsf(t.gain.album_db - -3.50f) < 0.005f && fabsf(t.gain.album_peak - 0.75f) < 0.005f);

	/* The duration is the decoder's, to the millisecond. */
	char err2[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(FIX "tagged.ogg", &fmt, err2, sizeof err2);
	CHECK(d != NULL);
	if (d) {
		uint64_t want = fmt.total_frames * 1000 / fmt.rate;
		CHECK(t.duration_ms + 1 >= want && t.duration_ms <= want + 1);
		decoder_close(d);
	}
	CHECK(t.duration_ms >= 999 && t.duration_ms <= 1001);

	media_gain_t g;
	CHECK(tags_read_gain(FIX "tagged.ogg", &g));
	CHECK(g.track_db == t.gain.track_db && g.track_peak == t.gain.track_peak);
	CHECK(g.album_db == t.gain.album_db && g.album_peak == t.gain.album_peak);

	/* No tags: the title is the file name; the gain is unknown. */
	CHECK(tags_read(FIX "vorbis_44k.ogg", &t, err, sizeof err));
	CHECK(strcmp(t.title, "vorbis_44k") == 0 && t.title_from_name);
	CHECK(isnan(t.gain.track_db) && isnan(t.gain.album_db));
	CHECK(t.duration_ms == 4000);

	CHECK(!tags_read(FIX "garbage.ogg", &t, err, sizeof err));
	CHECK(!tags_read_gain(FIX "garbage.ogg", &g));
	/* cut off in the audio: the headers are whole, so the tags read */
	CHECK(tags_read(FIX "vorbis_truncated.ogg", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "VORBIS") == 0 && t.rate == 44100);
}

typedef struct {
	int n, big;
	bool title;
	size_t stop_after;
} cb_t;

static bool count_cb(void *ctx, const char *key, size_t klen, const char *val, size_t vlen) {
	(void)val;
	cb_t *c = ctx;
	c->n++;
	if (klen == 5 && memcmp(key, "TITLE", 5) == 0 && vlen == 9)
		c->title = true;
	if (klen == 22 && memcmp(key, "METADATA_BLOCK_PICTURE", 22) == 0)
		c->big++;
	return !c->stop_after || (size_t)c->n < c->stop_after;
}

static void test_ogg_comment_reader(void) {
	FILE *f = fopen(FIX "tagged.ogg", "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	cb_t c = {0};
	/* the 90 KB picture comment is skipped; the other rest are delivered */
	CHECK(ogg_read_comments(f, "\x03vorbis", 7, count_cb, &c, NULL));
	CHECK(c.big == 0 && c.title && c.n >= 12);
	/* the callback can stop the read */
	cb_t s = {.stop_after = 2};
	CHECK(ogg_read_comments(f, "\x03vorbis", 7, count_cb, &s, NULL));
	CHECK(s.n == 2);
	/* the sizes: every comment, the picture too, though the read stops */
	ogg_comment_sizes_t z, z2;
	cb_t all = {0}, two = {.stop_after = 2};
	CHECK(ogg_read_comments(f, "\x03vorbis", 7, count_cb, &all, &z));
	CHECK(z.count == (uint32_t)all.n + 1 && z.vendor > 0);
	CHECK(z.skipped > 64 * 1024 && z.bytes > 64 * 1024);
	CHECK(ogg_read_comments(f, "\x03vorbis", 7, count_cb, &two, &z2) && two.n == 2);
	CHECK(z2.count == z.count && z2.bytes == z.bytes && z2.skipped == z.skipped && z2.vendor == z.vendor);
	/* another codec's magic */
	cb_t o = {0};
	CHECK(!ogg_read_comments(f, "OpusTags", 8, count_cb, &o, NULL) && o.n == 0);

	uint32_t serial;
	uint8_t h[27];
	CHECK(fseek(f, 0, SEEK_SET) == 0 && fread(h, 1, 27, f) == 27);
	serial = (uint32_t)h[14] | (uint32_t)h[15] << 8 | (uint32_t)h[16] << 16 | (uint32_t)h[17] << 24;
	uint64_t g = 0;
	CHECK(ogg_last_granule(f, serial, &g) && g == 44100);
	CHECK(!ogg_last_granule(f, serial + 1, &g));
	fclose(f);
}

/* --- Opus ------------------------------------------------------------------ */

static void test_opus_matches_reference(void) {
	/* the source's length: the decoder trims the pre-skip and the end */
	check_matches_reference("opus_48k.opus", "opus_48k_ref.wav", 48000, 2, 48000, 2e-3);
}

/* A seek lands on the right frame, and the decode converges on the reference.
 * Not at once: Opus predicts each frame's energies from the last, so a decoder
 * started mid-stream (opusfile pre-rolls 80 ms) is off at first and closes in
 * by half every 20 ms. On this pure tone that is 4e-2 RMS in the first 20 ms
 * (a wrong frame would be of the order of 1) and under 2e-3 from 60 ms on. */
static void test_opus_seek_lands(void) {
	pcm_t r = decode_file("opus_48k_ref.wav");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "opus_48k.opus", &fmt, err, sizeof err);
	CHECK(d != NULL && r.ok && r.frames > 24000 + 12288);
	if (d && r.pcm) {
		static int32_t buf[12288 * 2];
		CHECK(decoder_seek(d, 24000));
		CHECK(decoder_read(d, buf, 12288) == 12288);
		CHECK(rms_diff(buf, r.pcm + 24000 * 2, 960 * 2) < 0.1);
		CHECK(rms_diff(buf + 8192 * 2, r.pcm + (24000 + 8192) * 2, 4096 * 2) < 2e-3);
		/* back to the start (where the decode is exact), then past the end */
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(rms_diff(buf, r.pcm, 4096 * 2) < 2e-3);
		CHECK(!decoder_seek(d, 48000 + 1));
		/* and a seek to the very end reads nothing */
		CHECK(decoder_seek(d, 48000));
		CHECK(decoder_read(d, buf, 4096) == 0);
		CHECK(decoder_seek(d, 100));
		CHECK(decoder_read(d, buf, 4096) == 4096);
	}
	if (d)
		decoder_close(d);
	free(r.pcm);
}

/* The three cuts of the album (resampled to 48 kHz) decode to exactly their
 * lengths, each matches ffmpeg's decode, and the cuts joined equal the joined
 * per-cut references, over the whole length and around each join. (ffmpeg's
 * decode of a cut can stop a block early: those last frames are taken as
 * equal.) */
static void test_opus_gapless_album(void) {
	static const long cut[3] = {44976, 51552, 47472}; /* 48000 * (0.937, 2.011 - 0.937, 3 - 2.011) */
	pcm_t a[3], r[3];
	long total = 0, start[3];
	for (int i = 0; i < 3; i++) {
		char name[64];
		snprintf(name, sizeof name, "album_opus_%d.opus", i + 1);
		a[i] = decode_file(name);
		snprintf(name, sizeof name, "album_opus_%d_ref.wav", i + 1);
		r[i] = decode_file(name);
		CHECK(a[i].ok && r[i].ok && a[i].errors == 0 && a[i].tail_nonzero == 0);
		CHECK(a[i].fmt.rate == 48000 && a[i].fmt.channels == 2);
		CHECK(a[i].frames == cut[i]);
		CHECK(a[i].fmt.total_frames == (uint64_t)cut[i]);
		CHECK(r[i].frames <= a[i].frames && r[i].frames >= a[i].frames - 1024);
		start[i] = total;
		total += a[i].frames;
	}
	CHECK(total == 144000);
	if (a[0].pcm && a[1].pcm && a[2].pcm && r[0].pcm && r[1].pcm && r[2].pcm && total == 144000) {
		int32_t *cat = malloc((size_t)total * 2 * sizeof *cat), *ref = malloc((size_t)total * 2 * sizeof *ref);
		long pos = 0;
		for (int i = 0; i < 3; i++) {
			CHECK(r[i].frames <= a[i].frames);
			memcpy(cat + pos * 2, a[i].pcm, (size_t)a[i].frames * 2 * sizeof *cat);
			memcpy(ref + pos * 2, a[i].pcm, (size_t)a[i].frames * 2 * sizeof *ref);
			memcpy(ref + pos * 2, r[i].pcm, (size_t)r[i].frames * 2 * sizeof *ref);
			CHECK(rms_diff(a[i].pcm, r[i].pcm, r[i].frames * 2) < 2e-3);
			pos += a[i].frames;
		}
		CHECK(rms_diff(cat, ref, total * 2) < 2e-3);
		for (int j = 1; j < 3; j++)
			CHECK(rms_diff(cat + (start[j] - 512) * 2, ref + (start[j] - 512) * 2, 1024 * 2) < 2e-3);
		free(cat);
		free(ref);
	}
	for (int i = 0; i < 3; i++) {
		free(a[i].pcm);
		free(r[i].pcm);
	}
}

static void test_opus_garbage_and_truncated(void) {
	char err[128] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "garbage.opus", &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(err[0] != '\0');

	pcm_t t = decode_file("opus_truncated.opus");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 48000);
	CHECK(t.errors <= 1);
	CHECK(t.tail_nonzero == 0);
	free(t.pcm);
}

/* An .ogg that holds Opus reaches Opus (decoder_open sniffs it), and so does
 * one with no extension. */
static void test_opus_routing(void) {
	const char *names[] = {FIX "sniff_opus.ogg", FIX "noext_opus", FIX "sniff_opus.opus"};
	for (int i = 0; i < 3; i++) {
		char err[128];
		audio_format_t fmt = {0};
		decoder_t *d = decoder_open(names[i], &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (d) {
			CHECK(fmt.rate == 48000 && fmt.channels == 2 && fmt.bits == 16 && fmt.total_frames == 48000);
			decoder_close(d);
		}
	}
}

/* The Ogg page checksum, so that a damaged page can be made valid again and
 * reach the codec: a flipped bit alone only gets the page dropped. */
static uint32_t ogg_crc(const uint8_t *p, size_t n) {
	static uint32_t tab[256];
	static bool init;
	if (!init) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t r = i << 24;
			for (int k = 0; k < 8; k++)
				r = r & 0x80000000u ? (r << 1) ^ 0x04c11db7u : r << 1;
			tab[i] = r;
		}
		init = true;
	}
	uint32_t crc = 0;
	for (size_t i = 0; i < n; i++)
		crc = (crc << 8) ^ tab[((crc >> 24) ^ p[i]) & 0xff];
	return crc;
}

static void fix_page_crcs(uint8_t *b, size_t n) {
	size_t at = 0;
	while (at + 27 <= n) {
		if (memcmp(b + at, "OggS", 4) != 0) {
			at++;
			continue;
		}
		size_t hdr = 27 + b[at + 26], body = 0;
		if (at + hdr > n)
			return;
		for (size_t i = 0; i < b[at + 26]; i++)
			body += b[at + 27 + i];
		if (at + hdr + body > n)
			return;
		memset(b + at + 22, 0, 4);
		uint32_t crc = ogg_crc(b + at, hdr + body);
		for (int k = 0; k < 4; k++)
			b[at + 22 + k] = (uint8_t)(crc >> (8 * k));
		at += hdr + body;
	}
}

/* --- A large comment header ------------------------------------------------ */

/* One Ogg page of stream `serial`, with its checksum. */
static bool put_page(FILE *out, uint8_t flags, uint64_t granule, uint32_t serial, uint32_t seq, const uint8_t *lace,
					 int nseg, const uint8_t *body, size_t blen) {
	static uint8_t page[27 + 255 + 255 * 255];
	memcpy(page, "OggS", 4);
	page[4] = 0;
	page[5] = flags;
	for (int k = 0; k < 8; k++)
		page[6 + k] = (uint8_t)(granule >> (8 * k));
	for (int k = 0; k < 4; k++) {
		page[14 + k] = (uint8_t)(serial >> (8 * k));
		page[18 + k] = (uint8_t)(seq >> (8 * k));
		page[22 + k] = 0;
	}
	page[26] = (uint8_t)nseg;
	memcpy(page + 27, lace, (size_t)nseg);
	memcpy(page + 27 + nseg, body, blen);
	uint32_t crc = ogg_crc(page, 27 + (size_t)nseg + blen);
	for (int k = 0; k < 4; k++)
		page[22 + k] = (uint8_t)(crc >> (8 * k));
	return fwrite(page, 1, 27 + (size_t)nseg + blen, out) == 27 + (size_t)nseg + blen;
}

/* One header packet on pages of its own (granule 0), from *seq on. */
static bool put_packet(FILE *out, uint32_t serial, uint32_t *seq, const uint8_t *p, size_t n) {
	size_t at = 0;
	bool first = true, ended = false;
	while (!ended) {
		uint8_t lace[255];
		int nseg = 0;
		size_t start = at;
		while (nseg < 255 && !ended) {
			size_t k = n - at < 255 ? n - at : 255;
			lace[nseg++] = (uint8_t)k;
			at += k;
			ended = k < 255;
		}
		if (!put_page(out, first ? 0 : 1, 0, serial, (*seq)++, lace, nseg, p + start, at - start))
			return false;
		first = false;
	}
	return true;
}

/* vorbis_44k.ogg with its comment header replaced by one holding a single
 * comment, "COMMENT=" and then `fill` bytes: the same audio packets, on pages
 * numbered on from the new headers. At path (a new temporary file). */
static bool write_big_comment(char *path, size_t fill) {
	size_t n = load_fixture(FIX "vorbis_44k.ogg");
	if (n < 4000 || n >= sizeof fuzz_buf)
		return false;
	/* The packets of the first pages: identification, comments, setup. */
	static uint8_t pkt[3][1 << 15];
	size_t plen[3] = {0}, at = 0, audio = 0;
	int np = 0;
	while (np < 3 && at + 27 <= n) {
		size_t nseg = fuzz_buf[at + 26], body = at + 27 + nseg;
		for (size_t i = 0; i < nseg && np < 3; i++) {
			size_t k = fuzz_buf[at + 27 + i];
			if (plen[np] + k > sizeof pkt[0] || body + k > n)
				return false;
			memcpy(pkt[np] + plen[np], fuzz_buf + body, k);
			plen[np] += k;
			body += k;
			if (k < 255)
				np++;
		}
		at = body;
	}
	audio = at; /* the setup packet ends its page */
	uint32_t serial = (uint32_t)fuzz_buf[14] | (uint32_t)fuzz_buf[15] << 8 | (uint32_t)fuzz_buf[16] << 16 |
					  (uint32_t)fuzz_buf[17] << 24;
	uint32_t vendor = (uint32_t)pkt[1][7] | (uint32_t)pkt[1][8] << 8 | (uint32_t)pkt[1][9] << 16 |
					  (uint32_t)pkt[1][10] << 24;
	if (np < 3 || memcmp(pkt[1], "\x03vorbis", 7) != 0 || 11 + (size_t)vendor > plen[1])
		return false;
	size_t clen = 11 + vendor + 4 + 4 + 8 + fill + 1;
	uint8_t *com = malloc(clen);
	if (!com)
		return false;
	memcpy(com, pkt[1], 11 + vendor);
	uint8_t *q = com + 11 + vendor;
	uint32_t len = (uint32_t)(8 + fill);
	const uint32_t fields[2] = {1, len};
	for (int w = 0; w < 2; w++)
		for (int k = 0; k < 4; k++)
			*q++ = (uint8_t)(fields[w] >> (8 * k));
	memcpy(q, "COMMENT=", 8);
	memset(q + 8, 'A', fill);
	q[8 + fill] = 1; /* the framing bit */
	int fd = mkstemp(path);
	FILE *out = fd >= 0 ? fdopen(fd, "wb") : NULL;
	bool ok = out && fwrite(fuzz_buf, 1, 27 + fuzz_buf[26] + plen[0], out) == 27 + fuzz_buf[26] + plen[0];
	uint32_t seq = 1;
	ok = ok && put_packet(out, serial, &seq, com, clen) && put_packet(out, serial, &seq, pkt[2], plen[2]);
	free(com);
	/* The audio pages, renumbered. */
	while (ok && audio + 27 <= n) {
		size_t nseg = fuzz_buf[audio + 26], body = 0;
		for (size_t i = 0; i < nseg; i++)
			body += fuzz_buf[audio + 27 + i];
		uint64_t granule = 0;
		for (int k = 0; k < 8; k++)
			granule |= (uint64_t)fuzz_buf[audio + 6 + k] << (8 * k);
		ok = audio + 27 + nseg + body <= n && put_page(out, fuzz_buf[audio + 5], granule, serial, seq++,
													   fuzz_buf + audio + 27, (int)nseg, fuzz_buf + audio + 27 + nseg, body);
		audio += 27 + nseg + body;
	}
	if (out && fclose(out) != 0)
		ok = false;
	else if (!out && fd >= 0)
		close(fd);
	return ok;
}

/* A comment header bigger than stb_vorbis's setup block (a cover of a few MB,
 * which METADATA_BLOCK_PICTURE often is) opens and plays as the file without
 * it does; so does one over dec_vorbis.c's COMMENTS_MAX, which stb never sees. */
static void test_vorbis_large_comment(void) {
	char path[] = "/tmp/r1vorbisXXXXXX", err[128] = "";
	CHECK(write_big_comment(path, 1 * 1024 * 1024));
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	if (!d)
		fprintf(stderr, "big comment: %s\n", err);
	CHECK(d != NULL);
	pcm_t want = decode_file("vorbis_44k.ogg");
	if (d) {
		pcm_t got = drain(d, fmt);
		CHECK(got.frames == 44100 * 4 && got.frames == want.frames && got.errors == 0);
		CHECK(got.pcm && want.pcm && memcmp(got.pcm, want.pcm, (size_t)want.frames * 2 * sizeof(int32_t)) == 0);
		free(got.pcm);
		decoder_close(d);
	}
	free(want.pcm);
	media_tags_t t, plain;
	CHECK(tags_read(path, &t, err, sizeof err) && strcmp(t.codec, "VORBIS") == 0 && t.duration_ms == 4000);
	/* the bit rate is the audio's, as without the comment */
	CHECK(tags_read(FIX "vorbis_44k.ogg", &plain, err, sizeof err));
	CHECK(t.kbps + 1 >= plain.kbps && t.kbps <= plain.kbps + 1);
	unlink(path);

	char over[] = "/tmp/r1vorbisXXXXXX";
	CHECK(write_big_comment(over, 2500 * 1024));
	err[0] = '\0';
	d = decoder_open(over, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		pcm_t got = drain(d, fmt);
		CHECK(got.frames == 44100 * 4 && got.errors == 0);
		free(got.pcm);
		decoder_close(d);
	}
	unlink(over);
}

/* A bounded, deterministic bit-flip fuzz over the whole file, headers
 * included, half of it with the page checksums repaired so the codec sees the
 * damage. R1_FUZZ_N raises the iteration count for a long run. */
static void test_opus_fuzz(void) {
	static uint8_t bad[1 << 16];
	const char *names[] = {FIX "opus_48k.opus", FIX "tagged.opus"};
	const char *env = getenv("R1_FUZZ_N");
	int iters = env ? atoi(env) : 8;
	for (int k = 0; k < 2; k++) {
		size_t n = load_fixture(names[k]);
		CHECK(n > 1000 && n < sizeof fuzz_buf);
		for (unsigned seed = 1; seed <= 4; seed++) {
			unsigned x = seed * 40503u + (unsigned)k;
			for (int it = 0; it < iters; it++) {
				memcpy(bad, fuzz_buf, n);
				x = x * 1664525u + 1013904223u;
				int flips = 1 + (int)(x >> 28) % 4;
				for (int f = 0; f < flips; f++) {
					x = x * 1664525u + 1013904223u;
					/* a third of the flips land in the first 2 KB (the headers) */
					size_t at = (x >> 4) % 3 == 0 ? (x >> 8) % (n < 2048 ? n : 2048) : (x >> 8) % n;
					bad[at] ^= (uint8_t)(1u << ((x >> 1) & 7));
				}
				if (it & 1)
					fix_page_crcs(bad, n);
				play_damaged(bad, n, "x.opus");
			}
		}
	}
}

/* The header packets, a byte at a time with the checksums repaired: a
 * damaged OpusHead or OpusTags fails the open or plays out, never crashes. */
static void test_opus_damaged_headers(void) {
	static uint8_t bad[1 << 16];
	size_t n = load_fixture(FIX "tagged.opus");
	CHECK(n > 1000 && n < sizeof fuzz_buf);
	uint8_t *tags = find_bytes(fuzz_buf, n, "OpusTags", 8);
	CHECK(tags != NULL);
	for (size_t off = 0; off < 120; off += 7)
		for (int bit = 0; bit < 8; bit += 3) {
			memcpy(bad, fuzz_buf, n);
			bad[off] ^= (uint8_t)(1 << bit);
			fix_page_crcs(bad, n);
			play_damaged(bad, n, "x.opus");
		}
	for (size_t off = 8; tags && off < 100; off += 5) {
		memcpy(bad, fuzz_buf, n);
		bad[(tags - fuzz_buf) + off] = 0xff; /* lengths and counts */
		fix_page_crcs(bad, n);
		play_damaged(bad, n, "x.opus");
	}
}

static void test_tags_opus_r128(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(tags_read(FIX "tagged.opus", &t, err, sizeof err));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0 && !t.title_from_name);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0 && strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.codec, "OPUS") == 0);
	CHECK(t.rate == 48000 && t.channels == 2 && t.bits == 0);
	/* R128 wins over REPLAYGAIN_TRACK_GAIN (-6.02): -1536 / 256 + 5; no peak */
	CHECK(fabsf(t.gain.track_db - -1.0f) < 0.005f);
	CHECK(isnan(t.gain.track_peak));
	/* the album has no R128 tag: ReplayGain's stands */
	CHECK(fabsf(t.gain.album_db - -3.50f) < 0.005f && fabsf(t.gain.album_peak - 0.75f) < 0.005f);

	/* The duration is the decoder's, to the millisecond. */
	char err2[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(FIX "tagged.opus", &fmt, err2, sizeof err2);
	CHECK(d != NULL);
	if (d) {
		uint64_t want = fmt.total_frames * 1000 / fmt.rate;
		CHECK(t.duration_ms + 1 >= want && t.duration_ms <= want + 1);
		decoder_close(d);
	}
	CHECK(t.duration_ms >= 999 && t.duration_ms <= 1001);

	media_gain_t g;
	CHECK(tags_read_gain(FIX "tagged.opus", &g));
	CHECK(g.track_db == t.gain.track_db && isnan(g.track_peak));
	CHECK(g.album_db == t.gain.album_db && g.album_peak == t.gain.album_peak);

	/* No tags: the title is the file name; the gain is unknown. */
	CHECK(tags_read(FIX "opus_48k.opus", &t, err, sizeof err));
	CHECK(strcmp(t.title, "opus_48k") == 0 && t.title_from_name);
	CHECK(isnan(t.gain.track_db) && isnan(t.gain.album_db));
	CHECK(t.duration_ms == 1000);

	CHECK(!tags_read(FIX "garbage.opus", &t, err, sizeof err));
	CHECK(!tags_read_gain(FIX "garbage.opus", &g));
	/* cut off inside the identification header: refused from the bytes
	 * read, never from what the buffer held before */
	const char *cut_from[] = {FIX "tagged.ogg", FIX "tagged.opus"};
	for (int k = 0; k < 2; k++) {
		size_t n = load_fixture(cut_from[k]);
		char cut[64];
		snprintf(cut, sizeof cut, "/tmp/r1cut%d%s", (int)getpid(), k ? ".opus" : ".ogg");
		FILE *o = fopen(cut, "wb");
		size_t len = k ? 27 + 12 : 27 + 16; /* the least that is read, one byte short of the header */
		CHECK(o && n > 64 && fuzz_buf[26] == 1 && fwrite(fuzz_buf, 1, len, o) == len && fclose(o) == 0);
		CHECK(!tags_read(cut, &t, err, sizeof err));
		unlink(cut);
	}
	/* cut off in the audio: the headers are whole, so the tags read */
	CHECK(tags_read(FIX "opus_truncated.opus", &t, err, sizeof err));
	CHECK(strcmp(t.codec, "OPUS") == 0 && t.rate == 48000);
}

void run_ogg_tests(void) {
	RUN(test_vorbis_matches_reference);
	RUN(test_vorbis_mono);
	RUN(test_vorbis_seek_lands);
	RUN(test_vorbis_gapless_album);
	RUN(test_vorbis_garbage_and_truncated);
	RUN(test_vorbis_damaged_headers);
	RUN(test_vorbis_seek_after_corruption);
	RUN(test_vorbis_fuzz);
	RUN(test_vorbis_large_comment);
	RUN(test_vorbis_supported_paths);
	RUN(test_media_kind_ogg_sniff);
	RUN(test_tags_vorbis);
	RUN(test_ogg_comment_reader);
	RUN(test_opus_matches_reference);
	RUN(test_opus_seek_lands);
	RUN(test_opus_gapless_album);
	RUN(test_opus_garbage_and_truncated);
	RUN(test_opus_routing);
	RUN(test_opus_damaged_headers);
	RUN(test_opus_fuzz);
	RUN(test_tags_opus_r128);
}
