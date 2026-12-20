/* The podcast pages' shared parts (spec Part 4b §2): an episode's date and length as its row and the Continue card
 * show them, and the hold sheets of an episode and of a show. */
#ifndef R1_UI_PODHOLD_H
#define R1_UI_PODHOLD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

/* "12 Oct": the local date of at (wall-clock seconds), with the year when it is not now's ("3 Mar 2025"). */
void podhold_date(char *out, size_t cap, int64_t at, int64_t now);
/* A length to the nearest minute, at least 1: "54 min", "1 h 5 min", "2 h"; "" for 0. */
void podhold_minutes(char *out, size_t cap, uint64_t ms);

/* Whether the episode is the one loaded (ui_playing_book is "pod:<id>" and its row names the file loaded), playing
 * or paused. */
bool podhold_loaded(int64_t id);

/* An episode's hold, titled with its title: "Listened" (its own listening time, "None yet" for none), dim and inert;
 * "Mark as played" or "Mark as unplayed" (the episode_mark action); "Delete download" when it is downloaded
 * (pod_delete_download; refused with "Can't delete what's playing" for the episode loaded, as Folders' Delete is, and
 * "Couldn't delete the download" when it fails). changed (may be NULL) is called with the id after a choice was
 * carried out. */
void podhold_episode(int64_t id, void (*changed)(int64_t id));
/* A show's sheet, titled with its title: "Unsubscribe" (the show kept for its downloads, not subscribed; gone with
 * none) and "Unsubscribe and delete downloads" (red) (pod_unsubscribe; a failure toasts "Couldn't unsubscribe"). The
 * second is refused with "Can't delete what's playing" while one of the show's episodes is loaded; the first is not.
 * gone (may be NULL) is called once the show is gone from user.db. from: the top-bar control it opened from, which it
 * comes down under (sheet_pop_from); NULL rises from the bottom. */
void podhold_show(int64_t id, void (*gone)(void), lv_obj_t *from);

#endif
