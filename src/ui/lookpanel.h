/* The controls over a page whose look is being set on the page itself (npcustom, lockcustom): Cancel, two groups and Done
 * in its header's place, and at the foot a panel of the group's tabs and the shown tab's control, a row of choices or a
 * slider. It keeps no look: the ops hold it, and paint the page as it changes. One at a time. */
#ifndef R1_UI_LOOKPANEL_H
#define R1_UI_LOOKPANEL_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"

enum { LOOKPANEL_MAX = 12 /* tabs, or choices */ };

typedef struct {
	const char *groups[2]; /* TR_MARKed */
	int (*group)(void);
	void (*set_group)(int g);
	/* The group's tabs, or the shown tab's choices: their names (translated) into names, which one is on, and how many.
	 * No choices: the tab is a slider. */
	int (*tabs)(const char **names, int *on);
	void (*tab)(int i);
	int (*choices)(const char **names, int *on);
	void (*choose)(int i);
	/* The slider's. put: draft while a finger moves it, then once more without. */
	void (*range)(int *lo, int *hi, int *def);
	int (*get)(void);
	void (*put)(int v, bool draft);
	void (*text)(int v, char *buf, size_t n);
	void (*done)(void);
	void (*cancel)(void);
} lookpanel_ops_t;

/* page: the box the whole size of the screen it lies in; head: the box in it where the header was. ops must stay. */
void lookpanel_open(lv_obj_t *page, lv_obj_t *head, const lookpanel_ops_t *ops);
/* The page begins to close and takes the controls with it: nothing of them acts from here. */
void lookpanel_closed(void);
bool lookpanel_is_open(void);

#endif
