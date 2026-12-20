#ifndef R1_UI_SCR_LOCKSET_H
#define R1_UI_SCR_LOCKSET_H

/* Builds and registers the Lock screen page (SCR_LOCKSET), opened from Settings › Controls: the Lock screen
 * switch, then Layout, Clock style, Clock position, Date format and Colour (each a choice sheet), then
 * Preview. The rows under the switch are dim and their taps ignored while it is off. Each choice saves at
 * once (lock_prefs_write) and the lock screen, if it is up, redraws (lockscreen_refresh). */
void lockset_page_create(void);

#endif
