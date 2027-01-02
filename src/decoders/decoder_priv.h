#ifndef R1_DECODERS_DECODER_PRIV_H
#define R1_DECODERS_DECODER_PRIV_H

#include "src/decoders/decoder.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"

#include <stdio.h>

/* One backend. open() gets a FILE* that already has its 64 KiB buffer (a
 * source's: its buf_bytes); it keeps the FILE* for reading but never closes
 * it (decoder.c does). On failure it returns NULL and fills err. live: the
 * track is a live source's: f is never to be moved, and neither seek nor
 * chapters will be called (decoder.c); only the backends a live source can
 * give (MP3, Vorbis, Opus, ADTS) look at it. read() follows decoder_read's
 * contract and chapters() decoder_chapters'; chapters may be NULL (no
 * chapters). */
struct decoder_ops {
	void *(*open)(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen);
	long (*read)(void *impl, int32_t *out, long frames);
	bool (*seek)(void *impl, uint64_t frame);
	void (*close)(void *impl);
	size_t (*chapters)(void *impl, uint64_t *start_frames, char (*titles)[128], size_t cap);
};

extern const struct decoder_ops dec_wav_ops;
extern const struct decoder_ops dec_aiff_ops;
extern const struct decoder_ops dec_flac_ops;
extern const struct decoder_ops dec_mp3_ops;
extern const struct decoder_ops dec_aac_ops;
extern const struct decoder_ops dec_dsd_ops; /* DSF and DFF */
extern const struct decoder_ops dec_vorbis_ops;
extern const struct decoder_ops dec_alac_ops;
extern const struct decoder_ops dec_opus_ops;
extern const struct decoder_ops dec_adts_ops; /* raw AAC: files, and live sources */

/* dec_aac_ops' and dec_alac_ops' open for an MP4 already open (decoder.c opens it, to choose between them): m is
 * theirs from here on, closed on failure too. */
struct mp4;
void *dec_aac_open_mp4(struct mp4 *m, audio_format_t *fmt, char *err, size_t errlen);
void *dec_alac_open_mp4(struct mp4 *m, audio_format_t *fmt, char *err, size_t errlen);

/* dr_impl.c, for dec_mp3.c: up to cap (even) seek points (a drmp3_seek_point[cap]) spread over all of mp3's (a drmp3)
 * stream, found in one pass; leaves mp3 at its start. Returns how many, 0 for too short a stream or a failed seek. A
 * read error ends the pass as the end of the file does: check the stream. */
uint32_t dec_mp3_scan_points(void *mp3, void *points, uint32_t cap);

bool dec_mp3_has_table(void *impl);
void dec_mp3_force_landing_failure(void *impl, bool on);
/* dec_dsd.c's decoder_set_dsd_output (impl is dec_dsd_ops'). */
void dec_dsd_set_output(void *impl, dsd_out_t mode, audio_format_t *fmt);

/* The CHAP frames of the ID3v2 tags at the start of the MP3 f, as decoder_chapters gives them (rate: the decoder's
 * output rate; moves the file position). Returns how many there are. */
size_t tags_id3_chapters(FILE *f, uint32_t rate, uint64_t *start_frames, char (*titles)[128], size_t cap);

/* Where a native FLAC stream ("fLaC") starts: at 0, or after ID3v2 tags;
 * UINT64_MAX when it does not (FLAC in Ogg, or not FLAC). f is left at 0. */
uint64_t tags_flac_start(FILE *f);

/* Where the ID3v2 tags at the start of f end: 0 with none, past the end of
 * the file when one claims to. Moves the file position. */
uint64_t tags_id3v2_end(FILE *f);

void decoder_set_err(char *err, size_t errlen, const char *msg);

/* dec_flac.c's dr_flac allocation callbacks (a const drflac_allocation_callbacks *), for the tag reader's opens too:
 * a block over a few MB, which no real file needs, is refused. */
const void *dec_flac_alloc(void);

/* Lyrics tags, for the walks of tags.c and mp4.c (tags_read): each offers a lyrics tag's text, which sets
 * has_lyrics when it holds any, and inside tags_read_lyrics is kept when it outranks what is already held. Ranks:
 * 2 a lyrics tag proper (MP4 ©lyr, ID3 USLT, Vorbis LYRICS), 1 Vorbis UNSYNCEDLYRICS; the first of a rank wins. */
typedef enum {
	LYRICS_UTF8,
	LYRICS_LATIN1, /* or UTF-8 when it is well-formed, as tags.c reads ID3's encoding 0 */
	LYRICS_UTF16,  /* by its byte order mark, big-endian without one */
	LYRICS_UTF16BE,
	LYRICS_UTF16LE,
} lyrics_enc_t;

/* How many raw bytes of a tag of this rank to read (its value and any header ahead of the text): 0 when it cannot
 * be kept; enough for LRC_MAX_BYTES of text when tags_read_lyrics takes it; else a little, to tell whether it holds
 * text. */
size_t tags_lyrics_want(const media_tags_t *t, int rank);

/* Offer n raw bytes of a tag's text (cut: the value goes on past them, so that a sequence cut short at the end is
 * no sign of Latin-1). */
void tags_lyrics_text(media_tags_t *t, int rank, const uint8_t *p, size_t n, lyrics_enc_t enc, bool cut);

/* The registered source whose prefix path has, or NULL (tags.c's gain). */
const decoder_source_t *decoder_source_for(const char *path);

/* A DSF or DFF file's stream facts, from its headers (dec_dsd.c). */
typedef struct {
	bool dff;           /* else DSF */
	bool lsb_first;     /* DSF's 1 bit per sample: the earliest bit in bit 0 */
	uint8_t channels;   /* 1 or 2 */
	uint32_t rate;      /* DSD Hz: 2822400 (DSD64) or 5644800 (DSD128) */
	uint64_t samples;   /* a channel's, as declared, cut to what the file holds */
	uint64_t data_off;  /* the sound's first byte */
	uint64_t meta_off;  /* DSF: the ID3v2 tag's offset (the metadata pointer), 0 for none */
} dsd_info_t;

/* Parse the headers of a DSF or DFF file of file_size bytes (by its first 4
 * bytes: 'FRM8' is DFF); moves the file position. False with a message in
 * err: not a DSD file, a rate other than DSD64 or DSD128 ("unsupported DSD
 * rate"), more than 2 channels, or DST compression ("unsupported:
 * DST-compressed DFF"). */
bool dsd_probe(FILE *f, uint64_t file_size, dsd_info_t *in, char *err, size_t errlen);

/* An MPEG audio frame header (MPEG 1, 2 and 2.5, layers I-III). */
typedef struct {
	int layer;        /* 1, 2 or 3 */
	bool mpeg1;       /* else MPEG 2 or 2.5 */
	bool crc;         /* a 16-bit CRC follows the header */
	uint8_t channels; /* 1 or 2 */
	uint32_t rate;    /* Hz */
	uint32_t kbps;
	int samples;      /* PCM frames per MPEG frame */
	int bytes;        /* the frame's length, header included */
} mpeg_frame_t;

/* Parse the 4-byte header at h: the 11-bit sync, a version and layer that are
 * not reserved, a bitrate index that is neither free format nor bad, and a
 * sample rate index that is not reserved. False (fr untouched) otherwise. */
bool mpeg_frame_parse(const uint8_t *h, mpeg_frame_t *fr);

/* An ADTS frame header (raw AAC). */
typedef struct {
	bool mpeg2;             /* else MPEG-4 */
	uint8_t profile;        /* the audio object type - 1: 1 is AAC-LC */
	uint8_t channel_config; /* 0: the data says */
	uint32_t rate;          /* Hz, the core's: HE-AAC decodes to twice this, and says so only in its data */
	uint32_t bytes;         /* the frame's length, header included */
	uint32_t blocks;        /* raw data blocks in it, 1 to 4: each decodes to one frame of PCM */
} adts_frame_t;

/* Parse the 7-byte header at h: the 12-bit sync, layer 0, a sample rate index
 * that is not reserved, and a length that holds more than the header. False
 * (fr untouched) otherwise. */
bool adts_frame_parse(const uint8_t *h, adts_frame_t *fr);

/* The fields that hold for a whole stream are the same in both. */
bool adts_same_stream(const adts_frame_t *a, const adts_frame_t *b);

#endif
