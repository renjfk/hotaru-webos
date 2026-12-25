/* ui/batt_notice.h - a low-battery warning over the stream.
 *
 * While a stream runs nothing is drawn over the video, so a controller ran flat without warning and the
 * stream lost its input. This reads the pad's battery every 30 s during a stream and shows a pill at the
 * top of the picture for a few seconds when the level reaches BATT_LOW (20%) and BATT_CRIT (10%), and every
 * 2 minutes from BATT_CRIT down. The steps fit the levels the drivers report: hid-sony gives a DualShock 4
 * 10, 20, ..., 100, hid-playstation gives a DualSense 5, 15, ..., 95. A pad that charges above a step (with
 * some margin) is warned again when it falls back to it; each stream, and each controller grabbed during
 * one, starts with no warning shown. A pad on a charger (power_supply status Charging or Full) is not
 * warned: a DualSense there can keep reporting its last low level for a long time.
 *
 * The UI is drawn only while the pill shows, and only when it changes: the pill does not keep the full-screen
 * repaint of the menu over the stream on (display_set_repaint).
 */
#ifndef HOTARU_BATT_NOTICE_H
#define HOTARU_BATT_NOTICE_H

#include <stdbool.h>
#include <stdint.h>

#define BATT_WARN_REPEAT_MS 120000 /* from BATT_CRIT down, the warning comes back this often */

typedef struct {
    int step;           /* the lowest step warned (BATT_LOW, BATT_CRIT), 0 for none */
    uint32_t warned_at; /* ms */
} batt_warn_t;

/* the step to warn about now (BATT_LOW or BATT_CRIT), or 0: pure, for the tests */
int batt_warn_check(batt_warn_t *st, int pct, uint32_t now_ms);

void batt_notice_tick(bool streaming);    /* from the main loop */
bool batt_notice_visible(void);           /* the pill is on screen: the UI must be drawn */
void batt_notice_show(int pct, int step); /* shows the pill for one step (the tick calls it; the tests too) */
void batt_notice_hide(void);
const char *batt_notice_text(void); /* the pill's text, for the tests */

#endif
