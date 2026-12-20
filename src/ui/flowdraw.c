#include "src/ui/flowdraw.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

/* The look, laid down the stage: the covers spread along y (the "main" axis), each row of the stage crossing them
 * along x. Pixels at the screen's scale, a cover a full place from the centre having all of TURN, GAP and DEPTH. */
#define CENTRE_M (FLOW_CENTRE_Y + 0.0f) /* the centred cover's middle, down the stage */
#define CENTRE_C (FLOW_W / 2)           /* every cover's middle, across */
#define TURN 1.2217f /* 70 degrees */
#define GAP (FLOW_COVER * 0.64f)  /* the first cover above or below, from the centre: in close, for a second to show */
#define STEP (FLOW_COVER * 0.1f)  /* each one after */
#define DEPTH 320.0f /* how far back the others stand: makes the centred cover pop forward */
#define EYE 700.0f
#define SIDE_DIM 8       /* of 32: the others fade this far into a dark background */
#define SIDE_DIM_LIGHT 4 /* ... and into a light one (paler, so gentler) */
#define CORNER_R 8.0f /* subtle rounded corners in card pixels (out of FLOW_COVER) */

#define FULL_LIGHT (32 * 16) /* sixteenths of a 1/32 shade step */
#define MAX_CARDS (2 * FLOW_REACH + 1)

int flow_h = 504, flow_cover = 340;

void flow_set_layout(int h, int cover) {
	if (h <= 0 || h > FLOW_H_MAX || cover <= 0 || cover > FLOW_COVER_MAX || cover % 4) return;
	flow_h = h;
	flow_cover = cover;
}

/* What the covers above and below fade into, spread, and how far (flow_draw sets both for its background). */
static uint32_t dim_to;
static int side_dim = SIDE_DIM;
#define SPREAD(c) (((c) | (uint32_t)(c) << 16) & 0x07E0F81Fu) /* RGB565 with room to multiply by 0..32 */

size_t flow_tex_bytes(int s) {
	return (size_t)(s + s / 2 + s / 4) * (size_t)s * sizeof(uint16_t);
}

void flow_tex_make(flow_tex_t *t, const uint16_t *src, int s, uint16_t *mem) {
	memcpy(mem, src, (size_t)s * (size_t)s * sizeof *src); /* by row already */
	t->h = s;
	t->levels = FLOW_LEVELS;
	t->px[0] = mem;
	t->w[0] = s;
	uint16_t *d = mem + s * s;
	bool aligned = ((uintptr_t)mem & 3) == 0 && (s & 1) == 0;
	for (int l = 1; l < FLOW_LEVELS; l++) {
		const uint16_t *a = t->px[l - 1];
		t->px[l] = d;
		t->w[l] = t->w[l - 1] / 2;
		if (aligned) {
			int words = s / 2;
			for (int x = 0; x < t->w[l]; x++, a += 2 * s, d += s) {
				for (int y = 0; y < words; y++) {
					uint32_t u, v;
					memcpy(&u, a + 2 * y, sizeof u);
					memcpy(&v, a + s + 2 * y, sizeof v);
					uint32_t out = (u & v) + (((u ^ v) & 0xF7DEF7DEu) >> 1);
					memcpy(d + 2 * y, &out, sizeof out);
				}
			}
		} else {
			for (int x = 0; x < t->w[l]; x++, a += 2 * s)
				for (int y = 0; y < s; y++) {
					uint16_t p = a[y], q = a[y + s];
					*d++ = (uint16_t)((p & q) + (((p ^ q) & 0xF7DE) >> 1));
				}
		}
	}
}

void flow_tex_flat(flow_tex_t *t, const uint16_t *px) {
	*t = (flow_tex_t){.px = {px}, .w = {1}, .h = 1, .levels = 1};
}

/* A card as placed. Down the stage the texture's row is a ratio of two straight lines (one divide a stage row) and
 * the width is one straight line, which keeps the R1's slow FPU to a few operations a row. */
typedef struct {
	int l, r, cl, cr, at; /* the stage rows it covers, and those clear of its rounded corners */
	float dist;
	/* u, of the cover's height from its middle = (num0 + num m) / (den0 + den m); width = high (den0 + den m) */
	float num0, num, den0, den, high;
	const flow_tex_t *tex;
	int level, light;
	float filter; /* vertical interpolation strength on approach to 1:1 */
	/* The last row's divide, kept while its width is the same (all of a centred cover, runs of a tipped one's). */
	int32_t h16;
	uint32_t step;
} placed_t;

static float smooth(float x) {
	return x * x * (3 - 2 * x);
}

static int place(placed_t *out, const flow_card_t *cards, int n) {
	int np = 0;
	for (int i = 0; i < n && i < MAX_CARDS; i++) {
		if (cards[i].hidden) continue;
		/* Ease through the last few pixels: the spring's final 0.005 place must be well below
		 * a pixel even on the larger layout. Use the same projection for drawing and hit testing. */
		float p = cards[i].p;
		if (fabsf(p) < 0.05f) p *= smooth(fabsf(p) / 0.05f);
		float t = p < -1 ? -1 : p > 1 ? 1 : p, a = fabsf(t);
		float c = cosf(t * TURN), sn = sinf(t * TURN), mc = t * GAP + (p - t) * STEP, z = EYE + a * DEPTH;
		float half = FLOW_COVER / 2.0f;
		float fl = CENTRE_M + (mc - half * c) * EYE / (z + half * sn);
		float fr = CENTRE_M + (mc + half * c) * EYE / (z - half * sn);
		/* A row is a card's when its middle lies in it. */
		int l = (int)ceilf(fl - 0.5f), r = (int)ceilf(fr - 0.5f);
		if (l < 0) l = 0;
		if (r > FLOW_H) r = FLOW_H;
		if (l >= r) continue;
		int cl = l, cr = r;
		if (CORNER_R > 0) {
			float s = half - CORNER_R;
			float fcl = CENTRE_M + (mc - s * c) * EYE / (z + s * sn);
			float fcr = CENTRE_M + (mc + s * c) * EYE / (z - s * sn);
			cl = (int)ceilf(fcl - 0.5f) + 1;
			cr = (int)floorf(fcr - 0.5f);
		}
		placed_t q = {.l = l, .r = r, .cl = cl, .cr = cr, .at = i, .dist = fabsf(p), .tex = cards[i].tex};
		float m0 = 0.5f - CENTRE_M; /* row 0's middle */
		q.num0 = (m0 * z - mc * EYE) * (1.0f / FLOW_COVER);
		q.num = z * (1.0f / FLOW_COVER);
		q.den0 = c * EYE + m0 * sn;
		q.den = sn;
		q.high = FLOW_COVER / (z * c + mc * sn);
		/* Ease out of full brightness and into the side shade, with no cusp as a cover crosses centre. */
		q.light = FULL_LIGHT - (int)(smooth(a) * side_dim * 16 + 0.5f);
		if (q.tex) {
			/* Fade in filtering over the last few rows of travel, while the cover is still unshaded. */
			if (a > 0 && a < 0.035f && q.tex->h == FLOW_COVER)
				q.filter = fminf(1, (0.035f - a) / 0.020f);
			float squeeze = q.tex->w[0] / (fr - fl);
			q.level = squeeze > 3.2f ? 2 : squeeze > 1.6f ? 1 : 0;
			if (q.level >= q.tex->levels) q.level = q.tex->levels - 1;
		}
		int j = np++;
		for (; j && out[j - 1].dist > q.dist; j--) out[j] = out[j - 1];
		out[j] = q;
	}
	return np; /* nearest first */
}

/* The two turning covers intersect. Within their overlap the wider projection is nearer on this row.
 * The seam travels down the overlap instead of the entire strip changing hands at half a place. */
static bool swap_front(const placed_t *ps, int np, int y) {
	if (np < 2 || ps[1].dist >= 1 || y < ps[0].l || y >= ps[0].r || y < ps[1].l || y >= ps[1].r) return false;
	return ps[1].high * (ps[1].den0 + ps[1].den * y) > ps[0].high * (ps[0].den0 + ps[0].den * y);
}

int flow_hit(const flow_card_t *cards, int n, int x, int y) {
	placed_t ps[MAX_CARDS];
	int np = place(ps, cards, n);
	bool swap = swap_front(ps, np, y);
	for (int j = 0; j < np; j++) {
		int i = swap && j < 2 ? 1 - j : j;
		if (y < ps[i].l || y >= ps[i].r) continue;
		float half = ps[i].high * (ps[i].den0 + ps[i].den * y) / 2;
		if (x >= CENTRE_C - half && x < CENTRE_C + half) return ps[i].at;
	}
	return -1;
}

/* A screen-fixed 4x4 ordered dither spreads each 1/32 shade step over neighbouring pixels. */
static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

/* One multiply for all three channels. Bits lost to unsigned wrap land above the mask after the shift. */
static inline uint16_t mix32(uint32_t base, uint16_t fg, uint32_t a, uint32_t bias) {
	uint32_t c = (base + (((SPREAD(fg) - base) * a + bias) >> 5)) & 0x07E0F81Fu;
	return (uint16_t)(c | c >> 16);
}

static inline uint16_t shade(uint16_t c, uint32_t light) {
	/* Each dither column repeats the same weight. Keep the background term independent
	 * of the texel so the compiler can take it out of the four-pixel loop. */
	uint32_t v = ((SPREAD(c) * light + dim_to * (32 - light)) >> 5) & 0x07E0F81Fu;
	return (uint16_t)(v | v >> 16);
}

static inline uint16_t shade_edge(uint16_t c, const placed_t *q) {
	return shade(c, (q->light + 8) >> 4);
}

/* The stage never aliases the texture or temporary row. Let the R1 issue the next
 * texel loads without waiting for the preceding pixel stores. */
static void body(uint16_t *restrict row, int x, int y, const uint16_t *restrict src, int n,
                 uint32_t v, uint32_t step, int light) {
	uint16_t *d = row + x;
	if (light == FULL_LIGHT) {
		if (step == 1u << 16) {
			memcpy(d, src + (v >> 16), (size_t)n * sizeof *d);
		} else {
			for (; n > 0; n--, v += step) *d++ = src[v >> 16];
		}
		return;
	}
	if (!(light & 15)) {
		for (; n > 0; n--, v += step) *d++ = shade(src[v >> 16], light >> 4);
		return;
	}
	/* In groups of four the same weights apply all the way across a row. */
	const uint8_t *bias = bayer[y & 3];
	for (; n >= 4; n -= 4, d += 4) {
		for (int i = 0; i < 4; i++, v += step)
			d[i] = shade(src[v >> 16], (light + bias[(x + i) & 3]) >> 4);
	}
	for (; n > 0; n--, v += step, x++) *d++ = shade(src[v >> 16], (light + bias[x & 3]) >> 4);
}

/* The texture's step a pixel (16 fraction bits) for a row h16 / 16 wide: a divide, only when the row before
 * differed. */
static inline void row_step(placed_t *q, int32_t h16) {
	if (h16 != q->h16) {
		q->h16 = h16;
		q->step = ((uint32_t)q->tex->h << 20) / (uint32_t)h16;
	}
}

typedef struct {
	int x, cover; /* cover: of 32 */
	uint16_t c;
} edge_t;

static inline uint16_t blend32(uint16_t fg, uint16_t bg, uint32_t a) {
	return mix32(SPREAD(bg), fg, a, 0);
}

/* Near 1:1, nearest-row sampling moves nearly the entire picture by one pixel at once.
 * Blend towards the adjacent row, reaching an exact copy at rest. Round each channel so
 * the blend itself doesn't darken the picture. Only the landing cover needs a temporary row. */
static const uint16_t *texture_row(const placed_t *q, float un, uint16_t *tmp) {
	const flow_tex_t *t = q->tex;
	int w = t->w[q->level];
	float pos = un * w;
	int u = (int)pos;
	u = u < 0 ? 0 : u >= w ? w - 1 : u;
	const uint16_t *src = t->px[q->level] + u * t->h;
	if (!q->filter) return src;
	float delta = pos - (u + 0.5f);
	int next = u + (delta < 0 ? -1 : 1);
	if (next < 0 || next >= w) return src;
	uint32_t a = (uint32_t)(fabsf(delta) * q->filter * 32 + 0.5f);
	if (!a) return src;
	const uint16_t *other = t->px[q->level] + next * t->h;
	const uint32_t half = (16u << 21) | (16u << 11) | 16u;
	for (int x = 0; x < t->h; x++) tmp[x] = mix32(SPREAD(src[x]), other[x], a, half);
	return tmp;
}

/* The cover's texel at x of a row whose cover begins at top16 (sixteenths), clamped. */
static inline uint16_t texel(const placed_t *q, const uint16_t *src, int x, int32_t top16) {
	int32_t dx16 = x * 16 + 8 - top16;
	int vi = dx16 <= 0 ? 0 : (int)((uint32_t)dx16 * (q->step >> 4) >> 16);
	if (vi >= q->tex->h) vi = q->tex->h - 1;
	return shade_edge(src[vi], q);
}

/* Draws one card's row back-to-front onto row (used only for the few rows touching a rounded corner). */
static void draw_card_row(uint16_t *row, placed_t *q, int m) {
	float den = q->den0 + q->den * m;
	float w_scr = q->high * den;
	int32_t h16 = (int32_t)(w_scr * 16 + 0.5f);
	if (h16 < 16) return;
	int32_t top16 = CENTRE_C * 16 - h16 / 2, foot16 = top16 + h16;
	int x0 = (top16 + 15) >> 4, x1 = foot16 >> 4;
	if (x0 < 0) x0 = 0;
	if (x1 > FLOW_W) x1 = FLOW_W;

	const flow_tex_t *t = q->tex;
	float un = (q->num0 + q->num * m) / den + 0.5f, uf = un * FLOW_COVER;
	uint16_t tmp[FLOW_COVER_MAX];
	const uint16_t *src = texture_row(q, un, tmp);
	row_step(q, h16);
	const uint32_t step = q->step;
	float du = uf < FLOW_COVER * 0.5f ? uf : FLOW_COVER - uf;

	if (du >= CORNER_R) {
		if (x0 < x1) {
			uint32_t v0 = (uint32_t)(x0 * 16 - top16 + 8) * (step >> 4);
			body(row, x0, m, src, x1 - x0, v0, step, q->light);
		}
		int over = (top16 + 15) >> 4, part = over * 16 - top16;
		if (part && over > 0 && over - 1 < FLOW_W)
			row[over - 1] = blend32(shade_edge(src[0], q), row[over - 1], (uint32_t)(part * 2));
		part = foot16 & 15;
		if (part && x1 >= 0 && x1 < FLOW_W) row[x1] = blend32(shade_edge(src[t->h - 1], q), row[x1], (uint32_t)(part * 2));
		return;
	}

	/* Rounded corner row: exact 2D circle SDF anti-aliasing in card space (zero sqrtf). */
	float cx = CORNER_R - (du < 0 ? 0 : du);
	float cx2 = cx * cx;
	float inv_w = (float)FLOW_COVER / w_scr;
	float half_aa = 0.5f * inv_w;
	float r_in = CORNER_R - half_aa, r_out = CORNER_R + half_aa;
	float r_in2 = r_in > 0 ? r_in * r_in : 0, r_out2 = r_out * r_out;
	float inv_band = r_out2 > r_in2 ? 32.0f / (r_out2 - r_in2) : 32.0f;
	float x_left = (float)top16 * (1.0f / 16.0f), x_right = (float)foot16 * (1.0f / 16.0f);
	float cap_px = (CORNER_R + half_aa) * w_scr * (1.0f / FLOW_COVER);

	int t0 = (int)floorf(x_left - 0.5f), t1 = (int)ceilf(x_left + cap_px);
	int b0 = (int)floorf(x_right - cap_px), b1 = (int)ceilf(x_right + 0.5f);
	if (t0 < 0) t0 = 0;
	if (b1 > FLOW_W) b1 = FLOW_W;
	if (t1 > b0) t1 = b0 = (t0 + b1) / 2;
	if (t1 > FLOW_W) t1 = FLOW_W;
	if (b0 < 0) b0 = 0;

	for (int x = t0; x < t1; x++) { /* left corner */
		float dv = ((float)x + 0.5f - x_left) * inv_w;
		float cy = CORNER_R - dv;
		float r2 = cx2 + (cy > 0 ? cy * cy : 0);
		if (r2 >= r_out2) continue;
		uint16_t fg = texel(q, src, x, top16);
		if (r2 <= r_in2) row[x] = fg;
		else {
			uint32_t cov = (uint32_t)((r_out2 - r2) * inv_band);
			if (cov > 32) cov = 32;
			if (cov) row[x] = blend32(fg, row[x], cov);
		}
	}
	if (t1 < b0) { /* the opaque middle */
		uint32_t v0 = (uint32_t)(t1 * 16 - top16 + 8) * (step >> 4);
		body(row, t1, m, src, b0 - t1, v0, step, q->light);
	}
	for (int x = b0; x < b1; x++) { /* right corner */
		float dv = (x_right - ((float)x + 0.5f)) * inv_w;
		float cy = CORNER_R - dv;
		float r2 = cx2 + (cy > 0 ? cy * cy : 0);
		if (r2 >= r_out2) continue;
		uint16_t fg = texel(q, src, x, top16);
		if (r2 <= r_in2) row[x] = fg;
		else {
			uint32_t cov = (uint32_t)((r_out2 - r2) * inv_band);
			if (cov > 32) cov = 32;
			if (cov) row[x] = blend32(fg, row[x], cov);
		}
	}
}

/* A row at a time, its nearest card first: what a card takes no farther one draws, so no pixel is drawn twice but
 * the cards' left and right edges, which are blended last. Rows crossing any card's rounded corner band take the
 * back-to-front path so corners blend cleanly over the card behind them. */
void flow_draw(uint16_t *dst, const flow_card_t *cards, int n, uint16_t bg) {
	dim_to = SPREAD(bg);
	side_dim = (bg >> 5 & 0x3F) >= 32 ? SIDE_DIM_LIGHT : SIDE_DIM; /* by the background's green: light or dark */
	placed_t ps[MAX_CARDS];
	int np = place(ps, cards, n);
	for (int m = 0; m < FLOW_H; m++) {
		uint16_t *row = dst + (size_t)m * FLOW_W;
		bool swap = swap_front(ps, np, m);
		bool corner_row = false;
		if (CORNER_R > 0) {
			for (int i = 0; i < np; i++) {
				const placed_t *q = &ps[i];
				if (m >= q->l && m < q->r && q->tex && (m < q->cl || m >= q->cr)) {
					corner_row = true;
					break;
				}
			}
		}
		if (corner_row) {
			for (int x = 0; x < FLOW_W; x++) row[x] = bg;
			for (int j = np; j-- > 0;) {
				placed_t *q = &ps[swap && j < 2 ? 1 - j : j];
				if (m >= q->l && m < q->r && q->tex) draw_card_row(row, q, m);
			}
			continue;
		}
		int left = CENTRE_C, right = CENTRE_C, ne = 0; /* the pixels taken: left..right, unbroken round the middle */
		edge_t edge[2 * MAX_CARDS];
		for (int i = 0; i < np; i++) {
			placed_t *q = &ps[swap && i < 2 ? 1 - i : i];
			if (m < q->l || m >= q->r || !q->tex) continue;
			float den = q->den0 + q->den * m;
			int32_t h16 = (int32_t)(q->high * den * 16 + 0.5f);
			if (h16 < 16) continue;
			int32_t top16 = CENTRE_C * 16 - h16 / 2, foot16 = top16 + h16;
			int x0 = (top16 + 15) >> 4, x1 = foot16 >> 4;
			if (x0 < 0) x0 = 0;
			if (x1 > FLOW_W) x1 = FLOW_W;
			bool none = left == right;
			if (!none && x0 >= left && x1 <= right) continue;

			const flow_tex_t *t = q->tex;
			uint16_t tmp[FLOW_COVER_MAX];
			const uint16_t *src = texture_row(q, (q->num0 + q->num * m) / den + 0.5f, tmp);
			row_step(q, h16);
			const uint32_t step = q->step;
			uint32_t v0 = (uint32_t)(x0 * 16 - top16 + 8) * (step >> 4);

			int upto = none ? x1 : left < x1 ? left : x1;
			if (x0 < upto) body(row, x0, m, src, upto - x0, v0, step, q->light);
			if (!none) {
				int from = right > x0 ? right : x0;
				if (from < x1)
					body(row, from, m, src, x1 - from, v0 + (uint32_t)(from - x0) * step, step, q->light);
			}

			int over = (top16 + 15) >> 4; /* x0 before the clip */
			int part = over * 16 - top16;
			if (part && over > 0 && (none || over - 1 < left)) edge[ne++] = (edge_t){over - 1, part * 2, shade_edge(src[0], q)};
			part = foot16 & 15;
			if (part && x1 < FLOW_W && (none || x1 >= right)) edge[ne++] = (edge_t){x1, part * 2, shade_edge(src[t->h - 1], q)};
			if (none || x0 < left) left = x0;
			if (none || x1 > right) right = x1;
		}
		for (int x = 0; x < left; x++) row[x] = bg;
		for (int x = right; x < FLOW_W; x++) row[x] = bg;
		while (ne--) row[edge[ne].x] = blend32(edge[ne].c, row[edge[ne].x], (uint32_t)edge[ne].cover);
	}
}
