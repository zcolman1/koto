#include "src/app/ambient.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "lvgl.h"
#include "src/app/amblogic.h"
#include "src/app/bt.h"
#include "src/app/btdac.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/recapsound.h"
#include "src/app/usbdac.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/device/volume.h"
#include "src/library/library.h"

#define NOISES 3
#define READ_MAX 4096 /* the folder's entries read at most: amb_files_pick keeps AMB_MAX_FILES of them */
#define LEVEL_SAVE_MS 600 /* the level's or step's last change to its save (prefs_set is a write, fsync and rename) */
#define RETURN_FADE_MS 1000 /* ambient_return's switch from the recap's snippet */
#define LIFT_MARGIN_MS 30 /* a louder volume waits this long past the engine's answer (a dip, never a burst) */

static const char *const noise_prefs[NOISES] = {"white", "pink", "brown"};
static const char *const noise_names[NOISES] = {TR_MARK("White noise"), TR_MARK("Pink noise"), TR_MARK("Brown noise")};
static const amb_kind_t noise_kinds[NOISES] = {AMB_WHITE, AMB_PINK, AMB_BROWN};

static struct {
	engine_t *engine;       /* NULL: no audio */
	bool on;
	bool off_pending;       /* an off sent to the engine, its EV_AMBIENT off not heard yet */
	bool lent;              /* the voice lent to the recap (ambient_lend): nothing sent until ambient_return */
	int level_db;
	bool independent;       /* the Volume choice: Independent, else Synchronised */
	int step;               /* Independent's, 0-100; -1: junk or none saved, worked out when first needed */
	int sent_db10;          /* the gain the engine was last told while on */
	int sent_music_db10;    /* the music's gain the engine was last told */
	/* The lift (spec 2026-11-09): the one volume.c applies, the one the engine was last told of, the ticket its
	 * EV_GAINS answers (0: none awaited) and the timer that applies it. */
	int lift_boost, lift_to, want_boost, want_to;
	uint32_t ticket, tickets;
	lv_timer_t *lift_timer;
	bool level_dirty, step_dirty; /* to save */
	lv_timer_t *level_save; /* the level's or step's save, pending */
	char sound[512];        /* ambient.sound: a noise's name or a path relative to the card root */
	bool stand_in;          /* White noise plays for a card sound while there is no card; the pref is kept */
	char dir[256];          /* the card's Ambient folder as it is spelt there ("" none), as last read */
	char **files;           /* its sounds, sorted */
	size_t nfiles;
} amb = {.level_db = AMB_LEVEL_DEFAULT, .step = -1, .sound = "white", .lift_to = 255, .want_to = 255};

static const char *card_root(void) {
	library_t *l = ui_library();
	return l ? library_root(l) : NULL;
}

static bool available(void) {
	return !usbdac_on() && !btdac_on();
}

static int noise_of(const char *pref) {
	for (int i = 0; i < NOISES; i++)
		if (strcmp(pref, noise_prefs[i]) == 0) return i;
	return -1;
}

/* A regular file (or a link to one) at root/rel. */
static bool is_file(const char *root, const char *rel) {
	char path[1024];
	struct stat st;
	return root && snprintf(path, sizeof path, "%s/%s", root, rel) < (int)sizeof path && stat(path, &st) == 0 &&
		S_ISREG(st.st_mode);
}

static bool is_dir(const char *root, const char *rel) {
	char path[1024];
	struct stat st;
	return root && snprintf(path, sizeof path, "%s/%s", root, rel) < (int)sizeof path && stat(path, &st) == 0 &&
		S_ISDIR(st.st_mode);
}

/* The sound's index (-1: a file not in the list) and its display name ("" for a file that is gone). */
static int current(char *name, size_t n) {
	int k = amb.stand_in ? 0 : noise_of(amb.sound);
	if (k >= 0) {
		snprintf(name, n, "%s", tr(noise_names[k]));
		return k;
	}
	name[0] = '\0';
	if (!is_file(card_root(), amb.sound)) return -1;
	const char *slash = strrchr(amb.sound, '/');
	amb_display_name(slash ? slash + 1 : amb.sound, name, n);
	size_t dl = strlen(amb.dir);
	if (!dl || strncmp(amb.sound, amb.dir, dl) != 0 || amb.sound[dl] != '/') return -1;
	for (size_t i = 0; i < amb.nfiles; i++)
		if (strcmp(amb.sound + dl + 1, amb.files[i]) == 0) return NOISES + (int)i;
	return -1;
}

/* The music's volume as a raw (volume.h), and *high the curve to read ambient's step on. On the jack: the DAC's level
 * in force on its curve with the DSD offset, without a sleep fade, which is to fade ambient too. On Bluetooth the R1
 * sends the step and the headphones make it their own dB, not known here: the stock low-gain curve stands in for both
 * steps, an estimate. -1 before any level is set. */
static int music_raw(bool *high) {
	if (player_on_bt()) {
		*high = false;
		return volume_to_raw_gain(bt_volume(), false);
	}
	*high = volume_high_gain();
	return volume_raw_music();
}

/* Independent's step: a pref that was junk or missing becomes the level's step at the volume now (10 with none). */
static int step_now(void) {
	if (amb.step < 0) {
		bool high;
		int m = music_raw(&high);
		amb.step = m < 0 ? AMB_STEP_FALLBACK : amb_step_for(m, amb.level_db, high);
	}
	return amb.step;
}

/* What plays now (amb_plan): with the lift while ambient sounds (on, or fading out) and is not lent, on the jack;
 * otherwise none, the music at 0 dB. */
static void plan_now(amb_plan_t *p) {
	bool high;
	int m = music_raw(&high);
	bool lift = (amb.on || amb.off_pending) && !amb.lent && amb.engine && !player_on_bt();
	amb_plan(m, amb.independent, amb.level_db, volume_to_raw_gain(step_now(), high), high, lift, p);
}

/* The hardware raw the music's volume now has under a lift (-1: not known). */
static int lifted(int boost, int to) {
	int m = volume_raw_music();
	return m < 0 ? -1 : volume_lifted(m, boost, to, volume_high_gain());
}

static void lift_apply(lv_timer_t *t) {
	(void)t;
	amb.lift_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	if (amb.lift_boost == amb.want_boost && amb.lift_to == amb.want_to) return;
	amb.lift_boost = amb.want_boost;
	amb.lift_to = amb.want_to;
	volume_set_lift(amb.lift_boost, amb.lift_to);
	printf("ambient: lift %d, to %d\n", amb.lift_boost, amb.lift_to);
	fflush(stdout);
	if (!player_on_bt() && !volume_reapply()) printf("ambient: cannot set the hardware volume\n");
}

/* The lift wanted applied in ms (from the timer, never inside a volume write: its listener runs before it writes). */
static void lift_soon(uint32_t ms) {
	if (amb.lift_timer) lv_timer_delete(amb.lift_timer);
	if ((amb.lift_timer = lv_timer_create(lift_apply, ms, NULL))) lv_timer_set_repeat_count(amb.lift_timer, 1);
	else lift_apply(NULL);
}

static void lift_cancel(void) {
	if (amb.lift_timer) lv_timer_delete(amb.lift_timer);
	amb.lift_timer = NULL;
}

/* why: the engine's reason for an off it made, else NULL. */
static void changed(const char *why) {
	char name[96];
	int k = current(name, sizeof name);
	if (k >= 0 && k < NOISES) snprintf(name, sizeof name, "%s", noise_names[k]); /* the log stays English */
	if (amb.on) printf("ambient: on %s\n", name);
	else if (why) printf("ambient: off %s\n", why);
	else printf("ambient: off\n");
	fflush(stdout);
	ui_status_ambient(amb.on);
	ui_ambient_changed();
	duties_ambient(ambient_playing());
}

/* The engine told what plays now: the sound at the level while on, else off (at_once: with no fade, what the output
 * holds dropped; fade_ms: the fade's length, 0 the engine's own). False when its queue is full; nothing changed then.
 * While the voice is lent nothing is sent (true). */
static bool tell_fade(bool at_once, uint32_t fade_ms) {
	if (!amb.engine || amb.lent) return true;
	amb_plan_t p;
	plan_now(&p);
	/* A new lift: a louder volume waits for the engine's answer, a quieter one (or the same) goes at once. A ticket
	 * awaited goes with every setting, so a newer one in the same slot does not lose it. */
	bool change = p.boost != amb.want_boost || p.to != amb.want_to;
	bool louder = change && lifted(p.boost, p.to) < lifted(amb.lift_boost, amb.lift_to);
	uint32_t ticket = !change ? amb.ticket : !louder ? 0 : ++amb.tickets ? amb.tickets : ++amb.tickets;
	engine_ambient_t a = {.kind = AMB_OFF, .gain_db10 = p.amb_db10, .music_db10 = p.music_db10, .ticket = ticket,
						  .at_once = at_once, .fade_ms = fade_ms};
	if (amb.on) {
		int k = amb.stand_in ? 0 : noise_of(amb.sound);
		const char *root = card_root();
		if (k >= 0) {
			a.kind = noise_kinds[k];
		} else if (root && snprintf(a.path, sizeof a.path, "%s/%s", root, amb.sound) < (int)sizeof a.path) {
			a.kind = AMB_FILE;
		} else {
			a.kind = AMB_WHITE; /* start() found the file; a path this long is not one */
		}
	}
	if (engine_set_ambient(amb.engine, &a)) {
		if (amb.on) amb.sent_db10 = a.gain_db10;
		amb.sent_music_db10 = a.music_db10;
		if (change) {
			amb.want_boost = p.boost;
			amb.want_to = p.to;
			amb.ticket = ticket;
			lift_cancel();
			if (!louder) lift_soon(0);
		}
		return true;
	}
	fprintf(stderr, "r1player: ambient: the engine is busy\n");
	return false;
}

static bool tell(bool at_once) {
	return tell_fade(at_once, 0);
}

static void set_sound(const char *pref) {
	amb.stand_in = false;
	if (strcmp(amb.sound, pref) == 0) return;
	snprintf(amb.sound, sizeof amb.sound, "%s", pref);
	prefs_set("ambient.sound", amb.sound);
}

/* On with the sound chosen. A file that is gone gives way to White noise: for good when the card is there without it,
 * for this run only when there is no card (absent, or still mounting), so the pref keeps the card's sound. */
static void start(void) {
	const char *root = card_root();
	amb.stand_in = false;
	if (noise_of(amb.sound) < 0 && !is_file(root, amb.sound)) {
		printf("ambient: %s not found\n", amb.sound);
		if (root) set_sound(noise_prefs[0]);
		else amb.stand_in = true;
		ui_toast(tr("Sound not found"));
	}
	bool was = amb.on;
	amb.on = true;
	if (!tell(false)) {
		amb.on = was;
		ui_toast(tr("Busy"));
		return;
	}
	changed(NULL);
}

void ambient_init(engine_t *engine) {
	amb.engine = engine;
	amb.on = false;
	const char *s = prefs_get("ambient.sound", "");
	snprintf(amb.sound, sizeof amb.sound, "%s", *s ? s : noise_prefs[0]);
	amb.level_db = amb_level_parse(prefs_get("ambient.level", NULL));
	amb.independent = amb_mode_parse(prefs_get("ambient.volume_mode", NULL));
	amb.step = amb_volume_parse(prefs_get("ambient.volume", NULL), -1);
	volume_on_change(ambient_volume_changed);
}

bool ambient_on(void) {
	return amb.on;
}

bool ambient_playing(void) {
	return amb.on || amb.off_pending;
}

void ambient_ui_state(ui_amb_state_t *out) {
	memset(out, 0, sizeof *out);
	out->on = amb.on;
	out->available = available();
	out->level_db = amb.level_db;
	out->independent = amb.independent;
	out->step = step_now();
	out->current = current(out->name, sizeof out->name);
}

static void free_files(void) {
	for (size_t i = 0; i < amb.nfiles; i++) free(amb.files[i]);
	free(amb.files);
	amb.files = NULL;
	amb.nfiles = 0;
	amb.dir[0] = '\0';
}

/* The folder at the card's root named Ambient in any case, into amb.dir. */
static bool find_dir(const char *root) {
	DIR *d = root ? opendir(root) : NULL;
	if (!d) return false;
	struct dirent *e;
	while ((e = readdir(d)))
		if (strcasecmp(e->d_name, AMB_DIR) == 0 && strlen(e->d_name) < sizeof amb.dir && is_dir(root, e->d_name)) {
			snprintf(amb.dir, sizeof amb.dir, "%s", e->d_name);
			break;
		}
	closedir(d);
	return amb.dir[0] != '\0';
}

int ambient_ui_refresh(void) {
	free_files();
	const char *root = card_root();
	char path[1024];
	DIR *d = NULL;
	if (find_dir(root) && snprintf(path, sizeof path, "%s/%s", root, amb.dir) < (int)sizeof path) d = opendir(path);
	if (!d) return NOISES;
	char **names = NULL;
	size_t n = 0, cap = 0;
	struct dirent *e;
	while (n < READ_MAX && (e = readdir(d))) {
		if (e->d_type == DT_DIR || (e->d_type != DT_REG && !is_file(path, e->d_name))) continue;
		if (n == cap) {
			size_t c = cap ? cap * 2 : 64;
			char **grown = realloc(names, c * sizeof *names);
			if (!grown) break;
			names = grown;
			cap = c;
		}
		if (!(names[n] = strdup(e->d_name))) break;
		n++;
	}
	closedir(d);
	amb.nfiles = amb_files_pick(names, n);
	amb.files = names;
	if (!amb.nfiles) {
		free(names);
		amb.files = NULL;
	}
	return NOISES + (int)amb.nfiles;
}

bool ambient_ui_name(int i, char *buf, size_t n) {
	if (i >= 0 && i < NOISES) {
		snprintf(buf, n, "%s", tr(noise_names[i]));
		return true;
	}
	if (i < NOISES || (size_t)(i - NOISES) >= amb.nfiles) return false;
	amb_display_name(amb.files[i - NOISES], buf, n);
	return true;
}

void ambient_ui_choose(int i) {
	if (!available() || player_output_blocked(true)) return;
	if (i >= 0 && i < NOISES) {
		set_sound(noise_prefs[i]);
	} else if (i >= NOISES && (size_t)(i - NOISES) < amb.nfiles) {
		char rel[512];
		if (snprintf(rel, sizeof rel, "%s/%s", amb.dir, amb.files[i - NOISES]) >= (int)sizeof rel) return;
		set_sound(rel);
	} else {
		return;
	}
	start();
}

void ambient_ui_set_on(bool on) {
	if (on == amb.on || (on && !available())) return;
	if (on && player_output_blocked(true)) return;
	if (on) {
		start();
		return;
	}
	/* Pending before it is sent: the lift holds through the fade out (plan_now). */
	bool pending = amb.off_pending;
	amb.on = false;
	amb.off_pending = amb.engine && !amb.lent;
	if (!tell(false)) {
		amb.on = true;
		amb.off_pending = pending;
		ui_toast(tr("Busy"));
		return;
	}
	changed(NULL);
}

void ambient_off_now(void) {
	if (!ambient_playing()) return;
	bool was = amb.on, pending = amb.off_pending;
	amb.on = false;
	amb.off_pending = amb.engine && !amb.lent; /* before it is sent, as ambient_ui_set_on */
	if (!tell(true)) { /* it plays on: whoever waits for it (the sleep timer) waits on */
		amb.on = was;
		amb.off_pending = pending;
		return;
	}
	if (was) changed(NULL);
}

void ambient_jack_out(void) {
	if (!player_on_bt()) ambient_off_now();
}

void ambient_event(const engine_event_t *ev) {
	if (amb.lent) { /* the recap's snippet, or the sound the recap took over */
		recapsound_event(ev);
		return;
	}
	printf("ambient: engine %s%s%s\n", ev->ambient ? "on" : "off", ev->message[0] ? " " : "", ev->message);
	fflush(stdout);
	if (ev->ambient) {
		/* An off asked for: its answer follows. With none, an off the engine made crossed a newer sound: it plays with
		 * the switch off, so it is told off. */
		if (amb.on || amb.off_pending) return;
		amb.off_pending = true; /* before it is sent, as ambient_ui_set_on */
		if (!tell(false)) {
			amb.off_pending = false;
			return;
		}
		printf("ambient: off again\n");
		fflush(stdout);
		duties_ambient(true);
		return;
	}
	amb.off_pending = false;
	if (!ev->message[0] || !amb.on) { /* the answer to an off asked for */
		ambient_volume_changed(); /* the lift goes with it */
		duties_ambient(ambient_playing());
		return;
	}
	/* Off on its own: the switch follows. */
	amb.on = false;
	if (strcmp(ev->message, "card file gone") == 0) ui_toast(tr("Sound not found"));
	else if (strcmp(ev->message, "too short to loop") == 0) ui_toast(tr("Too short to loop"));
	changed(ev->message);
	ambient_volume_changed(); /* the lift goes with it */
}

/* An off asked for before the lend is the recap's now (its answer, if one comes, goes to recapsound_event). */
void ambient_lend(void) {
	amb.lent = true;
	amb.off_pending = false;
	/* No lift while lent, at once: the recap's settings carry the music at 0 dB. */
	lift_cancel();
	amb.ticket = 0;
	amb.want_boost = 0;
	amb.want_to = 255;
	lift_apply(NULL);
	amb.sent_music_db10 = 0;
	duties_ambient(ambient_playing());
}

bool ambient_return(void) {
	if (!amb.lent) return false;
	amb.lent = false;
	if (player_output_blocked(false)) {
		if (amb.on) {
			amb.on = false;
			changed(NULL);
		}
		return false;
	}
	if (!amb.on || !available() || !amb.engine || !tell_fade(false, RETURN_FADE_MS)) return false;
	printf("ambient: back from the recap\n");
	fflush(stdout);
	return true;
}

/* The level and the step, those changed since the last save. */
static void level_write(void) {
	char b[16];
	if (amb.level_dirty) {
		snprintf(b, sizeof b, "%d", amb.level_db);
		prefs_set("ambient.level", b);
	}
	if (amb.step_dirty) {
		snprintf(b, sizeof b, "%d", amb.step);
		prefs_set("ambient.volume", b);
	}
	amb.level_dirty = amb.step_dirty = false;
}

static void level_due(lv_timer_t *t) {
	(void)t;
	amb.level_save = NULL; /* a repeat_count of 1 deletes the timer after this */
	level_write();
}

/* Saved LEVEL_SAVE_MS after the last change, so a slider's drag writes once. */
static void save_soon(void) {
	if (amb.level_save) {
		lv_timer_reset(amb.level_save);
	} else if ((amb.level_save = lv_timer_create(level_due, LEVEL_SAVE_MS, NULL))) {
		lv_timer_set_repeat_count(amb.level_save, 1);
	} else {
		level_write();
	}
}

/* Held at once, the engine told while on (latest wins: a drag's steps take one slot); saved shortly after. */
void ambient_ui_set_level(int db) {
	db = db < AMB_LEVEL_MIN ? AMB_LEVEL_MIN : db > AMB_LEVEL_MAX ? AMB_LEVEL_MAX : db;
	if (db == amb.level_db) return;
	amb.level_db = db;
	amb.level_dirty = true;
	if (amb.on && !amb.independent) tell(false);
	save_soon();
	ui_ambient_changed();
}

void ambient_ui_set_volume(int step) {
	step = step < 0 ? 0 : step > 100 ? 100 : step;
	if (step == step_now()) return;
	amb.step = step;
	amb.step_dirty = true;
	if (amb.on && amb.independent) tell(false);
	save_soon();
	ui_ambient_changed();
}

/* The loudness heard is kept: the level becomes the step that sounds as it does at the volume now, or the step the
 * level. Both are saved, as a change of either is. */
void ambient_ui_set_volume_mode(bool independent) {
	if (independent == amb.independent) return;
	bool high;
	int m = music_raw(&high);
	if (m >= 0 && independent) {
		amb.step = amb_step_for(m, amb.level_db, high);
		amb.step_dirty = true;
	} else if (m >= 0) {
		amb.level_db = amb_level_for(m, step_now(), high);
		amb.level_dirty = true;
	}
	amb.independent = independent;
	prefs_set("ambient.volume_mode", independent ? "independent" : "synced");
	printf("ambient: volume %s, level %d dB, step %d\n", independent ? "independent" : "synchronised", amb.level_db,
		   step_now());
	fflush(stdout);
	if (amb.on) tell(false);
	save_soon();
	ui_ambient_changed();
}

void ambient_gains(const engine_event_t *ev) {
	if (!ev->seq || ev->seq != amb.ticket) return; /* an older one, or the recap's */
	amb.ticket = 0;
	lift_soon((uint32_t)ev->ms + LIFT_MARGIN_MS);
}

/* The gains and the lift again for the music's volume now (and after an off): the engine told only when they changed
 * (a sleep fade's steps do not change them). */
void ambient_volume_changed(void) {
	if (amb.lent || !amb.engine) return;
	amb_plan_t p;
	plan_now(&p);
	if ((amb.on && p.amb_db10 != amb.sent_db10) || p.music_db10 != amb.sent_music_db10 || p.boost != amb.want_boost ||
		p.to != amb.want_to)
		tell(false);
}

void ambient_flush(void) {
	if (!amb.level_save) return;
	lv_timer_delete(amb.level_save);
	amb.level_save = NULL;
	level_write();
}
