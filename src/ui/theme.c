#include "src/ui/theme.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lvgl_private.h" /* lv_theme_t */
#include "src/ui/fonts/fonts.h"

/* msyh.ttf has Latin Extended, IPA, Greek and Cyrillic but no ideographs;
 * default.otf (Noto Sans S Chinese) has the ideographs but lacks letters
 * such as U+010D; neither has Hangul syllables, which Korean.ttf (NanumGothic
 * Bold, stock's Korean font) does. */
#define DEFAULT_FONTS \
	"/usr/resource/fonts/msyh.ttf:/usr/resource/fonts/default.otf:/usr/resource/fonts/Korean.ttf"
#define MAX_FALLBACKS 8
#define N_FONTS 13

const lv_font_t *type_display = &inter_bold_40;
const lv_font_t *type_title = &inter_semibold_28;
const lv_font_t *type_headline = &inter_semibold_28;
const lv_font_t *type_body = &inter_regular_28;
const lv_font_t *type_secondary = &inter_medium_22;
const lv_font_t *type_caption = &inter_medium_18;
const lv_font_t *type_keys = &kbd_24;
const lv_font_t *type_np_title = &inter_semibold_28;
const lv_font_t *type_np_headline = &inter_semibold_24;
const lv_font_t *type_np_body = &inter_regular_24;
const lv_font_t *type_np_secondary = &inter_regular_20;
const lv_font_t *type_np_caption = &inter_medium_17;
const lv_font_t *type_button = &inter_semibold_26; /* chained below */
const lv_font_t *type_label = &inter_regular_24;   /* chained below */
const lv_font_t *type_hub = &inter_regular_30;    /* fixed English names: no chain */
const lv_font_t *type_status = &inter_regular_24; /* digits and Latin only: no chain */
const lv_font_t *type_strip = &inter_medium_17;   /* ASCII letters only: no chain */

/* Each font that takes a chain: the public pointer, the generated (const)
 * font it copies, and the chain's pixel size. */
static const struct {
	const lv_font_t **out;
	const lv_font_t *src;
	int size;
} chained[N_FONTS] = {
	{&type_display, &inter_bold_40, 40},
	{&type_title, &inter_semibold_28, 28},
	{&type_headline, &inter_semibold_28, 28},
	{&type_body, &inter_regular_28, 28},
	{&type_secondary, &inter_medium_22, 22},
	{&type_caption, &inter_medium_18, 18},
	{&type_button, &inter_semibold_26, 26},
	{&type_label, &inter_regular_24, 24},
	{&type_np_title, &inter_semibold_28, 28},
	{&type_np_headline, &inter_semibold_24, 24},
	{&type_np_body, &inter_regular_24, 24},
	{&type_np_secondary, &inter_regular_20, 20},
	{&type_np_caption, &inter_medium_17, 17},
};

/* The generated structs are const, so each is copied to take a fallback. */
static lv_font_t copies[N_FONTS];
/* The chains, to free on a second theme_init. A font whose size an earlier
 * one already has shares that chain and owns none. */
static lv_font_t *ttf[N_FONTS][MAX_FALLBACKS];

/* Each fallback font (a size of a file) keeps its last glyphs drawn, in LVGL's 4 MiB pool with every object: an
 * ideograph's A8 bitmap is about 0.9 size x size bytes, plus about 200 bytes of buffer header and cache entries (28 px:
 * about 900 bytes; 40 px: 1.6 KB). LVGL's default of 256 a font is about 1.6 MB a file for these 8 sizes, 3.2 MB for a
 * CJK and a Korean library (default.otf and Korean.ttf), more than the pool has free (about 2.1-2.4 MB). These keep
 * what one screen of a size shows (a list's titles and second lines, a box of lyrics: about 130 glyphs at most), so a
 * scroll draws from the cache: about 530 KB a file at most, 1.06 MB for the two. */
static size_t glyph_cache(int size) {
	switch (size) {
	case 28: /* the rows' titles, lyrics, page and sheet titles */
	case 22: /* the rows' second lines */
		return 160;
	case 24: /* the header's labels, Now Playing's lines and its sheets */
	case 18: /* captions */
		return 96;
	default: /* 40 (large titles), 26 (buttons), 20 and 17 (Now Playing's small lines): a few words */
		return 48;
	}
}

/* Each fallback file mapped once, read only, for all its sizes: its pages are the kernel's cache, which it can take back,
 * and a glyph's outline is read in place (a file a size was a seek and a 4 KB refill of stdio's buffer a table). Fonts read
 * them for as long as they live: unmapped after the fonts are gone. */
static struct {
	void *data; /* NULL: not mapped */
	size_t size;
} maps[MAX_FALLBACKS];

static void unmap_fonts(void) {
	for (int k = 0; k < MAX_FALLBACKS; k++) {
		if (maps[k].data) munmap(maps[k].data, maps[k].size);
		maps[k].data = NULL;
	}
}

static void map_font(int k, const char *path) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	struct stat st;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
		void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (p != MAP_FAILED) maps[k].data = p, maps[k].size = (size_t)st.st_size;
	}
	close(fd);
}

/* Ideographs and Hangul stand on a grid: their fonts are not asked for kerning (default.otf's is a walk of its GPOS
 * tables for each new pair). */
static lv_font_kerning_t kerning_of(const char *path) {
	const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
	return strcmp(name, "default.otf") == 0 || strcmp(name, "Korean.ttf") == 0 ? LV_FONT_KERNING_NONE : LV_FONT_KERNING_NORMAL;
}

/* paths[k]'s font at a size, over its mapping (a file that could not be mapped is read as LVGL reads files). */
static lv_font_t *open_font(int k, const char *path, int size) {
	const lv_font_kerning_t kerning = kerning_of(path);
	if (maps[k].data) return lv_tiny_ttf_create_data_ex(maps[k].data, maps[k].size, size, kerning, glyph_cache(size));
	char lvpath[1100]; /* the LVGL stdio filesystem is drive 'A' */
	snprintf(lvpath, sizeof lvpath, "A:%s", path);
	return lv_tiny_ttf_create_file_ex(lvpath, size, kerning, glyph_cache(size));
}

static lv_theme_t no_scroll_theme;

/* The object's first STYLE_CHANGED, which creation sends once its constructors are done. */
static void no_scroll_once(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_target_obj(e);
	lv_obj_remove_event_cb(obj, no_scroll_once);
	lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

/* The theme is applied before the constructors, and lv_obj's constructor sets SCROLLABLE after it, so the
 * flag is cleared at the end of creation instead: a one-shot listener, gone once it has run. */
static void no_scroll_apply(lv_theme_t *th, lv_obj_t *obj) {
	(void)th;
	if (lv_obj_check_type(obj, &lv_label_class) || lv_obj_check_type(obj, &lv_image_class))
		lv_obj_add_event_cb(obj, no_scroll_once, LV_EVENT_STYLE_CHANGED, NULL);
}

void theme_no_scroll_install(void) {
	lv_display_t *disp = lv_display_get_default();
	if (!disp) return;
	lv_theme_t *cur = lv_display_get_theme(disp);
	if (cur == &no_scroll_theme) return;
	if (cur) no_scroll_theme = *cur; /* the fonts and colours the parent's own fields carry */
	no_scroll_theme.parent = cur;
	no_scroll_theme.apply_cb = no_scroll_apply;
	lv_display_set_theme(disp, &no_scroll_theme);
	/* While no screen has children, setting a theme applies it to the bottom layer (screens[0]), which
	 * lv_display_create leaves bare (lv_obj_remove_style_all; its scrollbar mode is not a style): bare again. */
	lv_obj_remove_style_all(lv_display_get_layer_bottom(disp));
}

void theme_init(const char *ttf_paths) {
	if (!ttf_paths)
		ttf_paths = getenv("R1_FONT");
#if defined(R1_TARGET)
	if (!ttf_paths || !*ttf_paths)
		ttf_paths = DEFAULT_FONTS;
#endif

	for (int i = 0; i < N_FONTS; i++) {
		for (int k = 0; k < MAX_FALLBACKS; k++) {
			if (ttf[i][k]) {
				lv_tiny_ttf_destroy(ttf[i][k]);
				ttf[i][k] = NULL;
			}
		}
		copies[i] = *chained[i].src;
		copies[i].fallback = NULL;
		*chained[i].out = &copies[i];
	}
	unmap_fonts();

	if (!ttf_paths || !*ttf_paths)
		return;
	/* Font -> first readable file -> next ... Each file's font for a
	 * size falls back to the next file's, so the chain is built from the
	 * last file back. */
	char list[1024];
	snprintf(list, sizeof list, "%s", ttf_paths);
	char *paths[MAX_FALLBACKS];
	int np = 0;
	for (char *p = list; p && np < MAX_FALLBACKS;) {
		char *colon = strchr(p, ':');
		if (colon) *colon++ = '\0';
		if (*p) {
			if (access(p, R_OK) == 0) {
				map_font(np, p);
				paths[np++] = p;
			} else
				fprintf(stderr, "theme: fallback font %s unreadable, skipped\n", p);
		}
		p = colon;
	}
	for (int i = 0; i < N_FONTS; i++) {
		int same = -1; /* an earlier font of this size: its chain is the same */
		for (int j = 0; j < i && same < 0; j++)
			if (chained[j].size == chained[i].size) same = j;
		if (same >= 0) {
			copies[i].fallback = copies[same].fallback;
			continue;
		}
		lv_font_t *next = NULL;
		for (int k = np - 1; k >= 0; k--) {
			ttf[i][k] = open_font(k, paths[k], chained[i].size);
			if (!ttf[i][k]) {
				if (i == 0)
					fprintf(stderr, "theme: fallback font %s failed to load, skipped\n", paths[k]);
				continue;
			}
			ttf[i][k]->fallback = next;
			next = ttf[i][k];
		}
		copies[i].fallback = next;
	}
}
