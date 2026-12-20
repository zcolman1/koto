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

static size_t flac_read_cb(void *ud, void *buf, size_t n) {
	return fread(buf, 1, n, (FILE *)ud);
}

/* A seek past the end of the file fails: dr_flac then gives up on a damaged
 * seek table at once (and falls back to its search), instead of stepping
 * 2 GiB at a time towards an offset near 2^63. */
static drflac_bool32 flac_seek_cb(void *ud, int offset, drflac_seek_origin origin) {
	FILE *f = ud;
	struct stat st;
	off_t base = origin == DRFLAC_SEEK_SET ? 0 : origin == DRFLAC_SEEK_CUR ? ftello(f) : -1;
	if (base >= 0 && fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && base + (off_t)offset > st.st_size)
		return DRFLAC_FALSE;
	int whence = origin == DRFLAC_SEEK_SET ? SEEK_SET : origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END;
	return fseeko(f, offset, whence) == 0;
}

static drflac_bool32 flac_tell_cb(void *ud, drflac_int64 *cursor) {
	off_t p = ftello((FILE *)ud);
	if (p < 0)
		return DRFLAC_FALSE;
	*cursor = p;
	return DRFLAC_TRUE;
}

static void *flac_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	drflac *fl = drflac_open(flac_read_cb, flac_seek_cb, flac_tell_cb, f, &flac_alloc);
	if (!fl) {
		decoder_set_err(err, errlen, "not a valid FLAC file");
		return NULL;
	}
	if (fl->channels < 1 || fl->channels > 8 || fl->bitsPerSample < 4) {
		decoder_set_err(err, errlen, "unsupported FLAC format");
		drflac_close(fl);
		return NULL;
	}
	fmt->rate = fl->sampleRate;
	fmt->channels = fl->channels;
	fmt->bits = fl->bitsPerSample <= 16 ? 16 : fl->bitsPerSample <= 24 ? 24 : 32;
	fmt->total_frames = fl->totalPCMFrameCount;
	return fl;
}

/* dr_flac reports no error status: a damaged or truncated stream just yields
 * fewer frames and then 0, which the engine treats as the end of the track. */
static long flac_read(void *impl, int32_t *out, long frames) {
	return (long)drflac_read_pcm_frames_s32(impl, (drflac_uint64)frames, out);
}

static bool flac_seek(void *impl, uint64_t frame) {
	drflac *fl = impl;
	if (fl->totalPCMFrameCount && frame > fl->totalPCMFrameCount)
		return false;
	return drflac_seek_to_pcm_frame(fl, frame) != DRFLAC_FALSE;
}

static void flac_close(void *impl) {
	drflac_close(impl);
}

const struct decoder_ops dec_flac_ops = {flac_open, flac_read, flac_seek, flac_close, NULL};
