#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <poll.h>

#include "lvgl.h"
#include "lvgl_private.h"
#include "src/core/prefs.h"
#include "src/library/thumb.h"
#include "src/ui/azstrip.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/fastscroll.h"
#include "src/ui/kit.h"
#include "src/ui/pxscale.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/vlist.h"
#include "src/ui/vwindow.h"
#include "test.h"

static uint8_t draw_buf[480 * 40 * 2];

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	(void)a;
	(void)px;
	lv_display_flush_ready(d);
}

static void ui_init(void) {
	static bool done;
	if (done)
		return;
	done = true;
	lv_init();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, draw_buf, NULL, sizeof draw_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
}

typedef struct {
	lv_obj_t *rows[32];
	int made, binds;
} fx_t;

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	fx_t *f = ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	f->rows[f->made++] = r;
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)row;
	(void)index;
	((fx_t *)ud)->binds++;
}

static void test_vlist_binds_window_after_scroll(void) {
	ui_init();
	lv_obj_t *scr = lv_screen_active();
	lv_obj_t *parent = lv_obj_create(scr);
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 624);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 0, make_row, bind_row, &f);
	CHECK(v != NULL);
	CHECK(vlist_header(v) == NULL);
	vlist_set_count(v, 1000);
	CHECK(f.made == 10);
	for (size_t i = 0; i < 10; i++)
		CHECK(vlist_index_of(f.rows[i]) == i);
	CHECK(f.binds == 10);

	lv_tick_inc(20);
	vlist_scroll_to(v, 40000);
	lv_tick_inc(20);
	lv_timer_handler();
	CHECK(vlist_scroll_y(v) == 40000);
	bool seen[1000] = {0};
	int ok = 0;
	for (int i = 0; i < f.made; i++) {
		size_t ix = vlist_index_of(f.rows[i]);
		if (ix >= 500 && ix <= 509 && !seen[ix]) {
			seen[ix] = true;
			ok++;
		}
	}
	CHECK(ok == 10);
	CHECK(f.made == 10);

	/* one row further: exactly one slot is re-bound */
	int before = f.binds;
	vlist_scroll_to(v, 40080);
	lv_timer_handler();
	CHECK(f.binds == before + 1);

	/* fewer rows than the pool: the spare rows are hidden */
	vlist_set_count(v, 3);
	int vis = 0;
	for (int i = 0; i < f.made; i++)
		if (!lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN))
			vis++;
	CHECK(vis == 3);
	vlist_set_count(v, 0);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

static void test_vlist_header(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 624);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 80, make_row, bind_row, &f);
	lv_obj_t *h = vlist_header(v);
	lv_obj_update_layout(parent);
	CHECK(h != NULL && lv_obj_get_height(h) == 80);
	vlist_set_count(v, 100);
	vlist_scroll_to(v, 80 + 80 * 20);
	size_t lo = 1000, hi = 0;
	for (int i = 0; i < f.made; i++) {
		if (lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN))
			continue;
		size_t ix = vlist_index_of(f.rows[i]);
		lo = ix < lo ? ix : lo;
		hi = ix > hi ? ix : hi;
		lv_obj_update_layout(f.rows[i]);
		CHECK(lv_obj_get_y(f.rows[i]) == 80 + (int32_t)ix * 80);
	}
	CHECK(lo == 20 && hi == 29);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

static void test_vlist_scroll_to_index(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 624);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 80, make_row, bind_row, &f);
	vlist_set_count(v, 100);
	vlist_scroll_to_index(v, 5);
	CHECK(vlist_scroll_y(v) == 80 + 5 * 80);
	/* the target row is bound and sits at the top */
	bool seen = false;
	for (int i = 0; i < f.made; i++)
		if (!lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN) && vlist_index_of(f.rows[i]) == 5)
			seen = true;
	CHECK(seen);
	vlist_scroll_to_index(v, 0);
	CHECK(vlist_scroll_y(v) == 0);
	/* past the end: the max scroll, header + 100 rows + the bottom pad - the 624 px view */
	vlist_scroll_to_index(v, 99);
	CHECK(vlist_scroll_y(v) == 80 + 100 * 80 + VLIST_BOTTOM_PAD - 624);
	vlist_scroll_to_index(v, 100000);
	CHECK(vlist_scroll_y(v) == 80 + 100 * 80 + VLIST_BOTTOM_PAD - 624);
	/* a list shorter than the view does not scroll */
	vlist_set_count(v, 3);
	vlist_scroll_to_index(v, 2);
	CHECK(vlist_scroll_y(v) == 0);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

/* Every row's top and the row at every y, against the rows added up one by one. */
static void test_vshorts(void) {
	static const vshorts_t sets[] = {{.n = 0}, {{0}, 1, 36}, {{0, 2, 9, 10}, 4, 36}, {{3, 19}, 2, 75}};
	for (size_t t = 0; t < sizeof sets / sizeof sets[0]; t++) {
		const vshorts_t *s = &sets[t];
		int32_t y = 0;
		for (size_t i = 0; i < 20; i++) {
			int32_t h = 76 - (vshorts_has(s, i) ? s->delta : 0);
			CHECK(vshorts_y(s, 76, i) == y);
			CHECK(vshorts_row(s, 76, y) == i && vshorts_row(s, 76, y + h - 1) == i);
			y += h;
		}
		CHECK(vshorts_y(s, 76, 20) == y && vshorts_row(s, 76, y) == 20);
		CHECK(vshorts_row(s, 76, -5) == 0);
	}
}

/* Short rows (section headings): each row where the ones above it end, the view covered at every scroll position, no
 * row made after vlist_set_short_h. */
static void test_vlist_short_rows(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 678);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 76, 64, make_row, bind_row, &f);
	CHECK(vlist_set_short_h(v, 40, 4));
	int made = f.made;
	vlist_set_header_h(v, 0);
	const size_t heads[] = {0, 2, 4, 6}; /* all in one view */
	vlist_set_count_short(v, 40, heads, 4);
	const vshorts_t sh = {{0, 2, 4, 6}, 4, 36};
	int32_t rows_h = 40 * 76 - 4 * 36, max = rows_h + VLIST_BOTTOM_PAD - 678;
	for (int32_t y = 0; y <= max + 50; y += 13) {
		vlist_scroll_to(v, y);
		int32_t at = vlist_scroll_y(v), top = INT32_MAX, end = 0, sum = 0;
		CHECK(at == (y < max ? y : max));
		lv_obj_update_layout(parent);
		for (int i = 0; i < f.made; i++) {
			if (lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN)) continue;
			size_t ix = vlist_index_of(f.rows[i]);
			int32_t ry = lv_obj_get_y(f.rows[i]), h = lv_obj_get_height(f.rows[i]);
			CHECK(ry == vshorts_y(&sh, 76, ix) && h == (vshorts_has(&sh, ix) ? 40 : 76));
			top = ry < top ? ry : top;
			end = ry + h > end ? ry + h : end;
			sum += h;
		}
		CHECK(top <= at && end - top == sum); /* no gap, no row twice */
		CHECK(end >= (at + 678 < rows_h ? at + 678 : rows_h));
	}
	vlist_scroll_to_index(v, 5);
	CHECK(vlist_scroll_y(v) == 5 * 76 - 3 * 36);
	/* A plain count again: every row its full height. */
	vlist_set_count(v, 40);
	vlist_scroll_to(v, 0);
	lv_obj_update_layout(parent);
	for (int i = 0; i < f.made; i++) {
		if (lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN)) continue;
		CHECK(lv_obj_get_y(f.rows[i]) == (int32_t)vlist_index_of(f.rows[i]) * 76 && lv_obj_get_height(f.rows[i]) == 76);
	}
	CHECK(f.made == made);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

/* Every list ends VLIST_BOTTOM_PAD (92) past its last row, so the last row clears the
 * mini player: 20 rows of 80 over a 700 px view scroll at most 20 * 80 + 92 - 700. */
static void test_vlist_bottom_pad_zero(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 700);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 0, make_row, bind_row, &f);
	vlist_set_count(v, 20);
	vlist_set_bottom_pad(v, 0);
	vlist_scroll_to(v, 100000);
	CHECK(vlist_scroll_y(v) == 20 * 80 - 700); /* max scroll = rows * row_h - view_h */
	vlist_scroll_to_index(v, 19);
	CHECK(vlist_scroll_y(v) == 20 * 80 - 700);
	vlist_set_count(v, 30); /* the pad survives a new count */
	vlist_scroll_to(v, 100000);
	CHECK(vlist_scroll_y(v) == 30 * 80 - 700);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

/* Without a mini player's place (kit_set_mini_place) every list ends nearer the screen's edge, what its page put under
 * the rows kept; a list with a pad of its own keeps that. */
static void test_vlist_bottom_follows_mini_place(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 700);
	fx_t f = {0}, g = {0}, h = {0};
	vlist_t *v = vlist_create(parent, 80, 0, make_row, bind_row, &f);
	vlist_t *more = vlist_create(parent, 80, 0, make_row, bind_row, &g);
	vlist_t *own = vlist_create(parent, 80, 0, make_row, bind_row, &h);
	vlist_t *all[] = {v, more, own};
	vlist_set_bottom_extra(more, 50);
	vlist_set_bottom_pad(own, 24);
	for (int i = 0; i < 3; i++) vlist_set_count(all[i], 20);
	for (int on = 0; on <= 1; on++) {
		kit_set_mini_place(on);
		vlist_bottom_changed();
		for (int i = 0; i < 3; i++) vlist_scroll_to(all[i], 100000);
		int32_t pad = on ? KIT_BOTTOM_INSET : KIT_BOTTOM_INSET_BARE;
		CHECK(vlist_scroll_y(v) == 20 * 80 + pad - 700);
		CHECK(vlist_scroll_y(more) == 20 * 80 + pad + 50 - 700);
		CHECK(vlist_scroll_y(own) == 20 * 80 + 24 - 700);
	}
	for (int i = 0; i < 3; i++) vlist_destroy(all[i]);
	lv_obj_delete(parent);
}

static void test_vlist_bottom_pad(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 700);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 0, make_row, bind_row, &f);
	vlist_set_count(v, 20);
	CHECK(VLIST_BOTTOM_PAD == 92);
	vlist_scroll_to(v, 100000);
	CHECK(vlist_scroll_y(v) == 20 * 80 + 92 - 700);
	vlist_scroll_to_index(v, 19); /* the last row: clamped to the same end */
	CHECK(vlist_scroll_y(v) == 20 * 80 + 92 - 700);
	/* at the end the last row is bound and ends 92 px above the view's bottom */
	bool seen = false;
	for (int i = 0; i < f.made; i++) {
		if (lv_obj_has_flag(f.rows[i], LV_OBJ_FLAG_HIDDEN) || vlist_index_of(f.rows[i]) != 19) continue;
		lv_obj_update_layout(f.rows[i]);
		seen = lv_obj_get_y(f.rows[i]) + 80 - vlist_scroll_y(v) == 700 - 92;
	}
	CHECK(seen);
	/* a list that fits the view with its pad does not scroll */
	vlist_set_count(v, 7); /* 560 + 92 = 652 < 700 */
	vlist_scroll_to(v, 100000);
	CHECK(vlist_scroll_y(v) == 0);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

/* The Inter type styles that carry a chain of the fallback files, each at its own size; type_hub,
 * type_status, type_strip and type_keys are the generated fonts themselves, with none. */
#define N_CHAINED 13
static const lv_font_t *const *const chained_types[N_CHAINED] = {&type_display, &type_title, &type_headline,
	&type_body, &type_secondary, &type_caption, &type_button, &type_label, &type_np_title, &type_np_headline,
	&type_np_body, &type_np_secondary, &type_np_caption};
/* What each copies, and the chain's pixel size. */
static const lv_font_t *const chained_own[N_CHAINED] = {&inter_bold_40, &inter_semibold_28, &inter_semibold_28,
	&inter_regular_28, &inter_medium_22, &inter_medium_18, &inter_semibold_26, &inter_regular_24, &inter_semibold_28,
	&inter_semibold_24, &inter_regular_24, &inter_regular_20, &inter_medium_17};
static const int chained_px[N_CHAINED] = {40, 28, 28, 28, 22, 18, 26, 24, 28, 24, 24, 20, 17};

static void test_type_fallback(void) {
	ui_init();
	const char *noto = "third_party/lvgl/tests/src/test_files/fonts/noto/NotoSansSC-Regular.ttf";
	const char *dejavu = "third_party/lvgl/scripts/built_in_font/DejaVuSans.ttf";
	lv_font_glyph_dsc_t g;
	theme_init(noto);
	const lv_font_t *types[N_CHAINED];
	for (int i = 0; i < N_CHAINED; i++) types[i] = *chained_types[i];
	for (int i = 0; i < N_CHAINED; i++) {
		CHECK(types[i]->fallback != NULL && types[i]->fallback->fallback == NULL);
		CHECK(types[i]->line_height == chained_own[i]->line_height && types[i]->base_line == chained_own[i]->base_line);
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 0x5468, 0)); /* 周 */
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 'A', 0) && g.resolved_font == types[i]); /* Inter still answers */
	}
	/* Each chain at its own size: a larger size has a taller chain, the same size the same height. */
	for (int i = 0; i < N_CHAINED; i++)
		for (int k = 0; k < N_CHAINED; k++) {
			int a = types[i]->fallback->line_height, b = types[k]->fallback->line_height;
			CHECK(chained_px[i] > chained_px[k] ? a > b : chained_px[i] == chained_px[k] ? a == b : a < b);
		}
	/* Fixed English or digits only: the generated fonts, unchained. */
	CHECK(type_hub == &inter_regular_30 && type_hub->fallback == NULL);
	CHECK(type_status == &inter_regular_24 && type_status->fallback == NULL);
	CHECK(type_strip == &inter_medium_17 && type_strip->fallback == NULL);
	CHECK(type_keys == &kbd_24 && type_keys->fallback == NULL);

	/* a list: a missing file is skipped, the same font twice chains */
	char twice[512];
	snprintf(twice, sizeof twice, "/nonexistent:%s:%s", noto, noto);
	fflush(stderr);
	int saved0 = dup(2), nul0 = open("/dev/null", O_WRONLY);
	dup2(nul0, 2);
	theme_init(twice);
	fflush(stderr);
	dup2(saved0, 2);
	close(saved0);
	close(nul0);
	for (int i = 0; i < N_CHAINED; i++) {
		CHECK(types[i]->fallback != NULL && types[i]->fallback->fallback != NULL);
		CHECK(types[i]->fallback->fallback->fallback == NULL);
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 0x5468, 0));
	}
	/* calling again rebuilds the chain rather than growing it */
	theme_init(noto);
	for (int i = 0; i < N_CHAINED; i++) CHECK(types[i]->fallback != NULL && types[i]->fallback->fallback == NULL);
	CHECK(lv_font_get_glyph_dsc(type_body, &g, 0x5468, 0));

	/* Every chained style: Cyrillic (К) and Greek (Ω) from the first file of the chain, ideographs (周)
	 * from the second. Inter itself has none of them. */
	char list[512];
	snprintf(list, sizeof list, "%s:%s", dejavu, noto);
	theme_init(list);
	for (int i = 0; i < N_CHAINED; i++) {
		CHECK(types[i]->fallback != NULL && types[i]->fallback->fallback != NULL);
		CHECK(types[i]->fallback->fallback->fallback == NULL);
		CHECK(!lv_font_get_glyph_dsc(chained_own[i], &g, 0x041A, 0) && !lv_font_get_glyph_dsc(chained_own[i], &g, 0x03A9, 0));
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 0x041A, 0) && g.resolved_font == types[i]->fallback);
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 0x03A9, 0) && g.resolved_font == types[i]->fallback);
		CHECK(lv_font_get_glyph_dsc(types[i], &g, 0x5468, 0) && g.resolved_font == types[i]->fallback->fallback);
	}
	CHECK(type_hub->fallback == NULL && type_status->fallback == NULL && type_strip->fallback == NULL);

	fflush(stderr);
	int saved = dup(2), nul = open("/dev/null", O_WRONLY);
	dup2(nul, 2);
	theme_init("/nonexistent");
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	close(nul);
	for (int i = 0; i < N_CHAINED; i++) CHECK(types[i]->fallback == NULL);
	CHECK(type_keys->fallback == NULL);
}

static uint16_t u16_of(uint32_t rgb) {
	return lv_color_to_u16(lv_color_hex(rgb));
}

/* What an art of size shows for src: src with its corners rounded at radius against bg. */
static void rounded(uint16_t *out, const uint16_t *src, int size, int radius, uint32_t bg) {
	memmove(out, src, (size_t)size * (size_t)size * sizeof *out);
	pxscale_round_565(out, size, radius, u16_of(bg), u16_of(bg));
}

static void flat(uint16_t *out, int size, uint32_t rgb) {
	for (int i = 0; i < size * size; i++) out[i] = u16_of(rgb);
}

/* A rebind that shows what the art already shows (the same cover, or the
 * same fill) copies and redraws nothing: a poisoned pixel survives it. On another background only the corners are
 * rounded again. */
static void test_rows_art_skips_unchanged(void) {
	ui_init();
	char dir[] = "/tmp/r1artXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	static uint16_t want[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		want[i] = (uint16_t)(i * 5 + 1);
	thumb_t t = {64, 0xff0000, want};
	char path[512];
	thumb_path(path, sizeof path, dir, 0xabcull);
	CHECK(thumb_write_test(dir, 0xabcull, &t));
	CHECK(thumbs_init(dir));
	thumbs_set_ready_cb(NULL);

	lv_obj_t *art = rows_art_create(lv_screen_active(), 64);
	const lv_image_dsc_t *dsc = lv_image_get_src(art);
	uint16_t *px = (uint16_t *)dsc->data;
	/* The placeholder is ROLE_PRESSED; every picture has 8 px corners on ROLE_BG. */
	static uint16_t shown[64 * 64], placeholder[64 * 64], tint[64 * 64];
	int mid = 32 * 64 + 32;
	flat(tint, 64, 0xff0000);
	rounded(tint, tint, 64, KIT_R_COVER_S, style_rgb(ROLE_BG));
	flat(placeholder, 64, style_rgb(ROLE_PRESSED));
	rounded(placeholder, placeholder, 64, KIT_R_COVER_S, style_rgb(ROLE_BG));
	rounded(shown, want, 64, KIT_R_COVER_S, style_rgb(ROLE_BG));
	CHECK(memcmp(px, placeholder, sizeof placeholder) == 0); /* as made */
	lib_album_t a = {.cover = "0000000000000abc", .color = 0xff0000}, none = {0};
	rows_art_bind(art, &a); /* queued: its colour meanwhile */
	CHECK(memcmp(px, tint, sizeof tint) == 0);
	struct pollfd p = {.fd = thumbs_event_fd(), .events = POLLIN};
	CHECK(poll(&p, 1, 2000) == 1);
	thumbs_dispatch();
	rows_art_bind(art, &a);
	CHECK(memcmp(px, shown, sizeof shown) == 0);
	px[mid] ^= 0xffff;
	rows_art_bind(art, &a);
	CHECK(px[mid] == (uint16_t)(shown[mid] ^ 0xffff));
	rows_art_bind(art, &none);
	CHECK(memcmp(px, placeholder, sizeof placeholder) == 0);
	px[mid] ^= 0xffff;
	rows_art_bind(art, NULL);
	CHECK(px[mid] == (uint16_t)(placeholder[mid] ^ 0xffff));
	rows_art_bind(art, &a); /* cached now: the cover again */
	CHECK(memcmp(px, shown, sizeof shown) == 0);
	/* Another background (an album page's backdrop came in): the corners are rounded into it from the pixels as they
	 * were, and nothing else is copied (the poisoned middle stays); back to the page, the same again. */
	static uint16_t on_backdrop[64 * 64];
	rounded(on_backdrop, want, 64, KIT_R_COVER_S, 0x203040);
	px[mid] ^= 0xffff;
	rows_art_set_bg_rgb(art, 0x203040);
	rows_art_bind(art, &a);
	CHECK(px[mid] == (uint16_t)(shown[mid] ^ 0xffff));
	px[mid] ^= 0xffff;
	CHECK(memcmp(px, on_backdrop, sizeof on_backdrop) == 0);
	rows_art_set_bg_rgb(art, 0);
	rows_art_bind(art, &a);
	CHECK(memcmp(px, shown, sizeof shown) == 0);
	/* Over a backdrop that varies (a gradient, a blur): each corner rounded into the frame's own pixels behind it, not
	 * one colour; the middle untouched. The art at (10, 10) of a 100 x 100 frame of four colours, a corner in each. */
	static uint16_t frame[100 * 100];
	for (int y = 0; y < 100; y++)
		for (int x = 0; x < 100; x++) frame[y * 100 + x] = (uint16_t)((x < 50 ? 0xF800 : 0x07E0) | (y < 50 ? 0 : 0x001F));
	px[mid] ^= 0xffff;
	rows_art_round_over(art, frame, 100, 100, 10, 10);
	CHECK(px[mid] == (uint16_t)(shown[mid] ^ 0xffff));
	px[mid] ^= 0xffff;
	CHECK(px[0] == frame[10 * 100 + 10] && px[63] == frame[10 * 100 + 73]);
	CHECK(px[63 * 64] == frame[73 * 100 + 10] && px[63 * 64 + 63] == frame[73 * 100 + 73]);
	CHECK(px[mid] == shown[mid]);
	/* Out of the frame: nothing changes. */
	uint16_t before = px[0];
	rows_art_round_over(art, frame, 100, 100, 50, 50);
	CHECK(px[0] == before);
	rows_art_bind(art, &a);

	/* A page gone back to, its cover out of the cache meanwhile: in at once, without the loader's round; one scrolled out
	 * of sight is left to the loader. */
	lv_obj_t *page = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(page);
	lv_obj_set_size(page, 480, 2000);
	lv_obj_t *seen = rows_art_create(page, 64), *below = rows_art_create(page, 64);
	lv_obj_set_y(seen, 300);
	lv_obj_set_y(below, 1200);
	rows_art_bind(seen, &a);
	rows_art_bind(below, &a);
	rows_art_release_under(page);
	thumbs_forget();
	rows_art_restore_under(page);
	const lv_image_dsc_t *in = lv_image_get_src(seen), *out = lv_image_get_src(below);
	CHECK(memcmp(in->data, shown, sizeof shown) != 0);
	thumbs_forget(); /* nor from what the restore asked for */
	rows_art_load_under(page);
	in = lv_image_get_src(seen);
	CHECK(memcmp(in->data, shown, sizeof shown) == 0 && memcmp(out->data, shown, sizeof shown) != 0);
	lv_obj_delete(page);

	lv_obj_delete(art);
	thumbs_shutdown();
	unlink(path);
	rmdir(dir);
}

/* Art created under a hidden root stays unallocated until bound; releasing frees its pixels
 * and restoring re-creates them for visible art (skipping hidden children). */
static void test_rows_art_lazy_release_restore(void) {
	ui_init();
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *art = rows_art_create(root, 64);
	lv_obj_t *unbound = rows_art_create(root, 64);
	lv_obj_t *hid = rows_art_create(root, 64);
	lv_obj_add_flag(hid, LV_OBJ_FLAG_HIDDEN);
	CHECK(lv_image_get_src(art) == NULL);
	CHECK(lv_image_get_src(unbound) == NULL);
	CHECK(lv_image_get_src(hid) == NULL);

	lib_album_t a = {.color = 0x112233};
	rows_art_bind(art, &a);
	rows_art_bind(hid, &a);
	CHECK(lv_image_get_src(art) != NULL);
	CHECK(lv_image_get_src(unbound) == NULL);
	CHECK(lv_image_get_src(hid) != NULL);

	rows_art_release_under(root);
	CHECK(lv_image_get_src(art) == NULL);
	CHECK(lv_image_get_src(hid) == NULL);

	lv_obj_remove_flag(root, LV_OBJ_FLAG_HIDDEN);
	rows_art_restore_under(root);
	CHECK(lv_image_get_src(art) != NULL);
	CHECK(lv_image_get_src(unbound) != NULL);
	CHECK(lv_image_get_src(hid) == NULL);

	lv_obj_delete(root);
}

/* A grid row: an odd album count leaves the second cell hidden, and it
 * comes back when the row is bound to a pair again. */
static void test_rows_album_pair_hides_missing_cell(void) {
	ui_init();
	lv_obj_t *row = rows_make_album_pair(NULL, lv_screen_active());
	lib_album_t a = {.title = "Alpha", .artist = "Ann"}, b = {.title = "Beta", .artist = "Bob"};
	rows_bind_album_cell(row, 0, &a, NULL);
	rows_bind_album_cell(row, 1, NULL, NULL);
	CHECK(!lv_obj_has_flag(lv_obj_get_child(row, 0), LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(lv_obj_get_child(row, 1), LV_OBJ_FLAG_HIDDEN));
	lv_obj_update_layout(row); /* a DOTS label shows "..." until it has a size */
	lv_obj_t *title = lv_obj_get_child(lv_obj_get_child(row, 0), 1);
	CHECK(strcmp(lv_label_get_text(title), "Alpha") == 0);
	rows_bind_album_cell(row, 0, &a, NULL);
	rows_bind_album_cell(row, 1, &b, NULL);
	lv_obj_update_layout(row);
	CHECK(!lv_obj_has_flag(lv_obj_get_child(row, 1), LV_OBJ_FLAG_HIDDEN));
	CHECK(strcmp(lv_label_get_text(lv_obj_get_child(lv_obj_get_child(row, 1), 2)), "Bob") == 0);
	rows_bind_album_cell(row, 1, &b, "2019 \xc2\xb7 8 tracks"); /* the artist page's line, not the artist */
	lv_obj_update_layout(row);
	CHECK(strcmp(lv_label_get_text(lv_obj_get_child(lv_obj_get_child(row, 1), 2)), "2019 \xc2\xb7 8 tracks") == 0);
	lv_obj_delete(row);
}

static void test_vlist_grid_jump_and_inset(void) {
	ui_init();
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 624);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 300, 80, make_row, bind_row, &f);
	vlist_set_count(v, 9); /* 17 albums, the last cell is absent */
	vlist_scroll_to_item(v, 3, 2); /* first D album is the second cell in row 1 */
	CHECK(vlist_scroll_y(v) == 380);
	vlist_set_right_inset(v, AZSTRIP_W);
	lv_obj_update_layout(parent);
	CHECK(lv_obj_get_width(vlist_header(v)) == 480);
	for (int i = 0; i < f.made; i++) CHECK(lv_obj_get_width(f.rows[i]) == 440);
	CHECK(vlist_scroll_y(v) == 380);
	vlist_scroll_to_item(v, 2, 2);
	CHECK(vlist_scroll_y(v) == 380);
	vlist_scroll_to_item(v, 0, 2);
	CHECK(vlist_scroll_y(v) == 0);
	vlist_scroll_to_item(v, 16, 2);
	CHECK(vlist_scroll_y(v) == 80 + 9 * 300 + VLIST_BOTTOM_PAD - 624);
	vlist_set_right_inset(v, 0);
	lv_obj_update_layout(parent);
	for (int i = 0; i < f.made; i++) CHECK(lv_obj_get_width(f.rows[i]) == 480);
	vlist_scroll_to_item(v, 3, 1);
	CHECK(vlist_scroll_y(v) == 980);
	vlist_destroy(v);
	lv_obj_delete(parent);
}

static void test_album_rows_fit_strip_and_reclaim_width(void) {
	ui_init();
	lv_obj_t *pair = rows_make_album_pair(NULL, lv_screen_active());
	lv_obj_set_size(pair, 480, ROWS_GRID_H);
	lv_obj_update_layout(pair);
	const void *sources[2];
	for (int c = 0; c < 2; c++) sources[c] = lv_image_get_src(lv_obj_get_child(lv_obj_get_child(pair, c), 0));
	for (int pass = 0; pass < 2; pass++) {
		/* Beside the strip (440) the right gutter is 4 px, as approved on the R1; else 16. */
		int width = pass ? 480 : 440, right = pass ? 16 : 4, cell_w = (width - 16 - 8 - right) / 2;
		lv_obj_set_width(pair, width);
		lv_obj_update_layout(pair);
		for (int c = 0; c < 2; c++) {
			lv_obj_t *cell = lv_obj_get_child(pair, c), *art = lv_obj_get_child(cell, 0);
			CHECK(lv_obj_get_width(cell) == cell_w);
			CHECK(lv_obj_get_x(cell) == 16 + c * (cell_w + 8));
			if (c) CHECK(lv_obj_get_x(cell) + cell_w == width - right);
			CHECK(lv_image_get_src(art) == sources[c]);
			/* drawn unscaled at the cell's width: LVGL never transforms a cover */
			CHECK(lv_image_get_scale_x(art) == LV_SCALE_NONE && lv_image_get_scale_y(art) == LV_SCALE_NONE);
			CHECK(lv_obj_get_width(art) == cell_w && lv_obj_get_height(art) == cell_w);
			CHECK(lv_obj_get_width(lv_obj_get_child(cell, 1)) == cell_w);
			CHECK(lv_obj_get_width(lv_obj_get_child(cell, 2)) == cell_w);
			CHECK(lv_obj_get_y(lv_obj_get_child(cell, 1)) == cell_w + 8);
		}
	}
	lv_obj_delete(pair);
	lv_obj_t *album = rows_make_album(NULL, lv_screen_active()), *text = rows_make_text(NULL, lv_screen_active());
	for (int width = 440; width <= 480; width += 40) {
		lv_obj_set_size(album, width, KIT_ROW_H);
		lv_obj_set_size(text, width, KIT_ROW_H);
		lv_obj_update_layout(lv_screen_active());
		CHECK(lv_obj_get_width(lv_obj_get_child(album, 1)) == width - ROWS_TEXT_X - KIT_MARGIN);
		CHECK(lv_obj_get_width(lv_obj_get_child(text, 1)) == width - 2 * KIT_MARGIN);
	}
	lv_obj_delete(album);
	lv_obj_delete(text);
}

/* A title gives a duration the room its text takes, whatever its digits, and has the whole row without one. */
static void test_title_room_follows_duration(void) {
	ui_init();
	CHECK(rows_right_room("") == 0 && rows_right_room(NULL) == 0);
	CHECK(rows_right_room("1:11") == rows_right_room("4:08"));
	CHECK(rows_right_room("4:08") < rows_right_room("14:08") && rows_right_room("14:08") < rows_right_room("1:14:08"));
	CHECK(rows_right_room("10:00:00") <= ROWS_RIGHT_W + 8 && rows_right_room("1000000:00:00") == ROWS_RIGHT_W + 8);
	lv_obj_t *row = rows_make_track(NULL, lv_screen_active()), *title = lv_obj_get_child(row, 1);
	for (int width = 440; width <= 480; width += 40) {
		static const char *const dur[] = {"3:41", "1:02:03", "", "3:41"}; /* a recycled row, each after the last */
		lv_obj_set_size(row, width, KIT_ROW_H);
		lv_obj_update_layout(row);
		for (size_t i = 0; i < sizeof dur / sizeof dur[0]; i++) {
			rows_bind(row, NULL, "Track", ROLE_TEXT, "Artist", dur[i]);
			lv_obj_update_layout(row);
			CHECK(lv_obj_get_width(title) == width - 2 * KIT_MARGIN - rows_right_room(dur[i]));
		}
	}
	lv_obj_delete(row);
}

static void test_grouped_rows_follow_available_width(void) {
	ui_init();
	lv_obj_t *row = rows_make_grouped(NULL, lv_screen_active());
	lib_album_t album = {.title = "Album"};
	for (int width = 440; width <= 480; width += 40) {
		lv_obj_set_size(row, width, KIT_ROW_H);
		lv_obj_update_layout(row);
		/* Text ends at the margin; the duration too, the title clear of it (rows_right_room). */
		int end = width - KIT_MARGIN;
		rows_bind_group_track(row, "Track", ROLE_TEXT, "Artist", "0:01");
		lv_obj_update_layout(row);
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 1)) == KIT_MARGIN);
		CHECK(lv_obj_get_width(lv_obj_get_child(row, 1)) == end - rows_right_room("0:01") - KIT_MARGIN);
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 3)) == end - ROWS_RIGHT_W);
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 4)) == KIT_MARGIN); /* the hairline */
		rows_bind_group_header(row, &album, "1 track");
		lv_obj_update_layout(row);
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 1)) == ROWS_TEXT_X);
		CHECK(lv_obj_get_width(lv_obj_get_child(row, 1)) == end - ROWS_TEXT_X);
		CHECK(lv_obj_has_flag(lv_obj_get_child(row, 4), LV_OBJ_FLAG_HIDDEN));
		rows_bind_group_numbered(row, "1", "Track", ROLE_TEXT, "0:01");
		lv_obj_update_layout(row);
		lv_obj_t *title = lv_obj_get_child(row, 1);
		CHECK(lv_obj_get_x(title) == KIT_MARGIN + 44);
		CHECK(lv_obj_get_x(title) + lv_obj_get_width(title) == end - rows_right_room("0:01"));
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 3)) == end - ROWS_RIGHT_W);
		CHECK(lv_obj_get_x(lv_obj_get_child(row, 4)) == KIT_MARGIN + 44);
	}
	lv_obj_delete(row);
}

/* A recycled row bound twice before a layout pass (a track, a disc's heading, a track again in one frame)
 * ends in the last form: its title beside the number, not over it at the heading's place. */
static void test_grouped_row_rebound_before_layout(void) {
	ui_init();
	lv_obj_t *row = rows_make_grouped(NULL, lv_screen_active());
	lv_obj_set_size(row, 480, KIT_ROW_H);
	lv_obj_update_layout(row);
	rows_bind_group_numbered(row, "1", "Track", ROLE_TEXT, "0:01");
	lv_obj_update_layout(row);
	lv_obj_t *title = lv_obj_get_child(row, 1), *dur = lv_obj_get_child(row, 3);
	int32_t x = lv_obj_get_x(title), y = lv_obj_get_y(title), w = lv_obj_get_width(title);
	int32_t dx = lv_obj_get_x(dur), dy = lv_obj_get_y(dur);
	CHECK(x == KIT_MARGIN + 44);
	rows_bind_group_heading(row, "Disc 2", "1 track \xc2\xb7 1 min", 0);
	rows_bind_group_numbered(row, "2", "Track", ROLE_TEXT, "0:01");
	lv_obj_update_layout(row);
	CHECK(lv_obj_get_x(title) == x);
	CHECK(lv_obj_get_y(title) == y);
	CHECK(lv_obj_get_width(title) == w);
	CHECK(lv_obj_get_x(dur) == dx);
	CHECK(lv_obj_get_y(dur) == dy);
	/* And the other way: a heading, a track, the heading again. */
	rows_bind_group_heading(row, "Disc 2", "1 track \xc2\xb7 1 min", 0);
	lv_obj_update_layout(row);
	x = lv_obj_get_x(title), y = lv_obj_get_y(title), w = lv_obj_get_width(title);
	rows_bind_group_numbered(row, "2", "Track", ROLE_TEXT, "0:01");
	rows_bind_group_heading(row, "Disc 2", "1 track \xc2\xb7 1 min", 0);
	lv_obj_update_layout(row);
	CHECK(lv_obj_get_x(title) == x);
	CHECK(lv_obj_get_y(title) == y);
	CHECK(lv_obj_get_width(title) == w);
	lv_obj_delete(row);
}

static void test_azstrip_visibility_and_eligibility(void) {
	ui_init();
	char dir[] = "/tmp/r1azXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(prefs_load(dir));
	lv_obj_t *strip = azstrip_create(lv_screen_active(), NULL, NULL);
	CHECK(azstrip_apply(strip, true) == AZSTRIP_ROWS_W);
	CHECK(!lv_obj_has_flag(strip, LV_OBJ_FLAG_HIDDEN));
	CHECK(azstrip_apply(strip, false) == 0); /* a sort the strip cannot jump (Recent) */
	CHECK(lv_obj_has_flag(strip, LV_OBJ_FLAG_HIDDEN));
	CHECK(prefs_set("albums.azstrip", "0")); /* the old switch's saved Off no longer hides it */
	CHECK(azstrip_apply(strip, true) == AZSTRIP_ROWS_W);
	CHECK(!lv_obj_has_flag(strip, LV_OBJ_FLAG_HIDDEN));
	lv_obj_delete(strip);
	char path[256];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	unlink(path);
	rmdir(dir);
}

static bool text_is(lv_obj_t *l, role_t r) {
	return lv_color_eq(lv_obj_get_style_text_color(l, 0), lv_color_hex(style_rgb(r)));
}

static bool bg_is(lv_obj_t *o, lv_style_selector_t sel, role_t r) {
	return lv_color_eq(lv_obj_get_style_bg_color(o, sel), lv_color_hex(style_rgb(r)));
}

/* A parent deleted without vlist_destroy takes the scroller along: the registry must forget the
 * list (ASan proves rebind_all does not touch the freed rows). */
static void test_vlist_parent_deleted(void) {
	ui_init();
	lv_obj_t *p = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(p);
	lv_obj_set_size(p, 480, 624);
	fx_t f = {0};
	vlist_t *v = vlist_create(p, 80, 0, make_row, bind_row, &f);
	vlist_set_count(v, 10);
	lv_obj_delete(p);
	int b = f.binds;
	vlist_rebind_all();
	CHECK(f.binds == b);
	vlist_destroy(v); /* frees the struct; the scroller is already gone */
}

/* vlist_rebind_all binds the window of every live list again, and forgets a destroyed one. */
static void test_vlist_rebind_all(void) {
	ui_init();
	lv_obj_t *p1 = lv_obj_create(lv_screen_active()), *p2 = lv_obj_create(lv_screen_active());
	lv_obj_t *ps[] = {p1, p2};
	for (int i = 0; i < 2; i++) {
		lv_obj_remove_style_all(ps[i]);
		lv_obj_set_size(ps[i], 480, 624);
	}
	fx_t f1 = {0}, f2 = {0};
	vlist_t *v1 = vlist_create(p1, 80, 0, make_row, bind_row, &f1), *v2 = vlist_create(p2, 80, 0, make_row, bind_row, &f2);
	vlist_set_count(v1, 100);
	vlist_set_count(v2, 3);
	int b1 = f1.binds, b2 = f2.binds;
	vlist_rebind_all();
	CHECK(f1.binds == b1 + 10 && f2.binds == b2 + 3);
	vlist_destroy(v1);
	vlist_rebind_all();
	CHECK(f1.binds == b1 + 10 && f2.binds == b2 + 6);
	vlist_destroy(v2);
	vlist_rebind_all(); /* neither is live: nothing to bind */
	CHECK(f2.binds == b2 + 6);
	lv_obj_delete(p1);
	lv_obj_delete(p2);
}

static bool rows_all_w(const fx_t *f, int32_t w) {
	for (int i = 0; i < f->made; i++) {
		lv_obj_update_layout(f->rows[i]);
		if (lv_obj_get_width(f->rows[i]) != w) return false;
	}
	return true;
}

/* Every visible row shows the index whose place it sits at. */
static bool rows_bound_in_place(const fx_t *f) {
	for (int i = 0; i < f->made; i++) {
		if (lv_obj_has_flag(f->rows[i], LV_OBJ_FLAG_HIDDEN)) continue;
		lv_obj_update_layout(f->rows[i]);
		if (lv_obj_get_y(f->rows[i]) != (int32_t)vlist_index_of(f->rows[i]) * 80) return false;
	}
	return true;
}

/* The bar's column shows on long lists only (above 3 views of rows, gone below 2, kept between), never when the
 * page disallows it or the pref is off. Column narrows the rows by AZSTRIP_ROWS_W, as the A-Z strip does, unless
 * the page's inset already does; Fading keeps them full width. */
static void test_vlist_fastscroll(void) {
	ui_init();
	char dir[] = "/tmp/r1fsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(prefs_load(dir));
	/* ui.fastscroll: unset is Fading, "fade" Fading, "0" (the old Off) Fading, "1" (and anything else) Column. */
	CHECK(fastscroll_mode() == FASTSCROLL_FADING);
	CHECK(prefs_set("ui.fastscroll", "labels") && fastscroll_mode() == FASTSCROLL_COLUMN);
	CHECK(prefs_set("ui.fastscroll", "0") && fastscroll_mode() == FASTSCROLL_FADING);
	CHECK(fastscroll_set_mode(FASTSCROLL_FADING) && fastscroll_mode() == FASTSCROLL_FADING);
	CHECK(fastscroll_set_mode(FASTSCROLL_COLUMN) && fastscroll_mode() == FASTSCROLL_COLUMN);
	const int32_t narrow = 480 - AZSTRIP_ROWS_W;
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 600);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 0, make_row, bind_row, &f);
	vlist_set_fastscroll(v, NULL, NULL);
	lv_obj_update_layout(parent);
	vlist_set_count(v, 20); /* 1600 < 1800 */
	CHECK(!vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, 480));
	vlist_set_count(v, 30); /* 2400 > 1800 */
	CHECK(vlist_fastscroll_at(460, 300));
	CHECK(!vlist_fastscroll_at(400, 300));
	CHECK(rows_all_w(&f, narrow));
	CHECK(rows_bound_in_place(&f));
	vlist_set_count(v, 22); /* 1760: between, kept */
	CHECK(vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, narrow));
	vlist_set_count(v, 14); /* 1120 < 1200 */
	CHECK(!vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, 480));
	CHECK(rows_bound_in_place(&f));
	vlist_set_count(v, 30);
	vlist_set_fastscroll_allowed(v, false);
	CHECK(!vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, 480));
	vlist_set_fastscroll_allowed(v, true);
	CHECK(vlist_fastscroll_at(460, 300));
	vlist_set_right_inset(v, AZSTRIP_ROWS_W); /* the page's inset and the column overlap */
	CHECK(rows_all_w(&f, narrow));
	vlist_set_right_inset(v, 0);
	CHECK(rows_all_w(&f, narrow));
	CHECK(prefs_set("ui.fastscroll", "fade")); /* Fading: over the rows, shown as it is set, the rows full width */
	vlist_fastscroll_refresh_all();
	CHECK(vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, 480));
	CHECK(rows_bound_in_place(&f));
	vlist_set_fastscroll_clear(v, true); /* rows with handles give way in Fading too, and the bar takes less of them */
	CHECK(rows_all_w(&f, narrow));
	CHECK(!vlist_fastscroll_at(480 - FS_CLEAR_W - 1, 300));
	CHECK(vlist_fastscroll_at(480 - FS_CLEAR_W, 300));
	CHECK(prefs_set("ui.fastscroll", "1"));
	vlist_fastscroll_refresh_all();
	CHECK(rows_all_w(&f, narrow));
	CHECK(!vlist_fastscroll_at(480 - FS_CLEAR_W - 1, 300));
	vlist_set_fastscroll_clear(v, false);
	CHECK(vlist_fastscroll_at(480 - FS_CLEAR_W - 1, 300));
	CHECK(rows_all_w(&f, narrow));
	/* Hidden with its list (a tab switch), the column neither draws nor takes the press; shown again with it. */
	vlist_set_hidden(v, true);
	CHECK(lv_obj_has_flag(vlist_scroller(v), LV_OBJ_FLAG_HIDDEN));
	for (uint32_t i = 0; i < lv_obj_get_child_count(parent); i++) CHECK(lv_obj_has_flag(lv_obj_get_child(parent, (int32_t)i), LV_OBJ_FLAG_HIDDEN));
	CHECK(!vlist_fastscroll_at(460, 300));
	vlist_set_hidden(v, false);
	CHECK(!lv_obj_has_flag(vlist_scroller(v), LV_OBJ_FLAG_HIDDEN));
	CHECK(vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, narrow));
	vlist_set_count(v, 0);
	CHECK(!vlist_fastscroll_at(460, 300));
	CHECK(rows_all_w(&f, 480));
	vlist_destroy(v);
	CHECK(lv_obj_get_child_count(parent) == 0); /* the column went with the list */
	lv_obj_delete(parent);
	char path[256];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	unlink(path);
	rmdir(dir);
}

/* The column gives a press on a header button (it reaches under the column's top) to the button, and keeps the rest
 * of the header and the rows; it ends above the mini player unless the list runs to the bottom, and follows its
 * parent's size. */
static void test_vlist_fastscroll_column(void) {
	ui_init();
	char dir[] = "/tmp/r1fsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(prefs_load(dir));
	lv_obj_t *parent = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(parent);
	lv_obj_set_size(parent, 480, 800);
	fx_t f = {0};
	vlist_t *v = vlist_create(parent, 80, 200, make_row, bind_row, &f);
	lv_obj_t *button = lv_obj_create(vlist_header(v)); /* clickable, as lv_obj is */
	lv_obj_remove_style_all(button);
	lv_obj_set_pos(button, 392, 100);
	lv_obj_set_size(button, 64, 60);
	vlist_set_fastscroll(v, NULL, NULL);
	vlist_set_count(v, 60);
	lv_obj_update_layout(parent);
	CHECK(!vlist_fastscroll_hit(v, 450, 130));
	lv_point_t p = {450, 130};
	CHECK(lv_indev_search_obj(lv_screen_active(), &p) == button);
	CHECK(vlist_fastscroll_hit(v, 470, 130)); /* right of the button */
	CHECK(vlist_fastscroll_hit(v, 450, 20)); /* the header's plain part */
	CHECK(vlist_fastscroll_hit(v, 450, 300));
	p = (lv_point_t){450, 300};
	lv_obj_t *col = lv_indev_search_obj(lv_screen_active(), &p);
	CHECK(col && touch_reads_at_frame(col)); /* its drags are read as frames begin */
	CHECK(!touch_reads_at_frame(button));    /* a tap's (a key's) are not */
	vlist_set_fastscroll_over(v, button);    /* no button after all (the Show page's head): the bar's */
	CHECK(vlist_fastscroll_hit(v, 450, 130));
	vlist_set_fastscroll_over(v, NULL);
	vlist_scroll_to(v, 400); /* the header scrolled away: the column is the bar's again */
	CHECK(vlist_fastscroll_hit(v, 450, 130));
	CHECK(!vlist_fastscroll_hit(v, 460, KIT_CONTENT_BOTTOM + 40)); /* the mini player's */
	vlist_set_fastscroll_to_bottom(v, true);
	CHECK(vlist_fastscroll_hit(v, 460, KIT_CONTENT_BOTTOM + 40));
	lv_obj_set_height(parent, 400); /* a keyboard came up */
	lv_obj_update_layout(parent);
	CHECK(!vlist_fastscroll_hit(v, 460, 500));
	CHECK(vlist_fastscroll_hit(v, 460, 350));
	vlist_destroy(v);
	lv_obj_delete(parent);
	char path[256];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	unlink(path);
	rmdir(dir);
}

/* Direct 4 bpp glyph blending to RGB565 (LVGL patch 0013) must match LVGL's 8 bpp unpack + mix
 * bit-for-bit across full glyphs and odd/even clipped edges. */
static void test_direct_a4_glyph_rgb565_exact(void) {
	ui_init();
	const lv_font_t *font = &inter_regular_28;
	const char *sample = "AgWjQ 01239.,";
	const lv_color_t fg = lv_color_hex(0xE8F0D4);
	const uint16_t fg16 = lv_color_to_u16(fg);
	enum { BW = 240, BH = 48 };
	static uint16_t got[BW * BH], ref[BW * BH];
	lv_draw_buf_t dbuf;
	lv_draw_buf_init(&dbuf, BW, BH, LV_COLOR_FORMAT_RGB565, BW * 2, got, sizeof got);
	lv_draw_buf_t gbuf;
	static uint8_t gmem[64 * 64];
	lv_draw_buf_init(&gbuf, 64, 64, LV_COLOR_FORMAT_A8, 64, gmem, sizeof gmem);

	const lv_area_t clips[] = {
		{0, 0, BW - 1, BH - 1},   /* full */
		{7, 5, BW - 13, BH - 9},  /* odd left/top/right/bottom */
		{12, 8, 95, 31},          /* even left/top, odd right/bottom */
	};
	for (size_t ci = 0; ci < sizeof clips / sizeof clips[0]; ci++) {
		for (int i = 0; i < BW * BH; i++) got[i] = ref[i] = (uint16_t)((i * 37 + ci * 113) & 0xFFFF);

		lv_layer_t layer = {0};
		layer.draw_buf = &dbuf;
		layer.buf_area = (lv_area_t){0, 0, BW - 1, BH - 1};
		layer._clip_area = clips[ci];
		layer.color_format = LV_COLOR_FORMAT_RGB565;

		lv_draw_label_dsc_t ldsc;
		lv_draw_label_dsc_init(&ldsc);
		ldsc.font = font;
		ldsc.color = fg;
		ldsc.opa = LV_OPA_COVER;
		ldsc.text = sample;

		lv_draw_task_t task = {0};
		task.target_layer = &layer;
		task.area = (lv_area_t){4, 4, BW - 1, BH - 1};
		task.clip_area = clips[ci];
		lv_draw_sw_label(&task, &ldsc, &task.area);

		/* Reference: walk each character with lv_font_get_bitmap_fmt_txt + lv_color_16_16_mix. */
		int32_t pen_x = 4, pen_y = 4;
		for (const char *p = sample; *p; p++) {
			uint32_t cp = (unsigned char)*p, next = (unsigned char)p[1];
			lv_font_glyph_dsc_t g = {0};
			if (!lv_font_get_glyph_dsc(font, &g, cp, next)) continue;
			int32_t x1 = pen_x + g.ofs_x;
			int32_t y1 = pen_y + font->line_height - font->base_line - g.box_h - g.ofs_y;
			lv_area_t la = {x1, y1, x1 + g.box_w - 1, y1 + g.box_h - 1}, ba;
			if (g.box_w > 0 && g.box_h > 0 && lv_area_intersect(&ba, &la, &clips[ci])) {
				lv_draw_buf_t *rb = lv_draw_buf_reshape(&gbuf, LV_COLOR_FORMAT_A8, g.box_w, g.box_h, LV_STRIDE_AUTO);
				const lv_draw_buf_t *bm = lv_font_get_glyph_bitmap(&g, rb);
				CHECK(bm != NULL);
				for (int32_t y = ba.y1; y <= ba.y2; y++) {
					const uint8_t *m = bm->data + (size_t)(y - la.y1) * bm->header.stride + (size_t)(ba.x1 - la.x1);
					uint16_t *d = ref + (size_t)y * BW + (size_t)ba.x1;
					for (int32_t x = 0; x <= ba.x2 - ba.x1; x++) d[x] = lv_color_16_16_mix(fg16, d[x], m[x]);
				}
			}
			pen_x += g.adv_w;
		}
		CHECK(memcmp(got, ref, sizeof got) == 0);
	}
}

void run_vlist_tests(void) {
	RUN(test_direct_a4_glyph_rgb565_exact);
	RUN(test_vlist_fastscroll);
	RUN(test_vlist_fastscroll_column);
	RUN(test_vlist_rebind_all);
	RUN(test_vlist_parent_deleted);
	RUN(test_title_room_follows_duration);
	RUN(test_grouped_rows_follow_available_width);
	RUN(test_grouped_row_rebound_before_layout);
	RUN(test_vlist_grid_jump_and_inset);
	RUN(test_album_rows_fit_strip_and_reclaim_width);
	RUN(test_azstrip_visibility_and_eligibility);
	RUN(test_rows_album_pair_hides_missing_cell);
	RUN(test_rows_art_skips_unchanged);
	RUN(test_rows_art_lazy_release_restore);
	RUN(test_vlist_binds_window_after_scroll);
	RUN(test_vlist_header);
	RUN(test_vlist_scroll_to_index);
	RUN(test_vshorts);
	RUN(test_vlist_short_rows);
	RUN(test_vlist_bottom_pad);
	RUN(test_vlist_bottom_follows_mini_place);
	RUN(test_vlist_bottom_pad_zero);
	RUN(test_type_fallback);
}
