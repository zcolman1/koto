/* The pure rules of the Spotify glue (spotify.h), apart from spotify.c so that the unit tests can link them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/app/spotify.h"

#define IDLE_MS 300000u   /* 5 min */
#define STALE_MS 600000u  /* 10 min */
#define LOSS_MS 60000u    /* a second loss within a minute */

bool spotify_path(const char *path) {
	return sp_service_of(path) < SVC_COUNT;
}

void sp_cover_key(const char *image_hex, char out[17]) {
	out[0] = '\0';
	if (!image_hex || strlen(image_hex) < 15) return;
	uint64_t h = 14695981039346656037u; /* FNV-1a, lower-cased */
	for (const char *c = image_hex; *c; c++) {
		h ^= (uint64_t)(unsigned char)(*c >= 'A' && *c <= 'Z' ? *c - 'A' + 'a' : *c);
		h *= 1099511628211u;
	}
	snprintf(out, 17, "S%015llx", (unsigned long long)(h & 0xFFFFFFFFFFFFFFFu));
}

/* R1_SPOTIFY_IDLE_MS (host checks) in place of the 5 min. */
static uint64_t idle_limit_ms(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_SPOTIFY_IDLE_MS");
	long ms = v ? strtol(v, NULL, 10) : 0;
	if (ms > 0) return (uint64_t)ms;
#endif
	return IDLE_MS;
}

bool sp_idle_stop_due(uint64_t last_use_ms, uint64_t now_ms, bool page_shown, bool playing) {
	return !page_shown && !playing && now_ms >= last_use_ms && now_ms - last_use_ms >= idle_limit_ms();
}

bool sp_list_stale(uint64_t fetched_ms, uint64_t now_ms) {
	return fetched_ms == 0 || (now_ms >= fetched_ms && now_ms - fetched_ms >= STALE_MS);
}

int sp_refusal_streak(int streak, bool refused) {
	return refused ? streak + 1 : 0;
}

bool sp_second_loss(uint64_t last_loss_ms, uint64_t now_ms) {
	return last_loss_ms != 0 && now_ms >= last_loss_ms && now_ms - last_loss_ms < LOSS_MS;
}

/* A field as one line's text: tabs and line breaks as spaces. */
static void put_field(char *dst, size_t cap, const char *src) {
	size_t i = 0;
	for (; src[i] && i + 1 < cap; i++) dst[i] = src[i] == '\t' || src[i] == '\n' || src[i] == '\r' ? ' ' : src[i];
	dst[i] = '\0';
}

size_t sp_meta_format(const sp_meta_t *m, char *out, size_t cap) {
	char path[96], title[128], artist[128], album[128], cover[41], album_id[23], artist_id[23];
	put_field(path, sizeof path, m->path);
	put_field(title, sizeof title, m->title);
	put_field(artist, sizeof artist, m->artist);
	put_field(album, sizeof album, m->album);
	put_field(cover, sizeof cover, m->cover);
	put_field(album_id, sizeof album_id, m->album_id);
	put_field(artist_id, sizeof artist_id, m->artist_id);
	int n = snprintf(out, cap, "%s\t%s\t%s\t%s\t%llu\t%s\t%s\t%s\n", path, title, artist, album,
					 (unsigned long long)m->duration_ms, cover, album_id, artist_id);
	return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* The next tab-separated field of *p (cut in place); NULL when there is none. */
static char *next_field(char **p) {
	if (!*p) return NULL;
	char *f = *p;
	char *tab = strchr(f, '\t');
	if (tab) {
		*tab = '\0';
		*p = tab + 1;
	} else {
		*p = NULL;
	}
	return f;
}

bool sp_meta_parse(char *line, sp_meta_t *m) {
	char *p = line;
	char *f[6];
	for (int i = 0; i < 6; i++)
		if (!(f[i] = next_field(&p))) return false;
	if (!spotify_path(f[0]) || strlen(f[0]) >= sizeof m->path || strlen(f[5]) >= sizeof m->cover) return false;
	memset(m, 0, sizeof *m);
	snprintf(m->path, sizeof m->path, "%s", f[0]);
	snprintf(m->title, sizeof m->title, "%s", f[1]);
	snprintf(m->artist, sizeof m->artist, "%s", f[2]);
	snprintf(m->album, sizeof m->album, "%s", f[3]);
	m->duration_ms = strtoull(f[4], NULL, 10);
	snprintf(m->cover, sizeof m->cover, "%s", f[5]);
	const char *album_id = next_field(&p); /* absent in older queues */
	if (album_id && strlen(album_id) < sizeof m->album_id) snprintf(m->album_id, sizeof m->album_id, "%s", album_id);
	const char *artist_id = next_field(&p);
	if (artist_id && strlen(artist_id) < sizeof m->artist_id) snprintf(m->artist_id, sizeof m->artist_id, "%s", artist_id);
	return true;
}

bool sp_cache_evict(const size_t *sizes, const uint64_t *used, size_t n, size_t keep, size_t budget, bool *evict) {
	size_t total = 0;
	bool any = false;
	for (size_t i = 0; i < n; i++) {
		evict[i] = false;
		total += sizes[i];
	}
	while (total > budget) {
		size_t pick = n;
		for (size_t i = 0; i < n; i++)
			if (i != keep && !evict[i] && sizes[i] && (pick == n || used[i] < used[pick])) pick = i;
		if (pick == n) break; /* only the kept list is left: it stays alone */
		evict[pick] = true;
		total -= sizes[pick];
		any = true;
	}
	return any;
}
