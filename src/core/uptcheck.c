#include "src/core/uptcheck.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Match the bundled miniz build used by libspng. */
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "third_party/miniz/miniz.h"

#include "src/core/md5.h"
#include "src/core/sha256.h"
#include "src/core/unlzo.h"

#define SECTOR 2048
#define CHUNK 524288u
#define PIECE 65536u        /* one read of the md5 pass */
#define MAX_ENTRIES 512     /* ota_v0/: a rootfs at its largest is 86 chunks */
#define MAX_DIR (256 * 1024) /* an ISO directory's bytes */
#define MAX_PARTS 4         /* ota_update.in entries read before it is refused */
#define NAME_MAX_ 128

typedef struct {
	char name[NAME_MAX_];
	uint32_t extent, size;
	bool dir;
} ent_t;

typedef struct {
	char type[16], name[32], md5[33];
	uint64_t size;
	unsigned nchunks;
	int chunk[(UPT_ROOTFS_MAX + CHUNK - 1) / CHUNK]; /* ent index of each chunk */
	int list;                                         /* ent index of ota_md5_<name>.<md5> */
} part_t;

typedef struct {
	int fd;
	uint64_t fsize;
	upt_watch_t *w;
	char *detail;
	size_t cap;
	ent_t *ents;
	size_t nents;
	part_t parts[2];
} ctx_t;

static upt_result_t fail(ctx_t *c, upt_result_t r, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static upt_result_t fail(ctx_t *c, upt_result_t r, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	if (c->detail && c->cap) vsnprintf(c->detail, c->cap, fmt, ap);
	va_end(ap);
	return r;
}

static uint16_t le16(const uint8_t *p) {
	return (uint16_t)(p[0] | p[1] << 8);
}
static uint32_t le32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t le64(const uint8_t *p) {
	return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

/* Exactly len bytes at off; false on an error or the end of the file. */
static bool read_at(ctx_t *c, void *buf, size_t len, uint64_t off) {
	uint8_t *p = buf;
	while (len) {
		ssize_t n = pread(c->fd, p, len, (off_t)off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n;
		off += (uint64_t)n;
		len -= (size_t)n;
	}
	return true;
}

static bool is_hex32(const char *s) {
	for (int i = 0; i < 32; i++)
		if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
	return s[32] == '\0';
}

/* ---- ISO 9660 -------------------------------------------------------------------------------------------------- */

/* One directory record (len bytes): its extent, size, and its Rock Ridge name (NM entries in the system use area;
 * without one, the plain ISO name, which no part of a .upt matches). False for "." and "..". */
static bool iso_record(const uint8_t *r, size_t len, ent_t *e) {
	unsigned nlen = r[32];
	if (33 + nlen > len) return false;
	if (nlen == 1 && (r[33] == 0 || r[33] == 1)) return false;
	e->extent = le32(r + 2);
	e->size = le32(r + 10);
	e->dir = (r[25] & 2) != 0;
	size_t got = 0;
	bool nm = false;
	size_t su = 33 + nlen + (nlen % 2 == 0);
	while (su + 4 <= len) {
		unsigned l = r[su + 2];
		if (l < 4 || su + l > len) break;
		if (r[su] == 'N' && r[su + 1] == 'M' && l >= 5) {
			if (r[su + 4] & 6) return false; /* NM for . or .. */
			nm = true;
			for (unsigned k = 5; k < l && got + 1 < sizeof e->name; k++) e->name[got++] = (char)r[su + k];
		}
		su += l;
	}
	if (!nm)
		for (unsigned k = 0; k < nlen && got + 1 < sizeof e->name; k++) e->name[got++] = (char)r[33 + k];
	e->name[got] = '\0';
	return true;
}

/* The entries of the directory at extent (size bytes), at most max of them. */
static upt_result_t iso_dir(ctx_t *c, uint32_t extent, uint32_t size, ent_t *out, size_t max, size_t *n) {
	*n = 0;
	if (size > MAX_DIR || size % SECTOR) return fail(c, UPT_NOT_FIRMWARE, "a directory of %u bytes", size);
	if ((uint64_t)extent * SECTOR + size > c->fsize) return fail(c, UPT_DAMAGED, "cut short: a directory past the end");
	uint8_t *buf = malloc(size ? size : 1);
	if (!buf) return fail(c, UPT_UNREADABLE, "out of memory");
	if (!read_at(c, buf, size, (uint64_t)extent * SECTOR)) {
		free(buf);
		return fail(c, UPT_UNREADABLE, "cannot read a directory");
	}
	upt_result_t r = UPT_OK;
	for (uint32_t sec = 0; sec < size && r == UPT_OK; sec += SECTOR) {
		uint32_t pos = sec;
		while (pos < sec + SECTOR && buf[pos]) { /* a record never crosses a sector; zeros pad the rest */
			unsigned len = buf[pos];
			if (len < 34 || pos + len > sec + SECTOR) {
				r = fail(c, UPT_NOT_FIRMWARE, "a bad directory record");
				break;
			}
			ent_t e;
			if (iso_record(buf + pos, len, &e)) {
				if (*n == max) {
					r = fail(c, UPT_NOT_FIRMWARE, "more than %zu files in a directory", max);
					break;
				}
				out[(*n)++] = e;
			}
			pos += len;
		}
	}
	free(buf);
	return r;
}

static const ent_t *find(const ent_t *ents, size_t n, const char *name) {
	for (size_t i = 0; i < n; i++)
		if (strcmp(ents[i].name, name) == 0) return &ents[i];
	return NULL;
}

/* A file's whole content (small files: ota_update.in, an md5 list) as a NUL-ended string in buf. */
static upt_result_t small_file(ctx_t *c, const ent_t *e, char *buf, size_t cap) {
	if (e->dir || e->size >= cap) return fail(c, UPT_NOT_FIRMWARE, "%s: %u bytes", e->name, e->size);
	if (!read_at(c, buf, e->size, (uint64_t)e->extent * SECTOR)) return fail(c, UPT_UNREADABLE, "cannot read %s", e->name);
	buf[e->size] = '\0';
	return UPT_OK;
}

/* ---- the layout ------------------------------------------------------------------------------------------------ */

static upt_result_t parse_update(ctx_t *c, char *text) {
	part_t found[MAX_PARTS];
	int n = -1;
	memset(found, 0, sizeof found);
	for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
		size_t l = strlen(line);
		while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = '\0';
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = '\0';
		const char *k = line, *v = eq + 1;
		if (strcmp(k, "img_type") == 0) {
			if (++n == MAX_PARTS) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: more than %d parts", MAX_PARTS);
			snprintf(found[n].type, sizeof found[n].type, "%s", v);
		} else if (strcmp(k, "img_name") == 0 || strcmp(k, "img_size") == 0 || strcmp(k, "img_md5") == 0) {
			if (n < 0) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: %s before img_type", k);
			part_t *p = &found[n];
			if (k[4] == 'n') snprintf(p->name, sizeof p->name, "%s", v);
			else if (k[4] == 'm') snprintf(p->md5, sizeof p->md5, "%.32s", strlen(v) == 32 ? v : "");
			else {
				char *end;
				errno = 0;
				unsigned long long s = strtoull(v, &end, 10);
				if (!*v || *end || errno || v[0] == '-') return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: img_size=%s", v);
				p->size = s;
			}
		}
	}
	if (n < 0) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: no parts");
	/* Exactly the kernel and the rootfs: anything else (a boot loader) is not this check's to let through. */
	static const struct {
		const char *type, *name;
		uint64_t max;
	} want[2] = {{"kernel", "xImage", UPT_KERNEL_MAX}, {"rootfs", "rootfs.squashfs", UPT_ROOTFS_MAX}};
	bool seen[2] = {false, false};
	for (int i = 0; i <= n; i++) {
		part_t *p = &found[i];
		int k = 0;
		while (k < 2 && !(strcmp(p->type, want[k].type) == 0 && strcmp(p->name, want[k].name) == 0)) k++;
		if (k == 2) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: an unknown part %s (%s)", p->name, p->type);
		if (seen[k]) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: %s twice", p->name);
		seen[k] = true;
		if (!is_hex32(p->md5)) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: %s has no md5", p->name);
		if (p->size == 0 || p->size > want[k].max)
			return fail(c, UPT_NOT_FIRMWARE, "%s: %llu bytes (at most %llu fit)", p->name, (unsigned long long)p->size,
				(unsigned long long)want[k].max);
		c->parts[k] = *p;
	}
	if (!seen[0] || !seen[1]) return fail(c, UPT_NOT_FIRMWARE, "ota_update.in: no %s", seen[0] ? "rootfs" : "kernel");
	return UPT_OK;
}

/* Every chunk of p in ota_v0/, of the size its place gives, and its one md5 list. */
static upt_result_t map_part(ctx_t *c, part_t *p) {
	p->nchunks = (unsigned)((p->size + CHUNK - 1) / CHUNK);
	for (unsigned i = 0; i < p->nchunks; i++) p->chunk[i] = -1;
	p->list = -1;
	size_t nl = strlen(p->name);
	char list_prefix[48];
	snprintf(list_prefix, sizeof list_prefix, "ota_md5_%.31s.", p->name);
	size_t lp = strlen(list_prefix);
	for (size_t i = 0; i < c->nents; i++) {
		const ent_t *e = &c->ents[i];
		if (strncmp(e->name, list_prefix, lp) == 0) {
			if (p->list >= 0) return fail(c, UPT_NOT_FIRMWARE, "two md5 lists for %s", p->name);
			p->list = (int)i;
			continue;
		}
		/* <name>.<NNNN>.<md5> */
		const char *s = e->name;
		if (strncmp(s, p->name, nl) != 0 || s[nl] != '.') continue;
		s += nl + 1;
		if (strlen(s) != 4 + 1 + 32 || s[4] != '.' || !is_hex32(s + 5)) continue;
		unsigned idx = 0;
		bool digits = true;
		for (int k = 0; k < 4; k++) {
			if (s[k] < '0' || s[k] > '9') digits = false;
			idx = idx * 10 + (unsigned)(s[k] - '0');
		}
		if (!digits) continue;
		if (idx >= p->nchunks) return fail(c, UPT_DAMAGED, "%s: chunk %04u past its %llu bytes", p->name, idx,
			(unsigned long long)p->size);
		if (p->chunk[idx] >= 0) return fail(c, UPT_DAMAGED, "%s: chunk %04u twice", p->name, idx);
		uint64_t want = idx + 1 < p->nchunks ? CHUNK : p->size - (uint64_t)idx * CHUNK;
		if (e->dir || e->size != want)
			return fail(c, UPT_DAMAGED, "%s: chunk %04u is %u bytes, not %llu", p->name, idx, e->size, (unsigned long long)want);
		if ((uint64_t)e->extent * SECTOR + e->size > c->fsize) return fail(c, UPT_DAMAGED, "cut short: %s", e->name);
		p->chunk[idx] = (int)i;
	}
	for (unsigned i = 0; i < p->nchunks; i++)
		if (p->chunk[i] < 0) return fail(c, UPT_DAMAGED, "%s: chunk %04u is missing", p->name, i);
	if (p->list < 0) return fail(c, UPT_DAMAGED, "%s: no md5 list", p->name);
	if (strcmp(c->ents[p->list].name + lp, p->md5) != 0)
		return fail(c, UPT_DAMAGED, "%s: md5 list %s, ota_update.in says %s", p->name, c->ents[p->list].name, p->md5);
	if (strcmp(c->ents[p->chunk[0]].name + nl + 6, p->md5) != 0)
		return fail(c, UPT_DAMAGED, "%s: chunk 0000 is named for another md5", p->name);
	return UPT_OK;
}

/* ---- the md5 pass ---------------------------------------------------------------------------------------------- */

static upt_result_t sum_parts(ctx_t *c) {
	uint64_t total = c->parts[0].size + c->parts[1].size, done = 0;
	uint8_t *buf = malloc(PIECE);
	char *list = malloc(33 * 128 + 1);
	if (!buf || !list) {
		free(buf);
		free(list);
		return fail(c, UPT_UNREADABLE, "out of memory");
	}
	upt_result_t r = UPT_OK;
	for (int k = 0; k < 2 && r == UPT_OK; k++) {
		part_t *p = &c->parts[k];
		md5_t whole;
		md5_init(&whole);
		char want[33]; /* chunk i's name carries chunk i-1's md5 (chunk 0's, the whole part's) */
		memcpy(want, p->md5, sizeof want);
		size_t listed = 0;
		list[0] = '\0';
		for (unsigned i = 0; i < p->nchunks && r == UPT_OK; i++) {
			const ent_t *e = &c->ents[p->chunk[i]];
			size_t nl = strlen(p->name);
			if (strcmp(e->name + nl + 6, want) != 0) {
				r = fail(c, UPT_DAMAGED, "%s: chunk %04u's name does not carry the md5 of chunk %04u", p->name, i, i - 1);
				break;
			}
			md5_t one;
			md5_init(&one);
			for (uint32_t at = 0; at < e->size; at += PIECE) {
				if (c->w && atomic_load(&c->w->cancel)) {
					r = UPT_CANCELLED;
					break;
				}
				uint32_t take = e->size - at < PIECE ? e->size - at : PIECE;
				if (!read_at(c, buf, take, (uint64_t)e->extent * SECTOR + at)) {
					r = fail(c, UPT_UNREADABLE, "cannot read %s", e->name);
					break;
				}
				md5_update(&one, buf, take);
				md5_update(&whole, buf, take);
				done += take;
				if (c->w) atomic_store(&c->w->permille, (unsigned)(done * 1000 / (total ? total : 1)));
			}
			if (r != UPT_OK) break;
			uint8_t sum[16];
			md5_final(&one, sum);
			md5_hex(sum, want);
			memcpy(list + listed, want, 32);
			list[listed + 32] = '\n';
			listed += 33;
			list[listed] = '\0';
		}
		if (r != UPT_OK) break;
		uint8_t sum[16];
		char hex[33];
		md5_final(&whole, sum);
		md5_hex(sum, hex);
		if (strcmp(hex, p->md5) != 0) {
			r = fail(c, UPT_DAMAGED, "%s: md5 %s, ota_update.in says %s", p->name, hex, p->md5);
			break;
		}
		static char text[33 * 128 + 2];
		r = small_file(c, &c->ents[p->list], text, sizeof text);
		if (r == UPT_OK && strcmp(text, list) != 0) r = fail(c, UPT_DAMAGED, "%s: its md5 list does not match its chunks", p->name);
	}
	free(buf);
	free(list);
	return r;
}

/* ---- the rootfs's player name ---------------------------------------------------------------------------------- */

#define SQ_META 8192
#define SQ_NONE 0xffffffffu

typedef struct {
	ctx_t *c;
	const part_t *p;
	uint64_t used; /* the squashfs's bytes */
	uint32_t block_size, frags;
	uint64_t inodes, dirs, frag_table;
	uint8_t raw[SQ_META];
	uint8_t data[SQ_META];
	size_t dlen;
	uint64_t at, next; /* the block in data, and the one after it */
	bool have, gzip;
} sq_t;

/* len bytes at off in the rootfs (the chunks in order). */
static bool sq_read(sq_t *s, void *buf, size_t len, uint64_t off) {
	if (off > s->used || len > s->used - off) return false;
	uint8_t *b = buf;
	while (len) {
		unsigned i = (unsigned)(off / CHUNK);
		uint32_t in = (uint32_t)(off % CHUNK);
		const ent_t *e = &s->c->ents[s->p->chunk[i]];
		size_t take = e->size - in < len ? e->size - in : len;
		if (!read_at(s->c, b, take, (uint64_t)e->extent * SECTOR + in)) return false;
		b += take;
		off += take;
		len -= take;
	}
	return true;
}

/* SquashFS gzip blocks are zlib streams. */
static bool sq_unpack(sq_t *s, const uint8_t *raw, size_t size, uint8_t *out, size_t cap, size_t *got) {
	if (!s->gzip) return unlzo(raw, size, out, cap, got);
	mz_ulong len = cap;
	if (mz_uncompress(out, &len, raw, size) != MZ_OK) return false;
	*got = len;
	return true;
}

/* The metadata block at pos (a 2-byte header: its size, bit 15 set when stored), in s->data. */
static bool sq_meta(sq_t *s, uint64_t pos) {
	if (s->have && s->at == pos) return true;
	s->have = false;
	uint8_t h[2];
	if (!sq_read(s, h, 2, pos)) return false;
	size_t size = le16(h) & 0x7fff;
	bool stored = le16(h) & 0x8000;
	if (size == 0 || size > SQ_META || !sq_read(s, s->raw, size, pos + 2)) return false;
	if (stored) {
		memcpy(s->data, s->raw, size);
		s->dlen = size;
	} else if (!sq_unpack(s, s->raw, size, s->data, SQ_META, &s->dlen) || s->dlen == 0) return false;
	s->at = pos;
	s->next = pos + 2 + size;
	s->have = true;
	return true;
}

/* len bytes at (*pos, *off) of a metadata table, across its blocks; *pos and *off move past them. */
static bool sq_meta_read(sq_t *s, uint64_t *pos, size_t *off, void *dst, size_t len) {
	uint8_t *d = dst;
	for (;;) {
		if (!sq_meta(s, *pos)) return false;
		if (*off < s->dlen) break;
		*off -= s->dlen;
		*pos = s->next;
	}
	while (len) {
		if (*off == s->dlen) {
			*pos = s->next;
			*off = 0;
			if (!sq_meta(s, *pos)) return false;
		}
		size_t take = s->dlen - *off < len ? s->dlen - *off : len;
		memcpy(d, s->data + *off, take);
		d += take;
		*off += take;
		len -= take;
	}
	return true;
}

typedef struct {
	unsigned type;           /* 1, 8: a directory; 2, 9: a file */
	uint32_t dir_block, frag, frag_off, first_block;
	size_t dir_off;
	uint64_t size, blocks_start;
} sq_inode_t;

static bool sq_inode(sq_t *s, uint64_t ref, sq_inode_t *n) {
	uint64_t pos = s->inodes + (ref >> 16);
	size_t off = ref & 0xffff;
	uint8_t b[40];
	memset(n, 0, sizeof *n);
	if (!sq_meta_read(s, &pos, &off, b, 16)) return false;
	n->type = le16(b);
	switch (n->type) {
	case 1:
		if (!sq_meta_read(s, &pos, &off, b, 16)) return false;
		n->dir_block = le32(b);
		n->size = le16(b + 8);
		n->dir_off = le16(b + 10);
		return true;
	case 8:
		if (!sq_meta_read(s, &pos, &off, b, 24)) return false;
		n->size = le32(b + 4);
		n->dir_block = le32(b + 8);
		n->dir_off = le16(b + 18);
		return true;
	case 2:
		if (!sq_meta_read(s, &pos, &off, b, 16)) return false;
		n->blocks_start = le32(b);
		n->frag = le32(b + 4);
		n->frag_off = le32(b + 8);
		n->size = le32(b + 12);
		break;
	case 9:
		if (!sq_meta_read(s, &pos, &off, b, 40)) return false;
		n->blocks_start = le64(b);
		n->size = le64(b + 8);
		n->frag = le32(b + 28);
		n->frag_off = le32(b + 32);
		break;
	default:
		return true; /* a link, a device: not walked */
	}
	/* A file's block sizes follow: a whole block before any tail in a fragment. */
	n->first_block = SQ_NONE;
	if (n->size >= s->block_size || n->frag == SQ_NONE) {
		if (!sq_meta_read(s, &pos, &off, b, 4)) return false;
		n->first_block = le32(b);
	}
	return true;
}

/* The inode of name in directory d. */
static bool sq_lookup(sq_t *s, const sq_inode_t *d, const char *name, uint64_t *ref, bool *missing) {
	*missing = false;
	if (d->size < 3) return false; /* "." and ".." are counted, not listed */
	uint64_t left = d->size - 3;
	uint64_t pos = s->dirs + d->dir_block;
	size_t off = d->dir_off;
	size_t want = strlen(name);
	while (left >= 12) {
		uint8_t h[12];
		if (!sq_meta_read(s, &pos, &off, h, 12)) return false;
		left -= 12;
		uint32_t count = le32(h) + 1, start = le32(h + 4);
		if (!count || count > 256) return false;
		while (count--) {
			uint8_t e[8];
			char nm[257];
			if (left < 8 || !sq_meta_read(s, &pos, &off, e, 8)) return false;
			size_t nl = (size_t)le16(e + 6) + 1;
			/* A name is at most 256 bytes, whatever its 16-bit length says. */
			if (nl > sizeof nm || left < 8 + nl || !sq_meta_read(s, &pos, &off, nm, nl)) return false;
			left -= 8 + nl;
			if (nl == want && memcmp(nm, name, nl) == 0) {
				*ref = (uint64_t)start << 16 | le16(e);
				return true;
			}
		}
	}
	*missing = left == 0;
	return false;
}

/* A data block (its size word: bit 24 set when stored) into out (block_size bytes); *got: its bytes. */
static bool sq_block(sq_t *s, uint64_t pos, uint32_t word, uint8_t *raw, uint8_t *out, size_t *got) {
	size_t size = word & 0xffffff;
	if (size == 0 || size > s->block_size || !sq_read(s, raw, size, pos)) return false;
	if (word & (1u << 24)) {
		memcpy(out, raw, size);
		*got = size;
		return true;
	}
	return sq_unpack(s, raw, size, out, s->block_size, got);
}

/* A small file's bytes (less than a block): in a fragment, or the one block. */
static bool sq_file(sq_t *s, const sq_inode_t *f, uint8_t *raw, uint8_t *out, size_t *len, size_t *start) {
	if (f->size >= s->block_size) return false;
	size_t got;
	if (f->frag != SQ_NONE) {
		if (f->frag >= s->frags) return false;
		uint8_t b[16];
		if (!sq_read(s, b, 8, s->frag_table + 8ull * (f->frag / 512))) return false;
		uint64_t pos = le64(b);
		size_t off = (f->frag % 512) * 16;
		if (!sq_meta_read(s, &pos, &off, b, 16)) return false;
		if (!sq_block(s, le64(b), le32(b + 8), raw, out, &got)) return false;
		if (f->frag_off > got || f->size > got - f->frag_off) return false;
		*start = f->frag_off;
	} else {
		if (f->first_block == 0) { /* sparse: zeros */
			memset(out, 0, f->size);
			got = f->size;
		} else if (!sq_block(s, f->blocks_start, f->first_block, raw, out, &got) || got < f->size) return false;
		*start = 0;
	}
	*len = f->size;
	return true;
}

/* The value of "device" in a config.json (the first one), into out. */
static bool json_device(const char *j, size_t n, char *out, size_t cap) {
	static const char key[] = "\"device\"";
	for (size_t i = 0; i + sizeof key - 1 <= n; i++) {
		if (memcmp(j + i, key, sizeof key - 1) != 0) continue;
		size_t k = i + sizeof key - 1;
		while (k < n && (j[k] == ' ' || j[k] == '\t' || j[k] == '\r' || j[k] == '\n')) k++;
		if (k >= n || j[k++] != ':') continue;
		while (k < n && (j[k] == ' ' || j[k] == '\t' || j[k] == '\r' || j[k] == '\n')) k++;
		if (k >= n || j[k++] != '"') continue;
		size_t m = 0;
		while (k < n && j[k] != '"' && j[k] != '\\' && m + 1 < cap) {
			unsigned char ch = (unsigned char)j[k++];
			out[m++] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
		}
		out[m] = '\0';
		return k < n && j[k] == '"';
	}
	return false;
}

/* Only an exact R1 declaration may stand in for an absent HiBy config. */
static upt_result_t compatibility(ctx_t *c, bool *marked) {
	static const char expected[] = "compatibility=hiby_r1_x1600_auto_rf_auto";
	*marked = false;
	for (size_t i = 0; i < c->nents; i++) {
		const ent_t *e = &c->ents[i];
		if (strcmp(e->name, "ota_compatibility.in") != 0) continue;
		char buf[128];
		upt_result_t r = small_file(c, e, buf, sizeof buf);
		if (r != UPT_OK) return r;
		size_t n = e->size;
		if (n && buf[n - 1] == '\n') n--;
		if (n && buf[n - 1] == '\r') n--;
		if (*marked || n != sizeof expected - 1 || memcmp(buf, expected, n))
			return fail(c, UPT_FOREIGN, "unexpected or duplicate ota_compatibility.in");
		*marked = true;
	}
	return UPT_OK;
}

static upt_result_t device_of(ctx_t *c, char *seen, size_t seen_cap) {
	bool marked;
	upt_result_t r = compatibility(c, &marked);
	if (r != UPT_OK) return r;
	sq_t *s = calloc(1, sizeof *s);
	if (!s) return fail(c, UPT_UNREADABLE, "out of memory");
	s->c = c;
	s->p = &c->parts[1];
	s->used = s->p->size;
	uint8_t sb[96];
	uint8_t *raw = NULL, *out = NULL;
	if (!sq_read(s, sb, sizeof sb, 0) || le32(sb) != 0x73717368) {
		r = fail(c, UPT_FOREIGN, "the rootfs is not a squashfs");
		goto done;
	}
	s->gzip = le16(sb + 20) == 1;
	if (le16(sb + 28) != 4 || (le16(sb + 20) != 3 && !(s->gzip && marked))) {
		r = fail(c, UPT_FOREIGN, "unsupported or unmarked rootfs (squashfs %u, compressor %u)", le16(sb + 28), le16(sb + 20));
		goto done;
	}
	s->block_size = le32(sb + 12);
	s->frags = le32(sb + 16);
	uint64_t used = le64(sb + 40);
	if (s->block_size < 4096 || s->block_size > (1u << 20) || le16(sb + 22) > 20 ||
		s->block_size != 1u << le16(sb + 22) || used < sizeof sb || used > s->used) {
		r = fail(c, UPT_FOREIGN, "the rootfs's superblock is not one this check reads");
		goto done;
	}
	s->used = used;
	s->inodes = le64(sb + 64);
	s->dirs = le64(sb + 72);
	s->frag_table = le64(sb + 80);
	raw = malloc(s->block_size);
	out = malloc(s->block_size + 1);
	if (!raw || !out) {
		r = fail(c, UPT_UNREADABLE, "out of memory");
		goto done;
	}
	static const char *const path[] = {"usr", "resource", "config.json"};
	sq_inode_t n;
	if (!sq_inode(s, le64(sb + 32), &n)) {
		r = fail(c, UPT_FOREIGN, "the rootfs's root cannot be read");
		goto done;
	}
	for (int i = 0; i < 3; i++) {
		uint64_t ref;
		bool missing = false;
		if ((n.type != 1 && n.type != 8) || !sq_lookup(s, &n, path[i], &ref, &missing) || !sq_inode(s, ref, &n)) {
			if (missing && marked) snprintf(seen, seen_cap, "R1");
			else r = fail(c, UPT_FOREIGN, "missing or unreadable usr/resource/config.json");
			goto done;
		}
	}
	size_t len, start;
	if ((n.type != 2 && n.type != 9) || !sq_file(s, &n, raw, out, &len, &start)) {
		r = fail(c, UPT_FOREIGN, "usr/resource/config.json cannot be read");
		goto done;
	}
	if (!json_device((const char *)out + start, len, seen, seen_cap)) r = fail(c, UPT_FOREIGN, "config.json names no device");
done:
	free(raw);
	free(out);
	free(s);
	return r;
}

/* ---- the check ------------------------------------------------------------------------------------------------- */

upt_result_t upt_check(const char *path, const char *device, upt_watch_t *w, char *detail, size_t detail_cap,
	char *device_seen, size_t seen_cap) {
	static ctx_t ctx;
	ctx_t *c = &ctx;
	memset(c, 0, sizeof *c);
	c->w = w;
	c->detail = detail;
	c->cap = detail_cap;
	if (detail && detail_cap) detail[0] = '\0';
	char seen[64] = "";
	if (w) atomic_store(&w->permille, 0);
	c->fd = open(path, O_RDONLY | O_CLOEXEC);
	if (c->fd < 0) return fail(c, UPT_UNREADABLE, "cannot open %s: %s", path, strerror(errno));
	upt_result_t r = UPT_OK;
	struct stat st;
	uint8_t pvd[SECTOR];
	if (fstat(c->fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		r = fail(c, UPT_UNREADABLE, "not a regular file");
		goto out;
	}
	c->fsize = (uint64_t)st.st_size;
	if (c->fsize > UPT_FILE_MAX) {
		r = fail(c, UPT_NOT_FIRMWARE, "%llu bytes (an R1 image is at most %u)", (unsigned long long)c->fsize, UPT_FILE_MAX);
		goto out;
	}
	if (c->fsize < 17 * SECTOR || !read_at(c, pvd, SECTOR, 16 * SECTOR) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5) != 0) {
		r = fail(c, UPT_NOT_FIRMWARE, "not an ISO 9660 image");
		goto out;
	}
	if (le16(pvd + 128) != SECTOR) {
		r = fail(c, UPT_NOT_FIRMWARE, "ISO blocks of %u bytes", le16(pvd + 128));
		goto out;
	}
	uint64_t vol = (uint64_t)le32(pvd + 80) * SECTOR;
	if (vol > c->fsize) {
		r = fail(c, UPT_DAMAGED, "cut short: %llu of %llu bytes", (unsigned long long)c->fsize, (unsigned long long)vol);
		goto out;
	}

	static ent_t root[64];
	size_t nroot;
	if ((r = iso_dir(c, le32(pvd + 156 + 2), le32(pvd + 156 + 10), root, 64, &nroot)) != UPT_OK) goto out;
	const ent_t *ota = find(root, nroot, "ota_v0"), *conf = find(root, nroot, "ota_config.in");
	if (!ota || !ota->dir || !conf || conf->dir) {
		r = fail(c, UPT_NOT_FIRMWARE, "no ota_v0/ and ota_config.in: not a HiBy firmware image");
		goto out;
	}
	static ent_t ents[MAX_ENTRIES];
	c->ents = ents;
	if ((r = iso_dir(c, ota->extent, ota->size, ents, MAX_ENTRIES, &c->nents)) != UPT_OK) goto out;
	const ent_t *upd = find(ents, c->nents, "ota_update.in"), *ok = find(ents, c->nents, "ota_v0.ok");
	if (!upd || !ok || ok->dir) {
		r = fail(c, UPT_NOT_FIRMWARE, "ota_v0/ has no ota_update.in or ota_v0.ok");
		goto out;
	}
	static char text[4096];
	if ((r = small_file(c, upd, text, sizeof text)) != UPT_OK || (r = parse_update(c, text)) != UPT_OK) goto out;
	for (int k = 0; k < 2 && r == UPT_OK; k++) r = map_part(c, &c->parts[k]);
	if (r != UPT_OK) goto out;
	if ((r = sum_parts(c)) != UPT_OK) goto out;
	if ((r = device_of(c, seen, sizeof seen)) != UPT_OK) goto out;
	if (strcmp(seen, device) != 0) r = fail(c, UPT_FOREIGN, "for device=%s, not %s", seen, device);
out:
	close(c->fd);
	if (device_seen && seen_cap) snprintf(device_seen, seen_cap, "%s", seen);
	if (r == UPT_OK && w) atomic_store(&w->permille, 1000);
	return r;
}

upt_result_t upt_signed(const char *path, const char *sha256, upt_watch_t *w, char *detail, size_t detail_cap) {
	ctx_t c = {.detail = detail, .cap = detail_cap};
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return fail(&c, UPT_UNREADABLE, "cannot open %s: %s", path, strerror(errno));
	uint8_t *buf = malloc(PIECE);
	upt_result_t r = buf ? UPT_OK : fail(&c, UPT_UNREADABLE, "out of memory");
	struct stat st;
	uint64_t size = fstat(fd, &st) == 0 && st.st_size > 0 ? (uint64_t)st.st_size : 1, done = 0;
	if (w) atomic_store(&w->permille, 0);
	sha256_t m;
	sha256_init(&m);
	while (r == UPT_OK) {
		if (w && atomic_load(&w->cancel)) {
			r = UPT_CANCELLED;
			break;
		}
		ssize_t n = read(fd, buf, PIECE);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) r = fail(&c, UPT_UNREADABLE, "cannot read %s: %s", path, strerror(errno));
		if (n <= 0) break;
		sha256_update(&m, buf, (size_t)n);
		done += (uint64_t)n;
		if (w) atomic_store(&w->permille, (unsigned)(done < size ? done * 1000 / size : 1000));
	}
	free(buf);
	close(fd);
	if (r != UPT_OK) return r;
	char hex[65];
	sha256_final_hex(&m, hex);
	return strcmp(hex, sha256) == 0 ? UPT_OK : fail(&c, UPT_DAMAGED, "its sha256 is %s, the signed one %s", hex, sha256);
}
