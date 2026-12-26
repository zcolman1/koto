#include "src/ui/palette.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"

/* The neutral roles; the accent roles are made from the hue by palette_get. */
static const palette_t dark = {
	.bg = 0x000000,
	.bg_grouped = 0x000000,
	.panel = 0x101010,
	.surface = 0x212021,
	.card = 0x212021,
	.pressed = 0x313031,
	.sep = 0x292829,
	.sep_card = 0x393839,
	.pop = 0x292829, /* lighter than the cards it lies over, */
	.pop_line = 0x4A494A, /* and the line draws its edge */
	.pop_pressed = 0x393839,
	.text = 0xFFFFFF,
	.text_dim = 0xB5B2B5, /* brighter than 0x9C9A9C: small dim text on a 3-inch screen */
	.text_faint = 0x5A595A,
	.remove = 0xFF6D63, /* PAL_REMOVE is under 3:1 on every dark surface */
	.key = 0x313031,
	.key_special = 0x212021,
	.key_down = 0x424142,
	.plain_fill = 0xADAEAD, /* off white, so a switch's white knob still shows on it */
	.plain_pressed = 0xCECFCE,
	.on_plain = 0x000000,
	.mini = 0x212021,
	.np_track = 0x4A414A,
	.mini_line = 0xDEDBDE,
	.np_dim = 0xB5B2B5,
};

/* A neutral light: white cards and plain pages on #EFEFEF, neutral greys. The R1's panel shows neutral greys cyan;
 * that is corrected in the panel itself now (src/device/panelcal.h, 2026-11-15), so the palette no longer leans warm
 * to make up for it. Text stays black; text_dim keeps 4.5:1 on surface. */
static const palette_t light = {
	.bg = 0xFFFFFF,
	.bg_grouped = 0xEFEFEF,
	.panel = 0xEFEFEF,
	.surface = 0xEFEFEF,
	.card = 0xFFFFFF,
	.pressed = 0xD6D7D6,
	.sep = 0xC6C7C6,
	.sep_card = 0xD6D7D6,
	.pop = 0xFFFFFF, /* white on the dimmed page needs no line: it is the card's colour */
	.pop_line = 0xFFFFFF,
	.pop_pressed = 0xD6D7D6,
	.text = 0x000000,
	.text_dim = 0x5A595A,
	.text_faint = 0xADAEAD,
	.remove = PAL_REMOVE,
	.key = 0xFFFFFF,
	.key_special = 0xBDBEBD,
	.key_down = 0xADAEAD,
	.plain_fill = 0x424142,
	.plain_pressed = 0x5A595A,
	.on_plain = 0xFFFFFF,
	.mini = 0xE7E7E7,
	.np_track = 0xC6C7C6,
	.mini_line = 0x313031,
	.np_dim = 0x313031,
};

/* Old preset names, kept so a saved one stays its colour. */
static const struct {
	const char *name;
	accent_t hue;
} presets[] = {{"periwinkle", 251}, {"violet", 261}, {"blue", 215}, {"teal", 174}, {"green", 139}, {"amber", 33}, {"pink", 333}};

static double linear(uint32_t c8);

/* sRGB luminance through a table: the wheel makes 360 palettes at a time. */
static double luminance(uint32_t rgb) {
	static double lin[256];
	static bool done;
	if (!done) {
		for (int i = 0; i < 256; i++) lin[i] = linear((uint32_t)i);
		done = true;
	}
	return 0.2126 * lin[rgb >> 16 & 0xFF] + 0.7152 * lin[rgb >> 8 & 0xFF] + 0.0722 * lin[rgb & 0xFF];
}

/* The nearest colour RGB565 shows exactly (each channel rounded to 5/6/5 bits, then replicated). */
static uint32_t snap565(uint32_t rgb) {
	uint32_t out = 0;
	static const int shift[3] = {16, 8, 0}, bits[3] = {5, 6, 5};
	for (int i = 0; i < 3; i++) {
		uint32_t v = rgb >> shift[i] & 0xFF, max = (1u << bits[i]) - 1;
		uint32_t q = (v * max + 127) / 255;
		out |= (q << (8 - bits[i]) | q >> (2 * bits[i] - 8)) << shift[i];
	}
	return out;
}

/* HSL (h degrees, s and l percent) to 0xRRGGBB, snapped to RGB565. */
static uint32_t hsl(int h, int s, int l) {
	double S = s / 100.0, L = l / 100.0;
	double c = (1 - fabs(2 * L - 1)) * S, hp = (h % 360) / 60.0, x = c * (1 - fabs(fmod(hp, 2) - 1)), m = L - c / 2;
	double r = 0, g = 0, b = 0;
	switch ((int)hp) {
	case 0: r = c, g = x; break;
	case 1: r = x, g = c; break;
	case 2: g = c, b = x; break;
	case 3: g = x, b = c; break;
	case 4: r = x, b = c; break;
	default: r = c, b = x; break;
	}
	uint32_t R = (uint32_t)lround((r + m) * 255), G = (uint32_t)lround((g + m) * 255), B = (uint32_t)lround((b + m) * 255);
	return snap565(R << 16 | G << 8 | B);
}

/* hsl(h, s, l), darkened a step at a time until its luminance is at most cap: yellows and greens
 * are far brighter than blues at one lightness. */
static uint32_t capped(int h, int s, int l, double cap) {
	uint32_t c = hsl(h, s, l);
	while (l > 0 && luminance(c) > cap) c = hsl(h, s, --l);
	return c;
}

/* The five accent roles for hue h. Hue 215 gives the hand-tuned Blue of the presets. */
static void accent_roles(palette_t *p, bool is_light, int h) {
	int l;
	if (!is_light) {
		for (l = 71; l < 100; l++) { /* light enough to read on surface, not neon */
			p->accent = capped(h, 100, l, 0.55);
			if (palette_contrast(p->accent, p->surface) >= 4.5 && palette_contrast(p->accent, p->bg) >= 4.5) break;
		}
		p->accent_fill = capped(h, 100, 61, 0.42);
		p->accent_pressed = capped(h, 100, 66, 0.48);
		p->accent_chip = hsl(h, 27, 18);
	} else {
		for (l = 39; l > 0; l--) { /* dark enough to read on surface */
			p->accent = hsl(h, 67, l);
			if (palette_contrast(p->accent, p->surface) >= 4.5 && palette_contrast(p->accent, p->bg) >= 4.5) break;
		}
		p->accent_fill = capped(h, 84, 61, 0.42);
		p->accent_pressed = capped(h, 72, 55, 0.34);
		p->accent_chip = hsl(h, 72, 89);
	}
	double press_min = is_light ? 3.0 : 2.8;
	bool white = palette_contrast(PAL_WHITE, p->accent_fill) >= 3.0 && palette_contrast(PAL_WHITE, p->accent_pressed) >= press_min;
	p->on_accent = white ? PAL_WHITE : PAL_BLACK;
	p->second_fill = capped(h + 60, is_light ? 84 : 100, 61, 0.42);
	p->on_second = palette_contrast(PAL_WHITE, p->second_fill) >= 3.0 ? PAL_WHITE : PAL_BLACK;
}

const palette_t *palette_get(appearance_t a, accent_t hue) {
	static palette_t built[2];
	static int made[2] = {-1, -1};
	int i = a == APPEARANCE_LIGHT, h = hue % ACCENT_HUES;
	if (made[i] != h) {
		built[i] = i ? light : dark;
		accent_roles(&built[i], i, h);
		made[i] = h;
	}
	return &built[i];
}

accent_t palette_accent_parse(const char *pref) {
	if (!pref || !*pref) return ACCENT_DEFAULT;
	char *end;
	long v = strtol(pref, &end, 10);
	if (*end == '\0' && v >= 0 && v < ACCENT_HUES) return (accent_t)v;
	for (size_t k = 0; k < sizeof presets / sizeof presets[0]; k++)
		if (strcmp(pref, presets[k].name) == 0) return presets[k].hue;
	return ACCENT_DEFAULT;
}

const char *palette_accent_label(accent_t hue) {
	static const struct {
		int below;
		const char *name;
	} bands[] = {{15, TR_MARK("Red")}, {40, TR_MARK("Orange")}, {65, TR_MARK("Yellow")}, {150, TR_MARK("Green")}, {190, TR_MARK("Teal")}, {245, TR_MARK("Blue")},
		{275, TR_MARK("Violet")}, {315, TR_MARK("Purple")}, {345, TR_MARK("Pink")}, {360, TR_MARK("Red")}};
	int h = hue % ACCENT_HUES;
	for (size_t k = 0; k < sizeof bands / sizeof bands[0]; k++)
		if (h < bands[k].below) return bands[k].name;
	return "Red";
}

appearance_t palette_parse(const char *pref) {
	return pref && strcmp(pref, "light") == 0 ? APPEARANCE_LIGHT : APPEARANCE_DARK;
}

const char *palette_name(appearance_t a) {
	return a == APPEARANCE_LIGHT ? "light" : "dark";
}

bool palette_565_exact(uint32_t rgb) {
	uint32_t r = rgb >> 16 & 0xFF, g = rgb >> 8 & 0xFF, b = rgb & 0xFF;
	uint32_t r5 = r >> 3, g6 = g >> 2, b5 = b >> 3;
	return r == (r5 << 3 | r5 >> 2) && g == (g6 << 2 | g6 >> 4) && b == (b5 << 3 | b5 >> 2);
}

/* sRGB channel (0-255) to linear light. */
static double linear(uint32_t c8) {
	double c = c8 / 255.0;
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

double palette_contrast(uint32_t a, uint32_t b) {
	double la = luminance(a), lb = luminance(b);
	if (la < lb) {
		double t = la;
		la = lb;
		lb = t;
	}
	return (la + 0.05) / (lb + 0.05);
}
