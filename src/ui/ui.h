/* The user interface: Home and the list screens over the library, the mini
 * player and toasts. The app supplies the actions; the UI never touches the
 * engine. */
#ifndef R1_UI_UI_H
#define R1_UI_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/core/spproto.h"
#include "src/engine/dsp.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/palette.h"

/* The clock as the Date & time controls show it: local time, the zone as minutes east of UTC. */
typedef struct {
	int year, month, day, hour, minute, offset_min;
	bool h24, show;
	char zone[64]; /* the named zone ("Australia/Sydney"); "" = the fixed offset */
} ui_clock_t;

/* What Settings shows of the system (system_get fills it). */
typedef enum { UI_USB_ASK, UI_USB_STORAGE, UI_USB_CHARGE, UI_USB_DAC } ui_usb_mode_t; /* UI_USB_DAC: "dac" */
typedef enum { UI_LIGHTS_OFF, UI_LIGHTS_DIM, UI_LIGHTS_NORMAL } ui_lights_t; /* power.indicator_lights 0, 2, 1 */
typedef struct {
	ui_usb_mode_t usb;
	bool usb_storage;         /* the card is the computer's (Mass storage is up): the Control Panel's USB ejects */
	bool usb_connectable;     /* a cable in, the card online, no USB DAC: the Control Panel's USB shares the card */
	int screen_timeout_s;     /* display.timeout: 0 never */
	bool adb;                 /* switched on (off by default) */
	ui_lights_t lights;       /* power.indicator_lights: Normal by default */
	int charge_limit;         /* power.charge_limit: the % charging stops at, 0 off (the default) */
	int charge_limit_last;    /* power.charge_limit_last: the limit before it went off, 80 by default */
	bool standby_on;          /* power.standby: on by default */
	int standby_after_s;      /* power.standby_after: 60 by default */
	bool suspend_available;   /* the device can suspend (power_suspend_available) */
	bool keys_screen_off;     /* power.keys_screen_off: on by default */
	bool pause_on_unplug;     /* audio.pause_on_unplug: pause when the headphones come out, on by default */
	bool resume_on_replug;    /* audio.resume_on_replug: play again when the headphones go back in, on by default */
	int panel_rgb[3];
	bool panel_rgb_available;
	bool panel_cal;           /* display.panel_cal: the panel's colour calibration, on by default */
	bool panel_cal_available; /* the panel takes it (an LG35583; never the host) */
	bool update_ready;        /* the card is online and r1.upt (any case) is at its root */
	char update_name[64];     /* its name as on the card */
	uint64_t update_size;     /* bytes */
	int64_t update_mtime;     /* seconds, UTC */
	const char *version, *built;
} ui_system_t;

/* A book's chapter (book_chapter_get): its title, length, start in the whole
 * book and start in its file (a seek within it is file_ms + the offset). */
typedef struct {
	char title[128];
	uint64_t dur_ms;
	uint64_t book_ms;
	uint64_t file_ms;
} ui_chapter_t;

/* A bookmark (book_bookmark_get): the title of the chapter it is in ("" when that has none; the UI makes
 * "Ch. N · title"), its offset into that chapter, when it was added (wall-clock seconds) and the chapter's index. */
typedef enum { UI_BOOKMARK_SAVED, UI_BOOKMARK_NEAR, UI_BOOKMARK_FAILED } ui_bookmark_result_t;
typedef struct {
	char title[192];
	uint64_t chapter_ms;
	int64_t added;
	size_t chapter;
} ui_bookmark_t;

/* The sleep timer (sleep_state): kind a sleep_kind_t (0 off, 1 minutes, 2 end
 * of chapter, 3 end of queue); end_kind the kind sleep_choose(-1) would set now (2 for a book
 * with its chapters, else 3); left_ms what is left (minutes: of the timer; end of chapter:
 * of the chapter, at the place last heard; end of queue: of the queue's last track while it
 * plays, else 0); chapter the one it ends with. */
typedef struct {
	int kind;
	int end_kind;
	uint64_t left_ms;
	size_t chapter;
} ui_sleep_t;

/* The Sound page's settings (sound_get / sound_set). */
typedef struct {
	int replaygain;   /* 0 off, 1 by track, 2 by album (rg_mode_t's values) */
	int preamp_tdb;   /* -120..120, tenths of a dB */
	int balance_db;   /* -20..20, negative left */
	bool high_gain;
	int max_volume;   /* 1..100 */
	int crossfade_s;  /* 0 off, 1..12 */
	bool require_output; /* audio.require_output: block playback with no headphones or Bluetooth */
	bool dsp_override; /* R1_DSP is set: the engine keeps its settings */
} ui_sound_t;

/* The equalizer's settings (step 6b-iii): the list, the state and the editor's actions. */
#define UI_EQ_MAX 50
#define UI_EQ_NAME_MAX 40
typedef struct {
	int id;
	char name[UI_EQ_NAME_MAX + 1];
	bool graphic;
} ui_eq_item_t;
typedef struct {
	bool on;
	int active; /* -1: none, name "" */
	char name[UI_EQ_NAME_MAX + 1];
	bool auto_preamp; /* while an EQ is on, the preamp heard is lowered to its cut, the Preamp value kept (eq.auto_preamp, on by default) */
} ui_eq_state_t;

/* Bluetooth (step 5c): a device as the page lists it (bt_devices: connected first, then paired,
 * then the others, audio devices first). rssi in dBm, 0 when not seen by a scan; battery in percent,
 * -1 when unknown. AirPods and Beats also give each earbud and the case (-1 unknown) and whether
 * each charges. */
typedef struct {
	char addr[18], name[64]; /* name "" when the device has none */
	bool paired, connected;
	bool sender; /* a phone or computer (Bluetooth DAC's): not on the Bluetooth page, on the Bluetooth DAC page */
	int rssi, battery;
	int bat_left, bat_right, bat_case;
	bool chg_left, chg_right, chg_case;
	/* The device connected for audio: the codecs it offers now (0 until known); and for any device, the codec chosen
	 * for it on its page (bt.codec.<addr>), "" for Automatic (bluez's own choice). */
	char codecs[6][8];
	int ncodecs;
	char codec_pref[8];
} ui_bt_device_t;
/* bt_state: on is bt.on (starting: on, the stack not up yet, or not again after a wake); while a device is connected for
 * audio, audio is true with its address, name and codec ("SBC", "AAC"). pending: the device a
 * pair or connect is in flight for (the person's, or a try of bt.last), "" none. */
typedef struct {
	bool on, starting;
	char addr[18], name[64], codec[8];
	bool audio;
	char pending[18];
} ui_bt_state_t;

/* Wi-Fi (step 5f). The connection (wifistack's wifi_conn_t), a network's security and a join's end
 * (wifistack's wifi_join_t) as the screens read them; wifi.c asserts they match. */
enum { UI_WIFI_CONN_IDLE, UI_WIFI_CONN_CONNECTING, UI_WIFI_CONN_ADDRESSING, UI_WIFI_CONN_CONNECTED };
enum { UI_WIFI_SEC_OPEN, UI_WIFI_SEC_SECURED, UI_WIFI_SEC_UNSUPPORTED };
enum { UI_WIFI_JOIN_OK, UI_WIFI_JOIN_WRONG_KEY, UI_WIFI_JOIN_TIMEOUT, UI_WIFI_JOIN_CANCELLED, UI_WIFI_JOIN_FAILED };
/* An SSID's raw bytes as shown (utf8_sanitize: each stray byte becomes 3-byte U+FFFD), with the NUL. */
#define UI_SSID_SHOWN_MAX (3 * 32 + 1)
/* A network as the page lists it (wifi_networks: one per SSID, strongest first, the
 * connected one left out, at most 20). arcs 1-3 from the level (>= -60 dBm three, >= -72 two, else
 * one); security UI_WIFI_SEC_*: open, secured (WPA/WPA2 personal), unsupported (EAP, SAE only, WEP, OWE); saved:
 * wpa_supplicant has it (tapping it joins at once). */
typedef struct {
	char ssid[33];
	int arcs;
	int security;
	bool saved;
} ui_wifi_net_t;
/* wifi_state: on is wifi.on (starting: on, the radio not up yet); conn is UI_WIFI_CONN_* (wifistack's
 * wifi_conn_t), idle while off; ssid the network conn is about
 * ("" while idle), ip its address while connected (else ""), arcs its signal (1-3; 0 unknown). */
typedef struct {
	bool on, starting;
	int conn;
	char ssid[33];
	char ip[16];
	int arcs;
} ui_wifi_state_t;

/* Last.fm (lastfm_state). signed_in: a session is kept (stale: Last.fm no longer takes it, sign in again); waiting: the
 * plays saved, not yet sent; rejected: the plays Last.fm would not take; last_sent: when a send last worked (0 none);
 * problem: the last send's failure, "" when it worked; signin_msg: the last sign-in's failure. available: Last.fm is
 * started (it needs user.db, so the card); false, the actions below do nothing. auto_send: plays go by themselves on
 * Wi-Fi (lastfm.auto); off, only Send now sends. */
typedef struct {
	bool available, signed_in, stale, sending, signing_in, auto_send;
	char user[64];
	size_t waiting;
	int rejected;
	int too_old, future, metadata, queue_full; /* older totals may have no breakdown */
	int64_t last_sent;
	char problem[128];
	char signin_msg[128];
} ui_lastfm_t;

/* koto's own updates (update_state; update.h). */
typedef enum {
	UI_UPDATE_NONE,        /* none known: up to date, or never looked */
	UI_UPDATE_CHECKING,    /* the person asked, the answer is on its way */
	UI_UPDATE_FOUND,       /* version can be downloaded (have: what an earlier download left) */
	UI_UPDATE_DOWNLOADING,
	UI_UPDATE_READY,       /* on the card, to be installed */
} ui_update_phase_t;
typedef struct {
	bool available;    /* there is a card to keep it on */
	bool auto_check;   /* update.auto: looks by itself, on by default */
	ui_update_phase_t phase;
	char version[24];  /* the update's; "" none */
	uint64_t size, have; /* bytes */
} ui_update_t;

/* The USB DAC mode (step 5d), as dac_state reports it. on: the mode is up (starting: on its way).
 * host: the UDC reads configured, or the node has a host. playing: a stream plays (or is refused: see refused) at rate;
 * refused with rate 0 is a format the DAC cannot play (DSD, not 32-bit). error: "Couldn't start
 * USB DAC" after a failed start, until the next. volume, limit and charge are the prefs
 * dac.volume, dac.volume_limit and dac.charge. */
typedef enum { UI_DAC_INDEPENDENT, UI_DAC_HOST } ui_dac_volume_mode_t;
typedef struct {
	bool on, starting, host, playing, refused, bt_connected;
	uint32_t rate;                 /* the stream's, 0 none */
	char error[128];               /* "" none */
	ui_dac_volume_mode_t mode;
	int volume, limit;
	bool charge;
} ui_dac_state_t;

/* The Bluetooth DAC mode (step 5e), as btdac_state reports it. on: the receiver is up (starting: on its
 * way). connected: a sender is connected for audio (or in the 5 s after its PCM went: a codec change);
 * sender, codec and rate are its, title, artist and sender_playing its player's (has_player: it has one).
 * playing: the pump streams. mode: the saved Independent / One volume choice. level: the hardware
 * level now (the number the page shows); limit: btdac.volume_limit. paired: up to three paired senders'
 * names, for Waiting. error: "Couldn't start Bluetooth DAC" after a failed start (until the next), or
 * "Format not supported" while the pump refuses the stream; "" none. */
typedef struct {
	bool on, starting;
	bool connected;
	bool playing;
	bool sender_playing, has_player;
	char sender[64], codec[8];
	uint32_t rate;
	char title[128], artist[128];
	ui_dac_volume_mode_t mode;
	bool independent; /* mode == UI_DAC_INDEPENDENT */
	int level, limit;
	bool ldac; /* btdac.ldac: the receiver offers LDAC as well as AAC and SBC */
	char paired[3][64];
	int npaired;
	char error[128];
} ui_btdac_state_t;

/* LocalSend (receiving files from a phone or computer). ui_ls_state_t: what the LocalSend page and Home's line show.
 * The phase says which card the page draws; the other fields are read only in the phases named. session is true
 * while an offer is open or a transfer runs (Home's line "Receiving <i> of <n>"). */
typedef enum { UI_LS_NO_CARD, UI_LS_WIFI_STARTING, UI_LS_NO_NETWORK, UI_LS_FAILED,
	UI_LS_STARTING, /* the helper should run and has not answered HELLO yet */
	UI_LS_WAITING, UI_LS_OFFER, UI_LS_RECEIVING, UI_LS_FINISHED } ui_ls_phase_t;
typedef struct {
	ui_ls_phase_t phase;
	char alias[64];            /* OFFER, RECEIVING, FINISHED: the sender */
	char ssid[33], ip[16];     /* WAITING */
	char error[128];           /* FAILED: the reason */
	int files_done, files_total;
	uint64_t bytes_done, bytes_total;
	uint32_t rate_kbs;         /* RECEIVING: over the last 2 s */
	char name[128];            /* RECEIVING: the current file */
	char result[96];           /* FINISHED: "Received 12 files", ... (ls_result_text) */
	char folder[256];          /* FINISHED: the label ("LocalSend", "Music › New", "SD card") */
	bool session;              /* an offer is open or a session runs (the Home line) */
} ui_ls_state_t;
/* What becomes of an offered file whose name exists in the folder: saved beside it as "name (1).ext", written over it
 * once complete, or not sent at all (the sheet's "If a file exists" row; pref localsend.existing). */
typedef enum { UI_LS_KEEP, UI_LS_REPLACE, UI_LS_SKIP } ui_ls_existing_t;
/* An offer for the accept sheet: the title, the body text (ls_offer_body's), whether it fits the card (false: the
 * only row is OK), the default folder, absolute, and the remembered "If a file exists" choice. */
typedef struct {
	char title[96];            /* "<Alias> wants to send" */
	char body[640];            /* ls_offer_body's text */
	bool fits;                 /* false: the only row is OK */
	char folder_abs[512];      /* the default folder, absolute */
	ui_ls_existing_t existing; /* the default "If a file exists" choice */
} ui_ls_offer_t;
/* Night mode (step 6c). on: the effective state; scheduled_now: the schedule decides now (no manual override
 * held); from_min / to_min: minutes after midnight. */
typedef struct {
	bool on, schedule, scheduled_now, clock_set;
	int warmth, from_min, to_min;
} ui_night_t;
#define UI_NIGHT_WARMTH_DEFAULT 50

/* Spotify (step 5g) and TIDAL (sp_service_t, spproto.h). ui_sp_state_t: the account as the Spotify screens show it (Wi-Fi off and no network
 * first, then the helper's: stopped, connecting, signed out, signed in as user, without Premium as user, offline); liked is the Liked Songs
 * count once that list is loaded, -1 before; quality 320, 160 or 96 (TIDAL: 1411, lossless, 320 or 96). A list item: id
 * (a 22-character base62; TIDAL: a number or a UUID),
 * title (a playlist's name), sub (its "<n> songs · <owner>", an album's or track's artist), album, cover (a
 * 16-character key; "" none), duration_ms, playable (an unplayable song is dimmed). */
typedef enum {
	UI_SP_WIFI_OFF,
	UI_SP_NO_NETWORK,
	UI_SP_SIGNED_OUT,
	UI_SP_CONNECTING,
	UI_SP_SIGNED_IN,
	UI_SP_STOPPED,
	UI_SP_OFFLINE, /* Wi-Fi is up but the helper cannot reach Spotify: a request (the page's retry) reconnects */
	UI_SP_NOT_PREMIUM, /* signed in, but Spotify plays only Premium accounts; TIDAL never has it */
} ui_sp_account_t;
/* Signed out because Spotify refused the login: for want of Premium, or for another reason. */
typedef enum { UI_SP_LOGIN_OK, UI_SP_LOGIN_REFUSED, UI_SP_LOGIN_NEEDS_PREMIUM } ui_sp_login_t;
typedef struct {
	ui_sp_account_t state;
	char user[64];
	char cached_user[64]; /* Last known name for Online, independent of connection state. */
	int liked; /* how many liked songs; -1 unknown */
	bool liked_in; /* the list Liked Songs is held */
	int quality;
	char code[16], url[48]; /* TIDAL, signed out: the code to enter on the phone and where; "" none yet */
	ui_sp_login_t login;    /* signed out: whether the last login was refused */
	bool saved;             /* a login is saved locally, even when Wi-Fi is off */
	bool code_failed;       /* no code could be had, or the last ran out: sp_signin(true) asks again */
} ui_sp_state_t;
typedef struct {
	char id[48]; /* the longest: "playlist:" and a UUID */
	char title[128], sub[160], album[128], album_id[23], artist_id[23];
	char cover[17];
	uint64_t duration_ms;
	bool playable;
	bool editable; /* a playlist the account can add songs to and take them out of (its own, a collaborative one) */
} ui_sp_item_t;
typedef enum { UI_SP_LOADING, UI_SP_READY, UI_SP_FAILED } ui_sp_list_t;
/* Why a list failed: Wi-Fi is off, no connection (Wi-Fi's, or the service cannot be reached), or anything else. */
typedef enum { UI_SP_FAIL_OTHER, UI_SP_FAIL_NETWORK, UI_SP_FAIL_WIFI_OFF } ui_sp_fail_t;
/* A song's place in Liked Songs (sp_liked): NONE when it cannot be said or changed (not Spotify's, or the liked songs
 * not in yet). */
typedef enum { UI_SP_LIKE_NONE, UI_SP_LIKE_NO, UI_SP_LIKE_YES } ui_sp_like_t;

/* Internet radio (Part 5b). ui_station_t: a saved station or a search result: its uuid, name, the row's line
 * ("Netherlands · MP3 128 kbps", the parts known), its logo's thumbnail key ("" none: the radio icon) and whether it is
 * saved. ui_radio_t: available (user.db, so the card; false, the actions do nothing); the station last started
 * (uuid, station: its name, logo) and how it plays (play; title: the song the stream names, "" none; badge: "MP3 128
 * kbps"); the last search's state, and its message when it failed (the podcasts' texts for no connection and a
 * failed search). */
typedef struct {
	char uuid[40], name[128], line[96], logo[17];
	bool saved;
} ui_station_t;
enum { UI_RADIO_IDLE, UI_RADIO_CONNECTING, UI_RADIO_PLAYING, UI_RADIO_RECONNECTING };
enum { UI_RADIO_SEARCH_NONE, UI_RADIO_SEARCH_SEARCHING, UI_RADIO_SEARCH_DONE, UI_RADIO_SEARCH_FAILED };
typedef struct {
	bool available;
	int play; /* UI_RADIO_* */
	char uuid[40], title[256], station[128], badge[32], logo[17];
	char line[128]; /* the station's country and the badge, "Netherlands · MP3 128 kbps" (Info) */
	int search; /* UI_RADIO_SEARCH_* */
	char search_msg[128];
} ui_radio_t;

/* Ambient sounds (noise or a card loop, alone or under anything that plays). on: it plays (or is fading in);
 * available: false in a DAC mode (the page's rows and the tile are dimmed); current: the sound chosen, 0-2 the noises,
 * 3 + k the card's file k as amb_refresh last read them, -1 a file not in that list; name: its display name, for a file
 * not in the list too, "" for a file that is gone. independent: the Volume choice (false: Synchronised, where level_db
 * applies, -40 to +12 dB next to the music; true: Independent, where step does, 0-100 on the volume's scale). */
typedef struct {
	bool on;
	bool available;
	int level_db;
	bool independent;
	int step;
	int current;
	char name[96];
} ui_amb_state_t;

typedef struct {
	/* shuffle: -1 keep (a tap on a track), 0 off (Play), 1 on. label: saved as the queue's source.
	 * origin: opaque text saved with the label (the page the queue came from); NULL or "" for none. */
	void (*play)(const char *const *paths, size_t n, size_t start, int shuffle, const char *label,
				 const char *origin);
	void (*listen_flush)(void); /* settle the current stretch before resetting its dates */
	void (*playpause)(void);
	/* key: a book's key (lib_book_t.key). Plays the book from its saved place;
	 * the queue is then that book until something else plays. */
	void (*play_book)(const char *key);
	/* A downloaded podcast episode (ud_episode_t.id) plays in a show queue: it, then its show's later downloaded,
	 * unplayed episodes, oldest first (the queue's origin "show <id> "). The key (ui_playing_book) is "pod:<id>"
	 * of the episode playing, following it. It starts from its place (episodes.pos_ms, the book's rewind; a
	 * played one from its start), at its show's speed (shows.speed, 0 the book default); each episode is one
	 * chapter. At an episode's end it is marked played and the next plays (from its place, if it has one); the
	 * last one's end stops playback. Not downloaded or not found: a toast. */
	void (*play_episode)(int64_t id);
	/* An episode's Mark as played (played: played_at now) or as unplayed; its place goes back to 0 either way.
	 * The episode loaded is first paused at its start, and no later save writes a place over the mark (as
	 * book_mark). ui_book_saved follows. */
	void (*episode_mark)(int64_t id, bool played);
	/* An episode's Play next (next) / Add to queue: a downloaded episode of any show into the show queue playing
	 * (the queue then mixes shows; each plays at its own show's speed). One queued already is moved there
	 * instead; the playing one stays ("Already playing"). No show queue playing: refused, toasted. */
	void (*episode_queue)(int64_t id, bool next);
	/* A book's hold sheet. finished: Mark as finished (finished, played_at now; the saved file and
	 * position kept); false: Start again (its first file at 0, not finished, played_at now). The book
	 * loaded (the queue is this book) is first paused at the start of its first file, and no later
	 * save writes its old place back. ui_book_saved follows. */
	void (*book_mark)(const char *key, bool finished);

	/* Now Playing. In a book queue next and prev move by chapter (as
	 * book_chapter), in a show queue by episode as music's (the one left keeps
	 * its place), and set_shuffle and cycle_repeat are ignored (a book or a
	 * show queue stays unshuffled). */
	void (*seek)(uint64_t ms);
	void (*next)(void);
	void (*prev)(void);
	void (*back)(void); /* as prev, but never restarts the track: a swipe right */
	void (*set_shuffle)(bool on);
	void (*cycle_repeat)(void);           /* off -> all -> one -> off */
	void (*positions)(bool fast);         /* 500 ms while Now Playing is open, else 5000 ms */

	/* A book queue (nothing for music). The moves work playing, paused or
	 * released, and a paused book stays paused. book_skip: delta_ms
	 * across chapters and files, clamped to the book (past its end: the end,
	 * which finishes it). book_chapter: -1 the chapter's start (within its
	 * first 3 s the previous one's), +1 the next one's (none on the last).
	 * book_set_speed: x100 50-300 in steps of 5 (clamped), merged so the
	 * engine hears at most one a 150 ms; save also writes book.speed (an
	 * episode's: its show's, shows.speed). book_speed: the speed as last set
	 * (book.speed, or the episode's show's, when the book was queued). The sleep timer is any queue's: sleep_choose: 0 off, 15, 30,
	 * 45 or 60 minutes, -1 the end of what is queued (the chapter playing for
	 * a book, the queue for music). */
	void (*book_skip)(int delta_ms);
	void (*book_chapter)(int dir);
	void (*book_goto_chapter)(size_t i);
	size_t (*book_chapter_count)(void);
	bool (*book_chapter_get)(size_t i, ui_chapter_t *out); /* false out of range */
	void (*book_set_speed)(int x100, bool save);
	int (*book_speed)(void);
	/* A book's or episode's bookmarks, in book order (nothing for music). book_bookmark_add saves the place now:
	 * UI_BOOKMARK_NEAR when one is within 2 s of it in the same file (nothing saved), UI_BOOKMARK_FAILED when it
	 * cannot be saved; *chapter_ms is then the place's offset into its chapter (SAVED only). book_bookmark_get
	 * is false out of range. book_bookmark_goto moves there (a paused book stays paused); book_bookmark_delete
	 * is false when the row could not be deleted. */
	ui_bookmark_result_t (*book_bookmark_add)(uint64_t *chapter_ms);
	size_t (*book_bookmark_count)(void);
	bool (*book_bookmark_get)(size_t i, ui_bookmark_t *out);
	void (*book_bookmark_goto)(size_t i);
	bool (*book_bookmark_delete)(size_t i);
	void (*sleep_choose)(int choice);
	void (*sleep_state)(ui_sleep_t *out);

	/* The Queue, in play order. An edit shows at once in queue_count and
	 * queue_path; ui_queue_changed follows when the engine has answered.
	 * Just after a shuffled play the order is the engine's to choose: until
	 * ui_queue_changed brings it, jump, move and remove are refused (Busy). */
	size_t (*queue_count)(void);
	const char *(*queue_path)(size_t pos);/* play order; NULL out of range */
	size_t (*queue_current)(void);        /* the playing track's position; queue_count() if none */
	bool (*queue_jump)(size_t pos);       /* false: not sent ("Busy" already shown);
	                                       * the playing position: true, nothing sent */
	/* Also false, with nothing shown, out of range, for a book queue (a show
	 * queue's are allowed) and for removing the playing track's position. */
	bool (*queue_move)(size_t from, size_t to);
	bool (*queue_remove)(size_t pos);
	bool (*queue_clear)(void); /* all but the playing track; ui_queue_changed is called before it returns */
	/* Play next (next=true: behind the tracks it lined up before) or Add to queue (the end): paths (absolute, borrowed for the call), n >= 1; title for
	 * the toast, which has an Undo (the track's, or what n > 1 are: an album's name). Nothing loaded: they become the queue and play. Returns false when refused (toasted;
	 * a book's or a show queue's: "Not while a book plays", "Not while a podcast plays"). */
	bool (*queue_add)(const char *const *paths, size_t n, bool next, const char *title);
	/* Folders' Delete: count first (async), then delete (async). Results come to ui_fileop_counted / ui_fileop_done. */
	void (*fileop_count)(const char *abs_path);
	bool (*fileop_delete)(const char *abs_path);    /* false: refused (playing inside it; toasted) */
	/* Files' Rename and Move: old_abs renamed to new_abs, and the paths follow (library, user.db, playlists, the
	 * queue). False when refused (a path not under the card or under .koto, the track playing at or under old_abs,
	 * a library scan running) or when the rename failed: toasted. */
	bool (*file_move)(const char *old_abs, const char *new_abs);
	/* Files' Copy: src_abs (a file or a folder) into the folder dst_dir_abs, on the worker after any job before it.
	 * False when refused (toasted). Progress and the end come to ui_fileop_copy_progress / ui_fileop_copied. */
	bool (*file_copy)(const char *src_abs, const char *dst_dir_abs);
	void (*file_copy_cancel)(const char *src_abs); /* the copy of src_abs, running or queued (as file_copy took it) */

	/* The clock (Setup, the Date & time page). get_clock: now, local, and the prefs.
	 * set_clock writes clock.offset_min, clock.24h and clock.show, sets the time (unless c has the clock's own
	 * minute: its seconds stay, and once the network has set it another zone moves the time shown, not the clock)
	 * and refreshes the bar; on failure none of that happens. setup_done marks
	 * setup.done (Setup's last button: never another page's). */
	void (*get_clock)(ui_clock_t *out);
	bool (*set_clock)(const ui_clock_t *c); /* false: refused, nothing changed (a toast shows) */
	void (*setup_done)(void);
	void (*setup_loading)(bool loading); /* from the loading page opening until Home takes over */

	/* Settings. set_adb and update_from_sd may be NULL: the ADB switch and the Update row
	 * are then disabled. */
	void (*get_system)(ui_system_t *out);
	void (*set_usb_mode)(ui_usb_mode_t m);  /* saves usb.on_connect */
	void (*set_screen_timeout)(int seconds); /* saves display.timeout and applies it now */
	void (*set_indicator_lights)(ui_lights_t lights); /* saves power.indicator_lights and applies it now */
	void (*set_charge_limit)(int pct);       /* saves power.charge_limit (0 off) and applies it now */
	void (*set_standby)(bool on, int after_s); /* saves power.standby and power.standby_after and applies them */
	void (*set_keys_screen_off)(bool on);    /* saves power.keys_screen_off and applies it */
	/* a keybind.h slot and kb_action_t: saves the slot's pref and applies it. what, name: the thing the action is on
	 * (keybind_what_pref), NULL for none. */
	void (*set_button)(int slot, int action, const char *what, const char *name);
	void (*set_pause_on_unplug)(bool on);    /* saves audio.pause_on_unplug and applies it */
	void (*set_resume_on_replug)(bool on);   /* saves audio.resume_on_replug and applies it */
	void (*set_panel_rgb)(const int rgb[3], bool save);
	void (*set_panel_cal)(bool on);          /* saves display.panel_cal and applies it now */
	bool (*set_adb)(bool on);               /* on after the confirm sheet; false: not changed (a toast shows) */
	void (*update_from_sd)(void);           /* after the confirm sheet */
	void (*boot_stock)(void);               /* after the confirm sheet */
	/* koto's own updates (update.h). ui_update_changed tells the UI to read the state again. */
	void (*update_state)(ui_update_t *out);
	void (*update_check)(void);
	void (*update_set_auto)(bool on);       /* saves update.auto */
	void (*update_download)(void);          /* after the sheet that says how large it is */
	void (*update_cancel)(void);            /* the download; what came of it stays */
	void (*update_install)(void);           /* after the confirm sheet: checks it, then restarts into recovery */
	/* The Sound page (step 6b-ii). sound_set clamps, saves (1 s later) and applies what changed. */
	void (*sound_get)(ui_sound_t *out);
	void (*sound_set)(const ui_sound_t *in);
	/* The equalizer (step 6b-iii); NULL until the app fills them, and callers tolerate that. */
	size_t (*eq_list)(ui_eq_item_t *out, size_t cap);         /* newest first */
	void (*eq_state)(ui_eq_state_t *out);
	bool (*eq_get)(int id, dsp_eq_settings_t *out);           /* its ten bands; out->enabled true */
	int (*eq_create)(bool graphic);                           /* the new id, made active and on; -1 (toasted) */
	void (*eq_edit)(int id, const dsp_eq_settings_t *eq);     /* sent at once if active, saved 1 s later */
	bool (*eq_rename)(int id, const char *name);              /* false: empty or taken (the caller toasts) */
	int (*eq_duplicate)(int id);                              /* the copy's id, active if id is heard; -1 (toasted) */
	void (*eq_delete)(int id);                                /* the active one: the EQ off, none active */
	int (*eq_import)(const char *path, char *why, size_t n);  /* id (active, on) or -1 with the reason in why */
	void (*eq_set)(bool on, int active);                      /* active -1 keeps the current one */
	void (*eq_auto_preamp)(bool on);                          /* sent at once: its cut while an EQ is on, else the Preamp value */
	void (*night_get)(ui_night_t *out);
	void (*night_set_on)(bool on);                            /* the manual switch: held until the next schedule edge */
	void (*night_set_warmth)(int warmth, bool save);          /* 1-100; applied at once, saved when save */
	void (*night_set_schedule)(bool on, int from_min, int to_min); /* saved; re-evaluated now */
	/* The Library group. rescan starts a scan: false when none can start (no card, or one runs).
	 * set_strip_articles: false while a scan runs, nothing changed; else saves
	 * library.strip_articles, makes it the articles rule (lib_set_strip_articles) and starts a
	 * scan, which re-keys the library first. set_music_dir / set_books_dir save
	 * library.music_dir / library.books_dir (relative to the SD card root), update the scanner's
	 * folder rules, and start a rescan when rescan is true; false while a scan runs. */
	bool (*rescan)(void);
	bool (*set_strip_articles)(bool on);
	bool (*set_music_dir)(const char *rel, bool rescan);
	bool (*set_books_dir)(const char *rel, bool rescan);

	/* The Control Panel (phase 4). set_volume: 0-100 as the side keys set it (the bar, the
	 * delayed save), clamped, without the pop-up. get_brightness / set_brightness: the backlight
	 * level 5-100; save also writes display.brightness. power_sheet: as the power key opens it. */
	void (*set_volume)(int step);
	/* volume_nudge: by delta as the side keys move it, without the pop-up; in the USB DAC's One
	 * volume, one Volume Up or Down to the host (the panel's - / + steps). */
	void (*volume_nudge)(int delta);
	int (*get_brightness)(void);
	void (*set_brightness)(int level, bool save);
	void (*power_sheet)(void);

	/* Retry on the card page's "Card can't be read"; usb_stop and usb_connect, the Control
	 * Panel's Eject and Connect (usb_storage, usb_connectable). */
	void (*card_retry)(void);
	void (*usb_stop)(void);
	void (*usb_connect)(void);

	/* Bluetooth (step 5c). bt_set_on saves bt.on; a failed start turns it back off with a toast,
	 * and while the Bluetooth DAC runs it is refused with one (step 5e).
	 * bt_scan: discovery while "Pair new device" shows. bt_pair pairs, trusts and connects;
	 * bt_connect connects (one audio device at a time: the old one lets go); a failure of either
	 * is a toast. bt_disconnect is never followed by a reconnect; bt_forget unpairs (and clears
	 * bt.last if it was that device). ui_bt_changed tells the UI to read bt_devices and bt_state
	 * again. */
	void (*bt_set_on)(bool on);
	void (*bt_scan)(bool on);
	void (*bt_pair)(const char *addr);
	void (*bt_connect)(const char *addr);
	void (*bt_disconnect)(const char *addr);
	void (*bt_forget)(const char *addr);
	bool (*bt_rename)(const char *addr, const char *name); /* the name shown from then on; "" the device's own. False:
															 * not sent (Bluetooth down, not UTF-8) */
	/* Saves the device's codec ("" Automatic) and, while it is connected for audio, switches to it (the audio stops
	 * about a second); each later connect switches to it again. */
	void (*bt_set_codec)(const char *addr, const char *codec);
	size_t (*bt_devices)(ui_bt_device_t *out, size_t cap);
	void (*bt_state)(ui_bt_state_t *out);

	/* Wi-Fi (step 5f). wifi_set_on saves wifi.on; a failed start turns it back off with the toast
	 * "Wi-Fi didn't start". wifi_scan: the Wi-Fi page shows (on) or not: a scan now and every 15 s
	 * while it shows, Wi-Fi is up and the screen is on. wifi_join: pass NULL for a saved or an open
	 * network; the result comes to ui_wifi_join_result (a wrong password is never saved).
	 * wifi_join_cancel ends a join that waits (CANCELLED); wifi_forget removes a saved network.
	 * clock_auto / set_clock_auto: clock.auto (default 1), the network sets the clock on each
	 * connect when the last such set is 12 h old or none was made this run. ui_wifi_changed tells
	 * the UI to read wifi_networks and wifi_state again. */
	void (*wifi_set_on)(bool on);
	void (*wifi_scan)(bool on);
	size_t (*wifi_networks)(ui_wifi_net_t *out, size_t cap);
	void (*wifi_state)(ui_wifi_state_t *out);
	void (*wifi_join)(const char *ssid, const char *pass);
	void (*wifi_join_cancel)(void);
	void (*wifi_forget)(const char *ssid);
	bool (*clock_auto)(void);
	void (*set_clock_auto)(bool on); /* saves clock.auto */
	bool (*clock_synced)(void); /* the network has set the clock this run */

	/* Last.fm (lastfm.h): lastfm_state fills the page's state; sign in (the password goes no further than the
	 * call), send the plays that wait, sign out (the plays go), sending automatically on or off, discard the plays that
	 * wait. ui_lastfm_changed tells the UI to read the state again. */
	void (*lastfm_state)(ui_lastfm_t *out);
	void (*lastfm_sign_in)(const char *user, const char *pass);
	void (*lastfm_send_now)(void);
	void (*lastfm_sign_out)(void);
	void (*lastfm_set_auto)(bool on);
	void (*lastfm_clear)(void);
	void (*lastfm_clear_rejected)(void); /* the count of plays not accepted back to 0 */

	/* The USB DAC mode (step 5d). dac_start starts it on its own thread (the page follows
	 * ui_dac_changed); dac_stop tears it down and returns when that is done. dac_set_charge saves
	 * dac.charge and applies it now while on; dac_set_volume_mode saves dac.volume_mode and puts
	 * the DAC at the limit or dac.volume now; dac_set_limit saves dac.volume_limit (applied now in
	 * One volume). */
	void (*dac_start)(void);
	void (*dac_stop)(void);
	void (*dac_state)(ui_dac_state_t *out);
	void (*dac_set_charge)(bool on);
	void (*dac_set_volume_mode)(ui_dac_volume_mode_t m);
	void (*dac_set_limit)(int level);

	/* The Bluetooth DAC mode (step 5e). btdac_start starts it (the page follows ui_btdac_changed);
	 * btdac_stop returns once the mode is down. btdac_control: bt_player_cmd_t's PLAYPAUSE, NEXT or
	 * PREV to the sender's player. The volume choice and limit match USB DAC; btdac_set_level
	 * sets the Independent hardware level, 0-100. */
	void (*btdac_start)(void);
	void (*btdac_stop)(void);
	void (*btdac_state)(ui_btdac_state_t *out);
	void (*btdac_control)(int cmd);
	void (*btdac_set_volume_mode)(ui_dac_volume_mode_t mode);
	void (*btdac_set_limit)(int level);
	void (*btdac_set_level)(int level);
	void (*btdac_set_ldac)(bool on); /* saved; restarts the receiver while the mode is on */

	/* Spotify (step 5g) and TIDAL: svc says which, or a list's key does (TIDAL's start "tidal:", sp_key_service).
	 * sp_state: the account now. sp_page: a Spotify page shows (the helper is
	 * started and kept) or none does. sp_retry: the page's Retry: as sp_page shown, and an account without
	 * Premium is looked up again. sp_signin: the sign-in card shows (advertise to phones) or not.
	 * sp_sign_out signs out (the helper keeps running; one that stopped starts again, signed out). sp_set_quality saves spotify.quality (320, 160
	 * or 96). sp_list: a list by key (the protocol's: playlists, albums, liked, playlist:<id>,
	 * album:<id>, mixes, mix:<id>, Spotify recent, artist:<id>, radio:<track id>, a song's radio, and search:<text>); asks the helper when it is missing or old (sp_list_stale), and again for a failed one on the
	 * call after the one that returned the failure (a screen that shows UI_SP_FAILED does not call again
	 * until the person taps to retry); the items stay valid until ui_spotify_changed, after which a screen
	 * asks again. sp_list_failed: whether key's list stands failed, and why, asking for nothing: false once the
	 * connection that failed it is back, and a screen that shows the failure then calls sp_list again. sp_play: the track list's playable items from
	 * the one at index start (an index into the list) as the queue, named as the list is; shuffle as for
	 * play. sp_cover: a cover key's picture is wanted. track_meta: the metadata of a queued or listed
	 * Spotify path (title, artist, album, duration; format "Spotify <kbps>"), or of the episode queued's file
	 * (its title, the show's as the artist, the show's cover, its length); false for any other. */
	void (*sp_state)(sp_service_t svc, ui_sp_state_t *out);
	void (*sp_page)(sp_service_t svc, bool shown);
	void (*sp_retry)(sp_service_t svc);
	void (*sp_signin)(sp_service_t svc, bool on);
	void (*sp_sign_out)(sp_service_t svc);
	void (*sp_set_quality)(sp_service_t svc, int kbps);
	ui_sp_list_t (*sp_list)(const char *key, const ui_sp_item_t **items, size_t *n);
	bool (*sp_list_failed)(const char *key, ui_sp_fail_t *why);
	/* A queued song's album and first artist, for Now Playing. */
	bool (*sp_track_place)(const char *path, ui_sp_item_t *out);
	/* Snapshot a playable row for its hold sheet, then queue it even if the list has changed. */
	bool (*sp_track)(const char *key, size_t i, sp_meta_t *out);
	void (*sp_queue_list)(const char *key, bool next);
	void (*sp_queue)(const sp_meta_t *track, bool next);
	/* Saved album or followed artist by list key, from LIST albums or artists. */
	ui_sp_like_t (*sp_saved)(const char *id);
	void (*sp_save)(const char *id, bool on);
	void (*sp_play)(const char *key, size_t start, int shuffle, const char *origin);
	void (*sp_cover)(const char *cover_key);
	/* sp_refresh: the page's refresh button. Every list is made old (each is asked for again when next shown) and
	 * key's, showing, is asked for again now; its items show meanwhile, and stay when that fails (tried again
	 * by itself first; a toast says so). False when it could not be asked (no helper, a rate limit; toasted). sp_refreshing: key's list is being asked for
	 * again for the button (not by itself, as an old one is) while its items show. */
	bool (*sp_refresh)(const char *key);
	bool (*sp_refreshing)(const char *key);
	/* sp_liked: whether a Spotify path's song is in Liked Songs, from the liked songs' ids the app keeps (asked for
	 * when the account signs in, and again when 10 minutes old (2 as a page of the service shows) or when Liked Songs, read again, differs;
	 * ui_spotify_changed when they come). sp_like adds it
	 * (on) or takes it out: the change shows at once and is sent; a failure puts it back with a toast (and
	 * ui_spotify_changed). False when it could not be sent (toasted). */
	ui_sp_like_t (*sp_liked)(const char *path);
	bool (*sp_like)(const char *path, bool on);
	/* sp_pl_edit adds a Spotify path's song to the end of the account's playlist (its id; one the playlists list has
	 * as editable) or takes it out of it (every place). It toasts: "Added to <name>" when sent, "Added to <name>
	 * again" when the playlist (held, or added to here) has the song already (it is sent all the same); a removal takes the song out of the list held at once.
	 * A failure toasts, and the playlist is asked for again. False when it could not be sent (toasted). */
	bool (*sp_pl_edit)(const char *path, const char *playlist_id, bool add);
	/* sp_pl_create makes a playlist named name on a streamed path's service (Spotify's goes first in the account's
	 * list), holding the song.
	 * It toasts "Creating <name>..." when sent, then "Added to <name>" or why not, and the playlists are asked for
	 * again. False when it could not be sent (toasted). */
	bool (*sp_pl_create)(const char *path, const char *name);
	bool (*track_meta)(const char *path, lib_track_t *out);

	/* LocalSend. ls_page: the page shows or hides (to_wifi: hidden by its Choose network, so Wi-Fi stays as it is).
	 * ls_state: the phase and numbers now. ls_answer: the open offer's answer (folder_abs is NULL when declined;
	 * existing is what becomes of a file whose name exists).
	 * ls_cancel: Cancel on a running transfer. ls_retry: Retry after a failed start. */
	void (*ls_page)(bool shown, bool to_wifi);
	void (*ls_state)(ui_ls_state_t *out);
	void (*ls_answer)(bool accept, const char *folder_abs, ui_ls_existing_t existing);
	void (*ls_cancel)(void);
	void (*ls_retry)(void);

	/* Internet radio (radio.h). radio_state: the station and the search now. radio_stations: the saved stations in
	 * order; radio_results: the last search's (at most 50); each fills up to cap and returns how many. radio_search:
	 * a new search (names and tags). radio_play: a saved station plays with every saved one queued from it, a result
	 * alone. radio_save: a result at the end of the saved ones; radio_unsave removes one; radio_order: the saved
	 * ones in this order (all of them). ui_radio_changed tells the UI to read them again. */
	void (*radio_state)(ui_radio_t *out);
	size_t (*radio_stations)(ui_station_t *out, size_t cap);
	size_t (*radio_results)(ui_station_t *out, size_t cap);
	void (*radio_search)(const char *text);
	void (*radio_play)(const char *uuid);
	void (*radio_save)(const char *uuid);
	void (*radio_unsave)(const char *uuid);
	void (*radio_order)(const char *const *uuids, size_t n);

	/* Ambient sounds (ambient.h). amb_state: the state now. amb_refresh: reads the card's Ambient folder again and
	 * returns the number of sounds (the three noises, then the files). amb_name: sound i's name (0 "White noise",
	 * 1 "Pink noise", 2 "Brown noise", then the files'); false out of range. amb_choose: sound i, and ambient on.
	 * amb_set_on: on or off with the last sound (on does nothing in a DAC mode). amb_set_level: the level in dB,
	 * -40 to 0, applied at once and saved shortly after the last change. amb_set_volume_mode: Synchronised (false) or
	 * Independent (true), the loudness heard kept (the level becomes a step, or the step a level). amb_set_volume:
	 * Independent's step, 0-100, applied and saved as the level is. ui_ambient_changed tells the UI to read them
	 * again. */
	void (*amb_state)(ui_amb_state_t *out);
	int (*amb_refresh)(void);
	bool (*amb_name)(int i, char *buf, size_t n);
	void (*amb_choose)(int i);
	void (*amb_set_on)(bool on);
	void (*amb_set_level)(int db);
	void (*amb_set_volume_mode)(bool independent);
	void (*amb_set_volume)(int step);

	/* The recap's music (recapsound.h). recap_sound_begin: the stories opened (the music paused, Ambient's voice
	 * lent). recap_sound_play: the card's song (relative to the card root); false when it is not playable, so the
	 * next candidate is tried. recap_sound_quiet: the card has none. recap_sound_end: the stories closed (the voice
	 * back, the music resumed if it should be). */
	void (*recap_sound_begin)(void);
	bool (*recap_sound_play)(const char *rel);
	void (*recap_sound_quiet)(void);
	void (*recap_sound_end)(void);
} ui_actions_t;

/* What Home shows in place of the library (ui_card). */
typedef enum { UI_CARD_ONLINE, UI_CARD_WAIT, UI_CARD_NONE, UI_CARD_ERROR, UI_CARD_COMPUTER } ui_card_t;

/* What Now Playing shows. The strings are borrowed for the call. */
typedef struct {
	const char *path;          /* NULL: nothing loaded */
	bool playing;
	const char *book;          /* the book queue's key, NULL or "" for music */
	const char *source;        /* the queue's label */
	const char *origin;        /* the queue's origin text, "" for none (books too) */
	uint64_t duration_ms;      /* 0: unknown */
	uint32_t rate; uint8_t bits, channels; /* the output format asked for (EV_TRACK.format) */
	uint8_t factor;            /* upsampling, 1 none, 0 unknown */
	bool bit_perfect; float gain_db;
	uint8_t depth_bits;        /* not bit-perfect only by the word length: dithered down to this container (EV_TRACK) */
	bool dsd, dop;             /* the source is DSD (EV_TRACK.dsd), played as DoP (format.dop) or PCM */
	const char *codec;         /* on Bluetooth the link's ("SBC", "AAC"), shown in place of the format; else NULL */
	const char *badge;         /* a stream's own ("Spotify 320", "MP3 128 kbps"), shown when there is no codec; else NULL */
	bool shuffle; int repeat;  /* repeat_t values */
	/* A book queue's chapter, as of this update (zeros and NULL for music).
	 * Sent again when the chapter, the speed or the timer changes, not for
	 * each position: chapter_ms and book_left_ms move on with ui_position's
	 * ms (book_left_ms by the speed). */
	size_t chapter, chapters;  /* the chapter's index, of chapters */
	const char *chapter_title;
	uint64_t chapter_ms;       /* heard of the chapter */
	uint64_t chapter_dur_ms;
	uint64_t book_left_ms;     /* the whole book's, divided by the speed */
	int speed_x100;
	bool sleeping;             /* the sleep timer runs */
	/* The Info sheet's own (the app leaves them NULL and 0): the EQ heard, its setting's name (NULL: off), and
	 * ReplayGain's mode (0 off, 1 by track, 2 by album). */
	const char *eq;
	int replaygain;
} ui_np_t;

/* Call after lv_init and display_create. lib NULL: no card. ud: user.db (favourites),
 * NULL without one; the UI only uses it on its own thread. */
void ui_create(library_t *lib, userdata_t *ud, const ui_actions_t *act);
/* First run: shows Setup over Home. Call after ui_create. */
void ui_start_setup(void);
/* Includes setup subpages and the initial library load. */
bool ui_setup_active(void);
/* The track loaded and how it plays, again whenever any of it changes. The
 * mini player shows the title and artist from library_track_by_path, else
 * the file name; screens highlight the row. */
void ui_now_playing(const ui_np_t *np);
/* A streamed track on its way. LOADING: asked for, not heard yet (the play buttons show pause, then a ring going
 * round if it takes long: ui_play_ring; a press pauses it). HELD: paused before it was heard (play shows, whatever ui_np_t's playing says of the track before). */
typedef enum { UI_START_NONE, UI_START_LOADING, UI_START_HELD } ui_start_t;
void ui_play_start(ui_start_t s);
ui_start_t ui_play_starting(void);
bool ui_play_ring(void); /* the ring shows: the start is slow, or was and the ring has only just come */
/* The position heard in the track loaded (EV_POSITION). */
void ui_position(uint64_t ms);
/* The queue played out: elapsed shows the track's duration (when known), the seek bar full. */
void ui_played_out(void);
/* The status bar's values: the volume step (the Control Panel's slider too), the battery
 * (pct -1: unknown, hides it) and the time text (NULL or "": none). The UI never reads the device. */
void ui_status_volume(int step);
void ui_status_battery(int pct, bool charging);
void ui_status_time(const char *text);
/* Bluetooth: the status bar's glyph, 0 off, 1 on, 2 a device connected for audio; and the devices or
 * the state changed (the screens read bt_devices and bt_state again). */
void ui_status_bt(int state);
void ui_bt_changed(void);
/* The EQ was changed from outside its page (the Control Panel's tile): the Equalizer page or the Sound
 * page, if it is the current one, is shown again. */
void ui_eq_changed(void);
/* Night mode changed (the app's setters, the schedule): the tile, the page and the tint read night_get again. */
void ui_night_changed(void);
/* The lock screen at screen off (lock.on): lockscreen_raise, then one lv_refr_now so the panel shows it at wake.
 * ui_lock_is_up: it shows (the screen on: its progress line wants the fast position rate). */
void ui_lock_raise(void);
bool ui_lock_is_up(void);
/* The screen went off (false) or on (true): what runs only while seen stops, and is right again at the wake. Off
 * closes the recap's stories. */
void ui_screen(bool on);
/* The side keys' next (true) or previous while the recap's stories are open: a step on or back, as a right or left
 * tap on the card shown (the countdown's reveals included). Nothing while they are closed, moving, or under See all. */
void ui_recap_key(bool next);
/* Wi-Fi: the state or the list changed (the Wi-Fi screens, the Settings row and the panel tile read
 * wifi_state and wifi_networks again); a join ended (UI_WIFI_JOIN_*: wifistack's wifi_join_t), for
 * the screen that sent it; the status bar's glyph (0 hidden: off;
 * 1 dim: on, not connected; 2 connected). */
void ui_wifi_changed(void);
void ui_wifi_join_result(int result);
void ui_status_wifi(int state);
/* Last.fm's state changed: its screens read lastfm_state again. */
void ui_lastfm_changed(void);
void ui_update_changed(void);
/* The Spotify account or a list changed: the Spotify screens read sp_state and sp_list again. */
void ui_spotify_changed(void);
/* The radio's station, search, saved stations or a logo changed: its screens read radio_state and the lists again. */
void ui_radio_changed(void);
/* LocalSend: the state changed (the page and Home's line read ls_state again); an offer arrived (the accept sheet
 * opens); the offer is gone (the sheet goes if it is still open): the sender, with this alias, gave it up, or alias
 * is NULL when it went for another reason (the helper, the card or Wi-Fi lost), and the sheet closes without a toast. */
void ui_ls_changed(void);
void ui_ls_offer(const ui_ls_offer_t *o);
void ui_ls_offer_gone(const char *alias);
/* Ambient changed (on or off, the sound, the level, a DAC mode): the Ambient page and the tile read amb_state again.
 * ui_status_ambient: the status bar's glyph while it is on. */
void ui_ambient_changed(void);
void ui_status_ambient(bool on);
/* The clock was set from outside the Date & time page (the network's, spec 5f 4.6): an open Date &
 * time page reads it again, unless the person has pressed its controls since it was shown. */
void ui_clock_changed(void);
/* The USB DAC's state changed: the DAC mode page and Home's row read dac_state again, and the
 * mini player is hidden while the mode is on. */
void ui_dac_changed(void);
/* The Bluetooth DAC's state changed: its page, the DAC mode list and Home read btdac_state again. */
void ui_btdac_changed(void);
/* The USB DAC's One volume: the host holds the level. The bar shows the speaker with no number;
 * the panel's volume slider shows none either, rests at the centre and sends volume_nudge steps
 * (one for each 5 slider units moved), snapping back on release. */
void ui_status_volume_host(bool on);
void ui_queue_changed(void);   /* the queue's order or contents changed */
/* Folders' Delete: the count of what is under abs_path (files, bytes; ok false: it could not be read), and the
 * outcome of the delete (deleted files; failed ones). */
void ui_fileop_counted(const char *abs_path, size_t files, uint64_t bytes, bool ok);
void ui_fileop_done(const char *abs_path, size_t deleted, size_t failed);
/* Files' Copy of src: under way (files and bytes done of the totals; files_done may pass files_total, which counts
 * the symlinks a copy skips), and its end (at dest when ok; cancelled by file_copy_cancel). */
void ui_fileop_copy_progress(const char *src, size_t files_done, size_t files_total, uint64_t bytes_done,
							 uint64_t bytes_total);
void ui_fileop_copied(const char *src, const char *dest, bool ok, bool cancelled);
/* Called by the app when the sleep timer is set, fires, goes off, or its minutes left change. */
void ui_sleep_changed(void);
/* A favourite was changed outside the list screens (Now Playing's heart): they re-read it. */
void ui_favourites_changed(void);
/* The same for what is not on show (Now Playing's heart, the lists read before): the page on top was told itself. */
void ui_favourites_stale(void);
/* A button's Favourite: what is loaded in or out of the favourites (a Spotify song: Liked Songs), as Now Playing's heart
 * does, or for a book or an episode a bookmark; a toast says which. Nothing with nothing loaded. */
void ui_favourite_key(void);
/* A button's page, from wherever the person is: what is over the pages closes (the lock, the panel, a sheet, the recap,
 * Now Playing unless it is what is asked for), then it opens as a jump (nav_jump_state). Drawn before it returns, so a
 * screen woken next shows it at once. False, with a toast where there is something to say, when it cannot open: nothing
 * loaded, no card, no favourites; or over the power page and Setup. */
typedef enum { UI_PAGE_NOW_PLAYING, UI_PAGE_QUEUE, UI_PAGE_FAVOURITES, UI_PAGE_PLAYLISTS, UI_PAGE_BOOKS, UI_PAGE_PODCASTS,
	UI_PAGE_RADIO, UI_PAGE_SPOTIFY, UI_PAGE_TIDAL, UI_PAGE_SEARCH, UI_PAGE_HOME, UI_PAGE_LYRICS, UI_PAGE_SONG_ALBUM, UI_PAGE_SONG_ARTIST,
	UI_PAGE_ALBUMS, UI_PAGE_ARTISTS, UI_PAGE_TRACKS, UI_PAGE_FOLDERS, UI_PAGE_EQ, UI_PAGE_BLUETOOTH, UI_PAGE_SETTINGS,
	UI_PAGE_COUNT } ui_page_t;
bool ui_open_page(ui_page_t page);
/* The same for one page of many: a screen_id_t with its arg and state (NULL for none). */
bool ui_open_route(int screen, intptr_t arg, const char *state);
/* The app saved a book's place in user.db: the screens that show progress re-read it. */
void ui_book_saved(void);
void ui_library_event(const lib_event_t *ev);
/* Carry the cover pass onto Home when Setup leaves it running. */
void ui_cover_progress(size_t checked, size_t total);
/* A scan runs, as the events say: from LIB_SCAN_STARTED to LIB_SCAN_DONE or LIB_SCAN_FAILED. */
bool ui_scanning(void);
/* A toast: a pill just over the mini player (its bottom at y 704) for 3 s; a new one replaces it. */
void ui_toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* With an icon, for what needs attention: something that failed, or the battery. Done, refused and busy are plain. */
typedef enum { TOAST_ERROR, TOAST_BATTERY_LOW, TOAST_BATTERY_EMPTY, TOAST_BATTERY_CHARGING } toast_kind_t;
void ui_toast_status(toast_kind_t kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* The same with an icon: glyph (an ICON_* string of icons_r24) left of the text. */
void ui_toast_icon(const char *glyph, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* A toast with an Undo button: said over what, one line each, cut with dots, for 3 s (a finger on the button holds it).
 * Undo calls undo, once, which toasts what came of it; a tap beside the button goes through to the page. */
void ui_toast_undo(const char *said, const char *what, void (*undo)(void));
/* There is nothing to undo any more: the toast whose Undo is undo (NULL: any Undo) goes, any other stays. */
void ui_toast_undo_drop(void (*undo)(void));
/* Every pointer reading, as ui_volume_touch: true while the touch under way began on the Undo button. */
bool ui_toast_touch(bool pressed, int32_t x, int32_t y);
/* The volume pop-up, as a phone's: a tall pill at the right edge, beside the side keys, filled from the bottom
 * level of max (0: 100), the speaker at its foot and the level at its top; it fades out 1.5 s after the last call. */
void ui_volume_popup(int level, int max);
/* Every pointer reading, before any page gesture (nav's listener): true while the touch under way began on the
 * shown pop-up (its touch area), which then has it alone: no swipe, pull-down or skip under it moves. */
bool ui_volume_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* What a touch grows the pop-up's line into, the pref ui.volume_size: 0 a pill of the line's height, whose drag is
 * coarser, to 100 the large pill (the default; an old ui.volume_grow=pill reads as 0). Set clamps and saves it; the
 * next touch has it. */
#define UI_VOLUME_SIZE_DEFAULT 50
int ui_volume_size(void);
void ui_volume_set_size(int size);
/* The pop-up grown at the size set, at the level now, for Sound's size sheet: it takes no touches (the sheet's under
 * it keep them) and fades 1.5 s after the last call. */
void ui_volume_preview(void);
/* For the host checks: the pop-up shows (not fading out), the level it shows, and a finger has it (grown). */
void ui_volume_state(bool *shown, int *level, bool *grown);
/* The toast's container, its labels inside (hidden when none shows): the host
 * checks read it. */
struct _lv_obj_t *ui_toast_obj(void);
/* The pill that tells how far a scan is, its label inside (hidden when none shows): for the host checks too. */
struct _lv_obj_t *ui_pill_obj(void);
/* Hides the toast now, if one shows. */
void ui_toast_hide(void);
#ifdef R1_HOST
/* A toast that is up stays ms longer (verify.c, when it makes a script's wait longer). */
void ui_toast_more(uint32_t ms);
#endif
/* The power page (powerpage.h), over everything: Power off (0) and Restart (1), each held, and Cancel. on_choice gets
 * the choice, or -1 when it closed otherwise (Cancel, screen off, another open). An open sheet closes first. */
void ui_power_sheet(void (*on_choice)(int choice));
/* Closes the power page if it is open (its on_choice gets -1), as at screen off. */
void ui_power_sheet_close(void);
/* The R1 is about to power off or restart, whoever asked: "Powering off" or "Restarting" on the panel now, its ring
 * going round by itself until the process ends (powerpage_closing). The last thing drawn: no LVGL after it. Nothing
 * with the screen off. */
void ui_closing(bool restart);
bool ui_sheet_is_open(void); /* any sheet (not the power page) */
/* A sheet of a title and a paragraph, closed by a tap anywhere (an action refused, and why). Replaces an open sheet. */
void ui_notice(const char *title, const char *body);
/* Home's body without a library (after ui_create): UI_CARD_NONE "No card", UI_CARD_ERROR
 * "Card can't be read" with detail (the mount's error line) and Retry, UI_CARD_COMPUTER
 * "Connected to computer" (ejected from the Control Panel); UI_CARD_WAIT (the default) and UI_CARD_ONLINE show
 * nothing. detail may be NULL; it is copied. */
void ui_card(ui_card_t page, const char *detail);
/* The "USB connected" sheet: "Mass storage" (0), "Charge only" (1, ticked) and "USB DAC" (2), for this connection
 * (the default is Settings' "USB on connect"). on_choice gets -1 when it closed otherwise (a tap outside, another
 * sheet, ui_usb_sheet_close). */
void ui_usb_sheet(void (*on_choice)(int choice));
/* Closes the USB sheet if it is the sheet open (its on_choice gets -1). */
void ui_usb_sheet_close(void);
/* The cable or the card changed (get_system's usb_storage, usb_connectable): the Control Panel's USB button and
 * its sheet, if open, read them again. */
void ui_usb_changed(void);
bool ui_now_playing_open(void);
/* The Control Panel shows (from the moment it shows until it is fully closed). */
bool ui_control_panel_open(void);
/* Closes it at once, with no slide (screen off). */
void ui_control_panel_close(void);
/* Saves display.appearance (prefs_set), switches the theme styles to a (style_set_appearance) and
 * prints "appearance: <name> in <n> ms" to stdout, the switch's time (the device check reads it). */
void ui_set_appearance(appearance_t a);
/* How Now Playing is reached, everywhere and at once: off, the mini player's bar at the foot of every page; on, no bar,
 * and a swipe left on any page (nav_set_np_swipe). Saves ui.np_open ("mini", "swipe"). */
void ui_set_np_swipe(bool on);
/* Now Playing opens when the user plays something: a track, an album, a shuffle, a book. Saves ui.np_on_play. */
void ui_set_np_on_play(bool on);
bool ui_np_on_play(void);
/* As ui_set_appearance for the accent hue: applies now (style_set_accent), prints "accent: <hue>"
 * to stdout, saves display.accent ("215") on the next loop turn. */
void ui_set_accent(accent_t c);
/* The groups that have the accent (ACCENT_ON_* bits): applies now (style_set_accent_on), saves
 * display.accent_icons, _icon_boxes, _header and _controls, and prints "accent on:" and the groups
 * that have it ("icons", "boxes", "header", "controls"). */
void ui_set_accent_on(unsigned on);

/* For the screens. */
library_t *ui_library(void); /* NULL: no card */
/* The card's free and total bytes (statvfs on the library's root); false without a card or when it can't be read. */
bool ui_card_space(uint64_t *avail, uint64_t *total);
uint32_t ui_library_gen(void); /* bumps on every library/favourites/file change, so hidden lists skip redundant re-queries */
userdata_t *ui_userdata(void); /* NULL: no user.db */
const ui_actions_t *ui_actions(void);
/* Who sent a wifi_join, and for which network: the Wi-Fi page's list or the join page. Each wifi_join
 * ends in exactly one ui_wifi_join_result, in the order sent (a second join ends the first CANCELLED),
 * so a screen calls ui_wifi_join_from just before its wifi_join and each result goes, with the SSID,
 * to the sender of the oldest join outstanding.
 * A result with none outstanding (a join the host checks' verify sent) goes to no screen. */
typedef enum { UI_JOIN_LIST, UI_JOIN_PAGE } ui_join_from_t;
void ui_wifi_join_from(ui_join_from_t from, const char *ssid);
/* The path now playing (empty string when none). */
const char *ui_playing_path(void);
/* The page its queue came from (origin.h); "" when it has none. */
const char *ui_playing_origin(void);
/* The path that played before it (empty string when none): with it, the rows whose mark moved. */
const char *ui_playing_was(void);
/* Current book queue's key (empty for music or nothing loaded), and playback state. */
const char *ui_playing_book(void);
bool ui_is_playing(void);

/* The keyboard came up or went (keyboard_show): the toast sits above it while it is up. */
void ui_keyboard_changed(bool up);

/* Opens a page by name, as a tap on its entry would (the host checks' `go <page>`): home, library,
 * albums, artists, tracks, books, playlists, folders, search (cleared first, as Library's magnifier
 * does), settings, bluetooth, lastfm, lastfm-signin, wifi, datetime, streaming, spotify or dac (the USB DAC page with the DAC mode list under it,
 * which the cable's start opens too; nothing is pushed when it is the page showing). Home is nav_home;
 * the others push onto the history. False for any other name, and for the library's pages (all but
 * home, settings, bluetooth, lastfm, lastfm-signin, wifi, datetime, dac, streaming and spotify) when there is no library. */
bool ui_go(const char *page);

#endif
