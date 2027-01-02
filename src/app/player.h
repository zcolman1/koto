/* The player glue: the queue, the engine, the saved state and books, keys
 * and the UI's actions. Everything runs on the UI thread.
 *
 * Start-up, in this order: player_load_state, player_start_engine,
 * player_attach, ui_create(..., player_ui_actions()), player_restore. Shutdown:
 * player_last_save, then the library and user.db close, then
 * player_shutdown. */
#ifndef R1_APP_PLAYER_H
#define R1_APP_PLAYER_H

#include <stdbool.h>
#include <stdint.h>

#include "src/app/standby.h"
#include "src/core/loop.h"
#include "src/device/keys.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/ui.h"

void player_load_state(const char *state_dir); /* reads the state (volume, the queue to restore) */
bool player_start_engine(loop_t *loop); /* output, engine, R1_DSP, the volume; false: cannot start */
/* After library/user.db open, before ui_create. lib NULL (no card): the saved queue is
 * neither restored nor overwritten; the saves write it back with the volume of now. */
void player_attach(library_t *lib, userdata_t *ud);
const ui_actions_t *player_ui_actions(void); /* what the UI calls to play and edit the queue; for ui_create */
void player_restore(void); /* after ui_create: the saved queue, paused */
void player_time_refresh(void); /* the status bar's time text, from the clock and the prefs */
/* A key press: the side buttons and the remote. While the USB DAC mode is on, the volume goes to
 * it (usbdac_volume_key) and play/pause, next and previous do nothing; while the Bluetooth DAC is
 * on, the volume goes to it (btdac_volume_key) and the others to the sender (btdac_control). */
void player_key(key_action_t a);
/* A volume button's repeat while it is held: a level of 1, whatever a press is set to (volstep.h). */
void player_key_held(key_action_t a);

/* For the buttons' other actions (keyact.c). */
/* Moves delta_ms within what plays: a book's across its chapters and files (book_skip), a track's from its start at the
 * least; past its end, the next track. Nothing with nothing loaded, for a station, or before a streamed track is heard. */
void player_skip_by(int delta_ms);
void player_skip_step(bool forward); /* player_skip_by the length chosen in Settings > Controls (book.forward_s, book.back_s) */
bool player_shuffle(void); /* the queue is shuffled */
int player_repeat(void);   /* the person's choice, a repeat_t */

/* For the device duties (duties.c). */
/* Before a suspend: drains what the engine has sent, posts CMD_RELEASE, then
 * drains its events (polling its fd) until the EV_STATE that answers it (the
 * first one not PLAYING after the post), and the rest of that drain. False when
 * none came within timeout_ms (or the command queue was full). */
bool player_release_wait(int timeout_ms);
/* A DAC mode's entry (usbdac.c, btdac.c): CMD_RELEASE, without waiting for its answer (the pump
 * retries the busy card). Playing pauses at the point heard; the output closes now. */
void player_release_for_dac(void);
/* The state file, the book's place and the settings now (save_state, prefs_flush), then the library's and
 * user.db's WAL checkpointed into their databases. */
void player_save_now(void);
/* Headphones out: CMD_PAUSE while playing or loading (it is queued behind the
 * play on its way, so playback stops once it starts). Not a transport. */
void player_pause(void);
/* Headphones back in (audio.resume_on_replug): Play, as the key does (a book's
 * resume point applies), when not playing or loading. Not a transport. Nothing
 * while a DAC mode is on. */
void player_resume(void);
/* radio.c's: a station's stream is ready, so the engine resumes it (Play as the key does, past the radio's gate). False,
 * with nothing sent, while it plays or a play or resume is on its way. */
bool player_resume_station(void);
void player_positions(bool fast); /* EV_POSITION every 500 ms (fast) or 5000 ms */
int player_volume(void); /* the DAC's, 0-100, as last set (Bluetooth's is bt.c's) */

/* The output the person hears: true while it is Bluetooth (the router's
 * target), the DAC otherwise. */
bool player_on_bt(void);
/* True when audio.require_output is on and neither wired headphones nor Bluetooth audio is connected.
 * When toast is true, tells the user why playback did not start. */
bool player_output_blocked(bool toast);
/* The person's level for that output, 0-100: the DAC's or bt.volume; while a DAC mode is on, its
 * level (usbdac_level, btdac_level). */
int player_user_level(void);
/* The sleep timer's fade, permille of the way back up (1000: none; 0: the
 * deepest), without saving anything or changing the person's level. On the
 * DAC it is attenuation over the level in force, down to PLAYER_FADE_DB below
 * it in 0.5 dB steps (volume_set_fade), so a fine fade is smooth; on Bluetooth
 * the device's level, the person's x permille / 1000. False when the DAC's
 * mixer refused it. Nothing while a DAC mode owns the level. */
#define PLAYER_FADE_DB 60
bool player_set_fade(int permille);
/* A DAC mode sets or restores the hardware level: DSD compensation applies only
 * to local playback, including when the mode returns to a paused DSD track. */
bool player_apply_dac_volume(int v);

/* For spotify.c. */
/* CMD_RELEASE of the source only: the track's stream closes, the place kept (paused); ambient plays on. */
void player_release_source(void);
/* The path of the track loaded, else the queue's (a restored or stopped one): NULL for none. */
const char *player_loaded_path(void);
/* The next track in play order (repeat applied; the same one under repeat one); NULL at the end of the
 * queue, with nothing loaded, or while the order is still a guess. */
const char *player_next_path(void);

/* For bt.c. */
/* PLAYING, or a play or resume on its way, or a station starting (standby's LOADING). */
bool player_playing_soon(void);
/* The output from now on: Bluetooth (addr, at the rate its PCM fixed) or the
 * DAC; the engine reopens at the point heard (CMD_REOPEN). Leaving Bluetooth
 * clears the device first. To the DAC while on it: nothing. */
void player_output(bool bt, const char *addr, uint32_t sink_rate);
/* A streamed track wanted and not heard yet (ui_play_start: the play buttons' ring). player.c sets LOADING when one is
 * asked for, and NONE at its first sound (EV_TRACK), at every EV_STATE PAUSED or STOPPED and at EV_QUEUE_END. The app
 * may set LOADING again after that for a wait of its own, with the engine paused; Play's press (toggle) or player_pause
 * then ends it (NONE). */
void player_set_start(ui_start_t s);
ui_start_t player_start(void);
/* fn is called with what standby needs to know of playback: at once (the state
 * now), then whenever it changes. LOADING while a play or restore request
 * awaits its track, or a resume its EV_STATE. transport: a UI action (play,
 * play/pause, a book, seek, next, prev, a jump in the queue) was just made;
 * the keys' transports are duties' own. NULL: none. */
void player_set_listener(void (*fn)(sb_play_t play, bool transport, void *ud), void *ud);

/* For sleep.c: the queue's play now (any queue). */
typedef struct {
	size_t pos, n;   /* the track loaded's position in play order (n when none), the queue's length */
	size_t track;    /* its index in the queue's list (SIZE_MAX when none) */
	int repeat;      /* a repeat_t, as last sent */
	uint64_t len_ms; /* its length, 0 when not known */
	uint64_t ms;     /* the place heard in it, as of the last event */
} player_play_t;
void player_queue_play(player_play_t *out);

/* For book.c, while a book is the queue. */
/* The place heard (the place to save): an index into the book's files and
 * the ms in that file. False when no book is the queue. */
bool player_place(size_t *file, uint64_t *ms);
/* The speed (x100) heard at that place: after a change, the one before it until what the output held has played. */
int player_heard_speed(void);
/* An audiobook that played to its end: the engine is stopped with nothing loaded and Play starts the book over, but
 * Now Playing still shows its last file, at its end: that place (moves go from there). False otherwise. */
bool player_book_end(size_t *file, uint64_t *ms);
/* The queue played out: player_place has gone back to its top, which is not a place heard. */
bool player_played_out(void);
/* Moves there: CMD_SEEK in the file loaded (or on its way), else CMD_JUMP
 * starting at ms and keeping the pause. False, with the "Busy"
 * toast, when the engine refused it. */
bool player_goto(size_t file, uint64_t ms);
/* The file's position in the play order (the queue's length when it is not in it): a show queue's can be reordered. */
size_t player_play_pos(size_t file);
void player_book_paths(const char *const **paths, size_t *n); /* the book's files, in play order */
/* The book queue's key (lib_book_t.key; "pod:<id>" of the episode playing for a show queue, which follows it from
 * file to file); "" when none. */
const char *player_book_key(void);
/* The episode the key is (a show queue's playing one): its id; 0 for a book, music or nothing. */
int64_t player_episode(void);
/* That episode's row, read now: false when there is none, or the row is no longer the playing file's (an id is used
 * again once its show is gone with its files kept): nothing is then saved to it or read from it. */
bool player_episode_row(ud_episode_t *out);
/* The row of abs_path, a file of the show queue playing (by its file), as read when the queue was made (its title,
 * show and length; its place may have moved since); false when the queue is not a show's or the file has no row. */
bool player_episode_queued(const char *abs_path, ud_episode_t *out);
/* A file deleted (abs_path, already gone): it leaves the queue if queued and not playing (as a Folders delete). */
void player_queue_drop(const char *abs_path);
/* The library's events: at a scan's end (or its covers'), the Folders deletes it could not forget meanwhile. */
void player_library_event(const lib_event_t *ev);
/* The DSP settings again (R1_DSP's, for the tests) with this speed: a book's,
 * or 100 for music. Logged as "dsp: ...". */
void player_send_speed(int x100);
/* For sleep.c (any queue) and book.c. */
/* The sleep timer fired: CMD_PAUSE (the place is saved as at any pause).
 * True when it was sent while playing or with a resume on its way (the
 * EV_STATE follows); false when nothing was playing or the engine refused
 * it. */
bool player_pause_for_sleep(void);
/* The next resume of the book rewinds max(ms, the pause rule's); 0 forgets it. */
void player_rewind_next(uint64_t ms);
bool player_playing(void); /* the engine state last heard is PLAYING */
const char *player_origin(void); /* the queue's origin text, "" for none */
void player_refresh(void); /* ui_now_playing again (the chapter, speed or timer changed) */

void player_last_save(void); /* the last drain and save; before the library and user.db close */
/* After player_last_save and the library/user.db close: engine and output
 * destroyed, the queue freed. */
void player_shutdown(void);

#endif
