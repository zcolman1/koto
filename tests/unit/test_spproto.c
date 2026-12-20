#include "src/core/spproto.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>

/* A frame encodes to len, type, id and payload, little-endian, and decodes
 * back to the same; an empty payload too. */
static void test_spproto_roundtrip(void) {
	uint8_t buf[64];
	size_t n = sp_encode(buf, sizeof buf, SP_READ, 0x01020304u, "abc", 3);
	CHECK(n == SP_HEADER + 3);
	static const uint8_t want[] = {8, 0, 0, 0, SP_READ, 4, 3, 2, 1, 'a', 'b', 'c'};
	CHECK(memcmp(buf, want, sizeof want) == 0);
	sp_frame_t f;
	CHECK(sp_decode(buf, n, &f) == (int)n);
	CHECK(f.type == SP_READ && f.id == 0x01020304u && f.len == 3 && memcmp(f.payload, "abc", 3) == 0);

	n = sp_encode(buf, sizeof buf, SP_OK, 7, NULL, 0);
	CHECK(n == SP_HEADER);
	CHECK(sp_decode(buf, n, &f) == (int)n && f.type == SP_OK && f.id == 7 && f.len == 0);
	/* Two frames back to back: the first only. */
	size_t m = sp_encode(buf + n, sizeof buf - n, SP_ERR, 8, "x", 1);
	CHECK(sp_decode(buf, n + m, &f) == (int)n && f.id == 7);
	CHECK(sp_decode(buf + n, m, &f) == (int)m && f.type == SP_ERR && f.id == 8);
	/* No room: 0. */
	CHECK(sp_encode(buf, SP_HEADER + 2, SP_READ, 1, "abc", 3) == 0);
	CHECK(sp_encode(buf, sizeof buf, SP_READ, 1, "abc", (size_t)SP_MAX_PAYLOAD + 17) == 0);

	const char *fields[] = {"7", "0", "32768"};
	n = sp_encode_fields(buf, sizeof buf, SP_READ, 9, fields, 3);
	CHECK(sp_decode(buf, n, &f) == (int)n && f.len == 9 && memcmp(f.payload, "7\x1f" "0\x1f" "32768", 9) == 0);
}

/* Every proper prefix of a frame needs more. */
static void test_spproto_partial(void) {
	uint8_t buf[64];
	size_t n = sp_encode(buf, sizeof buf, SP_OPEN, 42, "track", 5);
	sp_frame_t f;
	for (size_t i = 0; i < n; i++) CHECK(sp_decode(buf, i, &f) == 0);
	CHECK(sp_decode(buf, n, &f) == (int)n);
}

/* A len over 1 MiB + 16, or too short for type and id, is malformed. */
static void test_spproto_malformed(void) {
	uint8_t buf[16] = {0};
	sp_frame_t f;
	uint32_t len = SP_MAX_PAYLOAD + 17;
	buf[0] = (uint8_t)len, buf[1] = (uint8_t)(len >> 8), buf[2] = (uint8_t)(len >> 16), buf[3] = (uint8_t)(len >> 24);
	CHECK(sp_decode(buf, sizeof buf, &f) == -1);
	CHECK(sp_decode(buf, 4, &f) == -1); /* known from the length alone */
	len = SP_MAX_PAYLOAD + 16; /* the most allowed: only more is needed */
	buf[0] = (uint8_t)len, buf[1] = (uint8_t)(len >> 8), buf[2] = (uint8_t)(len >> 16), buf[3] = (uint8_t)(len >> 24);
	CHECK(sp_decode(buf, sizeof buf, &f) == 0);
	memset(buf, 0, sizeof buf);
	buf[0] = 4;
	CHECK(sp_decode(buf, sizeof buf, &f) == -1);
}

/* Three records of seven fields, one of them empty, split back. */
static void test_spproto_fields_records(void) {
	uint8_t payload[512];
	size_t len = 0;
	for (int r = 0; r < 3; r++) {
		if (r) payload[len++] = SP_RECORD_SEP;
		for (int k = 0; k < 7; k++) {
			if (k) payload[len++] = SP_FIELD_SEP;
			if (k == 3) continue; /* the empty one */
			len += (size_t)sprintf((char *)payload + len, "r%df%d", r, k);
		}
	}
	const uint8_t *p = payload, *rec;
	size_t left = len, rec_len;
	int nrec = 0;
	while (sp_next_record(&p, &left, &rec, &rec_len)) {
		const char *starts[8];
		size_t lens[8];
		CHECK(sp_fields(rec, rec_len, starts, lens, 8) == 7);
		for (int k = 0; k < 7; k++) {
			char want[16];
			snprintf(want, sizeof want, "r%df%d", nrec, k);
			if (k == 3)
				CHECK(lens[k] == 0);
			else
				CHECK(lens[k] == strlen(want) && memcmp(starts[k], want, lens[k]) == 0);
		}
		CHECK(sp_fields(rec, rec_len, starts, lens, 2) == 7); /* more than cap */
		nrec++;
	}
	CHECK(nrec == 3);
	/* None in an empty payload; a trailing separator ends the last. */
	p = payload, left = 0;
	CHECK(!sp_next_record(&p, &left, &rec, &rec_len));
	const uint8_t two[] = {'a', SP_RECORD_SEP, SP_RECORD_SEP, 'b', SP_RECORD_SEP};
	p = two, left = sizeof two;
	CHECK(sp_next_record(&p, &left, &rec, &rec_len) && rec_len == 1 && rec[0] == 'a');
	CHECK(sp_next_record(&p, &left, &rec, &rec_len) && rec_len == 0);
	CHECK(sp_next_record(&p, &left, &rec, &rec_len) && rec_len == 1 && rec[0] == 'b');
	CHECK(!sp_next_record(&p, &left, &rec, &rec_len));
	/* Fields: an empty payload is one empty field, "a\x1f" two. */
	const char *starts[4];
	size_t lens[4];
	CHECK(sp_fields((const uint8_t *)"", 0, starts, lens, 4) == 1 && lens[0] == 0);
	CHECK(sp_fields((const uint8_t *)"a\x1f", 2, starts, lens, 4) == 2 && lens[0] == 1 && lens[1] == 0);
}

/* Review Focus 3: a 4000-byte title of multi-byte characters survives the
 * round trip whole; separator bytes inside a field become spaces, so the
 * record keeps its fields. */
static void test_spproto_long_fields(void) {
	char *title = malloc(4001);
	CHECK(title != NULL);
	if (!title) return;
	static const char *const chars[] = {"é", "周", "🎵", "a"}; /* 2, 3, 4, 1 bytes */
	size_t tl = 0;
	for (int i = 0; tl + 4 <= 4000; i++) {
		const char *c = chars[i % 4];
		memcpy(title + tl, c, strlen(c));
		tl += strlen(c);
	}
	while (tl < 4000) title[tl++] = 'z';
	title[tl] = '\0';
	const char *fields[] = {"id1", title, "Artist\x1f" "Two", "Al\x1e" "bum", ""};
	size_t cap = 8192;
	uint8_t *buf = malloc(cap);
	size_t n = buf ? sp_encode_fields(buf, cap, SP_OK, 3, fields, 5) : 0;
	CHECK(n > 4000);
	sp_frame_t f;
	CHECK(n && sp_decode(buf, n, &f) == (int)n);
	const uint8_t *p = f.payload, *rec;
	size_t left = f.len, rec_len;
	CHECK(n && sp_next_record(&p, &left, &rec, &rec_len));
	CHECK(n && !sp_next_record(&p, &left, &rec, &rec_len)); /* one record: the 0x1E did not split it */
	const char *starts[8];
	size_t lens[8];
	if (n) {
		CHECK(sp_fields(rec, rec_len, starts, lens, 8) == 5);
		CHECK(lens[1] == 4000 && memcmp(starts[1], title, 4000) == 0);
		CHECK(lens[2] == 10 && memcmp(starts[2], "Artist Two", 10) == 0);
		CHECK(lens[3] == 6 && memcmp(starts[3], "Al bum", 6) == 0);
		CHECK(lens[4] == 0);
	}
	/* No room for it: 0. */
	CHECK(buf && sp_encode_fields(buf, 4000, SP_OK, 3, fields, 5) == 0);
	free(buf);
	free(title);
}

static void test_spproto_services(void) {
	CHECK(sp_service_of("spotify:track:0000000000000000000t01") == SVC_SPOTIFY);
	CHECK(sp_service_of("tidal:track:77") == SVC_TIDAL);
	CHECK(sp_service_of("tidal:album:77") == SVC_COUNT && sp_service_of("/a/tidal.flac") == SVC_COUNT);
	CHECK(sp_service_of(NULL) == SVC_COUNT);
	const char *rest;
	CHECK(sp_key_service("liked", &rest) == SVC_SPOTIFY && strcmp(rest, "liked") == 0);
	CHECK(sp_key_service("tidal:album:9", &rest) == SVC_TIDAL && strcmp(rest, "album:9") == 0);
}

void run_spproto_tests(void) {
	RUN(test_spproto_roundtrip);
	RUN(test_spproto_partial);
	RUN(test_spproto_malformed);
	RUN(test_spproto_fields_records);
	RUN(test_spproto_long_fields);
	RUN(test_spproto_services);
}
