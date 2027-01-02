#include "src/decoders/tags.h"
#include "src/core/utf8.h"
#include "src/decoders/decoder.h"
#include "src/decoders/decoder_priv.h"
#include "src/decoders/mp4.h"
#include "src/decoders/ogg.h"
#include "src/library/lrc.h"

#include "dr_flac.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>

/* Extensions that are never audio: not even opened to sniff. Folders of music
 * are full of these (covers, rips' logs and cue sheets, playlists), and the
 * library's own database files sit beside them. */
static const char *const SKIP_EXT[] = {
	"jpg", "jpeg", "png", "gif", "bmp", "webp", "txt", "nfo", "log", "cue", "m3u", "m3u8",
	"pdf", "db", "db-wal", "db-shm", "ini", "lrc", "sfv", "md5", "accurip",
};

/* The extension of path's last component (after its last dot), or NULL. A
 * dot that starts the name (".flac") does not begin an extension. */
static const char *extension(const char *path) {
	const char *slash = strrchr(path, '/');
	const char *name = slash ? slash + 1 : path;
	const char *dot = strrchr(name, '.');
	return dot && dot != name ? dot + 1 : NULL;
}

static uint32_t be32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* A 28-bit ID3 "syncsafe" integer: 7 bits in each of 4 bytes. */
static uint32_t syncsafe(const uint8_t *p) {
	return (uint32_t)(p[0] & 0x7f) << 21 | (uint32_t)(p[1] & 0x7f) << 14 | (uint32_t)(p[2] & 0x7f) << 7 | (p[3] & 0x7f);
}

/* n bytes at file offset off; the number read. */
static size_t read_at(FILE *f, uint64_t off, void *buf, size_t n) {
	if (fseeko(f, (off_t)off, SEEK_SET) != 0)
		return 0;
	return fread(buf, 1, n, f);
}

/* The codec of an Ogg file, from its first packet: the page header (27 bytes
 * and the segment table) and then "\x01vorbis" or "OpusHead". */
static media_kind_t ogg_kind(FILE *f) {
	uint8_t b[27 + 255 + 8];
	size_t n = read_at(f, 0, b, sizeof b);
	if (n < 27 || memcmp(b, "OggS", 4) != 0 || b[4] != 0)
		return MEDIA_NONE;
	size_t at = 27 + (size_t)b[26];
	if (at + 8 <= n && memcmp(b + at, "OpusHead", 8) == 0)
		return MEDIA_OPUS;
	if (at + 7 <= n && memcmp(b + at, "\x01vorbis", 7) == 0)
		return MEDIA_VORBIS;
	return MEDIA_NONE;
}

/* The most ID3v2 tags skipped at the start of a file (rarely more than one). */
#define ID3_LEADING_MAX 4

uint64_t tags_id3v2_end(FILE *f) {
	uint64_t pos = 0;
	uint8_t h[10];
	for (int k = 0; k < ID3_LEADING_MAX && read_at(f, pos, h, 10) == 10 && memcmp(h, "ID3", 3) == 0; k++)
		pos += 10 + (uint64_t)syncsafe(h + 6) + (h[5] & 0x10 ? 10 : 0);
	return pos;
}

/* A sniffed file's stdio buffer: glibc's is a whole cluster of the card, which
 * is filled at every seek out of it. */
#define SNIFF_IOBUF 4096
/* MPEG audio: how many frames in a row prove it, how far past the tags the
 * first may start, and how many places are tried for it. */
#define SNIFF_FRAMES 3
#define SNIFF_MPEG_MAX (32 * 1024)
#define SNIFF_TRIES 32

/* SNIFF_FRAMES frames of one stream follow each other from at, or at least two
 * that end where the file (or its ID3v1 tag) does. One header alone proves
 * nothing: UTF-16 text starts with the bytes of one. */
static bool mpeg_run(FILE *f, uint64_t at, uint64_t size) {
	mpeg_frame_t first = {0}, fr;
	for (int k = 0; k < SNIFF_FRAMES; k++) {
		uint8_t h[4];
		if (at == size)
			return k >= 2;
		if (read_at(f, at, h, 4) != 4)
			return false;
		if (memcmp(h, "TAG", 3) == 0 && size - at == 128)
			return k >= 2;
		if (!mpeg_frame_parse(h, &fr))
			return false;
		if (k == 0)
			first = fr;
		else if (fr.layer != first.layer || fr.mpeg1 != first.mpeg1 || fr.rate != first.rate)
			return false;
		at += (uint64_t)fr.bytes;
	}
	return true;
}

/* MPEG audio starts at pos or, past some padding, soon after. The padding is
 * zeros, or anything when an ID3v2 tag came before it (tagged): without one, an
 * MP3 further in is part of something else (a zip that holds it, a video). */
static bool mpeg_sniff(FILE *f, uint64_t pos, uint64_t size, bool tagged) {
	uint8_t b[SNIFF_IOBUF];
	int tries = 0;
	for (uint64_t o = pos; o + 4 <= size && o - pos < SNIFF_MPEG_MAX;) {
		size_t n = read_at(f, o, b, sizeof b);
		if (n < 4)
			return false;
		for (size_t i = 0; i + 4 <= n; i++) {
			mpeg_frame_t fr;
			if (b[i] == 0xff && mpeg_frame_parse(b + i, &fr)) {
				if (mpeg_run(f, o + i, size))
					return true;
				if (++tries == SNIFF_TRIES)
					return false;
			}
			if (b[i] && !tagged)
				return false;
		}
		o += n - 3; /* a header may straddle the windows */
	}
	return false;
}

/* SNIFF_FRAMES ADTS frames (raw AAC) of one stream follow each other from pos,
 * or at least two that end where the file (or its ID3v1 tag) does. Nothing may
 * come before them but ID3v2 tags: a file cut from a stream part way through a
 * frame needs its .aac name. */
static bool adts_sniff(FILE *f, uint64_t pos, uint64_t size) {
	adts_frame_t first = {0}, fr;
	for (int k = 0; k < SNIFF_FRAMES; k++) {
		uint8_t h[7];
		if (pos == size)
			return k >= 2;
		if (read_at(f, pos, h, sizeof h) != sizeof h)
			return false;
		if (memcmp(h, "TAG", 3) == 0 && size - pos == 128)
			return k >= 2;
		if (!adts_frame_parse(h, &fr) || (k > 0 && !adts_same_stream(&fr, &first)))
			return false;
		if (k == 0)
			first = fr;
		pos += fr.bytes;
	}
	return true;
}

/* An MP4: it starts with 'ftyp', of a brand that is not a still picture's, or
 * (older QuickTime writers) with the 'moov', which boxes of sound or padding
 * may come before. */
static bool mp4_sniff(FILE *f, uint64_t size) {
	static const char *const pictures[] = {"heic", "heix", "heim", "heis", "mif1", "msf1", "avif", "avis", "crx "};
	uint64_t pos = 0;
	for (int k = 0; k < 4; k++) {
		uint8_t h[16] = {0};
		if (read_at(f, pos, h, sizeof h) < 12)
			return false;
		uint64_t n = be32(h);
		if (memcmp(h + 4, "ftyp", 4) == 0) {
			for (size_t p = 0; p < sizeof pictures / sizeof *pictures; p++)
				if (memcmp(h + 8, pictures[p], 4) == 0)
					return false;
			return n >= 16;
		}
		if (n == 1)
			n = (uint64_t)be32(h + 8) << 32 | be32(h + 12);
		if (n < 8 || n > size - pos)
			return false;
		if (memcmp(h + 4, "moov", 4) == 0)
			return true;
		if (memcmp(h + 4, "mdat", 4) != 0 && memcmp(h + 4, "wide", 4) != 0 && memcmp(h + 4, "free", 4) != 0 &&
			memcmp(h + 4, "skip", 4) != 0)
			return false;
		pos += n;
	}
	return false;
}

static media_kind_t sniff_file(FILE *f, uint64_t size) {
	uint8_t h[32] = {0};
	size_t n = read_at(f, 0, h, sizeof h);
	if (n >= 4 && memcmp(h, "OggS", 4) == 0)
		return ogg_kind(f);
	if (n >= 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVE", 4) == 0)
		return MEDIA_WAV;
	if (n >= 12 && memcmp(h, "FORM", 4) == 0 && (memcmp(h + 8, "AIFF", 4) == 0 || memcmp(h + 8, "AIFC", 4) == 0))
		return MEDIA_AIFF;
	if (n >= 32 && memcmp(h, "DSD ", 4) == 0 && memcmp(h + 28, "fmt ", 4) == 0)
		return MEDIA_DSF;
	if (n >= 16 && memcmp(h, "FRM8", 4) == 0 && memcmp(h + 12, "DSD ", 4) == 0)
		return MEDIA_DFF;
	if (mp4_sniff(f, size))
		return MEDIA_MP4;
	/* FLAC, raw AAC and MP3 may all have an ID3v2 tag first: what follows it tells. */
	uint64_t pos = tags_id3v2_end(f);
	if (read_at(f, pos, h, 4) == 4 && memcmp(h, "fLaC", 4) == 0)
		return MEDIA_FLAC;
	if (adts_sniff(f, pos, size))
		return MEDIA_ADTS;
	return mpeg_sniff(f, pos, size, pos > 0) ? MEDIA_MP3 : MEDIA_NONE;
}

static media_kind_t sniff(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return MEDIA_NONE;
	char iobuf[SNIFF_IOBUF];
	setvbuf(f, iobuf, _IOFBF, sizeof iobuf);
	struct stat st;
	media_kind_t k = fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) ? sniff_file(f, (uint64_t)st.st_size) : MEDIA_NONE;
	fclose(f);
	return k;
}

media_kind_t media_kind_of(const char *path) {
	if (!path)
		return MEDIA_NONE;
	const char *ext = extension(path);
	if (ext) {
		if (strcasecmp(ext, "wav") == 0)
			return MEDIA_WAV;
		if (strcasecmp(ext, "aif") == 0 || strcasecmp(ext, "aiff") == 0 || strcasecmp(ext, "aifc") == 0)
			return MEDIA_AIFF;
		if (strcasecmp(ext, "flac") == 0)
			return MEDIA_FLAC;
		if (strcasecmp(ext, "mp3") == 0)
			return MEDIA_MP3;
		if (strcasecmp(ext, "m4a") == 0 || strcasecmp(ext, "m4b") == 0)
			return MEDIA_MP4;
		if (strcasecmp(ext, "dsf") == 0)
			return MEDIA_DSF;
		if (strcasecmp(ext, "dff") == 0)
			return MEDIA_DFF;
		if (strcasecmp(ext, "opus") == 0)
			return MEDIA_OPUS;
		if (strcasecmp(ext, "ogg") == 0 || strcasecmp(ext, "oga") == 0)
			return sniff(path);
		if (strcasecmp(ext, "aac") == 0) {
			/* Often an MP4 by another name: the contents decide, and the name only when they do not tell. */
			media_kind_t k = sniff(path);
			return k == MEDIA_NONE ? MEDIA_ADTS : k;
		}
		for (size_t k = 0; k < sizeof SKIP_EXT / sizeof *SKIP_EXT; k++)
			if (strcasecmp(ext, SKIP_EXT[k]) == 0)
				return MEDIA_NONE;
	}
	return sniff(path);
}

static void set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen)
		snprintf(err, errlen, "%s", msg);
}

/* The file name without its directory and extension, as the title. */
void tags_title_from_name(const char *path, char *out, size_t cap) {
	const char *slash = strrchr(path, '/');
	const char *name = slash ? slash + 1 : path;
	const char *ext = extension(path);
	size_t len = ext ? (size_t)(ext - 1 - name) : strlen(name);
	utf8_sanitize(name, len, out, cap);
}

/* --- shared ---------------------------------------------------------------- */

/* The stdio buffer of a file read for its tags. */
#define TAGS_IOBUF 4096

/* Text values are read up to this many bytes: none of the fields holds a
 * quarter of it, so the cut never shows. */
#define TEXT_MAX 1024

/* The number that starts s ("3", "3/12"), or 0. */
static int leading_int(const char *s) {
	int v = 0;
	for (int k = 0; k < 9 && s[k] >= '0' && s[k] <= '9'; k++)
		v = v * 10 + (s[k] - '0');
	return v;
}

/* The year of a date that starts with one ("2006", "2006-09-01"), or 0. */
static int year_of(const char *s) {
	int year = 0, k = 0;
	for (; k < 4 && s[k] >= '0' && s[k] <= '9'; k++)
		year = year * 10 + (s[k] - '0');
	return k == 4 ? year : 0;
}

/* Text declared Latin-1 (ID3 encoding 0, ID3v1): taken as UTF-8 when it is
 * well-formed UTF-8, as some taggers (ffmpeg's ID3v1 writer among them) write
 * it. Latin-1 text with accents is almost never also valid UTF-8. */
static void latin1_or_utf8(const uint8_t *p, size_t n, char *out, size_t cap) {
	if (utf8_valid(p, n))
		utf8_sanitize((const char *)p, n, out, cap);
	else
		utf8_from_latin1(p, n, out, cap);
}

/* --- lyrics ---------------------------------------------------------------- */

/* tags_read_lyrics's capture: the text of the best lyrics tag the walks have offered. */
struct tags_lyrics {
	char *text; /* malloc'd, LRC_MAX_BYTES at most; NULL: none yet */
	int rank;
};

/* The raw bytes read of a lyrics tag that is captured: LRC_MAX_BYTES of ASCII take twice that in UTF-16, and a
 * USLT's encoding, language and descriptor come ahead of the text. */
#define LYRICS_RAW_MAX (2 * (size_t)LRC_MAX_BYTES + 256)

/* n less a UTF-8 sequence that the end of the bytes cuts short. */
static size_t utf8_whole(const uint8_t *p, size_t n) {
	size_t k = n, cont = 0;
	while (k > 0 && cont < 3 && (p[k - 1] & 0xc0) == 0x80)
		k--, cont++;
	if (k == 0)
		return n;
	uint8_t lead = p[k - 1];
	size_t len = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
	return len > 1 && cont + 1 < len ? k - 1 : n;
}

/* Lyrics text as UTF-8 into out (see src/core/utf8.h: trimmed, cut to cap). cut: the bytes stop short of the
 * value's end, where a sequence they cut short is no sign of Latin-1. */
static void lyrics_decode(const uint8_t *p, size_t n, lyrics_enc_t enc, bool cut, char *out, size_t cap) {
	switch (enc) {
	case LYRICS_UTF8: utf8_sanitize((const char *)p, n, out, cap); break;
	case LYRICS_LATIN1: latin1_or_utf8(p, cut ? utf8_whole(p, n) : n, out, cap); break;
	case LYRICS_UTF16: utf8_from_utf16(p, n, 0, out, cap); break;
	case LYRICS_UTF16BE: utf8_from_utf16(p, n, 1, out, cap); break;
	case LYRICS_UTF16LE: utf8_from_utf16(p, n, 2, out, cap); break;
	}
}

size_t tags_lyrics_want(const media_tags_t *t, int rank) {
	if (t->lyrics)
		return t->lyrics->text && t->lyrics->rank >= rank ? 0 : LYRICS_RAW_MAX;
	/* (whitespace alone over this many bytes is taken for no text) */
	return t->has_lyrics ? 0 : TEXT_MAX;
}

void tags_lyrics_text(media_tags_t *t, int rank, const uint8_t *p, size_t n, lyrics_enc_t enc, bool cut) {
	size_t want = tags_lyrics_want(t, rank);
	if (!want)
		return;
	if (n > want)
		n = want, cut = true;
	char small[64]; /* enough to tell text from none */
	char *out = t->lyrics ? malloc(LRC_MAX_BYTES + 1) : small;
	if (!out)
		return;
	lyrics_decode(p, n, enc, cut, out, out == small ? sizeof small : LRC_MAX_BYTES + 1);
	if (out[0])
		t->has_lyrics = true;
	if (out == small)
		return;
	if (out[0]) {
		free(t->lyrics->text);
		t->lyrics->text = out;
		t->lyrics->rank = rank;
	} else {
		free(out);
	}
}

/* The cover's MIME type: by the image's first bytes when we have them (n > 0),
 * else by the declared type ("image/jpeg", ID3v2.2's "JPG"...). NULL when it
 * is neither a JPEG nor a PNG. */
static const char *image_mime(const char *declared, const uint8_t *head, size_t n) {
	if (n >= 2 && head[0] == 0xff && head[1] == 0xd8)
		return "image/jpeg";
	if (n >= 4 && memcmp(head, "\x89PNG", 4) == 0)
		return "image/png";
	if (n >= 4)
		return NULL;
	const char *slash = strchr(declared, '/');
	const char *sub = slash ? slash + 1 : declared;
	if (strcasecmp(sub, "jpeg") == 0 || strcasecmp(sub, "jpg") == 0)
		return "image/jpeg";
	if (strcasecmp(sub, "png") == 0)
		return "image/png";
	return NULL;
}

/* UTF-8 text, cut on a character boundary to fit cap. */
static void copy_text(char *out, size_t cap, const char *s) {
	utf8_sanitize(s, strlen(s), out, cap);
}

void tags_series_name(media_tags_t *t, int rank, const char *s, size_t n) {
	if (rank >= 0 && rank < TAGS_SERIES_RANKS && !t->series_src[rank].name[0])
		utf8_sanitize(s, n, t->series_src[rank].name, sizeof t->series_src[rank].name);
}

void tags_series_part(media_tags_t *t, int rank, const char *s, size_t n) {
	if (rank >= 0 && rank < TAGS_SERIES_RANKS && !t->series_src[rank].part[0])
		utf8_sanitize(s, n, t->series_src[rank].part, sizeof t->series_src[rank].part);
}

void tags_series_finish(media_tags_t *t) {
	t->series[0] = t->series_part[0] = '\0';
	for (int r = 0; r < TAGS_SERIES_RANKS; r++)
		if (t->series_src[r].name[0]) {
			memcpy(t->series, t->series_src[r].name, sizeof t->series);
			memcpy(t->series_part, t->series_src[r].part, sizeof t->series_part);
			break;
		}
}

static void set_cover(media_tags_t *t, uint64_t offset, uint64_t length, const char *mime) {
	t->cover_offset = offset;
	t->cover_length = (uint32_t)length;
	snprintf(t->cover_mime, sizeof t->cover_mime, "%s", mime);
}

static bool rg_space(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

/* ReplayGain numbers use ASCII decimal syntax regardless of LC_NUMERIC.
 * A number is a sign, digits and an optional fraction; no exponent. */
static bool rg_number(const char *s, double *value, const char **end) {
	if (!s)
		return false;
	while (rg_space(*s))
		s++;
	bool negative = *s == '-';
	if (*s == '+' || *s == '-')
		s++;
	double v = 0, scale = 0.1;
	bool digit = false;
	while (*s >= '0' && *s <= '9') {
		digit = true;
		v = v * 10 + (*s++ - '0');
	}
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9') {
			digit = true;
			v += (*s++ - '0') * scale;
			scale *= 0.1;
		}
	}
	if (!digit)
		return false;
	while (rg_space(*s))
		s++;
	*value = negative ? -v : v;
	*end = s;
	return isfinite(*value);
}

bool tags_parse_rg_gain(const char *s, float *db) {
	double v;
	const char *end;
	if (!db || !rg_number(s, &v, &end) || v < -64 || v > 64)
		return false;
	if ((end[0] == 'd' || end[0] == 'D') && (end[1] == 'b' || end[1] == 'B'))
		end += 2;
	while (rg_space(*end))
		end++;
	if (*end)
		return false;
	*db = (float)v;
	return true;
}

bool tags_parse_rg_peak(const char *s, float *peak) {
	double v;
	const char *end;
	if (!peak || !rg_number(s, &v, &end) || *end || v <= 0 || v > 16 || (float)v == 0)
		return false;
	*peak = (float)v;
	return true;
}

void tags_set_replaygain(media_gain_t *g, const char *key, const char *value) {
	float *field = NULL;
	bool peak = false;
	if (strcasecmp(key, "REPLAYGAIN_TRACK_GAIN") == 0)
		field = &g->track_db;
	else if (strcasecmp(key, "REPLAYGAIN_ALBUM_GAIN") == 0)
		field = &g->album_db;
	else if (strcasecmp(key, "REPLAYGAIN_TRACK_PEAK") == 0)
		field = &g->track_peak, peak = true;
	else if (strcasecmp(key, "REPLAYGAIN_ALBUM_PEAK") == 0)
		field = &g->album_peak, peak = true;
	if (field && isnan(*field)) {
		if (peak)
			tags_parse_rg_peak(value, field);
		else
			tags_parse_rg_gain(value, field);
	}
}

/* --- FLAC ------------------------------------------------------------------ */

/* dr_flac passes one user pointer to the I/O and metadata callbacks alike. */
typedef struct {
	FILE *f;
	media_tags_t *t;
	bool front; /* the cover is a type 3 (front cover) picture */
	off_t base; /* where the stream starts, as in dec_flac.c */
} flac_ctx_t;

static size_t flac_read_cb(void *ud, void *buf, size_t n) {
	return fread(buf, 1, n, ((flac_ctx_t *)ud)->f);
}

static drflac_bool32 flac_seek_cb(void *ud, int offset, drflac_seek_origin origin) {
	const flac_ctx_t *c = ud;
	int whence = origin == DRFLAC_SEEK_SET ? SEEK_SET : origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END;
	return fseeko(c->f, origin == DRFLAC_SEEK_SET ? c->base + offset : offset, whence) == 0;
}

static drflac_bool32 flac_tell_cb(void *ud, drflac_int64 *cursor) {
	const flac_ctx_t *c = ud;
	off_t p = ftello(c->f);
	if (p < c->base)
		return DRFLAC_FALSE;
	*cursor = p - c->base;
	return DRFLAC_TRUE;
}

static uint32_t le32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* One Vorbis comment, key and value (keys in any case). The first of each wins (LYRICS over UNSYNCEDLYRICS). */
static void vorbis_field(media_tags_t *t, const char *c, size_t klen, const char *v, size_t vlen) {
#define KEY(k) (klen == sizeof k - 1 && strncasecmp(c, k, klen) == 0)
	char *field = NULL;
	size_t cap = 0;
	if (KEY("TITLE"))
		field = t->title, cap = sizeof t->title;
	else if (KEY("ARTIST"))
		field = t->artist, cap = sizeof t->artist;
	else if (KEY("ALBUMARTIST") || KEY("ALBUM ARTIST"))
		field = t->album_artist, cap = sizeof t->album_artist;
	else if (KEY("ALBUM"))
		field = t->album, cap = sizeof t->album;
	else if (KEY("GENRE"))
		field = t->genre, cap = sizeof t->genre;
	if (field) {
		if (!field[0])
			utf8_sanitize(v, vlen, field, cap);
		return;
	}
	if (KEY("LYRICS") || KEY("UNSYNCEDLYRICS")) {
		tags_lyrics_text(t, KEY("LYRICS") ? 2 : 1, (const uint8_t *)v, vlen, LYRICS_UTF8, false);
		return;
	}
	/* a book's series: SERIES over MOVEMENTNAME over GROUPING, each with its own number */
	if (KEY("SERIES") || KEY("MOVEMENTNAME") || KEY("GROUPING")) {
		tags_series_name(t, KEY("SERIES") ? 0 : KEY("MOVEMENTNAME") ? 1 : 2, v, vlen);
		return;
	}
	if (KEY("SERIES-PART") || KEY("SERIESPART") || KEY("SERIES_PART") || KEY("MOVEMENT")) {
		tags_series_part(t, KEY("MOVEMENT") ? 1 : 0, v, vlen);
		return;
	}
	if (klen < 64 && vlen < TEXT_MAX) {
		char key[64], value[TEXT_MAX];
		memcpy(key, c, klen);
		key[klen] = '\0';
		memcpy(value, v, vlen);
		value[vlen] = '\0';
		tags_set_replaygain(&t->gain, key, value);
	}
	char num[16];
	utf8_sanitize(v, vlen, num, sizeof num);
	if (KEY("TRACKNUMBER") && !t->track)
		t->track = leading_int(num);
	else if (KEY("DISCNUMBER") && !t->disc)
		t->disc = leading_int(num);
	else if ((KEY("DATE") || KEY("YEAR")) && !t->year)
		t->year = year_of(num);
#undef KEY
}

/* The same from "KEY=value", as FLAC stores it. */
static void vorbis_comment(media_tags_t *t, const char *c, size_t n) {
	const char *eq = memchr(c, '=', n);
	if (eq)
		vorbis_field(t, c, (size_t)(eq - c), eq + 1, n - (size_t)(eq - c) - 1);
}

static void flac_meta(void *ud, drflac_metadata *md) {
	flac_ctx_t *ctx = ud;
	media_tags_t *t = ctx->t;
	if (md->type == DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) {
		/* (dr_flac has checked that the comments fit in the block) */
		drflac_vorbis_comment_iterator it;
		drflac_init_vorbis_comment_iterator(&it, md->data.vorbis_comment.commentCount,
											md->data.vorbis_comment.pComments);
		drflac_uint32 n;
		const char *c;
		while ((c = drflac_next_vorbis_comment(&it, &n)) != NULL)
			vorbis_comment(t, c, n);
	} else if (md->type == DRFLAC_METADATA_BLOCK_TYPE_PICTURE) {
		/* The front cover, else the first picture. */
		const char *mime = image_mime(md->data.picture.mime, NULL, 0);
		bool front = md->data.picture.type == 3;
		if (!mime || md->data.picture.pictureDataSize == 0 || ctx->front || (t->cover_length && !front))
			return;
		set_cover(t, md->data.picture.pictureDataOffset, md->data.picture.pictureDataSize, mime);
		ctx->front = front;
	}
}

/* The Vorbis comments of a FLAC block [pos, end), one at a time: each of up
 * to cap bytes is read into buf, a longer one skipped (a cover in
 * METADATA_BLOCK_PICTURE), but for lyrics when cap holds them (over
 * LRC_MAX_BYTES): their first cap bytes, cut there on a whole character. */
static bool flac_comments(FILE *f, uint64_t pos, uint64_t end, media_tags_t *t, char *buf, size_t cap) {
	uint8_t b[4];
	if (end - pos < 4 || read_at(f, pos, b, 4) != 4)
		return false;
	uint32_t vendor = le32(b);
	pos += 4;
	if (vendor > end - pos)
		return false;
	pos += vendor;
	if (end - pos < 4 || read_at(f, pos, b, 4) != 4)
		return false;
	uint32_t count = le32(b);
	pos += 4;
	for (uint32_t i = 0; i < count; i++) {
		if (end - pos < 4 || read_at(f, pos, b, 4) != 4)
			return false;
		uint32_t n = le32(b);
		pos += 4;
		if (n > end - pos)
			return false;
		if (n <= cap) {
			if (read_at(f, pos, buf, n) != n)
				return false;
			vorbis_comment(t, buf, n);
		} else if (cap > LRC_MAX_BYTES) {
			char key[15]; /* "UNSYNCEDLYRICS=" */
			if (read_at(f, pos, key, sizeof key) != sizeof key)
				return false;
			size_t k = strncasecmp(key, "LYRICS=", 7) == 0 ? 7 : strncasecmp(key, "UNSYNCEDLYRICS=", 15) == 0 ? 15 : 0;
			int rank = k == 7 ? 2 : 1;
			size_t want = k ? tags_lyrics_want(t, rank) : 0; /* (a scan's few bytes) */
			if (want) {
				size_t r = k + (want < cap - k ? want : cap - k); /* < n */
				if (read_at(f, pos, buf, r) != r)
					return false;
				const uint8_t *v = (const uint8_t *)buf + k;
				tags_lyrics_text(t, rank, v, utf8_whole(v, r - k), LYRICS_UTF8, true);
			}
		}
		pos += n;
	}
	return true;
}

/* A PICTURE block [pos, end): the front cover, else the first picture, as
 * set_cover's (by its declared type). One that does not parse is passed over. */
static void flac_picture(FILE *f, uint64_t pos, uint64_t end, media_tags_t *t, bool *front) {
	uint8_t b[8];
	if (end - pos < 8 || read_at(f, pos, b, 8) != 8)
		return;
	uint32_t type = be32(b), ml = be32(b + 4);
	pos += 8;
	char mime[64];
	size_t k = ml < sizeof mime - 1 ? ml : sizeof mime - 1;
	if (ml > end - pos || read_at(f, pos, mime, k) != k)
		return;
	mime[k] = '\0';
	pos += ml;
	if (end - pos < 4 || read_at(f, pos, b, 4) != 4)
		return;
	uint32_t dl = be32(b);
	pos += 4;
	if (dl > end - pos || end - pos - dl < 20) /* the description; width, height, depth, colours, length */
		return;
	pos += dl + 16;
	if (read_at(f, pos, b, 4) != 4)
		return;
	uint32_t n = be32(b);
	pos += 4;
	const char *m = image_mime(mime, NULL, 0);
	bool is_front = type == 3;
	if (n > end - pos || !m || n == 0 || *front || (t->cover_length && !is_front))
		return;
	set_cover(t, pos, n, m);
	*front = is_front;
}

uint64_t tags_flac_start(FILE *f) {
	uint8_t h[4];
	uint64_t pos = tags_id3v2_end(f);
	bool native = read_at(f, pos, h, 4) == 4 && memcmp(h, "fLaC", 4) == 0;
	return fseeko(f, 0, SEEK_SET) == 0 && native ? pos : UINT64_MAX;
}

/* The metadata blocks of the native stream at pos (tags_flac_start): Vorbis
 * comments of up to FLAC_COMMENT_MAX bytes each (lyrics of LRC_MAX_BYTES and
 * their key), and unless gain_only (comments that can be a gain only, and no
 * pictures) the cover. False when a block runs past the end, or its comments
 * do not parse. */
#define FLAC_COMMENT_MAX (LRC_MAX_BYTES + 1024)
static bool flac_walk(FILE *f, uint64_t pos, uint64_t size, media_tags_t *t, bool gain_only) {
	char small[TEXT_MAX];
	char *buf = gain_only ? small : malloc(FLAC_COMMENT_MAX);
	size_t cap = gain_only ? sizeof small - 1 : FLAC_COMMENT_MAX;
	bool front = false, ok = buf != NULL, done = false;
	pos += 4;
	while (ok && !done) {
		uint8_t b[4];
		if (!(ok = pos <= size && size - pos >= 4 && read_at(f, pos, b, 4) == 4))
			break;
		uint32_t n = (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
		pos += 4;
		ok = n <= size - pos;
		if (ok && (b[0] & 127) == 4)
			ok = flac_comments(f, pos, pos + n, t, buf, cap);
		else if (ok && (b[0] & 127) == 6 && !gain_only)
			flac_picture(f, pos, pos + n, t, &front);
		pos += n;
		done = b[0] & 128;
	}
	if (!gain_only)
		free(buf);
	return ok;
}

/* STREAMINFO and the metadata blocks; nothing is decoded. A native stream's
 * blocks are walked here, one comment at a time (dr_flac would read each
 * block whole, up to 16 MB); dr_flac's own walk (flac_meta) is for the rest
 * (FLAC in Ogg), within dec_flac_alloc's limit. */
static bool flac_read_tags(FILE *f, uint64_t size, media_tags_t *t, char *err, size_t errlen) {
	uint64_t start = tags_flac_start(f);
	flac_ctx_t ctx = {f, t, false, start == UINT64_MAX ? 0 : (off_t)start};
	drflac *fl = NULL;
	if (!ctx.base || fseeko(f, ctx.base, SEEK_SET) == 0)
		fl = drflac_open_with_metadata(flac_read_cb, flac_seek_cb, flac_tell_cb, start == UINT64_MAX ? flac_meta : NULL,
									   &ctx, dec_flac_alloc());
	if (!fl || (start != UINT64_MAX && !flac_walk(f, start, size, t, false))) {
		if (fl)
			drflac_close(fl);
		set_err(err, errlen, "not a valid FLAC file");
		return false;
	}
	t->rate = fl->sampleRate;
	t->channels = fl->channels;
	t->bits = fl->bitsPerSample;
	if (fl->sampleRate)
		t->duration_ms = fl->totalPCMFrameCount * 1000 / fl->sampleRate;
	drflac_close(fl);
	snprintf(t->codec, sizeof t->codec, "FLAC");
	return true;
}

/* --- Ogg Vorbis ------------------------------------------------------------ */

static bool ogg_comment_cb(void *ctx, const char *key, size_t klen, const char *val, size_t vlen) {
	vorbis_field(ctx, key, klen, val, vlen);
	return true;
}

/* *skipped: the bytes of the comments too long to read (a cover in
 * METADATA_BLOCK_PICTURE), which are not audio either. */
static bool vorbis_read_tags(FILE *f, media_tags_t *t, uint64_t *skipped, char *err, size_t errlen) {
	/* The identification header: page header, segment table, then
	 * "\x01vorbis", version (4), channels (1), rate (4). */
	uint8_t b[27 + 255 + 16];
	size_t n = fseeko(f, 0, SEEK_SET) == 0 ? fread(b, 1, sizeof b, f) : 0;
	if (n < 27 + 16 || memcmp(b, "OggS", 4) != 0) {
		set_err(err, errlen, "not a valid Ogg Vorbis file");
		return false;
	}
	const uint8_t *id = b + 27 + b[26];
	if (id + 16 > b + n || memcmp(id, "\x01vorbis", 7) != 0 || id[11] < 1 || le32(id + 12) == 0) {
		set_err(err, errlen, "not a valid Ogg Vorbis file");
		return false;
	}
	uint32_t serial = le32(b + 14);
	t->channels = id[11];
	t->rate = le32(id + 12);
	ogg_comment_sizes_t sizes;
	if (!ogg_read_comments(f, "\x03vorbis", 7, ogg_comment_cb, t, &sizes)) {
		set_err(err, errlen, "not a valid Ogg Vorbis file");
		return false;
	}
	*skipped = sizes.skipped;
	uint64_t granule;
	if (ogg_last_granule(f, serial, &granule))
		t->duration_ms = granule * 1000 / t->rate;
	snprintf(t->codec, sizeof t->codec, "VORBIS");
	return true;
}

/* --- Opus ------------------------------------------------------------------ */

/* The comments are Vorbis's, plus R128_TRACK_GAIN / R128_ALBUM_GAIN: a Q7.8
 * dB count (RFC 7845) against the -23 LUFS reference, 5 dB below ReplayGain's. */
typedef struct {
	media_tags_t *t;
	float r128_track, r128_album; /* dB at the ReplayGain reference; NAN: none */
} opus_ctx_t;

static bool r128_parse(const char *v, size_t vlen, float *db) {
	char s[16];
	if (vlen == 0 || vlen >= sizeof s)
		return false;
	memcpy(s, v, vlen);
	s[vlen] = '\0';
	char *end;
	long q = strtol(s, &end, 10);
	if (end == s || *end || q < -32768 || q > 32767)
		return false;
	*db = (float)q / 256.0f + 5.0f;
	return true;
}

static bool opus_comment_cb(void *ctx, const char *key, size_t klen, const char *val, size_t vlen) {
	opus_ctx_t *c = ctx;
	if (klen == 15 && strncasecmp(key, "R128_TRACK_GAIN", klen) == 0 && isnan(c->r128_track))
		r128_parse(val, vlen, &c->r128_track);
	else if (klen == 15 && strncasecmp(key, "R128_ALBUM_GAIN", klen) == 0 && isnan(c->r128_album))
		r128_parse(val, vlen, &c->r128_album);
	else
		vorbis_field(c->t, key, klen, val, vlen);
	return true;
}

/* Read the OpusTags into t. R128 wins over REPLAYGAIN_*, and R128 has no
 * peaks, so a gain it sets leaves its peak unknown. */
static bool opus_read_comments(FILE *f, media_tags_t *t, ogg_comment_sizes_t *sizes) {
	opus_ctx_t c = {t, NAN, NAN};
	if (!ogg_read_comments(f, "OpusTags", 8, opus_comment_cb, &c, sizes))
		return false;
	if (!isnan(c.r128_track))
		t->gain.track_db = c.r128_track, t->gain.track_peak = NAN;
	if (!isnan(c.r128_album))
		t->gain.album_db = c.r128_album, t->gain.album_peak = NAN;
	return true;
}

/* *skipped as for vorbis_read_tags. */
static bool opus_read_tags(FILE *f, media_tags_t *t, uint64_t *skipped, char *err, size_t errlen) {
	/* The identification header: page header, segment table, then "OpusHead",
	 * version (1), channels (1), pre-skip (2). */
	uint8_t b[27 + 255 + 12];
	size_t n = fseeko(f, 0, SEEK_SET) == 0 ? fread(b, 1, sizeof b, f) : 0;
	if (n < 27 + 12 || memcmp(b, "OggS", 4) != 0) {
		set_err(err, errlen, "not a valid Opus file");
		return false;
	}
	const uint8_t *id = b + 27 + b[26];
	if (id + 12 > b + n || memcmp(id, "OpusHead", 8) != 0 || id[9] < 1) {
		set_err(err, errlen, "not a valid Opus file");
		return false;
	}
	uint32_t serial = le32(b + 14);
	unsigned preskip = (unsigned)id[10] | (unsigned)id[11] << 8;
	t->channels = id[9];
	t->rate = 48000; /* Opus always decodes at 48 kHz */
	ogg_comment_sizes_t sizes;
	if (!opus_read_comments(f, t, &sizes)) {
		set_err(err, errlen, "not a valid Opus file");
		return false;
	}
	*skipped = sizes.skipped;
	uint64_t granule;
	if (ogg_last_granule(f, serial, &granule) && granule >= preskip)
		t->duration_ms = (granule - preskip) * 1000 / 48000;
	snprintf(t->codec, sizeof t->codec, "OPUS");
	return true;
}

/* --- ID3v2 ----------------------------------------------------------------- */

/* A tag unsynchronised as a whole (v2.2, v2.3) is read into memory to undo it,
 * up to this much: the text comes before the cover in nearly every tag. */
#define ID3_UNSYNC_MAX (1024 * 1024)

/* An ID3v2 tag's body (what follows its 10-byte header): in the file at base,
 * or de-unsynchronised in memory. */
typedef struct {
	FILE *f;
	uint64_t base;
	uint8_t *mem; /* NULL: read the file */
	size_t len;
	int ver;      /* 2, 3 or 4 */
	bool unsync;  /* v2.4: every frame is unsynchronised */
	bool front;   /* the cover is an APIC of type 3 (front cover) */
	struct id3_chaps *chaps; /* NULL: CHAP frames are passed over */
	bool chaps_only; /* no tags wanted: every other frame is passed over, its body unread */
} id3_t;

/* The CHAP frames met: start (ms) and title. */
#define ID3_CHAPS_MAX 1024
struct id3_chaps {
	struct {
		uint32_t ms;
		char title[128];
	} *v;
	size_t n;
};

/* Up to n bytes at off in the body: the number read. */
static size_t id3_read(const id3_t *s, size_t off, uint8_t *buf, size_t n) {
	if (off >= s->len)
		return 0;
	if (n > s->len - off)
		n = s->len - off;
	if (s->mem) {
		memcpy(buf, s->mem + off, n);
		return n;
	}
	return read_at(s->f, s->base + off, buf, n);
}

/* Undo unsynchronisation in place (drop each 0 that follows an FF): the new length. */
static size_t id3_resync(uint8_t *p, size_t n) {
	size_t w = 0;
	for (size_t r = 0; r < n; r++)
		if (!(r > 0 && p[r] == 0 && p[r - 1] == 0xff))
			p[w++] = p[r];
	return w;
}

/* A text frame's value: an encoding byte, then the text (its first value, for
 * v2.4's NUL-separated lists). */
static void id3_text(const uint8_t *p, size_t n, char *out, size_t cap) {
	out[0] = '\0';
	if (n == 0)
		return;
	switch (p[0]) {
	case 0: latin1_or_utf8(p + 1, n - 1, out, cap); break;
	case 1: utf8_from_utf16(p + 1, n - 1, 0, out, cap); break; /* with a byte order mark */
	case 2: utf8_from_utf16(p + 1, n - 1, 1, out, cap); break; /* big-endian */
	case 3: utf8_sanitize((const char *)p + 1, n - 1, out, cap); break;
	default: break;
	}
}

/* TXXX: encoding, description, NUL, value. UTF-16 terminators are
 * aligned to code units; the value inherits its description's BOM order.
 * ReplayGain, and a book's SERIES and SERIES-PART (the description in any case). */
static void id3_txxx(media_tags_t *t, const uint8_t *b, size_t n) {
	if (n < 2)
		return;
	size_t p = 1, width = b[0] == 1 || b[0] == 2 ? 2 : 1;
	while (p + width <= n && (b[p] || (width == 2 && b[p + 1])))
		p += width;
	if (p + width > n)
		return;
	char key[64], value[256];
	id3_text(b, p, key, sizeof key);
	p += width;
	if (width == 2) {
		int order = b[0] == 2 ? 1 : (n >= 3 && b[1] == 0xfe && b[2] == 0xff ? 1 : 2);
		utf8_from_utf16(b + p, n - p, order, value, sizeof value);
	} else if (b[0] == 0) {
		latin1_or_utf8(b + p, n - p, value, sizeof value);
	} else if (b[0] == 3) {
		utf8_sanitize((const char *)b + p, n - p, value, sizeof value);
	} else
		return;
	tags_set_replaygain(&t->gain, key, value);
	if (strcasecmp(key, "SERIES") == 0)
		tags_series_name(t, 1, value, strlen(value));
	else if (strcasecmp(key, "SERIES-PART") == 0)
		tags_series_part(t, 1, value, strlen(value));
}

/* TCON: "Rock", or an ID3v1 genre number as "(17)" or, in v2.4, "17". A
 * number followed by text ("(4)Eurodisco") is refined by the text; "((" at
 * the start stands for a "(". */
static void id3_genre(const char *g, char *out, size_t cap) {
	const char *p = g + (g[0] == '(');
	size_t digits = strspn(p, "0123456789");
	const char *rest = p + digits;
	if (digits && digits <= 3 && ((g[0] == '(' && *rest == ')') || (g[0] != '(' && !*rest))) {
		rest += *rest == ')';
		const char *name = tags_id3v1_genre((unsigned)leading_int(p));
		copy_text(out, cap, *rest ? rest : name ? name : "");
		return;
	}
	copy_text(out, cap, g + (g[0] == '(' && g[1] == '('));
}

/* An attached picture: APIC { encoding, MIME type NUL, picture type,
 * description NUL, data }, or v2.2's PIC with a 3-letter image format in
 * place of the MIME type. b holds the frame's first n bytes of size; the
 * frame's data starts at file offset at (0: not located, when unsynchronised). */
static void id3_picture(id3_t *s, media_tags_t *t, const uint8_t *b, size_t n, size_t size, uint64_t at) {
	if (!at || n < 2 || s->front)
		return;
	char declared[32] = "";
	size_t p;
	if (s->ver == 2) {
		if (n < 5)
			return;
		memcpy(declared, b + 1, 3);
		p = 4;
	} else {
		const uint8_t *nul = memchr(b + 1, 0, n - 1);
		if (!nul)
			return;
		size_t len = (size_t)(nul - b - 1);
		memcpy(declared, b + 1, len < sizeof declared ? len : sizeof declared - 1);
		p = (size_t)(nul - b) + 1;
	}
	if (p >= n)
		return;
	bool front = b[p++] == 3;
	/* the description, ended by a NUL character (two bytes in UTF-16) */
	if (b[0] == 1 || b[0] == 2) {
		for (; p + 1 < n && (b[p] || b[p + 1]); p += 2)
			;
		p += 2;
	} else {
		for (; p < n && b[p]; p++)
			;
		p += 1;
	}
	if (p > n || p >= size || (t->cover_length && !front))
		return;
	const char *mime = image_mime(declared, b + p, n - p);
	if (!mime)
		return;
	set_cover(t, at + p, size - p, mime);
	s->front = front;
}

/* USLT: encoding, language (3), content descriptor NUL, the lyrics; size bytes at off in the body, read up to what
 * tags_lyrics_want asks. UTF-16 terminators are aligned to code units; text without a byte order mark of its own
 * takes its descriptor's order (as a TXXX value does). */
static void id3_lyrics(const id3_t *s, media_tags_t *t, size_t off, size_t size, bool unsync) {
	size_t want = tags_lyrics_want(t, 2);
	if (!want)
		return;
	size_t raw = size < want ? size : want;
	uint8_t small[TEXT_MAX];
	uint8_t *b = raw <= sizeof small ? small : malloc(raw);
	if (!b)
		return;
	size_t n = id3_read(s, off, b, raw);
	bool cut = n < size;
	if (unsync)
		n = id3_resync(b, n);
	size_t p = 4, width = n && (b[0] == 1 || b[0] == 2) ? 2 : 1;
	while (p + width <= n && (b[p] || (width == 2 && b[p + 1])))
		p += width;
	if (n >= 4 && b[0] <= 3 && p + width <= n) { /* (else no end to the descriptor in what was read) */
		p += width;
		lyrics_enc_t enc = b[0] == 0 ? LYRICS_LATIN1 : b[0] == 3 ? LYRICS_UTF8 : LYRICS_UTF16BE;
		if (b[0] == 1) {
			bool bom = n - p >= 2 && ((b[p] == 0xff && b[p + 1] == 0xfe) || (b[p] == 0xfe && b[p + 1] == 0xff));
			enc = bom ? LYRICS_UTF16 : b[4] == 0xfe && b[5] == 0xff ? LYRICS_UTF16BE : LYRICS_UTF16LE;
		}
		tags_lyrics_text(t, 2, b + p, n - p, enc, cut);
	}
	if (b != small)
		free(b);
}

/* The frame IDs read, with their v2.2 equivalents. */
static const char *const ID3_FRAMES[][2] = {
	{"TIT2", "TT2"}, {"TPE1", "TP1"}, {"TPE2", "TP2"}, {"TALB", "TAL"}, {"TRCK", "TRK"}, {"TPOS", "TPA"},
	{"TYER", "TYE"}, {"TDRC", NULL},  {"TCON", "TCO"}, {"APIC", "PIC"}, {"TXXX", "TXX"}, {"USLT", "ULT"},
	{"CHAP", NULL},  {"MVNM", NULL},  {"MVIN", NULL},  {"GRP1", NULL},  {"TIT1", "TT1"},
};

/* CHAP (v2.3, v2.4): element ID, NUL; start, end, start offset, end offset (4 bytes each); then subframes, of
 * which the TIT2 names the chapter. b holds the n bytes of the body (undone of unsynchronisation). */
static void id3_chap(const id3_t *s, const uint8_t *b, size_t n) {
	struct id3_chaps *c = s->chaps;
	size_t p = 0;
	while (p < n && b[p])
		p++;
	p++;
	if (p + 16 > n || c->n >= ID3_CHAPS_MAX)
		return;
	if (!c->v) {
		c->v = malloc(ID3_CHAPS_MAX * sizeof *c->v);
		if (!c->v)
			return;
	}
	c->v[c->n].ms = be32(b + p);
	c->v[c->n].title[0] = '\0';
	for (p += 16; n - p >= 10;) {
		size_t sz = s->ver == 3 || ((b[p + 4] | b[p + 5] | b[p + 6] | b[p + 7]) & 0x80) ? be32(b + p + 4)
																					   : syncsafe(b + p + 4);
		if (b[p] == 0 || sz > n - p - 10)
			break;
		if (memcmp(b + p, "TIT2", 4) == 0 && !(b[p + 9] & (s->ver == 3 ? 0xc0 : 0x0c))) {
			char text[256];
			id3_text(b + p + 10, sz, text, sizeof text);
			copy_text(c->v[c->n].title, sizeof c->v[c->n].title, text);
			break;
		}
		p += 10 + sz;
	}
	c->n++;
}

/* One frame: hdr is its header, size its body's. The first of each field wins. */
static void id3_frame(id3_t *s, media_tags_t *t, const uint8_t *hdr, size_t pos, size_t size) {
	if (s->chaps_only && (s->ver == 2 || memcmp(hdr, "CHAP", 4) != 0))
		return;
	size_t idlen = s->ver == 2 ? 3 : 4;
	const char *id = NULL;
	for (size_t k = 0; k < sizeof ID3_FRAMES / sizeof *ID3_FRAMES && !id; k++) {
		const char *want = ID3_FRAMES[k][s->ver == 2];
		if (want && memcmp(hdr, want, idlen) == 0)
			id = ID3_FRAMES[k][0];
	}
	if (!id)
		return;
	/* Format flags: data that cannot be read in place is skipped; group and
	 * length bytes ahead of the data are stepped over. */
	uint8_t fl = s->ver == 2 ? 0 : hdr[9];
	size_t skip = 0;
	bool unsync = s->unsync;
	if (s->ver == 3) {
		if (fl & 0xc0) /* compressed, encrypted */
			return;
		skip = fl & 0x20 ? 1 : 0;
	} else if (s->ver == 4) {
		if (fl & 0x0c)
			return;
		skip = (fl & 0x40 ? 1 : 0) + (fl & 0x01 ? 4 : 0);
		unsync = unsync || (fl & 0x02);
	}
	if (skip >= size)
		return;
	if (strcmp(id, "CHAP") == 0) {
		if (!s->chaps)
			return;
		size_t room = size - skip, want = room < 4096 ? room : 4096; /* (the ID and times, a title) */
		uint8_t *cb = malloc(want);
		if (!cb)
			return;
		size_t cn = id3_read(s, pos + 10 + skip, cb, want);
		id3_chap(s, cb, unsync ? id3_resync(cb, cn) : cn);
		free(cb);
		return;
	}
	if (strcmp(id, "USLT") == 0) {
		id3_lyrics(s, t, pos + (s->ver == 2 ? 6 : 10) + skip, size - skip, unsync);
		return;
	}
	uint8_t b[TEXT_MAX];
	size_t hl = s->ver == 2 ? 6 : 10;
	size_t n = id3_read(s, pos + hl + skip, b, size - skip < sizeof b ? size - skip : sizeof b);
	if (unsync)
		n = id3_resync(b, n);
	if (strcmp(id, "APIC") == 0) {
		uint64_t at = s->mem || unsync ? 0 : s->base + pos + hl + skip;
		id3_picture(s, t, b, n, size - skip, at);
		return;
	}
	if (strcmp(id, "TXXX") == 0) {
		id3_txxx(t, b, n);
		return;
	}
	char text[256];
	id3_text(b, n, text, sizeof text);
	if (!text[0])
		return;
	char *field = NULL;
	size_t cap = 0;
	if (strcmp(id, "TIT2") == 0)
		field = t->title, cap = sizeof t->title;
	else if (strcmp(id, "TPE1") == 0)
		field = t->artist, cap = sizeof t->artist;
	else if (strcmp(id, "TPE2") == 0)
		field = t->album_artist, cap = sizeof t->album_artist;
	else if (strcmp(id, "TALB") == 0)
		field = t->album, cap = sizeof t->album;
	else if (strcmp(id, "TRCK") == 0 && !t->track)
		t->track = leading_int(text);
	else if (strcmp(id, "TPOS") == 0 && !t->disc)
		t->disc = leading_int(text);
	else if ((strcmp(id, "TYER") == 0 || strcmp(id, "TDRC") == 0) && !t->year)
		t->year = year_of(text);
	else if (strcmp(id, "TCON") == 0 && !t->genre[0])
		id3_genre(text, t->genre, sizeof t->genre);
	else if (strcmp(id, "MVNM") == 0 || strcmp(id, "GRP1") == 0 || strcmp(id, "TIT1") == 0)
		tags_series_name(t, id[0] == 'M' ? 0 : id[0] == 'G' ? 2 : 3, text, strlen(text));
	else if (strcmp(id, "MVIN") == 0)
		tags_series_part(t, 0, text, strlen(text));
	if (field && !field[0])
		copy_text(field, cap, text);
}

/* The ID3v2 tag whose 10-byte header h is at file offset off; *end is set to
 * the offset just past it (and its footer). False if h is no ID3v2 header.
 * t NULL: only the CHAP frames are read (into chaps). */
static bool id3v2_read_chaps(FILE *f, uint64_t off, uint64_t file_size, const uint8_t *h, media_tags_t *t,
							 uint64_t *end, struct id3_chaps *chaps) {
	if (memcmp(h, "ID3", 3) != 0 || h[3] < 2 || h[3] > 4 || h[4] == 0xff || ((h[6] | h[7] | h[8] | h[9]) & 0x80))
		return false;
	uint32_t size = syncsafe(h + 6);
	*end = off + 10 + size + (h[3] == 4 && (h[5] & 0x10) ? 10 : 0);
	id3_t s = {.f = f, .base = off + 10, .ver = h[3], .chaps = chaps, .chaps_only = !t};
	s.len = size;
	if (s.base + s.len > file_size)
		s.len = file_size > s.base ? (size_t)(file_size - s.base) : 0;
	if (s.ver == 2 && (h[5] & 0x40)) /* v2.2 compression: no scheme was ever defined */
		return true;
	if (h[5] & 0x80) {
		if (s.ver == 4) {
			s.unsync = true;
		} else {
			size_t n = s.len < ID3_UNSYNC_MAX ? s.len : ID3_UNSYNC_MAX;
			s.mem = malloc(n ? n : 1);
			if (!s.mem)
				return true;
			s.len = id3_resync(s.mem, read_at(f, s.base, s.mem, n));
		}
	}
	size_t pos = 0, hl = s.ver == 2 ? 6 : 10;
	if (s.ver >= 3 && (h[5] & 0x40)) { /* an extended header */
		uint8_t x[4];
		uint64_t xs = 0; /* its size: v2.3's leaves out its own 4 bytes */
		if (id3_read(&s, 0, x, 4) == 4)
			xs = s.ver == 3 ? 4 + (uint64_t)be32(x) : syncsafe(x);
		pos = xs < (s.ver == 3 ? 10 : 6) || xs > s.len ? s.len : (size_t)xs; /* broken: no frames */
	}
	while (pos < s.len && s.len - pos >= hl) {
		uint8_t fh[10];
		if (id3_read(&s, pos, fh, hl) != hl)
			break;
		bool id_ok = true;
		for (size_t k = 0; k < (s.ver == 2 ? 3u : 4u); k++)
			id_ok = id_ok && ((fh[k] >= 'A' && fh[k] <= 'Z') || (fh[k] >= '0' && fh[k] <= '9'));
		if (!id_ok) /* padding, or garbage */
			break;
		size_t fsize;
		if (s.ver == 2)
			fsize = (size_t)fh[3] << 16 | (size_t)fh[4] << 8 | fh[5];
		else if (s.ver == 3 || ((fh[4] | fh[5] | fh[6] | fh[7]) & 0x80))
			fsize = be32(fh + 4); /* (v2.4 sizes not syncsafe: an old iTunes bug) */
		else
			fsize = syncsafe(fh + 4);
		if (fsize > s.len - pos - hl) /* runs past the tag's end */
			break;
		if (fsize)
			id3_frame(&s, t, fh, pos, fsize);
		pos += hl + fsize;
	}
	free(s.mem);
	return true;
}

static bool id3v2_read(FILE *f, uint64_t off, uint64_t file_size, const uint8_t *h, media_tags_t *t, uint64_t *end) {
	return id3v2_read_chaps(f, off, file_size, h, t, end, NULL);
}

/* --- ID3v1 ----------------------------------------------------------------- */

/* The 128-byte block at the end of the file: "TAG", title, artist, album (30
 * bytes each), year (4), comment (30; ID3v1.1: a 0 and the track in its last
 * two bytes), genre. */
static void id3v1_fill(const uint8_t *b, media_tags_t *t) {
	latin1_or_utf8(b + 3, 30, t->title, sizeof t->title);
	latin1_or_utf8(b + 33, 30, t->artist, sizeof t->artist);
	latin1_or_utf8(b + 63, 30, t->album, sizeof t->album);
	char year[5];
	latin1_or_utf8(b + 93, 4, year, sizeof year);
	t->year = year_of(year);
	if (b[125] == 0 && b[126] != 0)
		t->track = b[126];
	const char *g = tags_id3v1_genre(b[127]);
	if (g)
		snprintf(t->genre, sizeof t->genre, "%s", g);
}

/* --- MP3 ------------------------------------------------------------------- */

/* Sync is searched for this far past the tags before giving up. */
#define MPEG_SCAN_MAX (256 * 1024)

/* The first MPEG audio frame in [start, end): a frame header that another
 * of the same stream follows, or that the end of the audio does. */
static bool mpeg_find(FILE *f, uint64_t start, uint64_t end, uint64_t *at, mpeg_frame_t *fr) {
	uint8_t buf[4096];
	uint64_t limit = end - start > MPEG_SCAN_MAX ? start + MPEG_SCAN_MAX : end;
	for (uint64_t o = start; o + 4 <= limit;) {
		size_t want = limit - o < sizeof buf ? (size_t)(limit - o) : sizeof buf;
		size_t got = read_at(f, o, buf, want);
		if (got < 4)
			return false;
		for (size_t i = 0; i + 4 <= got; i++) {
			if (buf[i] != 0xff || !mpeg_frame_parse(buf + i, fr))
				continue;
			uint64_t next = o + i + (uint64_t)fr->bytes;
			uint8_t h[4];
			mpeg_frame_t nf;
			if (next == end || (next + 4 <= end && read_at(f, next, h, 4) == 4 && mpeg_frame_parse(h, &nf) &&
								nf.layer == fr->layer && nf.mpeg1 == fr->mpeg1 && nf.rate == fr->rate)) {
				*at = o + i;
				return true;
			}
		}
		o += got - 3; /* a header may straddle the windows */
	}
	return false;
}

/* Places looked at in a file without a frame count, and the bytes read at each (two of the largest frames fit). */
#define MPEG_SAMPLES 16
#define MPEG_FIRST 4 /* looked at first: with one bitrate at all of these, the rest are not */
#define MPEG_SAMPLE_BYTES 4096

/* The length of the audio in [start, end), of frames like fr, by the bitrate
 * found at MPEG_SAMPLES places spread evenly over it, each standing for its
 * share of the bytes: right for a constant bitrate, an estimate for a varying
 * one, whose first frame alone (often silence) may be far off. */
static uint64_t mpeg_sampled_ms(FILE *f, uint64_t start, uint64_t end, const mpeg_frame_t *fr) {
	uint8_t buf[MPEG_SAMPLE_BYTES];
	double per_kbps = 0; /* the sum of 1 / kbps */
	int places = 0;
	uint32_t kbps0 = 0, n0 = 0;
	bool varies = false;
	for (int i = 0; i < MPEG_SAMPLES + MPEG_FIRST; i++) {
		int step = MPEG_SAMPLES / MPEG_FIRST, k = i < MPEG_FIRST ? i * step : i - MPEG_FIRST;
		if (i >= MPEG_FIRST && places == MPEG_FIRST && !varies)
			break;
		if (i >= MPEG_FIRST && k % step == 0)
			continue; /* seen */
		uint64_t o = start + (end - start) * (uint64_t)k / MPEG_SAMPLES;
		size_t got = read_at(f, o, buf, end - o < sizeof buf ? (size_t)(end - o) : sizeof buf);
		uint32_t kbps = 0, n = 0;
		for (size_t i = 0; i + 4 <= got && n < 2; i++) {
			/* the frames in a row from here: one alone may be chance */
			mpeg_frame_t nf;
			kbps = n = 0;
			for (size_t p = i; p + 4 <= got && mpeg_frame_parse(buf + p, &nf) && nf.layer == fr->layer &&
							   nf.mpeg1 == fr->mpeg1 && nf.rate == fr->rate;
				 p += (size_t)nf.bytes) {
				kbps += nf.kbps;
				n++;
			}
		}
		if (n >= 2) {
			if (!n0) {
				kbps0 = kbps;
				n0 = n;
			}
			varies = varies || (uint64_t)kbps * n0 != (uint64_t)kbps0 * n;
			per_kbps += (double)n / kbps;
			places++;
		}
	}
	if (!places)
		return (end - start) * 8 / fr->kbps;
	return (uint64_t)((double)(end - start) * 8 * per_kbps / places + 0.5);
}

/* The length of the audio from its first frame (at, fr) to end: from a
 * Xing/Info header's frame count less the LAME header's encoder delay and
 * padding (as dr_mp3 trims them), from a VBRI header's frame count, or from
 * the bitrate at places in the file over the bytes. */
static uint64_t mpeg_duration_ms(FILE *f, uint64_t at, uint64_t end, const mpeg_frame_t *fr) {
	uint8_t b[512];
	size_t n = read_at(f, at, b, (size_t)fr->bytes < sizeof b ? (size_t)fr->bytes : sizeof b);
	uint64_t frames = 0, trim = 0;
	bool header = false; /* the first frame holds a header, not audio */
	size_t x = 4 + (fr->crc ? 2 : 0) + (fr->mpeg1 ? (fr->channels == 1 ? 17 : 32) : (fr->channels == 1 ? 9 : 17));
	if (fr->layer == 3 && x + 8 <= n && (memcmp(b + x, "Xing", 4) == 0 || memcmp(b + x, "Info", 4) == 0)) {
		header = true;
		uint32_t flags = be32(b + x + 4);
		size_t p = x + 8;
		if ((flags & 1) && p + 4 <= n)
			frames = be32(b + p);
		p += (flags & 1 ? 4 : 0) + (flags & 2 ? 4 : 0) + (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
		if (p + 36 <= n && b[p] != 0) { /* a LAME header: 12-bit delay and padding at 21 */
			uint32_t delay = (uint32_t)b[p + 21] << 4 | b[p + 22] >> 4;
			uint32_t padding = (uint32_t)(b[p + 22] & 0x0f) << 8 | b[p + 23];
			/* dr_mp3 adds the decoder's 529-frame delay to both, and drops a
			 * padding that comes out negative */
			trim = delay + 529 + (padding > 529 ? padding - 529 : 0);
		}
	} else if (36 + 18 <= n && memcmp(b + 36, "VBRI", 4) == 0) {
		header = true;
		frames = be32(b + 36 + 14);
	}
	if (frames) {
		uint64_t pcm = frames * (uint64_t)fr->samples;
		pcm = pcm > trim ? pcm - trim : 0;
		return pcm * 1000 / fr->rate;
	}
	uint64_t start = at + (header ? (uint64_t)fr->bytes : 0);
	return start < end ? mpeg_sampled_ms(f, start, end, fr) : 0;
}

/* Read the ID3v2 tags at the start of the file (rarely more than one) into t.
 * Returns where they end, which is past size if the last one claims to. */
static uint64_t id3v2_read_leading(FILE *f, uint64_t size, media_tags_t *t) {
	uint64_t start = 0;
	for (int k = 0; k < ID3_LEADING_MAX; k++) {
		uint8_t h[10];
		uint64_t end;
		if (read_at(f, start, h, sizeof h) != sizeof h || !id3v2_read(f, start, size, h, t, &end))
			break;
		start = end;
	}
	return start;
}

/* Read the ID3v1 tag at the end of the file, which fills t in only when ID3v2
 * gave nothing. Returns where it starts, size without one. */
static uint64_t id3v1_read(FILE *f, uint64_t size, media_tags_t *t) {
	uint8_t v1[128];
	if (size < 128 || read_at(f, size - 128, v1, 128) != 128 || memcmp(v1, "TAG", 3) != 0)
		return size;
	if (!t->title[0] && !t->artist[0] && !t->album[0] && !t->album_artist[0] && !t->genre[0] && !t->track &&
		!t->disc && !t->year)
		id3v1_fill(v1, t);
	return size - 128;
}

static bool mp3_read_tags(FILE *f, uint64_t size, media_tags_t *t, char *err, size_t errlen) {
	/* ID3v2 tags at the start, then the audio, and an ID3v1 tag at the end */
	uint64_t start = id3v2_read_leading(f, size, t);
	uint64_t end = id3v1_read(f, size, t);
	uint64_t at;
	mpeg_frame_t fr;
	if (start >= end || !mpeg_find(f, start, end, &at, &fr)) {
		set_err(err, errlen, "no MPEG audio frames");
		return false;
	}
	t->rate = fr.rate;
	t->channels = fr.channels;
	t->duration_ms = mpeg_duration_ms(f, at, end, &fr);
	snprintf(t->codec, sizeof t->codec, "MP3");
	return true;
}

/* --- raw AAC --------------------------------------------------------------- */

/* The tags an MP3 may have, and the format from the decoder's own open: only
 * decoding the first frame tells HE-AAC (and its rate and channels) from
 * AAC-LC, and the length takes the decoder's walk over the file. Not with
 * text_only. */
static bool adts_read_tags(const char *path, FILE *f, uint64_t size, media_tags_t *t, bool text_only, char *err,
						   size_t errlen) {
	id3v2_read_leading(f, size, t);
	id3v1_read(f, size, t);
	snprintf(t->codec, sizeof t->codec, "AAC");
	if (text_only)
		return true;
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, errlen);
	if (!d)
		return false;
	decoder_close(d);
	t->rate = fmt.rate;
	t->channels = fmt.channels;
	t->duration_ms = fmt.total_frames * 1000 / fmt.rate;
	return true;
}

/* --- WAV ------------------------------------------------------------------- */

/* The format from the decoder's own parse; WAV carries no tags we read. */
static bool wav_read_tags(const char *path, media_tags_t *t, char *err, size_t errlen) {
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, errlen);
	if (!d)
		return false;
	decoder_close(d);
	t->rate = fmt.rate;
	t->channels = fmt.channels;
	t->bits = fmt.bits;
	if (fmt.rate)
		t->duration_ms = fmt.total_frames * 1000 / fmt.rate;
	snprintf(t->codec, sizeof t->codec, "WAV");
	return true;
}

/* --- AIFF ------------------------------------------------------------------ */

/* The ID3v2 tag in an AIFF's 'ID3 ' (or 'id3 ') chunk, through the same
 * reader as MP3's. False only when the file is not a FORM or a chunk header
 * cannot be read; a chunk whose size runs past the end ends the walk, which
 * is true (with no tag, unless one came before it). */
static bool aiff_read_id3(FILE *f, uint64_t size, media_tags_t *t) {
	uint8_t h[12];
	if (read_at(f, 0, h, 12) != 12 || memcmp(h, "FORM", 4) != 0)
		return false;
	uint64_t pos = 12;
	while (pos <= size && size - pos >= 8) {
		uint8_t ch[8];
		if (read_at(f, pos, ch, 8) != 8)
			return false;
		uint64_t n = be32(ch + 4);
		pos += 8;
		if ((memcmp(ch, "ID3 ", 4) == 0 || memcmp(ch, "id3 ", 4) == 0) && n >= 10 && n <= size - pos) {
			uint8_t tag[10];
			uint64_t end;
			if (read_at(f, pos, tag, 10) == 10 && id3v2_read(f, pos, pos + n, tag, t, &end))
				return true;
		}
		pos += n + (n & 1);
	}
	return true;
}

/* The format from the decoder's own parse, then the ID3 chunk's tags. */
static bool aiff_read_tags(const char *path, FILE *f, uint64_t size, media_tags_t *t, char *err, size_t errlen) {
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, errlen);
	if (!d)
		return false;
	decoder_close(d);
	t->rate = fmt.rate;
	t->channels = fmt.channels;
	t->bits = fmt.bits;
	if (fmt.rate)
		t->duration_ms = fmt.total_frames * 1000 / fmt.rate;
	snprintf(t->codec, sizeof t->codec, "AIFF");
	aiff_read_id3(f, size, t); /* a damaged tag leaves the format */
	return true;
}

/* --- DSF and DFF ----------------------------------------------------------- */

/* The facts from the decoder's own header parse, and a DSF's ID3v2 tag at its
 * metadata pointer. A tag that runs past the end of the file (the tag is a
 * DSF's tail, which an interrupted copy cuts) keeps its whole text frames but
 * gives no gain, as tags_read_gain refuses it. DFF's tags are not read. */
static bool dsd_read_tags(FILE *f, uint64_t size, media_tags_t *t, char *err, size_t errlen) {
	dsd_info_t in;
	if (!dsd_probe(f, size, &in, err, errlen))
		return false;
	t->rate = in.rate;
	t->channels = in.channels;
	t->bits = 1;
	t->duration_ms = in.samples * 1000 / in.rate;
	snprintf(t->codec, sizeof t->codec, "DSD");
	uint8_t h[10];
	uint64_t end;
	if (in.meta_off && read_at(f, in.meta_off, h, sizeof h) == sizeof h &&
		id3v2_read(f, in.meta_off, size, h, t, &end) && end > size)
		t->gain = media_gain_unknown();
	return true;
}

/* --------------------------------------------------------------------------- */

/* tags_read, or tags_read_text (text_only), with lyrics captured into it when lyrics is not NULL (tags_read_lyrics). */
static bool read_tags(const char *path, media_tags_t *t, bool text_only, struct tags_lyrics *lyrics, char *err,
					  size_t errlen) {
	memset(t, 0, sizeof *t);
	t->gain = media_gain_unknown();
	t->lyrics = lyrics;
	set_err(err, errlen, "");
	media_kind_t kind = path ? media_kind_of(path) : MEDIA_NONE;
	if (kind == MEDIA_NONE) {
		set_err(err, errlen, "unsupported");
		return false;
	}
	bool ok;
	off_t size = -1;
	uint64_t skipped = 0; /* an Ogg's comments too long to read: not audio */
	if (kind == MEDIA_WAV) {
		ok = wav_read_tags(path, t, err, errlen);
	} else {
		FILE *f = fopen(path, "rb");
		if (!f) {
			set_err(err, errlen, strerror(errno));
			return false;
		}
		/* A buffer of our own size: glibc's is st_blksize, which an exFAT
		 * card gives as its cluster size (often 128 KiB), and it is filled
		 * whole at every seek out of it. The size is the file's, not a seek
		 * to the end (which glibc would fill the buffer at, too). */
		char iobuf[TAGS_IOBUF];
		setvbuf(f, iobuf, _IOFBF, sizeof iobuf);
		struct stat st;
		if (fstat(fileno(f), &st) == 0)
			size = st.st_size;
		if (size < 0) {
			set_err(err, errlen, strerror(errno));
			fclose(f);
			return false;
		}
		if (kind == MEDIA_OPUS)
			ok = opus_read_tags(f, t, &skipped, err, errlen);
		else if (kind == MEDIA_MP4)
			ok = mp4_read_tags(f, t, err, errlen);
		else if (kind == MEDIA_VORBIS)
			ok = vorbis_read_tags(f, t, &skipped, err, errlen);
		else if (kind == MEDIA_FLAC)
			ok = flac_read_tags(f, (uint64_t)size, t, err, errlen);
		else if (kind == MEDIA_AIFF)
			ok = aiff_read_tags(path, f, (uint64_t)size, t, err, errlen);
		else if (kind == MEDIA_DSF || kind == MEDIA_DFF)
			ok = dsd_read_tags(f, (uint64_t)size, t, err, errlen);
		else if (kind == MEDIA_ADTS)
			ok = adts_read_tags(path, f, (uint64_t)size, t, text_only, err, errlen);
		else
			ok = mp3_read_tags(f, (uint64_t)size, t, err, errlen);
		fclose(f);
	}
	if (!ok) {
		memset(t, 0, sizeof *t);
		t->gain = media_gain_unknown();
		return false;
	}
	/* The thumbnailer reads the cover by offset: one that runs past the end
	 * of the file is dropped, whichever reader found it. (A WAV, size -1,
	 * has none.) */
	if (t->cover_length && (size < 0 || t->cover_offset + t->cover_length > (uint64_t)size)) {
		t->cover_offset = 0;
		t->cover_length = 0;
		t->cover_mime[0] = '\0';
	}
	/* (bits 0: a lossy codec) The embedded cover is not audio: counted, a
	 * 300 KB cover would add 10 kbps to a 4-minute track. An Ogg's is not
	 * extracted (cover_length 0) but skipped. */
	uint64_t not_audio = t->cover_length + skipped;
	if (!t->bits && t->duration_ms && size > 0 && (uint64_t)size > not_audio) {
		uint64_t kbps = ((uint64_t)size - not_audio) * 8 / t->duration_ms;
		t->kbps = kbps > UINT32_MAX ? UINT32_MAX : (uint32_t)kbps;
	}
	if (!t->title[0]) {
		tags_title_from_name(path, t->title, sizeof t->title);
		t->title_from_name = true;
	}
	tags_series_finish(t);
	t->lyrics = NULL;
	return true;
}

bool tags_read(const char *path, media_tags_t *t, char *err, size_t errlen) {
	return read_tags(path, t, false, NULL, err, errlen);
}

bool tags_read_text(const char *path, media_tags_t *t, char *err, size_t errlen) {
	return read_tags(path, t, true, NULL, err, errlen);
}

/* The .lrc beside path, open: the path with its extension replaced (or ".lrc" added when it has none), the
 * extension in any case. ".lrc" is tried first, which on exFAT matches any case at once; elsewhere the folder is
 * looked through. NULL when there is none. */
static FILE *lrc_open(const char *path) {
	const char *ext = extension(path);
	size_t stem = ext ? (size_t)(ext - 1 - path) : strlen(path);
	char p[4096];
	if (stem + 5 > sizeof p)
		return NULL;
	snprintf(p, sizeof p, "%.*s.lrc", (int)stem, path);
	FILE *f = fopen(p, "rb");
	if (f || errno != ENOENT)
		return f;
	const char *slash = strrchr(path, '/'); /* (the extension has none) */
	const char *name = slash ? slash + 1 : path;
	size_t nlen = stem - (size_t)(name - path);
	if (slash)
		snprintf(p, sizeof p, "%.*s", (int)(slash - path) + 1, path);
	else
		snprintf(p, sizeof p, ".");
	DIR *d = opendir(p);
	if (!d)
		return NULL;
	size_t dlen = strlen(p);
	struct dirent *e;
	while (!f && (e = readdir(d)) != NULL) {
		if (strlen(e->d_name) == nlen + 4 && memcmp(e->d_name, name, nlen) == 0 && e->d_name[nlen] == '.' &&
			strcasecmp(e->d_name + nlen + 1, "lrc") == 0 && dlen + nlen + 4 < sizeof p - 1) {
			snprintf(p + dlen, sizeof p - dlen, "%s%s", slash ? "" : "/", e->d_name);
			f = fopen(p, "rb");
		}
	}
	closedir(d);
	return f;
}

bool tags_lrc_beside(const char *path) {
	if (!path || decoder_source_path(path))
		return false;
	FILE *f = lrc_open(path);
	if (f)
		fclose(f);
	return f != NULL;
}

/* The text of the .lrc beside path into *text (malloc'd): UTF-16 after its byte order mark (either order), UTF-8
 * with one skipped, else Latin-1 when it is not valid UTF-8. False when there is none, or it holds no text. */
static bool lrc_read(const char *path, char **text) {
	FILE *f = lrc_open(path);
	if (!f)
		return false;
	/* LRC_MAX_BYTES of ASCII take twice that in UTF-16 (and the mark); in UTF-8, one byte more tells a cut */
	uint8_t *raw = malloc(LYRICS_RAW_MAX);
	char *out = malloc(LRC_MAX_BYTES + 1);
	size_t n = raw ? fread(raw, 1, LYRICS_RAW_MAX, f) : 0;
	fclose(f);
	if (raw && out) {
		if (n >= 2 && ((raw[0] == 0xff && raw[1] == 0xfe) || (raw[0] == 0xfe && raw[1] == 0xff))) {
			lyrics_decode(raw, n, LYRICS_UTF16, false, out, LRC_MAX_BYTES + 1); /* (cut on a whole character) */
		} else {
			size_t bom = n >= 3 && memcmp(raw, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
			size_t len = n - bom;
			bool cut = len > LRC_MAX_BYTES;
			lyrics_decode(raw + bom, cut ? LRC_MAX_BYTES : len, LYRICS_LATIN1, cut, out, LRC_MAX_BYTES + 1);
		}
	}
	free(raw);
	if (!out || !raw || !out[0]) {
		free(out);
		return false;
	}
	*text = out;
	return true;
}

bool tags_read_lyrics(const char *path, char **text) {
	if (!text)
		return false;
	*text = NULL;
	if (!path || decoder_source_path(path)) /* (a streamed track has no file, nor one beside it) */
		return false;
	if (lrc_read(path, text))
		return true;
	/* the tag, through tags_read's walks; none from a file tags_read refuses (as has_lyrics) */
	struct tags_lyrics cap = {NULL, 0};
	media_tags_t t;
	if (!read_tags(path, &t, true, &cap, NULL, 0)) {
		free(cap.text);
		return false;
	}
	*text = cap.text;
	return *text != NULL;
}

static bool flac_read_gain(FILE *f, uint64_t size, media_tags_t *t) {
	uint64_t start = tags_flac_start(f);
	return start != UINT64_MAX && flac_walk(f, start, size, t, true);
}

bool tags_read_gain(const char *path, media_gain_t *g) {
	if (!g)
		return false;
	*g = media_gain_unknown();
	/* A streamed track's are its source's (the helper's normalisation). */
	const decoder_source_t *src = decoder_source_for(path);
	if (src)
		return src->gain && src->gain(path, g);
	media_kind_t kind = media_kind_of(path);
	if (kind == MEDIA_NONE)
		return false;
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	char iobuf[TAGS_IOBUF];
	setvbuf(f, iobuf, _IOFBF, sizeof iobuf);
	media_tags_t t = {0};
	t.gain = media_gain_unknown();
	struct stat st;
	bool ok = fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode);
	if (ok && kind == MEDIA_FLAC)
		ok = flac_read_gain(f, (uint64_t)st.st_size, &t);
	else if (ok && kind == MEDIA_VORBIS)
		ok = ogg_read_comments(f, "\x03vorbis", 7, ogg_comment_cb, &t, NULL);
	else if (ok && kind == MEDIA_OPUS)
		ok = opus_read_comments(f, &t, NULL);
	else if (ok && kind == MEDIA_MP4)
		ok = mp4_read_gain(f, &t.gain);
	else if (ok && kind == MEDIA_AIFF)
		ok = aiff_read_id3(f, (uint64_t)st.st_size, &t);
	else if (ok && (kind == MEDIA_MP3 || kind == MEDIA_ADTS)) {
		/* a tag that claims to end past the file is a failure */
		ok = id3v2_read_leading(f, (uint64_t)st.st_size, &t) <= (uint64_t)st.st_size;
	} else if (ok && kind == MEDIA_DSF) {
		/* the ID3v2 tag at the metadata pointer; one that claims to end past
		 * the file is a failure, as in an MP3 */
		dsd_info_t in;
		uint8_t h[10];
		uint64_t end = 0;
		ok = dsd_probe(f, (uint64_t)st.st_size, &in, NULL, 0);
		if (ok && in.meta_off && read_at(f, in.meta_off, h, sizeof h) == sizeof h &&
			id3v2_read(f, in.meta_off, (uint64_t)st.st_size, h, &t, &end))
			ok = end <= (uint64_t)st.st_size;
	}
	/* (a DFF's tags are not read: its gain is unknown) */
	ok = ok && !ferror(f);
	fclose(f);
	if (ok)
		*g = t.gain;
	return ok;
}

/* ID3v1's genres, with Winamp's extensions. */
static const char *const ID3V1_GENRES[] = {
	"Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal",
	"New Age", "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial",
	"Alternative", "Ska", "Death Metal", "Pranks", "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal",
	"Jazz+Funk", "Fusion", "Trance", "Classical", "Instrumental", "Acid", "House", "Game", "Sound Clip",
	"Gospel", "Noise", "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop",
	"Instrumental Rock", "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk",
	"Eurodance", "Dream", "Southern Rock", "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap", "Pop/Funk",
	"Jungle", "Native American", "Cabaret", "New Wave", "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi",
	"Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock",
	/* 80: Winamp */
	"Folk", "Folk-Rock", "National Folk", "Swing", "Fast Fusion", "Bebop", "Latin", "Revival", "Celtic",
	"Bluegrass", "Avantgarde", "Gothic Rock", "Progressive Rock", "Psychedelic Rock", "Symphonic Rock",
	"Slow Rock", "Big Band", "Chorus", "Easy Listening", "Acoustic", "Humour", "Speech", "Chanson", "Opera",
	"Chamber Music", "Sonata", "Symphony", "Booty Bass", "Primus", "Porn Groove", "Satire", "Slow Jam", "Club",
	"Tango", "Samba", "Folklore", "Ballad", "Power Ballad", "Rhythmic Soul", "Freestyle", "Duet", "Punk Rock",
	"Drum Solo", "A Cappella", "Euro-House", "Dance Hall", "Goa", "Drum & Bass", "Club-House", "Hardcore",
	"Terror", "Indie", "BritPop", "Afro-Punk", "Polsk Punk", "Beat", "Christian Gangsta Rap", "Heavy Metal",
	"Black Metal", "Crossover", "Contemporary Christian", "Christian Rock", "Merengue", "Salsa",
	"Thrash Metal", "Anime", "JPop", "Synthpop",
	/* 148: Winamp 5.6 */
	"Abstract", "Art Rock", "Baroque", "Bhangra", "Big Beat", "Breakbeat", "Chillout", "Downtempo", "Dub",
	"EBM", "Eclectic", "Electro", "Electroclash", "Emo", "Experimental", "Garage", "Global", "IDM",
	"Illbient", "Industro-Goth", "Jam Band", "Krautrock", "Leftfield", "Lounge", "Math Rock", "New Romantic",
	"Nu-Breakz", "Post-Punk", "Post-Rock", "Psytrance", "Shoegaze", "Space Rock", "Trop Rock", "World Music",
	"Neoclassical", "Audiobook", "Audio Theatre", "Neue Deutsche Welle", "Podcast", "Indie Rock", "G-Funk",
	"Dubstep", "Garage Rock", "Psybient",
};
_Static_assert(sizeof ID3V1_GENRES / sizeof *ID3V1_GENRES == 192, "ID3v1 genres 0-191");

const char *tags_id3v1_genre(unsigned i) {
	return i < sizeof ID3V1_GENRES / sizeof *ID3V1_GENRES ? ID3V1_GENRES[i] : NULL;
}

static int cmp_chap(const void *a, const void *b) {
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return x < y ? -1 : x > y;
}

size_t tags_id3_chapters(FILE *f, uint32_t rate, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	struct stat st;
	if (fstat(fileno(f), &st) != 0 || st.st_size < 0)
		return 0;
	struct id3_chaps c = {0};
	uint64_t start = 0;
	for (int k = 0; k < ID3_LEADING_MAX; k++) {
		uint8_t h[10];
		uint64_t end;
		if (read_at(f, start, h, sizeof h) != sizeof h ||
			!id3v2_read_chaps(f, start, (uint64_t)st.st_size, h, NULL, &end, &c))
			break;
		start = end;
	}
	/* (each entry starts with its time, so cmp_chap compares them as entries) */
	if (c.n > 1)
		qsort(c.v, c.n, sizeof *c.v, cmp_chap);
	for (size_t i = 0; i < c.n && i < cap; i++) {
		if (start_frames)
			start_frames[i] = ((uint64_t)c.v[i].ms * rate + 500) / 1000;
		if (titles)
			memcpy(titles[i], c.v[i].title, sizeof titles[i]);
	}
	size_t n = c.n;
	free(c.v);
	return n;
}
