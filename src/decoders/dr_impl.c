/* The only translation unit that compiles the dr_libs implementations. */
/* Their asserts fire on damaged files (a FLAC seek through a bad seek table
 * aborted the player): compiled out in every build, as stb_vorbis's are; the
 * callers check what they are given instead. */
#define DRFLAC_ASSERT(x) ((void)0)
#define DRMP3_ASSERT(x) ((void)0)
#define DR_FLAC_IMPLEMENTATION
/* PICTURE blocks are reported by offset and size, never read into memory: the
 * tag reader only needs where the cover is, and a cover can be megabytes. */
#define DR_FLAC_NO_PICTURE_METADATA_MALLOC
#include "dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

#include "src/decoders/decoder_priv.h"

#include <stddef.h>

/* dr_mp3's own drmp3_calculate_seek_points walks the file twice, to count its frames and then to space the points over
 * them. Here one walk takes a point every `step` frames, and when they fill the table drops every other one and goes on
 * at twice the step, so a long file ends with between cap / 2 and cap points. A point is made as dr_mp3 makes them:
 * the place of the second frame before the one it stands for, two frames to decode from there. */
uint32_t dec_mp3_scan_points(void *mp3, void *points, uint32_t cap) {
	drmp3 *m = mp3;
	drmp3_seek_point *pts = points;
	if (!drmp3_seek_to_start_of_stream(m))
		return 0;
	drmp3_uint64 at[2] = {0, 0}, pcm = 0, pcm_prev = 0; /* where the last two frames start; their place in the sound */
	float part = 0;
	uint32_t n = 0, step = 2; /* pts[i] stands for frame (i + 1) * step */
	for (uint64_t f = 0;; f++) {
		uint64_t here = m->streamCursor - m->dataSize;
		drmp3_uint32 got = drmp3_decode_next_frame_ex(m, NULL, NULL, NULL);
		if (!got)
			break;
		if (f && f % step == 0) {
			if (n == cap) {
				n /= 2;
				for (uint32_t i = 0; i < n; i++)
					pts[i] = pts[2 * i + 1];
				step *= 2;
			}
			if (f % step == 0)
				pts[n++] = (drmp3_seek_point){at[f & 1], pcm, DRMP3_SEEK_LEADING_MP3_FRAMES, (drmp3_uint16)(pcm - pcm_prev)};
		}
		at[f & 1] = here;
		pcm_prev = pcm;
		drmp3__accumulate_running_pcm_frame_count(m, got, &pcm, &part);
	}
	return drmp3_seek_to_start_of_stream(m) ? n : 0;
}
