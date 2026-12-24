#ifndef R1_ENGINE_ENGINE_PRIV_H
#define R1_ENGINE_ENGINE_PRIV_H

#include "src/engine/engine.h"

#include "src/core/msgq.h"
#include "src/engine/playqueue.h"
#include "src/engine/resample.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* The engine's own: struct engine and the helpers its files share (engine.c,
 * engine_ambient.c, engine_events.c, engine_out.c, engine_speed.c,
 * engine_xfade.c). The helpers run on the engine thread. */

#define CHUNK_FRAMES 4096
_Static_assert(CHUNK_FRAMES <= DSP_MAX_FRAMES, "a chunk must fit one dsp_process call at any speed");
/* The output is stereo: mono is doubled, anything wider is refused. */
#define MAX_CHANNELS 2
/* Gapless switches remembered while their tail may still be in the output. */
#define HISTORY 8
/* Ambient is made in blocks of at most AMB_OUT_FRAMES output frames, from at
 * most AMB_IN_FRAMES of a card file's. */
#define AMB_OUT_FRAMES 1024
#define AMB_IN_FRAMES 2048

/* ITEM_DSP and ITEM_AMBIENT carry nothing: they apply the engine's dsp_mail
 * and amb_mail. */
enum { ITEM_CMD, ITEM_PLAY, ITEM_DSP, ITEM_AMBIENT, ITEM_QUIT };

/* A new queue: engine_play, or engine_restore (restore set); also
 * CMD_INSERT's paths (paths and n only). */
typedef struct {
	char **paths;
	size_t n, start;
	bool restore;
	uint64_t position_ms;
	bool shuffle;
	uint32_t seed;
	size_t first;
	size_t *order; /* restore: the play order given (n entries), or NULL */
	int repeat;
} play_req_t;

typedef struct {
	int kind;
	engine_cmd_t cmd;
	play_req_t *play; /* ITEM_PLAY, and ITEM_CMD's CMD_INSERT: owned by the queue until popped */
	int64_t at;       /* when it was posted (now_us) */
} item_t;

/* Side store for events that did not fit in the queue. */
enum { HELD_STATE, HELD_TRACK, HELD_QUEUE_END, HELD_ERROR, HELD_QUEUE, HELD_AMBIENT, HELD_GAINS, HELD_KINDS };
typedef struct {
	bool set;
	uint64_t seq;   /* order among held events */
	uint64_t count; /* HELD_ERROR: errors folded into this one */
	engine_event_t ev;
} held_t;

/* A track that ended while the output stayed open (a gapless switch). */
typedef struct {
	size_t qpos; /* its play queue position */
	long index;
	uint64_t frames; /* output frames of it, all written or held by the resampler */
	uint16_t speed;  /* x100, that it played at; at 1, src0 and src_end are unused */
	uint64_t src0, src_end; /* the source frames those output frames were made from */
	uint32_t rate;   /* its frames' (a DSD track reloaded as DoP or PCM may have others) */
} past_t;

struct engine {
	output_t *out;
	engine_config_t cfg;
	long pass; /* cfg.pass_frames, 0 made CHUNK_FRAMES, at most CHUNK_FRAMES */
	msgq_t *cmdq, *evq;
	pthread_t thread;
	atomic_bool quit;
	atomic_int stops;        /* CMD_STOPs queued, not yet handled */
	atomic_int posted, gen;  /* queues asked for (engine_play, engine_restore), and those the engine thread has taken */
	atomic_bool position_queued; /* an EV_POSITION is waiting in evq */
	pthread_mutex_t held_mu;     /* guards held, nheld, held_seq */
	held_t held[HELD_KINDS];
	int nheld;
	uint64_t held_seq;
	pthread_mutex_t queue_mu; /* guards the queue snapshot below */
	bool sh_on;
	uint32_t sh_seed;  /* the seed last applied */
	size_t sh_first;   /* the shuffled order's first track */
	playqueue_t pub;   /* the queue as of the last EV_QUEUE (engine_queue_copy) */
	uint64_t pub_seq;  /* that EV_QUEUE's seq */
	bool pub_ok;       /* pub is whole (false: no memory for it) */
	/* DSP edits (engine_set_dsp): latest wins. */
	pthread_mutex_t dsp_mu;  /* guards dsp_mail and dsp_posted */
	dsp_settings_t dsp_mail; /* the newest settings posted: a whole copy */
	bool dsp_posted;         /* an ITEM_DSP in cmdq is still to take dsp_mail */
	/* Ambient edits (engine_set_ambient): latest wins, the same way. */
	pthread_mutex_t amb_mu;   /* guards amb_mail and amb_posted */
	engine_ambient_t amb_mail;
	bool amb_posted;

	/* Everything below is owned by the engine thread. */
	engine_state_t state;
	char **paths;
	size_t npaths;
	playqueue_t pq;
	bool shuffle;
	repeat_t repeat;
	bool unsaid;   /* STOPPED with no EV_STATE, for a newer queue (load_current) */
	bool ended;    /* STOPPED because the queue ran out: Prev restarts the last track */
	size_t streak; /* consecutive tracks that produced no audio */
	int out_fails; /* consecutive tracks that failed at the output; reset by audio */

	decoder_t *dec;
	audio_format_t afmt; /* as the decoder reads: afmt.dop, DoP words (see engine.c) */
	bool dsd;            /* the loaded track is DSD, read as DoP or PCM */
	uint32_t pcm_rate;   /* its rate as PCM: the DSP is configured at it */
	bool dop_on;         /* CMD_SET_DOP: DSD plays as DoP where it can */
	long index;
	uint64_t pos, dec_pos;
	bool produced;    /* the loaded track has written audio */
	bool track_event; /* EV_TRACK not yet sent for the loaded track */

	bool out_open;
	int paced; /* engine_pace: 1 while the thread runs SCHED_BATCH */
	bool pace_off; /* R1_NO_PACE=1: the engine as before, an A/B */
	bool pass_noted; /* the frame log's note of a pass's work (uigate_note) */
	struct timespec pass_t0, pass_c0;
	out_format_t out_req; /* asked for; the open format may be its 16-bit fallback */
	uint8_t out_bits;     /* the container actually opened: out_req's, or 16 */
	bool out_gone;        /* the last write that failed returned OUT_WRITE_GONE */
	int64_t item_at;      /* when the item being handled was posted (now_us) */
	const char *move;     /* a seek or skip while PLAYING whose first frame is not written yet (out_move): its name */
	int64_t move_at;      /* when it was posted */
	bool move_fast;       /* spliced, rather than dropped */
	past_t past[HISTORY]; /* gapless switches since the last drop, oldest first */
	int npast;
	uint64_t dop_frames;  /* DoP frames written since the output's open or last drop or drain (D12) */
	bool dop_refused;     /* the output refused DoP since it last closed: DSD loads as PCM (R8) */

	uint64_t queue_seq; /* EV_QUEUEs sent */
	bool positions_on;
	uint64_t position_every; /* ms of track time between EV_POSITIONs */
	uint64_t next_position_ms;
	int64_t pause_deadline; /* when the output, open but idle (not PLAYING), is closed */
	bool released; /* PAUSED by CMD_RELEASE: no decoder, the place kept in pos and phase */
	bool unopened; /* released on a track whose source was gone at its open: pos is ms (afmt.rate 1000) */
	bool live;     /* the track last loaded is live (decoder_live): no place in it but where it has got to */
	bool pause_said; /* drop_at_heard pausing has sent EV_STATE PAUSED before its reload */

	/* Upsampling (see the top of engine_out.c). */
	int factor;       /* of out_req; kept while the output is closed */
	resampler_t *rs;  /* created at the first factor > 1, freed when factor returns to 1 */
	int32_t *rsbuf;   /* the resampler's output: CHUNK_FRAMES x factor stereo frames (allocated with rs) */
	long rscap;       /* allocated capacity of rsbuf in stereo frames */
	bool rs_live;     /* the resampler is feeding the open output */
	uint64_t skip;    /* output frames of the restart's lead-in still to discard */
	uint32_t phase;   /* output frames of frame `pos` already heard */
	int64_t wpos;     /* output frames of this track written (see engine_out.c) */

	/* The DSP (see the top of engine.c). */
	dsp_t *dsp;
	dsp_settings_t dsp_set; /* the latest settings, given to each track loaded */
	bool gain_read;         /* the loaded track's gain tags are in the DSP */
	uint32_t rng;           /* the dither's: 1 at engine_create, never reset */
	bool sent_bp;           /* bit_perfect, depth_bits, gain_db, factor and format.dop of the last EV_TRACK */
	uint8_t sent_depth;
	float sent_gain;
	uint8_t sent_factor;
	bool sent_dop;

	/* Speed (see the top of engine_speed.c). */
	uint16_t speed;   /* the loaded track's, x100: what the DSP was configured with */
	bool speed_noted; /* logged that the loaded track's rate is too low for it */
	bool seg_live;    /* the speed stage feeds the output, from src0 */
	uint64_t src0;    /* source frame this run of output began at */
	long unwritten;   /* output frames of the block being written still to go */
	int32_t *dspbuf;  /* the DSP's output at speed: dspcap stereo frames (allocated lazily at speed != 1) */
	long dspcap;      /* allocated capacity of dspbuf in stereo frames */

	int32_t buf[CHUNK_FRAMES * MAX_CHANNELS];
	int32_t stereo[CHUNK_FRAMES * 2];

	/* Crossfade (see the top of engine_xfade.c). */
	uint32_t xfade_ms;  /* CMD_SET_CROSSFADE's, clamped to XFADE_MAX_MS */
	bool xfade_tried;   /* the loaded track has had its look (no second open at its end); cleared by adopt_decoder */
	/* Frames before the loaded track's end where its look is due (0: none
	 * this pass): play_chunk reads no further. */
	uint64_t xfade_at;
	uint64_t xfade_in;  /* the next track's own fade, shorter than the look found left: looked at again there (0: none) */
	long xfade_in_for;  /* the track (index) xfade_in is for: another peeked since (a queue edit) forgets it */
	struct {
		decoder_t *dec; /* the fading lane (NULL: no fade) */
		dsp_t *dsp;
		audio_format_t afmt;
		long index; /* its track's (paths): DSP edits read its gain tags */
		uint64_t k, n; /* frames mixed so far, the fade's length */
		int32_t buf[CHUNK_FRAMES * MAX_CHANNELS], stereo[CHUNK_FRAMES * 2];
	} lane;
	dsp_t *dsp_spare; /* made at the first fade (NULL: none yet, or no memory: no fades), kept */

	/* Ambient (see the top of engine_ambient.c). */
	struct amb_state {
		engine_ambient_t set; /* what plays: kind AMB_OFF when nothing does (at_once, fade_ms unused) */
		bool going;           /* fading out, to off */
		bool switching;       /* fading out, to start next once quiet (a switch, see amb_apply) */
		engine_ambient_t next; /* while switching: the latest setting, waiting */
		bool rising;          /* fading in (while gain.left) */
		bool announce;        /* EV_AMBIENT on is still to be sent, once it is mixed */
		bool own;             /* the output was opened at ambient's own format since last opened for a track */
		uint32_t rate;        /* the output rate it is set up for (0: none yet) */
		uint32_t seed;        /* the next noise's */
		amb_noise_t noise;
		amb_gain_t gain;
		/* The music's gain (the lift): on while not at 1 or ramping; off, it
		 * is 1 and the music is left as it is. */
		amb_gain_t music;
		bool music_on;
		int music_db10;
		uint64_t idle_written; /* frames written while the music was not PLAYING since the last drop or cut */
		/* A card file: its decoder (at frame at), and during the blend at the
		 * loop's end a second one, at the loop's start (head). */
		decoder_t *dec, *head;
		audio_format_t afmt;
		uint64_t first; /* the loop's first frame in the file */
		uint64_t end;   /* the frame after its last (0: the file's end, its length not known) */
		long blend;     /* the blend's frames (0: the length is not known, no blend) */
		uint64_t at;    /* dec's next frame */
		uint64_t k;     /* the blend's frames made */
		uint64_t run;   /* frames read since the loop last started over */
		amb_conv_t conv;
		int32_t in[AMB_IN_FRAMES * 2], tail[AMB_IN_FRAMES * 2], raw[AMB_IN_FRAMES], out[AMB_OUT_FRAMES * 2];
		/* The record (a cut, see the top of engine_ambient.c): what was mixed
		 * at the output's rate, in rings of cap frames, the ambient part and
		 * the music part, each before its gain. Frames are counted from the record's
		 * start: [from, written) are in the output, [written, mixed) were
		 * mixed but not written, and [mixed, back) were pulled back, their
		 * ambient still in the ring, to be replayed. */
		int32_t *ring_amb, *ring_mus; /* NULL: ambient off (freed at its end), or no memory (no cuts) */
		long cap;
		uint32_t ring_rate;
		bool replaying; /* in a loop over the rings: an end of ambient leaves them until it is done */
		uint64_t from, written, mixed, back;
	} amb;
};

/* engine.c: a conversion, the idle output's close timer, a DoP track going
 * on as PCM, stopping on an error, and a track becoming the loaded one (see
 * there). */
uint64_t frames_to_ms(uint64_t frames, uint32_t rate);
int64_t now_us(void);
void keep_open(engine_t *e);
void dop_leave(engine_t *e);
void error_stop(engine_t *e);
void write_failed(engine_t *e);
void adopt_decoder(engine_t *e, decoder_t *d, const audio_format_t *f, bool gapless);
void remember_past(engine_t *e);

/* engine_events.c: the event queue and its side store (see there). */
engine_event_t make_event(engine_t *e, engine_event_type_t type);
void emit(engine_t *e, engine_event_t *ev);
bool take_held(engine_t *e, engine_event_t *ev);
void emit_error(engine_t *e, long index, const char *what, const char *detail);
void emit_state(engine_t *e);
void set_state(engine_t *e, engine_state_t s);
void flush_track_event(engine_t *e);
void track_negotiated(engine_t *e);

/* engine_out.c: the output and the resampler (see there). */
void set_point(engine_t *e, uint64_t units);
int64_t held_units(const engine_t *e);
void out_idle(engine_t *e, bool drain);
void out_drop(engine_t *e);
void out_cut(engine_t *e);
void out_move(engine_t *e, const char *what);
void out_play_on(engine_t *e);
void out_stop(engine_t *e, bool drain);
void out_close(engine_t *e);
long out_write(engine_t *e, const int32_t *p, long n);
void engine_pace(engine_t *e);
void engine_pace_end(engine_t *e);
long write_dop(engine_t *e, int32_t *p, long n);
out_open_t ensure_output(engine_t *e);
out_open_t ensure_output_for(engine_t *e, const out_format_t *need);
bool play_upsampled(engine_t *e, const int32_t *p, long got, long lead);

/* engine_speed.c: the point heard, and playing at a speed other than 1 (see
 * there). */
const past_t *locate_heard(engine_t *e, uint64_t *units);
uint64_t played_frames(engine_t *e);
bool play_speed(engine_t *e, const int32_t *p, long got);
bool flush_speed(engine_t *e);
uint16_t track_speed(const engine_t *e, const dsp_settings_t *s);

/* engine_xfade.c: the crossfade's lanes (see there). */
void xfade_maybe_start(engine_t *e);
bool xfade_mix_chunk(engine_t *e, int32_t *p, long n);
void xfade_end(engine_t *e);

/* engine_ambient.c: the ambient sound (see there). */
bool amb_active(const engine_t *e);
void amb_apply(engine_t *e, const engine_ambient_t *s);
bool amb_mix_out(engine_t *e, int32_t *p, long n);
/* Ambient on, or the music's gain not at 1: the music is processed. */
bool amb_shapes(const engine_t *e);
void amb_idle_chunk(engine_t *e);
void amb_idle_end(engine_t *e);
bool amb_cut(engine_t *e);
void amb_written(engine_t *e, long n);
void amb_forget(engine_t *e);
void amb_settle(engine_t *e);
void amb_stop(engine_t *e, const char *why);
void amb_free(engine_t *e);

#endif
