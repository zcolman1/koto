#ifndef R1_LIBRARY_THUMB_SRC_H
#define R1_LIBRARY_THUMB_SRC_H

#include <stdint.h>

/* Where a cover's bytes are: len of them at data, or (data NULL) at offset in
 * the file fd, which a decoder reads a window at a time with pread. */
typedef struct {
	const uint8_t *data;
	int fd;
	uint64_t offset, len;
} thumb_src_t;

/* The longest a slice of cover work (some rows decoded, scaled or coded)
 * waits for the UI's frame to end (uigate_wait). */
enum { THUMB_GATE_MS = 30 };

#endif
