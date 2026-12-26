#ifndef R1_LIBRARY_USERDATA_H
#define R1_LIBRARY_USERDATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* user.db: the user's own data, kept apart from the library index so that a
 * rebuild, a schema change or a rescan never touches it. Favourite tracks
 * (by path relative to the root), favourite albums (by albums.identity),
 * audiobook positions and how often, and when last, each track was played. One connection, the UI thread's: every call below
 * belongs to the thread that opened it. Each write is one statement, but for
 * userdata_forget_prefix, userdata_listen_add and userdata_listen_reset: one
 * transaction each (as are the moves). The file is never deleted. */

typedef struct userdata userdata_t;

/* Opens or creates <dir>/user.db (creating dir). If it is damaged (not a
 * database, quick_check fails, or it is not ours: version 0 holding tables, or version 1 or 2 without our tables;
 * a version-1 file is migrated to 2 in place), it
 * is renamed to user.db.damaged-<n> (lowest free n from 1; its -wal, -shm
 * and -journal move with it, to user.db.damaged-<n>-wal and so on),
 * *renamed (may be NULL) is set, and a new one is made. NULL only when no
 * database can be made; one that is busy or cannot be read just now is
 * never renamed. A later build's file is left alone: NULL, *renamed false. That is a user_version newer than 2
 * (nothing written), or a sound file (quick_check passes) whose tables or columns ours cannot use (SQLITE_ERROR: a
 * later build changed them under version 2; the tables and columns below may have been added first). The listening,
 * shows, episodes and playlist_plays tables, books.listened_ms, episodes.paused_at, shows.cover_failed, episodes.partial and
 * shows.subscribed are added to an older file at open (still version 2). */
userdata_t *userdata_open(const char *dir, bool *renamed);
/* How userdata_open_how went: opened; opened after the damaged file was renamed (or renamed and no new one could be
 * made: NULL); a later build's file left alone (NULL); or no database (NULL). */
typedef enum { UD_OPEN_OK, UD_OPEN_RESET, UD_OPEN_NEWER, UD_OPEN_FAILED } ud_open_t;
/* userdata_open, saying which (how may be NULL). */
userdata_t *userdata_open_how(const char *dir, ud_open_t *how);
void userdata_close(userdata_t *ud);
/* An SQLite result from any connection that reads user.db: when it is damage, the next open checks the whole file even
 * after a clean close (which otherwise leaves that check out). Any thread. */
void userdata_doubt(int sqlite_rc);
/* The absolute path of the open user.db, dir resolved (for an ATTACH). */
const char *userdata_path(userdata_t *ud);
/* wal_checkpoint(TRUNCATE) on ud's connection, before a suspend: false
 * (logged) when a reader holds the WAL, or on any error. */
bool userdata_checkpoint(userdata_t *ud);

/* Favourite tracks, by path relative to the root. Setting one that is set
 * already moves it to the front. Its added is now, or just above the newest
 * favourite when the clock is behind that, so the list stays newest first
 * whatever the clock says. */
bool userdata_is_favourite(userdata_t *ud, const char *rel);
bool userdata_set_favourite(userdata_t *ud, const char *rel, bool on, int64_t now);
/* Newest first; returns how many rels were filled (each malloc'd, *rels NULL
 * when none or on error); free with userdata_free_list. */
size_t userdata_favourites(userdata_t *ud, char ***rels);
/* Albums, by albums.identity; the same contract as the track calls above. */
bool userdata_is_favourite_album(userdata_t *ud, const char *identity);
bool userdata_set_favourite_album(userdata_t *ud, const char *identity, bool on, int64_t now);
void userdata_free_list(char **rels, size_t n);
/* Folders' Delete, after library_forget_prefix: drops the favourite tracks and plays at rel_prefix (a file) or under it
 * (paths starting "<rel_prefix>/") whose files under root lstat no longer finds, and the favourite albums whose
 * identities are given (the albums the library deleted). One transaction; false on error (logged) or an empty
 * rel_prefix, user.db as it was. */
bool userdata_forget_prefix(userdata_t *ud, const char *root, const char *rel_prefix, const char *const *albums,
							size_t n_albums);
/* Files' Rename and Move, after library_paths_moved: the paths at old_rel (a file) or under it ("<old_rel>/...";
 * trailing slashes are ignored) follow it to new_rel: favourites.path, plays.path, books.key and books.file,
 * bookmarks.key (not an episode's "pod:" key) and bookmarks.file, playlist_plays.path, episodes.file and
 * episodes.partial, and play_log.path; and per pair (old_ids[i] to new_ids[i], the library's),
 * favourite_albums.identity, play_log.album_identity, recap_covers.album_identity and recap_summary.album1..4. A key
 * rewritten onto a row already there replaces that row. One transaction; false on error (logged) or an empty path
 * either side, user.db as it was. */
bool userdata_paths_moved(userdata_t *ud, const char *old_rel, const char *new_rel, const char *const *old_ids,
						  const char *const *new_ids, size_t n_ids);

/* What one scan found moved, all at once (library.h's lib_batch_t): the files, each olds[i] now at news[i] (exact paths,
 * not folders), and the album identities. A new one "" is no more, another having taken its place. */
typedef struct {
	int64_t batch; /* its number, not 0 */
	const char *const *olds, *const *news, *const *old_ids, *const *new_ids;
	size_t n, n_ids;
} ud_moves_t;
/* The key of the book the file is in now (library_book_of); false when it is in none. */
typedef bool (*ud_book_of_fn)(void *ctx, const char *file, char *key, size_t cap);
/* Favourites, plays, books, bookmarks and play_log follow the n batches at m, in order, and the album identities as in
 * userdata_paths_moved. Unlike there, what the new path already has is kept: its plays are added to, its own favourite
 * stands, and of two book places the one listened to last does. What is no more loses its rows. A book's place goes with
 * its file, to the book that is in now. The last batch's number is remembered: those up to it are passed over the next
 * time, *before (may be NULL) being how many. One transaction, on the card when this returns; false on error (logged),
 * user.db as it was. */
bool userdata_files_moved(userdata_t *ud, const ud_moves_t *m, size_t n, ud_book_of_fn book_of, void *ctx,
						  size_t *before);

/* The same for the playlists, whose files filemove_follow_scan writes: the last batch they have followed (0: none, -1: an
 * error), all but *left of them, which could not be written. Each of those has a row: done, the last batch it followed
 * (0: none; -1: it has no row); tries, how often it failed. And one about to be written has: plan, the batch that is
 * for, with sum of what will be in the file, which so tells after a power cut whether it was.
 * userdata_playlists_followed_set sets the batch and, in place of every row, those of the n playlists whose left has
 * tries. Setting is on the card when it returns. */
typedef struct {
	int64_t done, plan, sum;
	int tries;
} ud_follow_pl_t;
int64_t userdata_playlists_followed(userdata_t *ud, size_t *left);
bool userdata_playlists_followed_set(userdata_t *ud, int64_t batch, char *const *paths, const ud_follow_pl_t *left,
									 size_t n);
bool userdata_follow_pl(userdata_t *ud, const char *path, ud_follow_pl_t *out);
bool userdata_follow_pl_set(userdata_t *ud, const char *path, const ud_follow_pl_t *p);

/* One play's copy for the recap's log. day is the local YYYY-MM-DD of now (listen_day). */
typedef struct {
	char day[11];
	char title[128], artist[128], album[128];
	char album_identity[512];
	uint64_t duration_ms;
} ud_play_t;
#define UD_PLAY_LOG_FROM 1735689600 /* 2025-01-01 00:00 UTC: a clock before this writes no log row */
/* Plays, by path relative to the root: one more for rel, its last now, or just above the latest last of any track
 * when the clock is behind that (so most recent first holds whatever the clock says). log NULL: plays only. Else
 * plays and a play_log row, one transaction. */
bool userdata_played(userdata_t *ud, const char *rel, int64_t now, const ud_play_t *log);
/* A playlist played from its page, by its file's path relative to the root: its last now, or just above the latest
 * last of any playlist when the clock is behind that. */
bool userdata_playlist_played(userdata_t *ud, const char *rel, int64_t now);
/* A playlist renamed: its last moves to new_rel (replacing any there). True when it ran (nothing to move included). */
bool userdata_playlist_moved(userdata_t *ud, const char *old_rel, const char *new_rel);
/* Empties plays, play_log and playlist_plays, one transaction. */
bool userdata_clear_plays(userdata_t *ud);
/* Whether play_log has any row (false on error). */
bool userdata_has_play_log(userdata_t *ud);

typedef enum { UD_TOP_SONGS, UD_TOP_ALBUMS, UD_TOP_ARTISTS } ud_top_t;
typedef struct {
	char title[128];          /* the song's, the album's or the artist's name */
	char artist[128];         /* songs: its artist; albums: the artist of its latest logged play; artists: "" */
	char album_identity[512]; /* songs: its album; albums: the album; artists: their most played album in the range */
	char path[512];           /* songs only: relative to the root */
	unsigned plays;
	int64_t last;             /* max(at) */
} ud_top_row_t;
/* Days from <= day < to (YYYY-MM-DD). Count desc, last desc, title. Up to cap rows; how many. */
size_t userdata_recap_top(userdata_t *ud, ud_top_t what, const char *from, const char *to, ud_top_row_t *out, size_t cap);
/* The songs of one artist (artist not NULL) or one album (album_identity not NULL) in [from, to), ranked as
 * UD_TOP_SONGS. Up to cap rows; how many. */
size_t userdata_recap_songs_of(userdata_t *ud, const char *from, const char *to, const char *artist,
							   const char *album_identity, ud_top_row_t *out, size_t cap);
typedef struct {
	unsigned plays;
	uint64_t music_ms;                          /* listening, kind music, in the range */
	char best_day[11]; uint64_t best_day_ms;    /* the day with the most music time; "" when none */
	char best_month[8]; uint64_t best_month_ms; /* YYYY-MM, the same */
} ud_recap_totals_t;
bool userdata_recap_totals(userdata_t *ud, const char *from, const char *to, ud_recap_totals_t *out);
typedef struct {
	unsigned plays;
	uint64_t music_ms;
	char artist[128];
	char albums[4][512]; /* album identities, byte for byte (as recap_top's) */
	size_t nalbums;
} ud_recap_summary_t;
/* A finished period's plays, music time, top artist and top 4 albums: read from recap_summary, or worked out
 * (userdata_recap_totals' plays and music_ms, userdata_recap_top ARTISTS 1 and ALBUMS 4, the same rankings) and
 * stored there on the first call, until a play or music time is added to a day in it. The caller asks only for finished
 * ones. false on a database error. */
bool userdata_recap_summary(userdata_t *ud, const char *from, const char *to, ud_recap_summary_t *out);
typedef struct {
	uint64_t month_ms[12];      /* music time per month (listening, kind music) */
	ud_top_row_t month_top[12]; /* each month's #1 song (as UD_TOP_SONGS ranks); plays 0: no play that month */
	char month_album[12][512]; /* each month's #1 album's identity (as UD_TOP_ALBUMS ranks); "" no play that month */
	unsigned artists, albums, songs; /* distinct artist, album_identity, path in the range */
	unsigned days;              /* distinct days with a play */
	ud_top_row_t first, last;   /* the first and last play (min/max at, then id); .last holds that play's at,
	                               .plays 1; both plays 0 when the range has none */
} ud_recap_year_t;
/* A year's [from, to) (from = "YYYY-01-01"); month i is from's year's month i + 1. false on a database error. */
bool userdata_recap_year(userdata_t *ud, const char *from, const char *to, ud_recap_year_t *out);
/* The distinct days with a play in [from, to), oldest first; how many (up to cap). */
size_t userdata_recap_days(userdata_t *ud, const char *from, const char *to, char (*out)[11], size_t cap);
/* The period's top albums' identities (up to cap, at most 12), rank order: read from recap_covers, or worked out
 * (userdata_recap_top ALBUMS 12) and stored there on the first call (only when the period has plays). How many. */
size_t userdata_recap_covers(userdata_t *ud, const char *from, const char *to, char (*out)[512], size_t cap);
/* The distinct months (YYYY-MM) with a logged play, newest first; how many (up to cap). */
size_t userdata_recap_months(userdata_t *ud, char (*out)[8], size_t cap);
/* How many times rel was played; 0 when never (or on error). */
size_t userdata_play_count(userdata_t *ud, const char *rel);

/* Plays waiting for Last.fm, copied as saved so that a rescan cannot change what is sent. started is wall-clock
 * seconds. */
typedef struct {
	int64_t id;
	char artist[128], title[128], album[128];
	int64_t started;
	int duration_s;
} ud_scrobble_t;
#define UD_SCROBBLES_MAX 10000

/* Saves a play (s->id is ignored). Over UD_SCROBBLES_MAX rows the oldest go; *dropped (may be NULL) is how many. */
bool userdata_scrobble_add(userdata_t *ud, const ud_scrobble_t *s, int *dropped);
/* Up to cap plays, oldest first (by id); how many. */
size_t userdata_scrobbles_oldest(userdata_t *ud, ud_scrobble_t *out, size_t cap);
size_t userdata_scrobbles_count(userdata_t *ud);
/* Removes the plays with these ids, in one transaction; false on error (logged), none removed. */
bool userdata_scrobbles_remove(userdata_t *ud, const int64_t *ids, size_t n);
bool userdata_scrobbles_clear(userdata_t *ud);

/* A saved radio station, copied as found. position is 0..n-1 in the list. */
typedef struct {
	int64_t id;
	char uuid[40], name[128], url[1024], codec[16], country[64], favicon[1024];
	char homepage[1024]; /* the station's website: its logo is looked for there when the favicon fails */
	int bitrate, position;
} ud_station_t;
#define UD_STATIONS_MAX 200

/* Saves s at the end (s->id and s->position are set). False when UD_STATIONS_MAX are saved, s->uuid is empty or is
 * saved already. */
bool userdata_station_add(userdata_t *ud, ud_station_t *s);
/* Removes the station; the positions after it close up. False when it is not saved. */
bool userdata_station_remove(userdata_t *ud, const char *uuid);
bool userdata_station_get(userdata_t *ud, const char *uuid, ud_station_t *out);
/* Up to cap stations by position; how many. */
size_t userdata_stations(userdata_t *ud, ud_station_t *out, size_t cap);
/* Sets the positions 0..n-1 to uuids in this order, in one transaction. False, nothing changed, unless the uuids are
 * exactly the saved ones. */
bool userdata_stations_order(userdata_t *ud, const char *const *uuids, size_t n);

/* A book's saved position, by its key (the relative path of its first
 * file): the relative path of the file being played and the position in it,
 * when it was paused (wall-clock seconds) and last played (see
 * userdata_book_put). */
typedef struct {
	char file[512];
	uint64_t pos_ms;
	int64_t paused_at, played_at;
	bool finished;
} userdata_book_t;
/* False when the key has no position (or on error). */
bool userdata_book_get(userdata_t *ud, const char *key, userdata_book_t *out);
/* Stores the position, replacing the key's old one. b->played_at is now: it
 * is stored as given, or just above the newest played_at of any book when
 * the clock is behind that, so the book just played is the latest whatever
 * the clock says. paused_at is stored as given. */
bool userdata_book_put(userdata_t *ud, const char *key, const userdata_book_t *b);
/* The unfinished book with the latest played_at, after `skip` later ones;
 * false if none (or its key does not fit cap). It may no longer be on the
 * card: its place is kept for its return (bookload_latest passes over it). */
bool userdata_book_latest(userdata_t *ud, size_t skip, char *key, size_t cap, userdata_book_t *out);

/* Listening time: milliseconds by local day (YYYY-MM-DD) and kind. */
typedef enum { LISTEN_MUSIC = 0, LISTEN_BOOK = 1, LISTEN_PODCAST = 2 } listen_kind_t;
/* Adds ms to day's row for kind and, when book_key is not NULL or empty, to
 * that book's listened_ms (no such book: only the day), in one transaction. */
bool userdata_listen_add(userdata_t *ud, const char *day, listen_kind_t kind, uint64_t ms, const char *book_key);
/* The sums of ms over the days >= from_day ("" = all) into out[LISTEN_MUSIC],
 * out[LISTEN_BOOK] and out[LISTEN_PODCAST]; zeros and false on error. */
bool userdata_listen_totals(userdata_t *ud, const char *from_day, uint64_t out[3]);
/* Per-day total ms across all media for 7 consecutive days[0..6] (YYYY-MM-DD, ascending) and their sum (week_total
 * may be NULL), in one query; zeros and false on error. */
bool userdata_listen_week(userdata_t *ud, const char days[7][11], uint64_t out[7], uint64_t *week_total);
/* Local days in [from, to). Active days and the earliest busiest day combine all media.
 * Music counts come from play_log, which can be cleared independently. */
typedef struct {
	uint64_t ms[3], best_ms;
	char best_day[11];
	unsigned days, plays, tracks, albums, artists;
} ud_listen_stats_t;
bool userdata_listen_stats(userdata_t *ud, const char *from, const char *to, ud_listen_stats_t *out);
/* Same as userdata_listen_stats plus the top-1 song, album and artist (indexed by UD_TOP_*; top_ok[i] is true when
 * present) in a single pass over listening and play_log. For UD_TOP_ARTISTS, album_identity is left empty. */
bool userdata_listen_summary(userdata_t *ud, const char *from, const char *to, ud_listen_stats_t *out,
							 ud_top_row_t top[3], bool top_ok[3]);
/* Removes daily totals and logged music plays in [from, to), updating track counts and recaps.
 * Per-book totals have no day breakdown and are kept. */
bool userdata_listen_reset_range(userdata_t *ud, const char *from, const char *to);
/* Forgets all listening time (including per-book totals) and all track plays. */
bool userdata_listen_reset(userdata_t *ud);
/* A book's listened_ms; 0 when it has none. */
uint64_t userdata_book_listened(userdata_t *ud, const char *key);

/* Podcasts: shows (by feed URL) and their episodes (by guid within a show). */
typedef struct {
	int64_t id;
	char feed[1024], title[256], author[256], cover_url[1024], cover_key[17];
	char cover_failed[1024]; /* an artwork address whose cover could not be made ("" none): not fetched again */
	int64_t added, checked;
	int speed; /* 0 = the book default */
	bool subscribed; /* read only (userdata_show_put leaves it): false for a show kept for its downloads alone */
} ud_show_t;
typedef struct {
	int64_t id, show;
	char guid[512], title[512], url[2048], file[512]; /* file "" = not downloaded */
	char partial[512]; /* the path a download writes to (r1net's <partial>.part), "" none */
	int64_t published, found, played_at;
	int64_t paused_at; /* when its place was paused (wall-clock seconds), 0 while playing or never: the rewind */
	uint64_t duration_ms, size, pos_ms, listened_ms;
	bool played;
} ud_episode_t;
/* By feed: inserts, or for a feed already there updates title, author and cover (cover_url, cover_key and
 * cover_failed; added, checked and speed are kept).
 * Its id; -1 on error. */
int64_t userdata_show_put(userdata_t *ud, const ud_show_t *s);
bool userdata_show_get(userdata_t *ud, int64_t id, ud_show_t *out);
/* Newest episode first (shows without one last, newest added first); free(). */
size_t userdata_shows(userdata_t *ud, ud_show_t **out);
/* The show and its episodes, in one transaction. */
bool userdata_show_delete(userdata_t *ud, int64_t id);
/* Not subscribed, kept for its downloads: in one transaction shows.subscribed = 0 and its episodes not downloaded
 * (file "") deleted, and the show too when it has none left. Again on a show not subscribed, after one of its
 * downloads was deleted: the same. *kept (may be NULL) whether the show is still there. False on error or for no such
 * show. */
bool userdata_show_unsubscribe(userdata_t *ud, int64_t id, bool *kept);
/* Subscribed again (shows.subscribed = 1). */
bool userdata_show_subscribe(userdata_t *ud, int64_t id);
bool userdata_show_set_speed(userdata_t *ud, int64_t id, int speed);
/* A feed's episodes merged in one transaction: upsert by (show, guid) keeping state; found = now for episodes not
 * seen before (0 when initial); episodes no longer listed are deleted unless file != "", partial != "" or pos_ms > 0;
 * shows.checked = now unless initial. */
bool userdata_episodes_merge(userdata_t *ud, int64_t show, const ud_episode_t *eps, size_t n, int64_t now, bool initial);
size_t userdata_episodes(userdata_t *ud, int64_t show, ud_episode_t **out); /* newest first; free() */
bool userdata_episode_get(userdata_t *ud, int64_t id, ud_episode_t *out);
/* The episode whose file is rel (exact match); false for none, an empty rel or an error. */
bool userdata_episode_by_file(userdata_t *ud, const char *rel, ud_episode_t *out);
bool userdata_episode_set_file(userdata_t *ud, int64_t id, const char *file); /* "" clears; a file clears partial */
/* The path a download in progress writes to, chosen when it starts and kept for its resume ("" clears). */
bool userdata_episode_set_partial(userdata_t *ud, int64_t id, const char *rel);
/* Whether an episode other than except has rel as its file or partial, ignoring ASCII case (exFAT does). */
bool userdata_path_taken(userdata_t *ud, const char *rel, int64_t except);
/* A place above 0 makes it the latest for userdata_episode_continue; 0 clears it. */
bool userdata_episode_set_place(userdata_t *ud, int64_t id, uint64_t pos_ms);
/* The moment its place was paused, as books.paused_at (0: playing, or not known). */
bool userdata_episode_set_paused(userdata_t *ud, int64_t id, int64_t paused_at);
/* played: played_at now; either way the place goes back to 0. */
bool userdata_episode_set_played(userdata_t *ud, int64_t id, bool played, int64_t now);
/* An episode is begun, to be gone on with, from this place: one opened by mistake and left at once does not take the
 * place of the one listened to. */
#define UD_EPISODE_BEGUN_MS 30000
/* The unplayed, downloaded episode begun whose place was set last; false if none. */
bool userdata_episode_continue(userdata_t *ud, ud_episode_t *out);
/* The same among one show's episodes. */
bool userdata_show_continue(userdata_t *ud, int64_t show, ud_episode_t *out);
/* The newest (by published, then id) downloaded, unplayed episode of any show; *n (when not NULL) how many such there
 * are. False (and *n 0) when there is none. out may be NULL. */
bool userdata_episode_newest(userdata_t *ud, ud_episode_t *out, size_t *n);
bool userdata_episode_listened_add(userdata_t *ud, int64_t id, uint64_t ms);
/* For a show's line: new = subscribed && found == shows.checked && found != 0 && !played && file == "". */
bool userdata_show_counts(userdata_t *ud, int64_t id, size_t *new_n, size_t *downloaded_n);
/* The newest episode's published time (wall-clock seconds); 0 when the show has none. */
int64_t userdata_show_latest(userdata_t *ud, int64_t id);
/* How many episodes, of every show, are downloaded (episodes.file set). */
size_t userdata_downloaded_count(userdata_t *ud);

/* Bookmarks: places saved in a book (key its book key) or an episode (key "pod:<id>", file ""). Deleting an episode
 * deletes its bookmarks. */
typedef struct {
	int64_t id;
	char file[512]; /* the same size as userdata_book_t.file */
	uint64_t pos_ms;
	int64_t added; /* wall-clock seconds */
} ud_bookmark_t;
/* False when the database write fails. */
bool userdata_bookmark_add(userdata_t *ud, const char *key, const char *file, uint64_t pos_ms, int64_t added);
/* An unknown id is not an error: true, and nothing changes. */
bool userdata_bookmark_delete(userdata_t *ud, int64_t id);
/* Calls cb for each of the key's bookmarks, in no set order (a file too long for file is skipped); false on a database
 * error. */
bool userdata_bookmark_each(userdata_t *ud, const char *key, void (*cb)(void *ctx, const ud_bookmark_t *), void *ctx);

#endif
