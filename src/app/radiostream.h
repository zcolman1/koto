/* The radio's decoder source (source.h) for radio:<uuid> paths: a live stream read from the pipe r1net radio-play
 * writes the station's audio to (fd 3 of the child, radio.c's). The app thread attaches the pipe once the stream is
 * ready, and detaches it when the child goes; the engine thread opens, reads and closes.
 *
 * - open: a fopencookie FILE over the attached pipe, for the path it was attached for, once per attach. None attached,
 *   another path's, one taken already: NULL and *lost true, at once, never waiting.
 * - kind: from the format line ("mp3", "aac", "ogg") and the first bytes, which attach took off the pipe and the FILE
 *   gives back first (radiologic's radio_kind). An "ogg" head too short to show Opus (attach does not wait) is topped
 *   up first, on the engine thread: at most 3 s for its first 64 bytes.
 * - reads are read(2) after a poll of at most 16 s; the pipe's end, an error, no byte in 16 s or a detach is lost (a
 *   read error on the FILE, decoder_source_t.lost), never the stream's clean end. Seeks fail, but a forward SEEK_CUR
 *   (or a SEEK_SET past where it is) reads and drops. */
#ifndef R1_APP_RADIOSTREAM_H
#define R1_APP_RADIOSTREAM_H

#include "src/decoders/source.h"

/* A pipe for the child's audio (fds[0] the read end, non-blocking, and fds[1] the write end, both close-on-exec),
 * 256 KiB deep (F_SETPIPE_SZ) so that the prebuffer fits. False when none could be made. */
bool radiostream_pipe(int fds[2]);

/* App thread: the read end of the child's pipe, for path, with r1net's format, the gen-th connection of radio.c
 * (streams of another are lost). Takes the first bytes waiting on fd (at most 512, without waiting) for kind. The
 * caller keeps owning fd; a pipe still attached is detached first. */
void radiostream_attach(int fd, const char *path, const char *format, unsigned gen);

/* App thread: the pipe is forgotten; a read blocked on it returns lost at once, and this waits for it to leave. The
 * caller may close the fd once this returns. */
void radiostream_detach(void);

/* The source to give decoder_add_source. */
const decoder_source_t *radiostream_source(void);

#endif
