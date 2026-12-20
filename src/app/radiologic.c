/* The pure rules of internet radio (radiologic.h). */
#include "src/app/radiologic.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/core/utf8.h"

#define TEXT_MAX 1024 /* a decoded text's bytes, at most (longer ones are cut) */

/* ---- radio-play's lines ------------------------------------------------------------------------------------- */

typedef struct {
	const char *p, *end;
	char text[TEXT_MAX + 4];
	size_t text_len;
} json_t;

static void skip_ws(json_t *j) {
	while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')) j->p++;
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

static void put_bytes(json_t *j, const char *b, size_t n) {
	if (j->text_len + n > TEXT_MAX) return; /* too long: the rest is dropped */
	memcpy(j->text + j->text_len, b, n);
	j->text_len += n;
}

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

/* A string into j->text; raw bytes are copied a whole sequence at a time, and utf8_sanitize checks them when the
 * text is stored. */
static bool string(json_t *j) {
	skip_ws(j);
	if (j->p >= j->end || *j->p != '"') return false;
	j->p++;
	j->text_len = 0;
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

/* A number: its integer part in *v, 0 to INT_MAX (a sign, fraction and exponent are read; a negative is 0). */
static bool number(json_t *j, int *v) {
	skip_ws(j);
	bool neg = j->p < j->end && *j->p == '-';
	if (neg) j->p++;
	if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
	long n = 0;
	while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
		if (n < INT_MAX / 10) n = n * 10 + (*j->p - '0');
		else n = INT_MAX;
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
	*v = neg ? 0 : (int)n;
	return true;
}

bool radio_parse_line(const char *line, size_t len, radio_line_t *out) {
	static json_t j; /* its text is 1 KB: off the stack */
	memset(out, 0, sizeof *out);
	out->kind = RADIO_LINE_JUNK;
	if (!line) return false;
	j.p = line;
	j.end = line + len;
	bool format = false, title = false, error = false;
	if (!take(&j, '{')) goto junk;
	if (!take(&j, '}')) {
		do {
			if (!string(&j)) goto junk;
			char key[16] = ""; /* a longer key is none of ours */
			if (j.text_len < sizeof key) memcpy(key, j.text, j.text_len + 1);
			if (!take(&j, ':')) goto junk;
			skip_ws(&j);
			if (j.p >= j.end) goto junk;
			char *dst = NULL;
			size_t cap = 0;
			if (strcmp(key, "format") == 0) dst = out->format, cap = sizeof out->format, format = true;
			else if (strcmp(key, "title") == 0) dst = out->title, cap = sizeof out->title, title = true;
			else if (strcmp(key, "error") == 0) dst = out->error, cap = sizeof out->error, error = true;
			else if (strcmp(key, "detail") == 0) dst = out->detail, cap = sizeof out->detail;
			if (*j.p == '"') {
				if (!string(&j)) goto junk;
				if (dst) utf8_sanitize(j.text, j.text_len, dst, cap);
			} else if (*j.p == '-' || (*j.p >= '0' && *j.p <= '9')) {
				int v;
				if (!number(&j, &v)) goto junk;
				if (strcmp(key, "bitrate") == 0) out->bitrate = v;
			} else if (!(literal(&j, "true") || literal(&j, "false") || literal(&j, "null"))) {
				goto junk; /* a nested value: not one of ours */
			}
		} while (take(&j, ','));
		if (!take(&j, '}')) goto junk;
	}
	skip_ws(&j);
	if (j.p != j.end) goto junk;
	if (error) out->kind = RADIO_LINE_ERROR;
	else if (format) out->kind = RADIO_LINE_FORMAT;
	else if (title) out->kind = RADIO_LINE_TITLE;
	if (out->kind != RADIO_LINE_JUNK) return true;
junk:
	memset(out, 0, sizeof *out);
	out->kind = RADIO_LINE_JUNK;
	return false;
}

/* ---- the rest ----------------------------------------------------------------------------------------------- */

int radio_retry_wait_ms(int failures) {
	switch (failures) {
	case 1: return 2000;
	case 2: return 5000;
	case 3: return 10000;
	default: return -1;
	}
}

size_t radio_prebuffer_bytes(int kbps) {
	if (kbps <= 0) return 49152;
	if (kbps > 524) return 196608; /* 3 s of this would pass the cap: kbps * 375 */
	size_t n = (size_t)kbps * 1000 / 8 * 3;
	return n > 196608 ? 196608 : n;
}

/* The directory's codec as shown: "MP3", "AAC" (AAC+ too), "Vorbis", "Opus"; "" when unknown. */
static const char *codec_name(const char *codec) {
	if (!codec) return "";
	if (strcasecmp(codec, "MP3") == 0) return "MP3";
	if (strncasecmp(codec, "AAC", 3) == 0) return "AAC";
	if (strcasecmp(codec, "OGG") == 0) return "Vorbis";
	if (strcasecmp(codec, "OPUS") == 0) return "Opus";
	return codec;
}

void radio_station_line(const char *country, const char *codec, int kbps, char *out, size_t cap) {
	if (!out || cap == 0) return;
	const char *c = country ? country : "";
	const char *name = codec_name(codec);
	char fmt[48] = "";
	if (name[0] && kbps > 0) snprintf(fmt, sizeof fmt, "%s %d kbps", name, kbps);
	else if (name[0]) snprintf(fmt, sizeof fmt, "%s", name);
	else if (kbps > 0) snprintf(fmt, sizeof fmt, "%d kbps", kbps);
	if (c[0] && fmt[0]) snprintf(out, cap, "%s \xC2\xB7 %s", c, fmt);
	else snprintf(out, cap, "%s", c[0] ? c : fmt);
}

void radio_badge(const char *format, const char *codec, int kbps, char *out, size_t cap) {
	if (!out || cap == 0) return;
	const char *name = "";
	if (format && strcmp(format, "mp3") == 0) name = "MP3";
	else if (format && strcmp(format, "aac") == 0) name = "AAC";
	else if (format && strcmp(format, "ogg") == 0) name = codec && strcasecmp(codec, "OPUS") == 0 ? "Opus" : "Vorbis";
	if (name[0] && kbps > 0) snprintf(out, cap, "%s %d kbps", name, kbps);
	else snprintf(out, cap, "%s", name);
}

radio_codec_t radio_kind(const char *format, const uint8_t *head, size_t n) {
	if (!format) return RADIO_CODEC_NONE;
	if (strcmp(format, "mp3") == 0) return RADIO_CODEC_MP3;
	if (strcmp(format, "aac") == 0) return RADIO_CODEC_ADTS;
	if (strcmp(format, "ogg") != 0) return RADIO_CODEC_NONE;
	if (head && n >= 8)
		for (size_t i = 0; i + 8 <= n; i++)
			if (memcmp(head + i, "OpusHead", 8) == 0) return RADIO_CODEC_OPUS;
	return RADIO_CODEC_VORBIS;
}

bool radio_wifi_back_off(bool ours, bool wifi_on, bool pod_busy, bool spotify, bool lsend) {
	return ours && wifi_on && !pod_busy && !spotify && !lsend;
}

bool radio_touch_icon(const char *homepage, char *out, size_t cap) {
	if (cap) out[0] = '\0';
	if (!homepage || !cap) return false;
	size_t scheme = strncasecmp(homepage, "https://", 8) == 0 ? 8 : strncasecmp(homepage, "http://", 7) == 0 ? 7 : 0;
	if (!scheme) return false;
	size_t end = scheme + strcspn(homepage + scheme, "/?#");
	if (end == scheme) return false;
	for (size_t i = scheme; i < end; i++) /* no user, no spaces or controls: a plain host[:port] */
		if (homepage[i] == '@' || (unsigned char)homepage[i] <= ' ') return false;
	int n = snprintf(out, cap, "%.*s/apple-touch-icon.png", (int)end, homepage);
	if (n < 0 || (size_t)n >= cap) {
		out[0] = '\0';
		return false;
	}
	return true;
}

bool radio_budget_take(radio_budget_t *b, uint64_t now_ms, unsigned burst, uint64_t every_ms) {
	if (!b->started || now_ms < b->at_ms) {
		b->started = true;
		b->at_ms = now_ms;
		b->spent = 0;
	}
	uint64_t back = every_ms ? (now_ms - b->at_ms) / every_ms : b->spent;
	if (back >= b->spent) {
		b->spent = 0;
		b->at_ms = now_ms;
	} else {
		b->spent -= (unsigned)back;
		b->at_ms += back * every_ms;
	}
	if (b->spent >= burst) return false;
	b->spent++;
	return true;
}
