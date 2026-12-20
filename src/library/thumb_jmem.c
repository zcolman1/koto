/* libjpeg's system-dependent memory module (third_party/jpeg/jmemsys.h), in
 * place of its jmem*.c ones. Memory is malloc'd; the RAM limit and the spill
 * directory are the decode's own (a thumb_jmem_t at cinfo->client_data). Past
 * the limit, libjpeg keeps the rest of its whole-image arrays (a progressive
 * image's coefficients) in a backing store: a temp file in the spill
 * directory, read and written with pread and pwrite, and unlinked when it is
 * closed. It moves in chunks of at most SPILL_CHUNK, each dropped from the
 * page cache once moved (a written one synced first): on the R1, exFAT let a
 * spill's dirty pages outgrow writeback until the kernel killed the app.
 * libjpeg keeps the file's name, not its path, which may be longer
 * than its 64 bytes. */
#define JPEG_INTERNALS
#include "src/library/thumb_jpeg.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <jpeglib.h>
#include <jmemsys.h>

static thumb_jmem_t *limits(j_common_ptr cinfo) {
	return cinfo->client_data;
}

void *jpeg_get_small(j_common_ptr cinfo, size_t sizeofobject) {
	(void)cinfo;
	return malloc(sizeofobject);
}

void jpeg_free_small(j_common_ptr cinfo, void *object, size_t sizeofobject) {
	(void)cinfo, (void)sizeofobject;
	free(object);
}

void *jpeg_get_large(j_common_ptr cinfo, size_t sizeofobject) {
	(void)cinfo;
	return malloc(sizeofobject);
}

void jpeg_free_large(j_common_ptr cinfo, void *object, size_t sizeofobject) {
	(void)cinfo, (void)sizeofobject;
	free(object);
}

/* What is left of the cap after already_allocated. */
long jpeg_mem_available(j_common_ptr cinfo, long min_bytes_needed, long max_bytes_needed, long already_allocated) {
	(void)min_bytes_needed, (void)max_bytes_needed;
	size_t cap = limits(cinfo)->cap, already = (size_t)already_allocated;
	size_t left = cap > already ? cap - already : 0;
	return left < LONG_MAX ? (long)left : LONG_MAX;
}

enum { SPILL_CHUNK = 1 << 20 };

/* Moves count bytes between buf and fd at offset, in as many reads (or, with
 * out, writes) as it takes; false on an error or at the end of the file. */
static bool transfer(int fd, char *buf, off_t offset, size_t count, bool out) {
	while (count > 0) {
		ssize_t n = out ? pwrite(fd, buf, count, offset) : pread(fd, buf, count, offset);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		buf += n, offset += n, count -= (size_t)n;
	}
	return true;
}

/* transfer, SPILL_CHUNK at a time: each written chunk synced, then every
 * chunk dropped from the page cache (that failing is no error). */
static bool transfer_chunked(int fd, void *buf, long offset, long count, bool out) {
	char *p = buf;
	for (long done = 0; done < count;) {
		size_t n = count - done < SPILL_CHUNK ? (size_t)(count - done) : SPILL_CHUNK;
		off_t at = (off_t)offset + done;
		if (!transfer(fd, p + done, at, n, out) || (out && fdatasync(fd) != 0))
			return false;
		posix_fadvise(fd, at, (off_t)n, POSIX_FADV_DONTNEED);
		done += (long)n;
	}
	return true;
}

static void read_store(j_common_ptr cinfo, backing_store_ptr info, void *buf, long offset, long count) {
	if (!transfer_chunked(fileno(info->temp_file), buf, offset, count, false))
		ERREXIT(cinfo, JERR_TFILE_READ);
}

static void write_store(j_common_ptr cinfo, backing_store_ptr info, void *buf, long offset, long count) {
	if (!transfer_chunked(fileno(info->temp_file), buf, offset, count, true))
		ERREXIT(cinfo, JERR_TFILE_WRITE);
}

#define SPILL_NAME "jpeg-XXXXXX.tmp"

/* <dir>/<name> into path; false if it does not fit. */
static bool spill_path(char path[PATH_MAX], const char *dir, const char *name) {
	int n = snprintf(path, PATH_MAX, "%s/%s", dir, name);
	return n >= 0 && n < PATH_MAX;
}

static void close_store(j_common_ptr cinfo, backing_store_ptr info) {
	char path[PATH_MAX];
	fclose(info->temp_file);
	if (spill_path(path, limits(cinfo)->spill_dir, info->temp_name))
		unlink(path);
}

/* Whether dir's file system has room for need bytes and a 16 MiB margin (the
 * card is shared with the library and the app's own files). */
static bool has_room(const char *dir, uint64_t need) {
	struct statvfs v;
	return statvfs(dir, &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize >= need + (16u << 20);
}

/* A temp file <spill_dir>/jpeg-XXXXXX.tmp, its name in info->temp_name and
 * its descriptor in info->temp_file (a stream only for the descriptor: it is
 * never read or written through). No spill directory is no backing store
 * (TOO_LARGE). A path over PATH_MAX, a file system without room for every
 * store opened so far (libjpeg opens them all before it writes any), or a
 * file that cannot be made is JERR_TFILE_CREATE (NO_MEMORY: tried again
 * later), before any is written. */
void jpeg_open_backing_store(j_common_ptr cinfo, backing_store_ptr info, long total_bytes_needed) {
	thumb_jmem_t *m = limits(cinfo);
	const char *dir = m->spill_dir;
	char path[PATH_MAX];
	if (!dir)
		ERREXIT(cinfo, JERR_NO_BACKING_STORE);
	m->spill_bytes += total_bytes_needed > 0 ? (uint64_t)total_bytes_needed : 0;
	if (!spill_path(path, dir, SPILL_NAME) || !has_room(dir, m->spill_bytes))
		ERREXIT(cinfo, JERR_TFILE_CREATE);
	int fd = mkstemps(path, 4);
	if (fd < 0)
		ERREXIT(cinfo, JERR_TFILE_CREATE);
	info->temp_file = fdopen(fd, "w+b");
	if (!info->temp_file) {
		close(fd);
		unlink(path);
		ERREXIT(cinfo, JERR_TFILE_CREATE);
	}
	_Static_assert(sizeof SPILL_NAME <= sizeof info->temp_name, "a spill file's name fits temp_name");
	memcpy(info->temp_name, path + strlen(path) - (sizeof SPILL_NAME - 1), sizeof SPILL_NAME);
	info->read_backing_store = read_store;
	info->write_backing_store = write_store;
	info->close_backing_store = close_store;
	m->stores++;
}

long jpeg_mem_init(j_common_ptr cinfo) {
	size_t cap = limits(cinfo)->cap;
	return cap < LONG_MAX ? (long)cap : LONG_MAX;
}

void jpeg_mem_term(j_common_ptr cinfo) {
	(void)cinfo;
}
