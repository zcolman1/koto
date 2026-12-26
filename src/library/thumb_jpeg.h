#ifndef R1_LIBRARY_THUMB_JPEG_H
#define R1_LIBRARY_THUMB_JPEG_H

#include "src/library/thumb_src.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* JPEG covers decoded by libjpeg (third_party/jpeg) at a reduced DCT scale:
 * N/8, with N the smallest of 1..8 that leaves the shorter side at least
 * min_side (8 when it is shorter already). The input is read a window at a
 * time and each scanline goes straight into the centred square
 * (thumb_square), so neither the file nor the decoded image is held whole. */

/* THUMB_JPEG_SPILL_MAX: the most coefficient memory a progressive (or other
 * multi-scan) image may need, held or spilled. The card sees about 5 times
 * that, each way, so a 64 MiB spill is seconds on the R1; a 6000 x 6000
 * image at 4:2:0 needs 108 MB and is too large. */
enum { THUMB_JPEG_RAM = 8 << 20, THUMB_JPEG_MAX_SIDE = 1000, THUMB_JPEG_SPILL_MAX = 64 << 20 };
typedef enum {
	THUMB_JPEG_OK,
	THUMB_JPEG_NOT_IMAGE,
	THUMB_JPEG_CANNOT_DECODE,
	THUMB_JPEG_TOO_LARGE,
	THUMB_JPEG_NO_MEMORY,
	THUMB_JPEG_CANNOT_READ, /* the file could not be read (errno in *read_errno) */
	THUMB_JPEG_CANCELLED,
} thumb_jpeg_result_t;
/* Decodes the JPEG at src at the scale rule's N/8 for min_side into its
 * centred square, area-averaged to max_side when it is larger: *rgb (malloc'd,
 * *side x *side x 3, RGB888 rows). libjpeg holds at most ram_cap bytes; past
 * that a progressive image's coefficients go to <spill_dir>/jpeg-XXXXXX.tmp
 * (deleted before return), or with spill_dir NULL the result is TOO_LARGE.
 * Coefficients over THUMB_JPEG_SPILL_MAX are TOO_LARGE before any is decoded.
 * A spill file that cannot be made (no such directory, or less free space
 * than it needs and 16 MiB) is NO_MEMORY. An image whose data stops early
 * keeps what there was, the rest grey; a file that ends before src->len, or
 * has over 100 scans, is CANNOT_DECODE. cancel (NULL: none) is checked between
 * rows of blocks, where it also waits for the UI's frame to end (uigate).
 * max_side is at most THUMB_JPEG_MAX_SIDE. */
thumb_jpeg_result_t thumb_jpeg_decode(const thumb_src_t *src, int min_side, int max_side, size_t ram_cap,
									  const char *spill_dir, const atomic_bool *cancel, uint8_t **rgb, int *side,
									  int *read_errno);

/* A decode's limits for libjpeg's memory (thumb_jmem.c), which finds them at
 * cinfo->client_data. */
typedef struct {
	size_t cap;            /* the most libjpeg may hold in RAM */
	const char *spill_dir; /* where its backing store goes; NULL: nowhere */
	uint64_t spill_bytes;  /* what the backing stores opened so far may take */
	int stores;            /* how many were opened */
} thumb_jmem_t;

#endif
