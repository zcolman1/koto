#define _GNU_SOURCE /* fopencookie */
#include "src/decoders/decoder.h"
#include "src/decoders/decoder_priv.h"
#include "test.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FIX "build/fixtures/"

typedef struct {
	int32_t *pcm;
	long frames;
	int errors; /* number of -1 returns */
	int tail_nonzero; /* reads after the end that did not return 0 */
	audio_format_t fmt;
	bool ok;
} decoded_t;

/* Decode a whole file, looping decoder_read until it returns 0. */
static decoded_t decode_all(const char *name) {
	decoded_t r = {0};
	char path[256], err[128];
	snprintf(path, sizeof path, FIX "%s", name);
	decoder_t *d = decoder_open(path, &r.fmt, err, sizeof err);
	if (!d)
		return r;
	r.ok = true;
	long cap = 0;
	for (;;) {
		if (r.frames + 4096 > cap) {
			cap = cap ? cap * 2 : 65536;
			r.pcm = realloc(r.pcm, (size_t)cap * r.fmt.channels * sizeof(int32_t));
		}
		long n = decoder_read(d, r.pcm + r.frames * r.fmt.channels, 4096);
		if (n == 0)
			break;
		if (n < 0) {
			r.errors++;
			if (r.errors > 100)
				break;
			continue;
		}
		r.frames += n;
	}
	for (int i = 0; i < 3; i++)
		if (decoder_read(d, r.pcm ? r.pcm : (int32_t[4096]){0}, 1) != 0)
			r.tail_nonzero++;
	decoder_close(d);
	return r;
}

static void test_flac16_matches_wav_exactly(void) {
	decoded_t f = decode_all("s16_48k.flac"), w = decode_all("s16_48k.wav");
	CHECK(f.ok && w.ok);
	CHECK(f.fmt.rate == 48000 && f.fmt.channels == 2 && f.fmt.bits == 16 && f.fmt.total_frames == 48000);
	CHECK(w.fmt.rate == 48000 && w.fmt.channels == 2 && w.fmt.bits == 16 && w.fmt.total_frames == 48000);
	CHECK(f.frames == 48000 && w.frames == 48000);
	CHECK(f.pcm && w.pcm && memcmp(f.pcm, w.pcm, 48000 * 2 * sizeof(int32_t)) == 0);
	free(f.pcm);
	free(w.pcm);
}

static void test_flac24_matches_wav_exactly(void) {
	decoded_t f = decode_all("s24_44k.flac"), w = decode_all("s24_44k.wav");
	CHECK(f.ok && w.ok);
	CHECK(f.fmt.rate == 44100 && f.fmt.channels == 2 && f.fmt.bits == 24 && f.fmt.total_frames == 57330);
	CHECK(w.fmt.bits == 24 && w.fmt.total_frames == 57330);
	CHECK(f.frames == 57330 && w.frames == 57330);
	CHECK(f.pcm && w.pcm && memcmp(f.pcm, w.pcm, 57330 * 2 * sizeof(int32_t)) == 0);
	if (w.pcm)
		CHECK((w.pcm[1000] & 0xff) == 0); /* left-justified 24-bit */
	free(f.pcm);
	free(w.pcm);
}

static void test_wav32_reports_32_bits(void) {
	decoded_t w = decode_all("s32_48k.wav");
	CHECK(w.ok);
	CHECK(w.fmt.bits == 32 && w.fmt.rate == 48000 && w.fmt.channels == 2);
	CHECK(w.frames == 9600 && w.fmt.total_frames == 9600);
	free(w.pcm);
}

static void test_mono_wav_format(void) {
	decoded_t w = decode_all("mono_s16_44k.wav");
	CHECK(w.ok);
	CHECK(w.fmt.channels == 1 && w.fmt.rate == 44100 && w.fmt.bits == 16);
	CHECK(w.frames == 22050 && w.fmt.total_frames == 22050);
	free(w.pcm);
}

/* Offset d (frames) of mp3 relative to ref maximising correlation: mp3[i + d] ~ ref[i]. */
static long best_offset(const int32_t *mp3, long mp3_n, const int32_t *ref, long ref_n) {
	const long win = 8192, start = 8192, range = 2000;
	long best = 0;
	double best_c = -1e300;
	for (long d = -range; d <= range; d++) {
		double c = 0;
		for (long i = start; i < start + win; i++) {
			if (i >= ref_n || i + d < 0 || i + d >= mp3_n)
				continue;
			c += ((double)mp3[(i + d) * 2] / 2147483648.0) * ((double)ref[i * 2] / 2147483648.0);
			c += ((double)mp3[(i + d) * 2 + 1] / 2147483648.0) * ((double)ref[i * 2 + 1] / 2147483648.0);
		}
		if (c > best_c) {
			best_c = c;
			best = d;
		}
	}
	return best;
}

static void test_mp3_close_to_reference(void) {
	decoded_t m = decode_all("tone.mp3"), r = decode_all("tone_ref.wav");
	CHECK(m.ok && r.ok);
	CHECK(m.fmt.rate == 44100 && m.fmt.channels == 2 && m.fmt.bits == 16);
	CHECK(r.frames == 44100);
	if (m.pcm && r.pcm) {
		CHECK((m.pcm[5000] & 0xffff) == 0);
		long d = best_offset(m.pcm, m.frames, r.pcm, r.frames);
		CHECK(labs(d) <= 2000);
		double sum = 0;
		long cnt = 0;
		for (long i = 0; i < r.frames; i++) {
			if (i + d < 0 || i + d >= m.frames)
				continue;
			for (int c = 0; c < 2; c++) {
				double e = ((double)m.pcm[(i + d) * 2 + c] - (double)r.pcm[i * 2 + c]) / 2147483648.0;
				sum += e * e;
			}
			cnt += 2;
		}
		CHECK(cnt > 40000);
		CHECK(cnt > 0 && sqrt(sum / (double)cnt) < 1e-3);
	}
	free(m.pcm);
	free(r.pcm);
}

static void test_seek_then_read(void) {
	decoded_t w = decode_all("s24_44k.wav");
	const char *names[] = {"s24_44k.flac", "s24_44k.wav"};
	for (int k = 0; k < 2; k++) {
		char path[256], err[128];
		snprintf(path, sizeof path, FIX "%s", names[k]);
		audio_format_t fmt;
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (!d)
			continue;
		int32_t buf[200];
		CHECK(decoder_seek(d, 44100));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(w.pcm && memcmp(buf, w.pcm + 44100 * 2, 100 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(w.pcm && memcmp(buf, w.pcm, 100 * 2 * sizeof(int32_t)) == 0);
		CHECK(!decoder_seek(d, 57331));
		decoder_close(d);
	}
	free(w.pcm);
}

static void test_mp3_seek(void) {
	decoded_t m = decode_all("tone.mp3");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "tone.mp3", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		int32_t buf[200];
		CHECK(decoder_seek(d, 20000));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(m.pcm && memcmp(buf, m.pcm + 20000 * 2, 100 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(m.pcm);
}

/* ID3 CHAP frames (v2.3 and v2.4), ordered by start, in frames at the output rate. */
static void test_mp3_chap(void) {
	const char *files[] = {FIX "chap_v23.mp3", FIX "chap_v24.mp3"};
	for (int i = 0; i < 2; i++) {
		char err[128];
		audio_format_t fmt;
		decoder_t *d = decoder_open(files[i], &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (!d)
			continue;
		uint64_t starts[4];
		char titles[4][128];
		CHECK(decoder_chapters(d, NULL, NULL, 0) == 2);
		CHECK(decoder_chapters(d, starts, titles, 4) == 2);
		CHECK(starts[0] == 0 && starts[1] == (uint64_t)fmt.rate * 3 / 2);
		CHECK(strcmp(titles[0], "Intro") == 0 && titles[1][0] == '\0');
		uint64_t one[1];
		CHECK(decoder_chapters(d, one, NULL, 1) == 2 && one[0] == 0);
		/* the stream still decodes from the start */
		int32_t buf[200];
		CHECK(decoder_read(d, buf, 100) == 100);
		decoder_close(d);
	}
	/* no CHAP, or no tag at all */
	const char *plain[] = {FIX "tone.mp3", FIX "tagged_v23.mp3"};
	for (int i = 0; i < 2; i++) {
		char err[128];
		audio_format_t fmt;
		decoder_t *d = decoder_open(plain[i], &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (d) {
			CHECK(decoder_chapters(d, NULL, NULL, 0) == 0);
			decoder_close(d);
		}
	}
}

/* tags_id3_chapters over the first len bytes of b, written to path: the count, and each title read ends inside its
 * 128 bytes. */
static size_t chaps_of(const char *path, const uint8_t *b, size_t len, bool *titles_ok) {
	FILE *f = fopen(path, "w+b");
	if (!f) {
		*titles_ok = false;
		return 0;
	}
	bool wrote = fwrite(b, 1, len, f) == len && fflush(f) == 0;
	uint64_t starts[4];
	char titles[4][128];
	memset(titles, 'x', sizeof titles);
	size_t n = wrote ? tags_id3_chapters(f, 44100, starts, titles, 4) : 0;
	for (size_t i = 0; i < n && i < 4; i++)
		*titles_ok = *titles_ok && memchr(titles[i], 0, sizeof titles[i]) != NULL;
	fclose(f);
	return n;
}

static void put_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* An ID3v2.3 tag of one CHAP frame whose body is body (n bytes); the tag's length. */
static size_t chap_tag(uint8_t *out, const uint8_t *body, size_t n) {
	size_t size = 10 + n;
	memcpy(out, "ID3\x03\x00\x00", 6);
	out[6] = (uint8_t)(size >> 21 & 127), out[7] = (uint8_t)(size >> 14 & 127);
	out[8] = (uint8_t)(size >> 7 & 127), out[9] = (uint8_t)(size & 127);
	memcpy(out + 10, "CHAP", 4);
	put_be32(out + 14, (uint32_t)n);
	out[18] = out[19] = 0;
	memcpy(out + 20, body, n);
	return 20 + n;
}

/* The CHAP parser reads podcast hosts' files: every truncation of chap_v23.mp3, and CHAP frames broken by hand (a
 * subframe size past its frame, no NUL after the element ID, too short for the times), parse without a fault and
 * give 0 to 2 chapters with their titles ended (ASan and UBSan watch). */
static void test_mp3_chap_malformed(void) {
	char path[] = "/tmp/r1chapXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);
	FILE *src = fopen(FIX "chap_v23.mp3", "rb");
	CHECK(src != NULL);
	uint8_t *b = malloc(1 << 20);
	size_t size = src && b ? fread(b, 1, 1 << 20, src) : 0;
	if (src)
		fclose(src);
	CHECK(size > 1000 && size < (1 << 20));
	bool titles_ok = true, counts_ok = true;
	CHECK(chaps_of(path, b, size, &titles_ok) == 2);
	/* Truncate byte-by-byte across the ID3v2 header (plus a margin), not across 33 KB of MP3 frames. */
	size_t tag_end = size;
	if (size >= 10 && memcmp(b, "ID3", 3) == 0) {
		size_t sz = ((size_t)(b[6] & 0x7f) << 21) | ((size_t)(b[7] & 0x7f) << 14) |
		            ((size_t)(b[8] & 0x7f) << 7) | (size_t)(b[9] & 0x7f);
		if (10 + sz + 64 < tag_end) tag_end = 10 + sz + 64;
	}
	for (size_t len = 0; len < tag_end; len++)
		counts_ok = counts_ok && chaps_of(path, b, len, &titles_ok) <= 2;
	CHECK(counts_ok && titles_ok);
	/* By hand: the element ID "c1", start 0, end 1000, the offsets unused, then a TIT2 of size sub. */
	static const uint8_t head[] = {'c', '1', 0, 0, 0, 0, 0, 0, 0, 3, 0xe8, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
	const uint32_t subs[] = {6, 7, 0x7fffffffu, 0xffffffffu};
	for (size_t k = 0; k < sizeof subs / sizeof *subs; k++) {
		uint8_t body[64], tag[128];
		memcpy(body, head, sizeof head);
		memcpy(body + sizeof head, "TIT2", 4);
		put_be32(body + sizeof head + 4, subs[k]);
		body[sizeof head + 8] = body[sizeof head + 9] = 0;
		memcpy(body + sizeof head + 10, "\0Title", 6); /* 6 bytes: only subs[0] fits */
		size_t n = chap_tag(tag, body, sizeof head + 16);
		char titles[4][128];
		uint64_t starts[4];
		FILE *f = fopen(path, "w+b");
		CHECK(f && fwrite(tag, 1, n, f) == n && fflush(f) == 0);
		CHECK(f && tags_id3_chapters(f, 1000, starts, titles, 4) == 1 && starts[0] == 0);
		CHECK(f && strcmp(titles[0], k == 0 ? "Title" : "") == 0);
		if (f)
			fclose(f);
		for (size_t len = 0; len < n; len++)
			counts_ok = counts_ok && chaps_of(path, tag, len, &titles_ok) <= 1;
	}
	uint8_t tag[128], nonul[30];
	memset(nonul, 'A', sizeof nonul); /* no NUL: no end to the element ID */
	size_t n = chap_tag(tag, nonul, sizeof nonul);
	CHECK(chaps_of(path, tag, n, &titles_ok) == 0);
	n = chap_tag(tag, head, 10); /* the ID, then 7 bytes: not the 16 of the times */
	CHECK(chaps_of(path, tag, n, &titles_ok) == 0);
	CHECK(counts_ok && titles_ok);
	free(b);
	unlink(path);
}

static void test_truncated_flac_ends_early(void) {
	decoded_t t = decode_all("truncated.flac");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 57330);
	/* A short file is a clean EOF, not an I/O error: at most one -1 (really
	 * none), and every read after the end returns 0. */
	CHECK(t.errors <= 1);
	CHECK(t.tail_nonzero == 0);
	free(t.pcm);
}

/* A SEEKTABLE whose point gives a byte offset near 2^63 (damage): a seek
 * neither aborts (dr_flac's asserts) nor walks towards it 2 GiB at a time
 * (hours), and lands where it should. */
static void test_flac_damaged_seektable(void) {
	FILE *src = fopen(FIX "s24_44k.flac", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	static uint8_t file[1 << 18];
	size_t n = fread(file, 1, sizeof file, src);
	fclose(src);
	CHECK(n < sizeof file && (file[42] & 127) == 3); /* STREAMINFO, then the SEEKTABLE */
	put_be32(file + 54, 0x7fffffff);
	put_be32(file + 58, 2);
	char path[] = "/tmp/r1flacXXXXXX.flac", err[128] = "";
	int fd = mkstemps(path, 5);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK(write(fd, file, n) == (ssize_t)n);
	close(fd);
	decoded_t w = decode_all("s24_44k.wav");
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		int32_t buf[200];
		CHECK(decoder_seek(d, 44100));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(w.pcm && memcmp(buf, w.pcm + 44100 * 2, 100 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(w.pcm);
	unlink(path);
}

/* An AIFF decoded against the WAV it came from, sample by sample at the top
 * `bits` bits (the AIFF's own depth). */
static void check_aiff_matches_wav(const char *aiff, const char *wav, unsigned bits) {
	decoded_t a = decode_all(aiff), w = decode_all(wav);
	CHECK(a.ok && w.ok);
	CHECK(a.fmt.bits == bits && a.fmt.channels == 2 && a.fmt.rate == w.fmt.rate);
	CHECK(a.frames == w.frames && a.frames > 0);
	CHECK(a.fmt.total_frames == (uint64_t)w.frames);
	CHECK(a.errors == 0 && a.tail_nonzero == 0);
	bool same = a.pcm && w.pcm && a.frames == w.frames;
	for (long i = 0; same && i < a.frames * 2; i++)
		same = (a.pcm[i] >> (32 - bits)) == (w.pcm[i] >> (32 - bits));
	CHECK(same);
	free(a.pcm);
	free(w.pcm);
}

static void test_aiff_s16_bit_exact(void) {
	check_aiff_matches_wav("s16_44k.aiff", "s16_44k_4s.wav", 16);
}
static void test_aiff_s24_bit_exact(void) {
	check_aiff_matches_wav("s24_44k.aiff", "s24_44k.wav", 24);
}
static void test_aifc_sowt_bit_exact(void) {
	check_aiff_matches_wav("s16_sowt.aifc", "s16_44k_4s.wav", 16);
}
static void test_aiff_s8(void) {
	check_aiff_matches_wav("s8.aiff", "s16_44k_4s.wav", 8);
}

static void test_aiff_seek_exact(void) {
	decoded_t w = decode_all("s16_44k_4s.wav");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "s16_44k.aiff", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		int32_t buf[200];
		CHECK(decoder_seek(d, 22050 + 7));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(w.pcm && memcmp(buf, w.pcm + (22050 + 7) * 2, 100 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 100) == 100);
		CHECK(w.pcm && memcmp(buf, w.pcm, 100 * 2 * sizeof(int32_t)) == 0);
		CHECK(!decoder_seek(d, (uint64_t)w.frames + 1));
		decoder_close(d);
	}
	free(w.pcm);
}

static void test_aiff_truncated(void) {
	decoded_t t = decode_all("aiff_truncated.aiff");
	CHECK(t.ok);
	CHECK(t.frames > 0 && t.frames < 4 * 44100);
	CHECK(t.fmt.total_frames == (uint64_t)t.frames);
	CHECK(t.errors <= 1);
	CHECK(t.tail_nonzero == 0);
	free(t.pcm);
}

static void test_aiff_unsupported_compression(void) {
	/* An AIFF-C 'ulaw' file: a COMM chunk is enough to be refused. */
	static const uint8_t f[] = {'F', 'O', 'R', 'M', 0, 0, 0, 40, 'A', 'I', 'F', 'C', 'C', 'O', 'M', 'M', 0, 0, 0, 24,
								0, 1, 0, 0, 0, 0, 0, 8, 0x40, 0x0E, 0xAC, 0x44, 0, 0, 0, 0, 0, 0,
								'u', 'l', 'a', 'w', 0, 0};
	char path[] = "/tmp/r1aiffXXXXXX", err[128] = "";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK(write(fd, f, sizeof f) == (ssize_t)sizeof f);
	close(fd);
	char named[sizeof path + 8];
	snprintf(named, sizeof named, "%s.aifc", path);
	CHECK(rename(path, named) == 0);
	audio_format_t fmt;
	decoder_t *d = decoder_open(named, &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(strcmp(err, "unsupported AIFF compression") == 0);
	if (d)
		decoder_close(d);
	unlink(named);
}

static void test_bad_inputs_fail_to_open(void) {
	/* An Ogg whose first packet is neither Vorbis nor Opus (Ogg FLAC, as .oga
	 * often holds) is of no kind we decode. */
	static const uint8_t ogg_flac[] = {'O', 'g', 'g', 'S', 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
									   0, 0, 0, 0, 1, 13, 0x7f, 'F', 'L', 'A', 'C', 1, 0, 0, 1, 'f', 'L', 'a', 'C'};
	char oga[64];
	snprintf(oga, sizeof oga, "/tmp/r1oggflac%d.oga", (int)getpid());
	FILE *f = fopen(oga, "wb");
	CHECK(f && fwrite(ogg_flac, 1, sizeof ogg_flac, f) == sizeof ogg_flac && fclose(f) == 0);
	const char *paths[] = {FIX "garbage.flac", "/nonexistent.flac", oga};
	for (int i = 0; i < 3; i++) {
		char err[128] = "";
		audio_format_t fmt;
		decoder_t *d = decoder_open(paths[i], &fmt, err, sizeof err);
		CHECK(d == NULL);
		CHECK(err[0] != '\0');
		if (i == 2)
			CHECK(strcmp(err, "unsupported file type") == 0);
		if (d)
			decoder_close(d);
	}
	unlink(oga);
}

static void test_supported_path(void) {
	CHECK(decoder_supported_path("a.flac"));
	CHECK(decoder_supported_path("/x/y/Song.MP3"));
	CHECK(decoder_supported_path("a.Wav"));
	CHECK(decoder_supported_path("a.aif") && decoder_supported_path("a.AIFF") && decoder_supported_path("a.aifc"));
	CHECK(!decoder_supported_path("a.mid"));
	CHECK(!decoder_supported_path("flac"));
	CHECK(!decoder_supported_path("/dir.mp3/file"));
}


/* --- large files ---------------------------------------------------------- */

static void put32(uint8_t *p, uint32_t v) {
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void test_wav_over_2gib_opens_seeks_and_reads(void) {
	const uint32_t data_bytes = 3u * 1024 * 1024 * 1024; /* 3 GiB: 805306368 stereo s16 frames */
	const uint64_t frames = data_bytes / 4;
	char dir[] = "/tmp/r1dec_XXXXXX", path[64];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/big.wav", dir);
	uint8_t h[44] = {0};
	memcpy(h, "RIFF", 4);
	memcpy(h + 8, "WAVEfmt ", 8);
	h[16] = 16; /* fmt size */
	h[20] = 1;  /* PCM */
	h[22] = 2;  /* channels */
	h[32] = 4;  /* block align */
	h[34] = 16; /* bits */
	memcpy(h + 36, "data", 4);
	put32(h + 4, 36 + data_bytes);
	put32(h + 24, 48000);
	put32(h + 28, 48000 * 4);
	put32(h + 40, data_bytes);
	FILE *w = fopen(path, "wb");
	CHECK(w != NULL);
	if (w) {
		CHECK(fwrite(h, 1, 44, w) == 44);
		CHECK(fflush(w) == 0);
		CHECK(ftruncate(fileno(w), (off_t)(44 + (uint64_t)data_bytes)) == 0); /* sparse */
		fclose(w);
	}
	char err[128];
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		CHECK(fmt.rate == 48000 && fmt.channels == 2 && fmt.bits == 16);
		CHECK(fmt.total_frames == frames);
		uint64_t target = 600000000; /* byte offset 2.4e9, past 2^31 */
		CHECK(target * 4 > 0x80000000ull);
		CHECK(decoder_seek(d, target));
		int32_t buf[200];
		memset(buf, 0x55, sizeof buf);
		CHECK(decoder_read(d, buf, 100) == 100);
		int zeros = 1;
		for (int i = 0; i < 200; i++)
			zeros &= buf[i] == 0;
		CHECK(zeros);
		CHECK(decoder_seek(d, frames - 10));
		CHECK(decoder_read(d, buf, 100) == 10);
		CHECK(decoder_read(d, buf, 100) == 0);
		decoder_close(d);
	}
	unlink(path);
	rmdir(dir);
}

/* --- read errors ---------------------------------------------------------- */

/* A FILE whose backing store is a memory copy of a fixture and whose read()
 * fails with EIO once `fail_at` bytes have been delivered. fopencookie gives
 * a real stdio stream, so the decoders see a genuine ferror() condition, and
 * the failure point is exact and repeatable. */
typedef struct {
	uint8_t *data;
	size_t size, pos, fail_at;
	size_t bytes_read; /* total delivered through flaky_read */
} flaky_t;

static ssize_t flaky_read(void *c, char *buf, size_t n) {
	flaky_t *f = c;
	if (f->pos >= f->fail_at) {
		errno = EIO;
		return -1;
	}
	size_t avail = f->fail_at < f->size ? f->fail_at : f->size;
	if (f->pos >= avail)
		return 0;
	if (n > avail - f->pos)
		n = avail - f->pos;
	memcpy(buf, f->data + f->pos, n);
	f->pos += n;
	f->bytes_read += n;
	return (ssize_t)n;
}

static int flaky_seek(void *c, off64_t *off, int whence) {
	flaky_t *f = c;
	off64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (off64_t)f->pos : (off64_t)f->size;
	if (base + *off < 0)
		return -1;
	f->pos = (size_t)(base + *off);
	*off = (off64_t)f->pos;
	return 0;
}

static int flaky_close(void *c) {
	flaky_t *f = c;
	free(f->data);
	free(f);
	return 0;
}

static FILE *open_flaky_counted(const char *name, size_t fail_at, flaky_t **cookie) {
	char path[256];
	snprintf(path, sizeof path, FIX "%s", name);
	FILE *src = fopen(path, "rb");
	if (!src)
		return NULL;
	flaky_t *f = calloc(1, sizeof *f);
	fseek(src, 0, SEEK_END);
	f->size = (size_t)ftell(src);
	rewind(src);
	f->data = malloc(f->size);
	if (fread(f->data, 1, f->size, src) != f->size)
		f->size = 0;
	fclose(src);
	f->fail_at = fail_at;
	cookie_io_functions_t io = {flaky_read, NULL, flaky_seek, flaky_close};
	if (cookie)
		*cookie = f; /* valid until the stream is closed */
	return fopencookie(f, "rb", io);
}

static FILE *open_flaky(const char *name, size_t fail_at) {
	return open_flaky_counted(name, fail_at, NULL);
}

/* Expect: some frames, then exactly one -1, then only 0s. */
static void check_read_error_once(const char *name, size_t fail_at) {
	FILE *f = open_flaky(name, fail_at);
	CHECK(f != NULL);
	if (!f)
		return;
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open_stream(f, name, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (!d)
		return;
	static int32_t buf[4096 * 2];
	long frames = 0;
	int errors = 0, post = 0, post_nonzero = 0;
	while (post < 5) {
		long n = decoder_read(d, buf, 4096);
		if (errors) {
			post++;
			if (n != 0)
				post_nonzero++;
		} else if (n < 0) {
			errors++;
		} else if (n == 0) {
			break; /* ended without reporting the error */
		} else {
			frames += n;
		}
	}
	CHECK(frames > 0);
	CHECK(errors == 1);
	CHECK(post == 5 && post_nonzero == 0);
	decoder_close(d);
}

static void test_read_error_returns_minus_one_once_wav(void) {
	check_read_error_once("s16_48k.wav", 44 + 4 * 20000);
}

static void test_read_error_returns_minus_one_once_flac(void) {
	check_read_error_once("s24_44k.flac", 60000);
}

/* --- MP3 seeking ------------------------------------------------------------ */

/* Without a seek table dr_mp3 seeks backwards by restarting at the start of the
 * file and decoding up to the target: a resume at 3:20 would decode 3:20 of
 * audio. These tests pin the seek table that dec_mp3 binds. */

/* tone.mp3 has a LAME header, so its length is known at open: it must equal
 * what a full decode delivers. */
static void test_mp3_total_frames_matches_decode(void) {
	decoded_t m = decode_all("tone.mp3");
	CHECK(m.ok);
	CHECK(m.frames > 40000);
	CHECK(m.fmt.total_frames == (uint64_t)m.frames);
	free(m.pcm);
}

/* The name of a file made here among the fixtures: this process's own. Held until the next call. */
static const char *tmp_name(void) {
	static char name[32];
	snprintf(name, sizeof name, "%d.tmp.mp3", (int)getpid());
	return name;
}

static void rm_tmp(void) {
	char path[64];
	snprintf(path, sizeof path, FIX "%s", tmp_name());
	unlink(path);
}

/* Opens it. */
static decoder_t *open_tmp(audio_format_t *fmt, char *err, size_t errsz) {
	char path[64];
	snprintf(path, sizeof path, FIX "%s", tmp_name());
	return decoder_open(path, fmt, err, errsz);
}

/* Fixture src less `cut` bytes at its end, then n bytes of tail, as fixture dst; with
 * vbri, a VBRI header with that frame count is written over the first frame. */
static void remake_mp3(const char *src, const char *dst, long cut, const void *tail, size_t n, uint32_t vbri) {
	char a[256], b[256];
	snprintf(a, sizeof a, FIX "%s", src);
	snprintf(b, sizeof b, FIX "%s", dst);
	FILE *in = fopen(a, "rb"), *out = fopen(b, "wb");
	CHECK(in && out);
	if (in && out) {
		fseek(in, 0, SEEK_END);
		long len = ftell(in);
		uint8_t *buf = malloc((size_t)len);
		rewind(in);
		CHECK(buf && fread(buf, 1, (size_t)len, in) == (size_t)len);
		if (buf && vbri) {
			size_t at = memcmp(buf, "ID3", 3) == 0 ? 10 + ((size_t)buf[6] << 21 | buf[7] << 14 | buf[8] << 7 | buf[9]) : 0;
			memset(buf + at + 4, 0, 50); /* the side info: silence */
			memcpy(buf + at + 36, "VBRI", 4);
			for (int k = 0; k < 4; k++) buf[at + 50 + k] = (uint8_t)(vbri >> (24 - 8 * k));
		}
		CHECK(buf && fwrite(buf, 1, (size_t)(len - cut), out) == (size_t)(len - cut));
		CHECK(fwrite(tail, 1, n, out) == n);
		free(buf);
	}
	if (in) fclose(in);
	if (out) fclose(out);
}

/* Without a header's count, a CBR file's length is known at open all the same,
 * to the frame: whole, cut inside its last frame, and with an ID3v1 or an APE tag
 * (longer than a few frames) at its end. */
static void test_mp3_cbr_length_without_header(void) {
	const char *names[] = {"tone_noxing.mp3", "tone_long_noinfo.mp3", "radio.mp3"};
	const char *tmp = tmp_name();
	uint8_t v1[128] = "TAG", ape[6032] = {0};
	memcpy(ape + 6000, "APETAGEX\xd0\x07\0\0\x90\x17", 14); /* version 2000; 6032 bytes with the footer, no header */
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		for (int k = 0; k < 4; k++) {
			remake_mp3(names[i], tmp, k == 1 ? 100 : 0, k == 3 ? ape : v1, k == 3 ? sizeof ape : k == 2 ? sizeof v1 : 0, 0);
			decoded_t m = decode_all(tmp);
			if (m.fmt.total_frames != (uint64_t)m.frames)
				fprintf(stderr, "%s, %d: %llu frames at open, %ld decoded\n", names[i], k,
						(unsigned long long)m.fmt.total_frames, m.frames);
			CHECK(m.ok && m.frames > 40000 && m.fmt.total_frames == (uint64_t)m.frames);
			free(m.pcm);
		}
	rm_tmp();
}

/* A short file fits in the first read. Exercise that buffer with and
 * without Info, plus a longer Xing file with a tag behind the audio. */
static void test_mp3_ape_keeps_last_frame(void) {
	const char *names[] = {"tone_noxing.mp3", "tone.mp3", "tone_long_vbr.mp3"};
	uint8_t tail[6032 + 128] = {0};
	memcpy(tail + 6000, "APETAGEX\xd0\x07\0\0\x90\x17", 14);
	memcpy(tail + 6032, "TAG", 3); /* ID3v1 after APE */
	for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
		remake_mp3(names[i], tmp_name(), 0, tail, sizeof tail, 0);
		decoded_t clean = decode_all(names[i]), tagged = decode_all(tmp_name());
		CHECK(clean.ok && tagged.ok && clean.frames > 0 && clean.frames == tagged.frames &&
		      clean.fmt.channels == tagged.fmt.channels && tagged.fmt.total_frames == (uint64_t)clean.frames &&
		      !memcmp(clean.pcm, tagged.pcm, (size_t)clean.frames * clean.fmt.channels * sizeof *clean.pcm));
		free(clean.pcm);
		free(tagged.pcm);
	}
	rm_tmp();
}

/* A length that is not certain is not reported: VBR, and CBR that goes on as
 * something else. A VBRI header's count is taken. */
static void test_mp3_uncertain_length_is_unknown(void) {
	const char *tmp = tmp_name();
	audio_format_t fmt;
	char err[96];
	decoder_t *d = decoder_open(FIX "tone_long_vbr_noxing.mp3", &fmt, err, sizeof err);
	CHECK(d && fmt.total_frames == 0);
	if (d) decoder_close(d);

	static uint8_t junk[20000];
	remake_mp3("tone_long_noinfo.mp3", tmp, 0, junk, sizeof junk, 0);
	d = open_tmp(&fmt, err, sizeof err);
	CHECK(d && fmt.total_frames == 0);
	if (d) decoder_close(d);

	remake_mp3("tone_long_vbr_noxing.mp3", tmp, 0, junk, 0, 2297);
	d = open_tmp(&fmt, err, sizeof err);
	CHECK(d && fmt.total_frames == 2297 * 1152);
	if (d) decoder_close(d);
	rm_tmp();
}

/* A seek back to 0.5 s after reading past 0.7 s (what resume after a pause
 * does) must land on exactly the frame a continuous decode has there. dr_mp3
 * decodes from the seek point's leading MP3 frames, which rebuilds the bit
 * reservoir, so the output is bit-exact, not just close. */
static void test_mp3_backward_seek_is_sample_exact(void) {
	decoded_t m = decode_all("tone.mp3");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "tone.mp3", &fmt, err, sizeof err);
	CHECK(m.ok && d != NULL);
	if (d && m.pcm) {
		static int32_t buf[4096 * 2];
		const long from = 22050;
		CHECK(m.frames >= from + 4096);
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(decoder_seek(d, 31000)); /* past 0.7 s */
		CHECK(decoder_read(d, buf, 1000) == 1000);
		CHECK(memcmp(buf, m.pcm + 31000 * 2, 1000 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_seek(d, (uint64_t)from));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, m.pcm + from * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		/* And on to the start, a frame that is not on an MP3 frame boundary, and the end. */
		CHECK(decoder_seek(d, 0));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, m.pcm, 4096 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_seek(d, 12345));
		CHECK(decoder_read(d, buf, 2000) == 2000);
		CHECK(memcmp(buf, m.pcm + 12345 * 2, 2000 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_seek(d, (uint64_t)m.frames - 500));
		CHECK(decoder_read(d, buf, 4096) == 500);
		CHECK(memcmp(buf, m.pcm + (m.frames - 500) * 2, 500 * 2 * sizeof(int32_t)) == 0);
		CHECK(decoder_read(d, buf, 4096) == 0);
	}
	if (d)
		decoder_close(d);
	free(m.pcm);
}

/* The cost of a backward seek near the end of a long file, in bytes the
 * decoder pulls through the stream. Restarting at the file start and decoding
 * to the target reads the whole file again (1 MB here); with a seek table it
 * reads a few 64 KiB buffer refills. Bytes, not time, so it is exact and
 * repeatable. */
static void test_mp3_backward_seek_does_not_rescan_the_file(void) {
	decoded_t m = decode_all("tone_long.mp3");
	flaky_t *cookie = NULL;
	FILE *f = open_flaky_counted("tone_long.mp3", (size_t)-1, &cookie);
	CHECK(m.ok && f != NULL && cookie != NULL);
	if (!f || !cookie || !m.ok) {
		if (f)
			fclose(f);
		free(m.pcm);
		return;
	}
	const size_t file_size = cookie->size;
	CHECK(file_size > 1000000);
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open_stream(f, "tone_long.mp3", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		const long late = m.frames - 2 * 44100, back = m.frames - 3 * 44100 - 4321;
		/* The first seek may build the table (reading the whole file); only the
		 * backward seek after it is measured. */
		CHECK(decoder_seek(d, (uint64_t)late));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, m.pcm + late * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		size_t before = cookie->bytes_read;
		CHECK(decoder_seek(d, (uint64_t)back));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		size_t cost = cookie->bytes_read - before;
		CHECK(cost <= 2 * 256 * 1024);
		CHECK(cost < file_size / 2);
		CHECK(memcmp(buf, m.pcm + back * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(m.pcm);
}

/* A short backward seek must not pay for a seek table: building one scans the
 * whole file, which is wasted on a seek that restarting and decoding forward
 * serves faster. 0.5 s back, at 0.7 s into a 1 s file. */
static void test_mp3_short_backward_seek_skips_table(void) {
	decoded_t m = decode_all("tone.mp3");
	flaky_t *cookie = NULL;
	FILE *f = open_flaky_counted("tone.mp3", (size_t)-1, &cookie);
	CHECK(m.ok && f != NULL && cookie != NULL);
	if (!f || !cookie || !m.ok) {
		if (f)
			fclose(f);
		free(m.pcm);
		return;
	}
	const size_t file_size = cookie->size;
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open_stream(f, "tone.mp3", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		const long at = 30870, back = at - 22050; /* 0.7 s, then 0.5 s back to 0.2 s */
		long done = 0;
		while (done < at) {
			long want = at - done < 4096 ? at - done : 4096;
			long got = decoder_read(d, buf, want);
			CHECK(got == want);
			if (got != want)
				break;
			done += got;
		}
		size_t before = cookie->bytes_read;
		CHECK(decoder_seek(d, (uint64_t)back));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(cookie->bytes_read - before <= file_size);
		CHECK(!decoder_mp3_has_seek_table(d));
		CHECK(memcmp(buf, m.pcm + back * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(m.pcm);
}

/* Opens the fixture (a minute long) on a byte-counting stream and reads (and checks) up to
 * `frames` frames from the start. */
static decoder_t *open_long_at(const char *name, const decoded_t *m, long frames, flaky_t **cookie) {
	FILE *f = open_flaky_counted(name, (size_t)-1, cookie);
	CHECK(f != NULL && *cookie != NULL);
	if (!f || !*cookie)
		return NULL;
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open_stream(f, name, &fmt, err, sizeof err);
	CHECK(d != NULL);
	static int32_t buf[4096 * 2];
	for (long done = 0; d && done < frames;) {
		long want = frames - done < 4096 ? frames - done : 4096;
		long got = decoder_read(d, buf, want);
		CHECK(got == want);
		if (got != want)
			break;
		done += got;
	}
	(void)m;
	return d;
}

/* Resuming after a pause is a backward seek of up to half a second. Late in a
 * long VBR track it must not decode from the start each time (about 10 s at 3:20
 * on the R1): the first one builds the table and the next ones use it. */
static void test_mp3_repeated_short_backward_seeks_late_in_track_are_cheap(void) {
	decoded_t m = decode_all("tone_long_vbr.mp3");
	flaky_t *cookie = NULL;
	const long at = 50 * 44100, step = 22050;
	decoder_t *d = m.ok ? open_long_at("tone_long_vbr.mp3", &m, at, &cookie) : NULL;
	CHECK(m.ok && d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		long pos = at;
		for (int i = 0; i < 2; i++) {
			size_t before = cookie->bytes_read;
			pos -= step;
			CHECK(decoder_seek(d, (uint64_t)pos));
			CHECK(decoder_read(d, buf, 4096) == 4096);
			size_t cost = cookie->bytes_read - before;
			CHECK(memcmp(buf, m.pcm + pos * 2, 4096 * 2 * sizeof(int32_t)) == 0);
			CHECK(decoder_mp3_has_seek_table(d));
			if (i == 1)
				CHECK(cost < cookie->size / 2);
			pos += 4096;
			/* play on for a second, as after a resume */
			long more = 0;
			while (more < 44100) {
				long got = decoder_read(d, buf, 4096);
				CHECK(got > 0);
				if (got <= 0)
					break;
				more += got;
			}
			pos += more;
		}
		decoder_close(d);
	}
	free(m.pcm);
}

/* A forward seek of a few seconds decodes on from where the decoder is: no
 * table, and not the file from its start again. */
static void test_mp3_short_forward_seek_decodes_on(void) {
	decoded_t m = decode_all("tone_long.mp3");
	flaky_t *cookie = NULL;
	decoder_t *d = m.ok ? open_long_at("tone_long.mp3", &m, 10 * 44100, &cookie) : NULL;
	CHECK(m.ok && d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		const long to = 15 * 44100;
		size_t before = cookie->bytes_read;
		CHECK(decoder_seek(d, (uint64_t)to));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		size_t cost = cookie->bytes_read - before;
		CHECK(cost <= 256 * 1024);
		CHECK(!decoder_mp3_has_seek_table(d));
		CHECK(memcmp(buf, m.pcm + to * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(m.pcm);
}

/* When landing on a table point fails after the decoder has moved (here
 * forced), a forward seek must not skip on from the position the decoder was
 * at before: it has to restart and still deliver the right samples. */
static void test_mp3_failed_landing_does_not_seek_from_stale_position(void) {
	decoded_t m = decode_all("tone_long_vbr.mp3");
	flaky_t *cookie = NULL;
	decoder_t *d = m.ok ? open_long_at("tone_long_vbr.mp3", &m, 50 * 44100, &cookie) : NULL;
	CHECK(m.ok && d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		const long back = 40 * 44100, to = back + 5 * 44100;
		CHECK(decoder_seek(d, (uint64_t)back)); /* builds the table */
		CHECK(decoder_mp3_has_seek_table(d));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		decoder_mp3_force_landing_failure(d, true);
		CHECK(decoder_seek(d, (uint64_t)to));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, m.pcm + to * 2, 4096 * 2 * sizeof(int32_t)) == 0);
		decoder_close(d);
	}
	free(m.pcm);
}

/* A seek far from the decode position builds the table in a VBR file, with a
 * Xing header or without one; a CBR file needs none; other decoders have none. */
static void test_mp3_long_seek_builds_table(void) {
	char err[128];
	audio_format_t fmt;
	const struct {
		const char *name;
		bool table;
	} files[] = {{"tone_long_vbr.mp3", true},
	             {"tone_long_vbr_noxing.mp3", true},
	             {"tone_long.mp3", false},
	             {"tone_long_noinfo.mp3", false}};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
		char path[256];
		snprintf(path, sizeof path, FIX "%s", files[i].name);
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (d) {
			CHECK(!decoder_mp3_has_seek_table(d));
			CHECK(decoder_seek(d, 50 * 44100));
			if (decoder_mp3_has_seek_table(d) != files[i].table)
				printf("  %s: table %d\n", files[i].name, !files[i].table);
			CHECK(decoder_mp3_has_seek_table(d) == files[i].table);
			decoder_close(d);
		}
	}
	decoder_t *d = decoder_open(FIX "s16_48k.wav", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		CHECK(decoder_seek(d, 1000));
		CHECK(!decoder_mp3_has_seek_table(d));
		decoder_close(d);
	}
}

/* Seeks all over a minute-long file, forwards and backwards, including the
 * last few KB where dr_mp3 has run out of buffered data: every one must
 * deliver exactly the frames a continuous decode has there. */
static void many_seeks_are_sample_exact(const char *name) {
	decoded_t m = decode_all(name);
	char err[128], path[300];
	audio_format_t fmt;
	snprintf(path, sizeof path, FIX "%s", name);
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	CHECK(m.ok && m.pcm && d != NULL);
	if (d && m.pcm) {
		static int32_t buf[2048 * 2];
		uint32_t x = 12345;
		int bad = 0;
		for (int i = 0; i < 100; i++) {
			x = x * 1664525u + 1013904223u;
			long at = (long)((uint64_t)(x >> 8) * (uint64_t)m.frames >> 24);
			if (i % 10 == 0)
				at = m.frames - 1 - (long)((x >> 8) % 30000); /* the tail of the file */
			long want = m.frames - at < 2048 ? m.frames - at : 2048;
			if (!decoder_seek(d, (uint64_t)at) || decoder_read(d, buf, 2048) != want ||
			    memcmp(buf, m.pcm + at * 2, (size_t)want * 2 * sizeof(int32_t)) != 0)
				bad++;
		}
		CHECK(bad == 0);
	}
	if (d)
		decoder_close(d);
	free(m.pcm);
}

static void test_mp3_many_seeks_are_sample_exact(void) {
	many_seeks_are_sample_exact("tone_long.mp3");        /* CBR with an Info header: on the grid */
	many_seeks_are_sample_exact("tone_long_noinfo.mp3"); /* CBR as podcast hosts write it */
	many_seeks_are_sample_exact("tone_long_vbr.mp3");    /* the table */
	many_seeks_are_sample_exact("tone_long_vbr_noxing.mp3");
}

/* A file with more frames than the table first has points for (five of a minute-long one end to end, 11500 MP3 frames):
 * the pass that builds it thins them out twice on the way, and every seek still lands on the exact frame. */
static void test_mp3_long_table_is_sample_exact(void) {
	char path[64];
	snprintf(path, sizeof path, FIX "%s", tmp_name());
	FILE *in = fopen(FIX "tone_long_vbr_noxing.mp3", "rb"), *out = fopen(path, "wb");
	CHECK(in && out);
	if (in && out) {
		static char buf[65536];
		size_t n;
		for (int k = 0; k < 5; k++)
			for (rewind(in); (n = fread(buf, 1, sizeof buf, in)) > 0;)
				CHECK(fwrite(buf, 1, n, out) == n);
	}
	if (in) fclose(in);
	if (out) fclose(out);
	many_seeks_are_sample_exact(tmp_name());
	rm_tmp();
}

/* This process's bytes read so far (/proc/self/io's rchar): what pread and
 * stdio's buffer refills alike cost. False where there is no such file. */
static bool proc_rchar(uint64_t *rchar) {
	char buf[512];
	FILE *f = fopen("/proc/self/io", "r");
	if (!f)
		return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	const char *r = strstr(buf, "rchar: ");
	if (!r)
		return false;
	*rchar = strtoull(r + 7, NULL, 10);
	return true;
}

/* Resuming an hour-long podcast scanned the whole file twice for the table (13-14 s on the R1). A CBR file's
 * first seek far in must read far less than the file (restarting and decoding up to it reads 5/6 of it), with
 * an Info header or without one, and deliver the frames a continuous decode has there; and so must one back
 * from there. */
static void test_mp3_cbr_long_seek_reads_little(void) {
	const char *names[] = {"tone_long.mp3", "tone_long_noinfo.mp3"};
	uint64_t r0;
	if (!proc_rchar(&r0)) {
		fprintf(stderr, "test_mp3_cbr_long_seek_reads_little: no /proc/self/io, skipped\n");
		return;
	}
	for (size_t i = 0; i < 2; i++) {
		decoded_t m = decode_all(names[i]);
		char err[128], path[256];
		audio_format_t fmt;
		struct stat st;
		snprintf(path, sizeof path, FIX "%s", names[i]);
		decoder_t *d = m.ok && stat(path, &st) == 0 ? decoder_open(path, &fmt, err, sizeof err) : NULL;
		CHECK(m.ok && d != NULL);
		if (d) {
			static int32_t buf[4096 * 2];
			const long to[] = {50 * 44100 + 777, 35 * 44100};
			CHECK(decoder_read(d, buf, 4096) == 4096);
			for (int k = 0; k < 2; k++) {
				uint64_t before = 0, after = 0;
				proc_rchar(&before);
				CHECK(decoder_seek(d, (uint64_t)to[k]));
				CHECK(decoder_read(d, buf, 4096) == 4096);
				proc_rchar(&after);
				uint64_t cost = after - before;
				if (cost >= (uint64_t)st.st_size / 3)
					printf("  %s: seek %d read %llu of %lld bytes\n", names[i], k, (unsigned long long)cost,
					       (long long)st.st_size);
				CHECK(cost < (uint64_t)st.st_size / 3);
				CHECK(!decoder_mp3_has_seek_table(d));
				CHECK(memcmp(buf, m.pcm + to[k] * 2, 4096 * 2 * sizeof(int32_t)) == 0);
			}
			decoder_close(d);
		}
		free(m.pcm);
	}
}

/* A CBR landing that fails (here forced; really, a frame off the grid) gives up on the grid for the table,
 * and the seek still delivers the right frames. */
static void test_mp3_cbr_failed_landing_takes_the_table(void) {
	decoded_t m = decode_all("tone_long_noinfo.mp3");
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(FIX "tone_long_noinfo.mp3", &fmt, err, sizeof err);
	CHECK(m.ok && d != NULL);
	if (d && m.ok) {
		static int32_t buf[4096 * 2];
		const long to = 45 * 44100;
		decoder_mp3_force_landing_failure(d, true);
		CHECK(decoder_seek(d, (uint64_t)to));
		CHECK(decoder_mp3_has_seek_table(d));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, m.pcm + to * 2, 4096 * 2 * sizeof(int32_t)) == 0);
	}
	if (d)
		decoder_close(d);
	free(m.pcm);
}

/* --- live streams (a source's `live`) ------------------------------------- */

/* pipe:<fixture>: what a station's helper gives, a pipe a thread writes the
 * fixture into in 1500-byte pieces and then closes: from byte pipe_skip, at
 * most pipe_limit bytes of it, then all of pipe_then. With pipe_hold it is
 * left open until the reader closes, as a station's stream goes on. Nothing can seek a pipe:
 * the callback fails the test on any seek but a forward SEEK_CUR, which it does
 * by reading. A read past pipe_fail_at fails, as one that finds the helper gone
 * does. The source says lost when a read of it failed (as the radio's does), so
 * that a decoder failing on what it read is not lost. */
static media_kind_t pipe_kind;
static size_t pipe_skip, pipe_limit = SIZE_MAX;
static uint64_t pipe_fail_at = UINT64_MAX;
static const char *pipe_then;
static bool pipe_hold;

typedef struct {
	int rfd, wfd;
	FILE *first, *second;
	bool hold;
	size_t limit;
	uint64_t pos, fail_at;
	pthread_t th;
} pipe_src_t;

static bool pipe_put(int fd, FILE *in, size_t limit) {
	char buf[1500];
	while (limit) {
		size_t n = fread(buf, 1, limit < sizeof buf ? limit : sizeof buf, in);
		if (n == 0)
			break;
		for (size_t off = 0; off < n;) {
			ssize_t w = write(fd, buf + off, n - off);
			if (w < 0 && errno != EINTR)
				return false;
			if (w > 0)
				off += (size_t)w;
		}
		limit -= n;
	}
	return true;
}

/* The decoder may close the read end first: a SIGPIPE here is not delivered. */
static void *pipe_writer(void *arg) {
	pipe_src_t *p = arg;
	sigset_t pipe_sig;
	sigemptyset(&pipe_sig);
	sigaddset(&pipe_sig, SIGPIPE);
	pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
	if (pipe_put(p->wfd, p->first, p->limit) && p->second)
		pipe_put(p->wfd, p->second, SIZE_MAX);
	struct pollfd gone = {.fd = p->wfd}; /* POLLERR once the read end closes */
	while (p->hold && poll(&gone, 1, -1) < 0 && errno == EINTR) {
	}
	close(p->wfd);
	sigtimedwait(&pipe_sig, NULL, &(struct timespec){0});
	return NULL;
}

static ssize_t pipe_read(void *c, char *buf, size_t n) {
	pipe_src_t *p = c;
	if (p->pos >= p->fail_at) {
		errno = EIO;
		return -1;
	}
	if (n > p->fail_at - p->pos) /* exactly fail_at bytes, however the writer's pieces arrive */
		n = (size_t)(p->fail_at - p->pos);
	ssize_t got = read(p->rfd, buf, n);
	if (got > 0)
		p->pos += (uint64_t)got;
	return got;
}

static int pipe_seek(void *c, off64_t *off, int whence) {
	pipe_src_t *p = c;
	CHECK(whence == SEEK_CUR && *off >= 0);
	if (whence != SEEK_CUR || *off < 0)
		return -1;
	char buf[4096];
	for (off64_t left = *off; left > 0;) {
		ssize_t got = pipe_read(p, buf, left < (off64_t)sizeof buf ? (size_t)left : sizeof buf);
		if (got <= 0)
			return -1;
		left -= got;
	}
	*off = (off64_t)p->pos;
	return 0;
}

static int pipe_close(void *c) {
	pipe_src_t *p = c;
	close(p->rfd);
	pthread_join(p->th, NULL);
	fclose(p->first);
	if (p->second)
		fclose(p->second);
	free(p);
	return 0;
}

static FILE *pipe_open(const char *path, bool *lost, char *err, size_t errlen) {
	*lost = false;
	char name[256];
	snprintf(name, sizeof name, FIX "%s", path + strlen("pipe:"));
	pipe_src_t *p = calloc(1, sizeof *p);
	int fds[2];
	if (!p || !(p->first = fopen(name, "rb")) || pipe(fds) != 0) {
		snprintf(err, errlen, "no fixture %s", name);
		return NULL;
	}
	if (pipe_then) {
		snprintf(name, sizeof name, FIX "%s", pipe_then);
		p->second = fopen(name, "rb");
		CHECK(p->second != NULL);
	}
	p->rfd = fds[0];
	p->wfd = fds[1];
	p->limit = pipe_limit;
	p->hold = pipe_hold;
	p->fail_at = pipe_fail_at;
	fseek(p->first, (long)pipe_skip, SEEK_SET);
	CHECK(pthread_create(&p->th, NULL, pipe_writer, p) == 0);
	cookie_io_functions_t io = {.read = pipe_read, .seek = pipe_seek, .close = pipe_close};
	return fopencookie(p, "rb", io);
}

static bool pipe_gone(FILE *f) {
	return ferror(f) != 0;
}

static media_kind_t pipe_kind_of(FILE *f) {
	(void)f;
	return pipe_kind;
}

static const decoder_source_t pipe_source = {
	.prefix = "pipe:", .live = true, .open = pipe_open, .lost = pipe_gone, .kind = pipe_kind_of};

/* live_decode's track ends with one -1 (the decoder failing before the pipe's
 * end), not a clean 0. */
static bool live_fails;

/* Plays name to its end over the pipe as `kind`, checking what is true of any
 * live stream: no length, a seek refused without counting as lost, one end.
 * The frames read; -1 if it did not open. */
static long live_decode(const char *name, media_kind_t kind, audio_format_t *fmt) {
	char path[256], err[128] = "";
	snprintf(path, sizeof path, "pipe:%s", name);
	pipe_kind = kind;
	decoder_add_source(&pipe_source);
	bool lost = false;
	decoder_t *d = decoder_open_ex(path, fmt, &lost, err, sizeof err);
	long frames = -1;
	if (d) {
		CHECK(decoder_live(d));
		CHECK(fmt->total_frames == 0);
		CHECK(!decoder_seek(d, 0));
		CHECK(!decoder_seek(d, 44100));
		CHECK(!decoder_lost(d));
		static int32_t buf[4096 * 2];
		frames = 0;
		long n;
		while ((n = decoder_read(d, buf, 4096)) > 0)
			frames += n;
		CHECK(n == (live_fails ? -1 : 0));
		CHECK(!decoder_lost(d));
		for (int i = 0; i < 3; i++)
			CHECK(decoder_read(d, buf, 4096) == 0);
		CHECK(!decoder_seek(d, 0));
		CHECK(!decoder_lost(d));
		decoder_close(d);
	}
	decoder_add_source(NULL);
	return frames;
}

/* Each format to its end. The lengths are the source's, give or take what the
 * encoders add and (MP3, with nothing to seek back with) a first frame lost. */
static void test_live_decodes_to_the_end(void) {
	static const struct {
		const char *name;
		media_kind_t kind;
		uint32_t rate;
		long seconds;
	} cases[] = {
		{"radio.mp3", MEDIA_MP3, 44100, 20},
		{"radio.aac", MEDIA_ADTS, 44100, 20},
		{"radio_he.aac", MEDIA_ADTS, 44100, 2}, /* 44.1 kHz: SBR on (the stream's core rate is 22.05 kHz) */
		{"radio.ogg", MEDIA_VORBIS, 44100, 4},
		{"radio.opus", MEDIA_OPUS, 48000, 4},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		audio_format_t fmt = {0};
		long frames = live_decode(cases[i].name, cases[i].kind, &fmt);
		long want = cases[i].seconds * (long)cases[i].rate;
		if (frames < want - 2304 || frames > want + (long)cases[i].rate / 4)
			fprintf(stderr, "%s: %ld frames, want %ld\n", cases[i].name, frames, want);
		CHECK(frames >= want - 2304 && frames <= want + (long)cases[i].rate / 4);
		CHECK(fmt.rate == cases[i].rate && fmt.channels == 2 && fmt.bits == 16);
	}
}

/* A station's songs as chained logical streams: playback carries on across the
 * join, into the next file's samples. */
static void test_live_chained_vorbis(void) {
	audio_format_t fmt = {0};
	long frames = live_decode("radio_chained.ogg", MEDIA_VORBIS, &fmt);
	long want = 44100 * 7;
	CHECK(frames >= want - want / 100 && frames <= want + want / 100);
	CHECK(fmt.rate == 44100 && fmt.channels == 2);
}

/* The next logical stream has another format while the stream goes on: the
 * track fails where it begins (one -1, not lost), never a clean end, which
 * would move on to the next track. */
static void test_live_chained_format_change_fails(void) {
	audio_format_t fmt = {0};
	pipe_hold = live_fails = true;
	pipe_then = "vorbis_mono.ogg"; /* mono */
	long frames = live_decode("radio.ogg", MEDIA_VORBIS, &fmt);
	CHECK(frames == 44100 * 4);
	pipe_then = "opus_48k.opus"; /* not even Vorbis */
	frames = live_decode("radio.ogg", MEDIA_VORBIS, &fmt);
	CHECK(frames == 44100 * 4);
	pipe_then = NULL;
	pipe_hold = live_fails = false;
}

/* A stream cut mid-frame: everything up to the cut, then a clean end. */
static void test_live_adts_cut_mid_frame(void) {
	audio_format_t fmt = {0};
	long whole = live_decode("radio.aac", MEDIA_ADTS, &fmt);
	FILE *f = fopen(FIX "radio.aac", "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	/* Half way, then to just before the next frame: inside the one before. */
	fseek(f, size / 2, SEEK_SET);
	long at = size / 2;
	for (int c, last = 0; (c = fgetc(f)) != EOF; at++, last = c)
		if (last == 0xff && (c & 0xf6) == 0xf0)
			break;
	fclose(f);
	pipe_limit = (size_t)(at - 8); /* the frame's second byte is at at */
	long cut = live_decode("radio.aac", MEDIA_ADTS, &fmt);
	pipe_limit = SIZE_MAX;
	CHECK(cut > whole * 45 / 100 && cut < whole * 55 / 100);
}

/* A station is joined at any byte: the decoder finds the next frame. */
static void test_live_joined_part_way(void) {
	static const struct {
		const char *name;
		media_kind_t kind;
		long seconds;
	} cases[] = {
		{"radio.mp3", MEDIA_MP3, 20},
		{"radio.aac", MEDIA_ADTS, 20},
		{"radio_he.aac", MEDIA_ADTS, 2},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		char path[256];
		snprintf(path, sizeof path, FIX "%s", cases[i].name);
		FILE *f = fopen(path, "rb");
		CHECK(f != NULL);
		if (!f)
			continue;
		fseek(f, 0, SEEK_END);
		pipe_skip = (size_t)ftell(f) / 2 + 3;
		fclose(f);
		audio_format_t fmt = {0};
		long frames = live_decode(cases[i].name, cases[i].kind, &fmt);
		pipe_skip = 0;
		long half = cases[i].seconds * 44100 / 2;
		CHECK(frames > half * 95 / 100 && frames < half * 115 / 100);
		CHECK(fmt.rate == 44100 && fmt.channels == 2);
	}
}

/* A Xing header at a stream's start (a station relaying a file) is no length:
 * what it counts is not where the stream ends. */
static void test_live_mp3_xing_is_no_end(void) {
	audio_format_t fmt = {0};
	pipe_then = "radio.mp3";
	long frames = live_decode("tone.mp3", MEDIA_MP3, &fmt);
	pipe_then = NULL;
	CHECK(frames > 44100 * 20);
}

/* The helper gone: what came before it, then one -1 that is the source going;
 * reads end there, and a seek does not change that. */
static void test_live_read_failure_is_lost(void) {
	static const struct {
		const char *name;
		media_kind_t kind;
	} cases[] = {
		{"radio.mp3", MEDIA_MP3},
		{"radio.aac", MEDIA_ADTS},
		{"radio.ogg", MEDIA_VORBIS},
		{"radio.opus", MEDIA_OPUS},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		char path[256], err[128] = "";
		snprintf(path, sizeof path, "pipe:%s", cases[i].name);
		pipe_kind = cases[i].kind;
		/* Past radio.opus's first audio page (12,182 bytes), which opening needs, and before radio.ogg's end (18,011). */
		pipe_fail_at = 16000;
		decoder_add_source(&pipe_source);
		audio_format_t fmt = {0};
		decoder_t *d = decoder_open_ex(path, &fmt, NULL, err, sizeof err);
		pipe_fail_at = UINT64_MAX;
		CHECK(d != NULL);
		if (d) {
			static int32_t buf[4096 * 2];
			long frames = 0, n;
			while ((n = decoder_read(d, buf, 4096)) > 0)
				frames += n;
			CHECK(n == -1);
			CHECK(frames > 0);
			CHECK(decoder_lost(d));
			CHECK(decoder_read(d, buf, 4096) == 0);
			CHECK(!decoder_seek(d, 0));
			decoder_close(d);
		}
		decoder_add_source(NULL);
	}
}

/* What is not the format it is said to be never opens. */
static void test_live_garbage_refused(void) {
	static const media_kind_t kinds[] = {MEDIA_VORBIS, MEDIA_OPUS, MEDIA_ADTS};
	for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
		audio_format_t fmt;
		CHECK(live_decode("garbage.ogg", kinds[i], &fmt) == -1);
	}
}

static bool second_gone(FILE *f) {
	(void)f;
	return false;
}

static FILE *second_open(const char *path, bool *lost, char *err, size_t errlen) {
	(void)err, (void)errlen;
	*lost = false;
	char name[256];
	snprintf(name, sizeof name, FIX "%s", path + strlen("file2:"));
	return fopen(name, "rb");
}

/* Several sources, each path going to its own; no kind is Ogg Vorbis, and a
 * source that is not live is as seekable as ever. NULL clears them. */
static void test_several_sources(void) {
	static const decoder_source_t second = {.prefix = "file2:", .open = second_open, .lost = second_gone};
	CHECK(!decoder_source_path("pipe:radio.ogg") && !decoder_source_path("file2:radio.ogg"));
	decoder_add_source(&pipe_source);
	CHECK(decoder_source_path("pipe:radio.ogg") && !decoder_source_path("file2:radio.ogg"));
	decoder_add_source(&second);
	CHECK(decoder_source_path("pipe:radio.ogg") && decoder_source_path("file2:radio.ogg"));
	CHECK(!decoder_source_path("radio.ogg"));
	audio_format_t fmt;
	char err[128] = "";
	pipe_kind = MEDIA_OPUS;
	decoder_t *d = decoder_open_ex("pipe:radio.opus", &fmt, NULL, err, sizeof err);
	CHECK(d != NULL && decoder_live(d) && fmt.rate == 48000);
	if (d)
		decoder_close(d);
	d = decoder_open_ex("file2:radio.ogg", &fmt, NULL, err, sizeof err);
	CHECK(d != NULL && !decoder_live(d) && fmt.rate == 44100 && fmt.total_frames == 44100 * 4);
	if (d) {
		CHECK(decoder_seek(d, 1000));
		decoder_close(d);
	}
	/* Up to 4: a fifth is left out. */
	static const decoder_source_t extra[3] = {{.prefix = "x1:"}, {.prefix = "x2:"}, {.prefix = "x3:"}};
	for (int i = 0; i < 3; i++)
		decoder_add_source(&extra[i]);
	CHECK(decoder_source_path("x2:a") && !decoder_source_path("x3:a"));
	decoder_add_source(NULL);
	CHECK(!decoder_source_path("pipe:radio.ogg") && !decoder_source_path("file2:radio.ogg"));
}

void run_decoder_tests(void) {
	RUN(test_flac16_matches_wav_exactly);
	RUN(test_flac24_matches_wav_exactly);
	RUN(test_wav32_reports_32_bits);
	RUN(test_mono_wav_format);
	RUN(test_mp3_close_to_reference);
	RUN(test_mp3_chap);
	RUN(test_mp3_chap_malformed);
	RUN(test_seek_then_read);
	RUN(test_mp3_seek);
	RUN(test_aiff_s16_bit_exact);
	RUN(test_aiff_s24_bit_exact);
	RUN(test_aifc_sowt_bit_exact);
	RUN(test_aiff_s8);
	RUN(test_aiff_seek_exact);
	RUN(test_aiff_truncated);
	RUN(test_aiff_unsupported_compression);
	RUN(test_truncated_flac_ends_early);
	RUN(test_flac_damaged_seektable);
	RUN(test_bad_inputs_fail_to_open);
	RUN(test_supported_path);
	RUN(test_wav_over_2gib_opens_seeks_and_reads);
	RUN(test_read_error_returns_minus_one_once_wav);
	RUN(test_read_error_returns_minus_one_once_flac);
	RUN(test_mp3_total_frames_matches_decode);
	RUN(test_mp3_cbr_length_without_header);
	RUN(test_mp3_ape_keeps_last_frame);
	RUN(test_mp3_uncertain_length_is_unknown);
	RUN(test_mp3_backward_seek_is_sample_exact);
	RUN(test_mp3_backward_seek_does_not_rescan_the_file);
	RUN(test_mp3_short_backward_seek_skips_table);
	RUN(test_mp3_long_seek_builds_table);
	RUN(test_mp3_repeated_short_backward_seeks_late_in_track_are_cheap);
	RUN(test_mp3_short_forward_seek_decodes_on);
	RUN(test_mp3_failed_landing_does_not_seek_from_stale_position);
	RUN(test_mp3_many_seeks_are_sample_exact);
	RUN(test_mp3_long_table_is_sample_exact);
	RUN(test_mp3_cbr_long_seek_reads_little);
	RUN(test_mp3_cbr_failed_landing_takes_the_table);
	RUN(test_live_decodes_to_the_end);
	RUN(test_live_chained_vorbis);
	RUN(test_live_chained_format_change_fails);
	RUN(test_live_adts_cut_mid_frame);
	RUN(test_live_joined_part_way);
	RUN(test_live_mp3_xing_is_no_end);
	RUN(test_live_read_failure_is_lost);
	RUN(test_live_garbage_refused);
	RUN(test_several_sources);
}
