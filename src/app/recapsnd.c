#include "src/app/recapsnd.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

unsigned recapsnd_begin(recapsnd_t *r, bool available, bool music_playing) {
	memset(r, 0, sizeof *r);
	if (!available) return 0;
	r->active = true;
	if (music_playing) {
		r->resume = true;
		r->pause_sent = true;
		return RS_PAUSE_MUSIC | RS_LEND;
	}
	return RS_LEND;
}

unsigned recapsnd_play(recapsnd_t *r, const char *rel) {
	if (!r->active) return 0;
	bool same = r->sounding && strcmp(rel, r->path) == 0;
	snprintf(r->path, sizeof r->path, "%s", rel);
	if (r->stopped || r->dead || same) return 0;
	r->sounding = true;
	return RS_SEND;
}

unsigned recapsnd_quiet(recapsnd_t *r) {
	if (!r->active) return 0;
	r->path[0] = '\0';
	if (!r->sounding) return 0;
	r->sounding = false;
	return RS_OFF;
}

unsigned recapsnd_toggle(recapsnd_t *r) {
	if (!r->active || r->dead) return 0;
	if (r->sounding) {
		r->sounding = false;
		r->stopped = true;
		return RS_OFF;
	}
	if (r->stopped) {
		r->stopped = false;
		if (r->path[0]) {
			r->sounding = true;
			return RS_SEND;
		}
	}
	return 0;
}

unsigned recapsnd_state(recapsnd_t *r, bool playing) {
	if (!r->active) return 0;
	if (!playing) {
		r->pause_sent = false;
		return 0;
	}
	if (r->pause_sent) return 0;
	r->resume = false;
	r->dead = true;
	if (!r->sounding) return 0;
	r->sounding = false;
	return RS_OFF_NOW;
}

unsigned recapsnd_jack_out(recapsnd_t *r) {
	if (!r->active) return 0;
	r->resume = false;
	r->stopped = true;
	if (!r->sounding) return 0;
	r->sounding = false;
	return RS_OFF_NOW;
}

unsigned recapsnd_end(recapsnd_t *r) {
	if (!r->active) return 0;
	unsigned bits = RS_RETURN;
	if (r->sounding) bits |= RS_OFF;
	if (r->resume) bits |= RS_RESUME_MUSIC;
	r->active = false;
	r->sounding = false;
	return bits;
}

void recapsnd_window(uint64_t duration_ms, uint32_t *start_ms, uint32_t *length_ms) {
	if (duration_ms < 45000) {
		*start_ms = 0;
		*length_ms = 0;
		return;
	}
	*start_ms = (uint32_t)(duration_ms / 3);
	*length_ms = 30000;
}

bool recapsnd_skips(const char *path) {
	const char *dot = strrchr(path, '.');
	if (!dot) return false;
	return strcasecmp(dot, ".dsf") == 0 || strcasecmp(dot, ".dff") == 0;
}
