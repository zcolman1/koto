#ifndef R1_UI_SCR_LASTFM_H
#define R1_UI_SCR_LASTFM_H

/* Builds and registers the Last.fm page (SCR_LASTFM, spec 5), opened from Settings' row. Signed out: a "Sign in" row,
 * which opens the sign-in page. Signed in: Account (the username, "Sign in again" when the sign-in is stale, which a
 * tap opens the sign-in page for), Scrobbles to send, Last sent (the last failure's text until a send works), Not accepted
 * (only above 0), then Send now (dim with no plays, "Sending…" while a send runs) and Sign out (asks first when plays
 * wait). Without the card (lastfm_state's available false) it says "Last.fm needs the card" and nothing else. */
void lastfm_page_create(void);
/* ui_lastfm_changed: the page, when it shows, reads the state again. */
void lastfm_page_changed(void);

#endif
