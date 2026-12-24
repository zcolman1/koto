#include "src/ui/origin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/ui/nowplaying.h"

/* The names are kept in the state file: they do not change. */
static const struct {
	const char *name;
	screen_id_t id;
} names[] = {
	{"album", SCR_ALBUM}, {"artist", SCR_ARTIST}, {"tracks", SCR_TRACKS}, {"playlist", SCR_PLAYLIST},
	{"folders", SCR_FOLDERS}, {"files", SCR_FILES}, {"search", SCR_SEARCH}, {"sp_list", SCR_SP_LIST},
	{"show", SCR_SHOW}, /* a podcast show's page, its id the arg: a show queue's (the player's "show <id> ") */
};

/* Folders, Files and a streaming service's list are each one page in two copies; 0 for any other page. */
static int pair_of(screen_id_t id) {
	return id == SCR_FOLDERS || id == SCR_FOLDERS2 ? 1 : id == SCR_FILES || id == SCR_FILES2 ? 2 :
		id == SCR_SP_LIST || id == SCR_SP_LIST2 ? 3 : 0;
}

static screen_id_t pair_first(screen_id_t id) {
	return id == SCR_FOLDERS2 ? SCR_FOLDERS : id == SCR_FILES2 ? SCR_FILES : id == SCR_SP_LIST2 ? SCR_SP_LIST : id;
}

/* The copy of id's page that is not top (the first when top is another page). */
static screen_id_t pair_other(screen_id_t id, screen_id_t top) {
	id = pair_first(id);
	if (pair_of(top) != pair_of(id) || top != id) return id;
	return id == SCR_FOLDERS ? SCR_FOLDERS2 : id == SCR_FILES ? SCR_FILES2 : SCR_SP_LIST2;
}

void origin_now(char *out, size_t cap) {
	out[0] = '\0';
	screen_id_t id;
	intptr_t arg;
	char state[512];
	if (!nav_route_now(&id, &arg, state, sizeof state)) return;
	id = pair_first(id);
	/* Search's state is "<keyboard up><keyboard page><text>": reopened with the keyboard down,
	 * so the results it was played from show. */
	if (id == SCR_SEARCH && state[0]) state[0] = '0';
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
		if (names[i].id == id) {
			snprintf(out, cap, "%s %ld %s", names[i].name, (long)arg, state);
			return;
		}
}

void origin_of(char *out, size_t cap, screen_id_t id, intptr_t arg, const char *state) {
	out[0] = '\0';
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
		if (names[i].id == id) snprintf(out, cap, "%s %ld %s", names[i].name, (long)arg, state);
}

bool origin_parse(const char *text, screen_id_t *id, intptr_t *arg, const char **state) {
	const char *sp = strchr(text, ' ');
	if (!sp) return false;
	size_t n = (size_t)(sp - text);
	size_t i = 0;
	while (i < sizeof names / sizeof names[0] && (strlen(names[i].name) != n || strncmp(names[i].name, text, n) != 0)) i++;
	if (i == sizeof names / sizeof names[0]) return false;
	char *end;
	long v = strtol(sp + 1, &end, 10);
	if (end == sp + 1 || (*end && *end != ' ')) return false;
	*id = names[i].id;
	*arg = (intptr_t)v;
	*state = *end ? end + 1 : end;
	return true;
}

bool origin_is(const char *text, screen_id_t page, intptr_t arg, const char *key) {
	screen_id_t id;
	intptr_t from;
	const char *state;
	if (!origin_parse(text, &id, &from, &state) || id != pair_first(page) || from != arg) return false;
	size_t n = key ? strlen(key) : 0;
	return !key || (strncmp(state, key, n) == 0 && (!state[n] || state[n] == '\x1f'));
}

/* The part of a page's state that makes it the same page: Search's is its text (from state + 2),
 * not its keyboard. */
static const char *same_part(screen_id_t id, const char *state) {
	return id == SCR_SEARCH && strlen(state) >= 2 ? state + 2 : state;
}

bool origin_open(const char *text) {
	screen_id_t id;
	intptr_t arg;
	const char *state;
	if (!origin_parse(text, &id, &arg, &state) || !nav_available(id, arg, state)) return false;
	screen_id_t top = SCR_COUNT;
	intptr_t top_arg;
	char top_state[512];
	if (nav_route_now(&top, &top_arg, top_state, sizeof top_state) && pair_of(top) == pair_of(id) &&
		(pair_of(id) || top == id) && top_arg == arg &&
		(id == SCR_ARTIST || strcmp(same_part(id, top_state), same_part(id, state)) == 0)) { /* the Artist page's state is its view too */
		nowplaying_close();
		return true;
	}
	nowplaying_close();
	if (pair_of(id)) id = pair_other(id, top); /* the one not on top */
	nav_jump_next(); /* Now Playing is over the page: nothing to slide from */
	nav_jump_state(id, arg, state[0] ? state : NULL);
	return true;
}
