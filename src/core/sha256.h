/* SHA-256 (FIPS 180-4): koto's own update is the image its signed update.txt names (uptcheck.c's upt_signed). */
#ifndef R1_CORE_SHA256_H
#define R1_CORE_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint32_t s[8];
	uint64_t len; /* bytes so far */
	uint8_t buf[64];
} sha256_t;

void sha256_init(sha256_t *m);
void sha256_update(sha256_t *m, const void *data, size_t n);
/* The sum as 64 lowercase hex digits and a NUL. */
void sha256_final_hex(sha256_t *m, char out[65]);

#endif
