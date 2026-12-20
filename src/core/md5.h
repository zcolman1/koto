/* MD5 (RFC 1321), for the md5 sums a .upt firmware image carries (uptcheck.c). Not for security. */
#ifndef R1_CORE_MD5_H
#define R1_CORE_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint32_t s[4];
	uint64_t len; /* bytes so far */
	uint8_t buf[64];
} md5_t;

void md5_init(md5_t *m);
void md5_update(md5_t *m, const void *data, size_t n);
void md5_final(md5_t *m, uint8_t out[16]);
/* The 16 bytes as 32 lowercase hex digits and a NUL. */
void md5_hex(const uint8_t sum[16], char out[33]);

#endif
