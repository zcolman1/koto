#include "src/library/m3u.h"

#include "src/core/utf8.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Where the card is mounted, or was when a playlist was written elsewhere:
 * an absolute entry under one of these is taken from the root. */
static const char *const card_prefixes[] = {"/data/mnt/sd_0", "/mnt/sd_0", "/sdcard"};

/* Windows-1252's 0x80-0x9F (0: undefined). The rest is ISO-8859-1. */
static const uint16_t cp1252_80[32] = {
	0x20AC, 0,		0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
	0x2039, 0x0152, 0,		0x017D, 0,		0,		0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
	0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,		0x017E, 0x0178,
};

/* in (n bytes) read as Windows-1252, as UTF-8 into out (3n + 1 bytes). */
static void from_cp1252(const unsigned char *in, size_t n, char *out) {
	size_t o = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned c = in[i];
		if (c >= 0x80 && c < 0xA0)
			c = cp1252_80[c - 0x80] ? cp1252_80[c - 0x80] : 0xFFFD;
		if (c < 0x80) {
			out[o++] = (char)c;
		} else if (c < 0x800) {
			out[o++] = (char)(0xC0 | c >> 6);
			out[o++] = (char)(0x80 | (c & 0x3F));
		} else {
			out[o++] = (char)(0xE0 | c >> 12);
			out[o++] = (char)(0x80 | (c >> 6 & 0x3F));
			out[o++] = (char)(0x80 | (c & 0x3F));
		}
	}
	out[o] = '\0';
}

static bool ascii_alpha(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* "scheme://...", the scheme two characters or more (so "C://" is a drive). */
static bool is_url(const char *s) {
	if (!ascii_alpha(s[0]))
		return false;
	size_t i = 1;
	while (ascii_alpha(s[i]) || (s[i] >= '0' && s[i] <= '9') || s[i] == '+' || s[i] == '-' || s[i] == '.')
		i++;
	return i >= 2 && strncmp(s + i, "://", 3) == 0;
}

/* The length of prefix (n bytes) when path is it or starts with it and a '/', else 0. */
static size_t dir_prefix(const char *path, const char *prefix, size_t n) {
	return n > 0 && strncmp(path, prefix, n) == 0 && (path[n] == '/' || path[n] == '\0') ? n : 0;
}

/* Appends path (n bytes, '/'-separated) to rel (*rl bytes, no leading or
 * trailing slash): empty and "." segments are dropped, ".." drops the last
 * segment. False when ".." would go above rel's start (the root). rel has
 * room for *rl + n + 1 bytes. */
static bool append(char *rel, size_t *rl, const char *path, size_t n) {
	size_t i = 0;
	while (i < n) {
		while (i < n && path[i] == '/')
			i++;
		size_t s = i;
		while (i < n && path[i] != '/')
			i++;
		size_t k = i - s;
		if (k == 0 || (k == 1 && path[s] == '.'))
			continue;
		if (k == 2 && path[s] == '.' && path[s + 1] == '.') {
			if (*rl == 0)
				return false;
			while (*rl > 0 && rel[*rl - 1] != '/')
				(*rl)--;
			if (*rl > 0)
				(*rl)--;
			continue;
		}
		if (*rl)
			rel[(*rl)++] = '/';
		memcpy(rel + *rl, path + s, k);
		*rl += k;
	}
	return true;
}

/* A buffer of at least n bytes. */
static bool reserve(char **buf, size_t *cap, size_t n) {
	if (n <= *cap)
		return true;
	char *b = realloc(*buf, n);
	if (!b)
		return false;
	*buf = b;
	*cap = n;
	return true;
}

void m3u_free(char **paths, size_t n) {
	if (!paths)
		return;
	for (size_t i = 0; i < n; i++)
		free(paths[i]);
	free(paths);
}

/* UTF-16 (len bytes, no byte order mark) as UTF-8 to out, or only measured when out is NULL: its length. */
static size_t utf16_text(const uint8_t *in, size_t len, bool le, char *out, bool *bad) {
	size_t n = 0;
	*bad = len % 2 != 0;
	for (size_t i = 0; i + 1 < len; i += 2) {
		uint32_t c = (uint32_t)in[i + le] << 8 | in[i + !le];
		if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
			uint32_t lo = (uint32_t)in[i + 2 + le] << 8 | in[i + 2 + !le];
			if (lo >= 0xDC00 && lo < 0xE000) {
				c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
				i += 2;
			}
		}
		if (c >= 0xD800 && c < 0xE000) {
			c = 0xFFFD; /* a lone surrogate */
			*bad = true;
		}
		if (c == 0)
			*bad = true;
		size_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
		if (out) {
			static const uint8_t lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
			for (size_t j = k - 1; j > 0; j--, c >>= 6)
				out[n + j] = (char)(0x80 | (c & 0x3F));
			out[n] = (char)(lead[k] | c);
		}
		n += k;
	}
	return n;
}

bool m3u_to_utf8(char **text, size_t *len, size_t max, bool *bad) {
	const uint8_t *in = (const uint8_t *)*text;
	bool broken = false, ok = true;
	bool le = *len >= 2 && in[0] == 0xFF && in[1] == 0xFE, be = *len >= 2 && in[0] == 0xFE && in[1] == 0xFF;
	if (le || be) {
		size_t n = utf16_text(in + 2, *len - 2, le, NULL, &broken);
		char *out = n <= max ? malloc(n + 1) : NULL;
		ok = out != NULL;
		if (ok) {
			utf16_text(in + 2, *len - 2, le, out, &broken);
			out[n] = '\0';
		}
		free(*text);
		*text = out;
		*len = ok ? n : 0;
	}
	if (bad)
		*bad = broken;
	return ok;
}

size_t m3u_parse(const char *text, size_t len, const char *playlist_dir, const char *root, char ***paths) {
	return m3u_parse_max(text, len, playlist_dir, root, M3U_MAX_ENTRIES, NULL, paths);
}

/* m3u_parse_max, and *listed (if not NULL) the entries of the whole file: those past max or M3U_BYTES_MAX are
 * resolved and counted, not kept. */
static size_t parse(const char *text, size_t len, const char *playlist_dir, const char *root, size_t max, bool *more,
					size_t *listed, char ***paths) {
	if (more)
		*more = false;
	if (listed)
		*listed = 0;
	if (!paths)
		return 0;
	*paths = NULL;
	if (!text || !root)
		return 0;
	size_t rootl = strlen(root);
	while (rootl > 0 && root[rootl - 1] == '/')
		rootl--;
	/* The playlist's folder relative to the root, for relative entries; NULL when it is not under it. */
	const char *dir_rel = NULL;
	size_t dirl = 0;
	if (playlist_dir) {
		size_t pl = strlen(playlist_dir);
		while (pl > rootl && playlist_dir[pl - 1] == '/')
			pl--;
		if (pl >= rootl && strncmp(playlist_dir, root, rootl) == 0 && (pl == rootl || playlist_dir[rootl] == '/')) {
			dir_rel = playlist_dir + rootl;
			dirl = pl - rootl;
		}
	}

	char **v = NULL, *line = NULL, *rel = NULL;
	size_t n = 0, vcap = 0, linecap = 0, relcap = 0, bytes = 0, past = 0;
	bool ok = true, full = false;
	size_t pos = len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
	while (ok && pos < len) {
		size_t s = pos;
		while (pos < len && text[pos] != '\r' && text[pos] != '\n')
			pos++;
		size_t e = pos;
		if (pos < len)
			pos++; /* a CRLF leaves an empty line, skipped */
		while (s < e && (text[s] == ' ' || text[s] == '\t'))
			s++;
		while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t'))
			e--;
		size_t ll = e - s;
		if (ll == 0 || ll >= M3U_LINE_MAX || text[s] == '#' || memchr(text + s, '\0', ll))
			continue;
		if (!(ok = reserve(&line, &linecap, 3 * ll + 1)))
			break;
		if (utf8_valid((const uint8_t *)text + s, ll)) {
			memcpy(line, text + s, ll);
			line[ll] = '\0';
		} else {
			from_cp1252((const unsigned char *)text + s, ll, line);
		}
		if (is_url(line))
			continue;
		for (char *c = line; *c; c++)
			if (*c == '\\')
				*c = '/';

		const char *p = line;
		bool from_root = false;
		if (ascii_alpha(p[0]) && p[1] == ':') {
			p += 2;
			from_root = true;
		} else if (p[0] == '/') {
			from_root = true;
			size_t k = root[0] == '/' ? dir_prefix(p, root, rootl) : 0;
			for (size_t i = 0; !k && i < sizeof card_prefixes / sizeof card_prefixes[0]; i++)
				k = dir_prefix(p, card_prefixes[i], strlen(card_prefixes[i]));
			p += k;
		}
		size_t pn = strlen(p), rl = 0;
		if (!(ok = reserve(&rel, &relcap, dirl + pn + 2)))
			break;
		if (!from_root && (!dir_rel || !append(rel, &rl, dir_rel, dirl)))
			continue;
		if (!append(rel, &rl, p, pn) || rl == 0 || rootl + 1 + rl >= M3U_LINE_MAX)
			continue; /* outside the root, or the root itself; or longer than a path can be */
		if (full || n == max || bytes + rootl + 1 + rl + 1 > M3U_BYTES_MAX) {
			if (more)
				*more = true;
			if (!listed)
				break;
			full = true; /* (no later entry is kept, even one that would fit) */
			past++;
			continue;
		}
		bytes += rootl + 1 + rl + 1;

		if (n == vcap) {
			size_t ncap = vcap ? vcap * 2 : 64;
			char **nv = realloc(v, ncap * sizeof *nv);
			if (!(ok = nv != NULL))
				break;
			v = nv;
			vcap = ncap;
		}
		char *full = malloc(rootl + 1 + rl + 1);
		if (!(ok = full != NULL))
			break;
		memcpy(full, root, rootl);
		full[rootl] = '/';
		memcpy(full + rootl + 1, rel, rl);
		full[rootl + 1 + rl] = '\0';
		v[n++] = full;
	}
	free(line);
	free(rel);
	if (!ok || n == 0) {
		m3u_free(v, n);
		return 0;
	}
	if (listed)
		*listed = n + past;
	*paths = v;
	return n;
}

size_t m3u_parse_max(const char *text, size_t len, const char *playlist_dir, const char *root, size_t max, bool *more,
					 char ***paths) {
	return parse(text, len, playlist_dir, root, max, more, NULL, paths);
}

size_t m3u_parse_listed(const char *text, size_t len, const char *playlist_dir, const char *root, size_t *listed,
						char ***paths) {
	return parse(text, len, playlist_dir, root, M3U_MAX_ENTRIES, NULL, listed, paths);
}

/* How many of playlist_dir's folders (dl bytes, no trailing slash) path does not sit in, and where path's remainder
 * starts. Whole folders only: "/r/a" is not in "/r/ab/c". */
static size_t up_from(const char *dir, size_t dl, const char *path, const char **rest) {
	size_t i = 0;
	bool same = true;
	size_t up = 0;
	*rest = path;
	while (i < dl) {
		size_t s = i + 1; /* past the '/' */
		size_t e = s;
		while (e < dl && dir[e] != '/')
			e++;
		same = same && strncmp(path + i, dir + i, e - i) == 0 && path[e] == '/';
		if (same) {
			*rest = path + e + 1;
		} else {
			up++;
		}
		i = e;
	}
	return up;
}

char *m3u_write(const m3u_entry_t *e, size_t n, const char *playlist_dir, const char *root, size_t *len) {
	(void)root; /* paths under it are all that is given; the shared folders are found from the paths themselves */
	size_t dl = strlen(playlist_dir);
	while (dl > 1 && playlist_dir[dl - 1] == '/')
		dl--;
	if (dl == 1)
		dl = 0; /* the directory is "/" */
	size_t cap = 9;
	for (size_t i = 0; i < n; i++)
		cap += 9 + (e[i].extinf ? strlen(e[i].extinf) : 0) + 1 + 3 * (dl / 2 + 1) + strlen(e[i].path) + 2;
	char *out = malloc(cap + 1);
	if (!out)
		return NULL;
	size_t o = 0;
	memcpy(out, "#EXTM3U\n", 8);
	o = 8;
	for (size_t i = 0; i < n; i++) {
		if (e[i].extinf)
			o += (size_t)sprintf(out + o, "#EXTINF:%s\n", e[i].extinf);
		const char *rest;
		for (size_t up = up_from(playlist_dir, dl, e[i].path, &rest); up > 0; up--) {
			memcpy(out + o, "../", 3);
			o += 3;
		}
		size_t rl = strlen(rest);
		memcpy(out + o, rest, rl);
		out[o + rl] = '\n';
		o += rl + 1;
	}
	out[o] = '\0';
	if (len)
		*len = o;
	return out;
}
