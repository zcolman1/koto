/* Library's Shuffle albums: albums in a random order, each one's tracks together and in track order. */
#ifndef R1_UI_LIBSHUFFLE_H
#define R1_UI_LIBSHUFFLE_H

#include <stddef.h>
#include <stdint.h>

/* counts[i]: how many tracks album i has; the tracks are numbered 0.. in album order (album 0's, then album 1's).
 * Writes the play order to out (room for the sum of counts): the albums permuted by seed, each album's own
 * numbers ascending and together. The same seed gives the same order. Returns the number written. */
size_t album_blocks(const size_t *counts, size_t n_albums, uint32_t seed, size_t *out);
/* Albums at random, whole, until their tracks reach max: writes their numbers to out (room for n_albums), and
 * returns how many. Every album when their tracks do not reach it. */
size_t albums_pick(const size_t *counts, size_t n_albums, uint32_t seed, size_t max, size_t *out);

#endif
