#ifndef R1_CHARGER_H
#define R1_CHARGER_H
#include <stdbool.h>

/* The AXP2101's charge bit: REG 0x18 bit 1, on /dev/i2c-0 at 0x34. Env override: R1_CHARGER, a
 * file holding the register as "0x0a" (on the host, without it, both calls fail). */
bool charger_get(bool *enabled);  /* false: the register cannot be read */
/* Read-modify-write of bit 1 only, then read back. False on any failure, or if the bit did not take. */
bool charger_set(bool enabled);

/* Who is holding charging off. Charging stops while either holds it, and starts again only when
 * neither does. */
typedef enum { CHARGER_HOLD_DAC = 1, CHARGER_HOLD_LIMIT = 2 } charger_holder_t;
/* Takes or lets go of who's hold, and sets the bit to match. False on any failure; the hold is
 * still recorded, so a retry or the other holder's call writes it again. Any thread. */
bool charger_hold(charger_holder_t who, bool hold);

/* The low battery's override: charging runs whoever holds it off. Set or cleared, and the bit set to
 * match, as charger_hold (recorded on a failure too). Any thread. */
bool charger_override(bool on);

/* The override's rule: whether a low battery on the cable charges whatever holds charging off (the
 * USB DAC's "Charge while DAC" off, the charge limit). overriding: it does now. On from
 * CHARGER_LOW_ON % down, and on until the level is back at CHARGER_LOW_OFF %: the wide band
 * absorbs the gauge's jump when charging starts or stops, so the bit does not flap, and each round
 * puts back a fifth of the battery. Off with no cable (nothing to charge from: the battery's own
 * rules in standby.c apply). No reading (capacity < 0) keeps it as it is. */
#define CHARGER_LOW_ON 10  /* SB_BATTERY_LOW's level: the "Battery low" toast's, on battery */
#define CHARGER_LOW_OFF 30
bool charger_low_overrides(int capacity, bool external, bool overriding);

/* The charge limit's rule: whether to hold charging off with the cable in. limit_pct 0 is off.
 * Holds from the limit up, and keeps holding (holding: it is held now) until the level is 3 %
 * under it. Never with no cable (a cable plugged into a sleeping R1 must charge) or no reading
 * (capacity < 0). */
bool charger_limit_holds(int limit_pct, int capacity, bool external, bool holding);

#endif
