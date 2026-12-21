#ifndef R1_CORE_SPPROTO_H
#define R1_CORE_SPPROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A queued track's metadata as the queue file keeps it; cover is the image id ("" none). */
typedef struct {
	char path[96];
	char title[128], artist[128], album[128];
	uint64_t duration_ms;
	char cover[41], album_id[23], artist_id[23];
} sp_meta_t;

/* The frames r1player and its Spotify helper (r1spot) speak on both channels
 * (the plan's protocol table). Pure: no I/O, callable from any thread.
 *
 *   u32 len      the bytes that follow (type + id + payload), at most
 *                SP_MAX_PAYLOAD + 16
 *   u8  type
 *   u32 id       the request's, echoed by its reply; 0 for events
 *   payload      text: UTF-8 fields separated by 0x1F, records by 0x1E;
 *                READ and COVER replies: raw bytes
 *
 * All integers are little-endian. */

enum { SP_HELLO = 0x01, SP_ADVERTISE, SP_SIGN_OUT, SP_LIST, SP_COVER, SP_PREPARE, SP_QUALITY, SP_LIKE, SP_PL_EDIT, SP_PL_CREATE, SP_SAVE_ALBUM, SP_FOLLOW, SP_FAKE = 0x7F,
	   SP_OPEN = 0x10, SP_READ, SP_CLOSE, SP_OK = 0x40, SP_ERR = 0x41, SP_ACCOUNT = 0x81 };

#define SP_MAX_PAYLOAD (1u << 20)
/* The streaming services: each has its helper (r1spot, r1tidal) and speaks this protocol. */
typedef enum { SVC_SPOTIFY, SVC_TIDAL, SVC_COUNT } sp_service_t;
/* "spotify:track:": a queue path of the service's is this and the track's id. */
const char *sp_track_prefix(sp_service_t s);
/* The service whose track path is; SVC_COUNT for any other path, and NULL. */
sp_service_t sp_service_of(const char *path);
/* A list's key as the UI writes it: the helper's (liked, album:<id> ...), after "tidal:" for TIDAL's. Sets *rest (which
 * may be &key) to the helper's. */
sp_service_t sp_key_service(const char *key, const char **rest);

/* The header before the payload: len, type, id. */
#define SP_HEADER 9
#define SP_FIELD_SEP 0x1F
#define SP_RECORD_SEP 0x1E

/* A decoded frame; payload points into the buffer given to sp_decode. */
typedef struct {
	uint8_t type;
	uint32_t id;
	const uint8_t *payload;
	size_t len;
} sp_frame_t;

/* Writes a frame of payload (len bytes) to out. Returns its size, or 0 when
 * it does not fit in cap or len is over the protocol's limit. */
size_t sp_encode(uint8_t *out, size_t cap, uint8_t type, uint32_t id, const void *payload, size_t len);

/* Like sp_encode, with the payload n text fields joined by 0x1F; a 0x1E or
 * 0x1F inside a field is written as a space, so that it never splits a field
 * or a record. */
size_t sp_encode_fields(uint8_t *out, size_t cap, uint8_t type, uint32_t id, const char *const *fields, size_t n);

/* Decodes the frame at the start of buf. Returns the bytes it takes (> 0), 0
 * when buf holds only part of one, or -1 when it is malformed (a len under 5
 * or over SP_MAX_PAYLOAD + 16): the channel is then out of step. */
int sp_decode(const uint8_t *buf, size_t len, sp_frame_t *f);

/* Splits p on 0x1F: writes up to cap fields' starts and lengths and returns
 * the number of fields, which may exceed cap. An empty p is one empty field;
 * "a\x1f" is "a" and "". */
size_t sp_fields(const uint8_t *p, size_t len, const char **starts, size_t *lens, size_t cap);

/* Takes the next record of *p (len bytes, split on 0x1E) into rec and
 * rec_len, moving *p and *len past it. False when none is left: an empty
 * payload has no records, and a trailing 0x1E ends the last one. */
bool sp_next_record(const uint8_t **p, size_t *len, const uint8_t **rec, size_t *rec_len);

#endif
