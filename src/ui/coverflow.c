#include "src/ui/coverflow.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/ui/azstrip.h"
#include "src/ui/fastscroll.h"
#include "src/ui/flowdraw.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/overscroll.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"

/* In the body, which begins under the top bar (screen y 122). The labels keep clear of the A-Z strip's (or the
 * fast-scroll bar's) pill on the right, and as far in on the left, so they stay centred under the cover. */
#define LABEL_X (KIT_MARGIN + AZSTRIP_ROWS_W)
#define TITLE_GAP 8 /* the stage's foot to the title */
#define ARTIST_DOWN 36

/* Two layouts: with the mini player's place (artist ends 2 px above it, screen y 706), and without it (Now Playing a
 * swipe away: bigger covers fill the 84 px it leaves). */
#define STAGE_H_MINI 504
#define COVER_MINI 340
#define STAGE_H_BIG 570
#define COVER_BIG 384
#define BAR_THUMB_MIN 48

/* Touch and motion. Places are albums, speeds albums a second. */
#define PX_A_PLACE (FLOW_COVER * 0.4f) /* about the way from the centre to the next cover: the cover keeps under the finger */
#define DRAG_LOCK 10      /* px */
#define SPEED_MS 100      /* a release's speed is the finger's over this long */
#define RESTED_MS 70      /* a finger still for this long at the lift flings nothing */
#define FLICK_MIN 2.5f    /* a release this fast goes on to the next album at least */
#define COAST_S 0.325f    /* a fling runs on for its speed times this */
#define REACH_FROM 8.0f   /* faster, a fling runs further for each album a second more: */
#define REACH_PER 8.0f    /* twice as far at REACH_FROM plus this, three times at twice this */
#define REACH_MAX 5.0f
#define SPRING_FLING 6.0f
#define SPRING_GLIDE 3.0f /* a long throw's spring: as slack as gets there with the release's speed, at most half as fast again */
#define SPRING_LONG 3.2f
#define SPRING_SNAP 14.0f
#define SPRING_MAX 28.0f
#define COAST_NEAR 0.005f  /* a coast this near its end (about a pixel) ... */
#define COAST_SLOW 0.08f   /* ... and slower than this is there */
#define TAP_THROUGH 0.3 /* a press on covers this near their rest is still a tap */

/* Loading: 160 px covers take ~0.42 ms on the UI thread, 220 px ~0.86 ms.
 * Covers above and below (tipped 70° and darkened) and covers flying past use 160 px; the centre's neighbours use
 * 220 px; the centred cover, unless it flies past or the A-Z strip scrubs, is a crisp 1:1 FLOW_COVER (340 or 384 px)
 * texture, which the loader makes from the 400 px thumbnail on its own thread: under a held or slowly dragging finger, and as a fling slows, not only at rest. So
 * are the cover a slow drag brings in next and the one a fling lands on, asked for before they get there. No 64 px
 * reads are queued. */
#define THUMB_HERO FLOW_COVER /* 340 or 384: the loader scales it from the 400 px thumbnail, off the UI thread */
#define THUMB_FULL 220
#define THUMB_MID 160
#define SLOTS_HERO 3      /* THUMB_HERO: the centred cover, the one coming (a drag's next, a fling's landing), the last */
#define SLOTS_FULL 10     /* 220 px: visible neighbours plus fling landing */
#define SLOTS_MID 12      /* 160 px: outer covers and recent history */
#define SLOTS (SLOTS_HERO + SLOTS_FULL + SLOTS_MID)
#define FAST 12.0f        /* faster: 160 px on screen, 220 px for where it lands (a drag is rarely this fast) */
#define LOOKAHEAD_FAST 8  /* covers ahead in a fling's direction to prefetch at 160 px */
#define LOOKAHEAD_DRAG 4  /* covers ahead while dragging */
#define FILL_BUDGET_MS 2.2 /* UI-thread time per 12 ms frame window spent preparing slots */
#define FILL_WINDOW_MS 12
#define HERO_WAIT_MS 2000 /* at rest, the centred cover asks again this long for its sharpest */
#define KEEP_TICK_MS 5000
#define KEEP_TICKS 12     /* a minute out of view */

#define WINDOW (2 * FLOW_REACH + 1)
#define WANT_MAX 48

typedef struct {
	char key[17];
	int size; /* 0: empty */
	int cap;  /* max pixel side mem holds (THUMB_HERO, THUMB_FULL or THUMB_MID) */
	int warmth;
	uint8_t pin; /* 2: actively wants this tier; 1: visible at lower tier; 0: inactive */
	uint32_t used;
	uint16_t *mem;
	flow_tex_t tex;
} slot_t;

typedef struct {
	int32_t y;
	uint32_t t;
} sample_t;

/* What the wanted covers follow from (fill): while it stays the same a move wants the same covers. */
typedef struct {
	bool valid, fast, scrubbing, resting, coasting;
	int dir;
	long mid, goal;
} want_key_t;

static struct {
	const coverflow_ops_t *ops;
	lv_obj_t *body, *stage, *title, *artist;
	bool laid, big; /* big: without the mini player's place */
	fastscroll_t *bar; /* the fast-scroll bar, where the page's A-Z strip is not */
	lv_image_dsc_t dsc;
	uint16_t *px, *scratch;
	bool dirty;
	bool hide_center; /* omits the centred cover during a hero-morph snapshot */
	size_t count;
	double pos;

	slot_t slot[SLOTS];
	uint32_t pass, fill_tick;
	want_key_t filled; /* what the last fill was for; valid: false makes the next move fill */
	double fill_ms;
	uint32_t hero_wait; /* when the centred cover at rest began waiting for its sharpest (| 1), 0 for none */
	lv_timer_t *fill_timer, *keep_timer;
	int hidden_ticks;

	/* a press */
	bool down, dragging, spent; /* spent: no tap */
	lv_point_t from;
	double from_pos;
	sample_t sample[8];
	int nsample;

	/* a coast */
	bool coasting;
	double target, coast_d;
	float coast_v, coast_w, speed;
	uint32_t coast_t0;

	bool letters_on;
	bool bar_shown, bar_down, bar_fast;
	int bar_dir;
	int32_t bar_grab, bar_y, bar_len;
	long shown; /* the album the labels name; -1: none */
	int log;
} f;

/* ---- the covers' memory ------------------------------------------------- */

static bool in_view(void) {
	for (lv_obj_t *o = f.body; o; o = lv_obj_get_parent(o))
		if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
	return true;
}

static void release_all(void) {
	if (f.keep_timer) lv_timer_pause(f.keep_timer);
	for (int i = 0; i < SLOTS; i++) free(f.slot[i].mem);
	memset(f.slot, 0, sizeof f.slot);
	f.filled.valid = false;
	lv_image_set_src(f.stage, NULL);
	lv_image_cache_drop(&f.dsc);
	free(f.px);
	free(f.scratch);
	f.px = f.scratch = NULL;
}

static void on_keep(lv_timer_t *t) {
	(void)t;
	if (in_view()) {
		f.hidden_ticks = 0;
	} else if (++f.hidden_ticks >= KEEP_TICKS) {
		release_all();
	}
}

static bool memory(void) {
	if (f.px) return true;
	f.px = calloc(FLOW_W * FLOW_H, sizeof *f.px);
	f.scratch = malloc(FLOW_COVER * FLOW_COVER * sizeof *f.scratch);
	if (!f.px || !f.scratch) {
		free(f.px);
		free(f.scratch);
		f.px = f.scratch = NULL;
		return false;
	}
	f.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
	f.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
	f.dsc.header.w = FLOW_W;
	f.dsc.header.h = FLOW_H;
	f.dsc.header.stride = FLOW_W * 2;
	f.dsc.data_size = FLOW_W * FLOW_H * 2;
	f.dsc.data = (const uint8_t *)f.px;
	lv_image_set_src(f.stage, &f.dsc);
	f.hidden_ticks = 0;
	lv_timer_resume(f.keep_timer);
	return true;
}

static slot_t *find(const char *key) {
	for (int i = 0; i < SLOTS; i++)
		if (f.slot[i].size && strcmp(f.slot[i].key, key) == 0) return &f.slot[i];
	return NULL;
}

static bool ready(const slot_t *s, int size) {
	return s && s->size >= size && s->warmth == nighttint_warmth();
}

static int slot_cap(int idx) {
	return idx < SLOTS_HERO ? THUMB_HERO : idx < SLOTS_HERO + SLOTS_FULL ? THUMB_FULL : THUMB_MID;
}

static slot_t *pick_slot(int lo, int hi, uint8_t max_pin) {
	slot_t *s = NULL;
	for (int i = lo; i < hi; i++) {
		slot_t *c = &f.slot[i];
		uint8_t p = c->size && c->used == f.pass ? c->pin : 0;
		if (p > max_pin) continue;
		if (!s || (s->size && (!c->size || c->used < s->used))) s = c;
	}
	return s;
}

/* Prepares px (size x size) into key's slot of that tier. A copy of a lower tier stays where it is, so when the sharper
 * one's slot goes to another cover this one is drawn from it, not as a colour for the frames until it comes in again. */
static bool keep_px(const char *key, int size, const uint16_t *px) {
	slot_t *old = find(key);
	slot_t *s = old && old->cap >= size ? old : NULL;
	if (!s) {
		int lo = size == THUMB_HERO ? 0 : size == THUMB_FULL ? SLOTS_HERO : SLOTS_HERO + SLOTS_FULL;
		int hi = size == THUMB_HERO ? SLOTS_HERO : size == THUMB_FULL ? SLOTS_HERO + SLOTS_FULL : SLOTS;
		s = pick_slot(lo, hi, 0);
		if (!s && size == THUMB_MID) s = pick_slot(SLOTS_HERO, SLOTS_HERO + SLOTS_FULL, 0);
		if (!s) s = pick_slot(lo, hi, 1); /* evict a visible cover that only needed a smaller tier */
		if (!s) return false;
	}
	int cap = slot_cap((int)(s - f.slot));
	if (!s->mem) s->mem = malloc(flow_tex_bytes(cap));
	if (!s->mem) return false;
	s->cap = cap;
	const uint16_t *src = px;
	if (nighttint_warmth() != 0) {
		if (src != f.scratch) memcpy(f.scratch, src, (size_t)size * (size_t)size * sizeof *src);
		nighttint_buf(f.scratch, size, size, size);
		src = f.scratch;
	}
	flow_tex_make(&s->tex, src, size, s->mem);
	snprintf(s->key, sizeof s->key, "%s", key);
	s->size = size;
	s->warmth = nighttint_warmth();
	s->used = f.pass;
	s->pin = 2;
	return true;
}

/* ---- drawing ------------------------------------------------------------ */

static long centre(void) {
	long i = lround(f.pos);
	return i < 0 ? 0 : f.count && i >= (long)f.count ? (long)f.count - 1 : i;
}

static void changed(void) {
	f.dirty = true;
	lv_image_cache_drop(&f.dsc);
	lv_obj_invalidate(f.stage);
}

static double clock_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static void render(void) {
	flow_card_t card[WINDOW] = {0};
	flow_tex_t flat[WINDOW];
	uint16_t colour[WINDOW];
	int n = 0, small = 0, bare = 0, seen_bare = 0, mid_px = 0;
	long mid = centre();
	double t0 = f.log ? clock_ms() : 0;
	for (long i = mid - FLOW_REACH; i <= mid + FLOW_REACH; i++) {
		lib_album_t a;
		if (i < 0 || i >= (long)f.count || !f.ops->album((size_t)i, &a)) continue;
		const slot_t *s = a.cover[0] ? find(a.cover) : NULL;
		if (s) {
			card[n].tex = &s->tex;
			small += s->size < THUMB_FULL;
			if (i == mid) mid_px = s->size;
		} else {
			colour[n] = nighttint_px(a.cover[0] && a.color ? a.color : style_rgb(ROLE_PRESSED));
			flow_tex_flat(&flat[n], &colour[n]);
			card[n].tex = &flat[n];
			bare += a.cover[0] != '\0';
			seen_bare += a.cover[0] != '\0' && fabs((double)i - f.pos) < FLOW_REACH - 0.5; /* the last out is out of sight */
		}
		card[n].p = (float)((double)i - f.pos);
		card[n].hidden = f.hide_center && i == mid;
		n++;
	}
	flow_draw(f.px, card, n, nighttint_px(style_rgb(ROLE_BG)));
	/* R1_FRAMELOG=1: C <place> <draw ms> <covers drawn at 160 px> <covers drawn as a colour> <the centred one's px>
	 * <covers in sight drawn as a colour> */
	if (f.log) printf("C %.3f %.1f %d %d %d %d\n", f.pos, clock_ms() - t0, small, bare, mid_px, seen_bare);
}

static bool key_at(long i, char key[17]);

static void on_draw(lv_event_t *e) {
	(void)e;
	/* Seen again (back from an album, say) at rest with the centred cover short of its sharpest: the fill that would
	 * have asked for it gave way to the page's slide, and the page's show asks nothing while the place is the same. */
	char key[17];
	if (f.px && f.count && lv_timer_get_paused(f.fill_timer) && !f.coasting && !f.down && !f.bar_down &&
		key_at(centre(), key) && !ready(find(key), THUMB_HERO) && !thumbs_failed(key, THUMB_HERO))
		lv_timer_resume(f.fill_timer);
	if (!f.dirty || !f.px) return;
	f.dirty = false;
	render();
}

static void update_labels(void) {
	long i = f.count ? centre() : -1;
	if (i == f.shown) return;
	f.shown = i;
	lib_album_t a;
	bool ok = i >= 0 && f.ops->album((size_t)i, &a);
	lv_label_set_text(f.title, ok ? a.title : "");
	lv_label_set_text(f.artist, ok ? a.artist : "");
}

/* ---- loading ------------------------------------------------------------ */

static bool key_at(long i, char key[17]) {
	lib_album_t a;
	if (i < 0 || i >= (long)f.count || !f.ops->album((size_t)i, &a) || !a.cover[0]) return false;
	memcpy(key, a.cover, 17);
	return true;
}

typedef struct {
	char key[17];
	int size; /* THUMB_FULL or THUMB_MID */
	bool pin; /* keep in f.slot[]; false: prefetch into thumbcache only */
} want_t;

static void add_want(want_t *list, int *nw, long idx, int size, bool pin) {
	char key[17];
	if (!key_at(idx, key)) return;
	for (int i = 0; i < *nw; i++) {
		if (strcmp(list[i].key, key) == 0) {
			if (size > list[i].size) list[i].size = size;
			if (pin) list[i].pin = true;
			return;
		}
	}
	if (*nw >= WANT_MAX) return;
	memcpy(list[*nw].key, key, 17);
	list[*nw].size = size;
	list[*nw].pin = pin;
	(*nw)++;
}

static want_key_t want_key(void) {
	want_key_t k = {.valid = true, .mid = centre(), .scrubbing = f.bar_down, .coasting = f.coasting};
	k.goal = f.coasting ? lround(f.target) : k.mid;
	k.fast = fabsf(f.speed) > FAST || (f.bar_down && f.bar_fast);
	k.resting = !f.coasting && !f.down && !k.scrubbing && !nav_is_moving();
	k.dir = f.coasting ? (f.target > f.pos ? 1 : f.target < f.pos ? -1 : 0)
			: f.bar_down ? f.bar_dir
						 : (f.speed > 0.5f ? 1 : f.speed < -0.5f ? -1 : 0);
	return k;
}

static bool want_same(const want_key_t *a, const want_key_t *b) {
	return a->valid && b->valid && a->mid == b->mid && a->goal == b->goal && a->dir == b->dir && a->fast == b->fast &&
	       a->scrubbing == b->scrubbing && a->resting == b->resting && a->coasting == b->coasting;
}

/* Brings in what shows (160 px for side and fast-moving covers, 220 px for the centre's immediate neighbours, and
 * FLOW_COVER px from 400 px for the centred cover, a slow drag's next one and a fling's landing), plus directional lookahead
 * into thumbcache so incoming covers are decoded before they enter the stage. The loader takes the newest request first, so
 * what is wanted soonest is asked for last. */
static void fill(void) {
	if (!f.count || !in_view() || !memory()) return;
	f.pass++;
	f.filled = want_key();
	const long mid = f.filled.mid, goal = f.filled.goal;
	const bool scrubbing = f.filled.scrubbing, fast = f.filled.fast, resting = f.filled.resting, moving = nav_is_moving();
	const int dir = f.filled.dir;
	int lead = dir ? dir : 1;

	want_t list[WANT_MAX];
	int nw = 0;
	/* 1. Visible covers, centre outward (ahead side first when moving). */
	add_want(list, &nw, mid, fast ? THUMB_MID : scrubbing ? THUMB_FULL : THUMB_HERO, true);
	for (int d = 1; d <= FLOW_REACH; d++) {
		int sz = (!fast && !scrubbing && d <= 1) ? THUMB_FULL : THUMB_MID;
		add_want(list, &nw, mid + (long)lead * d, sz, true);
		add_want(list, &nw, mid - (long)lead * d, sz, true);
	}
	/* 2. Fling landing centre at its sharpest + immediate neighbours at 220 px, pinned. */
	if (f.coasting) {
		add_want(list, &nw, goal, THUMB_HERO, true);
		add_want(list, &nw, goal + lead, THUMB_FULL, true);
		add_want(list, &nw, goal - lead, THUMB_FULL, true);
	}
	/* 3. Lookahead in travel direction, prefetched into thumbcache at 160 px; a drag's next cover in at 220 px already,
	 * so it is sharp when it comes in next to the centre. */
	if (dir) {
		if (!fast && !scrubbing) {
			if (!f.coasting) add_want(list, &nw, mid + dir, THUMB_HERO, true); /* the next centre */
			add_want(list, &nw, mid + 2L * dir, THUMB_FULL, true);
		}
		int ahead = fast ? LOOKAHEAD_FAST : LOOKAHEAD_DRAG;
		for (int d = FLOW_REACH + 1; d <= FLOW_REACH + ahead; d++) {
			long idx = mid + (long)dir * d;
			if (f.coasting && (dir > 0 ? idx > goal + FLOW_REACH : idx < goal - FLOW_REACH)) break;
			add_want(list, &nw, idx, THUMB_MID, false);
		}
	}
	/* 4. Fling landing outer sides, prefetched into thumbcache at 160 px. */
	if (f.coasting) {
		for (int d = 2; d <= FLOW_REACH; d++) {
			add_want(list, &nw, goal + (long)lead * d, THUMB_MID, false);
			add_want(list, &nw, goal - (long)lead * d, THUMB_MID, false);
		}
	}

	/* Pin all active slots first so preparing new ones cannot evict them; a wanted cover's lower copies are kept as
	 * recent, the last to go, so it has one to fall back on. */
	for (int k = 0; k < nw; k++) {
		if (!list[k].pin) continue;
		slot_t *s = find(list[k].key);
		if (!s) continue;
		s->used = f.pass;
		s->pin = list[k].size >= s->cap ? 2 : 1;
		for (int i = (int)(s - f.slot) + 1; i < SLOTS; i++)
			if (f.slot[i].size && strcmp(f.slot[i].key, s->key) == 0) {
				f.slot[i].used = f.pass;
				f.slot[i].pin = 0;
			}
	}

	bool more = false, drew = false;
	if (!moving) {
		uint32_t now = lv_tick_get();
		if (now - f.fill_tick >= FILL_WINDOW_MS) {
			f.fill_tick = now;
			f.fill_ms = 0;
		}
		for (int k = 0; k < nw; k++) {
			if (!list[k].pin) continue;
			slot_t *cur = find(list[k].key);
			int want = list[k].size;
			if (ready(cur, want)) continue;
			int take = want;
			const uint16_t *px = thumbs_cached(list[k].key, want);
			if (!px && want == THUMB_HERO && !ready(cur, THUMB_FULL)) {
				px = thumbs_cached(list[k].key, THUMB_FULL);
				take = THUMB_FULL;
			}
			if (!px && want > THUMB_MID && !ready(cur, THUMB_MID)) {
				px = thumbs_cached(list[k].key, THUMB_MID);
				take = THUMB_MID;
			}
			if (!px) continue;
			if (f.fill_ms >= FILL_BUDGET_MS) {
				more = true;
				break;
			}
			double t0 = clock_ms();
			if (keep_px(list[k].key, take, px)) drew = true;
			f.fill_ms += clock_ms() - t0;
			/* R1_FRAMELOG=1: H <ms preparing a hero cover on the UI thread> */
			if (f.log && take == THUMB_HERO) printf("H %.1f\n", clock_ms() - t0);
		}
	} else {
		more = true; /* again once the page is still: at rest the centred cover wants its sharpest, which this did not ask */
	}

	/* Queue missing covers in reverse priority order so list[0] loads first. */
	for (int k = nw; k-- > 0;) {
		const slot_t *cur = find(list[k].key);
		if (list[k].pin && ready(cur, list[k].size)) continue;
		if (!thumbs_failed(list[k].key, list[k].size)) thumbs_prefetch(list[k].key, list[k].size);
		/* The centred cover short of 220 px (it came in at 160 px in a fling): 220 px first, newest, while its sharpest
		 * is read, and in its place if that cannot be. */
		if (list[k].size == THUMB_HERO && !ready(cur, THUMB_FULL) && !thumbs_failed(list[k].key, THUMB_FULL))
			thumbs_prefetch(list[k].key, THUMB_FULL);
	}

	/* At rest the centred cover asks again until it has its sharpest: a load dropped from the loader's queue, or one
	 * that ran out of memory, brings no ready call, and the fill that asked was the last. */
	char key[17];
	if (resting && !moving && key_at(mid, key) && !ready(find(key), THUMB_HERO) && !thumbs_failed(key, THUMB_HERO)) {
		if (!f.hero_wait) f.hero_wait = lv_tick_get() | 1;
		if (lv_tick_elaps(f.hero_wait) < HERO_WAIT_MS) more = true;
	} else {
		f.hero_wait = 0;
	}

	if (drew) changed();
	if (more) lv_timer_resume(f.fill_timer);
	else lv_timer_pause(f.fill_timer);
}

static void on_fill(lv_timer_t *t) {
	if (!in_view()) {
		lv_timer_pause(t);
		return;
	}
	if (nav_is_moving()) { /* the page slides: wait, asking nothing of the loader, for it to stop (or the want to change) */
		const want_key_t now = want_key();
		if (want_same(&now, &f.filled)) return;
	}
	fill();
}

static void update_bar(void) {
	if (!f.bar || !f.bar_shown) return;
	int32_t track = fastscroll_track_h(f.bar);
	int32_t len = (int32_t)((size_t)track * WINDOW / f.count);
	if (len < BAR_THUMB_MIN) len = BAR_THUMB_MIN;
	if (len > track) len = track;
	double frac = f.pos / (double)(f.count - 1);
	if (frac < 0) frac = 0;
	if (frac > 1) frac = 1;
	f.bar_y = (int32_t)lround(frac * (double)(track - len));
	f.bar_len = len;
	fastscroll_set_thumb(f.bar, f.bar_y, len);
}

/* The covers wanted change only with the centre, the speed's band and the kind of motion, and a fill asks the loader
 * (its lock) for each one missing: not on every frame. What comes in meanwhile brings its own fill
 * (coverflow_art_ready), and what one fill had no time for the fill timer takes up. */
static void move_to(double pos) {
	f.pos = pos;
	changed();
	update_labels();
	update_bar();
	const want_key_t now = want_key();
	if (!want_same(&now, &f.filled)) fill();
}

/* ---- motion ------------------------------------------------------------- */

static void coast_step(void *var, int32_t v);

static void stop(void) {
	lv_anim_delete(&f, coast_step);
	f.coasting = false;
	f.speed = 0;
}

/* A critically damped spring from the release's place and speed to the album it lands on. */
static void coast_step(void *var, int32_t v) {
	(void)var;
	(void)v;
	if (!f.coasting) return;
	if (!in_view()) { /* left meanwhile: it is there when next seen */
		f.pos = f.target;
		stop();
		return;
	}
	float t = (float)(lv_tick_get() - f.coast_t0) / 1000.0f, e = expf(-f.coast_w * t);
	float b = f.coast_v + f.coast_w * (float)f.coast_d;
	float off = ((float)f.coast_d + b * t) * e;
	f.speed = (b - f.coast_w * ((float)f.coast_d + b * t)) * e;
	if (fabsf(off) < COAST_NEAR && fabsf(f.speed) < COAST_SLOW) {
		double to = f.target;
		stop();
		move_to(to);
		return;
	}
	move_to(f.target + off);
}

static void coast(double target, float v, float w) {
	stop();
	if (!f.count) return;
	double last = (double)(f.count - 1);
	f.target = target < 0 ? 0 : target > last ? last : target;
	f.coast_d = f.pos - f.target;
	if (fabs(f.coast_d) < 0.002 && fabsf(v) < 0.05f) {
		move_to(f.target);
		return;
	}
	f.coast_v = f.speed = v;
	f.coast_w = w;
	f.coast_t0 = lv_tick_get();
	f.coasting = true;
	/* Give the landing cover the time until the first animation tick, while the loader would
	 * otherwise still be working through the drag's lookahead. fill() pins it from then on. */
	char key[17];
	if (key_at(lround(f.target), key) && !ready(find(key), THUMB_HERO)) thumbs_prefetch(key, THUMB_HERO);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &f);
	lv_anim_set_exec_cb(&a, coast_step);
	/* Only a clock: the step reads the time itself. exec runs for a new value only, and a path has 1024 steps in
	 * all, so it is a second over and over: a longer one would tick every few frames. */
	lv_anim_set_values(&a, 0, 1000);
	lv_anim_set_duration(&a, 1000);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_set_early_apply(&a, false); /* the place at 0 ms is on the stage already */
	lv_anim_start(&a);
}

static void let_go(float v) {
	if (fabsf(v) < FLICK_MIN) {
		coast(lround(f.pos), v, SPRING_SNAP);
		return;
	}
	float reach = 1.0f + fmaxf(0, fabsf(v) - REACH_FROM) / REACH_PER;
	double to = lround(f.pos + (double)(v * COAST_S * fminf(reach, REACH_MAX)));
	if (v > 0) to = fmax(to, floor(f.pos) + 1);
	else to = fmin(to, ceil(f.pos) - 1);
	to = fmin(fmax(to, 0), (double)(f.count - 1));
	double ahead = (to - f.pos) * (v > 0 ? 1 : -1);
	/* At least speed over distance, or it overshoots; flung on out past an end, the stiffest. Short of that a spring
	 * stiff enough to end soon, but a long throw's slacker, or it would race off far faster than the finger went. */
	float w = ahead > 0 ? fabsf(v) / (float)ahead : SPRING_MAX;
	if (w < SPRING_FLING) w = fmaxf(fminf(SPRING_FLING, SPRING_GLIDE * fabsf(v) / (float)ahead), SPRING_LONG);
	coast(to, v, w > SPRING_MAX ? SPRING_MAX : w);
}

/* ---- touch -------------------------------------------------------------- */

static double dragged_to(int32_t y) {
	double to = f.from_pos - (double)(y - f.from.y) / PX_A_PLACE, last = (double)(f.count - 1);
	if (to < 0) to = -overscroll_band((float)-to * PX_A_PLACE, PX_A_PLACE) / PX_A_PLACE;
	else if (to > last) to = last + overscroll_band((float)(to - last) * PX_A_PLACE, PX_A_PLACE) / PX_A_PLACE;
	return to;
}

static void sample(int32_t y, uint32_t t) {
	const int max = (int)(sizeof f.sample / sizeof *f.sample);
	if (f.nsample && f.sample[f.nsample - 1].y == y) return;
	if (f.nsample == max) memmove(f.sample, f.sample + 1, (size_t)(--f.nsample) * sizeof *f.sample);
	f.sample[f.nsample++] = (sample_t){y, t};
}

static float finger_speed(uint32_t now) {
	if (f.nsample < 2 || now - f.sample[f.nsample - 1].t > RESTED_MS) return 0;
	int first = f.nsample - 1;
	while (first > 0 && now - f.sample[first - 1].t <= SPEED_MS) first--;
	if (first == f.nsample - 1) first--; /* one report in that time: from the one before */
	uint32_t dt = f.sample[f.nsample - 1].t - f.sample[first].t;
	return dt ? -(float)(f.sample[f.nsample - 1].y - f.sample[first].y) / PX_A_PLACE * 1000.0f / (float)dt : 0;
}

/* The album whose cover is at the screen point, or -1. */
static long album_at(const lv_point_t *p) {
	flow_card_t card[WINDOW];
	long index[WINDOW], mid = centre();
	int n = 0;
	for (long i = mid - FLOW_REACH; i <= mid + FLOW_REACH; i++) {
		if (i < 0 || i >= (long)f.count) continue;
		card[n] = (flow_card_t){.p = (float)((double)i - f.pos)};
		index[n++] = i;
	}
	lv_area_t a;
	lv_obj_get_coords(f.stage, &a);
	int hit = flow_hit(card, n, p->x - a.x1, p->y - a.y1);
	return hit < 0 ? -1 : index[hit];
}

static void on_stage(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *in = lv_indev_active();
	lv_point_t p = f.from;
	if (in) lv_indev_get_point(in, &p);
	uint32_t now = lv_tick_get();

	if (code == LV_EVENT_PRESSED) {
		if (!f.count) return;
		bool was_fast = fabsf(f.speed) > FAST;
		f.spent = f.coasting && fabs(f.target - f.pos) > TAP_THROUGH; /* it only stops them */
		stop();
		if (was_fast) fill(); /* caught mid-fling: upgrade centre and neighbours to 220 px */
		f.down = true;
		f.dragging = false;
		f.from = p;
		f.from_pos = f.pos;
		/* Caught past an end: the pull that shows as much, so the cover does not jump under the finger. */
		double last = (double)(f.count - 1);
		if (f.pos < 0) f.from_pos = -overscroll_unband((float)-f.pos * PX_A_PLACE, PX_A_PLACE) / PX_A_PLACE;
		else if (f.pos > last) f.from_pos = last + overscroll_unband((float)(f.pos - last) * PX_A_PLACE, PX_A_PLACE) / PX_A_PLACE;
		f.nsample = 0;
		sample(p.y, now);
		return;
	}
	if (!f.down) return;
	if (code == LV_EVENT_PRESSING) {
		int32_t dx = p.x - f.from.x, dy = p.y - f.from.y;
		if (abs(dx) > 16) f.spent = true; /* sideways: the page's swipe back takes it */
		if (!f.dragging && abs(dy) >= DRAG_LOCK) f.dragging = f.spent = true;
		sample(p.y, now);
		if (!f.dragging) return;
		bool was_fast = fabsf(f.speed) > FAST;
		f.speed = finger_speed(now); /* 0 once it rests: then every cover comes in */
		double to = dragged_to(p.y);
		if (to != f.pos) move_to(to);
		else if (was_fast && fabsf(f.speed) <= FAST) fill();
	} else if (code == LV_EVENT_LONG_PRESSED) {
		if (f.spent) return;
		long i = album_at(&p);
		if (i < 0 || i != centre()) return;
		f.spent = true;
		f.down = false;
		coast(i, 0, SPRING_SNAP);
		f.ops->menu((size_t)i);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		bool was_dragging = f.dragging;
		f.down = false;
		f.dragging = false;
		if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
			if (f.count && (was_dragging || f.pos != (double)centre())) coast(lround(f.pos), 0, SPRING_SNAP);
		} else if (was_dragging) {
			sample(p.y, now);
			let_go(finger_speed(now));
		} else {
			long i = f.spent ? -1 : album_at(&p);
			if (i >= 0 && i == centre() && fabs((double)i - f.pos) < TAP_THROUGH) {
				move_to((double)i);
				f.ops->open((size_t)i);
			} else {
				coast(i >= 0 ? i : lround(f.pos), 0, SPRING_SNAP);
			}
		}
	}
}

static void end_bar(bool snap) {
	if (!f.bar_down) return;
	f.bar_down = false;
	f.bar_fast = false;
	f.bar_dir = 0;
	if (f.bar) fastscroll_set_bubble(f.bar, NULL);
	if (snap && f.count) coast(lround(f.pos), 0, SPRING_SNAP);
	else fill(); /* covers at full size again, now the scrub is over */
}

/* The fast-scroll bar's drag (y in its track): the thumb held where the finger took it, else centred under it. */
static void on_bar(void *ud, int32_t y, fastscroll_phase_t phase) {
	(void)ud;
	if (phase == FASTSCROLL_CANCEL) {
		end_bar(true);
		return;
	}
	if (f.count <= 1 || !in_view()) return;
	if (phase == FASTSCROLL_PRESS) {
		stop();
		f.bar_down = true;
		f.bar_fast = false;
		f.bar_dir = 0;
		f.bar_grab = y >= f.bar_y && y < f.bar_y + f.bar_len ? y - f.bar_y : f.bar_len / 2;
	}
	if (!f.bar_down) return;
	int32_t travel = fastscroll_track_h(f.bar) - f.bar_len;
	double frac = travel > 0 ? (double)(y - f.bar_grab) / (double)travel : 0;
	if (frac < 0) frac = 0;
	if (frac > 1) frac = 1;
	double to = frac * (double)(f.count - 1);
	double delta = to - f.pos;
	if (fabs(delta) > 0.05) f.bar_dir = delta > 0 ? 1 : -1;
	f.bar_fast = fabs(delta) > 1.5;
	if (to != f.pos) move_to(to);
	if (phase == FASTSCROLL_RELEASE) {
		end_bar(true);
		return;
	}
	char text[64] = "";
	if (f.ops->label) f.ops->label((size_t)centre(), text, sizeof text);
	fastscroll_set_bubble(f.bar, text[0] ? text : NULL);
}

/* The bar shows where the page's A-Z strip does not, for more than one album. */
static void update_nav_bar(void) {
	if (!f.bar) return;
	bool on = !f.letters_on && f.count > 1;
	if (!on) end_bar(false);
	if (on == f.bar_shown) return;
	f.bar_shown = on;
	if (on) fastscroll_layout(f.bar, false);
	fastscroll_set_shown(f.bar, on);
	update_bar();
}

/* ---- the view ----------------------------------------------------------- */

void coverflow_set_count(size_t n) {
	f.count = n;
	f.filled.valid = false;
	f.shown = -2; /* other albums may be at the same places */
	lv_obj_t *part[] = {f.stage, f.title, f.artist};
	for (size_t i = 0; i < sizeof part / sizeof *part; i++)
		if (n) lv_obj_remove_flag(part[i], LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(part[i], LV_OBJ_FLAG_HIDDEN);
	if (!n) {
		stop();
		f.down = false;
		f.dragging = false;
		end_bar(false);
		update_nav_bar();
		update_labels();
		return;
	}
	double last = (double)(n - 1);
	if (f.coasting && f.target > last) stop();
	if (f.pos > last) f.pos = last;
	update_nav_bar();
	if (!in_view()) return;
	if (memory()) changed();
	update_labels();
	fill();
}

static void load_centre(void) {
	char key[17];
	f.pass++;
	if (key_at(centre(), key) && !ready(find(key), THUMB_FULL) && thumbs_load_now(key, THUMB_FULL, f.scratch))
		keep_px(key, THUMB_FULL, f.scratch);
}

void coverflow_show(void) {
	if (!f.count || f.px || !memory()) return;
	load_centre();
	changed();
	update_labels();
	fill();
	lv_timer_resume(f.fill_timer);
}

void coverflow_scroll_to(size_t index) {
	if (!f.count) return;
	if (index >= f.count) index = f.count - 1;
	stop();
	f.down = false;
	f.pos = (double)index;
	f.filled.valid = false;
	f.shown = -2;
	if (memory()) load_centre();
	move_to(f.pos);
	lv_timer_resume(f.fill_timer); /* the rest after the page's slide */
}

size_t coverflow_index(void) {
	if (!f.count) return 0;
	long i = f.coasting ? lround(f.target) : centre();
	return (size_t)i;
}

void coverflow_set_letters(bool on) {
	f.letters_on = on;
	update_nav_bar();
}

void coverflow_art_ready(void) {
	fill();
}

bool coverflow_owns_touch(int32_t x, int32_t y) {
	if (!f.count || !f.bar || !f.bar_shown || !in_view()) return false;
	lv_obj_t *col = fastscroll_obj(f.bar);
	if (lv_obj_has_flag(col, LV_OBJ_FLAG_HIDDEN)) return false;
	lv_area_t a;
	lv_obj_get_coords(col, &a);
	return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

bool coverflow_center_area(lv_area_t *out) {
	if (!f.stage || !f.count || !in_view()) return false;
	lv_area_t st;
	lv_obj_get_coords(f.stage, &st);
	int32_t x = st.x1 + (FLOW_W - FLOW_COVER) / 2; /* as flowdraw centres it */
	int32_t y = st.y1 + FLOW_CENTRE_Y - FLOW_COVER / 2;
	*out = (lv_area_t){x, y, x + FLOW_COVER - 1, y + FLOW_COVER - 1};
	return true;
}

void coverflow_set_center_hidden(bool hidden) {
	if (f.hide_center == hidden) return;
	f.hide_center = hidden;
	if (f.px) changed();
}

/* The appearance, accent or warmth: the covers of another warmth are made again. */
static void on_style(void) {
	if (!f.px) return;
	changed();
	if (!in_view()) return;
	lv_timer_resume(f.fill_timer);
}

/* The layout for the mini player's place, or its absence: the stage, the labels under it, the covers made again at
 * the centred cover's size. */
static void lay_out(void) {
	bool big = kit_content_bottom() > KIT_CONTENT_BOTTOM;
	if (f.laid && big == f.big) return;
	f.laid = true;
	f.big = big;
	if (f.px) release_all(); /* the stage's and the centred cover's size */
	flow_set_layout(big ? STAGE_H_BIG : STAGE_H_MINI, big ? COVER_BIG : COVER_MINI);
	lv_obj_set_size(f.stage, FLOW_W, FLOW_H);
	lv_obj_set_y(f.title, FLOW_H + TITLE_GAP);
	lv_obj_set_y(f.artist, FLOW_H + TITLE_GAP + ARTIST_DOWN);
	if (f.bar && f.bar_shown) {
		fastscroll_layout(f.bar, false);
		update_bar();
	}
	if (!f.count || !in_view() || !memory()) return;
	changed();
	fill();
}

void coverflow_place_changed(void) {
	if (f.stage) lay_out();
}

static lv_obj_t *line(lv_obj_t *body, int32_t y, const lv_font_t *font, role_t role) {
	lv_obj_t *l = lv_label_create(body);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(l, LABEL_X, y);
	lv_obj_set_size(l, FLOW_W - 2 * LABEL_X, lv_font_get_line_height(font));
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(l, "");
	return l;
}

static void drags(lv_obj_t *o, lv_event_cb_t cb) {
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(o);
	const lv_event_code_t codes[] = {
		LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_LONG_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST, LV_EVENT_INDEV_RESET};
	for (size_t i = 0; i < sizeof codes / sizeof *codes; i++) lv_obj_add_event_cb(o, cb, codes[i], NULL);
}

void coverflow_create(lv_obj_t *body, const coverflow_ops_t *ops) {
	f.body = body;
	f.ops = ops;
	f.shown = -2;
	const char *log = getenv("R1_FRAMELOG");
	f.log = log && strcmp(log, "1") == 0;
	f.fill_timer = lv_timer_create(on_fill, LV_DEF_REFR_PERIOD, NULL);
	f.keep_timer = lv_timer_create(on_keep, KEEP_TICK_MS, NULL);
	lv_timer_pause(f.fill_timer);
	lv_timer_pause(f.keep_timer);

	f.stage = lv_image_create(body);
	lv_obj_set_pos(f.stage, 0, 0);
	drags(f.stage, on_stage);
	lv_obj_add_event_cb(f.stage, on_draw, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
	f.title = line(body, 0, type_headline, ROLE_TEXT);
	f.artist = line(body, 0, type_body, ROLE_TEXT_DIM);
	lay_out();
	f.bar = fastscroll_create(body, on_bar, NULL);
	if (f.bar) { /* over the covers, beside them */
		fastscroll_set_overlay(f.bar, true, false, false); /* bare: no pill behind it */
		fastscroll_set_look(f.bar, FASTSCROLL_LOOK_PILL);
	}
	style_listen(on_style);
}
