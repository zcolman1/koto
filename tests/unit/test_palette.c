#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "src/ui/palette.h"
#include "test.h"

/* Every field of a palette, for the loops below. */
#define N_FIELDS 32
static void fields(const palette_t *p, uint32_t out[N_FIELDS]) {
	const uint32_t all[N_FIELDS] = {p->bg, p->bg_grouped, p->panel, p->surface, p->card, p->pressed, p->sep,
		p->sep_card, p->text, p->text_dim, p->text_faint, p->accent, p->accent_fill, p->accent_chip, p->accent_pressed, p->on_accent, p->second_fill, p->on_second,
		p->key, p->key_special, p->key_down, p->plain_fill, p->plain_pressed, p->on_plain, p->mini, p->np_track, p->mini_line, p->np_dim,
		p->pop, p->pop_line, p->pop_pressed, p->remove};
	for (int i = 0; i < N_FIELDS; i++)
		out[i] = all[i];
}

static void test_palette_565(void) {
	for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++) {
		uint32_t f[N_FIELDS];
		fields(palette_get((appearance_t)a, ACCENT_DEFAULT), f);
		for (int i = 0; i < N_FIELDS; i++)
			CHECK(palette_565_exact(f[i]));
	}
	CHECK(palette_565_exact(PAL_WHITE));
	CHECK(palette_565_exact(PAL_BLACK));
	CHECK(palette_565_exact(PAL_HEART));
	CHECK(palette_565_exact(PAL_SPOTIFY));
	CHECK(palette_565_exact(PAL_REMOVE));
	CHECK(palette_565_exact(PAL_REMOVE_PRESSED));
	CHECK(palette_565_exact(PAL_BAT_OK));
	CHECK(palette_565_exact(PAL_BAT_LOW));
	/* Apple's grey: 0x1C is 28, which 5 bits cannot hold. */
	CHECK(!palette_565_exact(0x1C1C1E));
}

/* The neutral greys keep R = B and G = 2R or 2R + 1 in 565 terms, so they carry no cast of their own (the panel's
 * cast is corrected in the panel: src/device/panelcal.h). */
static void test_palette_neutral_greys(void) {
	for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++) {
		uint32_t f[N_FIELDS];
		fields(palette_get((appearance_t)a, ACCENT_DEFAULT), f);
		/* bg .. text_faint are the first eleven fields, then the accent's seven roles (not grey), the keys, the plain controls,
		 * the mini player, the seek track (dark's has a cast, as before), the mini player's line, Now Playing's dim
		 * and the pop-up menus', and last the red of a destructive choice. */
		for (int i = 0; i < N_FIELDS; i++) {
			if ((i >= 11 && i < 18) || i == 25 || i == 31) continue;
			unsigned r5 = (f[i] >> 16 & 0xFF) >> 3;
			unsigned g6 = (f[i] >> 8 & 0xFF) >> 2;
			unsigned b5 = (f[i] & 0xFF) >> 3;
			CHECK(r5 == b5);
			CHECK(g6 == 2 * r5 || g6 == 2 * r5 + 1);
		}
	}
}

static void test_palette_contrast(void) {
	for (int c = 0; c < ACCENT_HUES; c++)
		for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++) {
			const palette_t *p = palette_get((appearance_t)a, (accent_t)c);
			CHECK(palette_contrast(p->text, p->bg) >= 4.5);
			CHECK(palette_contrast(p->text, p->surface) >= 4.5);
			CHECK(palette_contrast(p->text_dim, p->bg) >= 4.5);
			CHECK(palette_contrast(p->text_dim, p->surface) >= 4.5);
			CHECK(palette_contrast(p->text, p->pop_pressed) >= 4.5 && palette_contrast(p->text_dim, p->pop) >= 4.5);
			CHECK(palette_contrast(p->remove, p->pop) >= 4.5 && palette_contrast(p->remove, p->card) >= 4.5);
			CHECK(palette_contrast(p->remove, p->bg) >= 4.5);
			CHECK(palette_contrast(p->accent, p->pop) >= 4.0);
			CHECK(palette_contrast(p->accent, p->bg) >= 4.5);
			CHECK(palette_contrast(p->accent, p->surface) >= 4.5);
			CHECK(palette_contrast(p->on_accent, p->accent_fill) >= 3.0);
			CHECK(palette_contrast(p->on_second, p->second_fill) >= 3.0 && p->second_fill != p->accent_fill);
			CHECK(palette_contrast(p->on_plain, p->plain_fill) >= 3.0);
			CHECK(palette_contrast(p->on_plain, p->plain_pressed) >= 3.0 && p->plain_pressed != p->plain_fill);
			/* a press is a momentary state: 2.8 is the floor in dark */
			CHECK(palette_contrast(p->on_accent, p->accent_pressed) >= (a == APPEARANCE_LIGHT ? 3.0 : 2.8));
			if (a == APPEARANCE_LIGHT) CHECK(p->accent_pressed != p->accent_fill);
			/* the keyboard's labels are text on every key, pressed or not */
			CHECK(palette_contrast(p->text, p->key) >= 4.5);
			CHECK(palette_contrast(p->text, p->key_special) >= 4.5);
			CHECK(palette_contrast(p->text, p->key_down) >= 4.5);
			/* each key stands apart from the panel it sits on, and a press shows */
			CHECK(p->key != p->panel && p->key_special != p->panel);
			CHECK(p->key_down != p->key && p->key_down != p->key_special);
		}
	CHECK(fabs(palette_contrast(0xFFFFFF, 0x000000) - 21.0) < 0.01);
	/* The ratio is symmetric: the lighter colour is always the numerator. */
	CHECK(fabs(palette_contrast(0x000000, 0xFFFFFF) - 21.0) < 0.01);
	CHECK(fabs(palette_contrast(0x808080, 0x808080) - 1.0) < 1e-9);
}

static void test_palette_parse(void) {
	CHECK(palette_parse("light") == APPEARANCE_LIGHT);
	CHECK(palette_parse("dark") == APPEARANCE_DARK);
	CHECK(palette_parse("Light") == APPEARANCE_DARK);
	CHECK(palette_parse("") == APPEARANCE_DARK);
	CHECK(palette_parse(NULL) == APPEARANCE_DARK);
	CHECK(palette_parse("blue") == APPEARANCE_DARK);
	CHECK(palette_parse(palette_name(APPEARANCE_DARK)) == APPEARANCE_DARK);
	CHECK(palette_parse(palette_name(APPEARANCE_LIGHT)) == APPEARANCE_LIGHT);
	CHECK(palette_get(APPEARANCE_DARK, ACCENT_DEFAULT) != palette_get(APPEARANCE_LIGHT, ACCENT_DEFAULT));
}

/* Every hue, both appearances: all roles exact in 565, the neutral roles the same as the default's. */
static void test_palette_accents(void) {
	for (int c = 0; c < ACCENT_HUES; c++)
		for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++) {
			uint32_t f[N_FIELDS], base[N_FIELDS];
			fields(palette_get((appearance_t)a, ACCENT_DEFAULT), base);
			fields(palette_get((appearance_t)a, (accent_t)c), f);
			for (int i = 0; i < N_FIELDS; i++) {
				CHECK(palette_565_exact(f[i]));
				if (i < 11 || i >= 18) CHECK(f[i] == base[i]);
			}
		}
	/* Far hues differ; the yellows take black on their fills, the blues white. */
	CHECK(palette_get(APPEARANCE_DARK, 0)->accent_fill != palette_get(APPEARANCE_DARK, 120)->accent_fill);
	CHECK(palette_get(APPEARANCE_DARK, 60)->on_accent == 0x000000);
	CHECK(palette_get(APPEARANCE_LIGHT, 230)->on_accent == 0xFFFFFF);
	CHECK(palette_get(APPEARANCE_DARK, 215 + ACCENT_HUES)->accent == palette_get(APPEARANCE_DARK, 215)->accent); /* mod 360 */
}

void run_palette_tests(void) {
	RUN(test_palette_565);
	RUN(test_palette_neutral_greys);
	RUN(test_palette_contrast);
	RUN(test_palette_parse);
	RUN(test_palette_accents);
}
