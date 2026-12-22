/* The podcast rules that need no I/O: an episode's file name, the free space floor, a cover's key, the import's
 * result text, the Wi-Fi rule, and r1net's answer lines. Pure; unit-tested. */
#ifndef R1_APP_PODLOGIC_H
#define R1_APP_PODLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define POD_DIR "Podcasts"                          /* under the card root; the library scan skips it */
#define POD_FLOOR_BYTES (500ull * 1024 * 1024)      /* left free on the card after a download */
#define POD_UNKNOWN_SIZE (100ull * 1024 * 1024)     /* what a download of unknown size counts as */
#define POD_NAME_MAX 120                            /* bytes of a file or folder name */

/* The relative path of an episode's file: "Podcasts/<Show>/<YYYY-MM-DD> <Title>.<ext>" (the date in UTC, left out
 * when published is 0 or less). Each name is made safe for exFAT: the characters "*\/:<>?\| and control characters
 * become '_', trailing dots and spaces are trimmed, and it is cut on a UTF-8 boundary to POD_NAME_MAX bytes (the
 * file's with its extension); an empty one is "_". The extension comes from url_or_type: a known audio extension at
 * the end of a URL's path (".mp4" as "m4a"), else the extension of a MIME type ("audio/mpeg" "mp3"), else "mp3".
 * exists(rel) (may be NULL) says whether a name is taken: a clash gets " (2)", " (3)"... before the extension.
 * False when out is too small or no name up to " (99)" is free. */
bool pod_file_name(char *out, size_t cap, const char *show, int64_t published, const char *title,
	const char *url_or_type, bool (*exists)(const char *rel));
/* A download of size bytes (0 unknown: POD_UNKNOWN_SIZE) may start: at least POD_FLOOR_BYTES stay free. */
bool pod_space_ok(uint64_t free_bytes, uint64_t size);
/* The largest a download's file may grow to (r1net's limit): its part's bytes and the free space above
 * POD_FLOOR_BYTES; at least 1 (0 would be no limit). */
uint64_t pod_download_max(uint64_t part_bytes, uint64_t free_bytes);
/* A cover's thumbnail key for its address: "S<15 hex>", a hash of url, read from Spotify's covers directory
 * (spcovers.h, thumbs.h); "" for an empty url. */
void pod_cover_key(const char *url, char out[17]);
/* The import's toast: "Subscribed to 2 shows", "Subscribed to 1 show, 1 failed". */
void pod_import_text(int subscribed, int failed, char *out, size_t cap);
/* Whether Wi-Fi goes back off when the podcast work ends: only if the podcasts turned it on (ours), it is still on,
 * and neither Spotify's nor LocalSend's helper nor a station (radio_running) uses it. */
bool pod_wifi_back_off(bool ours, bool wifi_on, bool spotify_running, bool lsend_running, bool radio);
/* Whether Wi-Fi is still the podcasts' after pod_wifi_back_off said no: while it is on and Spotify's or LocalSend's
 * helper or a station uses it, so that it goes off when that stops (pod_wifi_recheck). */
bool pod_wifi_still_ours(bool ours, bool wifi_on, bool spotify_running, bool lsend_running, bool radio);
/* Whether r1net's error for a cover's fetch means it is not there for good: an http-4xx, but not 408 (a timeout) or
 * 429 (rate-limited), which are tried again later; or too-big (over the limit given, so never an image here). */
bool pod_cover_gone(const char *error);

/* An episode of a show, as the queue builder sees it. */
typedef struct {
	int64_t id, published;
	bool downloaded, played;
} pod_qep_t;
/* The queue an episode plays in: tapped first, then the show's downloaded, unplayed episodes published after it (by
 * published, then id, oldest first). eps is the show's episodes in any order. Writes the ids to out (at most cap) and
 * returns how many; 0 when tapped is not in eps or not downloaded, or cap is 0. */
size_t pod_queue_build(const pod_qep_t *eps, size_t n, int64_t tapped, int64_t *out, size_t cap);

/* One line of r1net's answers. */
typedef enum {
	POD_LINE_JUNK,     /* not one of the answers below */
	POD_LINE_RESULT,   /* search: title, author, artwork, feed; opml: feed, title */
	POD_LINE_SHOW,     /* feed: the show's title, author, artwork */
	POD_LINE_EP,       /* feed: an episode's guid, title, published, duration_ms, url, size, type */
	POD_LINE_PROGRESS, /* get: have, total (0 unknown) */
	POD_LINE_DONE,     /* the last line of a job that worked: count (search, feed, opml) or size (get) */
	POD_LINE_ERROR,    /* the last line of a job that failed: error (the code), detail */
	POD_LINE_LF_SESSION,  /* lastfm-signin: lf_name, lf_key */
	POD_LINE_LF_SCROBBLE, /* lastfm-send: lf_id, lf_ignored */
	POD_LINE_UPDATE,      /* update-check: up_version, size, up_sha256 */
	POD_LINE_STATION,     /* radio-search: title (the name), url, artwork (the favicon), st_* (the uuid is required) */
} pod_line_kind_t;

typedef struct {
	pod_line_kind_t kind;
	char title[512], author[256], artwork[1024], feed[1024];
	char guid[512], url[2048], type[64];
	int64_t published;
	uint64_t duration_ms, size, have, total, count;
	char error[32], detail[256];
	char lf_name[64], lf_key[128];
	int64_t lf_id;
	int lf_ignored;
	char st_uuid[40], st_codec[16], st_country[64], st_homepage[1024];
	int st_bitrate;
	char up_version[32], up_sha256[80];
} pod_line_t;

/* Parses one line (len bytes, no newline needed) into *out, which is cleared first. Texts are valid UTF-8, cut on a
 * character boundary to fit; missing ones are "", missing numbers 0. False (kind POD_LINE_JUNK) for anything that is
 * not a JSON object of one of the kinds above. */
bool pod_line_parse(const char *line, size_t len, pod_line_t *out);

#endif
