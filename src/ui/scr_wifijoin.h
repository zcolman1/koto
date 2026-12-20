#ifndef R1_UI_SCR_WIFIJOIN_H
#define R1_UI_SCR_WIFIJOIN_H

#include <stdbool.h>

/* Builds and registers the join page (SCR_WIFI_JOIN, spec 5f section 5): the network's name as the
 * title, the password field (dots; Show / Hide at its right), a message line under it and the
 * keyboard, up at once, its action key Join. Join is enabled only for a password wpa_supplicant takes
 * (8-63 printable ASCII characters) and sends wifi_join; the line says "Connecting…" while it waits.
 * Then: joined, the page goes back; a wrong password or a join that failed says so on the line, the
 * text kept. Leaving the page while the join waits (Back) cancels it (wifi_join_cancel). */
void wifi_join_page_create(void);
/* The network the next nav_go(SCR_WIFI_JOIN, 0) is for (copied); the field starts empty. wrong_key:
 * its saved password was just refused (the list's join), and the message line says "Wrong password.
 * Try again." from the start. */
void wifi_join_page_set(const char *ssid, bool wrong_key);
/* ui_wifi_join_result for a join the page sent: true when the page was still waiting for it (it shows
 * the result); false when it had stopped (Back cancelled it, or the page was left). */
bool wifi_join_page_result(int result);

#endif
