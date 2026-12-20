#ifndef R1_UI_SCR_ALBUMS_H
#define R1_UI_SCR_ALBUMS_H
/* Builds and registers Albums (all albums, A-Z). */
void albums_create(void);
/* nav_go(SCR_ALBUMS, ALBUMS_FAVOURITES): Albums with the Favourites only filter on while that history entry lives
 * (an album opened from it and back still shows the filter); albums.favourites, the saved choice, is not changed. */
#define ALBUMS_FAVOURITES 1
#endif
