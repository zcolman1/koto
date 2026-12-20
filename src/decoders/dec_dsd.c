#include "src/decoders/decoder_priv.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* DSF and DFF (DSD64 and DSD128), converted to 176.4 kHz 24-bit PCM, or
 * given as DoP words (decoder_set_dsd_output). Three layers, each on its own:
 *  - the containers (dsd_probe): the stream's facts and where its bits are;
 *  - the bitstream (bits_*): each channel's DSD bytes by byte position, MSB
 *    first (the earliest bit in bit 7) whichever order the file keeps them in;
 *  - the PCM converter (pcm_*): a decimating FIR over the bitstream;
 * and DoP (dop_read), which packs the bitstream's bytes two to a frame. */

_Static_assert(sizeof(off_t) >= 8, "build needs -D_FILE_OFFSET_BITS=64");

#define DSD64_RATE 2822400u
#define DSD128_RATE 5644800u
#define DSD_MAX_CHANNELS 2
#define DSF_BLOCK 4096 /* bytes a channel in each of a DSF's blocks (the spec fixes it) */
/* What a channel holds outside its data: DSD's idle pattern, which is DC 0. */
#define DSD_IDLE 0x69

/* --- the containers --------------------------------------------------------- */

static uint64_t le64(const uint8_t *p) {
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

static uint32_t le32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t be64(const uint8_t *p) {
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return v;
}

static uint32_t be32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool read_at(FILE *f, uint64_t off, void *buf, size_t n) {
	return fseeko(f, (off_t)off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

/* The rate and channels every container must have. */
static bool check_stream(dsd_info_t *in, char *err, size_t errlen) {
	if (in->rate != DSD64_RATE && in->rate != DSD128_RATE) {
		decoder_set_err(err, errlen, "unsupported DSD rate");
		return false;
	}
	if (in->channels < 1 || in->channels > DSD_MAX_CHANNELS) {
		decoder_set_err(err, errlen, "unsupported DSD channel count");
		return false;
	}
	return true;
}

/* DSF: a 'DSD ' chunk (28 bytes: the file's size and the metadata pointer),
 * 'fmt ' (52 bytes) and 'data', little-endian. The sound is in blocks of 4096
 * bytes a channel (channel 0's block, channel 1's, then the next of each), the
 * last zero-padded. */
static bool dsf_probe(FILE *f, uint64_t file_size, dsd_info_t *in, char *err, size_t errlen) {
	uint8_t h[28 + 52];
	if (!read_at(f, 0, h, 28 + 12) || memcmp(h, "DSD ", 4) != 0 || le64(h + 4) != 28 || memcmp(h + 28, "fmt ", 4) != 0) {
		decoder_set_err(err, errlen, "not a DSF file");
		return false;
	}
	uint64_t fmt_size = le64(h + 32);
	if (fmt_size < 52 || fmt_size > file_size || !read_at(f, 28, h + 28, 52)) {
		decoder_set_err(err, errlen, "bad DSF fmt chunk");
		return false;
	}
	/* fmt: version, format id (0: DSD raw), channel type, channels, rate,
	 * bits per sample (1: LSB first, 8: MSB first), samples a channel, block
	 * size a channel */
	const uint8_t *fm = h + 28;
	uint32_t bits = le32(fm + 32);
	if (le32(fm + 12) != 1 || le32(fm + 16) != 0 || (bits != 1 && bits != 8) || le32(fm + 44) != DSF_BLOCK) {
		decoder_set_err(err, errlen, "unsupported DSF format");
		return false;
	}
	in->dff = false;
	in->lsb_first = bits == 1;
	in->channels = le32(fm + 24) > DSD_MAX_CHANNELS ? 0 : (uint8_t)le32(fm + 24);
	in->rate = le32(fm + 28);
	in->samples = le64(fm + 36);
	in->meta_off = le64(h + 20);
	if (!check_stream(in, err, errlen))
		return false;
	uint8_t d[12];
	uint64_t at = 28 + fmt_size;
	if (!read_at(f, at, d, sizeof d) || memcmp(d, "data", 4) != 0 || le64(d + 4) < 12) {
		decoder_set_err(err, errlen, "DSF has no data chunk");
		return false;
	}
	in->data_off = at + 12;
	/* The bytes a channel holds: those of the declared data chunk that the
	 * file has (a copy cut short ends sooner); the last channel's block ends
	 * last. */
	uint64_t have = le64(d + 4) - 12;
	if (file_size < in->data_off)
		have = 0;
	else if (file_size - in->data_off < have)
		have = file_size - in->data_off;
	uint64_t group = (uint64_t)DSF_BLOCK * in->channels;
	uint64_t rest = have % group, last = (uint64_t)(in->channels - 1) * DSF_BLOCK;
	uint64_t bytes = have / group * DSF_BLOCK + (rest > last ? rest - last : 0);
	if (in->samples / 8 > bytes)
		in->samples = bytes * 8;
	return true;
}

/* DFF (DSDIFF): 'FRM8' of form type 'DSD ', with chunks of a 4-byte ID and an
 * 8-byte big-endian size, each padded to an even length: 'PROP' (form 'SND ':
 * 'FS  ', 'CHNL', 'CMPR'...) before the sound, 'DSD ', which is byte-
 * interleaved (a byte of each channel in turn), MSB first. */
static bool dff_probe(FILE *f, uint64_t file_size, dsd_info_t *in, char *err, size_t errlen) {
	uint8_t h[16];
	if (!read_at(f, 0, h, 16) || memcmp(h, "FRM8", 4) != 0 || memcmp(h + 12, "DSD ", 4) != 0) {
		decoder_set_err(err, errlen, "not a DFF file");
		return false;
	}
	uint64_t end = 12 + be64(h + 4);
	if (end > file_size || end < 16)
		end = file_size;
	bool have_prop = false;
	uint8_t cmpr[4];
	memcpy(cmpr, "DSD ", 4); /* (no CMPR: uncompressed) */
	in->dff = true;
	in->lsb_first = false;
	in->meta_off = 0;
	for (uint64_t at = 16; at + 12 <= end;) {
		uint8_t c[12];
		if (!read_at(f, at, c, sizeof c))
			break;
		uint64_t size = be64(c + 4), body = at + 12;
		if (!memcmp(c, "DST ", 4)) {
			decoder_set_err(err, errlen, "unsupported: DST-compressed DFF");
			return false;
		}
		if (!memcmp(c, "DSD ", 4)) {
			if (!have_prop) {
				decoder_set_err(err, errlen, "DFF has no PROP chunk");
				return false;
			}
			if (!check_stream(in, err, errlen))
				return false;
			uint64_t have = size < file_size - body ? size : file_size - body;
			in->data_off = body;
			in->samples = have / in->channels * 8;
			return true;
		}
		if (size > end - body) {
			decoder_set_err(err, errlen, "truncated DFF file");
			return false;
		}
		if (!memcmp(c, "PROP", 4)) {
			uint8_t form[4];
			if (size < 4 || !read_at(f, body, form, 4) || memcmp(form, "SND ", 4) != 0) {
				decoder_set_err(err, errlen, "bad DFF PROP chunk");
				return false;
			}
			for (uint64_t p = body + 4; p + 12 <= body + size;) {
				uint8_t s[16];
				if (!read_at(f, p, s, sizeof s))
					break;
				uint64_t n = be64(s + 4);
				if (n > body + size - p - 12)
					break;
				if (!memcmp(s, "FS  ", 4) && n >= 4)
					in->rate = be32(s + 12);
				else if (!memcmp(s, "CHNL", 4) && n >= 2)
					in->channels = (s[12] || s[13] > DSD_MAX_CHANNELS) ? 0 : s[13];
				else if (!memcmp(s, "CMPR", 4) && n >= 4)
					memcpy(cmpr, s + 12, 4);
				p += 12 + n + (n & 1);
			}
			if (!memcmp(cmpr, "DST ", 4)) {
				decoder_set_err(err, errlen, "unsupported: DST-compressed DFF");
				return false;
			}
			if (memcmp(cmpr, "DSD ", 4) != 0) {
				decoder_set_err(err, errlen, "unsupported DFF compression");
				return false;
			}
			have_prop = true;
		}
		at = body + size + (size & 1);
	}
	decoder_set_err(err, errlen, "DFF has no sound data");
	return false;
}

bool dsd_probe(FILE *f, uint64_t file_size, dsd_info_t *in, char *err, size_t errlen) {
	memset(in, 0, sizeof *in);
	uint8_t magic[4];
	if (!read_at(f, 0, magic, 4)) {
		decoder_set_err(err, errlen, "not a DSD file");
		return false;
	}
	if (!memcmp(magic, "FRM8", 4))
		return dff_probe(f, file_size, in, err, errlen);
	return dsf_probe(f, file_size, in, err, errlen);
}

/* --- the bitstream ---------------------------------------------------------- */

/* Each channel's bytes by byte position (0 to bytes), read in order: bits_seek
 * sets the next position, bits_read reads on from it. */
typedef struct {
	FILE *f;
	dsd_info_t in;
	uint64_t bytes;   /* a channel's sound bytes */
	uint64_t pos;     /* the next position bits_read reads */
	uint64_t file_at; /* where the FILE stands (UINT64_MAX: unknown) */
	uint8_t reverse[256];
	/* DSF: the block group last read: blk_valid bytes of each channel */
	uint8_t *blk;
	uint64_t blk_index; /* UINT64_MAX: none */
	size_t blk_valid;
} bits_t;

/* A DFF is de-interleaved this many bytes of each channel at a time. */
#define DFF_CHUNK 4096

static bool bits_init(bits_t *b, FILE *f, const dsd_info_t *in) {
	memset(b, 0, sizeof *b);
	b->f = f;
	b->in = *in;
	b->bytes = in->samples / 8;
	b->file_at = UINT64_MAX;
	b->blk_index = UINT64_MAX;
	for (int v = 0; v < 256; v++) {
		uint8_t r = 0;
		for (int i = 0; i < 8; i++)
			r |= (uint8_t)(((v >> i) & 1) << (7 - i));
		b->reverse[v] = r;
	}
	b->blk = malloc((size_t)(in->dff ? DFF_CHUNK : DSF_BLOCK) * in->channels);
	return b->blk != NULL;
}

static void bits_free(bits_t *b) {
	free(b->blk);
}

static void bits_seek(bits_t *b, uint64_t pos) {
	b->pos = pos;
	b->blk_index = UINT64_MAX; /* (it may hold what a failed read left) */
}

/* Up to len bytes at file offset off into buf (seeking only when the FILE is
 * not already there): the number read, or -1 when the seek fails. */
static long bits_fread(bits_t *b, uint64_t off, uint8_t *buf, size_t len) {
	if (b->file_at != off) {
		if (fseeko(b->f, (off_t)off, SEEK_SET) != 0) {
			b->file_at = UINT64_MAX;
			return -1;
		}
	}
	size_t got = fread(buf, 1, len, b->f);
	b->file_at = got == len ? off + got : UINT64_MAX;
	return (long)got;
}

/* Up to n bytes of each channel from b->pos (never past b->bytes) into
 * out[c][0..n), MSB first. Returns how many: fewer when the file ends early or
 * a read fails (decoder_read tells the two apart), -1 when a seek fails. */
static long bits_read(bits_t *b, uint8_t *const out[], size_t n) {
	unsigned ch = b->in.channels;
	if (n > b->bytes - b->pos)
		n = (size_t)(b->bytes - b->pos);
	size_t done = 0;
	while (done < n) {
		size_t m;
		if (!b->in.dff) {
			uint64_t k = b->pos / DSF_BLOCK;
			if (b->blk_index != k) {
				long got = bits_fread(b, b->in.data_off + k * DSF_BLOCK * ch, b->blk, (size_t)DSF_BLOCK * ch);
				if (got < 0)
					return -1;
				/* the last channel's block is the one a short read cuts */
				size_t last = (size_t)(ch - 1) * DSF_BLOCK;
				b->blk_valid = (size_t)got > last ? (size_t)got - last : 0;
				b->blk_index = k;
			}
			size_t o = (size_t)(b->pos % DSF_BLOCK);
			m = b->blk_valid > o ? b->blk_valid - o : 0;
			if (m > n - done)
				m = n - done;
			for (unsigned c = 0; c < ch; c++) {
				const uint8_t *src = b->blk + (size_t)c * DSF_BLOCK + o;
				if (b->in.lsb_first)
					for (size_t i = 0; i < m; i++)
						out[c][done + i] = b->reverse[src[i]];
				else
					memcpy(out[c] + done, src, m);
			}
		} else {
			m = n - done < DFF_CHUNK ? n - done : DFF_CHUNK;
			long got = bits_fread(b, b->in.data_off + b->pos * ch, b->blk, m * ch);
			if (got < 0)
				return -1;
			m = (size_t)got / ch;
			for (size_t i = 0; i < m; i++)
				for (unsigned c = 0; c < ch; c++)
					out[c][done + i] = b->blk[i * ch + c];
		}
		if (m == 0)
			break;
		done += m;
		b->pos += m;
	}
	return (long)done;
}

/* --- the PCM converter ------------------------------------------------------ */

/* Output frame F is a linear-phase FIR (a Kaiser-windowed sinc, cut off at
 * 40 kHz, beta 8; 256 taps at DSD64, 512 at DSD128) over the bits around
 * F x dec (dec = 16 or 32, the DSD rate over 176.4 kHz): the `span` = taps / 8
 * bytes from byte stride x F - span / 2 (stride = dec / 8). A bit is +1 when
 * set, else -1; the taps sum to 1, so 100% modulation is full scale.
 * Why 40 kHz: at these tap counts the transition band is about 56 kHz wide,
 * so a 40 kHz cut-off (-6 dB there) keeps 0-20 kHz flat within 0.15 dB
 * (-0.14 dB at 20 kHz; 30 kHz would droop 1.5 dB), while 88.2 kHz is about
 * -100 dB and what folds into 0-20 kHz about -92 dB at both rates.
 *
 * The filter is evaluated a byte at a time: table j (of span) holds, for each
 * of the 256 values of the window's byte j, the sum of its 8 bits' +-h, in
 * Q28 (1.0 = 2^28) as int32, rounded once. So a channel's output is span
 * table lookups and int32 adds; the doubles are only for making the tables,
 * before the first PCM read (a DoP stream, or a file only looked at, never
 * needs them). (The taps are symmetric, so this correlation is the
 * convolution.) The tables are 32 or 64 KiB, two or four times the R1's data
 * cache, and the bytes that index them are as good as random: so the lookups
 * go a tile of 8 tables at a time, over TILE_FRAMES outputs.
 * Headroom: the taps' absolute values sum to 1.294 at both rates, so
 * |sum| <= 1.294 x 2^28 + span / 2 of rounding < 2^29, far inside an int32;
 * pcm_design refuses a design over 4 x 2^28 (it never is). The 24-bit sample is
 * the sum rounded to Q23, clamped. */

#define OUT_RATE 176400
#define TAPS_DSD64 256
#define TAPS_DSD128 512
#define CUTOFF_HZ 40000.0
#define BETA 8.0
#define Q 28
#define BLOCK_FRAMES 1024 /* output frames made from one fill of the window */

/* A tile's tables, 8 KiB, with its frames' sums (2 KiB) and bytes (2 or 4
 * KiB), fit the data cache together. */
#define TILE_TABLES 8
#define TILE_FRAMES 512

#define DOP_BLOCK 1024 /* DoP frames made from one bits_read */

typedef struct {
	bits_t bits;
	unsigned channels;
	unsigned stride; /* bytes a channel per PCM output frame */
	unsigned span;   /* the filter's length in bytes */
	int32_t *tab;    /* span x 256; NULL before the first PCM read */
	int32_t sum[TILE_FRAMES];
	uint8_t *win[DSD_MAX_CHANNELS]; /* each channel's bytes [win_at, win_at + win_len) */
	int64_t win_at;
	size_t win_len, win_cap;
	bool dop;        /* DoP frames (2 bytes a channel each), else PCM */
	uint8_t *dop_buf[DSD_MAX_CHANNELS]; /* DOP_BLOCK x 2 bytes each */
	uint64_t total;  /* output frames, of the mode read in */
	uint64_t pos;    /* the next */
} dsd_t;

/* The zeroth-order modified Bessel function, for the Kaiser window. */
static double bessel_i0(double x) {
	double sum = 1.0, term = 1.0;
	for (int k = 1; k < 50; k++) {
		term *= (x / (2.0 * k)) * (x / (2.0 * k));
		sum += term;
		if (term < 1e-12 * sum)
			break;
	}
	return sum;
}

/* Makes d->tab; false when it cannot be had. */
static bool pcm_design(dsd_t *d) {
	unsigned taps = d->span * 8;
	double h[TAPS_DSD128];
	int32_t *tab = malloc((size_t)d->span * 256 * sizeof *tab);
	if (!tab)
		return false;
	double fc = CUTOFF_HZ / d->bits.in.rate, mid = (taps - 1) / 2.0, i0b = bessel_i0(BETA);
	double sum = 0.0, abs_sum = 0.0;
	for (unsigned k = 0; k < taps / 2; k++) { /* symmetric about mid, which is between two taps */
		double t = k - mid, r = t / mid;
		double sinc = sin(2.0 * M_PI * fc * t) / (M_PI * t);
		h[k] = h[taps - 1 - k] = sinc * bessel_i0(BETA * sqrt(1.0 - r * r > 0.0 ? 1.0 - r * r : 0.0)) / i0b;
	}
	for (unsigned k = 0; k < taps; k++)
		sum += h[k];
	for (unsigned k = 0; k < taps; k++) {
		h[k] /= sum;
		abs_sum += fabs(h[k]);
	}
	if (abs_sum > 4.0) {
		free(tab);
		return false;
	}
	for (unsigned j = 0; j < d->span; j++) {
		/* No bit set, then each value from the one without its lowest. */
		double e[256] = {0};
		for (unsigned b = 0; b < 8; b++)
			e[0] -= h[8 * j + b];
		for (unsigned v = 1; v < 256; v++)
			e[v] = e[v & (v - 1)] + 2.0 * h[8 * j + 7 - (unsigned)__builtin_ctz(v)];
		for (unsigned v = 0; v < 256; v++)
			tab[j * 256 + v] = (int32_t)lrint(e[v] * (double)(1 << Q));
	}
	d->tab = tab;
	return true;
}

static void dsd_close(void *impl) {
	dsd_t *d = impl;
	bits_free(&d->bits);
	free(d->tab);
	for (unsigned c = 0; c < DSD_MAX_CHANNELS; c++) {
		free(d->win[c]);
		free(d->dop_buf[c]);
	}
	free(d);
}

/* The format the decoder reads in, as it stands (PCM or DoP). */
static void dsd_format(const dsd_t *d, audio_format_t *fmt) {
	fmt->rate = d->dop ? d->bits.in.rate / 16 : OUT_RATE;
	fmt->channels = (uint8_t)d->channels;
	fmt->bits = 24;
	fmt->total_frames = d->total;
	fmt->dop = d->dop;
}

static void *dsd_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	off_t size = fseeko(f, 0, SEEK_END) == 0 ? ftello(f) : -1;
	if (size < 0) {
		decoder_set_err(err, errlen, "cannot seek DSD file");
		return NULL;
	}
	dsd_info_t in;
	if (!dsd_probe(f, (uint64_t)size, &in, err, errlen))
		return NULL;
	dsd_t *d = calloc(1, sizeof *d);
	if (!d) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	unsigned dec = in.rate / OUT_RATE;
	d->channels = in.channels;
	d->stride = dec / 8;
	d->span = (in.rate == DSD64_RATE ? TAPS_DSD64 : TAPS_DSD128) / 8;
	d->total = in.samples / dec;
	d->win_cap = (size_t)d->stride * (BLOCK_FRAMES - 1) + d->span;
	bool ok = bits_init(&d->bits, f, &in);
	for (unsigned c = 0; ok && c < d->channels; c++)
		ok = (d->win[c] = malloc(d->win_cap)) != NULL && (d->dop_buf[c] = malloc(DOP_BLOCK * 2)) != NULL;
	if (!ok)
		decoder_set_err(err, errlen, "out of memory");
	if (!ok) {
		dsd_close(d);
		return NULL;
	}
	dsd_format(d, fmt);
	return d;
}

/* Make the window hold bytes [lo, hi) of every channel: what it already holds
 * of them is kept, positions outside the sound are the idle pattern, and the
 * rest is read. 1 when it does, 0 when the reading came up short, -1 when a
 * seek failed. */
static int pcm_fill(dsd_t *d, int64_t lo, int64_t hi) {
	size_t keep = 0;
	if (d->win_len && lo >= d->win_at && lo < d->win_at + (int64_t)d->win_len) {
		keep = (size_t)(d->win_at + (int64_t)d->win_len - lo);
		if (lo > d->win_at)
			for (unsigned c = 0; c < d->channels; c++)
				memmove(d->win[c], d->win[c] + (lo - d->win_at), keep);
	}
	d->win_at = lo;
	d->win_len = keep;
	while (d->win_at + (int64_t)d->win_len < hi) {
		int64_t at = d->win_at + (int64_t)d->win_len;
		size_t n = (size_t)(hi - at);
		if (at < 0 || (uint64_t)at >= d->bits.bytes) {
			if (at < 0 && n > (size_t)-at)
				n = (size_t)-at;
			for (unsigned c = 0; c < d->channels; c++)
				memset(d->win[c] + d->win_len, DSD_IDLE, n);
		} else {
			if ((uint64_t)at != d->bits.pos)
				bits_seek(&d->bits, (uint64_t)at);
			uint8_t *dst[DSD_MAX_CHANNELS];
			for (unsigned c = 0; c < d->channels; c++)
				dst[c] = d->win[c] + d->win_len;
			size_t want = n < d->bits.bytes - (uint64_t)at ? n : (size_t)(d->bits.bytes - (uint64_t)at);
			long got = bits_read(&d->bits, dst, want);
			if (got < 0 || (size_t)got < want) {
				d->win_len = 0;
				return got < 0 ? -1 : 0;
			}
			n = want;
		}
		d->win_len += n;
	}
	return 1;
}

/* n (<= TILE_FRAMES) outputs of one channel, whose window starts at win, into
 * every channels-th sample of out. */
static void pcm_tile(dsd_t *d, const uint8_t *win, int32_t *out, long n) {
	int32_t *sum = d->sum;
	const unsigned stride = d->stride;
	memset(sum, 0, (size_t)n * sizeof *sum);
	for (unsigned j = 0; j < d->span; j += TILE_TABLES) {
		const int32_t(*t)[256] = (const int32_t(*)[256])(d->tab + j * 256);
		const uint8_t *p = win + j;
		for (long i = 0; i < n; i++, p += stride) {
			/* Each entry's address before any is used: the sums then wait on
			 * no load, and the offsets between tables go into the loads. */
			const int32_t *e0 = t[0] + p[0], *e1 = t[0] + p[1], *e2 = t[0] + p[2], *e3 = t[0] + p[3];
			const int32_t *e4 = t[0] + p[4], *e5 = t[0] + p[5], *e6 = t[0] + p[6], *e7 = t[0] + p[7];
			sum[i] += e0[0] + e1[256] + e2[512] + e3[768] + e4[1024] + e5[1280] + e6[1536] + e7[1792];
		}
	}
	for (long i = 0; i < n; i++, out += d->channels) {
		int32_t s = (sum[i] + (1 << (Q - 24))) >> (Q - 23);
		s = s > 8388607 ? 8388607 : s < -8388608 ? -8388608 : s;
		*out = (int32_t)((uint32_t)s << 8);
	}
}

static long pcm_read(dsd_t *d, int32_t *out, long frames) {
	if (d->pos >= d->total)
		return 0;
	if (!d->tab && !pcm_design(d))
		return -1;
	if ((uint64_t)frames > d->total - d->pos)
		frames = (long)(d->total - d->pos);
	long done = 0;
	while (done < frames) {
		long k = frames - done < BLOCK_FRAMES ? frames - done : BLOCK_FRAMES;
		int64_t lo = (int64_t)(d->stride * d->pos) - d->span / 2;
		int filled = pcm_fill(d, lo, lo + (int64_t)d->stride * (k - 1) + d->span);
		if (filled < 0)
			return done ? done : -1;
		if (filled == 0) {
			/* Cut short: the file ended early (the end, from here) or a read
			 * failed (which decoder_read reports, seeing the stream's error). */
			if (!ferror(d->bits.f))
				d->total = d->pos;
			break;
		}
		for (long i = 0; i < k; i += TILE_FRAMES)
			for (unsigned c = 0; c < d->channels; c++)
				pcm_tile(d, d->win[c] + (size_t)i * d->stride, out + (done + i) * (long)d->channels + c,
						 k - i < TILE_FRAMES ? k - i : TILE_FRAMES);
		done += k;
		d->pos += (uint64_t)k;
	}
	return done;
}

/* --- DoP ------------------------------------------------------------------- */

/* DoP frame F is each channel's bytes 2F and 2F + 1, the earlier in the
 * sample's higher byte (decoder.h: dsd_out_t), with the marker byte 0. */
static long dop_read(dsd_t *d, int32_t *out, long frames) {
	if (d->pos >= d->total)
		return 0;
	if ((uint64_t)frames > d->total - d->pos)
		frames = (long)(d->total - d->pos);
	unsigned ch = d->channels;
	long done = 0;
	while (done < frames) {
		long k = frames - done < DOP_BLOCK ? frames - done : DOP_BLOCK;
		if (d->bits.pos != 2 * d->pos)
			bits_seek(&d->bits, 2 * d->pos);
		long got = bits_read(&d->bits, d->dop_buf, (size_t)k * 2);
		if (got < 0)
			return done ? done : -1;
		long n = got / 2;
		for (long i = 0; i < n; i++)
			for (unsigned c = 0; c < ch; c++) {
				const uint8_t *b = d->dop_buf[c] + 2 * i;
				out[(done + i) * (long)ch + c] = (int32_t)((uint32_t)b[0] << 16 | (uint32_t)b[1] << 8);
			}
		done += n;
		d->pos += (uint64_t)n;
		if (n < k) {
			/* Cut short, as in pcm_read: the end, unless a read failed. */
			if (!ferror(d->bits.f))
				d->total = d->pos;
			break;
		}
	}
	return done;
}

/* --- the decoder ------------------------------------------------------------ */

static long dsd_read(void *impl, int32_t *out, long frames) {
	dsd_t *d = impl;
	return d->dop ? dop_read(d, out, frames) : pcm_read(d, out, frames);
}

static bool dsd_seek(void *impl, uint64_t frame) {
	dsd_t *d = impl;
	if (frame > d->total)
		return false;
	d->pos = frame;
	/* The next read takes the filter's span before frame afresh, and from
	 * the file: the block a failed read may have left cut is dropped. */
	d->win_len = 0;
	bits_seek(&d->bits, d->bits.pos);
	return true;
}

/* The position moves to the same byte of the bitstream, in frames of the new
 * mode (a PCM frame is `stride` bytes a channel, a DoP frame 2), rounded
 * down; the length is the new mode's whole frames. */
void dec_dsd_set_output(void *impl, dsd_out_t mode, audio_format_t *fmt) {
	dsd_t *d = impl;
	uint64_t at = d->pos * (d->dop ? 2 : d->stride);
	d->dop = mode == DSD_OUT_DOP;
	unsigned per = d->dop ? 2 : d->stride;
	d->total = d->bits.bytes / per;
	d->pos = at / per < d->total ? at / per : d->total;
	d->win_len = 0;
	bits_seek(&d->bits, d->bits.pos);
	dsd_format(d, fmt);
}

const struct decoder_ops dec_dsd_ops = {dsd_open, dsd_read, dsd_seek, dsd_close, NULL};
