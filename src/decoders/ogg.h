#ifndef R1_DECODERS_OGG_H
#define R1_DECODERS_OGG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The Ogg container's part of tag reading, shared by Vorbis and Opus: the
 * comment header (the second packet of a stream) and the stream's length. */

/* One comment, "key=value", split at the first '='. Neither is terminated.
 * Return false to stop reading (not an error). */
typedef bool (*ogg_comment_fn)(void *ctx, const char *key, size_t klen, const char *val, size_t vlen);

/* The comment header's sizes, for a caller that must hold every comment (a
 * decoder that copies them all) or discount them (the bit rate). */
typedef struct {
	uint32_t vendor;  /* the vendor string's length */
	uint32_t count;   /* comments */
	uint64_t bytes;   /* the sum of their lengths */
	/* The bytes of the file that those over 64 KiB (which fn never sees)
	 * take, with the page headers inside them. */
	uint64_t skipped;
} ogg_comment_sizes_t;

/* Read the comment header of the first logical stream of f, from the start of
 * the file: the second packet, which must begin with the `mlen` bytes of
 * `magic` ("\x03vorbis", "OpusTags"). The packet is streamed across pages, so
 * its size does not matter: a comment over 64 KiB (METADATA_BLOCK_PICTURE, a
 * cover) is skipped, never buffered, and fn does not see it. Every count and
 * length is bounded by the bytes the packet really holds. When sizes is not
 * NULL it is filled, with the whole packet measured even after fn stops the
 * read. False when the file is not Ogg, the packet is missing, has another
 * magic, or is malformed (fn may already have been called). */
bool ogg_read_comments(FILE *f, const char *magic, size_t mlen, ogg_comment_fn fn, void *ctx,
					   ogg_comment_sizes_t *sizes);

/* The granule position of the last page of stream `serial` that ends a packet,
 * found by scanning back up to 64 KiB from the end of the file. For Vorbis
 * that is the length in frames. False when there is none in that window. */
bool ogg_last_granule(FILE *f, uint32_t serial, uint64_t *granule);

#endif
