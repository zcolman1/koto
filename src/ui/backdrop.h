/* The blurred cover backdrop of the lock screen and Now Playing (spec 6c). */
#ifndef R1_UI_BACKDROP_H
#define R1_UI_BACKDROP_H

#include <stdbool.h>
#include <stdint.h>

/* The blurred 480x800 RGB565 backdrop of the cover with this thumbnail key ("" none). Starts (or keeps) a chunked
 * build; true with *px when ready, false (plain backdrop meanwhile). ready is called once when it finishes.
 * False also means pixels from an earlier true are no longer valid (another cover is being built into the
 * buffer, or it was freed): show the plain backdrop. */
bool backdrop_get(const char *cover_key, const uint16_t **px, void (*ready)(void));
/* The frame of key for the look and ceiling as they are now, at once: the finished one when there is one, else a draft of
 * it (*made), in 2 x 2 blocks over whatever the buffer held, for a look changing under a finger. It shows until
 * backdrop_get, asked for the same key, has built the whole frame over it (ready says so). False: no memory, or the
 * cover's thumbnail is not in yet (backdrop_get then). */
bool backdrop_draft(const char *cover_key, const uint16_t **px, bool *made);
void backdrop_release(void); /* frees the buffer (no cover, library unload) */
/* For ui.c's thumbs ready callback: a build waiting for its 160 px thumbnail tries the cache again. */
void backdrop_art_ready(void);
/* The brightest the frame may be, as WCAG luminance (1 at first: none), so text over it reads with nothing laid under
 * it. A change voids the frame: backdrop_get answers false until it is built again. */
void backdrop_set_ceiling(double max_lum);
/* The cover tint: a colour (0xRRGGBB) from a 160x160 RGB565 thumb with >= 4.5:1 against the brightest of its frame
 * (the frame backdrop_set_look's look makes of it). */
uint32_t backdrop_tint(const uint16_t *thumb160);
/* The same against any frame whose brightest is max_lum (WCAG luminance): the cover's most vivid well-populated hue
 * (white or black for a grey cover), lightened over a dark frame or darkened over a light one until it reads, >= 4.5:1
 * against max_lum. Pure. */
uint32_t backdrop_tint_over(const uint16_t *thumb160, double max_lum);
/* The mini player's strip: a square size x size cover blurred into the 480 x h RGB565 dst, keep_pct percent of it
 * and the rest the colour toward, then anything darker than min_luma (0..63, 0 for none) lifted to it, so dark text
 * stays readable. Whole and at once (a few ms on the R1), for a bar's few rows. Pure. */
void backdrop_strip(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, int min_luma);
/* The same for a taller area (up to 800 rows): the small image a tenth of h high, so the cover keeps its shape. Its
 * WCAG luminance is held between min_lum and max_lum (0 and 1 for none): brighter darkened, its hue kept; darker
 * lifted toward white. Whole and at once: Now Playing's page. Pure. */
void backdrop_page(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum);
/* What backdrop_page_kind lays down before the bounds: the cover blurred (backdrop_page's), the blur in two colours
 * (from the cover's darkest, darkened, to its most vivid, or its lightest when it is all greys), or a mesh: soft round
 * blobs of up to four of the cover's colours at fixed places on the page, its most vivid and most different ones,
 * saturated, then its most common others when those are fewer than three. */
typedef enum { BACKDROP_BLUR, BACKDROP_DUOTONE, BACKDROP_MESH } backdrop_kind_t;
/* How a kind is laid down. The blur's: its box passes and how saturated it is (percent). The duotone's: its contrast, as
 * how light its dark end is (percent of the cover's darkest colour; 60 low, 35, 15 high: lower contrast also brings
 * the dark end toward the bright one). The mesh's: its vivid colours' saturation (percent) and how its blobs blend, 0 (tight: each to its
 * own part) .. 50 .. 100 (wide: run into each other). */
/* grey_floor (WCAG luminance x 10000, 0 for none): a floor for greys above min_lum; a colour is lifted only part of
 * the way to it, the more colourful the less, down to min_lum (light Now Playing: greys stay light, colours show). */
typedef struct {
	int passes, sat_pct, dark_pct, mesh_sat, mesh_blend, grey_floor;
} backdrop_tune_t;
#define BACKDROP_TUNE_NORMAL_PASSES 3
#define BACKDROP_TUNE_NORMAL {BACKDROP_TUNE_NORMAL_PASSES, 100, 35, 170, 50, 0}
/* tune NULL: BACKDROP_TUNE_NORMAL. */
void backdrop_page_kind(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune);
/* Its draft, for a look still changing under a slider: the page in 2 x 2 blocks, a quarter of the upscale, with the night
 * tint in it (scale: nighttint_scales'). */
void backdrop_page_draft(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune, const uint32_t scale[3]);
/* The top rows rows of backdrop_page_kind's h-high page (the mini player matching Now Playing's top edge). Pure. */
void backdrop_page_top(const uint16_t *src, int size, uint16_t *dst, int h, int rows, int keep_pct, uint16_t toward,
	double min_lum, double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune);
/* What backdrop_get builds: the cover's blur, duotone or mesh (kind, tune), keep_pct percent of it and the rest black;
 * or, with rows, no cover: top held to frame row y0, then fading to bottom at row y1 (a gradient; a flat colour when
 * they are the same); or, with mirror, the cover's reflection: the cover fills the frame's width from the top (drawn over
 * the frame, not in it) and under it, from row BACKDROP_MIRROR_Y, is itself upside down, softened and darkened, its greys
 * tinted toward top (the cover's colour, 0 for none). Each is then held under the ceiling and upscaled with the dither. */
enum { BACKDROP_MIRROR_Y = 480 };
typedef struct {
	backdrop_kind_t kind;
	backdrop_tune_t tune;
	int keep_pct;
	bool rows, mirror;
	uint32_t top, bottom; /* 0xRRGGBB */
	int y0, y1;
	int blur; /* mirror's: 0 (its shapes clear) .. 100 (soft colour alone) */
} backdrop_look_t;
/* The lock's blurred cover as it always was. */
#define BACKDROP_LOOK_NORMAL {BACKDROP_BLUR, BACKDROP_TUNE_NORMAL, 45, false, false, 0, 0, 0, 0, 0}
bool backdrop_look_equal(const backdrop_look_t *a, const backdrop_look_t *b);
/* A change voids the frame (as the ceiling's does): backdrop_get answers false until it is built again. */
void backdrop_set_look(const backdrop_look_t *look);
/* The cover's reflection, laid in place over dst: dst is (size + 2 x BACKDROP_REFL_PAD) wide and h rows high (at most
 * size), the background just below the cover's gap. The cover mirrored, its corners rounded to radius, softened (its
 * sides and corners fade into the background over about 18 px), fading in over 12 rows to peak (of 256), then out as
 * the rows left (a fraction) to the power power / 100 (100 to 200), made at half size (it is a blur).
 * Nothing when memory runs out (it takes about 2 x the layer's pixels for a moment). Pure. */
enum { BACKDROP_REFL_PAD = 24, BACKDROP_REFL_GAP = 4 };
void backdrop_reflect(const uint16_t *cover, int size, int radius, uint16_t *dst, int h, int peak, int power);
/* The reflection lying on a floor in front of the upright cover, laid in place over dst: dst is w x h, its top row at
 * the cover's foot, its middle column under the cover's. The whole cover, mirrored, over the first rows rows (at most
 * h), each row wider with its distance from a fixed horizon above the foot (so it may run off dst's sides), and the
 * rows closer together further from the viewer. It starts at once at peak (of 256), sharp where it touches the cover,
 * blurred more further out, and fades as backdrop_reflect's; the cover's shadow over it where it stands; dithered.
 * Nothing when memory runs out. Pure. */
void backdrop_reflect_floor(const uint16_t *cover, int size, int radius, uint16_t *dst, int w, int h, int rows, int peak,
	int power);
/* The small blurred image, 48 x 80: each channel in 1/64 RGB565 levels (red and blue to 31 x 64, green to 63 x 64),
 * so the luminance bounds and the upscale keep gradients smooth; only the upscale's dither makes whole levels. */
enum { BACKDROP_SMALL_W = 48, BACKDROP_SMALL_H = 80 };
typedef struct {
	uint16_t c[3][BACKDROP_SMALL_W * BACKDROP_SMALL_H];
} backdrop_small_t;
/* The pure core, for tests. blur_small: cover-fit, centre, 3 box passes r3, x0.45, held under the ceiling. */
void backdrop_blur_small(const uint16_t *src, int sw, int sh, backdrop_small_t *dst);
/* bilinear: rows row0 .. row0 + rows - 1 of the 480x800 frame dst (the whole frame, not the first row's start) */
void backdrop_upscale(const backdrop_small_t *src, uint16_t *dst, int32_t row0, int32_t rows);

/* backdrop_page_kind in steps, so a page can be built a little at a time: its small image's planes (the kind laid
 * down; returns its height, a tenth of h), then the keep and the luminance bounds over its rows y0..y1, in place, then
 * rows of the h-high page from it (backdrop_upscale_finish). Pure, but for the planes' scratch, used and let go. */
int backdrop_page_planes(const uint16_t *src, int size, backdrop_small_t *dst, int h, backdrop_kind_t kind,
	const backdrop_tune_t *tune);
void backdrop_page_hold(backdrop_small_t *small, int y0, int y1, int keep_pct, uint16_t toward, double min_lum,
	double max_lum);
/* backdrop_page_hold with a grey_floor (WCAG luminance x 10000, 0 for none: backdrop_tune_t). */
void backdrop_page_hold_grey(backdrop_small_t *small, int y0, int y1, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, int grey_floor);
/* backdrop_page_planes a part at a time, each a bounded share of the work (a few rounds of the cover's colours, a band
 * of rows, a blur pass), for a build in slices: begin, then step until it answers true (the planes are made). Its state
 * is its own and the planes are the caller's, so other backdrops may be made between the steps. src is read at every
 * step: it must stay. begin returns sh. */
enum { BACKDROP_SWATCH_N = 40 };
typedef struct {
	const uint16_t *src;
	int size, sh, part;
	backdrop_kind_t kind;
	backdrop_tune_t tune;
	int32_t ctr[6][3], cnt[6], pos[6][2]; /* the swatches' k-means: colours, counts, places */
	uint16_t samp[BACKDROP_SWATCH_N * BACKDROP_SWATCH_N]; /* the cover brought down, n x n: what they are made from */
	int n;
	uint32_t col[4][3];        /* the mesh's colours, or the duotone's two ends */
	int32_t wt[4];             /* the mesh's blobs' weights, of 256 */
	int np;
} backdrop_planes_t;
int backdrop_planes_begin(backdrop_planes_t *j, const uint16_t *src, int size, int sh, backdrop_kind_t kind,
	const backdrop_tune_t *tune);
bool backdrop_planes_step(backdrop_planes_t *j, uint16_t planes[3][BACKDROP_SMALL_W * BACKDROP_SMALL_H]);
/* The small image's height for a page h rows high (backdrop_page_planes'). */
int backdrop_page_sh(int h);
/* What the upscale does to each row before its dither, so a darkening or a tint is as smooth as the blur: the row mixed
 * mix[y] / 1024 of the way toward to (levels x 64, red 0..31 x 64, green 0..63 x 64), then each channel scaled by
 * scale[k] / 4096 (the night tint: 4096 for none). A row mixed all the way (1024) is solid, exactly (the colour as
 * the page shows it). mix NULL: no mix. */
typedef struct {
	const uint16_t *mix; /* per row of the page, of 1024 */
	uint32_t to[3];
	uint32_t scale[3];
	uint16_t solid;
} backdrop_finish_t;
/* Rows row0 .. row0 + rows - 1 of the 480 x h dst from a small image sh rows high (backdrop_page_planes', then held),
 * finished with f (NULL: as backdrop_page_kind's). Pure. */
void backdrop_upscale_finish(const backdrop_small_t *src, int sh, uint16_t *dst, int h, int32_t row0, int32_t rows,
	const backdrop_finish_t *f);
/* The same for a small image whose columns are all alike (each row one colour: a colour's rows): each row worked out
 * for four pixels and repeated, the same pixels as backdrop_upscale_finish's. Pure. */
void backdrop_upscale_flat(const backdrop_small_t *src, int sh, uint16_t *dst, int h, int32_t row0, int32_t rows,
	const backdrop_finish_t *f);

/* The reflection (plain or floor) a part at a time, so it can run between frames without a long stall: begin, then
 * step until it answers true, then end (also safe to call early to cancel and free scratch). cover and dst must stay
 * valid until end. */
typedef struct {
	bool floor;
	const uint16_t *cover;
	uint16_t *dst;
	int size, radius, w, h, rows, peak, power;
	int hw, hh, qw, qh;
	uint16_t *pl;
	int32_t *row, *far;
	int phase, part;
} backdrop_refl_t;
bool backdrop_refl_begin(backdrop_refl_t *j, bool floor, const uint16_t *cover, int size, int radius, uint16_t *dst,
	int w, int h, int rows, int peak, int power);
bool backdrop_refl_step(backdrop_refl_t *j);
void backdrop_refl_end(backdrop_refl_t *j);
/* The reflection laid over and over from one cover, as its settings change: keep makes the cover's layers (most of a
 * reflection's time) for a dst w x h, and draft lays them over dst as begin and step would for those rows, peak and
 * power, in 2 x 2 blocks. end frees them. cover must stay valid until then (the floor's first rows read it). */
bool backdrop_refl_keep(backdrop_refl_t *j, bool floor, const uint16_t *cover, int size, int radius, int w, int h);
void backdrop_refl_draft(backdrop_refl_t *j, uint16_t *dst, int rows, int peak, int power);

/* For tests: the source copy (thumbs_copy by default), and one chunk of the build as its timer runs it (false when
 * nothing is left to build). */
extern bool (*backdrop_copy_fn)(const char *key, int size, uint16_t *px);
bool backdrop_build_step(void);

#endif
