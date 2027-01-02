#ifndef R1_CORE_VOLSTEP_H
#define R1_CORE_VOLSTEP_H

#include <string.h>

/* How far one press of a volume button goes (volume.step; Settings > Sound > Volume step), of 100. A button held goes on
 * by 1 whatever is chosen: its repeats are quick (keyrepeat.h), and at 5 each would be at full volume within a second. */
#define VOLSTEP_PREF "volume.step"
#define VOLSTEP_N 4
static const char *const volstep_names[VOLSTEP_N] = {"1", "2", "3", "5"}; /* as saved and as shown */

/* The choice's index; 0 (a step of 1, as it comes) for anything else, NULL too. */
static inline int volstep_index(const char *pref) {
	for (int i = 0; pref && i < VOLSTEP_N; i++)
		if (strcmp(pref, volstep_names[i]) == 0) return i;
	return 0;
}

static inline int volstep_parse(const char *pref) {
	return volstep_names[volstep_index(pref)][0] - '0';
}

#endif
