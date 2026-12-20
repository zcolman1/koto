#ifndef R1_UI_SCR_GENRES_H
#define R1_UI_SCR_GENRES_H
/* Builds and registers Genres: "All genres", then each genre with its album
 * count. The arg says whose genre it picks: a tap saves albums.genre, tracks.genre
 * or artists.genre, and goes back. An unknown arg is GENRES_ALBUMS. */
enum { GENRES_ALBUMS, GENRES_TRACKS, GENRES_ARTISTS };
void genres_create(void);
#endif
