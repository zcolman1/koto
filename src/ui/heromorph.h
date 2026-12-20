/* The album page's zoom transition: the page grows out of the tapped cover, as iOS's zoom
 * transition does. Everything rides one spring, as one rigid object:
 *   - The album page, anchored on its own cover slot, glides and scales out of the tapped cover
 *     inside a rounded card that expands to the full screen (sweeping smoothly behind the status
 *     bar icons), with smooth bilinear filtering on the page.
 *   - The page under it recedes subtly (100 % -> 94 %) and dims under the card's soft shadow.
 * Back at the page's top plays it in reverse, folding cleanly back into the cover it came from.
 * All of it is composited into one opaque 480 x view_h RGB565 image, so LVGL blits one image a frame. */
#ifndef R1_UI_HEROMORPH_H
#define R1_UI_HEROMORPH_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/statusbar.h"

#define HEROMORPH_OPEN_MS 300
#define HEROMORPH_CLOSE_MS 260

/* The flight's length; a host build stretches it by R1_HERO_SLOWMO (an integer) to shoot its frames. */
uint32_t heromorph_duration_ms(bool closing);

/* A square cover rect in screen coordinates. */
typedef struct {
	int32_t x, y, size;
} hero_rect_t;

/* What a morphing screen supplies from its hero_begin hook. */
typedef struct {
	hero_rect_t dst;          /* destination cover in screen coords */
	const uint16_t *src_px;   /* unrounded square RGB565 cover (src_size x src_size), or NULL */
	int src_size;             /* side of src_px (0 when src_px is NULL) */
	uint32_t fill_rgb;        /* fallback flat 0xRRGGBB (untinted) when src_px is NULL */
	const uint16_t *bg_px;    /* optional 480x800 pagebg RGB565 behind the page, or NULL */
	int32_t bg_scroll;        /* scroll offset of bg_px */
	bool scrolled;            /* closing a scrolled page: cross-fade card into cover instead of pinning header cover */
	int from_size;            /* set by nav before the hook: the cover's size at the other end (a tile's) */
} hero_target_t;

/* Output of one geometry step, in screen coordinates. */
typedef struct {
	lv_area_t box;            /* the card: the part of the screen that shows the album page */
	int32_t card_radius;      /* nominal corner radius (max of top_radius and bot_radius) */
	int32_t top_radius;       /* top corners: 0 at rest when src is clipped behind the top header */
	int32_t bot_radius;       /* bottom corners: 0 at rest when src is clipped behind the mini player */
	hero_rect_t hero;         /* the cover, on the page's transform: the page's cover slot as it is drawn */
	int32_t radius;           /* the cover's corner radius */
	int32_t page_x, page_y;   /* where the page's (0, 0) lands on the screen, 16.16 */
	int32_t page_scale;       /* the page's scale, 16.16 (65536: 1:1) */
	int32_t bg_scale_q;       /* 962..1024 (94 %..100 %): the page under it, shrinking about the screen's centre */
	uint32_t bg_dim;          /* 13..32: its brightness */
	uint32_t shadow;          /* 0..14: the card's shadow on it, out of 32 at the card's edge */
	uint32_t content_alpha;   /* 0..32: the page's contents over its backdrop */
} hero_frame_t;

/* Pure. Computes the page's transform, the card, the cover and the page under it at t in 0..1024.
 * view spans 0..479 horizontally and 0..bottom vertically (including the 50 px status bar).
 * closing false: opening (src -> view / dst).
 * closing true:  closing (view / dst -> src). */
hero_frame_t heromorph_frame(hero_rect_t src, hero_rect_t dst, lv_area_t view, int32_t t, bool closing);

/* Pure. Computes the floating card geometry during an interactive back-swipe right at drag offset
 * (dx >= 0, dy signed) from the press point. scrolled true omits the header cover overlay (hero.size = 0). */
hero_frame_t heromorph_drag_frame(hero_rect_t src, hero_rect_t dst, lv_area_t view, int32_t dx, int32_t dy,
	bool scrolled);

/* Pure. Computes one step (t in 0..1024) of settling from a dragged card state start:
 * commit true:  folds cleanly from start directly into src on the underlying page.
 * commit false: springs smoothly from start back to full-screen (view / dst). */
hero_frame_t heromorph_settle_frame(const hero_frame_t *start, hero_rect_t src, hero_rect_t dst,
	lv_area_t view, int32_t t, bool commit);

/* Pure. Whether src has a usable size and overlaps view enough to morph from. */
bool heromorph_usable(hero_rect_t src, lv_area_t view);

/* Pure. Builds a half-size RGB565 mipmap (s/2 x s/2) from src (s x s, s even). */
void heromorph_mip_half(const uint16_t *src, int s, uint16_t *dst);

/* Pure. Scales a square RGB565 image (s x s -> n x n). */
void heromorph_scale(const uint16_t *src, int s, uint16_t *dst, int n);

/* Live transition state (one active morph at a time, owned by nav.c). */
typedef struct {
	bool active;
	bool closing;
	bool scrolled;            /* closing a scrolled page: cross-fade card into cover */
	lv_obj_t *root;           /* the morphing page's root (SCR_ALBUM; hidden during transition) */
	lv_obj_t *under;          /* the other page's root (hidden during transition) */
	lv_obj_t *stage;          /* single opaque 480 x view_h custom-drawn object compositing directly to layer */
	hero_rect_t src, dst;
	lv_area_t view;           /* full viewport: 0..479, 0..bottom */
	int32_t from_stride_px;   /* stride of from_px (pixels) */
	int32_t to_stride_px;
	uint16_t *from_px;        /* one-time 480 x view_h snapshot of under + its status bar */
	uint16_t *to_px;          /* one-time 480 x view_h picture of root (s.art hidden) under its pagebg status rows */
	uint16_t *src_px;         /* night-tinted copy of source cover, or NULL */
	uint16_t *mip_px;         /* lazily built half-size mip of src_px, or NULL */
	bool mip_tried;           /* lazy mip_px build attempted */
	int src_size;
	int max_hero;
	uint16_t fill_565;        /* night-tinted flat cover fallback */
	uint16_t bg_flat;         /* night-tinted ROLE_BG fallback when bg_px is NULL */
	const uint16_t *bg_px;    /* borrowed 480x800 pagebg buffer (rows 0..799), or NULL */
	int32_t bg_scroll;
	int32_t drawn_t;          /* last requested progress, -1 none */
	hero_frame_t cur_frame;   /* current frame geometry rendered by on_stage_draw */
	bool has_frame;
	uint32_t frame_seq, drawn_seq;
	bool dragging;            /* interactive back-swipe drag (or settling from one) */
	bool settle;              /* settling from drag_start (commit = closing) */
	hero_frame_t drag_start;  /* last dragged frame, frozen when settle begins */
	int32_t last_dx, last_dy; /* last requested drag offset */
	int frames;
	uint64_t t_start_us, snap_us, draw_us;
} heromorph_t;

/* Starts a single-buffer iOS zoom morph between under (leaving/returning page) and root (morphing page).
 * Returns false on failure (caller falls back to horizontal slide). */
bool heromorph_begin(heromorph_t *m, lv_obj_t *root, lv_obj_t *under, hero_rect_t src,
	const hero_target_t *target, lv_area_t view, const statusbar_page_t *other_bar, bool closing);

/* Updates an active morph to interactive swipe-back drag offset (dx >= 0, dy signed). */
void heromorph_drag(heromorph_t *m, int32_t dx, int32_t dy);

/* Freezes the current dragged frame and enters settle mode (commit true: fold into src;
 * commit false: spring back to full screen). Returns the settle duration in ms. */
uint32_t heromorph_begin_settle(heromorph_t *m, bool commit);

/* Advances the morph to t in 0..1024. */
void heromorph_step(heromorph_t *m, int32_t t);

/* Ends the morph (at completion or on abort): deletes stage, restores statusbar, unhides the
 * surviving page (!hide_root ? root : under), and frees all scratch buffers. */
void heromorph_end(heromorph_t *m, bool hide_root);

#endif
