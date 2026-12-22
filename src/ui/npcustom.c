#include "src/ui/npcustom.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/lookpanel.h"
#include "src/ui/minibar.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/scr_npset.h"

/* What a tab holds: the background's tabs, then the reflection's. */
typedef enum { T_BG, T_SET, T_REFL, T_STRENGTH, T_FADE, T_REACH } tab_kind_t;

typedef struct {
	tab_kind_t kind;
	int set; /* T_SET's np_sets index */
} tab_t;

enum { REFL_CHOICES = 3 };
_Static_assert((int)NP_SET_COUNT + 1 <= LOOKPANEL_MAX && (int)NP_BG_COUNT <= LOOKPANEL_MAX, "the panel's rows");

static const char *const refl_names[REFL_CHOICES] = {TR_MARK("Off"), TR_MARK("Below"), TR_MARK("On the floor")};

static struct {
	np_look_t look; /* what the page paints */
	tab_t tab;      /* the tab shown */
	tab_t last;     /* the other group's, as it was left */
} c;

/* ---- what a tab's slider holds ---------------------------------------------- */

static void range(int *lo, int *hi, int *def) {
	switch (c.tab.kind) {
	case T_SET:
		*lo = np_sets[c.tab.set].lo, *hi = np_sets[c.tab.set].hi, *def = np_sets[c.tab.set].def;
		break;
	case T_STRENGTH:
		*lo = NP_REFL_STRENGTH_LO, *hi = NP_REFL_STRENGTH_HI, *def = NP_REFL_STRENGTH_DEF;
		break;
	case T_FADE:
		*lo = NP_REFL_FADE_LO, *hi = NP_REFL_FADE_HI, *def = NP_REFL_FADE_DEF;
		break;
	default:
		*lo = NP_REFL_REACH_LO, *hi = 100, *def = NP_REFL_REACH_DEF;
		break;
	}
}

static int *refl_field(void) {
	return c.tab.kind == T_STRENGTH ? &c.look.strength : c.tab.kind == T_FADE ? &c.look.fade : &c.look.reach;
}

static int get_value(void) {
	return c.tab.kind == T_SET ? c.look.set[c.tab.set] : *refl_field();
}

static void put_value(int v, bool draft) {
	if (c.tab.kind == T_SET) c.look.set[c.tab.set] = (short)v;
	else *refl_field() = v;
	nowplaying_preview(&c.look, draft);
}

/* The reflection's Opacity and Length in percent, its Falloff from 0 (linear) to 100 (the square). */
static void value_text(int v, char *buf, size_t n) {
	if (c.tab.kind == T_SET) np_set_text((np_set_t)c.tab.set, v, buf, n);
	else if (c.tab.kind == T_FADE) snprintf(buf, n, "%d", v - NP_REFL_FADE_LO);
	else snprintf(buf, n, "%d %%", v);
}

/* ---- the choices: the background, the reflection ------------------------------ */

static int refl_choice(void) {
	return !c.look.reflection ? 0 : c.look.floor ? 2 : 1;
}

static int choices(const char **names, int *on) {
	if (c.tab.kind == T_BG) {
		for (int i = 0; i < NP_BG_COUNT; i++) names[i] = tr(np_bg_label((np_bg_t)i));
		*on = (int)c.look.bg;
		return NP_BG_COUNT;
	}
	if (c.tab.kind != T_REFL) return 0;
	for (int i = 0; i < REFL_CHOICES; i++) names[i] = tr(refl_names[i]);
	*on = refl_choice();
	return REFL_CHOICES;
}

static void choose(int i) {
	if (c.tab.kind == T_BG) {
		c.look.bg = (np_bg_t)i;
	} else {
		c.look.reflection = i > 0;
		if (i) c.look.floor = i == 2;
	}
	nowplaying_preview(&c.look, false);
}

/* ---- the tabs --------------------------------------------------------------- */

static int group(void) {
	return c.tab.kind >= T_REFL;
}

static const char *tab_name(const tab_t *t) {
	switch (t->kind) {
	case T_SET: return tr(np_sets[t->set].name);
	case T_STRENGTH: return tr("Opacity");
	case T_FADE: return tr("Falloff");
	case T_REACH: return tr("Length");
	default: return tr("Style");
	}
}

/* The shown group's tabs: the background's style and its settings, or the reflection's and, while it is on, its. */
static int tab_list(tab_t *out) {
	int n = 0;
	if (group()) {
		for (int k = T_REFL; k <= (c.look.reflection ? T_REACH : T_REFL); k++) out[n++] = (tab_t){(tab_kind_t)k, 0};
		return n;
	}
	out[n++] = (tab_t){T_BG, 0};
	for (int i = 0; i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == c.look.bg) out[n++] = (tab_t){T_SET, i};
	return n;
}

static int tabs(const char **names, int *on) {
	tab_t list[LOOKPANEL_MAX];
	int n = tab_list(list);
	for (int i = 0; i < n; i++) {
		names[i] = tab_name(&list[i]);
		if (list[i].kind == c.tab.kind && list[i].set == c.tab.set) *on = i;
	}
	return n;
}

static void show_tab(int i) {
	tab_t list[LOOKPANEL_MAX];
	if (i < tab_list(list)) c.tab = list[i];
}

static void set_group(int g) {
	(void)g; /* the other one */
	tab_t t = c.last;
	c.last = c.tab;
	c.tab = t;
}

/* ---- open and close --------------------------------------------------------- */

static void done(void) {
	np_look_t saved;
	np_look_read(&saved);
	if (!np_look_equal(&saved, &c.look)) {
		np_look_write(&c.look);
		if (minibar_style_parse(prefs_get("ui.mini", NULL)) == MINIBAR_SAME) minibar_style_changed();
		npset_page_changed();
	}
	nowplaying_close();
}

static const lookpanel_ops_t ops = {
	.groups = {TR_MARK("Background"), TR_MARK("Reflection")},
	.group = group, .set_group = set_group,
	.tabs = tabs, .tab = show_tab,
	.choices = choices, .choose = choose,
	.range = range, .get = get_value, .put = put_value, .text = value_text,
	.done = done, .cancel = nowplaying_close,
};

void npcustom_open(void) {
	if (lookpanel_is_open()) return;
	lv_obj_t *head, *page = nowplaying_edit(&head, lookpanel_closed);
	if (!page) return;
	np_look_read(&c.look);
	c.tab = (tab_t){T_BG, 0};
	c.last = (tab_t){T_REFL, 0};
	lookpanel_open(page, head, &ops);
}
