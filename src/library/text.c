#include "src/library/text.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* The Latin letters U+00C0-U+017F folded to their base letters; those not
 * listed (× and ÷) are kept as they are. */
static const struct {
	uint16_t lo, hi;
	char base[3];
} folds[] = {
	{0xC0, 0xC5, "a"},	 {0xC6, 0xC6, "ae"},  {0xC7, 0xC7, "c"},	{0xC8, 0xCB, "e"},	 {0xCC, 0xCF, "i"},
	{0xD0, 0xD0, "d"},	 {0xD1, 0xD1, "n"},	  {0xD2, 0xD6, "o"},	{0xD8, 0xD8, "o"},	 {0xD9, 0xDC, "u"},
	{0xDD, 0xDD, "y"},	 {0xDE, 0xDE, "th"},  {0xDF, 0xDF, "ss"},	{0xE0, 0xE5, "a"},	 {0xE6, 0xE6, "ae"},
	{0xE7, 0xE7, "c"},	 {0xE8, 0xEB, "e"},	  {0xEC, 0xEF, "i"},	{0xF0, 0xF0, "d"},	 {0xF1, 0xF1, "n"},
	{0xF2, 0xF6, "o"},	 {0xF8, 0xF8, "o"},	  {0xF9, 0xFC, "u"},	{0xFD, 0xFD, "y"},	 {0xFE, 0xFE, "th"},
	{0xFF, 0xFF, "y"},	 {0x100, 0x105, "a"}, {0x106, 0x10D, "c"},	{0x10E, 0x111, "d"}, {0x112, 0x11B, "e"},
	{0x11C, 0x123, "g"}, {0x124, 0x127, "h"}, {0x128, 0x131, "i"},	{0x132, 0x133, "ij"}, {0x134, 0x135, "j"},
	{0x136, 0x138, "k"}, {0x139, 0x142, "l"}, {0x143, 0x14B, "n"},	{0x14C, 0x151, "o"}, {0x152, 0x153, "oe"},
	{0x154, 0x159, "r"}, {0x15A, 0x161, "s"}, {0x162, 0x167, "t"},	{0x168, 0x173, "u"}, {0x174, 0x175, "w"},
	{0x176, 0x178, "y"}, {0x179, 0x17E, "z"}, {0x17F, 0x17F, "s"},
};

static const char *fold(uint32_t cp) {
	for (size_t i = 0; i < sizeof folds / sizeof folds[0]; i++)
		if (cp >= folds[i].lo && cp <= folds[i].hi)
			return folds[i].base;
	return NULL;
}

/* ASCII that is not a letter or a digit: punctuation, spaces, controls. */
static bool skippable(unsigned char c) {
	return c && c < 0x80 && !((c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z'));
}

static const char *skip_punct(const char *s) {
	while (skippable((unsigned char)*s))
		s++;
	return s;
}

/* The length of the character a lead byte starts (1 for a stray byte). */
static size_t char_len(unsigned char b) {
	if (b >= 0xF8)
		return 1;
	if (b >= 0xF0)
		return 4;
	if (b >= 0xE0)
		return 3;
	return b >= 0xC0 ? 2 : 1;
}

/* s lowercased and folded into out (cut between characters to fit cap - 1
 * bytes, NUL-terminated; cap > 0); returns its length. */
static size_t fold_into(const char *s, char *out, size_t cap) {
	size_t len = 0;
	const unsigned char *p = (const unsigned char *)s;
	while (*p) {
		char buf[4];
		const char *piece = buf;
		size_t n = 1, used = 1;
		if (*p < 0x80) {
			buf[0] = (char)(*p >= 'A' && *p <= 'Z' ? *p | 0x20 : *p);
		} else if (*p >= 0xC3 && *p <= 0xC5 && (p[1] & 0xC0) == 0x80) {
			uint32_t cp = (uint32_t)(*p & 0x1F) << 6 | (p[1] & 0x3F);
			const char *base = cp >= 0xC0 ? fold(cp) : NULL;
			used = 2;
			if (base) {
				piece = base;
				n = strlen(base);
			} else {
				memcpy(buf, p, 2);
				n = 2;
			}
		} else {
			/* Any other character is copied whole (to its end or the NUL). */
			n = char_len(*p);
			for (size_t k = 1; k < n; k++)
				if (!p[k]) {
					n = k;
					break;
				}
			memcpy(buf, p, n);
			used = n;
		}
		if (n > cap - 1 - len)
			break; /* cut between characters */
		memcpy(out + len, piece, n);
		len += n;
		p += used;
	}
	out[len] = '\0';
	return len;
}

size_t lib_sortkey(const char *utf8, bool strip_articles, char *out, size_t cap) {
	if (cap == 0)
		return 0;
	const char *s = skip_punct(utf8 ? utf8 : "");
	if (strip_articles) {
		static const char *const articles[] = {"the ", "a ", "an "};
		for (size_t i = 0; i < 3; i++) {
			size_t n = strlen(articles[i]);
			if (strncasecmp(s, articles[i], n) == 0) {
				const char *rest = skip_punct(s + n);
				if (*rest)
					s = rest;
				break;
			}
		}
	}
	size_t len = fold_into(s, out, cap);
	if (len == 0 && cap >= 2) {
		out[len++] = '\xff';
		out[len] = '\0';
	}
	return len;
}

static atomic_bool strip_articles = true;
static pthread_mutex_t dir_mu = PTHREAD_MUTEX_INITIALIZER;
static char music_dir[LIB_DIR_MAX] = "";
static char books_dir[LIB_DIR_MAX] = "Audiobooks";

/* Normalizes a relative SD card folder path into out (cap >= 1): strips
 * leading/trailing '/', rejects ".." or "." components and overflow. Returns
 * false when rejected. */
static bool normalize_rel_dir(const char *rel, char *out, size_t cap) {
	if (!rel || !out || cap == 0)
		return false;
	const char *p = rel;
	while (*p == '/')
		p++;
	size_t n = strlen(p);
	while (n > 0 && p[n - 1] == '/')
		n--;
	if (n == 0) {
		out[0] = '\0';
		return true;
	}
	size_t w = 0;
	for (size_t i = 0; i < n;) {
		size_t start = i;
		while (i < n && p[i] != '/')
			i++;
		size_t len = i - start;
		while (i < n && p[i] == '/')
			i++;
		if (len == 0)
			continue;
		if ((len == 1 && p[start] == '.') || (len == 2 && p[start] == '.' && p[start + 1] == '.'))
			return false;
		if (w + (w ? 1 : 0) + len >= cap)
			return false;
		if (w)
			out[w++] = '/';
		memcpy(out + w, p + start, len);
		w += len;
	}
	out[w] = '\0';
	return true;
}

void lib_set_music_dir(const char *rel) {
	char norm[LIB_DIR_MAX];
	if (!rel || !normalize_rel_dir(rel, norm, sizeof norm))
		norm[0] = '\0';
	pthread_mutex_lock(&dir_mu);
	snprintf(music_dir, sizeof music_dir, "%s", norm);
	pthread_mutex_unlock(&dir_mu);
}

void lib_music_dir(char *out, size_t cap) {
	if (!out || cap == 0)
		return;
	pthread_mutex_lock(&dir_mu);
	snprintf(out, cap, "%s", music_dir);
	pthread_mutex_unlock(&dir_mu);
}

void lib_set_books_dir(const char *rel) {
	char norm[LIB_DIR_MAX];
	if (!rel)
		snprintf(norm, sizeof norm, "%s", "Audiobooks");
	else if (!normalize_rel_dir(rel, norm, sizeof norm))
		snprintf(norm, sizeof norm, "%s", "Audiobooks");
	pthread_mutex_lock(&dir_mu);
	snprintf(books_dir, sizeof books_dir, "%s", norm);
	pthread_mutex_unlock(&dir_mu);
}

void lib_books_dir(char *out, size_t cap) {
	if (!out || cap == 0)
		return;
	pthread_mutex_lock(&dir_mu);
	snprintf(out, cap, "%s", books_dir);
	pthread_mutex_unlock(&dir_mu);
}

void lib_set_strip_articles(bool on) {
	atomic_store(&strip_articles, on);
}

bool lib_strip_articles(void) {
	return atomic_load(&strip_articles);
}

size_t lib_foldkey(const char *utf8, char *out, size_t cap) {
	return cap ? fold_into(utf8 ? utf8 : "", out, cap) : 0;
}

bool lib_is_book(const char *rel_path, const char *genre) {
	if (genre && strcasecmp(genre, "Audiobook") == 0)
		return true;
	if (!rel_path)
		return false;
	char bdir[LIB_DIR_MAX];
	lib_books_dir(bdir, sizeof bdir);
	if (bdir[0]) {
		size_t bl = strlen(bdir);
		if (strncasecmp(rel_path, bdir, bl) == 0 && rel_path[bl] == '/')
			return true;
	}
	size_t n = strlen(rel_path);
	return n >= 4 && strcasecmp(rel_path + n - 4, ".m4b") == 0;
}

/* Drop a partial character from the end of the len bytes a cut left. */
static void cut_clean(char *out, size_t len) {
	size_t lead = len;
	while (lead > 0 && ((unsigned char)out[lead - 1] & 0xC0) == 0x80)
		lead--;
	if (lead > 0 && (unsigned char)out[lead - 1] >= 0xC0 && lead - 1 + char_len((unsigned char)out[lead - 1]) > len)
		out[lead - 1] = '\0';
	else
		out[len] = '\0';
}

void lib_album_identity(const char *album, const char *album_artist, const char *folder, char *out, size_t cap) {
	if (cap == 0)
		return;
	album = album ? album : "";
	album_artist = album_artist ? album_artist : "";
	int n;
	if (album[0] && album_artist[0])
		n = snprintf(out, cap, "a\x1f%s\x1f%s", album, album_artist);
	else
		n = snprintf(out, cap, "f\x1f%s\x1f%s", album, folder ? folder : "");
	if (n >= 0 && (size_t)n >= cap)
		cut_clean(out, cap - 1);
}

void lib_format(char *out, size_t cap, const char *codec, int bits, uint32_t rate, uint32_t kbps) {
	if (cap == 0)
		return;
	codec = codec ? codec : "";
	if (strcmp(codec, "DSD") == 0) {
		/* By the DSD rate, as DSD is known: "DSD64", not "DSD 1/2822.4". */
		snprintf(out, cap, "%s", rate == 2822400 ? "DSD64" : rate == 5644800 ? "DSD128" : "DSD");
	} else if (bits > 0) {
		/* The rate in kHz, with no trailing zeros: 44.1, 96, 22.05. */
		char frac[5] = "";
		if (rate % 1000) {
			snprintf(frac, sizeof frac, ".%03u", (unsigned)(rate % 1000));
			for (size_t i = strlen(frac); frac[i - 1] == '0'; i--)
				frac[i - 1] = '\0';
		}
		snprintf(out, cap, "%s %d/%u%s", codec, bits, (unsigned)(rate / 1000), frac);
	} else if (kbps > 0) {
		snprintf(out, cap, "%s %uk", codec, (unsigned)kbps);
	} else {
		snprintf(out, cap, "%s", codec);
	}
}

bool lib_skipped_name(const char *name) {
	return name[0] == '.' || strcasecmp(name, "System Volume Information") == 0 ||
		   strcasecmp(name, "$RECYCLE.BIN") == 0;
}

static bool is_digit(char c) {
	return c >= '0' && c <= '9';
}

static const char *skip_blanks(const char *s) {
	while (*s == ' ' || *s == '\t')
		s++;
	return s;
}

bool lib_series_num(const char *part, double *out) {
	if (!part)
		return false;
	const char *p = skip_blanks(part);
	if (!is_digit(*p))
		return false;
	double v = 0;
	while (is_digit(*p))
		v = v * 10 + (*p++ - '0');
	if (*p == '.' && is_digit(p[1])) {
		/* The fraction's digits as a whole number over its power of ten: 12.25 is 12 + 25/100, exactly. */
		double frac = 0, scale = 1;
		for (p++; is_digit(*p); p++) {
			frac = frac * 10 + (*p - '0');
			scale *= 10;
		}
		v += frac / scale;
	}
	if (out)
		*out = v;
	return true;
}

void lib_series_lead(const char *part, char *out, size_t cap) {
	if (cap == 0)
		return;
	out[0] = '\0';
	if (!part)
		return;
	part = skip_blanks(part);
	size_t n = strlen(part);
	while (n > 0 && (part[n - 1] == ' ' || part[n - 1] == '\t'))
		n--;
	if (n == 0)
		return;
	const char *prefix = "Book ";
	if (lib_series_num(part, NULL)) {
		const char *slash = memchr(part, '/', n);
		if (slash) {
			n = (size_t)(slash - part);
			while (n > 0 && part[n - 1] == ' ')
				n--;
		}
	} else if (n > 5 && strncasecmp(part, "book ", 5) == 0) {
		prefix = "";
	}
	int len = snprintf(out, cap, "%s%.*s", prefix, (int)n, part);
	if (len >= 0 && (size_t)len >= cap)
		cut_clean(out, cap - 1);
}
