#include "src/ui/navstack.h"

#include <string.h>

void navstack_init(navstack_t *s, int home_screen) {
	memset(s, 0, sizeof *s);
	s->e[0].screen = home_screen;
	s->depth = s->count = 1;
	s->pin = -1;
}

void navstack_pin(navstack_t *s, int screen) {
	s->pin = screen;
}

void navstack_push(navstack_t *s, nav_entry_t e) {
	if (s->depth == NAV_MAX) {
		size_t drop = 1;
		for (size_t i = 1; s->pin >= 0 && i + 1 < NAV_MAX; i++) {
			if (s->e[i].screen != s->pin) continue;
			drop = i + 1; /* the one above it */
			break;
		}
		memmove(&s->e[drop], &s->e[drop + 1], (NAV_MAX - drop - 1) * sizeof s->e[0]);
		s->depth--;
	}
	s->e[s->depth++] = e;
	s->count = s->depth; /* a new route replaces the old forward branch */
}

void navstack_drop(navstack_t *s, int a, int b) {
	size_t kept = 1;
	for (size_t i = 1; i < s->depth; i++)
		if (s->e[i].screen != a && s->e[i].screen != b) s->e[kept++] = s->e[i];
	s->depth = s->count = kept;
}

const nav_entry_t *navstack_back(navstack_t *s) {
	if (s->depth > 1)
		s->depth--;
	return &s->e[s->depth - 1];
}

bool navstack_back_to(navstack_t *s, int screen) {
	for (size_t i = s->depth; i-- > 0;) {
		if (s->e[i].screen != screen) continue;
		s->depth = s->count = i + 1;
		return true;
	}
	return false;
}

const nav_entry_t *navstack_home(navstack_t *s) {
	s->depth = s->count = 1;
	return &s->e[0];
}

const nav_entry_t *navstack_forward(navstack_t *s) {
	if (s->depth < s->count) s->depth++;
	return &s->e[s->depth - 1];
}

nav_entry_t *navstack_top(navstack_t *s) {
	return &s->e[s->depth - 1];
}
