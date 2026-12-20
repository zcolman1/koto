#ifndef R1_DECODERS_MP4_H
#define R1_DECODERS_MP4_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "src/decoders/tags.h"

/* A streaming MP4/M4A/M4B demuxer for the first audio track: AAC ('mp4a')
 * or ALAC ('alac'). A fragmented file (moov > mvex, as DASH/CMAF downloads
 * are) plays the samples of its moof boxes after any in the moov.
 *
 * mp4_open walks the boxes once, by pread where f has a file descriptor
 * (f's buffer is then untouched until the first sample), and keeps the stts as
 * runs, and a short track's chunk positions as runs of contiguous samples with
 * running totals of their sizes, which stay in the file. A long track's
 * positions stay there too: its stsz, stco or co64 are not read through at
 * open, but a window at a time as it plays. The caller keeps owning f; between
 * calls the demuxer must be the only one moving f's position, since it
 * remembers where f is to skip redundant seeks. All times are in the track's
 * media timescale (mp4_timescale) unless noted. */
typedef struct mp4 mp4_t;

/* A file with no audio track (a video): its error starts with this (the scan passes it by quietly). */
#define MP4_NO_AUDIO "no audio track"

/* NULL on failure, with a message in err (no moov, no audio track, a codec
 * other than mp4a/AAC or ALAC, a sample entry with no channels or more than 8
 * (an mp4a entry's 0 means the AudioSpecificConfig's), a sample over 65535
 * bytes ("sample too large"; in a track of over 32768 samples mp4_read_sample
 * fails there instead), malformed or truncated tables, sample data that
 * starts past the end of the file). Sample data that ends past the end of the file
 * (a truncated download) is not an error here: mp4_read_sample fails there;
 * nor is a moof cut short by the end of the file, which is left out.
 * A malformed box outside the audio track (another track, udta's tags or
 * chpl) is not an error either: what it held is simply absent. */
mp4_t *mp4_open(FILE *f, char *err, size_t errlen);
void mp4_close(mp4_t *m);

typedef enum { MP4_CODEC_NONE, MP4_CODEC_AAC, MP4_CODEC_ALAC } mp4_codec_t;

/* The open track's codec (AAC or ALAC). */
mp4_codec_t mp4_codec(const mp4_t *m);

/* The AudioSpecificConfig (the esds DecoderSpecificInfo), for
 * aacDecoder_ConfigRaw; *len 0 for ALAC. Valid until mp4_close. */
const uint8_t *mp4_asc(const mp4_t *m, size_t *len);
/* ALAC's magic cookie: the 'alac' box's ALACSpecificConfig (24 bytes, and
 * whatever follows it), for alac_dec_create; *len 0 for AAC. Valid until
 * mp4_close. */
const uint8_t *mp4_alac_cookie(const mp4_t *m, size_t *len);
uint32_t mp4_timescale(const mp4_t *m);
/* The sample entry's channel count (for AAC, the ASC's channel configuration
 * when the entry says 0). */
uint32_t mp4_channels(const mp4_t *m);

uint32_t mp4_sample_count(const mp4_t *m);
/* Duration of sample i; 0 when i is out of range. */
uint32_t mp4_sample_duration(const mp4_t *m, uint32_t i);
/* Start time of sample i; the track's total duration when i >= count. */
uint64_t mp4_sample_time(const mp4_t *m, uint32_t i);
/* The sample playing at time t (the last one starting at or before t);
 * mp4_sample_count when t is at or past the end of the track. */
uint32_t mp4_sample_at_time(const mp4_t *m, uint64_t t);
/* At least the largest sample in the track, for sizing a read buffer: a
 * track of over 32768 samples gives 65535, the most there can be. */
size_t mp4_max_sample_size(const mp4_t *m);

/* Read sample i into buf. False when i is out of range, the sample is larger
 * than cap (then *len is its size), or it cannot be read in full (I/O error,
 * truncated file). After an I/O error f's error flag is left set, so that the
 * caller can tell it from the end of a truncated file. No allocation. */
bool mp4_read_sample(mp4_t *m, uint32_t i, uint8_t *buf, size_t cap, size_t *len);

/* Gapless trim, in media timescale units: drop `priming` frames from the start
 * of the decoded track, then play `valid` frames (0: unknown, play to the
 * end). From the edit list, else iTunSMPB, else {0, 0}. */
typedef struct {
	uint64_t priming;
	uint64_t valid;
} mp4_trim_t;
mp4_trim_t mp4_trim(const mp4_t *m);

/* Chapters from the Nero chpl box when it agrees in count with the QuickTime
 * chapter track (tref/chap), else from the track, else from chpl alone.
 * start_ms is on the presentation timeline (0 = the first frame after the
 * priming). Titles are UTF-8, NUL-terminated, cut at a character boundary.
 * *out is valid until mp4_close; returns the count (0: none). */
typedef struct {
	uint64_t start_ms;
	char title[128];
} mp4_chapter_t;
size_t mp4_chapters(const mp4_t *m, const mp4_chapter_t **out);

/* The chapters as decoder_chapters gives them: up to cap start positions in
 * frames of `rate` (rounded) and titles (NUL-terminated); either array may
 * be NULL. Returns the total count, which may exceed cap. */
size_t mp4_chapters_frames(const mp4_t *m, uint32_t rate, uint64_t *start_frames, char (*titles)[128], size_t cap);

/* Tags and stream facts without mp4_open's cost: walks the moov for mdhd, the
 * sample description (channels), edts/elst, mvhd and udta/meta/ilst, and
 * loads no sample table but a fragmented file's with no mvex > mehd or more
 * tracks than the audio (its mdhd counts only the moov's own samples, if
 * any; a mehd may leave out the priming, so its duration can fall that much
 * short). Fills the MP4 fields of *t (the caller zeroes
 * it): text tags as UTF-8 (src/core/utf8.h), track and disc numbers, the
 * year (the first 4 digits of the date), the genre (a text ©gen, else an
 * ID3v1 gnre), the first covr image's position, the rate (the mdhd
 * timescale), and the duration as the decoder plays it (the edit list's
 * segment, else iTunSMPB's valid samples, else the mdhd's, or a fragmented
 * file's mehd or sample table's); codec "AAC" with bits 0 and the sample entry's
 * channels, or codec "ALAC" with the cookie's bitDepth and numChannels. kbps
 * is left to the caller. False with a message in err when the file has no
 * AAC or ALAC audio track or its moov (or a fragmented file's moofs) is
 * malformed; a malformed tag only loses what it held. */
bool mp4_read_tags(FILE *f, media_tags_t *t, char *err, size_t errlen);

/* Read only moov/udta tag boxes; no track descriptions, duration or sample
 * tables are needed. Unknown values are NAN, including on failure. */
bool mp4_read_gain(FILE *f, media_gain_t *gain);

/* The gain mp4_read_gain gives for the open file (unknown values NAN), read
 * with the rest at open. */
media_gain_t mp4_gain(const mp4_t *m);

/* The most memory the demuxer has held at once (its tables, chapters and
 * temporaries during mp4_open), in bytes. */
size_t mp4_bytes_allocated(const mp4_t *m);

#endif
