#include "src/decoders/decoder_priv.h"

#include "dr_mp3.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MP3_CHUNK_FRAMES 1024
/* Seek points the table holds; at least half are used. They are spread evenly
 * over the track, so a seek decodes at most one spacing (about 0.2 s of a 4
 * minute track, 3.3 s of a 1 hour one) after the nearest point. 24 bytes each. */
#define MP3_SEEK_POINTS 2048

typedef enum { CBR_UNKNOWN, CBR_YES, CBR_NO } cbr_t;

typedef struct {
	drmp3 mp3;
	FILE *file;
	drmp3_seek_point *points; /* owned here: dr_mp3 never frees a bound table */
	bool table_tried;
	/* Constant bitrate (mp3_cbr_detect): MP3 frame j starts about start +
	 * j * num / den bytes in, its header's second byte h1 and its third's
	 * bitrate and rate bits h2. */
	cbr_t cbr;
	uint64_t cbr_start, cbr_num, cbr_den;
	uint64_t cbr_end; /* just past the audio: the file's size less any tags at its end */
	uint32_t cbr_spf;
	uint8_t cbr_h1, cbr_h2;
	drmp3_seek_point cbr_point; /* bound only while landing on it */
	uint64_t pos;    /* the next frame a read returns; meaningful while pos_known */
	bool pos_known;
	bool force_landing_failure; /* test hook */
} mp3_t;

static size_t mp3_read_cb(void *ud, void *buf, size_t n) {
	return fread(buf, 1, n, (FILE *)ud);
}

static drmp3_bool32 mp3_seek_cb(void *ud, int offset, drmp3_seek_origin origin) {
	int whence = origin == DRMP3_SEEK_SET ? SEEK_SET : origin == DRMP3_SEEK_CUR ? SEEK_CUR : SEEK_END;
	return fseeko((FILE *)ud, offset, whence) == 0;
}

static drmp3_bool32 mp3_tell_cb(void *ud, drmp3_int64 *cursor) {
	off_t p = ftello((FILE *)ud);
	if (p < 0)
		return DRMP3_FALSE;
	*cursor = p;
	return DRMP3_TRUE;
}

static uint64_t mp3_measure(mp3_t *m);

static void *mp3_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	mp3_t *m = calloc(1, sizeof *m);
	if (!m) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	m->file = f;
	m->pos_known = true;
	drmp3 *mp3 = &m->mp3;
	/* Live: nothing to move in. dr_mp3 then looks for no end tags, reads past
	 * an ID3v2 tag, and, finding none, loses the 10 bytes it looked at (so at
	 * most the first frame) and syncs on the next. */
	if (!drmp3_init(mp3, mp3_read_cb, live ? NULL : mp3_seek_cb, live ? NULL : mp3_tell_cb, NULL, f, NULL)) {
		decoder_set_err(err, errlen, "not a valid MP3 file");
		free(m);
		return NULL;
	}
	if (mp3->channels < 1 || mp3->channels > 2) {
		decoder_set_err(err, errlen, "unsupported MP3 format");
		drmp3_uninit(mp3);
		free(m);
		return NULL;
	}
	/* Live: a Xing header at the start (a station relaying a file) is not the
	 * stream's length, and there is no gapless trim. */
	if (live) {
		mp3->totalPCMFrameCount = DRMP3_UINT64_MAX;
		mp3->delayInPCMFrames = mp3->paddingInPCMFrames = 0;
	}
	fmt->rate = mp3->sampleRate;
	fmt->channels = (uint8_t)mp3->channels;
	fmt->bits = 16;
	/* Known when the LAME/Xing header gives a length, and else when a few
	 * short reads can tell (mp3_measure): counting frames otherwise means
	 * scanning the whole file, too slow for opening a track. (The seek table
	 * scan below also counts them, but it runs on the first seek, after the
	 * format has been reported.) */
	if (mp3->totalPCMFrameCount != DRMP3_UINT64_MAX)
		fmt->total_frames = drmp3_get_pcm_frame_count(mp3);
	else
		fmt->total_frames = live ? 0 : mp3_measure(m);
	return m;
}

static long mp3_read(void *impl, int32_t *out, long frames) {
	drmp3 *mp3 = &((mp3_t *)impl)->mp3;
	int16_t tmp[MP3_CHUNK_FRAMES * 2];
	long done = 0;
	while (done < frames) {
		long want = frames - done;
		if (want > MP3_CHUNK_FRAMES)
			want = MP3_CHUNK_FRAMES;
		long got = (long)drmp3_read_pcm_frames_s16(mp3, (drmp3_uint64)want, tmp);
		long n = got * (long)mp3->channels;
		for (long i = 0; i < n; i++)
			out[done * (long)mp3->channels + i] = (int32_t)((uint32_t)(int32_t)tmp[i] << 16);
		done += got;
		if (got < want)
			break;
	}
	((mp3_t *)impl)->pos += (uint64_t)done;
	return done;
}

/* Without a seek table dr_mp3 seeks backwards by restarting at the start of
 * the file and decoding up to the target, which on the R1 (MP3 decodes at
 * roughly 20x real time) makes a resume at 3:20 take 10 s. The table is built
 * lazily, on the first seek that needs it (see mp3_wants_table): most tracks
 * are never seeked, and the scan reads the whole file though it only parses
 * frame headers. Returns false if the stream failed while scanning; a table
 * that cannot be built just leaves seeks on the slow path. */
static bool mp3_build_table(mp3_t *m) {
	m->table_tried = true;
	/* The scan leaves the decoder at the beginning: go there first, as a seek
	 * does. */
	if (!drmp3_seek_to_pcm_frame(&m->mp3, 0))
		return !ferror(m->file);
	drmp3_seek_point *pts = malloc(MP3_SEEK_POINTS * sizeof *pts);
	if (!pts)
		return true;
	uint32_t n = ferror(m->file) ? 0 : dec_mp3_scan_points(&m->mp3, pts, MP3_SEEK_POINTS);
	if (!n || ferror(m->file) || !drmp3_bind_seek_table(&m->mp3, n, pts)) {
		free(pts);
		/* A read error may have cut the scan short: do not trust a table from it. */
		if (ferror(m->file)) {
			m->table_tried = false;
			return false;
		}
		return true;
	}
	m->points = pts;
	return true;
}

/* --- seeking ------------------------------------------------------------- */

/* dr_mp3 lands on a seek point by decoding the 2 MP3 frames from the point's
 * byte position, throwing away the first and keeping the second as its
 * current frame, and assumes that it has therefore advanced exactly 2 frames.
 * But after the reset the first decode has an empty bit reservoir, and a
 * layer III frame that needs bytes from the reservoir (nearly every frame in
 * a CBR/VBR file) is silently dropped: the decoder moves on to the next
 * frame, and ends up one (rarely more) MP3 frames later than it believes. So
 * after landing, the number of frames it really consumed is counted from the
 * byte position it stopped at, by walking the frame headers from the point. */

bool mpeg_frame_parse(const uint8_t *h, mpeg_frame_t *fr) {
	static const uint16_t br[2][3][15] = {
		{{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448}, /* MPEG 1 layer 1 */
		 {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384}, /* layer 2 */
		 {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}}, /* layer 3 */
		{{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256}, /* MPEG 2, 2.5 layer 1 */
		 {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}, /* layers 2 and 3 */
		 {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}}};
	static const uint16_t sr[3] = {44100, 48000, 32000};
	int version = (h[1] >> 3) & 3, lay = 4 - ((h[1] >> 1) & 3);
	int bi = h[2] >> 4, si = (h[2] >> 2) & 3, pad = (h[2] >> 1) & 1;
	if (h[0] != 0xff || (h[1] & 0xe0) != 0xe0 || version == 1 || lay == 4 || bi == 0 || bi == 15 || si == 3)
		return false;
	int mpeg1 = version == 3;
	int rate = sr[si] >> (version == 2 ? 1 : version == 0 ? 2 : 0);
	int kbps = br[!mpeg1][lay - 1][bi];
	fr->layer = lay;
	fr->mpeg1 = mpeg1;
	fr->crc = !(h[1] & 1);
	fr->channels = (h[3] >> 6) == 3 ? 1 : 2;
	fr->rate = (uint32_t)rate;
	fr->kbps = (uint32_t)kbps;
	fr->samples = lay == 1 ? 384 : (lay == 3 && !mpeg1) ? 576 : 1152;
	fr->bytes = lay == 1 ? (12 * kbps * 1000 / rate + pad) * 4 : (lay == 3 && !mpeg1 ? 72 : 144) * kbps * 1000 / rate + pad;
	return true;
}

/* The layer, PCM frames per MP3 frame and bytes per MP3 frame of the header
 * at h. False for anything not a fixed-rate frame. */
static bool mp3_frame_layout(const uint8_t *h, int *layer, int *samples, int *bytes) {
	mpeg_frame_t fr;
	if (!mpeg_frame_parse(h, &fr))
		return false;
	*layer = fr.layer;
	*samples = fr.samples;
	*bytes = fr.bytes;
	return true;
}

/* Read the 4-byte header at file offset `pos`. dr_mp3 still holds the bytes it
 * consumed while landing (it only compacts its buffer near the end of the
 * file), so that is tried first: going back to the file costs a stdio buffer
 * refill. *moved says the file position was changed and needs restoring. */
static bool mp3_peek_header(mp3_t *m, uint64_t cursor, uint64_t pos, uint8_t *h, bool *moved) {
	drmp3 *mp3 = &m->mp3;
	uint64_t base = cursor - mp3->dataConsumed; /* file offset of mp3->pData[0] */
	if (mp3->pData && pos >= base && pos + 4 <= base + mp3->dataConsumed + mp3->dataSize) {
		memcpy(h, mp3->pData + (pos - base), 4);
		return true;
	}
	*moved = true;
	return fseeko(m->file, (off_t)pos, SEEK_SET) == 0 && fread(h, 1, 4, m->file) == 4;
}

/* Land on the last of the n points (the table bound in dr_mp3) at or before
 * `want` (raw stream frames) and return in *at the raw frame the decoder is
 * really at, which is also made dr_mp3's idea of the current frame. False if
 * no point suits or the count is uncertain. */
static bool mp3_land(mp3_t *m, const drmp3_seek_point *points, drmp3_uint32 n, uint64_t want, uint64_t *at) {
	drmp3 *mp3 = &m->mp3;
	drmp3_uint32 idx = 0;
	if (n == 0 || want < points[0].pcmFrameIndex)
		return false;
	while (idx + 1 < n && points[idx + 1].pcmFrameIndex <= want)
		idx++;
	const drmp3_seek_point *p = &points[idx];
	if (p->mp3FramesToDiscard != 2) /* DRMP3_SEEK_LEADING_MP3_FRAMES */
		return false;
	/* Reads skip the encoder delay, which would shift the frames it consumes
	 * after landing, so keep the landing frame clear of it. */
	if (p->pcmFrameIndex - p->pcmFramesToDiscard < mp3->delayInPCMFrames)
		return false;
	if (!drmp3_seek_to_pcm_frame(mp3, p->pcmFrameIndex))
		return false;
	if (m->force_landing_failure) /* test hook: the decoder has moved, the landing is refused */
		return false;
	uint64_t cursor = mp3->streamCursor - mp3->dataSize; /* just past the frames consumed */
	off_t save = ftello(m->file);
	bool moved = false;
	uint8_t h[4];
	int layer = 0, spf = 0, bytes = 0, frames = 0;
	uint64_t pos = p->seekPosInBytes;
	bool ok = save >= 0 && mp3_peek_header(m, cursor, pos, h, &moved) && mp3_frame_layout(h, &layer, &spf, &bytes);
	while (ok && layer == 3 && pos < cursor && frames < 16) {
		ok = mp3_peek_header(m, cursor, pos, h, &moved) && mp3_frame_layout(h, &layer, &spf, &bytes);
		pos += (uint64_t)bytes;
		frames++;
	}
	/* With no drops dr_mp3 consumes the 2 leading frames, then reads
	 * pcmFramesToDiscard frames on from the start of the second one. */
	int expected = ok ? 1 + (p->pcmFramesToDiscard + spf - 1) / spf : 2;
	if (expected < 2)
		expected = 2;
	if (ok && layer != 3) /* no bit reservoir, so no frame is dropped */
		frames = expected;
	else
		ok = ok && pos == cursor;
	ok = ok && frames >= expected;
	if (moved && fseeko(m->file, save, SEEK_SET) != 0)
		return false;
	if (!ok)
		return false;
	*at = p->pcmFrameIndex + (uint64_t)(frames - expected) * (uint64_t)spf;
	mp3->currentPCMFrame = *at;
	return true;
}

/* PCM frames decoded and thrown away after landing on a seek point, so the
 * decoder's overlap and filter state is rebuilt before the target (about
 * 0.2 s at 44.1 kHz; a few milliseconds of decoding). */
#define MP3_SEEK_WARMUP_FRAMES 8192
#define MP3_SEEK_MIN_WARMUP_FRAMES 4096

static bool mp3_skip(drmp3 *mp3, uint64_t frames) {
	return drmp3_read_pcm_frames_s16(mp3, frames, NULL) == frames;
}

/* What a seek costs without the table, and when the table is worth building.
 * Seconds of 30 s are the line: the scan that builds it reads the whole file,
 * which beats decoding 30 s but not more.
 *   forward by up to 30 s   decode on from the current position
 *   backward, target within the first 30 s   restart at 0 and decode up
 *   anything else   build the table once and land on it
 * Resuming from a pause is a seek back of up to half a second, which late in a
 * long track must therefore take the table, not a decode from the start. */
#define MP3_NEAR_SECONDS 30

static bool mp3_decode_on(const mp3_t *m, uint64_t frame) {
	return m->pos_known && frame >= m->pos && frame - m->pos <= (uint64_t)MP3_NEAR_SECONDS * m->mp3.sampleRate;
}

static bool mp3_wants_table(const mp3_t *m, uint64_t frame) {
	if (m->table_tried || mp3_decode_on(m, frame))
		return false;
	return frame > (uint64_t)MP3_NEAR_SECONDS * m->mp3.sampleRate || (m->pos_known && frame > m->pos);
}

/* --- constant bitrate ------------------------------------------------------ */

/* A constant-bitrate file needs no table, which on the R1 costs a read of
 * the whole file (13-14 s for an hour-long 320k podcast, when it took two):
 * MP3 frame j starts at the first frame plus j frame sizes (to within a byte, as frames at
 * 44.1 kHz carry a padding byte now and then to hold the bitrate), so the seek
 * point for any frame is found by reading a few bytes where it should be.
 *
 * dr_mp3 marks a file with a LAME Info header CBR and one with a Xing header
 * VBR, but many podcast hosts write neither. So a file without a Xing header
 * is taken as CBR when frames with the first frame's bitrate sit on that grid
 * at CBR_PROBES places. A landing that then
 * finds no frame where the grid puts one (bitrate changes later on) gives up
 * on CBR and builds the table after all. */

#define CBR_SLACK 1 /* bytes either side of the grid a frame may start: a loud passage in a VBR file can shift all that
					   * follows by almost a whole number of frames */
#define CBR_PROBES 15 /* places looked at, evenly spread */
#define CBR_CHAIN 4 /* frames in a row that make the first frame */
#define CBR_SCAN_BYTES 16384 /* searched for the first frame */
#define CBR_MAX_FRAME 1730 /* bytes in the largest MPEG audio frame (layer II, 384k at 32 kHz) */

/* `n` bytes at file offset `off` into buf: the count read (short at the end).
 * A file is read with pread, past stdio, whose buffer a seek would refill
 * (64 KiB each time, for a few bytes); other streams through stdio. */
static size_t mp3_read_at(mp3_t *m, uint64_t off, uint8_t *buf, size_t n) {
	int fd = fileno(m->file);
	if (fd >= 0) {
		ssize_t got = pread(fd, buf, n, (off_t)off);
		return got > 0 ? (size_t)got : 0;
	}
	if (fseeko(m->file, (off_t)off, SEEK_SET) != 0)
		return 0;
	return fread(buf, 1, n, m->file);
}

static bool cbr_header(const mp3_t *m, const uint8_t *h) {
	return h[0] == 0xff && h[1] == m->cbr_h1 && (h[2] & 0xfc) == m->cbr_h2;
}

/* True when a frame with the file's header starts at buf[p], and another right after it (both within n bytes). */
static bool cbr_frame_pair(const mp3_t *m, const uint8_t *buf, size_t n, size_t p) {
	mpeg_frame_t fr;
	if (p + 4 > n || !cbr_header(m, buf + p) || !mpeg_frame_parse(buf + p, &fr))
		return false;
	size_t next = p + (size_t)fr.bytes;
	return next + 4 <= n && cbr_header(m, buf + next);
}

/* The byte offset of MP3 frame j: 1 found (*off), 0 no frame where the grid puts it, -1 the stream failed. */
static int mp3_cbr_find(mp3_t *m, uint64_t j, uint64_t *off) {
	uint8_t buf[2 * CBR_SLACK + CBR_MAX_FRAME + 4];
	uint64_t est = m->cbr_start + j * m->cbr_num / m->cbr_den;
	uint64_t from = est > m->cbr_start + CBR_SLACK ? est - CBR_SLACK : m->cbr_start;
	size_t n = mp3_read_at(m, from, buf, sizeof buf);
	if (ferror(m->file))
		return -1;
	size_t best = SIZE_MAX;
	uint64_t best_dist = UINT64_MAX;
	for (size_t p = 0; p <= 2 * CBR_SLACK && p < n; p++) {
		uint64_t at = from + p, dist = at > est ? at - est : est - at;
		if (dist <= CBR_SLACK && dist < best_dist && cbr_frame_pair(m, buf, n, p)) {
			best = p;
			best_dist = dist;
		}
	}
	if (best == SIZE_MAX)
		return 0;
	*off = from + best;
	return 1;
}

/* Where an APE tag at the end of the file (size bytes), or right before an ID3v1 tag there, starts; without one, size. */
static uint64_t mp3_ape_start(mp3_t *m, uint64_t size) {
	uint8_t b[32];
	uint64_t end = size;
	if (end >= 128 && mp3_read_at(m, end - 128, b, 3) == 3 && memcmp(b, "TAG", 3) == 0)
		end -= 128;
	if (end < 32 || mp3_read_at(m, end - 32, b, 32) != 32 || memcmp(b, "APETAGEX", 8) != 0)
		return size;
	/* the items and the footer; a header, when there is one, is not counted */
	uint64_t tag = (uint64_t)b[12] | (uint64_t)b[13] << 8 | (uint64_t)b[14] << 16 | (uint64_t)b[15] << 24;
	tag += b[23] & 0x80 ? 32 : 0;
	return tag >= 32 && tag < end ? end - tag : size;
}

/* Whether the file is CBR (see above), setting the grid: 1 yes, 0 no, -1 the
 * stream failed. Leaves the file position anywhere: the caller lands or
 * builds the table next, and both seek. */
static int mp3_cbr_detect(mp3_t *m) {
	drmp3 *mp3 = &m->mp3;
	if (mp3->isVBR)
		return 0;
	uint8_t *buf = malloc(CBR_SCAN_BYTES);
	if (!buf)
		return 0;
	/* The first frame as dr_mp3 finds it from the start of the stream (past
	 * any ID3v2 tag and Info header, but not past junk after the tag): the
	 * first header that a run of headers of the same version, layer and rate
	 * follows. CBR needs the run to keep its bitrate too. */
	size_t n = mp3_read_at(m, mp3->streamStartOffset, buf, CBR_SCAN_BYTES);
	bool cbr = false;
	for (size_t p = 0; p + 4 <= n; p++) {
		mpeg_frame_t fr;
		if (!mpeg_frame_parse(buf + p, &fr))
			continue;
		size_t q = p;
		int run = 0;
		bool same_rate = true;
		for (mpeg_frame_t at = fr; run < CBR_CHAIN; run++) {
			size_t next = q + at.bytes;
			if (next + 4 > n || !mpeg_frame_parse(buf + next, &at) || buf[next + 1] != buf[p + 1] ||
			    (buf[next + 2] & 0x0c) != (buf[p + 2] & 0x0c))
				break;
			same_rate = same_rate && (buf[next + 2] & 0xf0) == (buf[p + 2] & 0xf0);
			q = next;
		}
		if (run < CBR_CHAIN)
			continue;
		cbr = same_rate;
		m->cbr_h1 = buf[p + 1];
		m->cbr_h2 = buf[p + 2] & 0xfc;
		m->cbr_start = mp3->streamStartOffset + p;
		m->cbr_spf = (uint32_t)fr.samples;
		m->cbr_num = (uint64_t)fr.samples * fr.kbps * 125; /* bytes per frame = samples / 8 * bits per second / rate */
		m->cbr_den = fr.rate;
		break;
	}
	free(buf);
	if (ferror(m->file))
		return -1;
	if (!cbr)
		return 0;
	struct stat st;
	off_t end = -1;
	if (fstat(fileno(m->file), &st) == 0)
		end = st.st_size;
	else if (fseeko(m->file, 0, SEEK_END) == 0)
		end = ftello(m->file);
	if (end < 0)
		return 0;
	/* dr_mp3 found any ID3v1 tag at the end, and stops before it; of an APE tag it knows only the footer's place, as it
	 * reads the size from the wrong bytes. */
	uint64_t audio = mp3_ape_start(m, (uint64_t)end);
	if (audio < mp3->streamLength && mp3->streamCursor <= audio)
		mp3->streamLength = audio; /* and it stops there, or the tag costs it the last frame */
	m->cbr_end = audio < mp3->streamLength ? audio : mp3->streamLength;
	if (m->cbr_end <= m->cbr_start)
		return 0;
	uint64_t frames = (m->cbr_end - m->cbr_start) * m->cbr_den / m->cbr_num;
	if (frames < 16)
		return 0;
	for (int q = 1; q <= CBR_PROBES; q++) {
		uint64_t off;
		int r = mp3_cbr_find(m, frames * (uint64_t)q / (CBR_PROBES + 1), &off);
		if (r <= 0)
			return r;
	}
	return 1;
}

/* The MP3 frames of a CBR file: a frame on the grid close to the end shows
 * that everything before it kept the bitrate, so its number is known, and the
 * few left are counted by their headers. 0 when there is none there (the
 * bitrate changed, or the end is not audio). */
static uint64_t mp3_cbr_count(mp3_t *m) {
	uint64_t j = (m->cbr_end - m->cbr_start) * m->cbr_den / m->cbr_num - 3, off; /* mp3_cbr_detect: 16 or more */
	if (mp3_cbr_find(m, j, &off) <= 0)
		return 0;
	uint8_t h[4];
	mpeg_frame_t fr;
	while (off + 4 <= m->cbr_end && mp3_read_at(m, off, h, 4) == 4 && mpeg_frame_parse(h, &fr) && h[1] == m->cbr_h1 &&
	       (h[2] & 0x0c) == (m->cbr_h2 & 0x0c) && off + (uint64_t)fr.bytes <= m->cbr_end) {
		off += (uint64_t)fr.bytes;
		j++;
	}
	return j;
}

/* The length in PCM frames of a file without a Xing or Info header's count, 0
 * when only a scan of the whole file could tell (VBR): exact for CBR, else
 * from a VBRI header (Fraunhofer's encoder), which dr_mp3 does not read. About
 * 25 KB of reads in all, that leave stdio's position alone; so only for a file
 * (a stream's reads may wait for the network, and its length may be known
 * otherwise). */
static uint64_t mp3_measure(mp3_t *m) {
	struct stat st;
	int fd = fileno(m->file);
	if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
		return 0;
	uint64_t frames = 0;
	if (!m->mp3.isVBR) {
		m->cbr = mp3_cbr_detect(m) > 0 ? CBR_YES : CBR_NO; /* a seek uses it too */
		if (m->cbr == CBR_YES)
			frames = mp3_cbr_count(m);
	}
	uint8_t b[36 + 18];
	if (!frames && m->cbr_spf && mp3_read_at(m, m->cbr_start, b, sizeof b) == sizeof b && memcmp(b + 36, "VBRI", 4) == 0)
		frames = (uint64_t)b[50] << 24 | (uint64_t)b[51] << 16 | (uint64_t)b[52] << 8 | b[53];
	uint64_t pcm = frames * m->cbr_spf, delay = m->mp3.delayInPCMFrames;
	return pcm > delay ? pcm - delay : 0;
}

/* Lands on `target` (raw stream frames) through a seek point made for it:
 * 1 done, 0 no frame on the grid there (the decoder may have moved), -1 the
 * stream failed. */
static int mp3_cbr_seek(mp3_t *m, uint64_t target) {
	drmp3 *mp3 = &m->mp3;
	uint64_t want = target - MP3_SEEK_WARMUP_FRAMES;
	for (int tries = 0; tries < 4; tries++) {
		/* As dr_mp3's table builds a point: decode from two frames before
		 * the one holding `want`, keep the second, and discard up to want. */
		uint64_t f = want / m->cbr_spf, off;
		if (f < 2)
			return 0;
		int r = mp3_cbr_find(m, f - 2, &off);
		if (r <= 0)
			return r;
		drmp3_seek_point *p = &m->cbr_point;
		p->seekPosInBytes = off;
		p->pcmFrameIndex = want;
		p->mp3FramesToDiscard = 2; /* DRMP3_SEEK_LEADING_MP3_FRAMES */
		p->pcmFramesToDiscard = (drmp3_uint16)(want - (f - 1) * m->cbr_spf);
		drmp3_bind_seek_table(mp3, 1, p);
		uint64_t at;
		bool ok = mp3_land(m, p, 1, want, &at);
		drmp3_bind_seek_table(mp3, 0, NULL);
		if (!ok)
			return ferror(m->file) ? -1 : 0;
		if (at + MP3_SEEK_MIN_WARMUP_FRAMES <= target)
			return mp3_skip(mp3, target - at) ? 1 : -1;
		if (want <= MP3_SEEK_WARMUP_FRAMES) /* landed too close, dropped frames put it late: start earlier */
			return 0;
		want -= MP3_SEEK_WARMUP_FRAMES;
	}
	return 0;
}

static bool mp3_seek_to(mp3_t *m, uint64_t frame) {
	drmp3 *mp3 = &m->mp3;
	if (frame == 0)
		return drmp3_seek_to_pcm_frame(mp3, 0) != DRMP3_FALSE;
	bool landed = false; /* a landing attempt may have moved the decoder */
	/* Where the table would be built, a CBR file lands on its grid instead. */
	if (mp3_wants_table(m, frame) && frame > MP3_SEEK_WARMUP_FRAMES && m->cbr != CBR_NO) {
		if (m->cbr == CBR_UNKNOWN) {
			int r = mp3_cbr_detect(m);
			if (r < 0)
				return false;
			m->cbr = r ? CBR_YES : CBR_NO;
		}
		if (m->cbr == CBR_YES) {
			landed = true;
			/* The grid counts the raw stream, which starts with the encoder delay that reads skip. */
			int r = mp3_cbr_seek(m, frame + mp3->delayInPCMFrames);
			if (r != 0)
				return r > 0;
			m->cbr = CBR_NO; /* off the grid there: not CBR after all */
		}
	}
	if (mp3_wants_table(m, frame) && !mp3_build_table(m))
		return false;
	if (m->points && frame > MP3_SEEK_WARMUP_FRAMES) {
		landed = true;
		/* The table indexes the raw stream, which starts with the encoder
		 * delay that reads skip. */
		uint64_t target = frame + mp3->delayInPCMFrames, want = target - MP3_SEEK_WARMUP_FRAMES, at;
		for (int tries = 0; tries < 4 && want > 0; tries++) {
			if (!mp3_land(m, m->points, mp3->seekPointCount, want, &at))
				break;
			if (at + MP3_SEEK_MIN_WARMUP_FRAMES <= target)
				return mp3_skip(mp3, target - at);
			want = at - 1; /* landed too close, a dropped frame put it late: an earlier point */
		}
	}
	if (!landed && mp3_decode_on(m, frame)) /* read positions already exclude the encoder delay */
		return mp3_skip(mp3, frame - m->pos);
	/* No table, or an uncertain landing: restart and read forward. dr_mp3's
	 * position counts the encoder delay, which reads skip, so a forward seek
	 * from mid-track would land early by that much from here. */
	if (!drmp3_seek_to_pcm_frame(mp3, 0) || !mp3_skip(mp3, frame))
		return false;
	/* A failed table scan may have left the stream's error flag set. */
	clearerr(m->file);
	return true;
}

static bool mp3_seek(void *impl, uint64_t frame) {
	mp3_t *m = impl;
	if (!mp3_seek_to(m, frame)) {
		m->pos_known = false; /* wherever it stopped */
		return false;
	}
	m->pos = frame;
	m->pos_known = true;
	return true;
}

void dec_mp3_force_landing_failure(void *impl, bool on) {
	((mp3_t *)impl)->force_landing_failure = on;
}

bool dec_mp3_has_table(void *impl) {
	return ((mp3_t *)impl)->points != NULL;
}

static void mp3_close(void *impl) {
	mp3_t *m = impl;
	drmp3_uninit(&m->mp3);
	free(m->points);
	free(m);
}

static size_t mp3_chapters(void *impl, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	mp3_t *m = impl;
	off_t here = ftello(m->file); /* dr_mp3 goes on reading from where it left the stream */
	size_t n = tags_id3_chapters(m->file, m->mp3.sampleRate, start_frames, titles, cap);
	if (here >= 0)
		fseeko(m->file, here, SEEK_SET);
	return n;
}

const struct decoder_ops dec_mp3_ops = {mp3_open, mp3_read, mp3_seek, mp3_close, mp3_chapters};
