#ifndef R1_UI_SCR_ZONES_H
#define R1_UI_SCR_ZONES_H

/* Builds and registers the Time zone pages, opened from the Date & time controls' Time zone row
 * (datetime.h). SCR_ZONES lists the regions (zones_regions; "UTC" among them); a region opens
 * SCR_ZONE_CITIES (its route state the region), the region's zones as zones_shown writes them, each with
 * its offset now, the current one in accent with a check and scrolled into view, titled with the region's
 * name. The search icon on the regions opens SCR_ZONE_CITIES over every region's zones, a field in its bar
 * filtering them as it is typed in. A zone, or UTC on the regions, goes to datetime_set_zone and back to
 * the controls. */
void zones_page_create(void);

#endif
