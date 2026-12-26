#ifndef R1_ENGINE_ENGINE_H
#define R1_ENGINE_ENGINE_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/engine/ambient.h"
#include "src/engine/dsp.h"
#include "src/engine/output.h"
#include "src/engine/playqueue.h" /* repeat_t for CMD_SET_REPEAT, playqueue_t for engine_queue_copy */

/* The playback engine: one thread that runs decoder -> (mono upmix) -> (DSP)
 * -> (upsampling) -> (ambient) -> (dither) -> output, blocking in the output's
 * write while playing or while ambient plays alone, and on its command queue
 * when idle. A sample rate the output refuses is played at the smallest of 2,
 * 3, 4 or 6 times it that the output accepts.
 * All times and positions (every event's ms and duration_ms) are in the
 * track's own time, whatever the upsampling or the playback speed: at 1.5x a
 * pause after a minute of listening is at 90 s. While the DSP is the
 * identity (dsp.h) and no upsampling is needed, the decoded samples reach the
 * output unchanged; otherwise the output is dithered (pcm_quantize) to the
 * container actually opened. An ambient sound (engine_set_ambient) is mixed
 * in after the DSP and the upsampling, before the dither, and plays alone
 * while the music does not. Callers post commands (never blocking) and drain
 * events from a queue whose eventfd is readable while events are pending. */

typedef enum { ENGINE_STOPPED, ENGINE_PLAYING, ENGINE_PAUSED } engine_state_t;

/* CMD_PREV restarts a track more than 3 s in, else goes back one; value 1 always goes back one (a swipe).
 * CMD_SEEK takes ms. CMD_SET_SHUFFLE takes value 1/0 and uses ms (if non-zero)
 * as the shuffle seed; also pos = the track to put first (SIZE_MAX: the
 * current one; pq_set_shuffle). CMD_SET_REPEAT takes a repeat_t in value.
 * CMD_POSITION_EVENTS: value 1/0; ms, if non-zero, is the interval (track
 * time; 0: engine_config_t's position_event_ms).
 *
 * Queue positions (pos, to) index the play order, as in the copy
 * engine_queue_copy gives. The edits are playqueue.h's, made on the engine's
 * queue in turn, so a caller applying the same calls to its own copy as each
 * is accepted stays in step (EV_QUEUE says when to check).
 *   CMD_JUMP pos: plays that queue position, also from PAUSED or STOPPED
 *            (the output's contents are dropped); out of range, nothing.
 *            ms is where in the track it starts (clamped to its end, as
 *            engine_restore's position; should it not open, the next starts
 *            from 0). value non-zero keeps the pause: a PAUSED engine stays
 *            paused there (EV_TRACK at once, with that ms); released, the
 *            place moves (that EV_TRACK too; the output stays closed).
 *   CMD_MOVE pos -> to (pq_move); the track playing plays on, and the next is
 *            whatever then follows it, gaplessly. value 1 (Play next):
 *            pq_move_next, whatever to says.
 *   CMD_REMOVE pos (pq_remove): refused for the current position, and out of
 *            range. value 1 (Undo): the n tracks numbered from pos instead,
 *            wherever they are now (pq_remove_tracks); the current one stays.
 *   CMD_CLEAR (pq_clear): every entry but the current one goes; the track
 *            playing plays on.
 *   CMD_INSERT paths (n of them, copied: the caller's are only read in
 *            engine_cmd), pq_insert: they join the track list, numbered
 *            from `to`, which must be the number of tracks given so far
 *            (engine_play's or engine_restore's n, plus those inserted
 *            since; removed ones still count): otherwise refused, so that
 *            caller and engine never number them differently. value 1 (Play
 *            next) puts them after the current position and what Play next
 *            has lined up there (pq_insert_next), whatever pos says: the queue may have moved on since the caller looked (a
 *            track change it has not heard of yet, a gapless next already
 *            opened, a wrap under REPEAT_ALL, a Prev in flight). Otherwise
 *            at pos: past the end is the end, and at or before the current
 *            position is just after it. The track loaded plays on, the
 *            output's history with it (a pause in an earlier track's tail is
 *            still taken there), and the next is whatever then follows it,
 *            gaplessly. engine_cmd returns false, changing nothing, when out
 *            of memory too.
 *   CMD_REPATH paths[0] to paths[1] (n 2, copied as CMD_INSERT's): a folder
 *            or file moved on the card. Every track path at paths[0] or under
 *            it ("<paths[0]>/...") is rewritten to start with paths[1]
 *            instead, the loaded track's too (its open file plays on; a
 *            reopen finds it at the new place). Nothing else changes and no
 *            event is sent. engine_cmd returns false for any other n or a
 *            NULL path.
 *
 * CMD_STOP and the queue's end leave the output open (drained or dropped,
 * idle) and the engine STOPPED: it is closed pause_close_ms later (after
 * ambient, engine_set_ambient, has gone off), or at CMD_RELEASE, engine_restore
 * or engine_destroy, so that a play within that time that needs the same format
 * writes to it with no close and no open.
 * A stop on an error (EV_ERROR) closes it at once.
 *
 * CMD_RELEASE, before a suspend: nothing audio-related stays open. Ambient
 * goes off at once (EV_AMBIENT "released", first). From PAUSED or STOPPED the
 * output is closed and the decoder closed; the queue, the current track and
 * the place are kept. PLAYING pauses first, at the point heard. EV_STATE always
 * follows, as an acknowledgement (the only one, from PLAYING), with state
 * PAUSED (or STOPPED) and ms the place. A released PAUSED
 * engine opens the track again at that place on CMD_RESUME or CMD_TOGGLE (its
 * EV_TRACK follows once the output is open, as after a restore; a file that
 * no longer opens is an EV_ERROR, and the next track plays from its start;
 * a track whose source is still gone stays released at the place: EV_STATE
 * PAUSED, then EV_ERROR "source gone", with no EV_TRACK);
 * CMD_SEEK while released moves the place, and so does a CMD_JUMP that keeps
 * the pause; CMD_NEXT, CMD_PREV and other CMD_JUMPs load as usual.
 *
 * CMD_RELEASE with value 1, the source only (a station's or Spotify's stream
 * closes): all of that, but ambient stays on, with no EV_AMBIENT off. Its
 * writes alone go on, opening the output again as they need; a resume cuts
 * them first, as for any music that starts.
 *
 * A lost source (a track of the decoders' registered source, source.h, whose
 * network or helper is gone: decoder_lost) is never a skip, nor one of the
 * failed tracks in a row that end the queue. A read or seek that finds it gone
 * while PLAYING releases as CMD_RELEASE does from PLAYING (paused at the
 * point heard, the output and decoder closed: EV_STATE PAUSED), then sends
 * EV_ERROR "source gone" with that ms. One gone at its open (any load: a
 * play, a jump, Next, the next track of the queue, a restore, a resume)
 * leaves the engine on that track, PAUSED and released, at the place asked
 * (a restore's, a jump's or a resume's, else 0), the output closed: EV_TRACK
 * if the track was not announced yet (duration_ms 0, bit_perfect false,
 * factor 0, format zeroed), EV_STATE PAUSED, EV_ERROR "source gone" (and for
 * engine_restore, its EV_QUEUE then, as usual). CMD_RESUME or CMD_TOGGLE
 * opens it again there, which may find it gone again the same way. A pause,
 * CMD_RELEASE or a device gone that lands in an earlier track's tail (just
 * after a gapless switch) and reloads it with its source gone sends one
 * EV_STATE PAUSED (a pause's comes first, then that EV_TRACK), and only
 * "source gone" (no "output device gone").
 *
 * A live track (a source's, source.h: decoder_live) has no length and no place
 * but where it has got to: EV_TRACK's duration_ms is 0, it opens at 0 whatever
 * place is asked (a restore's, a jump's, a resume's: a lost source's too, whose
 * resume connects again), and CMD_SEEK is ignored. After a drop (a pause,
 * CMD_REOPEN) it plays on from where its decoder has got to. Its decoder
 * stopping before the stream ends is EV_ERROR "read error" (decoder_read).
 *
 * CMD_REOPEN, after the output's device has changed (output_router_target):
 * PLAYING drops what the output holds (through its drop), closes it and
 * opens it again, playing on from the point heard, as a pause and resume
 * would (with no EV_STATE; an EV_TRACK only if what it says changes, or for
 * a reload into an earlier track's tail). PAUSED (released or not) and
 * STOPPED close the output if it is open, and nothing else, so the next play
 * opens it anew; with ambient on, its next chunk opens it at once, on the new
 * device.
 *
 * CMD_SET_DOP value 1/0 (1 at engine_create): whether a DSD track plays as
 * DoP, from the next track loaded. It does only where it can be bit-perfect:
 * with its DSP chain inactive and ambient off (at its load), and while the
 * output takes DoP at the track's own rate (output.h's dop; never 16 bits,
 * never upsampled). Otherwise it plays as the decoder's 176.4 kHz PCM, with
 * no EV_ERROR: a refused open carries on as PCM, and so does a DSP change that
 * makes the chain active (engine_set_dsp), or ambient turned on
 * (engine_set_ambient). After a refusal, DSD tracks load as PCM
 * until the output closes (a pause long enough, CMD_REOPEN, a format change),
 * so that a DSD album on an output without DoP (Bluetooth) stays gapless.
 *
 * CMD_SET_CROSSFADE ms (0 at engine_create: off; more than 12000,
 * XFADE_MAX_MS, is taken as that): a track that plays out into the next
 * overlaps it by that long, fading out as the next fades in (equal power),
 * from the next track end on (a fade under way finishes). Only where it can
 * (xfade.h, engine_xfade.c): never on a skip, at a speed other than 1x, under
 * repeat one, from one track to the next of its folder in order, for DSD, or
 * between formats the output would reopen for. From the fade's first frame
 * the next track is the one playing (its EV_TRACK, positions from its 0); the
 * output is not bit-perfect during the fade. */
typedef enum { CMD_PAUSE, CMD_RESUME, CMD_TOGGLE, CMD_NEXT, CMD_PREV, CMD_SEEK, CMD_STOP,
			   CMD_SET_SHUFFLE, CMD_SET_REPEAT, CMD_POSITION_EVENTS,
			   CMD_JUMP, CMD_MOVE, CMD_REMOVE, CMD_CLEAR, CMD_INSERT, CMD_RELEASE, CMD_REOPEN, CMD_SET_DOP,
			   CMD_REPATH, CMD_SET_CROSSFADE /* last */ } engine_cmd_type_t;
typedef struct { engine_cmd_type_t type; uint64_t ms; int value; size_t pos, to;
				 const char *const *paths; size_t n; /* CMD_INSERT, CMD_REPATH */ } engine_cmd_t;

/* Every event carries the engine state at the time it was sent and the track
 * index (into the list given to engine_play) it concerns.
 *   EV_STATE     state changed (CMD_STOP, CMD_RELEASE and the queue's end
 *                always send one);
 *                ms is the position in the loaded track (0 if none).
 *                opening: PLAYING, and the track's EV_TRACK is still to
 *                come, with its first sound.
 *   EV_TRACK     a track was loaded: duration_ms (0 if unknown), the output
 *                format it asks for (at its own rate, even when upsampled;
 *                format.dop: DoP), dsd (the source is DSD, as DoP or PCM),
 *                bit_perfect (its samples reach the output unchanged: the DSP
 *                is the identity and the output is open at that format, with
 *                no upsampling, no 24-bit to 16-bit fallback and a source no
 *                deeper than the container: a 32-bit one is dithered to 24),
 *                depth_bits (the container a source deeper than it is
 *                dithered down to when nothing else changes its samples: 24
 *                for 32 bits, 16 for 24 bits on a 16-bit fallback; else 0),
 *                gain_db (the
 *                DSP's, dsp_gain_db; 0 when bit-perfect) and factor (the
 *                upsampling factor: 1, none; 0 while the output is closed or
 *                open for another format). A track that plays is announced
 *                once the output has been opened for it (so after the
 *                EV_STATE PLAYING of a start from STOPPED), unless an
 *                EV_QUEUE for an edit comes first: it is announced just
 *                before that, as the output then stands. One loaded paused
 *                (a restore, Next while paused) is announced at once,
 *                bit_perfect false and factor 0 while the output is closed
 *                (not known yet). Sent again for the same track, with ms the
 *                position heard, when bit_perfect, depth_bits, gain_db, factor or
 *                format.dop changes once it plays (a resume, a DSP change,
 *                DoP refused).
 *   EV_POSITION  ms of the track heard so far, while enabled by
 *                CMD_POSITION_EVENTS; sent every position_event_ms of it (or
 *                the interval CMD_POSITION_EVENTS gave).
 *   EV_ERROR     message says what failed; the track is skipped or ended,
 *                except for a lost source ("source gone": paused, see
 *                CMD_RELEASE above). A
 *                format the output refuses skips the track; the engine stops
 *                if the device cannot be opened, three tracks in a row fail
 *                at the output or a write fails, and then EV_STATE STOPPED
 *                follows, still carrying the failed track's index and the
 *                position heard (the queue does not end: no EV_QUEUE_END).
 *                A write that finds the device gone (OUT_WRITE_GONE, output.h),
 *                or an open that does (OUT_EGONE), pauses instead, at the point heard, with the output closed:
 *                EV_STATE PAUSED, then EV_ERROR "output device gone" with
 *                that ms; CMD_RESUME opens the output again and plays on.
 *                ms is the position heard in the track at index when it
 *                failed (0 for one that did not open). With index -1 it
 *                stands instead for `ms` errors coalesced while the event
 *                queue was full.
 *   EV_QUEUE_END the queue ran out; the engine is STOPPED. played_out: it
 *                drained, its last track (index) played to its end; false
 *                when Next ended it on the last track, a read or seek error
 *                or a refused format ended that track, or nothing more
 *                would open.
 *   EV_QUEUE     after every engine_play, engine_restore, CMD_SET_SHUFFLE,
 *                CMD_MOVE, CMD_REMOVE, CMD_CLEAR and CMD_INSERT handled (refused ones too); seq
 *                counts them since engine_create (the first is 1). It follows
 *                the request's other events (a play's EV_STATE, a restore's
 *                EV_TRACK and EV_STATE PAUSED, errors), and an edit's is
 *                preceded by the loaded track's EV_TRACK if that is still to
 *                come, so the track last announced is in the queue it stands
 *                for. engine_queue_copy then gives that queue, until the
 *                next. CMD_JUMP sends none: its EV_TRACK says where it went.
 *                A caller that counts the requests it made (those accepted)
 *                knows, when seq equals the count, that the copy has them
 *                all.
 *   EV_AMBIENT   the ambient sound went on or off (engine_set_ambient):
 *                ambient says whether it plays now, message why it went off:
 *                "" when asked, else "card file gone", "too short to loop",
 *                "device gone" or "released". Held like EV_STATE when the
 *                event queue is full (the latest one).
 *   EV_GAINS     a setting's ticket answered (engine_set_ambient): seq the
 *                ticket, ms when its gains are heard. Held like EV_AMBIENT. */
typedef enum { EV_STATE, EV_TRACK, EV_POSITION, EV_ERROR, EV_QUEUE_END, EV_QUEUE, EV_AMBIENT,
			   EV_GAINS } engine_event_type_t;
typedef struct { engine_event_type_t type; engine_state_t state; long index; uint64_t ms;
				 uint64_t duration_ms; out_format_t format; float gain_db; bool bit_perfect; bool played_out; bool dsd;
				 uint64_t seq; uint8_t factor; uint8_t depth_bits; bool ambient; bool opening;
				 int gen; /* engine_event_stale */ char message[128]; } engine_event_t;

/* pause_close_ms: how long the output stays open after a pause, CMD_STOP or
 * the queue's end (see CMD_RELEASE above), for an output with no
 * pause_close_ms of its own (output.h).
 * position_event_ms: track time heard between EV_POSITION events.
 * pass_frames: source frames a pass decodes at speed 1, and what a pass of
 * ambient alone writes: 256 to 4096; 0 is 4096. The work of a pass is done at
 * once, so smaller passes spread it out: on a single core, a whole 4096 at a
 * time takes a UI frame now and then. */
typedef struct { uint32_t pause_close_ms; uint32_t position_event_ms; uint32_t pass_frames; } engine_config_t;

/* Starts the engine thread. cfg NULL means 5000 / 1000 ms. NULL on failure. */
typedef struct engine engine_t;
engine_t *engine_create(output_t *out, const engine_config_t *cfg);
/* Stops and joins the thread and closes the output if it is open. Does not
 * destroy `out`. No other engine call may run concurrently with it. */
void engine_destroy(engine_t *e);

/* Copies the paths and replaces the queue, starting playback at `start`
 * (clamped to 0 if out of range; n == 0 stops, leaving the output open as
 * CMD_STOP does). Shuffle and repeat settings
 * carry over. Returns false if the command queue is full or memory runs out.
 * Never blocks. */
bool engine_play(engine_t *e, const char *const *paths, size_t n, size_t start);

/* Whether the event is of a queue replaced since: sent before the engine had
 * the last engine_play or engine_restore accepted, so its index is not one of
 * the new queue's. For the thread that makes those requests. */
bool engine_event_stale(engine_t *e, const engine_event_t *ev);

/* Whether a stale event is to be left out: it tells of the replaced queue's tracks, or of its end, which the new
 * queue has none of. An EV_STATE still counts (the new queue may say only a change of it), as do the events that are
 * of no queue. */
bool engine_event_dead(engine_t *e, const engine_event_t *ev);

/* Whether a track now being opened is no longer wanted: a newer queue or a
 * CMD_STOP waits. For a source whose open can take long, to give up (failed or
 * lost, the engine then tries no more tracks and reports nothing). Engine
 * thread, or any while the engine lives. */
bool engine_open_moot(engine_t *e);

/* Like engine_play, but leaves the queue PAUSED at position_ms of track
 * `index` without opening the output (nothing plays until CMD_RESUME or
 * CMD_TOGGLE, which open it). `shuffle`, `seed` and `repeat` replace the
 * current settings (a repeat outside repeat_t keeps the current one). The
 * shuffled order is rebuilt as when shuffle was turned on with track
 * `shuffle_first` current (engine_shuffle_state gives both), then `index` is
 * found in it; shuffle_first >= n anchors it at `index`. order: with shuffle,
 * the play order to use (n entries, copied) instead of rebuilding it from the
 * seed (which is still kept, as engine_shuffle_state's); NULL, or not a
 * permutation of 0..n-1, rebuilds as before. Without shuffle it is ignored.
 *
 * Events: EV_TRACK with ms = position_ms (clamped to the track's end), then
 * EV_STATE PAUSED, then EV_QUEUE; a following CMD_RESUME plays from that
 * frame. As with
 * engine_play, an out-of-range index is clamped to 0 and a track that cannot
 * be opened sends EV_ERROR and the next one is loaded instead, from its start
 * (still paused, the output still closed); if none can be, EV_QUEUE_END and
 * STOPPED. A track whose source is gone (see CMD_RELEASE) is kept instead:
 * EV_TRACK (ms position_ms, duration_ms 0), EV_STATE PAUSED, EV_ERROR "source
 * gone", EV_QUEUE. A restore while playing replaces the queue; any restore
 * closes the output (one left open by a pause, a stop or the queue's end too).
 * Returns false if the command queue is full or memory runs out. */
bool engine_restore(engine_t *e, const char *const *paths, size_t n, size_t index, uint64_t position_ms,
					bool shuffle, uint32_t seed, size_t shuffle_first, const size_t *order, int repeat);

/* The shuffle seed the engine last applied (0 before any). Thread-safe. */
uint32_t engine_shuffle_seed(engine_t *e);
/* Whether the queue is shuffled, with the seed of its order and the track
 * that was current when it was shuffled (the order's first; 0 when not
 * shuffled), read together. Thread-safe. Saving these with the current index
 * lets engine_restore rebuild the same order (until a move or remove: then
 * save the order itself, from engine_queue_copy). */
bool engine_shuffle_state(engine_t *e, uint32_t *seed, size_t *first);

/* A deep copy of the queue as of the last EV_QUEUE sent, and that EV_QUEUE's
 * seq (0, and an empty queue, before the first). Its pos and repeat are not
 * kept current (the queue only moves along between EV_QUEUEs): find the
 * current track with pq_find. False (out empty) when out of memory.
 * Thread-safe. Free with pq_free. */
bool engine_queue_copy(engine_t *e, playqueue_t *out, uint64_t *seq);

/* Posts a command. Returns false if the command queue is full (the command is
 * dropped). Never blocks. */
bool engine_cmd(engine_t *e, const engine_cmd_t *c);

/* Posts a copy of the DSP settings (all of them, applied together). Latest
 * wins: settings posted while earlier ones are still waiting in the command
 * queue replace them there, in their place among the commands, so a burst of
 * edits takes one queue slot and only the newest is applied. Returns false,
 * changing nothing, when they are not valid (dsp_settings_valid), or when none
 * are waiting and the command queue is full. Never blocks. They apply to the
 * loaded track from its next chunk, after what the output already holds,
 * without dropping it (EQ changes fade, and ReplayGain, preamp and balance
 * changes ramp: dsp.h); turning ReplayGain on reads the track's tags then.
 * Each track load configures the DSP at the track's rate with the latest
 * settings and, with ReplayGain on, its gain tags (a file that cannot be read
 * counts as untagged). Settings the DSP cannot take at a track's rate are
 * applied as nearly as it can (logged on stderr): a track below 8000 Hz plays
 * at 1x, and should a filter not suit the rate, the EQ is off for that track;
 * the settings themselves are kept for the tracks after it.
 *
 * Speed (pitch preserved) changes the output's length, never a position. A
 * change of speed while playing restarts the track at the point heard (what
 * the output already holds is dropped, the output stays open); paused, it
 * applies at the resume. At any speed but 1, the point heard (a pause's, a
 * position's) is exact to within sonic's pitch period (rate / 65 frames),
 * however long the track has played.
 *
 * A DoP track never goes through the DSP: settings that make its chain active
 * restart it at the point heard as PCM, with them applied (what the output
 * holds is dropped, as for a change of speed); paused, it is PCM from the
 * place. Settings that make a DSD track's chain inactive again leave it as
 * PCM until its next load. */
bool engine_set_dsp(engine_t *e, const dsp_settings_t *s);

/* An ambient sound: a noise made here, or a card file looped. */
typedef struct {
	amb_kind_t kind;     /* AMB_OFF turns it off */
	char path[PATH_MAX]; /* AMB_FILE: the file, absolute */
	int gain_db10;       /* tenths of a dB, AMB_GAIN_MIN_DB x 10 (silence, still on) to 0, clamped */
	bool at_once;        /* off with no fade, dropping what the output holds while music is not playing */
	uint32_t start_ms;   /* AMB_FILE: the loop's start in the file (0: its start) */
	uint32_t length_ms;  /* AMB_FILE: the loop's length from start_ms (0: to the file's end) */
	uint32_t fade_ms;    /* the fade in, an off's fade out, a switch's (fade_ms / 2 out, then fade_ms in); 0: as today */
	int music_db10;      /* the music's gain under ambient, AMB_GAIN_MIN_DB x 10 to 0, clamped (below) */
	uint32_t ticket;     /* not 0: answered by EV_GAINS once the gains are applied (below) */
} engine_ambient_t;

/* Posts a copy of the ambient settings. Latest wins, as engine_set_dsp: a
 * burst takes one queue slot and only the newest is applied. False, changing
 * nothing, when kind is not an amb_kind_t, or when none are waiting and the
 * command queue is full. Never blocks.
 *
 * Ambient is one looping source with its own on and off, mixed into each
 * chunk the music writes after its DSP and any upsampling and before the
 * dither (a mixed chunk is processed audio: never bit-perfect, always
 * dithered), at the output's rate (out_req's rate x factor), on every write
 * path but DoP, which it never touches. A noise is made at that rate; a card
 * file (stereo or mono, its own rate converted, ambient.h) loops, its end
 * blending into its start (amb_blend_frames; a file under AMB_MIN_LOOP_MS is
 * refused: "too short to loop"), or, with its length unknown, starting over
 * at its end with no blend. A start fades in over AMB_FADE_MS (proportionally
 * less from part way, as after an off that is fading), a change of gain
 * ramps over AMB_RAMP_MS (each new gain logged), another sound replaces the
 * one playing at the gain it has, and an off fades out over AMB_FADE_MS, then
 * closes the file, unless at_once. At AMB_GAIN_MIN_DB it is silent but on.
 *
 * A card file with start_ms or length_ms loops a region of it instead:
 * [start_ms, start_ms + length_ms) (length_ms 0: to the file's end), its
 * frames taken at the file's rate (rounded down). With the file's length known
 * the region is kept in the file, no longer than it and moved back from its
 * end as far as it must be (7 s for 3 s of an 8 s file loops 5 s to 8 s; a
 * start past the end with length_ms 0 is empty, too short). It opens sought to
 * its start and loops as a whole file does: its blend is amb_blend_frames of
 * the region's length, under AMB_MIN_LOOP_MS it is refused ("too short to
 * loop"), and the blend's head is the file opened again and sought to the
 * start; with the length unknown, at the region's end (or the file's) a seek
 * back to its start, with no blend. A seek that fails, there or at the start,
 * is "card file gone". The same file with another region is another sound.
 * fade_ms, when not 0, is the fade in's length in place of AMB_FADE_MS (less
 * from part way, as above), and an off's fade_ms its fade out's. A switch,
 * another sound asked for with fade_ms while one is heard (its gain above
 * silence): the one heard plays on, its gain going to silence over
 * fade_ms / 2, while the new setting waits; then the new one starts and
 * fades in over fade_ms. A setting that arrives during that fade out
 * replaces the one waiting (latest wins, whatever its own fade_ms); an off
 * lets the fade out go on, to off (with its EV_AMBIENT off, as for any off),
 * and one at_once ends it at once. With fade_ms 0, or nothing heard, another
 * sound replaces the one playing, as above; with fade_ms set it then fades
 * in over fade_ms from where the gain is.
 *
 * While the music is not PLAYING (paused, stopped, the queue's end, released)
 * the engine writes ambient-only chunks of CHUNK_FRAMES, taking commands
 * between them as while PLAYING, and the output is not closed for the pause.
 * When it ends there, what the output holds is drained (an off's fade, a card
 * file that fails, another sound that cannot play), or dropped (at_once), and
 * pause_close_ms counts from that. An off's EV_AMBIENT follows the drain.
 * The output it uses: the one open, unless a track is loaded whose format
 * it is not, which opens for that track (so a resume needs no reopen; a
 * format the output refuses falls back to ambient's own); with none open and
 * no track loaded, ambient's own: stereo 24-bit (16-bit if refused) at the
 * file's rate, or AMB_NOISE_RATE for a noise. Music that starts (a resume, a
 * play, a jump) cuts what the output holds of ambient alone first (below), so
 * it starts at once and the place stays exact.
 *
 * While ambient plays, whatever drops what the output holds (a pause, music
 * that starts, a seek, CMD_NEXT, CMD_PREV, CMD_JUMP, a play, CMD_STOP, a
 * change of speed) cuts it instead, on an output that can rewind (output.h)
 * at the format open: the output keeps its next 50 ms, the rest is pulled
 * back, any music in it fades out over 20 ms at once, and the ambient that was
 * pulled back is played again before any more is made, so ambient goes on with
 * no gap. The place is taken before the cut, as before a drop: the music
 * sounds on for those 70 ms past it, and a resume plays them again. Where it
 * cannot (Bluetooth, a DoP stream, nothing queued, ambient just turned on
 * under music already queued), it drops as ever.
 *
 * While ambient is on or fading out, EV_TRACK's bit_perfect is false (resent
 * by the next chunk played when that changes), a DSD track loads as PCM, and
 * one playing as DoP goes on as PCM from the point heard (what the output
 * holds is dropped), or from the place when not PLAYING, as for a DSP change
 * that makes its chain active; it stays PCM after ambient goes off, until its
 * next load.
 *
 * EV_AMBIENT on is sent once the sound is first mixed into a chunk (again
 * for another sound, a switch's once it starts, or one that was fading out);
 * a level change sends none.
 * Off, with its reason: an off asked for (at the fade's end; at once for
 * at_once, or when ambient was off already: an acknowledgement); a card file
 * that does not open, is not one it can play (more than 2 channels, a rate
 * of 0) or fails a read or a reopen ("card file gone"; any music plays on);
 * one too short; an output that cannot be opened or written for ambient
 * alone ("device gone": no retry, the output closed; the music's state is
 * unchanged); a write that finds the device gone while PLAYING (after the
 * music's EV_STATE PAUSED and EV_ERROR "output device gone") and every stop
 * on an error (after its EV_STATE STOPPED): "device gone"; CMD_RELEASE
 * ("released", before its EV_STATE). Ambient carries on through a pause, a
 * stop, the queue's end, a crossfade, a speed change, a lost source, a
 * CMD_RELEASE of the source only and CMD_REOPEN (on the new device); an output
 * reopened for another format cuts it for the reopen and it goes on at the new
 * rate.
 *
 * The lift (spec 2026-11-09): music_db10 is a gain on the music, applied
 * before ambient is added, on every write path but DoP, ramping over
 * AMB_RAMP_MS. It stays as set, ambient on or off, until set again; while it
 * is not 0 dB the music is processed as while ambient plays (not bit-perfect,
 * a DSD track loads as PCM). A change of either gain while ambient plays at a
 * level (not fading out or switching), on an output that can rewind, with
 * nothing part written, re-mixes what the output holds (a regain): the output
 * keeps its next 50 ms and the rest is mixed again from the record, music and
 * ambient at the new gains, and written at once. A setting with a ticket is
 * answered by EV_GAINS: seq the ticket, ms when its gains are heard (50 ms
 * and the ramp after a regain, else what the output holds and the ramp; the
 * ramp alone with no output open). */
bool engine_set_ambient(engine_t *e, const engine_ambient_t *a);

/* Readable while events are pending; always drain with engine_poll_event
 * until it returns false (the last few events can be pending after the fd
 * stops being readable, within one such drain). The engine never waits for
 * the reader: past 256 pending events it keeps only the latest state, track,
 * queue-end, queue and ambient events and a count of errors, which are delivered after
 * the rest, in order. At most one EV_POSITION is pending at a time (a newer one is
 * skipped until the reader takes it). */
int engine_event_fd(engine_t *e);
bool engine_poll_event(engine_t *e, engine_event_t *ev);

#endif
