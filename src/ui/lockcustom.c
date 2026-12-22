#include "src/ui/lockcustom.h"

#include <stdio.h>

#include "src/core/lang.h"
#include "src/ui/locklogic.h"
#include "src/ui/lockscreen.h"
#include "src/ui/lookpanel.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/scr_lockset.h"

/* What a tab holds: the look's tabs, then the background's (T_SET + i: np_sets[i]; T_BLUR, Full cover's own). */
enum { T_LAYOUT, T_FONT, T_COLOUR, T_DATE, T_BG, T_BLUR, T_SET };

_Static_assert((int)NP_BG_COUNT + 1 <= LOOKPANEL_MAX && (int)NP_SET_COUNT + 1 <= LOOKPANEL_MAX, "the panel's rows");

static const char *const layout_names[LOCK_LAYOUT_COUNT] = {TR_MARK("Cover"), TR_MARK("Full cover"), TR_MARK("Big clock")};
static const char *const font_names[LOCK_FONT_COUNT] = {TR_MARK("Bold"), TR_MARK("Serif"), TR_MARK("Rounded"), TR_MARK("Tall")};
static const char *const colour_names[LOCK_COLOUR_COUNT] = {TR_MARK("Cover tint"), TR_MARK("White"), TR_MARK("Accent")};
/* TR: how the date is written: in full, short, or not at all */
static const char *const date_names[LOCK_DATE_COUNT] = {TR_MARK("Full"), TR_MARK("Short"), TR_MARK("None")};

static struct {
	lock_prefs_t prefs;
	np_look_t look; /* the lock's own background */
	bool same;      /* it follows Now Playing's */
	int tab, last;  /* the tab shown; the other group's, as it was left */
} c;

static void preview(bool draft) {
	np_look_t l = c.look;
	if (c.same) np_look_read(&l);
	l.reflection = false;
	lockscreen_edit_look(&c.prefs, &l, draft);
}

/* ---- the tabs --------------------------------------------------------------- */

static int group(void) {
	return c.tab >= T_BG;
}

/* Full cover shows: its background is the cover's reflection, whatever is set for the others. */
static bool full_cover(void) {
	return c.prefs.layout == LOCK_LAYOUT_FULL && lockscreen_has_cover();
}

static void set_group(int g) {
	(void)g; /* the other one */
	int t = c.last;
	c.last = c.tab;
	c.tab = t;
	if (group() && full_cover()) c.tab = T_BLUR;
	else if (c.tab == T_BLUR) c.tab = T_BG; /* the layout changed since */
}

/* The shown group's tabs. No Layout where there is no cover: it is the big clock then. A background that follows Now
 * Playing's has its settings there; Full cover's has the one. */
static int tab_list(int *out) {
	int n = 0;
	if (!group()) {
		for (int t = lockscreen_has_cover() ? T_LAYOUT : T_FONT; t <= T_DATE; t++) out[n++] = t;
		return n;
	}
	if (full_cover()) {
		out[n++] = T_BLUR;
		return n;
	}
	out[n++] = T_BG;
	for (int i = 0; !c.same && i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == c.look.bg) out[n++] = T_SET + i;
	return n;
}

static const char *tab_name(int t) {
	switch (t) {
	case T_LAYOUT: return tr("Layout");
	case T_FONT: return tr("Clock");
	case T_COLOUR: return tr("Colour");
	case T_DATE: return tr("Date");
	case T_BG: return tr("Style");
	case T_BLUR: return tr("Blur");
	default: return tr(np_sets[t - T_SET].name);
	}
}

static int tabs(const char **names, int *on) {
	int list[LOOKPANEL_MAX], n = tab_list(list);
	for (int i = 0; i < n; i++) {
		names[i] = tab_name(list[i]);
		if (list[i] == c.tab) *on = i;
	}
	return n;
}

static void show_tab(int i) {
	int list[LOOKPANEL_MAX];
	if (i < tab_list(list)) c.tab = list[i];
}

/* ---- the choices ------------------------------------------------------------ */

static int fill(const char **names, const char *const *from, int n) {
	for (int i = 0; i < n; i++) names[i] = tr(from[i]);
	return n;
}

static int choices(const char **names, int *on) {
	switch (c.tab) {
	case T_LAYOUT: *on = (int)c.prefs.layout; return fill(names, layout_names, LOCK_LAYOUT_COUNT);
	case T_FONT: *on = (int)c.prefs.font; return fill(names, font_names, LOCK_FONT_COUNT);
	case T_COLOUR: *on = (int)c.prefs.colour; return fill(names, colour_names, LOCK_COLOUR_COUNT);
	case T_DATE: *on = (int)c.prefs.date; return fill(names, date_names, LOCK_DATE_COUNT);
	case T_BG:
		names[0] = tr("Same as Now Playing");
		for (int i = 0; i < NP_BG_COUNT; i++) names[i + 1] = tr(np_bg_label((np_bg_t)i));
		*on = c.same ? 0 : (int)c.look.bg + 1;
		return NP_BG_COUNT + 1;
	default: return 0;
	}
}

static void choose(int i) {
	switch (c.tab) {
	case T_LAYOUT: c.prefs.layout = (lock_layout_t)i; break;
	case T_FONT: c.prefs.font = (lock_font_t)i; break;
	case T_COLOUR: c.prefs.colour = (lock_colour_t)i; break;
	case T_DATE: c.prefs.date = (lock_date_t)i; break;
	default:
		c.same = i == 0;
		if (i) c.look.bg = (np_bg_t)(i - 1);
		break;
	}
	preview(false);
}

/* ---- the background's sliders ----------------------------------------------- */

static void range(int *lo, int *hi, int *def) {
	if (c.tab == T_BLUR) {
		*lo = 0, *hi = 100, *def = LOCK_BLUR_DEF;
		return;
	}
	const np_set_info_t *t = &np_sets[c.tab - T_SET];
	*lo = t->lo, *hi = t->hi, *def = t->def;
}

static int get_value(void) {
	return c.tab == T_BLUR ? c.prefs.blur : c.look.set[c.tab - T_SET];
}

static void put_value(int v, bool draft) {
	if (c.tab == T_BLUR) c.prefs.blur = v;
	else c.look.set[c.tab - T_SET] = (short)v;
	preview(draft);
}

static void value_text(int v, char *buf, size_t n) {
	if (c.tab == T_BLUR) snprintf(buf, n, "%d %%", v);
	else np_set_text((np_set_t)(c.tab - T_SET), v, buf, n);
}

/* ---- open and close --------------------------------------------------------- */

static void done(void) {
	lock_prefs_write(&c.prefs);
	lock_look_write(&c.look, c.same);
	lockset_page_changed();
	lockscreen_edit_close();
}

static const lookpanel_ops_t ops = {
	.groups = {TR_MARK("Look"), TR_MARK("Background")},
	.group = group, .set_group = set_group,
	.tabs = tabs, .tab = show_tab,
	.choices = choices, .choose = choose,
	.range = range, .get = get_value, .put = put_value, .text = value_text,
	.done = done, .cancel = lockscreen_edit_close,
};

void lockcustom_open(void) {
	if (lookpanel_is_open()) return;
	lock_prefs_read(&c.prefs);
	c.same = lock_look_read(&c.look);
	lv_obj_t *head, *page = lockscreen_edit(&head, lookpanel_closed);
	if (!page) return;
	c.tab = lockscreen_has_cover() ? T_LAYOUT : T_FONT;
	c.last = T_BG;
	lookpanel_open(page, head, &ops);
}
