#include "src/core/utf8.h"

#include <stdbool.h>
#include <string.h>

/* The output side shared by every converter: code points go in one at a
 * time; leading whitespace is dropped, and once a character does not fit,
 * nothing more is written (so the cut falls between characters). */
typedef struct {
	char *out;
	size_t cap, len;
	bool full;
	uint32_t pending; /* a code point held back to see if a mark follows */
	bool has_pending;
} sink_t;

#include "src/core/utf8_nfc_table.h"

static bool is_space(uint32_t c) {
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static void emit(sink_t *s, uint32_t c) {
	if (s->full)
		return;
	uint8_t b[4];
	size_t n;
	if (c < 0x80) {
		b[0] = (uint8_t)c;
		n = 1;
	} else if (c < 0x800) {
		b[0] = (uint8_t)(0xc0 | c >> 6);
		b[1] = (uint8_t)(0x80 | (c & 0x3f));
		n = 2;
	} else if (c < 0x10000) {
		b[0] = (uint8_t)(0xe0 | c >> 12);
		b[1] = (uint8_t)(0x80 | (c >> 6 & 0x3f));
		b[2] = (uint8_t)(0x80 | (c & 0x3f));
		n = 3;
	} else {
		b[0] = (uint8_t)(0xf0 | c >> 18);
		b[1] = (uint8_t)(0x80 | (c >> 12 & 0x3f));
		b[2] = (uint8_t)(0x80 | (c >> 6 & 0x3f));
		b[3] = (uint8_t)(0x80 | (c & 0x3f));
		n = 4;
	}
	if (s->cap == 0 || n > s->cap - 1 - s->len) {
		s->full = true;
		return;
	}
	for (size_t k = 0; k < n; k++)
		s->out[s->len++] = (char)b[k];
}

/* The precomposed character for base + mark, or 0. */
static uint32_t compose(uint32_t base, uint32_t mark) {
	size_t lo = 0, hi = sizeof nfc_pairs / sizeof nfc_pairs[0];
	if (base > 0xffff) return 0; /* the key packs the base into 16 bits */
	uint32_t key = base << 16 | mark;
	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		uint32_t k = (uint32_t)nfc_pairs[mid].base << 16 | nfc_pairs[mid].mark;
		if (k == key)
			return nfc_pairs[mid].composed;
		if (k < key)
			lo = mid + 1;
		else
			hi = mid;
	}
	return 0;
}

static void flush(sink_t *s) {
	if (s->has_pending)
		emit(s, s->pending);
	s->has_pending = false;
}

/* Normalises to NFC for Latin: a base followed by a combining mark
 * (U+0300-U+036F) becomes the precomposed character when Unicode has one;
 * otherwise both stay as they are. */
static void put(sink_t *s, uint32_t c) {
	if (s->full)
		return;
	if (c >= 0x300 && c <= 0x36f && s->has_pending) {
		uint32_t r = compose(s->pending, c);
		if (r) {
			s->pending = r;
			return;
		}
		flush(s);
		emit(s, c);
		return;
	}
	flush(s);
	if (s->len == 0 && is_space(c))
		return;
	s->pending = c;
	s->has_pending = true;
}

/* Trim the trailing whitespace (all ASCII, so never part of a longer
 * character) and terminate. */
static size_t finish(sink_t *s) {
	flush(s);
	if (s->cap == 0)
		return 0;
	while (s->len > 0 && is_space((uint8_t)s->out[s->len - 1]))
		s->len--;
	s->out[s->len] = '\0';
	return s->len;
}

/* The length of the well-formed sequence at p (n bytes left), with its code
 * point in *c; 0 when the byte at p does not start one. */
static size_t decode(const uint8_t *p, size_t n, uint32_t *c) {
	uint8_t b = p[0];
	if (b < 0x80) {
		*c = b;
		return 1;
	}
	size_t len;
	uint8_t lo = 0x80, hi = 0xbf; /* the range allowed for the second byte */
	if (b >= 0xc2 && b <= 0xdf) {
		len = 2;
		*c = b & 0x1f;
	} else if (b >= 0xe0 && b <= 0xef) {
		len = 3;
		*c = b & 0x0f;
		if (b == 0xe0)
			lo = 0xa0; /* overlong */
		else if (b == 0xed)
			hi = 0x9f; /* surrogates */
	} else if (b >= 0xf0 && b <= 0xf4) {
		len = 4;
		*c = b & 0x07;
		if (b == 0xf0)
			lo = 0x90; /* overlong */
		else if (b == 0xf4)
			hi = 0x8f; /* past U+10FFFF */
	} else {
		return 0;
	}
	if (n < len || p[1] < lo || p[1] > hi)
		return 0;
	for (size_t k = 1; k < len; k++) {
		if ((p[k] & 0xc0) != 0x80)
			return 0;
		*c = *c << 6 | (p[k] & 0x3f);
	}
	return len;
}

size_t utf8_sanitize(const char *in, size_t inlen, char *out, size_t cap) {
	sink_t s = {out, cap, 0, false, 0, false};
	const uint8_t *p = (const uint8_t *)in;
	for (size_t i = 0; i < inlen && p[i] && !s.full;) {
		uint32_t c;
		size_t n = decode(p + i, inlen - i, &c);
		if (n == 0) {
			c = 0xfffd;
			n = 1;
		}
		/* A NUL can only come as itself (the forms that would spell it
		 * otherwise are overlong), so the loop's check ends the text. */
		put(&s, c);
		i += n;
	}
	return finish(&s);
}

bool utf8_valid(const uint8_t *in, size_t inlen) {
	for (size_t i = 0; i < inlen && in[i];) {
		uint32_t c;
		size_t n = decode(in + i, inlen - i, &c);
		if (n == 0)
			return false;
		i += n;
	}
	return true;
}

size_t utf8_from_latin1(const uint8_t *in, size_t inlen, char *out, size_t cap) {
	sink_t s = {out, cap, 0, false, 0, false};
	for (size_t i = 0; i < inlen && in[i] && !s.full; i++)
		put(&s, in[i]);
	return finish(&s);
}

size_t utf8_from_utf16(const uint8_t *in, size_t inlen, int endian, char *out, size_t cap) {
	sink_t s = {out, cap, 0, false, 0, false};
	size_t i = 0;
	bool le = endian == 2;
	if (inlen >= 2) {
		if (in[0] == 0xfe && in[1] == 0xff && endian != 2) {
			le = false;
			i = 2;
		} else if (in[0] == 0xff && in[1] == 0xfe && endian != 1) {
			le = true;
			i = 2;
		}
	}
	for (; i + 1 < inlen && !s.full; i += 2) {
		uint32_t u = le ? (uint32_t)(in[i + 1] << 8 | in[i]) : (uint32_t)(in[i] << 8 | in[i + 1]);
		if (u == 0)
			break;
		if (u >= 0xd800 && u < 0xdc00 && i + 3 < inlen) {
			uint32_t lo = le ? (uint32_t)(in[i + 3] << 8 | in[i + 2]) : (uint32_t)(in[i + 2] << 8 | in[i + 3]);
			if (lo >= 0xdc00 && lo < 0xe000) {
				u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
				i += 2;
			}
		}
		if (u >= 0xd800 && u < 0xe000)
			u = 0xfffd; /* a lone surrogate */
		put(&s, u);
	}
	return finish(&s);
}

size_t utf8_copy(char *out, size_t cap, const char *in) {
	if (!cap) return 0;
	size_t n = in ? strlen(in) : 0;
	if (n >= cap) {
		n = cap - 1;
		while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) n--; /* not inside a character */
	}
	if (n) memmove(out, in, n);
	out[n] = '\0';
	return n;
}

size_t utf8_cut_end(char *s) {
	size_t n = strlen(s);
	size_t i = n;
	while (i > 0 && n - i < 4 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--; /* back over continuation bytes */
	if (i == 0) return n;
	unsigned char lead = (unsigned char)s[i - 1];
	size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
	if (need > 1 && n - (i - 1) < need) { /* a lead byte without all of its continuation bytes */
		s[i - 1] = '\0';
		return i - 1;
	}
	return n;
}
