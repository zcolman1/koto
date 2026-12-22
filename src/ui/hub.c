#include "src/ui/hub.h"

#include <stdio.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"

#define SEP " \xc2\xb7 " /* U+00B7 middle dot */

void hub_library_line(char *out, size_t cap, size_t albums, size_t tracks) {
	char a[64], t[64];
	fmt_albums(a, sizeof a, albums);
	fmt_tracks(t, sizeof t, tracks);
	snprintf(out, cap, "%s" SEP "%s", a, t);
}

void hub_books_line(char *out, size_t cap, const char *title, const char *left, size_t books) {
	if (title && *title && left && *left) snprintf(out, cap, "%s" SEP "%s", title, left);
	else if (title && *title) snprintf(out, cap, "%s", title);
	else snprintf(out, cap, trn("%zu book", "%zu books", (long)books), books);
}
