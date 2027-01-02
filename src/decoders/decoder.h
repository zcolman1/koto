#ifndef R1_DECODERS_DECODER_H
#define R1_DECODERS_DECODER_H

#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

#include "src/decoders/tags.h"

/* What a decoder reports about a track. bits is the source depth (16, 24 or
 * 32; 24 for DSD, which is converted to 176.4 kHz PCM unless switched to DoP:
 * decoder_set_dsd_output); total_frames is 0 when unknown. total_estimated:
 * it is close, but the sound may end a little before it or go on after (a long
 * raw AAC file's: dec_adts.c), so nothing may be cut or timed by it. dop: the frames
 * are DoP words (only ever from decoder_set_dsd_output). */
typedef struct {
	uint32_t rate;
	uint8_t channels;
	uint8_t bits;
	uint64_t total_frames;
	bool dop;
	bool total_estimated;
} audio_format_t;

/* How a DSD decoder gives its sound: converted to 176.4 kHz 24-bit PCM (the
 * default), or as DoP (DSD over PCM) words at the DSD rate / 16 (176.4 kHz for
 * DSD64, 352.8 kHz for DSD128), 24-bit. A DoP sample is the channel's next 16
 * DSD bits as two bytes, the earlier first, each MSB first (the earliest bit
 * in bit 7; a DSF's LSB-first bytes are reversed): (b0 << 16) | (b1 << 8),
 * left-justified, with the marker byte (bits 24-31) left 0 for the engine to
 * stamp (0x05 and 0xFA by turns, across the whole stream). */
typedef enum { DSD_OUT_PCM, DSD_OUT_DOP } dsd_out_t;

typedef struct decoder decoder_t;

/* True when the extension (.wav, .aif, .aiff, .aifc, .flac, .mp3, .aac, .m4a,
 * .m4b, .ogg, .oga, .opus, .dsf, .dff, any case) has a backend. */
bool decoder_supported_path(const char *path);

/* Open a file, choosing the backend with media_kind_of (src/decoders/tags.h):
 * by extension, else by sniffing the first bytes. On failure returns NULL and
 * writes a message to err (when err is non-NULL and errlen > 0): the system's
 * reason when the file cannot be opened, "unsupported file type" when it opens
 * but is of no kind we decode. An MP4 goes to the AAC or ALAC backend by its
 * sample entry; one with neither (no moov, another codec) fails with the
 * demuxer's reason. */
decoder_t *decoder_open(const char *path, audio_format_t *fmt, char *err, size_t errlen);

/* decoder_open, which is this with lost NULL, for paths of the registered
 * sources too (src/decoders/source.h): such a path opens through its source,
 * as the kind it says. On failure *lost (when lost is non-NULL) is true when it
 * failed because the source went (no network, no helper), not the track;
 * false for every other failure. */
decoder_t *decoder_open_ex(const char *path, audio_format_t *fmt, bool *lost, char *err, size_t errlen);

/* The last read that returned -1, or the last seek that failed, was the
 * track's source going (decoder_source_t.lost), not the track: false for a
 * file, and after a seek that succeeds. */
bool decoder_lost(decoder_t *d);

/* The ReplayGain tags_read_gain gives for the open file, where opening it has
 * read them already (an MP4): unknown values NAN. False, *g untouched, for
 * every other: tags_read_gain reads those. */
bool decoder_gain(const decoder_t *d, media_gain_t *g);

/* Its source is live (decoder_source_t.live): total_frames is 0, decoder_seek
 * refuses (and is not lost), there are no chapters. */
bool decoder_live(decoder_t *d);

/* Like decoder_open, but over an already open stream (for tests and callers
 * with their own FILE). `name` only selects the backend by extension. Takes
 * ownership of f: it is closed on failure and by decoder_close. Call before
 * any I/O on f, since its buffer is installed here. */
decoder_t *decoder_open_stream(FILE *f, const char *name, audio_format_t *fmt, char *err, size_t errlen);

/* Read up to `frames` interleaved, left-justified int32 frames (a 16-bit
 * sample s is s << 16). Returns the number of frames read, 0 at the end of
 * the track and -1 on a decode error. After -1 is returned once, further
 * reads return 0 until a successful seek. A live track (decoder_live) ends
 * only where its source's stream does: a backend stopping before that (the
 * next logical stream in another layout, bytes that are not the format) is
 * -1, not lost. */
long decoder_read(decoder_t *d, int32_t *out, long frames);

/* Seek to an absolute frame. Returns false (position unspecified) on failure,
 * and always for a live track (decoder_live), which stays where it is. */
bool decoder_seek(decoder_t *d, uint64_t frame);

void decoder_close(decoder_t *d);

/* Switches a DSD decoder to `mode` and writes the format it now reads in to
 * fmt (when non-NULL). It may be called at any point, before the first read
 * or mid-stream (the engine carries a DoP track on as PCM so): the position
 * stays at the same point of the sound, as a frame of the new format (rounded
 * down: a DSD128 track has twice the DoP frames of its PCM ones), and the
 * next read starts there. False, changing nothing, for any decoder that is
 * not DSD. */
bool decoder_set_dsd_output(decoder_t *d, dsd_out_t mode, audio_format_t *fmt);

/* The track's chapters: writes up to `cap` start positions (in frames of the
 * reported rate, on the trimmed timeline) and UTF-8 titles, and returns the
 * total number of chapters, which may exceed cap. 0 for formats without
 * chapters. */
size_t decoder_chapters(decoder_t *d, uint64_t *start_frames, char (*titles)[128], size_t cap);

/* Diagnostic: true once an MP3 decoder has built its seek table. False for
 * every other decoder. */
bool decoder_mp3_has_seek_table(decoder_t *d);
/* Test hook: while on, landing on a seek-table point fails (after the decoder
 * has moved), as an uncertain landing would. No-op for other decoders. */
void decoder_mp3_force_landing_failure(decoder_t *d, bool on);

#endif
