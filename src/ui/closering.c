#include "src/ui/closering.h"

#include <math.h>
#include <stdlib.h>

#include "src/device/display.h"
#include "src/ui/nighttint.h"

#define TURN 1024     /* angles are 1024ths of a turn, clockwise from the top */
#define TAIL 640      /* the comet's length */
#define LEVELS 64     /* shades from black to rgb: as many as RGB565 can tell apart */
#define COVERS 16     /* how much of a pixel the ring covers, in 16ths */
#define WIPE 2        /* px either side of the line, cleared: LVGL's edge may lie half a pixel off */

typedef struct {
	int16_t x, y;
	uint16_t angle;
	uint8_t cover;
} dot_t;

static struct {
	dot_t *dots;
	size_t n;
	uint16_t shade[LEVELS + 1];
} cr;

bool closering_init(int32_t cx, int32_t cy, int32_t r, int32_t w, uint32_t rgb) {
	int32_t out = r + WIPE;
	free(cr.dots);
	cr.n = 0;
	cr.dots = malloc((size_t)(4 * out * out) * sizeof *cr.dots);
	if (!cr.dots) return false;
	for (int32_t y = -out; y < out; y++)
		for (int32_t x = -out; x < out; x++) {
			float fx = (float)x + 0.5f, fy = (float)y + 0.5f, d = sqrtf(fx * fx + fy * fy);
			if (d > (float)out || d < (float)(r - w - WIPE)) continue;
			float over = fminf(1.0f, fminf((float)r - d, d - (float)(r - w)) + 0.5f);
			float turn = atan2f(fx, -fy) / (2.0f * (float)M_PI);
			cr.dots[cr.n++] = (dot_t){(int16_t)(cx + x), (int16_t)(cy + y), (uint16_t)((int)(turn * TURN + TURN) % TURN),
				(uint8_t)(over <= 0 ? 0 : over * COVERS + 0.5f)};
		}
	for (uint32_t i = 0; i <= LEVELS; i++) {
		uint32_t c = 0;
		for (int s = 0; s <= 16; s += 8) c |= ((rgb >> s & 0xFF) * i / LEVELS) << s;
		cr.shade[i] = nighttint_px(c);
	}
	display_tint(cr.shade, LEVELS + 1); /* no flush does it here */
	return true;
}

int closering_level(int behind, uint32_t ms) {
	int comet = behind < TAIL ? 255 - (255 - CLOSERING_TRACK) * behind / TAIL : CLOSERING_TRACK;
	/* Just ahead of the head: its edge, softened over about 2 px. */
	if (behind > TURN - 4) comet += (255 - CLOSERING_TRACK) * (behind - (TURN - 4)) / 4;
	if (ms >= CLOSERING_OPEN_MS) return comet;
	return 255 - (255 - comet) * (int)ms / CLOSERING_OPEN_MS;
}

void closering_draw(uint16_t *px, int32_t stride_px, uint32_t ms) {
	uint8_t level[TURN]; /* by angle, in LEVELS */
	int head = (int)(ms % CLOSERING_TURN_MS * TURN / CLOSERING_TURN_MS);
	for (int a = 0; a < TURN; a++) level[a] = (uint8_t)((closering_level((head - a + TURN) % TURN, ms) * LEVELS + 127) / 255);
	for (const dot_t *d = cr.dots, *end = d + cr.n; d < end; d++)
		px[d->y * stride_px + d->x] = cr.shade[level[d->angle] * d->cover / COVERS];
}
