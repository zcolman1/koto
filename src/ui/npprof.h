#ifndef R1_UI_NPPROF_H
#define R1_UI_NPPROF_H

#include <stdbool.h>
#include <stddef.h>

#include "src/ui/backdrop.h"
#include "src/ui/nplogic.h"

/* Now Playing's look (Settings › Display › Now Playing) and the profiles it is saved in. The look is in prefs: ui.np
 * (the background), np.reflection ("1" on), np.refl.strength (percent, NP_REFL_STRENGTH_LO..HI), np.refl.fade (the
 * fade's power x 100, NP_REFL_FADE_LO..HI), np.refl.reach (percent of the room below the cover, NP_REFL_REACH_LO..100;
 * unset, from the older np.refl.length: pixels, or "bottom"), np.refl.floor ("1" lying on a floor, else straight below
 * the cover) and each of np_sets' keys (its value; unset, from its old_key's choice). Out of range: the default.
 * A profile is np.prof.<0..NP_PROF_MAX-1>:
 * "4;<ui.np>;<reflection>;<floor>;<strength>;<fade>;<reach>;0;<np_sets' values, a comma between>;<name>", the name last
 * (it may hold any character but a newline); they fill from 0, "" ends them. Older ones still read, their reflection's
 * length in pixels or "bottom": "3;<ui.np>;<reflection>;<floor>;<strength>;<fade>;<length>;0;<a choice digit per
 * np_sets>;<name>", "2;<ui.np>;<reflection>;<floor>;<strength>;<fade>;<length>;<grain>;<name>" (np_sets at their
 * defaults) and "1;<ui.np>;<reflection>;<strength>;<fade>;<length>;<grain>;<name>" (below the cover). The 0 (and
 * the grain in the older ones) is a field no more. */

enum { NP_PROF_MAX = 8, NP_PROF_NAME_MAX = 24 /* bytes */ };

/* The settings of one background, each a slider in Customise (npcustom) and in the lock screen's settings. Each keeps
 * its own value, whichever background is selected. Intensity (the NP_SET_*_STRENGTH ones) is how much of the cover shows
 * (more: more of its colour, in light and dark); Saturation (the *_COLOUR ones) how vivid its colours are. */
typedef enum {
	NP_SET_GRAD_STRENGTH,
	NP_SET_GRAD_LENGTH,
	NP_SET_BLUR_STRENGTH,
	NP_SET_BLUR_SOFT,
	NP_SET_BLUR_COLOUR,
	NP_SET_DUO_STRENGTH,
	NP_SET_DUO_CONTRAST,
	NP_SET_MESH_STRENGTH,
	NP_SET_MESH_COLOUR,
	NP_SET_MESH_BLEND,
	NP_SET_COUNT
} np_set_t;

enum { NP_SET_OLD_MAX = 4 };

typedef struct {
	np_bg_t bg;					/* the background it belongs to */
	const char *key, *old_key;	/* its pref (the value), and the one before sliders (a choice's index into old) */
	const char *name;			/* what Settings calls it (TR_MARKed English: tr() it) */
	int lo, hi, def;			/* the slider's range, and today's look */
	bool pct;					/* shown as a percent */
	int old_n, old[NP_SET_OLD_MAX]; /* the value each old choice is now */
} np_set_info_t;

extern const np_set_info_t np_sets[NP_SET_COUNT];

/* The reflection's ranges (np_look_t's strength, fade and reach). */
enum {
	NP_REFL_STRENGTH_LO = 10, NP_REFL_STRENGTH_HI = 60, NP_REFL_STRENGTH_DEF = 40,
	NP_REFL_FADE_LO = 100, NP_REFL_FADE_HI = 200, NP_REFL_FADE_DEF = 125,
	NP_REFL_REACH_LO = 30, NP_REFL_REACH_DEF = 100,
	NP_REFL_ROOM = 336 /* the rows under the cover: what an older pixel length was out of */
};

typedef struct {
	np_bg_t bg;
	bool reflection;
	int strength;	/* percent */
	int fade;		/* the power x 100: 100 linear .. 200 the square */
	int reach;		/* the reflection's length, percent of the room below the cover */
	bool floor;		/* the reflection lies on a floor, else it is straight below the cover */
	short set[NP_SET_COUNT]; /* each a value in np_sets[i].lo..hi */
} np_look_t;

/* l with every one of np_sets at its default (bg, the reflection and the rest left). */
void np_look_defaults(np_look_t *l);
void np_look_read(np_look_t *l);
/* Saves l. Of np_sets only its own background's: so using a profile leaves the other backgrounds' settings alone. */
void np_look_write(const np_look_t *l);
/* The same look: of np_sets only their background's count. */
bool np_look_equal(const np_look_t *a, const np_look_t *b);
/* What set's value means to the painting: a Strength as it is (np_blur_keep's and np_player_keep's), Length in pixels
 * (the page's 800 at 100), Softness the blur's passes, the blur's Colour its sat_pct, Contrast the duotone's dark_pct,
 * the mesh's Colour its mesh_sat and Blend its mesh_blend. */
int np_look_value(const np_look_t *l, np_set_t set);
/* A cover style's backdrop kind and tune from l's settings (its background's; the blur's for any other), from
 * BACKDROP_TUNE_NORMAL; returns its Strength. */
int np_look_tune(const np_look_t *l, backdrop_kind_t *kind, backdrop_tune_t *tune);
/* set's value as Settings shows it ("50 %"; Softness's passes as a percent of their range). */
void np_set_text(np_set_t set, int v, char *buf, size_t cap);

/* The lock screen's background (Settings › Controls › Lock screen): lock.bg "np" follows Now Playing's look (its
 * background and np_sets), else it is the lock's own: lock.bg (np_bg_name's; unset or unknown: the blur) and each of
 * np_sets' keys with "lock." for "np.". The reflection is never the lock's. */
/* The lock's own look into l (its bg the blur while it follows Now Playing's); true when it follows. */
bool lock_look_read(np_look_t *l);
/* Saves the lock's own look (bg and its background's np_sets), or that it follows Now Playing's. */
void lock_look_write(const np_look_t *l, bool same);
/* What the lock shows: Now Playing's look when it follows it, else its own; never a reflection. */
void lock_look_shown(np_look_t *l);

/* The profiles saved, from np.prof.0 up to the first unset one. */
int np_prof_count(void);
/* Profile i's look and name (cap bytes). False when it is unset or cannot be read. */
bool np_prof_get(int i, np_look_t *l, char *name, size_t cap);
/* Saves l under name: over the profile of that name (in any case), else after the last. False when name is empty
 * or over NP_PROF_NAME_MAX bytes, or all NP_PROF_MAX are taken. */
bool np_prof_save(const np_look_t *l, const char *name);
/* Deletes profile i; those after it move up one. */
void np_prof_delete(int i);
/* The profile after the one l is (the first when l is none of them); -1 when none are saved. */
int np_prof_next(const np_look_t *l);

#endif
