#ifndef R1_UI_SCR_ZONES_H
#define R1_UI_SCR_ZONES_H

/* Builds and registers the Time zone pages, opened from the Date & time controls' Time zone row
 * (datetime.h). SCR_ZONES lists the regions (zones_regions; "UTC" among them); a region opens
 * SCR_ZONE_CITIES (its route state the region), the region's zones as zones_shown writes them, the
 * current one in accent and scrolled into view, titled with the region's name. A zone, or UTC on the
 * regions, goes to datetime_set_zone and back to the controls. */
void zones_page_create(void);

#endif
