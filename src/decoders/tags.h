#ifndef R1_DECODERS_TAGS_H
#define R1_DECODERS_TAGS_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Tags and stream facts for the library index, read without decoding. */

/* MEDIA_ADTS: raw AAC in ADTS frames, a file's or a source's (decoder_source_t.kind). */
typedef enum { MEDIA_NONE, MEDIA_WAV, MEDIA_FLAC, MEDIA_MP3, MEDIA_MP4, MEDIA_AIFF, MEDIA_DSF, MEDIA_DFF, MEDIA_VORBIS,
			   MEDIA_OPUS, MEDIA_ADTS } media_kind_t;

/* The kind of a file: by its extension (.wav .aif .aiff .aifc .flac .mp3 .m4a
 * .m4b .dsf .dff .opus, any case), without opening it. A file with no
 * extension, or one not in the skip list (images, text, playlists, cue sheets,
 * our own database files...), is sniffed from its contents, in a few reads
 * near its start: 'ftyp' at offset 4 (not a picture's) or a 'moov' (MP4),
 * RIFF...WAVE, FORM...AIFF or FORM...AIFC, 'DSD ' with 'fmt ' at offset 28
 * (DSF), 'FRM8' with 'DSD ' at offset 12 (DFF), 'OggS'; and, past any ID3v2
 * tags, 'fLaC', several ADTS frames in a row, or several MPEG audio frames
 * (MP3). An Ogg (.ogg and .oga too) is told from its first packet: Vorbis,
 * Opus, or NONE for anything else. A .aac is sniffed too, as many are MP4s by
 * another name, and is ADTS when its contents do not tell. MEDIA_NONE for a
 * skipped extension, unknown content, or a file that cannot be read. */
media_kind_t media_kind_of(const char *path);

/* ReplayGain values read from a file's tags: dB gain and linear sample peak,
 * per track and per album; NAN where the file does not say. */
typedef struct {
	float track_db, track_peak, album_db, album_peak;
} media_gain_t;

static inline media_gain_t media_gain_unknown(void) {
	media_gain_t g = {NAN, NAN, NAN, NAN};
	return g;
}

/* The series sources by rank, strongest first: 0 MP4 ©mvn/©mvi, ID3 MVNM/MVIN, Vorbis SERIES/SERIES-PART; 1 MP4
 * freeform and ID3 TXXX SERIES/SERIES-PART, Vorbis MOVEMENTNAME/MOVEMENT; 2 grouping (MP4 ©grp, ID3 GRP1, Vorbis
 * GROUPING); 3 ID3 TIT1. */
#define TAGS_SERIES_RANKS 4

/* All text is UTF-8, trimmed, cut on a character boundary (src/core/utf8.h).
 * Numbers are 0 when unknown except gain (NAN); cover_length 0 means no cover. */
typedef struct {
	media_gain_t gain; /* NAN for unknown values */
	char title[256], artist[256], album_artist[256], album[256], genre[64];
	int track, disc, year;              /* 0 = unknown */
	uint64_t duration_ms;               /* trimmed, as the decoder plays it */
	uint32_t rate, kbps;                /* lossy only: (file bytes - the cover) * 8 / duration */
	uint8_t bits, channels;             /* bits 0 for lossy */
	bool title_from_name;               /* the file had no title tag: title is its name */
	char codec[8];                      /* "AAC" "ALAC" "FLAC" "MP3" "WAV" "AIFF" "VORBIS" "OPUS" "DSD" (rate: the DSD rate, bits 1) */
	uint64_t cover_offset; uint32_t cover_length; char cover_mime[16]; /* length 0: none */
	bool has_lyrics;                    /* a lyrics tag with text (as tags_read_lyrics reads); not the .lrc beside */
	struct tags_lyrics *lyrics;         /* (internal: tags_read_lyrics's capture of the text; NULL) */
	/* A book's series and its number in it, as the tag gives it ("2", "1.5", "2/5"); "" when absent. Read for every
	 * file: the strongest source with a name (tags_series_finish), its number from the same source. */
	char series[256], series_part[32];
	struct {
		char name[256], part[32];
	} series_src[TAGS_SERIES_RANKS];    /* (internal: the candidates by rank, 0 strongest) */
} media_tags_t;

/* Fill *t (cleared first; gain defaults to NAN) for the file at path,
 * without decoding: MP4 tags (AAC, or ALAC with the depth and channels of its
 * cookie), FLAC's Vorbis comments and PICTURE, MP3's and raw AAC's ID3v2
 * (2.2-2.4; ID3v1 when it has none), an AIFF's ID3 chunk and format, Ogg
 * Vorbis's comments, Opus's (with R128 gain), a DSF's ID3v2 (at its metadata
 * pointer), and a WAV's or DFF's format alone. (Raw AAC's format and length
 * are from the decoder's open, which does decode a frame, and reads the whole
 * file to count them, or 1 MB of a long one to estimate its length:
 * dec_adts.c.) An empty title falls back to the file name
 * without its extension. False on failure, with a message in err: the file
 * cannot be read, is malformed, or is not audio we know ("unsupported"). */
bool tags_read(const char *path, media_tags_t *t, char *err, size_t errlen);

/* tags_read for a caller that wants the tags alone: a raw AAC file's rate,
 * channels, length and kbps, which take long to find out, are left 0 (and a
 * file with no AAC in it is not refused). Other kinds are as tags_read's. */
bool tags_read_text(const char *path, media_tags_t *t, char *err, size_t errlen);

/* The lyrics of the file at path, as malloc'd UTF-8 of at most LRC_MAX_BYTES (src/library/lrc.h) into *text, which
 * the caller frees; false with *text NULL when there are none. First an .lrc beside the file: the path with its
 * extension replaced by .lrc, in any case (as exFAT does); UTF-16 after its byte order mark (either order), UTF-8 with
 * one skipped, or Latin-1 when it is not valid UTF-8; one that holds no text (empty, or whitespace alone) is passed
 * over. Then the file's own tag, through tags_read's walks: MP4 ©lyr, ID3v2
 * USLT (the first with text, any language, its encoding honoured; SYLT is not read), Vorbis comments' LYRICS, else
 * UNSYNCEDLYRICS. The text is trimmed and cut on a character boundary, and may be plain or synced (lrc_parse). */
bool tags_read_lyrics(const char *path, char **text);

/* An .lrc beside the file at path, as tags_read_lyrics looks for it (its extension replaced, in any case): it opens.
 * Cheap next to a tag read, but it does not say the .lrc holds text. False for a streamed track. */
bool tags_lrc_beside(const char *path);

/* A series source's name or number, n bytes of UTF-8 (the tag readers'): the first non-empty value of each rank is
 * kept, whatever the order the tags come in; a rank out of range is ignored. tags_series_finish, at the end of
 * tags_read, sets series and series_part from the strongest rank with a name (its own number, maybe none). */
void tags_series_name(media_tags_t *t, int rank, const char *s, size_t n);
void tags_series_part(media_tags_t *t, int rank, const char *s, size_t n);
void tags_series_finish(media_tags_t *t);

/* Read gain metadata without decoding audio. Unknown fields are NAN, including
 * on failure. False when the file cannot be read, its kind is unknown, or a
 * FLAC or MP4 container is malformed; an MP3, raw AAC or an AIFF's ID3 chunk
 * reads its valid leading ID3v2 tags, a DSF the ID3v2 tag at its metadata pointer
 * (its headers must parse; a tag that runs past the end of the file is a
 * failure, and tags_read then gives that file no gain either), and a DFF's
 * gain is unknown. Otherwise stream facts and audio are not needed or
 * validated. A path of the registered source (source.h) takes the source's
 * values instead (its gain; false when it knows none). */
bool tags_read_gain(const char *path, media_gain_t *g);

/* Decimal point is always '.', independent of the process locale. On an
 * invalid value, leave the output unchanged. */
bool tags_parse_rg_gain(const char *s, float *db);
bool tags_parse_rg_peak(const char *s, float *peak);

/* Apply one case-insensitive REPLAYGAIN_* key; first valid value wins. */
void tags_set_replaygain(media_gain_t *g, const char *key, const char *value);

/* The title tags_read gives a file without one: the file name without its
 * directory and extension, cut and cleaned like a tag. */
void tags_title_from_name(const char *path, char *out, size_t cap);

/* The name of ID3v1 genre i (as Winamp extended the list, 0-191), or NULL. */
const char *tags_id3v1_genre(unsigned i);

#endif
