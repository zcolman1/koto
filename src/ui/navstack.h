/* Bounded Back/Forward history: Home stays pinned; each route owns its screen,
 * argument, scroll position and optional screen state. No live UI pointers. */
#ifndef R1_UI_NAVSTACK_H
#define R1_UI_NAVSTACK_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define NAV_TITLE_MAX 96 /* bytes; far more than a 160 px back label shows */

typedef struct {
	int screen;
	intptr_t arg;
	int32_t scroll_y;
	bool has_state;
	char state[512]; /* owned route context, e.g. a folder path or Search field */
	char title[NAV_TITLE_MAX]; /* its header's title when it was last left: the back label above it */
	bool has_hero;
	int16_t hero_x, hero_y, hero_s; /* source cover square in screen coords, for hero morph open & back */
} nav_entry_t;

#define NAV_MAX 40 /* Home plus all 32 supported folder levels, bounded */

typedef struct {
	nav_entry_t e[NAV_MAX];
	size_t depth;
	size_t count; /* retained entries; depth is the current entry's index + 1 */
	int pin;      /* navstack_pin's screen, -1 none */
} navstack_t;

void navstack_init(navstack_t *, int home_screen);
/* When full, drops the entry just above Home (entry 0 stays), or just above the pinned entry. */
void navstack_push(navstack_t *, nav_entry_t);
/* A full history never drops the oldest entry of screen (first-run Setup's, which Back must not pass); -1 none. */
void navstack_pin(navstack_t *, int screen);
/* Removes every entry up to the current one whose screen is a or b (Home stays pinned), the current one too, and
 * drops Forward: the current entry is then the newest kept. */
void navstack_drop(navstack_t *, int a, int b);
/* Moves Back one level without discarding Forward; at Home it stays there. */
const nav_entry_t *navstack_back(navstack_t *);
/* Moves through retained forward history; stays at the newest entry when none. */
const nav_entry_t *navstack_forward(navstack_t *);
/* Moves Back to the newest entry up to the current one whose screen is screen, and drops Forward; false (nothing
 * changed) when there is none. */
bool navstack_back_to(navstack_t *, int screen);
/* Clears all history above Home and returns it. */
const nav_entry_t *navstack_home(navstack_t *);
nav_entry_t *navstack_top(navstack_t *);

#endif
