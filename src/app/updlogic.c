#include "src/app/updlogic.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define CHECK_EVERY_S (24 * 3600)

/* The x.y.z at s; NULL when there is none, else what follows it. */
static const char *version_read(const char *s, unsigned v[3]) {
	for (int i = 0; i < 3; i++) {
		int n = 0;
		v[i] = 0;
		for (; *s >= '0' && *s <= '9'; s++, n++) {
			if (n == 5) return NULL;
			v[i] = v[i] * 10 + (unsigned)(*s - '0');
		}
		if (!n || (i < 2 && *s++ != '.')) return NULL;
	}
	return s;
}

bool upd_newer(const char *release, const char *running) {
	unsigned a[3], b[3];
	const char *end = release ? version_read(release, a) : NULL;
	if (!end || *end) return false;
	end = running ? version_read(running, b) : NULL;
	if (!end || (*end && *end != '-')) return true;
	for (int i = 0; i < 3; i++)
		if (a[i] != b[i]) return a[i] > b[i];
	return false;
}

bool upd_parse(const char *text, upd_release_t *r) {
	unsigned v[3];
	int end = 0;
	memset(r, 0, sizeof *r);
	if (text && sscanf(text, "%23s %" SCNu64 " %64[0-9a-f]%n", r->version, &r->size, r->sha256, &end) == 3 && !text[end]) {
		const char *rest = version_read(r->version, v);
		if (rest && !*rest && r->size && strlen(r->sha256) == 64) return true;
	}
	memset(r, 0, sizeof *r);
	return false;
}

void upd_text(const upd_release_t *r, char *out, size_t cap) {
	snprintf(out, cap, "%s %" PRIu64 " %s", r->version, r->size, r->sha256);
}

bool upd_check_due(int64_t last, int64_t now) {
	return last <= 0 || now < last || now - last >= CHECK_EVERY_S;
}
