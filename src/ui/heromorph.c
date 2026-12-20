#include "src/ui/heromorph.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl_private.h" /* lv_cover_check_info_t, lv_layer_t */
#include "src/ui/coverflow.h"
#include "src/ui/fbsnap.h"
#include "src/ui/kit.h"
#include "src/ui/nighttint.h"
#include "src/ui/pagebg.h"
#include "src/ui/style.h"

#define SCREEN_W 480
#define SCREEN_H 800
#define CONTENT_TOP (KIT_STATUS_H + KIT_TOPBAR_H) /* y 122: rows_body top, under the page's header */
#define MAX_SCALE_SIDE 400
#define CARD_FLOAT_R 20 /* the card's corners in flight; unwind to 0 as it lands on the screen's square corners */
#define HERO_MAX_R 32
#define BG_MIN_SCALE 962 /* 94 % of 1024: the page under the card recedes subtly in Z */
#define BG_MIN_DIM 13    /* 41 % of 32: dims so its text stays calm behind the rising card */
#define SHADOW_W 16      /* the card's soft drop shadow on the page under it, cast slightly down */
#define SHADOW_DY 5
#define SHADOW_MAX 14
#define MASK565 0x07E0F81Fu
#define REST565 0x07C0F83Fu
#define ROUND565 0x02008010u /* half of 32 in each spread field */
#define ROUND_HI 0x04008010u /* half of 32 in each (p >> 5) & REST565 field */

/* Critically damped spring with a gentle initial velocity: f(u) = 1 - (1 + 3.7 u) e^(-5.2 u), normalized
 * to 0..1024. Responsive on frame 1 (~11 % at 16 ms), 49 % at a quarter, 81 % at half, 95 % at 3/4,
 * settling smoothly without a dead tail. */
static const int16_t SPRING[33] = {
	0, 54, 116, 182, 249, 315, 380, 441, 500, 554, 605, 652, 694, 733, 768, 800,
	829, 854, 877, 898, 916, 932, 947, 960, 971, 981, 990, 997, 1004, 1010, 1015, 1020, 1024
};

static inline uint32_t spread(uint16_t p) {
	return ((uint32_t)p | (uint32_t)p << 16) & MASK565;
}

static inline uint16_t pack(uint32_t c) {
	return (uint16_t)(c | c >> 16);
}

/* a * (32 - w) + b * w, over 32, on spread pixels; w in 0..32. */
static inline uint32_t mix(uint32_t a, uint32_t b, uint32_t w) {
	return ((a * (32u - w) + b * w + ROUND565) >> 5) & MASK565;
}

/* SWAR 2-pixel RGB565 exact 50/50 average: 4 ALU ops for two pixels, zero multiplies. */
static inline uint32_t avg565x2(uint32_t a, uint32_t b) {
	return (a & b) + (((a ^ b) & 0xF7DEF7DEu) >> 1);
}

/* SWAR 2-pixel RGB565 alpha blend: fg * m + bg * (32 - m) over 32, rounded half-up, zero channel bleed. */
static inline uint32_t blend32x2(uint32_t fg, uint32_t bg, uint32_t m) {
	uint32_t k = 32u - m;
	uint32_t lo = (((fg & MASK565) * m + (bg & MASK565) * k + ROUND565) >> 5) & MASK565;
	uint32_t hi = ((((fg >> 5) & REST565) * m + ((bg >> 5) & REST565) * k + ROUND_HI) & (REST565 << 5));
	return lo | hi;
}

/* SWAR 2-pixel RGB565 dimming by d/16 (d in 0..16): pure shift-and-add, zero multiplies, zero channel bleed. */
static inline uint32_t dim16x2(uint32_t v, uint32_t d) {
	uint32_t h = (v & 0xF7DEF7DEu) >> 1;
	uint32_t q = (v & 0xE79CE79Cu) >> 2;
	uint32_t e = (v & 0xC718C718u) >> 3;
	uint32_t s = (v & 0x86108610u) >> 4;
	switch (d) {
	case 0:  return 0;
	case 1:  return s;
	case 2:  return e;
	case 3:  return e + s;
	case 4:  return q;
	case 5:  return q + s;
	case 6:  return q + e;
	case 7:  return h - s;
	case 8:  return h;
	case 9:  return h + s;
	case 10: return h + e;
	case 11: return h + e + s;
	case 12: return h + q;
	case 13: return v - e - s;
	case 14: return v - e;
	case 15: return v - s;
	default: return v;
	}
}

static uint64_t now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static int32_t lerp_i32(int32_t a, int32_t b, int32_t p) {
	int64_t d = (int64_t)(b - a) * p;
	return a + (int32_t)((d + (d >= 0 ? 512 : -512)) / 1024);
}

static int32_t spring(int32_t t) {
	t = clamp_i32(t, 0, 1024);
	int32_t i = t >> 5, f = t & 31;
	if (i >= 32) return 1024;
	return SPRING[i] + ((SPRING[i + 1] - SPRING[i]) * f + 16) / 32;
}

static int32_t cover_radius(int32_t size) {
	return size <= 64 ? KIT_R_COVER_S : size < 400 ? KIT_R_COVER_M : KIT_R_COVER_L;
}

static lv_area_t clamp_area(lv_area_t a, lv_area_t bounds) {
	if (a.x1 < bounds.x1) a.x1 = bounds.x1;
	if (a.y1 < bounds.y1) a.y1 = bounds.y1;
	if (a.x2 > bounds.x2) a.x2 = bounds.x2;
	if (a.y2 > bounds.y2) a.y2 = bounds.y2;
	return a;
}

uint32_t heromorph_duration_ms(bool closing) {
	uint32_t ms = closing ? HEROMORPH_CLOSE_MS : HEROMORPH_OPEN_MS;
#ifdef R1_HOST
	const char *slow = getenv("R1_HERO_SLOWMO");
	if (slow && atoi(slow) > 1) ms *= (uint32_t)atoi(slow);
#endif
	return ms;
}

static void clamp_radii(int32_t *top_r, int32_t *bot_r, int32_t bw, int32_t bh) {
	int32_t hw = bw / 2;
	*top_r = clamp_i32(*top_r, 0, hw);
	*bot_r = clamp_i32(*bot_r, 0, hw);
	int32_t sum = *top_r + *bot_r;
	if (sum > bh) {
		*top_r = *top_r * bh / sum;
		*bot_r = bh - *top_r;
	}
}

bool heromorph_usable(hero_rect_t src, lv_area_t view) {
	if (src.size < 16 || src.size > MAX_SCALE_SIDE) return false;
	lv_area_t content = {view.x1, CONTENT_TOP, view.x2, view.y2};
	lv_area_t a = clamp_area((lv_area_t){src.x, src.y, src.x + src.size - 1, src.y + src.size - 1}, content);
	return (a.x2 - a.x1 + 1) >= 16 && (a.y2 - a.y1 + 1) >= 16;
}

hero_frame_t heromorph_frame(hero_rect_t src, hero_rect_t dst, lv_area_t view, int32_t t, bool closing) {
	t = clamp_i32(t, 0, 1024);
	int32_t p = closing ? 1024 - spring(t) : spring(t);

	/* The cover glides from the tapped tile to the header's slot on one continuous spring; the album page rides
	 * rigidly on it (scaled by c / dst.size, its cover slot pinned to the moving cover). */
	int32_t c = lerp_i32(src.size, dst.size, p);
	if (c < 1) c = 1;
	int32_t cx = lerp_i32(src.x, dst.x, p);
	int32_t cy = lerp_i32(src.y, dst.y, p);
	int32_t scale = (int32_t)(((int64_t)c * 65536) / dst.size);
	int32_t page_x = (int32_t)((int64_t)cx * 65536 - (int64_t)dst.x * scale);
	int32_t page_y = (int32_t)((int64_t)cy * 65536 - (int64_t)dst.y * scale);

	/* The card opens gently ahead of the cover (giving the title and buttons room to breathe) and tucks back
	 * slightly ahead on close (so no sliver of page lingers around the cover as it lands). */
	int32_t delta = ((1024 - p) * p + 1024) / 2048; /* 0 at endpoints, 128 at p = 512 */
	int32_t p_card = closing ? p - delta : p + delta;
	/* Opening, the card widens well ahead of its height (1 - (1 - p)^3: 49 % at p = 0.2, 88 % at 0.5), so it is
	 * the page's full width by the time the contents show and no line is cut at a moving edge. */
	int32_t q = 1024 - p;
	int32_t p_wide = closing ? p_card : 1024 - (int32_t)(((int64_t)q * q * q + (1 << 19)) >> 20);
	lv_area_t content = {view.x1, CONTENT_TOP, view.x2, view.y2};
	lv_area_t from = clamp_area((lv_area_t){cx, cy, cx + c - 1, cy + c - 1}, content);
	lv_area_t box = {
		.x1 = lerp_i32(from.x1, view.x1, p_wide),
		.y1 = lerp_i32(from.y1, view.y1, p_card),
		.x2 = lerp_i32(from.x2, view.x2, p_wide),
		.y2 = lerp_i32(from.y2, view.y2, p_card),
	};
	int32_t vw = view.x2 - view.x1 + 1, vh = view.y2 - view.y1 + 1;
	lv_area_t page = {
		.x1 = (page_x + 65535) >> 16,
		.y1 = (page_y + 65535) >> 16,
		.x2 = (int32_t)(((int64_t)page_x + (int64_t)vw * scale) >> 16) - 1,
		.y2 = (int32_t)(((int64_t)page_y + (int64_t)vh * scale) >> 16) - 1,
	};
	box = clamp_area(clamp_area(box, page), view);
	if (box.x2 < box.x1) box.x2 = box.x1;
	if (box.y2 < box.y1) box.y2 = box.y1;
	int32_t cw = box.x2 - box.x1 + 1, ch = box.y2 - box.y1 + 1;

	/* Card corners: cover radius at rest (0 on an edge clipped by the header or mini player), rounder in flight,
	 * square as the card fills the screen. */
	int32_t src_r = cover_radius(src.size);
	int32_t src_top_r = src.y < CONTENT_TOP ? 0 : src_r;
	int32_t src_bot_r = src.y + src.size - 1 > view.y2 ? 0 : src_r;
	int32_t top_r, bot_r;
	if (p_card <= 256) {
		top_r = lerp_i32(src_top_r, CARD_FLOAT_R, p_card * 4);
		bot_r = lerp_i32(src_bot_r, CARD_FLOAT_R, p_card * 4);
	} else if (p_card <= 768) {
		top_r = bot_r = CARD_FLOAT_R;
	} else {
		top_r = bot_r = lerp_i32(CARD_FLOAT_R, 0, (p_card - 768) * 4);
	}
	clamp_radii(&top_r, &bot_r, cw, ch);
	int32_t card_r = top_r > bot_r ? top_r : bot_r;

	/* Shadow lifts cleanly off the cover and fades out as the card meets the screen's edges. */
	int32_t sh_in = p_card < 256 ? p_card * SHADOW_MAX / 256 : SHADOW_MAX;
	int32_t sh_out = p_card > 832 ? (1024 - p_card) * SHADOW_MAX / 192 : SHADOW_MAX;
	uint32_t shadow = (uint32_t)(sh_in < sh_out ? sh_in : sh_out);

	/* Content fades in smoothly once the card has room to breathe (no mid-word slicing when tiny), and
	 * dissolves back into the album's tinted backdrop early on close so the card lands as just the cover. */
	int32_t alpha = closing ? clamp_i32((p - 340) * 32 / 460, 0, 32)
	                        : clamp_i32((p - 440) * 32 / 380, 0, 32); /* from p_wide ~ 82 %, whole by p = 0.8 */

	return (hero_frame_t){
		.box = box,
		.card_radius = card_r,
		.top_radius = top_r,
		.bot_radius = bot_r,
		.hero = {.x = cx, .y = cy, .size = c},
		.radius = lerp_i32(src_r, cover_radius(dst.size), p),
		.page_x = page_x,
		.page_y = page_y,
		.page_scale = scale,
		.bg_scale_q = lerp_i32(1024, BG_MIN_SCALE, p_card),
		.bg_dim = (uint32_t)lerp_i32(32, BG_MIN_DIM, p_card),
		.shadow = shadow,
		.content_alpha = (uint32_t)alpha,
	};
}

hero_frame_t heromorph_drag_frame(hero_rect_t src, hero_rect_t dst, lv_area_t view, int32_t dx, int32_t dy,
	bool scrolled) {
	(void)src;
	dx = clamp_i32(dx, 0, SCREEN_W);
	int32_t vw = view.x2 - view.x1 + 1, vh = view.y2 - view.y1 + 1;

	/* Smooth rubber-band pull progress: immediate peel from dx = 12 px, weighty resistance at deep drags. */
	int32_t drag_p = (dx * 1024) / (dx + 200);
	int32_t raw_scale = 65536 - (int32_t)(((int64_t)24904 * drag_p + 512) / 1024);

	int32_t scale, cw, ch;
	int32_t c = 0;
	if (scrolled) {
		cw = (int32_t)(((int64_t)vw * raw_scale + 32768) >> 16);
		if (cw < 32) cw = 32;
		if (cw > vw) cw = vw;
		scale = (int32_t)(((int64_t)cw * 65536) / vw);
		ch = (int32_t)(((int64_t)vh * scale + 32768) >> 16);
		if (ch < 32) ch = 32;
	} else {
		c = (int32_t)(((int64_t)dst.size * raw_scale + 32768) >> 16);
		if (c < 16) c = 16;
		if (c > dst.size) c = dst.size;
		scale = (int32_t)(((int64_t)c * 65536) / dst.size);
		cw = (int32_t)(((int64_t)vw * scale + 32768) >> 16);
		ch = (int32_t)(((int64_t)vh * scale + 32768) >> 16);
	}

	int32_t shift_x = (dx * 62 + 50) / 100;
	int32_t ady = dy < 0 ? -dy : dy;
	int32_t raw_sy = (dy * 56) / (ady + 160);
	int32_t dy_weight = drag_p * 4 > 1024 ? 1024 : drag_p * 4;
	int32_t shift_y = (raw_sy * dy_weight) / 1024;
	int32_t card_x = view.x1 + (vw - cw) / 2 + shift_x;
	int32_t card_y = view.y1 + (vh - ch) / 2 + shift_y;

	int32_t cx = 0, cy = 0, page_x, page_y;
	lv_area_t box;
	if (scrolled) {
		page_x = (int32_t)((int64_t)card_x * 65536);
		page_y = (int32_t)((int64_t)card_y * 65536);
		box = (lv_area_t){card_x, card_y, card_x + cw - 1, card_y + ch - 1};
	} else {
		/* Pin the page rigidly on integer cover coords so settle_frame(t=0) matches bit-for-bit. */
		cx = (int32_t)(((int64_t)card_x * 65536 + (int64_t)dst.x * scale + 32768) >> 16);
		cy = (int32_t)(((int64_t)card_y * 65536 + (int64_t)dst.y * scale + 32768) >> 16);
		page_x = (int32_t)((int64_t)cx * 65536 - (int64_t)dst.x * scale);
		page_y = (int32_t)((int64_t)cy * 65536 - (int64_t)dst.y * scale);
		box = (lv_area_t){
			.x1 = (page_x + 65535) >> 16,
			.y1 = (page_y + 65535) >> 16,
			.x2 = (int32_t)(((int64_t)page_x + (int64_t)vw * scale) >> 16) - 1,
			.y2 = (int32_t)(((int64_t)page_y + (int64_t)vh * scale) >> 16) - 1,
		};
	}
	if (box.x2 < box.x1) box.x2 = box.x1;
	if (box.y2 < box.y1) box.y2 = box.y1;

	int32_t bw = box.x2 - box.x1 + 1, bh = box.y2 - box.y1 + 1;
	int32_t max_r = (bw < bh ? bw : bh) / 2;
	int32_t card_r = clamp_i32((drag_p * CARD_FLOAT_R + 140) / 280, 0, CARD_FLOAT_R);
	card_r = clamp_i32(card_r, 0, max_r);
	uint32_t shadow = (uint32_t)clamp_i32((drag_p * SHADOW_MAX + 80) / 160, 0, SHADOW_MAX);

	return (hero_frame_t){
		.box = box,
		.card_radius = card_r,
		.top_radius = card_r,
		.bot_radius = card_r,
		.hero = {.x = cx, .y = cy, .size = c},
		.radius = scrolled ? 0 : cover_radius(dst.size),
		.page_x = page_x,
		.page_y = page_y,
		.page_scale = scale,
		.bg_scale_q = lerp_i32(BG_MIN_SCALE, 1024, drag_p),
		.bg_dim = (uint32_t)lerp_i32(BG_MIN_DIM, 28, drag_p),
		.shadow = shadow,
		.content_alpha = 32,
	};
}

hero_frame_t heromorph_settle_frame(const hero_frame_t *start, hero_rect_t src, hero_rect_t dst,
	lv_area_t view, int32_t t, bool commit) {
	t = clamp_i32(t, 0, 1024);
	int32_t p = spring(t);
	int32_t vw = view.x2 - view.x1 + 1, vh = view.y2 - view.y1 + 1;

	/* Scrolled page mode (start->hero.size == 0): card morphs directly to src (commit) or view (cancel)
	 * while cross-fading the scrolled page into the album cover on commit. */
	if (start->hero.size <= 0) {
		lv_area_t content = {view.x1, CONTENT_TOP, view.x2, view.y2};
		lv_area_t target_box = commit
			? clamp_area((lv_area_t){src.x, src.y, src.x + src.size - 1, src.y + src.size - 1}, content)
			: view;
		lv_area_t box = {
			.x1 = lerp_i32(start->box.x1, target_box.x1, p),
			.y1 = lerp_i32(start->box.y1, target_box.y1, p),
			.x2 = lerp_i32(start->box.x2, target_box.x2, p),
			.y2 = lerp_i32(start->box.y2, target_box.y2, p),
		};
		if (box.x2 < box.x1) box.x2 = box.x1;
		if (box.y2 < box.y1) box.y2 = box.y1;
		int32_t bw = box.x2 - box.x1 + 1, bh = box.y2 - box.y1 + 1;
		int32_t scale = (int32_t)(((int64_t)bw * 65536) / vw);
		if (scale < 1) scale = 1;
		if (commit) {
			int32_t src_r = cover_radius(src.size);
			int32_t end_top_r = src.y < CONTENT_TOP ? 0 : src_r;
			int32_t end_bot_r = src.y + src.size - 1 > view.y2 ? 0 : src_r;
			int32_t bump = ((1024 - p) * p + 128) / 256; /* 0 at endpoints, 1024 at p = 512 */
			int32_t base_top = lerp_i32(start->top_radius, end_top_r, p);
			int32_t base_bot = lerp_i32(start->bot_radius, end_bot_r, p);
			int32_t top_r = CARD_FLOAT_R > base_top ? lerp_i32(base_top, CARD_FLOAT_R, bump) : base_top;
			int32_t bot_r = CARD_FLOAT_R > base_bot ? lerp_i32(base_bot, CARD_FLOAT_R, bump) : base_bot;
			clamp_radii(&top_r, &bot_r, bw, bh);
			int32_t card_r = top_r > bot_r ? top_r : bot_r;
			int32_t base_sh = lerp_i32((int32_t)start->shadow, 0, p);
			int32_t shadow = SHADOW_MAX > base_sh ? lerp_i32(base_sh, SHADOW_MAX, bump) : base_sh;
			int32_t alpha = clamp_i32((720 - p) * 32 / 560, 0, 32);
			return (hero_frame_t){
				.box = box,
				.card_radius = card_r,
				.top_radius = top_r,
				.bot_radius = bot_r,
				.hero = {0, 0, 0},
				.radius = 0,
				.page_x = (int32_t)((int64_t)box.x1 * 65536),
				.page_y = (int32_t)((int64_t)box.y1 * 65536),
				.page_scale = scale,
				.bg_scale_q = lerp_i32(start->bg_scale_q, 1024, p),
				.bg_dim = (uint32_t)lerp_i32((int32_t)start->bg_dim, 32, p),
				.shadow = (uint32_t)shadow,
				.content_alpha = (uint32_t)alpha,
			};
		}
		int32_t top_r = lerp_i32(start->top_radius, 0, p);
		int32_t bot_r = lerp_i32(start->bot_radius, 0, p);
		clamp_radii(&top_r, &bot_r, bw, bh);
		int32_t card_r = top_r > bot_r ? top_r : bot_r;
		return (hero_frame_t){
			.box = box,
			.card_radius = card_r,
			.top_radius = top_r,
			.bot_radius = bot_r,
			.hero = {0, 0, 0},
			.radius = 0,
			.page_x = (int32_t)((int64_t)box.x1 * 65536),
			.page_y = (int32_t)((int64_t)box.y1 * 65536),
			.page_scale = scale,
			.bg_scale_q = lerp_i32(start->bg_scale_q, BG_MIN_SCALE, p),
			.bg_dim = (uint32_t)lerp_i32((int32_t)start->bg_dim, BG_MIN_DIM, p),
			.shadow = (uint32_t)lerp_i32((int32_t)start->shadow, 0, p),
			.content_alpha = 32,
		};
	}

	hero_rect_t end_hero = commit ? src : dst;
	int32_t c = lerp_i32(start->hero.size, end_hero.size, p);
	if (c < 1) c = 1;
	int32_t cx = lerp_i32(start->hero.x, end_hero.x, p);
	int32_t cy = lerp_i32(start->hero.y, end_hero.y, p);
	int32_t scale = (int32_t)(((int64_t)c * 65536) / dst.size);
	int32_t page_x = (int32_t)((int64_t)cx * 65536 - (int64_t)dst.x * scale);
	int32_t page_y = (int32_t)((int64_t)cy * 65536 - (int64_t)dst.y * scale);
	lv_area_t page = {
		.x1 = (page_x + 65535) >> 16,
		.y1 = (page_y + 65535) >> 16,
		.x2 = (int32_t)(((int64_t)page_x + (int64_t)vw * scale) >> 16) - 1,
		.y2 = (int32_t)(((int64_t)page_y + (int64_t)vh * scale) >> 16) - 1,
	};

	if (commit) {
		int32_t delta = ((1024 - p) * p + 1024) / 2048;
		int32_t p_card = p + delta;
		lv_area_t content = {view.x1, CONTENT_TOP, view.x2, view.y2};
		lv_area_t to_box = clamp_area((lv_area_t){cx, cy, cx + c - 1, cy + c - 1}, content);
		lv_area_t box = {
			.x1 = lerp_i32(start->box.x1, to_box.x1, p_card),
			.y1 = lerp_i32(start->box.y1, to_box.y1, p_card),
			.x2 = lerp_i32(start->box.x2, to_box.x2, p_card),
			.y2 = lerp_i32(start->box.y2, to_box.y2, p_card),
		};
		box = clamp_area(box, page);
		if (box.x2 < box.x1) box.x2 = box.x1;
		if (box.y2 < box.y1) box.y2 = box.y1;
		int32_t bw = box.x2 - box.x1 + 1, bh = box.y2 - box.y1 + 1;
		int32_t src_r = cover_radius(src.size);
		int32_t end_top_r = src.y < CONTENT_TOP ? 0 : src_r;
		int32_t end_bot_r = src.y + src.size - 1 > view.y2 ? 0 : src_r;
		int32_t top_r = lerp_i32(start->top_radius, end_top_r, p_card);
		int32_t bot_r = lerp_i32(start->bot_radius, end_bot_r, p_card);
		clamp_radii(&top_r, &bot_r, bw, bh);
		int32_t card_r = top_r > bot_r ? top_r : bot_r;
		int32_t alpha = clamp_i32((684 - p) * 32 / 460, 0, 32);
		return (hero_frame_t){
			.box = box,
			.card_radius = card_r,
			.top_radius = top_r,
			.bot_radius = bot_r,
			.hero = {.x = cx, .y = cy, .size = c},
			.radius = lerp_i32(start->radius, src_r, p),
			.page_x = page_x,
			.page_y = page_y,
			.page_scale = scale,
			.bg_scale_q = lerp_i32(start->bg_scale_q, 1024, p_card),
			.bg_dim = (uint32_t)lerp_i32((int32_t)start->bg_dim, 32, p_card),
			.shadow = (uint32_t)lerp_i32((int32_t)start->shadow, 0, p_card),
			.content_alpha = (uint32_t)alpha,
		};
	}

	lv_area_t box = {
		.x1 = lerp_i32(start->box.x1, view.x1, p),
		.y1 = lerp_i32(start->box.y1, view.y1, p),
		.x2 = lerp_i32(start->box.x2, view.x2, p),
		.y2 = lerp_i32(start->box.y2, view.y2, p),
	};
	box = clamp_area(box, page);
	if (box.x2 < box.x1) box.x2 = box.x1;
	if (box.y2 < box.y1) box.y2 = box.y1;
	int32_t bw = box.x2 - box.x1 + 1, bh = box.y2 - box.y1 + 1;
	int32_t top_r = lerp_i32(start->top_radius, 0, p);
	int32_t bot_r = lerp_i32(start->bot_radius, 0, p);
	clamp_radii(&top_r, &bot_r, bw, bh);
	int32_t card_r = top_r > bot_r ? top_r : bot_r;
	return (hero_frame_t){
		.box = box,
		.card_radius = card_r,
		.top_radius = top_r,
		.bot_radius = bot_r,
		.hero = {.x = cx, .y = cy, .size = c},
		.radius = lerp_i32(start->radius, cover_radius(dst.size), p),
		.page_x = page_x,
		.page_y = page_y,
		.page_scale = scale,
		.bg_scale_q = lerp_i32(start->bg_scale_q, BG_MIN_SCALE, p),
		.bg_dim = (uint32_t)lerp_i32((int32_t)start->bg_dim, BG_MIN_DIM, p),
		.shadow = (uint32_t)lerp_i32((int32_t)start->shadow, 0, p),
		.content_alpha = 32,
	};
}

void heromorph_mip_half(const uint16_t *src, int s, uint16_t *dst) {
	int h = s / 2;
	for (int y = 0; y < h; y++) {
		const uint16_t *r0 = src + (size_t)(2 * y) * (size_t)s;
		const uint16_t *r1 = r0 + s;
		uint16_t *d = dst + (size_t)y * (size_t)h;
		for (int x = 0; x < h; x++) {
			uint32_t a = r0[2 * x], b = r0[2 * x + 1], c = r1[2 * x], e = r1[2 * x + 1];
			uint32_t rb = ((a & 0xF81Fu) + (b & 0xF81Fu) + (c & 0xF81Fu) + (e & 0xF81Fu) + 0x1002u) >> 2;
			uint32_t g = ((a & 0x07E0u) + (b & 0x07E0u) + (c & 0x07E0u) + (e & 0x07E0u) + 0x0040u) >> 2;
			d[x] = (uint16_t)((rb & 0xF81Fu) | (g & 0x07E0u));
		}
	}
}

static void scale_nearest(const uint16_t *src, int s, uint16_t *dst, int n) {
	uint16_t sx[MAX_SCALE_SIDE];
	uint32_t step = ((uint32_t)s << 16) / (uint32_t)n;
	uint32_t u = step >> 1;
	for (int x = 0; x < n; x++, u += step) {
		int i = (int)(u >> 16);
		sx[x] = (uint16_t)(i < s ? i : s - 1);
	}
	uint32_t v = step >> 1;
	for (int y = 0; y < n; y++, v += step) {
		int sy = (int)(v >> 16);
		if (sy >= s) sy = s - 1;
		const uint16_t *sr = src + (size_t)sy * (size_t)s;
		uint16_t *dr = dst + (size_t)y * (size_t)n;
		int x = 0;
		if (x < n && (((uintptr_t)(dr + x) & 3u) != 0)) {
			dr[x] = sr[sx[x]];
			x++;
		}
		uint32_t *dw = (uint32_t *)(void *)(dr + x);
		int pairs = (n - x) >> 1;
		const uint16_t *sxp = sx + x;
		int p = 0;
		for (; p + 1 < pairs; p += 2) {
			uint32_t a0 = sr[sxp[0]], b0 = sr[sxp[1]];
			uint32_t a1 = sr[sxp[2]], b1 = sr[sxp[3]];
			sxp += 4;
			dw[p] = a0 | (b0 << 16);
			dw[p + 1] = a1 | (b1 << 16);
		}
		for (; p < pairs; p++) {
			uint32_t a0 = sr[sxp[0]], b0 = sr[sxp[1]];
			sxp += 2;
			dw[p] = a0 | (b0 << 16);
		}
		x += pairs << 1;
		if (x < n) dr[x] = sr[sx[x]];
	}
}

static void scale_bilinear(const uint16_t *src, int s, uint16_t *dst, int n) {
	int16_t ci[MAX_SCALE_SIDE];
	uint8_t cw[MAX_SCALE_SIDE];
	uint32_t inv = (uint32_t)(((uint64_t)s << 16) / (uint32_t)n);
	int64_t hi = (int64_t)(s - 1) << 16;
	for (int k = 0; k < n; k++) {
		int64_t u = ((((int64_t)k << 16) + 32768) * (int64_t)inv >> 16) - 32768;
		if (u < 0) u = 0;
		if (u > hi) u = hi;
		int32_t i = (int32_t)(u >> 16);
		uint32_t f = (uint32_t)(((u & 0xFFFF) + 1024) >> 11);
		if (f >= 32u) {
			i++;
			f = 0;
		}
		ci[k] = (int16_t)i;
		cw[k] = (uint8_t)f;
	}
	for (int y = 0; y < n; y++) {
		int64_t v = ((((int64_t)y << 16) + 32768) * (int64_t)inv >> 16) - 32768;
		if (v < 0) v = 0;
		if (v > hi) v = hi;
		int32_t ri = (int32_t)(v >> 16);
		uint32_t rw = (uint32_t)(((v & 0xFFFF) + 1024) >> 11);
		if (rw >= 32u) {
			ri++;
			rw = 0;
		}
		const uint16_t *r0 = src + (size_t)ri * (size_t)s;
		const uint16_t *r1 = rw ? r0 + s : r0;
		uint16_t *dr = dst + (size_t)y * (size_t)n;
		for (int x = 0; x < n; x++) {
			int32_t i = ci[x];
			uint32_t wx = cw[x];
			uint32_t c = wx ? mix(spread(r0[i]), spread(r0[i + 1]), wx) : spread(r0[i]);
			if (rw) {
				uint32_t d = wx ? mix(spread(r1[i]), spread(r1[i + 1]), wx) : spread(r1[i]);
				c = mix(c, d, rw);
			}
			dr[x] = pack(c);
		}
	}
}

void heromorph_scale(const uint16_t *src, int s, uint16_t *dst, int n) {
	if (n <= 0 || s <= 0 || n > MAX_SCALE_SIDE) return;
	if (n == s) {
		memcpy(dst, src, (size_t)n * (size_t)n * sizeof *dst);
		return;
	}
	if (n >= 100) {
		scale_nearest(src, s, dst, n);
		return;
	}
	scale_bilinear(src, s, dst, n);
}

/* ---- cached corner coverage tables (UI thread only) -------------------------- */

/* Top-left r x r corner coverage in 0..16 (4 x 4 supersampling) for card corners. */
static __attribute__((noinline)) const uint8_t *card_corner_cov(int32_t r) {
	enum { SLOTS = 4 };
	static struct {
		int32_t r;
		uint32_t used;
		uint8_t a[CARD_FLOAT_R * CARD_FLOAT_R];
	} cache[SLOTS];
	static uint32_t clk;
	if (r <= 0 || r > CARD_FLOAT_R) return NULL;
	int pick = 0;
	for (int i = 0; i < SLOTS; i++) {
		if (cache[i].r == r) {
			cache[i].used = ++clk;
			return cache[i].a;
		}
		if (cache[i].used < cache[pick].used) pick = i;
	}
	int32_t r8 = r * 8, r2 = r8 * r8;
	for (int32_t py = 0; py < r; py++) {
		int32_t dy = r - 1 - py;
		for (int32_t px = 0; px < r; px++) {
			int32_t dx = r - 1 - px;
			uint8_t v;
			if ((dx + 1) * (dx + 1) + (dy + 1) * (dy + 1) <= r * r) {
				v = 16;
			} else if (dx * dx + dy * dy >= r * r) {
				v = 0;
			} else {
				uint32_t inside = 0;
				for (int sy = 0; sy < 4; sy++) {
					int32_t cy = dy * 8 + sy * 2 + 1;
					int32_t cy2 = cy * cy;
					for (int sx = 0; sx < 4; sx++) {
						int32_t cx = dx * 8 + sx * 2 + 1;
						if (cx * cx + cy2 <= r2) inside++;
					}
				}
				v = (uint8_t)inside;
			}
			cache[pick].a[py * r + px] = v;
		}
	}
	cache[pick].r = r;
	cache[pick].used = ++clk;
	return cache[pick].a;
}

/* Top-left r x r corner coverage in 0..64 (8 x 8 supersampling, matching pxscale.c) for hero cover corners. */
static __attribute__((noinline)) const uint8_t *hero_corner_cov(int32_t r) {
	enum { SLOTS = 4, SS = 8 };
	static struct {
		int32_t r;
		uint32_t used;
		uint8_t a[HERO_MAX_R * HERO_MAX_R];
	} cache[SLOTS];
	static uint32_t clk;
	if (r <= 0 || r > HERO_MAX_R) return NULL;
	int pick = 0;
	for (int i = 0; i < SLOTS; i++) {
		if (cache[i].r == r) {
			cache[i].used = ++clk;
			return cache[i].a;
		}
		if (cache[i].used < cache[pick].used) pick = i;
	}
	int32_t c = 2 * r * SS;
	int32_t c2 = c * c;
	for (int32_t y = 0; y < r; y++) {
		int32_t fy = r - y, ny = r - y - 1;
		for (int32_t x = 0; x < r; x++) {
			int32_t fx = r - x, nx = r - x - 1;
			uint8_t v;
			if (fx * fx + fy * fy <= r * r) {
				v = 64;
			} else if (nx * nx + ny * ny >= r * r) {
				v = 0;
			} else {
				int n = 0;
				for (int j = 0; j < SS; j++) {
					int32_t dy = 2 * (y * SS + j) + 1 - c;
					int32_t dy2 = dy * dy;
					for (int i = 0; i < SS; i++) {
						int32_t dx = 2 * (x * SS + i) + 1 - c;
						if (dx * dx + dy2 <= c2) n++;
					}
				}
				v = (uint8_t)n;
			}
			cache[pick].a[y * r + x] = v;
		}
	}
	cache[pick].r = r;
	cache[pick].used = ++clk;
	return cache[pick].a;
}

static inline uint16_t blend64(uint16_t fg, uint16_t bg, uint32_t a) {
	if (a == 0) return bg;
	uint32_t na = 64u - a;
	uint32_t rb = ((fg & 0xF81Fu) * a + (bg & 0xF81Fu) * na + (32u << 11 | 32u)) >> 6;
	uint32_t g = ((fg & 0x07E0u) * a + (bg & 0x07E0u) * na + (32u << 5)) >> 6;
	return (uint16_t)((rb & 0xF81Fu) | (g & 0x07E0u));
}

/* ---- background (under) row rendering: segmented 32-bit word copy + dim ------ */

/* Contiguous 1:1 horizontal run [x0..x1] reading sr[sx0 .. sx0 + (x1 - x0)].
 * With bg_scale_q in 962..1024, there are at most 32 runs across 480 pixels. */
typedef struct {
	int16_t x0, x1, sx0;
} under_run_t;

static int build_under_runs(under_run_t *runs, int cap, int32_t x_lo, int32_t x_hi, uint32_t u0, uint32_t inv) {
	int n = 0;
	int32_t x = x_lo;
	uint32_t u = u0 + (uint32_t)x * inv;
	while (x <= x_hi) {
		if (n >= cap) return -1;
		int32_t sx0 = (int32_t)(u >> 16);
		int32_t rx0 = x;
		int32_t expect = sx0;
		while (x <= x_hi && (int32_t)(u >> 16) == expect) {
			x++;
			expect++;
			u += inv;
		}
		runs[n++] = (under_run_t){(int16_t)rx0, (int16_t)(x - 1), (int16_t)sx0};
	}
	return n;
}

/* Hoists switch(dim16) outside the runs loop: zero multiplies, zero per-run calls, and only ONE
 * ~48-byte case loop enters L1 I-cache per frame (dim16 is constant for all 704 rows of a frame). */
#define UNDER_RUNS_LOOP(EXPR) \
	for (int r = 0; r < nruns; r++) { \
		if (runs[r].x1 < xa) continue; \
		if (runs[r].x0 > mid_end) break; \
		int32_t a = runs[r].x0 > xa ? runs[r].x0 : xa; \
		int32_t b = runs[r].x1 < mid_end ? runs[r].x1 : mid_end; \
		uint16_t *d = dr + a; \
		const uint16_t *s = sr + runs[r].sx0 + (a - runs[r].x0); \
		int32_t len = b - a + 1; \
		if ((uintptr_t)d & 2u) { uint32_t v = *s++; *d++ = (uint16_t)(EXPR); len--; } \
		int32_t pairs = len >> 1; \
		uint32_t *dw = (uint32_t *)(void *)d; \
		if (((uintptr_t)s & 2u) == 0) { \
			const uint32_t *sw = (const uint32_t *)(const void *)s; \
			for (int32_t p = 0; p < pairs; p++) { uint32_t v = sw[p]; dw[p] = (EXPR); } \
		} else if (pairs > 0) { \
			const uint32_t *sw = (const uint32_t *)(const void *)(s - 1); \
			uint32_t prev = sw[0]; \
			for (int32_t p = 0; p < pairs; p++) { \
				uint32_t next = sw[p + 1]; \
				uint32_t v = (prev >> 16) | (next << 16); \
				prev = next; \
				dw[p] = (EXPR); \
			} \
		} \
		if (len & 1) { uint32_t v = s[pairs << 1]; d[pairs << 1] = (uint16_t)(EXPR); } \
	}

/* Draws span [xa..xb] of the receding background row sr into L1-resident dr. */
static __attribute__((noinline)) void under_span_runs(uint16_t *dr, const uint16_t *sr, int32_t xa, int32_t xb,
	int32_t vw, int32_t x_lo, int32_t x_hi, const under_run_t *runs, int nruns, int64_t u0, uint32_t inv,
	uint32_t dim16) {
	if (xa < x_lo) {
		int32_t e = xb < x_lo - 1 ? xb : x_lo - 1;
		uint16_t p = (uint16_t)dim16x2(sr[0], dim16);
		for (int32_t x = xa; x <= e; x++) dr[x] = p;
		xa = e + 1;
		if (xa > xb) return;
	}
	int32_t mid_end = xb < x_hi ? xb : x_hi;
	if (xa <= mid_end) {
		if (nruns > 0) {
			switch (dim16) {
			case 16:
				for (int r = 0; r < nruns; r++) {
					if (runs[r].x1 < xa) continue;
					if (runs[r].x0 > mid_end) break;
					int32_t a = runs[r].x0 > xa ? runs[r].x0 : xa;
					int32_t b = runs[r].x1 < mid_end ? runs[r].x1 : mid_end;
					memcpy(dr + a, sr + runs[r].sx0 + (a - runs[r].x0), (size_t)(b - a + 1) * sizeof *dr);
				}
				break;
			case 15: UNDER_RUNS_LOOP(v - ((v & 0x86108610u) >> 4)); break;
			case 14: UNDER_RUNS_LOOP(v - ((v & 0xC718C718u) >> 3)); break;
			case 13: UNDER_RUNS_LOOP(v - ((v & 0xC718C718u) >> 3) - ((v & 0x86108610u) >> 4)); break;
			case 12: UNDER_RUNS_LOOP(((v & 0xF7DEF7DEu) >> 1) + ((v & 0xE79CE79Cu) >> 2)); break;
			case 11: UNDER_RUNS_LOOP(((v & 0xF7DEF7DEu) >> 1) + ((v & 0xC718C718u) >> 3) + ((v & 0x86108610u) >> 4)); break;
			case 10: UNDER_RUNS_LOOP(((v & 0xF7DEF7DEu) >> 1) + ((v & 0xC718C718u) >> 3)); break;
			case 9:  UNDER_RUNS_LOOP(((v & 0xF7DEF7DEu) >> 1) + ((v & 0x86108610u) >> 4)); break;
			case 8:  UNDER_RUNS_LOOP((v & 0xF7DEF7DEu) >> 1); break;
			case 7:  UNDER_RUNS_LOOP(((v & 0xF7DEF7DEu) >> 1) - ((v & 0x86108610u) >> 4)); break;
			default: UNDER_RUNS_LOOP(((v & 0xE79CE79Cu) >> 2) + ((v & 0xC718C718u) >> 3)); break; /* 6 */
			}
		} else {
			uint32_t u = (uint32_t)(u0 + (int64_t)xa * inv);
			for (int32_t x = xa; x <= mid_end; x++, u += inv)
				dr[x] = (uint16_t)dim16x2(sr[u >> 16], dim16);
		}
		xa = mid_end + 1;
	}
	if (xa <= xb) {
		uint16_t p = (uint16_t)dim16x2(sr[vw - 1], dim16);
		for (int32_t x = xa; x <= xb; x++) dr[x] = p;
	}
}

/* ---- shadow (operates in L1-resident row buffer) ----------------------------- */

/* Darkens a span [xa..xb] in-place by constant factor d/16 using SWAR 2-pixel shift-add. */
static inline void dim_span_inplace(uint16_t *dr, int32_t xa, int32_t xb, uint32_t d) {
	if (d >= 16u || xa > xb) return;
	int32_t x = xa;
	if (x <= xb && (((uintptr_t)(dr + x) & 3u) != 0)) {
		dr[x] = (uint16_t)dim16x2(dr[x], d);
		x++;
	}
	int32_t pairs = (xb - x + 1) >> 1;
	uint32_t *dw = (uint32_t *)(void *)(dr + x);
	switch (d) {
	case 15: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = v - ((v & 0x86108610u) >> 4); } break;
	case 14: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = v - ((v & 0xC718C718u) >> 3); } break;
	case 13: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = v - ((v & 0xC718C718u) >> 3) - ((v & 0x86108610u) >> 4); } break;
	case 12: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = ((v & 0xF7DEF7DEu) >> 1) + ((v & 0xE79CE79Cu) >> 2); } break;
	case 11: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = ((v & 0xF7DEF7DEu) >> 1) + ((v & 0xC718C718u) >> 3) + ((v & 0x86108610u) >> 4); } break;
	case 10: for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = ((v & 0xF7DEF7DEu) >> 1) + ((v & 0xC718C718u) >> 3); } break;
	case 9:  for (int32_t p = 0; p < pairs; p++) { uint32_t v = dw[p]; dw[p] = ((v & 0xF7DEF7DEu) >> 1) + ((v & 0x86108610u) >> 4); } break;
	default: for (int32_t p = 0; p < pairs; p++) dw[p] = dim16x2(dw[p], d); break;
	}
	x += pairs << 1;
	if (x <= xb) dr[x] = (uint16_t)dim16x2(dr[x], d);
}

/* round(sqrt(d2)) for d2 below SHADOW_REACH^2: the distance from a shadow corner's centre. */
#define SHADOW_REACH (CARD_FLOAT_R + SHADOW_W)
static uint8_t shadow_root[SHADOW_REACH * SHADOW_REACH];

static void shadow_root_init(void) {
	if (shadow_root[SHADOW_REACH * SHADOW_REACH - 1]) return;
	int32_t v = 0;
	for (int32_t d2 = 0; d2 < SHADOW_REACH * SHADOW_REACH; d2++) {
		while ((2 * v + 1) * (2 * v + 1) <= 4 * d2) v++;
		shadow_root[d2] = (uint8_t)v;
	}
}

static inline void shade_px_s(uint16_t *p, uint32_t s) {
	uint32_t c = ((spread(*p) * s + ROUND565) >> 5) & MASK565;
	*p = pack(c);
}

/* Darkens row y's spans by the card's soft rounded shadow (cast SHADOW_DY down).
 * Straight vertical edges (qy == 0, ~95% of card height) need zero multiplies and zero sqrt lookups. */
static __attribute__((noinline)) void shadow_row(uint16_t *dr, int32_t y, int32_t spans[2][2], int n, lv_area_t box,
	int32_t tr, int32_t br, const uint8_t *shade) {
	int32_t y1 = box.y1 + SHADOW_DY, y2 = box.y2 + SHADOW_DY;
	int32_t r = y * 2 < y1 + y2 ? tr : br;
	int32_t iy1 = y1 + r, iy2 = y2 - r;
	int32_t qy = y < iy1 ? iy1 - y : y > iy2 ? y - iy2 : 0;
	if (qy - r >= SHADOW_W) return;
	int32_t ix1 = box.x1 + r, ix2 = box.x2 - r;
	int32_t reach = r + SHADOW_W;

	if (qy == 0) {
		/* Fast path for straight vertical edges (~95% of card height): d = box.x1 - x (left) or x - box.x2 (right). */
		for (int k = 0; k < n; k++) {
			int32_t sa = spans[k][0], sb = spans[k][1];
			int32_t la = sa > box.x1 - SHADOW_W + 1 ? sa : box.x1 - SHADOW_W + 1;
			int32_t lb = sb < box.x1 ? sb : box.x1;
			for (int32_t x = la; x <= lb; x++) shade_px_s(&dr[x], shade[box.x1 - x]);
			int32_t ra = sa > box.x2 ? sa : box.x2;
			int32_t rb = sb < box.x2 + SHADOW_W - 1 ? sb : box.x2 + SHADOW_W - 1;
			for (int32_t x = ra; x <= rb; x++) shade_px_s(&dr[x], shade[x - box.x2]);
		}
		return;
	}

	int32_t qy2 = qy * qy, reach2 = reach * reach;
	for (int k = 0; k < n; k++) {
		int32_t xa = spans[k][0] > ix1 - reach + 1 ? spans[k][0] : ix1 - reach + 1;
		int32_t xb = spans[k][1] < ix2 + reach - 1 ? spans[k][1] : ix2 + reach - 1;
		if (xa > xb) continue;
		/* Left corner [xa .. min(xb, ix1 - 1)]: incremental d2 (zero multiplies in loop) */
		int32_t l_end = xb < ix1 - 1 ? xb : ix1 - 1;
		if (xa <= l_end) {
			int32_t qx = ix1 - xa;
			int32_t d2 = qx * qx + qy2;
			for (int32_t x = xa; x <= l_end; x++) {
				if (d2 < reach2) {
					int32_t d = (int32_t)shadow_root[d2] - r;
					if (d < SHADOW_W) shade_px_s(&dr[x], shade[d < 0 ? 0 : d]);
				}
				d2 -= 2 * qx - 1;
				qx--;
			}
		}
		/* Constant-shade middle band [max(xa, ix1) .. min(xb, ix2)] using SWAR 2-pixel shift-add */
		int32_t m_lo = xa > ix1 ? xa : ix1;
		int32_t m_hi = xb < ix2 ? xb : ix2;
		int32_t dm = qy - r < 0 ? 0 : qy - r;
		if (m_lo <= m_hi && dm < SHADOW_W) dim_span_inplace(dr, m_lo, m_hi, ((uint32_t)shade[dm] + 1u) >> 1);
		/* Right corner [max(xa, ix2 + 1) .. xb]: incremental d2 (zero multiplies in loop) */
		int32_t r_start = xa > ix2 + 1 ? xa : ix2 + 1;
		if (r_start <= xb) {
			int32_t qx = r_start - ix2;
			int32_t d2 = qx * qx + qy2;
			for (int32_t x = r_start; x <= xb; x++) {
				if (d2 < reach2) {
					int32_t d = (int32_t)shadow_root[d2] - r;
					if (d < SHADOW_W) shade_px_s(&dr[x], shade[d < 0 ? 0 : d]);
				}
				d2 += 2 * qx + 1;
				qx++;
			}
		}
	}
}

/* ---- card row rendering (horizontal nearest + vertical 3-level AA) ----------- */

/* Computes the horizontal cover hole [hx1..hx2] (opaque interior of the cover that composite_hero_row will
 * overwrite) for row y, clipped to [box.x1..box.x2]. Returns hx1 > hx2 when row y has no opaque hole. */
static void hero_hole(const hero_frame_t *f, lv_area_t box, int32_t side, int32_t y, int32_t *hx1, int32_t *hx2) {
	int32_t hy1 = f->hero.y, hy2 = hy1 + side - 1;
	if (side < 1 || y < hy1 || y > hy2) {
		*hx1 = 1;
		*hx2 = 0;
		return;
	}
	int32_t hr = f->radius;
	bool corner_row = hr > 0 && (y < hy1 + hr || y > hy2 - hr);
	int32_t a = corner_row ? f->hero.x + hr : f->hero.x;
	int32_t b = corner_row ? f->hero.x + side - 1 - hr : f->hero.x + side - 1;
	if (a < box.x1) a = box.x1;
	if (b > box.x2) b = box.x2;
	*hx1 = a;
	*hx2 = b;
}

/* Samples one screen row y of the aspect-fill album cover for f->box into out[vis.x1..vis.x2]. */
static __attribute__((noinline)) void sample_cover_row(uint16_t *out, const uint16_t *cs, int cs_size,
	lv_area_t box, lv_area_t vis, int32_t y, int align_y) {
	int32_t bw = box.x2 - box.x1 + 1, bh = box.y2 - box.y1 + 1;
	int32_t side = bw > bh ? bw : bh;
	if (side < 1) side = 1;
	int32_t cov_x0 = box.x1 + (bw - side) / 2;
	int32_t cov_y0 = align_y > 0 ? box.y2 + 1 - side : align_y < 0 ? box.y1 : box.y1 + (bh - side) / 2;
	uint32_t step = ((uint32_t)cs_size << 16) / (uint32_t)side;
	int32_t cy = y - cov_y0;
	if (cy < 0) cy = 0;
	int32_t sy = (int32_t)(((uint64_t)(uint32_t)cy * step + (step >> 1)) >> 16);
	if (sy >= cs_size) sy = cs_size - 1;
	const uint16_t *sr = cs + (size_t)sy * (size_t)cs_size;
	int32_t cx0 = vis.x1 - cov_x0;
	uint32_t u = (uint32_t)((uint64_t)(uint32_t)(cx0 > 0 ? cx0 : 0) * step + (step >> 1));
	uint32_t max_u = ((uint32_t)cs_size << 16) - 1u;
	int32_t x_hi = vis.x2;
	while (x_hi >= vis.x1 && (uint64_t)u + (uint64_t)(uint32_t)(x_hi - vis.x1) * step > max_u) x_hi--;
	int32_t x = vis.x1;
	if (x <= x_hi && (x & 1)) {
		out[x++] = sr[u >> 16];
		u += step;
	}
	int32_t pairs = (x_hi - x + 1) >> 1;
	uint32_t *dw = (uint32_t *)(void *)(out + x);
	for (int32_t p = 0; p < pairs; p++) {
		uint32_t a = sr[u >> 16];
		u += step;
		uint32_t b = sr[u >> 16];
		u += step;
		dw[p] = a | (b << 16);
	}
	x += pairs << 1;
	if (x <= x_hi) out[x++] = sr[u >> 16];
	uint16_t last = sr[cs_size - 1];
	for (; x <= vis.x2; x++) out[x] = last;
}

/* Single-row horizontal nearest sample into dr[xa..xb] (4-byte aligned 32-bit stores). */
static void card_span_nn(uint16_t *dr, const uint16_t *sr, int32_t xa, int32_t xb, int32_t vw,
	int32_t x_lo, int32_t x_hi, int64_t u_base, uint32_t inv) {
	if (xa < x_lo) {
		int32_t e = xb < x_lo - 1 ? xb : x_lo - 1;
		uint16_t p0 = sr[0];
		for (int32_t x = xa; x <= e; x++) dr[x] = p0;
		xa = e + 1;
		if (xa > xb) return;
	}
	int32_t mid_end = xb < x_hi ? xb : x_hi;
	if (xa <= mid_end) {
		int32_t x = xa;
		uint32_t u = (uint32_t)(u_base + (int64_t)x * inv);
		if (x <= mid_end && (x & 1)) {
			dr[x++] = sr[u >> 16];
			u += inv;
		}
		int32_t pairs = (mid_end - x + 1) >> 1;
		uint32_t *dw = (uint32_t *)(void *)(dr + x);
		for (int32_t p = 0; p < pairs; p++) {
			uint32_t a = sr[u >> 16];
			u += inv;
			uint32_t b = sr[u >> 16];
			u += inv;
			dw[p] = a | (b << 16);
		}
		x += pairs << 1;
		if (x <= mid_end) dr[x] = sr[u >> 16];
		xa = mid_end + 1;
	}
	if (xa <= xb) {
		uint16_t p1 = sr[vw - 1];
		for (int32_t x = xa; x <= xb; x++) dr[x] = p1;
	}
}

/* Two-row vertical 3-level AA + horizontal nearest sample directly into dr[xa..xb]:
 * preserves 1 px horizontal hairlines and vertical text balance with zero intermediate row cache. */
static void card_span_vaa(uint16_t *dr, const uint16_t *sr0, const uint16_t *sr1, int32_t xa, int32_t xb, int32_t vw,
	int32_t x_lo, int32_t x_hi, int64_t u_base, uint32_t inv) {
	if (xa < x_lo) {
		int32_t e = xb < x_lo - 1 ? xb : x_lo - 1;
		uint32_t a = sr0[0], b = sr1[0];
		uint16_t p0 = (uint16_t)((a & b) + (((a ^ b) & 0xF7DEu) >> 1));
		for (int32_t x = xa; x <= e; x++) dr[x] = p0;
		xa = e + 1;
		if (xa > xb) return;
	}
	int32_t mid_end = xb < x_hi ? xb : x_hi;
	if (xa <= mid_end) {
		int32_t x = xa;
		uint32_t u = (uint32_t)(u_base + (int64_t)x * inv);
		if (x <= mid_end && (x & 1)) {
			uint32_t i = u >> 16;
			u += inv;
			uint32_t a = sr0[i], b = sr1[i];
			dr[x++] = (uint16_t)((a & b) + (((a ^ b) & 0xF7DEu) >> 1));
		}
		int32_t pairs = (mid_end - x + 1) >> 1;
		uint32_t *dw = (uint32_t *)(void *)(dr + x);
		for (int32_t p = 0; p < pairs; p++) {
			uint32_t i0 = u >> 16;
			u += inv;
			uint32_t i1 = u >> 16;
			u += inv;
			uint32_t va = (uint32_t)sr0[i0] | ((uint32_t)sr0[i1] << 16);
			uint32_t vb = (uint32_t)sr1[i0] | ((uint32_t)sr1[i1] << 16);
			dw[p] = avg565x2(va, vb);
		}
		x += pairs << 1;
		if (x <= mid_end) {
			uint32_t i = u >> 16;
			uint32_t a = sr0[i], b = sr1[i];
			dr[x] = (uint16_t)((a & b) + (((a ^ b) & 0xF7DEu) >> 1));
		}
		xa = mid_end + 1;
	}
	if (xa <= xb) {
		uint32_t a = sr0[vw - 1], b = sr1[vw - 1];
		uint16_t p1 = (uint16_t)((a & b) + (((a ^ b) & 0xF7DEu) >> 1));
		for (int32_t x = xa; x <= xb; x++) dr[x] = p1;
	}
}

/* Blends dr[xa..xb] (in-place) over br[xa..xb] (or flat bg_flat) at alpha a32 in 1..31.
 * Kept out-of-line so the hot drag path (a32 == 32) stays compact in L1 I-cache. */
static __attribute__((noinline)) void blend_span_over(uint16_t *dr, int32_t xa, int32_t xb, uint32_t a32,
	const uint16_t *br, uint16_t bg_flat) {
	int32_t x = xa;
	if (x <= xb && (x & 1)) {
		uint16_t bg = br ? br[x] : bg_flat;
		dr[x] = pack(mix(spread(bg), spread(dr[x]), a32));
		x++;
	}
	int32_t pairs = (xb - x + 1) >> 1;
	uint32_t *dw = (uint32_t *)(void *)(dr + x);
	if (br) {
		const uint32_t *bp = (const uint32_t *)(const void *)(br + x);
		for (int32_t p = 0; p < pairs; p++) dw[p] = blend32x2(dw[p], bp[p], a32);
	} else {
		uint32_t bg2 = (uint32_t)bg_flat | ((uint32_t)bg_flat << 16);
		for (int32_t p = 0; p < pairs; p++) dw[p] = blend32x2(dw[p], bg2, a32);
	}
	x += pairs << 1;
	if (x <= xb) {
		uint16_t bg = br ? br[x] : bg_flat;
		dr[x] = pack(mix(spread(bg), spread(dr[x]), a32));
	}
}

/* ---- clipped row-by-row hero cover compositing (zero hero_px buffer) --------- */

typedef struct {
	bool vis;
	const uint16_t *src;
	int src_size;
	int32_t side;
	int32_t hx0, hx1; /* visible screen x range [hx0..hx1] */
	int32_t hr;       /* clamped corner radius */
	const uint8_t *cov;
	bool bilinear;
	uint32_t step;    /* nearest step */
	int16_t ci[100];  /* bilinear x indices (only when side < 100) */
	uint8_t cw[100];
} hero_row_ctx_t;

static void hero_ensure_mip(heromorph_t *m) {
	if (m->mip_px || m->mip_tried || !m->src_px || m->src_size < 128 || (m->src_size & 1) != 0) return;
	m->mip_tried = true;
	int half = m->src_size / 2;
	m->mip_px = malloc((size_t)half * (size_t)half * sizeof *m->mip_px);
	if (m->mip_px) heromorph_mip_half(m->src_px, m->src_size, m->mip_px);
}

static __attribute__((noinline)) void hero_ctx_init(hero_row_ctx_t *h, heromorph_t *m, const hero_frame_t *f, lv_area_t box,
	const lv_area_t *clip) {
	memset(h, 0, sizeof *h);
	int32_t side = f->hero.size > m->max_hero ? m->max_hero : f->hero.size;
	if (side < 1) return;
	int32_t hx0 = f->hero.x > box.x1 ? f->hero.x : box.x1;
	int32_t hx1 = f->hero.x + side - 1 < box.x2 ? f->hero.x + side - 1 : box.x2;
	if (hx0 < clip->x1) hx0 = clip->x1;
	if (hx1 > clip->x2) hx1 = clip->x2;
	if (hx0 > hx1 || f->hero.y > box.y2 || f->hero.y + side - 1 < box.y1) return;

	h->vis = true;
	h->side = side;
	h->hx0 = hx0;
	h->hx1 = hx1;
	h->hr = f->radius > side / 2 ? side / 2 : f->radius;
	if (h->hr > HERO_MAX_R) h->hr = HERO_MAX_R;
	if (h->hr > 0) h->cov = hero_corner_cov(h->hr);

	if (m->src_px) {
		if (side <= m->src_size / 2) hero_ensure_mip(m);
		if (m->mip_px && side <= m->src_size / 2) {
			h->src = m->mip_px;
			h->src_size = m->src_size / 2;
		} else {
			h->src = m->src_px;
			h->src_size = m->src_size;
		}
		h->bilinear = side < 100 && side != h->src_size;
		if (h->bilinear) {
			uint32_t inv = (uint32_t)(((uint64_t)h->src_size << 16) / (uint32_t)side);
			int64_t hi = (int64_t)(h->src_size - 1) << 16;
			for (int32_t k = 0; k < side; k++) {
				int64_t u = ((((int64_t)k << 16) + 32768) * (int64_t)inv >> 16) - 32768;
				if (u < 0) u = 0;
				if (u > hi) u = hi;
				int32_t i = (int32_t)(u >> 16);
				uint32_t fr = (uint32_t)(((u & 0xFFFF) + 1024) >> 11);
				if (fr >= 32u) {
					i++;
					fr = 0;
				}
				h->ci[k] = (int16_t)i;
				h->cw[k] = (uint8_t)fr;
			}
			h->step = inv;
		} else {
			h->step = ((uint32_t)h->src_size << 16) / (uint32_t)side;
		}
	}
}

/* Composites only visible row y of the hero cover directly into L1-resident dr, rounding cover corners in-place. */
static __attribute__((noinline)) void composite_hero_row(uint16_t *dr, const hero_row_ctx_t *h, const heromorph_t *m,
	const hero_frame_t *f, int32_t y) {
	int32_t hy = y - f->hero.y;
	int32_t side = h->side;
	int32_t hx0 = h->hx0, hx1 = h->hx1;
	int32_t hr = h->hr;
	bool corner_row = hr > 0 && h->cov && (hy < hr || hy >= side - hr);

	/* Save the <= hr background pixels on left/right cover corners before overwriting dr. */
	uint16_t lbg[HERO_MAX_R], rbg[HERO_MAX_R];
	int32_t lx0 = f->hero.x, lx1 = f->hero.x + hr - 1;
	int32_t rx0 = f->hero.x + side - hr, rx1 = f->hero.x + side - 1;
	if (corner_row) {
		int32_t a = lx0 > hx0 ? lx0 : hx0, b = lx1 < hx1 ? lx1 : hx1;
		for (int32_t x = a; x <= b; x++) lbg[x - lx0] = dr[x];
		a = rx0 > hx0 ? rx0 : hx0;
		b = rx1 < hx1 ? rx1 : hx1;
		for (int32_t x = a; x <= b; x++) rbg[x - rx0] = dr[x];
	}

	if (!h->src) {
		uint16_t fill = m->fill_565;
		for (int32_t x = hx0; x <= hx1; x++) dr[x] = fill;
	} else if (side == h->src_size) {
		const uint16_t *sr = h->src + (size_t)hy * (size_t)h->src_size + (size_t)(hx0 - f->hero.x);
		memcpy(dr + hx0, sr, (size_t)(hx1 - hx0 + 1) * sizeof *dr);
	} else if (!h->bilinear) {
		uint32_t step = h->step;
		int32_t sy = (int32_t)(((uint64_t)(uint32_t)hy * step + (step >> 1)) >> 16);
		if (sy >= h->src_size) sy = h->src_size - 1;
		const uint16_t *sr = h->src + (size_t)sy * (size_t)h->src_size;
		uint32_t u = (uint32_t)((uint64_t)(uint32_t)(hx0 - f->hero.x) * step + (step >> 1));
		uint32_t max_u = ((uint32_t)h->src_size << 16) - 1u;
		int32_t x_hi = hx1;
		while (x_hi >= hx0 && (uint64_t)u + (uint64_t)(uint32_t)(x_hi - hx0) * step > max_u) x_hi--;
		int32_t x = hx0;
		if (x <= x_hi && (x & 1)) {
			dr[x++] = sr[u >> 16];
			u += step;
		}
		int32_t pairs = (x_hi - x + 1) >> 1;
		uint32_t *dw = (uint32_t *)(void *)(dr + x);
		for (int32_t p = 0; p < pairs; p++) {
			uint32_t a = sr[u >> 16];
			u += step;
			uint32_t b = sr[u >> 16];
			u += step;
			dw[p] = a | (b << 16);
		}
		x += pairs << 1;
		if (x <= x_hi) dr[x++] = sr[u >> 16];
		uint16_t last = sr[h->src_size - 1];
		for (; x <= hx1; x++) dr[x] = last;
	} else {
		int64_t hi = (int64_t)(h->src_size - 1) << 16;
		int64_t v = ((((int64_t)hy << 16) + 32768) * (int64_t)h->step >> 16) - 32768;
		if (v < 0) v = 0;
		if (v > hi) v = hi;
		int32_t ri = (int32_t)(v >> 16);
		uint32_t rw = (uint32_t)(((v & 0xFFFF) + 1024) >> 11);
		if (rw >= 32u) {
			ri++;
			rw = 0;
		}
		const uint16_t *r0 = h->src + (size_t)ri * (size_t)h->src_size;
		const uint16_t *r1 = rw ? r0 + h->src_size : r0;
		for (int32_t x = hx0; x <= hx1; x++) {
			int32_t k = x - f->hero.x;
			int32_t i = h->ci[k];
			uint32_t wx = h->cw[k];
			uint32_t c = wx ? mix(spread(r0[i]), spread(r0[i + 1]), wx) : spread(r0[i]);
			if (rw) {
				uint32_t d = wx ? mix(spread(r1[i]), spread(r1[i + 1]), wx) : spread(r1[i]);
				c = mix(c, d, rw);
			}
			dr[x] = pack(c);
		}
	}

	if (corner_row) {
		int32_t cy = hy < hr ? hy : side - 1 - hy;
		const uint8_t *crow = h->cov + (size_t)cy * (size_t)hr;
		int32_t a = lx0 > hx0 ? lx0 : hx0, b = lx1 < hx1 ? lx1 : hx1;
		for (int32_t x = a; x <= b; x++) {
			uint32_t cov = crow[x - lx0];
			if (cov < 64u) dr[x] = blend64(dr[x], lbg[x - lx0], cov);
		}
		a = rx0 > hx0 ? rx0 : hx0;
		b = rx1 < hx1 ? rx1 : hx1;
		for (int32_t x = a; x <= b; x++) {
			uint32_t cov = crow[rx1 - x];
			if (cov < 64u) dr[x] = blend64(dr[x], rbg[x - rx0], cov);
		}
	}
}

/* ---- single-pass row-by-row compositor directly into LVGL layer draw_buf ----- */

static void write_row_to_buf(lv_draw_buf_t *dbuf, const lv_area_t *buf_area, int32_t y, int32_t x1, int32_t x2,
	const uint16_t *row) {
	int32_t dy = y - buf_area->y1;
	int32_t dx = x1 - buf_area->x1;
	int32_t len = x2 - x1 + 1;
	uint8_t *dst_line = dbuf->data + (size_t)dy * (size_t)dbuf->header.stride;
	if (dbuf->header.cf == LV_COLOR_FORMAT_RGB565) {
		memcpy(dst_line + (size_t)dx * 2u, row + x1, (size_t)len * 2u);
		return;
	}
	if (dbuf->header.cf == LV_COLOR_FORMAT_XRGB8888 || dbuf->header.cf == LV_COLOR_FORMAT_ARGB8888) {
		uint32_t *dst32 = (uint32_t *)(void *)dst_line + dx;
		for (int32_t i = 0; i < len; i++) {
			uint32_t p = row[x1 + i];
			uint32_t r = (p >> 11) & 31u, g = (p >> 5) & 63u, b = p & 31u;
			r = (r << 3) | (r >> 2);
			g = (g << 2) | (g >> 4);
			b = (b << 3) | (b >> 2);
			dst32[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
		}
	}
}

static void render_clip(heromorph_t *m, const hero_frame_t *f, lv_draw_buf_t *dbuf, const lv_area_t *buf_area,
	const lv_area_t *clip) {
	int32_t vw = m->view.x2 - m->view.x1 + 1;
	int32_t vh = m->view.y2 - m->view.y1 + 1;

	/* 1. Background (under) setup */
	uint32_t under_inv = (uint32_t)((1024u << 16) / (uint32_t)f->bg_scale_q);
	int32_t ox = (int32_t)(((int64_t)vw << 15) - ((int64_t)vw * f->bg_scale_q << 5));
	int32_t oy = (int32_t)(((int64_t)vh << 15) - ((int64_t)vh * f->bg_scale_q << 5));
	uint32_t dim16 = (f->bg_dim + 1u) >> 1;
	if (dim16 > 16u) dim16 = 16u;
	/* A light page dimmed toward black turns muddy grey: there it steps back by a third as much. */
	if (style_appearance() == APPEARANCE_LIGHT) dim16 = 16u - (16u - dim16) / 3u;
	bool under_exact = f->bg_scale_q >= 1024 && dim16 >= 16u;

	int64_t ux0 = (((int64_t)32768 - ox) * (int64_t)under_inv) >> 16;
	int64_t vy0 = (((int64_t)32768 - oy) * (int64_t)under_inv) >> 16;
	int64_t max_u_under = ((int64_t)vw << 16) - 1;
	int32_t ux_lo = 0, ux_hi = vw - 1;
	under_run_t under_runs[64];
	int nruns = 0;
	if (!under_exact) {
		while (ux_lo < vw && ux0 + (int64_t)ux_lo * under_inv < 0) ux_lo++;
		while (ux_hi >= ux_lo && ux0 + (int64_t)ux_hi * under_inv > max_u_under) ux_hi--;
		if (ux_lo <= ux_hi) nruns = build_under_runs(under_runs, 64, ux_lo, ux_hi, (uint32_t)ux0, under_inv);
	}

	/* 2. Shadow & card corner setup */
	int32_t tr = f->top_radius > CARD_FLOAT_R ? CARD_FLOAT_R : f->top_radius;
	int32_t br = f->bot_radius > CARD_FLOAT_R ? CARD_FLOAT_R : f->bot_radius;
	uint8_t shade[SHADOW_W];
	int shade_n = f->shadow ? SHADOW_W : 0;
	if (shade_n) {
		if (tr > 0 || br > 0) shadow_root_init();
		for (int d = 0; d < SHADOW_W; d++) {
			uint32_t e = (uint32_t)(SHADOW_W - d);
			shade[d] = (uint8_t)(32u - (f->shadow * e * e + SHADOW_W * SHADOW_W / 2) / (SHADOW_W * SHADOW_W));
		}
	}
	const uint8_t *top_cov = tr > 0 ? card_corner_cov(tr) : NULL;
	const uint8_t *bot_cov = br > 0 ? card_corner_cov(br) : NULL;

	/* 3. Card & hero setup */
	bool card_vis = f->box.x1 <= clip->x2 && f->box.x2 >= clip->x1 &&
	                f->box.y1 <= clip->y2 && f->box.y2 >= clip->y1;
	lv_area_t box = clamp_area(f->box, m->view);
	lv_area_t cbox = clamp_area(box, *clip);
	int32_t side = f->hero.size > m->max_hero ? m->max_hero : f->hero.size;
	bool hero_full = card_vis && side > 0 && f->hero.x <= box.x1 && f->hero.y <= box.y1 &&
	                 f->hero.x + side - 1 >= box.x2 && f->hero.y + side - 1 >= box.y2;

	uint32_t a32 = f->content_alpha > 32u ? 32u : f->content_alpha;
	bool card_1to1 = f->page_scale == 65536 && !(f->page_x & 0xFFFF) && !(f->page_y & 0xFFFF) && a32 >= 32u;
	uint32_t card_inv = 0;
	int64_t cu_base = 0, cv_base = 0, max_cv = ((int64_t)(vh - 1)) << 16;
	int32_t cx_lo = cbox.x1, cx_hi = cbox.x2;
	if (card_vis && !hero_full && !card_1to1 && a32 > 0) {
		card_inv = (uint32_t)(((uint64_t)1 << 32) / (uint32_t)f->page_scale);
		cu_base = (((int64_t)32768 - f->page_x) * (int64_t)card_inv) >> 16;
		cv_base = ((((int64_t)32768 - f->page_y) * (int64_t)card_inv) >> 16) - 16384;
		int64_t max_cu = ((int64_t)vw << 16) - 1;
		while (cx_lo <= cbox.x2 && cu_base + (int64_t)cx_lo * card_inv < 0) cx_lo++;
		while (cx_hi >= cx_lo && cu_base + (int64_t)cx_hi * card_inv > max_cu) cx_hi--;
	}

	/* Scrolled cross-fade cover source (only when a32 < 32 during scrolled commit settle) */
	const uint16_t *cs = NULL;
	int cs_size = 0, cov_align_y = 0;
	if (card_vis && m->scrolled && a32 < 32u && m->src_px) {
		int32_t bw = f->box.x2 - f->box.x1 + 1, bh = f->box.y2 - f->box.y1 + 1;
		int32_t side_cov = bw > bh ? bw : bh;
		if (side_cov <= m->src_size / 2) hero_ensure_mip(m);
		if (m->mip_px && side_cov <= m->src_size / 2) {
			cs = m->mip_px;
			cs_size = m->src_size / 2;
		} else {
			cs = m->src_px;
			cs_size = m->src_size;
		}
		if (m->src.y < CONTENT_TOP && m->src.y + m->src.size - 1 <= m->view.y2) cov_align_y = 1;
		else if (m->src.y >= CONTENT_TOP && m->src.y + m->src.size - 1 > m->view.y2) cov_align_y = -1;
	}
	uint16_t bg_flat = m->scrolled ? m->fill_565 : m->bg_flat;

	hero_row_ctx_t hctx;
	if (card_vis) hero_ctx_init(&hctx, m, f, box, clip);
	else hctx.vis = false;

	/* L1-cache-resident working scanlines */
	uint16_t row[SCREEN_W] __attribute__((aligned(4)));
	uint16_t cover_row[SCREEN_W] __attribute__((aligned(4)));

	for (int32_t y = clip->y1; y <= clip->y2; y++) {
		/* A. Background (under) spans outside card + corner squares */
		int32_t uspans[2][2], un = 0;
		if (y < f->box.y1 || y > f->box.y2) {
			uspans[un][0] = clip->x1, uspans[un][1] = clip->x2, un++;
		} else {
			int32_t row_r = 0;
			if (tr > 0 && y < f->box.y1 + tr) row_r = tr;
			else if (br > 0 && y > f->box.y2 - br) row_r = br;
			int32_t left_end = row_r > 0 ? f->box.x1 + row_r - 1 : f->box.x1 - 1;
			int32_t right_start = row_r > 0 ? f->box.x2 - row_r + 1 : f->box.x2 + 1;
			if (left_end > clip->x2) left_end = clip->x2;
			if (right_start < clip->x1) right_start = clip->x1;
			if (left_end >= right_start) {
				uspans[un][0] = clip->x1, uspans[un][1] = clip->x2, un++;
			} else {
				if (left_end >= clip->x1) uspans[un][0] = clip->x1, uspans[un][1] = left_end, un++;
				if (right_start <= clip->x2) uspans[un][0] = right_start, uspans[un][1] = clip->x2, un++;
			}
		}
		if (un > 0) {
			if (under_exact) {
				const uint16_t *sr = m->from_px + (size_t)y * (size_t)m->from_stride_px;
				for (int k = 0; k < un; k++)
					memcpy(row + uspans[k][0], sr + uspans[k][0],
					       (size_t)(uspans[k][1] - uspans[k][0] + 1) * sizeof *row);
			} else {
				int64_t vy = vy0 + (int64_t)y * under_inv;
				int32_t sy = vy < 0 ? 0 : (int32_t)(vy >> 16);
				if (sy >= vh) sy = vh - 1;
				const uint16_t *sr = m->from_px + (size_t)sy * (size_t)m->from_stride_px;
				for (int k = 0; k < un; k++)
					under_span_runs(row, sr, uspans[k][0], uspans[k][1], vw, ux_lo, ux_hi,
					                under_runs, nruns, ux0, under_inv, dim16);
			}
			if (shade_n) shadow_row(row, y, uspans, un, f->box, tr, br, shade);
		}

		/* B. Card + Hero cover + Card rounded corners */
		if (card_vis && y >= cbox.y1 && y <= cbox.y2) {
			int32_t cr = 0;
			const uint8_t *ccov = NULL;
			int32_t cpy = 0;
			if (tr > 0 && y < f->box.y1 + tr) {
				cr = tr;
				ccov = top_cov;
				cpy = y - f->box.y1;
			} else if (br > 0 && y > f->box.y2 - br) {
				cr = br;
				ccov = bot_cov;
				cpy = f->box.y2 - y;
			}

			/* Save <= 20 px on left and right card corners (80 bytes on stack) before drawing card. */
			uint16_t lbg[CARD_FLOAT_R], rbg[CARD_FLOAT_R];
			int32_t l_ox = f->box.x1, r_ox = f->box.x2 - cr + 1;
			if (cr > 0) {
				int32_t a = l_ox > clip->x1 ? l_ox : clip->x1;
				int32_t b = l_ox + cr - 1 < clip->x2 ? l_ox + cr - 1 : clip->x2;
				for (int32_t x = a; x <= b; x++) lbg[x - l_ox] = row[x];
				a = r_ox > clip->x1 ? r_ox : clip->x1;
				b = r_ox + cr - 1 < clip->x2 ? r_ox + cr - 1 : clip->x2;
				for (int32_t x = a; x <= b; x++) rbg[x - r_ox] = row[x];
			}

			if (!hero_full) {
				int32_t hx1, hx2;
				hero_hole(f, cbox, side, y, &hx1, &hx2);
				int32_t cspans[2][2], cn = 0;
				if (hx1 <= hx2) {
					if (hx1 > cbox.x1) cspans[cn][0] = cbox.x1, cspans[cn][1] = hx1 - 1, cn++;
					if (hx2 < cbox.x2) cspans[cn][0] = hx2 + 1, cspans[cn][1] = cbox.x2, cn++;
				} else {
					cspans[cn][0] = cbox.x1, cspans[cn][1] = cbox.x2, cn++;
				}
				if (cn > 0) {
					const uint16_t *br_row = NULL;
					if (a32 < 32u) {
						if (m->scrolled) {
							if (cs) {
								sample_cover_row(cover_row, cs, cs_size, f->box, cbox, y, cov_align_y);
								br_row = cover_row;
							}
						} else if (m->bg_px) {
							br_row = m->bg_px + (size_t)clamp_i32(y + m->bg_scroll, 0, PAGEBG_H - 1) * PAGEBG_W;
						}
					}
					if (a32 == 0) {
						for (int k = 0; k < cn; k++) {
							int32_t xa = cspans[k][0], xb = cspans[k][1];
							if (br_row) memcpy(row + xa, br_row + xa, (size_t)(xb - xa + 1) * sizeof *row);
							else for (int32_t x = xa; x <= xb; x++) row[x] = bg_flat;
						}
					} else if (card_1to1) {
						int32_t dx = f->page_x >> 16, dy = f->page_y >> 16;
						int32_t sy = clamp_i32(y - dy, 0, vh - 1);
						const uint16_t *sr = m->to_px + (size_t)sy * (size_t)m->to_stride_px;
						for (int k = 0; k < cn; k++) {
							int32_t xa = cspans[k][0], xb = cspans[k][1];
							int32_t sx = xa - dx, len = xb - xa + 1;
							if (sx >= 0 && sx + len <= vw) memcpy(row + xa, sr + sx, (size_t)len * sizeof *row);
							else for (int32_t x = xa; x <= xb; x++) row[x] = sr[clamp_i32(x - dx, 0, vw - 1)];
						}
					} else {
						int64_t v = cv_base + (int64_t)y * card_inv;
						if (v < 0) v = 0;
						if (v > max_cv) v = max_cv;
						int32_t ri = (int32_t)(v >> 16);
						bool v_blend = (ri < vh - 1) && ((v & 0x8000) != 0);
						const uint16_t *sr0 = m->to_px + (size_t)ri * (size_t)m->to_stride_px;
						const uint16_t *sr1 = v_blend ? sr0 + m->to_stride_px : NULL;
						for (int k = 0; k < cn; k++) {
							int32_t xa = cspans[k][0], xb = cspans[k][1];
							if (sr1) card_span_vaa(row, sr0, sr1, xa, xb, vw, cx_lo, cx_hi, cu_base, card_inv);
							else card_span_nn(row, sr0, xa, xb, vw, cx_lo, cx_hi, cu_base, card_inv);
							if (a32 < 32u) blend_span_over(row, xa, xb, a32, br_row, bg_flat);
						}
					}
				}
			}

			if (hctx.vis && y >= f->hero.y && y < f->hero.y + hctx.side)
				composite_hero_row(row, &hctx, m, f, y);

			if (cr > 0 && ccov) {
				const uint8_t *crow = ccov + (size_t)cpy * (size_t)cr;
				int32_t a = l_ox > clip->x1 ? l_ox : clip->x1;
				int32_t b = l_ox + cr - 1 < clip->x2 ? l_ox + cr - 1 : clip->x2;
				for (int32_t x = a; x <= b; x++) {
					uint32_t inside = crow[x - l_ox];
					if (inside == 0) row[x] = lbg[x - l_ox];
					else if (inside < 16u) {
						uint32_t mv = ((spread(row[x]) * inside + spread(lbg[x - l_ox]) * (16u - inside)) >> 4) & MASK565;
						row[x] = pack(mv);
					}
				}
				a = r_ox > clip->x1 ? r_ox : clip->x1;
				b = r_ox + cr - 1 < clip->x2 ? r_ox + cr - 1 : clip->x2;
				for (int32_t x = a; x <= b; x++) {
					uint32_t inside = crow[(cr - 1) - (x - r_ox)];
					if (inside == 0) row[x] = rbg[x - r_ox];
					else if (inside < 16u) {
						uint32_t mv = ((spread(row[x]) * inside + spread(rbg[x - r_ox]) * (16u - inside)) >> 4) & MASK565;
						row[x] = pack(mv);
					}
				}
			}
		}

		/* C. Single sequential burst write to display draw buffer (zero reads from fb) */
		write_row_to_buf(dbuf, buf_area, y, clip->x1, clip->x2, row);
	}
}

static void on_stage_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	lv_obj_t *stage = lv_event_get_target_obj(e);
	if (info->res != LV_COVER_RES_MASKED && lv_area_is_in(info->area, &stage->coords, 0)) info->res = LV_COVER_RES_COVER;
}

static void on_stage_draw(lv_event_t *e) {
	heromorph_t *m = lv_event_get_user_data(e);
	if (!m || !m->active || !m->has_frame) return;
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_draw_buf_t *dbuf = layer->draw_buf;
	if (!dbuf || !dbuf->data) return;

	lv_area_t clip;
	if (!lv_area_intersect(&clip, &layer->_clip_area, &m->view)) return;
	if (!lv_area_intersect(&clip, &clip, &layer->buf_area)) return;

	while (layer->draw_task_head) {
		lv_draw_dispatch_wait_for_request();
		lv_draw_dispatch();
	}

	uint64_t t0 = now_us();
	render_clip(m, &m->cur_frame, dbuf, &layer->buf_area, &clip);
	m->draw_us += now_us() - t0;
	if (m->drawn_seq != m->frame_seq) {
		m->drawn_seq = m->frame_seq;
		m->frames++;
	}
}

/* ---- snapshot helpers & lifecycle -------------------------------------------- */

static void free_buffers(heromorph_t *m) {
	free(m->from_px);
	free(m->to_px);
	free(m->src_px);
	free(m->mip_px);
	m->from_px = m->to_px = m->src_px = m->mip_px = NULL;
}

/* a lies on r, to a pixel. */
static bool about_at(const lv_area_t *a, const hero_rect_t *r) {
	int32_t dx1 = a->x1 - r->x, dy1 = a->y1 - r->y;
	int32_t dx2 = a->x2 - (r->x + r->size - 1), dy2 = a->y2 - (r->y + r->size - 1);
	return dx1 >= -1 && dx1 <= 1 && dy1 >= -1 && dy1 <= 1 && dx2 >= -1 && dx2 <= 1 && dy2 >= -1 && dy2 <= 1;
}

/* Finds the visible leaf lv_image inside root whose screen coords match src (the cover slot on the
 * underlying page), so snap_root can hide it during the snapshot without altering layout. */
static lv_obj_t *find_art_at(lv_obj_t *obj, hero_rect_t src) {
	if (!obj || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return NULL;
	lv_area_t a;
	lv_obj_get_coords(obj, &a);
	if (a.x2 < src.x || a.x1 > src.x + src.size - 1 || a.y2 < src.y || a.y1 > src.y + src.size - 1) return NULL;
	uint32_t n = lv_obj_get_child_count(obj);
	if (n == 0) return about_at(&a, &src) && lv_obj_check_type(obj, &lv_image_class) ? obj : NULL;
	for (uint32_t i = 0; i < n; i++) {
		lv_obj_t *hit = find_art_at(lv_obj_get_child(obj, i), src);
		if (hit) return hit;
	}
	return NULL;
}

/* snap_root's picture of the page on the screen now, copied from the screen: a page's whole snapshot is most of the
 * time from a tap to the morph's first frame. Only what is due a redraw (the pressed row, an object just hidden) and
 * the optional extra_redraw rect are drawn. False when not at its place on the screen, or Cover Flow. */
static bool snap_screen(lv_obj_t *root, int32_t w, int32_t h, uint32_t stride, uint16_t *dst,
	const hero_rect_t *hide_art, const lv_area_t *extra_redraw) {
	lv_obj_update_layout(root);
	lv_area_t c, map = {0, KIT_STATUS_H, w - 1, KIT_STATUS_H + h - 1};
	lv_obj_get_coords(root, &c);
	if (c.x1 != 0 || c.y1 != KIT_STATUS_H || !lv_area_is_in(&map, &c, 0)) return false;
	lv_obj_t *art = hide_art ? find_art_at(root, *hide_art) : NULL;
	lv_area_t slot;
	if (!art && hide_art && coverflow_center_area(&slot) && about_at(&slot, hide_art)) return false;
	lv_display_t *d = lv_obj_get_display(root);
	bool had_opa = false;
	lv_style_value_t old_opa = {0};
	lv_area_t redraw[2];
	int nredraw = 0;
	if (art) {
		lv_obj_get_coords(art, &slot);
		redraw[nredraw++] = slot;
		had_opa = lv_obj_get_local_style_prop(art, LV_STYLE_OPA, &old_opa, 0) == LV_STYLE_RES_FOUND;
		lv_display_enable_invalidation(d, false);
		lv_obj_set_style_opa(art, LV_OPA_TRANSP, 0);
		lv_display_enable_invalidation(d, true);
	}
	if (extra_redraw) redraw[nredraw++] = *extra_redraw;
	bool ok = fbsnap_take(root, dst, (int32_t)(stride / 2u), &map, &map, redraw, nredraw);
	lv_display_enable_invalidation(d, false);
	if (art) {
		if (had_opa) lv_obj_set_style_opa(art, (lv_opa_t)old_opa.num, 0);
		else lv_obj_remove_local_style_prop(art, LV_STYLE_OPA, 0);
	}
	if (ok) lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
	lv_display_enable_invalidation(d, true);
	return ok;
}

/* Draws root directly into dst clipped to {0, KIT_STATUS_H, w-1, KIT_STATUS_H+h-1} without resizing root,
 * avoiding SIZE_CHANGED events, redundant layout passes, and zero-filling opaque nav roots. */
static lv_result_t snap_root(lv_obj_t *root, int32_t w, int32_t h, uint32_t stride, uint16_t *dst,
	const hero_rect_t *hide_art) {
	lv_display_t *d = lv_obj_get_display(root);
	if (!d) return LV_RESULT_INVALID;
	lv_draw_buf_t buf;
	lv_draw_buf_init(&buf, (uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_RGB565, stride, dst, stride * (uint32_t)h);
	lv_obj_remove_flag(root, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_pos(root, 0, KIT_STATUS_H);
	lv_obj_update_layout(root);
	lv_obj_t *art = hide_art ? find_art_at(root, *hide_art) : NULL;
	bool hide_cf = false;
	if (!art && hide_art) {
		lv_area_t cf;
		hide_cf = coverflow_center_area(&cf) && about_at(&cf, hide_art);
	}
	bool had_opa = false;
	lv_style_value_t old_opa = {0};
	if (art) {
		had_opa = lv_obj_get_local_style_prop(art, LV_STYLE_OPA, &old_opa, 0) == LV_STYLE_RES_FOUND;
		lv_obj_set_style_opa(art, LV_OPA_TRANSP, 0);
	} else if (hide_cf) {
		coverflow_set_center_hidden(true);
	}
	if (lv_obj_get_style_bg_opa(root, 0) < LV_OPA_COVER) memset(dst, 0, (size_t)stride * (size_t)h);
	lv_area_t map = {0, KIT_STATUS_H, w - 1, KIT_STATUS_H + h - 1};
	lv_layer_t layer;
	lv_layer_init(&layer);
	layer.draw_buf = &buf;
	layer.buf_area = map;
	layer.color_format = LV_COLOR_FORMAT_RGB565;
	layer._clip_area = map;
	layer.phy_clip_area = map;
	lv_display_t *was = lv_refr_get_disp_refreshing();
	lv_layer_t *head = d->layer_head;
	d->layer_head = &layer;
	lv_refr_set_disp_refreshing(d);
	lv_obj_redraw(&layer, root);
	while (layer.draw_task_head) {
		lv_draw_dispatch_wait_for_request();
		lv_draw_dispatch();
	}
	d->layer_head = head;
	lv_refr_set_disp_refreshing(was);
	if (art) {
		if (had_opa) lv_obj_set_style_opa(art, (lv_opa_t)old_opa.num, 0);
		else lv_obj_remove_local_style_prop(art, LV_STYLE_OPA, 0);
	} else if (hide_cf) {
		coverflow_set_center_hidden(false);
	}
	lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
	return LV_RESULT_OK;
}

bool heromorph_begin(heromorph_t *m, lv_obj_t *root, lv_obj_t *under, hero_rect_t src,
	const hero_target_t *target, lv_area_t view, const statusbar_page_t *other_bar, bool closing) {
	memset(m, 0, sizeof *m);
	if (!root || !under || !target || !heromorph_usable(src, view) || target->dst.size < 16 || target->dst.size > MAX_SCALE_SIDE)
		return false;

	int32_t view_w = view.x2 - view.x1 + 1;
	int32_t view_h = view.y2 - view.y1 + 1;
	int32_t content_h = view.y2 - KIT_STATUS_H + 1;
	if (view_w <= 0 || view_w > SCREEN_W || view_h <= 0 || view_h > SCREEN_H || content_h <= 0) return false;

	int max_h = src.size > target->dst.size ? src.size : target->dst.size;
	if (max_h > MAX_SCALE_SIDE) max_h = MAX_SCALE_SIDE;

	uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)view_w, LV_COLOR_FORMAT_RGB565);
	int32_t stride_px = (int32_t)(stride / 2u);
	size_t page_bytes = (size_t)stride * (size_t)view_h;
	m->from_px = malloc(page_bytes);
	m->to_px = malloc(page_bytes);
	if (!m->from_px || !m->to_px) {
		free_buffers(m);
		return false;
	}

	/* Copy source cover (mip_px is built lazily only if a frame shrinks side <= src_size / 2). */
	if (target->src_px && target->src_size > 0 && target->src_size <= MAX_SCALE_SIDE) {
		size_t n = (size_t)target->src_size * (size_t)target->src_size;
		m->src_px = malloc(n * sizeof *m->src_px);
		if (!m->src_px) {
			free_buffers(m);
			return false;
		}
		memcpy(m->src_px, target->src_px, n * sizeof *m->src_px);
		if (nighttint_warmth() > 0) nighttint_buf(m->src_px, target->src_size, target->src_size, target->src_size);
		m->src_size = target->src_size;
	}

	/* Rows 0..KIT_STATUS_H-1 of from_px: the other page's status bar background. */
	if (other_bar && other_bar->img && other_bar->img->data) {
		const uint16_t *src_bar = (const uint16_t *)(const void *)other_bar->img->data;
		int32_t bw = (int32_t)other_bar->img->header.w;
		int32_t bh = (int32_t)other_bar->img->header.h;
		int32_t copy_w = bw < view_w ? bw : view_w;
		int32_t copy_h = bh < KIT_STATUS_H ? bh : KIT_STATUS_H;
		uint16_t bar_px = nighttint_px(style_rgb(other_bar->role));
		for (int32_t y = 0; y < KIT_STATUS_H; y++) {
			uint16_t *row = m->from_px + (size_t)y * (size_t)stride_px;
			if (y < copy_h) {
				memcpy(row, src_bar + (size_t)y * (size_t)bw, (size_t)copy_w * sizeof *row);
				for (int32_t x = copy_w; x < view_w; x++) row[x] = bar_px;
			} else {
				for (int32_t x = 0; x < view_w; x++) row[x] = bar_px;
			}
		}
	} else {
		uint16_t bar_px = nighttint_px(style_rgb(other_bar ? other_bar->role : ROLE_BG));
		for (int32_t y = 0; y < KIT_STATUS_H; y++) {
			uint16_t *row = m->from_px + (size_t)y * (size_t)stride_px;
			for (int32_t x = 0; x < view_w; x++) row[x] = bar_px;
		}
	}

	/* Rows 0..KIT_STATUS_H-1 of to_px: the album page's backdrop, as its status bar shows it once landed. */
	uint16_t bg_flat = nighttint_px(style_rgb(ROLE_BG));
	for (int32_t y = 0; y < KIT_STATUS_H; y++) {
		uint16_t *row = m->to_px + (size_t)y * (size_t)stride_px;
		if (target->bg_px) {
			int32_t by = clamp_i32(y + target->bg_scroll, 0, PAGEBG_H - 1);
			memcpy(row, target->bg_px + (size_t)by * PAGEBG_W, (size_t)view_w * sizeof *row);
		} else {
			for (int32_t x = 0; x < view_w; x++) row[x] = bg_flat;
		}
	}

	/* Snapshot both pages once with invalidation paused (neither redraws during the flight).
	 * Hide the source cover in under's snapshot so the flying cover lifts out of and returns into an empty slot. */
	uint64_t t0 = now_us();
	lv_display_t *d = lv_obj_get_display(root);
	uint16_t *from = m->from_px + (size_t)KIT_STATUS_H * (size_t)stride_px;
	uint16_t *to = m->to_px + (size_t)KIT_STATUS_H * (size_t)stride_px;
	/* When closing an unscrolled page from the screen, s.art was hidden without invalidation so it never trips
	 * fbsnap's 50% dirty limit: fill its slot directly from bg_px (0.05 ms) or pass it as extra_redraw if plain. */
	lv_area_t dst_slot = {target->dst.x, target->dst.y, target->dst.x + target->dst.size - 1, target->dst.y + target->dst.size - 1};
	const lv_area_t *close_redraw = (closing && !target->scrolled && !target->bg_px) ? &dst_slot : NULL;
	bool shown = closing ? snap_screen(root, view_w, content_h, stride, to, NULL, close_redraw) :
		snap_screen(under, view_w, content_h, stride, from, &src, NULL);
	if (shown && closing && !target->scrolled && target->bg_px) {
		lv_area_t map = {0, KIT_STATUS_H, view_w - 1, KIT_STATUS_H + content_h - 1};
		lv_area_t fill;
		if (lv_area_intersect(&fill, &dst_slot, &map)) {
			size_t wbytes = (size_t)(fill.x2 - fill.x1 + 1) * sizeof *to;
			for (int32_t y = fill.y1; y <= fill.y2; y++) {
				int32_t by = clamp_i32(y + target->bg_scroll, 0, PAGEBG_H - 1);
				memcpy(m->to_px + (size_t)y * (size_t)stride_px + fill.x1,
				       target->bg_px + (size_t)by * PAGEBG_W + fill.x1, wbytes);
			}
		}
	}
	lv_display_enable_invalidation(d, false);
	lv_result_t r1 = shown && !closing ? LV_RESULT_OK : snap_root(under, view_w, content_h, stride, from, &src);
	lv_result_t r2 = r1 != LV_RESULT_OK || (shown && closing) ? r1 : snap_root(root, view_w, content_h, stride, to, NULL);
	lv_display_enable_invalidation(d, true);

	if (r2 != LV_RESULT_OK) {
		lv_obj_remove_flag(closing ? root : under, LV_OBJ_FLAG_HIDDEN);
		free_buffers(m);
		return false;
	}
	m->snap_us = now_us() - t0;

	/* One opaque 480 x view_h custom-drawn stage at root's place among the roots (under status bar, mini player, overlays). */
	lv_obj_t *parent = lv_obj_get_parent(root);
	int32_t idx = lv_obj_get_index(root);
	m->stage = lv_obj_create(parent);
	lv_obj_remove_style_all(m->stage);
	lv_obj_set_pos(m->stage, 0, 0);
	lv_obj_set_size(m->stage, view_w, view_h);
	lv_obj_remove_flag(m->stage, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(m->stage, on_stage_cover, LV_EVENT_COVER_CHECK, NULL);
	lv_obj_add_event_cb(m->stage, on_stage_draw, LV_EVENT_DRAW_MAIN, m);
	lv_obj_move_to_index(m->stage, idx);

	statusbar_set_clear(true);

	m->active = true;
	m->closing = closing;
	m->scrolled = closing && target->scrolled;
	m->root = root;
	m->under = under;
	m->src = src;
	m->dst = target->dst;
	m->view = view;
	m->from_stride_px = stride_px;
	m->to_stride_px = stride_px;
	m->max_hero = max_h;
	m->fill_565 = nighttint_px(target->fill_rgb);
	m->bg_flat = bg_flat;
	m->bg_px = target->bg_px;
	m->bg_scroll = target->bg_scroll;
	if (m->scrolled) m->drag_start = heromorph_drag_frame(src, target->dst, view, 0, 0, true);
	m->drawn_t = -1;
	m->has_frame = false;
	m->frame_seq = m->drawn_seq = 0;
	m->frames = 0;
	m->draw_us = 0;
	m->t_start_us = now_us();
	return true;
}

static void schedule_frame(heromorph_t *m, const hero_frame_t *f) {
	m->cur_frame = *f;
	m->has_frame = true;
	m->frame_seq++;
	lv_obj_invalidate(m->stage);
}

void heromorph_drag(heromorph_t *m, int32_t dx, int32_t dy) {
	if (!m->active) return;
	dx = clamp_i32(dx, 0, SCREEN_W);
	if (m->dragging && !m->settle && m->drawn_t >= 0 && dx == m->last_dx && dy == m->last_dy) return;
	m->dragging = true;
	m->settle = false;
	m->last_dx = dx;
	m->last_dy = dy;
	hero_frame_t f = heromorph_drag_frame(m->src, m->dst, m->view, dx, dy, m->scrolled);
	m->drag_start = f;
	schedule_frame(m, &f);
	m->drawn_t = 0;
}

uint32_t heromorph_begin_settle(heromorph_t *m, bool commit) {
	if (!m->active) return 0;
	if (!m->dragging) m->drag_start = heromorph_drag_frame(m->src, m->dst, m->view, 0, 0, m->scrolled);
	m->settle = true;
	m->closing = commit;
	m->drawn_t = -1;
	int32_t drag_p = (m->last_dx * 1024) / (m->last_dx + 200);
	uint32_t ms = commit
		? (uint32_t)(HEROMORPH_CLOSE_MS - drag_p * 40 / 1024)
		: (uint32_t)(140 + drag_p * 100 / 1024);
#ifdef R1_HOST
	const char *slow = getenv("R1_HERO_SLOWMO");
	if (slow && atoi(slow) > 1) ms *= (uint32_t)atoi(slow);
#endif
	return ms;
}

void heromorph_step(heromorph_t *m, int32_t t) {
	if (!m->active) return;
	t = clamp_i32(t, 0, 1024);
	if (t == m->drawn_t) return;

	hero_frame_t f = (m->settle || m->scrolled)
		? heromorph_settle_frame(&m->drag_start, m->src, m->dst, m->view, t, m->closing)
		: heromorph_frame(m->src, m->dst, m->view, t, m->closing);
	schedule_frame(m, &f);
	m->drawn_t = t;
}

void heromorph_end(heromorph_t *m, bool hide_root) {
	if (!m->active) return;
	if (m->frames > 0) {
		double total_ms = (double)(now_us() - m->t_start_us) / 1000.0;
		double avg_ms = (double)m->draw_us / 1000.0 / (double)m->frames;
		double snap_ms = (double)m->snap_us / 1000.0;
		const char *kind = m->dragging ? (m->closing ? "swipe-back" : "swipe-cancel") : m->closing ? "close" : "open";
		printf("heromorph: %s %d frames in %.1f ms (draw %.1f ms/frame, snap %.1f ms)\n",
		       kind, m->frames, total_ms, avg_ms, snap_ms);
	}
	statusbar_set_clear(false);
	if (m->stage) {
		lv_obj_delete(m->stage);
		m->stage = NULL;
	}
	if (hide_root) {
		lv_obj_add_flag(m->root, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(m->under, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(m->under, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(m->root, 0, KIT_STATUS_H);
		lv_obj_set_size(m->root, SCREEN_W, SCREEN_H - KIT_STATUS_H);
		lv_obj_remove_flag(m->root, LV_OBJ_FLAG_HIDDEN);
	}
	free_buffers(m);
	memset(m, 0, sizeof *m);
}
