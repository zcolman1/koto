/* The Bookmarks list that the Chapters page (a book) and the Queue page (an episode queue) show under
 * their Bookmarks tab: the playing book's or episode's bookmarks, through the book_bookmark_* actions,
 * its empty state, and its hold's Delete sheet. A book's row is "Ch. 3 · The Harbour" over its date,
 * with the place in the chapter at the right; an episode's (each episode is one chapter) is its place
 * over its date. Also the band of two tabs both pages put between their strip and their list. */
#ifndef R1_UI_BMLIST_H
#define R1_UI_BMLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/sheetpage.h"

typedef struct bmlist bmlist_t;

/* Once, on the page, after its other lists (the Bookmarks list lies over them, hidden until shown): it fills
 * the page from top down. line: the label that says how many there are ("2 saved", "None yet"), kept up to
 * date by bmlist_refresh. closed: called after a tap moved to a bookmark. Taps and holds count only while
 * the page is open. NULL when it cannot be made. */
bmlist_t *bmlist_create(const sheetpage_t *pg, int32_t top, lv_obj_t *line, void (*closed)(void));
/* The list, the line and the empty state as the bookmarks are now; the scroll kept (within the list). */
void bmlist_refresh(bmlist_t *);
/* Shows it (refreshed, at its top) or hides it. Hidden, it has no rows in a dump and takes no touches. */
void bmlist_show(bmlist_t *, bool on);
int32_t bmlist_scroll_y(bmlist_t *);
/* Its fast-scroll bar (on a long list) holds this screen point: vlist_fastscroll_hit. */
bool bmlist_fastscroll_hit(bmlist_t *, int32_t x, int32_t y);
/* The playing book's or episode's bookmarks (0 for music). */
size_t bmlist_count(void);

/* The band of two tabs under a page's strip, the Chapters page's: each a title (the one showing bright)
 * and a second line. The second tab is "Bookmarks". */
enum { BMTABS_FIRST, BMTABS_BOOKMARKS };
typedef struct {
	lv_obj_t *tab[2], *title[2], *line[2];
	void (*picked)(int which); /* a tap on the tab that is not showing */
	int sel;
} bmtabs_t;

#define BMTABS_W 224 /* a tab: half the heading band */

void bmtabs_create(bmtabs_t *, lv_obj_t *root, const char *first, void (*picked)(int which));
/* The tab showing: its title bright, the other's dim. */
void bmtabs_select(bmtabs_t *, int which);

#endif
