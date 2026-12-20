#include "src/core/spproto.h"

#include <string.h>

/* The most a frame's len may say: type, id and the largest payload, with room. */
#define MAX_LEN (SP_MAX_PAYLOAD + 16u)

static void put32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The header for a payload of len bytes, or 0 when the frame cannot be. */
static size_t put_header(uint8_t *out, size_t cap, uint8_t type, uint32_t id, size_t len) {
	if (len > MAX_LEN - 5 || cap < SP_HEADER || len > cap - SP_HEADER) return 0;
	put32(out, (uint32_t)(len + 5));
	out[4] = type;
	put32(out + 5, id);
	return SP_HEADER + len;
}

size_t sp_encode(uint8_t *out, size_t cap, uint8_t type, uint32_t id, const void *payload, size_t len) {
	size_t n = put_header(out, cap, type, id, len);
	if (n && len) memcpy(out + SP_HEADER, payload, len);
	return n;
}

size_t sp_encode_fields(uint8_t *out, size_t cap, uint8_t type, uint32_t id, const char *const *fields, size_t n) {
	size_t len = 0;
	for (size_t i = 0; i < n; i++) len += (i ? 1 : 0) + strlen(fields[i]);
	size_t total = put_header(out, cap, type, id, len);
	if (!total) return 0;
	uint8_t *p = out + SP_HEADER;
	for (size_t i = 0; i < n; i++) {
		if (i) *p++ = SP_FIELD_SEP;
		for (const char *c = fields[i]; *c; c++) {
			uint8_t b = (uint8_t)*c;
			*p++ = b == SP_FIELD_SEP || b == SP_RECORD_SEP ? ' ' : b;
		}
	}
	return total;
}

int sp_decode(const uint8_t *buf, size_t len, sp_frame_t *f) {
	if (len < 4) return 0;
	uint32_t n = get32(buf);
	if (n < 5 || n > MAX_LEN) return -1;
	if (len - 4 < n) return 0;
	f->type = buf[4];
	f->id = get32(buf + 5);
	f->payload = buf + SP_HEADER;
	f->len = n - 5;
	return (int)(n + 4);
}

size_t sp_fields(const uint8_t *p, size_t len, const char **starts, size_t *lens, size_t cap) {
	size_t n = 0, from = 0;
	for (size_t i = 0; i <= len; i++) {
		if (i < len && p[i] != SP_FIELD_SEP) continue;
		if (n < cap) {
			starts[n] = (const char *)p + from;
			lens[n] = i - from;
		}
		n++;
		from = i + 1;
	}
	return n;
}

bool sp_next_record(const uint8_t **p, size_t *len, const uint8_t **rec, size_t *rec_len) {
	if (!*len) return false;
	const uint8_t *sep = memchr(*p, SP_RECORD_SEP, *len);
	size_t n = sep ? (size_t)(sep - *p) : *len;
	*rec = *p;
	*rec_len = n;
	size_t used = sep ? n + 1 : n;
	*p += used;
	*len -= used;
	return true;
}

static const char *const track_prefixes[SVC_COUNT] = {[SVC_SPOTIFY] = "spotify:track:", [SVC_TIDAL] = "tidal:track:"};

const char *sp_track_prefix(sp_service_t s) {
	return track_prefixes[s];
}

sp_service_t sp_service_of(const char *path) {
	int s = 0;
	while (s < SVC_COUNT && !(path && strncmp(path, track_prefixes[s], strlen(track_prefixes[s])) == 0)) s++;
	return (sp_service_t)s;
}

sp_service_t sp_key_service(const char *key, const char **rest) {
	bool tidal = strncmp(key, "tidal:", 6) == 0;
	*rest = tidal ? key + 6 : key;
	return tidal ? SVC_TIDAL : SVC_SPOTIFY;
}
