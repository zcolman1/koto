/* The pure rules of the recap's music (recapsound.c uses them), apart from it so that the unit tests can link them.
 * Each call returns what to do, as RS_ bits; the glue carries them out. */
#ifndef R1_RECAPSND_H
#define R1_RECAPSND_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	bool active;    /* between begin and end */
	bool resume;    /* resume the music at end: it was playing at begin and nothing changed that since */
	bool stopped;   /* play/pause stopped the snippet */
	bool sounding;  /* a snippet asked for and not turned off since */
	bool pause_sent; /* begin paused the music and its PAUSED is not heard yet */
	bool dead;      /* music started some other way: silent for the rest of the stories */
	char path[512]; /* the current card's song (relative), "" none */
} recapsnd_t;

enum {
	RS_PAUSE_MUSIC = 1,  /* pause the music */
	RS_RESUME_MUSIC = 2, /* resume the music */
	RS_LEND = 4,         /* lend Ambient's voice to the recap */
	RS_RETURN = 8,       /* give the voice back to Ambient */
	RS_SEND = 16,        /* send the current path's snippet */
	RS_OFF = 32,         /* turn the snippet off with a fade */
	RS_OFF_NOW = 64      /* turn the snippet off at once */
};

/* Starts the stories' music. Not available (a DAC mode, no engine): inert, 0. Available: the voice is lent, and music
 * that is playing is paused (and resumed at end). */
unsigned recapsnd_begin(recapsnd_t *r, bool available, bool music_playing);
/* The card's song: sent, unless the snippet is stopped or dead, or that song is the one already sounding. */
unsigned recapsnd_play(recapsnd_t *r, const char *rel);
/* The card has no song: the snippet is turned off if it sounds. */
unsigned recapsnd_quiet(recapsnd_t *r);
/* Play/pause: a sounding snippet is stopped; a stopped one sends the current card's song again. */
unsigned recapsnd_toggle(recapsnd_t *r);
/* Each state change heard while active. Not playing: begin's pause is heard. Playing while that pause is on its way is
 * not a start; otherwise the music started some other way: the resume is forgotten, the snippet turned off at once and
 * every later play and toggle is 0. */
unsigned recapsnd_state(recapsnd_t *r, bool playing);
/* The headphones were pulled: off at once, the resume forgotten, and play/pause restarts the snippet. */
unsigned recapsnd_jack_out(recapsnd_t *r);
/* The stories close: the voice returns, the snippet is turned off if it sounds, the music resumes if it should. */
unsigned recapsnd_end(recapsnd_t *r);
/* Where a song's snippet is: a song under 45 s whole (0 and 0), else from a third of it for 30 s. */
void recapsnd_window(uint64_t duration_ms, uint32_t *start_ms, uint32_t *length_ms);
/* DSD files (.dsf, .dff, any case) are not played as snippets. */
bool recapsnd_skips(const char *path);

#endif
