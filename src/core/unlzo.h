/* LZO1X decompression (the stock rootfs's squashfs compressor), bounds-checked on both sides: a damaged or
 * hostile stream fails, it never reads or writes outside the buffers. Written from the format's description
 * (the Linux kernel's Documentation/staging/lzo.rst), for uptcheck.c's look into an image's rootfs. */
#ifndef R1_CORE_UNLZO_H
#define R1_CORE_UNLZO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Decompresses in[0..n) into out (at most cap bytes); *got: the bytes written. False: the stream is
 * damaged, does not end where in does, or does not fit in cap. */
bool unlzo(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *got);

#endif
