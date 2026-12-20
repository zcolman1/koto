#ifndef R1_LIBRARY_THUMB_PNG_H
#define R1_LIBRARY_THUMB_PNG_H

#include "src/library/thumb_src.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* PNG covers decoded by libspng (third_party/spng, inflating with miniz) a
 * row at a time, the input read as it is needed, each row averaged into the
 * centred square as it comes: no image is ever held whole. Only the critical
 * chunks and tRNS reach libspng (the reader skips every other chunk unread),
 * and no CRC is checked, as stb_image did not. 16-bit samples keep their high
 * byte; alpha is flattened over black, after which the colours are averaged
 * as they are (no gamma), as thumb.c's scaling does.
 *
 * Limits: THUMB_PNG_MAX_SIDE a side; THUMB_PNG_MAX_RAW of inflated rows
 * (what the declared size needs: nothing past it is inflated, so a stream that
 * inflates further, however far, costs nothing), which bounds the time; and
 * THUMB_PNG_MAX_BYTES of input. The memory is independent of the size: the
 * output square (at most max_side squared, 3 bytes a pixel), about 5 rows of
 * the image (at most 8000 x 8 bytes each) with libspng's and miniz's state
 * (about 50 KB), and two rows of sums; an interlaced image needs two bytes a
 * channel of the whole output square instead of the rows of sums. libspng's
 * and miniz's allocations are capped at THUMB_PNG_LIB_RAM. */
enum {
	THUMB_PNG_MAX_SIDE = 8000,
	THUMB_PNG_MAX_BYTES = 32 << 20,
	THUMB_PNG_LIB_RAM = 1 << 20,
};
#define THUMB_PNG_MAX_RAW (256ull << 20)

typedef enum {
	THUMB_PNG_OK,
	THUMB_PNG_NOT_IMAGE,     /* no PNG signature, or no IHDR that can be read */
	THUMB_PNG_CANNOT_DECODE, /* damaged or cut short after the IHDR */
	THUMB_PNG_TOO_LARGE,     /* over a limit above */
	THUMB_PNG_NO_MEMORY,
	THUMB_PNG_CANNOT_READ, /* the file could not be read (errno in *read_errno) */
	THUMB_PNG_CANCELLED,
} thumb_png_result_t;

/* Decodes the PNG at src into its centred square of side s (the shorter side),
 * area-averaged to max_side when s is larger: *rgb (malloc'd, *side x *side
 * x 3, RGB888 rows). cancel (NULL: none) is checked every 16 rows,
 * where it also waits for the UI's frame to end (uigate). A read that
 * fails is CANNOT_READ with its errno in *read_errno (unless NULL); a file
 * that ends before src->len is CANNOT_DECODE (cut short). max_side is at most
 * 1000 (the sums' bounds). */
thumb_png_result_t thumb_png_decode(const thumb_src_t *src, int max_side, const atomic_bool *cancel,
									uint8_t **rgb, int *side, int *read_errno);

/* TEST HELPER: the most the last decode on this thread held at once, the
 * output square aside: libspng's and miniz's allocations and its own. */
size_t thumb_png_peak(void);

#endif
