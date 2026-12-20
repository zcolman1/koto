#ifndef R1_DECODERS_SOURCE_H
#define R1_DECODERS_SOURCE_H

#include "src/decoders/tags.h" /* media_gain_t */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* A source of tracks that are not files (spotify:track:<id>, src/app/
 * spstream.h): paths with its prefix open through it, as a bare stream of
 * the kind it says, instead of fopen. Its functions run on whichever thread
 * opens or reads the track (the engine's), and gain on the one reading gain
 * tags. */
typedef struct {
	const char *prefix; /* "spotify:" */
	/* Its tracks are live (a station): no length and no seeking, and nothing
	 * reads ahead for either. Decoders take such a stream's bytes in order and
	 * never seek its FILE. */
	bool live;
	/* A FILE of the track's bytes, or NULL with a message in err and *lost
	 * true when it failed because the source went (no network, no helper),
	 * not the track. */
	FILE *(*open)(const char *path, bool *lost, char *err, size_t errlen);
	/* What f (open's, its buffer installed) holds. It must leave f where it
	 * found it. NULL: Ogg Vorbis. */
	media_kind_t (*kind)(FILE *f);
	/* A failed read or seek on f (open's) was the source going. */
	bool (*lost)(FILE *f);
	/* The track's normalisation values (NAN where unknown); false when none
	 * are known for path. */
	bool (*gain)(const char *path, media_gain_t *g);
	/* The stdio buffer its streams get (0: a file's 64 KiB). glibc's fseek
	 * reads from the buffer-sized boundary below its target, so a buffer of
	 * the source's block makes a seek fetch the target's block alone. */
	size_t buf_bytes;
} decoder_source_t;

/* Registers a source (up to 4: more are left out; NULL clears them all). At
 * start-up, before the engine starts: they are read without a lock. */
void decoder_add_source(const decoder_source_t *s);

/* path has a registered source's prefix. */
bool decoder_source_path(const char *path);

#endif
