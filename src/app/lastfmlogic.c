/* The pure Last.fm rules (lastfmlogic.h), apart from lastfm.c so that the unit tests can link them. */
#include "src/app/lastfmlogic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"

lf_play_t lf_play(int ignored) {
	return ignored == 0 ? LF_PLAY_SENT : ignored == 5 ? LF_PLAY_DAILY_LIMIT : LF_PLAY_REJECTED;
}

/* The code at the start of a "<code>: <message>" detail; -1 when there is none. */
static int lastfm_code(const char *detail) {
	if (!detail || detail[0] < '0' || detail[0] > '9') return -1;
	char *end;
	long code = strtol(detail, &end, 10);
	return *end == ':' && code < 1000 ? (int)code : -1;
}

lf_next_t lf_after_error(const char *error, const char *detail, size_t batch) {
	if (!error) return LF_NEXT_UNREACHABLE;
	if (strcmp(error, "no_key") == 0) return LF_NEXT_NO_KEY;
	if (strcmp(error, "lastfm") != 0) return LF_NEXT_UNREACHABLE;
	switch (lastfm_code(detail)) {
	case 9: return LF_NEXT_STALE;
	case 6: return batch > 1 ? LF_NEXT_SINGLY : LF_NEXT_DROP_ONE;
	case 11: case 16: case 29: case -1: return LF_NEXT_UNREACHABLE;
	default: return LF_NEXT_REFUSED;
	}
}

bool lf_may_start(bool automatic, bool waiting, bool session, bool stale, bool sending, bool connected,
	bool downloading) {
	if (!waiting || !session || stale || sending) return false;
	return !automatic || (connected && !downloading);
}

const char *lf_signin_message(const char *error, const char *detail) {
	if (error && strcmp(error, "network") == 0) return TR_MARK("No Wi-Fi");
	if (error && strcmp(error, "no_key") == 0) return TR_MARK("Last.fm isn't set up on this build");
	if (error && strcmp(error, "lastfm") == 0 && lastfm_code(detail) == 4) return TR_MARK("Wrong username or password");
	return TR_MARK("Couldn't reach Last.fm");
}

const char *lf_problem_text(lf_next_t next) {
	switch (next) {
	case LF_NEXT_UNREACHABLE: return TR_MARK("Couldn't reach Last.fm");
	case LF_NEXT_REFUSED: return TR_MARK("Last.fm refused the request");
	case LF_NEXT_NO_KEY: return TR_MARK("Last.fm isn't set up on this build");
	default: return "";
	}
}

int64_t lf_started(int64_t now, uint64_t listened_ms) {
	uint64_t secs = listened_ms / 1000;
	return now > 0 && (uint64_t)now > secs ? now - (int64_t)secs : 0;
}

/* Appends s as the inside of a JSON string; false when it does not fit in the room left (and out is as it was). */
static bool put_escaped(char *out, size_t cap, size_t *len, const char *s) {
	size_t at = *len;
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		char buf[7];
		size_t n;
		if (c == '"' || c == '\\') n = (size_t)snprintf(buf, sizeof buf, "\\%c", c);
		else if (c < 0x20) n = (size_t)snprintf(buf, sizeof buf, "\\u%04x", c);
		else buf[0] = (char)c, n = 1;
		if (at + n >= cap) return false;
		memcpy(out + at, buf, n);
		at += n;
	}
	*len = at;
	return true;
}

static bool put_text(char *out, size_t cap, size_t *len, const char *s) {
	size_t n = strlen(s);
	if (*len + n >= cap) return false;
	memcpy(out + *len, s, n);
	*len += n;
	return true;
}

/* One play's line (with its newline) at out[*len]. */
static bool put_row(char *out, size_t cap, size_t *len, const ud_scrobble_t *r) {
	size_t at = *len;
	char num[64];
	snprintf(num, sizeof num, "{\"id\":%lld,\"artist\":\"", (long long)r->id);
	bool ok = put_text(out, cap, &at, num) && put_escaped(out, cap, &at, r->artist) &&
			  put_text(out, cap, &at, "\",\"title\":\"") && put_escaped(out, cap, &at, r->title) &&
			  put_text(out, cap, &at, "\",\"album\":\"") && put_escaped(out, cap, &at, r->album);
	snprintf(num, sizeof num, "\",\"started\":%lld,\"duration_s\":%d}\n", (long long)r->started, r->duration_s);
	if (!ok || !put_text(out, cap, &at, num)) return false;
	*len = at;
	return true;
}

size_t lf_batch_json(const char *session, const ud_scrobble_t *rows, size_t n, char *out, size_t cap) {
	size_t len = 0, done = 0;
	if (cap == 0) return 0;
	out[0] = '\0';
	if (!put_text(out, cap, &len, session) || !put_text(out, cap, &len, "\n")) {
		out[0] = '\0';
		return 0;
	}
	while (done < n && put_row(out, cap, &len, &rows[done])) done++;
	out[len] = '\0';
	return done;
}
