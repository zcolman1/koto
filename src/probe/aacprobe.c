/* Bit-identity and timing probe for libfdk-aac. Run under qemu-mipsel on
 * the host or on the R1 (never part of make target): make build/target/aacprobe.
 *   aacprobe decode <file>...                  FNV-1a 64 of the decoded PCM, frames, path;
 *                                              then "decode cpu <seconds>"
 *                                              (a file that fails prints "error <path>" instead)
 *   aacprobe encode <aot> <rate> <ch> <bitrate> [<transmux>]
 *                                              FNV-1a 64 of the stream (ADTS, or the fdk
 *                                              TRANSPORT_TYPE given: 6 is LATM, as bluealsa's
 *                                              A2DP AAC) of 10 s of a fixed PCM, bytes; then
 *                                              "encode cpu <seconds>"
 * Decoding goes through the player's own AAC backend (dec_aac), so the hash is
 * over exactly what the player gets; the file is read into memory first, so
 * the CPU time is the decode's. Exit 1 on any decoder or encoder error. */

#include "src/decoders/decoder_priv.h"
#include "src/decoders/tags.h"

#include <fdk-aac/aacenc_lib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FNV_BASIS 0xcbf29ce484222325ULL
#define FNV_PRIME 0x100000001b3ULL

/* dec_aac and mp4 call these; the probe has no source, and reads no tags. */
void decoder_set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen)
		snprintf(err, errlen, "%s", msg);
}

const decoder_source_t *decoder_source_for(const char *path) {
	(void)path;
	return NULL;
}

void tags_set_replaygain(media_gain_t *g, const char *key, const char *value) {
	(void)g;
	(void)key;
	(void)value;
}

const char *tags_id3v1_genre(unsigned i) {
	(void)i;
	return NULL;
}

void tags_series_name(media_tags_t *t, int rank, const char *s, size_t n) {
	(void)t, (void)rank, (void)s, (void)n;
}

void tags_series_part(media_tags_t *t, int rank, const char *s, size_t n) {
	(void)t, (void)rank, (void)s, (void)n;
}

size_t tags_lyrics_want(const media_tags_t *t, int rank) {
	(void)t, (void)rank;
	return 0;
}

void tags_lyrics_text(media_tags_t *t, int rank, const uint8_t *p, size_t n, lyrics_enc_t enc, bool cut) {
	(void)t, (void)rank, (void)p, (void)n, (void)enc, (void)cut;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = p;
	while (n--)
		h = (h ^ *b++) * FNV_PRIME;
	return h;
}

static double cpu_now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
	return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint8_t *slurp(const char *path, size_t *len) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
	if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	*len = (size_t)n;
	return buf;
}

/* One file: 0 on success, the hash and frame count filled in; cpu accumulates. */
static int decode_file(const char *path, uint64_t *hash, uint64_t *frames, double *cpu) {
	size_t len;
	uint8_t *buf = slurp(path, &len);
	if (!buf) {
		fprintf(stderr, "aacprobe: cannot read %s\n", path);
		return -1;
	}
	FILE *f = fmemopen(buf, len, "rb");
	audio_format_t fmt;
	char err[160] = "";
	void *impl = f ? dec_aac_ops.open(f, &fmt, false, err, sizeof err) : NULL;
	if (!impl) {
		fprintf(stderr, "aacprobe: %s: %s\n", path, err);
		if (f)
			fclose(f);
		free(buf);
		return -1;
	}
	static int32_t pcm[4096 * 8];
	long cap = 4096;
	int rc = 0;
	*hash = FNV_BASIS;
	*frames = 0;
	double t0 = cpu_now();
	for (;;) {
		long n = dec_aac_ops.read(impl, pcm, cap);
		if (n < 0) {
			fprintf(stderr, "aacprobe: %s: decode error\n", path);
			rc = -1;
			break;
		}
		if (n == 0)
			break;
		*hash = fnv(*hash, pcm, (size_t)n * fmt.channels * sizeof pcm[0]);
		*frames += (uint64_t)n;
	}
	*cpu += cpu_now() - t0;
	dec_aac_ops.close(impl);
	free(buf);
	return rc;
}

static int cmd_decode(int argc, char **argv) {
	double cpu = 0;
	int rc = 0;
	for (int i = 0; i < argc; i++) {
		uint64_t h, n;
		if (decode_file(argv[i], &h, &n, &cpu) < 0) {
			printf("error %s\n", argv[i]); /* so an A/B compares failures too */
			rc = 1;
			continue;
		}
		printf("%016llx %llu %s\n", (unsigned long long)h, (unsigned long long)n, argv[i]);
	}
	printf("decode cpu %.3f\n", cpu);
	return rc;
}

/* A sine of a 32-bit phase, in integers (a parabola, then one refinement): the
 * same on every machine, which libm's sin() is not promised to be. +-32767. */
static int isin(uint32_t phase) {
	int32_t x = (int32_t)(phase >> 16) - 0x8000;      /* -32768..32767 over a turn */
	int32_t t = x < 0 ? -x : x;                       /* 0..32768 */
	int32_t y = (int32_t)(((int64_t)x * (32768 - t)) >> 13); /* the parabola */
	int32_t a = y < 0 ? -y : y;
	y += (int32_t)(((int64_t)y * (a - 32768)) >> 17) / 4;
	return y > 32767 ? 32767 : y < -32767 ? -32767 : y;
}

static int cmd_encode(int argc, char **argv) {
	if (argc != 4 && argc != 5) {
		fprintf(stderr, "usage: aacprobe encode <aot> <rate> <channels> <bitrate> [<transmux>]\n");
		return 1;
	}
	int aot = atoi(argv[0]), rate = atoi(argv[1]), ch = atoi(argv[2]), bitrate = atoi(argv[3]);
	int transmux = argc == 5 ? atoi(argv[4]) : TT_MP4_ADTS;
	HANDLE_AACENCODER enc;
	if (ch < 1 || ch > 2 || aacEncOpen(&enc, 0, (UINT)ch) != AACENC_OK) {
		fprintf(stderr, "aacprobe: aacEncOpen failed\n");
		return 1;
	}
	if (aacEncoder_SetParam(enc, AACENC_AOT, (UINT)aot) != AACENC_OK ||
	    aacEncoder_SetParam(enc, AACENC_SAMPLERATE, (UINT)rate) != AACENC_OK ||
	    aacEncoder_SetParam(enc, AACENC_CHANNELMODE, (UINT)ch) != AACENC_OK ||
	    aacEncoder_SetParam(enc, AACENC_BITRATE, (UINT)bitrate) != AACENC_OK ||
	    aacEncoder_SetParam(enc, AACENC_TRANSMUX, (UINT)transmux) != AACENC_OK ||
	    aacEncEncode(enc, NULL, NULL, NULL, NULL) != AACENC_OK) {
		fprintf(stderr, "aacprobe: encoder configuration refused\n");
		aacEncClose(&enc);
		return 1;
	}
	AACENC_InfoStruct info;
	if (aacEncInfo(enc, &info) != AACENC_OK) {
		aacEncClose(&enc);
		return 1;
	}

	/* 10 s: an LCG's noise at a quarter scale under two sines (440 and 3011 Hz). */
	size_t total = (size_t)rate * 10, chunk = 1024;
	INT_PCM *pcm = malloc(total * (size_t)ch * sizeof *pcm);
	if (!pcm) {
		aacEncClose(&enc);
		return 1;
	}
	uint32_t lcg = 12345, p1 = 0, p2 = 0;
	uint32_t s1 = (uint32_t)(440.0 * 4294967296.0 / rate), s2 = (uint32_t)(3011.0 * 4294967296.0 / rate);
	for (size_t i = 0; i < total; i++) {
		for (int c = 0; c < ch; c++) {
			lcg = lcg * 1664525u + 1013904223u;
			int noise = (int)(lcg >> 17) - 0x3fff; /* +-16383 */
			int v = isin(p1) / 4 + (c ? isin(p2) / 8 : isin(p2) / 4) + noise / 4;
			pcm[i * (size_t)ch + (size_t)c] = (INT_PCM)v;
		}
		p1 += s1;
		p2 += s2;
	}

	static uint8_t out[20480];
	uint64_t hash = FNV_BASIS, bytes = 0;
	int rc = 0;
	double t0 = cpu_now();
	for (size_t pos = 0;; pos += chunk) {
		int flush = pos >= total; /* input is spent: drain the encoder */
		size_t n = flush ? 0 : total - pos < chunk ? total - pos : chunk;
		void *in_ptr = flush ? NULL : pcm + pos * (size_t)ch, *out_ptr = out; /* none past the end */
		INT in_id = IN_AUDIO_DATA, out_id = OUT_BITSTREAM_DATA;
		INT in_size = (INT)(n * (size_t)ch * sizeof *pcm), in_el = sizeof *pcm;
		INT out_size = sizeof out, out_el = 1;
		AACENC_BufDesc ib = {.numBufs = 1, .bufs = &in_ptr, .bufferIdentifiers = &in_id,
		                     .bufSizes = &in_size, .bufElSizes = &in_el};
		AACENC_BufDesc ob = {.numBufs = 1, .bufs = &out_ptr, .bufferIdentifiers = &out_id,
		                     .bufSizes = &out_size, .bufElSizes = &out_el};
		AACENC_InArgs ia = {.numInSamples = flush ? -1 : (INT)(n * (size_t)ch), .numAncBytes = 0};
		AACENC_OutArgs oa;
		AACENC_ERROR e = aacEncEncode(enc, flush ? NULL : &ib, &ob, &ia, &oa);
		if (e == AACENC_ENCODE_EOF)
			break;
		if (e != AACENC_OK) {
			fprintf(stderr, "aacprobe: aacEncEncode failed (%d)\n", (int)e);
			rc = 1;
			break;
		}
		hash = fnv(hash, out, (size_t)oa.numOutBytes);
		bytes += (uint64_t)oa.numOutBytes;
		if (flush && oa.numOutBytes == 0)
			break;
	}
	double cpu = cpu_now() - t0;
	free(pcm);
	aacEncClose(&enc);
	if (rc)
		return rc;
	printf("%016llx %llu\n", (unsigned long long)hash, (unsigned long long)bytes);
	printf("encode cpu %.3f\n", cpu);
	return 0;
}

int main(int argc, char **argv) {
	if (argc >= 2 && !strcmp(argv[1], "decode"))
		return cmd_decode(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "encode"))
		return cmd_encode(argc - 2, argv + 2);
	fprintf(stderr, "usage: aacprobe decode <file>... | encode <aot> <rate> <channels> <bitrate> [<transmux>]\n");
	return 1;
}
