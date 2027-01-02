#include "src/decoders/decoder.h"
#include "src/decoders/decoder_priv.h"
#include "src/decoders/mp4.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Each seek out of the buffer fills it from the boundary below: 64 KiB takes the card about 3 ms, where 256 KiB took
 * 12, at every probe of a seek. Reading on in order, the kernel's read-ahead sets the pace, not this. */
#define FILE_BUF_BYTES (64 * 1024)

struct decoder {
	const struct decoder_ops *ops;
	void *impl;
	FILE *file;
	char *filebuf;
	bool failed;      /* a read error was already reported */
	bool pending_err; /* a stream error follows the frames just returned */
	const decoder_source_t *src; /* the track's source, NULL for a file */
	bool src_failed;  /* the last read gave -1, or the last seek failed */
	bool has_gain;    /* gain: read at open (an MP4 file) */
	media_gain_t gain;
};

/* The registered sources (decoder_add_source). */
#define SOURCES_MAX 4
static const decoder_source_t *sources[SOURCES_MAX];
static size_t nsources;

void decoder_add_source(const decoder_source_t *s) {
	if (!s)
		nsources = 0;
	else if (nsources < SOURCES_MAX)
		sources[nsources++] = s;
}

const decoder_source_t *decoder_source_for(const char *path) {
	for (size_t i = 0; path && i < nsources; i++)
		if (strncmp(path, sources[i]->prefix, strlen(sources[i]->prefix)) == 0)
			return sources[i];
	return NULL;
}

bool decoder_source_path(const char *path) {
	return decoder_source_for(path) != NULL;
}

void decoder_set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen) {
		strncpy(err, msg, errlen - 1);
		err[errlen - 1] = '\0';
	}
}

/* An MP4 holds AAC or ALAC: open_with opens it, once its buffer is
 * installed, and hands it to the backend for its codec. */
static const struct decoder_ops mp4_by_codec;

static const struct decoder_ops *ops_for_path(const char *path) {
	const char *dot = strrchr(path, '.');
	const char *slash = strrchr(path, '/');
	if (!dot || (slash && dot < slash))
		return NULL;
	if (strcasecmp(dot, ".wav") == 0)
		return &dec_wav_ops;
	if (strcasecmp(dot, ".aif") == 0 || strcasecmp(dot, ".aiff") == 0 || strcasecmp(dot, ".aifc") == 0)
		return &dec_aiff_ops;
	if (strcasecmp(dot, ".flac") == 0)
		return &dec_flac_ops;
	if (strcasecmp(dot, ".mp3") == 0)
		return &dec_mp3_ops;
	/* By the name, a .aac holds raw AAC, not an MP4; decoder_open sniffs it. */
	if (strcasecmp(dot, ".aac") == 0)
		return &dec_adts_ops;
	if (strcasecmp(dot, ".m4a") == 0 || strcasecmp(dot, ".m4b") == 0)
		return &mp4_by_codec;
	if (strcasecmp(dot, ".dsf") == 0 || strcasecmp(dot, ".dff") == 0)
		return &dec_dsd_ops;
	/* By the name, an .ogg holds Vorbis; decoder_open sniffs it instead. */
	if (strcasecmp(dot, ".ogg") == 0 || strcasecmp(dot, ".oga") == 0)
		return &dec_vorbis_ops;
	if (strcasecmp(dot, ".opus") == 0)
		return &dec_opus_ops;
	return NULL;
}

static const struct decoder_ops *ops_for_kind(media_kind_t kind) {
	switch (kind) {
	case MEDIA_WAV: return &dec_wav_ops;
	case MEDIA_FLAC: return &dec_flac_ops;
	case MEDIA_MP3: return &dec_mp3_ops;
	case MEDIA_MP4: return &mp4_by_codec;
	case MEDIA_AIFF: return &dec_aiff_ops;
	case MEDIA_DSF:
	case MEDIA_DFF: return &dec_dsd_ops;
	case MEDIA_VORBIS: return &dec_vorbis_ops;
	case MEDIA_OPUS: return &dec_opus_ops;
	case MEDIA_ADTS: return &dec_adts_ops;
	default: return NULL;
	}
}

bool decoder_supported_path(const char *path) {
	return path && ops_for_path(path) != NULL;
}

/* Closes the stream of an open that failed; for a source's, *lost (when
 * lost is non-NULL) says whether its failure was the source going. */
static void close_failed(FILE *f, const decoder_source_t *src, bool *lost) {
	if (src && lost) *lost = src->lost(f);
	fclose(f);
}

/* src: the source f comes from, NULL for a file. Its kind gives the backend
 * (ops, NULL here), once f has its buffer. */
static decoder_t *open_with(FILE *f, const struct decoder_ops *ops, const decoder_source_t *src, bool *lost,
							audio_format_t *fmt, char *err, size_t errlen) {
	if (!ops && !src) {
		decoder_set_err(err, errlen, "unsupported file type");
		close_failed(f, src, lost);
		return NULL;
	}
	decoder_t *d = calloc(1, sizeof *d);
	if (!d) {
		decoder_set_err(err, errlen, "out of memory");
		close_failed(f, src, lost);
		return NULL;
	}
	d->ops = ops;
	d->file = f;
	d->src = src;
	size_t buf = src && src->buf_bytes ? src->buf_bytes : FILE_BUF_BYTES;
	d->filebuf = malloc(buf);
	if (!d->filebuf) {
		decoder_set_err(err, errlen, "out of memory");
		goto fail;
	}
	setvbuf(d->file, d->filebuf, _IOFBF, buf);

	if (src) {
		d->ops = ops = ops_for_kind(src->kind ? src->kind(d->file) : MEDIA_VORBIS);
		if (!ops) {
			decoder_set_err(err, errlen, "unsupported file type");
			goto fail;
		}
	}
	audio_format_t af = {0};
	if (ops == &mp4_by_codec) {
		mp4_t *m = mp4_open(d->file, err, errlen);
		if (!m)
			goto fail;
		d->has_gain = !src;
		d->gain = mp4_gain(m);
		const bool alac = mp4_codec(m) == MP4_CODEC_ALAC;
		d->ops = alac ? &dec_alac_ops : &dec_aac_ops;
		d->impl = alac ? dec_alac_open_mp4(m, &af, err, errlen) : dec_aac_open_mp4(m, &af, err, errlen);
	} else {
		d->impl = ops->open(d->file, &af, src && src->live, err, errlen);
	}
	if (!d->impl) {
		if (err && errlen && !err[0])
			decoder_set_err(err, errlen, "cannot decode file");
		goto fail;
	}
	if (fmt)
		*fmt = af;
	return d;

fail:
	close_failed(d->file, src, lost);
	free(d->filebuf);
	free(d);
	return NULL;
}

decoder_t *decoder_open_stream(FILE *f, const char *name, audio_format_t *fmt, char *err, size_t errlen) {
	decoder_set_err(err, errlen, "");
	return open_with(f, name ? ops_for_path(name) : NULL, NULL, NULL, fmt, err, errlen);
}

decoder_t *decoder_open(const char *path, audio_format_t *fmt, char *err, size_t errlen) {
	return decoder_open_ex(path, fmt, NULL, err, errlen);
}

decoder_t *decoder_open_ex(const char *path, audio_format_t *fmt, bool *lost, char *err, size_t errlen) {
	decoder_set_err(err, errlen, "");
	if (lost) *lost = false;
	const decoder_source_t *src = decoder_source_for(path);
	if (src) {
		/* A bare stream: no extension to go by, and its kind is the source's word. */
		bool gone = false;
		FILE *f = src->open(path, &gone, err, errlen);
		if (!f) {
			if (lost) *lost = gone;
			if (err && errlen && !err[0]) decoder_set_err(err, errlen, "cannot open the stream");
			return NULL;
		}
		return open_with(f, NULL, src, lost, fmt, err, errlen);
	}
	if (!path) {
		decoder_set_err(err, errlen, "unsupported file type");
		return NULL;
	}
	/* By the extension, else (no extension, or one we do not skip) by the
	 * first bytes. A file that cannot be opened reports why, whatever its
	 * name; only one that opens and is of no kind we know is unsupported. */
	const struct decoder_ops *ops = ops_for_kind(media_kind_of(path));
	FILE *f = fopen(path, "rb");
	if (!f) {
		decoder_set_err(err, errlen, strerror(errno));
		return NULL;
	}
	return open_with(f, ops, NULL, NULL, fmt, err, errlen);
}

long decoder_read(decoder_t *d, int32_t *out, long frames) {
	if (!d || frames <= 0 || d->failed)
		return 0;
	if (d->pending_err) {
		d->pending_err = false;
		d->failed = true;
		d->src_failed = true;
		return -1;
	}
	long n = d->ops->read(d->impl, out, frames);
	/* The backends treat a short read as the end of the track. A short read
	 * with the stream's error flag set is an I/O error instead: report it
	 * (after any frames that did arrive) and then behave as ended. A live
	 * track ends only where its source does: a short read before that (a
	 * next song in another layout, bytes that are not the format) is the
	 * decoder failing, reported the same way. */
	if (n >= 0 && n < frames && (ferror(d->file) || (decoder_live(d) && !feof(d->file)))) {
		if (n > 0) {
			d->pending_err = true;
			return n;
		}
		n = -1;
	}
	if (n < 0) {
		d->failed = true;
		d->src_failed = true;
		return -1;
	}
	return n;
}

bool decoder_seek(decoder_t *d, uint64_t frame) {
	if (!d || decoder_live(d))
		return false;
	clearerr(d->file);
	if (!d->ops->seek(d->impl, frame)) {
		d->src_failed = true;
		return false;
	}
	d->failed = false;
	d->pending_err = false;
	d->src_failed = false;
	return true;
}

bool decoder_gain(const decoder_t *d, media_gain_t *g) {
	if (!d || !d->has_gain)
		return false;
	*g = d->gain;
	return true;
}

bool decoder_live(decoder_t *d) {
	return d && d->src && d->src->live;
}

bool decoder_lost(decoder_t *d) {
	return d && d->src && d->src_failed && d->src->lost(d->file);
}

void decoder_close(decoder_t *d) {
	if (!d)
		return;
	d->ops->close(d->impl);
	fclose(d->file);
	free(d->filebuf);
	free(d);
}

bool decoder_set_dsd_output(decoder_t *d, dsd_out_t mode, audio_format_t *fmt) {
	if (!d || d->ops != &dec_dsd_ops)
		return false;
	audio_format_t af;
	dec_dsd_set_output(d->impl, mode, &af);
	if (fmt)
		*fmt = af;
	return true;
}

size_t decoder_chapters(decoder_t *d, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	if (!d || !d->ops->chapters || decoder_live(d))
		return 0;
	return d->ops->chapters(d->impl, start_frames, titles, cap);
}

bool decoder_mp3_has_seek_table(decoder_t *d) {
	return d && d->ops == &dec_mp3_ops && dec_mp3_has_table(d->impl);
}

void decoder_mp3_force_landing_failure(decoder_t *d, bool on) {
	if (d && d->ops == &dec_mp3_ops)
		dec_mp3_force_landing_failure(d->impl, on);
}
