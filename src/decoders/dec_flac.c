#include "src/decoders/decoder_priv.h"

#include "dr_flac.h"

#include <stdlib.h>
#include <sys/stat.h>

/* dr_flac's memory: one block over this is refused, and the open fails. A real
 * file's largest is the decoder itself, 2 MB with 65535-frame blocks of 8
 * channels; a SEEKTABLE as long as the format allows (16 MB) would take 21. */
#define FLAC_ALLOC_MAX (4u << 20)

static void *cap_malloc(size_t n, void *ud) {
	(void)ud;
	return n <= FLAC_ALLOC_MAX ? malloc(n) : NULL;
}

static void *cap_realloc(void *p, size_t n, void *ud) {
	(void)ud;
	return n <= FLAC_ALLOC_MAX ? realloc(p, n) : NULL;
}

static void cap_free(void *p, void *ud) {
	(void)ud;
	free(p);
}

static const drflac_allocation_callbacks flac_alloc = {NULL, cap_malloc, cap_realloc, cap_free};

const void *dec_flac_alloc(void) {
	return &flac_alloc;
}

/* base: where the stream starts, after any ID3v2 tags. dr_flac would skip them
 * itself, but then counts its places in the file as if they were not there and
 * fails, so it is shown a file without them. */
typedef struct {
	FILE *f;
	off_t base;
	drflac *fl;
} flac_t;

static size_t flac_read_cb(void *ud, void *buf, size_t n) {
	return fread(buf, 1, n, ((flac_t *)ud)->f);
}

/* A seek past the end of the file fails: dr_flac then gives up on a damaged
 * seek table at once (and falls back to its search), instead of stepping
 * 2 GiB at a time towards an offset near 2^63. */
static drflac_bool32 flac_seek_cb(void *ud, int offset, drflac_seek_origin origin) {
	const flac_t *c = ud;
	FILE *f = c->f;
	struct stat st;
	off_t base = origin == DRFLAC_SEEK_SET ? c->base : origin == DRFLAC_SEEK_CUR ? ftello(f) : -1;
	if (base >= 0 && fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && base + (off_t)offset > st.st_size)
		return DRFLAC_FALSE;
	int whence = origin == DRFLAC_SEEK_SET ? SEEK_SET : origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END;
	return fseeko(f, origin == DRFLAC_SEEK_SET ? c->base + offset : offset, whence) == 0;
}

static drflac_bool32 flac_tell_cb(void *ud, drflac_int64 *cursor) {
	const flac_t *c = ud;
	off_t p = ftello(c->f);
	if (p < c->base)
		return DRFLAC_FALSE;
	*cursor = p - c->base;
	return DRFLAC_TRUE;
}

static void *flac_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	flac_t *c = calloc(1, sizeof *c);
	if (!c) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	c->f = f;
	/* (a source's stream, which has no descriptor, is not moved for it) */
	uint64_t start = fileno(f) >= 0 ? tags_flac_start(f) : 0;
	if (start != UINT64_MAX)
		c->base = (off_t)start;
	drflac *fl = NULL;
	if (!c->base || fseeko(f, c->base, SEEK_SET) == 0)
		fl = c->fl = drflac_open(flac_read_cb, flac_seek_cb, flac_tell_cb, c, &flac_alloc);
	if (!fl) {
		decoder_set_err(err, errlen, "not a valid FLAC file");
		free(c);
		return NULL;
	}
	if (fl->channels < 1 || fl->channels > 8 || fl->bitsPerSample < 4) {
		decoder_set_err(err, errlen, "unsupported FLAC format");
		drflac_close(fl);
		free(c);
		return NULL;
	}
	fmt->rate = fl->sampleRate;
	fmt->channels = fl->channels;
	fmt->bits = fl->bitsPerSample <= 16 ? 16 : fl->bitsPerSample <= 24 ? 24 : 32;
	fmt->total_frames = fl->totalPCMFrameCount;
	return c;
}

/* dr_flac reports no error status: a damaged or truncated stream just yields
 * fewer frames and then 0, which the engine treats as the end of the track. */
static long flac_read(void *impl, int32_t *out, long frames) {
	return (long)drflac_read_pcm_frames_s32(((flac_t *)impl)->fl, (drflac_uint64)frames, out);
}

static bool flac_seek(void *impl, uint64_t frame) {
	drflac *fl = ((flac_t *)impl)->fl;
	if (fl->totalPCMFrameCount && frame > fl->totalPCMFrameCount)
		return false;
	return drflac_seek_to_pcm_frame(fl, frame) != DRFLAC_FALSE;
}

static void flac_close(void *impl) {
	drflac_close(((flac_t *)impl)->fl);
	free(impl);
}

const struct decoder_ops dec_flac_ops = {flac_open, flac_read, flac_seek, flac_close, NULL};
