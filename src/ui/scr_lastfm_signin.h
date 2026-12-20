#ifndef R1_UI_SCR_LASTFM_SIGNIN_H
#define R1_UI_SCR_LASTFM_SIGNIN_H

/* Builds and registers the sign-in page (SCR_LASTFM_SIGNIN, spec 5) as scr_wifijoin.c: the keyboard up at once, the
 * username (action key Next), then the password in dots (action key Sign in). The action is dim while its field is
 * empty or a sign-in runs; "Signing in…" shows on the message line until the job ends, then the page goes back on
 * success or says why it failed (the text kept for another try). Back from the password goes to the username. The
 * password is cleared when the page leaves and after the action, and goes nowhere but lastfm_sign_in. */
void lastfm_signin_create(void);
/* ui_lastfm_changed: the page, when it shows, reads the state again. */
void lastfm_signin_changed(void);

#endif
