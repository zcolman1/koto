/* Host-only fixture tool: a second-order sigma-delta modulator that writes
 * DSD64 or DSD128 as DSF or DFF (chosen by the output's extension).
 *
 *   dsd_enc --sine <hz> <dBFS> <seconds> <64|128> <out.dsf|out.dff>
 *       a stereo tone: the left channel sin(2 pi f t), the right the same a
 *       quarter cycle ahead (a cosine), so a swap of the channels shows
 *       (test_dsd_dsf_tone checks the phase)
 *   dsd_enc <in.wav> <64|128> <out.dsf|out.dff>
 *       a 16-, 24- or 32-bit PCM WAV (1 or 2 channels), linearly interpolated
 *       up to the DSD rate
 *
 * The modulator's noise transfer function is (1 - z^-1)^2: it is stable for
 * inputs up to about -3 dBFS, and 100% modulation (all ones) is full scale.
 * The bitstream depends only on the input, so a DSF and a DFF made from the
 * same arguments hold the same bits. The sample count is the duration times
 * the DSD rate, rounded.
 *
 * DSF is written as the spec has it: LSB first (bits per sample 1), each
 * channel in 4096-byte blocks, the last block zero-padded, no metadata
 * (pointer 0). DFF is DSDIFF 1.5: FVER, PROP/SND with FS, CHNL and CMPR
 * ("DSD "), and the sound data MSB first, byte-interleaved. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define BLOCK 4096
#define MAX_CH 2

typedef struct {
	int channels;
	uint32_t rate;     /* DSD Hz */
	uint64_t samples;  /* per channel */
	uint8_t *bits[MAX_CH]; /* per channel, MSB first (the earliest bit in bit 7) */
} dsd_t;

/* --- the modulator ---------------------------------------------------------- */

typedef struct {
	double e1, e2; /* the last two quantisation errors */
} sdm_t;

/* One bit for input x (full scale 1): y = x + e - 2 e[-1] + e[-2]. */
static int sdm_bit(sdm_t *m, double x) {
	double u = x - 2.0 * m->e1 + m->e2;
	double y = u >= 0.0 ? 1.0 : -1.0;
	m->e2 = m->e1;
	m->e1 = y - u;
	return y > 0.0;
}

static int alloc_bits(dsd_t *d) {
	for (int c = 0; c < d->channels; c++) {
		d->bits[c] = calloc((size_t)((d->samples + 7) / 8), 1);
		if (!d->bits[c])
			return 0;
	}
	return 1;
}

static void put_bit(dsd_t *d, int c, uint64_t n, int bit) {
	if (bit)
		d->bits[c][n / 8] |= (uint8_t)(0x80 >> (n % 8));
}

/* --- the inputs ------------------------------------------------------------- */

static int make_sine(dsd_t *d, double hz, double dbfs, double seconds) {
	d->channels = 2;
	d->samples = (uint64_t)(seconds * d->rate + 0.5);
	if (!alloc_bits(d))
		return 0;
	double amp = pow(10.0, dbfs / 20.0);
	sdm_t m[MAX_CH] = {{0, 0}, {0, 0}};
	for (uint64_t n = 0; n < d->samples; n++) {
		double w = 2.0 * M_PI * hz * (double)n / d->rate;
		put_bit(d, 0, n, sdm_bit(&m[0], amp * sin(w)));
		put_bit(d, 1, n, sdm_bit(&m[1], amp * cos(w)));
	}
	return 1;
}

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static int make_from_wav(dsd_t *d, const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *b = size > 12 ? malloc((size_t)size) : NULL;
	if (!b || fread(b, 1, (size_t)size, f) != (size_t)size || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) {
		fprintf(stderr, "%s: not a WAV file\n", path);
		fclose(f);
		free(b);
		return 0;
	}
	fclose(f);
	unsigned channels = 0, bits = 0;
	uint32_t in_rate = 0;
	const uint8_t *data = NULL;
	uint64_t data_len = 0;
	for (long p = 12; p + 8 <= size;) {
		uint32_t n = le32(b + p + 4);
		if ((uint64_t)n > (uint64_t)(size - p - 8))
			n = (uint32_t)(size - p - 8);
		if (!memcmp(b + p, "fmt ", 4) && n >= 16) {
			channels = le16(b + p + 10);
			in_rate = le32(b + p + 12);
			bits = le16(b + p + 22);
		} else if (!memcmp(b + p, "data", 4)) {
			data = b + p + 8;
			data_len = n;
		}
		p += 8 + (long)n + (n & 1);
	}
	if (!data || channels < 1 || channels > MAX_CH || in_rate == 0 || (bits != 16 && bits != 24 && bits != 32)) {
		fprintf(stderr, "%s: need 16-, 24- or 32-bit PCM, 1 or 2 channels\n", path);
		free(b);
		return 0;
	}
	unsigned bytes = bits / 8;
	uint64_t frames = data_len / (channels * bytes);
	d->channels = (int)channels;
	d->samples = frames * d->rate / in_rate;
	if (!alloc_bits(d)) {
		free(b);
		return 0;
	}
	sdm_t m[MAX_CH] = {{0, 0}, {0, 0}};
	for (uint64_t n = 0; n < d->samples; n++) {
		/* the input position of DSD sample n, in input frames */
		uint64_t num = n * in_rate;
		uint64_t i = num / d->rate;
		double frac = (double)(num % d->rate) / d->rate;
		for (unsigned c = 0; c < channels; c++) {
			double x[2];
			for (int k = 0; k < 2; k++) {
				uint64_t j = i + (uint64_t)k < frames ? i + (uint64_t)k : frames - 1;
				const uint8_t *s = data + (j * channels + c) * bytes;
				uint32_t v = 0;
				for (unsigned q = 0; q < bytes; q++)
					v |= (uint32_t)s[q] << (8 * (4 - bytes + q));
				x[k] = (double)(int32_t)v / 2147483648.0;
			}
			put_bit(d, (int)c, n, sdm_bit(&m[c], x[0] + (x[1] - x[0]) * frac));
		}
	}
	free(b);
	return 1;
}

/* --- the containers --------------------------------------------------------- */

static void w_le(FILE *f, uint64_t v, int n) {
	for (int i = 0; i < n; i++)
		fputc((int)(v >> (8 * i) & 0xff), f);
}

static void w_be(FILE *f, uint64_t v, int n) {
	for (int i = n - 1; i >= 0; i--)
		fputc((int)(v >> (8 * i) & 0xff), f);
}

static uint8_t reverse(uint8_t v) {
	uint8_t r = 0;
	for (int i = 0; i < 8; i++)
		r |= (uint8_t)(((v >> i) & 1) << (7 - i));
	return r;
}

static void write_dsf(FILE *f, const dsd_t *d) {
	uint64_t bytes = (d->samples + 7) / 8;
	uint64_t blocks = (bytes + BLOCK - 1) / BLOCK;
	uint64_t data = 12 + blocks * BLOCK * (uint64_t)d->channels;
	fwrite("DSD ", 1, 4, f);
	w_le(f, 28, 8);
	w_le(f, 28 + 52 + data, 8); /* the file's size */
	w_le(f, 0, 8);              /* no metadata */
	fwrite("fmt ", 1, 4, f);
	w_le(f, 52, 8);
	w_le(f, 1, 4);                         /* format version */
	w_le(f, 0, 4);                         /* format id: DSD raw */
	w_le(f, d->channels == 2 ? 2 : 1, 4);  /* channel type: stereo, mono */
	w_le(f, (uint64_t)d->channels, 4);
	w_le(f, d->rate, 4);
	w_le(f, 1, 4);                         /* bits per sample: LSB first */
	w_le(f, d->samples, 8);
	w_le(f, BLOCK, 4);
	w_le(f, 0, 4);
	fwrite("data", 1, 4, f);
	w_le(f, data, 8);
	for (uint64_t k = 0; k < blocks; k++)
		for (int c = 0; c < d->channels; c++)
			for (uint64_t i = k * BLOCK; i < (k + 1) * BLOCK; i++)
				fputc(i < bytes ? reverse(d->bits[c][i]) : 0, f);
}

static void write_dff(FILE *f, const dsd_t *d) {
	uint64_t bytes = (d->samples + 7) / 8;
	uint64_t sound = bytes * (uint64_t)d->channels;
	static const char cmpr_name[] = "not compressed"; /* a pstring, padded to even */
	uint64_t name_len = 1 + strlen(cmpr_name), name_pad = name_len & 1;
	uint64_t prop = 4 + (12 + 4) + (12 + 2 + 4 * (uint64_t)d->channels) + (12 + 4 + name_len + name_pad);
	uint64_t form = 4 + (12 + 4) + (12 + prop) + (12 + sound + (sound & 1));
	fwrite("FRM8", 1, 4, f);
	w_be(f, form, 8);
	fwrite("DSD ", 1, 4, f);
	fwrite("FVER", 1, 4, f);
	w_be(f, 4, 8);
	w_be(f, 0x01050000, 4);
	fwrite("PROP", 1, 4, f);
	w_be(f, prop, 8);
	fwrite("SND ", 1, 4, f);
	fwrite("FS  ", 1, 4, f);
	w_be(f, 4, 8);
	w_be(f, d->rate, 4);
	fwrite("CHNL", 1, 4, f);
	w_be(f, 2 + 4 * (uint64_t)d->channels, 8);
	w_be(f, (uint64_t)d->channels, 2);
	if (d->channels == 2)
		fwrite("SLFTSRGT", 1, 8, f);
	else
		fwrite("C   ", 1, 4, f);
	fwrite("CMPR", 1, 4, f);
	w_be(f, 4 + name_len + name_pad, 8);
	fwrite("DSD ", 1, 4, f);
	fputc((int)strlen(cmpr_name), f);
	fwrite(cmpr_name, 1, strlen(cmpr_name), f);
	if (name_pad)
		fputc(0, f);
	fwrite("DSD ", 1, 4, f);
	w_be(f, sound, 8);
	for (uint64_t i = 0; i < bytes; i++)
		for (int c = 0; c < d->channels; c++)
			fputc(d->bits[c][i], f);
	if (sound & 1)
		fputc(0, f);
}

static int usage(const char *argv0) {
	fprintf(stderr,
			"usage: %s --sine <hz> <dBFS> <seconds> <64|128> <out.dsf|out.dff>\n"
			"       %s <in.wav> <64|128> <out.dsf|out.dff>\n",
			argv0, argv0);
	return 2;
}

int main(int argc, char **argv) {
	dsd_t d = {0};
	const char *mult, *out;
	int sine = argc == 7 && strcmp(argv[1], "--sine") == 0;
	if (sine) {
		mult = argv[5];
		out = argv[6];
	} else if (argc == 4) {
		mult = argv[2];
		out = argv[3];
	} else {
		return usage(argv[0]);
	}
	if (strcmp(mult, "64") == 0)
		d.rate = 2822400;
	else if (strcmp(mult, "128") == 0)
		d.rate = 5644800;
	else
		return usage(argv[0]);
	const char *dot = strrchr(out, '.');
	int dff = dot && strcasecmp(dot, ".dff") == 0;
	if (!dot || (!dff && strcasecmp(dot, ".dsf") != 0))
		return usage(argv[0]);
	if (!(sine ? make_sine(&d, atof(argv[2]), atof(argv[3]), atof(argv[4])) : make_from_wav(&d, argv[1])))
		return 1;
	FILE *f = fopen(out, "wb");
	if (!f) {
		perror(out);
		return 1;
	}
	if (dff)
		write_dff(f, &d);
	else
		write_dsf(f, &d);
	int bad = ferror(f);
	if (fclose(f) != 0 || bad) {
		perror(out);
		return 1;
	}
	for (int c = 0; c < d.channels; c++)
		free(d.bits[c]);
	return 0;
}
