#ifndef R1_LIBRARY_THUMB_H
#define R1_LIBRARY_THUMB_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Album covers as square RGB565 thumbnails, in the four sizes the UI draws.
 * A cover (JPEG or PNG bytes) is decoded once, centre-cropped to a square and
 * scaled to every size; the four are kept in one .r1c file under the covers
 * directory, named by a key of the cover's source. */

enum { THUMB_SIZES = 4 };
/* Raise when a decoder change can make a refused cover decodable. 2: the
 * stock build that ran meanwhile may have refused covers again. */
enum { THUMB_COVER_GEN = 2 };
/* 64: list rows, the mini player, widgets. 160: what backdrops, mosaics and
 * cards are made from, and Cover Flow's outer covers. 220: the two-column
 * grid, compact page headers, Cover Flow's neighbours. 400: Now Playing, the
 * lock screen, the large album header, Cover Flow's centred cover. */
extern const int thumb_sizes[THUMB_SIZES]; /* 64, 160, 220, 400 */

typedef struct {
	int size;       /* size x size pixels */
	uint32_t color; /* the cover's dominant colour, 0x00RRGGBB */
	uint16_t *px;   /* RGB565, row by row */
} thumb_t;

/* Decodes the cover in data (a JPEG of at most 8 MiB, or a PNG of at most
 * THUMB_PNG_MAX_BYTES) into out[k] of thumb_sizes[k], each with the same
 * dominant colour. False with a message in err: "too large" (more bytes than
 * the limit allows; a JPEG whose shorter side is over 8000, or a progressive
 * one with more than THUMB_JPEG_SPILL_MAX of coefficients; a PNG over
 * THUMB_PNG_MAX_SIDE a side or THUMB_PNG_MAX_RAW of rows), "not an image",
 * "cannot decode" or "out of memory"; out is then empty. Neither has a pixel
 * limit below those. Both are decoded a row at a time, each averaged into the
 * 400 as it comes (thumb_square). A JPEG is decoded scaled down (thumb_jpeg)
 * and takes up to 8 MiB in libjpeg; a large progressive one spills its
 * coefficients to the covers directory (up to THUMB_JPEG_SPILL_MAX, about 5
 * times that in card I/O: seconds on the R1; thumb_make has nowhere to spill,
 * so refuses one as too large). A PNG takes under 1 MB whatever its size
 * (thumb_png.h). One at a time, off the UI thread: the work waits for the UI's
 * frames (uigate). (The cover pass calls thumb_make_file.) */
bool thumb_make(const uint8_t *data, size_t len, thumb_t out[THUMB_SIZES], char *err, size_t errlen);

/* Where the time of thumb_make_timed, thumb_make_file, thumb_write_set and
 * thumb_sync goes, in microseconds, added to: decoding (libjpeg or libspng;
 * the file is read as it decodes), scaling (with the colour and the RGB565
 * packing), coding into blocks, writing (open, write, close, rename) and
 * syncing; syncs counts the sync calls. */
typedef struct {
	int64_t decode_us, scale_us, encode_us, write_us, sync_us;
	int syncs;
} thumb_times_t;
/* thumb_make, timed into *times (NULL: not timed). spill_dir: where a large
 * progressive JPEG may spill (NULL: refused as too large instead). */
bool thumb_make_timed(const uint8_t *data, size_t len, const char *spill_dir, thumb_t out[THUMB_SIZES],
					  thumb_times_t *times, char *err, size_t errlen);
/* thumb_make_timed for the cover in the length bytes at offset in the open
 * file fd, read a window at a time as it decodes; cancel (NULL: none) is
 * checked between its rows ("cancelled"). Messages as thumb_make_timed's, and
 * "empty" (length 0), "cut short" (the file ends before offset + length) and
 * "cannot read: <strerror>". */
bool thumb_make_file(int fd, uint64_t offset, uint64_t length, const char *spill_dir, const atomic_bool *cancel,
					 thumb_t out[THUMB_SIZES], thumb_times_t *times, char *err, size_t errlen);
/* Frees what thumb_make made (out may be empty). */
void thumb_free(thumb_t out[THUMB_SIZES]);

/* A .r1c file, THUMB_FILE_BYTES long, all little-endian: "R1C1", the colour
 * (u32, 0x00RRGGBB), a checksum of each size's bytes (4 x u16, the 64 first;
 * all zero in files from before there were any); then the 400, 220 and 160 in blocks
 * (thumb_bc1_encode) and the 64 as raw RGB565, each straight after the one
 * before. One exFAT cluster (128 KiB) holds it. */
enum { THUMB_FILE_BYTES = 125208 };

/* Writes a cover's four thumbnails (t[k] of thumb_sizes[k], t[0]'s colour)
 * as the one file thumb_path(covers_dir, key): to "<path>.tmp", then renamed
 * into place. Not synced (a sync a cover was most of its writing time): a
 * power cut can leave a file that is named but not whole, which the sums tell
 * (thumb_read, thumb_check), until thumb_sync. False (errno set) when it could
 * not be written or renamed: no .tmp is left. times as for thumb_make_timed
 * (NULL: not timed). */
bool thumb_write_set(const char *covers_dir, uint64_t key, const thumb_t t[THUMB_SIZES], thumb_times_t *times);
/* Puts every set written so far on the card (syncfs): called once for many,
 * before anything that outlives a power cut says they are there. */
bool thumb_sync(const char *covers_dir, thumb_times_t *times);
/* TEST HELPER: a .r1c holding t at its size (one of thumb_sizes) and black
 * at the others, with t's colour; as thumb_write_set. */
bool thumb_write_test(const char *covers_dir, uint64_t key, const thumb_t *t);
/* Reads the size x size thumbnail (size one of thumb_sizes) from the .r1c at
 * path: its pixels into px (size * size of them; px NULL reads the colour
 * alone) and the colour into *color (when not NULL). Only the header and that
 * size's bytes are read. False when the file is missing or cannot be read,
 * size is not one of thumb_sizes, or the file is damaged (another length or
 * magic, or bytes that are not its sum's): it is then deleted, so that the
 * cover is made again. */
bool thumb_read(const char *path, int size, uint16_t *px, uint32_t *color);
/* The whole file at path is good (as thumb_read, every size): its colour to
 * *color (when not NULL). A damaged one is deleted. */
bool thumb_check(const char *path, uint32_t *color);

/* Blocks: an n x n RGB565 image (n a multiple of 4) as n * n / 2 bytes, 4 x 4
 * pixels in 8, row by row. A block is its endpoints c0 and c1 (RGB565, u16
 * little-endian) and 32 bits of indices (little-endian), pixel (x, y) at bit
 * 2 * (4y + x): 0 is c0, 1 is c1, 2 is (2 c0 + c1) / 3 and 3 is
 * (c0 + 2 c1) / 3, each channel in its own 5 or 6 bits, (2a + b + 1) / 3.
 * Always these four colours (none of GPU BC1's transparent mode). */
void thumb_bc1_encode(const uint16_t *px, int n, uint8_t *out);
void thumb_bc1_decode(const uint8_t *in, int n, uint16_t *px);

/* The key of a cover's source: the track or image file's path relative to
 * the library root, where the cover lies in it (offset, length; 0, 0 for a
 * whole image file), and the file's mtime and size. */
uint64_t thumb_key(const char *rel_path, uint64_t offset, uint32_t length, int64_t mtime, int64_t size);
/* "<covers_dir>/<key as 16 lowercase hex digits>.r1c" */
void thumb_path(char *buf, size_t cap, const char *covers_dir, uint64_t key);

/* The old files, one a size: "R1T1", u16 w, u16 h, u32 colour, u32 0, then
 * w x h RGB565, all little-endian. Nothing writes them any more but tests;
 * they are read to convert a library's covers and until then to show them. */
/* "<covers_dir>/<key as 16 lowercase hex digits>-<size>.r1t" */
void thumb_old_path(char *buf, size_t cap, const char *covers_dir, uint64_t key, int size);
/* As thumb_read, for the old file at path, which must be size x size. */
bool thumb_old_read(const char *path, int size, uint16_t *px, uint32_t *color);
/* TEST HELPER: writes t to path as an old file (through "<path>.tmp",
 * fsynced, renamed). */
bool thumb_old_write(const char *path, const thumb_t *t);
/* Converts key's four old files in covers_dir into its .r1c
 * (as thumb_write_set, but synced), then deletes them; *color gets the colour. False (errno
 * set) leaves the old files: ENOENT when one is missing, EINVAL when one is
 * damaged or cut short, ENOMEM, or the write's error. times as for
 * thumb_write_set. */
bool thumb_convert(const char *covers_dir, uint64_t key, uint32_t *color, thumb_times_t *times);

#endif
