#include "src/ui/hub.h"

#include <stdio.h>

#include "src/core/lang.h"

#define SEP " \xc2\xb7 " /* U+00B7 middle dot */

void hub_library_line(char *out, size_t cap, size_t albums, size_t tracks) {
	char a[64], t[64];
	snprintf(a, sizeof a, trn("%zu album", "%zu albums", (long)albums), albums);
	snprintf(t, sizeof t, trn("%zu track", "%zu tracks", (long)tracks), tracks);
	snprintf(out, cap, "%s" SEP "%s", a, t);
}

void hub_books_line(char *out, size_t cap, const char *title, const char *left, size_t books) {
	if (title && *title && left && *left) snprintf(out, cap, "%s" SEP "%s", title, left);
	else if (title && *title) snprintf(out, cap, "%s", title);
	else snprintf(out, cap, trn("%zu book", "%zu books", (long)books), books);
}
