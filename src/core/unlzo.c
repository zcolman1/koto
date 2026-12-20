#include "src/core/unlzo.h"

/* The stream is instructions: literal runs (bytes copied from the input) and matches (a length and a distance back into
 * what is already written). Each match's last instruction byte holds, in its low two bits, the count (0-3) of literals
 * that follow it before the next instruction; 0 means the next is a literal run or a match. The end is an M4 match of
 * distance 0. Positions are indexes, distances checked against what is written, so nothing is read before out. */

#define NEED_IN(k)                         \
	do {                                   \
		if ((size_t)(n - i) < (size_t)(k)) \
			return false;                  \
	} while (0)
#define NEED_OUT(k)                          \
	do {                                     \
		if ((size_t)(cap - o) < (size_t)(k)) \
			return false;                    \
	} while (0)

/* A long length: zero bytes add 255 each, then base + the first non-zero byte. */
static bool long_len(const uint8_t *in, size_t n, size_t *pi, size_t base, size_t *t) {
	size_t i = *pi, v = 0;
	for (;;) {
		if (i >= n) return false;
		if (in[i]) break;
		v += 255;
		i++;
		if (v > ((size_t)1 << 30)) return false; /* far longer than any block */
	}
	*t = v + base + in[i++];
	*pi = i;
	return true;
}

/* Copies len bytes from dist back (overlapping: a run repeats). */
#define COPY_BACK(dist, len)                              \
	do {                                                  \
		size_t d_ = (dist), l_ = (len);                   \
		if (d_ == 0 || d_ > o) return false;              \
		NEED_OUT(l_);                                     \
		for (size_t k_ = 0; k_ < l_; k_++, o++) out[o] = out[o - d_]; \
	} while (0)
#define COPY_LIT(len)                                     \
	do {                                                  \
		size_t l_ = (len);                                \
		NEED_IN(l_);                                      \
		NEED_OUT(l_);                                     \
		for (size_t k_ = 0; k_ < l_; k_++) out[o++] = in[i++]; \
	} while (0)

bool unlzo(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *got) {
	size_t i = 0, o = 0, t;
	*got = 0;
	NEED_IN(1);
	if (in[0] > 17) {
		t = (size_t)in[i++] - 17;
		if (t < 4) goto match_next;
		COPY_LIT(t);
		goto first_literal_run;
	}
	for (;;) {
		NEED_IN(1);
		t = in[i++];
		if (t >= 16) goto match;
		/* A literal run of t + 3 bytes. */
		if (t == 0 && !long_len(in, n, &i, 15, &t)) return false;
		COPY_LIT(t + 3);
	first_literal_run:
		NEED_IN(1);
		t = in[i++];
		if (t >= 16) goto match;
		/* Right after a literal run, a short instruction is a 3-byte match from 2 KB further back. */
		NEED_IN(1);
		COPY_BACK(1 + 0x0800 + (t >> 2) + ((size_t)in[i] << 2), 3);
		i++;
		goto match_done;

		for (;;) {
		match:
			if (t >= 64) { /* M2: 3-8 bytes, up to 2 KB back */
				NEED_IN(1);
				size_t d = 1 + ((t >> 2) & 7) + ((size_t)in[i++] << 3);
				COPY_BACK(d, (t >> 5) + 1);
			} else if (t >= 32) { /* M3: up to 16 KB back */
				t &= 31;
				if (t == 0 && !long_len(in, n, &i, 31, &t)) return false;
				NEED_IN(2);
				size_t d = 1 + (in[i] >> 2) + ((size_t)in[i + 1] << 6);
				i += 2;
				COPY_BACK(d, t + 2);
			} else if (t >= 16) { /* M4: 16-48 KB back, or the end */
				size_t far = (t & 8) << 11;
				t &= 7;
				if (t == 0 && !long_len(in, n, &i, 7, &t)) return false;
				NEED_IN(2);
				size_t d = far + (in[i] >> 2) + ((size_t)in[i + 1] << 6);
				i += 2;
				if (d == 0) goto end;
				COPY_BACK(d + 0x4000, t + 2);
			} else { /* M1: 2 bytes, up to 1 KB back (after a match's literals) */
				NEED_IN(1);
				COPY_BACK(1 + (t >> 2) + ((size_t)in[i] << 2), 2);
				i++;
			}
		match_done:
			t = in[i - 2] & 3;
			if (t == 0) break;
		match_next:
			COPY_LIT(t);
			NEED_IN(1);
			t = in[i++];
		}
	}
end:
	*got = o;
	return i == n;
}
