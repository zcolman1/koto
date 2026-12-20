#ifndef R1_UI_SCR_WIFI_H
#define R1_UI_SCR_WIFI_H

/* Builds and registers Settings › Wi-Fi (SCR_WIFI, spec 5f section 5), opened from Settings' row and
 * the Control Panel's tile: the Wi-Fi switch card; while on, the Connected card (the network being
 * joined or joined: a tap opens the Forget sheet) and the Networks card (wifi_networks, strongest
 * first: a tap on a saved or open network joins it, on a secured one opens the join page
 * (SCR_WIFI_JOIN), on an unsupported one does nothing; a long press on a saved one opens the Forget
 * sheet), "Searching…" while the list is empty. The page asks for scans (wifi_scan) from its show
 * to its hide. */
void wifi_page_create(void);
/* ui_wifi_changed: the page, if it shows, reads wifi_state and wifi_networks again. */
void wifi_page_changed(void);
/* ui_wifi_join_result for a join the list sent (a saved or open network; ssid its network): a wrong
 * password (a saved network whose password changed) opens the join page for it, saying so, while the
 * page is the current screen with no sheet over it; another failure, or a wrong password elsewhere, is
 * a toast; a cancel (another join replaced it, Wi-Fi went off) is nothing. */
void wifi_page_join_result(int result, const char *ssid);

#endif
