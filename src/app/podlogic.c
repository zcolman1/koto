/* The pure podcast rules (podlogic.h), apart from podcasts.c so that the unit tests can link them. */
#include "src/app/podlogic.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"

#define CLASHES_MAX 99
#define JSON_DEPTH_MAX 8
#define JSON_TEXT_MAX 4096 /* a decoded text's bytes, at most (longer ones are cut) */

/* ---- file names --------------------------------------------------------------------------------------------- */

/* The length of the longest prefix of s (len bytes, valid UTF-8) of at most max bytes that ends on a character. */
static size_t utf8_cut(const char *s, size_t len, size_t max) {
	if (len <= max) return len;
	size_t n = max;
	while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
	return n;
}

/* in made into one exFAT-safe name of at most max bytes in out (cap > max): valid UTF-8, the reserved and control
 * characters as '_', cut on a character boundary, trailing dots and spaces trimmed; "" stays "". */
static void safe_name(const char *in, size_t max, char *out, size_t cap) {
	char buf[1024];
	size_t n = utf8_sanitize(in ? in : "", in ? strlen(in) : 0, buf, sizeof buf);
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)buf[i];
		if (c < 0x20 || c == 0x7F || strchr("\"*/:<>?\\|", c)) buf[i] = '_';
	}
	n = utf8_cut(buf, n, max < cap - 1 ? max : cap - 1);
	while (n > 0 && (buf[n - 1] == '.' || buf[n - 1] == ' ')) n--;
	memcpy(out, buf, n);
	out[n] = '\0';
}

static const struct {
	const char *ext, *name; /* the extension seen, the one written */
} url_exts[] = {
	{"mp3", "mp3"}, {"m4a", "m4a"}, {"m4b", "m4b"}, {"mp4", "m4a"}, {"aac", "aac"}, {"flac", "flac"},
	{"ogg", "ogg"}, {"oga", "oga"}, {"opus", "opus"}, {"wav", "wav"},
};

static const struct {
	const char *type, *ext;
} mime_exts[] = {
	{"audio/mpeg", "mp3"}, {"audio/mp3", "mp3"}, {"audio/mpeg3", "mp3"}, {"audio/x-mpeg", "mp3"},
	{"audio/x-mp3", "mp3"}, {"audio/mp4", "m4a"}, {"audio/x-m4a", "m4a"}, {"audio/m4a", "m4a"},
	{"audio/x-m4b", "m4b"}, {"audio/aac", "aac"}, {"audio/aacp", "aac"}, {"audio/x-aac", "aac"},
	{"audio/flac", "flac"}, {"audio/x-flac", "flac"}, {"audio/ogg", "ogg"}, {"audio/vorbis", "ogg"},
	{"audio/opus", "opus"}, {"audio/wav", "wav"}, {"audio/x-wav", "wav"}, {"audio/wave", "wav"},
};

/* The extension for url_or_type (podlogic.h). */
static const char *extension(const char *s) {
	if (!s || !*s) return "mp3";
	const char *scheme = strstr(s, "://");
	if (scheme) {
		const char *path = strchr(scheme + 3, '/');
		size_t plen = path ? strcspn(path, "?#") : 0;
		const char *end = path ? path + plen : NULL, *dot = NULL;
		for (const char *p = path; p && p < end; p++) {
			if (*p == '.') dot = p;
			if (*p == '/') dot = NULL;
		}
		size_t n = dot ? (size_t)(end - dot - 1) : 0;
		for (size_t i = 0; n && i < sizeof url_exts / sizeof *url_exts; i++)
			if (strlen(url_exts[i].ext) == n && strncasecmp(dot + 1, url_exts[i].ext, n) == 0) return url_exts[i].name;
		return "mp3";
	}
	size_t n = strcspn(s, "; ");
	for (size_t i = 0; i < sizeof mime_exts / sizeof *mime_exts; i++)
		if (strlen(mime_exts[i].type) == n && strncasecmp(s, mime_exts[i].type, n) == 0) return mime_exts[i].ext;
	return "mp3";
}

bool pod_file_name(char *out, size_t cap, const char *show, int64_t published, const char *title,
	const char *url_or_type, bool (*exists)(const char *rel)) {
	if (!out || cap == 0) return false;
	out[0] = '\0';
	char folder[POD_NAME_MAX + 1], stem_in[1024], stem[POD_NAME_MAX + 1];
	safe_name(show, POD_NAME_MAX, folder, sizeof folder);
	if (!folder[0]) snprintf(folder, sizeof folder, "_");
	char date[16] = "";
	time_t t = (time_t)published;
	struct tm tm;
	if (published > 0 && gmtime_r(&t, &tm)) strftime(date, sizeof date, "%Y-%m-%d", &tm);
	snprintf(stem_in, sizeof stem_in, "%s%s%s", date, date[0] && title && *title ? " " : "", title ? title : "");
	const char *ext = extension(url_or_type);
	for (int k = 1; k <= CLASHES_MAX; k++) {
		char suffix[8] = "";
		if (k > 1) snprintf(suffix, sizeof suffix, " (%d)", k);
		safe_name(stem_in, POD_NAME_MAX - strlen(suffix) - 1 - strlen(ext), stem, sizeof stem);
		if (!stem[0]) snprintf(stem, sizeof stem, "_");
		int n = snprintf(out, cap, POD_DIR "/%s/%s%s.%s", folder, stem, suffix, ext);
		if (n < 0 || (size_t)n >= cap) {
			out[0] = '\0';
			return false;
		}
		if (!exists || !exists(out)) return true;
	}
	out[0] = '\0';
	return false;
}

/* Whether a comes before b in the show's order: published, then id, oldest first. */
static bool qep_before(const pod_qep_t *a, const pod_qep_t *b) {
	return a->published != b->published ? a->published < b->published : a->id < b->id;
}

size_t pod_queue_build(const pod_qep_t *eps, size_t n, int64_t tapped, int64_t *out, size_t cap) {
	const pod_qep_t *t = NULL;
	for (size_t i = 0; i < n; i++)
		if (eps[i].id == tapped) t = &eps[i];
	if (!t || !t->downloaded || !cap) return 0;
	size_t k = 0;
	out[k++] = t->id;
	/* The later ones, oldest first: pick the earliest after the last one picked. */
	const pod_qep_t *last = t;
	while (k < cap) {
		const pod_qep_t *best = NULL;
		for (size_t i = 0; i < n; i++) {
			const pod_qep_t *e = &eps[i];
			if (!e->downloaded || e->played || !qep_before(last, e)) continue;
			if (!best || qep_before(e, best)) best = e;
		}
		if (!best) break;
		out[k++] = best->id;
		last = best;
	}
	return k;
}

/* ---- the rest of the rules ---------------------------------------------------------------------------------- */

bool pod_space_ok(uint64_t free_bytes, uint64_t size) {
	if (!size) size = POD_UNKNOWN_SIZE;
	return free_bytes >= size && free_bytes - size >= POD_FLOOR_BYTES;
}

uint64_t pod_download_max(uint64_t part_bytes, uint64_t free_bytes) {
	uint64_t room = free_bytes > POD_FLOOR_BYTES ? free_bytes - POD_FLOOR_BYTES : 0;
	uint64_t max = part_bytes + room;
	return max < part_bytes ? UINT64_MAX : max ? max : 1;
}

void pod_cover_key(const char *url, char out[17]) {
	out[0] = '\0';
	if (!url || !*url) return;
	uint64_t h = 14695981039346656037u; /* FNV-1a */
	for (const char *c = url; *c; c++) {
		h ^= (uint64_t)(unsigned char)*c;
		h *= 1099511628211u;
	}
	snprintf(out, 17, "S%015llx", (unsigned long long)(h & 0xFFFFFFFFFFFFFFFu));
}

void pod_import_text(int subscribed, int failed, char *out, size_t cap) {
	int n = snprintf(out, cap, trn("Subscribed to %d show", "Subscribed to %d shows", (long)subscribed), subscribed);
	/* TR: appended to "Subscribed to 3 shows": starts with a comma and a space. */
	if (failed > 0 && n >= 0 && (size_t)n < cap) snprintf(out + n, cap - (size_t)n, trn(", %d failed", ", %d failed", (long)failed), failed);
}

bool pod_wifi_back_off(bool ours, bool wifi_on, bool spotify_running, bool lsend_running, bool radio) {
	return ours && wifi_on && !spotify_running && !lsend_running && !radio;
}

bool pod_wifi_still_ours(bool ours, bool wifi_on, bool spotify_running, bool lsend_running, bool radio) {
	return ours && wifi_on && (spotify_running || lsend_running || radio);
}

bool pod_cover_gone(const char *error) {
	if (error && strcmp(error, "too-big") == 0) return true;
	return error && strncmp(error, "http-4", 6) == 0 && error[6] && strcmp(error, "http-408") != 0 &&
		   strcmp(error, "http-429") != 0;
}

/* ---- r1net's lines: a small JSON reader ---------------------------------------------------------------------- */

typedef struct {
	const char *p, *end;
	char text[JSON_TEXT_MAX]; /* the string just read */
	size_t text_len;
	bool full; /* a sequence did not fit: the rest of the string is dropped */
} json_t;

static void skip_ws(json_t *j) {
	while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')) j->p++;
}

/* Appends one whole character's bytes to the text, unless one did not fit before. */
static void put_bytes(json_t *j, const char *b, size_t n) {
	if (j->full || j->text_len + n >= sizeof j->text) {
		j->full = true;
		return;
	}
	memcpy(j->text + j->text_len, b, n);
	j->text_len += n;
}

static bool take(json_t *j, char c) {
	skip_ws(j);
	if (j->p < j->end && *j->p == c) {
		j->p++;
		return true;
	}
	return false;
}

static bool literal(json_t *j, const char *word) {
	size_t n = strlen(word);
	if ((size_t)(j->end - j->p) < n || memcmp(j->p, word, n) != 0) return false;
	j->p += n;
	return true;
}

/* Appends cp to the text as UTF-8; once one does not fit, the text ends there (on a character boundary). */
static void put_cp(json_t *j, uint32_t cp) {
	char b[4];
	size_t n;
	if (cp < 0x80) b[0] = (char)cp, n = 1;
	else if (cp < 0x800) b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F)), n = 2;
	else if (cp < 0x10000)
		b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | (cp >> 6 & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F)), n = 3;
	else
		b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | (cp >> 12 & 0x3F)), b[2] = (char)(0x80 | (cp >> 6 & 0x3F)),
		b[3] = (char)(0x80 | (cp & 0x3F)), n = 4;
	put_bytes(j, b, n);
}

static bool hex4(json_t *j, uint32_t *v) {
	if (j->end - j->p < 4) return false;
	*v = 0;
	for (int i = 0; i < 4; i++) {
		char c = *j->p++;
		*v <<= 4;
		if (c >= '0' && c <= '9') *v |= (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f') *v |= (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') *v |= (uint32_t)(c - 'A' + 10);
		else return false;
	}
	return true;
}

/* A string into j->text (NUL-terminated, cut on a character boundary when long); raw bytes are copied a whole
 * sequence at a time, and utf8_sanitize checks them when the text is stored. */
static bool string(json_t *j) {
	skip_ws(j);
	if (j->p >= j->end || *j->p != '"') return false;
	j->p++;
	j->text_len = 0;
	j->full = false;
	while (j->p < j->end && *j->p != '"') {
		unsigned char c = (unsigned char)*j->p;
		if (c < 0x20) return false;
		if (c == '\\') {
			if (++j->p >= j->end) return false;
			char e = *j->p++;
			uint32_t cp;
			switch (e) {
			case '"': cp = '"'; break;
			case '\\': cp = '\\'; break;
			case '/': cp = '/'; break;
			case 'b': cp = '\b'; break;
			case 'f': cp = '\f'; break;
			case 'n': cp = '\n'; break;
			case 'r': cp = '\r'; break;
			case 't': cp = '\t'; break;
			case 'u':
				if (!hex4(j, &cp)) return false;
				if (cp >= 0xD800 && cp < 0xDC00) { /* a pair's first half: the second must follow */
					uint32_t lo;
					if (j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
						j->p += 2;
						if (!hex4(j, &lo)) return false;
						cp = lo >= 0xDC00 && lo < 0xE000 ? 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00) : 0xFFFD;
					} else {
						cp = 0xFFFD;
					}
				} else if (cp >= 0xDC00 && cp < 0xE000) {
					cp = 0xFFFD;
				}
				break;
			default: return false;
			}
			put_cp(j, cp);
		} else {
			size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
			size_t k = 1;
			while (k < n && j->p + k < j->end && ((unsigned char)j->p[k] & 0xC0) == 0x80) k++;
			put_bytes(j, j->p, k);
			j->p += k;
		}
	}
	if (j->p >= j->end) return false;
	j->p++;
	j->text[j->text_len] = '\0';
	return true;
}

/* A number: its integer part in *v (a fraction and an exponent are read and dropped). */
static bool number(json_t *j, int64_t *v) {
	skip_ws(j);
	bool neg = j->p < j->end && *j->p == '-';
	if (neg) j->p++;
	if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
	uint64_t n = 0;
	while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
		if (n < UINT64_MAX / 10) n = n * 10 + (uint64_t)(*j->p - '0');
		j->p++;
	}
	if (j->p < j->end && *j->p == '.') {
		j->p++;
		while (j->p < j->end && *j->p >= '0' && *j->p <= '9') j->p++;
	}
	if (j->p < j->end && (*j->p == 'e' || *j->p == 'E')) {
		j->p++;
		if (j->p < j->end && (*j->p == '+' || *j->p == '-')) j->p++;
		while (j->p < j->end && *j->p >= '0' && *j->p <= '9') j->p++;
	}
	if (n > INT64_MAX) n = INT64_MAX;
	*v = neg ? -(int64_t)n : (int64_t)n;
	return true;
}

/* What a line's keys said, as it is read. */
typedef struct {
	bool done, show, ep, progress, feed, error, session, scrobble, station, update;
} seen_t;

static bool value(json_t *j, int depth);

/* Stores the text just read under parent.key, when it is one of the line's. */
static void store_text(json_t *j, const char *parent, const char *key, pod_line_t *o, seen_t *s) {
	char *dst = NULL;
	size_t cap = 0;
#define TO(field) (dst = o->field, cap = sizeof o->field)
	if (!parent) {
		if (strcmp(key, "title") == 0) TO(title);
		else if (strcmp(key, "author") == 0) TO(author);
		else if (strcmp(key, "artwork") == 0) TO(artwork);
		else if (strcmp(key, "feed") == 0) TO(feed), s->feed = true;
		else if (strcmp(key, "error") == 0) TO(error), s->error = true;
		else if (strcmp(key, "detail") == 0) TO(detail);
	} else if (strcmp(parent, "show") == 0) {
		if (strcmp(key, "title") == 0) TO(title);
		else if (strcmp(key, "author") == 0) TO(author);
		else if (strcmp(key, "artwork") == 0) TO(artwork);
	} else if (strcmp(parent, "ep") == 0) {
		if (strcmp(key, "guid") == 0) TO(guid);
		else if (strcmp(key, "title") == 0) TO(title);
		else if (strcmp(key, "url") == 0) TO(url);
		else if (strcmp(key, "type") == 0) TO(type);
	} else if (strcmp(parent, "session") == 0) {
		if (strcmp(key, "name") == 0) TO(lf_name);
		else if (strcmp(key, "key") == 0) TO(lf_key);
	} else if (strcmp(parent, "update") == 0) {
		if (strcmp(key, "version") == 0) TO(up_version);
		else if (strcmp(key, "sha256") == 0) TO(up_sha256);
	} else if (strcmp(parent, "station") == 0) {
		if (strcmp(key, "uuid") == 0) TO(st_uuid);
		else if (strcmp(key, "name") == 0) TO(title);
		else if (strcmp(key, "url") == 0) TO(url);
		else if (strcmp(key, "favicon") == 0) TO(artwork);
		else if (strcmp(key, "codec") == 0) TO(st_codec);
		else if (strcmp(key, "country") == 0) TO(st_country);
		else if (strcmp(key, "homepage") == 0) TO(st_homepage);
	}
#undef TO
	if (dst) utf8_sanitize(j->text, j->text_len, dst, cap);
}

static void store_number(int64_t v, const char *parent, const char *key, pod_line_t *o) {
	uint64_t u = v < 0 ? 0 : (uint64_t)v;
	if (!parent) {
		if (strcmp(key, "count") == 0) o->count = u;
		else if (strcmp(key, "size") == 0) o->size = u;
	} else if (strcmp(parent, "ep") == 0) {
		if (strcmp(key, "published") == 0) o->published = v;
		else if (strcmp(key, "duration_ms") == 0) o->duration_ms = u;
		else if (strcmp(key, "size") == 0) o->size = u;
	} else if (strcmp(parent, "progress") == 0) {
		if (strcmp(key, "have") == 0) o->have = u;
		else if (strcmp(key, "total") == 0) o->total = u;
	} else if (strcmp(parent, "scrobble") == 0) {
		if (strcmp(key, "id") == 0) o->lf_id = v;
		else if (strcmp(key, "ignored") == 0) o->lf_ignored = v > INT_MAX ? INT_MAX : v < INT_MIN ? INT_MIN : (int)v;
	} else if (strcmp(parent, "update") == 0) {
		if (strcmp(key, "size") == 0) o->size = u;
	} else if (strcmp(parent, "station") == 0) {
		if (strcmp(key, "bitrate") == 0) o->st_bitrate = v < 0 ? 0 : v > INT_MAX ? INT_MAX : (int)v;
	}
}

/* An object's members, stored; parent is the key it is under (NULL: the line itself). Values of other kinds and
 * deeper objects are read and dropped. */
static bool object(json_t *j, int depth, const char *parent, pod_line_t *o, seen_t *s) {
	if (!take(j, '{')) return false;
	if (take(j, '}')) return true;
	do {
		if (!string(j)) return false;
		char key[32] = ""; /* a longer key is none of ours */
		if (j->text_len < sizeof key) memcpy(key, j->text, j->text_len + 1);
		if (!take(j, ':')) return false;
		skip_ws(j);
		if (j->p >= j->end) return false;
		bool *under = depth != 0 || *j->p != '{' ? NULL
			: strcmp(key, "show") == 0 ? &s->show
			: strcmp(key, "ep") == 0 ? &s->ep
			: strcmp(key, "progress") == 0 ? &s->progress
			: strcmp(key, "session") == 0 ? &s->session
			: strcmp(key, "scrobble") == 0 ? &s->scrobble
			: strcmp(key, "update") == 0 ? &s->update
			: strcmp(key, "station") == 0 ? &s->station : NULL;
		if (under) {
			if (!object(j, depth + 1, key, o, s)) return false;
			*under = true;
		} else if (*j->p == '"') {
			if (!string(j)) return false;
			store_text(j, parent, key, o, s);
		} else if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9')) {
			int64_t v;
			if (!number(j, &v)) return false;
			store_number(v, parent, key, o);
		} else if (depth == 0 && strcmp(key, "done") == 0 && literal(j, "true")) {
			s->done = true;
		} else if (!value(j, depth + 1)) {
			return false;
		}
	} while (take(j, ','));
	return take(j, '}');
}

/* Any value, read and dropped. */
static bool value(json_t *j, int depth) {
	if (depth > JSON_DEPTH_MAX) return false;
	skip_ws(j);
	if (j->p >= j->end) return false;
	char c = *j->p;
	if (c == '{') {
		j->p++;
		if (take(j, '}')) return true;
		do {
			if (!string(j) || !take(j, ':') || !value(j, depth + 1)) return false;
		} while (take(j, ','));
		return take(j, '}');
	}
	if (c == '[') {
		j->p++;
		if (take(j, ']')) return true;
		do {
			if (!value(j, depth + 1)) return false;
		} while (take(j, ','));
		return take(j, ']');
	}
	if (c == '"') return string(j);
	if (c == '-' || (c >= '0' && c <= '9')) {
		int64_t v;
		return number(j, &v);
	}
	return literal(j, "true") || literal(j, "false") || literal(j, "null");
}

bool pod_line_parse(const char *line, size_t len, pod_line_t *out) {
	static json_t j; /* its text is 4 KB: off the stack */
	memset(out, 0, sizeof *out);
	out->kind = POD_LINE_JUNK;
	if (!line) return false;
	j.p = line;
	j.end = line + len;
	seen_t s = {0};
	if (!object(&j, 0, NULL, out, &s)) goto junk;
	skip_ws(&j);
	if (j.p != j.end) goto junk;
	if (s.error) out->kind = POD_LINE_ERROR;
	else if (s.done) out->kind = POD_LINE_DONE;
	else if (s.show) out->kind = POD_LINE_SHOW;
	else if (s.ep) out->kind = POD_LINE_EP;
	else if (s.progress) out->kind = POD_LINE_PROGRESS;
	else if (s.feed) out->kind = POD_LINE_RESULT;
	else if (s.session) out->kind = POD_LINE_LF_SESSION;
	else if (s.scrobble) out->kind = POD_LINE_LF_SCROBBLE;
	else if (s.update) out->kind = POD_LINE_UPDATE;
	else if (s.station && out->st_uuid[0]) out->kind = POD_LINE_STATION;
	if (out->kind != POD_LINE_JUNK) return true;
junk:
	memset(out, 0, sizeof *out);
	out->kind = POD_LINE_JUNK;
	return false;
}
