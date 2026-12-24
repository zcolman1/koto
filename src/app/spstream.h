#ifndef R1_APP_SPSTREAM_H
#define R1_APP_SPSTREAM_H

#include "src/core/spproto.h"
#include "src/decoders/source.h"

/* The client of the streaming helpers' stream channels (fd 4, the plan's OPEN,
 * READ and CLOSE), one a service (r1spot's, r1tidal's): the decoder sources
 * (source.h) for spotify:track:<id> and tidal:track:<id> paths. A track opens as a fopencookie FILE whose reads become READs of at
 * most the rest of the helper's 32 KiB block, and whose seeks are local; the
 * decoder gives it a 32 KiB stdio buffer (buf_bytes), and it keeps its last
 * four blocks, so a seek asks for each block it reads once. CLOSE waits 1 s
 * at most for its reply. The
 * engine thread opens, reads and closes; the app thread attaches and
 * detaches the channel. A request waits for its reply at most 10 s
 * ($R1_SPOTIFY_READ_MS overrides, for checks); a limit passed, a channel
 * closed or broken, ERR offline, signed_out, rejected or not_premium, or a stream of an earlier
 * channel is a lost source (decoder_source_t.lost), not a decode error. */

/* App thread: fd is the stream channel of a new helper (-1: none). Bumps the
 * generation, so streams opened on an earlier channel are lost. The caller
 * keeps owning fd; a channel still attached is detached first. */
void spstream_attach(sp_service_t svc, int fd);

/* App thread: shuts the channel down (shutdown(2)), so that a read blocked on
 * it returns lost at once, waits for that read to return, and forgets it.
 * The caller may close the fd once this returns. */
void spstream_detach(sp_service_t svc);

/* App thread: the network is away (or back). Away, a request waits for its reply 1.5 s at most: what the helper has
 * read ahead comes at once, and the rest will not come, so the engine is soon free for a pause. */
void spstream_set_away(sp_service_t svc, bool away);

/* Before the first open: asked every 100 ms by the thread an open waits on; once true the open is given up, as lost. */
void spstream_set_moot(bool (*moot)(void));

/* The service's source, to give decoder_add_source. */
const decoder_source_t *spstream_source(sp_service_t svc);

/* The kbps of the file the last open of path got (320, 160 or 96; 1411 lossless), 0 if
 * none of the last few opens was of path. Any thread. */
int spstream_kbps(const char *path);

/* The service's last open was refused because its account has no Premium (the engine only says "source gone", and the
 * helper's ACCOUNT event may come after it). Any thread. */
bool spstream_no_premium(sp_service_t svc);

#endif
